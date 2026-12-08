// SPDX-License-Identifier: GPL-3.0-or-later

// The dialogs of #373: Configure Ferrous, About, Edit Tags, Recent Issues
// and the smaller dialogs, from the QML sources with the fallback bridge.

#include <QAccessible>
#include <QApplication>
#include <QStyle>
#include <QStyleFactory>
#include <QClipboard>
#include <QColor>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QHash>
#include <QJSValue>
#include <QPointer>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlIncubationController>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQmlProperty>
#include <QValidator>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QScreen>
#include <QTemporaryDir>
#include <QTextLayout>
#include <QTextOption>
#include <QtMath>
#include <QtQuickTest/quicktest.h>
#include <QtTest/QtTest>
#include <qqml.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <tuple>

#include "../src/AboutComponents.h"
#include "../src/DiagnosticsLogView.h"
#include "../src/GlobalMenu.h"
#include "../src/InputModality.h"
#include "../src/LevelMeterItem.h"
#include "../src/LibraryTreeModel.h"
#include "../src/QueueRows.h"
#include "../src/Localization.h"
#include "../src/SpectrogramItem.h"
#include "../src/StandardKeys.h"
#include "../src/WaveformEditorItem.h"
#include "../src/WaveformItem.h"
#include "../src/WindowPresence.h"
// The tests answer the tag editor's file operations and Properties'
// requests themselves.
#define private public
#include "../src/PropertiesController.h"
#include "../src/TagEditorController.h"
#undef private
#include <QSemaphore>
#include <QThreadPool>
#include "TestColor.h"
#include "TestItems.h"
#include "TestMainWindow.h"
#include "TestMessages.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"
#include "TestShard.h"

namespace {

// A failed save of the settings before quitting, as BridgeClient's
// quitSaveFailureMap gives it, with the system's text `detail`, for one
// reason, `cause` in `folder`.
QVariantMap quitSaveFailure(const QString &detail, const QString &cause = {}, const QString &folder = {}) {
    return {{QStringLiteral("settings"), true},
            {QStringLiteral("queue"), false},
            {QStringLiteral("scrobbles"), false},
            {QStringLiteral("reasons"),
             QVariantList{QVariantMap{{QStringLiteral("cause"), cause}, {QStringLiteral("folder"), folder}}}},
            {QStringLiteral("detail"), detail}};
}

// Main.qml with its fallback bridge, About's version and components, and a
// tag editor whose file operations the test answers, shown and active.
// Each test loads its own: a test that checks several things loads it once.
struct DialogsWindow {
    explicit DialogsWindow(int width = 1600, int height = 1000) {
        engine.rootContext()->setContextProperty(QStringLiteral("tagEditor"), &editor);
        engine.rootContext()->setContextProperty(QStringLiteral("itemProperties"), &properties);
        MainWindowOptions options;
        options.width = width;
        options.height = height;
        options.appVersion = QStringLiteral("0.3.0");
        options.appComponents = aboutComponents();
        window = loadMainWindow(engine, libraryModel, options);
    }

    TagEditorController editor{nullptr};
    PropertiesController properties{nullptr};
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    QQuickWindow *window = nullptr;
};

// Builds what `engine` builds in the background only when told to, until
// the end of the scope: a view's rows past the visible ones stay half made
// for as long as a test needs them so, however fast the machine would have
// made them. What the engine was building is finished first, and what is
// left at the end; then the engine's own controller takes over again.
class HeldIncubation final : public QQmlIncubationController {
public:
    explicit HeldIncubation(QQmlEngine &engine)
        : m_engine(engine), m_previous(engine.incubationController()) {
        m_engine.setIncubationController(this);
        finish();
    }
    ~HeldIncubation() override {
        finish();
        m_engine.setIncubationController(m_previous);
    }
    Q_DISABLE_COPY_MOVE(HeldIncubation)

    // Builds everything held; whether nothing is left.
    bool finish() {
        QDeadlineTimer deadline(5000);
        while (incubatingObjectCount() > 0 && !deadline.hasExpired()) {
            incubateFor(10);
        }
        return incubatingObjectCount() == 0;
    }

    // Builds by the smallest step, as a machine too busy to give the
    // engine its share of a frame does: a row the view has begun to make
    // is then in its content, but not yet laid out.
    void step() {
        std::atomic<bool> more{false};
        incubateWhile(&more);
    }

private:
    QQmlEngine &m_engine;
    QQmlIncubationController *m_previous;
};

// KDE's default font, Noto Sans, at `pointSize` until the end of the scope.
class ScopedNotoSans {
public:
    explicit ScopedNotoSans(qreal pointSize) {
        QFont font(QStringLiteral("Noto Sans"));
        font.setPointSizeF(pointSize);
        QGuiApplication::setFont(font);
    }

private:
    ScopedApplicationFont m_restore{0};
};

// Whether an item under `root`, or `root` itself, waits for its polish:
// layoutPending() for every item of a page.
bool layoutPendingUnder(QQuickItem *root) {
    if (QQuickTest::qIsPolishScheduled(root)) {
        return true;
    }
    const QList<QQuickItem *> children = root->childItems();
    return std::any_of(children.cbegin(), children.cend(), layoutPendingUnder);
}

// Page `index` of Configure's pages, `stack`, once made: a page is made as
// it first shows, Library and Last.fm as Configure first opens (#734).
// Configure's pages, in the page list's order (PreferencesDialog.pages).
constexpr int kGeneralPage = 0;
constexpr int kLibraryPage = 1;
constexpr int kPlaybackPage = 2;
constexpr int kVisualizationPage = 3;
constexpr int kLastFmPage = 4;

QQuickItem *configurePage(QQuickItem *stack, int index) {
    QQuickItem *slot = stack != nullptr ? stack->childItems().value(index) : nullptr;
    return slot != nullptr ? qvariant_cast<QQuickItem *>(slot->property("item")) : nullptr;
}

QObject *bridgeOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("uiBridge"));
}

QObject *paletteOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("uiPalette"));
}

QColor tokenOf(QQuickWindow *window, const char *name) {
    return paletteOf(window)->property(name).value<QColor>();
}

QQuickItem *visibleNamed(QQuickWindow *window, const QString &name) {
    for (QQuickItem *item : itemsNamed(window->contentItem(), name)) {
        if (item->isVisible()) {
            return item;
        }
    }
    return nullptr;
}

QObject *object(QQuickWindow *window, const QString &name) {
    return window->findChild<QObject *>(name);
}

QVariant evaluate(QObject *scope, const QString &expression) {
    QQmlExpression expr(qmlContext(scope), scope, expression);
    return expr.evaluate();
}

void click(QQuickWindow *window, QQuickItem *item) {
    const QPointF centre = sceneRect(item).center();
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, centre.toPoint());
}

// The item a press at `scenePos` goes to: of the shown items there that
// take the left button, the one painted last, siblings in their z order.
QQuickItem *pressTargetAt(QQuickWindow *window, const QPointF &scenePos) {
    QQuickItem *target = nullptr;
    const std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
        if (!item->isVisible()) {
            return;
        }
        if ((item->acceptedMouseButtons() & Qt::LeftButton) && item->contains(item->mapFromScene(scenePos))) {
            target = item;
        }
        QList<QQuickItem *> children = item->childItems();
        std::stable_sort(children.begin(), children.end(),
                         [](QQuickItem *a, QQuickItem *b) { return a->z() < b->z(); });
        for (QQuickItem *child : children) {
            visit(child);
        }
    };
    visit(window->contentItem());
    return target;
}

QString describe(QQuickItem *item) {
    if (item == nullptr) {
        return QStringLiteral("nothing");
    }
    return QStringLiteral("%1 \"%2\"").arg(QString::fromLatin1(item->metaObject()->className()),
                                         item->objectName());
}

// Clicks `button` once it is enabled, laid out and nothing covers it, and
// checks that the click reached it: a failure names what took the press
// instead.
bool clickButtonWhenReachable(QQuickWindow *window, QQuickItem *button, QString *failure) {
    const auto reachable = [&]() {
        return button->isVisible() && button->isEnabled() && !layoutPending(button)
            && pressTargetAt(window, sceneRect(button).center()) == button;
    };
    if (!QTest::qWaitFor(reachable)) {
        *failure = QStringLiteral("%1 is %2, %3, %4; a press there goes to %5")
                       .arg(describe(button),
                            button->isVisible() ? QStringLiteral("shown") : QStringLiteral("hidden"),
                            button->isEnabled() ? QStringLiteral("enabled") : QStringLiteral("disabled"),
                            layoutPending(button) ? QStringLiteral("not laid out") : QStringLiteral("laid out"),
                            describe(pressTargetAt(window, sceneRect(button).center())));
        return false;
    }
    QSignalSpy clicked(button, SIGNAL(clicked()));
    click(window, button);
    if (clicked.count() != 1) {
        *failure = QStringLiteral("%1 had %2 clicks").arg(describe(button)).arg(clicked.count());
        return false;
    }
    return true;
}

bool emitClicked(QObject *button) {
    return button != nullptr && QMetaObject::invokeMethod(button, "clicked");
}

// Presses Tab until `target` has focus, at most `limit` times.
bool tabTo(QQuickWindow *window, QQuickItem *target, int limit = 60,
           Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    for (int presses = 0; presses < limit && !target->hasActiveFocus(); ++presses) {
        QTest::keyClick(window, Qt::Key_Tab, modifiers);
    }
    return target->hasActiveFocus();
}

// The window of a dialog that has one of its own.
QQuickWindow *windowOf(QObject *dialog) {
    return qobject_cast<QQuickWindow *>(dialog);
}

// Whether the dialog's window shows and has the keyboard.
bool waitForDialogWindow(QObject *dialog) {
    QQuickWindow *dialogWindow = windowOf(dialog);
    return dialogWindow != nullptr && QTest::qWaitFor([&]() { return dialog->property("opened").toBool(); })
        && QTest::qWaitForWindowExposed(dialogWindow) && QTest::qWaitForWindowActive(dialogWindow);
}

// Whether the window's items have taken the size it was given. The window
// has a new size as soon as it is set, but its items only once the resize
// event the platform posts for it arrives: until then, what they lay out,
// such as whether a dialog's content scrolls, is for the size before.
bool waitForSceneSize(QQuickWindow *window) {
    return QTest::qWaitFor([&]() { return window->contentItem()->size() == QSizeF(window->size()); });
}

// The preferences dialog, opened on `page`, in its window.
QObject *openPreferences(QQuickWindow *window, int page) {
    QObject *dialog = object(window, QStringLiteral("preferencesDialog"));
    if (dialog == nullptr || !QMetaObject::invokeMethod(dialog, "openPage", Q_ARG(QVariant, page))) {
        return nullptr;
    }
    return waitForDialogWindow(dialog) ? dialog : nullptr;
}

// Rejects `dialog`, as Cancel does, and waits until it hides.
bool reject(QObject *dialog) {
    return QMetaObject::invokeMethod(dialog, "reject")
        && QTest::qWaitFor([&]() { return !dialog->property("visible").toBool(); });
}

QObject *settingsOf(QObject *dialog) {
    return qvariant_cast<QObject *>(dialog->property("settings"));
}

QVariant pendingValue(QObject *dialog, const QString &key) {
    QVariant value;
    QMetaObject::invokeMethod(settingsOf(dialog), "value", Q_RETURN_ARG(QVariant, value), Q_ARG(QVariant, key));
    return value;
}

// A library folder, as the bridge lists one.
QVariantMap oneLibraryFolder() {
    return QVariantMap{{QStringLiteral("path"), QStringLiteral("/music/library")},
                       {QStringLiteral("displayName"), QStringLiteral("/music/library")},
                       {QStringLiteral("trackCount"), 10}};
}

// Opens the menu of the first library folder in Configure, `prefs`, by the
// Menu key on its selected row: the menu, once open, or null.
QObject *openLibraryFolderMenu(QQuickWindow *prefs, QQuickWindow *window) {
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("libraryRootList"));
    QQuickItem *row = nullptr;
    if (list == nullptr || !QTest::qWaitFor([&]() {
            return (row = visibleNamed(prefs, QStringLiteral("libraryRootRow"))) != nullptr && !layoutPending(row);
        })) {
        return nullptr;
    }
    click(prefs, row);
    if (!QTest::qWaitFor([&]() { return list->property("currentIndex").toInt() == 0 && list->hasActiveFocus(); })) {
        return nullptr;
    }
    QTest::keyClick(prefs, Qt::Key_Menu);
    QObject *menu = nullptr;
    const bool opened = QTest::qWaitFor([&]() {
        menu = object(window, QStringLiteral("libraryRootContextMenu"));
        return menu != nullptr && menu->property("opened").toBool();
    });
    return opened ? menu : nullptr;
}

// Closes an open menu by Escape in its own window, and waits until it hides.
bool closeMenu(QObject *menu) {
    auto *content = qvariant_cast<QQuickItem *>(menu->property("contentItem"));
    if (content == nullptr || content->window() == nullptr) {
        return false;
    }
    QTest::keyClick(content->window(), Qt::Key_Escape);
    return QTest::qWaitFor([&]() { return !menu->property("visible").toBool(); });
}

// Tag rows as the tag editor's load answers them: `count` tracks of one
// album, all in the genre Classical.
QByteArray tagRows(int count) {
    QJsonArray rows;
    QJsonArray paths;
    for (int i = 0; i < count; ++i) {
        const QString path = QStringLiteral("/fixture/Album/%1 Song.flac").arg(i + 1, 2, 10, QLatin1Char('0'));
        paths.push_back(path);
        rows.push_back(QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("fileName"), QStringLiteral("%1 Song.flac").arg(i + 1, 2, 10, QLatin1Char('0'))},
            {QStringLiteral("directory"), QStringLiteral("/fixture/Album")},
            {QStringLiteral("formatKind"), QStringLiteral("FLAC")},
            {QStringLiteral("title"), QStringLiteral("Song %1").arg(i + 1)},
            {QStringLiteral("artist"), QStringLiteral("Artist")},
            {QStringLiteral("album"), QStringLiteral("Album")},
            {QStringLiteral("genre"), QStringLiteral("Classical")},
            {QStringLiteral("trackNo"), QString::number(i + 1)},
        });
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("resolvedPaths"), paths},
                                     {QStringLiteral("rows"), rows}})
        .toJson(QJsonDocument::Compact);
}

// Tags of `count` tracks of an album, with values as long as an ordinary
// album's: an artist and an album of a few words, and file names with
// the track number and title.
QByteArray tagRowsOfAnAlbum(int count) {
    const QStringList titles{QStringLiteral("Paper Harbour"), QStringLiteral("Rain Over Fields"),
                             QStringLiteral("Weathervane"), QStringLiteral("Still")};
    const QString directory = QStringLiteral("/fixture/2004 - Quiet Rooms");
    QJsonArray rows;
    QJsonArray paths;
    for (int i = 0; i < count; ++i) {
        const QString title = titles.at(i % titles.size());
        const QString fileName = QStringLiteral("%1 - %2.flac").arg(i + 1, 2, 10, QLatin1Char('0')).arg(title);
        const QString path = directory + QLatin1Char('/') + fileName;
        paths.push_back(path);
        rows.push_back(QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("fileName"), fileName},
            {QStringLiteral("directory"), directory},
            {QStringLiteral("formatKind"), QStringLiteral("FLAC")},
            {QStringLiteral("title"), title},
            {QStringLiteral("artist"), QStringLiteral("The Lantern Assembly")},
            {QStringLiteral("album"), QStringLiteral("Quiet Rooms")},
            {QStringLiteral("genre"), QStringLiteral("Classical")},
            {QStringLiteral("year"), QStringLiteral("2004")},
            {QStringLiteral("trackNo"), QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0'))},
        });
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("resolvedPaths"), paths},
                                     {QStringLiteral("rows"), rows}})
        .toJson(QJsonDocument::Compact);
}

// Tags of `files`, each its file name, title, artist and album.
QByteArray tagRowsWith(const QList<QStringList> &files) {
    QJsonArray rows;
    QJsonArray paths;
    for (const QStringList &file : files) {
        const QString path = QStringLiteral("/fixture/Batch/") + file.at(0);
        paths.push_back(path);
        rows.push_back(QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("fileName"), file.at(0)},
            {QStringLiteral("directory"), QStringLiteral("/fixture/Batch")},
            {QStringLiteral("formatKind"), QStringLiteral("FLAC")},
            {QStringLiteral("title"), file.at(1)},
            {QStringLiteral("artist"), file.at(2)},
            {QStringLiteral("album"), file.at(3)},
        });
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("resolvedPaths"), paths},
                                     {QStringLiteral("rows"), rows}})
        .toJson(QJsonDocument::Compact);
}

// Tags of twelve files of one folder as they load for a batch edit, before
// it: every title the same, and file names short and long, as a rename
// batch's are.
QByteArray tagRowsOfABatch() {
    const QStringList names{QStringLiteral("01 - Overture for Strings and a Distant Thunderstorm.flac"),
                            QStringLiteral("02 - Morning Tide Field.flac"), QStringLiteral("03 - Cinder Lumen.flac"),
                            QStringLiteral("track04.flac"), QStringLiteral("05 - Static.flac"),
                            QStringLiteral("06 - Moth Arc.flac"), QStringLiteral("07 - A Quiet Meridian.flac"),
                            QStringLiteral("08 - Shore.flac"), QStringLiteral("Ember.flac"),
                            QStringLiteral("10 - Lantern Signal Reprise.flac"), QStringLiteral("11 - Small Hours.flac"),
                            QStringLiteral("12 - Afterward.flac")};
    const QString directory = QStringLiteral("/fixture/run/rename-batch");
    QJsonArray rows;
    QJsonArray paths;
    for (const QString &name : names) {
        const QString path = directory + QLatin1Char('/') + name;
        paths.push_back(path);
        rows.push_back(QJsonObject{
            {QStringLiteral("path"), path}, {QStringLiteral("fileName"), name},
            {QStringLiteral("directory"), directory}, {QStringLiteral("formatKind"), QStringLiteral("FLAC")},
            {QStringLiteral("title"), QStringLiteral("Loose Ends")}, {QStringLiteral("artist"), QStringLiteral("Orchid Static")},
            {QStringLiteral("album"), QStringLiteral("Loose Ends")}, {QStringLiteral("genre"), QStringLiteral("Electronic")},
            {QStringLiteral("year"), QStringLiteral("2019")}});
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("resolvedPaths"), paths}, {QStringLiteral("rows"), rows}})
        .toJson(QJsonDocument::Compact);
}

// Tags of `count` files in a deep folder, with long file names and tags of
// an ordinary length.
QByteArray tagRowsWithLongPaths(int count) {
    const QString directory = QStringLiteral("/fixture/A Folder With A Rather Long Name/Another Level Down/"
                                             "The Album Folder Of Some Length");
    QJsonArray rows;
    QJsonArray paths;
    for (int i = 0; i < count; ++i) {
        const QString fileName = QStringLiteral("%1 - A Track Title Long Enough To Be Cut Short Somewhere.flac")
                                     .arg(i + 1, 2, 10, QLatin1Char('0'));
        const QString path = directory + QLatin1Char('/') + fileName;
        paths.push_back(path);
        rows.push_back(QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("fileName"), fileName},
            {QStringLiteral("directory"), directory},
            {QStringLiteral("formatKind"), QStringLiteral("FLAC")},
            {QStringLiteral("title"), QStringLiteral("Morning Tide Field")},
            {QStringLiteral("artist"), QStringLiteral("The Quiet Meridian")},
            {QStringLiteral("album"), QStringLiteral("Harbour Light Songs")},
            {QStringLiteral("genre"), QStringLiteral("Classical")},
            {QStringLiteral("trackNo"), QString::number(i + 1)},
        });
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("resolvedPaths"), paths},
                                     {QStringLiteral("rows"), rows}})
        .toJson(QJsonDocument::Compact);
}

// A twelve-file retitle as H5 shot it: each file's name and the title it
// gets, long and short, one with a slash and one with a comma.
const QList<std::pair<QString, QString>> &retitledBatch() {
    static const QList<std::pair<QString, QString>> batch{
        {QStringLiteral("01 - Overture for Strings and a Distant Thunderstorm.flac"),
         QStringLiteral("Overture for Strings and a Distant Thunderstorm")},
        {QStringLiteral("02 - Morning Tide Field.flac"),
         QStringLiteral("Morning Tide Field (Live at the Harbour Hall, Second Night)")},
        {QStringLiteral("03 - Cinder Lumen.flac"), QStringLiteral("Cinder Lumen")},
        {QStringLiteral("track04.flac"), QStringLiteral("The Extraordinarily Long-Named Interlude Between Two Rooms")},
        {QStringLiteral("05 - Static.flac"), QStringLiteral("Static (Extended Version)")},
        {QStringLiteral("06 - Moth Arc.flac"), QStringLiteral("Moth Arc")},
        {QStringLiteral("07 - A Quiet Meridian.flac"),
         QStringLiteral("A Quiet Meridian, Seen from the Northbound Platform at Dawn")},
        {QStringLiteral("08 - Shore.flac"), QStringLiteral("Shore")},
        {QStringLiteral("Ember.flac"), QStringLiteral("Ember (Remastered)")},
        {QStringLiteral("10 - Lantern Signal Reprise.flac"), QStringLiteral("Lantern Signal Reprise")},
        {QStringLiteral("11 - Small Hours.flac"), QStringLiteral("Small Hours / Coda in Three Unhurried Parts")},
        {QStringLiteral("12 - Afterward.flac"), QStringLiteral("Afterword")},
    };
    return batch;
}

// That batch before the edit: copies of one track, of which the sixth has
// an album longer than its column holds.
QByteArray tagRowsOfTheBatch() {
    QList<QStringList> files;
    for (const auto &[fileName, title] : retitledBatch()) {
        files.push_back({fileName, QStringLiteral("Brief Signal"), QStringLiteral("Orchid Static"),
                         files.size() == 5
                             ? QStringLiteral("Songs of the Harbour, Volume Two: The Complete Night Sessions")
                             : QStringLiteral("Loose Ends")});
    }
    return tagRowsWith(files);
}

// That batch as H6 shot it, before the edit: copies of one track, each
// with the artist, album, genre and year of an ordinary album.
QByteArray tagRowsOfTheShotBatch(const QString &directory = QStringLiteral("/fixture/ferrous-renamebatch")) {
    QJsonArray rows;
    QJsonArray paths;
    for (const auto &[fileName, title] : retitledBatch()) {
        const QString path = directory + QLatin1Char('/') + fileName;
        paths.push_back(path);
        rows.push_back(QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("fileName"), fileName},
            {QStringLiteral("directory"), directory},
            {QStringLiteral("formatKind"), QStringLiteral("FLAC")},
            {QStringLiteral("title"), QStringLiteral("Brief Signal")},
            {QStringLiteral("artist"), QStringLiteral("Orchid Static")},
            {QStringLiteral("album"), QStringLiteral("Loose Ends")},
            {QStringLiteral("genre"), QStringLiteral("Electronic")},
            {QStringLiteral("year"), QStringLiteral("2019")},
            {QStringLiteral("trackNo"), QString::number(rows.size() + 1)},
        });
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("resolvedPaths"), paths},
                                     {QStringLiteral("rows"), rows}})
        .toJson(QJsonDocument::Compact);
}

// The tag editor answers its load, and every other file operation, with
// `rows`.
void answerWith(TagEditorController &editor, const QByteArray &rows) {
    editor.m_executeOperation = [rows](TagEditorController::Operation, const QByteArray &,
                                       const TagEditorController::RenameGate &) { return rows; };
}

// Edit Tags, opened on the files of `rows`, in its window, which has the
// keyboard; null when it does not show.
QQuickWindow *openTagEditor(DialogsWindow &main, const QByteArray &rows) {
    answerWith(main.editor, rows);
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    if (dialog == nullptr || !main.editor.openForPaths({QStringLiteral("/fixture/Album")})
        || !QTest::qWaitFor([&]() { return !main.editor.loading(); }) || !waitForDialogWindow(dialog)) {
        return nullptr;
    }
    return windowOf(dialog);
}

// The Edit Tags row that `item`, a cell or a part of one, is in.
QQuickItem *tagEditorRowOf(QQuickItem *item) {
    while (item != nullptr && item->objectName() != QLatin1String("tagEditorRow")) {
        item = item->parentItem();
    }
    return item;
}

// The rows Edit Tags' table holds, `table` a ListView: those it has made
// and laid out. A row it makes past the visible ones, in the background,
// is in its content from its start, at the top and not laid out, until it
// is done, and only drawn then (it was checked as a row, with a 0×0 tint
// over the first one: #1017).
QList<QQuickItem *> tagEditorRowsOf(QQuickItem *table) {
    QList<QQuickItem *> rows;
    for (int index = 0; index < table->property("count").toInt(); ++index) {
        QQuickItem *row = nullptr;
        if (QMetaObject::invokeMethod(table, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index))
            && row != nullptr) {
            rows << row;
        }
    }
    return rows;
}

// The cells of an Edit Tags row.
QList<QQuickItem *> tagEditorCellsOf(QQuickItem *row) {
    QList<QQuickItem *> cells;
    const std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
        for (QQuickItem *child : item->childItems()) {
            if (child->objectName().startsWith(QLatin1String("tagEditorCell_"))) {
                cells << child;
            } else {
                visit(child);
            }
        }
    };
    visit(row);
    return cells;
}

// Closes Edit Tags, edits and all, and waits until it hides.
bool closeTagEditor(DialogsWindow &main) {
    main.editor.close();
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    return QTest::qWaitFor([&]() { return !dialog->property("visible").toBool(); });
}

// The windows the smaller dialogs open over, open: Edit Tags on two files
// with an unsaved edit, Diagnostics, and Configure on its library page,
// with a folder. Whether they show.
bool openTheParentDialogs(DialogsWindow &main) {
    QQuickWindow *window = main.window;
    QObject *diagnostics = object(window, QStringLiteral("diagnosticsDialog"));
    if (!bridgeOf(window)->setProperty("libraryRootEntries", QVariantList{QVariantMap{
            {QStringLiteral("path"), QStringLiteral("/fixture/one")}, {QStringLiteral("trackCount"), 3}}})
        || openTagEditor(main, tagRows(2)) == nullptr) {
        return false;
    }
    main.editor.selectAllRows();
    main.editor.applyBulkField(QStringLiteral("title"), QStringLiteral("Edited"));
    return QMetaObject::invokeMethod(diagnostics, "open") && waitForDialogWindow(diagnostics)
        && openPreferences(window, kLibraryPage) != nullptr && QTest::qWaitFor([&]() {
               return object(window, QStringLiteral("removeLibraryRootConfirmDialog")) != nullptr;
           });
}

void closeTheParentDialogs(DialogsWindow &main) {
    QVERIFY(reject(object(main.window, QStringLiteral("preferencesDialog"))));
    QVERIFY(reject(object(main.window, QStringLiteral("diagnosticsDialog"))));
    QVERIFY(closeTagEditor(main));
}

// The shown buttons of a dialog's footer, left to right.
QList<QQuickItem *> footerButtons(QObject *dialog) {
    QList<QQuickItem *> buttons;
    const std::function<void(QQuickItem *)> collect = [&](QQuickItem *item) {
        for (QQuickItem *child : item->childItems()) {
            if (!child->isVisible()) {
                continue;
            }
            if (child->inherits("QQuickAbstractButton")) {
                buttons.push_back(child);
            } else {
                collect(child);
            }
        }
    };
    if (auto *footer = qvariant_cast<QQuickItem *>(dialog->property("footer"))) {
        collect(footer);
    }
    std::sort(buttons.begin(), buttons.end(),
              [](QQuickItem *a, QQuickItem *b) { return sceneRect(a).left() < sceneRect(b).left(); });
    return buttons;
}

// Calls `check` with each dialog that has buttons in a footer and its
// buttons, laid out, with the windows the smaller dialogs open over open
// (openTheParentDialogs()); it opens and closes the others.
void forEachDialogWithButtons(QQuickWindow *window,
                              const std::function<void(QObject *, const QList<QQuickItem *> &)> &check) {
    for (const char *name : {"quitSaveFailedDialog", "libraryRootNameDialog", "removeLibraryRootConfirmDialog",
                             "tagEditorCloseConfirmDialog", "autoNumberDialog", "renamePreviewDialog",
                             "tagEditorStatusDetailsDialog", "clearDiagnosticsConfirmDialog", "itunesArtworkDialog",
                             "aboutDialog", "diagnosticsDialog", "propertiesDialog", "preferencesDialog",
                             "tagEditorDialog"}) {
        QObject *dialog = object(window, QString::fromLatin1(name));
        QVERIFY2(dialog != nullptr, name);
        const bool opened = dialog->property("opened").toBool();
        if (!opened) {
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        }
        QVERIFY2(waitForDialogWindow(dialog), name);
        QTRY_VERIFY2(!footerButtons(dialog).isEmpty(), name);
        QTRY_VERIFY2(!layoutPending(qvariant_cast<QQuickItem *>(dialog->property("footer"))), name);
        check(dialog, footerButtons(dialog));
        if (QTest::currentTestFailed()) {
            return;
        }
        if (!opened) {
            QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
            QTRY_VERIFY2(!windowOf(dialog)->isVisible(), name);
        }
    }
}

// The window's issue history, with an entry reported, about no track that
// failed to play.
void report(QQuickWindow *window, int category, int severity, const QString &subject, const QString &message,
            const QString &detail = {}) {
    QObject *errors = object(window, QStringLiteral("errorController"));
    QVERIFY(errors != nullptr);
    QVERIFY(QMetaObject::invokeMethod(errors, "report", Q_ARG(QVariant, category), Q_ARG(QVariant, severity),
                                      Q_ARG(QVariant, subject), Q_ARG(QVariant, message), Q_ARG(QVariant, detail),
                                      Q_ARG(QVariant, false)));
}

// The window's issue history, emptied.
void clearIssues(QQuickWindow *window) {
    QVERIFY(QMetaObject::invokeMethod(object(window, QStringLiteral("errorController")), "clear"));
}

// Opens Recent Issues and waits until its rows are laid out.
bool openIssues(QQuickWindow *window) {
    QObject *popup = window->findChild<QObject *>(QStringLiteral("recentErrorsDialog"));
    if (popup == nullptr || !QMetaObject::invokeMethod(popup, "open")) {
        return false;
    }
    return QTest::qWaitFor([&]() {
        QQuickItem *view = visibleNamed(window, QStringLiteral("errorHistoryView"));
        return popup->property("opened").toBool() && view != nullptr && view->height() > 0
            && view->height() >= qvariant_cast<QQuickItem *>(view->property("contentItem"))->property("contentHeight").toReal() - 0.5;
    });
}

// Queue rows of `paths`, as the fallback bridge takes them.
QVariantList queueRowsOf(const QStringList &paths) {
    QVariantList rows;
    for (const QString &path : paths) {
        rows.push_back(QVariantMap{{QStringLiteral("title"), QFileInfo(path).completeBaseName()},
                                   {QStringLiteral("path"), path},
                                   {QStringLiteral("lengthText"), QStringLiteral("1:00")}});
    }
    return rows;
}

const QString kStaticPath = QStringLiteral("/music/The Quiet Meridian/Small Hours/04 - Static.flac");
const QString kEndsEarly = QStringLiteral(
    "04 - Static.flac ends early. The last FLAC frame is cut off, so playback stops at 4:02.");

// Every object under `root` whose `text` or `title` property holds `needle`.
QStringList textsHolding(QObject *root, const QString &needle) {
    QStringList found;
    const std::function<void(QObject *)> visit = [&](QObject *object) {
        for (const char *property : {"text", "title"}) {
            const QVariant value = object->property(property);
            if (value.typeId() == QMetaType::QString && value.toString().contains(needle)) {
                found.push_back(QStringLiteral("%1 (%2): %3")
                                    .arg(QString::fromLatin1(object->metaObject()->className()),
                                         object->objectName(), value.toString()));
            }
        }
        for (QObject *child : object->children()) {
            visit(child);
        }
    };
    visit(root);
    return found;
}

QString describeItem(QQuickItem *item);
void checkPreferencesPages(QObject *preferences, QQuickWindow *prefs, QQuickItem *stack, const QString &size);
QList<bool> formModes(QObject *preferences, QQuickItem *stack);

} // namespace

class UiDialogsTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void cleanupTestCase();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void propertiesShowsATracksFileAudioTagsAndPlace();
    void propertiesSaysWhyAFileCouldNotBeRead();
    void propertiesWritesEveryFigureWithTheLocalesSeparator();
    void propertiesSaysWhatAFileLacksUnderItsHeading();
    void propertiesSumsUpEachKindOfSet();
    void propertiesDropsTheAnswerToAnOlderRequest();
    void propertiesShowsWholePathsAndOpensTheFolderFromTheFooter();
    void propertiesBreaksAPathOnlyBetweenNames();
    void propertiesShowsWhereAPathsNamesStart_data();
    void propertiesShowsWhereAPathsNamesStart();
    void propertiesRulesOffItsContentWhereItRunsOnBelowTheButtons();
    void propertiesOpensAtTheHeightOfItsKind();
    void propertiesOpensASummaryWithCloseNearItsLastRow_data();
    void propertiesOpensASummaryWithCloseNearItsLastRow();
    void propertiesScrollsFromTheKeyboard_data();
    void propertiesScrollsFromTheKeyboard();
    void propertiesClosesOnEnterEachTimeItOpens();
    void propertiesOpensOnWholeRows_data();
    void propertiesOpensOnWholeRows();
    void propertiesSetsItsHeaderApartAndItsSectionsByTheFont_data();
    void propertiesSetsItsHeaderApartAndItsSectionsByTheFont();
    void propertiesSpacesItsRowsAndColumnsByTheFont_data();
    void propertiesSpacesItsRowsAndColumnsByTheFont();
    void propertiesIsNeverNarrowerThanItsButtons_data();
    void propertiesIsNeverNarrowerThanItsButtons();
    void configureAndAboutAreWindowsOfTheirOwn();
    void configureLaysOutItsPages();
    void libraryFolderListLaysOutItsFolders();
    void configurePagesMoveByKeyboardAndTabReachesEveryControl();
    void configureAppliesOnOkOrApplyAndCancelDropsTheChanges();
    void configureDefaultsSetsThePagesBackToBeApplied();
    void enterPressesConfiguresOkButtonUnlessAControlTakesIt();
    void enterInATextFieldTakesTheTextNotTheDefaultButton();
    void everyConfigureSettingReachesTheBridge();
    void titleStripSettingIsOnlyForTheWholeScreen();
    void playbackPageSetsReplayGainOnOkAndShowsItsSettings();
    void configureOpensAtASizeItsPagesUse_data();
    void configureOpensAtASizeItsPagesUse();
    void configureLeavesAPageTallerThanTheScreenTwoRowsToScroll_data();
    void configureLeavesAPageTallerThanTheScreenTwoRowsToScroll();
    void configureMeasuresAPageThatGrowsOutOfView();
    void configureMakesAPageAsItFirstShows_data();
    void configureMakesAPageAsItFirstShows();
    void configureHelpStartsAtItsBoxsText_data();
    void configureHelpStartsAtItsBoxsText();
    void configureWidthsFollowTheFont();
    void configureOpensWithinItsLimitOnTheReviewScreenAt24pt();
    void configureFitsItsPagesOnANarrowSessionsScreenAt24pt();
    void configureStacksLibraryWherePathsDoNotFit_data();
    void configureStacksLibraryWherePathsDoNotFit();
    void configureKeepsTicksAndGroupsClearOfTheNextRow_data();
    void configureKeepsTicksAndGroupsClearOfTheNextRow();
    void compactDialogsHoldTheirText_data();
    void compactDialogsHoldTheirText();
    void dialogsWordTheirSettingsAndFailures();
    void quitFailureSaysWhatQuittingLosesAndWhere();
    void quitFailureSetsEachSystemErrorApart_data();
    void quitFailureSetsEachSystemErrorApart();
    void quitFailureDetailsStaysQuietUntilWanted();
    void recentIssuesClearsTheStatusBar_data();
    void recentIssuesClearsTheStatusBar();
    void recentIssuesHeaderAndFooterFollowTheFont_data();
    void recentIssuesHeaderAndFooterFollowTheFont();
    void compactDialogsSpaceParagraphsWithTheFont_data();
    void compactDialogsSpaceParagraphsWithTheFont();
    void compactDialogStaysWithinASmallScreenAsItGrows();
    void shortcutsOpenTallEnoughToShowTheirList_data();
    void shortcutsOpenTallEnoughToShowTheirList();
    void breakableTextKeepsNamesAndErrorCodesWhole();
    void lastFmPageFollowsTheBuildAndTheAccount();
    void lastFmButtonsHaveGlyphsAtTheDialogsSize_data();
    void lastFmButtonsHaveGlyphsAtTheDialogsSize();
    void aboutDialogsLayOutTheirPages_data();
    void aboutDialogsLayOutTheirPages();
    void aboutsPageInsetFollowsTheFont_data();
    void aboutsPageInsetFollowsTheFont();
    void recentIssuesLayOutTheirRows();
    void recentIssuesHeaderFollowsALargeFont();
    void recentIssuesAreAsWideAsTheyNeed_data();
    void recentIssuesAreAsWideAsTheyNeed();
    void recentIssuesDiagnosticsCaptionIsOnTheTextColumn_data();
    void recentIssuesDiagnosticsCaptionIsOnTheTextColumn();
    void libraryFolderMenuGivesEachItemItsOwnGlyph();
    void configureMakesListsAndMenusAsTheyFirstOpen();
    void configureListsAreAsWideAsTheirBoxes_data();
    void configureListsAreAsWideAsTheirBoxes();
    void visualizationStretchSaysWhatItFills();
    void diagnosticsCopiesAreNamedByTheirPaths();
    void recentIssuesActionsShowTheFileOrOpenTheSettings();
    void recentIssuesClearAllDiagnosticsAndKeyboard();
    void recentIssuesOpenWithTheirFocusShown();
    void diagnosticsActionsShareOneRow_data();
    void diagnosticsActionsShareOneRow();
    void diagnosticsOpensWithinThreeQuartersOfTheScreenAt24pt();
    void diagnosticsLogFrameShowsFocusOnlyForTheKeyboard();
    void deletingTheLogPointsBugReportsAtTheCopyWithoutPaths();
    void recentIssuesAreSeenWhenThePopupCloses();
    void thePanesEndsEarlyLinkOpensItsIssue();
    void recentIssuesFollowAQueueReplacedWithOneOfTheSameLength();
    void theQueuesPathIndexFollowsEveryEdit();
    void recentIssuesLookUpALargeQueueAtTheSameCost();
    void editTagsShowsItsFilesAndEdits();
    void editTagsClosesAndReloadsWhileItsRowsAreStillBeingMade();
    void editTagsIsAWindowOfItsOwnThatAsksBeforeClosing();
    void editTagsColumnsFitTheDefaultWindowAndFollowTheFont();
    void editTagsOpensAtItsFittedWidthFromANarrowWindow_data();
    void editTagsOpensAtItsFittedWidthFromANarrowWindow();
    void editTagsLoadShowsInTheStatusBar_data();
    void editTagsLoadShowsInTheStatusBar();
    void editTagsOpensAtTheSizeOfItsBatch_data();
    void editTagsOpensAtTheSizeOfItsBatch();
    void editTagsShowsANumbersChangeInItsRows();
    void editTagsShowsTheTotalsInTheNumbersRows_data();
    void editTagsShowsTheTotalsInTheNumbersRows();
    void editTagsShowsTheNumbersAsTheirFilesHoldThem_data();
    void editTagsShowsTheNumbersAsTheirFilesHoldThem();
    void editTagsHeaderRevertsAChangedTotal();
    void editTagsFileColumnsGiveWayBeforeTheTags();
    void editTagsColumnsHoldTheirValuesBeforeTheTableScrolls_data();
    void editTagsColumnsHoldTheirValuesBeforeTheTableScrolls();
    void editTagsMeasuresABoundedNumberOfRows();
    void editTagsFileNameElidesWithinANarrowView();
    void editTagsTabsFromFieldToField();
    void editTagsRevertsWorkFromTheKeyboard();
    void editTagsKeepsWhatIdentifiesARowInView_data();
    void editTagsKeepsWhatIdentifiesARowInView();
    void editTagsGoesByOneName();
    void editTagsKeepsItsRulesAtALargeFont();
    void editTagsOutlinesOnlyTheFieldWithTheKeyboard();
    void editTagsTitlesCanBeCheckedBeforeSaving_data();
    void editTagsTitlesCanBeCheckedBeforeSaving();
    void editTagsShowsEachChangeWhole_data();
    void editTagsShowsEachChangeWhole();
    void editTagsWrapsChangesOfOnlyTheRowsInView();
    void editTagsGivesTheTagsRoomToTitleAndFileName_data();
    void editTagsGivesTheTagsRoomToTitleAndFileName();
    void editTagsGivesTheTableRoomAtLargeFonts_data();
    void editTagsGivesTheTableRoomAtLargeFonts();
    void editTagsFileNameWrapsBeforeItIsCut_data();
    void editTagsFileNameWrapsBeforeItIsCut();
    void editTagsFileNameKeepsItsEndAtLargeFonts_data();
    void editTagsFileNameKeepsItsEndAtLargeFonts();
    void editTagsDownBarStartsUnderTheHeader_data();
    void editTagsDownBarStartsUnderTheHeader();
    void editTagsRowsLeaveTheDownBarItsLane();
    void editTagsSelectedRowsKeepTheirBoundaries_data();
    void editTagsSelectedRowsKeepTheirBoundaries();
    void editTagsKeysShowTheLastRowWhole_data();
    void editTagsKeysShowTheLastRowWhole();
    void editTagsSetsChangedValuesInDemiBold_data();
    void editTagsSetsChangedValuesInDemiBold();
    void editTagsSetsTypedValuesInDemiBold_data();
    void editTagsSetsTypedValuesInDemiBold();
    void editTagsToolsButtonHasAGlyph_data();
    void editTagsToolsButtonHasAGlyph();
    void editTagsFolderKeepsItsEnd_data();
    void editTagsFolderKeepsItsEnd();
    void editTagsFolderShowsItsWholeName_data();
    void editTagsFolderShowsItsWholeName();
    void editTagsPinsWhatIdentifiesARowAsItScrolls_data();
    void editTagsPinsWhatIdentifiesARowAsItScrolls();
    void editTagsRowsEndAtTheDownBarAsTheTableScrolls_data();
    void editTagsRowsEndAtTheDownBarAsTheTableScrolls();
    void editTagsRowsKeepTheirContentInsideAsTheTableScrolls_data();
    void editTagsRowsKeepTheirContentInsideAsTheTableScrolls();
    void editTagsTitleMeetsTheEdgeUnderAWideScrollBar();
    void editTagsShowsAChangedDiscBesideTheTitles_data();
    void editTagsShowsAChangedDiscBesideTheTitles();
    void editTagsKeepsDiscInViewWhereTheRoomAllows();
    void editTagsDetailsHasAGlyphAsItsPeers_data();
    void editTagsDetailsHasAGlyphAsItsPeers();
    void editTagsDetailsFollowsItsFailure_data();
    void editTagsDetailsFollowsItsFailure();
    void editTagsSummaryNamesTheChangedFields_data();
    void editTagsSummaryNamesTheChangedFields();
    void editTagsTrackColumnSaysWhatItNumbers_data();
    void editTagsTrackColumnSaysWhatItNumbers();
    void editTagsMarksAFailedRowBesideItsName_data();
    void editTagsMarksAFailedRowBesideItsName();
    void editTagsNumberRevertFollowsItsHeader_data();
    void editTagsNumberRevertFollowsItsHeader();
    void editTagsWordsItsWarningsAlike();
    void renameFilesOpensNoWiderThanEditTags_data();
    void renameFilesOpensNoWiderThanEditTags();
    void renameFilesKeepsABatchsRowsApart_data();
    void renameFilesKeepsABatchsRowsApart();
    void autoNumberGroupsStandApartAtAnyFont_data();
    void autoNumberGroupsStandApartAtAnyFont();
    void autoNumberTotalsSayWhichTheyWrite();
    void editTagsRevertToolTipsStandAboveTheirGlyphs_data();
    void editTagsRevertToolTipsStandAboveTheirGlyphs();
    void dialogsShareOneLook();
    void dialogsHoldTheirContentsWithALargeFont();
    void dialogsScaleWithKdesFont_data();
    void dialogsScaleWithKdesFont();
    void autoNumberCheckBoxesStartOnTheFieldsEdge_data();
    void autoNumberCheckBoxesStartOnTheFieldsEdge();
    void dialogListNumbersReadAsDrawn();
    void recentIssuesMarkSeverityByShapeAndColour();
private:
    // The checks that the tests above run in turn in one window; each says
    // what it checks where it is defined.
    void checkConfigurePageList(QQuickWindow *window);
    void checkConfigurePageIcons(QQuickWindow *window, qreal pointSize);
    void checkConfigureListRowsAreAlike(QQuickWindow *window);
    void checkConfigureHelpTextAndSliderRange(QQuickWindow *window);
    void checkConfigureGroupsItsSettingsOnFourPages(QQuickWindow *window);
    void checkConfigureLabelsEndAtOnePlaceOnEveryPage(QQuickWindow *window);
    void checkConfigureFitsItsPagesAtAnyWidth(QQuickWindow *window);
    void checkLibraryFoldersAreAFramedListWithNoSelectionAtFirst(QQuickWindow *window);
    void checkLibraryFolderListIsThreeRowsTallAtLeast(QQuickWindow *window, int folders);
    void checkLibraryFolderPathsShareOneColumn(QQuickWindow *window, qreal pointSize);
    void checkLibraryFoldersLabelSitsOnTheFirstFoldersBaseline(QQuickWindow *window, int folders);
    void checkLibraryFoldersActOnTheSelectedFolderAtOnce(QQuickWindow *window);
    void checkLibraryFolderMenuOpensOnItsFolder(QQuickWindow *window);
    void checkReadOnlyPathsAreMiddleElidedLabelsWithATooltip(QQuickWindow *window);
    void checkQuitFailureBreaksItsPathOnlyBetweenFolders(QQuickWindow *window, qreal pointSize, const QString &message);
    void checkLibraryFolderNameDialogShowsItsPath(QQuickWindow *window, qreal pointSize);
    void checkCompactDialogsKeepTheirMeasure(QQuickWindow *window, qreal pointSize);
    void checkAutoNumberIsOneFormInReadingOrder(DialogsWindow &main);
    void checkLastFmScrobblingNeedsABuildWithLastFm(QQuickWindow *window);
    void checkLastFmPageShowsOnlyTheButtonsThatApply(QQuickWindow *window);
    void checkLastFmAccountIsAGroupApart(QQuickWindow *window, bool connected);
    void checkLastFmStatusCountsDroppedScrobbles(QQuickWindow *window);
    void checkAboutShowsTheIconVersionTabsAndCopiesTheVersion(QQuickWindow *window);
    void checkAboutKdeHasAboutsHeadingAndPage(QQuickWindow *window, qreal pointSize);
    void checkAboutPagesSitOnAFrameJoinedToTheTabs(QQuickWindow *window);
    void checkAboutFrameEndsTheInsetAboveTheButtons(QQuickWindow *window);
    void checkAboutPagesNeverRunUnderTheButtons(QQuickWindow *window);
    void checkRecentIssuesIsAPopupAboveTheStatusBar(QQuickWindow *window);
    void checkRecentIssuesLinkPressShowsAtOnce(QQuickWindow *window);
    void checkRecentIssuesRowsSplitTheMessageAndOfferOneAction(QQuickWindow *window);
    void checkRecentIssuesHeaderHoldsItsTitle(QQuickWindow *window);
    void checkRecentIssuesActionsAreInTheTextFont(QQuickWindow *window);
    void checkEditTagsTableHeaderUsesTheQueuesHeaderStyle(DialogsWindow &main);
    void checkEditTagsToolsMenuHoldsTheToolsAndCaseChanges(DialogsWindow &main);
    void checkEditTagsMultipleValuesPlaceholderReads(DialogsWindow &main);
    void checkEditTagsMarksAChangedFieldAndColumnAndReverts(DialogsWindow &main);
    void checkEditTagsColumnRevertIsClickedOnceTheHeaderIsLaidOut(DialogsWindow &main);
    void checkEditTagsNumberPairsShowMultipleValuesWhole(DialogsWindow &main, qreal pointSize);
    void checkEditTagsStatusSaysWhatFailedWhole(DialogsWindow &main, qreal pointSize);
    void checkDialogsUseOneCharacterEllipsesAndNoTextGlyphs(QQuickWindow *window);
    void checkDialogsPutTheirButtonsInKdesOrder(QQuickWindow *window);
    void checkDialogsPutTheirButtonsOnTheContentInset(QQuickWindow *window, qreal pointSize);
    void checkDialogButtonGlyphsFollowTheFont(QQuickWindow *window, qreal pointSize);
    void checkDialogsShareOneHeadingStyle(QQuickWindow *window);
    void checkDialogsHoldTheirContents(DialogsWindow &main);
    void checkDialogGlyphsAndMeasuresFollowTheFont(DialogsWindow &main, qreal pointSize);
};

void UiDialogsTest::initTestCase() {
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

void UiDialogsTest::init() {
    clearCapturedMessages();
}

void UiDialogsTest::cleanup() {
    dropCapturedMessages(offscreenSizeHintsWarning());
    const QString messages = takeCapturedMessagesText();
    QVERIFY2(messages.isEmpty(), qPrintable(messages));
}

void UiDialogsTest::cleanupTestCase() {
    stopCapturingMessages();
}

void UiDialogsTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

namespace {

// A track's details, as the backend writes them.
QByteArray trackPropertiesJson() {
    return QByteArrayLiteral(R"j({"kind":"track","path":"/fixture/music/Song.flac","fileName":"Song.flac",)j"
                             R"j("folder":"/fixture/music","failure":null,"sizeBytes":4404019,)j"
                             R"j("modifiedSecs":1700000000,"format":"FLAC","durationSecs":205.4,)j"
                             R"j("sampleRateHz":44100,"bitDepth":16,"channels":2,"bitrateKbps":900,)j"
                             R"j("tags":{"title":"Song","artist":"Someone","album":"Record","albumArtist":"",)j"
                             R"j("genre":"Jazz","composer":"","comment":"","year":2001,"trackNumber":3,)j"
                             R"j("trackTotal":9,"discNumber":null,"discTotal":null},)j"
                             R"j("replayGain":{"trackGain":-6.5,"trackPeak":0.988,"albumGain":null,"albumPeak":null},)j"
                             R"j("embeddedPictures":1,"inLibrary":true,"libraryFolder":"/fixture/music",)j"
                             R"j("libraryError":null})j");
}

QVariantMap trackRequest(const QString &path) {
    return {{QStringLiteral("subject"), QStringLiteral("track")},
            {QStringLiteral("title"), QString()},
            {QStringLiteral("items"),
             QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("track")}, {QStringLiteral("path"), path}}}}};
}

// Answers every Properties request with `json`.
void answerProperties(DialogsWindow &main, const QByteArray &json) {
    main.properties.m_execute = [json](const QByteArray &, const PropertiesController::CancelFlag &) { return json; };
}

// Opens Properties for `request` as the menus do, and waits for its answer.
QObject *openProperties(DialogsWindow &main, const QVariantMap &request) {
    QObject *dialog = object(main.window, QStringLiteral("propertiesDialog"));
    if (dialog == nullptr
        || !QMetaObject::invokeMethod(main.window, "openProperties", Q_ARG(QVariant, QVariant(request)))
        || !waitForDialogWindow(dialog)
        || !QTest::qWaitFor([&]() { return !main.properties.loading() && !main.properties.kind().isEmpty(); })) {
        return nullptr;
    }
    return dialog;
}

QStringList sectionIds(QObject *dialog) {
    QStringList ids;
    for (const QVariant &section : dialog->property("sections").toList()) {
        ids << section.toMap().value(QStringLiteral("id")).toString();
    }
    return ids;
}

// The values of the rows `rowId` of the section `sectionId`, as shown.
QStringList rowValues(QObject *dialog, const QString &sectionId, const QString &rowId) {
    QStringList values;
    for (const QVariant &section : dialog->property("sections").toList()) {
        const QVariantMap map = section.toMap();
        if (map.value(QStringLiteral("id")).toString() != sectionId) {
            continue;
        }
        for (const QVariant &row : map.value(QStringLiteral("rows")).toList()) {
            if (row.toMap().value(QStringLiteral("id")).toString() == rowId) {
                values << row.toMap().value(QStringLiteral("value")).toString();
            }
        }
    }
    return values;
}

QString rowValue(QObject *dialog, const QString &sectionId, const QString &rowId) {
    return rowValues(dialog, sectionId, rowId).value(0);
}

QString rowLabel(QObject *dialog, const QString &sectionId, const QString &rowId, int index = 0) {
    for (const QVariant &section : dialog->property("sections").toList()) {
        const QVariantMap map = section.toMap();
        if (map.value(QStringLiteral("id")).toString() != sectionId) {
            continue;
        }
        int seen = 0;
        for (const QVariant &row : map.value(QStringLiteral("rows")).toList()) {
            if (row.toMap().value(QStringLiteral("id")).toString() == rowId && seen++ == index) {
                return row.toMap().value(QStringLiteral("label")).toString();
            }
        }
    }
    return {};
}

bool closeProperties(DialogsWindow &main) {
    QObject *dialog = object(main.window, QStringLiteral("propertiesDialog"));
    return dialog != nullptr && reject(dialog) && main.properties.kind().isEmpty();
}

} // namespace

// A track's Properties: its file, with Open Containing Folder, its audio,
// tags, ReplayGain and embedded art, and whether the library and the queue
// have it, by the queue's rows, which follow the queue.
void UiDialogsTest::propertiesShowsATracksFileAudioTagsAndPlace() {
    // The queue, with the track on its 3rd and 17th rows; it outlives the
    // window that follows it.
    QueueRowsModel queue;
    QVector<QueueRowData> rows;
    for (int i = 0; i < 18; ++i) {
        QueueRowData row;
        row.title = QStringLiteral("Row %1").arg(i + 1);
        row.path = i == 2 || i == 16 ? QStringLiteral("/fixture/music/Song.flac")
                                     : QStringLiteral("/fixture/music/%1.flac").arg(i);
        rows.push_back(row);
    }
    QVERIFY(queue.setRows(rows));
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    answerProperties(main, trackPropertiesJson());
    main.properties.watchQueue(&queue);
    QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")));
    QVERIFY(dialog != nullptr);

    QCOMPARE(windowOf(dialog)->title(), QStringLiteral("Properties for Song"));
    QCOMPARE(sectionIds(dialog), (QStringList{QStringLiteral("file"), QStringLiteral("audio"), QStringLiteral("tags"),
                                              QStringLiteral("replayGain"), QStringLiteral("art"),
                                              QStringLiteral("library")}));
    QCOMPARE(rowValue(dialog, QStringLiteral("file"), QStringLiteral("path")), QStringLiteral("/fixture/music/Song.flac"));
    // In the locale's figures.
    const QLocale locale;
    QCOMPARE(rowValue(dialog, QStringLiteral("file"), QStringLiteral("size")),
             QStringLiteral("%1 (%2 bytes)")
                 .arg(locale.formattedDataSize(4404019, 1, QLocale::DataSizeIecFormat), locale.toString(4404019)));
    QVERIFY(locale.formattedDataSize(4404019, 1, QLocale::DataSizeIecFormat).endsWith(QStringLiteral("MiB")));
    QVERIFY(!rowValue(dialog, QStringLiteral("file"), QStringLiteral("modified")).isEmpty());
    QCOMPARE(rowValue(dialog, QStringLiteral("audio"), QStringLiteral("format")), QStringLiteral("FLAC"));
    QCOMPARE(rowValue(dialog, QStringLiteral("audio"), QStringLiteral("length")), QStringLiteral("3:25"));
    QCOMPARE(rowValue(dialog, QStringLiteral("audio"), QStringLiteral("sampleRate")),
             QStringLiteral("%1 kHz").arg(locale.toString(44.1, 'f', 1)));
    QCOMPARE(rowValue(dialog, QStringLiteral("audio"), QStringLiteral("bitDepth")), QStringLiteral("16-bit"));
    QCOMPARE(rowValue(dialog, QStringLiteral("audio"), QStringLiteral("channels")), QStringLiteral("Stereo"));
    QCOMPARE(rowValue(dialog, QStringLiteral("audio"), QStringLiteral("bitrate")), QStringLiteral("900 kbps"));
    QCOMPARE(rowValue(dialog, QStringLiteral("tags"), QStringLiteral("title")), QStringLiteral("Song"));
    QCOMPARE(rowValue(dialog, QStringLiteral("tags"), QStringLiteral("trackNumber")), QStringLiteral("3 of 9"));
    // Tags the file lacks are left out.
    QVERIFY(rowValues(dialog, QStringLiteral("tags"), QStringLiteral("composer")).isEmpty());
    QCOMPARE(rowValue(dialog, QStringLiteral("replayGain"), QStringLiteral("trackGain")),
             QStringLiteral("−%1 dB").arg(locale.toString(6.5, 'f', 1)));
    QCOMPARE(rowValue(dialog, QStringLiteral("replayGain"), QStringLiteral("trackPeak")), locale.toString(0.988, 'f', 6));
    QVERIFY(rowValues(dialog, QStringLiteral("replayGain"), QStringLiteral("albumGain")).isEmpty());
    QCOMPARE(rowValue(dialog, QStringLiteral("art"), QStringLiteral("embeddedArt")), QStringLiteral("1"));
    QCOMPARE(rowLabel(dialog, QStringLiteral("art"), QStringLiteral("embeddedArt")), QStringLiteral("Pictures:"));
    // The library folder it is in, as a path under its own label.
    QCOMPARE(rowValue(dialog, QStringLiteral("library"), QStringLiteral("inLibrary")), QStringLiteral("/fixture/music"));
    QCOMPARE(rowLabel(dialog, QStringLiteral("library"), QStringLiteral("inLibrary")), QStringLiteral("Library folder:"));
    QCOMPARE(rowValue(dialog, QStringLiteral("library"), QStringLiteral("queueRows")), QStringLiteral("Rows 3, 17"));

    // The rows show, the sections' titles are headings, and Open Containing
    // Folder shows; no error shows.
    QQuickWindow *dialogWindow = windowOf(dialog);
    QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesSection_replayGain")) != nullptr);
    QQuickItem *libraryRow = visibleNamed(dialogWindow, QStringLiteral("propertiesRow_inLibrary"));
    QVERIFY(libraryRow != nullptr);
    QQuickItem *libraryPath = itemsNamed(libraryRow, QStringLiteral("propertiesPath")).value(0);
    QVERIFY2(libraryPath != nullptr && libraryPath->isVisible(), "the library folder shows as a path, as Location");
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesOpenFolderButton")) != nullptr);
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesFailure")) == nullptr);
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesLoading")) == nullptr);
    QQuickItem *heading = visibleNamed(dialogWindow, QStringLiteral("propertiesSectionTitle"));
    QVERIFY(heading != nullptr);
    QAccessibleInterface *headingInterface = QAccessible::queryAccessibleInterface(heading);
    QVERIFY(headingInterface != nullptr);
    QCOMPARE(headingInterface->role(), QAccessible::Heading);
    QCOMPARE(headingInterface->text(QAccessible::Name), QStringLiteral("File"));

    // The queue's rows follow the queue: a move, which keeps its length,
    // a removal, and a new queue.
    QVERIFY(queue.moveRow(2, 0));
    QTRY_COMPARE(rowValue(dialog, QStringLiteral("library"), QStringLiteral("queueRows")), QStringLiteral("Rows 1, 17"));
    QVERIFY(queue.removeRowsAt(16, 1));
    QTRY_COMPARE(rowValue(dialog, QStringLiteral("library"), QStringLiteral("queueRows")), QStringLiteral("Row 1"));
    // Edits in one turn of the event loop, as of one queue update, read the
    // rows once, after them all.
    QSignalSpy rowsRead(&main.properties, &PropertiesController::queueRowsChanged);
    QVERIFY(queue.moveRow(0, 5));
    QVERIFY(queue.moveRow(5, 1));
    QVERIFY(queue.moveRow(1, 3));
    QTRY_COMPARE(rowValue(dialog, QStringLiteral("library"), QStringLiteral("queueRows")), QStringLiteral("Row 4"));
    QCOMPARE(rowsRead.count(), 1);
    QVERIFY(queue.setRows({}));
    QTRY_COMPARE(rowValue(dialog, QStringLiteral("library"), QStringLiteral("queueRows")), QStringLiteral("Not in the queue"));
    QVERIFY(closeProperties(main));
}

// A file that could not be read shows its path and why, in the system's
// words too, and what is known without reading it.
void UiDialogsTest::propertiesSaysWhyAFileCouldNotBeRead() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    answerProperties(main, QByteArrayLiteral(
        R"j({"kind":"track","path":"/fixture/music/gone.flac","fileName":"gone.flac","folder":"/fixture/music",)j"
        R"j("failure":{"reason":"missing","detail":"No such file or directory (os error 2)"},"sizeBytes":null,)j"
        R"j("modifiedSecs":null,"format":"","durationSecs":null,"tags":{},"replayGain":{},"embeddedPictures":0,)j"
        R"j("inLibrary":false,"libraryFolder":null,"libraryError":null})j"));
    QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/gone.flac")));
    QVERIFY(dialog != nullptr);

    QCOMPARE(windowOf(dialog)->title(), QStringLiteral("Properties for gone.flac"));
    QCOMPARE(sectionIds(dialog), (QStringList{QStringLiteral("file"), QStringLiteral("library")}));
    QCOMPARE(rowValue(dialog, QStringLiteral("file"), QStringLiteral("path")), QStringLiteral("/fixture/music/gone.flac"));
    QCOMPARE(rowValue(dialog, QStringLiteral("library"), QStringLiteral("inLibrary")), QStringLiteral("Not in the library"));
    QCOMPARE(rowLabel(dialog, QStringLiteral("library"), QStringLiteral("inLibrary")), QStringLiteral("Library:"));
    QQuickItem *failure = nullptr;
    QTRY_VERIFY((failure = visibleNamed(windowOf(dialog), QStringLiteral("propertiesFailure"))) != nullptr);
    QCOMPARE(failure->property("message").toString(),
             QStringLiteral("The file does not exist.\nNo such file or directory (os error 2)"));
    QVERIFY(closeProperties(main));

    // A library that could not be read says so.
    answerProperties(main, QByteArrayLiteral(R"j({"kind":"error","error":"could not open the library: busy"})j"));
    dialog = openProperties(main, {{QStringLiteral("subject"), QStringLiteral("library")},
                                   {QStringLiteral("items"),
                                    QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("library")}}}}});
    QVERIFY(dialog != nullptr);
    QVERIFY(sectionIds(dialog).isEmpty());
    QTRY_VERIFY((failure = visibleNamed(windowOf(dialog), QStringLiteral("propertiesFailure"))) != nullptr);
    QCOMPARE(failure->property("message").toString(),
             QStringLiteral("The details couldn\u2019t be read.\ncould not open the library: busy"));
    QVERIFY(closeProperties(main));

    // So does a read that answered nothing.
    answerProperties(main, QByteArray());
    QVERIFY((dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/x.flac")))) != nullptr);
    QCOMPARE(main.properties.kind(), QStringLiteral("error"));
    QTRY_VERIFY((failure = visibleNamed(windowOf(dialog), QStringLiteral("propertiesFailure"))) != nullptr);
    QCOMPARE(failure->property("message").toString(), QStringLiteral("The details couldn\u2019t be read."));
    QVERIFY(closeProperties(main));
}

// Properties writes every figure with the locale's decimal separator: in
// a decimal-comma locale a peak showed "0,988000" under a gain's "−6.5 dB"
// and beside a sample rate's "44.1 kHz". The main window's readouts, the
// status bar's among them, keep the dot of the meters' and the waveform's.
void UiDialogsTest::propertiesWritesEveryFigureWithTheLocalesSeparator() {
    const QLocale given;
    QLocale::setDefault(QLocale(QLocale::Finnish, QLocale::Finland));
    const auto restore = qScopeGuard([given] { QLocale::setDefault(given); });
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QByteArray track = trackPropertiesJson();
    track.replace(R"("albumGain":null,"albumPeak":null)", R"("albumGain":5,"albumPeak":0.5)");
    answerProperties(main, track);
    QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")));
    QVERIFY(dialog != nullptr);
    QCOMPARE(rowValue(dialog, QStringLiteral("audio"), QStringLiteral("sampleRate")), QStringLiteral("44,1 kHz"));
    QCOMPARE(rowValue(dialog, QStringLiteral("replayGain"), QStringLiteral("trackGain")), QStringLiteral("−6,5 dB"));
    QCOMPARE(rowValue(dialog, QStringLiteral("replayGain"), QStringLiteral("trackPeak")), QStringLiteral("0,988000"));
    QCOMPARE(rowValue(dialog, QStringLiteral("replayGain"), QStringLiteral("albumGain")), QStringLiteral("+5,0 dB"));
    QCOMPARE(rowValue(dialog, QStringLiteral("replayGain"), QStringLiteral("albumPeak")), QStringLiteral("0,500000"));
    QVERIFY(closeProperties(main));

    // An album's formats too.
    answerProperties(main, QByteArrayLiteral(
        R"j({"kind":"set","trackCount":2,"artistCount":1,"albumCount":1,"durationSecs":150,"tracksWithoutDuration":0,)j"
        R"j("sizeBytes":6000,"outsideLibrary":0,"folders":["/fixture/music/A/One"],"folderCount":1,)j"
        R"j("firstYear":null,"lastYear":null,"unreadable":[],"unreadableCount":0,"roots":[],"tracksWithAlbumGain":2,)j"
        R"j("formats":[{"format":"FLAC","sampleRateHz":44100,"bitDepth":16,"tracks":2}]})j"));
    QVariantMap album{{QStringLiteral("subject"), QStringLiteral("album")}, {QStringLiteral("title"), QStringLiteral("One")},
                      {QStringLiteral("items"),
                       QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("row")}, {QStringLiteral("key"), QStringLiteral("0")}}}}};
    QVERIFY((dialog = openProperties(main, album)) != nullptr);
    QCOMPARE(rowValues(dialog, QStringLiteral("formats"), QStringLiteral("format")),
             QStringList{QStringLiteral("FLAC, 16-bit, 44,1 kHz")});
    QVERIFY(closeProperties(main));

    // Without a locale, as the status bar and Configure ask, the dot.
    QQmlComponent component(&main.engine);
    component.setData(QByteArrayLiteral(
        "import QtQml\n"
        "import \"FormatUtils.js\" as FormatUtils\n"
        "QtObject {\n"
        "    property string gain: FormatUtils.formatGainDb(-6.5)\n"
        "    property string rate: FormatUtils.formatSampleRateText(44100)\n"
        "}\n"), QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/logic/FormatUtilsTest.qml")));
    std::unique_ptr<QObject> helper(component.create());
    QVERIFY2(helper != nullptr, qPrintable(component.errorString()));
    QCOMPARE(helper->property("gain").toString(), QStringLiteral("−6.5 dB"));
    QCOMPARE(helper->property("rate").toString(), QStringLiteral("44.1 kHz"));
}

// What a file lacks, its tags, its ReplayGain tags or pictures, is said in
// one way, in a sentence under its section's heading, from the heading's
// edge, in the labels' quieter ink: not in the values' column behind an
// empty label, in the values' ink.
void UiDialogsTest::propertiesSaysWhatAFileLacksUnderItsHeading() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    answerProperties(main, QByteArrayLiteral(
        R"j({"kind":"track","path":"/fixture/music/bare.flac","fileName":"bare.flac","folder":"/fixture/music",)j"
        R"j("failure":null,"sizeBytes":1000,"modifiedSecs":1700000000,"format":"FLAC","durationSecs":10,)j"
        R"j("sampleRateHz":44100,"bitDepth":16,"channels":2,"bitrateKbps":900,"tags":{},)j"
        R"j("replayGain":{"trackGain":null,"trackPeak":null,"albumGain":null,"albumPeak":null},)j"
        R"j("embeddedPictures":0,"inLibrary":false,"libraryFolder":null,"libraryError":null})j"));
    QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/bare.flac")));
    QVERIFY(dialog != nullptr);
    QCOMPARE(rowValue(dialog, QStringLiteral("tags"), QStringLiteral("noTags")), QStringLiteral("The file has no tags."));
    QCOMPARE(rowValue(dialog, QStringLiteral("replayGain"), QStringLiteral("noReplayGain")),
             QStringLiteral("The file has no ReplayGain tags."));
    QCOMPARE(rowValue(dialog, QStringLiteral("art"), QStringLiteral("noEmbeddedArt")),
             QStringLiteral("The file has no pictures."));

    QQuickWindow *dialogWindow = windowOf(dialog);
    const QColor quiet = tokenOf(main.window, "textSecondary");
    for (const QString &id : {QStringLiteral("tags"), QStringLiteral("replayGain"), QStringLiteral("art")}) {
        QQuickItem *section = nullptr;
        QTRY_VERIFY2((section = visibleNamed(dialogWindow, QStringLiteral("propertiesSection_") + id)) != nullptr
                         && !layoutPendingUnder(section),
                     qPrintable(id));
        QQuickItem *heading = itemsNamed(section, QStringLiteral("propertiesSectionTitle")).value(0);
        QList<QQuickItem *> values;
        for (QQuickItem *value : itemsNamed(section, QStringLiteral("propertiesRowValue"))) {
            if (value->isVisible()) {
                values << value;
            }
        }
        QVERIFY2(heading != nullptr && values.size() == 1, qPrintable(id));
        QQuickItem *note = values.constFirst();
        const QString where = QStringLiteral("%1: the sentence at %2, the heading at %3")
                                  .arg(id).arg(sceneRect(note).left()).arg(sceneRect(heading).left());
        QVERIFY2(qAbs(sceneRect(note).left() - sceneRect(heading).left()) <= 0.5, qPrintable(where));
        QVERIFY2(sceneRect(note).top() >= sceneRect(heading).bottom(), qPrintable(where));
        QCOMPARE(note->property("color").value<QColor>().rgba(), quiet.rgba());
        for (QQuickItem *label : itemsNamed(section, QStringLiteral("propertiesRowLabel"))) {
            QVERIFY2(!label->isVisible(), qPrintable(id));
        }
    }
    QVERIFY(closeProperties(main));
}

// The summaries of an album, an artist, a library folder, the whole library
// and several selected items: their contents and totals; an album's
// formats, its album gains and the files that could not be read; a
// folder's last scan, and each folder's for the whole library.
void UiDialogsTest::propertiesSumsUpEachKindOfSet() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    const auto request = [](const QString &subject, const QString &title, int items) {
        QVariantList list;
        for (int i = 0; i < items; ++i) {
            list << QVariantMap{{QStringLiteral("kind"), QStringLiteral("row")}, {QStringLiteral("key"), QString::number(i)}};
        }
        return QVariantMap{{QStringLiteral("subject"), subject}, {QStringLiteral("title"), title},
                           {QStringLiteral("items"), list}};
    };
    const QByteArray totals = QByteArrayLiteral(
        R"j("trackCount":3,"artistCount":2,"albumCount":2,"durationSecs":150,"tracksWithoutDuration":1,)j"
        R"j("sizeBytes":6000,"outsideLibrary":0,"folders":["/fixture/music/A/One"],"folderCount":1,)j"
        R"j("firstYear":1999,"lastYear":2001,"unreadable":[],"unreadableCount":0)j");

    answerProperties(main, QByteArrayLiteral(R"j({"kind":"set",)j") + totals + QByteArrayLiteral(
        R"j(,"formats":[{"format":"FLAC","sampleRateHz":44100,"bitDepth":16,"tracks":2},)j"
        R"j({"format":"WAV","sampleRateHz":1000,"bitDepth":16,"tracks":1}],"tracksWithAlbumGain":2,"roots":[],)j"
        R"j("unreadable":[{"path":"/fixture/music/A/One/x.flac","reason":"unreadable","detail":"bad"}],)j"
        R"j("unreadableCount":1})j"));
    QObject *dialog = openProperties(main, request(QStringLiteral("album"), QStringLiteral("One"), 1));
    QVERIFY(dialog != nullptr);
    QCOMPARE(windowOf(dialog)->title(), QStringLiteral("Properties for One"));
    QCOMPARE(sectionIds(dialog), (QStringList{QStringLiteral("contents"), QStringLiteral("totals"),
                                              QStringLiteral("formats"), QStringLiteral("unreadable")}));
    QCOMPARE(rowValue(dialog, QStringLiteral("contents"), QStringLiteral("folder")), QStringLiteral("/fixture/music/A/One"));
    QCOMPARE(rowValue(dialog, QStringLiteral("contents"), QStringLiteral("tracks")), QStringLiteral("3"));
    // An album's artists and albums go without saying.
    QVERIFY(rowValues(dialog, QStringLiteral("contents"), QStringLiteral("artists")).isEmpty());
    QCOMPARE(rowValue(dialog, QStringLiteral("contents"), QStringLiteral("years")), QStringLiteral("1999–2001"));
    // A span is of years.
    QCOMPARE(rowLabel(dialog, QStringLiteral("contents"), QStringLiteral("years")), QStringLiteral("Years:"));
    QCOMPARE(rowValue(dialog, QStringLiteral("totals"), QStringLiteral("length")),
             QStringLiteral("2:30 (1 track of unknown length)"));
    QCOMPARE(rowValue(dialog, QStringLiteral("totals"), QStringLiteral("size")),
             QLocale().formattedDataSize(6000, 1, QLocale::DataSizeIecFormat));
    // Each format a list with one separator, and its tracks beside the
    // other format's.
    QCOMPARE(rowValues(dialog, QStringLiteral("formats"), QStringLiteral("format")),
             (QStringList{QStringLiteral("FLAC, 16-bit, %1 kHz (2 tracks)").arg(QLocale().toString(44.1, 'f', 1)),
                          QStringLiteral("WAV, 16-bit, 1 kHz (1 track)")}));
    QCOMPARE(rowLabel(dialog, QStringLiteral("formats"), QStringLiteral("format")), QStringLiteral("Formats:"));
    // A count of the tracks read that have one in their tags, which it
    // says ("0 of 3 tracks" under "Album gain:" read as a gain of 0): the
    // one that could not be read may have one.
    QCOMPARE(rowValue(dialog, QStringLiteral("formats"), QStringLiteral("albumGain")),
             QStringLiteral("2 of 3 readable tracks tagged"));
    QCOMPARE(rowValue(dialog, QStringLiteral("unreadable"), QStringLiteral("unreadable")),
             QStringLiteral("/fixture/music/A/One/x.flac"));
    QVERIFY(closeProperties(main));

    // An album none of whose files could be read, as the backend sends it,
    // with no formats: no Files heading over nothing, but the files it
    // could not read (#931).
    QByteArray noneRead = totals;
    noneRead.replace("\"trackCount\":3", "\"trackCount\":2")
        .replace(R"j("unreadable":[],"unreadableCount":0)j",
                 R"j("unreadable":[{"path":"/fixture/music/A/One/x.flac","reason":"unreadable","detail":"bad"},)j"
                 R"j({"path":"/fixture/music/A/One/y.flac","reason":"missing","detail":""}],"unreadableCount":2)j");
    answerProperties(main, QByteArrayLiteral(R"j({"kind":"set",)j") + noneRead
                               + QByteArrayLiteral(R"j(,"formats":[],"tracksWithAlbumGain":0,"roots":[]})j"));
    QVERIFY((dialog = openProperties(main, request(QStringLiteral("album"), QStringLiteral("One"), 1))) != nullptr);
    QCOMPARE(sectionIds(dialog), (QStringList{QStringLiteral("contents"), QStringLiteral("totals"),
                                              QStringLiteral("unreadable")}));
    QCOMPARE(rowValues(dialog, QStringLiteral("unreadable"), QStringLiteral("unreadable")),
             (QStringList{QStringLiteral("/fixture/music/A/One/x.flac"), QStringLiteral("/fixture/music/A/One/y.flac")}));
    QTRY_VERIFY(visibleNamed(windowOf(dialog), QStringLiteral("propertiesSection_unreadable")) != nullptr);
    QVERIFY(visibleNamed(windowOf(dialog), QStringLiteral("propertiesSection_formats")) == nullptr);
    QVERIFY(closeProperties(main));

    // One format, whose tracks are the album's, which Tracks counts; and
    // the album gain's count, of none, of all and of some.
    for (const auto &[gained, expected] : {std::pair{0, QStringLiteral("0 of 3 tracks tagged")},
                                           std::pair{3, QStringLiteral("All 3 tracks tagged")},
                                           std::pair{1, QStringLiteral("1 of 3 tracks tagged")}}) {
        answerProperties(main, QByteArrayLiteral(R"j({"kind":"set",)j") + totals + QByteArrayLiteral(
            R"j(,"formats":[{"format":"FLAC","sampleRateHz":48000,"bitDepth":24,"tracks":3}],"roots":[],)j"
            R"j("tracksWithAlbumGain":)j") + QByteArray::number(gained) + QByteArrayLiteral("}"));
        QVERIFY((dialog = openProperties(main, request(QStringLiteral("album"), QStringLiteral("One"), 1))) != nullptr);
        QCOMPARE(rowValues(dialog, QStringLiteral("formats"), QStringLiteral("format")),
                 QStringList{QStringLiteral("FLAC, 24-bit, 48 kHz")});
        QCOMPARE(rowLabel(dialog, QStringLiteral("formats"), QStringLiteral("format")), QStringLiteral("Format:"));
        QCOMPARE(rowValue(dialog, QStringLiteral("formats"), QStringLiteral("albumGain")), expected);
        QVERIFY(closeProperties(main));
    }
    answerProperties(main, QByteArrayLiteral(R"j({"kind":"set",)j") + totals + QByteArrayLiteral(
        R"j(,"formats":[{"format":"FLAC","sampleRateHz":48000,"bitDepth":24,"tracks":1}],"roots":[],)j"
        R"j("tracksWithAlbumGain":1})j"));
    QVERIFY((dialog = openProperties(main, request(QStringLiteral("album"), QStringLiteral("One"), 1))) != nullptr);
    QCOMPARE(rowValue(dialog, QStringLiteral("formats"), QStringLiteral("albumGain")), QStringLiteral("1 of 1 track tagged"));
    QVERIFY(closeProperties(main));

    answerProperties(main, QByteArrayLiteral(R"j({"kind":"set",)j") + totals
                               + QByteArrayLiteral(R"j(,"formats":null,"tracksWithAlbumGain":null,"roots":[]})j"));
    QVERIFY((dialog = openProperties(main, request(QStringLiteral("artist"), QStringLiteral("A"), 1))) != nullptr);
    QCOMPARE(sectionIds(dialog), (QStringList{QStringLiteral("contents"), QStringLiteral("totals")}));
    QCOMPARE(rowValue(dialog, QStringLiteral("contents"), QStringLiteral("artists")), QStringLiteral("2"));
    QCOMPARE(rowValue(dialog, QStringLiteral("contents"), QStringLiteral("albums")), QStringLiteral("2"));
    QVERIFY(closeProperties(main));

    // An artist's one artist goes without saying ("Artists: 1"), and one
    // year is a year.
    QByteArray oneArtist = totals;
    oneArtist.replace("\"artistCount\":2", "\"artistCount\":1").replace("\"firstYear\":1999", "\"firstYear\":2001");
    answerProperties(main, QByteArrayLiteral(R"j({"kind":"set",)j") + oneArtist
                               + QByteArrayLiteral(R"j(,"formats":null,"tracksWithAlbumGain":null,"roots":[]})j"));
    QVERIFY((dialog = openProperties(main, request(QStringLiteral("artist"), QStringLiteral("A"), 1))) != nullptr);
    QVERIFY(rowValues(dialog, QStringLiteral("contents"), QStringLiteral("artists")).isEmpty());
    QCOMPARE(rowValue(dialog, QStringLiteral("contents"), QStringLiteral("albums")), QStringLiteral("2"));
    QCOMPARE(rowValue(dialog, QStringLiteral("contents"), QStringLiteral("years")), QStringLiteral("2001"));
    QCOMPARE(rowLabel(dialog, QStringLiteral("contents"), QStringLiteral("years")), QStringLiteral("Year:"));
    QVERIFY(closeProperties(main));

    answerProperties(main, QByteArrayLiteral(R"j({"kind":"set",)j") + totals + QByteArrayLiteral(
        R"j(,"formats":null,"tracksWithAlbumGain":null,)j"
        R"j("roots":[{"path":"/fixture/music","name":"Music","lastScannedAt":1700000000}]})j"));
    QVERIFY((dialog = openProperties(main, request(QStringLiteral("root"), QStringLiteral("Music"), 1))) != nullptr);
    QCOMPARE(sectionIds(dialog), (QStringList{QStringLiteral("contents"), QStringLiteral("totals"), QStringLiteral("scans")}));
    QCOMPARE(rowLabel(dialog, QStringLiteral("scans"), QStringLiteral("lastScanned")), QStringLiteral("Last scanned:"));
    QVERIFY(!rowValue(dialog, QStringLiteral("scans"), QStringLiteral("lastScanned")).isEmpty());
    QVERIFY(rowValue(dialog, QStringLiteral("scans"), QStringLiteral("lastScanned")) != QStringLiteral("Unknown"));
    QVERIFY(closeProperties(main));

    // The whole library: each folder by its name and path, and its last
    // scan, which is not known for a folder scanned before Ferrous kept it.
    answerProperties(main, QByteArrayLiteral(R"j({"kind":"set",)j") + totals + QByteArrayLiteral(
        R"j(,"formats":null,"tracksWithAlbumGain":null,"roots":[)j"
        R"j({"path":"/fixture/music","name":"Music","lastScannedAt":1700000000},)j"
        R"j({"path":"/fixture/more","name":"","lastScannedAt":null}]})j"));
    QVERIFY((dialog = openProperties(main, request(QStringLiteral("library"), QString(), 1))) != nullptr);
    QCOMPARE(windowOf(dialog)->title(), QStringLiteral("Library Properties"));
    QCOMPARE(sectionIds(dialog), (QStringList{QStringLiteral("contents"), QStringLiteral("totals"), QStringLiteral("scans")}));
    // The folders are the scans' rows.
    QVERIFY(rowValues(dialog, QStringLiteral("contents"), QStringLiteral("folder")).isEmpty());
    QCOMPARE(rowLabel(dialog, QStringLiteral("scans"), QStringLiteral("lastScanned"), 0), QStringLiteral("Music:"));
    QCOMPARE(rowLabel(dialog, QStringLiteral("scans"), QStringLiteral("lastScanned"), 1), QStringLiteral("more:"));
    QCOMPARE(rowValues(dialog, QStringLiteral("scans"), QStringLiteral("lastScanned")),
             (QStringList{QStringLiteral("/fixture/music"), QStringLiteral("/fixture/more")}));
    QStringList details;
    for (const QVariant &row : dialog->property("sections").toList().constLast().toMap().value(QStringLiteral("rows")).toList()) {
        details << row.toMap().value(QStringLiteral("detail")).toString();
    }
    QCOMPARE(details.size(), 2);
    QVERIFY(details[0].startsWith(QStringLiteral("Last scanned: ")) && !details[0].endsWith(QStringLiteral("Unknown")));
    QCOMPARE(details[1], QStringLiteral("Last scanned: Unknown"));
    QVERIFY(closeProperties(main));

    // Several items, some outside the library.
    answerProperties(main, QByteArrayLiteral(
        R"j({"kind":"set","trackCount":3,"artistCount":1,"albumCount":1,"durationSecs":3725,)j"
        R"j("tracksWithoutDuration":0,"sizeBytes":1048576,"outsideLibrary":1,"folders":[],"folderCount":0,)j"
        R"j("firstYear":null,"lastYear":null,"formats":null,"tracksWithAlbumGain":null,"unreadable":[],)j"
        R"j("unreadableCount":0,"roots":[]})j"));
    QVERIFY((dialog = openProperties(main, request(QStringLiteral("selection"), QString(), 2))) != nullptr);
    QCOMPARE(windowOf(dialog)->title(), QStringLiteral("Properties for 2 Items"));
    QCOMPARE(rowValue(dialog, QStringLiteral("contents"), QStringLiteral("tracks")),
             QStringLiteral("3 (1 not in the library)"));
    QCOMPARE(rowValue(dialog, QStringLiteral("totals"), QStringLiteral("length")), QStringLiteral("1:02:05"));
    QCOMPARE(rowValue(dialog, QStringLiteral("totals"), QStringLiteral("size")),
             QLocale().formattedDataSize(1048576, 1, QLocale::DataSizeIecFormat));
    QVERIFY(closeProperties(main));
}

// A newer request stops the one before, whose answer is dropped when it
// comes; closing the dialog stops the one it waits for.
void UiDialogsTest::propertiesDropsTheAnswerToAnOlderRequest() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    auto release = std::make_shared<QSemaphore>();
    auto started = std::make_shared<QSemaphore>();
    auto sawCancel = std::make_shared<std::atomic_bool>(false);
    const QByteArray newer = trackPropertiesJson();
    QByteArray older = newer;
    older.replace("/fixture/music/Song.flac", "/fixture/music/Old.flac");
    main.properties.m_execute = [=](const QByteArray &payload, const PropertiesController::CancelFlag &cancelled) {
        if (!payload.contains("Old.flac")) {
            return newer;
        }
        started->release();
        release->acquire();
        sawCancel->store(cancelled->load());
        return older;
    };
    QObject *dialog = object(main.window, QStringLiteral("propertiesDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(main.window, "openProperties",
                                      Q_ARG(QVariant, QVariant(trackRequest(QStringLiteral("/fixture/music/Old.flac"))))));
    QVERIFY(waitForDialogWindow(dialog));
    QVERIFY(started->tryAcquire(1, 5000));
    QVERIFY(main.properties.loading());
    QTRY_VERIFY(visibleNamed(windowOf(dialog), QStringLiteral("propertiesLoading")) != nullptr);
    QVERIFY(sectionIds(dialog).isEmpty());
    // Nothing to open yet.
    QVERIFY(visibleNamed(windowOf(dialog), QStringLiteral("propertiesOpenFolderButton")) == nullptr);

    QVERIFY(main.properties.load(trackRequest(QStringLiteral("/fixture/music/Song.flac"))));
    QTRY_COMPARE(main.properties.details().value(QStringLiteral("path")).toString(),
                 QStringLiteral("/fixture/music/Song.flac"));
    release->release();
    QVERIFY(main.properties.m_workerPool->waitForDone(5000));
    QCoreApplication::processEvents();
    QCOMPARE(main.properties.details().value(QStringLiteral("path")).toString(),
             QStringLiteral("/fixture/music/Song.flac"));
    QVERIFY2(sawCancel->load(), "the older request was told to stop");
    QCOMPARE(rowValue(dialog, QStringLiteral("file"), QStringLiteral("path")), QStringLiteral("/fixture/music/Song.flac"));

    // Closed while it reads: the read is told to stop, and its answer is
    // dropped.
    sawCancel->store(false);
    QVERIFY(QMetaObject::invokeMethod(main.window, "openProperties",
                                      Q_ARG(QVariant, QVariant(trackRequest(QStringLiteral("/fixture/music/Old.flac"))))));
    QVERIFY(started->tryAcquire(1, 5000));
    QVERIFY(reject(dialog));
    release->release();
    QVERIFY(main.properties.m_workerPool->waitForDone(5000));
    QCoreApplication::processEvents();
    QVERIFY(sawCancel->load());
    QVERIFY(main.properties.kind().isEmpty());
    QVERIFY(main.properties.details().isEmpty());
    QVERIFY(!main.properties.loading());
}

namespace {

// The lines of `label`'s text as Qt lays it out at the label's width, in
// its font and wrap mode.
QStringList laidOutLines(QQuickItem *label) {
    const QString text = label->property("text").toString();
    QTextLayout layout(text, qvariant_cast<QFont>(label->property("font")));
    QTextOption option;
    option.setWrapMode(static_cast<QTextOption::WrapMode>(label->property("wrapMode").toInt()));
    layout.setTextOption(option);
    const qreal width =
        label->width() - label->property("leftPadding").toReal() - label->property("rightPadding").toReal();
    QStringList lines;
    layout.beginLayout();
    for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine()) {
        line.setLineWidth(width);
        lines << text.mid(line.textStart(), line.textLength());
    }
    layout.endLayout();
    return lines;
}

// The lines of a text edit's text as it lays them out, by where each
// character is drawn. Its text gives a no-break space as a space.
QStringList laidOutEditLines(QQuickItem *edit) {
    const QString text = edit->property("text").toString();
    QStringList lines;
    qreal lineTop = -1;
    for (int i = 0; i < text.size(); ++i) {
        QRectF rect;
        QMetaObject::invokeMethod(edit, "positionToRectangle", Q_RETURN_ARG(QRectF, rect), Q_ARG(int, i));
        if (lines.isEmpty() || rect.top() > lineTop + 0.5) {
            lines << QString();
            lineTop = rect.top();
        }
        lines.last() += text.at(i);
    }
    return lines;
}

// `text` without the characters that only shape its lines (see
// BreakableText.js): zero-width spaces, word joiners, line separators, and
// no-break spaces for spaces.
QString withoutLineShaping(QString text) {
    return text.remove(QChar(0x200b)).remove(QChar(0x2060)).remove(QChar::LineSeparator)
        .replace(QChar(0x00a0), QLatin1Char(' '));
}

// The labels of the lines of `path`, a path that Properties shows, from
// the top: each line a label, which starts in from the values' edge where
// it continues a name too wide for a line.
QList<QQuickItem *> pathLineLabels(QQuickItem *path) {
    QList<QQuickItem *> labels;
    for (QQuickItem *child : path->childItems()) {
        if (child->isVisible() && child->objectName() == QStringLiteral("propertiesPathLine")) {
            labels << child;
        }
    }
    std::sort(labels.begin(), labels.end(), [](QQuickItem *a, QQuickItem *b) { return a->y() < b->y(); });
    return labels;
}

// A line of a path as Qt lays it out, without the characters that only
// shape it, and how far in from the values' edge it starts.
struct PathLine {
    QString text;
    qreal indent;
};

QList<PathLine> pathLines(QQuickItem *path) {
    QList<PathLine> lines;
    for (QQuickItem *label : pathLineLabels(path)) {
        const qreal indent = label->property("leftPadding").toReal() + label->property("rightPadding").toReal();
        for (const QString &line : laidOutLines(label)) {
            lines << PathLine{withoutLineShaping(line), indent};
        }
    }
    return lines;
}

// The lines of `path`, as pathLines(), without their indents.
QStringList plainLines(QQuickItem *path) {
    QStringList lines;
    for (const PathLine &line : pathLines(path)) {
        lines << line.text;
    }
    return lines;
}

// How many lines `path` shows, as its labels count them.
int pathLineCount(QQuickItem *path) {
    int count = 0;
    for (QQuickItem *label : pathLineLabels(path)) {
        count += label->property("lineCount").toInt();
    }
    return count;
}

// Whether `path` shows each of its lines whole, none cut or elided, and
// has the room for them all.
bool pathFitsWhole(QQuickItem *path) {
    const QList<QQuickItem *> labels = pathLineLabels(path);
    return !labels.isEmpty() && path->implicitHeight() <= path->height() + 0.5
        && std::all_of(labels.cbegin(), labels.cend(), [](QQuickItem *label) {
               return !label->property("truncated").toBool() && label->property("elide").toInt() == Qt::ElideNone
                   && label->property("wrapMode").toInt() == QTextOption::WrapAtWordBoundaryOrAnywhere
                   && label->implicitHeight() <= label->height() + 0.5;
           });
}

// A path too long for one line of the dialog at its narrowest.
QString longFixturePath(const QString &name = QStringLiteral("01 A Track Title Long Enough To Need A Line Of Its Own.flac")) {
    return QStringLiteral("/fixture/music/A Very Long Artist Name For Wrapping/"
                          "An Even Longer Album Title That Keeps Going On And On/")
        + name;
}

// A track's details, as the backend writes them, of the file at `path`.
QByteArray trackPropertiesJson(const QString &path) {
    QByteArray json = trackPropertiesJson();
    json.replace("\"path\":\"/fixture/music/Song.flac\"", "\"path\":\"" + path.toUtf8() + '"');
    return json;
}

// The shown paths of the dialog in `window`: each, its whole text on as
// many lines as it needs.
QList<QQuickItem *> shownPaths(QQuickWindow *window) {
    QList<QQuickItem *> shown;
    for (QQuickItem *item : itemsNamed(window->contentItem(), QStringLiteral("propertiesPath"))) {
        if (item->isVisible()) {
            shown << item;
        }
    }
    return shown;
}

// Whether each line of `path` but its last ends at a space or after a
// slash, as Qt lays it out, not inside a name: "…/Even Keel/" and
// "Outtakes Kept…", never "…/Even Keel/O" and "uttakes Kept…".
bool breaksBetweenNames(QQuickItem *path) {
    const QStringList lines = plainLines(path);
    return lines.size() == pathLineCount(path)
        && std::all_of(lines.cbegin(), std::prev(lines.cend()), [](const QString &line) {
               return line.endsWith(QLatin1Char(' ')) || line.endsWith(QLatin1Char('/'));
           });
}

// Whether `path` shows `text` whole, on lines that break between names,
// and gives it as it is to assistive technology.
bool showsWholeOnLines(QQuickItem *path, const QString &text) {
    QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(path);
    return plainLines(path).join(QString()) == text && accessible != nullptr
        && accessible->text(QAccessible::Name) == text && pathFitsWhole(path) && pathLineCount(path) > 1
        && breaksBetweenNames(path);
}

// What `path` shows, line by line, each after how far in it starts, for a
// failure's message.
QString shownLines(QQuickItem *path) {
    QStringList lines;
    for (const PathLine &line : pathLines(path)) {
        lines << (line.indent > 0 ? QStringLiteral("[%1]").arg(line.indent) : QString()) + line.text;
    }
    return QStringLiteral("%1 lines (%2), %3 tall of %4")
        .arg(pathLineCount(path))
        .arg(lines.join(QLatin1Char('|')))
        .arg(path->height())
        .arg(path->implicitHeight());
}

} // namespace

// Every path shows whole, wrapped where it is too long for a line, and
// Open Containing Folder sits in the footer, apart from Close, for a track
// only: the Location row's value has the whole width of the values.
void UiDialogsTest::propertiesShowsWholePathsAndOpensTheFolderFromTheFooter() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    const QString path = longFixturePath();
    answerProperties(main, trackPropertiesJson(path));
    QObject *dialog = openProperties(main, trackRequest(path));
    QVERIFY(dialog != nullptr);
    QQuickWindow *dialogWindow = windowOf(dialog);
    dialogWindow->resize(dialogWindow->minimumWidth(), dialogWindow->height());
    QTRY_COMPARE(dialogWindow->width(), dialogWindow->minimumWidth());

    QQuickItem *location = nullptr;
    QTRY_VERIFY((location = visibleNamed(dialogWindow, QStringLiteral("propertiesPath"))) != nullptr);
    QTRY_VERIFY2(showsWholeOnLines(location, path), qPrintable(shownLines(location)));
    // As wide as the values' column: no button beside it.
    QQuickItem *size = visibleNamed(dialogWindow, QStringLiteral("propertiesRowValue"));
    QVERIFY(size != nullptr);
    QCOMPARE(sceneRect(location).left(), sceneRect(size).left());
    QCOMPARE(sceneRect(location).right(), sceneRect(size).right());
    // Its label beside its first line, as every row's.
    QQuickItem *label = visibleNamed(dialogWindow, QStringLiteral("propertiesRowLabel"));
    QVERIFY(label != nullptr);
    QCOMPARE(label->property("text").toString(), QStringLiteral("Location:"));
    QCOMPARE(sceneRect(label).top(), sceneRect(location).top());

    // The button, in the footer on the left of Close, by keyboard and to
    // assistive technology too, which reads its text.
    QQuickItem *footer = qvariant_cast<QQuickItem *>(dialog->property("footer"));
    QQuickItem *openFolder = visibleNamed(dialogWindow, QStringLiteral("propertiesOpenFolderButton"));
    QQuickItem *close = visibleNamed(dialogWindow, QStringLiteral("propertiesCloseButton"));
    QVERIFY(footer != nullptr && openFolder != nullptr && close != nullptr);
    QVERIFY(footer->isAncestorOf(openFolder));
    QVERIFY(sceneRect(openFolder).right() < sceneRect(close).left());
    QCOMPARE(openFolder->property("text").toString(), QStringLiteral("Open Containing Folder"));
    // The action's glyph, as Diagnostics' Open Folder, monochrome at every
    // size as Close's: "folder-open" is a place's, in full colour at 24 pt.
    QCOMPARE(evaluate(openFolder, QStringLiteral("icon.name")).toString(), QStringLiteral("document-open-folder"));
    QAccessibleInterface *openFolderInterface = QAccessible::queryAccessibleInterface(openFolder);
    QVERIFY(openFolderInterface != nullptr);
    QCOMPARE(openFolderInterface->role(), QAccessible::Button);

    // Tab reaches it, and Space shows the track's file in its folder.
    QQmlComponent component(&main.engine);
    component.setData(QByteArrayLiteral(R"QML(
import QtQml 2.15
QtObject {
    property var opened: []
    function openContainingFolder(path) { opened = opened.concat([path]) }
}
)QML"),
                      QUrl());
    std::unique_ptr<QObject> bridge(component.create());
    QVERIFY2(bridge != nullptr, qPrintable(component.errorString()));
    const QVariant shownBridge = dialog->property("uiBridge");
    dialog->setProperty("uiBridge", QVariant::fromValue(bridge.get()));
    QVERIFY(tabTo(dialogWindow, openFolder));
    QTest::keyClick(dialogWindow, Qt::Key_Space);
    QCOMPARE(bridge->property("opened").toStringList(), QStringList{path});
    dialog->setProperty("uiBridge", shownBridge);
    QVERIFY(closeProperties(main));

    // A set has no one folder to open; its folders and the files it could
    // not read show whole.
    const QString folder = longFixturePath(QString()).chopped(1);
    const QString unreadable = longFixturePath(QStringLiteral("02 Another Track Title That Could Not Be Read At All.flac"));
    answerProperties(main, QByteArrayLiteral(
        R"j({"kind":"set","trackCount":2,"artistCount":1,"albumCount":1,"durationSecs":150,"tracksWithoutDuration":0,)j"
        R"j("sizeBytes":6000,"outsideLibrary":0,"folders":[")j") + folder.toUtf8() + QByteArrayLiteral(
        R"j("],"folderCount":1,"firstYear":null,"lastYear":null,"formats":null,"tracksWithAlbumGain":null,)j"
        R"j("roots":[],"unreadable":[{"path":")j") + unreadable.toUtf8() + QByteArrayLiteral(
        R"j(","reason":"unreadable","detail":"bad"}],"unreadableCount":1})j"));
    QVariantMap album{{QStringLiteral("subject"), QStringLiteral("album")}, {QStringLiteral("title"), QStringLiteral("One")},
                      {QStringLiteral("items"),
                       QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("row")}, {QStringLiteral("key"), QStringLiteral("0")}}}}};
    QVERIFY((dialog = openProperties(main, album)) != nullptr);
    QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesSection_unreadable")) != nullptr);
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesOpenFolderButton")) == nullptr);
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesCloseButton")) != nullptr);
    QList<QQuickItem *> paths = shownPaths(dialogWindow);
    QCOMPARE(paths.size(), 2);
    QTRY_VERIFY(showsWholeOnLines(paths[0], folder));
    QTRY_VERIFY(showsWholeOnLines(paths[1], unreadable));
    QVERIFY(closeProperties(main));

    // The whole library's folders show whole too.
    answerProperties(main, QByteArrayLiteral(
        R"j({"kind":"set","trackCount":2,"artistCount":1,"albumCount":1,"durationSecs":150,"tracksWithoutDuration":0,)j"
        R"j("sizeBytes":6000,"outsideLibrary":0,"folders":[],"folderCount":0,"firstYear":null,"lastYear":null,)j"
        R"j("formats":null,"tracksWithAlbumGain":null,"unreadable":[],"unreadableCount":0,"roots":[)j"
        R"j({"path":")j") + folder.toUtf8() + QByteArrayLiteral(R"j(","name":"Music","lastScannedAt":1700000000},)j"
        R"j({"path":"/fixture/more","name":"","lastScannedAt":null}]})j"));
    QVERIFY((dialog = openProperties(main, {{QStringLiteral("subject"), QStringLiteral("library")},
                                            {QStringLiteral("items"),
                                             QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("library")}}}}}))
            != nullptr);
    QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesSection_scans")) != nullptr);
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesOpenFolderButton")) == nullptr);
    paths = shownPaths(dialogWindow);
    QCOMPARE(paths.size(), 2);
    QTRY_VERIFY(showsWholeOnLines(paths[0], folder));
    QCOMPARE(plainLines(paths[1]), QStringList{QStringLiteral("/fixture/more")});
    QCOMPARE(pathLineCount(paths[1]), 1);
    QVERIFY(closeProperties(main));

    // Nor has an error.
    answerProperties(main, QByteArrayLiteral(R"j({"kind":"error","error":"could not open the library: busy"})j"));
    QVERIFY((dialog = openProperties(main, trackRequest(path))) != nullptr);
    QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesFailure")) != nullptr);
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesOpenFolderButton")) == nullptr);
    QVERIFY(closeProperties(main));
}

// A long path breaks where a reader expects it to, after a slash where its
// names have no spaces (#920), and splits a name only when the name is
// wider than a whole line, still showing all of it.
void UiDialogsTest::propertiesBreaksAPathOnlyBetweenNames() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    const auto showPath = [&main](const QString &path) -> QQuickItem * {
        answerProperties(main, trackPropertiesJson(path));
        QObject *dialog = openProperties(main, trackRequest(path));
        if (dialog == nullptr) {
            return nullptr;
        }
        QQuickWindow *dialogWindow = windowOf(dialog);
        dialogWindow->resize(dialogWindow->minimumWidth(), dialogWindow->height());
        if (!QTest::qWaitFor([dialogWindow] { return dialogWindow->width() == dialogWindow->minimumWidth(); })) {
            return nullptr;
        }
        QQuickItem *location = nullptr;
        const bool laidOut = QTest::qWaitFor([&location, dialogWindow] {
            location = visibleNamed(dialogWindow, QStringLiteral("propertiesPath"));
            return location != nullptr && !layoutPending(location);
        });
        return laidOut ? location : nullptr;
    };

    // Names without spaces: each line ends after a slash.
    const QString unspaced = QStringLiteral("/fixture/music/Artist_Name_For_Wrapping/"
                                            "Album_Title_That_Keeps_Going/Disc_Two_Of_Three/"
                                            "01_Track_Title_Of_Its_Own.flac");
    QQuickItem *location = showPath(unspaced);
    QVERIFY(location != nullptr);
    QTRY_VERIFY2(showsWholeOnLines(location, unspaced), qPrintable(shownLines(location)));
    QVERIFY(closeProperties(main));

    // A name wider than a line splits where it must, and the path still
    // shows whole, within the label's width.
    const QString overlong = QStringLiteral("/fixture/music/") + QString(160, QLatin1Char('x')) + QStringLiteral(".flac");
    QVERIFY((location = showPath(overlong)) != nullptr);
    QTRY_VERIFY2(pathLineCount(location) > 2 && plainLines(location).join(QString()) == overlong,
                 qPrintable(shownLines(location)));
    QVERIFY2(pathFitsWhole(location), qPrintable(shownLines(location)));
    for (QQuickItem *line : pathLineLabels(location)) {
        QCOMPARE(laidOutLines(line).size(), line->property("lineCount").toInt());
        QVERIFY2(line->property("contentWidth").toReal()
                     <= line->width() - line->property("leftPadding").toReal() - line->property("rightPadding").toReal() + 0.5,
                 qPrintable(shownLines(location)));
    }
    QVERIFY(closeProperties(main));

    // A name in a right-to-left script starts its lines at the values'
    // edge too, its further lines indented from it, as every line of the
    // path does, not at the far edge as its own text would put it.
    const QString hebrew = QStringLiteral("\u05e9\u05d9\u05e8\u05d9\u05dd \u05d9\u05e9\u05e0\u05d9\u05dd ");
    const QString mixed = QStringLiteral("/fixture/music/") + hebrew.repeated(8) + QStringLiteral("/01 Song.flac");
    QVERIFY((location = showPath(mixed)) != nullptr);
    QTRY_VERIFY2(pathLineCount(location) > 2 && plainLines(location).join(QString()) == mixed,
                 qPrintable(shownLines(location)));
    const QList<QQuickItem *> mixedLines = pathLineLabels(location);
    for (qsizetype i = 0; i < mixedLines.size(); ++i) {
        QQuickItem *line = mixedLines.at(i);
        const QString at = QStringLiteral("line %1 of %2").arg(i + 1).arg(shownLines(location));
        QVERIFY2(line->property("effectiveHorizontalAlignment").toInt() == Qt::AlignLeft, qPrintable(at));
        QVERIFY2(qAbs(sceneRect(line).left() - sceneRect(location).left()) <= 0.5, qPrintable(at));
        QVERIFY2(line->property("contentWidth").toReal()
                     <= line->width() - line->property("leftPadding").toReal() + 0.5,
                 qPrintable(at));
    }
    QVERIFY2(std::any_of(mixedLines.cbegin(), mixedLines.cend(),
                         [](QQuickItem *line) { return line->property("leftPadding").toReal() > 0; }),
             qPrintable(shownLines(location)));
    QVERIFY(closeProperties(main));

    // A file's name that fits on a line keeps to one, after its folder's
    // slash, which Qt alone does not break after before a digit: not
    // "…/Afterimage/01 -" then "Moth Copper.flac". So does each folder's.
    const QString numbered = QStringLiteral("/fixture/music/Lumen Drift/2006 - Afterimage/01 - Moth Copper.flac");
    QVERIFY((location = showPath(numbered)) != nullptr);
    QTRY_VERIFY2(showsWholeOnLines(location, numbered), qPrintable(shownLines(location)));
    const QStringList lines = plainLines(location);
    QVERIFY2(lines.constLast() == QStringLiteral("01 - Moth Copper.flac"), qPrintable(shownLines(location)));
    QVERIFY2(std::all_of(lines.cbegin(), std::prev(lines.cend()),
                         [](const QString &line) { return line.endsWith(QLatin1Char('/')); }),
             qPrintable(shownLines(location)));
    QVERIFY(closeProperties(main));
}

void UiDialogsTest::propertiesShowsWhereAPathsNamesStart_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("default font") << qreal(0);
    QTest::newRow("24 pt") << qreal(24);
}

namespace {

// How `label`, a shown path, shows `path` against where its names start,
// empty if as it should: a path that fits on a line on one; otherwise every
// line starts where a name does, at the values' edge, or inside a name
// wider than the label, two of the font's average characters in, after
// which the next name starts a line, and the file's name, the last, starts
// a line.
QString pathStructureFault(QQuickItem *label, const QString &path) {
    const QList<PathLine> shown = pathLines(label);
    const QStringList lines = plainLines(label);
    const QString described = shownLines(label);
    if (lines.join(QString()) != path) {
        return QStringLiteral("shows %1").arg(described);
    }
    const QList<QQuickItem *> lineLabels = pathLineLabels(label);
    const QFontMetricsF metrics(qvariant_cast<QFont>(lineLabels.constFirst()->property("font")));
    const qreal width = label->width();
    if (metrics.horizontalAdvance(path) <= width - 1) {
        return lines.size() == 1 && shown.constFirst().indent == 0
            ? QString() : QStringLiteral("fits on a line, but shows %1").arg(described);
    }
    const qreal indent = qRound(2 * metrics.averageCharWidth());
    QList<qsizetype> lineStarts;
    qsizetype at = 0;
    for (const QString &line : lines) {
        lineStarts << at;
        at += line.size();
    }
    struct Name {
        qsizetype start;
        qsizetype end;
        bool overlong;
    };
    QList<Name> names;
    qsizetype start = 0;
    const QStringList parts = path.split(QLatin1Char('/'));
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const bool last = i == parts.size() - 1;
        const QString shown = last ? parts[i] : parts[i] + QLatin1Char('/');
        names << Name{start, start + shown.size(), metrics.horizontalAdvance(shown) > width + 1};
        start += shown.size();
    }
    QString fault;
    for (qsizetype l = 0; l < lineStarts.size(); ++l) {
        const qsizetype lineStart = lineStarts.at(l);
        bool continues = false;
        for (const Name &name : std::as_const(names)) {
            if (lineStart > name.start && lineStart < name.end) {
                continues = true;
                if (!name.overlong) {
                    fault += QStringLiteral("a line starts inside %1; ").arg(path.mid(name.start, name.end - name.start));
                }
            }
        }
        // A name's further line a little in, so it doesn't read as a
        // folder of its own; a name's start at the values' edge.
        if (qAbs(shown.at(l).indent - (continues ? indent : 0)) > 0.5) {
            fault += QStringLiteral("%1 starts %2 px in; ").arg(lines.at(l)).arg(shown.at(l).indent);
        }
    }
    for (qsizetype i = 1; i < names.size(); ++i) {
        if ((names[i - 1].overlong || i == names.size() - 1) && !lineStarts.contains(names[i].start)) {
            fault += QStringLiteral("%1 does not start a line; ").arg(path.mid(names[i].start, names[i].end - names[i].start));
        }
    }
    return fault.isEmpty() ? QString() : fault + QStringLiteral("shows %1").arg(described);
}

} // namespace

// Where a path wraps, its lines show where its names start: whole folders
// on each line, a folder wider than a line on lines of its own, its further
// lines two characters in (at the values' edge, "Considerably Long Name/"
// read as a folder of its own), with the next folder on a fresh line, and
// the file's name on a line of its own at the values' edge (Qt's wrapping
// ran a folder's tail and the next folder onto a line, and started the
// file's name halfway along the last). A path that fits stays on one line. The library folder's path shows the same,
// and assistive technology reads each as it is.
void UiDialogsTest::propertiesShowsWhereAPathsNamesStart() {
    QFETCH(qreal, pointSize);
    std::optional<ScopedNotoSans> font;
    if (pointSize > 0) {
        font.emplace(pointSize);
    }
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    const QString folder = QStringLiteral("/fixture/music/Level Ground/2021 - Even Keel/"
                                          "Outtakes Kept From the Sessions in a Folder With a Considerably Long Name/"
                                          "Second Thoughts and Alternate Mixes, Sorted by the Day They Were Recorded");
    const QString longPath = folder + QStringLiteral("/05 - Far Shore (Alternate Mix).flac");
    const QString numbered = QStringLiteral("/fixture/music/Lumen Drift/2006 - Afterimage/01 - Moth Copper.flac");
    int wrapped = 0;
    int single = 0;
    int continued = 0;
    const QString fitting = QStringLiteral("/fixture/music/Song.flac");
    for (const QString &path : {longPath, numbered, fitting}) {
        for (const bool narrow : {false, true}) {
            QByteArray json = trackPropertiesJson(path);
            json.replace(R"("libraryFolder":"/fixture/music")", R"("libraryFolder":")" + folder.toUtf8() + '"');
            answerProperties(main, json);
            QObject *dialog = openProperties(main, trackRequest(path));
            QVERIFY(dialog != nullptr);
            QQuickWindow *dialogWindow = windowOf(dialog);
            // At its narrowest, and wide, 60 lines of the font.
            const int width = narrow ? dialogWindow->minimumWidth()
                                     : qRound(60 * paletteOf(main.window)->property("gridUnit").toReal());
            dialogWindow->resize(width, dialogWindow->height());
            QTRY_COMPARE(dialogWindow->width(), width);
            QQuickItem *scroll = visibleNamed(dialogWindow, QStringLiteral("propertiesScroll"));
            QVERIFY(scroll != nullptr);
            QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesSection_library")) != nullptr
                        && !layoutPendingUnder(scroll));
            const QList<QQuickItem *> paths = shownPaths(dialogWindow);
            QCOMPARE(paths.size(), 2);
            for (const auto &[label, text] : {std::pair{paths[0], path}, std::pair{paths[1], folder}}) {
                const QString where = QStringLiteral("%1 at %2 px: ").arg(text).arg(label->width());
                QTRY_VERIFY2(pathStructureFault(label, text).isEmpty(),
                             qPrintable(where + pathStructureFault(label, text)));
                QCOMPARE(QAccessible::queryAccessibleInterface(label)->text(QAccessible::Name), text);
                QVERIFY2(pathFitsWhole(label), qPrintable(where + shownLines(label)));
                (pathLineCount(label) > 1 ? wrapped : single) += 1;
                for (const PathLine &line : pathLines(label)) {
                    continued += line.indent > 0 ? 1 : 0;
                }
            }
            QVERIFY(closeProperties(main));
        }
    }
    // Both kinds of path showed, and a name too wide for a line.
    QVERIFY2(wrapped > 0 && single > 0 && continued > 0,
             qPrintable(QStringLiteral("%1 wrapped, %2 on one line, %3 lines continuing a name")
                            .arg(wrapped).arg(single).arg(continued)));
}

// While a track's Properties runs on below the window's bottom, a rule as
// wide as the window marks where the content stops, over the buttons, at
// the dialogs' inset above them, and the last row stands clear of it at the
// content's end: a heading cut off over the buttons read as theirs, or as
// a section with nothing in it. Content that fits has no rule.
void UiDialogsTest::propertiesRulesOffItsContentWhereItRunsOnBelowTheButtons() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    answerProperties(main, trackPropertiesJson());
    QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")));
    QVERIFY(dialog != nullptr);
    QQuickWindow *dialogWindow = windowOf(dialog);
    const qreal inset = dialog->property("contentPadding").toReal();
    const qreal tallest = dialogWindow->height();
    dialogWindow->resize(dialogWindow->width(), dialogWindow->minimumHeight());
    QTRY_COMPARE(dialogWindow->height(), dialogWindow->minimumHeight());

    QQuickItem *scroll = visibleNamed(dialogWindow, QStringLiteral("propertiesScroll"));
    QQuickItem *close = visibleNamed(dialogWindow, QStringLiteral("propertiesCloseButton"));
    QQuickItem *last = nullptr;
    QQuickItem *line = nullptr;
    QVERIFY(scroll != nullptr && close != nullptr);
    QTRY_VERIFY((last = visibleNamed(dialogWindow, QStringLiteral("propertiesSection_library"))) != nullptr
                && (line = visibleNamed(dialogWindow, QStringLiteral("propertiesFoldLine"))) != nullptr
                && !layoutPendingUnder(scroll));
    const QString where = QStringLiteral("the rule at %1, %2 wide; the content's bottom at %3; Close at %4")
                              .arg(sceneRect(line).top()).arg(sceneRect(line).width())
                              .arg(sceneRect(scroll).bottom()).arg(sceneRect(close).top());
    QVERIFY2(qAbs(sceneRect(line).top() - sceneRect(scroll).bottom()) <= 0.5, qPrintable(where));
    QCOMPARE(sceneRect(line).left(), 0.0);
    QCOMPARE(sceneRect(line).width(), qreal(dialogWindow->width()));
    QCOMPARE(line->height(), 1.0);
    QVERIFY2(qAbs(sceneRect(close).top() - sceneRect(line).top() - inset) <= 1.0, qPrintable(where));
    QCOMPARE(line->property("color").value<QColor>().rgba(), tokenOf(main.window, "seam").rgba());

    // At its end, the last row stands as far over the rule as the buttons
    // under it.
    auto *view = qvariant_cast<QQuickItem *>(scroll->property("contentItem"));
    QVERIFY(view != nullptr);
    view->setProperty("contentY", view->property("contentHeight").toReal() - view->height());
    QTRY_VERIFY2(qAbs(sceneRect(line).top() - sceneRect(last).bottom() - inset) <= 0.5,
                 qPrintable(QStringLiteral("the last row ends at %1, the rule at %2")
                                .arg(sceneRect(last).bottom()).arg(sceneRect(line).top())));

    // Room for the whole content: no rule.
    dialogWindow->resize(dialogWindow->width(), qMax<int>(tallest, 1400));
    QTRY_VERIFY(!line->isVisible());
    QVERIFY(closeProperties(main));
}

// Properties opens as tall as its kind of item usually is, known before
// its details are read, so the window keeps its height as they show: a
// track down to its ReplayGain rows and the sections under them, and a
// summary short, with Close under its last row (one height for all cut a
// track off under its ReplayGain heading and left a summary's window half
// empty). A size the user gives it, it keeps.
void UiDialogsTest::propertiesOpensAtTheHeightOfItsKind() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QByteArray track = trackPropertiesJson();
    track.replace(R"("albumGain":null,"albumPeak":null)", R"("albumGain":-7.25,"albumPeak":0.999)");
    auto release = std::make_shared<QSemaphore>();
    auto started = std::make_shared<QSemaphore>();
    // A check that fails while the read is held lets it go, before the
    // window and its controller go.
    const auto unblock = qScopeGuard([release] { release->release(); });
    main.properties.m_execute = [=](const QByteArray &, const PropertiesController::CancelFlag &) {
        started->release();
        release->acquire();
        return track;
    };
    QObject *dialog = object(main.window, QStringLiteral("propertiesDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(main.window, "openProperties",
                                      Q_ARG(QVariant, QVariant(trackRequest(QStringLiteral("/fixture/music/Song.flac"))))));
    QVERIFY(waitForDialogWindow(dialog));
    QVERIFY(started->tryAcquire(1, 5000));
    QQuickWindow *dialogWindow = windowOf(dialog);
    QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesLoading")) != nullptr);
    const QSize opening = dialogWindow->size();
    release->release();
    QTRY_VERIFY(!main.properties.loading());

    // The details show in the window as it opened, every section of them.
    QQuickItem *scroll = visibleNamed(dialogWindow, QStringLiteral("propertiesScroll"));
    QQuickItem *last = nullptr;
    QVERIFY(scroll != nullptr);
    QTRY_VERIFY((last = visibleNamed(dialogWindow, QStringLiteral("propertiesSection_library"))) != nullptr
                && !layoutPendingUnder(scroll));
    QCOMPARE(dialogWindow->size(), opening);
    QVERIFY2(visibleNamed(dialogWindow, QStringLiteral("propertiesRow_albumPeak")) != nullptr, "ReplayGain's rows show");
    QVERIFY2(sceneRect(last).bottom() <= sceneRect(scroll).bottom(),
             qPrintable(QStringLiteral("the content ends at %1, below the window's room for it at %2")
                            .arg(sceneRect(last).bottom()).arg(sceneRect(scroll).bottom())));
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesFoldLine")) == nullptr);
    QVERIFY(closeProperties(main));

    // A summary opens short, with Close a little under its last row, and a
    // track tall again.
    // What the backend sends of each: an album's formats, and a library
    // folder's scan, or the whole library's folders', which list it in
    // place of its folders.
    const auto setOf = [](const QString &subject) {
        const bool albumLike = subject == QStringLiteral("album");
        const bool roots = subject == QStringLiteral("root") || subject == QStringLiteral("library");
        // An artist is one artist, which goes without saying.
        const QByteArray artists = subject == QStringLiteral("artist") ? "1" : "2";
        return QByteArrayLiteral(R"j({"kind":"set","trackCount":3,"artistCount":)j") + artists
            + QByteArrayLiteral(R"j(,"albumCount":2,"durationSecs":150,)j"
                   R"j("tracksWithoutDuration":0,"sizeBytes":6000,"outsideLibrary":0,"firstYear":1999,"lastYear":2001,)j"
                   R"j("unreadable":[],"unreadableCount":0,"folders":["/fixture/music/A"],"folderCount":1,)j")
            + (albumLike ? QByteArrayLiteral(R"j("tracksWithAlbumGain":2,)j"
                                             R"j("formats":[{"format":"FLAC","sampleRateHz":44100,"bitDepth":16,"tracks":3}],)j")
                         : QByteArrayLiteral(R"j("tracksWithAlbumGain":null,"formats":null,)j"))
            + (roots ? QByteArrayLiteral(R"j("roots":[{"path":"/fixture/music","name":"Music","lastScannedAt":1700000000},)j"
                                         R"j({"path":"/fixture/more","name":"More","lastScannedAt":1700000000}]})j")
                     : QByteArrayLiteral(R"j("roots":[]})j"));
    };
    const QByteArray set = setOf(QStringLiteral("artist"));
    const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    for (const QString &subject : {QStringLiteral("artist"), QStringLiteral("album"), QStringLiteral("root"),
                                   QStringLiteral("library"), QStringLiteral("selection")}) {
        answerProperties(main, setOf(subject));
        QVERIFY((dialog = openProperties(main, {{QStringLiteral("subject"), subject},
                                                {QStringLiteral("title"), QStringLiteral("One")},
                                                {QStringLiteral("items"), QVariantList{QVariantMap{
                                                     {QStringLiteral("kind"), QStringLiteral("row")},
                                                     {QStringLiteral("key"), QStringLiteral("0")}}}}}))
                != nullptr);
        QQuickItem *close = visibleNamed(dialogWindow, QStringLiteral("propertiesCloseButton"));
        QVERIFY(close != nullptr);
        QTRY_VERIFY2((last = visibleNamed(dialogWindow, QStringLiteral("propertiesSection_")
                                              + sectionIds(dialog).constLast())) != nullptr
                         && !layoutPendingUnder(scroll),
                     qPrintable(subject));
        const QString where = QStringLiteral("%1: %2 tall, the content ends at %3, Close at %4")
                                  .arg(subject).arg(dialogWindow->height()).arg(sceneRect(last).bottom())
                                  .arg(sceneRect(close).top());
        QVERIFY2(dialogWindow->height() < opening.height(), qPrintable(where));
        QVERIFY2(visibleNamed(dialogWindow, QStringLiteral("propertiesFoldLine")) == nullptr, qPrintable(where));
        QVERIFY2(sceneRect(close).top() - sceneRect(last).bottom() <= 4 * gridUnit, qPrintable(where));
        QVERIFY(closeProperties(main));
    }
    answerProperties(main, track);
    QVERIFY((dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")))) != nullptr);
    QCOMPARE(dialogWindow->size(), opening);

    // The user's size it keeps, for every kind, and it opens at its top
    // whatever it was scrolled to as it closed.
    const QSize users(opening.width() + 40, dialogWindow->minimumHeight() + 20);
    dialogWindow->resize(users);
    QTRY_COMPARE(dialogWindow->size(), users);
    auto *view = qvariant_cast<QQuickItem *>(scroll->property("contentItem"));
    QVERIFY(view != nullptr);
    QTRY_VERIFY(view->property("contentHeight").toReal() > view->height());
    view->setProperty("contentY", view->property("contentHeight").toReal() - view->height());
    QTRY_VERIFY(view->property("contentY").toReal() > 0);
    QVERIFY(closeProperties(main));
    answerProperties(main, set);
    QVERIFY((dialog = openProperties(main, {{QStringLiteral("subject"), QStringLiteral("artist")},
                                            {QStringLiteral("title"), QStringLiteral("One")},
                                            {QStringLiteral("items"), QVariantList{QVariantMap{
                                                 {QStringLiteral("kind"), QStringLiteral("row")},
                                                 {QStringLiteral("key"), QStringLiteral("0")}}}}}))
            != nullptr);
    QCOMPARE(dialogWindow->size(), users);
    QTRY_VERIFY(!layoutPendingUnder(scroll));
    QCOMPARE(view->property("contentY").toReal(), 0.0);
    QVERIFY(closeProperties(main));
    answerProperties(main, track);
    QVERIFY((dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")))) != nullptr);
    QCOMPARE(dialogWindow->size(), users);
    QVERIFY(closeProperties(main));
}

void UiDialogsTest::propertiesOpensASummaryWithCloseNearItsLastRow_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << qreal(10);
    QTest::newRow("24 pt") << qreal(24);
}

// An album's, an artist's and a library folder's Properties open with
// Close a little under their last row, about a line and a half of the
// window's font, 20 to 28 px with the default font, and as many lines with
// a larger one (36 to 52 px of bare window stood over Close, and at 24 pt
// 105 to 112 px, as the insets and the buttons grow less than the font).
void UiDialogsTest::propertiesOpensASummaryWithCloseNearItsLastRow() {
    QFETCH(qreal, pointSize);
    // KDE's default font, as the heights are measured in it.
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    const QByteArray contents = QByteArrayLiteral(
        R"j({"kind":"set","trackCount":4,"artistCount":1,"albumCount":2,"durationSecs":900,)j"
        R"j("tracksWithoutDuration":0,"sizeBytes":60000000,"outsideLibrary":0,"firstYear":1999,"lastYear":2006,)j"
        R"j("unreadable":[],"unreadableCount":0,"folders":["/fixture/music/Artist"],"folderCount":1,)j");
    const QMap<QString, QByteArray> sets{
        {QStringLiteral("album"), contents + QByteArrayLiteral(
             R"j("tracksWithAlbumGain":0,"formats":[{"format":"FLAC","sampleRateHz":44100,"bitDepth":16,"tracks":4}],)j"
             R"j("roots":[]})j")},
        {QStringLiteral("artist"), contents + QByteArrayLiteral(R"j("tracksWithAlbumGain":null,"formats":null,"roots":[]})j")},
        {QStringLiteral("root"), contents + QByteArrayLiteral(
             R"j("tracksWithAlbumGain":null,"formats":null,)j"
             R"j("roots":[{"path":"/fixture/music","name":"Music","lastScannedAt":1700000000}]})j")}};
    const qreal line = paletteOf(main.window)->property("gridUnit").toReal();
    for (auto set = sets.cbegin(); set != sets.cend(); ++set) {
        answerProperties(main, set.value());
        QObject *dialog = openProperties(main, {{QStringLiteral("subject"), set.key()},
                                                {QStringLiteral("title"), QStringLiteral("One")},
                                                {QStringLiteral("items"), QVariantList{QVariantMap{
                                                     {QStringLiteral("kind"), QStringLiteral("row")},
                                                     {QStringLiteral("key"), QStringLiteral("0")}}}}});
        QVERIFY(dialog != nullptr);
        QQuickWindow *dialogWindow = windowOf(dialog);
        QQuickItem *scroll = visibleNamed(dialogWindow, QStringLiteral("propertiesScroll"));
        QQuickItem *close = visibleNamed(dialogWindow, QStringLiteral("propertiesCloseButton"));
        QQuickItem *last = nullptr;
        QVERIFY(scroll != nullptr && close != nullptr);
        QTRY_VERIFY2((last = visibleNamed(dialogWindow, QStringLiteral("propertiesSection_")
                                              + sectionIds(dialog).constLast())) != nullptr
                         && !layoutPendingUnder(scroll),
                     qPrintable(set.key()));
        const qreal gap = sceneRect(close).top() - sceneRect(last).bottom();
        const QString where = QStringLiteral("%1: %2 tall, Close %3 px under the last row, a line %4 px")
                                  .arg(set.key()).arg(dialogWindow->height()).arg(gap).arg(line);
        QVERIFY2(visibleNamed(dialogWindow, QStringLiteral("propertiesFoldLine")) == nullptr, qPrintable(where));
        QVERIFY2(gap >= 1.1 * line - 0.5 && gap <= 1.6 * line + 0.5, qPrintable(where));
        QVERIFY(closeProperties(main));
    }
}

void UiDialogsTest::propertiesScrollsFromTheKeyboard_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("default font") << qreal(0);
    QTest::newRow("24 pt") << qreal(24);
}

// What runs on below the buttons scrolls from the keyboard: Tab reaches
// the view, which shows it has the keyboard, and the arrow, Page, Home and
// End keys scroll it, from the view and from the buttons (a plain
// ScrollView took no key, so only a mouse could scroll it). An arrow key
// moves it about a row, a line of the window's font, whatever its size
// (the platform's 18 px moved under half a row at 24 pt).
void UiDialogsTest::propertiesScrollsFromTheKeyboard() {
    QFETCH(qreal, pointSize);
    std::optional<ScopedNotoSans> font;
    if (pointSize > 0) {
        font.emplace(pointSize);
    }
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    answerProperties(main, trackPropertiesJson());
    QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")));
    QVERIFY(dialog != nullptr);
    QQuickWindow *dialogWindow = windowOf(dialog);
    QVERIFY(QTest::qWaitForWindowActive(dialogWindow));
    dialogWindow->resize(dialogWindow->width(), dialogWindow->minimumHeight());
    QTRY_COMPARE(dialogWindow->height(), dialogWindow->minimumHeight());
    QQuickItem *scroll = visibleNamed(dialogWindow, QStringLiteral("propertiesScroll"));
    QVERIFY(scroll != nullptr);
    auto *view = qvariant_cast<QQuickItem *>(scroll->property("contentItem"));
    QVERIFY(view != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(scroll) && view->property("contentHeight").toReal() > view->height() + 100);
    const auto contentY = [view]() { return view->property("contentY").toReal(); };
    const auto end = [view]() { return view->property("contentHeight").toReal() - view->height(); };

    // Tab reaches the view, which shows it has the keyboard.
    QQuickItem *frame = itemsNamed(scroll, QStringLiteral("keyScrollViewFrame")).value(0);
    QVERIFY(frame != nullptr);
    for (int tab = 0; tab < 4 && !scroll->hasActiveFocus(); ++tab) {
        QTest::keyClick(dialogWindow, Qt::Key_Tab);
    }
    QTRY_VERIFY2(scroll->hasActiveFocus(), qPrintable(describe(dialogWindow->activeFocusItem())));
    QVERIFY(scroll->property("framed").toBool());
    QCOMPARE(contentY(), 0.0);
    // The frame stands clear of the text, left of the scroll bar.
    QQuickItem *content = itemsNamed(view, QStringLiteral("propertiesContent")).value(0);
    auto *bar = qvariant_cast<QQuickItem *>(evaluate(scroll, QStringLiteral("ScrollBar.vertical")));
    QVERIFY(content != nullptr && bar != nullptr && bar->isVisible());
    const qreal border = frame->property("border").value<QObject *>()->property("width").toReal();
    const QRectF inner = sceneRect(frame).adjusted(border, border, -border, -border);
    const QString frameAt = QStringLiteral("the frame's inside %1,%2 to %3,%4; the content %5,%6 to %7; the scroll bar from %8")
                                .arg(inner.left()).arg(inner.top()).arg(inner.right()).arg(inner.bottom())
                                .arg(sceneRect(content).left()).arg(sceneRect(content).top()).arg(sceneRect(content).right())
                                .arg(sceneRect(bar).left());
    const qreal clear = 8;
    QVERIFY2(sceneRect(content).left() - inner.left() >= clear && sceneRect(content).top() - inner.top() >= clear
                 && inner.right() - sceneRect(content).right() >= clear && sceneRect(frame).right() <= sceneRect(bar).left(),
             qPrintable(frameAt));
    QTest::keyClick(dialogWindow, Qt::Key_Down);
    QTRY_VERIFY(contentY() > 0);
    const qreal line = paletteOf(main.window)->property("gridUnit").toReal();
    QQuickItem *row = visibleNamed(dialogWindow, QStringLiteral("propertiesRow_size"));
    QVERIFY(row != nullptr);
    QVERIFY2(qAbs(contentY() - line) <= 0.5 && contentY() >= row->height() - 0.5
                 && contentY() <= row->height() + dialog->property("rowSpacing").toReal() + 0.5,
             qPrintable(QStringLiteral("a step of %1 px, a line %2 px, a row %3 px tall")
                            .arg(contentY()).arg(line).arg(row->height())));
    QTest::keyClick(dialogWindow, Qt::Key_End);
    QTRY_COMPARE(contentY(), end());
    QTest::keyClick(dialogWindow, Qt::Key_Home);
    QTRY_COMPARE(contentY(), 0.0);
    QTest::keyClick(dialogWindow, Qt::Key_PageDown);
    QTRY_VERIFY(contentY() > view->height() / 2);
    QTest::keyClick(dialogWindow, Qt::Key_PageUp);
    QTRY_COMPARE(contentY(), 0.0);

    // From the buttons too, which keep the keyboard.
    for (const QString &name : {QStringLiteral("propertiesCloseButton"), QStringLiteral("propertiesOpenFolderButton")}) {
        QQuickItem *button = visibleNamed(dialogWindow, name);
        QVERIFY2(button != nullptr, qPrintable(name));
        button->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY2(button->hasActiveFocus(), qPrintable(name));
        QTest::keyClick(dialogWindow, Qt::Key_End);
        QTRY_COMPARE(contentY(), end());
        QTest::keyClick(dialogWindow, Qt::Key_Up);
        QTRY_VERIFY2(contentY() < end(), qPrintable(name));
        QTest::keyClick(dialogWindow, Qt::Key_Home);
        QTRY_COMPARE(contentY(), 0.0);
        QVERIFY2(button->hasActiveFocus(), qPrintable(name));
        QVERIFY(!scroll->property("framed").toBool());
    }
    QVERIFY(closeProperties(main));
}

// Close, the default button, has the keyboard each time Properties opens,
// as in KDE's dialogs, so Enter closes it (#927: the keyboard stayed on the
// window's root item, and only Escape closed it); the arrow keys still
// scroll the content from it, and from the view Tab reaches, Enter closes it
// too.
void UiDialogsTest::propertiesClosesOnEnterEachTimeItOpens() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    answerProperties(main, trackPropertiesJson());
    QObject *dialog = object(main.window, QStringLiteral("propertiesDialog"));
    QVERIFY(dialog != nullptr);
    QQuickWindow *dialogWindow = windowOf(dialog);
    QVERIFY(dialogWindow != nullptr);
    QSignalSpy rejected(dialog, SIGNAL(rejected()));

    const auto openWithCloseFocused = [&]() {
        if (openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac"))) != dialog
            || !QTest::qWaitForWindowActive(dialogWindow)) {
            return false;
        }
        QQuickItem *close = visibleNamed(dialogWindow, QStringLiteral("propertiesCloseButton"));
        return close != nullptr && QTest::qWaitFor([&]() { return close->hasActiveFocus(); });
    };
    const auto closedBy = [&](int count) {
        return QTest::qWaitFor([&]() { return !dialog->property("visible").toBool(); })
            && rejected.count() == count && main.properties.kind().isEmpty();
    };

    // As it opens, Enter presses Close.
    QVERIFY2(openWithCloseFocused(), qPrintable(describe(dialogWindow->activeFocusItem())));
    QTest::keyClick(dialogWindow, Qt::Key_Return);
    QVERIFY(closedBy(1));

    // Opened again, the same window: Close has the keyboard again, and the
    // arrow keys scroll the content from it while it keeps the keyboard.
    QVERIFY2(openWithCloseFocused(), qPrintable(describe(dialogWindow->activeFocusItem())));
    dialogWindow->resize(dialogWindow->width(), dialogWindow->minimumHeight());
    QTRY_COMPARE(dialogWindow->height(), dialogWindow->minimumHeight());
    QQuickItem *scroll = visibleNamed(dialogWindow, QStringLiteral("propertiesScroll"));
    QQuickItem *close = visibleNamed(dialogWindow, QStringLiteral("propertiesCloseButton"));
    QVERIFY(scroll != nullptr && close != nullptr);
    auto *view = qvariant_cast<QQuickItem *>(scroll->property("contentItem"));
    QVERIFY(view != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(scroll) && view->property("contentHeight").toReal() > view->height() + 100);
    QCOMPARE(view->property("contentY").toReal(), 0.0);
    QTest::keyClick(dialogWindow, Qt::Key_Down);
    QTRY_VERIFY(view->property("contentY").toReal() > 0);
    QTest::keyClick(dialogWindow, Qt::Key_Home);
    QTRY_COMPARE(view->property("contentY").toReal(), 0.0);
    QVERIFY(close->hasActiveFocus());
    QVERIFY(dialog->property("visible").toBool());

    // From the view Tab reaches, Enter presses Close too.
    for (int tab = 0; tab < 4 && !scroll->hasActiveFocus(); ++tab) {
        QTest::keyClick(dialogWindow, Qt::Key_Tab);
    }
    QTRY_VERIFY2(scroll->hasActiveFocus(), qPrintable(describe(dialogWindow->activeFocusItem())));
    QTest::keyClick(dialogWindow, Qt::Key_Return);
    QVERIFY(closedBy(2));

    // Closed with the view holding the keyboard, it opens with Close
    // holding it again, and the keypad's Enter presses it.
    QVERIFY2(openWithCloseFocused(), qPrintable(describe(dialogWindow->activeFocusItem())));
    QTest::keyClick(dialogWindow, Qt::Key_Enter, Qt::KeypadModifier);
    QVERIFY(closedBy(3));
}

void UiDialogsTest::propertiesOpensOnWholeRows_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("default font") << qreal(0);
    QTest::newRow("24 pt") << qreal(24);
}

namespace {

// What of Properties' content its view cuts at its bottom as it opens: a
// heading or a row the bottom runs through, a heading that shows with none
// of its rows, or a row left out that would fit over the rule with the
// opening's room, a pixel (Album peak, which fitted with 8 px to
// spare, was left out for the end's 18); empty if none.
QString propertiesFoldFault(QQuickItem *scroll) {
    const qreal top = sceneRect(qvariant_cast<QQuickItem *>(scroll->property("contentItem"))).top();
    const qreal bottom = top + scroll->property("shownHeight").toReal();
    const qreal fits = top + scroll->property("room").toReal() - scroll->property("openingRoom").toReal();
    const auto cut = [bottom](QQuickItem *item) {
        const QRectF rect = sceneRect(item);
        return rect.top() < bottom - 0.5 && rect.bottom() > bottom + 0.5;
    };
    QString fault;
    QList<QQuickItem *> sections;
    std::function<void(QQuickItem *)> walk = [&](QQuickItem *item) {
        if (item->isVisible() && item->objectName().startsWith(QStringLiteral("propertiesSection_"))) {
            sections << item;
            return;
        }
        for (QQuickItem *child : item->childItems()) {
            walk(child);
        }
    };
    walk(scroll);
    for (QQuickItem *section : std::as_const(sections)) {
        QQuickItem *heading = itemsNamed(section, QStringLiteral("propertiesSectionTitle")).value(0);
        QList<QQuickItem *> rows;
        for (QQuickItem *child : section->childItems()) {
            if (child->isVisible() && child->objectName().startsWith(QStringLiteral("propertiesRow_"))) {
                rows << child;
            }
        }
        std::sort(rows.begin(), rows.end(), [](QQuickItem *a, QQuickItem *b) { return a->y() < b->y(); });
        if (heading == nullptr || rows.isEmpty()) {
            return QStringLiteral("%1 has no heading or no rows").arg(section->objectName());
        }
        const QString title = heading->property("text").toString();
        if (cut(heading)) {
            fault += QStringLiteral("%1's heading is cut; ").arg(title);
        }
        if (sceneRect(heading).top() < bottom - 0.5 && sceneRect(rows.first()).bottom() > bottom + 0.5) {
            fault += QStringLiteral("%1's heading shows without its first row; ").arg(title);
        }
        for (QQuickItem *row : std::as_const(rows)) {
            if (cut(row)) {
                fault += QStringLiteral("%1's %2 is cut; ").arg(title, row->objectName());
            }
            if (sceneRect(row).top() >= bottom - 0.5 && sceneRect(row).bottom() <= fits - 0.5) {
                fault += QStringLiteral("%1's %2 is left out, though it ends at %3, over %4; ")
                             .arg(title, row->objectName()).arg(sceneRect(row).bottom()).arg(fits);
            }
        }
    }
    return fault;
}

} // namespace

// Properties opens on whole rows. The window opens at its kind's height,
// before the details are read, and keeps it as they show; where that
// height ends inside a heading or a row, or nearer the rule over the
// buttons than a row's spacing, the view ends over it, and over a
// heading whose first row it would leave out (at 24 pt a track opened on
// ReplayGain's heading cut through its letters, alone over the rule, on a
// tag's row cut through, or on a whole row 1 px over the rule); a row that
// fits shows (one that fitted with 8 px to spare was left out for the
// buttons' inset, a bare band as tall as a row over the rule). A height
// the user gives it, the view fills. Whatever the view shows, it spans the
// window from its top to the rule, and so does its scroll bar, with the
// content inset inside it and clear of the scroll bar (the view inset from
// the window's top cut a heading in mid-air, its scroll bar started and
// stopped short in the bare window, and the text ran 3 px under it).
// The track's path takes from one line to many, each a folder's name too
// long to share a line, so the rows under it meet the window's bottom at
// every height a row or a heading can.
void UiDialogsTest::propertiesOpensOnWholeRows() {
    QFETCH(qreal, pointSize);
    std::optional<ScopedNotoSans> font;
    if (pointSize > 0) {
        font.emplace(pointSize);
    }
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QByteArray track = trackPropertiesJson();
    track.replace(R"("albumGain":null,"albumPeak":null)", R"("albumGain":-7.25,"albumPeak":0.999)");
    int trimmed = 0;
    for (int folders = 0; folders <= (pointSize > 0 ? 8 : 24); ++folders) {
        QByteArray path = "/fixture/music";
        for (int i = 0; i < folders; ++i) {
            path += "/Folder " + QByteArray::number(i) + " With a Name Too Long to Share Its Line";
        }
        QByteArray json = track;
        json.replace(R"("path":"/fixture/music/Song.flac")", R"("path":")" + path + R"(/Song.flac")");
        answerProperties(main, json);
        QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")));
        QVERIFY(dialog != nullptr);
        QQuickWindow *dialogWindow = windowOf(dialog);
        QQuickItem *scroll = visibleNamed(dialogWindow, QStringLiteral("propertiesScroll"));
        QQuickItem *line = nullptr;
        QVERIFY(scroll != nullptr);
        QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesSection_library")) != nullptr
                    && !layoutPendingUnder(scroll));
        auto *view = qvariant_cast<QQuickItem *>(scroll->property("contentItem"));
        auto *bar = qvariant_cast<QQuickItem *>(evaluate(scroll, QStringLiteral("ScrollBar.vertical")));
        QQuickItem *content = itemsNamed(view, QStringLiteral("propertiesContent")).value(0);
        QVERIFY(view != nullptr && bar != nullptr && content != nullptr);
        // The scroll bar shows a frame after the content runs on, and the
        // content takes its room.
        line = visibleNamed(dialogWindow, QStringLiteral("propertiesFoldLine"));
        QTRY_VERIFY(bar->isVisible() == (line != nullptr) && !layoutPendingUnder(scroll));
        const qreal room = scroll->property("room").toReal();
        const qreal inset = dialog->property("contentPadding").toReal();
        // How much of the view shows the content.
        const auto shown = [scroll] { return scroll->property("shownHeight").toReal(); };
        const QString where = QStringLiteral("%1 folders: the window %2 tall, the view %3 of %4 shown: ")
                                  .arg(folders).arg(dialogWindow->height()).arg(shown()).arg(room);
        QVERIFY2(propertiesFoldFault(scroll).isEmpty(), qPrintable(where + propertiesFoldFault(scroll)));
        // Never further down than the rule over the buttons.
        QVERIFY2(qAbs(view->height() - room) <= 0.5 && shown() <= room + 0.5, qPrintable(where));
        // What it leaves out, over the inset it keeps from the rule, is
        // less than a heading with its row and the sections' gap.
        QVERIFY2(room - shown() < inset + 4 * qMax<qreal>(dialog->property("rowSpacing").toReal() * 6, 22),
                 qPrintable(where));
        if (line != nullptr) {
            // From the window's top to the rule, the view and its scroll
            // bar, which the content keeps the inset from.
            const QString edges = QStringLiteral("the view from %1, its scroll bar %2 to %3, the rule at %4, "
                                                 "the content's right at %5, the scroll bar's left at %6")
                                      .arg(sceneRect(view).top()).arg(sceneRect(bar).top()).arg(sceneRect(bar).bottom())
                                      .arg(sceneRect(line).top()).arg(sceneRect(content).right()).arg(sceneRect(bar).left());
            QVERIFY2(sceneRect(view).top() == 0.0 && sceneRect(scroll).top() == 0.0 && sceneRect(bar).top() == 0.0
                         && qAbs(sceneRect(bar).bottom() - sceneRect(line).top()) <= 0.5,
                     qPrintable(where + edges));
            QVERIFY2(sceneRect(bar).left() - sceneRect(content).right() >= inset - 0.5, qPrintable(where + edges));
            // The rows it opens on end clear of the rule, a pixel over it at
            // least; a row's spacing hid Track at 24 pt, whose box ended a
            // pixel over the rule, under a bare band as tall as a row.
            QCOMPARE(scroll->property("openingRoom").toReal(), 1.0);
            QVERIFY2(sceneRect(view).top() + shown() <= sceneRect(line).top() - 1.0 + 0.5,
                     qPrintable(where + edges));
        }
        if (shown() < room - 0.5) {
            ++trimmed;
            // The rule still shows over the buttons, the content running on.
            QVERIFY2(line != nullptr, qPrintable(where));
            // Page Down shows next what the view left out, and at the end
            // the last row stands the inset over the rule, as at any size
            // (the view cut short at the opening size ended it that much
            // higher, and Page Down skipped the rows under the cut).
            scroll->forceActiveFocus(Qt::TabFocusReason);
            QTRY_VERIFY(scroll->hasActiveFocus());
            const qreal opened = shown();
            QTest::keyClick(dialogWindow, Qt::Key_PageDown);
            QTRY_VERIFY2(view->property("contentY").toReal() > 0, qPrintable(where));
            QVERIFY2(view->property("contentY").toReal() <= opened + 0.5,
                     qPrintable(where + QStringLiteral("a page down to %1 of %2 shown")
                                            .arg(view->property("contentY").toReal()).arg(opened)));
            QTest::keyClick(dialogWindow, Qt::Key_End);
            QQuickItem *end = visibleNamed(dialogWindow, QStringLiteral("propertiesSection_library"));
            QVERIFY(end != nullptr);
            QTRY_VERIFY2(qAbs(sceneRect(line).top() - inset - sceneRect(end).bottom()) <= 0.5
                             && qAbs(shown() - room) <= 0.5,
                         qPrintable(where + QStringLiteral("at the end, the last row ends at %1, %2 shown")
                                                .arg(sceneRect(end).bottom()).arg(shown())));
            // Page Up, page by page, shows each next to the last, down to
            // the top, which shows less.
            const qreal step = scroll->property("lineStep").toReal();
            for (int page = 0; page < 100 && view->property("contentY").toReal() > 0; ++page) {
                const qreal from = view->property("contentY").toReal();
                QTest::keyClick(dialogWindow, Qt::Key_PageUp);
                QTRY_VERIFY2(view->property("contentY").toReal() < from, qPrintable(where));
                const qreal to = view->property("contentY").toReal();
                QVERIFY2(to + shown() >= from + step - 0.5,
                         qPrintable(where + QStringLiteral("a page up from %1 to %2, %3 shown there")
                                                .arg(from).arg(to).arg(shown())));
            }
            QTRY_COMPARE(shown(), opened);
            // A height of the user's: the view fills it. Given back the
            // height it opened at, it ends over the cut row again.
            const QSize opening = dialogWindow->size();
            dialogWindow->resize(opening.width(), opening.height() - 1);
            QTRY_VERIFY2(qAbs(shown() - scroll->property("room").toReal()) <= 0.5, qPrintable(where));
            dialogWindow->resize(opening);
            QTRY_COMPARE(shown(), opened);
        }
        QVERIFY(closeProperties(main));
    }
    // Some heights fell inside a row or a heading.
    QVERIFY2(trimmed > 0, "no opening height ended inside a row");
}

void UiDialogsTest::propertiesSetsItsHeaderApartAndItsSectionsByTheFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("default font") << qreal(0);
    QTest::newRow("24 pt") << qreal(24);
}

// The item's name and kind stand a step further from the first section
// than the sections from each other, as the window's subject rather than a
// section of it; the sections are 12 px apart with the default font, and
// further apart with a larger one (12 px between 44 px lines ran them
// together at 24 pt).
void UiDialogsTest::propertiesSetsItsHeaderApartAndItsSectionsByTheFont() {
    QFETCH(qreal, pointSize);
    std::optional<ScopedNotoSans> font;
    if (pointSize > 0) {
        font.emplace(pointSize);
    }
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    answerProperties(main, trackPropertiesJson());
    QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")));
    QVERIFY(dialog != nullptr);
    QQuickWindow *dialogWindow = windowOf(dialog);
    QQuickItem *header = nullptr;
    QQuickItem *file = nullptr;
    QQuickItem *audio = nullptr;
    QTRY_VERIFY((header = visibleNamed(dialogWindow, QStringLiteral("propertiesHeader"))) != nullptr
                && (file = visibleNamed(dialogWindow, QStringLiteral("propertiesSection_file"))) != nullptr
                && (audio = visibleNamed(dialogWindow, QStringLiteral("propertiesSection_audio"))) != nullptr
                && !layoutPendingUnder(header->parentItem()));
    QQuickItem *fileTitle = itemsNamed(file, QStringLiteral("propertiesSectionTitle")).value(0);
    QQuickItem *audioTitle = itemsNamed(audio, QStringLiteral("propertiesSectionTitle")).value(0);
    QVERIFY(fileTitle != nullptr && audioTitle != nullptr);
    const qreal headerGap = sceneRect(fileTitle).top() - sceneRect(header).bottom();
    const qreal sectionGap = sceneRect(audioTitle).top() - sceneRect(file).bottom();
    const qreal fontScale = paletteOf(main.window)->property("fontScale").toReal();
    const QString gaps = QStringLiteral("%1 px under the header, %2 px between sections, at %3 times the font")
                             .arg(headerGap).arg(sectionGap).arg(fontScale);
    if (pointSize > 0) {
        QVERIFY2(fontScale > 2, qPrintable(gaps));
    }
    QVERIFY2(qAbs(sectionGap - qRound(8 * fontScale) - qRound(4 * fontScale)) <= 0.5, qPrintable(gaps));
    QVERIFY2(headerGap > sectionGap && headerGap <= sectionGap * 1.75, qPrintable(gaps));
    QVERIFY(closeProperties(main));
}

void UiDialogsTest::propertiesSpacesItsRowsAndColumnsByTheFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<qreal>("rowGap");
    QTest::addColumn<qreal>("labelGap");
    QTest::newRow("default font") << qreal(0) << qreal(4) << qreal(8);
    QTest::newRow("24 pt") << qreal(24) << qreal(8) << qreal(16);
}

// A section's rows and a row's label and value stand further apart with a
// larger font, up to twice the default font's 4 and 8 px, which stay as
// they were (at 24 pt, 4 px between 44 px lines ran a wrapped path into
// the next row, and 8 px ran each label into its value); and the labels'
// column grows within bounds that grow with the font.
void UiDialogsTest::propertiesSpacesItsRowsAndColumnsByTheFont() {
    QFETCH(qreal, pointSize);
    QFETCH(qreal, rowGap);
    QFETCH(qreal, labelGap);
    std::optional<ScopedNotoSans> font;
    if (pointSize > 0) {
        font.emplace(pointSize);
    }
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    answerProperties(main, trackPropertiesJson());
    QObject *dialog = openProperties(main, trackRequest(QStringLiteral("/fixture/music/Song.flac")));
    QVERIFY(dialog != nullptr);
    QQuickWindow *dialogWindow = windowOf(dialog);
    QQuickItem *format = nullptr;
    QQuickItem *length = nullptr;
    QTRY_VERIFY((format = visibleNamed(dialogWindow, QStringLiteral("propertiesRow_format"))) != nullptr
                && (length = visibleNamed(dialogWindow, QStringLiteral("propertiesRow_length"))) != nullptr
                && !layoutPendingUnder(format->parentItem()));
    QQuickItem *label = itemsNamed(format, QStringLiteral("propertiesRowLabel")).value(0);
    QQuickItem *value = itemsNamed(format, QStringLiteral("propertiesRowValue")).value(0);
    QVERIFY(label != nullptr && value != nullptr);
    const qreal fontScale = paletteOf(main.window)->property("fontScale").toReal();
    const QString gaps = QStringLiteral("%1 px between rows, %2 px from a label to its value, at %3 times the font")
                             .arg(sceneRect(length).top() - sceneRect(format).bottom())
                             .arg(sceneRect(value).left() - sceneRect(label).right()).arg(fontScale);
    if (pointSize > 0) {
        QVERIFY2(fontScale > 2, qPrintable(gaps));
    }
    QVERIFY2(qAbs(sceneRect(length).top() - sceneRect(format).bottom() - rowGap) <= 0.5, qPrintable(gaps));
    QVERIFY2(qAbs(sceneRect(value).left() - sceneRect(label).right() - labelGap) <= 0.5, qPrintable(gaps));
    // Grid units of the window's font, as tall as a line of it.
    const qreal gridUnit = paletteOf(main.window)->property("gridUnit").toReal();
    QVERIFY2(label->width() >= 5 * gridUnit - 0.5 && label->width() <= 12 * gridUnit + 0.5,
             qPrintable(QStringLiteral("the labels' column is %1 px wide, the grid unit %2 px")
                            .arg(label->width()).arg(gridUnit)));
    QVERIFY(closeProperties(main));
}

void UiDialogsTest::propertiesIsNeverNarrowerThanItsButtons_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("default font") << qreal(0);
    QTest::newRow("24 pt") << qreal(24);
}

// Properties can be made no narrower than its buttons: a track's Open
// Containing Folder and Close, and another item's Close alone. At 24 pt
// the two took about 634 px, and a minimum of 24 grid units, 432 px, let
// the user cut them off.
void UiDialogsTest::propertiesIsNeverNarrowerThanItsButtons() {
    QFETCH(qreal, pointSize);
    std::optional<ScopedNotoSans> font;
    if (pointSize > 0) {
        font.emplace(pointSize);
    }
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    const QByteArray album = QByteArrayLiteral(
        R"j({"kind":"set","trackCount":1,"artistCount":1,"albumCount":1,"durationSecs":60,)j"
        R"j("tracksWithoutDuration":0,"sizeBytes":6000,"outsideLibrary":0,"firstYear":1999,"lastYear":1999,)j"
        R"j("unreadable":[],"unreadableCount":0,"folders":["/fixture/music/A"],"folderCount":1,)j"
        R"j("tracksWithAlbumGain":0,"formats":[],"roots":[]})j");
    struct Case { QString name; QByteArray json; QVariantMap request; bool openFolder; };
    const QList<Case> cases{
        {QStringLiteral("track"), trackPropertiesJson(), trackRequest(QStringLiteral("/fixture/music/Song.flac")), true},
        {QStringLiteral("album"), album,
         {{QStringLiteral("subject"), QStringLiteral("album")}, {QStringLiteral("title"), QStringLiteral("One")},
          {QStringLiteral("items"), QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("row")},
                                                             {QStringLiteral("key"), QStringLiteral("0")}}}}},
         false}};
    for (const Case &test : cases) {
        answerProperties(main, test.json);
        QObject *dialog = openProperties(main, test.request);
        QVERIFY2(dialog != nullptr, qPrintable(test.name));
        QQuickWindow *dialogWindow = windowOf(dialog);
        auto *footer = qvariant_cast<QQuickItem *>(dialog->property("footer"));
        QVERIFY2(footer != nullptr, qPrintable(test.name));
        QTRY_VERIFY2((visibleNamed(dialogWindow, QStringLiteral("propertiesOpenFolderButton")) != nullptr)
                         == test.openFolder
                         && !layoutPendingUnder(footer),
                     qPrintable(test.name));
        const QString where = QStringLiteral("%1: a minimum of %2 px, buttons %3 px wide")
                                  .arg(test.name).arg(dialogWindow->minimumWidth()).arg(footer->implicitWidth());
        QVERIFY2(dialogWindow->minimumWidth() >= footer->implicitWidth(), qPrintable(where));
        QVERIFY2(dialogWindow->width() >= footer->implicitWidth(), qPrintable(where));
        QVERIFY(closeProperties(main));
    }
}

// Configure Ferrous, About and About KDE are windows of their own, as
// KConfigDialog and KAboutApplicationDialog (About KDE too, so the two
// About dialogs are one model): KWin's title bar, no title or close button
// of their own and no dimmed main window; above the main window, which they
// block, resizable, and keeping the user's size. Escape and the title bar's
// close button reject them, and the main window gets the keyboard back.
void UiDialogsTest::configureAndAboutAreWindowsOfTheirOwn() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    auto *overlay = qvariant_cast<QQuickItem *>(window->property("overlayHost"));
    QVERIFY(overlay != nullptr);
    QQuickItem *queue = visibleNamed(window, QStringLiteral("playlistView"));
    QVERIFY(queue != nullptr);

    struct Case { const char *name; QString title; };
    for (const Case &test : {Case{"preferencesDialog", QStringLiteral("Configure \u2014 Ferrous")},
                             Case{"aboutDialog", QStringLiteral("About Ferrous")},
                             Case{"aboutKdeDialog", QStringLiteral("About KDE")}}) {
        const QByteArray at(test.name);
        queue->forceActiveFocus(Qt::OtherFocusReason);
        QTRY_VERIFY2(queue->hasActiveFocus(), at.constData());
        QObject *dialog = object(window, QString::fromLatin1(test.name));
        QVERIFY2(dialog != nullptr, at.constData());
        QQuickWindow *dialogWindow = windowOf(dialog);
        QVERIFY2(dialogWindow != nullptr, at.constData());
        QVERIFY2(!dialogWindow->isVisible(), at.constData());
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY2(waitForDialogWindow(dialog), at.constData());

        // A top-level dialog window over the main window, modal to the
        // app, with the caption in KWin's title bar only.
        QVERIFY2(dialogWindow->isTopLevel(), at.constData());
        QCOMPARE(dialogWindow->transientParent(), window);
        QCOMPARE(dialogWindow->modality(), Qt::ApplicationModal);
        QCOMPARE(dialogWindow->flags() & Qt::WindowType_Mask, Qt::Dialog);
        QCOMPARE(dialogWindow->title(), test.title);
        QVERIFY2(textsHolding(dialogWindow->contentItem(), test.title).isEmpty(),
                 qPrintable(textsHolding(dialogWindow->contentItem(), test.title).join(QLatin1Char('\n'))));
        for (const QString &name : {QStringLiteral("dialogHeaderTitle"), QStringLiteral("dialogHeaderCloseButton")}) {
            QVERIFY2(itemsNamed(dialogWindow->contentItem(), name).isEmpty(), qPrintable(name));
        }
        // Nothing over the main window, which is not dimmed: only the
        // empty popup that blocks its shortcuts.
        for (QQuickItem *item : overlay->childItems()) {
            QVERIFY2(!item->isVisible() || item->width() * item->height() == 0,
                     qPrintable(QStringLiteral("%1: %2").arg(QString::fromLatin1(at), describe(item))));
        }
        // Resizable, from a minimum that holds its content, and shown at
        // the size its content asks for.
        QVERIFY2(dialogWindow->minimumWidth() > 0 && dialogWindow->minimumHeight() > 0, at.constData());
        QVERIFY2(dialogWindow->maximumWidth() > dialogWindow->minimumWidth()
                     && dialogWindow->maximumHeight() > dialogWindow->minimumHeight(), at.constData());
        QCOMPARE(dialogWindow->width(),
                 qMax(dialogWindow->minimumWidth(), qCeil(dialog->property("defaultWidth").toReal())));
        QCOMPARE(dialogWindow->height(),
                 qMax(dialogWindow->minimumHeight(), qCeil(dialog->property("defaultHeight").toReal())));
        QVERIFY2(dialogWindow->width() >= dialogWindow->minimumWidth()
                     && dialogWindow->height() >= dialogWindow->minimumHeight(), at.constData());

        // Escape rejects it, and the main window has the keyboard again,
        // where it was.
        QSignalSpy rejected(dialog, SIGNAL(rejected()));
        QTest::keyClick(dialogWindow, Qt::Key_Escape);
        QTRY_VERIFY2(!dialogWindow->isVisible(), at.constData());
        QCOMPARE(rejected.count(), 1);
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTRY_VERIFY2(queue->hasActiveFocus(), at.constData());

        // The size the user gives it stays when it opens again.
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY2(waitForDialogWindow(dialog), at.constData());
        const QSize resized(dialogWindow->width() + 120, dialogWindow->height() + 40);
        dialogWindow->resize(resized);
        QTRY_COMPARE(dialogWindow->size(), resized);
        // The title bar's close button: a Cancel, which hides the window.
        dialogWindow->close();
        QTRY_VERIFY2(!dialogWindow->isVisible(), at.constData());
        QCOMPARE(rejected.count(), 2);
        QVERIFY(QTest::qWaitForWindowActive(window));
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY2(waitForDialogWindow(dialog), at.constData());
        QCOMPARE(dialogWindow->size(), resized);
        QVERIFY(reject(dialog));
        QVERIFY(QTest::qWaitForWindowActive(window));
    }

    // Closed by its title bar's button, Configure drops what was not
    // applied.
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("libraryWatchEnabled", true));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *watch = nullptr;
    QTRY_VERIFY((watch = visibleNamed(prefs, QStringLiteral("libraryWatchCheckBox"))) != nullptr);
    click(prefs, watch);
    QTRY_VERIFY(dialog->property("modified").toBool());
    prefs->close();
    QTRY_VERIFY(!prefs->isVisible());
    QVERIFY(bridge->property("libraryWatchEnabled").toBool());
    QVERIFY(openPreferences(window, kLibraryPage) != nullptr);
    QVERIFY(!dialog->property("modified").toBool());
    QTRY_VERIFY(watch->property("checked").toBool());
    QVERIFY(reject(dialog));
}

// Configure Ferrous lays its pages out as KDE's settings dialogs do, at the
// default font: each check opens it, and it opens at its default size
// until the last, which makes it as narrow as it goes.
void UiDialogsTest::configureLaysOutItsPages() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkConfigurePageList(window); }, [&] { checkConfigurePageIcons(window, 0); },
               [&] { checkConfigureListRowsAreAlike(window); }, [&] { checkConfigureHelpTextAndSliderRange(window); },
               [&] { checkConfigureGroupsItsSettingsOnFourPages(window); },
               [&] { checkConfigureLabelsEndAtOnePlaceOnEveryPage(window); },
               [&] { checkConfigureFitsItsPagesAtAnyWidth(window); }});
}

// A list of the pages with KConfigDialog's caption, General first as in
// KDE's applications, and its buttons in KDE's order. Configure first opens
// on General (it opened on Library, with General third).
void UiDialogsTest::checkConfigurePageList(QQuickWindow *window) {
    // As Settings › Configure Ferrous opens it.
    QObject *dialog = object(window, QStringLiteral("preferencesDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QCOMPARE(dialog->property("pageIndex").toInt(), kGeneralPage);
    QCOMPARE(dialog->property("pageTitles").toStringList().value(kGeneralPage), QStringLiteral("General"));
    QQuickWindow *prefs = windowOf(dialog);
    // KConfigDialog's caption.
    QCOMPARE(dialog->property("title").toString(), QStringLiteral("Configure \u2014 Ferrous"));

    // A 176 px list of the four pages on the view colour, the selected one
    // a full-row tint.
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("preferencesPageList"));
    QVERIFY(list != nullptr);
    QCOMPARE(list->width(), 176.0);
    QCOMPARE(hex(list->parentItem()->property("color").value<QColor>()), hex(tokenOf(window, "view")));
    const QStringList pages{QStringLiteral("General"), QStringLiteral("Library"), QStringLiteral("Playback"),
                            QStringLiteral("Visualization"), QStringLiteral("Last.fm")};
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    // General's page shows as it opens.
    QQuickItem *opened = configurePage(stack, kGeneralPage);
    QVERIFY(opened != nullptr && opened->isVisible());
    QCOMPARE(opened->objectName(), QStringLiteral("preferencesGeneralPage"));
    for (int i = 0; i < pages.size(); ++i) {
        QQuickItem *row = visibleNamed(prefs, QStringLiteral("preferencesPage_%1").arg(i));
        QVERIFY(row != nullptr);
        QCOMPARE(row->property("text").toString(), pages[i]);
        QCOMPARE(row->width(), list->width());
        click(prefs, row);
        QTRY_COMPARE(stack->property("currentIndex").toInt(), i);
        // The page's title, an 18 px semibold heading, on the content edge.
        QQuickItem *page = configurePage(stack, i);
        QQuickItem *title = itemsNamed(page, QStringLiteral("preferencesPageTitle")).value(0);
        QVERIFY(title != nullptr);
        QCOMPARE(title->property("text").toString(), pages[i]);
        const QFont font = title->property("font").value<QFont>();
        QCOMPARE(font.weight(), QFont::DemiBold);
        // A level 1 heading, as About's name: 18 px with the default 10 pt
        // font, clearly over the groups' semibold 13 px (at 15 px the two
        // ranks were 2 px apart). It was 1.3 times the font, off the scale
        // of the other headings.
        QCOMPARE(font.pointSizeF(), paletteOf(window)->property("basePointSize").toReal() * 1.35);
        QCOMPARE(font.pointSizeF(), evaluate(paletteOf(window), QStringLiteral("headingPointSize(1)")).toReal());
        QCOMPARE(sceneRect(title).left(), sceneRect(page).left() + page->property("pageSideInset").toReal());
        QQuickItem *tint = itemsNamed(row, QStringLiteral("rowBackgroundTint")).value(0);
        QVERIFY(tint != nullptr && tint->isVisible());
        QCOMPARE(tint->width(), row->width());
        // The dialog is as tall as its tallest page: none scrolls, so
        // none hides its last line.
        QVERIFY2(page->property("contentHeight").toReal() <= page->height() + 0.5,
                 qPrintable(QStringLiteral("%1: %2 of %3").arg(pages[i])
                                .arg(page->property("contentHeight").toReal()).arg(page->height())));
    }

    // Defaults on the left; OK, Apply and Cancel on the right, in that order.
    QQuickItem *defaults = visibleNamed(prefs, QStringLiteral("preferencesDefaultsButton"));
    QQuickItem *ok = visibleNamed(prefs, QStringLiteral("preferencesOkButton"));
    QQuickItem *apply = visibleNamed(prefs, QStringLiteral("preferencesApplyButton"));
    QQuickItem *cancel = visibleNamed(prefs, QStringLiteral("preferencesCancelButton"));
    QVERIFY(defaults != nullptr && ok != nullptr && apply != nullptr && cancel != nullptr);
    QVERIFY(sceneRect(defaults).right() < sceneRect(ok).left());
    QVERIFY(sceneRect(ok).right() < sceneRect(apply).left());
    QVERIFY(sceneRect(apply).right() < sceneRect(cancel).left());
    const QRectF footer = sceneRect(qvariant_cast<QQuickItem *>(dialog->property("footer")));
    QVERIFY(sceneRect(defaults).right() < footer.center().x());
    QVERIFY(sceneRect(ok).left() > footer.center().x());
    // OK is the default button.
    QVERIFY(evaluate(ok, QStringLiteral("Accessible.defaultButton")).toBool());
    QVERIFY(!apply->property("enabled").toBool());
    QTest::keyClick(prefs, Qt::Key_Escape);
    QTRY_VERIFY(!dialog->property("visible").toBool());
}

// The page list's icons are as large as their titles' font calls for,
// Kirigami's size for labels: 16 px with the default font, larger at 24 pt
// (at a fixed 16 px they were small beside 24 pt titles), and drawn in the
// text's colour at either size. The list is as wide
// as a row with its icon and its longest title needs, centred on the row.
void UiDialogsTest::checkConfigurePageIcons(QQuickWindow *window, qreal pointSize) {
    QObject *dialog = openPreferences(window, kGeneralPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("preferencesPageList"));
    QVERIFY(list != nullptr);
    const qreal forLabels = evaluate(dialog, QStringLiteral("Kirigami.Units.iconSizes.sizeForLabels")).toReal();
    if (pointSize > 0) {
        QVERIFY2(forLabels > 16, qPrintable(QString::number(forLabels)));
    } else {
        QCOMPARE(forLabels, 16.0);
        QCOMPARE(list->width(), 176.0);
    }
    for (int index = 0; index < 5; ++index) {
        QQuickItem *row = visibleNamed(prefs, QStringLiteral("preferencesPage_%1").arg(index));
        QVERIFY(row != nullptr);
        QQuickItem *icon = itemsNamed(row, QStringLiteral("preferencesPageIcon")).value(0);
        QVERIFY(icon != nullptr);
        QTRY_VERIFY(!layoutPending(row));
        QCOMPARE(icon->width(), forLabels);
        QCOMPARE(icon->height(), forLabels);
        QVERIFY2(within(sceneRect(icon), sceneRect(row)), qPrintable(describeItem(icon)));
        // The title is whole beside it.
        QQuickItem *title = nullptr;
        for (QQuickItem *child : icon->parentItem()->childItems()) {
            if (child != icon && child->property("text").isValid()) {
                title = child;
            }
        }
        QVERIFY(title != nullptr);
        QVERIFY2(!title->property("truncated").toBool(), qPrintable(describeItem(title)));
        QVERIFY(sceneRect(title).left() > sceneRect(icon).right());
        // Drawn in the text's colour alone, at either size: no full-colour
        // icon in the list.
        const QImage shown = prefs->grabWindow().convertToFormat(QImage::Format_RGB32);
        const qreal dpr = shown.devicePixelRatio();
        const QRect iconPixels = QRectF(sceneRect(icon).topLeft() * dpr, sceneRect(icon).size() * dpr).toRect();
        int saturated = 0;
        for (int y = iconPixels.top(); y <= iconPixels.bottom(); ++y) {
            for (int x = iconPixels.left(); x <= iconPixels.right(); ++x) {
                saturated += QColor(shown.pixel(x, y)).hsvSaturation() > 80;
            }
        }
        QVERIFY2(saturated == 0, qPrintable(QStringLiteral("%1: %2 coloured pixels")
                                                .arg(row->property("text").toString()).arg(saturated)));
    }
    QVERIFY(reject(dialog));
}

// Every row of Configure's lists has its text on the same line within it,
// the last as the others, and centred on it (the style gives every row
// but a list's last a bottom padding, which the rows' `padding: 0` left,
// so the others' text sat 2 px above Last.fm's and the last folder's).
void UiDialogsTest::checkConfigureListRowsAreAlike(QQuickWindow *window) {
    QVERIFY(bridgeOf(window)->setProperty("libraryRootEntries", QVariantList{
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/one")}, {QStringLiteral("name"), QStringLiteral("One")},
                    {QStringLiteral("trackCount"), 3}},
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/two")}, {QStringLiteral("trackCount"), 5}},
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/three")}, {QStringLiteral("trackCount"), 7}},
    }));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);

    // Where a text's baseline is in its row, and how far its middle is
    // from the row's.
    const auto baselineIn = [](QQuickItem *text, QQuickItem *row) {
        return sceneRect(text).top() + text->property("baselineOffset").toReal() - sceneRect(row).top();
    };
    const auto offCentre = [](QQuickItem *item, QQuickItem *row) {
        return sceneRect(item).center().y() - sceneRect(row).center().y();
    };

    // The pages: each title on one baseline in its row, the title and the
    // icon on the row's middle.
    QList<qreal> baselines;
    for (int index = 0; index < 5; ++index) {
        QQuickItem *row = visibleNamed(prefs, QStringLiteral("preferencesPage_%1").arg(index));
        QVERIFY(row != nullptr);
        QTRY_VERIFY(!layoutPending(row));
        QQuickItem *title = itemsNamed(row, QStringLiteral("preferencesPageListTitle")).value(0);
        QQuickItem *icon = itemsNamed(row, QStringLiteral("preferencesPageIcon")).value(0);
        QVERIFY(title != nullptr && icon != nullptr);
        QCOMPARE(row->property("bottomPadding").toReal(), 0.0);
        QVERIFY2(qAbs(offCentre(title, row)) <= 0.5, qPrintable(describeItem(title)));
        QVERIFY2(qAbs(offCentre(icon, row)) <= 0.5, qPrintable(describeItem(icon)));
        baselines << baselineIn(title, row);
    }
    for (qreal baseline : baselines) {
        QCOMPARE(baseline, baselines.constFirst());
    }

    // The library's folders: each path on one baseline in its row, its
    // line on the row's middle.
    QQuickItem *list = nullptr;
    QTRY_VERIFY((list = visibleNamed(prefs, QStringLiteral("libraryRootList"))) != nullptr);
    QTRY_COMPARE(itemsNamed(list, QStringLiteral("libraryRootRow")).size(), 3);
    baselines.clear();
    for (QQuickItem *row : itemsNamed(list, QStringLiteral("libraryRootRow"))) {
        QTRY_VERIFY(!layoutPending(row));
        QQuickItem *path = itemsNamed(row, QStringLiteral("libraryRootPath")).value(0);
        QVERIFY(path != nullptr);
        QVERIFY2(qAbs(offCentre(path, row)) <= 0.5, qPrintable(describeItem(path)));
        baselines << baselineIn(path, row);
    }
    for (qreal baseline : baselines) {
        QCOMPARE(baseline, baselines.constFirst());
    }
    QVERIFY(reject(dialog));
}

// The library's folders have their paths in one column: the names' column is
// as wide as the widest name, up to 8 grid units scaled with the font
// (UiPalette.scaledSize), so every path starts at one x, a row without a
// name included, rather than where its own name ends. A single folder's row
// is as it was, and a list without names has no names' column.
void UiDialogsTest::checkLibraryFolderPathsShareOneColumn(QQuickWindow *window, qreal pointSize) {
    QObject *bridge = bridgeOf(window);
    const auto folder = [](const QString &path, const QString &name) {
        QVariantMap entry{{QStringLiteral("path"), path}, {QStringLiteral("trackCount"), 3}};
        if (!name.isEmpty()) {
            entry.insert(QStringLiteral("name"), name);
        }
        return entry;
    };
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{
        folder(QStringLiteral("/fixture/one"), QStringLiteral("Shelf")),
        folder(QStringLiteral("/fixture/two"), QStringLiteral("Second Shelf Wide")),
        folder(QStringLiteral("/fixture/three"), QString()),
        folder(QStringLiteral("/fixture/four"), QStringLiteral("Mid Shelf")),
    }));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    // The cap is in Kirigami's grid units, scaled with the font, as the
    // page sets it.
    const qreal nameCap = evaluate(dialog, QStringLiteral("uiPalette.scaledSize(Kirigami.Units.gridUnit * 8)")).toReal();
    QVERIFY(nameCap > 0);
    if (pointSize <= 0) {
        QCOMPARE(nameCap, 8 * evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal());
    }
    QQuickItem *list = nullptr;
    QTRY_VERIFY((list = visibleNamed(prefs, QStringLiteral("libraryRootList"))) != nullptr);

    struct Row {
        QQuickItem *icon = nullptr;
        QQuickItem *name = nullptr;
        QQuickItem *path = nullptr;
    };
    // The rows in the list's order, once laid out.
    const auto rowsOf = [&](int count) {
        QList<Row> rows;
        QList<QQuickItem *> items = itemsNamed(list, QStringLiteral("libraryRootRow"));
        if (items.size() != count) {
            return rows;
        }
        std::sort(items.begin(), items.end(), [](QQuickItem *a, QQuickItem *b) { return a->y() < b->y(); });
        for (QQuickItem *item : items) {
            if (layoutPending(item)) {
                return QList<Row>();
            }
            Row row;
            row.name = itemsNamed(item, QStringLiteral("libraryRootName")).value(0);
            row.path = itemsNamed(item, QStringLiteral("libraryRootPath")).value(0);
            row.icon = itemsNamed(item, QStringLiteral("libraryRootIcon")).value(0);
            rows << row;
        }
        return rows;
    };

    // Four folders, one without a name: every path at one x, the widest
    // name whole, its path the row spacing after it.
    QList<Row> rows;
    QTRY_VERIFY((rows = rowsOf(4)).size() == 4);
    const qreal pathX = sceneRect(rows.at(0).path).left();
    const qreal column = std::min(rows.at(1).name->implicitWidth(), nameCap);
    for (const Row &row : rows) {
        QVERIFY2(qAbs(sceneRect(row.path).left() - pathX) < 0.5, qPrintable(describeItem(row.path)));
        QVERIFY2(row.name->isVisible(), qPrintable(describeItem(row.name)));
        QVERIFY2(qAbs(row.name->width() - column) < 0.5, qPrintable(describeItem(row.name)));
        // A name elides only past the cap.
        QCOMPARE(row.name->property("truncated").toBool(), row.name->implicitWidth() > nameCap + 0.5);
    }
    QCOMPARE(rows.at(1).name->property("text").toString(), QStringLiteral("Second Shelf Wide"));
    QCOMPARE(rows.at(2).name->property("text").toString(), QString());
    // The unnamed row's path is its only text: in the text's colour.
    QCOMPARE(hex(rows.at(2).path->property("color").value<QColor>()), hex(tokenOf(window, "text")));

    // A name wider than the cap elides at that width, and the paths follow
    // it.
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{
        folder(QStringLiteral("/fixture/one"), QStringLiteral("Shelf")),
        folder(QStringLiteral("/fixture/two"),
               QStringLiteral("A Folder Name Far Wider Than Any Column Should Ever Be")),
    }));
    QTRY_VERIFY((rows = rowsOf(2)).size() == 2);
    QTRY_VERIFY(rows.at(1).name->property("truncated").toBool());
    QVERIFY2(qAbs(rows.at(1).name->width() - nameCap) < 0.5, qPrintable(describeItem(rows.at(1).name)));
    QVERIFY2(qAbs(sceneRect(rows.at(0).path).left() - sceneRect(rows.at(1).path).left()) < 0.5,
             qPrintable(describeItem(rows.at(0).path)));

    // A single folder: its name as wide as it is, the path after it.
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{
        folder(QStringLiteral("/fixture/one"), QStringLiteral("Shelf")),
    }));
    QTRY_VERIFY((rows = rowsOf(1)).size() == 1);
    QQuickItem *single = rows.at(0).name;
    QTRY_VERIFY(qAbs(single->width() - single->implicitWidth()) <= 1);
    QVERIFY(!single->property("truncated").toBool());
    const qreal iconToName = sceneRect(single).left() - sceneRect(rows.at(0).icon).right();

    // Without names, no names' column: the path where a name would start.
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{
        folder(QStringLiteral("/fixture/one"), QString()),
        folder(QStringLiteral("/fixture/two"), QString()),
    }));
    QTRY_VERIFY((rows = rowsOf(2)).size() == 2);
    for (const Row &row : rows) {
        QVERIFY2(!row.name->isVisible(), qPrintable(describeItem(row.name)));
        QVERIFY(row.icon != nullptr);
        QVERIFY2(qAbs(sceneRect(row.path).left() - sceneRect(row.icon).right() - iconToName) < 0.5,
                 qPrintable(describeItem(row.path)));
    }
    QVERIFY(reject(dialog));
}

void UiDialogsTest::configurePagesMoveByKeyboardAndTabReachesEveryControl() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    // Last.fm's controls are there to reach in a build with it.
    QVERIFY(bridgeOf(window)->setProperty("lastFmBuildConfigured", true));
    QObject *dialog = openPreferences(window, kGeneralPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("preferencesPageList"));
    QVERIFY(list != nullptr);
    // Keyboard users start on the page list.
    QTRY_VERIFY(list->hasActiveFocus());
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    // Its ring is the folder list's beside it, only while the keyboard is in
    // use (it showed after a click and as the window opened).
    const auto ringOf = [&](int page) {
        QQuickItem *row = visibleNamed(prefs, QStringLiteral("preferencesPage_%1").arg(page));
        QQuickItem *tint = row != nullptr ? itemsNamed(row, QStringLiteral("rowBackgroundTint")).value(0) : nullptr;
        return tint != nullptr ? QQmlProperty(tint, QStringLiteral("border.width")).read().toReal() : -1.0;
    };
    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesPage_0")));
    QTRY_VERIFY(list->hasActiveFocus());
    QCOMPARE(ringOf(0), 0.0);
    QTest::keyClick(prefs, Qt::Key_Down);
    QTRY_COMPARE(stack->property("currentIndex").toInt(), 1);
    QTRY_COMPARE(ringOf(1), 1.0);
    QTest::keyClick(prefs, Qt::Key_Down);
    QTRY_COMPARE(stack->property("currentIndex").toInt(), 2);
    QTest::keyClick(prefs, Qt::Key_Up);
    QTRY_COMPARE(stack->property("currentIndex").toInt(), 1);
    // Ctrl+Tab and Ctrl+Page Up and Down move between the pages too, and
    // wrap around.
    QTest::keyClick(prefs, Qt::Key_Tab, Qt::ControlModifier);
    QTRY_COMPARE(stack->property("currentIndex").toInt(), 2);
    QTest::keyClick(prefs, Qt::Key_PageUp, Qt::ControlModifier);
    QTest::keyClick(prefs, Qt::Key_PageUp, Qt::ControlModifier);
    QTest::keyClick(prefs, Qt::Key_PageUp, Qt::ControlModifier);
    QTRY_COMPARE(stack->property("currentIndex").toInt(), 4);

    // From the list, Tab reaches each page's controls, then the buttons, and
    // Space toggles a check box.
    const QList<QPair<int, QString>> controls{
        {kLibraryPage, QStringLiteral("libraryWatchCheckBox")}, {kLibraryPage, QStringLiteral("librarySortComboBox")},
        {kVisualizationPage, QStringLiteral("spectrogramFftComboBox")},
        {kVisualizationPage, QStringLiteral("dbRangeSlider")},
        {kVisualizationPage, QStringLiteral("channelButtonsComboBox")},
        {kVisualizationPage, QStringLiteral("showLevelMeterCheckBox")},
        {kVisualizationPage, QStringLiteral("stretchShortTracksCheckBox")},
        {kGeneralPage, QStringLiteral("viewerFullscreenComboBox")},
        {kPlaybackPage, QStringLiteral("replayGainModeComboBox")},
        {kLastFmPage, QStringLiteral("lastFmScrobblingCheckBox")},
        {kGeneralPage, QStringLiteral("systemMediaControlsCheckBox")},
    };
    for (const auto &[page, name] : controls) {
        QVERIFY(dialog->setProperty("pageIndex", page));
        list->forceActiveFocus(Qt::TabFocusReason);
        QQuickItem *control = visibleNamed(prefs, name);
        QVERIFY2(control != nullptr, qPrintable(name));
        QVERIFY2(tabTo(prefs, control), qPrintable(QStringLiteral("Tab did not reach %1").arg(name)));
    }
    QQuickItem *box = visibleNamed(prefs, QStringLiteral("systemMediaControlsCheckBox"));
    const bool before = box->property("checked").toBool();
    QTest::keyClick(prefs, Qt::Key_Space);
    QTRY_COMPARE(box->property("checked").toBool(), !before);
    for (const char *button : {"preferencesDefaultsButton", "preferencesOkButton", "preferencesApplyButton",
                               "preferencesCancelButton"}) {
        QQuickItem *item = visibleNamed(prefs, QString::fromLatin1(button));
        QVERIFY(item != nullptr);
        QVERIFY2(tabTo(prefs, item), button);
    }
    // Back with Shift+Tab to the list.
    QVERIFY(tabTo(prefs, list, 60, Qt::ShiftModifier));
    QTest::keyClick(prefs, Qt::Key_Escape);
    QTRY_VERIFY(!dialog->property("visible").toBool());
    // Escape is Cancel: the change was not applied.
    QCOMPARE(bridgeOf(window)->property("systemMediaControlsEnabled").toBool(), before);
}

void UiDialogsTest::configureAppliesOnOkOrApplyAndCancelDropsTheChanges() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("libraryWatchEnabled", true));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *watch = nullptr;
    QTRY_VERIFY((watch = visibleNamed(prefs, QStringLiteral("libraryWatchCheckBox"))) != nullptr);
    QQuickItem *apply = visibleNamed(prefs, QStringLiteral("preferencesApplyButton"));
    QVERIFY(watch->property("checked").toBool());

    // A change waits for Apply.
    click(prefs, watch);
    QTRY_VERIFY(!watch->property("checked").toBool());
    QVERIFY(bridge->property("libraryWatchEnabled").toBool());
    QVERIFY(dialog->property("modified").toBool());
    QVERIFY(apply->property("enabled").toBool());
    // Changed back, there is nothing to apply.
    click(prefs, watch);
    QTRY_VERIFY(watch->property("checked").toBool());
    QVERIFY(!dialog->property("modified").toBool());
    QVERIFY(!apply->property("enabled").toBool());
    click(prefs, watch);
    QTRY_VERIFY(!watch->property("checked").toBool());
    click(prefs, apply);
    QTRY_VERIFY(!bridge->property("libraryWatchEnabled").toBool());
    QVERIFY(dialog->property("opened").toBool());
    QVERIFY(!watch->property("checked").toBool());
    QVERIFY(!apply->property("enabled").toBool());

    // Cancel drops what was changed since.
    click(prefs, watch);
    QTRY_VERIFY(watch->property("checked").toBool());
    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesCancelButton")));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QVERIFY(!bridge->property("libraryWatchEnabled").toBool());
    // Opened again, it shows the setting as it is.
    QVERIFY(openPreferences(window, kLibraryPage) != nullptr);
    QTRY_VERIFY(!watch->property("checked").toBool());
    QVERIFY(!dialog->property("modified").toBool());

    // OK applies and closes. A setting changed outside the dialog shows in
    // it while it has no change of its own.
    QVERIFY(bridge->setProperty("librarySortMode", 1));
    QQuickItem *sort = visibleNamed(prefs, QStringLiteral("librarySortComboBox"));
    QTRY_COMPARE(sort->property("currentIndex").toInt(), 1);
    click(prefs, watch);
    QTRY_VERIFY(watch->property("checked").toBool());
    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesOkButton")));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QVERIFY(bridge->property("libraryWatchEnabled").toBool());
    QCOMPARE(bridge->property("librarySortMode").toInt(), 1);
}

void UiDialogsTest::configureDefaultsSetsThePagesBackToBeApplied() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    const QVariantMap defaults = evaluate(window, QStringLiteral("uiBridge.settingDefaults()")).toMap();
    QCOMPARE(defaults.value(QStringLiteral("dbRange")).toDouble(), 132.0);
    QVERIFY(!defaults.value(QStringLiteral("logScale")).toBool());
    // As the backend: the level meter is off for new installs.
    QCOMPARE(defaults.value(QStringLiteral("showLevelMeter")), QVariant(false));

    // At the defaults, Defaults changes nothing.
    for (auto it = defaults.cbegin(); it != defaults.cend(); ++it) {
        QVERIFY2(bridge->setProperty(qPrintable(it.key()), it.value()), qPrintable(it.key()));
    }
    QObject *dialog = openPreferences(window, kVisualizationPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *defaultsButton = visibleNamed(prefs, QStringLiteral("preferencesDefaultsButton"));
    QTRY_VERIFY(!defaultsButton->property("enabled").toBool());
    QTest::keyClick(prefs, Qt::Key_Escape);
    QTRY_VERIFY(!dialog->property("visible").toBool());

    // Away from them, Defaults sets every page back, on every page, to be
    // applied with OK.
    QVERIFY(bridge->setProperty("logScale", true));
    QVERIFY(bridge->setProperty("dbRange", 90.0));
    QVERIFY(bridge->setProperty("libraryWatchEnabled", false));
    QVERIFY(bridge->setProperty("showLevelMeter", true));
    QVERIFY(bridge->setProperty("stretchShortTracks", false));
    QVERIFY(openPreferences(window, kVisualizationPage) != nullptr);
    QTRY_VERIFY(defaultsButton->property("enabled").toBool());
    QQuickItem *logScale = visibleNamed(prefs, QStringLiteral("spectrogramLogScaleCheckBox"));
    QQuickItem *slider = visibleNamed(prefs, QStringLiteral("dbRangeSlider"));
    QVERIFY(logScale != nullptr && slider != nullptr);
    QVERIFY(logScale->property("checked").toBool());
    QCOMPARE(slider->property("value").toDouble(), 90.0);
    click(prefs, defaultsButton);
    QTRY_VERIFY(!logScale->property("checked").toBool());
    QCOMPARE(slider->property("value").toDouble(), 132.0);
    QCOMPARE(pendingValue(dialog, QStringLiteral("libraryWatchEnabled")).toBool(), true);
    QVERIFY(!defaultsButton->property("enabled").toBool());
    // Nothing is applied yet.
    QVERIFY(bridge->property("logScale").toBool());
    QCOMPARE(bridge->property("dbRange").toDouble(), 90.0);
    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesOkButton")));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QVERIFY(!bridge->property("logScale").toBool());
    QCOMPARE(bridge->property("dbRange").toDouble(), 132.0);
    QVERIFY(bridge->property("libraryWatchEnabled").toBool());
    QVERIFY(!bridge->property("showLevelMeter").toBool());
    // On for a new install.
    QVERIFY(bridge->property("stretchShortTracks").toBool());
}

void UiDialogsTest::enterPressesConfiguresOkButtonUnlessAControlTakesIt() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("libraryWatchEnabled", true));

    // From the page list: OK applies and closes.
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("preferencesPageList"));
    QTRY_VERIFY(list->hasActiveFocus());
    QQuickItem *watch = nullptr;
    QTRY_VERIFY((watch = visibleNamed(prefs, QStringLiteral("libraryWatchCheckBox"))) != nullptr);
    click(prefs, watch);
    QTRY_VERIFY(!watch->property("checked").toBool());
    list->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(prefs, Qt::Key_Return);
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QVERIFY(!bridge->property("libraryWatchEnabled").toBool());

    // From a check box, with the keypad's Enter.
    QVERIFY(openPreferences(window, kLibraryPage) != nullptr);
    QTRY_VERIFY(watch->isVisible());
    QVERIFY(tabTo(prefs, watch));
    QTest::keyClick(prefs, Qt::Key_Space);
    QTRY_VERIFY(watch->property("checked").toBool());
    QTest::keyClick(prefs, Qt::Key_Enter, Qt::KeypadModifier);
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QVERIFY(bridge->property("libraryWatchEnabled").toBool());

    // A combo box's open list takes its keys before the dialog: Enter there
    // leaves Configure open, and Escape closes only the list.
    QVERIFY(openPreferences(window, kLibraryPage) != nullptr);
    QQuickItem *sort = nullptr;
    QTRY_VERIFY((sort = visibleNamed(prefs, QStringLiteral("librarySortComboBox"))) != nullptr);
    QVERIFY(tabTo(prefs, sort));
    QTest::keyClick(prefs, Qt::Key_Space);
    QObject *sortPopup = qvariant_cast<QObject *>(sort->property("popup"));
    QTRY_VERIFY(sortPopup->property("opened").toBool());
    QTest::keyClick(prefs, Qt::Key_Return);
    QCoreApplication::processEvents();
    QVERIFY(dialog->property("visible").toBool());
    if (sortPopup->property("visible").toBool()) {
        QTest::keyClick(prefs, Qt::Key_Escape);
        QTRY_VERIFY(!sortPopup->property("visible").toBool());
    }
    QVERIFY(dialog->property("visible").toBool());
    // Closed and not editable, the combo box leaves Enter to OK, which
    // applies its choice, as in a KDE dialog.
    QVERIFY(sort->setProperty("currentIndex", 1));
    QVERIFY(QMetaObject::invokeMethod(sort, "activated", Q_ARG(int, 1)));
    QTRY_VERIFY(sort->hasActiveFocus());
    QVERIFY(!sortPopup->property("visible").toBool());
    QCOMPARE(bridge->property("librarySortMode").toInt(), 0);
    QTest::keyClick(prefs, Qt::Key_Return);
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QCOMPARE(bridge->property("librarySortMode").toInt(), 1);
    // So does every combo box of the pages.
    for (const auto &[page, name] : QList<QPair<int, QString>>{
             {kVisualizationPage, QStringLiteral("spectrogramViewComboBox")}, {kVisualizationPage, QStringLiteral("spectrogramDisplayComboBox")},
             {kVisualizationPage, QStringLiteral("spectrogramFftComboBox")}, {kVisualizationPage, QStringLiteral("channelButtonsComboBox")},
             {kGeneralPage, QStringLiteral("viewerFullscreenComboBox")}}) {
        QVERIFY(openPreferences(window, page) != nullptr);
        QQuickItem *combo = nullptr;
        QTRY_VERIFY2((combo = visibleNamed(prefs, name)) != nullptr, qPrintable(name));
        combo->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(prefs, Qt::Key_Enter, Qt::KeypadModifier);
        QTRY_VERIFY2(!dialog->property("visible").toBool(), qPrintable(name));
    }

    // On Cancel, Enter presses Cancel.
    QVERIFY(openPreferences(window, kLibraryPage) != nullptr);
    QTRY_VERIFY(watch->isVisible());
    click(prefs, watch);
    QTRY_VERIFY(!watch->property("checked").toBool());
    QQuickItem *cancel = visibleNamed(prefs, QStringLiteral("preferencesCancelButton"));
    QVERIFY(tabTo(prefs, cancel));
    QTest::keyClick(prefs, Qt::Key_Return);
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QVERIFY(bridge->property("libraryWatchEnabled").toBool());
}

void UiDialogsTest::enterInATextFieldTakesTheTextNotTheDefaultButton() {
    int saves = 0;
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    TagEditorController &editor = main.editor;

    // In a tag field, Enter commits the text; Save, the default button,
    // stays unpressed.
    QObject *dialog = object(window, QStringLiteral("tagEditorDialog"));
    QQuickWindow *tags = openTagEditor(main, tagRows(2));
    QVERIFY(tags != nullptr);
    const QByteArray rows = tagRows(2);
    editor.m_executeOperation = [&saves, rows](TagEditorController::Operation operation, const QByteArray &,
                                               const TagEditorController::RenameGate &) {
        if (operation == TagEditorController::Operation::Save) {
            ++saves;
        }
        return rows;
    };
    editor.selectAllRows();
    QQuickItem *field = nullptr;
    QTRY_VERIFY((field = visibleNamed(tags, QStringLiteral("tagEditorField_genre"))) != nullptr);
    field->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(tags, Qt::Key_A, Qt::ControlModifier);
    for (const char letter : QByteArrayLiteral("Ambient")) {
        QTest::keyClick(tags, letter);
    }
    QTest::keyClick(tags, Qt::Key_Return);
    QTRY_COMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("genre")), QStringLiteral("Ambient"));
    QVERIFY(editor.dirty());
    QCoreApplication::processEvents();
    QCOMPARE(saves, 0);
    QVERIFY(!editor.saving());
    QVERIFY(dialog->property("visible").toBool());
    // Out of the field, on the table, Enter presses Save.
    QQuickItem *table = named(tags, QStringLiteral("tagEditorTable"));
    table->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(tags, Qt::Key_Return);
    QTRY_COMPARE(saves, 1);
    QTRY_VERIFY(!editor.saving());
    QVERIFY(closeTagEditor(main));

    // The library folder's name: Enter in the field adds the folder once.
    QObject *nameDialog = object(window, QStringLiteral("libraryRootNameDialog"));
    QVERIFY(QMetaObject::invokeMethod(window, "openLibraryRootNameDialog", Q_ARG(QVariant, QStringLiteral("add")),
                                      Q_ARG(QVariant, QStringLiteral("/music/new")), Q_ARG(QVariant, QString())));
    QVERIFY(waitForDialogWindow(nameDialog));
    QQuickWindow *nameWindow = windowOf(nameDialog);
    QCOMPARE(nameWindow->transientParent(), window);
    QQuickItem *name = visibleNamed(nameWindow, QStringLiteral("libraryRootNameField"));
    QTRY_VERIFY(name->hasActiveFocus());
    // No placeholder, which read as a prompt to type a path: the help under
    // it says what an empty name does.
    QCOMPARE(name->property("placeholderText").toString(), QString());
    QSignalSpy accepted(nameDialog, SIGNAL(accepted()));
    QTest::keyClick(nameWindow, Qt::Key_J);
    QTest::keyClick(nameWindow, Qt::Key_Return);
    QTRY_VERIFY(!nameDialog->property("visible").toBool());
    QCoreApplication::processEvents();
    QCOMPARE(accepted.count(), 1);
}

void UiDialogsTest::everyConfigureSettingReachesTheBridge() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", true));
    QVERIFY(bridge->setProperty("lastFmAuthState", 2));
    QVERIFY(bridge->setProperty("lastFmUsername", QStringLiteral("listener")));
    // The title strip's setting is for viewers over the whole screen.
    QVERIFY(bridge->setProperty("viewerFullscreenMode", 1));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    QTRY_VERIFY(visibleNamed(prefs, QStringLiteral("preferencesPages")) != nullptr);

    struct Check { int page; const char *control; const char *property; };
    const QList<Check> checks{
        {kLibraryPage, "libraryWatchCheckBox", "libraryWatchEnabled"},
        {kVisualizationPage, "spectrogramLogScaleCheckBox", "logScale"},
        {kVisualizationPage, "spectrogramFrequencyCapCheckBox", "spectrogramFrequencyCap"},
        {kVisualizationPage, "spectrogramScaleCheckBox", "showSpectrogramScale"},
        {kVisualizationPage, "spectrogramCrosshairCheckBox", "showSpectrogramCrosshair"},
        {kVisualizationPage, "spectrogramFpsCheckBox", "showFps"},
        {kVisualizationPage, "spectrogramZoomCheckBox", "spectrogramZoomEnabled"},
        {kGeneralPage, "showFullscreenTitleStripCheckBox", "showFullscreenTitleStrip"},
        {kGeneralPage, "preventDisplaySleepInFullscreenCheckBox", "preventDisplaySleepInFullscreen"},
        {kVisualizationPage, "showLevelMeterCheckBox", "showLevelMeter"},
        {kVisualizationPage, "stretchShortTracksCheckBox", "stretchShortTracks"},
        {kLastFmPage, "lastFmScrobblingCheckBox", "lastFmScrobblingEnabled"},
        {kLastFmPage, "lastFmShowScrobbleProgressCheckBox", "lastFmShowScrobbleProgress"},
        {kGeneralPage, "systemMediaControlsCheckBox", "systemMediaControlsEnabled"},
    };
    QHash<QString, bool> expected;
    for (const Check &check : checks) {
        QVERIFY(dialog->setProperty("pageIndex", check.page));
        QQuickItem *box = nullptr;
        QTRY_VERIFY2((box = visibleNamed(prefs, QString::fromLatin1(check.control))) != nullptr, check.control);
        const bool before = bridge->property(check.property).toBool();
        // By the keyboard: a long page may have the box scrolled out of view.
        box->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(prefs, Qt::Key_Space);
        QTRY_VERIFY2(box->property("checked").toBool() == !before,
                     qPrintable(QStringLiteral("%1 at %2,%3").arg(QString::fromLatin1(check.control))
                                    .arg(sceneRect(box).x()).arg(sceneRect(box).y())));
        QCOMPARE(bridge->property(check.property).toBool(), before);
        expected.insert(QString::fromLatin1(check.property), !before);
    }

    struct Choice { int page; const char *control; int index; const char *property; QVariant value; };
    const QList<Choice> choices{
        {kLibraryPage, "librarySortComboBox", 1, "librarySortMode", 1},
        {kVisualizationPage, "spectrogramViewComboBox", 1, "spectrogramViewMode", 1},
        {kVisualizationPage, "spectrogramDisplayComboBox", 1, "spectrogramDisplayMode", 1},
        {kVisualizationPage, "spectrogramFftComboBox", 1, "fftSize", 1024},
        {kVisualizationPage, "channelButtonsComboBox", 2, "channelButtonsVisibility", 2},
        {kGeneralPage, "viewerFullscreenComboBox", 0, "viewerFullscreenMode", 0},
    };
    for (const Choice &choice : choices) {
        QVERIFY(dialog->setProperty("pageIndex", choice.page));
        QQuickItem *combo = nullptr;
        QTRY_VERIFY2((combo = visibleNamed(prefs, QString::fromLatin1(choice.control))) != nullptr, choice.control);
        QVERIFY(combo->setProperty("currentIndex", choice.index));
        QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, choice.index)));
        QVERIFY(bridge->property(choice.property) != choice.value);
    }
    QVERIFY(dialog->setProperty("pageIndex", kVisualizationPage));
    QQuickItem *slider = visibleNamed(prefs, QStringLiteral("dbRangeSlider"));
    QVERIFY(slider->setProperty("value", 145.0));
    QVERIFY(QMetaObject::invokeMethod(slider, "moved"));
    QCOMPARE(visibleNamed(prefs, QStringLiteral("dbRangeValueLabel"))->property("text").toString(),
             QStringLiteral("145 dB"));

    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesOkButton")));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
        QVERIFY2(bridge->property(qPrintable(it.key())).toBool() == it.value(), qPrintable(it.key()));
    }
    for (const Choice &choice : choices) {
        QVERIFY2(bridge->property(choice.property) == choice.value, choice.property);
    }
    QCOMPARE(bridge->property("dbRange").toDouble(), 145.0);
}

void UiDialogsTest::playbackPageSetsReplayGainOnOkAndShowsItsSettings() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("replayGainMode", 0));
    QVERIFY(bridge->setProperty("replayGainPreampDb", -2.5));
    QVERIFY(bridge->setProperty("replayGainUntaggedDb", 3.0));
    QVERIFY(bridge->setProperty("showReplayGainInStatusBar", true));
    QObject *dialog = openPreferences(window, kPlaybackPage);
    QVERIFY(dialog != nullptr);
    QCOMPARE(dialog->property("playbackPageIndex").toInt(), kPlaybackPage);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *mode = nullptr;
    QTRY_VERIFY((mode = visibleNamed(prefs, QStringLiteral("replayGainModeComboBox"))) != nullptr);
    QQuickItem *preamp = visibleNamed(prefs, QStringLiteral("replayGainPreampSpinBox"));
    QQuickItem *untagged = visibleNamed(prefs, QStringLiteral("replayGainFallbackSpinBox"));
    QQuickItem *show = visibleNamed(prefs, QStringLiteral("replayGainShowComboBox"));
    QVERIFY(preamp != nullptr && untagged != nullptr && show != nullptr);
    QCOMPARE(mode->property("displayText").toString(), QStringLiteral("Off"));
    // Off, the three gains, and Auto last.
    QCOMPARE(mode->property("count").toInt(), 4);
    QStringList modes;
    for (int index = 0; index < 4; ++index) {
        QString text;
        QVERIFY(QMetaObject::invokeMethod(mode, "textAt", Q_RETURN_ARG(QString, text), Q_ARG(int, index)));
        modes.push_back(text);
    }
    QCOMPARE(modes, (QStringList{QStringLiteral("Off"), QStringLiteral("Track gain"),
                        QStringLiteral("Album gain"), QStringLiteral("Auto")}));
    // Each mode says what it does in the open list, where the help under
    // the box, which said it, was covered while choosing; Album gain as
    // levelling albums and keeping an album's own differences (it read as
    // if it made an album's tracks as loud as each other, which is Track
    // gain).
    QCOMPARE(mode->property("descriptions").toStringList(),
        (QStringList{QStringLiteral("Plays the files as they are"),
                     QStringLiteral("Plays each track at a similar loudness"),
                     QStringLiteral("Levels each album and keeps its tracks’ differences"),
                     QStringLiteral("Album gain, or track gain when shuffle picks the track")}));
    // The help under the modes says what ReplayGain does, then where the
    // gains come from, a sentence a line, and stays readable while
    // ReplayGain is off; under the gains, it stood bright between their
    // disabled rows. It started with the tags, and before that with "files"
    // and "tags" twice; its second sentence wrapped with its "A" left at
    // the end of the first line.
    QQuickItem *help = visibleNamed(prefs, QStringLiteral("replayGainHelp"));
    QVERIFY(help != nullptr);
    const QString helpText = help->property("text").toString();
    QCOMPARE(helpText, QStringLiteral("ReplayGain evens out playback loudness.\n"
                                      "Ferrous uses gain tags from a tagger such as rsgain."));
    QQuickItem *helpLabel = help->findChild<QQuickItem *>(QStringLiteral("formHelpTextLabel"));
    QVERIFY(helpLabel != nullptr);
    QTRY_VERIFY(helpLabel->width() > 0);
    QVERIFY2(helpLabel->property("lineCount").toInt() == 2,
        qPrintable(QStringLiteral("%1 lines").arg(helpLabel->property("lineCount").toInt())));
    // The gain for a file without a gain tag the mode can use is named as
    // a gain: "Files without gain tags" was wrong for Track gain, which
    // also takes it for a file with an album gain alone.
    QCOMPARE(evaluate(untagged, QStringLiteral("Kirigami.FormData.label")).toString(), QStringLiteral("Fallback gain:"));
    QAccessibleInterface *untaggedAccessible = QAccessible::queryAccessibleInterface(untagged);
    QVERIFY(untaggedAccessible != nullptr);
    QCOMPARE(untaggedAccessible->text(QAccessible::Name), QStringLiteral("Fallback gain"));
    // The two gains say what they are for under them both, a sentence a
    // line in the fields' order (Preamp's help stood between them).
    QQuickItem *gainsHelp = visibleNamed(prefs, QStringLiteral("replayGainGainsHelp"));
    QVERIFY(gainsHelp != nullptr);
    QCOMPARE(gainsHelp->property("text").toString(),
             QStringLiteral("Fallback gain is used when the mode finds no usable gain tag.\n"
                            "Preamp is added to every gain, including the fallback."));
    QQuickItem *gainsHelpLabel = gainsHelp->findChild<QQuickItem *>(QStringLiteral("formHelpTextLabel"));
    QVERIFY(gainsHelpLabel != nullptr);
    QCOMPARE(gainsHelpLabel->property("lineCount").toInt(), 2);
    // Both helps stay readable, in the secondary colour, while ReplayGain
    // is off and the gains are disabled: they help decide whether to turn
    // it on, and the gains' help took the disabled ink, the dimmest text
    // on the page.
    const QString secondary = evaluate(help, QStringLiteral("uiPalette.textSecondary")).value<QColor>().name(QColor::HexArgb);
    QCOMPARE(helpLabel->property("color").value<QColor>().name(QColor::HexArgb), secondary);
    QVERIFY(help->isEnabled());
    QVERIFY(gainsHelp->isEnabled());
    QCOMPARE(gainsHelpLabel->property("color").value<QColor>().name(QColor::HexArgb), secondary);
    QCOMPARE(preamp->property("displayText").toString(), QStringLiteral("\u22122.5 dB"));
    QCOMPARE(untagged->property("displayText").toString(), QStringLiteral("+3.0 dB"));
    QCOMPARE(show->property("displayText").toString(), QStringLiteral("In the status bar"));
    // While off, ReplayGain's other settings mean nothing.
    QVERIFY(!preamp->isEnabled() && !untagged->isEnabled() && !show->isEnabled());
    // A gain is typed with either separator, with or without its unit.
    const QJSValue fromText = preamp->property("valueFromText").value<QJSValue>();
    QCOMPARE(fromText.call({QJSValue(QStringLiteral("\u22124,5 dB"))}).toInt(), -9);
    QCOMPARE(fromText.call({QJSValue(QStringLiteral("6.3"))}).toInt(), 13);
    // Its unit in any case (it took "dB" alone, and refused "-3 db").
    auto *validator = qvariant_cast<QValidator *>(preamp->property("validator"));
    QVERIFY(validator != nullptr);
    for (const QString &typed : {QStringLiteral("-3 db"), QStringLiteral("\u22124,5 DB"), QStringLiteral("+6 Db"),
                                 QStringLiteral("2.5dB"), QStringLiteral("-3 dB")}) {
        QString text = typed;
        int position = int(text.size());
        QVERIFY2(validator->validate(text, position) == QValidator::Acceptable, qPrintable(typed));
    }
    QCOMPARE(fromText.call({QJSValue(QStringLiteral("-3 db"))}).toInt(), -6);
    const QJSValue toText = preamp->property("textFromValue").value<QJSValue>();
    QCOMPARE(toText.call({QJSValue(-9)}).toString(), QStringLiteral("\u22124.5 dB"));

    QVERIFY(mode->setProperty("currentIndex", 2));
    QVERIFY(QMetaObject::invokeMethod(mode, "activated", Q_ARG(int, 2)));
    QTRY_VERIFY(preamp->isEnabled() && untagged->isEnabled() && show->isEnabled());
    QVERIFY(gainsHelp->isEnabled());
    QCOMPARE(gainsHelpLabel->property("color").value<QColor>(), secondary);
    // From the keyboard, in 0.5 dB steps.
    preamp->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(prefs, Qt::Key_Up);
    QTRY_COMPARE(preamp->property("displayText").toString(), QStringLiteral("\u22122.0 dB"));
    untagged->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(prefs, Qt::Key_Down);
    QTest::keyClick(prefs, Qt::Key_Down);
    QTRY_COMPARE(untagged->property("displayText").toString(), QStringLiteral("+2.0 dB"));
    QVERIFY(show->setProperty("currentIndex", 1));
    QVERIFY(QMetaObject::invokeMethod(show, "activated", Q_ARG(int, 1)));
    // Nothing changes until OK.
    QCOMPARE(bridge->property("replayGainMode").toInt(), 0);
    QCOMPARE(bridge->property("replayGainPreampDb").toDouble(), -2.5);

    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesOkButton")));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QCOMPARE(bridge->property("replayGainMode").toInt(), 2);
    QCOMPARE(bridge->property("replayGainPreampDb").toDouble(), -2.0);
    QCOMPARE(bridge->property("replayGainUntaggedDb").toDouble(), 2.0);
    QVERIFY(!bridge->property("showReplayGainInStatusBar").toBool());

    // Reopened, it shows them, and Defaults turns ReplayGain off at 0 dB.
    QVERIFY(QMetaObject::invokeMethod(dialog, "openPage", Q_ARG(QVariant, kPlaybackPage)));
    QTRY_VERIFY(dialog->property("visible").toBool());
    QTRY_COMPARE(mode->property("displayText").toString(), QStringLiteral("Album gain"));
    // It names the tooltip: the audio format's, in the status bar.
    QCOMPARE(show->property("displayText").toString(), QStringLiteral("Only in the format’s tooltip"));
    QVERIFY(QMetaObject::invokeMethod(dialog->property("settings").value<QObject *>(), "restoreDefaults"));
    QTRY_COMPARE(mode->property("displayText").toString(), QStringLiteral("Off"));
    QCOMPARE(preamp->property("displayText").toString(), QStringLiteral("0.0 dB"));
    QCOMPARE(untagged->property("displayText").toString(), QStringLiteral("0.0 dB"));
    QCOMPARE(show->property("displayText").toString(), QStringLiteral("In the status bar"));

    // Auto is saved as the fourth mode and shown again.
    QVERIFY(mode->setProperty("currentIndex", 3));
    QVERIFY(QMetaObject::invokeMethod(mode, "activated", Q_ARG(int, 3)));
    QTRY_VERIFY(preamp->isEnabled() && untagged->isEnabled() && show->isEnabled());
    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesOkButton")));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QCOMPARE(bridge->property("replayGainMode").toInt(), 3);
    QVERIFY(QMetaObject::invokeMethod(dialog, "openPage", Q_ARG(QVariant, kPlaybackPage)));
    QTRY_VERIFY(dialog->property("visible").toBool());
    QTRY_COMPARE(mode->property("displayText").toString(), QStringLiteral("Auto"));
}

void UiDialogsTest::titleStripSettingIsOnlyForTheWholeScreen() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("viewerFullscreenMode", 0));
    // Off for a new install: the viewers show their corner plate.
    QVERIFY(!bridge->property("showFullscreenTitleStrip").toBool());
    QObject *dialog = openPreferences(window, kGeneralPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *box = nullptr;
    QTRY_VERIFY((box = visibleNamed(prefs, QStringLiteral("showFullscreenTitleStripCheckBox"))) != nullptr);
    QCOMPARE(box->property("text").toString(), QStringLiteral("Show the title strip when the pointer moves"));
    QVERIFY(!box->property("checked").toBool());
    // Fill the window: viewers in the window have corner buttons, no strip.
    QVERIFY(!box->isEnabled());

    // Fill the screen, chosen and not yet applied, enables it.
    QQuickItem *combo = visibleNamed(prefs, QStringLiteral("viewerFullscreenComboBox"));
    QVERIFY(combo != nullptr);
    QVERIFY(combo->setProperty("currentIndex", 1));
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 1)));
    QTRY_VERIFY(box->isEnabled());
    click(prefs, box);
    QTRY_VERIFY(box->property("checked").toBool());
    QVERIFY(!bridge->property("showFullscreenTitleStrip").toBool());

    // Fill the window again disables it, keeping the change.
    QVERIFY(combo->setProperty("currentIndex", 0));
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 0)));
    QTRY_VERIFY(!box->isEnabled());
    QVERIFY(box->property("checked").toBool());
    QVERIFY(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, 1)));
    QTRY_VERIFY(box->isEnabled());

    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesOkButton")));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QVERIFY(bridge->property("showFullscreenTitleStrip").toBool());
    QCOMPARE(bridge->property("viewerFullscreenMode").toInt(), 1);
}

// Help text in the secondary colour under its check box's text, and the
// dynamic range's slider over the range the backend keeps.
void UiDialogsTest::checkConfigureHelpTextAndSliderRange(QQuickWindow *window) {
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *help = nullptr;
    QTRY_VERIFY((help = visibleNamed(prefs, QStringLiteral("libraryWatchHelp"))) != nullptr);
    // The secondary colour, not the disabled one, in the base font.
    QCOMPARE(hex(help->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    QCOMPARE(help->property("font").value<QFont>().pointSizeF(),
             paletteOf(window)->property("basePointSize").toReal());
    // Under the check box's text, not its indicator.
    QQuickItem *watch = visibleNamed(prefs, QStringLiteral("libraryWatchCheckBox"));
    QQuickItem *helpLabel = itemsNamed(help, QStringLiteral("formHelpTextLabel")).value(0);
    QVERIFY(helpLabel != nullptr);
    auto *watchText = qvariant_cast<QQuickItem *>(watch->property("contentItem"));
    QVERIFY(watchText != nullptr);
    // The content item holds the indicator's room as its padding.
    QCOMPARE(sceneRect(helpLabel).left(),
             sceneRect(watchText).left() + watchText->property("leftPadding").toReal());
    // Wrapped at the words: Text.Wrap.
    QCOMPARE(helpLabel->property("wrapMode").toInt(), 4);
    QQuickItem *slider = nullptr;
    QVERIFY(dialog->setProperty("pageIndex", kVisualizationPage));
    QTRY_VERIFY((slider = visibleNamed(prefs, QStringLiteral("dbRangeSlider"))) != nullptr);
    // The backend keeps 50 to 150 dB; the slider offers the same.
    QCOMPARE(slider->property("from").toDouble(), 50.0);
    QCOMPARE(slider->property("to").toDouble(), 150.0);
    QVERIFY(reject(dialog));
}

// Configure Ferrous lays its pages out for the room its window has: the
// labels beside the fields at its default size, above them in a page too
// narrow for both, and nothing runs past a page's edge either way. Its
// window is never narrower than its widest field needs.
void UiDialogsTest::checkConfigureFitsItsPagesAtAnyWidth(QQuickWindow *window) {
    QVERIFY(bridgeOf(window)->setProperty("libraryRootEntries", QVariantList()));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    QCOMPARE(formModes(dialog, stack), QList<bool>(5, true));
    checkPreferencesPages(dialog, prefs, stack, QStringLiteral("default size"));
    QVERIFY(!QTest::currentTestFailed());

    prefs->resize(prefs->minimumWidth(), prefs->height());
    QTRY_COMPARE(prefs->width(), prefs->minimumWidth());
    QTRY_VERIFY(formModes(dialog, stack).contains(false));
    checkPreferencesPages(dialog, prefs, stack, QStringLiteral("narrowest"));
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY(reject(dialog));
}

// Configure has four pages: Library, Visualization, General and Last.fm.
// Visualization holds every plot setting, in three groups under subheadings:
// Analysis, Display and Interaction, with the "Show:" check boxes together.
// General holds the fullscreen viewers and, under a plain subheading,
// Plasma's media controls. A help text is 4 px under its control, 12 px
// above the next row, and at most about 440 px wide.

namespace {

// How far each page of Configure, `dialog` in `prefs`, runs past its room:
// its height whole less the page's, below 0 for a page that fits. A page
// fits, with no vertical scroll bar, or scrolls by two rows or more (one
// that scrolled by 8 px hid its last line for nothing, and one that
// scrolled by a row and a bit cut its last control at the buttons), and
// has the height it said it needs while out of view.
QList<qreal> checkConfigurePagesFitOrScroll(QObject *dialog, QQuickWindow *prefs, QQuickItem *stack,
                                            const QString &at) {
    QList<qreal> overflows;
    const qreal row = qvariant_cast<QObject *>(dialog->property("uiPalette"))->property("rowHeight").toReal();
    for (int index = 0; index < 5; ++index) {
        // As measured out of view: by the page, or before it was made, by
        // its measure.
        const qreal measured = stack->childItems().at(index)->property("wholeHeight").toReal();
        dialog->setProperty("pageIndex", index);
        QQuickItem *page = configurePage(stack, index);
        [&] { QTRY_VERIFY(page != nullptr && page->isVisible() && !layoutPendingUnder(page)); }();
        if (QTest::currentTestFailed()) {
            return {};
        }
        // As measured while the page was out of view.
        const qreal whole = std::ceil(page->property("contentHeight").toReal()
                                      + page->property("topPadding").toReal()
                                      + page->property("bottomPadding").toReal());
        const qreal overflow = whole - page->height();
        const QString where = QStringLiteral("%1, page %2: %3 of %4 px, window %5")
                                  .arg(at).arg(index).arg(whole).arg(page->height()).arg(prefs->height());
        if (overflow > 0.5 && overflow < 2 * row - 0.5) {
            QTest::qFail(qPrintable(QStringLiteral("%1: scrolls by %2 px, less than two %3 px rows")
                                        .arg(where).arg(overflow).arg(row)),
                         __FILE__, __LINE__);
            return {};
        }
        bool scrolls = false;
        for (QQuickItem *child : page->childItems()) {
            if (QString::fromLatin1(child->metaObject()->className()).contains(QStringLiteral("ScrollBar"))
                && child->property("orientation").toInt() == Qt::Vertical && child->isVisible()
                && child->property("size").toReal() < 1.0 - 1e-6) {
                scrolls = true;
            }
        }
        if (scrolls && overflow <= 0.5) {
            QTest::qFail(qPrintable(where + QStringLiteral(": a scroll bar, with nothing to scroll")), __FILE__,
                         __LINE__);
            return {};
        }
        if (qAbs(page->property("wholeHeight").toReal() - whole) > 0.5 || qAbs(measured - whole) > 0.5) {
            QTest::qFail(qPrintable(QStringLiteral("%1: measured %2 out of view, %3 in view, needs %4")
                                        .arg(where).arg(measured).arg(page->property("wholeHeight").toReal())
                                        .arg(whole)),
                         __FILE__, __LINE__);
            return {};
        }
        overflows << overflow;
    }
    return overflows;
}

// Whether every page of Configure shows whole (checkConfigurePagesFitOrScroll).
// Returns the tallest page's height, whole.
qreal checkEveryConfigurePageIsWhole(QObject *dialog, QQuickWindow *prefs, QQuickItem *stack, const QString &at) {
    const QList<qreal> overflows = checkConfigurePagesFitOrScroll(dialog, prefs, stack, at);
    if (QTest::currentTestFailed()) {
        return 0;
    }
    qreal tallest = 0;
    for (int index = 0; index < overflows.size(); ++index) {
        if (overflows[index] > 0.5) {
            QTest::qFail(qPrintable(QStringLiteral("%1, page %2: scrolls by %3 px").arg(at).arg(index).arg(overflows[index])),
                         __FILE__, __LINE__);
            return 0;
        }
        tallest = std::max(tallest, stack->height() + overflows[index]);
    }
    return tallest;
}

} // namespace


void UiDialogsTest::configureOpensAtASizeItsPagesUse_data() {
    QTest::addColumn<int>("pointSize");
    QTest::addColumn<int>("openOn");
    for (const int pointSize : {10, 12, 24}) {
        for (const int openOn : {kGeneralPage, kVisualizationPage}) {
            QTest::addRow("%d pt, on page %d", pointSize, openOn) << pointSize << openOn;
        }
    }
}

// Configure opens as tall as its tallest page needs, whichever page it
// opens on, up to a limit that no font passes: at 10 pt every page shows
// whole, and the tallest fills the room; at 24 pt it opened as large as the
// screen, 1964 by 1351 px of 2000 by 1400 with General's last setting
// 780 px over the buttons, and now its longer pages scroll inside it. The
// limit's height follows the font, within the screen: at 24 pt a fixed
// 810 px left two thirds of Visualization out of view with the screen's
// height unused. A page fits, or scrolls by two rows or more, and the
// buttons stay at the window's foot. It stays wide enough for every page's labels beside its
// fields. The pages are laid out before the window first shows, and each
// keeps its height while out of view (#585): the height once came from
// Visualization's as measured with one font at 10 pt, and a page out of
// view had none.
void UiDialogsTest::configureLeavesAPageTallerThanTheScreenTwoRowsToScroll_data() {
    QTest::addColumn<QVariantList>("heights");
    QTest::addColumn<qreal>("limit");
    QTest::addColumn<qreal>("screenRoom");
    QTest::addColumn<qreal>("expected");
    // A 26 px row, as at 10 pt.
    QTest::newRow("every page within the limit")
        << QVariantList{260.0, 322.0, 292.0, 662.0, 68.0} << 810.0 << 2000.0 << 662.0;
    QTest::newRow("a page past the limit by two rows or more scrolls")
        << QVariantList{300.0, 500.0, 900.0} << 800.0 << 2000.0 << 800.0;
    QTest::newRow("a page just past the limit fits, where the screen has the room")
        << QVariantList{300.0, 500.0, 820.0} << 800.0 << 1000.0 << 820.0;
    // From a narrow main window at 24 pt, Library's labels above its
    // fields ran past the room by a row and a bit, and the room cut its
    // last control in half at the buttons.
    QTest::newRow("a page past the limit by a row and a bit fits")
        << QVariantList{300.0, 500.0, 830.0} << 800.0 << 1000.0 << 830.0;
    QTest::newRow("a page just past the screen's room scrolls by two rows")
        << QVariantList{300.0, 500.0, 820.0} << 805.0 << 805.0 << 768.0;
    QTest::newRow("and so does a shorter page that then would just miss")
        << QVariantList{800.0, 820.0} << 805.0 << 805.0 << 748.0;
}

// A page that would scroll by less than two rows fits instead, but not
// where that makes the window taller than the screen, which then cuts it
// back to the same near miss: there the pages' height leaves the page two
// rows to scroll.
void UiDialogsTest::configureLeavesAPageTallerThanTheScreenTwoRowsToScroll() {
    QFETCH(QVariantList, heights);
    QFETCH(qreal, limit);
    QFETCH(qreal, screenRoom);
    QFETCH(qreal, expected);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(window, QStringLiteral("preferencesDialog"));
    QVERIFY(dialog != nullptr);
    QVariant room;
    QVERIFY(QMetaObject::invokeMethod(dialog, "pagesOpeningHeight", Q_RETURN_ARG(QVariant, room),
        Q_ARG(QVariant, heights), Q_ARG(QVariant, limit), Q_ARG(QVariant, screenRoom),
        Q_ARG(QVariant, 26.0)));
    QCOMPARE(room.toReal(), expected);
}

void UiDialogsTest::configureOpensAtASizeItsPagesUse() {
    QFETCH(int, pointSize);
    QFETCH(int, openOn);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *dialog = openPreferences(window, openOn);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    const qreal heightLimit = dialog->property("openingHeightLimit").toReal();
    const qreal widthLimit = dialog->property("openingWidthLimit").toReal();
    // About 1120 px wide at any font, and 810 px tall with the default
    // font, taller with a larger one.
    QCOMPARE(heightLimit, std::round(18.0 * 45 * std::max(1.0, pointSize / 10.0)));
    QCOMPARE(widthLimit, 18.0 * 62);
    // Up to 12 pt, as it opened with an 810 px limit: within the 1000 px
    // screen of the reviews.
    if (pointSize <= 12) {
        QVERIFY2(prefs->height() <= 1000 - 2 * 18 - 28, qPrintable(QString::number(prefs->height())));
    }
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    const QString at = QStringLiteral("%1 pt, %2 by %3").arg(pointSize).arg(prefs->width()).arg(prefs->height());
    const qreal room = stack->height();
    const qreal limit = dialog->property("pagesHeightLimit").toReal();
    const QList<qreal> overflows = checkConfigurePagesFitOrScroll(dialog, prefs, stack, at);
    QVERIFY(!QTest::currentTestFailed());
    qreal tallest = 0;
    bool oneFillsTheRoom = false;
    for (const qreal overflow : overflows) {
        tallest = std::max(tallest, room + overflow);
        oneFillsTheRoom = oneFillsTheRoom || qAbs(overflow) <= 0.5;
    }
    // As tall as the tallest page, up to the limit; past it only for a
    // page that would have scrolled by less than two rows, which then fits
    // exactly.
    QVERIFY2(room >= std::min(tallest, limit) - 0.5, qPrintable(at));
    QVERIFY2(room <= tallest + 0.5, qPrintable(at));
    QVERIFY2(room <= limit + 0.5 || oneFillsTheRoom, qPrintable(at));
    // The buttons at the window's foot, under the pages.
    const QRectF footer = sceneRect(qvariant_cast<QQuickItem *>(dialog->property("footer")));
    QCOMPARE(footer.bottom(), qreal(prefs->height()));
    QCOMPARE(sceneRect(stack).bottom(), footer.top());
    // No wider than the limit, unless the labels beside the fields need
    // it, on every page.
    QVERIFY2(prefs->width() <= std::max(widthLimit, std::ceil(dialog->property("pageListWidth").toReal() + 1
                                                                + stack->property("wideWidth").toReal())) + 0.5,
             qPrintable(at));
    for (int index = 0; index < 5; ++index) {
        QQuickItem *page = configurePage(stack, index);
        QVERIFY2(evaluate(page, QStringLiteral("measures.wideMode")).toBool(),
                 qPrintable(QStringLiteral("%1, page %2").arg(at).arg(index)));
    }
    if (pointSize == 10) {
        // Every page whole: the tallest needs no more than the limit.
        for (const qreal overflow : overflows) {
            QVERIFY2(overflow <= 0.5, qPrintable(at));
        }
    }
    if (pointSize == 12) {
        // As it opened with an 810 px limit: every page whole, the tallest
        // past 810 px by less than a row, which fits.
        for (const qreal overflow : overflows) {
            QVERIFY2(overflow <= 0.5, qPrintable(at));
        }
    }
    if (pointSize == 24) {
        // Within the limit, which leaves the screen's height to the
        // pages: on the 1600 px desktop, every page whole, Visualization
        // too, which scrolled two thirds of its settings out of view
        // under an 810 px limit. Taller than wide, it spends the height
        // first.
        QVERIFY2(prefs->height() <= heightLimit, qPrintable(at));
        QVERIFY2(prefs->height() > 18 * 45, qPrintable(at));
        for (const qreal overflow : overflows) {
            QVERIFY2(overflow <= 0.5, qPrintable(at));
        }
        // As wide as its labels beside its fields need, which is less than
        // the 49 grid units scaled with the font that it opened at, as
        // wide as the screen, and less than the 1600 px main window.
        QCOMPARE(prefs->width(), qCeil(dialog->property("pageListWidth").toReal() + 1
                                       + stack->property("wideWidth").toReal()));
        QVERIFY2(prefs->width() < 0.8 * 49 * 18 * 2.4, qPrintable(at));
        QVERIFY2(prefs->width() < 1600, qPrintable(at));
    }
    QVERIFY(reject(dialog));
}

namespace {

// What each row of a Configure form, or of a page's measure, gives the
// form, as text: its label, its text, its size and its Layout properties.
// A width the form takes from Layout.preferredWidth leaves out the row's
// own.
QStringList formRowsOf(QObject *owner) {
    QStringList rows;
    const QJSValue list = owner->property("rows").value<QJSValue>();
    const int count = list.property(QStringLiteral("length")).toInt();
    const auto number = [](qreal value) { return QString::number(value, 'f', 3); };
    for (int i = 0; i < count; ++i) {
        auto *row = qobject_cast<QQuickItem *>(list.property(i).toQObject());
        if (row == nullptr) {
            rows << QStringLiteral("(none)");
            continue;
        }
        const qreal preferredWidth = evaluate(row, QStringLiteral("Layout.preferredWidth")).toReal();
        QStringList fields{evaluate(row, QStringLiteral("Kirigami.FormData.label")).toString(),
                           row->property("text").toString(),
                           number(preferredWidth > 0 ? preferredWidth : row->implicitWidth()),
                           number(row->implicitHeight()),
                           number(evaluate(row, QStringLiteral("Layout.preferredHeight")).toReal()),
                           number(evaluate(row, QStringLiteral("Layout.minimumWidth")).toReal()),
                           number(evaluate(row, QStringLiteral("Layout.maximumWidth")).toReal()),
                           evaluate(row, QStringLiteral("Layout.fillWidth")).toString(),
                           number(evaluate(row, QStringLiteral("Layout.topMargin")).toReal()),
                           number(evaluate(row, QStringLiteral("Layout.bottomMargin")).toReal())};
        if (row->property("formHelpText").toBool()) {
            fields << QStringLiteral("help") << number(row->property("indent").toReal())
                   << number(row->property("minimumTextWidth").toReal());
        }
        // A measure has every row of its page, which shows them all.
        fields << (row->isVisible() || !row->parentItem()->isVisible() ? QStringLiteral("shown")
                                                                       : QStringLiteral("hidden"));
        rows << fields.join(QStringLiteral(" | "));
    }
    return rows;
}

// A page's sizes as Configure reads them: its own, or its measure's.
QList<qreal> configurePageSizes(QQuickItem *slotOrPage) {
    return {slotOrPage->property("wholeHeight").toReal(), slotOrPage->property("wideWidth").toReal(),
            slotOrPage->property("minimumWidth").toReal(), slotOrPage->property("labelWidth").toReal()};
}

// Shows every page of Configure, `dialog` in `prefs`, in turn, and checks
// that each page made as it shows has the sizes and rows its measure gave
// while it was not made, and that the window keeps its size.
void checkConfigureMakesPagesAsMeasured(QObject *dialog, QQuickWindow *prefs, QQuickItem *stack, const QString &at) {
    QTRY_VERIFY(!layoutPendingUnder(prefs->contentItem()));
    const QSize opened = prefs->size();
    const qreal openedHeight = stack->implicitHeight();
    const qreal openedLabels = stack->property("labelWidth").toReal();
    QHash<int, QList<qreal>> measured;
    QHash<int, QStringList> measuredRows;
    for (int index = 0; index < 5; ++index) {
        QQuickItem *slot = stack->childItems().at(index);
        if (slot->property("made").toBool()) {
            continue;
        }
        auto *measure = qvariant_cast<QQuickItem *>(slot->property("measureItem"));
        QVERIFY2(measure != nullptr, qPrintable(QStringLiteral("%1, page %2").arg(at).arg(index)));
        measured.insert(index, configurePageSizes(slot));
        measuredRows.insert(index, formRowsOf(measure));
    }
    QVERIFY2(!measured.isEmpty(), qPrintable(at));
    qreal tallest = 0;
    for (int index = 0; index < 5; ++index) {
        const QString where = QStringLiteral("%1, page %2").arg(at).arg(index);
        QVERIFY(dialog->setProperty("pageIndex", index));
        QQuickItem *page = configurePage(stack, index);
        QVERIFY2(page != nullptr, qPrintable(where));
        QTRY_VERIFY2(page->isVisible() && !layoutPendingUnder(prefs->contentItem()), qPrintable(where));
        QCOMPARE(prefs->size(), opened);
        if (measured.contains(index)) {
            QCOMPARE(configurePageSizes(page), measured.value(index));
            const QStringList rows = formRowsOf(page);
            const QStringList expected = measuredRows.value(index);
            QCOMPARE(rows.size(), expected.size());
            for (int row = 0; row < rows.size(); ++row) {
                QVERIFY2(rows[row] == expected[row],
                         qPrintable(QStringLiteral("%1, row %2:\n page    %3\n measure %4")
                                        .arg(where).arg(row).arg(rows[row], expected[row])));
            }
        }
        tallest = std::max(tallest, page->property("wholeHeight").toReal());
    }
    // Made, every page is as large as measured: the window opened as tall
    // as the tallest, and the labels' column is where it was.
    QCOMPARE(stack->implicitHeight(), openedHeight);
    QCOMPARE(stack->implicitHeight(), tallest);
    QCOMPARE(stack->property("labelWidth").toReal(), openedLabels);
    QCOMPARE(prefs->size(), opened);
}

} // namespace

void UiDialogsTest::configureMakesAPageAsItFirstShows_data() {
    QTest::addColumn<int>("pointSize");
    QTest::addRow("10 pt") << 10;
    QTest::addRow("24 pt") << 24;
}

// Configure makes a page as it first shows, and Library and Last.fm, whose
// rows follow the folders and the account, as it opens: making all five
// before its first frame took about two thirds of the time it took to open
// (#734). It still opens as large as its largest page (#585), from the
// measures of the pages it has yet to make, which give the sizes and rows
// the pages have once made, at the width it opens at and at its narrowest:
// no page changes the window's size or the labels' column as it shows.
void UiDialogsTest::configureMakesAPageAsItFirstShows() {
    QFETCH(int, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QVERIFY(bridgeOf(window)->setProperty("lastFmBuildConfigured", true));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    // Library, which it opens on, and Last.fm, which follows the account.
    QList<bool> madeAsItOpens(5, false);
    madeAsItOpens[kLibraryPage] = true;
    madeAsItOpens[kLastFmPage] = true;
    for (int index = 0; index < 5; ++index) {
        QCOMPARE(stack->childItems().at(index)->property("made").toBool(), madeAsItOpens[index]);
        QCOMPARE(configurePage(stack, index) != nullptr, madeAsItOpens[index]);
    }
    for (const QString &name : {QStringLiteral("spectrogramZoomCheckBox"), QStringLiteral("systemMediaControlsCheckBox"),
                                QStringLiteral("replayGainModeComboBox")}) {
        QVERIFY2(object(prefs, name) == nullptr, qPrintable(name));
    }
    checkConfigureMakesPagesAsMeasured(dialog, prefs, stack, QStringLiteral("%1 pt").arg(pointSize));
    QVERIFY(!QTest::currentTestFailed());
    // Made once, a page stays.
    QVERIFY(dialog->setProperty("pageIndex", kLibraryPage));
    QPointer<QQuickItem> visualization = configurePage(stack, kVisualizationPage);
    QVERIFY(reject(dialog));
    QVERIFY(QMetaObject::invokeMethod(dialog, "openPage", Q_ARG(QVariant, kGeneralPage)));
    QVERIFY(waitForDialogWindow(dialog));
    QVERIFY(!visualization.isNull());
    QCOMPARE(configurePage(stack, kVisualizationPage), visualization.data());
    QVERIFY(reject(dialog));

    // At its narrowest, with the labels above the fields on some pages,
    // before those pages show.
    DialogsWindow second;
    QVERIFY2(second.window != nullptr, "Main.qml failed to show");
    QObject *narrow = openPreferences(second.window, kLibraryPage);
    QVERIFY(narrow != nullptr);
    QQuickWindow *narrowWindow = windowOf(narrow);
    QQuickItem *narrowStack = nullptr;
    QTRY_VERIFY((narrowStack = visibleNamed(narrowWindow, QStringLiteral("preferencesPages"))) != nullptr);
    narrowWindow->resize(narrowWindow->minimumWidth(), narrowWindow->height());
    QTRY_COMPARE(narrowWindow->contentItem()->width(), qreal(narrowWindow->minimumWidth()));
    QTRY_VERIFY(!layoutPendingUnder(narrowWindow->contentItem()));
    bool someNarrow = false;
    // The pages measured until they show.
    for (const int index : {kGeneralPage, kPlaybackPage, kVisualizationPage}) {
        auto *measure = qvariant_cast<QQuickItem *>(narrowStack->childItems().at(index)->property("measureItem"));
        QVERIFY(measure != nullptr);
        someNarrow = someNarrow || !measure->property("wideMode").toBool();
    }
    QVERIFY(someNarrow);
    checkConfigureMakesPagesAsMeasured(narrow, narrowWindow, narrowStack, QStringLiteral("%1 pt, narrowest").arg(pointSize));
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY(reject(narrow));
}

// A page out of view keeps its height as its rows change: the Last.fm page,
// given a long status while Configure shows Library, says it needs the room
// it takes once in view, and Configure's pages take the tallest page's
// height. Configure opened after that is tall enough for it.
void UiDialogsTest::configureMeasuresAPageThatGrowsOutOfView() {
    const ScopedApplicationFont font(10);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", true));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    QQuickItem *lastFm = configurePage(stack, kLastFmPage);
    QVERIFY(!lastFm->isVisible());
    const qreal before = lastFm->property("wholeHeight").toReal();
    QVERIFY2(before > 0, qPrintable(QString::number(before)));

    QStringList status;
    for (int line = 0; line < 30; ++line) {
        status << QStringLiteral("A status that runs long enough to wrap across the help text's column.");
    }
    QVERIFY(bridge->setProperty("lastFmStatusText", status.join(QLatin1Char(' '))));
    QVERIFY(bridge->setProperty("lastFmPendingScrobbleCount", 3));
    QTRY_VERIFY(!layoutPendingUnder(lastFm));
    const qreal grown = lastFm->property("wholeHeight").toReal();
    QVERIFY2(grown > before + 200, qPrintable(QStringLiteral("%1, before %2").arg(grown).arg(before)));
    QVERIFY(!lastFm->isVisible());
    // The tallest page now.
    QCOMPARE(stack->implicitHeight(), grown);
    // As tall as it said once in view.
    dialog->setProperty("pageIndex", kLastFmPage);
    QTRY_VERIFY(lastFm->isVisible() && !layoutPendingUnder(lastFm));
    QCOMPARE(lastFm->property("wholeHeight").toReal(),
             std::ceil(lastFm->property("contentHeight").toReal() + lastFm->property("topPadding").toReal()
                       + lastFm->property("bottomPadding").toReal()));
    QCOMPARE(lastFm->property("wholeHeight").toReal(), grown);
    QVERIFY(reject(dialog));

    // Opened for the first time with the long status, on Library, in a
    // window of its own: Last.fm shows whole.
    DialogsWindow second;
    QVERIFY2(second.window != nullptr, "Main.qml failed to show");
    QObject *secondBridge = bridgeOf(second.window);
    QVERIFY(secondBridge->setProperty("lastFmBuildConfigured", true));
    QVERIFY(secondBridge->setProperty("lastFmStatusText", status.mid(0, 28).join(QLatin1Char(' '))));
    QVERIFY(secondBridge->setProperty("lastFmPendingScrobbleCount", 3));
    QObject *secondDialog = openPreferences(second.window, kLibraryPage);
    QVERIFY(secondDialog != nullptr);
    QQuickWindow *secondPrefs = windowOf(secondDialog);
    QQuickItem *secondStack = nullptr;
    QTRY_VERIFY((secondStack = visibleNamed(secondPrefs, QStringLiteral("preferencesPages"))) != nullptr);
    // Last.fm is the tallest page.
    QCOMPARE(secondStack->implicitHeight(), configurePage(secondStack, kLastFmPage)->property("wholeHeight").toReal());
    checkEveryConfigurePageIsWhole(secondDialog, secondPrefs, secondStack, QStringLiteral("long status"));
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY(reject(secondDialog));
}

void UiDialogsTest::configureKeepsTicksAndGroupsClearOfTheNextRow_data() {
    QTest::addColumn<int>("pointSize");
    QTest::newRow("10 pt") << 10;
    QTest::newRow("24 pt") << 24;
}

// The Dynamic range slider's ticks keep 10 px from the next row, with its
// label still on the slider's middle (they crowded Frequency axis at 4 px),
// and Watch library folders is a group's gap under the folders' buttons
// (at 4 px, it read as one of their row).
void UiDialogsTest::configureKeepsTicksAndGroupsClearOfTheNextRow() {
    QFETCH(int, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    const auto gap = [](QQuickItem *above, QQuickItem *below) {
        return sceneRect(below).top() - sceneRect(above).bottom();
    };

    QQuickItem *add = nullptr;
    QTRY_VERIFY((add = visibleNamed(prefs, QStringLiteral("libraryRootAddButton"))) != nullptr);
    QQuickItem *watch = visibleNamed(prefs, QStringLiteral("libraryWatchCheckBox"));
    QVERIFY(watch != nullptr);
    QTRY_VERIFY(!layoutPending(watch) && !layoutPending(add));
    const qreal groupGap = gap(add, watch);
    QVERIFY2(qAbs(groupGap - 16) <= 1, qPrintable(QString::number(groupGap)));

    QVERIFY(dialog->setProperty("pageIndex", kVisualizationPage));
    QQuickItem *slider = nullptr;
    QTRY_VERIFY((slider = visibleNamed(prefs, QStringLiteral("dbRangeSlider"))) != nullptr);
    QQuickItem *range = visibleNamed(prefs, QStringLiteral("dbRangeRow"));
    QQuickItem *next = visibleNamed(prefs, QStringLiteral("spectrogramLogScaleCheckBox"));
    QVERIFY(range != nullptr && next != nullptr);
    QTRY_VERIFY(!layoutPending(range) && !layoutPending(next));
    // A row as tall as its label's line may put a fraction more under it.
    const qreal tickGap = gap(range, next);
    QVERIFY2(tickGap >= 9, qPrintable(QString::number(tickGap)));
    QQuickItem *label = nullptr;
    for (QQuickItem *child : range->parentItem()->childItems()) {
        if (child->property("formLabel").toBool() && child->property("item").value<QQuickItem *>() == range) {
            label = child;
        }
    }
    QVERIFY(label != nullptr);
    if (range->parentItem()->property("wideMode").toBool()) {
        const qreal apart = sceneRect(label).center().y() - sceneRect(slider).center().y();
        QVERIFY2(qAbs(apart) <= 1, qPrintable(QString::number(apart)));
    }
    QVERIFY(reject(dialog));
}

void UiDialogsTest::checkConfigureGroupsItsSettingsOnFourPages(QQuickWindow *window) {
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    // General first, as in KDE's applications.
    QCOMPARE(dialog->property("pageTitles").toStringList(),
             QStringList({QStringLiteral("General"), QStringLiteral("Library"), QStringLiteral("Playback"),
                          QStringLiteral("Visualization"), QStringLiteral("Last.fm")}));
    QCOMPARE(dialog->property("generalPageIndex").toInt(), kGeneralPage);
    QCOMPARE(dialog->property("libraryPageIndex").toInt(), kLibraryPage);
    QCOMPARE(dialog->property("playbackPageIndex").toInt(), kPlaybackPage);
    QCOMPARE(dialog->property("visualizationPageIndex").toInt(), kVisualizationPage);
    QCOMPARE(dialog->property("lastFmPageIndex").toInt(), kLastFmPage);
    const QStringList pageNames{QStringLiteral("preferencesGeneralPage"), QStringLiteral("preferencesLibraryPage"),
                                QStringLiteral("preferencesPlaybackPage"), QStringLiteral("preferencesVisualizationPage"),
                                QStringLiteral("preferencesLastFmPage")};
    for (int page = 0; page < pageNames.size(); ++page) {
        dialog->setProperty("pageIndex", page);
        QQuickItem *made = configurePage(stack, page);
        QVERIFY2(made != nullptr, qPrintable(pageNames[page]));
        QCOMPARE(made->objectName(), pageNames[page]);
    }

    // Each setting on its page, in the order the page shows them.
    const QList<QPair<int, QStringList>> placement{
        {kLibraryPage, {QStringLiteral("libraryWatchCheckBox"), QStringLiteral("librarySortComboBox")}},
        {kVisualizationPage, {QStringLiteral("visualizationAnalysisHeading"), QStringLiteral("spectrogramViewComboBox"),
             QStringLiteral("spectrogramFftComboBox"), QStringLiteral("dbRangeSlider"),
             QStringLiteral("spectrogramLogScaleCheckBox"), QStringLiteral("spectrogramFrequencyCapCheckBox"),
             QStringLiteral("visualizationDisplayHeading"), QStringLiteral("spectrogramDisplayComboBox"),
             QStringLiteral("spectrogramScaleCheckBox"), QStringLiteral("spectrogramFpsCheckBox"),
             QStringLiteral("spectrogramCrosshairCheckBox"), QStringLiteral("showLevelMeterCheckBox"),
             QStringLiteral("visualizationInteractionHeading"), QStringLiteral("channelButtonsComboBox"),
             QStringLiteral("spectrogramZoomCheckBox"), QStringLiteral("stretchShortTracksCheckBox")}},
        {kGeneralPage, {QStringLiteral("viewerFullscreenComboBox"), QStringLiteral("showFullscreenTitleStripCheckBox"),
             QStringLiteral("preventDisplaySleepInFullscreenCheckBox"),
             QStringLiteral("systemMediaControlsCheckBox")}},
        {kPlaybackPage, {QStringLiteral("replayGainModeComboBox"), QStringLiteral("replayGainHelp"),
             QStringLiteral("replayGainFallbackSpinBox"), QStringLiteral("replayGainPreampSpinBox"),
             QStringLiteral("replayGainGainsHelp"), QStringLiteral("replayGainShowComboBox")}},
        {kLastFmPage, {QStringLiteral("lastFmScrobblingCheckBox")}},
    };
    for (const auto &[page, controls] : placement) {
        dialog->setProperty("pageIndex", page);
        QQuickItem *pageItem = configurePage(stack, page);
        QTRY_VERIFY(pageItem->isVisible() && !layoutPendingUnder(pageItem));
        qreal lastTop = -1;
        for (const QString &name : controls) {
            const QList<QQuickItem *> found = itemsNamed(stack, name);
            QVERIFY2(found.size() == 1, qPrintable(name));
            QVERIFY2(itemsNamed(pageItem, name).size() == 1,
                     qPrintable(QStringLiteral("%1 is not on %2").arg(name, pageNames[page])));
            const qreal top = sceneRect(found.first()).top();
            QVERIFY2(top > lastTop, qPrintable(name));
            lastTop = top;
        }
    }

    // A check box doesn't say its row's label again ("Zoom: Allow zooming"),
    // and where that shortens it, is named by the whole phrase for a screen
    // reader, which hears it alone. One that reads alone keeps Qt's name,
    // its text.
    struct Phrase { const char *box; const char *label; const char *text; const char *spoken; };
    for (const Phrase &phrase : {
             Phrase{"showLevelMeterCheckBox", "Level meter:", "Show at the end of each lane",
                    "Show a level meter at the end of each lane"},
             Phrase{"spectrogramZoomCheckBox", "Zoom:", "Scroll to zoom in and out", nullptr}}) {
        QQuickItem *box = itemsNamed(stack, QString::fromLatin1(phrase.box)).value(0);
        QVERIFY2(box != nullptr, phrase.box);
        QCOMPARE(evaluate(box, QStringLiteral("Kirigami.FormData.label")).toString(), QString::fromLatin1(phrase.label));
        QCOMPARE(box->property("text").toString(), QString::fromLatin1(phrase.text));
        if (phrase.spoken == nullptr) {
            continue;
        }
        QAccessibleInterface *spoken = QAccessible::queryAccessibleInterface(box);
        QVERIFY2(spoken != nullptr, phrase.box);
        QCOMPARE(spoken->text(QAccessible::Name), QString::fromLatin1(phrase.spoken));
    }

    const auto gap = [](QQuickItem *above, QQuickItem *below) {
        return sceneRect(below).top() - sceneRect(above).bottom();
    };
    // Within a pixel: a labelled row is as tall as its label's line, which
    // may be a fraction taller than its control.
    const auto gapIs = [&](QQuickItem *above, QQuickItem *below, qreal expected) {
        const qreal actual = gap(above, below);
        if (qAbs(actual - expected) < 1) {
            return true;
        }
        qWarning().noquote() << QStringLiteral("%1 px, not %2, between %3 and %4")
                                    .arg(actual).arg(expected).arg(describeItem(above), describeItem(below));
        return false;
    };
    const auto helpLabel = [&](const char *help) {
        QQuickItem *item = visibleNamed(prefs, QString::fromLatin1(help));
        return item != nullptr ? itemsNamed(item, QStringLiteral("formHelpTextLabel")).value(0) : nullptr;
    };
    const auto named = [&](const char *name) { return visibleNamed(prefs, QString::fromLatin1(name)); };

    // Visualization: analysis, then display, then interaction, each under
    // its subheading, 16 px below the group above and 8 px above its rows.
    dialog->setProperty("pageIndex", kVisualizationPage);
    QTRY_VERIFY(named("spectrogramZoomCheckBox") != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kVisualizationPage)));
    // The tallest page, whole in the window as it opens: the pages are laid
    // out only once it shows, so its size cannot follow them.
    QQuickItem *visualization = configurePage(stack, kVisualizationPage);
    QVERIFY2(visualization->property("contentHeight").toReal() <= visualization->height() + 0.5,
             qPrintable(QStringLiteral("%1 of %2").arg(visualization->property("contentHeight").toReal())
                            .arg(visualization->height())));
    QQuickItem *capHelp = helpLabel("frequencyCapHelp");
    QQuickItem *crosshairHelp = helpLabel("crosshairHelp");
    QQuickItem *zoomHelp = helpLabel("zoomHelp");
    QVERIFY(capHelp != nullptr && crosshairHelp != nullptr && zoomHelp != nullptr);
    const auto subheading = [&](const char *row) {
        QQuickItem *item = named(row);
        return item != nullptr ? itemsNamed(item, QStringLiteral("formSubheading")).value(0) : nullptr;
    };
    QQuickItem *analysis = subheading("visualizationAnalysisHeading");
    QQuickItem *display = subheading("visualizationDisplayHeading");
    QQuickItem *interaction = subheading("visualizationInteractionHeading");
    QVERIFY(analysis != nullptr && display != nullptr && interaction != nullptr);
    QCOMPARE(analysis->property("text").toString(), QStringLiteral("Analysis"));
    QCOMPARE(display->property("text").toString(), QStringLiteral("Display"));
    QCOMPARE(interaction->property("text").toString(), QStringLiteral("Interaction"));
    for (QQuickItem *heading : {analysis, display, interaction}) {
        QCOMPARE(heading->property("font").value<QFont>().weight(), QFont::DemiBold);
    }
    // The first starts the form, under the page's title.
    QQuickItem *visualizationTitle = itemsNamed(configurePage(stack, kVisualizationPage), QStringLiteral("preferencesPageTitle")).value(0);
    QVERIFY(visualizationTitle != nullptr);
    QVERIFY(visualizationTitle->property("font").value<QFont>().pointSizeF()
            >= analysis->property("font").value<QFont>().pointSizeF() * 1.25);
    // 12 px under the larger title, so the rows start about where they did.
    QVERIFY(gapIs(visualizationTitle, analysis, 12));
    QVERIFY(gapIs(analysis, named("spectrogramViewComboBox"), 8));
    QVERIFY(gapIs(capHelp, display, 16));
    QVERIFY(gapIs(display, named("spectrogramDisplayComboBox"), 8));
    QVERIFY(gapIs(named("showLevelMeterCheckBox"), interaction, 16));
    QVERIFY(gapIs(interaction, named("channelButtonsComboBox"), 8));
    // Where the fields start.
    for (QQuickItem *heading : {analysis, display, interaction}) {
        QCOMPARE(sceneRect(heading).left(), sceneRect(named("spectrogramViewComboBox")).left());
    }
    // Within a group, the rows are 4 px apart; a help text is 4 px under
    // its control and 12 px above the next row.
    // The Show group's three check boxes are together, the crosshair's last
    // with its help under it (which read as Frame rate's while that was
    // between them; before, Frame rate stood apart under the help).
    QVERIFY(gapIs(named("spectrogramScaleCheckBox"), named("spectrogramFpsCheckBox"), 4));
    QVERIFY(gapIs(named("spectrogramFpsCheckBox"), named("spectrogramCrosshairCheckBox"), 4));
    QVERIFY(gapIs(named("spectrogramCrosshairCheckBox"), crosshairHelp, 4));
    QVERIFY(gapIs(crosshairHelp, named("showLevelMeterCheckBox"), 12));
    QVERIFY(gapIs(named("spectrogramFrequencyCapCheckBox"), capHelp, 4));
    QVERIFY(gapIs(named("spectrogramZoomCheckBox"), zoomHelp, 4));
    QVERIFY(gapIs(zoomHelp, named("stretchShortTracksCheckBox"), 12));
    // A long help text wraps at about 440 px.
    QVERIFY2(capHelp->property("lineCount").toInt() >= 2, qPrintable(describeItem(capHelp)));
    QVERIFY2(capHelp->width() <= 440.5 && capHelp->width() >= 420, qPrintable(describeItem(capHelp)));

    // General: the viewers, then Plasma's media controls, two groups apart
    // by the room between them, with no subheading: only a page of three or
    // more groups heads them, and "Media controls:" names the second (a heading
    // over a single check box would repeat what its label names).
    dialog->setProperty("pageIndex", kGeneralPage);
    QQuickItem *media = nullptr;
    QTRY_VERIFY((media = named("systemMediaControlsCheckBox")) != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kGeneralPage)));
    QQuickItem *generalPage = configurePage(stack, kGeneralPage);
    QVERIFY(named("desktopIntegrationGap") != nullptr);
    for (QQuickItem *subheading : itemsNamed(generalPage, QStringLiteral("formSubheading"))) {
        QVERIFY2(!subheading->isVisible(), qPrintable(describeItem(subheading)));
    }
    QVERIFY(gapIs(named("preventDisplaySleepInFullscreenCheckBox"), media, 16));
    QQuickItem *mediaHelp = helpLabel("systemMediaControlsHelp");
    QVERIFY(mediaHelp != nullptr);
    QVERIFY(gapIs(media, mediaHelp, 4));
    QVERIFY2(mediaHelp->width() <= 440.5, qPrintable(describeItem(mediaHelp)));
    // What the check box does beyond its own words, in two lines: it
    // repeated "appears in Plasma's media controls" and ended on a
    // one-word line.
    QCOMPARE(mediaHelp->property("text").toString(),
             QStringLiteral("Ferrous responds to Play/Pause, Previous, Next and Stop through Plasma. "
                            "The volume keys control the system volume."));
    QCOMPARE(mediaHelp->property("lineCount").toInt(), 2);

    // Playback: the mode with what ReplayGain does, the two gains as a
    // pair with their help under them both, and where the applied gain
    // shows, 16 px apart (the last stood 4 px under the gains, which read
    // as one list with it; then Preamp's help parted the gains, and the
    // fallback stood alone over the last).
    dialog->setProperty("pageIndex", kPlaybackPage);
    QQuickItem *showGain = nullptr;
    QTRY_VERIFY((showGain = named("replayGainShowComboBox")) != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kPlaybackPage)));
    QQuickItem *modeHelp = helpLabel("replayGainHelp");
    QQuickItem *gainsHelp = helpLabel("replayGainGainsHelp");
    QVERIFY(modeHelp != nullptr && gainsHelp != nullptr);
    QVERIFY(gapIs(named("replayGainModeComboBox"), modeHelp, 4));
    QVERIFY(gapIs(modeHelp, named("replayGainFallbackSpinBox"), 16));
    QVERIFY(gapIs(named("replayGainFallbackSpinBox"), named("replayGainPreampSpinBox"), 4));
    QVERIFY(gapIs(named("replayGainPreampSpinBox"), gainsHelp, 4));
    QVERIFY(gapIs(gainsHelp, showGain, 16));
    QVERIFY(reject(dialog));
}

// The labels' column is as wide on every page of Configure: the fields of
// the labelled rows start at one x as the pages change, rather than where
// each page's own widest label ends.
void UiDialogsTest::checkConfigureLabelsEndAtOnePlaceOnEveryPage(QQuickWindow *window) {
    // Last.fm has labelled rows in a build with it.
    const bool configured = bridgeOf(window)->property("lastFmBuildConfigured").toBool();
    QVERIFY(bridgeOf(window)->setProperty("lastFmBuildConfigured", true));
    const auto restore = qScopeGuard([&] { bridgeOf(window)->setProperty("lastFmBuildConfigured", configured); });
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    QCOMPARE(formModes(dialog, stack), QList<bool>(5, true));
    // The x of each labelled field, on page `page`.
    const auto fieldsOf = [&](int page) {
        QList<qreal> xs;
        QQuickItem *form = itemsNamed(configurePage(stack, page), QStringLiteral("preferencesForm")).value(0);
        if (form == nullptr || !form->isVisible() || layoutPending(form)) {
            return xs;
        }
        for (QQuickItem *item : form->childItems()) {
            if (item->isVisible()
                && !evaluate(item, QStringLiteral("Kirigami.FormData.label")).toString().trimmed().isEmpty()) {
                xs.push_back(sceneRect(item).left());
            }
        }
        return xs;
    };
    QList<qreal> all;
    QStringList described;
    for (int page = 0; page < 5; ++page) {
        dialog->setProperty("pageIndex", page);
        QList<qreal> xs;
        QTRY_VERIFY2(!(xs = fieldsOf(page)).isEmpty(), qPrintable(QString::number(page)));
        QStringList texts;
        for (qreal x : xs) {
            texts << QString::number(x);
        }
        described << QStringLiteral("page %1: %2").arg(page).arg(texts.join(QLatin1Char(' ')));
        all += xs;
    }
    const auto [lowest, highest] = std::minmax_element(all.begin(), all.end());
    QVERIFY2(*highest - *lowest <= 1, qPrintable(described.join(QLatin1Char('\n'))));
    QVERIFY(reject(dialog));
}

// A path the dialogs show but do not edit is a label: one line, elided in
// the middle, so its start and its name stay, with the whole path in a
// tooltip; not a read-only text field, which looks editable.
void UiDialogsTest::checkReadOnlyPathsAreMiddleElidedLabelsWithATooltip(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    const QString longPath = QStringLiteral("/fixture/a folder with a long enough name to run past the dialog/"
                                            "and another level that is long as well/of music");
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{
        QVariantMap{{QStringLiteral("path"), longPath}, {QStringLiteral("name"), QStringLiteral("Music")},
                    {QStringLiteral("displayName"), QStringLiteral("Music")}, {QStringLiteral("trackCount"), 12}},
    }));
    const auto checkPath = [&](QQuickItem *label, const QString &where) {
        QVERIFY2(label != nullptr, qPrintable(where));
        QVERIFY2(!label->property("cursorPosition").isValid(), qPrintable(where));
        QCOMPARE(label->property("text").toString(), longPath);
        QCOMPARE(label->property("elide").toInt(), int(Qt::ElideMiddle));
        QCOMPARE(label->property("lineCount").toInt(), 1);
        QTRY_VERIFY2(label->property("truncated").toBool(), qPrintable(where));
        QCOMPARE(label->property("toolTipText").toString(), longPath);
    };

    // Configure's folder list.
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *rowPath = nullptr;
    QTRY_VERIFY((rowPath = visibleNamed(prefs, QStringLiteral("libraryRootPath"))) != nullptr);
    checkPath(rowPath, QStringLiteral("folder list"));
    // Its tooltip shows on hover.
    QTest::mouseMove(prefs, QPoint(1, 1));
    QTest::mouseMove(prefs, sceneRect(rowPath).center().toPoint());
    QTRY_VERIFY(evaluate(rowPath, QStringLiteral("ToolTip.visible")).toBool());
    QCOMPARE(evaluate(rowPath, QStringLiteral("ToolTip.text")).toString(), longPath);
    QTest::mouseMove(prefs, sceneRect(visibleNamed(prefs, QStringLiteral("preferencesPageTitle"))).center().toPoint());
    QTRY_VERIFY(!evaluate(rowPath, QStringLiteral("ToolTip.visible")).toBool());

    // Remove Library Folder's question, over Configure.
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("libraryRootList"));
    QVERIFY(list != nullptr);
    click(prefs, itemsNamed(list, QStringLiteral("libraryRootRow")).at(0));
    QTRY_COMPARE(list->property("currentIndex").toInt(), 0);
    click(prefs, visibleNamed(prefs, QStringLiteral("libraryRootRemoveButton")));
    QObject *confirm = object(window, QStringLiteral("removeLibraryRootConfirmDialog"));
    QVERIFY(waitForDialogWindow(confirm));
    QCOMPARE(confirm->property("message").toString(), QStringLiteral("Remove the library folder \u201cMusic\u201d?"));
    checkPath(visibleNamed(windowOf(confirm), QStringLiteral("confirmDialogPath")), QStringLiteral("question"));
    QTest::keyClick(windowOf(confirm), Qt::Key_Escape);
    QTRY_VERIFY(!confirm->property("visible").toBool());

    // Rename Library Folder, over Configure.
    QVERIFY(QMetaObject::invokeMethod(window, "openLibraryRootNameDialog", Q_ARG(QVariant, QStringLiteral("rename")),
                                      Q_ARG(QVariant, longPath), Q_ARG(QVariant, QStringLiteral("Music"))));
    QObject *nameDialog = object(window, QStringLiteral("libraryRootNameDialog"));
    QVERIFY(waitForDialogWindow(nameDialog));
    QCOMPARE(windowOf(nameDialog)->transientParent(), prefs);
    checkPath(visibleNamed(windowOf(nameDialog), QStringLiteral("libraryRootPathField")), QStringLiteral("rename"));
    QTest::keyClick(windowOf(nameDialog), Qt::Key_Escape);
    QTRY_VERIFY(!nameDialog->property("visible").toBool());
    QVERIFY(reject(dialog));
}

// Add and Rename Library Folder show a typical folder's path whole, in a
// path 24 grid units wide, with the help under the name on one line (a
// 16-unit path elided a short one beside wide gutters), and the name in a
// field 14 grid units wide, as wide as a name. The name has no
// placeholder, which read as a prompt to type a path; the help says what an
// empty name does, which the library does (LibraryRoot::display_name).
void UiDialogsTest::checkLibraryFolderNameDialogShowsItsPath(QQuickWindow *window, qreal pointSize) {
    const QString path = QStringLiteral("/home/listener/Music/Collection/Library");
    QObject *dialog = object(window, QStringLiteral("libraryRootNameDialog"));
    int typicalWidth = 0;
    for (const QString &mode : {QStringLiteral("add"), QStringLiteral("rename")}) {
        QVERIFY(QMetaObject::invokeMethod(window, "openLibraryRootNameDialog", Q_ARG(QVariant, mode),
                                          Q_ARG(QVariant, path), Q_ARG(QVariant, QStringLiteral("Library"))));
        QVERIFY(waitForDialogWindow(dialog));
        QQuickWindow *nameWindow = windowOf(dialog);
        QQuickItem *body = visibleNamed(nameWindow, QStringLiteral("dialogBody"));
        QTRY_VERIFY(!layoutPending(body));
        QQuickItem *pathLabel = visibleNamed(nameWindow, QStringLiteral("libraryRootPathField"));
        QQuickItem *name = visibleNamed(nameWindow, QStringLiteral("libraryRootNameField"));
        QVERIFY(pathLabel != nullptr && name != nullptr);
        const QString where = QStringLiteral("%1: path %2 wide, window %3 wide")
            .arg(mode).arg(pathLabel->width()).arg(nameWindow->width());
        QVERIFY2(!pathLabel->property("truncated").toBool(), qPrintable(where));
        const qreal gridUnit = paletteOf(window)->property("gridUnit").toReal();
        const qreal inset = dialog->property("contentPadding").toReal();
        QVERIFY2(sceneRect(pathLabel).right() <= nameWindow->width() - inset + 0.5, qPrintable(where));
        // The name's field as wide as a name, 14 grid units of its font,
        // under the path's start (across the dialog, it was 1055 px wide at
        // 24 pt for a short label).
        QCOMPARE(name->width(), 14 * gridUnit);
        QCOMPARE(sceneRect(name).left(), sceneRect(pathLabel).left());
        // The window as wide as its form: the path whole or the name's
        // field, whichever is wider, and its inset (at 24 pt, a path held
        // at 24 grid units opened it 1232 px wide, 440 px empty beside the
        // name).
        const qreal formEnd = std::max(sceneRect(name).right(),
                                       sceneRect(pathLabel).left() + pathLabel->implicitWidth());
        QVERIFY2(std::abs(nameWindow->width() - std::ceil(formEnd + inset)) <= 1
                     || nameWindow->width() == nameWindow->minimumWidth(),
                 qPrintable(where + QStringLiteral(", the form to %1").arg(formEnd)));
        if (pointSize >= 24) {
            QVERIFY2(nameWindow->width() <= 850, qPrintable(where));
        }
        typicalWidth = nameWindow->width();
        QCOMPARE(name->property("placeholderText").toString(), QString());
        QQuickItem *help = nullptr;
        for (QQuickItem *candidate : itemsNamed(body, QStringLiteral("formHelpTextLabel"))) {
            if (candidate->isVisible()) {
                help = candidate;
            }
        }
        QVERIFY(help != nullptr);
        QCOMPARE(help->property("text").toString(),
                 QStringLiteral("Optional. Without a name, the library shows the folder’s path."));
        // Under the name, wrapping at the field's right edge, so the two
        // have one right edge (on one line, it ran past the field).
        QCOMPARE(help->property("lineCount").toInt(), 2);
        QVERIFY2(std::abs(sceneRect(help).right() - sceneRect(name).right()) <= 0.5,
                 qPrintable(describeItem(help) + describeItem(name)));
        QVERIFY2(sceneRect(help).right() <= nameWindow->width() - inset + 0.5, qPrintable(where));
        // The help text ends the form at the dialogs' inset above the
        // buttons, as a confirmation's last line does (they were 35 px
        // apart, with the help text's room to a next row and the form's
        // empty last row under it).
        QQuickItem *accept = visibleNamed(nameWindow, QStringLiteral("libraryRootNameAcceptButton"));
        QVERIFY(accept != nullptr);
        const qreal aboveButtons = sceneRect(accept).top() - sceneRect(help).bottom();
        QVERIFY2(qAbs(aboveButtons - inset) < 1,
                 qPrintable(QStringLiteral("%1: %2 px above the buttons, not %3").arg(mode).arg(aboveButtons).arg(inset)));
        QTest::keyClick(nameWindow, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }
    // A path longer than 24 grid units is elided in the middle at that
    // width, which the window holds and no more.
    const QString longPath = QStringLiteral("/home/listener/Music/Collection/Library/Archive/Lossless/"
                                            "Imported from the old server/2019/Spring");
    QVERIFY(QMetaObject::invokeMethod(window, "openLibraryRootNameDialog", Q_ARG(QVariant, QStringLiteral("add")),
                                      Q_ARG(QVariant, longPath), Q_ARG(QVariant, QString())));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *nameWindow = windowOf(dialog);
    QTRY_VERIFY(!layoutPending(visibleNamed(nameWindow, QStringLiteral("dialogBody"))));
    QQuickItem *pathLabel = visibleNamed(nameWindow, QStringLiteral("libraryRootPathField"));
    QVERIFY(pathLabel != nullptr);
    const qreal gridUnit = paletteOf(window)->property("gridUnit").toReal();
    QTRY_COMPARE(pathLabel->width(), 24 * gridUnit);
    QVERIFY(pathLabel->property("truncated").toBool());
    QCOMPARE(pathLabel->property("toolTipText").toString(), longPath);
    QTRY_VERIFY2(std::abs(nameWindow->width() - std::ceil(sceneRect(pathLabel).right()
                                                           + dialog->property("contentPadding").toReal())) <= 1,
             qPrintable(describeItem(pathLabel) + QStringLiteral(" in %1").arg(nameWindow->width())));
    const int longWidth = nameWindow->width();
    QVERIFY2(longWidth > typicalWidth, qPrintable(QStringLiteral("%1 then %2").arg(typicalWidth).arg(longWidth)));
    QTest::keyClick(nameWindow, Qt::Key_Escape);
    QTRY_VERIFY(!dialog->property("visible").toBool());
    // Opened again for the typical path, it is as narrow as that needs,
    // not as wide as the long path made it.
    QVERIFY(QMetaObject::invokeMethod(window, "openLibraryRootNameDialog", Q_ARG(QVariant, QStringLiteral("add")),
                                      Q_ARG(QVariant, path), Q_ARG(QVariant, QString())));
    QVERIFY(waitForDialogWindow(dialog));
    QTRY_COMPARE(windowOf(dialog)->width(), typicalWidth);
    QTest::keyClick(windowOf(dialog), Qt::Key_Escape);
    QTRY_VERIFY(!dialog->property("visible").toBool());
}

// The folders change at once, and the buttons act on the selected one.
void UiDialogsTest::checkLibraryFoldersActOnTheSelectedFolderAtOnce(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/music")}, {QStringLiteral("name"), QStringLiteral("Music")},
                    {QStringLiteral("displayName"), QStringLiteral("Music")}, {QStringLiteral("trackCount"), 1204}},
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/mnt/archive/flac")},
                    {QStringLiteral("displayName"), QStringLiteral("/mnt/archive/flac")},
                    {QStringLiteral("trackCount"), 38},
                    {QStringLiteral("unwatchedReason"), QStringLiteral("a network share")}},
    }));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *list = nullptr;
    QTRY_VERIFY((list = visibleNamed(prefs, QStringLiteral("libraryRootList"))) != nullptr);
    QTRY_COMPARE(itemsNamed(list, QStringLiteral("libraryRootRow")).size(), 2);
    QQuickItem *second = itemsNamed(list, QStringLiteral("libraryRootRow")).at(1);
    QVERIFY(itemsNamed(second, QStringLiteral("libraryRootUnwatchedLabel")).at(0)->isVisible());
    QVERIFY(!itemsNamed(itemsNamed(list, QStringLiteral("libraryRootRow")).at(0),
                        QStringLiteral("libraryRootUnwatchedLabel")).at(0)->isVisible());
    // The folders change at once, and the buttons act on the selected one.
    click(prefs, second);
    QTRY_COMPARE(list->property("currentIndex").toInt(), 1);
    QTRY_VERIFY(list->hasActiveFocus());
    // The track counts read on their rows: the selected one's on the
    // selection tint, with the list focused or not, and the other's on the
    // view.
    const auto trackCountColor = [&](int row) {
        return itemsNamed(itemsNamed(list, QStringLiteral("libraryRootRow")).at(row),
                          QStringLiteral("libraryRootTrackCount")).at(0)->property("color").value<QColor>();
    };
    QVERIFY2(contrastRatio(trackCountColor(1), tokenOf(window, "selection")) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("selected"), trackCountColor(1), tokenOf(window, "selection"))));
    QVERIFY2(contrastRatio(trackCountColor(1), tokenOf(window, "selectionInactive")) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("selected, list unfocused"), trackCountColor(1),
                                         tokenOf(window, "selectionInactive"))));
    QVERIFY2(contrastRatio(trackCountColor(0), tokenOf(window, "view")) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("unselected"), trackCountColor(0), tokenOf(window, "view"))));
    click(prefs, visibleNamed(prefs, QStringLiteral("libraryRootRemoveButton")));
    QObject *confirm = object(window, QStringLiteral("removeLibraryRootConfirmDialog"));
    QVERIFY(confirm != nullptr);
    // A window of its own above Configure's, not a popup in it.
    QVERIFY(waitForDialogWindow(confirm));
    QQuickWindow *confirmWindow = windowOf(confirm);
    QCOMPARE(confirmWindow->transientParent(), prefs);
    QCOMPARE(confirm->property("message").toString(), QStringLiteral("Remove this library folder?"));
    QCOMPARE(confirm->property("path").toString(), QStringLiteral("/mnt/archive/flac"));
    QVERIFY(confirm->property("details").toString().contains(QStringLiteral("38 tracks")));
    // Remove Folder has the page's Remove icon beside Cancel's.
    QQuickItem *removeFolder = visibleNamed(confirmWindow, QStringLiteral("confirmDialogConfirmButton"));
    QVERIFY(removeFolder != nullptr);
    QCOMPARE(evaluate(removeFolder, QStringLiteral("icon.name")).toString(), QStringLiteral("list-remove"));
    QCOMPARE(removeFolder->property("text").toString(), QStringLiteral("Remove Folder"));
    QTest::keyClick(confirmWindow, Qt::Key_Escape);
    QTRY_VERIFY(!confirm->property("visible").toBool());
    QVERIFY(dialog->property("opened").toBool());
    // Nothing waits for Apply.
    QVERIFY(!dialog->property("modified").toBool());
    QVERIFY(reject(dialog));
}

// Configure's library folders, at the default font: a framed list of
// rows, one, three or nine of them, with their paths in one column and the
// form's label on the first; the buttons act on the selected folder, and a
// path too long for its row elides in the middle.
void UiDialogsTest::libraryFolderListLaysOutItsFolders() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkLibraryFoldersAreAFramedListWithNoSelectionAtFirst(window); },
               [&] { checkLibraryFolderListIsThreeRowsTallAtLeast(window, 1); },
               [&] { checkLibraryFolderListIsThreeRowsTallAtLeast(window, 3); },
               [&] { checkLibraryFolderListIsThreeRowsTallAtLeast(window, 9); },
               [&] { checkLibraryFolderPathsShareOneColumn(window, 0); },
               [&] { checkLibraryFoldersLabelSitsOnTheFirstFoldersBaseline(window, 1); },
               [&] { checkLibraryFoldersLabelSitsOnTheFirstFoldersBaseline(window, 3); },
               [&] { checkLibraryFoldersActOnTheSelectedFolderAtOnce(window); },
               [&] { checkLibraryFolderMenuOpensOnItsFolder(window); },
               [&] { checkReadOnlyPathsAreMiddleElidedLabelsWithATooltip(window); }});
}

// A folder's menu opens on that folder: the Menu key scrolls the selected
// folder back into view first, as the menu opens beside its row (on
// Wayland, the compositor places it there), and on the part of a row
// taller than the list that is in view; a long press selects the folder it
// is on, which the menu's items then act on.
void UiDialogsTest::checkLibraryFolderMenuOpensOnItsFolder(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QVariantList folders;
    for (int i = 0; i < 40; ++i) {
        const QString path = QStringLiteral("/music/folder%1").arg(i);
        folders << QVariantMap{{QStringLiteral("path"), path}, {QStringLiteral("displayName"), path},
                               {QStringLiteral("trackCount"), 10}};
    }
    QVERIFY(bridge->setProperty("libraryRootEntries", folders));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *list = nullptr;
    QTRY_VERIFY((list = visibleNamed(prefs, QStringLiteral("libraryRootList"))) != nullptr);
    // The menu is made as it first opens.
    QObject *menu = nullptr;
    const auto rowAt = [&](int index) -> QQuickItem * {
        QQuickItem *row = nullptr;
        QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
        return row;
    };
    QTRY_VERIFY(rowAt(0) != nullptr);
    click(prefs, rowAt(0));
    QTRY_COMPARE(list->property("currentIndex").toInt(), 0);
    QTRY_VERIFY(list->hasActiveFocus());

    // Scrolled to the end, the first folder out of view: the Menu key.
    QVERIFY(list->property("contentHeight").toReal() > list->height() + 4 * rowAt(0)->height());
    list->setProperty("contentY", list->property("contentHeight").toReal() - list->height());
    QTRY_VERIFY(rowAt(0) == nullptr || !sceneRect(list).intersects(sceneRect(rowAt(0))));
    QTest::keyClick(prefs, Qt::Key_Menu);
    QTRY_VERIFY((menu = object(window, QStringLiteral("libraryRootContextMenu"))) != nullptr);
    QTRY_VERIFY(menu->property("opened").toBool());
    auto *anchor = qvariant_cast<QQuickItem *>(menu->property("parent"));
    QVERIFY(anchor != nullptr && rowAt(0) != nullptr && rowAt(0)->isAncestorOf(anchor));
    const QPointF at = anchor->mapToScene(QPointF(0, 0));
    QVERIFY2(sceneRect(list).adjusted(0, 0, 0, 1).contains(at),
             qPrintable(QStringLiteral("menu at %1,%2, outside the list").arg(at.x()).arg(at.y())));
    QTest::keyClick(qvariant_cast<QQuickItem *>(menu->property("contentItem"))->window(), Qt::Key_Escape);
    QTRY_VERIFY(!menu->property("visible").toBool());

    // A long press on another folder selects it.
    QQuickItem *held = nullptr;
    int heldIndex = -1;
    for (int i = 39; i > 0 && held == nullptr; --i) {
        QQuickItem *row = rowAt(i);
        if (row != nullptr && sceneRect(list).contains(sceneRect(row))) {
            held = row;
            heldIndex = i;
        }
    }
    QVERIFY(held != nullptr);
    const QPoint holdAt = sceneRect(held).center().toPoint();
    QTest::mousePress(prefs, Qt::LeftButton, Qt::NoModifier, holdAt);
    // The button goes up whatever fails below, after the menu has closed:
    // a release over the menu would pick an item.
    auto release = qScopeGuard([&] {
        QMetaObject::invokeMethod(menu, "close");
        QTest::mouseRelease(prefs, Qt::LeftButton, Qt::NoModifier, holdAt);
    });
    QTRY_VERIFY(menu->property("opened").toBool());
    QCOMPARE(list->property("currentIndex").toInt(), heldIndex);
    QTest::keyClick(qvariant_cast<QQuickItem *>(menu->property("contentItem"))->window(), Qt::Key_Escape);
    QTRY_VERIFY(!menu->property("visible").toBool());
    release.dismiss();
    QTest::mouseRelease(prefs, Qt::LeftButton, Qt::NoModifier, holdAt);

    // A folder whose notes make its row taller than the list: the Menu key
    // and Shift+F10 open the menu on the part of the row in view, not
    // under the list.
    const QString problem = QStringLiteral("could not read 1 folder; ").repeated(80);
    QVERIFY(bridge->setProperty(
        "libraryRootEntries",
        QVariantList{QVariantMap{{QStringLiteral("path"), QStringLiteral("/music/tall")},
                                 {QStringLiteral("displayName"), QStringLiteral("/music/tall")},
                                 {QStringLiteral("trackCount"), 10},
                                 {QStringLiteral("unwatchedReason"), problem},
                                 {QStringLiteral("scanProblem"), problem}}}));
    QTRY_VERIFY(rowAt(0) != nullptr && rowAt(1) == nullptr);
    QTRY_VERIFY(rowAt(0)->height() > list->height());
    // On the row's first line, inside the list.
    QTest::mouseClick(prefs, Qt::LeftButton, Qt::NoModifier,
                      rowAt(0)->mapToScene(QPointF(rowAt(0)->width() / 2, 4)).toPoint());
    QTRY_COMPARE(list->property("currentIndex").toInt(), 0);
    QTRY_VERIFY(list->hasActiveFocus());
    for (const auto &[key, modifiers] :
         {std::pair{Qt::Key_Menu, Qt::NoModifier}, std::pair{Qt::Key_F10, Qt::ShiftModifier}}) {
        QTest::keyClick(prefs, key, modifiers);
        QTRY_VERIFY(menu->property("opened").toBool());
        anchor = qvariant_cast<QQuickItem *>(menu->property("parent"));
        QVERIFY(anchor != nullptr && rowAt(0)->isAncestorOf(anchor));
        const QPointF tallAt = anchor->mapToScene(QPointF(0, 0));
        QVERIFY2(sceneRect(list).adjusted(0, 0, 0, 1).contains(tallAt),
                 qPrintable(QStringLiteral("menu at %1,%2, outside the list %3,%4 %5x%6")
                                .arg(tallAt.x())
                                .arg(tallAt.y())
                                .arg(sceneRect(list).x())
                                .arg(sceneRect(list).y())
                                .arg(sceneRect(list).width())
                                .arg(sceneRect(list).height())));
        QTest::keyClick(qvariant_cast<QQuickItem *>(menu->property("contentItem"))->window(), Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());
    }
    QVERIFY(reject(dialog));
}

// The library folders are a list, not a field: the view colour in a 1 px
// seam, 26 px rows edge to edge inside it, and no selection until the user
// selects a folder, so a single folder does not read as a focused text
// field. The buttons that act on a folder wait for one. A click selects with
// the tint alone; the ring shows only from the keyboard, which selects the
// first folder as it arrives.
void UiDialogsTest::checkLibraryFoldersAreAFramedListWithNoSelectionAtFirst(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/one")},
                    {QStringLiteral("displayName"), QStringLiteral("/fixture/one")}, {QStringLiteral("trackCount"), 3}},
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/two")},
                    {QStringLiteral("displayName"), QStringLiteral("/fixture/two")}, {QStringLiteral("trackCount"), 5}},
    }));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *list = nullptr;
    QTRY_VERIFY((list = visibleNamed(prefs, QStringLiteral("libraryRootList"))) != nullptr);
    QTRY_COMPARE(itemsNamed(list, QStringLiteral("libraryRootRow")).size(), 2);
    QQuickItem *frame = visibleNamed(prefs, QStringLiteral("libraryRootListFrame"));
    QVERIFY(frame != nullptr);

    // The frame: the view colour in a 1 px seam, square, the list just
    // inside it.
    QCOMPARE(hex(frame->property("color").value<QColor>()), hex(tokenOf(window, "view")));
    QCOMPARE(QQmlProperty(frame, QStringLiteral("border.width")).read().toReal(), 1.0);
    QCOMPARE(hex(QQmlProperty(frame, QStringLiteral("border.color")).read().value<QColor>()),
             hex(tokenOf(window, "seam")));
    QCOMPARE(frame->property("radius").toReal(), 0.0);
    QCOMPARE(sceneRect(list), sceneRect(frame).adjusted(1, 1, -1, -1));
    // List rows, 26 px with the default font, edge to edge, and the frame
    // as tall as they are.
    const qreal rowHeight =
        qvariant_cast<QObject *>(window->property("uiPalette"))->property("rowHeight").toReal();
    QVERIFY(rowHeight >= 24.0 && rowHeight <= 27.0);
    const QList<QQuickItem *> rows = itemsNamed(list, QStringLiteral("libraryRootRow"));
    for (QQuickItem *row : rows) {
        QCOMPARE(row->height(), rowHeight);
        QCOMPARE(sceneRect(row).left(), sceneRect(list).left());
        QCOMPARE(sceneRect(row).right(), sceneRect(list).right());
    }
    // Three rows tall, the third empty.
    QCOMPARE(frame->height(), 3 * rowHeight + 2);

    // The look of a row: whether it has the tint, and its ring.
    const auto tintOf = [](QQuickItem *row) { return itemsNamed(row, QStringLiteral("rowBackgroundTint")).value(0); };
    const auto ringWidth = [&](QQuickItem *row) {
        return QQmlProperty(tintOf(row), QStringLiteral("border.width")).read().toReal();
    };
    const QStringList folderButtons{QStringLiteral("libraryRootRenameButton"),
                                    QStringLiteral("libraryRootRescanButton"),
                                    QStringLiteral("libraryRootRemoveButton")};
    const auto buttonsEnabled = [&]() {
        QStringList enabled;
        for (const QString &name : folderButtons) {
            QQuickItem *button = visibleNamed(prefs, name);
            if (button != nullptr && button->isEnabled()) {
                enabled << name;
            }
        }
        return enabled;
    };

    // At first: no selection, no tint on either row, and nothing for the
    // buttons to act on.
    QCOMPARE(list->property("currentIndex").toInt(), -1);
    for (QQuickItem *row : rows) {
        QVERIFY(tintOf(row) != nullptr);
        QVERIFY(!tintOf(row)->isVisible());
    }
    QCOMPARE(buttonsEnabled(), QStringList{});

    // A click selects with the tint alone, no ring.
    click(prefs, rows.at(0));
    QTRY_COMPARE(list->property("currentIndex").toInt(), 0);
    QTRY_VERIFY(list->hasActiveFocus());
    QTRY_VERIFY(tintOf(rows.at(0))->isVisible());
    QCOMPARE(hex(tintOf(rows.at(0))->property("color").value<QColor>()), hex(tokenOf(window, "selection")));
    QCOMPARE(ringWidth(rows.at(0)), 0.0);
    QVERIFY(!tintOf(rows.at(1))->isVisible());
    QCOMPARE(buttonsEnabled(), folderButtons);

    // The keyboard moves the selection, and the ring shows with it.
    QTest::keyClick(prefs, Qt::Key_Down);
    QTRY_COMPARE(list->property("currentIndex").toInt(), 1);
    QTRY_COMPARE(ringWidth(rows.at(1)), 1.0);
    QVERIFY(!tintOf(rows.at(0))->isVisible());

    // With nothing selected, the keyboard arriving selects the first
    // folder, with its ring.
    list->setProperty("currentIndex", -1);
    QTRY_VERIFY(!tintOf(rows.at(1))->isVisible());
    QQuickItem *add = visibleNamed(prefs, QStringLiteral("libraryRootAddButton"));
    QVERIFY(add != nullptr);
    add->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(add->hasActiveFocus());
    QTest::keyClick(prefs, Qt::Key_Backtab);
    QTRY_VERIFY(list->hasActiveFocus());
    QTRY_COMPARE(list->property("currentIndex").toInt(), 0);
    QTRY_VERIFY(tintOf(rows.at(0))->isVisible());
    QCOMPARE(ringWidth(rows.at(0)), 1.0);

    QVERIFY(reject(dialog));
}

// The library folder list is three rows tall at least, so that one folder
// sits in a visible list, the view colour under it inside the frame, rather
// than reading as a text field. It grows with its folders up to eight rows,
// and then scrolls.
void UiDialogsTest::checkLibraryFolderListIsThreeRowsTallAtLeast(QQuickWindow *window, int folders) {
    QObject *bridge = bridgeOf(window);
    QVariantList entries;
    for (int index = 0; index < folders; ++index) {
        const QString path = QStringLiteral("/fixture/folder%1").arg(index);
        entries.push_back(QVariantMap{{QStringLiteral("path"), path}, {QStringLiteral("displayName"), path},
                                      {QStringLiteral("trackCount"), index + 1}});
    }
    QVERIFY(bridge->setProperty("libraryRootEntries", entries));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *list = nullptr;
    QTRY_VERIFY((list = visibleNamed(prefs, QStringLiteral("libraryRootList"))) != nullptr);
    QTRY_VERIFY(!itemsNamed(list, QStringLiteral("libraryRootRow")).isEmpty());
    QQuickItem *frame = visibleNamed(prefs, QStringLiteral("libraryRootListFrame"));
    QVERIFY(frame != nullptr);
    const qreal rowHeight =
        qvariant_cast<QObject *>(window->property("uiPalette"))->property("rowHeight").toReal();
    const int rowsTall = std::clamp(folders, 3, 8);
    QTRY_COMPARE(frame->height(), rowsTall * rowHeight + 2);
    QCOMPARE(sceneRect(list), sceneRect(frame).adjusted(1, 1, -1, -1));
    QCOMPARE(list->property("interactive").toBool() && list->property("contentHeight").toReal() > list->height(),
             folders > 8);

    // Under the folders, the list's own view colour, inside the frame.
    if (folders < 3) {
        QTRY_VERIFY(!layoutPending(frame));
        const QImage shown = prefs->grabWindow().convertToFormat(QImage::Format_RGB32);
        const qreal dpr = shown.devicePixelRatio();
        const QRectF frameRect = sceneRect(frame);
        const QColor view = tokenOf(window, "view");
        for (const qreal y : {frameRect.top() + folders * rowHeight + rowHeight / 2, frameRect.bottom() - 3}) {
            for (const qreal x : {frameRect.left() + 4, frameRect.center().x(), frameRect.right() - 4}) {
                const QColor pixel(shown.pixel(int(x * dpr), int(y * dpr)));
                QVERIFY2(pixel == view, qPrintable(QStringLiteral("%1 at %2,%3, not the view's %4")
                                                       .arg(hex(pixel)).arg(x).arg(y).arg(hex(view))));
            }
        }
        // The frame's seam is drawn round it.
        const QColor seam(shown.pixel(int(frameRect.left() * dpr), int((frameRect.bottom() - 3) * dpr)));
        QCOMPARE(hex(seam), hex(tokenOf(window, "seam")));
    }
    QVERIFY(reject(dialog));
}

// The form's "Library folders:" sits on the first folder's line, its
// baseline on the folder's name's (at the list's top it sat 5 px above the
// name, at 10 and at 24 pt).
void UiDialogsTest::checkLibraryFoldersLabelSitsOnTheFirstFoldersBaseline(QQuickWindow *window, int folders) {
    QVariantList entries;
    for (int index = 0; index < folders; ++index) {
        entries.push_back(QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/folder%1").arg(index)},
                                      {QStringLiteral("name"), QStringLiteral("Shelf %1").arg(index + 1)},
                                      {QStringLiteral("trackCount"), index + 1}});
    }
    QVERIFY(bridgeOf(window)->setProperty("libraryRootEntries", entries));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *list = nullptr;
    QTRY_VERIFY((list = visibleNamed(prefs, QStringLiteral("libraryRootList"))) != nullptr);
    // The first folder's name, once its row is laid out at the list's top.
    QQuickItem *firstName = nullptr;
    QTRY_VERIFY([&] {
        const QList<QQuickItem *> rows = itemsNamed(list, QStringLiteral("libraryRootRow"));
        if (rows.size() != folders) {
            return false;
        }
        for (QQuickItem *row : rows) {
            if (layoutPending(row)) {
                return false;
            }
            if (qFuzzyIsNull(row->y())) {
                firstName = itemsNamed(row, QStringLiteral("libraryRootName")).value(0);
            }
        }
        return firstName != nullptr && firstName->isVisible();
    }());
    QCOMPARE(firstName->property("text").toString(), QStringLiteral("Shelf 1"));
    // The form's label for the list.
    QQuickItem *label = nullptr;
    QTRY_VERIFY([&] {
        const std::function<QQuickItem *(QQuickItem *)> find = [&](QQuickItem *item) -> QQuickItem * {
            if (item->isVisible() && item->property("text").toString() == QStringLiteral("Library folders:")) {
                return item;
            }
            for (QQuickItem *child : item->childItems()) {
                if (QQuickItem *found = find(child)) {
                    return found;
                }
            }
            return nullptr;
        };
        label = find(prefs->contentItem());
        return label != nullptr && !layoutPending(label);
    }());
    // Beside the list, its baseline on the name's, within a pixel.
    QQuickItem *frame = visibleNamed(prefs, QStringLiteral("libraryRootListFrame"));
    QVERIFY(frame != nullptr);
    QVERIFY(sceneRect(label).right() <= sceneRect(frame).left());
    const auto baselineOf = [](QQuickItem *item) {
        return item->mapToScene(QPointF(0, item->baselineOffset())).y();
    };
    QTRY_VERIFY2(std::abs(baselineOf(label) - baselineOf(firstName)) <= 1.0,
                 qPrintable(QStringLiteral("the label's baseline at %1, the first folder's at %2")
                                .arg(baselineOf(label)).arg(baselineOf(firstName))));
    QVERIFY(reject(dialog));
}

void UiDialogsTest::configureStacksLibraryWherePathsDoNotFit_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Library puts its labels above its fields where the fields' column can't
// hold a folder's name, path and count, as at 24 pt in a narrow window
// (three named folders' paths read "/srv/…lbums" beside an empty labels'
// column). As Configure opens on a screen with room, and wherever the
// paths fit, the labels stay beside them, however long a path.
void UiDialogsTest::configureStacksLibraryWherePathsDoNotFit() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(main.window);
    const auto folder = [](const QString &path, const QString &name, int tracks) {
        QVariantMap entry{{QStringLiteral("path"), path}, {QStringLiteral("trackCount"), tracks}};
        if (!name.isEmpty()) {
            entry.insert(QStringLiteral("name"), name);
        }
        return entry;
    };
    const QVariantList longPaths{
        folder(QStringLiteral("/srv/media/collections/lossless/albums"), QStringLiteral("Albums"), 12480),
        folder(QStringLiteral("/srv/media/collections/vinyl-transfers"), QStringLiteral("Vinyl"), 845),
        folder(QStringLiteral("/srv/share/archive/live-recordings"), QStringLiteral("Live"), 3),
        folder(QStringLiteral("/srv/media/incoming/downloads"), QString(), 57),
    };
    const QVariantList longest{folder(QStringLiteral("/srv/media/collections/lossless/albums/by-the-year-each-one-"
                                                     "was-released/and-by-the-label-that-pressed-it"),
                                      QStringLiteral("A Long Folder Name"), 12480)};
    QVERIFY(bridge->setProperty("libraryRootEntries", longest));
    QObject *dialog = openPreferences(main.window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    QQuickItem *page = configurePage(stack, kLibraryPage);
    QQuickItem *form = itemsNamed(page, QStringLiteral("preferencesForm")).value(0);
    QQuickItem *frame = visibleNamed(prefs, QStringLiteral("libraryRootListFrame"));
    QVERIFY(form != nullptr && frame != nullptr);

    // As it opens, beside the labels, whatever the paths.
    QTRY_VERIFY(!layoutPendingUnder(page));
    QVERIFY(form->property("wideMode").toBool());
    QVERIFY(sceneRect(frame).left() > sceneRect(form).left() + 1);
    QVERIFY(bridge->setProperty("libraryRootEntries", longPaths));
    QTRY_VERIFY(!layoutPendingUnder(page) && itemsNamed(page, QStringLiteral("libraryRootPath")).size() == 4);
    QVERIFY(form->property("wideMode").toBool());
    QVERIFY2(page->property("contentHeight").toReal() <= page->height() + 0.5, "the page scrolls");

    // Narrower, where the paths no longer fit beside the labels but do in
    // the form's width: 1364 px at 24 pt, as on a 1400 px screen.
    const int narrow = pointSize > 10 ? 1364 : 780;
    prefs->resize(narrow, prefs->height());
    QTRY_COMPARE(prefs->width(), narrow);
    QTRY_VERIFY(!form->property("wideMode").toBool());
    QTRY_VERIFY(!layoutPendingUnder(page) && qAbs(sceneRect(frame).left() - sceneRect(form).left()) < 1);
    // Watch's blank label leaves no empty line over it.
    QQuickItem *watch = visibleNamed(prefs, QStringLiteral("libraryWatchCheckBox"));
    QQuickItem *add = visibleNamed(prefs, QStringLiteral("libraryRootAddButton"));
    QVERIFY(watch != nullptr && add != nullptr);
    QTRY_VERIFY2(sceneRect(watch).top() - sceneRect(add).bottom() < 24, qPrintable(describeItem(watch)));
    const QList<QQuickItem *> paths = itemsNamed(page, QStringLiteral("libraryRootPath"));
    QCOMPARE(paths.size(), 4);
    for (QQuickItem *path : paths) {
        QTRY_VERIFY2(!path->property("truncated").toBool(), qPrintable(describeItem(path)));
        QVERIFY2(qAbs(sceneRect(path).left() - sceneRect(paths.first()).left()) < 0.5,
                 qPrintable(describeItem(path)));
    }

    // Paths that fit in the column keep the labels beside them.
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{
        folder(QStringLiteral("/srv/a"), QStringLiteral("A"), 3)}));
    QTRY_VERIFY(form->property("wideMode").toBool());
    QTRY_VERIFY(!layoutPendingUnder(page));
    QVERIFY(!itemsNamed(page, QStringLiteral("libraryRootPath")).first()->property("truncated").toBool());

    // Too narrow for either form: above the fields, inside the page, the
    // path elided.
    QVERIFY(bridge->setProperty("libraryRootEntries", longest));
    prefs->resize(prefs->minimumWidth(), prefs->height());
    QTRY_COMPARE(prefs->width(), prefs->minimumWidth());
    QTRY_VERIFY(!form->property("wideMode").toBool());
    QTRY_VERIFY(!layoutPendingUnder(page));
    QTRY_VERIFY(sceneRect(frame).right() <= sceneRect(page).right() + 0.5);
    QTRY_VERIFY(itemsNamed(page, QStringLiteral("libraryRootPath")).first()->property("truncated").toBool());
    QQuickItem *count = visibleNamed(prefs, QStringLiteral("libraryRootTrackCount"));
    QVERIFY(count != nullptr);
    QVERIFY2(sceneRect(count).right() <= sceneRect(frame).right() + 0.5, qPrintable(describeItem(count)));
    QVERIFY(reject(dialog));
}

void UiDialogsTest::compactDialogsHoldTheirText_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The compact dialogs at KDE's default 10 pt and at 24 pt: Quit's failure,
// Add and Rename Library Folder, a confirmation and Auto Number, each in a
// window wide enough for its text.
void UiDialogsTest::compactDialogsHoldTheirText() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    const QString error = QStringLiteral("failed to create a temporary file: Permission denied (os error 13)");
    const QString path = QStringLiteral(
        "failed to create temporary file in /fixture/configuration/ferrous-settings/"
        "2005 - Small Hours (Deluxe Edition)/read-only: Permission denied (os error 13)");
    runInTurn({[&] { checkQuitFailureBreaksItsPathOnlyBetweenFolders(window, pointSize, error); },
               [&] { checkQuitFailureBreaksItsPathOnlyBetweenFolders(window, pointSize, path); },
               [&] { checkLibraryFolderNameDialogShowsItsPath(window, pointSize); },
               [&] { checkCompactDialogsKeepTheirMeasure(window, pointSize); },
               [&] { checkAutoNumberIsOneFormInReadingOrder(main); }});
}

// At 24 pt on a small screen, 1000 × 720, a compact dialog whose message
// grows after it has opened, and again before it reopens, stays within the
// screen: its content scrolls above the buttons, and the default button
// stays on the screen (a height that followed the content alone ran them
// off it, #602).
void UiDialogsTest::compactDialogStaysWithinASmallScreenAsItGrows() {
    const ScopedApplicationFont font(24);
    QScreen *small = nullptr;
    for (QScreen *screen : QGuiApplication::screens()) {
        if (screen->name() == QLatin1String("Small")) {
            small = screen;
        }
    }
    if (small == nullptr) {
        // main() adds it to the offscreen platform, which the tests run on.
        QVERIFY(QGuiApplication::platformName() != QLatin1String("offscreen"));
        QSKIP("needs the offscreen platform's small screen; see main()");
    }
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(window, QStringLiteral("quitSaveFailedDialog"));
    QVERIFY(dialog != nullptr);
    // The dialogs leave a grid unit of the screen free at each edge.
    const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    QVERIFY(gridUnit > 0);
    QQuickWindow *dialogWindow = windowOf(dialog);
    QVERIFY(dialogWindow != nullptr);
    // At the screen's top, as a window manager may place a tall window.
    dialogWindow->setScreen(small);
    dialogWindow->setPosition(small->geometry().topLeft() + QPoint(qCeil(gridUnit), qCeil(gridUnit)));
    const qreal room = small->geometry().height() - 2 * gridUnit;

    const QString sentence = QStringLiteral("failed to replace /fixture/settings: Permission denied (os error 13). ");
    QVERIFY(QMetaObject::invokeMethod(window, "showQuitSaveFailedDialog", Q_ARG(QVariant, quitSaveFailure(sentence))));
    QVERIFY(waitForDialogWindow(dialog));
    QCOMPARE(dialogWindow->screen(), small);
    // The system's text, under Details, open.
    QVERIFY(dialog->setProperty("detailsShown", true));
    QQuickItem *view = visibleNamed(dialogWindow, QStringLiteral("dialogBodyView"));
    QQuickItem *retry = visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedRetryButton"));
    QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedMessageLine")) != nullptr);
    QVERIFY(view != nullptr && retry != nullptr);
    // It holds the short message whole, with nothing to scroll.
    QTRY_COMPARE(dialogWindow->height(), dialog->property("fittedHeight").toInt());
    QVERIFY(dialogWindow->height() <= room);
    QVERIFY(waitForSceneSize(dialogWindow));
    QVERIFY(!view->property("interactive").toBool());

    // Within the screen, its content scrolling, and the default button on
    // the screen, whole, below the content.
    const auto checkWithinTheScreen = [&](const QString &when) {
        QTRY_VERIFY2(!layoutPendingUnder(view), qPrintable(when));
        const QString where = QStringLiteral("%1: the window %2 on a screen %3, fitted %4")
            .arg(when, describeRect(dialogWindow->frameGeometry()), describeRect(small->geometry()))
            .arg(dialog->property("fittedHeight").toInt());
        QVERIFY2(dialog->property("fittedHeight").toInt() > room, qPrintable(where));
        QVERIFY2(dialogWindow->height() <= qCeil(room), qPrintable(where));
        QVERIFY2(small->geometry().contains(dialogWindow->frameGeometry()), qPrintable(where));
        QTRY_VERIFY2(view->property("interactive").toBool(), qPrintable(where));
        QVERIFY2(within(sceneRect(view), QRectF(0, 0, dialogWindow->width(), dialogWindow->height())),
                 qPrintable(where));
        QVERIFY2(retry->isVisible() && retry->isEnabled(), qPrintable(where));
        const QRectF button = sceneRect(retry);
        QVERIFY2(button.top() >= sceneRect(view).bottom() - 0.5, qPrintable(where));
        QVERIFY2(within(button, QRectF(0, 0, dialogWindow->width(), dialogWindow->height())),
                 qPrintable(where + QStringLiteral(", the default button %1").arg(describeRect(button))));
        // Scrolled to its end, the content shows its last line; it is left
        // there.
        // (The line is laid out at its width after it shows; it may be
        // taller than the view, and its end shows.)
        const auto lastLineInView = [&] {
            view->setProperty("contentY", view->property("contentHeight").toReal() - view->height());
            QQuickItem *last = visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedMessageLine"));
            const QRectF shown = sceneRect(view);
            return last != nullptr && sceneRect(last).bottom() <= shown.bottom() + 0.5
                && sceneRect(last).bottom() > shown.top();
        };
        QTRY_VERIFY2(lastLineInView(), qPrintable(where));
    };

    // The message grows while the dialog shows.
    QString longer;
    for (int i = 0; i < 12; ++i) {
        longer += sentence;
    }
    dialog->setProperty("failure", quitSaveFailure(longer));
    QTRY_VERIFY(dialog->property("fittedHeight").toInt() > room);
    checkWithinTheScreen(QStringLiteral("grown while open"));
    if (QTest::currentTestFailed()) {
        return;
    }

    // And again while it is closed: it reopens within the screen.
    QVERIFY(QMetaObject::invokeMethod(dialog, "dismiss"));
    QTRY_VERIFY(!dialogWindow->isVisible());
    QVERIFY(QMetaObject::invokeMethod(window, "showQuitSaveFailedDialog",
                                      Q_ARG(QVariant, quitSaveFailure(longer + longer))));
    QVERIFY(waitForDialogWindow(dialog));
    // Closed again as it reopens.
    QVERIFY(!dialog->property("detailsShown").toBool());
    QVERIFY(dialog->setProperty("detailsShown", true));
    // From the start of the new message, not where the last was scrolled to.
    QCOMPARE(view->property("contentY").toReal(), 0.0);
    checkWithinTheScreen(QStringLiteral("reopened"));
    QVERIFY(QMetaObject::invokeMethod(dialog, "dismiss"));
    QTRY_VERIFY(!dialogWindow->isVisible());
}

// The quit failure's message wraps as its words allow, but a path in it
// breaks only after a slash, never inside a folder's name, and the system's
// "(os error 13)" stays whole (not "(os error" ending a line and "13)" alone
// on the next). Its accessible name is the message as it is.
void UiDialogsTest::checkQuitFailureBreaksItsPathOnlyBetweenFolders(QQuickWindow *window, qreal pointSize,
                                                                     const QString &message) {
    QObject *dialog = object(window, QStringLiteral("quitSaveFailedDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(window, "showQuitSaveFailedDialog", Q_ARG(QVariant, quitSaveFailure(message))));
    QVERIFY(waitForDialogWindow(dialog));
    QVERIFY(dialog->setProperty("detailsShown", true));
    QQuickWindow *dialogWindow = windowOf(dialog);
    QQuickItem *label = nullptr;
    QTRY_VERIFY((label = visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedMessageLine"))) != nullptr);
    QTRY_VERIFY(!layoutPending(label) && label->width() > 0);
    // The lines as Qt lays out the text at its width, without the
    // characters that only shape them.
    const auto linesOf = [label] {
        QStringList lines = laidOutEditLines(label);
        for (QString &line : lines) {
            line.remove(QChar(0x200b)).remove(QChar(0x2060)).replace(QChar(0x00a0), QLatin1Char(' '));
        }
        return lines;
    };
    QStringList lines;
    QTRY_COMPARE(label->property("lineCount").toInt(), (lines = linesOf()).size());
    const QString shown = lines.join(QLatin1Char('|'));
    QCOMPARE(lines.join(QString()), message);
    // At 24 pt the message wraps, and the error's code is whole on one
    // line.
    QVERIFY2(pointSize < 24 || lines.size() > 1, qPrintable(shown));
    QVERIFY2(std::any_of(lines.cbegin(), lines.cend(),
                         [](const QString &line) { return line.contains(QStringLiteral("(os error 13)")); }),
             qPrintable(shown));
    // Inside the path, each line ends after a slash.
    const qsizetype pathStart = message.indexOf(QStringLiteral(" /")) + 1;
    const qsizetype pathEnd = message.indexOf(QStringLiteral(": Permission"));
    qsizetype lineEnd = 0;
    int breaksInPath = 0;
    for (qsizetype line = 0; pathStart > 0 && line + 1 < lines.size(); ++line) {
        lineEnd += lines.at(line).size();
        if (lineEnd > pathStart + 1 && lineEnd < pathEnd) {
            ++breaksInPath;
            QVERIFY2(message.at(lineEnd - 1) == QLatin1Char('/'), qPrintable(shown));
        }
    }
    QVERIFY2(pathStart <= 0 || breaksInPath > 0, qPrintable(shown));
    // The accessible name is the message as it is.
    QCOMPARE(QAccessible::queryAccessibleInterface(label)->text(QAccessible::Name), message);
    QVERIFY(QMetaObject::invokeMethod(dialog, "dismiss"));
    QTRY_VERIFY(!dialogWindow->isVisible());
}

// The shared rules for where a message's lines may break (BreakableText.js):
// after a path's slashes but not after its first, never inside a name that
// fits on a line or inside "(os error N)"; text without a path or a code
// stays as it is, and plainText gives the message back.
void UiDialogsTest::breakableTextKeepsNamesAndErrorCodesWhole() {
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral(
        "import QtQml\n"
        "import \"BreakableText.js\" as BreakableText\n"
        "QtObject {\n"
        "    function message(text, room) { return BreakableText.breakableMessage(text, n => n.length <= room) }\n"
        "    function path(text, room) { return BreakableText.breakablePath(text, n => n.length <= room) }\n"
        "    function plain(text) { return BreakableText.plainText(text) }\n"
        "    function structured(text, room) {\n"
        "        return BreakableText.structuredPath(text, room, t => t.length, 2)\n"
        "            .map(line => (line.continuation ? '>' : '') + line.text).join('|')\n"
        "    }\n"
        "}\n"), QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/logic/BreakableTextTest.qml")));
    std::unique_ptr<QObject> helper(component.create());
    QVERIFY2(helper != nullptr, qPrintable(component.errorString()));
    const auto call = [&](const char *function, const QString &text, int room = 0) {
        QVariant result;
        const bool called = std::strcmp(function, "plain") == 0
            ? QMetaObject::invokeMethod(helper.get(), function, Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, text))
            : QMetaObject::invokeMethod(helper.get(), function, Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, text),
                                        Q_ARG(QVariant, room));
        return called ? result.toString() : QStringLiteral("<not called>");
    };
    const QChar zwsp(0x200b);
    const QChar joiner(0x2060);
    const QChar nbsp(0x00a0);
    // The album art viewer's path: a break after every slash, names that
    // fit kept whole, a name wider than the line left to break between its
    // words.
    QCOMPARE(call("path", QStringLiteral("/music/The Quiet Meridian/2005 - Small Hours Deluxe"), 20),
             QStringLiteral("/%1music/%1The%2Quiet%2Meridian/%1").arg(zwsp).arg(nbsp)
                 + QStringLiteral("2005 - Small Hours Deluxe"));
    QCOMPARE(call("path", QStringLiteral("/a/read-only"), 20), QStringLiteral("/%1a/%1read-%2only").arg(zwsp).arg(joiner));
    // Properties' path, its lines split by "|", a name's further line
    // marked ">": on one line where it fits; where it does not, lines of
    // whole folders, a folder wider than a line on lines of its own, broken
    // between its words, its further lines two narrower for their indent,
    // a word wider than a line split where it must, and the file's name on
    // a line of its own.
    QCOMPARE(call("structured", QStringLiteral("/a/b c.flac"), 20), QStringLiteral("/%1a/%1b%2c.flac").arg(zwsp).arg(nbsp));
    const QString wrapped = QStringLiteral("/music/Artist/Album Name/01 - Song.flac");
    const QString lines = QStringLiteral("/%1music/%1Artist/|Album%2Name/|").arg(zwsp).arg(nbsp)
        + QStringLiteral("01%1-%2%1Song.flac").arg(nbsp).arg(joiner);
    QCOMPARE(call("structured", wrapped, 16), lines);
    QCOMPARE(call("structured", QStringLiteral("/m/An Overlong Folder Name/x/y.flac"), 10),
             QStringLiteral("/%1m/|An |>Overlong |>Folder |>Name/|x/|y.flac").arg(zwsp));
    QCOMPARE(call("structured", QStringLiteral("/m/Folder/"), 5), QStringLiteral("/%1m/|Folde|>r/").arg(zwsp));
    // A hyphenated name breaks after a hyphen, as Qt breaks a line.
    QCOMPARE(call("structured", QStringLiteral("/m/Long-Winded-Name/x"), 10),
             QStringLiteral("/%1m/|Long-|>Winded-|>Name/|x").arg(zwsp));
    // In a message: no break after the path's first slash, where the space
    // before it is one; the path ends at ": ".
    const QString message = QStringLiteral("failed to create temporary file in /tmp/tag-save/read-only: "
                                           "Permission denied (os error 13)");
    const QString expected = QStringLiteral("failed to create temporary file in /tmp/%1tag-%2save/%1read-%2only: "
                                            "Permission denied (os%3error%3")
                                 .arg(zwsp).arg(joiner).arg(nbsp)
        + QStringLiteral("13)");
    QCOMPARE(call("message", message, 40), expected);
    QCOMPARE(call("plain", expected), message);
    // A path at the start, one from the home folder, and one in quotes.
    QCOMPARE(call("message", QStringLiteral("/a b/c"), 40), QStringLiteral("/a%1b/%2c").arg(nbsp).arg(zwsp));
    QCOMPARE(call("message", QStringLiteral("in ~/Music/x."), 40), QStringLiteral("in ~/Music/%1x.").arg(zwsp));
    QCOMPARE(call("message", QStringLiteral("to “/x/y”"), 40), QStringLiteral("to “/x/%1y”").arg(zwsp));
    QCOMPARE(call("message", QStringLiteral("in '/a/Don't Stop/x': y"), 40),
             QStringLiteral("in '/a/%1Don't%2Stop/%1x': y").arg(zwsp).arg(nbsp));
    // A name wider than the line breaks between its words.
    QCOMPARE(call("message", QStringLiteral("at /long folder name/x"), 8),
             QStringLiteral("at /long folder name/%1x").arg(zwsp));
    // Words with a slash inside them, a URL, and text without a path or a
    // code are as they are.
    for (const QString &text : {QStringLiteral("and/or 1/2"), QStringLiteral("see https://example.org/a-b"),
                                QStringLiteral("Proxy connection refused"), QString()}) {
        QCOMPARE(call("message", text, 40), text);
    }
}

// The Last.fm page as the build and the account have it: without Last.fm
// in the build, then not connected, waiting for the user's approval, and
// connected.
void UiDialogsTest::lastFmPageFollowsTheBuildAndTheAccount() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkLastFmScrobblingNeedsABuildWithLastFm(window); },
               [&] { checkLastFmAccountIsAGroupApart(window, false); },
               [&] { checkLastFmPageShowsOnlyTheButtonsThatApply(window); },
               [&] { checkLastFmAccountIsAGroupApart(window, true); },
               [&] { checkLastFmStatusCountsDroppedScrobbles(window); }});
}

// Scrobbles the backend dropped unsent, as too old for Last.fm, get a line
// of the status of their own, after the waiting ones; none, no line.
void UiDialogsTest::lastFmButtonsHaveGlyphsAtTheDialogsSize_data() {
    QTest::addColumn<int>("pointSize");
    QTest::newRow("10 pt") << 10;
    QTest::newRow("24 pt") << 24;
}

// Each of Last.fm's buttons has a glyph, as the Library page's have, at
// their size (Reconnect…, Disconnect and Complete Connection had none).
// Disconnect's says which of its two actions it is.
void UiDialogsTest::lastFmButtonsHaveGlyphsAtTheDialogsSize() {
    QFETCH(int, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", true));
    QObject *dialog = openPreferences(window, kLastFmPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    const qreal size = paletteOf(window)->property("labelIconSize").toReal();

    struct Glyph {
        int authState;
        bool connected;
        const char *button;
        const char *glyph;
    };
    for (const Glyph &expected : {Glyph{0, false, "lastFmConnectButton", "internet-services"},
                                  Glyph{1, false, "lastFmCompleteButton", "dialog-ok-apply"},
                                  Glyph{1, false, "lastFmDisconnectButton", "dialog-cancel"},
                                  Glyph{2, true, "lastFmReconnectButton", "view-refresh"},
                                  Glyph{2, true, "lastFmDisconnectButton", "network-disconnect"}}) {
        QVERIFY(bridge->setProperty("lastFmAuthState", expected.authState));
        QVERIFY(bridge->setProperty("lastFmUsername", expected.connected ? QStringLiteral("listener") : QString()));
        QQuickItem *button = nullptr;
        QTRY_VERIFY2((button = visibleNamed(prefs, QString::fromLatin1(expected.button))) != nullptr, expected.button);
        QCOMPARE(evaluate(button, QStringLiteral("icon.name")).toString(), QString::fromLatin1(expected.glyph));
        QVERIFY2(QIcon::hasThemeIcon(QString::fromLatin1(expected.glyph)), expected.glyph);
        QCOMPARE(evaluate(button, QStringLiteral("icon.width")).toReal(), size);
        QCOMPARE(evaluate(button, QStringLiteral("icon.height")).toReal(), size);
    }
    QVERIFY(reject(dialog));
}

void UiDialogsTest::checkLastFmStatusCountsDroppedScrobbles(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", true));
    QVERIFY(bridge->setProperty("lastFmStatusText", QStringLiteral("All scrobbles have been sent.")));
    QVERIFY(bridge->setProperty("lastFmPendingScrobbleCount", 2));
    QVERIFY(bridge->setProperty("lastFmDroppedScrobbleCount", 0));
    QObject *dialog = openPreferences(window, kLastFmPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *pending = nullptr;
    QTRY_VERIFY((pending = visibleNamed(prefs, QStringLiteral("lastFmPendingLabel"))) != nullptr);
    QVERIFY(visibleNamed(prefs, QStringLiteral("lastFmDroppedLabel")) == nullptr);
    // A sentence, as the status line over it is (without its period it
    // read as a heading under one).
    QCOMPARE(pending->property("text").toString(), QStringLiteral("2 scrobbles are waiting to be sent."));
    // The account's buttons hold still as its status comes, goes and wraps:
    // they are over it (under it, Disconnect moved with every line).
    QQuickItem *stack = visibleNamed(prefs, QStringLiteral("preferencesPages"));
    QQuickItem *buttons = visibleNamed(prefs, QStringLiteral("lastFmAccountButtons"));
    QVERIFY(stack != nullptr && buttons != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kLastFmPage)));
    const qreal buttonsTop = sceneRect(buttons).top();
    QTRY_VERIFY(sceneRect(pending).top() >= sceneRect(buttons).bottom());
    for (const QString &status : {QString(), QStringLiteral("Now playing: The Quiet Meridian – A Remarkably "
                                                            "Long Track Title That Wraps Onto A Second Line"),
                                  QStringLiteral("All scrobbles have been sent.")}) {
        QVERIFY(bridge->setProperty("lastFmStatusText", status));
        QCoreApplication::processEvents();
        QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kLastFmPage)));
        QCOMPARE(sceneRect(buttons).top(), buttonsTop);
    }

    QVERIFY(bridge->setProperty("lastFmDroppedScrobbleCount", 1));
    QQuickItem *dropped = nullptr;
    QTRY_VERIFY((dropped = visibleNamed(prefs, QStringLiteral("lastFmDroppedLabel"))) != nullptr);
    // Worded without "queue", which elsewhere is the play queue.
    QCOMPARE(dropped->property("text").toString(), QStringLiteral("1 old scrobble was discarded unsent."));
    QVERIFY(bridge->setProperty("lastFmDroppedScrobbleCount", 12));
    QTRY_COMPARE(dropped->property("text").toString(), QStringLiteral("12 old scrobbles were discarded unsent."));
    QVERIFY(!dropped->property("text").toString().contains(QStringLiteral("queue")));
    // It goes on from the waiting scrobbles' line, as one status.
    QTRY_VERIFY(sceneRect(dropped).top() >= sceneRect(pending).bottom() - 1);
    QCOMPARE(pending->property("trailingSpace").toReal(), 0.0);

    QVERIFY(bridge->setProperty("lastFmDroppedScrobbleCount", 0));
    QTRY_VERIFY(visibleNamed(prefs, QStringLiteral("lastFmDroppedLabel")) == nullptr);
    QVERIFY(pending->property("trailingSpace").toReal() > 0);
    QVERIFY(bridge->setProperty("lastFmPendingScrobbleCount", 0));
    QVERIFY(bridge->setProperty("lastFmStatusText", QString()));
    QVERIFY(reject(dialog));
}

// Connect while not connected; Complete and Disconnect while waiting for
// the user's approval; Reconnect and Disconnect once connected, with the
// account's name and the scrobble progress setting.
void UiDialogsTest::checkLastFmPageShowsOnlyTheButtonsThatApply(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", true));
    QObject *dialog = openPreferences(window, kLastFmPage);
    QVERIFY(dialog != nullptr);
    // Configure Ferrous has a window of its own.
    QQuickWindow *prefs = windowOf(dialog);
    const auto shownButtons = [&]() {
        QStringList shown;
        for (const char *name : {"lastFmConnectButton", "lastFmCompleteButton", "lastFmReconnectButton",
                                 "lastFmDisconnectButton"}) {
            QQuickItem *button = named(prefs, QString::fromLatin1(name));
            if (button != nullptr && button->isVisible()) {
                shown.push_back(QString::fromLatin1(name));
            }
        }
        return shown;
    };
    QTRY_COMPARE(shownButtons(), QStringList{QStringLiteral("lastFmConnectButton")});
    // The account's line is a sentence in each state, as the status lines
    // under it are.
    QCOMPARE(visibleNamed(prefs, QStringLiteral("lastFmAccountLabel"))->property("text").toString(),
             QStringLiteral("Not connected."));
    QVERIFY(!visibleNamed(prefs, QStringLiteral("lastFmShowScrobbleProgressCheckBox")));
    QVERIFY(visibleNamed(prefs, QStringLiteral("lastFmScrobblingCheckBox"))->isEnabled());
    QVERIFY(bridge->setProperty("lastFmAuthState", 1));
    QTRY_COMPARE(shownButtons(), (QStringList{QStringLiteral("lastFmCompleteButton"),
                                              QStringLiteral("lastFmDisconnectButton")}));
    QVERIFY(bridge->setProperty("lastFmAuthState", 2));
    QVERIFY(bridge->setProperty("lastFmUsername", QStringLiteral("listener")));
    QTRY_COMPARE(shownButtons(), (QStringList{QStringLiteral("lastFmReconnectButton"),
                                              QStringLiteral("lastFmDisconnectButton")}));
    QVERIFY(visibleNamed(prefs, QStringLiteral("lastFmShowScrobbleProgressCheckBox")));
    QQuickItem *account = visibleNamed(prefs, QStringLiteral("lastFmAccountLabel"));
    QCOMPARE(account->property("text").toString(), QStringLiteral("Connected as listener."));
    // Reconnecting keeps the account until it completes: the line asks for
    // the approval, which the status no longer repeats.
    QVERIFY(bridge->setProperty("lastFmAuthState", 1));
    QTRY_COMPARE(account->property("text").toString(),
                 QStringLiteral("Allow Ferrous in the browser, then complete the connection."));
    QTRY_COMPARE(shownButtons(), (QStringList{QStringLiteral("lastFmCompleteButton"),
                                              QStringLiteral("lastFmDisconnectButton")}));
    QVERIFY(bridge->setProperty("lastFmAuthState", 2));
    QTRY_COMPARE(account->property("text").toString(), QStringLiteral("Connected as listener."));
    QVERIFY(reject(dialog));
}

// In a build without Last.fm, scrobbling can't be turned on: the build
// can't send a scrobble, and the page is one statement of why, with no
// check box to tick (a lone disabled one stood under it). No help on when
// it would send one, no account and no button to connect either. The
// statement is centred in the room under the title, 12 px under the page's
// own glyph, 48 px in the secondary ink (one line at the top left stood
// over the empty page).
void UiDialogsTest::checkLastFmScrobblingNeedsABuildWithLastFm(QQuickWindow *window) {
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", false));
    QObject *dialog = openPreferences(window, kLastFmPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *reason = nullptr;
    QTRY_VERIFY((reason = visibleNamed(prefs, QStringLiteral("lastFmUnavailableLabel"))) != nullptr);
    QCOMPARE(reason->property("text").toString(), QStringLiteral("Last.fm isn\u2019t available in this build."));
    QCOMPARE(hex(reason->property("color").value<QColor>()), hex(tokenOf(window, "text")));
    QQuickItem *page = configurePage(visibleNamed(prefs, QStringLiteral("preferencesPages")), 4);
    QTRY_VERIFY(!layoutPendingUnder(page));
    QQuickItem *glyph = visibleNamed(prefs, QStringLiteral("lastFmUnavailableIcon"));
    QVERIFY(glyph != nullptr);
    QCOMPARE(glyph->property("source").toUrl().fileName(), QStringLiteral("lastfm.svg"));
    QCOMPARE(glyph->size(), QSizeF(48, 48));
    QVERIFY(glyph->property("isMask").toBool());
    QCOMPARE(hex(glyph->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    const QRectF glyphRect = sceneRect(glyph);
    const QRectF reasonRect = sceneRect(reason);
    const QRectF pageRect = sceneRect(page);
    QVERIFY2(qAbs(reasonRect.top() - glyphRect.bottom() - 12) < 0.5,
             qPrintable(describeItem(glyph) + QStringLiteral(" over ") + describeItem(reason)));
    QCOMPARE(reason->property("lineCount").toInt(), 1);
    QCOMPARE(reason->property("horizontalAlignment").toInt(), int(Qt::AlignHCenter));
    // The glyph and the line's text on the page's middle, across and in the
    // room under the title.
    QQuickItem *title = itemsNamed(page, QStringLiteral("preferencesPageTitle")).value(0);
    QVERIFY(title != nullptr);
    const qreal across = pageRect.center().x();
    QVERIFY2(qAbs(glyphRect.center().x() - across) <= 1 && qAbs(reasonRect.center().x() - across) <= 1,
             qPrintable(describeItem(reason) + QStringLiteral(" in ") + describeRect(pageRect)));
    // The title's 12 px under it count to it.
    const qreal roomTop = sceneRect(title).bottom() + 12;
    QVERIFY2(qAbs((glyphRect.top() - roomTop) - (pageRect.bottom() - reasonRect.bottom())) <= 1,
             qPrintable(describeItem(glyph) + QStringLiteral(" and ") + describeItem(reason)
                        + QStringLiteral(" in ") + describeRect(pageRect)));
    QVERIFY(visibleNamed(prefs, QStringLiteral("lastFmScrobblingCheckBox")) == nullptr);
    QQuickItem *box = named(prefs, QStringLiteral("lastFmScrobblingCheckBox"));
    QVERIFY(box != nullptr);
    // No empty Account, and no explanation of a rule this build hasn't.
    QVERIFY(visibleNamed(prefs, QStringLiteral("lastFmAccountLabel")) == nullptr);
    QVERIFY(visibleNamed(prefs, QStringLiteral("lastFmScrobblingHelp")) == nullptr);
    QQuickItem *form = itemsNamed(page, QStringLiteral("preferencesForm")).value(0);
    QVERIFY(form != nullptr);
    for (QQuickItem *item : form->childItems()) {
        QVERIFY(!item->property("formLabel").toBool() || !item->isVisible()
                || !item->property("text").toString().contains(QStringLiteral("Account")));
    }
    // As tall out of view as in it, for Configure's height.
    const qreal shownHeight = page->property("wholeHeight").toReal();
    QVERIFY(dialog->setProperty("pageIndex", kLibraryPage));
    QTRY_VERIFY(!page->isVisible() && !layoutPendingUnder(page));
    QCOMPARE(page->property("wholeHeight").toReal(), shownHeight);
    QVERIFY(dialog->setProperty("pageIndex", kLastFmPage));
    QTRY_VERIFY(page->isVisible() && !layoutPendingUnder(page));
    for (const char *name : {"lastFmConnectButton", "lastFmCompleteButton", "lastFmReconnectButton",
                             "lastFmDisconnectButton"}) {
        QVERIFY2(visibleNamed(prefs, QString::fromLatin1(name)) == nullptr, name);
    }
    // A build with Last.fm lets it be turned on, and explains it as every
    // help does.
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", true));
    QTRY_VERIFY(box->isVisible() && box->isEnabled());
    QTRY_VERIFY(!reason->isVisible());
    QQuickItem *help = nullptr;
    QTRY_VERIFY((help = visibleNamed(prefs, QStringLiteral("lastFmScrobblingHelp"))) != nullptr);
    QVERIFY(visibleNamed(prefs, QStringLiteral("lastFmAccountLabel")) != nullptr);
    QCOMPARE(hex(help->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    QVERIFY(reject(dialog));
}

// The Last.fm page's account stands apart from the scrobbling group above
// it, as General's groups are: 16 px from the group's last row, the status
// check box when connected or the help text without it, where the rows
// within the group are 4 px apart (at 4 px under the status check box,
// Account stood closer to it than the help text above it).
void UiDialogsTest::checkLastFmAccountIsAGroupApart(QQuickWindow *window, bool connected) {
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", true));
    QVERIFY(bridge->setProperty("lastFmAuthState", connected ? 2 : 0));
    QVERIFY(bridge->setProperty("lastFmUsername", connected ? QStringLiteral("listener") : QString()));
    QObject *dialog = openPreferences(window, kGeneralPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    const auto gap = [](QQuickItem *above, QQuickItem *below) {
        return sceneRect(below).top() - sceneRect(above).bottom();
    };
    // General's room between its groups: from the viewers' last row to the
    // media controls' check box.
    QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kGeneralPage)));
    QQuickItem *sleep = visibleNamed(prefs, QStringLiteral("preventDisplaySleepInFullscreenCheckBox"));
    QQuickItem *media = visibleNamed(prefs, QStringLiteral("systemMediaControlsCheckBox"));
    QVERIFY(sleep != nullptr && media != nullptr);
    const qreal generalGroupGap = gap(sleep, media);
    QVERIFY2(qAbs(generalGroupGap - 16) < 1, qPrintable(QString::number(generalGroupGap)));

    dialog->setProperty("pageIndex", kLastFmPage);
    QQuickItem *account = nullptr;
    QTRY_VERIFY((account = visibleNamed(prefs, QStringLiteral("lastFmAccountLabel"))) != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kLastFmPage)));
    QQuickItem *box = visibleNamed(prefs, QStringLiteral("lastFmScrobblingCheckBox"));
    QQuickItem *helpRow = visibleNamed(prefs, QStringLiteral("lastFmScrobblingHelp"));
    QVERIFY(box != nullptr && helpRow != nullptr);
    QQuickItem *help = itemsNamed(helpRow, QStringLiteral("formHelpTextLabel")).value(0);
    QQuickItem *progress = visibleNamed(prefs, QStringLiteral("lastFmShowScrobbleProgressCheckBox"));
    QVERIFY(help != nullptr);
    QCOMPARE(progress != nullptr, connected);
    QQuickItem *groupEnd = connected ? progress : help;
    // Within the group: the help text 4 px under its check box, and the
    // status check box 12 px under the help text.
    QVERIFY2(qAbs(gap(box, help) - 4) < 1, qPrintable(describeItem(help)));
    if (connected) {
        QVERIFY2(qAbs(gap(help, progress) - 12) < 1, qPrintable(describeItem(progress)));
    }
    const qreal accountGap = gap(groupEnd, account);
    QVERIFY2(qAbs(accountGap - generalGroupGap) < 1,
             qPrintable(QStringLiteral("%1 px, General's %2 px: %3, %4")
                            .arg(accountGap).arg(generalGroupGap).arg(describeItem(groupEnd), describeItem(account))));
    QVERIFY(reject(dialog));
}

void UiDialogsTest::aboutDialogsLayOutTheirPages_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("default font") << 0.0;
    QTest::newRow("24 pt") << 24.0;
}

// About and About KDE, at the default font and at 24 pt: About's heading,
// tabs and pages, and About KDE's as About's. The last check makes About
// as short as it goes.
void UiDialogsTest::aboutDialogsLayOutTheirPages() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] {
                   if (pointSize <= 0) {
                       checkAboutShowsTheIconVersionTabsAndCopiesTheVersion(window);
                   }
               },
               [&] { checkAboutKdeHasAboutsHeadingAndPage(window, pointSize); },
               [&] { checkAboutPagesSitOnAFrameJoinedToTheTabs(window); },
               [&] { checkAboutFrameEndsTheInsetAboveTheButtons(window); },
               [&] { checkAboutPagesNeverRunUnderTheButtons(window); }});
}

// About shows the app's icon, name and version, its links, and its pages
// in tabs, which have the keyboard; Copy puts the version on the clipboard.
void UiDialogsTest::checkAboutShowsTheIconVersionTabsAndCopiesTheVersion(QQuickWindow *window) {
    QObject *dialog = object(window, QStringLiteral("aboutDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    // About has a window of its own.
    QQuickWindow *about = windowOf(dialog);
    QQuickItem *icon = visibleNamed(about, QStringLiteral("aboutIcon"));
    QVERIFY(icon != nullptr);
    QCOMPARE(icon->property("source").toString(), QStringLiteral("qrc:/icons/hicolor/48x48/apps/ferrous.svg"));
    QTRY_VERIFY(icon->property("valid").toBool());
    QCOMPARE(icon->width(), 48.0);
    QCOMPARE(visibleNamed(about, QStringLiteral("aboutName"))->property("text").toString(), QStringLiteral("Ferrous"));
    QCOMPARE(visibleNamed(about, QStringLiteral("aboutVersion"))->property("text").toString(),
             QStringLiteral("Version 0.3.0"));
    QVERIFY(visibleNamed(about, QStringLiteral("aboutHomepageLink")) != nullptr);
    QVERIFY(visibleNamed(about, QStringLiteral("aboutBugReportLink")) != nullptr);
    // The links read on the window colour they sit on: at least 4.5:1, as
    // the theme's link colour on Breeze Light's window colour was not.
    for (const QString &name : {QStringLiteral("aboutHomepageLink"), QStringLiteral("aboutBugReportLink")}) {
        const QColor link = visibleNamed(about, name)->property("color").value<QColor>();
        QCOMPARE(hex(link), hex(tokenOf(window, "link")));
        QVERIFY2(contrastRatio(link, tokenOf(window, "chrome")) >= 4.5,
                 qPrintable(describeContrast(name, link, tokenOf(window, "chrome"))));
    }
    QQuickItem *tabs = visibleNamed(about, QStringLiteral("aboutTabs"));
    QVERIFY(tabs != nullptr);
    QCOMPARE(tabs->property("count").toInt(), 4);
    QTRY_VERIFY(qvariant_cast<QQuickItem *>(tabs->property("currentItem"))->hasActiveFocus());
    QQuickItem *pages = visibleNamed(about, QStringLiteral("aboutPages"));
    QTest::keyClick(about, Qt::Key_Right);
    QTRY_COMPARE(pages->property("currentIndex").toInt(), 1);

    // Copy and Close: on the left and the right of the button row.
    QQuickItem *copy = visibleNamed(about, QStringLiteral("aboutCopyVersionButton"));
    QQuickItem *close = visibleNamed(about, QStringLiteral("aboutCloseButton"));
    QVERIFY(copy != nullptr && close != nullptr);
    QVERIFY(sceneRect(copy).right() < sceneRect(close).left());
    QGuiApplication::clipboard()->clear();
    click(about, copy);
    QTRY_VERIFY(QGuiApplication::clipboard()->text().startsWith(QStringLiteral("Ferrous 0.3.0\n")));
    QVERIFY(QGuiApplication::clipboard()->text().contains(QStringLiteral("Qt ")));
    click(about, close);
    QTRY_VERIFY(!dialog->property("visible").toBool());
}

// About KDE is laid out as About Ferrous: the 48 px icon, the name and the
// line under it in the same fonts and colours, at the same heights and as
// far from the icon (About's icon starts on its pages' frame, About KDE's,
// with no frame, where its page's text does), the
// page at the inset of About's pages, starting where About's tabs do, as it
// has one page and so no tabs, and Close at the right of the button row, the
// default button with the keyboard. It opens tall enough for its page, whose
// last line ends 12 px over the buttons, and scrolls it when made shorter.
void UiDialogsTest::checkAboutKdeHasAboutsHeadingAndPage(QQuickWindow *window, qreal pointSize) {
    QObject *aboutDialog = object(window, QStringLiteral("aboutDialog"));
    QObject *kdeDialog = object(window, QStringLiteral("aboutKdeDialog"));
    QVERIFY(aboutDialog != nullptr && kdeDialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(aboutDialog, "open"));
    QVERIFY(waitForDialogWindow(aboutDialog));
    QQuickWindow *about = windowOf(aboutDialog);
    QVERIFY(aboutDialog->setProperty("tabIndex", 0));
    // Where an item is in its window.
    const auto place = [](QQuickWindow *in, const QString &name) {
        QQuickItem *item = visibleNamed(in, name);
        return item != nullptr ? sceneRect(item) : QRectF();
    };
    const QRectF aboutIcon = place(about, QStringLiteral("aboutIcon"));
    const QRectF aboutName = place(about, QStringLiteral("aboutName"));
    const QRectF aboutVersion = place(about, QStringLiteral("aboutVersion"));
    const QRectF aboutPage = place(about, QStringLiteral("aboutDescription"));
    const QRectF aboutTabs = place(about, QStringLiteral("aboutTabs"));
    const QRectF aboutClose = place(about, QStringLiteral("aboutCloseButton"));
    const QFont nameFont = visibleNamed(about, QStringLiteral("aboutName"))->property("font").value<QFont>();
    // The name, a level 1 heading as Configure's page titles, at any font:
    // at 1.125 times the font it read as a label beside the 48 px icon.
    QCOMPARE(nameFont.pointSizeF(), paletteOf(window)->property("basePointSize").toReal() * 1.35);
    QCOMPARE(nameFont.pointSizeF(), evaluate(paletteOf(window), QStringLiteral("headingPointSize(1)")).toReal());
    QCOMPARE(nameFont.weight(), QFont::DemiBold);
    // The name and the version beside it stay within the icon's height.
    QVERIFY2(aboutVersion.bottom() - aboutName.top() <= aboutIcon.height() + 0.5,
             qPrintable(QStringLiteral("%1 px of text beside a %2 px icon")
                            .arg(aboutVersion.bottom() - aboutName.top()).arg(aboutIcon.height())));
    const qreal aboutRightGap = about->width() - aboutClose.right();
    const qreal aboutBottomGap = about->height() - aboutClose.bottom();
    QVERIFY(reject(aboutDialog));

    QVERIFY(QMetaObject::invokeMethod(kdeDialog, "open"));
    QVERIFY(waitForDialogWindow(kdeDialog));
    QQuickWindow *kde = windowOf(kdeDialog);
    QVERIFY(kde != about);
    QQuickItem *icon = visibleNamed(kde, QStringLiteral("aboutKdeIcon"));
    QQuickItem *name = visibleNamed(kde, QStringLiteral("aboutKdeName"));
    QQuickItem *motto = visibleNamed(kde, QStringLiteral("aboutKdeMotto"));
    QQuickItem *text = visibleNamed(kde, QStringLiteral("aboutKdeText"));
    QQuickItem *view = visibleNamed(kde, QStringLiteral("aboutKdePageView"));
    QQuickItem *close = visibleNamed(kde, QStringLiteral("aboutKdeCloseButton"));
    QVERIFY(icon && name && motto && text && view && close);
    QTRY_VERIFY(!layoutPending(view));
    // The heading, as About's.
    QCOMPARE(sceneRect(icon).size(), aboutIcon.size());
    QCOMPARE(sceneRect(icon).top(), aboutIcon.top());
    QCOMPARE(icon->width(), evaluate(kdeDialog, QStringLiteral("uiPalette.scaledSize(48)")).toReal());
    QCOMPARE(sceneRect(name).top(), aboutName.top());
    QCOMPARE(sceneRect(name).left() - sceneRect(icon).left(), aboutName.left() - aboutIcon.left());
    QCOMPARE(sceneRect(motto).left() - sceneRect(icon).left(), aboutVersion.left() - aboutIcon.left());
    QCOMPARE(name->property("font").value<QFont>().pointSizeF(), nameFont.pointSizeF());
    QCOMPARE(name->property("font").value<QFont>().weight(), nameFont.weight());
    QCOMPARE(name->property("text").toString(), QStringLiteral("KDE"));
    QCOMPARE(motto->property("text").toString(), QStringLiteral("Be Free!"));
    QCOMPARE(hex(name->property("color").value<QColor>()), hex(tokenOf(window, "text")));
    QCOMPARE(hex(motto->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    // The page at the inset of About's pages, where About's tabs start: it
    // has one page, so no tabs. At About's width, which a large font
    // widens for its four tabs.
    QCOMPARE(sceneRect(text).left(), aboutPage.left());
    QCOMPARE(sceneRect(text).top(), aboutTabs.top());
    if (pointSize == 0.0) {
        QCOMPARE(kde->width(), about->width());
    }
    // Close where About's is, the default button, with the keyboard.
    QCOMPARE(kde->width() - sceneRect(close).right(), aboutRightGap);
    QCOMPARE(kde->height() - sceneRect(close).bottom(), aboutBottomGap);
    QTRY_VERIFY(close->hasActiveFocus());
    // No in-window popup, nor a dimmed main window.
    auto *overlay = qvariant_cast<QQuickItem *>(window->property("overlayHost"));
    QVERIFY(overlay != nullptr);
    for (QQuickItem *item : overlay->childItems()) {
        QVERIFY2(!item->isVisible() || item->width() * item->height() == 0, qPrintable(describe(item)));
    }

    // Opened whole: every line of the page shows, 12 px over the buttons.
    QVERIFY2(view->property("contentHeight").toReal() <= view->height() + 0.5,
             qPrintable(QStringLiteral("%1 of %2 px shown").arg(view->height())
                            .arg(view->property("contentHeight").toReal())));
    QQuickItem *lastLink = visibleNamed(kde, QStringLiteral("aboutKdeLink3"));
    QVERIFY(lastLink != nullptr);
    for (int i = 0; i < 4; ++i) {
        QQuickItem *link = visibleNamed(kde, QStringLiteral("aboutKdeLink%1").arg(i));
        QVERIFY(link != nullptr);
        QVERIFY2(within(sceneRect(link), sceneRect(view)), qPrintable(describeItem(link)));
        QVERIFY2(sceneRect(link).bottom() <= sceneRect(close).top() - 12 + 0.5, qPrintable(describeItem(link)));
        // Room in the view for its focus ring, 3 px around it.
        QVERIFY2(within(sceneRect(link).adjusted(-3, -3, 3, 3), sceneRect(view)), qPrintable(describeItem(link)));
    }
    QVERIFY(!text->property("truncated").toBool());
    // At its least height the page scrolls, clear of the buttons.
    kde->resize(kde->width(), kde->minimumHeight());
    QTRY_COMPARE(kde->height(), kde->minimumHeight());
    QTRY_VERIFY(view->property("interactive").toBool());
    QVERIFY(sceneRect(view).bottom() <= sceneRect(close).top() - 12 + 0.5);
    QVERIFY(reject(kdeDialog));
}

// About's pages sit on a frame joined to the tabs, as KDE's About dialog
// draws them, rather than a band of tabs that stops mid-window with no
// page under it: the frame is as wide as the content, its top edge on the
// tabs' last row of pixels, open under the selected tab and drawn on
// either side of it, and every page is inside it.
void UiDialogsTest::checkAboutPagesSitOnAFrameJoinedToTheTabs(QQuickWindow *window) {
    QObject *dialog = object(window, QStringLiteral("aboutDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *about = windowOf(dialog);
    QQuickItem *tabs = visibleNamed(about, QStringLiteral("aboutTabs"));
    QQuickItem *frame = visibleNamed(about, QStringLiteral("aboutPagesFrame"));
    QQuickItem *view = visibleNamed(about, QStringLiteral("aboutPagesView"));
    QQuickItem *heading = visibleNamed(about, QStringLiteral("aboutName"));
    QVERIFY(tabs != nullptr && frame != nullptr && view != nullptr && heading != nullptr);
    for (int tab = 0; tab < 4; ++tab) {
        const QString at = QStringLiteral("tab %1").arg(tab);
        dialog->setProperty("tabIndex", tab);
        auto *selected = qvariant_cast<QQuickItem *>(tabs->property("currentItem"));
        QVERIFY2(selected != nullptr, qPrintable(at));
        QTRY_VERIFY2(!layoutPending(frame) && !layoutPending(view), qPrintable(at));
        const QRectF frameRect = sceneRect(frame);
        const QRectF tabsRect = sceneRect(tabs);
        const QRectF tabRect = sceneRect(selected);
        // As wide as the tabs' row, which spans the content, whatever the
        // tabs' own width.
        QCOMPARE(frameRect.left(), tabsRect.left());
        QCOMPARE(frameRect.right(), tabsRect.right());
        QCOMPARE(frameRect.top(), tabsRect.bottom() - 1);
        QVERIFY2(within(sceneRect(view), frameRect.adjusted(1, 1, -1, -1)), qPrintable(at));

        const QImage shown = about->grabWindow().convertToFormat(QImage::Format_RGB32);
        const qreal dpr = shown.devicePixelRatio();
        const auto pixel = [&](qreal x, qreal y) {
            return QColor(shown.pixel(int(x * dpr), int(y * dpr)));
        };
        const qreal edgeY = frameRect.top();
        // The window's own colour, between the frame and the buttons.
        const QColor background = pixel(frameRect.center().x(), frameRect.bottom() + 4);
        // Open under the selected tab, between its sides.
        for (const qreal x : {tabRect.left() + 2, tabRect.center().x(), tabRect.right() - 3}) {
            QVERIFY2(pixel(x, edgeY) == background,
                     qPrintable(QStringLiteral("%1: %2 under the selected tab at %3")
                                    .arg(at, hex(pixel(x, edgeY))).arg(x)));
        }
        // Drawn on beside it, up to the frame's corners.
        const qreal beside = tabRect.right() + 4 < frameRect.right() - 8 ? frameRect.right() - 8
                                                                        : tabRect.left() - 4;
        QVERIFY2(beside > frameRect.left() + 6, qPrintable(at));
        QVERIFY2(pixel(beside, edgeY) != background,
                 qPrintable(QStringLiteral("%1: no edge at %2").arg(at).arg(beside)));
        // The selected tab's sides run on down the frame's, whole, at the
        // frame's corners too.
        if (tabRect.left() <= frameRect.left() + 0.5) {
            for (int dy = 0; dy < 6; ++dy) {
                QVERIFY2(pixel(frameRect.left(), edgeY + dy) != background,
                         qPrintable(QStringLiteral("%1: the left corner open %2 px down").arg(at).arg(dy)));
                QVERIFY2(pixel(frameRect.left() + 1, edgeY + dy) == background,
                         qPrintable(QStringLiteral("%1: the left corner drawn round %2 px down").arg(at).arg(dy)));
            }
        }
        if (tabRect.right() >= frameRect.right() - 0.5) {
            for (int dy = 0; dy < 6; ++dy) {
                QVERIFY2(pixel(frameRect.right() - 1, edgeY + dy) != background,
                         qPrintable(QStringLiteral("%1: the right corner open %2 px down").arg(at).arg(dy)));
                QVERIFY2(pixel(frameRect.right() - 2, edgeY + dy) == background,
                         qPrintable(QStringLiteral("%1: the right corner drawn round %2 px down").arg(at).arg(dy)));
            }
        }
    }
    QVERIFY(reject(dialog));
}

// About's pages' frame ends the dialog's content inset above the buttons,
// as it starts that far in from the window's sides: an extra 12 px there
// made a 30 px gap against the 18 px around everything else.
void UiDialogsTest::checkAboutFrameEndsTheInsetAboveTheButtons(QQuickWindow *window) {
    QObject *dialog = object(window, QStringLiteral("aboutDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *about = windowOf(dialog);
    QQuickItem *frame = visibleNamed(about, QStringLiteral("aboutPagesFrame"));
    QQuickItem *copy = visibleNamed(about, QStringLiteral("aboutCopyVersionButton"));
    QQuickItem *close = visibleNamed(about, QStringLiteral("aboutCloseButton"));
    QVERIFY(frame != nullptr && copy != nullptr && close != nullptr);
    QTRY_VERIFY(!layoutPending(frame) && !layoutPending(copy) && !layoutPending(close));
    const qreal inset = dialog->property("contentPadding").toReal();
    QVERIFY(inset > 0);
    QCOMPARE(sceneRect(frame).left(), inset);
    const qreal buttonsTop = qMin(sceneRect(copy).top(), sceneRect(close).top());
    QVERIFY2(qAbs(buttonsTop - sceneRect(frame).bottom() - inset) <= 0.5,
             qPrintable(QStringLiteral("the frame ends at %1, the buttons start at %2, the inset is %3")
                            .arg(sceneRect(frame).bottom()).arg(buttonsTop).arg(inset)));
    QVERIFY(reject(dialog));
}

// About opens tall enough for its tallest page at its width, so every tab
// shows whole, its last line at least 12 px above the buttons. Made shorter
// than its pages, it scrolls them, still clear of the buttons: at 24 pt
// the links once sat under them.
void UiDialogsTest::checkAboutPagesNeverRunUnderTheButtons(QQuickWindow *window) {
    QObject *dialog = object(window, QStringLiteral("aboutDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *about = windowOf(dialog);
    QQuickItem *view = visibleNamed(about, QStringLiteral("aboutPagesView"));
    QQuickItem *pages = visibleNamed(about, QStringLiteral("aboutPages"));
    QQuickItem *copy = visibleNamed(about, QStringLiteral("aboutCopyVersionButton"));
    QQuickItem *close = visibleNamed(about, QStringLiteral("aboutCloseButton"));
    QVERIFY(view != nullptr && pages != nullptr && copy != nullptr && close != nullptr);
    const auto buttonsTop = [&]() { return qMin(sceneRect(copy).top(), sceneRect(close).top()); };
    const QStringList pageNames{QStringLiteral("aboutPageAbout"), QStringLiteral("aboutPageComponents"),
                                QStringLiteral("aboutPageAuthors"), QStringLiteral("aboutPageLicense")};

    // Every shown line of the page in view ends 12 px above the buttons,
    // within the view; `whole`, with every line shown.
    const auto checkTab = [&](int tab, bool whole, const QString &at) {
        dialog->setProperty("tabIndex", tab);
        QQuickItem *page = visibleNamed(about, pageNames.at(tab));
        QVERIFY2(page != nullptr, qPrintable(at));
        // Laid out, its own layouts too: a tab shown again lays out its
        // rows of links on the next polish.
        QTRY_VERIFY2(!layoutPending(view) && !layoutPendingUnder(page), qPrintable(at));
        QVERIFY2(sceneRect(view).bottom() <= buttonsTop() - 12 + 0.5,
                 qPrintable(QStringLiteral("%1: the pages end at %2, the buttons start at %3")
                                .arg(at).arg(sceneRect(view).bottom()).arg(buttonsTop())));
        if (whole) {
            QVERIFY2(view->property("contentHeight").toReal() <= view->height() + 0.5,
                     qPrintable(QStringLiteral("%1: %2 of %3 px shown").arg(at).arg(view->height())
                                    .arg(view->property("contentHeight").toReal())));
        }
        const QRectF shown = sceneRect(view);
        const std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
            if (!item->isVisible() || item->opacity() <= 0) {
                return;
            }
            const QRectF rect = sceneRect(item);
            if (item->width() > 0 && item->height() > 0 && rect.intersects(shown)) {
                const QRectF visible = rect.intersected(shown);
                QVERIFY2(visible.bottom() <= buttonsTop() - 12 + 0.5, qPrintable(at + QStringLiteral(": ")
                                                                                  + describeItem(item)));
                if (whole) {
                    QVERIFY2(within(rect, shown), qPrintable(at + QStringLiteral(" cut: ") + describeItem(item)));
                }
            }
            if (whole) {
                QVERIFY2(!item->property("truncated").toBool(), qPrintable(at + QStringLiteral(" elided: ")
                                                                            + describeItem(item)));
            }
            for (QQuickItem *child : item->childItems()) {
                visit(child);
            }
        };
        visit(page);
    };

    // Opened, every tab is whole.
    for (int tab = 0; tab < pageNames.size(); ++tab) {
        checkTab(tab, true, QStringLiteral("tab %1").arg(tab));
        QVERIFY(!QTest::currentTestFailed());
    }
    // At its least height the pages scroll, clear of the buttons.
    about->resize(about->width(), about->minimumHeight());
    QTRY_COMPARE(about->height(), about->minimumHeight());
    QTRY_VERIFY(view->property("interactive").toBool());
    for (int tab = 0; tab < pageNames.size(); ++tab) {
        checkTab(tab, false, QStringLiteral("least height, tab %1").arg(tab));
        QVERIFY(!QTest::currentTestFailed());
    }
    QVERIFY(reject(dialog));
}

void UiDialogsTest::aboutsPageInsetFollowsTheFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The page of About, and of About KDE, has 12 px inside its frame, as much
// larger as a larger font (8 px stayed under 32 px text at 24 pt). About's
// icon's drawing, a twelfth of the icon in, starts on the frame's edge, as
// Copy Version Information does, one left edge from the heading to the
// buttons (it started where the page's text does, a second edge); About
// KDE's, with no frame, where its text does.
void UiDialogsTest::aboutsPageInsetFollowsTheFont() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    const qreal scale = paletteOf(main.window)->property("fontScale").toReal();
    const qreal inset = std::max(12.0, std::round(12.0 * scale));
    QObject *dialog = object(main.window, QStringLiteral("aboutDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *about = windowOf(dialog);
    QQuickItem *frame = visibleNamed(about, QStringLiteral("aboutPagesFrame"));
    QQuickItem *text = visibleNamed(about, QStringLiteral("aboutDescription"));
    QQuickItem *icon = visibleNamed(about, QStringLiteral("aboutIcon"));
    QVERIFY(frame != nullptr && text != nullptr && icon != nullptr);
    QTRY_VERIFY(!layoutPending(frame) && !layoutPending(icon));
    QCOMPARE(sceneRect(text).left() - sceneRect(frame).left(), inset);
    QCOMPARE(sceneRect(text).top() - sceneRect(frame).top(), inset);
    QQuickItem *copy = visibleNamed(about, QStringLiteral("aboutCopyVersionButton"));
    QVERIFY(copy != nullptr);
    QVERIFY2(qAbs(sceneRect(icon).left() + icon->width() / 12 - sceneRect(frame).left()) <= 0.5,
             qPrintable(describeItem(icon) + QStringLiteral(" / ") + describeItem(frame)));
    QCOMPARE(sceneRect(copy).left(), sceneRect(frame).left());
    QVERIFY(reject(dialog));

    QObject *kde = object(main.window, QStringLiteral("aboutKdeDialog"));
    QVERIFY(kde != nullptr);
    QVERIFY(QMetaObject::invokeMethod(kde, "open"));
    QVERIFY(waitForDialogWindow(kde));
    QQuickItem *kdeText = visibleNamed(windowOf(kde), QStringLiteral("aboutKdeText"));
    QQuickItem *kdeIcon = visibleNamed(windowOf(kde), QStringLiteral("aboutKdeIcon"));
    QVERIFY(kdeText != nullptr && kdeIcon != nullptr);
    QTRY_VERIFY(!layoutPending(kdeIcon));
    QCOMPARE(sceneRect(kdeText).left(), kde->property("contentPadding").toReal() + inset);
    QVERIFY2(qAbs(sceneRect(kdeIcon).left() + kdeIcon->width() / 12 - sceneRect(kdeText).left()) <= 1,
             qPrintable(describeItem(kdeIcon)));
    QVERIFY(reject(kde));
}

// Recent Issues, a popup of rows over the main window: each check starts
// with an empty history.
void UiDialogsTest::recentIssuesLayOutTheirRows() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkRecentIssuesIsAPopupAboveTheStatusBar(window); },
               [&] { checkRecentIssuesLinkPressShowsAtOnce(window); },
               [&] { checkRecentIssuesRowsSplitTheMessageAndOfferOneAction(window); }});
}

void UiDialogsTest::recentIssuesHeaderAndFooterFollowTheFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Recent Issues' header and footer scale with the font as its text does:
// the title, the entries' glyphs and Open Diagnostics…' glyph share one
// inset, 12 px at 10 pt, and the footer's caption is on the entries' text;
// how many are new stands 8 px from the title, Clear All 6 px from the
// right edge, and the title 4 px under the header's top, all scaled (at
// 24 pt, the unscaled gaps ran the title into "1 new", put Clear All on
// the edge and the title on the popup's top).
void UiDialogsTest::recentIssuesHeaderAndFooterFollowTheFont() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    QVERIFY(popup != nullptr);
    QVERIFY(openIssues(window));
    QTRY_VERIFY(popup->property("opened").toBool());
    const qreal fontScale = paletteOf(window)->property("fontScale").toReal();
    const auto scaled = [&](qreal size) { return std::max(size, qreal(std::round(size * fontScale))); };
    QQuickItem *content = visibleNamed(window, QStringLiteral("errorHistoryContent"));
    QQuickItem *header = visibleNamed(window, QStringLiteral("errorHistoryHeader"));
    QQuickItem *title = visibleNamed(window, QStringLiteral("errorHistoryTitle"));
    QQuickItem *newCount = visibleNamed(window, QStringLiteral("errorHistoryNewCount"));
    QQuickItem *clear = visibleNamed(window, QStringLiteral("errorHistoryClearButton"));
    QQuickItem *diagnostics = visibleNamed(window, QStringLiteral("errorHistoryDiagnosticsButton"));
    QQuickItem *row = itemsNamed(window->contentItem(), QStringLiteral("errorHistoryRow")).value(0);
    QVERIFY(content != nullptr && header != nullptr && title != nullptr && newCount != nullptr && clear != nullptr
            && diagnostics != nullptr && row != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(content));
    QQuickItem *glyph = itemsNamed(row, QStringLiteral("errorHistoryGlyph")).value(0);
    QQuickItem *heading = itemsNamed(row, QStringLiteral("errorHistoryHeading")).value(0);
    QQuickItem *footerGlyph = itemsNamed(diagnostics, QStringLiteral("textToolButtonIcon")).value(0);
    QQuickItem *footerCaption = itemsNamed(diagnostics, QStringLiteral("textToolButtonCaption")).value(0);
    QVERIFY(glyph != nullptr && heading != nullptr && footerGlyph != nullptr && footerCaption != nullptr);
    const qreal inset = scaled(12);
    if (pointSize == 10) {
        QCOMPARE(inset, 12.0);
    }
    const qreal left = sceneRect(content).left();
    QCOMPARE(sceneRect(title).left() - left, inset);
    QCOMPARE(sceneRect(glyph).left() - left, inset);
    QCOMPARE(sceneRect(footerGlyph).left() - left, inset);
    QCOMPARE(sceneRect(footerCaption).left(), sceneRect(heading).left());
    QCOMPARE(sceneRect(content).right() - sceneRect(heading).right(), inset);
    QCOMPARE(sceneRect(newCount).left() - sceneRect(title).right(), scaled(8));
    QCOMPARE(sceneRect(content).right() - sceneRect(clear).right(), scaled(6));
    QVERIFY2(sceneRect(title).top() - sceneRect(header).top() >= scaled(4) - 0.5,
             qPrintable(QStringLiteral("title %1 in the header %2").arg(describe(title), describe(header))));
    if (pointSize == 10) {
        QCOMPARE(header->height(), 32.0);
    }
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QTRY_VERIFY(!popup->property("visible").toBool());
}

void UiDialogsTest::recentIssuesClearsTheStatusBar_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Recent Issues stands at its edge margin above the status bar's seam,
// whatever the bar's height: at 24 pt the bar outgrew the row's height the
// popup's clearance was, and the popup covered its seam.
void UiDialogsTest::recentIssuesClearsTheStatusBar() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    QQuickItem *statusBar = named(window, QStringLiteral("statusBar"));
    QQuickItem *seam = named(window, QStringLiteral("statusBarSeam"));
    QVERIFY(popup != nullptr && statusBar != nullptr && seam != nullptr);
    QVERIFY(openIssues(window));
    QTRY_VERIFY(popup->property("opened").toBool());
    const qreal margin = popup->property("edgeMargin").toReal();
    QCOMPARE(margin, 6.0);
    const qreal bottom = popup->property("y").toReal() + popup->property("height").toReal();
    const QString at = QStringLiteral("popup's bottom %1, seam %2, status bar %3 high")
                           .arg(bottom).arg(sceneRect(seam).top()).arg(statusBar->height());
    QCOMPARE(sceneRect(seam).top(), sceneRect(statusBar).top());
    QVERIFY2(qFuzzyCompare(bottom, sceneRect(seam).top() - margin), qPrintable(at));
    if (pointSize > 10) {
        // The bar is taller than a row there.
        QVERIFY2(statusBar->height() > paletteOf(window)->property("rowHeight").toReal(), qPrintable(at));
    }
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QTRY_VERIFY(!popup->property("visible").toBool());
}

void UiDialogsTest::checkRecentIssuesIsAPopupAboveTheStatusBar(QQuickWindow *window) {
    clearIssues(window);
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    QVERIFY(popup != nullptr);
    QVERIFY(openIssues(window));
    // 460 px, at its margin from the window's right edge and just above
    // the status bar.
    QCOMPARE(popup->property("width").toReal(), 460.0);
    QCOMPARE(popup->property("x").toReal() + popup->property("width").toReal(),
             window->width() - popup->property("edgeMargin").toReal());
    QQuickItem *statusBar = named(window, QStringLiteral("statusBar"));
    QVERIFY(statusBar != nullptr);
    const qreal bottom = popup->property("y").toReal() + popup->property("height").toReal();
    QVERIFY2(bottom <= sceneRect(statusBar).top() && bottom >= sceneRect(statusBar).top() - 8,
             qPrintable(QStringLiteral("%1 vs %2").arg(bottom).arg(sceneRect(statusBar).top())));
    // No dim over the window, and the issues button shows it open.
    QVERIFY(!popup->property("dim").toBool());
    QTRY_VERIFY(statusBar->property("issuesOpen").toBool());
    // The header: the title, how many are new, and a flat Clear All.
    QQuickItem *header = visibleNamed(window, QStringLiteral("errorHistoryHeader"));
    QVERIFY(header != nullptr);
    QCOMPARE(header->height(), 32.0);
    QCOMPARE(visibleNamed(window, QStringLiteral("errorHistoryTitle"))->property("text").toString(),
             QStringLiteral("Recent Issues"));
    QQuickItem *newCount = visibleNamed(window, QStringLiteral("errorHistoryNewCount"));
    QCOMPARE(newCount->property("text").toString(), QStringLiteral("1 new"));
    QCOMPARE(hex(newCount->property("color").value<QColor>()), hex(tokenOf(window, "textTertiary")));
    QQuickItem *clear = visibleNamed(window, QStringLiteral("errorHistoryClearButton"));
    QVERIFY(clear->property("flat").toBool());
    QQuickItem *diagnostics = visibleNamed(window, QStringLiteral("errorHistoryDiagnosticsButton"));
    QCOMPARE(diagnostics->property("text").toString(), QStringLiteral("Open Diagnostics\u2026"));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());
}

// Recent Issues' header at 24 pt, with KDE's toolbar font at 10 pt.
void UiDialogsTest::recentIssuesHeaderFollowsALargeFont() {
    const QFont applicationFont = QGuiApplication::font();
    // QApplication's setFont() without a class drops the class fonts.
    const auto restoreFont = qScopeGuard([&] { QApplication::setFont(applicationFont); });
    QFont large = applicationFont;
    large.setPointSizeF(24);
    QGuiApplication::setFont(large);
    QFont toolbar = applicationFont;
    toolbar.setPointSizeF(10);
    QApplication::setFont(toolbar, "QToolButton");
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QVERIFY(openIssues(window));
    runInTurn({[&] { checkRecentIssuesHeaderHoldsItsTitle(window); },
               [&] { checkRecentIssuesActionsAreInTheTextFont(window); }});
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!object(window, QStringLiteral("recentErrorsDialog"))->property("visible").toBool());
}

// The header is as tall as its title needs: at 24 pt, its fixed 32 px left
// the title over the first issue's category line.
void UiDialogsTest::checkRecentIssuesHeaderHoldsItsTitle(QQuickWindow *window) {
    QQuickItem *header = visibleNamed(window, QStringLiteral("errorHistoryHeader"));
    QQuickItem *title = visibleNamed(window, QStringLiteral("errorHistoryTitle"));
    QQuickItem *clear = visibleNamed(window, QStringLiteral("errorHistoryClearButton"));
    QList<QQuickItem *> rows;
    QTRY_COMPARE((rows = itemsNamed(window->contentItem(), QStringLiteral("errorHistoryRow"))).size(), 1);
    QQuickItem *category = itemsNamed(rows.first(), QStringLiteral("errorHistoryCategory")).at(0);
    QVERIFY(header != nullptr && title != nullptr && clear != nullptr && category != nullptr);
    QTRY_VERIFY(!layoutPending(header));
    const QString where = QStringLiteral("header %1..%2, title %3..%4, Clear All %5..%6, category from %7")
        .arg(sceneRect(header).top()).arg(sceneRect(header).bottom())
        .arg(sceneRect(title).top()).arg(sceneRect(title).bottom())
        .arg(sceneRect(clear).top()).arg(sceneRect(clear).bottom()).arg(sceneRect(category).top());
    QVERIFY2(title->height() >= 40, qPrintable(where));
    // The title inside the header, 4 px clear of its edges, Clear All,
    // whose caption has its own 4 px, inside it, and the first issue below.
    QVERIFY2(sceneRect(title).top() >= sceneRect(header).top() + 4 - 0.5
                 && sceneRect(title).bottom() <= sceneRect(header).bottom() - 4 + 0.5,
             qPrintable(where));
    QVERIFY2(sceneRect(clear).top() >= sceneRect(header).top() - 0.5
                 && sceneRect(clear).bottom() <= sceneRect(header).bottom() + 0.5,
             qPrintable(where));
    QVERIFY2(sceneRect(title).bottom() <= sceneRect(category).top() + 0.5, qPrintable(where));
    QVERIFY2(!sceneRect(title).intersects(sceneRect(category)), qPrintable(where));
}

// Clear All and Open Diagnostics… are drawn in the font of the text
// around them. The style draws a ToolButton's caption in the application's
// QToolButton font, KDE's toolbar font, whatever the button's own font:
// at 24 pt they stayed at 10 pt beside the 24 pt title. A 10 pt
// QToolButton font stands in for the toolbar font here. Their captions are
// their own labels, in the text's font, and each button is as wide as its
// icon and caption in that font need. The header stays 32 px with the
// default font (recentIssuesIsAPopupAboveTheStatusBar).
void UiDialogsTest::checkRecentIssuesActionsAreInTheTextFont(QQuickWindow *window) {
    QQuickItem *title = visibleNamed(window, QStringLiteral("errorHistoryTitle"));
    QVERIFY(title != nullptr);
    const int textPixels = QFontInfo(title->property("font").value<QFont>()).pixelSize();
    QVERIFY2(textPixels >= 30, qPrintable(QString::number(textPixels)));
    for (const QString &name : {QStringLiteral("errorHistoryClearButton"),
                                QStringLiteral("errorHistoryDiagnosticsButton")}) {
        QQuickItem *button = visibleNamed(window, name);
        QVERIFY2(button != nullptr, qPrintable(name));
        const QList<QQuickItem *> captions = itemsNamed(button, QStringLiteral("textToolButtonCaption"));
        QVERIFY2(captions.size() == 1 && captions.first()->isVisible(), qPrintable(name));
        QQuickItem *caption = captions.first();
        const QFont captionFont = caption->property("font").value<QFont>();
        const QString text = button->property("text").toString();
        const qreal captionWidth = QFontMetricsF(captionFont).horizontalAdvance(text);
        const QString where = QStringLiteral("%1: caption %2 px, text %3 px; button %4 wide (implicit %5), "
                                             "caption %6 wide")
            .arg(name).arg(QFontInfo(captionFont).pixelSize()).arg(textPixels).arg(button->width())
            .arg(button->implicitWidth()).arg(captionWidth);
        QCOMPARE(caption->property("text").toString(), text);
        QVERIFY2(qAbs(QFontInfo(captionFont).pixelSize() - textPixels) <= 1, qPrintable(where));
        QVERIFY2(button->implicitWidth() >= captionWidth, qPrintable(where));
        QVERIFY2(!caption->property("truncated").toBool(), qPrintable(where));
        QVERIFY2(sceneRect(button).contains(sceneRect(caption).adjusted(0.5, 0.5, -0.5, -0.5)), qPrintable(where));
        // Still a flat tool button, with its caption and no other.
        QVERIFY(button->property("flat").toBool());
        QCOMPARE(button->property("display").toInt(), 1 /* AbstractButton.TextOnly */);
    }
    // The popup is wide enough for the header's line, Clear All inside it.
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    const qreal popupRight = popup->property("x").toReal() + popup->property("width").toReal();
    QQuickItem *clearAll = visibleNamed(window, QStringLiteral("errorHistoryClearButton"));
    QVERIFY2(sceneRect(clearAll).right() <= popupRight - 6 + 0.5,
             qPrintable(QStringLiteral("Clear All ends at %1, the popup at %2").arg(sceneRect(clearAll).right())
                            .arg(popupRight)));
    QVERIFY2(sceneRect(visibleNamed(window, QStringLiteral("errorHistoryNewCount"))).right()
                 <= sceneRect(clearAll).left() + 0.5,
             "the new count runs into Clear All");
    // Each carries a glyph, as every dialog action does (without one, Clear
    // All read as a label of the header), as large as a line of their text
    // holds: Clear All its own, Open Diagnostics… that of Help's
    // Diagnostics…, not ⓘ, which marks a notice in the list.
    // Open Diagnostics… starts on the header's text's x.
    QQuickItem *diagnostics = visibleNamed(window, QStringLiteral("errorHistoryDiagnosticsButton"));
    QQuickItem *clear = visibleNamed(window, QStringLiteral("errorHistoryClearButton"));
    QCOMPARE(evaluate(clear, QStringLiteral("icon.name")).toString(), QStringLiteral("edit-clear-history"));
    QCOMPARE(evaluate(diagnostics, QStringLiteral("icon.name")).toString(), QStringLiteral("view-list-details"));
    QCOMPARE(evaluate(object(window, QStringLiteral("diagnosticsAction")), QStringLiteral("icon.name")).toString(),
             QStringLiteral("view-list-details"));
    const qreal labelIcon = paletteOf(window)->property("labelIconSize").toReal();
    QVERIFY2(labelIcon >= 32, qPrintable(QString::number(labelIcon)));
    for (QQuickItem *button : {diagnostics, clear}) {
        QQuickItem *glyph = itemsNamed(button, QStringLiteral("textToolButtonIcon")).first();
        QQuickItem *caption = itemsNamed(button, QStringLiteral("textToolButtonCaption")).first();
        QTRY_VERIFY(glyph->isVisible() && glyph->property("valid").toBool());
        QCOMPARE(glyph->width(), labelIcon);
        QCOMPARE(glyph->height(), labelIcon);
        QVERIFY(sceneRect(glyph).right() <= sceneRect(caption).left());
        QVERIFY(sceneRect(button).contains(sceneRect(glyph)));
    }
    QCOMPARE(sceneRect(itemsNamed(diagnostics, QStringLiteral("textToolButtonIcon")).first()).left(),
             sceneRect(visibleNamed(window, QStringLiteral("errorHistoryTitle"))).left());
}

void UiDialogsTest::checkRecentIssuesRowsSplitTheMessageAndOfferOneAction(QQuickWindow *window) {
    clearIssues(window);
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("queueRows", queueRowsOf({QStringLiteral("/music/a.flac"), kStaticPath})));
    QVERIFY(bridge->setProperty("queueLength", 2));
    const QString settingsPath = QStringLiteral("/fixture/config/settings.txt");
    const QString systemText = QStringLiteral("failed to replace /fixture/config/settings.txt: No space left on device "
                                              "(os error 28)");
    report(window, 6, 1, settingsPath, QStringLiteral("Settings couldn\u2019t be saved"), systemText);
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QVERIFY(openIssues(window));
    QList<QQuickItem *> rows;
    QTRY_COMPARE((rows = itemsNamed(window->contentItem(), QStringLiteral("errorHistoryRow"))).size(), 2);
    // The decode issue, as the spec words it: the pane's message matches it.
    QQuickItem *first = rows[0];
    QQuickItem *heading = itemsNamed(first, QStringLiteral("errorHistoryHeading")).at(0);
    QCOMPARE(heading->property("text").toString(), QStringLiteral("04 - Static.flac ends early"));
    QCOMPARE(heading->property("font").value<QFont>().weight(), QFont::DemiBold);
    QQuickItem *description = itemsNamed(first, QStringLiteral("errorHistoryMessage")).at(0);
    QCOMPARE(description->property("text").toString(),
             QStringLiteral("The last FLAC frame is cut off, so playback stops at 4:02."));
    QCOMPARE(hex(description->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    const qreal small = paletteOf(window)->property("smallPointSize").toReal();
    QCOMPARE(description->property("font").value<QFont>().pointSizeF(), small);
    QQuickItem *time = itemsNamed(first, QStringLiteral("errorHistoryTime")).at(0);
    QVERIFY(QRegularExpression(QStringLiteral("^\\d\\d:\\d\\d$")).match(time->property("text").toString()).hasMatch());
    QCOMPARE(hex(time->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    // The title names the problem, in the body size; the category is a
    // small line above it with the time, in the secondary ink of the
    // entry's other small lines (in the tertiary, a third grey beside
    // them).
    QCOMPARE(heading->property("font").value<QFont>().pointSizeF(),
             paletteOf(window)->property("basePointSize").toReal());
    QCOMPARE(hex(heading->property("color").value<QColor>()), hex(tokenOf(window, "text")));
    QQuickItem *category = itemsNamed(first, QStringLiteral("errorHistoryCategory")).at(0);
    QCOMPARE(category->property("text").toString(), QStringLiteral("Playback"));
    QCOMPARE(category->property("font").value<QFont>().pointSizeF(), small);
    QCOMPARE(category->property("font").value<QFont>().weight(), QFont::Normal);
    QCOMPARE(hex(category->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    QVERIFY(sceneRect(category).bottom() <= sceneRect(heading).top() + 0.5);
    QVERIFY(std::abs(sceneRect(time).top() - sceneRect(category).top()) <= 0.5);
    QVERIFY(sceneRect(time).right() > sceneRect(category).right() - 0.5);
    // The file is named in the title, so its path does not repeat.
    QVERIFY(!itemsNamed(first, QStringLiteral("errorHistorySubject")).at(0)->isVisible());
    // There is no system's text for it.
    QVERIFY(!itemsNamed(first, QStringLiteral("errorHistoryDetail")).at(0)->isVisible());
    // The severity glyph as large as a line of text holds: a warning's,
    // in the text colour, as the status bar's.
    QQuickItem *glyph = itemsNamed(first, QStringLiteral("errorHistoryGlyph")).at(0);
    QCOMPARE(glyph->width(), paletteOf(window)->property("labelIconSize").toReal());
    QCOMPARE(hex(glyph->property("color").value<QColor>()), hex(tokenOf(window, "text")));
    QQuickItem *action = itemsNamed(first, QStringLiteral("errorHistoryActionButton")).at(0);
    QVERIFY(action->isVisible());
    QCOMPARE(action->property("text").toString(), QStringLiteral("Show in Queue"));
    QVERIFY(action->property("flat").toBool());
    QObject *actionText = qvariant_cast<QObject *>(action->property("contentItem"));
    QCOMPARE(hex(actionText->property("color").value<QColor>()), hex(tokenOf(window, "link")));
    // At least 4.5:1 on the popup's window colour, and on the tint over it
    // while pressed (or hovered, a lighter tint), where it is darker if it
    // needs to be. Released off the button, so it does nothing.
    const QColor chrome = tokenOf(window, "chrome");
    QVERIFY2(contrastRatio(actionText->property("color").value<QColor>(), chrome) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("action"), actionText->property("color").value<QColor>(), chrome)));
    const QPoint actionCentre = action->mapToScene(QPointF(action->width() / 2, action->height() / 2)).toPoint();
    QTest::mousePress(action->window(), Qt::LeftButton, Qt::NoModifier, actionCentre);
    QTRY_VERIFY(action->property("down").toBool());
    const QColor pressedChrome = drawnOver(action->property("tint").value<QColor>(), chrome);
    QVERIFY(pressedChrome != chrome);
    QTRY_VERIFY2(contrastRatio(actionText->property("color").value<QColor>(), pressedChrome) >= 4.5,
                 qPrintable(describeContrast(QStringLiteral("pressed action"),
                                             actionText->property("color").value<QColor>(), pressedChrome)));
    QTest::mouseMove(action->window(), sceneRect(heading).center().toPoint());
    QTest::mouseRelease(action->window(), Qt::LeftButton, Qt::NoModifier, sceneRect(heading).center().toPoint());
    QTRY_VERIFY(!action->property("down").toBool());
    QTRY_COMPARE(hex(actionText->property("color").value<QColor>()), hex(tokenOf(window, "link")));
    // A failed save: the title says in plain words what couldn't be saved,
    // with no system's clause in it; under it the file, small and
    // secondary, then the system's text, small and a step quieter, in the
    // tertiary colour (in one tone the two read as one block). No action
    // for settings.
    QQuickItem *second = rows[1];
    QQuickItem *saveHeading = itemsNamed(second, QStringLiteral("errorHistoryHeading")).at(0);
    QCOMPARE(saveHeading->property("text").toString(), QStringLiteral("Settings couldn\u2019t be saved"));
    QCOMPARE(itemsNamed(second, QStringLiteral("errorHistoryCategory")).at(0)->property("text").toString(),
             QStringLiteral("Settings and saving"));
    QVERIFY(!itemsNamed(second, QStringLiteral("errorHistoryMessage")).at(0)->isVisible());
    QQuickItem *subject = itemsNamed(second, QStringLiteral("errorHistorySubject")).at(0);
    QQuickItem *detail = itemsNamed(second, QStringLiteral("errorHistoryDetail")).at(0);
    QVERIFY(subject->isVisible() && detail->isVisible());
    QCOMPARE(subject->property("text").toString(), settingsPath);
    QCOMPARE(detail->property("message").toString(), systemText);
    QCOMPARE(detail->property("textFormat").toInt(), int(Qt::PlainText));
    QCOMPARE(hex(subject->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    QCOMPARE(hex(detail->property("color").value<QColor>()), hex(tokenOf(window, "textTertiary")));
    QVERIFY2(contrastRatio(detail->property("color").value<QColor>(), chrome) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("detail"), detail->property("color").value<QColor>(), chrome)));
    QVERIFY(contrastRatio(detail->property("color").value<QColor>(), chrome)
            < contrastRatio(subject->property("color").value<QColor>(), chrome));
    QCOMPARE(detail->property("font").value<QFont>().pointSizeF(), small);
    QVERIFY(sceneRect(subject).top() >= sceneRect(saveHeading).bottom() - 0.5);
    QVERIFY(sceneRect(detail).top() >= sceneRect(subject).bottom() - 0.5);
    QCOMPARE(QAccessible::queryAccessibleInterface(second)->text(QAccessible::Description),
             settingsPath + QLatin1Char('\n') + systemText);
    QVERIFY(!itemsNamed(second, QStringLiteral("errorHistoryActionButton")).at(0)->isVisible());
    // A file that left the queue is shown in the library instead.
    QVERIFY(bridge->setProperty("queueRows", queueRowsOf({QStringLiteral("/music/a.flac")})));
    QVERIFY(bridge->setProperty("queueLength", 1));
    QTRY_COMPARE(action->property("text").toString(), QStringLiteral("Show in Library"));
}

void UiDialogsTest::recentIssuesActionsShowTheFileOrOpenTheSettings() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVariantList queueRows;
    QStringList paths;
    for (int i = 0; i < 5; ++i) {
        const QString path = i == 3 ? kStaticPath : QStringLiteral("/music/%1.flac").arg(i);
        paths.push_back(path);
        queueRows.push_back(QVariantMap{{QStringLiteral("title"), QStringLiteral("Track %1").arg(i)},
                                        {QStringLiteral("path"), path},
                                        {QStringLiteral("lengthText"), QStringLiteral("1:00")}});
    }
    QVERIFY(bridge->setProperty("queueRows", queueRows));
    QVERIFY(bridge->setProperty("queueLength", 5));
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    QObject *queueController = object(window, QStringLiteral("queueController"));
    QObject *preferences = object(window, QStringLiteral("preferencesDialog"));

    // Show in Queue selects the file's row, with the keyboard on the queue.
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QVERIFY(openIssues(window));
    QQuickItem *action = nullptr;
    QTRY_VERIFY((action = visibleNamed(window, QStringLiteral("errorHistoryActionButton"))) != nullptr);
    click(window, action);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QCOMPARE(evaluate(queueController, QStringLiteral("selectedIndices")).toList(), QVariantList{3});
    QTRY_VERIFY(named(window, QStringLiteral("playlistView"))->hasActiveFocus());

    // A file not in the queue: shown in the library.
    QVERIFY(QMetaObject::invokeMethod(object(window, QStringLiteral("errorController")), "clear"));
    report(window, 1, 1, QStringLiteral("/music/gone.flac"), QStringLiteral("The file could not be opened."));
    QVERIFY(openIssues(window));
    QTRY_VERIFY((action = visibleNamed(window, QStringLiteral("errorHistoryActionButton"))) != nullptr);
    QCOMPARE(action->property("text").toString(), QStringLiteral("Show in Library"));
    // Its path, which the action acts on, is secondary, as the time and
    // the category are (it was tertiary).
    const auto inkOf = [&](const char *name) {
        return visibleNamed(window, QString::fromLatin1(name))->property("color").value<QColor>();
    };
    QVERIFY(visibleNamed(window, QStringLiteral("errorHistorySubject")) != nullptr);
    QCOMPARE(hex(inkOf("errorHistorySubject")), hex(tokenOf(window, "textSecondary")));
    QCOMPARE(hex(inkOf("errorHistoryTime")), hex(tokenOf(window, "textSecondary")));
    QCOMPARE(hex(inkOf("errorHistoryCategory")), hex(tokenOf(window, "textSecondary")));
    click(window, action);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QCOMPARE(bridge->property("shownInLibrary").toStringList(), QStringList{QStringLiteral("/music/gone.flac")});

    // Reopened while it fades out, the action chosen before still runs, once.
    QVERIFY(QMetaObject::invokeMethod(object(window, QStringLiteral("errorController")), "clear"));
    report(window, 1, 1, QStringLiteral("/music/gone-again.flac"), QStringLiteral("The file could not be opened."));
    QVERIFY(openIssues(window));
    QTRY_VERIFY((action = visibleNamed(window, QStringLiteral("errorHistoryActionButton"))) != nullptr);
    click(window, action);
    QVERIFY2(popup->property("visible").toBool(), "the popup closed without fading out, so this checks nothing");
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    const QStringList bothShown{QStringLiteral("/music/gone.flac"), QStringLiteral("/music/gone-again.flac")};
    QTRY_COMPARE(bridge->property("shownInLibrary").toStringList(), bothShown);
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(QMetaObject::invokeMethod(popup, "close"));
    QTRY_VERIFY(!popup->property("visible").toBool());
    QCOMPARE(bridge->property("shownInLibrary").toStringList(), bothShown);

    // A library notice opens the library settings; a Last.fm one, Last.fm's.
    const QList<QPair<int, int>> settings{{2, kLibraryPage}, {5, kLastFmPage}};
    for (const auto &[category, page] : settings) {
        QVERIFY(QMetaObject::invokeMethod(object(window, QStringLiteral("errorController")), "clear"));
        report(window, category, 0, QString(), QStringLiteral("Something to look at. It explains itself."));
        QVERIFY(openIssues(window));
        QTRY_VERIFY((action = visibleNamed(window, QStringLiteral("errorHistoryActionButton"))) != nullptr);
        QVERIFY(action->property("text").toString().endsWith(QStringLiteral("Settings\u2026")));
        click(window, action);
        QTRY_VERIFY(preferences->property("opened").toBool());
        QCOMPARE(preferences->property("pageIndex").toInt(), page);
        QVERIFY(!popup->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!preferences->property("visible").toBool());
    }
}

void UiDialogsTest::recentIssuesClearAllDiagnosticsAndKeyboard() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    report(window, 2, 0, QString(), QStringLiteral("Archive isn\u2019t watched. It is rescanned every 30 minutes instead."));
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    // Opened other than from the keyboard (the app starts with it, until
    // the pointer is used), the content takes it, and Tab
    // goes on to the actions, Open Diagnostics and Clear All.
    usePointer();
    QVERIFY(openIssues(window));
    QTRY_COMPARE(window->activeFocusItem(), visibleNamed(window, QStringLiteral("errorHistoryContent")));
    QList<QQuickItem *> actions;
    for (QQuickItem *item : itemsNamed(window->contentItem(), QStringLiteral("errorHistoryActionButton"))) {
        if (item->isVisible()) {
            actions.push_back(item);
        }
    }
    QCOMPARE(actions.size(), 2);
    for (QQuickItem *item : actions) {
        QVERIFY(tabTo(window, item, 10));
    }
    QQuickItem *diagnostics = visibleNamed(window, QStringLiteral("errorHistoryDiagnosticsButton"));
    QVERIFY(tabTo(window, diagnostics, 10));
    QVERIFY(tabTo(window, visibleNamed(window, QStringLiteral("errorHistoryClearButton")), 10));
    // Space presses the focused button, not Play/Pause.
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QCOMPARE(object(window, QStringLiteral("errorController"))->property("count").toInt(), 0);
    QVERIFY(!named(window, QStringLiteral("statusBarErrorsButton"))->isVisible());

    // Open Diagnostics… closes the popup and opens the log.
    report(window, 1, 1, QString(), QStringLiteral("Something failed."));
    QVERIFY(openIssues(window));
    QTRY_VERIFY((diagnostics = visibleNamed(window, QStringLiteral("errorHistoryDiagnosticsButton"))) != nullptr);
    click(window, diagnostics);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QObject *diagnosticsDialog = object(window, QStringLiteral("diagnosticsDialog"));
    QVERIFY(diagnosticsDialog != nullptr);
    QVERIFY(waitForDialogWindow(diagnosticsDialog));
    QQuickWindow *diagnosticsWindow = windowOf(diagnosticsDialog);
    // "Loading the log…" reads at AA, like every placeholder.
    QCOMPARE(hex(named(diagnosticsWindow, QStringLiteral("diagnosticsLogPlaceholder"))
                     ->property("color")
                     .value<QColor>()),
             hex(tokenOf(window, "placeholderText")));

    // Copy Without Paths asks the bridge for the copy once there is a log.
    QObject *bridge = bridgeOf(window);
    QQuickItem *copyWithoutPaths = visibleNamed(diagnosticsWindow, QStringLiteral("diagnosticsCopyWithoutPathsButton"));
    QVERIFY(copyWithoutPaths != nullptr);
    QCOMPARE(copyWithoutPaths->property("text").toString(), QStringLiteral("Copy Without Paths"));
    QVERIFY(!copyWithoutPaths->isEnabled());
    bridge->setProperty("diagnosticsText", QStringLiteral("[app] info: Ferrous started."));
    QMetaObject::invokeMethod(bridge, "diagnosticsChanged");
    QTRY_VERIFY(copyWithoutPaths->isEnabled());
    click(diagnosticsWindow, copyWithoutPaths);
    QTRY_COMPARE(bridge->property("diagnosticsCopiesWithoutPaths").toInt(), 1);
}

void UiDialogsTest::diagnosticsActionsShareOneRow_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("default font") << 0.0;
    QTest::newRow("24 pt") << 24.0;
}

// Diagnostics has one verb for deleting its log and one row of actions under
// the log's path (Clear… asked to delete the log, and the actions were over
// two rows with two ragged right edges): Reload and Delete Log on the left,
// Open Folder, Copy With Paths and Copy Without Paths on the right, ending
// where the log's frame does. The log's scroll bar is inside its frame,
// and its text clear of the frame.
void UiDialogsTest::diagnosticsActionsShareOneRow() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QStringList lines;
    for (int index = 0; index < 80; ++index) {
        lines << QStringLiteral("[library] warning: could not read /fixture/library/Artist/Album/%1 - A track "
                                "with a title long enough to run past the log's right edge.flac: %2")
                     .arg(index)
                     // Wider than the widest window, at 24 pt too.
                     .arg(QString(260, QLatin1Char('x')));
    }
    QVERIFY(bridge->setProperty("diagnosticsText", lines.join(QLatin1Char('\n'))));
    QVERIFY(bridge->setProperty("diagnosticsLogPath", QStringLiteral("/fixture/state/diagnostics.log")));
    QObject *dialog = object(window, QStringLiteral("diagnosticsDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *diagnostics = windowOf(dialog);
    QQuickItem *pathRow = visibleNamed(diagnostics, QStringLiteral("diagnosticsLogPathRow"));
    QQuickItem *frame = visibleNamed(diagnostics, QStringLiteral("diagnosticsLogFrame"));
    QQuickItem *scrollView = visibleNamed(diagnostics, QStringLiteral("diagnosticsScrollView"));
    QVERIFY(pathRow != nullptr && frame != nullptr && scrollView != nullptr);
    QList<QQuickItem *> buttons;
    for (const char *name : {"diagnosticsReloadButton", "diagnosticsClearButton", "diagnosticsOpenFolderButton",
                             "diagnosticsCopyAllButton", "diagnosticsCopyWithoutPathsButton"}) {
        QQuickItem *button = visibleNamed(diagnostics, QString::fromLatin1(name));
        QVERIFY2(button != nullptr, name);
        buttons << button;
    }
    QTRY_VERIFY(!layoutPending(frame) && !layoutPending(buttons.constFirst()));

    // One verb: Delete Log, which asks Delete Diagnostics Log, with no
    // ellipsis: the confirmation asks for nothing more.
    QCOMPARE(buttons.at(1)->property("text").toString(), QStringLiteral("Delete Log"));
    QCOMPARE(evaluate(buttons.at(1), QStringLiteral("icon.name")).toString(), QStringLiteral("edit-delete"));
    QObject *confirm = object(window, QStringLiteral("clearDiagnosticsConfirmDialog"));
    QVERIFY(confirm != nullptr);
    QCOMPARE(confirm->property("title").toString(), QStringLiteral("Delete Diagnostics Log"));
    QCOMPARE(confirm->property("message").toString(), QStringLiteral("Delete the diagnostics log?"));
    QCOMPARE(confirm->property("confirmText").toString(), QStringLiteral("Delete Log"));

    // The path's row holds no action.
    for (QQuickItem *button : buttons) {
        QVERIFY2(!pathRow->isAncestorOf(button), qPrintable(describeItem(button)));
        QVERIFY2(sceneRect(button).top() >= sceneRect(pathRow).bottom(), qPrintable(describeItem(button)));
    }
    // One row, in order, two on the left and three on the right, under the
    // path and above the log.
    const qreal middle = sceneRect(buttons.constFirst()).center().y();
    for (qsizetype index = 0; index < buttons.size(); ++index) {
        const QRectF rect = sceneRect(buttons.at(index));
        QVERIFY2(std::abs(rect.center().y() - middle) < 0.5, qPrintable(describeItem(buttons.at(index))));
        QVERIFY2(rect.bottom() <= sceneRect(frame).top(), qPrintable(describeItem(buttons.at(index))));
        if (index > 0) {
            QVERIFY2(rect.left() > sceneRect(buttons.at(index - 1)).right(), qPrintable(describeItem(buttons.at(index))));
        }
    }
    QCOMPARE(sceneRect(buttons.at(0)).left(), sceneRect(frame).left());
    // The gap between the log's own actions and the others.
    QVERIFY(sceneRect(buttons.at(2)).left() - sceneRect(buttons.at(1)).right()
            > 2 * (sceneRect(buttons.at(1)).left() - sceneRect(buttons.at(0)).right()));
    // Within a group, the footer's room between buttons, more with a larger
    // font (at 24 pt the layouts' 5 px set them nearly touching).
    const qreal buttonSpacing = evaluate(dialog, QStringLiteral("uiPalette.scaledSize(Kirigami.Units.mediumSpacing)")).toReal();
    QVERIFY(buttonSpacing >= 6);
    if (pointSize > 10) {
        QVERIFY2(buttonSpacing > 6, qPrintable(QString::number(buttonSpacing)));
    }
    for (const int index : {1, 3, 4}) {
        QCOMPARE(sceneRect(buttons.at(index)).left() - sceneRect(buttons.at(index - 1)).right(), buttonSpacing);
    }
    // One right edge: the last action's, the path's row's and the log's.
    QCOMPARE(sceneRect(buttons.constLast()).right(), sceneRect(frame).right());
    QCOMPARE(sceneRect(pathRow).right(), sceneRect(frame).right());

    // The scroll bar that the many lines show is inside the log's frame;
    // the long ones wrap, so there is no other (#735).
    auto *scrollBar = qobject_cast<QQuickItem *>(
        qvariant_cast<QObject *>(evaluate(scrollView, QStringLiteral("ScrollBar.vertical"))));
    QVERIFY(scrollBar != nullptr);
    QTRY_VERIFY(scrollBar->isVisible() && scrollBar->width() > 0 && scrollBar->height() > 0);
    QVERIFY2(within(sceneRect(scrollBar), sceneRect(frame).adjusted(1, 1, -1, -1)),
             qPrintable(describeItem(scrollBar)));
    auto *horizontal = qobject_cast<QQuickItem *>(
        qvariant_cast<QObject *>(evaluate(scrollView, QStringLiteral("ScrollBar.horizontal"))));
    QVERIFY(horizontal != nullptr);
    QTRY_VERIFY(!horizontal->isVisible());
    // The log's text stands 8 px clear of the frame's sides and 6 px of
    // its top and bottom, inside its 1 px edge (at 5 px it sat nearly on
    // the frame).
    QQuickItem *textArea = visibleNamed(diagnostics, QStringLiteral("diagnosticsLogView"));
    QVERIFY(textArea != nullptr);
    QCOMPARE(textArea->property("leftPadding").toReal(), 8.0);
    QCOMPARE(textArea->property("rightPadding").toReal(), 8.0);
    QCOMPARE(textArea->property("topPadding").toReal(), 6.0);
    QCOMPARE(textArea->property("bottomPadding").toReal(), 6.0);
    QObject *flickable = qvariant_cast<QObject *>(scrollView->property("contentItem"));
    QVERIFY(flickable != nullptr);
    QVERIFY(flickable->setProperty("contentY", 0.0));
    QRectF firstCharacter;
    QVERIFY(QMetaObject::invokeMethod(textArea, "positionToRectangle", Q_RETURN_ARG(QRectF, firstCharacter),
                                      Q_ARG(int, 0)));
    const QPointF textStart = textArea->mapToScene(firstCharacter.topLeft());
    QVERIFY2(qAbs(textStart.x() - (sceneRect(frame).left() + 1) - 8) < 0.5
                 && qAbs(textStart.y() - (sceneRect(frame).top() + 1) - 6) < 0.5,
             qPrintable(QStringLiteral("text at %1,%2 in the frame %3")
                            .arg(textStart.x()).arg(textStart.y()).arg(describeItem(frame))));
    // Made as narrow as it goes, the actions on the right go under the
    // others, at the same right edge, each whole and none over another.
    diagnostics->resize(diagnostics->minimumWidth(), diagnostics->height());
    QTRY_COMPARE(diagnostics->width(), diagnostics->minimumWidth());
    QTRY_VERIFY(!layoutPending(frame));
    QTRY_VERIFY(sceneRect(buttons.at(2)).top() >= sceneRect(buttons.at(0)).bottom()
                || sceneRect(buttons.at(2)).left() > sceneRect(buttons.at(1)).right());
    for (qsizetype index = 0; index < buttons.size(); ++index) {
        const QRectF rect = sceneRect(buttons.at(index));
        QVERIFY2(rect.left() >= sceneRect(frame).left() - 0.5 && rect.right() <= sceneRect(frame).right() + 0.5
                     && rect.bottom() <= sceneRect(frame).top(),
                 qPrintable(describeItem(buttons.at(index))));
        QVERIFY2(buttons.at(index)->width() >= buttons.at(index)->implicitWidth() - 0.5,
                 qPrintable(describeItem(buttons.at(index))));
        for (qsizetype other = 0; other < index; ++other) {
            QVERIFY2(!rect.intersects(sceneRect(buttons.at(other))), qPrintable(describeItem(buttons.at(index))));
        }
    }
    QCOMPARE(sceneRect(buttons.constLast()).right(), sceneRect(frame).right());
    // The minimum stays put as the log empties and the buttons that act on
    // it are disabled.
    const int minimumWidth = diagnostics->minimumWidth();
    QVERIFY(bridge->setProperty("diagnosticsText", QString()));
    QVERIFY(QMetaObject::invokeMethod(bridge, "diagnosticsChanged"));
    QTRY_VERIFY(!buttons.at(1)->isEnabled());
    QCOMPARE(diagnostics->minimumWidth(), minimumWidth);
    QVERIFY(reject(dialog));
}

// At 24 pt on the reviews' 2000 × 1400 screen, Diagnostics opens within
// three quarters of the screen's room each way, still wide enough for its
// actions in one row (it opened as large as the screen, 1964 by 1364 px,
// a utility over the whole desktop). With the default font on a desktop's
// screen it keeps its own size.
void UiDialogsTest::diagnosticsOpensWithinThreeQuartersOfTheScreenAt24pt() {
    QScreen *review = nullptr;
    QScreen *small = nullptr;
    for (QScreen *screen : QGuiApplication::screens()) {
        if (screen->name() == QLatin1String("Review")) {
            review = screen;
        } else if (screen->name() == QLatin1String("Small")) {
            small = screen;
        }
    }
    if (review == nullptr || small == nullptr) {
        // main() adds it to the offscreen platform, which the tests run on.
        QVERIFY(QGuiApplication::platformName() != QLatin1String("offscreen"));
        QSKIP("needs the offscreen platform's review screen; see main()");
    }
    {
        DialogsWindow main;
        QVERIFY2(main.window != nullptr, "Main.qml failed to show");
        QObject *dialog = object(main.window, QStringLiteral("diagnosticsDialog"));
        QVERIFY(dialog != nullptr);
        const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY(waitForDialogWindow(dialog));
        QQuickWindow *diagnostics = windowOf(dialog);
        QCOMPARE(diagnostics->width(), qCeil(54 * gridUnit));
        QCOMPARE(diagnostics->height(), qCeil(38 * gridUnit));
        QVERIFY(reject(dialog));
    }
    {
        // On a screen where one row of actions would pass three quarters of
        // its room, the cap holds and the actions take two rows, whole.
        const ScopedApplicationFont font(12);
        DialogsWindow main;
        QVERIFY2(main.window != nullptr, "Main.qml failed to show");
        QObject *dialog = object(main.window, QStringLiteral("diagnosticsDialog"));
        QVERIFY(dialog != nullptr);
        QQuickWindow *diagnostics = windowOf(dialog);
        QVERIFY(diagnostics != nullptr);
        const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
        diagnostics->setScreen(small);
        diagnostics->setPosition(small->geometry().topLeft() + QPoint(qCeil(gridUnit), qCeil(gridUnit)));
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY(waitForDialogWindow(dialog));
        QCOMPARE(diagnostics->screen(), small);
        QQuickItem *toolbar = visibleNamed(diagnostics, QStringLiteral("diagnosticsToolbar"));
        QVERIFY(toolbar != nullptr);
        const int cap = int(std::floor(0.75 * (small->geometry().width() - 2 * gridUnit)));
        const QString size = QStringLiteral("%1 wide, at least %2, the actions %3 wide, the cap %4")
            .arg(diagnostics->width()).arg(dialog->property("minimumWidth").toReal())
            .arg(toolbar->implicitWidth()).arg(cap);
        QVERIFY2(toolbar->implicitWidth() + 2 * gridUnit > cap, qPrintable(size));
        QVERIFY2(dialog->property("minimumWidth").toReal() <= cap, qPrintable(size));
        QVERIFY2(diagnostics->width() <= cap, qPrintable(size));
        QTRY_VERIFY(!toolbar->property("oneRow").toBool());
        for (const QString &name : {QStringLiteral("diagnosticsReloadButton"), QStringLiteral("diagnosticsOpenFolderButton")}) {
            QQuickItem *button = visibleNamed(diagnostics, name);
            QVERIFY2(button != nullptr, qPrintable(name));
            const QRectF inWindow = button->mapRectToScene(QRectF(0, 0, button->width(), button->height()));
            QVERIFY2(inWindow.left() >= 0 && inWindow.right() <= diagnostics->width(), qPrintable(name + u' ' + size));
        }
        QVERIFY(reject(dialog));
    }
    const ScopedApplicationFont font(24);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(main.window, QStringLiteral("diagnosticsDialog"));
    QVERIFY(dialog != nullptr);
    QQuickWindow *diagnostics = windowOf(dialog);
    QVERIFY(diagnostics != nullptr);
    const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    QVERIFY(gridUnit > 0);
    diagnostics->setScreen(review);
    diagnostics->setPosition(review->geometry().topLeft() + QPoint(qCeil(gridUnit), qCeil(gridUnit)));
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QCOMPARE(diagnostics->screen(), review);
    const qreal roomWidth = review->geometry().width() - 2 * gridUnit;
    const qreal roomHeight = review->geometry().height() - 2 * gridUnit;
    QQuickItem *toolbar = visibleNamed(diagnostics, QStringLiteral("diagnosticsToolbar"));
    QVERIFY(toolbar != nullptr);
    const QString size = QStringLiteral("%1 by %2, the actions %3 wide")
        .arg(diagnostics->width()).arg(diagnostics->height()).arg(toolbar->implicitWidth());
    QVERIFY2(diagnostics->width() <= std::floor(0.75 * roomWidth), qPrintable(size));
    QVERIFY2(diagnostics->width() < roomWidth - 200, qPrintable(size));
    QCOMPARE(diagnostics->height(), int(std::floor(0.75 * roomHeight)));
    QTRY_VERIFY(toolbar->property("oneRow").toBool());
    QVERIFY(reject(dialog));
}

// Diagnostics opens with the keyboard on its log, so that the keys scroll
// it, and the log's frame takes the focus colour only once the keyboard acts
// there, as a control's visual focus: not at rest after opening, whether
// from the pointer or the keyboard, nor after a click (it showed a focus
// frame round the whole log at rest).
void UiDialogsTest::diagnosticsLogFrameShowsFocusOnlyForTheKeyboard() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QStringList lines;
    for (int index = 0; index < 200; ++index) {
        lines << QStringLiteral("[library] warning: fixture line %1").arg(index);
    }
    QVERIFY(bridge->setProperty("diagnosticsText", lines.join(QLatin1Char('\n'))));
    QObject *dialog = object(window, QStringLiteral("diagnosticsDialog"));
    QVERIFY(dialog != nullptr);
    // Opened with the pointer, as from the Help menu (the app starts with
    // the keyboard, until the pointer is used).
    usePointer();
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *diagnostics = windowOf(dialog);
    QQuickItem *frame = visibleNamed(diagnostics, QStringLiteral("diagnosticsLogFrame"));
    QQuickItem *log = visibleNamed(diagnostics, QStringLiteral("diagnosticsLogView"));
    QQuickItem *scrollView = visibleNamed(diagnostics, QStringLiteral("diagnosticsScrollView"));
    QVERIFY(frame != nullptr && log != nullptr && scrollView != nullptr);
    QObject *flickable = qvariant_cast<QObject *>(scrollView->property("contentItem"));
    QVERIFY(flickable != nullptr);
    const QColor focusColor = evaluate(frame, QStringLiteral("Kirigami.Theme.focusColor")).value<QColor>();
    const auto frameColor = [&] { return QQmlProperty(frame, QStringLiteral("border.color")).read().value<QColor>(); };
    QTRY_VERIFY(log->hasActiveFocus());
    QTRY_VERIFY(flickable->property("contentHeight").toReal() > scrollView->height());
    QVERIFY(frameColor() != focusColor);

    // The keyboard scrolls the log, and its frame shows that it has it.
    QCOMPARE(flickable->property("contentY").toReal(), 0.0);
    QTest::keyClick(diagnostics, Qt::Key_PageDown);
    QTRY_VERIFY(flickable->property("contentY").toReal() > 0);
    QVERIFY(log->hasActiveFocus());
    QTRY_COMPARE(hex(frameColor()), hex(focusColor));

    // A click in the log keeps it the keyboard's, at rest again.
    QTest::mouseClick(diagnostics, Qt::LeftButton, Qt::NoModifier, sceneRect(log).center().toPoint());
    QTRY_VERIFY(frameColor() != focusColor);
    QVERIFY(log->hasActiveFocus());
    QTest::keyClick(diagnostics, Qt::Key_Home);
    QTRY_COMPARE(flickable->property("contentY").toReal(), 0.0);
    QTRY_COMPARE(hex(frameColor()), hex(focusColor));
    QVERIFY(reject(dialog));
    QTRY_VERIFY(!diagnostics->isVisible());

    // Opened from the keyboard, as with Help's mnemonic, the log has the
    // keyboard but no mark at rest either (the frame showed as it opened).
    {
        QObject nobody;
        QKeyEvent press(QEvent::KeyPress, Qt::Key_D, Qt::NoModifier, QStringLiteral("d"));
        QCoreApplication::sendEvent(&nobody, &press);
    }
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QTRY_VERIFY(log->hasActiveFocus());
    QVERIFY(QTest::qWaitForWindowActive(diagnostics));
    QVERIFY(!log->property("visualFocus").toBool());
    QVERIFY(frameColor() != focusColor);
    // A key the log takes marks it.
    QTest::keyClick(diagnostics, Qt::Key_End);
    QTRY_COMPARE(hex(frameColor()), hex(focusColor));
    // So does Tab bringing the keyboard back to it, and leaving it unmarks
    // it.
    QQuickItem *reload = visibleNamed(diagnostics, QStringLiteral("diagnosticsReloadButton"));
    QVERIFY(reload != nullptr);
    reload->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(frameColor() != focusColor);
    log->forceActiveFocus(Qt::TabFocusReason);
    QTRY_COMPARE(hex(frameColor()), hex(focusColor));
    // A right press, for the log's menu, unmarks it as a left one does,
    // though the log keeps the focus it had: the mark stayed, and the next
    // key that brought the keyboard back showed it again.
    QTest::mousePress(diagnostics, Qt::RightButton, Qt::NoModifier, sceneRect(log).center().toPoint());
    QTRY_VERIFY(frameColor() != focusColor);
    QVERIFY(log->hasActiveFocus());
    QVERIFY(!log->property("visualFocus").toBool());
    QTest::mouseRelease(diagnostics, Qt::RightButton, Qt::NoModifier, sceneRect(log).center().toPoint());
    QTest::keyClick(QGuiApplication::focusWindow(), Qt::Key_Escape);
    QVERIFY(reject(dialog));
}

// Recent Issues has the keyboard where it shows it: opened with the pointer,
// it gave the newest action the keyboard for a popup's reason, which draws
// no focus ring, and Enter pressed that unmarked action. Opened from the
// status bar's button with the pointer, no control has the keyboard, Enter
// and Space press nothing, and Tab marks the first action. Opened from the
// button with the keyboard, the first action has it, with its ring, and
// Space presses it.
void UiDialogsTest::recentIssuesOpenWithTheirFocusShown() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    report(window, 2, 0, QStringLiteral("Fixtures"), QStringLiteral("Couldn’t read 2 files during the scan"));
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    QObject *preferences = object(window, QStringLiteral("preferencesDialog"));
    QQuickItem *button = nullptr;
    QTRY_VERIFY((button = visibleNamed(window, QStringLiteral("statusBarErrorsButton"))) != nullptr);
    const auto anyFocusShown = [&]() {
        QQuickItem *focused = window->activeFocusItem();
        return focused != nullptr && focused->property("visualFocus").toBool();
    };

    // With the pointer.
    click(window, button);
    QTRY_VERIFY(popup->property("opened").toBool());
    QQuickItem *content = visibleNamed(window, QStringLiteral("errorHistoryContent"));
    QVERIFY(content != nullptr);
    QTRY_COMPARE(window->activeFocusItem(), content);
    QVERIFY(!anyFocusShown());
    // Neither key that presses a button (Space, and Enter where the
    // platform's theme says so) presses one.
    QTest::keyClick(window, Qt::Key_Return);
    QTest::keyClick(window, Qt::Key_Space);
    QCoreApplication::processEvents();
    QVERIFY(popup->property("visible").toBool());
    QVERIFY(!preferences->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Tab);
    QQuickItem *action = visibleNamed(window, QStringLiteral("errorHistoryActionButton"));
    QVERIFY(action != nullptr);
    QTRY_VERIFY(action->hasActiveFocus());
    QVERIFY(action->property("visualFocus").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());

    // With the keyboard: Tab to the button, which presses it. (Space on
    // it is the window's Play/Pause shortcut today, so the test presses
    // it as its accessible action would, with the keyboard in use.)
    QVERIFY(tabTo(window, button, 80));
    QVERIFY(button->property("visualFocus").toBool());
    QVERIFY(QMetaObject::invokeMethod(button, "click"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QTRY_VERIFY((action = visibleNamed(window, QStringLiteral("errorHistoryActionButton"))) != nullptr);
    QTRY_VERIFY(action->hasActiveFocus());
    QVERIFY(action->property("visualFocus").toBool());
    QCOMPARE(action->property("text").toString(), QStringLiteral("Library Settings\u2026"));
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(preferences->property("opened").toBool());
    QCOMPARE(preferences->property("pageIndex").toInt(), kLibraryPage);
    QVERIFY(reject(preferences));
}

void UiDialogsTest::recentIssuesAreSeenWhenThePopupCloses() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *errors = object(window, QStringLiteral("errorController"));
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QCOMPARE(errors->property("unseenCount").toInt(), 1);
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    // The status bar's button opens it; a press outside closes it, also on
    // that button, which then does not open it again.
    QQuickItem *button = named(window, QStringLiteral("statusBarErrorsButton"));
    QVERIFY(button != nullptr && button->isVisible());
    click(window, button);
    QTRY_VERIFY(popup->property("opened").toBool());
    // New while it is open, and seen once it closes.
    QCOMPARE(errors->property("unseenCount").toInt(), 1);
    report(window, 1, 1, QString(), QStringLiteral("Another failure."));
    QTRY_COMPARE(itemsNamed(window->contentItem(), QStringLiteral("errorHistoryRow")).size(), 2);
    QCOMPARE(errors->property("unseenCount").toInt(), 2);
    click(window, button);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QCoreApplication::processEvents();
    QVERIFY(!popup->property("visible").toBool());
    QCOMPARE(errors->property("unseenCount").toInt(), 0);
    // Opened again, no title is semibold.
    QVERIFY(openIssues(window));
    QVERIFY(!visibleNamed(window, QStringLiteral("errorHistoryNewCount")));
    for (QQuickItem *heading : itemsNamed(window->contentItem(), QStringLiteral("errorHistoryHeading"))) {
        QCOMPARE(heading->property("font").value<QFont>().weight(), QFont::Normal);
    }
}

void UiDialogsTest::thePanesEndsEarlyLinkOpensItsIssue() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("queueRows", queueRowsOf({QStringLiteral("/music/a.flac"), kStaticPath})));
    QVERIFY(bridge->setProperty("queueLength", 2));
    // The backend's warning for a cut-off file, as the analysis reports it.
    QVERIFY(QMetaObject::invokeMethod(bridge, "bridgeError", Q_ARG(QString, kEndsEarly), Q_ARG(int, 1),
                                      Q_ARG(int, 0), Q_ARG(QString, kStaticPath), Q_ARG(QString, QString()),
                                      Q_ARG(bool, false)));
    // The pane's message after the cut, and its way to Recent Issues.
    QVERIFY(bridge->setProperty("currentTrackPath", kStaticPath));
    QVERIFY(bridge->setProperty("playbackState", QStringLiteral("Playing")));
    QVERIFY(bridge->setProperty("waveformCoverageSeconds", 242.6));
    QVERIFY(bridge->setProperty("waveformEndsEarly", true));
    QQuickItem *layer = window->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QVERIFY(layer != nullptr);
    QVERIFY(layer->setProperty("markerX", 200.0));
    QQuickItem *text = nullptr;
    QTRY_VERIFY((text = visibleNamed(window, QStringLiteral("plotEndsEarlyText"))) != nullptr);
    QCOMPARE(text->property("text").toString(), QStringLiteral("The file ends at 4:02."));
    QQuickItem *link = visibleNamed(window, QStringLiteral("plotEndsEarlyLink"));
    QVERIFY(link != nullptr);
    link->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(window, Qt::Key_Return);
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QList<QQuickItem *> rows;
    QTRY_COMPARE((rows = itemsNamed(window->contentItem(), QStringLiteral("errorHistoryRow"))).size(), 1);
    // The spec's title and description, with the time the pane gives in it.
    QCOMPARE(itemsNamed(rows[0], QStringLiteral("errorHistoryHeading")).at(0)->property("text").toString(),
             QStringLiteral("04 - Static.flac ends early"));
    QCOMPARE(itemsNamed(rows[0], QStringLiteral("errorHistoryMessage")).at(0)->property("text").toString(),
             QStringLiteral("The last FLAC frame is cut off, so playback stops at 4:02."));
    // A warning: the triangle in the text colour, as the status bar's.
    QCOMPARE(hex(itemsNamed(rows[0], QStringLiteral("errorHistoryGlyph")).at(0)->property("color").value<QColor>()),
             hex(tokenOf(window, "text")));
    // One action.
    QList<QQuickItem *> actions;
    for (QQuickItem *action : itemsNamed(rows[0], QStringLiteral("errorHistoryActionButton"))) {
        if (action->isVisible()) {
            actions.push_back(action);
        }
    }
    QCOMPARE(actions.size(), 1);
    QCOMPARE(actions.first()->property("text").toString(), QStringLiteral("Show in Queue"));
}

void UiDialogsTest::recentIssuesFollowAQueueReplacedWithOneOfTheSameLength() {
    // The bridge's own rows, whose count stays the same when another queue
    // of one track replaces this one.
    QueueRowsModel model;
    const auto rowOf = [](const QString &path) {
        QueueRowData row;
        row.title = QFileInfo(path).completeBaseName();
        row.path = path;
        row.lengthText = QStringLiteral("4:18");
        return row;
    };
    QVERIFY(model.setRows({rowOf(kStaticPath)}));
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("queueRows", QVariant::fromValue<QObject *>(&model)));
    QVERIFY(bridge->setProperty("queueLength", 1));
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QVERIFY(openIssues(window));
    QQuickItem *action = nullptr;
    QTRY_VERIFY((action = visibleNamed(window, QStringLiteral("errorHistoryActionButton"))) != nullptr);
    QCOMPARE(action->property("text").toString(), QStringLiteral("Show in Queue"));

    // Replaced from outside while the popup is open: the action follows.
    QVERIFY(model.setRows({rowOf(QStringLiteral("/music/other.flac"))}));
    QTRY_COMPARE(action->property("text").toString(), QStringLiteral("Show in Library"));
    // And back again, by an edit of the row.
    QVERIFY(model.updateRow(0, rowOf(kStaticPath)));
    QTRY_COMPARE(action->property("text").toString(), QStringLiteral("Show in Queue"));

    // The file leaves the queue at the very moment of the click: the action
    // does nothing it cannot, and the popup stays with the one that fits.
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    const QSignalBlocker quiet(&model);
    QVERIFY(model.setRows({rowOf(QStringLiteral("/music/other.flac"))}));
    QCOMPARE(action->property("text").toString(), QStringLiteral("Show in Queue"));
    QVERIFY(emitClicked(action));
    QCoreApplication::processEvents();
    QVERIFY(popup->property("visible").toBool());
    QCOMPARE(action->property("text").toString(), QStringLiteral("Show in Library"));
    QCOMPARE(evaluate(object(window, QStringLiteral("queueController")), QStringLiteral("selectedIndices")).toList(),
             QVariantList{});
}

void UiDialogsTest::theQueuesPathIndexFollowsEveryEdit() {
    const auto rowOf = [](const QString &path) {
        QueueRowData row;
        row.path = path;
        return row;
    };
    const QString a = QStringLiteral("/music/a.flac");
    const QString b = QStringLiteral("/music/b.flac");
    const QString c = QStringLiteral("/music/c.flac");
    QueueRowsModel model;
    QVERIFY(!model.containsPath(a));
    QVERIFY(model.setRows({rowOf(a), rowOf(b), rowOf(a)}));
    QVERIFY(model.containsPath(a) && model.containsPath(b) && !model.containsPath(c));
    // A path twice: removing one of its rows keeps it.
    QVERIFY(model.removeRowsAt(0, 1));
    QVERIFY(model.containsPath(a));
    QVERIFY(model.removeRowsAt(1, 1));
    QVERIFY(!model.containsPath(a));
    QVERIFY(model.insertRowsAt(1, {rowOf(c), rowOf(a)}));
    QVERIFY(model.containsPath(a) && model.containsPath(c));
    // Moves change nothing; an edited row's path moves with it.
    QVERIFY(model.moveRow(0, 2));
    QVERIFY(model.moveRows(0, 2, 1));
    QVERIFY(model.containsPath(a) && model.containsPath(b) && model.containsPath(c));
    for (int i = 0; i < model.rowCount(); ++i) {
        if (model.rowAt(i)->path == b) {
            QVERIFY(model.updateRow(i, rowOf(QStringLiteral("/music/d.flac"))));
        }
    }
    QVERIFY(!model.containsPath(b));
    QVERIFY(model.containsPath(QStringLiteral("/music/d.flac")));
    // Cleared, as a new empty queue or by removing every row.
    QVERIFY(model.removeRowsAt(0, model.rowCount()));
    QVERIFY(!model.containsPath(a) && !model.containsPath(c));
    QVERIFY(model.setRows({rowOf(a)}));
    QVERIFY(model.setRows({}));
    QVERIFY(!model.containsPath(a));
}

void UiDialogsTest::recentIssuesLookUpALargeQueueAtTheSameCost() {
    const auto rowsOf = [](int first, int count) {
        QVector<QueueRowData> rows;
        rows.reserve(count);
        for (int i = first; i < first + count; ++i) {
            QueueRowData row;
            row.path = QStringLiteral("/music/%1.flac").arg(i);
            row.title = QStringLiteral("Track %1").arg(i);
            rows.push_back(std::move(row));
        }
        return rows;
    };
    QueueRowsModel model;
    QVERIFY(model.setRows(rowsOf(0, 100)));
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("queueRows", QVariant::fromValue<QObject *>(&model)));
    QVERIFY(bridge->setProperty("queueLength", model.rowCount()));
    // As many issues as the history keeps, about files past the end of the
    // queue, the worst case for a scan.
    QObject *errors = object(window, QStringLiteral("errorController"));
    const int limit = errors->property("historyLimit").toInt();
    for (int i = 0; i < limit; ++i) {
        report(window, 1, 1, QStringLiteral("/music/%1.flac").arg(20000 + i), QStringLiteral("Couldn't play it."));
    }
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    QVERIFY(QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());
    // The best of a few refreshes, so that a busy machine does not decide.
    const auto refreshTime = [&]() {
        qint64 best = std::numeric_limits<qint64>::max();
        for (int run = 0; run < 5; ++run) {
            QElapsedTimer timer;
            timer.start();
            for (int repeat = 0; repeat < 20; ++repeat) {
                QMetaObject::invokeMethod(popup, "refreshQueuedSubjects");
            }
            best = std::min(best, timer.nsecsElapsed());
        }
        return best;
    };
    const qint64 small = refreshTime();
    QVERIFY(evaluate(popup, QStringLiteral("Object.keys(queuedSubjects).length")).toInt() == 0);

    // 10,000 rows, then a bulk insert while the popup is open that brings in
    // the issues' files.
    QVERIFY(model.setRows(rowsOf(0, 10000)));
    QVERIFY(bridge->setProperty("queueLength", model.rowCount()));
    QVERIFY(model.insertRowsAt(5000, rowsOf(20000, limit)));
    QVERIFY(bridge->setProperty("queueLength", model.rowCount()));
    QTRY_COMPARE(evaluate(popup, QStringLiteral("Object.keys(queuedSubjects).length")).toInt(), limit);
    QList<QQuickItem *> actions;
    QTRY_VERIFY((actions = itemsNamed(window->contentItem(), QStringLiteral("errorHistoryActionButton"))).size()
                == limit);
    for (QQuickItem *action : actions) {
        QCOMPARE(action->property("text").toString(), QStringLiteral("Show in Queue"));
    }
    const qint64 large = refreshTime();
    // A scan of the queue for each issue would take about a hundred times
    // as long as with 100 rows; the index takes about the same time.
    QVERIFY2(large < small * 10 + 2'000'000,
             qPrintable(QStringLiteral("%1 ns with 100 rows, %2 ns with %3 rows")
                            .arg(small).arg(large).arg(model.rowCount())));
    // And they leave again, half of them.
    QVERIFY(model.removeRowsAt(5000, limit / 2));
    QTRY_COMPARE(evaluate(popup, QStringLiteral("Object.keys(queuedSubjects).length")).toInt(), limit - limit / 2);
}

// Edit Tags closes, and reloads, while its table is still making the rows
// below the view: at 24 pt the rows are tall enough that some are left to
// the view's cache, which makes them in the background. Emptying the table
// under the view had Qt cancel a row the table no longer held, with a
// warning (#749). The test holds those rows half made rather than racing
// the machine to look while they are (#864). Opened again, the table shows
// its rows.
void UiDialogsTest::editTagsClosesAndReloadsWhileItsRowsAreStillBeingMade() {
    QTest::failOnWarning(QRegularExpression(QStringLiteral("DelegateModel::cancel")));
    const ScopedNotoSans font(24);
    DialogsWindow main(1000, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QVERIFY(dialog != nullptr);
    {
        HeldIncubation incubation(main.engine);
        QCOMPARE(incubation.incubatingObjectCount(), 0);
        for (const bool reload : {false, true}) {
            QQuickWindow *tags = openTagEditor(main, tagRows(40));
            QVERIFY(tags != nullptr);
            // The rows past the view are being made as it scrolls down (the
            // window lays its rows out before it shows, for its height),
            // and again once a reload has the files again.
            QObject *table = object(main.window, QStringLiteral("tagEditorTable"));
            QVERIFY(table != nullptr);
            QVERIFY(table->setProperty("contentY", table->property("contentY").toReal()
                                                         + 3 * paletteOf(main.window)->property("rowHeight").toReal()));
            QTRY_VERIFY(incubation.incubatingObjectCount() > 0);
            if (reload) {
                main.editor.reload();
                // Loading, the view has let go of the rows it was making.
                QCOMPARE(incubation.incubatingObjectCount(), 0);
                QTRY_VERIFY(!main.editor.loading());
                QTRY_VERIFY(incubation.incubatingObjectCount() > 0);
                // Reloaded, the table has its rows, the first selected.
                QCOMPARE(object(main.window, QStringLiteral("tagEditorTable"))->property("count").toInt(), 40);
                QCOMPARE(main.editor.selectedRows(), QVariantList{0});
                QCOMPARE(object(main.window, QStringLiteral("tagEditorTable"))->property("currentIndex").toInt(), 0);
            }
            main.editor.close();
            // Closing, too, the view lets go of them.
            QCOMPARE(incubation.incubatingObjectCount(), 0);
            QTRY_VERIFY(!dialog->property("visible").toBool());
        }
        QVERIFY(incubation.finish());
    }
    QVERIFY(openTagEditor(main, tagRows(40)) != nullptr);
    QTRY_VERIFY(visibleNamed(windowOf(dialog), QStringLiteral("tagEditorCell_title")) != nullptr);
    QTRY_COMPARE(object(main.window, QStringLiteral("tagEditorTable"))->property("count").toInt(), 40);
    QVERIFY(closeTagEditor(main));
}

// Edit Tags at the default font, opened again for each check: its table's
// header, its tools, a field whose files differ, and an edit's marks and
// reverts.
void UiDialogsTest::editTagsShowsItsFilesAndEdits() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkEditTagsTableHeaderUsesTheQueuesHeaderStyle(main); },
               [&] { checkEditTagsToolsMenuHoldsTheToolsAndCaseChanges(main); },
               [&] { checkEditTagsMultipleValuesPlaceholderReads(main); },
               [&] { checkEditTagsMarksAChangedFieldAndColumnAndReverts(main); },
               [&] { checkEditTagsColumnRevertIsClickedOnceTheHeaderIsLaidOut(main); }});
}

// A changed field's label turns semibold with a Revert, and so does its
// column's header; the field's Revert reverts the selected rows, the
// column's every row.
void UiDialogsTest::checkEditTagsMarksAChangedFieldAndColumnAndReverts(DialogsWindow &main) {
    QQuickWindow *window = main.window;
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRows(8));
    QVERIFY(tags != nullptr);
    editor.selectAllRows();
    QQuickItem *label = nullptr;
    QTRY_VERIFY((label = visibleNamed(tags, QStringLiteral("tagEditorLabel_genre"))) != nullptr);
    QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_genre"));
    QQuickItem *revert = named(tags, QStringLiteral("tagEditorRevert_genre"));
    QQuickItem *column = named(tags, QStringLiteral("tagEditorColumn_genre"));
    QVERIFY(field != nullptr && revert != nullptr && column != nullptr);
    QQuickItem *columnLabel = itemsNamed(column, QStringLiteral("tagEditorColumnLabel")).at(0);
    QQuickItem *columnRevert = named(tags, QStringLiteral("tagEditorColumnRevert_genre"));
    QCOMPARE(label->property("text").toString(), QStringLiteral("Genre:"));
    // A form's label is in sentence case; its field's name keeps title
    // case, as a column's header.
    QQuickItem *albumArtist = visibleNamed(tags, QStringLiteral("tagEditorLabel_albumArtist"));
    QVERIFY(albumArtist != nullptr);
    QCOMPARE(albumArtist->property("text").toString(), QStringLiteral("Album artist:"));
    QCOMPARE(evaluate(visibleNamed(tags, QStringLiteral("tagEditorField_albumArtist")),
                      QStringLiteral("Accessible.name")).toString(),
             QStringLiteral("Album Artist"));
    QCOMPARE(label->property("font").value<QFont>().weight(), QFont::Normal);
    QVERIFY(!revert->isVisible());
    QCOMPARE(columnLabel->property("font").value<QFont>().weight(), QFont::Normal);
    QVERIFY(!columnRevert->isVisible());

    // Typed and committed, the field's label turns semibold with a revert
    // button, and so does the column's header; the cells stay regular and
    // untinted.
    field->forceActiveFocus();
    QTest::keyClick(tags, Qt::Key_A, Qt::ControlModifier);
    for (const char letter : QByteArrayLiteral("Ambient")) {
        QTest::keyClick(tags, letter);
    }
    QTest::keyClick(tags, Qt::Key_Tab);
    QTRY_COMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("genre")), QStringLiteral("Ambient"));
    QTRY_COMPARE(label->property("font").value<QFont>().weight(), QFont::DemiBold);
    QVERIFY(revert->isVisible());
    auto *revertTip = revert->findChild<QObject *>(QStringLiteral("tagEditorRevertToolTip"));
    QVERIFY(revertTip != nullptr);
    // The value it reverts to in quotes, as the dialogs quote a name.
    QTRY_COMPARE(revertTip->property("text").toString(), QStringLiteral("Revert to \u201cClassical\u201d"));
    QCOMPARE(columnLabel->property("font").value<QFont>().weight(), QFont::DemiBold);
    QCOMPARE(hex(columnLabel->property("color").value<QColor>()), hex(tokenOf(window, "text")));
    QVERIFY(columnRevert->isVisible());
    QQuickItem *status = visibleNamed(tags, QStringLiteral("tagEditorStatusLabel"));
    QTRY_COMPARE(status->property("text").toString(),
                 QStringLiteral("8 files selected. Genre changed from Classical."));
    editor.setSelectedRows({});
    const QList<QQuickItem *> rows = itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"));
    QVERIFY(!rows.isEmpty());
    for (QQuickItem *row : rows) {
        QQuickItem *tint = itemsNamed(row, QStringLiteral("rowBackgroundTint")).at(0);
        QVERIFY(!tint->isVisible() || row->property("selected").toBool());
    }

    // Only some rows selected: the field reverts those, the column every row.
    editor.setSelectedRows({0, 1});
    QString failure;
    QVERIFY2(clickButtonWhenReachable(tags, revert, &failure), qPrintable(failure));
    // A click reverts at once.
    QCOMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("genre")), QStringLiteral("Classical"));
    QCOMPARE(editor.m_tableModel.fieldValue(1, QStringLiteral("genre")), QStringLiteral("Classical"));
    QCOMPARE(editor.m_tableModel.fieldValue(2, QStringLiteral("genre")), QStringLiteral("Ambient"));
    QTRY_VERIFY(!revert->isVisible());
    QCOMPARE(field->property("text").toString(), QStringLiteral("Classical"));
    QVERIFY(columnRevert->isVisible());
    QVERIFY(editor.dirty());
    QVERIFY2(clickButtonWhenReachable(tags, columnRevert, &failure), qPrintable(failure));
    QCOMPARE(editor.m_tableModel.fieldValue(7, QStringLiteral("genre")), QStringLiteral("Classical"));
    QTRY_VERIFY(!columnRevert->isVisible());
    QCOMPARE(columnLabel->property("font").value<QFont>().weight(), QFont::Normal);
    QVERIFY(!editor.dirty());
    QVERIFY(closeTagEditor(main));
}

// The column's Revert shows as soon as an edit changes the column, but its
// header row takes it back only when it is next laid out: a click before
// that went to the column's label (#516).
void UiDialogsTest::checkEditTagsColumnRevertIsClickedOnceTheHeaderIsLaidOut(DialogsWindow &main) {
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRows(8));
    QVERIFY(tags != nullptr);
    QQuickItem *columnRevert = named(tags, QStringLiteral("tagEditorColumnRevert_genre"));
    QVERIFY(columnRevert != nullptr);
    QTRY_VERIFY(!layoutPending(columnRevert));
    QVERIFY(!columnRevert->isVisible());
    // Named for its field, as the others, rather than by its header's
    // glyph ("Revert # in Every File").
    QQuickItem *trackRevert = named(tags, QStringLiteral("tagEditorColumnRevert_trackNo"));
    QVERIFY(trackRevert != nullptr);
    QCOMPARE(trackRevert->property("text").toString(), QStringLiteral("Revert Track in Every File"));
    QCOMPARE(columnRevert->property("text").toString(), QStringLiteral("Revert Genre in Every File"));

    // Changed with no event processed since: shown, but not yet laid out.
    editor.applyBulkFieldToRows({0, 1, 2, 3, 4, 5, 6, 7}, QStringLiteral("genre"), QStringLiteral("Ambient"));
    QVERIFY(columnRevert->isVisible());
    QVERIFY2(layoutPending(columnRevert), "the header row was laid out before the test could click");
    QString failure;
    QVERIFY2(clickButtonWhenReachable(tags, columnRevert, &failure), qPrintable(failure));
    for (int row = 0; row < 8; ++row) {
        QCOMPARE(editor.m_tableModel.fieldValue(row, QStringLiteral("genre")), QStringLiteral("Classical"));
    }
    QTRY_VERIFY(!columnRevert->isVisible());
    QVERIFY(!editor.dirty());
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::checkEditTagsTableHeaderUsesTheQueuesHeaderStyle(DialogsWindow &main) {
    QQuickWindow *window = main.window;
    QQuickWindow *tags = openTagEditor(main, tagRows(3));
    QVERIFY(tags != nullptr);
    QQuickItem *queueLabel = named(window, QStringLiteral("queueHeader_artist"));
    QVERIFY(queueLabel != nullptr);
    QQuickItem *header = nullptr;
    QTRY_VERIFY((header = visibleNamed(tags, QStringLiteral("tagEditorTableHeader"))) != nullptr);
    QCOMPARE(header->height(), paletteOf(window)->property("rowHeight").toReal());
    const QList<QQuickItem *> labels = itemsNamed(header, QStringLiteral("tagEditorColumnLabel"));
    QCOMPARE(labels.size(), 11);
    const QFont queueFont = queueLabel->property("font").value<QFont>();
    for (QQuickItem *label : labels) {
        const QFont font = label->property("font").value<QFont>();
        QCOMPARE(font.pointSizeF(), queueFont.pointSizeF());
        QCOMPARE(font.weight(), queueFont.weight());
        QCOMPARE(hex(label->property("color").value<QColor>()), hex(queueLabel->property("color").value<QColor>()));
    }
    QCOMPARE(labels.at(0)->property("text").toString(), QStringLiteral("Track"));
    QCOMPARE(labels.at(1)->property("text").toString(), QStringLiteral("File Name"));
    QCOMPARE(labels.at(2)->property("text").toString(), QStringLiteral("Title"));
    // The last column shown takes the room that is left, so nothing is cut
    // off: Folder, while no row has a status for Status to show.
    QQuickItem *table = named(tags, QStringLiteral("tagEditorTable"));
    QQuickItem *last = named(tags, QStringLiteral("tagEditorColumn_directory"));
    QVERIFY(sceneRect(last).right() >= sceneRect(table).right() - 8.5 - 0.5
            || table->property("contentWidth").toReal() > table->width());
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::checkEditTagsToolsMenuHoldsTheToolsAndCaseChanges(DialogsWindow &main) {
    QQuickWindow *window = main.window;
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRows(2));
    QVERIFY(tags != nullptr);
    editor.selectAllRows();
    editor.applyBulkField(QStringLiteral("title"), QStringLiteral("the long way home"));
    QQuickItem *tools = visibleNamed(tags, QStringLiteral("tagEditorToolsButton"));
    QQuickItem *reload = visibleNamed(tags, QStringLiteral("tagEditorReloadButton"));
    QQuickItem *save = visibleNamed(tags, QStringLiteral("tagEditorSaveButton"));
    QQuickItem *cancel = visibleNamed(tags, QStringLiteral("tagEditorCancelButton"));
    QVERIFY(tools != nullptr && reload != nullptr && save != nullptr && cancel != nullptr);
    // Tools and Reload on the left; Save, then Cancel, on the right.
    QVERIFY(sceneRect(tools).right() < sceneRect(reload).left());
    QVERIFY(sceneRect(reload).right() < sceneRect(save).left());
    QVERIFY(sceneRect(save).right() < sceneRect(cancel).left());
    QVERIFY(evaluate(save, QStringLiteral("Accessible.defaultButton")).toBool());
    click(tags, tools);
    QObject *menu = object(window, QStringLiteral("tagEditorToolsMenu"));
    QTRY_VERIFY(menu->property("opened").toBool());
    QVERIFY(emitClicked(object(window, QStringLiteral("tagEditorTitleCase_title"))));
    QTRY_COMPARE(editor.m_tableModel.fieldValue(0, QStringLiteral("title")), QStringLiteral("The Long Way Home"));
    QTRY_VERIFY(visibleNamed(tags, QStringLiteral("tagEditorField_title"))->property("text").toString()
                == QStringLiteral("The Long Way Home"));
    menu->setProperty("visible", false);
    QVERIFY(closeTagEditor(main));
}

// Edit Tags is a window of its own, as Configure and About (#480): KWin's
// title bar and no title or close button of its own, above the main window,
// which it blocks, resizable, and keeping its size. With a few files it is
// no taller than its fields, with room for a dozen rows. Its table has the
// keys as it opens. Escape and the title bar's close button ask about
// unsaved edits first, as Cancel does (#559), and the question opens over
// it.
void UiDialogsTest::editTagsIsAWindowOfItsOwnThatAsksBeforeClosing() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    TagEditorController &editor = main.editor;
    auto *overlay = qvariant_cast<QQuickItem *>(window->property("overlayHost"));
    QVERIFY(overlay != nullptr);
    QObject *dialog = object(window, QStringLiteral("tagEditorDialog"));
    QObject *confirm = object(window, QStringLiteral("tagEditorCloseConfirmDialog"));
    QVERIFY(dialog != nullptr && confirm != nullptr);
    QQuickWindow *tags = windowOf(dialog);
    QVERIFY(tags != nullptr);
    QVERIFY(!tags->isVisible());
    QVERIFY(openTagEditor(main, tagRows(4)) != nullptr);

    QVERIFY(tags->isTopLevel());
    QCOMPARE(tags->transientParent(), window);
    QCOMPARE(tags->modality(), Qt::ApplicationModal);
    QCOMPARE(tags->flags() & Qt::WindowType_Mask, Qt::Dialog);
    QCOMPARE(tags->title(), QStringLiteral("Edit Tags"));
    QVERIFY2(textsHolding(tags->contentItem(), tags->title()).isEmpty(),
             qPrintable(textsHolding(tags->contentItem(), tags->title()).join(QLatin1Char('\n'))));
    for (const QString &name : {QStringLiteral("dialogHeaderTitle"), QStringLiteral("dialogHeaderCloseButton"),
                                QStringLiteral("tagEditorCloseButton")}) {
        QVERIFY2(itemsNamed(tags->contentItem(), name).isEmpty(), qPrintable(name));
    }
    for (QQuickItem *item : overlay->childItems()) {
        QVERIFY2(!item->isVisible() || item->width() * item->height() == 0, qPrintable(describe(item)));
    }
    QCOMPARE(tags->width(), qMax(tags->minimumWidth(), qCeil(dialog->property("defaultWidth").toReal())));
    QCOMPARE(tags->height(), qMax(tags->minimumHeight(), qCeil(dialog->property("defaultHeight").toReal())));
    QVERIFY(tags->maximumWidth() > tags->minimumWidth() && tags->maximumHeight() > tags->minimumHeight());
    // No taller than the fields need, or a dozen rows: the table shows its
    // four files and some room, not a screenful of nothing.
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QQuickItem *fields = visibleNamed(tags, QStringLiteral("tagEditorFields"));
    QVERIFY(table != nullptr && fields != nullptr);
    const qreal rowHeight = paletteOf(window)->property("rowHeight").toReal();
    QTRY_VERIFY(!layoutPending(table));
    QVERIFY2(table->height() >= 5 * rowHeight, qPrintable(describeItem(table)));
    QVERIFY2(table->height() <= qMax(fields->property("contentHeight").toReal(), 14 * rowHeight) + rowHeight,
             qPrintable(QStringLiteral("%1, fields %2").arg(describeItem(table))
                            .arg(fields->property("contentHeight").toReal())));
    QTRY_VERIFY(table->hasActiveFocus());

    // Without edits, Escape closes it, and the main window has the keyboard.
    QTest::keyClick(tags, Qt::Key_Escape);
    QTRY_VERIFY(!tags->isVisible());
    QVERIFY(!editor.isOpen());
    QVERIFY(QTest::qWaitForWindowActive(window));

    // The size the user gives it stays when it opens again.
    QVERIFY(openTagEditor(main, tagRows(4)) != nullptr);
    const QSize resized(tags->width() + 120, tags->height() + 60);
    tags->resize(resized);
    QTRY_COMPARE(tags->size(), resized);
    editor.selectAllRows();
    editor.applyBulkField(QStringLiteral("title"), QStringLiteral("Edited"));
    QVERIFY(editor.dirty());

    // With edits, the title bar's close button asks first, over the editor's
    // window; Keep Editing keeps it.
    tags->close();
    QVERIFY(waitForDialogWindow(confirm));
    QVERIFY(tags->isVisible());
    QCOMPARE(windowOf(confirm)->transientParent(), tags);
    click(windowOf(confirm), visibleNamed(windowOf(confirm), QStringLiteral("tagEditorCloseConfirmKeepEditingButton")));
    QTRY_VERIFY(!confirm->property("visible").toBool());
    QVERIFY(tags->isVisible());
    QVERIFY(editor.dirty());
    // Escape asks too; Discard closes the tag editor, as the question
    // says, and the body says only what it loses ("Save writes the current
    // edits." read the button out again), before quitting too.
    QVERIFY(QTest::qWaitForWindowActive(tags));
    QTest::keyClick(tags, Qt::Key_Escape);
    QVERIFY(waitForDialogWindow(confirm));
    QQuickItem *lost = visibleNamed(windowOf(confirm), QStringLiteral("tagEditorCloseConfirmDetails"));
    QVERIFY(lost != nullptr);
    QCOMPARE(lost->property("text").toString(), QStringLiteral("Discarded changes can’t be recovered."));
    const QVariant purpose = confirm->property("purpose");
    confirm->setProperty("purpose", QStringLiteral("quit"));
    QCOMPARE(lost->property("text").toString(), QStringLiteral("Discarded changes can’t be recovered."));
    confirm->setProperty("purpose", QStringLiteral("reload"));
    QCOMPARE(lost->property("text").toString(), QStringLiteral("Discarded changes can’t be recovered."));
    confirm->setProperty("purpose", purpose);
    click(windowOf(confirm), visibleNamed(windowOf(confirm), QStringLiteral("tagEditorCloseConfirmDiscardButton")));
    QTRY_VERIFY(!tags->isVisible());
    QVERIFY(!editor.isOpen());

    QVERIFY(openTagEditor(main, tagRows(4)) != nullptr);
    QCOMPARE(tags->size(), resized);
    QVERIFY(closeTagEditor(main));
}

// The table's columns at the default font, or a smaller one: the window opens
// wide enough for every column beside the fields, none stretched: the tags at
// what their values need, Title with room for two lines, File Name and Folder
// at their widths or their values whole (at every column's own width it
// opened 1683 px wide from a 1600 px window, Artist and Album half empty), the
// numbers and Format as narrow as their headers and values allow: # about
// 36 px, Year 52, Disc 40 and Format 56, from a main window wide enough. In a
// 1600 px screen,
// File Name and Folder give way first, and Title, Artist and Album keep 160 px
// or more. Status takes no room while no row has a status.
void UiDialogsTest::editTagsColumnsFitTheDefaultWindowAndFollowTheFont() {
    // The default 10 pt font, which the reviews see.
    const ScopedApplicationFont font(10);
    DialogsWindow main(1920, 1200);
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QCOMPARE(paletteOf(window)->property("basePointSize").toReal(), 10.0);
    QObject *dialog = object(window, QStringLiteral("tagEditorDialog"));
    QVERIFY(openTagEditor(main, tagRowsOfAnAlbum(4)) != nullptr);
    QQuickWindow *tags = windowOf(dialog);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPending(table));
    const auto columnWidth = [tags](const QString &key) {
        QQuickItem *column = named(tags, QStringLiteral("tagEditorColumn_") + key);
        return column != nullptr ? column->width() : -1.0;
    };
    const QStringList keys{QStringLiteral("trackNo"), QStringLiteral("title"), QStringLiteral("artist"),
                           QStringLiteral("album"), QStringLiteral("genre"), QStringLiteral("year"),
                           QStringLiteral("discNo"), QStringLiteral("fileName"), QStringLiteral("formatKind"),
                           QStringLiteral("directory")};
    const auto describeColumns = [&]() {
        QStringList all;
        for (const QString &key : keys) {
            all << QStringLiteral("%1 %2").arg(key).arg(columnWidth(key));
        }
        return QStringLiteral("%1 in %2, content %3, window %4").arg(all.join(QStringLiteral(", ")), describeItem(table))
            .arg(table->property("contentWidth").toReal()).arg(tags->width());
    };
    // The numbers and Format: about the widths the reviews asked for, or
    // a few pixels wider for their headers, whole, and their widest values,
    // a track's or disc's with its total, with the cells' 8 px padding; a
    // field's also for its header's Revert, whose room is always there, and
    // in # after the digits too.
    const QFont valueFont = paletteOf(window)->property("baseFont").value<QFont>();
    const QList<std::tuple<QString, QString, qreal>> narrow{
        {QStringLiteral("trackNo"), QStringLiteral("00/00"), 40}, {QStringLiteral("year"), QStringLiteral("0000"), 52},
        {QStringLiteral("discNo"), QStringLiteral("0/00"), 40}, {QStringLiteral("formatKind"), QStringLiteral("FLAC"), 56}};
    for (const auto &[key, sample, width] : narrow) {
        const QString at = key + QStringLiteral(": ") + describeColumns();
        QQuickItem *label = itemsNamed(named(tags, QStringLiteral("tagEditorColumn_") + key),
                                       QStringLiteral("tagEditorColumnLabel")).at(0);
        const qreal header = label->implicitWidth()
            + (key == QStringLiteral("trackNo") ? dialog->property("numberLeadingRoom").toReal() : 8)
            + (key == QStringLiteral("formatKind") ? 8 : dialog->property("columnRevertRoom").toReal());
        // Track's numbers have the marks' room before them, and 4 px clear
        // of it.
        const bool track = key == QStringLiteral("trackNo");
        const qreal before = track ? dialog->property("numberLeadingRoom").toReal() + 1 + 4 : 8;
        const qreal after = track ? dialog->property("columnRevertRoom").toReal() : 8;
        const qreal value = QFontMetricsF(valueFont).horizontalAdvance(sample) + before + after;
        QVERIFY2(columnWidth(key) >= width && columnWidth(key) <= std::max({width, header, value}) + 4, qPrintable(at));
        QVERIFY2(!label->property("truncated").toBool(), qPrintable(at));
        QVERIFY2(value <= columnWidth(key), qPrintable(at));
    }
    // On a large screen, Title with room for two lines of a long title,
    // File Name and Folder at their widths at least, Artist, Album and
    // Genre at what their values need, and no sideways scrolling.
    const QList<std::pair<QString, qreal>> widths{
        {QStringLiteral("title"), 190}, {QStringLiteral("artist"), 170}, {QStringLiteral("album"), 170},
        {QStringLiteral("genre"), 100}, {QStringLiteral("fileName"), 220}, {QStringLiteral("directory"), 156}};
    const QList<std::pair<QString, qreal>> least{
        {QStringLiteral("title"), 240}, {QStringLiteral("artist"), 100}, {QStringLiteral("album"), 100},
        {QStringLiteral("genre"), 70}, {QStringLiteral("fileName"), 220}, {QStringLiteral("directory"), 100}};
    for (const auto &[key, width] : least) {
        QVERIFY2(columnWidth(key) >= width, qPrintable(key + QStringLiteral(": ") + describeColumns()));
    }
    QHash<QString, qreal> fitted;
    for (const QString &key : {QStringLiteral("artist"), QStringLiteral("album"), QStringLiteral("genre")}) {
        fitted.insert(key, columnWidth(key));
        QVERIFY2(columnWidth(key) < widths.at(keys.indexOf(key) - 1).second,
                 qPrintable(key + QStringLiteral(": ") + describeColumns()));
    }
    QVERIFY2(table->property("contentWidth").toReal() <= table->width() + 0.5, qPrintable(describeColumns()));
    // The window is as wide as what it holds and no wider: its padding, the
    // fields, the gap, the table's frame and insets, its columns, none
    // stretched past its width or its values, and the scroll bar's lane,
    // which File Name and Folder share while the rows don't scroll.
    QQuickItem *fields = visibleNamed(tags, QStringLiteral("tagEditorFields"));
    QVERIFY(fields != nullptr);
    qreal held = 2 * dialog->property("contentPadding").toReal() + fields->width()
        + dialog->property("contentSpacing").toReal() + 2 + 2 * 8;
    for (const QString &key : keys) {
        held += columnWidth(key);
    }
    QVERIFY2(qAbs(tags->width() - held) <= 1, qPrintable(QStringLiteral("holds %1: ").arg(held) + describeColumns()));
    const qreal folderValue = QFontMetricsF(valueFont).horizontalAdvance(QStringLiteral("2004 - Quiet Rooms"));
    QVERIFY2(columnWidth(QStringLiteral("directory")) <= std::max(100.0, std::ceil(folderValue) + 2 + 16) + 18,
             qPrintable(describeColumns()));
    QVERIFY2(columnWidth(QStringLiteral("fileName")) <= 220 + 18, qPrintable(describeColumns()));
    // Within a 1600 px window's width, or less than 2 grid units past it,
    // which a window that wide opens it at (editTagsOpensAtTheSizeOfItsBatch).
    QVERIFY2(tags->width() < 1600 + 2 * evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal(),
             qPrintable(describeColumns()));
    QCOMPARE(qreal(tags->width()), dialog->property("fittedWidth").toReal());
    // "of" is the form's small spacing, 4 px, from the field on either side
    // of it, the number as far from its label as the other fields are from
    // theirs, and the total ends where they do.
    const qreal smallSpacing = evaluate(dialog, QStringLiteral("Kirigami.Units.smallSpacing")).toReal();
    for (const auto &[number, total] : {std::pair{QStringLiteral("trackNo"), QStringLiteral("totalTracks")},
                                        std::pair{QStringLiteral("discNo"), QStringLiteral("totalDiscs")}}) {
        QQuickItem *of = visibleNamed(tags, QStringLiteral("tagEditorOf_") + number);
        QQuickItem *numberField = visibleNamed(tags, QStringLiteral("tagEditorField_") + number);
        QQuickItem *totalField = visibleNamed(tags, QStringLiteral("tagEditorField_") + total);
        QQuickItem *titleField = visibleNamed(tags, QStringLiteral("tagEditorField_title"));
        QVERIFY2(of && numberField && totalField && titleField, qPrintable(number));
        QCOMPARE(sceneRect(of).left() - sceneRect(numberField).right(), smallSpacing);
        QCOMPARE(sceneRect(totalField).left() - sceneRect(of).right(), smallSpacing);
        QCOMPARE(sceneRect(numberField).left(), sceneRect(titleField).left());
        // The pair ends on the fields' edge, the two fields alike in width
        // (it ended 35 px short of the other fields).
        QCOMPARE(sceneRect(totalField).right(), sceneRect(titleField).right());
        QVERIFY2(std::abs(numberField->width() - totalField->width()) <= 1.0,
                 qPrintable(QStringLiteral("%1: %2 and %3").arg(number).arg(numberField->width()).arg(totalField->width())));
    }
    // Status takes no room, and shows no header, while no row has a status.
    QQuickItem *status = named(tags, QStringLiteral("tagEditorColumn_status"));
    QVERIFY(status != nullptr);
    QCOMPARE(status->width(), 0.0);
    QVERIFY(!status->isVisible());
    // Folder ends at the table's inset, clear of the scroll bar's lane.
    QQuickItem *folder = named(tags, QStringLiteral("tagEditorColumn_directory"));
    QVERIFY2(sceneRect(folder).right() <= sceneRect(table).right() - 8 + 0.5,
             qPrintable(QStringLiteral("%1 in %2").arg(describeItem(folder), describeItem(table))));

    // In a 1600 px screen, at the width it opens at there: the tags at
    // what their values need still, and Title at its width at least.
    const int screenRoom = 1600 - 2 * 18;
    QVERIFY2(dialog->property("defaultWidth").toReal() > screenRoom, qPrintable(describeColumns()));
    tags->resize(screenRoom, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(screenRoom));
    QTRY_VERIFY(!layoutPending(table));
    QVERIFY2(table->property("contentWidth").toReal() <= table->width() + 0.5, qPrintable(describeColumns()));
    for (const auto &[key, width] : fitted.asKeyValueRange()) {
        QVERIFY2(columnWidth(key) == width, qPrintable(key + QStringLiteral(": ") + describeColumns()));
    }
    QVERIFY2(columnWidth(QStringLiteral("title")) >= 190, qPrintable(describeColumns()));
    // The fixture's values whole: the artist and the file names; and, in
    // the 1600 px a main window of that width gives it, the album's folder.
    const auto checkValuesWhole = [&](bool folderToo) {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            for (QQuickItem *cell : tagEditorCellsOf(row)) {
                if (folderToo || cell->objectName() != QStringLiteral("tagEditorCell_directory")) {
                    QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell) + describeColumns()));
                }
            }
        }
    };
    checkValuesWhole(false);
    QVERIFY(!QTest::currentTestFailed());
    tags->resize(1600, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), 1600.0);
    QTRY_VERIFY(!layoutPendingUnder(table));
    checkValuesWhole(true);
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsOpensAtItsFittedWidthFromANarrowWindow_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The editor opens as wide as what it holds, within four fifths of the
// screen's width, whatever the main window it opens from: from a 1000 px one it opened no
// wider than it, its table showing three of its columns and the changed
// Disc out of view, on a screen with room to spare. Only a main window
// that falls short of that by less than 2 grid units gives it its width,
// frame and all (it opened 1624 px wide from a 1600 px one). How its
// columns give way at about that width,
// editTagsColumnsFitTheDefaultWindowAndFollowTheFont checks.
void UiDialogsTest::editTagsOpensAtItsFittedWidthFromANarrowWindow() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    QScreen *small = nullptr;
    for (QScreen *screen : QGuiApplication::screens()) {
        if (screen->name() == QLatin1String("Small")) {
            small = screen;
        }
    }
    qreal fitted = 0;
    qreal snap = 0;
    {
        DialogsWindow main(1600, 1000);
        QVERIFY2(main.window != nullptr, "Main.qml failed to show");
        QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
        QVERIFY(openTagEditor(main, tagRowsOfAnAlbum(4)) != nullptr);
        fitted = dialog->property("fittedWidth").toReal();
        snap = 2 * evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
        QVERIFY(snap > 0);
        QVERIFY(closeTagEditor(main));
    }
    // Main windows 1000 px wide, the fitted width less 2 grid units (no
    // snap), and just inside that (a snap); at 10 pt, 1600 px is the last.
    const int far = qFloor(fitted - snap);
    const int near = far + 1;
    QVERIFY2(fitted > 1000 && far > 1000, qPrintable(QStringLiteral("fitted %1").arg(fitted)));
    for (const int width : {1000, far, near, 1600}) {
        if (width >= fitted) {
            continue;
        }
        DialogsWindow main(width, 1000);
        QQuickWindow *window = main.window;
        QVERIFY2(window != nullptr, "Main.qml failed to show");
        QObject *dialog = object(window, QStringLiteral("tagEditorDialog"));
        QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
        QVERIFY(tags != nullptr);
        const QString where = QStringLiteral("editor %1 (frame %2), fitted %3, main window %4 (frame %5)")
            .arg(tags->width()).arg(tags->frameGeometry().width()).arg(fitted).arg(window->width())
            .arg(window->frameGeometry().width());
        QCOMPARE(dialog->property("fittedWidth").toReal(), fitted);
        // Within four fifths of the screen's width, and its room, a grid
        // unit free at each edge (at 24 pt it opened as wide as the
        // screen).
        const qreal screenWidth = tags->screen()->geometry().width();
        const qreal room = std::min(std::floor(0.8 * screenWidth), screenWidth - snap);
        if (fitted - width < snap) {
            QVERIFY2(tags->frameGeometry().width() <= window->frameGeometry().width(), qPrintable(where));
            QVERIFY2(qAbs(tags->width() - std::min(qreal(window->width()), room)) <= 1, qPrintable(where));
        } else {
            QVERIFY2(qAbs(tags->width() - std::min(fitted, room)) <= 1, qPrintable(where));
        }
        QVERIFY(closeTagEditor(main));
    }
    if (small == nullptr) {
        // main() adds it to the offscreen platform, which the tests run on.
        QVERIFY(QGuiApplication::platformName() != QLatin1String("offscreen"));
        QSKIP("needs the offscreen platform's small screen; see main()");
    }
    // On a screen as narrow as the main window, within four fifths of it,
    // or its least.
    DialogsWindow main(1000, 700);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QQuickWindow *dialogWindow = windowOf(dialog);
    QVERIFY(dialogWindow != nullptr);
    for (QQuickWindow *on : {main.window, dialogWindow}) {
        on->setScreen(small);
        on->setPosition(small->geometry().topLeft() + QPoint(qCeil(snap / 2), qCeil(snap / 2)));
    }
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    QCOMPARE(tags->screen(), small);
    QCOMPARE(qreal(tags->width()), std::max(dialog->property("minimumWidth").toReal(),
                                            std::floor(0.8 * small->geometry().width())));
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsLoadShowsInTheStatusBar_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// While Edit Tags loads the tags it opens on, before it shows, the status
// bar says "Loading tags…", whole, in a narrow window too: it shows once
// they have loaded, and a slow load left nothing in view for seconds. It
// goes as the editor opens, and as a load that fails ends; a reload of
// the editor in view shows in the editor alone.
void UiDialogsTest::editTagsLoadShowsInTheStatusBar() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QQuickItem *statusBar = named(main.window, QStringLiteral("statusBar"));
    QQuickItem *label = named(main.window, QStringLiteral("statusBarTagLoad"));
    QVERIFY(dialog != nullptr && statusBar != nullptr && label != nullptr);
    QQuickWindow *tags = windowOf(dialog);
    QVERIFY(tags != nullptr);
    QVERIFY(!label->isVisible());
    // A load that waits until the test lets it go, as a slow one does.
    const auto holdLoad = [&](const QByteArray &response) {
        auto gate = std::make_shared<QSemaphore>(0);
        main.editor.m_executeOperation = [gate, response](TagEditorController::Operation, const QByteArray &,
                                                          const TagEditorController::RenameGate &) {
            gate->acquire();
            return response;
        };
        return gate;
    };
    const auto checkShown = [&](const QString &when) {
        QVERIFY2(main.editor.loading(), qPrintable(when));
        QVERIFY2(!tags->isVisible(), qPrintable(when));
        QTRY_VERIFY2(label->isVisible() && !layoutPendingUnder(statusBar), qPrintable(when));
        QCOMPARE(label->property("text").toString(), QStringLiteral("Loading tags…"));
        QVERIFY2(!label->property("truncated").toBool(), qPrintable(when + describeItem(label)));
        QVERIFY2(sceneRect(statusBar).contains(sceneRect(label)), qPrintable(when + describeItem(label)));
    };

    auto gate = holdLoad(tagRows(3));
    auto release = qScopeGuard([&gate] { gate->release(); });
    QVERIFY(main.editor.openForPaths({QStringLiteral("/fixture/Album")}));
    checkShown(QStringLiteral("loading"));
    if (QTest::currentTestFailed()) {
        return;
    }
    release.dismiss();
    gate->release();
    QTRY_VERIFY(!main.editor.loading());
    QVERIFY(waitForDialogWindow(dialog));
    QVERIFY(!label->isVisible());
    // A reload shows in the editor in view.
    gate = holdLoad(tagRows(3));
    auto releaseReload = qScopeGuard([&gate] { gate->release(); });
    main.editor.reload();
    QVERIFY(main.editor.loading());
    QVERIFY(tags->isVisible());
    QVERIFY(!label->isVisible());
    releaseReload.dismiss();
    gate->release();
    QTRY_VERIFY(!main.editor.loading());
    QVERIFY(closeTagEditor(main));

    // A load that fails: shown while it runs, gone as it ends.
    gate = holdLoad(QByteArrayLiteral(R"j({"error":"could not read the files","rows":[]})j"));
    auto releaseFailed = qScopeGuard([&gate] { gate->release(); });
    QVERIFY(main.editor.openForPaths({QStringLiteral("/fixture/Gone")}));
    checkShown(QStringLiteral("failing"));
    if (QTest::currentTestFailed()) {
        return;
    }
    releaseFailed.dismiss();
    gate->release();
    QTRY_VERIFY(!main.editor.loading());
    QVERIFY(!label->isVisible());
    QVERIFY(!tags->isVisible());
}

void UiDialogsTest::editTagsOpensAtTheSizeOfItsBatch_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("files");
    for (const qreal pointSize : {10.0, 24.0}) {
        for (const int files : {4, 12}) {
            QTest::addRow("%g pt, %d files", pointSize, files) << pointSize << files;
        }
    }
    // Taller than 46 grid units, and within the screen.
    QTest::addRow("10 pt, 40 files") << 10.0 << 40;
}

// Edit Tags shows once its files' tags have loaded, at the size of what it
// shows: it showed while they loaded, at a size for none of them. It is as
// tall as the batch's rows, or its fields, within the screen's room (the
// fields' height hid a twelve-file batch's last rows with the screen's
// height to spare, and 46 grid units a forty-file one's), and no wider than
// what its table holds, within four fifths of the screen (a four-file edit
// opened 1683 by 456 px from a 1600 px main window on a 2000 px screen).
void UiDialogsTest::editTagsOpensAtTheSizeOfItsBatch() {
    QFETCH(qreal, pointSize);
    QFETCH(int, files);
    QScreen *review = nullptr;
    for (QScreen *screen : QGuiApplication::screens()) {
        if (screen->name() == QLatin1String("Review")) {
            review = screen;
        }
    }
    if (review == nullptr) {
        // main() adds it to the offscreen platform, which the tests run on.
        QVERIFY(QGuiApplication::platformName() != QLatin1String("offscreen"));
        QSKIP("needs the offscreen platform's review screen; see main()");
    }
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QVERIFY(dialog != nullptr);
    QQuickWindow *tags = windowOf(dialog);
    QVERIFY(tags != nullptr);
    const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    for (QQuickWindow *on : {main.window, tags}) {
        on->setScreen(review);
        on->setPosition(review->geometry().topLeft() + QPoint(qCeil(gridUnit), qCeil(gridUnit)));
    }
    // Hidden while the tags load.
    answerWith(main.editor, files == 12 ? tagRowsOfABatch() : tagRowsOfAnAlbum(files));
    QVERIFY(main.editor.openForPaths({QStringLiteral("/fixture/Album")}));
    QVERIFY(main.editor.loading());
    QVERIFY(!tags->isVisible());
    QTRY_VERIFY(!main.editor.loading());
    QVERIFY(waitForDialogWindow(dialog));
    QCOMPARE(tags->screen(), review);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QQuickItem *fields = visibleNamed(tags, QStringLiteral("tagEditorFields"));
    QVERIFY(table != nullptr && fields != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(tags->contentItem()));
    const QString at = QStringLiteral("%1 by %2, table %3, rows %4 of %5 tall")
                           .arg(tags->width()).arg(tags->height()).arg(describeItem(table))
                           .arg(table->property("count").toInt())
                           .arg(table->property("contentHeight").toReal());
    QCOMPARE(table->property("count").toInt(), files);
    // Every row in view, under the header, and the fields whole.
    QVERIFY2(table->property("contentHeight").toReal() <= table->height() + 0.5, qPrintable(at));
    auto *fieldsColumn = qvariant_cast<QQuickItem *>(fields->property("contentItem"));
    QVERIFY(fieldsColumn != nullptr);
    QVERIFY2(fields->height() + 0.5 >= fieldsColumn->childrenRect().height(), qPrintable(at));
    // As tall as the taller of the two, no taller.
    const qreal roomHeight = review->availableGeometry().height() - 2 * gridUnit;
    QVERIFY2(tags->height() <= roomHeight, qPrintable(at));
    QVERIFY2(table->property("contentHeight").toReal() >= table->height() - 3
                 || fields->height() <= fieldsColumn->childrenRect().height() + 3,
             qPrintable(at));
    // No wider than what the table holds, nor four fifths of the screen;
    // where that is narrower, the table scrolls sideways.
    QVERIFY2(tags->width() <= std::floor(0.8 * review->geometry().width()), qPrintable(at));
    QVERIFY2(tags->width() <= dialog->property("fittedWidth").toReal(), qPrintable(at));
    if (pointSize <= 10 && files == 4) {
        // No wider than the main window.
        QVERIFY2(tags->width() <= main.window->width(), qPrintable(at));
    }
    QVERIFY(closeTagEditor(main));

    // A load that fails shows nothing: it flashed open and closed.
    answerWith(main.editor, QByteArrayLiteral(R"j({"error":"could not read the files","rows":[]})j"));
    QVERIFY(main.editor.openForPaths({QStringLiteral("/fixture/Gone")}));
    QTRY_VERIFY(!main.editor.loading());
    QVERIFY(!main.editor.isOpen());
    QVERIFY(!tags->isVisible());
    QVERIFY(!dialog->property("opened").toBool());
    // Nor does one whose every file failed: it opened as an empty table.
    answerWith(main.editor, QByteArrayLiteral(
        R"j({"resolvedPaths":["/fixture/Gone/01.flac","/fixture/Gone/02.flac"],"rows":[],)j"
        R"j("failures":[{"path":"/fixture/Gone/01.flac","error":"not audio"},)j"
        R"j({"path":"/fixture/Gone/02.flac","error":"not audio"}]})j"));
    QVERIFY(main.editor.openForPaths({QStringLiteral("/fixture/Gone")}));
    QTRY_VERIFY(!main.editor.loading());
    QVERIFY(!main.editor.isOpen());
    QVERIFY(!tags->isVisible());
    QVERIFY(!dialog->property("opened").toBool());
}

// A changed track number is DemiBold in the text's ink, as every changed
// cell is: it stayed in the column's tertiary ink beside changed titles.
// A change of the total alone ("of 12") marks the track numbers of the
// rows it changes alike, and only those: it showed in no row, under the
// column's marked header. A kept number stays regular and tertiary.
void UiDialogsTest::editTagsShowsANumbersChangeInItsRows() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    QObject *palette = paletteOf(window);
    const auto rowCell = [&](int index, const QString &key) -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->property("index").toInt() == index) {
                return itemNamed(row, QStringLiteral("tagEditorCell_") + key);
            }
        }
        return nullptr;
    };
    const auto tertiary = [&](QQuickItem *cell) {
        const bool selected = tagEditorRowOf(cell)->property("selected").toBool();
        QVariant ink;
        QMetaObject::invokeMethod(palette, "textTertiaryOn", Q_RETURN_ARG(QVariant, ink), Q_ARG(QVariant, selected),
                                  Q_ARG(QVariant, false));
        return ink.value<QColor>();
    };
    const auto checkCell = [&](int index, bool marked) {
        QQuickItem *cell = rowCell(index, QStringLiteral("trackNo"));
        QVERIFY2(cell != nullptr, qPrintable(QString::number(index)));
        const QString at = QStringLiteral("row %1: ").arg(index) + describeItem(cell);
        const QColor ink = cell->property("color").value<QColor>();
        const int weight = cell->property("font").value<QFont>().weight();
        if (marked) {
            QVERIFY2(hex(ink) == hex(palette->property("text").value<QColor>()), qPrintable(at + hex(ink)));
            QVERIFY2(weight == QFont::DemiBold, qPrintable(at));
        } else {
            QVERIFY2(hex(ink) == hex(tertiary(cell)), qPrintable(at + hex(ink)));
            QVERIFY2(weight == QFont::Normal, qPrintable(at));
        }
    };
    QTRY_VERIFY(rowCell(3, QStringLiteral("trackNo")) != nullptr);
    for (int index = 0; index < 4; ++index) {
        checkCell(index, false);
    }
    // A new number in the second row.
    editor.setCell(1, QStringLiteral("trackNo"), QStringLiteral("9"));
    QTRY_COMPARE(rowCell(1, QStringLiteral("trackNo"))->property("text").toString(), QStringLiteral("9"));
    checkCell(1, true);
    checkCell(2, false);
    // The total alone, in the third and fourth rows: their numbers as they
    // were, with the new total, marked.
    editor.setCell(2, QStringLiteral("totalTracks"), QStringLiteral("12"));
    editor.setCell(3, QStringLiteral("totalTracks"), QStringLiteral("12"));
    QTRY_VERIFY(rowCell(2, QStringLiteral("trackNo"))->property("font").value<QFont>().weight() == QFont::DemiBold);
    QCOMPARE(rowCell(2, QStringLiteral("trackNo"))->property("text").toString(), QStringLiteral("3/12"));
    checkCell(0, false);
    checkCell(1, true);
    checkCell(2, true);
    checkCell(3, true);
    // Reverted, regular and tertiary again.
    editor.revertField(QStringLiteral("totalTracks"));
    editor.revertField(QStringLiteral("trackNo"));
    QTRY_VERIFY(rowCell(2, QStringLiteral("trackNo"))->property("font").value<QFont>().weight() == QFont::Normal);
    for (int index = 0; index < 4; ++index) {
        checkCell(index, false);
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsShowsTheTotalsInTheNumbersRows_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Track and Disc show a row's total after its number, "1/4", where it has
// one, so the totals Save writes are checked in the rows as the numbers
// are: the form showed "of 12", and the rows only the numbers. A new total,
// committed or still being typed, shows at once, DemiBold as a changed
// number is, and the columns hold a track's two-digit pair whole, and a
// disc's number with a two-digit total.
void UiDialogsTest::editTagsShowsTheNumbersAsTheirFilesHoldThem_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// A number tagged with its total, "7/12", beside a total of its own shows
// with that total once (it read "7/12/12"), and Track and Disc hold the pairs their
// files have as they load, "100/120" in a long audiobook, whole (sized for
// "00/00", the total was cut).
void UiDialogsTest::editTagsShowsTheNumbersAsTheirFilesHoldThem() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QJsonObject response = QJsonDocument::fromJson(tagRowsOfAnAlbum(4)).object();
    QJsonArray rows = response.value(QStringLiteral("rows")).toArray();
    const QList<std::array<QString, 4>> numbers{
        {QStringLiteral("7/12"), QStringLiteral("12"), QStringLiteral("1"), QStringLiteral("2")},
        {QStringLiteral("100"), QStringLiteral("120"), QStringLiteral("10"), QStringLiteral("12")},
        {QStringLiteral("101"), QStringLiteral("120"), QStringLiteral("10"), QStringLiteral("12")},
        {QStringLiteral("4/"), QStringLiteral("12"), QString(), QString()}};
    for (int i = 0; i < numbers.size(); ++i) {
        QJsonObject row = rows.at(i).toObject();
        row.insert(QStringLiteral("trackNo"), numbers.at(i)[0]);
        row.insert(QStringLiteral("totalTracks"), numbers.at(i)[1]);
        row.insert(QStringLiteral("discNo"), numbers.at(i)[2]);
        row.insert(QStringLiteral("totalDiscs"), numbers.at(i)[3]);
        rows.replace(i, row);
    }
    response.insert(QStringLiteral("rows"), rows);
    QQuickWindow *tags = openTagEditor(main, QJsonDocument(response).toJson(QJsonDocument::Compact));
    QVERIFY(tags != nullptr);
    const auto rowCell = [&](int index, const QString &key) -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->property("index").toInt() == index) {
                return itemNamed(row, QStringLiteral("tagEditorCell_") + key);
            }
        }
        return nullptr;
    };
    QTRY_VERIFY(rowCell(3, QStringLiteral("trackNo")) != nullptr);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    // Any other value with a slash shows as it is (not "4//12").
    const QStringList tracks{QStringLiteral("7/12"), QStringLiteral("100/120"), QStringLiteral("101/120"),
                             QStringLiteral("4/")};
    const QStringList discs{QStringLiteral("1/2"), QStringLiteral("10/12"), QStringLiteral("10/12"), QString()};
    for (int index = 0; index < 4; ++index) {
        QQuickItem *track = rowCell(index, QStringLiteral("trackNo"));
        QQuickItem *disc = rowCell(index, QStringLiteral("discNo"));
        QVERIFY(track != nullptr && disc != nullptr);
        QCOMPARE(track->property("text").toString(), tracks.at(index));
        QCOMPARE(disc->property("text").toString(), discs.at(index));
        for (QQuickItem *cell : {track, disc}) {
            QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
        }
    }
    // Its own total changed, the number shows with the new one; without
    // one, with the total it holds.
    main.editor.setCell(0, QStringLiteral("totalTracks"), QStringLiteral("13"));
    QTRY_COMPARE(rowCell(0, QStringLiteral("trackNo"))->property("text").toString(), QStringLiteral("7/13"));
    main.editor.setCell(0, QStringLiteral("totalTracks"), QString());
    QTRY_COMPARE(rowCell(0, QStringLiteral("trackNo"))->property("text").toString(), QStringLiteral("7/12"));
    QVERIFY(closeTagEditor(main));
}

// A change to a total alone, "of 12" to "of 13", marks Track's header as
// its cells, and the header's Revert restores it (the header followed only
// the number: plain over marked cells, with no Revert for the total). Disc
// alike, typed text included.
void UiDialogsTest::editTagsHeaderRevertsAChangedTotal() {
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QJsonObject response = QJsonDocument::fromJson(tagRowsOfAnAlbum(4)).object();
    QJsonArray rows = response.value(QStringLiteral("rows")).toArray();
    for (int i = 0; i < rows.size(); ++i) {
        QJsonObject row = rows.at(i).toObject();
        row.insert(QStringLiteral("totalTracks"), QStringLiteral("12"));
        row.insert(QStringLiteral("discNo"), QStringLiteral("1"));
        row.insert(QStringLiteral("totalDiscs"), QStringLiteral("2"));
        rows.replace(i, row);
    }
    response.insert(QStringLiteral("rows"), rows);
    QQuickWindow *tags = openTagEditor(main, QJsonDocument(response).toJson(QJsonDocument::Compact));
    QVERIFY(tags != nullptr);
    const auto label = [&](const QString &key) {
        return itemsNamed(named(tags, QStringLiteral("tagEditorColumn_") + key),
                          QStringLiteral("tagEditorColumnLabel")).at(0);
    };
    const auto weight = [&](const QString &key) { return label(key)->property("font").value<QFont>().weight(); };
    for (const auto &[number, total, changed] :
         {std::tuple{QStringLiteral("trackNo"), QStringLiteral("totalTracks"), QStringLiteral("13")},
          std::tuple{QStringLiteral("discNo"), QStringLiteral("totalDiscs"), QStringLiteral("3")}}) {
        QQuickItem *revert = named(tags, QStringLiteral("tagEditorColumnRevert_") + number);
        QVERIFY(revert != nullptr);
        QTRY_VERIFY(!revert->isVisible());
        QCOMPARE(weight(number), int(QFont::Normal));
        const QString original = main.editor.m_tableModel.fieldValue(0, total);
        main.editor.selectAllRows();
        main.editor.applyBulkField(total, changed);
        QTRY_VERIFY2(revert->isVisible(), qPrintable(number));
        QCOMPARE(weight(number), int(QFont::DemiBold));
        QTRY_VERIFY(!layoutPending(revert));
        QTRY_COMPARE(pressTargetAt(tags, sceneRect(revert).center()), revert);
        click(tags, revert);
        for (int row = 0; row < 4; ++row) {
            QTRY_COMPARE(main.editor.m_tableModel.fieldValue(row, total), original);
        }
        QTRY_VERIFY2(!revert->isVisible(), qPrintable(number));
        QCOMPARE(weight(number), int(QFont::Normal));
        QVERIFY(!main.editor.fieldChanged(total));
    }
    // A total being typed marks the header before it is applied.
    QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_totalTracks"));
    QVERIFY(field != nullptr);
    field->forceActiveFocus();
    QTest::keyClick(tags, '9');
    QTRY_VERIFY(named(tags, QStringLiteral("tagEditorColumnRevert_trackNo"))->isVisible());
    QCOMPARE(weight(QStringLiteral("trackNo")), int(QFont::DemiBold));
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsShowsTheTotalsInTheNumbersRows() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    TagEditorController &editor = main.editor;
    QJsonObject response = QJsonDocument::fromJson(tagRowsOfAnAlbum(4)).object();
    QJsonArray rows = response.value(QStringLiteral("rows")).toArray();
    for (int i = 0; i < 3; ++i) {
        QJsonObject row = rows.at(i).toObject();
        row.insert(QStringLiteral("totalTracks"), QStringLiteral("04"));
        row.insert(QStringLiteral("discNo"), QStringLiteral("1"));
        row.insert(QStringLiteral("totalDiscs"), QStringLiteral("2"));
        rows.replace(i, row);
    }
    response.insert(QStringLiteral("rows"), rows);
    QQuickWindow *tags = openTagEditor(main, QJsonDocument(response).toJson(QJsonDocument::Compact));
    QVERIFY(tags != nullptr);
    const auto rowCell = [&](int index, const QString &key) -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->property("index").toInt() == index) {
                return itemNamed(row, QStringLiteral("tagEditorCell_") + key);
            }
        }
        return nullptr;
    };
    const auto texts = [&](const QString &key) {
        QStringList all;
        for (int index = 0; index < 4; ++index) {
            QQuickItem *cell = rowCell(index, key);
            all << (cell != nullptr ? cell->property("text").toString() : QStringLiteral("?"));
        }
        return all;
    };
    QTRY_VERIFY(rowCell(3, QStringLiteral("trackNo")) != nullptr);
    // Unpadded, as the numbers are; a row with no total shows its number.
    QCOMPARE(texts(QStringLiteral("trackNo")),
             (QStringList{QStringLiteral("1/4"), QStringLiteral("2/4"), QStringLiteral("3/4"), QStringLiteral("4")}));
    QCOMPARE(texts(QStringLiteral("discNo")),
             (QStringList{QStringLiteral("1/2"), QStringLiteral("1/2"), QStringLiteral("1/2"), QString()}));
    for (int index = 0; index < 4; ++index) {
        QCOMPARE(rowCell(index, QStringLiteral("trackNo"))->property("font").value<QFont>().weight(), int(QFont::Normal));
    }

    // A total committed to every row: each number with it, DemiBold.
    editor.selectAllRows();
    editor.applyBulkField(QStringLiteral("totalTracks"), QStringLiteral("12"));
    editor.applyBulkField(QStringLiteral("discNo"), QStringLiteral("2"));
    editor.applyBulkField(QStringLiteral("totalDiscs"), QStringLiteral("12"));
    editor.setCell(3, QStringLiteral("trackNo"), QStringLiteral("12"));
    QTRY_COMPARE(texts(QStringLiteral("trackNo")), (QStringList{QStringLiteral("1/12"), QStringLiteral("2/12"),
                                                               QStringLiteral("3/12"), QStringLiteral("12/12")}));
    QTRY_COMPARE(texts(QStringLiteral("discNo")), (QStringList{QStringLiteral("2/12"), QStringLiteral("2/12"),
                                                              QStringLiteral("2/12"), QStringLiteral("2/12")}));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    for (int index = 0; index < 4; ++index) {
        for (const QString &key : {QStringLiteral("trackNo"), QStringLiteral("discNo")}) {
            QQuickItem *cell = rowCell(index, key);
            QCOMPARE(cell->property("font").value<QFont>().weight(), int(QFont::DemiBold));
            // Whole in its column, under its header's label, clear of the
            // Revert's room.
            QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
            QVERIFY2(cell->property("contentWidth").toReal()
                         <= cell->width() - cell->property("leftPadding").toReal()
                                - cell->property("rightPadding").toReal() + 0.5,
                     qPrintable(describeItem(cell)));
        }
    }

    // The widest pair keeps 4 px clear of its row's mark ("10/12" met its
    // dot).
    QQuickItem *widest = rowCell(3, QStringLiteral("trackNo"));
    QQuickItem *mark = itemNamed(tagEditorRowOf(widest), QStringLiteral("tagEditorRowModifiedMark"));
    QVERIFY(mark != nullptr && mark->isVisible());
    const qreal textLeft = sceneRect(widest).right() - widest->property("rightPadding").toReal()
        - widest->property("contentWidth").toReal();
    QVERIFY2(textLeft >= sceneRect(mark).right() + 4 - 0.5,
             qPrintable(describeItem(widest) + describeItem(mark)));

    // A total being typed shows in the rows it goes to before it is
    // applied.
    editor.setSelectedRows({1});
    auto *total = qobject_cast<QQuickItem *>(named(tags, QStringLiteral("tagEditorField_totalTracks")));
    QVERIFY(total != nullptr);
    total->forceActiveFocus();
    QTRY_VERIFY(total->hasActiveFocus());
    QTest::keyClick(tags, Qt::Key_A, Qt::ControlModifier);
    QTest::keyClick(tags, '9');
    QTRY_COMPARE(texts(QStringLiteral("trackNo")), (QStringList{QStringLiteral("1/12"), QStringLiteral("2/9"),
                                                               QStringLiteral("3/12"), QStringLiteral("12/12")}));
    QCOMPARE(rowCell(1, QStringLiteral("trackNo"))->property("font").value<QFont>().weight(), int(QFont::DemiBold));
    // Erased, the number alone.
    QTest::keyClick(tags, Qt::Key_Backspace);
    QTRY_COMPARE(rowCell(1, QStringLiteral("trackNo"))->property("text").toString(), QStringLiteral("2"));
    QTest::keyClick(tags, Qt::Key_Escape);
    QVERIFY(closeTagEditor(main));
}

// Auto Number is one form in reading order: the tracks' start and Write
// totals, which writes the tracks' totals with or without the discs' (under
// the disc's start, it read as a disc option); Write disc numbers, then the
// disc's start and the reset at each disc, which it enables (in the last
// group, the reset stood apart from it); then the reset at each folder. The
// groups are a FormGroupGap apart, 16 px with the default font, and their
// rows the form's row spacing, 4 px. The check boxes have no labels and
// start where the fields do, the description too, so the dialog has one left
// edge; it had two, with Write disc numbers under the field it enables. The
// start fields hold four digits, 5 grid units, and their errors wrap at 14.
// The window is as wide as the form, in the font it is in: at 24 pt, a fixed
// 26 grid units left the check boxes running up to 435 px past it.
void UiDialogsTest::checkAutoNumberIsOneFormInReadingOrder(DialogsWindow &main) {
    QQuickWindow *window = main.window;
    QVERIFY(openTagEditor(main, tagRows(4)) != nullptr);
    QObject *dialog = object(window, QStringLiteral("autoNumberDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *numbers = windowOf(dialog);
    QQuickItem *body = visibleNamed(numbers, QStringLiteral("dialogBody"));
    QVERIFY(body != nullptr);
    QTRY_VERIFY(!layoutPending(body));
    const qreal gridUnit = paletteOf(window)->property("gridUnit").toReal();
    QVERIFY(gridUnit > 0);
    const qreal padding = dialog->property("contentPadding").toReal();
    const QRectF inside(padding, 0, numbers->width() - 2 * padding, numbers->height());

    // Every row within the window, whole, top to bottom in reading order.
    const QStringList order{QStringLiteral("autoNumberStartingTrackField"), QStringLiteral("autoNumberWriteTotalsCheck"),
                            QStringLiteral("autoNumberWriteDiscCheck"), QStringLiteral("autoNumberStartingDiscField"),
                            QStringLiteral("autoNumberResetOnDiscCheck"), QStringLiteral("autoNumberResetOnFolderCheck")};
    // The rows that start a group.
    const QStringList groupStarts{QStringLiteral("autoNumberWriteDiscCheck"),
                                  QStringLiteral("autoNumberResetOnFolderCheck")};
    const qreal rowSpacing = evaluate(dialog, QStringLiteral("Kirigami.Units.smallSpacing")).toReal();
    const qreal groupSpacing =
        evaluate(dialog, QStringLiteral("uiPalette.scaledSize(Kirigami.Units.largeSpacing * 2)")).toReal();
    QVERIFY(rowSpacing > 0 && groupSpacing > rowSpacing);
    qreal bottom = -1;
    QQuickItem *form = visibleNamed(numbers, QStringLiteral("autoNumberForm"));
    QVERIFY(form != nullptr);
    qreal top = -1;
    qreal fieldsLeft = -1;
    for (const QString &name : order) {
        QQuickItem *item = visibleNamed(numbers, name);
        QVERIFY2(item != nullptr, qPrintable(name));
        QVERIFY2(form->isAncestorOf(item), qPrintable(name));
        const QRectF rect = sceneRect(item);
        const QString where = QStringLiteral("%1 at %2..%3, %4 (implicit %5), window %6 wide")
            .arg(name).arg(rect.left()).arg(rect.right()).arg(rect.top()).arg(item->implicitWidth())
            .arg(numbers->width());
        QVERIFY2(rect.left() >= inside.left() - 0.5 && rect.right() <= inside.right() + 0.5, qPrintable(where));
        QVERIFY2(rect.top() > top, qPrintable(where));
        // The rhythm: the form's row spacing within a group, a group's gap
        // between groups. A row's cell is a whole pixel taller than a check
        // box's own fractional height.
        if (bottom >= 0) {
            const qreal expected = groupStarts.contains(name) ? groupSpacing : rowSpacing;
            QVERIFY2(rect.top() - bottom >= expected - 0.01 && rect.top() - bottom < expected + 1,
                     qPrintable(QStringLiteral("%1: %2 px below the row above, not %3")
                                    .arg(where).arg(rect.top() - bottom).arg(expected)));
        }
        top = rect.top();
        bottom = rect.bottom();
        // One left edge: the fields' and the check boxes'.
        if (fieldsLeft < 0) {
            fieldsLeft = rect.left();
        }
        QVERIFY2(qAbs(rect.left() - fieldsLeft) <= 0.5, qPrintable(where));
        if (name.endsWith(QStringLiteral("Field"))) {
            QCOMPARE(item->width(), 5 * gridUnit);
        } else {
            QVERIFY2(item->width() + 0.5 >= item->implicitWidth(), qPrintable(where));
            // The check boxes are the form's rows, with no labels.
            QVERIFY2(evaluate(item, QStringLiteral("Kirigami.FormData.label")).toString().isEmpty(), qPrintable(where));
        }
    }
    QCOMPARE(evaluate(visibleNamed(numbers, QStringLiteral("autoNumberResetOnDiscCheck")), QStringLiteral("text")).toString(),
             QStringLiteral("Reset track numbers at each new disc"));
    // It opens on a lead, semibold in the text's colour, and which rows it
    // numbers under it, secondary, on one left edge.
    QQuickItem *lead = visibleNamed(numbers, QStringLiteral("autoNumberLead"));
    QVERIFY(lead != nullptr);
    QCOMPARE(lead->property("text").toString(), QStringLiteral("Number tracks in the table’s order."));
    QCOMPARE(lead->property("font").value<QFont>().weight(), QFont::DemiBold);
    QCOMPARE(hex(lead->property("color").value<QColor>()), hex(tokenOf(window, "text")));
    // The description starts where the form's labels do and is no wider.
    QQuickItem *description = visibleNamed(numbers, QStringLiteral("autoNumberDescription"));
    QVERIFY(description != nullptr);
    QCOMPARE(sceneRect(description).left(), sceneRect(form).left() + (form->width() - form->implicitWidth()) / 2);
    QVERIFY(sceneRect(description).width() <= form->implicitWidth() + 0.5);
    QCOMPARE(sceneRect(lead).left(), sceneRect(description).left());
    QVERIFY(sceneRect(lead).bottom() <= sceneRect(description).top());
    QCOMPARE(description->property("text").toString(),
             QStringLiteral("Applies to the selected files, or all files if none are selected."));
    QCOMPARE(description->property("font").value<QFont>().weight(), QFont::Normal);
    QCOMPARE(hex(description->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
    // Write disc numbers enables the disc's start and its reset.
    QQuickItem *writeDisc = visibleNamed(numbers, QStringLiteral("autoNumberWriteDiscCheck"));
    QVERIFY(!visibleNamed(numbers, QStringLiteral("autoNumberStartingDiscField"))->isEnabled());
    QVERIFY(!visibleNamed(numbers, QStringLiteral("autoNumberResetOnDiscCheck"))->isEnabled());
    writeDisc->setProperty("checked", true);
    QTRY_VERIFY(visibleNamed(numbers, QStringLiteral("autoNumberStartingDiscField"))->isEnabled());
    QVERIFY(visibleNamed(numbers, QStringLiteral("autoNumberResetOnDiscCheck"))->isEnabled());
    writeDisc->setProperty("checked", false);

    // A start that is not valid says so under its field, wrapped within
    // 14 grid units.
    QQuickItem *trackField = visibleNamed(numbers, QStringLiteral("autoNumberStartingTrackField"));
    trackField->setProperty("text", QStringLiteral("0"));
    QQuickItem *trackError = nullptr;
    QTRY_VERIFY((trackError = visibleNamed(numbers, QStringLiteral("autoNumberStartingTrackError"))) != nullptr);
    QTRY_VERIFY(!layoutPending(body));
    // The form places a row it shows on its next layout.
    QTRY_VERIFY2(qAbs(sceneRect(trackError).left() - fieldsLeft) <= 0.5,
                 qPrintable(QStringLiteral("error at %1, fields at %2").arg(sceneRect(trackError).left()).arg(fieldsLeft)));
    const QRectF errorRect = sceneRect(trackError);
    QVERIFY2(errorRect.left() >= inside.left() - 0.5 && errorRect.right() <= inside.right() + 0.5,
             qPrintable(QStringLiteral("error at %1..%2, window %3 wide")
                            .arg(errorRect.left()).arg(errorRect.right()).arg(numbers->width())));
    QVERIFY(errorRect.width() <= 14 * gridUnit + 0.5);
    QVERIFY(!trackError->property("truncated").toBool());
    trackField->setProperty("text", QStringLiteral("1"));
    // The window is no wider than its widest line needs, and the screen.
    QVERIFY2(numbers->width() <= qMax(qCeil(dialog->property("defaultWidth").toReal()), numbers->minimumWidth()),
             qPrintable(QString::number(numbers->width())));
    QVERIFY(numbers->width() <= qCeil(form->implicitWidth() + 2 * padding) || numbers->width() == numbers->minimumWidth());
    QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    main.editor.close();
}

// A field whose files hold different values says so with its placeholder,
// "Mixed", which tells what saving does: in the palette's
// placeholder colour, at least 4.5:1 on the field, where Breeze Light's own
// was 4.2:1. The colour's contrast in both themes is tested with
// the palette's tokens.
void UiDialogsTest::checkEditTagsMultipleValuesPlaceholderReads(DialogsWindow &main) {
    QQuickWindow *window = main.window;
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRows(3));
    QVERIFY(tags != nullptr);
    editor.selectAllRows();
    QVERIFY(editor.bulkValueMixed(QStringLiteral("title")));
    QQuickItem *title = nullptr;
    QTRY_VERIFY((title = visibleNamed(tags, QStringLiteral("tagEditorField_title"))) != nullptr);
    QTRY_COMPARE(title->property("placeholderText").toString(), QStringLiteral("Mixed"));
    const QColor placeholder = title->property("placeholderTextColor").value<QColor>();
    QCOMPARE(hex(placeholder), hex(tokenOf(window, "placeholderText")));
    QVERIFY2(contrastRatio(placeholder, tokenOf(window, "view")) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("placeholder"), placeholder, tokenOf(window, "view"))));
    // A field whose files agree has no placeholder.
    QCOMPARE(visibleNamed(tags, QStringLiteral("tagEditorField_artist"))->property("placeholderText").toString(),
             QString());
    QVERIFY(closeTagEditor(main));
}

// Track's field says that its files' numbers differ, whole, as every
// field of the form does, in one word whatever the font and whichever
// field has its Revert: "Mixed", short enough that the fields keep their
// width, which the table needs ("Multiple values" elided in a 124 px field
// at 24 pt, and at 10 pt gave way to "Mixed" in the whole form as Track
// gained its Revert). Edited, with their Revert showing,
// the fields still hold the word and their value whole, and Edit Tags is
// no wider than its window ("Mixed" elided to "Mix…" once the Revert
// followed the font).
void UiDialogsTest::checkEditTagsNumberPairsShowMultipleValuesWhole(DialogsWindow &main, qreal pointSize) {
    QQuickWindow *window = main.window;
    TagEditorController &editor = main.editor;
    QObject *dialog = object(window, QStringLiteral("tagEditorDialog"));
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    editor.selectAllRows();
    const qreal gridUnit = evaluate(paletteOf(window), QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    // The fields' width as it was with the default font: 19 grid units.
    if (pointSize <= 10) {
        QCOMPARE(dialog->property("fieldsWidth").toReal(), 19 * gridUnit);
    }
    QVERIFY(dialog->property("fieldsWidth").toReal() >= 19 * gridUnit);
    // Edit Tags is no wider than what it holds, or than the screen's room.
    QVERIFY2(tags->width() <= std::ceil(dialog->property("fittedWidth").toReal())
                 && tags->width() <= tags->screen()->geometry().width() - 2 * gridUnit,
             qPrintable(QStringLiteral("Edit Tags %1 wide, fitted %2").arg(tags->width())
                            .arg(dialog->property("fittedWidth").toReal())));
    const int openedWidth = tags->width();
    QQuickItem *number = nullptr;
    QTRY_VERIFY((number = visibleNamed(tags, QStringLiteral("tagEditorField_trackNo"))) != nullptr);
    const QStringList keys{QStringLiteral("title"), QStringLiteral("artist"), QStringLiteral("album"),
                           QStringLiteral("albumArtist"), QStringLiteral("genre"), QStringLiteral("year"),
                           QStringLiteral("trackNo"), QStringLiteral("totalTracks"), QStringLiteral("discNo"),
                           QStringLiteral("totalDiscs"), QStringLiteral("comment")};
    // The style's text item that draws `text` in `field`.
    const auto drawn = [](QQuickItem *field, const QString &text) {
        QQuickItem *found = nullptr;
        const std::function<void(QQuickItem *)> find = [&](QQuickItem *item) {
            for (QQuickItem *child : item->childItems()) {
                if (found == nullptr && child->inherits("QQuickText") && child->property("text").toString() == text) {
                    found = child;
                }
                find(child);
            }
        };
        find(field);
        return found;
    };
    const QStringList numberKeys{QStringLiteral("trackNo"), QStringLiteral("totalTracks"),
                                 QStringLiteral("discNo"), QStringLiteral("totalDiscs")};
    // The fields with Edit Tags `width` wide, as it opens from a main window
    // that wide: every field whose files differ says it in the same word,
    // edited or not and wide fields too, whole between its
    // paddings, as is a number field's value beside its Revert; a longer
    // text scrolls in its field.
    const auto checkFields = [&](int width, bool edited) {
        tags->resize(qMax(width, tags->minimumWidth()), tags->height());
        QTRY_COMPARE(tags->contentItem()->width(), qreal(qMax(width, tags->minimumWidth())));
        QTRY_VERIFY(!layoutPending(number));
        const QString where = QStringLiteral("%1 px%2").arg(tags->width()).arg(edited ? QStringLiteral(", edited") : QString());
        QVERIFY(editor.bulkValueMixed(QStringLiteral("trackNo")));
        const QString expected = QStringLiteral("Mixed");
        QTRY_COMPARE(number->property("placeholderText").toString(), expected);
        int mixedFields = 0;
        int reverts = 0;
        for (const QString &key : keys) {
            const QString at = where + QStringLiteral(", ") + key;
            QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_") + key);
            QVERIFY2(field != nullptr, qPrintable(at));
            QQuickItem *revert = named(tags, QStringLiteral("tagEditorRevert_") + key);
            QVERIFY2(revert != nullptr, qPrintable(at));
            QTRY_COMPARE(revert->isVisible(), editor.bulkFieldChanged(key));
            reverts += revert->isVisible() ? 1 : 0;
            const qreal textArea = field->width() - field->property("leftPadding").toReal()
                - field->property("rightPadding").toReal();
            const QString value = field->property("text").toString();
            if (!value.isEmpty()) {
                QCOMPARE(field->property("placeholderText").toString(), QString());
                if (!numberKeys.contains(key)) {
                    continue;
                }
                const qreal advance = QFontMetricsF(field->property("font").value<QFont>()).horizontalAdvance(value);
                QVERIFY2(advance <= textArea + 0.5,
                         qPrintable(QStringLiteral("%1: \"%2\" %3 in %4 of %5").arg(at, value).arg(advance)
                                        .arg(textArea).arg(describeItem(field))));
                continue;
            }
            if (!editor.bulkValueMixed(key)) {
                QCOMPARE(field->property("placeholderText").toString(), QString());
                continue;
            }
            ++mixedFields;
            QCOMPARE(field->property("placeholderText").toString(), expected);
            QQuickItem *placeholder = drawn(field, expected);
            QVERIFY2(placeholder != nullptr && placeholder->isVisible(), qPrintable(at));
            const QString drawnAt = QStringLiteral("%1: %2 in %3, text area %4")
                .arg(at, describeItem(placeholder), describeItem(field)).arg(textArea);
            QTRY_VERIFY2(!placeholder->property("truncated").toBool(), qPrintable(drawnAt));
            QVERIFY2(placeholder->implicitWidth() <= textArea + 0.5, qPrintable(drawnAt));
        }
        QVERIFY(editor.bulkValueMixed(QStringLiteral("title")));
        QVERIFY2(mixedFields >= (edited ? 3 : 2), qPrintable(QStringLiteral("%1: %2").arg(where).arg(mixedFields)));
        QCOMPARE(reverts, edited ? 4 : 0);
        QQuickItem *title = visibleNamed(tags, QStringLiteral("tagEditorField_title"));
        QQuickItem *total = visibleNamed(tags, QStringLiteral("tagEditorField_totalTracks"));
        QVERIFY(title != nullptr && total != nullptr);
        // A total that differs would show it whole too: the two alike. The
        // pair ends where the other fields end.
        const QString pair = QStringLiteral("%1: track %2, total %3, title %4")
            .arg(where, describeItem(number), describeItem(total), describeItem(title));
        QVERIFY2(std::abs(number->width() - total->width()) <= 1.0, qPrintable(pair));
        QCOMPARE(sceneRect(total).right(), sceneRect(title).right());
        QCOMPARE(sceneRect(visibleNamed(tags, QStringLiteral("tagEditorField_totalDiscs"))).right(),
                 sceneRect(title).right());
    };
    // As it opens from this 1600 px main window, and from a 1000 px one;
    // then edited in one file: Track and Disc stay mixed, and a total all of
    // them take has its value, each with its Revert.
    const auto edit = [&] {
        editor.setCell(0, QStringLiteral("trackNo"), QStringLiteral("09"));
        editor.setCell(0, QStringLiteral("discNo"), QStringLiteral("2"));
        editor.setCell(0, QStringLiteral("title"), QStringLiteral("Paper Harbour, Revised"));
        editor.applyBulkField(QStringLiteral("totalTracks"), QStringLiteral("12"));
        QVERIFY(editor.bulkValueMixed(QStringLiteral("discNo")));
        QVERIFY(!editor.bulkValueMixed(QStringLiteral("totalTracks")));
    };
    runInTurn({[&] { checkFields(openedWidth, false); }, [&] { checkFields(1000, false); }, edit,
               [&] { checkFields(1000, true); }, [&] { checkFields(openedWidth, true); }});
    QVERIFY(closeTagEditor(main));
}

// At 1364 px and wider, the table has no sideways scroll bar: File Name,
// Folder and Status give way first, File Name to no less than 140 px and
// Folder 100 px, and the tags only once they are at their least, Title,
// Artist and Album to no less than 160 px (with the tags giving way first,
// the artist was cut short in every row); narrower, all are at their least
// before it scrolls, and then Folder has its name back, up to the 200 px it
// holds. Status takes no room until a row
// has a status. Long file names and folders elide at the end, keeping the
// track number and title, with the whole in a tooltip. In a wide window
// the tags have their widths and File Name and Folder stretch.
void UiDialogsTest::editTagsFileColumnsGiveWayBeforeTheTags() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    TagEditorController &editor = main.editor;
    QVERIFY(paletteOf(window)->property("basePointSize").toReal() <= 10.0);
    QObject *dialog = object(window, QStringLiteral("tagEditorDialog"));
    QVERIFY(openTagEditor(main, tagRowsWithLongPaths(4)) != nullptr);
    QQuickWindow *tags = windowOf(dialog);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    const QStringList keys{QStringLiteral("trackNo"), QStringLiteral("title"), QStringLiteral("artist"),
                           QStringLiteral("album"), QStringLiteral("genre"), QStringLiteral("year"),
                           QStringLiteral("discNo"), QStringLiteral("fileName"), QStringLiteral("formatKind"),
                           QStringLiteral("directory"), QStringLiteral("status")};
    const auto columnWidth = [tags](const QString &key) {
        QQuickItem *column = named(tags, QStringLiteral("tagEditorColumn_") + key);
        return column != nullptr ? column->width() : -1.0;
    };
    const auto describeColumns = [&]() {
        QStringList all;
        for (const QString &key : keys) {
            all << QStringLiteral("%1 %2").arg(key).arg(columnWidth(key));
        }
        return QStringLiteral("%1 in %2, content %3").arg(all.join(QStringLiteral(", ")), describeItem(table))
            .arg(table->property("contentWidth").toReal());
    };
    // The numbers and Format as they open: they never give way.
    QTRY_VERIFY(!layoutPending(table));
    const qreal formatWidth = columnWidth(QStringLiteral("formatKind"));
    const qreal discWidth = columnWidth(QStringLiteral("discNo"));
    const auto cellOf = [tags](const QString &key) -> QQuickItem * {
        const QList<QQuickItem *> cells = itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_") + key);
        return cells.isEmpty() ? nullptr : cells.first();
    };

    // The least of a tag is what its values need, up to 160 px, and File
    // Name's, whose names are long, the 220 it holds before the table
    // scrolls.
    const QFontMetricsF values(paletteOf(window)->property("baseFont").value<QFont>());
    const auto needOf = [&values](const QString &value) { return std::floor(values.horizontalAdvance(value)) + 16; };
    const QList<std::tuple<QString, qreal, qreal>> giving{
        {QStringLiteral("title"), 190, std::max<qreal>(160, needOf(QStringLiteral("Morning Tide Field")))},
        {QStringLiteral("artist"), 170, needOf(QStringLiteral("The Quiet Meridian"))},
        {QStringLiteral("album"), 170, needOf(QStringLiteral("Harbour Light Songs"))},
        {QStringLiteral("genre"), 100, 70},
        {QStringLiteral("fileName"), 220, 220}, {QStringLiteral("directory"), 156, 100}};
    // `statuses`: whether a row has a status, and Status its column.
    // `scrolls`: whether the columns at their least are wider than the
    // view, which then scrolls sideways with every column that gives way at
    // its least (they kept their widths, and pushed what identifies a row
    // out of view), and none cut to less.
    const auto checkColumns = [&](int width, bool statuses, bool scrolls) {
        const QString at = QStringLiteral("%1 px%2: ").arg(width).arg(statuses ? QStringLiteral(", statuses") : QString());
        tags->resize(width, tags->height());
        QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
        QTRY_VERIFY(!layoutPending(table));
        QVERIFY2(sceneRect(table).right() <= width, qPrintable(describeItem(table)));
        if (scrolls) {
            QTRY_VERIFY2(table->property("contentWidth").toReal() > table->width(), qPrintable(at + describeColumns()));
            for (const auto &[key, preferred, least] : giving) {
                // Title has all the room beside #, File Name and Disc, which
                // follows it, or, with too little for both, Disc's too.
                if (key == QStringLiteral("title")) {
                    const qreal edge = std::floor(sceneRect(table).right() - dialog->property("tableInset").toReal());
                    const qreal titleEnd =
                        sceneRect(named(tags, QStringLiteral("tagEditorColumn_title"))).left() + columnWidth(key);
                    const qreal disc = columnWidth(QStringLiteral("discNo"));
                    QVERIFY2((titleEnd + disc == edge && columnWidth(key) >= 128) || titleEnd == edge,
                             qPrintable(at + describeColumns()));
                    continue;
                }
                // Folder has its name, up to the 200 px it holds, as the
                // table scrolls anyway, and its room from the vertical bar:
                // at its least, it was cut in the middle of a word once
                // scrolled to.
                if (key == QStringLiteral("directory")) {
                    QQuickItem *folder = cellOf(key);
                    QVERIFY(folder != nullptr);
                    const qreal holds = 200 + dialog->property("scrollBarClearance").toReal();
                    QVERIFY2(columnWidth(key) > least && columnWidth(key) <= holds
                                 && (columnWidth(key) == holds || !folder->property("truncated").toBool()),
                             qPrintable(at + describeColumns()));
                    continue;
                }
                // Genre's least also holds its header beside its Revert.
                // The values' least is in whole pixels.
                const qreal headerRoom = key == QStringLiteral("genre") ? 12 : 4;
                QVERIFY2(columnWidth(key) >= least && columnWidth(key) <= least + headerRoom
                             && (columnWidth(key) < preferred || least >= preferred),
                         qPrintable(at + describeColumns()));
            }
            return;
        }
        // No sideways scrolling: every column in the view, its header whole.
        QTRY_VERIFY2(table->property("contentWidth").toReal() <= table->width() + 0.5,
                     qPrintable(at + describeColumns()));
        // Its sideways scroll bar has nothing to scroll.
        for (QQuickItem *child : table->childItems()) {
            if (QString::fromLatin1(child->metaObject()->className()).contains(QStringLiteral("ScrollBar"))
                && child->property("orientation").toInt() == Qt::Horizontal) {
                QVERIFY2(child->property("size").toReal() >= 1.0 - 1e-6, qPrintable(at + describeColumns()));
            }
        }
        for (const QString &key : keys) {
            QQuickItem *column = named(tags, QStringLiteral("tagEditorColumn_") + key);
            if (key == QStringLiteral("status") && !statuses) {
                QCOMPARE(column->width(), 0.0);
                QVERIFY(!column->isVisible());
                continue;
            }
            QVERIFY2(sceneRect(column).right() <= sceneRect(table).right() + 0.5, qPrintable(at + describeColumns()));
            QQuickItem *label = itemsNamed(column, QStringLiteral("tagEditorColumnLabel")).at(0);
            QVERIFY2(!label->property("truncated").toBool(), qPrintable(at + key + QStringLiteral(": ") + describeColumns()));
        }
        // The numbers and Format keep their widths; every column that gives
        // way keeps its least width; Artist, Album and Genre are at what
        // their values need, whatever the room; and Title gives way only
        // once File Name and Folder are at their least.
        QCOMPARE(columnWidth(QStringLiteral("formatKind")), formatWidth);
        QCOMPARE(columnWidth(QStringLiteral("discNo")), discWidth);
        bool pathsAtLeast = true;
        for (const auto &[key, preferred, least] : giving) {
            QVERIFY2(columnWidth(key) >= least, qPrintable(at + describeColumns()));
            const bool path = key == QStringLiteral("fileName") || key == QStringLiteral("directory");
            // Folder takes the whole pixels the rounding leaves.
            if (path) {
                pathsAtLeast = pathsAtLeast && columnWidth(key) <= least + keys.size();
            } else if (key != QStringLiteral("title")) {
                const qreal headerRoom = key == QStringLiteral("genre") ? 12 : 4;
                QVERIFY2(columnWidth(key) <= least + headerRoom, qPrintable(at + describeColumns()));
            }
        }
        if (columnWidth(QStringLiteral("title")) < 190) {
            QVERIFY2(pathsAtLeast, qPrintable(at + describeColumns()));
        }
        if (statuses) {
            // Status holds "Modified" whole.
            QVERIFY2(columnWidth(QStringLiteral("status")) - 16
                         >= QFontMetricsF(cellOf(QStringLiteral("title"))->property("font").value<QFont>())
                                .horizontalAdvance(QStringLiteral("Modified")),
                     qPrintable(at + describeColumns()));
        }
        // The long file name wraps to a second line, and past its last
        // elides at the end, keeping the track number and the title; the
        // folder elides at its start, keeping its name's end ("ferro…batch"
        // in the middle read as no name). Either is whole in a tooltip.
        QQuickItem *fileName = cellOf(QStringLiteral("fileName"));
        QQuickItem *folder = cellOf(QStringLiteral("directory"));
        QVERIFY(fileName != nullptr && folder != nullptr);
        QCOMPARE(fileName->property("elide").toInt(), int(Qt::ElideRight));
        QCOMPARE(folder->property("elide").toInt(), int(Qt::ElideLeft));
        QTRY_VERIFY2(fileName->property("lineCount").toInt() == 2, qPrintable(at + describeColumns()));
        QCOMPARE(fileName->property("toolTipText").toString(),
                 fileName->property("truncated").toBool()
                     ? QStringLiteral("01 - A Track Title Long Enough To Be Cut Short Somewhere.flac")
                     : QString());
        if (folder->property("truncated").toBool()) {
            QVERIFY(folder->property("toolTipText").toString().startsWith(QStringLiteral("/fixture/")));
        }
        // The title cells, short, have no tooltip.
        QCOMPARE(cellOf(QStringLiteral("title"))->property("toolTipText").toString(), QString());
    };
    // 1364 px: as it opens on a 1400 px screen. Title keeps 160 px there
    // (at its old 100 px least a batch's new titles broke inside words,
    // "Thunderstor-m"), so the table scrolls, with # and File Name pinned
    // and Title given the room beside them; at 1400 px and wider it fits.
    QQuickItem *fields = visibleNamed(tags, QStringLiteral("tagEditorFields"));
    QVERIFY(fields != nullptr);
    const qreal fieldsWidth = dialog->property("fieldsWidth").toReal();
    const qreal fieldsLeast = dialog->property("fieldsLeastWidth").toReal();
    QVERIFY(fieldsLeast < fieldsWidth);
    checkColumns(1364, false, true);
    QVERIFY(!QTest::currentTestFailed());
    for (const int width : {1400, 1600}) {
        checkColumns(width, false, false);
        QVERIFY(!QTest::currentTestFailed());
        QVERIFY2(fields->width() >= fieldsLeast && fields->width() <= fieldsWidth,
                 qPrintable(QStringLiteral("%1 px: fields %2").arg(width).arg(fields->width())));

    }
    QCOMPARE(fields->width(), fieldsWidth);
    // An edit moves no column (Status came with the first edit, and took
    // its room from File Name and Folder): the row has a mark in
    // the # column's padding instead, there in every row, and Status stays
    // away.
    checkColumns(1600, false, false);
    QVERIFY(!QTest::currentTestFailed());
    QHash<QString, QRectF> placed;
    for (const QString &key : keys) {
        placed.insert(key, sceneRect(named(tags, QStringLiteral("tagEditorColumn_") + key)));
    }
    const auto shownMarks = [tags]() {
        QList<QQuickItem *> marks;
        for (QQuickItem *mark : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRowModifiedMark"))) {
            if (mark->isVisible()) {
                marks.push_back(mark);
            }
        }
        return marks;
    };
    QVERIFY(shownMarks().isEmpty());
    editor.setCell(0, QStringLiteral("genre"), QStringLiteral("Jazz"));
    QVERIFY(editor.dirty());
    QTRY_COMPARE(shownMarks().size(), 1);
    QTRY_VERIFY(!layoutPending(table));
    for (const QString &key : keys) {
        QCOMPARE(sceneRect(named(tags, QStringLiteral("tagEditorColumn_") + key)), placed.value(key));
    }
    checkColumns(1600, false, false);
    QVERIFY(!QTest::currentTestFailed());
    // The mark: a dot of the text colour in the number cell's left padding,
    // clear of the number, which is unpadded, as the queue's (the file's
    // tag holds "01").
    QQuickItem *mark = shownMarks().first();
    QQuickItem *number = cellOf(QStringLiteral("trackNo"));
    QVERIFY(number != nullptr);
    QCOMPARE(number->property("text").toString(), QStringLiteral("1"));
    QCOMPARE(mark->size(), QSizeF(6, 6));
    QCOMPARE(mark->property("color").value<QColor>(), paletteOf(window)->property("text").value<QColor>());
    const QRectF markRect = sceneRect(mark);
    const QRectF numberRect = sceneRect(number);
    // In the marks' slot, which a failed row's error glyph shares.
    QVERIFY2(markRect.left() >= numberRect.left()
                 && markRect.right() <= numberRect.left() + dialog->property("markSlotWidth").toReal(),
             qPrintable(describeItem(mark) + describeItem(number)));
    QCOMPARE(markRect.center().y(), numberRect.center().y());
    // Three digits, the widest a track number gets, stay clear of it.
    const qreal threeDigits = QFontMetricsF(number->property("font").value<QFont>())
                                  .horizontalAdvance(QStringLiteral("000"));
    QVERIFY2(numberRect.right() - dialog->property("columnRevertRoom").toReal() - threeDigits >= markRect.right() + 2,
             qPrintable(QStringLiteral("%1 px of digits").arg(threeDigits)));
    QCOMPARE(number->property("toolTipText").toString(), QStringLiteral("Modified"));
    QCOMPARE(evaluate(tagEditorRowOf(mark), QStringLiteral("Accessible.description")).toString(),
             QStringLiteral("Modified"));
    // The edit undone, the mark goes, and still nothing moves.
    editor.revertField(QStringLiteral("genre"));
    QVERIFY(!editor.dirty());
    QTRY_VERIFY(shownMarks().isEmpty());
    for (const QString &key : keys) {
        QCOMPARE(sceneRect(named(tags, QStringLiteral("tagEditorColumn_") + key)), placed.value(key));
    }
    QCOMPARE(number->property("toolTipText").toString(), QString());

    // A save that failed for a row gives it a status to read, and Status
    // its room: at 1600 px still without a sideways scroll bar; at 1300 px,
    // the columns at their least leave too little room, and the table
    // scrolls, with the fields at their width.
    editor.setCell(0, QStringLiteral("genre"), QStringLiteral("Jazz"));
    editor.m_tableModel.applySaveResults({{editor.loadedPaths().constFirst(), QStringLiteral("Permission denied")}},
                                         {});
    QVERIFY(editor.hasRowErrors());
    checkColumns(1600, true, false);
    QVERIFY(!QTest::currentTestFailed());
    checkColumns(1300, true, true);
    QVERIFY(!QTest::currentTestFailed());
    QCOMPARE(fields->width(), fieldsWidth);
    editor.m_tableModel.clearErrors();
    QVERIFY(!editor.hasRowErrors());
    QTRY_COMPARE(columnWidth(QStringLiteral("status")), 0.0);

    // Wide: the tags at what their values need, Title with room for two
    // lines of a long title, and File Name and Folder take the rest.
    const qreal artistWidth = columnWidth(QStringLiteral("artist"));
    QVERIFY2(artistWidth < 170, qPrintable(describeColumns()));
    tags->resize(2000, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), 2000.0);
    QTRY_VERIFY(!layoutPending(table));
    QTRY_VERIFY2(columnWidth(QStringLiteral("fileName")) > 220 && columnWidth(QStringLiteral("directory")) > 156,
                 qPrintable(describeColumns()));
    QCOMPARE(columnWidth(QStringLiteral("title")), 240.0);
    QCOMPARE(columnWidth(QStringLiteral("artist")), artistWidth);
    QCOMPARE(columnWidth(QStringLiteral("status")), 0.0);
    editor.m_tableModel.applySaveResults({{editor.loadedPaths().constFirst(), QStringLiteral("Permission denied")}},
                                         {});
    QTRY_COMPARE(columnWidth(QStringLiteral("status")), 120.0);
    QVERIFY2(table->property("contentWidth").toReal() <= table->width() + 0.5, qPrintable(describeColumns()));
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsKeepsWhatIdentifiesARowInView_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// Where Edit Tags' table scrolls, what identifies a row stays in view: File
// Name straight after #, whole in the view, with Title beside it, and every
// column that gives way at its least, before the table scrolls (from a
// 1000 px main window it opened on #, Title, Artist and Album, with File
// Name and Folder wholly out of view). The artist stays whole, the file
// names stay whole up to 220 px (they were cut to 140), each tag no
// narrower than its values, Artist and Album no wider than 160, and an
// edit of a tag at its least moves no column.
void UiDialogsTest::editTagsKeepsWhatIdentifiesARowInView() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPending(table));
    QTRY_VERIFY(table->property("contentWidth").toReal() > table->width());
    QCOMPARE(table->property("contentX").toReal(), 0.0);
    const auto column = [tags](const QString &key) {
        return named(tags, QStringLiteral("tagEditorColumn_") + key);
    };
    QQuickItem *number = column(QStringLiteral("trackNo"));
    QQuickItem *fileName = column(QStringLiteral("fileName"));
    QQuickItem *title = column(QStringLiteral("title"));
    QVERIFY(number != nullptr && fileName != nullptr && title != nullptr);
    QTRY_VERIFY2(qAbs(sceneRect(fileName).left() - sceneRect(number).right()) < 0.5,
                 qPrintable(describeItem(fileName)));
    QCOMPARE(sceneRect(title).left(), sceneRect(fileName).right());
    const QRectF view = sceneRect(table);
    QVERIFY2(sceneRect(fileName).right() <= view.right(), qPrintable(describeItem(fileName)));
    QVERIFY2(sceneRect(title).left() < view.right(), qPrintable(describeItem(title)));
    const qreal scale = qMax(1.0, pointSize / 10.0);
    for (const auto &[key, most] : {std::pair{QStringLiteral("fileName"), 220.0},
                                    std::pair{QStringLiteral("artist"), 160.0},
                                    std::pair{QStringLiteral("album"), 160.0}}) {
        QVERIFY2(column(key)->width() <= most * scale + 1.0, qPrintable(describeItem(column(key))));
        for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_") + key)) {
            QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
        }
    }
    const QList<QQuickItem *> artists = itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_artist"));
    QVERIFY(!artists.isEmpty());
    for (QQuickItem *artist : artists) {
        QVERIFY2(!artist->property("truncated").toBool(), qPrintable(describeItem(artist)));
    }
    QQuickItem *album = column(QStringLiteral("album"));
    QQuickItem *genre = column(QStringLiteral("genre"));
    const qreal genreWidth = genre->width();
    const qreal albumX = sceneRect(album).left();
    main.editor.setCell(0, QStringLiteral("genre"), QStringLiteral("Jazz"));
    QTRY_VERIFY(named(tags, QStringLiteral("tagEditorColumnRevert_genre"))->isVisible());
    QTRY_VERIFY(!layoutPending(table));
    QCOMPARE(genre->width(), genreWidth);
    QCOMPARE(sceneRect(album).left(), albumX);
    QVERIFY(closeTagEditor(main));
}

// Edit Tags and what it reports go by one name: no "tag editor" beside
// "Edit Tags" in a title, a question or a message.
void UiDialogsTest::editTagsGoesByOneName() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QVERIFY(openTagEditor(main, tagRows(2)) != nullptr);
    const auto textOf = [&](const QString &name) {
        QObject *shown = object(main.window, name);
        return shown != nullptr ? shown->property("text").toString() : QString();
    };
    QObject *details = object(main.window, QStringLiteral("tagEditorStatusDetailsDialog"));
    QVERIFY(details != nullptr);
    QVERIFY2(details->property("title").toString().startsWith(QStringLiteral("Tag Change Details")),
             qPrintable(details->property("title").toString()));
    QObject *confirm = object(main.window, QStringLiteral("tagEditorCloseConfirmDialog"));
    QVERIFY(confirm != nullptr && confirm->setProperty("purpose", QStringLiteral("close")));
    QCOMPARE(textOf(QStringLiteral("tagEditorCloseConfirmMessage")), QStringLiteral("Save tag changes before closing?"));
    const QString waiting = textOf(QStringLiteral("tagEditorQuitWaitStatus"));
    QVERIFY2(waiting.startsWith(QStringLiteral("Ferrous quits once it has written")), qPrintable(waiting));

    QString reported;
    QObject::connect(&main.editor, &TagEditorController::errorReported, main.window,
                     [&reported](const QString &message) { reported = message; });
    QVector<TagEditorFailure> failures;
    for (int i = 0; i < 12; ++i) {
        failures.push_back({QStringLiteral("%1.flac").arg(i), QStringLiteral("Permission denied"), {}, {}});
    }
    main.editor.reportFailures(QStringLiteral("Saved 0 files; 12 failed."), failures);
    QVERIFY2(reported.endsWith(QStringLiteral("Edit Tags lists them all.")), qPrintable(reported));
    QVERIFY(closeTagEditor(main));
}

// The rules of Edit Tags hold in the states around them at 24 pt: the status
// line, cut in a narrow window, gives all of it in its tooltip, as a cell
// does, and the Reload question's buttons keep the font's glyphs as the
// default moves to Cancel (moved out of the row and back, they fell to
// 16 px beside 32 px captions).
void UiDialogsTest::editTagsKeepsItsRulesAtALargeFont() {
    const ScopedNotoSans font(24);
    DialogsWindow main(1000, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    // At the main window's width, which it opens wider than.
    tags->resize(1000, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), 1000.0);
    main.editor.setSelectedRows({0});
    main.editor.applyBulkField(QStringLiteral("title"), QStringLiteral("Paper Harbour, Revised"));
    QQuickItem *status = nullptr;
    QTRY_VERIFY((status = visibleNamed(tags, QStringLiteral("tagEditorStatusLabel"))) != nullptr);
    QTRY_VERIFY(status->property("truncated").toBool());
    auto *tip = status->findChild<QObject *>(QStringLiteral("tagEditorStatusToolTip"));
    QVERIFY(tip != nullptr);
    QCOMPARE(tip->property("message").toString(), status->property("text").toString());
    QVERIFY(!tip->property("visible").toBool());
    QTest::mouseMove(tags, sceneRect(status).topLeft().toPoint() - QPoint(2, 2));
    QTest::mouseMove(tags, sceneRect(status).center().toPoint());
    QTRY_VERIFY(tip->property("visible").toBool());
    QTest::mouseMove(tags, QPoint(2, 2));

    QObject *confirm = object(main.window, QStringLiteral("tagEditorCloseConfirmDialog"));
    QVERIFY(confirm != nullptr);
    const int glyph = qRound(evaluate(confirm, QStringLiteral("Kirigami.Units.iconSizes.sizeForLabels")).toReal());
    QVERIFY(glyph > 16);
    // From one question to the other and back, as a close after a Reload.
    for (const QString &purpose : {QStringLiteral("reload"), QStringLiteral("close"), QStringLiteral("reload")}) {
        QVERIFY(confirm->setProperty("purpose", purpose));
        QVERIFY(QMetaObject::invokeMethod(confirm, "open"));
        QVERIFY(waitForDialogWindow(confirm));
        QTest::qWait(50);
        for (const char *name : {"tagEditorCloseConfirmSaveButton", "tagEditorCloseConfirmDiscardButton",
                                 "tagEditorCloseConfirmKeepEditingButton"}) {
            if (QQuickItem *button = visibleNamed(windowOf(confirm), QString::fromLatin1(name))) {
                QVERIFY2(qRound(evaluate(button, QStringLiteral("icon.width")).toReal()) == glyph
                             && qRound(evaluate(button, QStringLiteral("icon.height")).toReal()) == glyph,
                         qPrintable(purpose + QLatin1Char(' ') + QLatin1String(name)
                                    + QStringLiteral(": %1 of %2").arg(evaluate(button, QStringLiteral("icon.width")).toReal())
                                          .arg(glyph)));
            }
        }
        QVERIFY(QMetaObject::invokeMethod(confirm, "dismiss"));
        QTRY_VERIFY(!confirm->property("visible").toBool());
    }
    QVERIFY(closeTagEditor(main));
}

// One field of Edit Tags' form shows the style's blue outline while one is
// being edited: the one with the keyboard. The field under the pointer
// takes no hover outline then, as after a click, typing and Tab (Title and
// Artist both looked focused); its Revert keeps its own hover. With no
// field focused, hover is the style's as ever.
void UiDialogsTest::editTagsOutlinesOnlyTheFieldWithTheKeyboard() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRows(3));
    QVERIFY(tags != nullptr);
    QQuickItem *title = nullptr;
    QTRY_VERIFY((title = visibleNamed(tags, QStringLiteral("tagEditorField_title"))) != nullptr);
    QQuickItem *artist = visibleNamed(tags, QStringLiteral("tagEditorField_artist"));
    QQuickItem *album = visibleNamed(tags, QStringLiteral("tagEditorField_album"));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(artist != nullptr && album != nullptr && table != nullptr);
    QTRY_VERIFY(!layoutPending(title));
    // Whether the style draws a field's outline in the accent.
    const auto outlined = [](QQuickItem *field) {
        auto *frame = qvariant_cast<QObject *>(field->property("background"));
        return frame != nullptr && (frame->property("hover").toBool() || frame->property("hasFocus").toBool());
    };
    const auto onlyOutlined = [&](QQuickItem *field) {
        return outlined(title) == (field == title) && outlined(artist) == (field == artist)
            && outlined(album) == (field == album);
    };
    const QPoint onTitle = sceneRect(title).center().toPoint();
    QTest::mouseMove(tags, onTitle);
    QTRY_VERIFY(onlyOutlined(title));

    // Clicked, typed in and left with Tab, the pointer still on it.
    QTest::mouseClick(tags, Qt::LeftButton, Qt::NoModifier, onTitle);
    QTRY_VERIFY(title->hasActiveFocus());
    QTest::keyClick(tags, 'x');
    QTest::keyClick(tags, Qt::Key_Tab);
    QTRY_VERIFY(artist->hasActiveFocus());
    QTRY_VERIFY(onlyOutlined(artist));
    QTest::mouseMove(tags, sceneRect(album).center().toPoint());
    QTest::qWait(50);
    QVERIFY(onlyOutlined(artist));

    // The changed field's Revert still shows the pointer on it.
    QQuickItem *revert = named(tags, QStringLiteral("tagEditorRevert_title"));
    QVERIFY(revert != nullptr);
    QTRY_VERIFY(revert->isVisible());
    // The style's, which follows the platform's hover effects: the
    // offscreen platform has none.
    QVERIFY(revert->setProperty("hoverEnabled", true));
    QTest::mouseMove(tags, sceneRect(revert).center().toPoint());
    QTRY_VERIFY(revert->property("hovered").toBool());
    QVERIFY(onlyOutlined(artist));

    // No field focused: hover outlines the field under the pointer again.
    table->forceActiveFocus();
    QTest::mouseMove(tags, sceneRect(album).center().toPoint());
    QTRY_VERIFY(onlyOutlined(album));
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsTitlesCanBeCheckedBeforeSaving_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
}

// The new titles can be checked before Save writes them: where the table
// scrolls sideways anyway, Title has all the room beside #, File Name and
// Disc, to the view's edge (it stayed 190 px beside an unchanged Artist), or
// beside # and File Name where that leaves it less than 128 px, or
// about 160 px to scroll to where that room is less than its least, 100 px
// scaled with the font. An unchanged cell that is cut gives its whole
// value in its tooltip. An edit of no field moves a column:
// #, Year and Disc keep the room of their header's Revert (they took it as
// they were typed in, and every column moved up to 14 px).
void UiDialogsTest::editTagsTitlesCanBeCheckedBeforeSaving() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPending(table));
    const auto column = [tags](const QString &key) {
        return named(tags, QStringLiteral("tagEditorColumn_") + key);
    };
    const QStringList keys{QStringLiteral("trackNo"), QStringLiteral("fileName"), QStringLiteral("title"),
                           QStringLiteral("artist"), QStringLiteral("album"), QStringLiteral("genre"),
                           QStringLiteral("year"), QStringLiteral("discNo"), QStringLiteral("formatKind"),
                           QStringLiteral("directory")};
    QQuickItem *title = column(QStringLiteral("title"));
    QVERIFY(title != nullptr);
    if (table->property("contentWidth").toReal() > table->width() + 0.5) {
        const qreal scale = qMax(1.0, pointSize / 10.0);
        QObject *dialog = main.window->findChild<QObject *>(QStringLiteral("tagEditorDialog"));
        const qreal inset = dialog->property("tableInset").toReal();
        const qreal left = table->width() - 2 * inset - column(QStringLiteral("trackNo"))->width()
            - column(QStringLiteral("fileName"))->width();
        // Disc, beside it, keeps its room where Title still has the 128 px
        // it keeps beside Disc, scaled with the font.
        const qreal disc = column(QStringLiteral("discNo"))->width();
        const qreal expected = left - disc >= 128 * scale ? left - disc
            : left < 100 * scale
            ? std::min(160 * scale, table->width() - 2 * inset - dialog->property("scrollBarClearance").toReal())
            : left;
        QVERIFY2(std::abs(title->width() - expected) <= 1.5,
                 qPrintable(QStringLiteral("Title %1, expected %2, room left %3").arg(title->width()).arg(expected).arg(left)));
    }

    // Typed in each field with a column, marked or applied, no column moves.
    QHash<QString, QRectF> placed;
    for (const QString &key : keys) {
        placed.insert(key, sceneRect(column(key)));
    }
    for (const QString &edited : {QStringLiteral("trackNo"), QStringLiteral("year"), QStringLiteral("discNo"),
                                  QStringLiteral("genre"), QStringLiteral("title")}) {
        QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_") + edited);
        QVERIFY(field != nullptr);
        field->forceActiveFocus();
        QTest::keyClick(tags, '3');
        QQuickItem *revert = named(tags, QStringLiteral("tagEditorColumnRevert_") + edited);
        QVERIFY(revert != nullptr);
        QTRY_VERIFY(revert->isVisible());
        QTRY_VERIFY(!layoutPending(revert) && !layoutPending(table));
        for (const QString &key : keys) {
            QVERIFY2(sceneRect(column(key)) == placed.value(key),
                     qPrintable(QStringLiteral("typing in %1 moved %2 to %3").arg(edited, key, describeItem(column(key)))));
        }
        // Its header whole beside its Revert, which is within its column.
        QQuickItem *label = itemsNamed(column(edited), QStringLiteral("tagEditorColumnLabel")).at(0);
        QTRY_VERIFY2(!label->property("truncated").toBool(), qPrintable(edited + describeItem(label)));
        QVERIFY2(sceneRect(column(edited)).adjusted(-0.5, -0.5, 0.5, 0.5).contains(sceneRect(revert)),
                 qPrintable(edited + describeItem(revert)));
    }

    // A saved value too long for its column is whole in the cell's tooltip,
    // a tag's as a file name's.
    const QString value = QStringLiteral("The Extraordinarily Long-Named Interlude Between Two Rooms, Extended");
    main.editor.setCell(1, QStringLiteral("title"), value);
    main.editor.setCell(1, QStringLiteral("album"), value);
    main.editor.m_tableModel.applySaveResults({}, {main.editor.loadedPaths().at(1)});
    for (const QString &key : {QStringLiteral("title"), QStringLiteral("album")}) {
        QQuickItem *cut = nullptr;
        for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_") + key)) {
            if (cell->property("text").toString() == value) {
                cut = cell;
            }
        }
        QVERIFY2(cut != nullptr, qPrintable(key));
        QTRY_VERIFY(cut->property("truncated").toBool());
        QCOMPARE(cut->property("toolTipText").toString(), value);
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsShowsEachChangeWhole_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// What Save will write reads without hovering: a committed change wraps in
// its column and its row grows, so scrolled into view it is whole, clear of
// the scroll bars (at 1000 px five of twelve new titles were cut, and at
// 24 pt six, each read in its tooltip). An unchanged value keeps one line,
// and the row's other cells and its mark stand on the first. Typing changes
// no row's height and no column moves; a revert gives one line back.
void UiDialogsTest::editTagsShowsEachChangeWhole() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    const qreal rowHeight = dialog->property("tableRowHeight").toReal();
    auto *content = qvariant_cast<QQuickItem *>(table->property("contentItem"));
    QVERIFY(content != nullptr);

    const QStringList keys{QStringLiteral("trackNo"), QStringLiteral("fileName"), QStringLiteral("title"),
                           QStringLiteral("artist"), QStringLiteral("album"), QStringLiteral("genre"),
                           QStringLiteral("year"), QStringLiteral("discNo"), QStringLiteral("formatKind"),
                           QStringLiteral("directory")};
    // Each column's left edge among the columns, and its width.
    const auto placed = [&]() {
        QList<std::pair<qreal, qreal>> all;
        for (const QString &key : keys) {
            QQuickItem *column = named(tags, QStringLiteral("tagEditorColumn_") + key);
            all.push_back({sceneRect(column).left() + table->property("contentX").toReal(), column->width()});
        }
        return all;
    };
    const auto loaded = placed();
    // The row at `index`, scrolled into view, and its cell of `key`.
    const auto rowAt = [&](int index) -> QQuickItem * {
        evaluate(table, QStringLiteral("positionViewAtIndex(%1, ListView.Contain)").arg(index));
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && row->property("index").toInt() == index) {
                return row;
            }
        }
        return nullptr;
    };
    const auto cellAt = [&](int index, const QString &key) -> QQuickItem * {
        return itemNamed(rowAt(index), QStringLiteral("tagEditorCell_") + key);
    };
    const auto heightOf = [&](int index) {
        QQuickItem *row = rowAt(index);
        return row != nullptr ? row->height() : -1.0;
    };
    // A row's height without changes: a line's, or its file name's as it
    // wraps.
    const auto unchangedHeightOf = [&](int index) {
        QQuickItem *name = cellAt(index, QStringLiteral("fileName"));
        return name != nullptr ? std::max(rowHeight, name->height()) : -1.0;
    };
    // Where the first line of a cell's text is drawn, to its baseline.
    const auto firstBaseline = [](QQuickItem *cell) { return sceneRect(cell).top() + cell->baselineOffset(); };
    // Whether the change in the row's cell of `key` reads whole, in view.
    const auto checkWhole = [&](int index, const QString &key, const QString &value) {
        QQuickItem *cell = nullptr;
        QTRY_VERIFY((cell = cellAt(index, key)) != nullptr && cell->property("text").toString() == value);
        QTRY_VERIFY(!layoutPendingUnder(table));
        QVERIFY((cell = cellAt(index, key)) != nullptr);
        const QString at = QStringLiteral("row %1, %2: ").arg(index).arg(key) + describeItem(cell);
        QVERIFY2(!cell->property("truncated").toBool(), qPrintable(at));
        const qreal left = cell->property("leftPadding").toReal();
        const qreal textWidth = cell->property("contentWidth").toReal();
        QVERIFY2(textWidth <= cell->width() - left - cell->property("rightPadding").toReal() + 0.5, qPrintable(at));
        QVERIFY2(cell->property("contentHeight").toReal() <= cell->height() + 0.5, qPrintable(at));

        // In view sideways too: where it was, or with the column at its
        // left, beside # and File Name where they stay in view.
        QRectF view = sceneRect(table);
        const qreal pinned = dialog->property("pinsColumns").toBool() && !evaluate(cell, QStringLiteral("pinned")).toBool()
            ? dialog->property("pinnedWidth").toReal() : 0;
        if (sceneRect(cell).left() + left + textWidth > view.right()) {
            const qreal x = cell->mapRectToItem(content, QRectF(0, 0, cell->width(), cell->height())).left();
            table->setProperty("contentX",
                               std::min(x - pinned, table->property("contentWidth").toReal() - table->width()));
        }
        // Its row holds it whole once it is in view, and may then need
        // scrolling to show all of it.
        QTRY_VERIFY(!layoutPendingUnder(table));
        QVERIFY((cell = cellAt(index, key)) != nullptr);
        QQuickItem *row = rowAt(index);
        QVERIFY2(cell->height() <= row->height() + 0.5, qPrintable(at));
        const QRectF drawn = sceneRect(cell);
        view.setTop(view.top() + rowHeight);
        QVERIFY2(drawn.top() >= view.top() - 0.5 && drawn.bottom() <= view.bottom() + 0.5
                     && drawn.left() >= view.left() - 0.5 && drawn.left() + left + textWidth <= view.right() + 0.5,
                 qPrintable(at + QStringLiteral(" outside ") + describeRect(view)));
        auto *across = qvariant_cast<QQuickItem *>(evaluate(table, QStringLiteral("ScrollBar.horizontal")));
        QVERIFY(across != nullptr);
        if (table->property("contentWidth").toReal() > table->width() + 0.5) {
            QVERIFY2(drawn.bottom() <= sceneRect(across).top() + 0.5, qPrintable(at + QStringLiteral(" under its bar")));
        }
        auto *down = qvariant_cast<QQuickItem *>(evaluate(table, QStringLiteral("ScrollBar.vertical")));
        QVERIFY(down != nullptr);
        if (down->isVisible()) {
            QVERIFY2(drawn.left() + left + textWidth <= sceneRect(down).left() + 0.5,
                     qPrintable(at + QStringLiteral(" under the vertical bar")));
        }
        table->setProperty("contentX", 0);
    };

    if (width >= 1600 && table->property("contentWidth").toReal() > table->width() + 0.5) {
        QQuickItem *title = named(tags, QStringLiteral("tagEditorColumn_title"));
        QVERIFY2(sceneRect(title).right() <= sceneRect(table).right(), qPrintable(describeItem(title)));
    }
    main.editor.selectAllRows();
    const QList<QVariant> selected = main.editor.selectedRows();
    const QString album = QStringLiteral("Loose Ends: Home Recordings, Rehearsals and the Harbour Hall Concert");
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
        main.editor.setCell(i, QStringLiteral("discNo"), i < 6 ? QStringLiteral("1") : QStringLiteral("2"));
    }
    main.editor.setCell(2, QStringLiteral("album"), album);
    main.editor.notifyRowMutation();
    for (int i = 0; i < retitledBatch().size(); ++i) {
        checkWhole(i, QStringLiteral("title"), retitledBatch().at(i).second);
        QVERIFY(!QTest::currentTestFailed());
        checkWhole(i, QStringLiteral("discNo"), i < 6 ? QStringLiteral("1") : QStringLiteral("2"));
        QVERIFY(!QTest::currentTestFailed());
    }
    checkWhole(2, QStringLiteral("album"), album);
    QVERIFY(!QTest::currentTestFailed());
    QCOMPARE(main.editor.selectedRows().size(), selected.size());
    QVERIFY2(placed() == loaded, "the commit moved a column");

    // A row is as tall as the tallest text in view: a change scrolled out
    // of view leaves no empty room in it.
    table->setProperty("contentX", 0);
    const auto inView = [&](QQuickItem *cell) {
        return cell != nullptr
            && sceneRect(cell).left() + cell->property("leftPadding").toReal() + 1 < sceneRect(table).right();
    };
    for (int i = 0; i < retitledBatch().size(); ++i) {
        QQuickItem *row = rowAt(i);
        QVERIFY(row != nullptr);
        qreal tallest = rowHeight;
        for (const QString &key : keys) {
            QQuickItem *cell = cellAt(i, key);
            if (inView(cell)) {
                tallest = std::max(tallest, cell->height());
            }
        }
        QVERIFY2(std::abs(row->height() - tallest) <= 0.5,
                 qPrintable(QStringLiteral("row %1 is %2 px for %3 px in view").arg(i).arg(row->height()).arg(tallest)));
    }

    for (int i = 0; i < retitledBatch().size(); ++i) {
        QQuickItem *row = rowAt(i);
        QVERIFY(row != nullptr);
        QQuickItem *titled = cellAt(i, QStringLiteral("title"));
        for (const QString &key : keys) {
            QQuickItem *cell = cellAt(i, key);
            const QString at = QStringLiteral("row %1, %2: ").arg(i).arg(key) + describeItem(cell);
            if (!cell->property("text").toString().isEmpty()) {
                QVERIFY2(std::abs(firstBaseline(cell) - firstBaseline(titled)) <= 1.0, qPrintable(at));
            }
            if (key == QStringLiteral("fileName")) {
                QVERIFY2(cell->property("lineCount").toInt() <= 3, qPrintable(at));
            } else if (key != QStringLiteral("title") && key != QStringLiteral("discNo")
                       && !(i == 2 && key == QStringLiteral("album"))) {
                QCOMPARE(cell->property("lineCount").toInt(), 1);
            }
        }
        QQuickItem *mark = itemNamed(row, QStringLiteral("tagEditorRowModifiedMark"));
        QVERIFY(mark != nullptr && mark->isVisible());
        QVERIFY(std::abs(sceneRect(mark).center().y() - (sceneRect(row).top() + rowHeight / 2)) <= 1.0);
    }

    // An unchanged value is one line, whole in its tooltip.
    QQuickItem *kept = cellAt(5, QStringLiteral("album"));
    QVERIFY(kept != nullptr);
    if (kept->property("truncated").toBool()) {
        QCOMPARE(kept->property("toolTipText").toString(), kept->property("text").toString());
    }

    // Typed, over a change that wraps and over one that doesn't, no row
    // grows or shrinks until the text is applied.
    for (const int index : {1, 7}) {
        table->forceActiveFocus();
        main.editor.setSelectedRows({index});
        QList<qreal> heights;
        for (int i = 0; i < retitledBatch().size(); ++i) {
            heights.push_back(heightOf(i));
        }
        QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_title"));
        QVERIFY(field != nullptr);
        field->forceActiveFocus();
        const QString committed = field->property("text").toString();
        QTest::keyClick(tags, Qt::Key_End);
        const QString added = QStringLiteral(" and Every Encore That Followed It Until the Lights Went Out");
        for (const QChar &typed : added) {
            QTest::keyClick(tags, typed.toLatin1());
        }
        QTRY_COMPARE(cellAt(index, QStringLiteral("title"))->property("text").toString(), committed + added);
        QTRY_VERIFY(!layoutPendingUnder(table));
        for (int i = 0; i < retitledBatch().size(); ++i) {
            QCOMPARE(heightOf(i), heights.at(i));
        }
        QVERIFY2(placed() == loaded, "typing moved a column");
        table->forceActiveFocus();
        checkWhole(index, QStringLiteral("title"), committed + added);
        QVERIFY(!QTest::currentTestFailed());
        QVERIFY(heightOf(index) > heights.at(index) || cellAt(index, QStringLiteral("title"))->property("lineCount").toInt() == 1
                || !inView(cellAt(index, QStringLiteral("title"))));
        QCOMPARE(main.editor.selectedRows(), QVariantList{index});

        // The field's Revert: that row's title as its file has it.
        main.editor.revertBulkField(QStringLiteral("title"));
        QTRY_COMPARE(cellAt(index, QStringLiteral("title"))->property("text").toString(), QStringLiteral("Brief Signal"));
        QTRY_COMPARE(heightOf(index), unchangedHeightOf(index));
    }

    // And the columns': every row one line again, or its file name's two.
    main.editor.revertField(QStringLiteral("title"));
    main.editor.revertField(QStringLiteral("album"));
    for (int i = 0; i < retitledBatch().size(); ++i) {
        QTRY_COMPARE(heightOf(i), unchangedHeightOf(i));
        QCOMPARE(cellAt(i, QStringLiteral("title"))->property("text").toString(), QStringLiteral("Brief Signal"));
    }
    QVERIFY2(placed() == loaded, "the revert moved a column");
    QVERIFY(closeTagEditor(main));
}

// A thousand wrapped rows cost what those in view do: the table makes no
// more rows than it shows and a little over, scrolls to the last, whole,
// and stays scrolled where it was as a commit or a revert resizes them.
void UiDialogsTest::editTagsGivesTheTagsRoomToTitleAndFileName_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
}

// Artist, Album and Genre are as wide as what they held as the files
// loaded, their header or their least, and no wider: the room goes to
// Title, then File Name, then Folder (at 1600 px Artist and Album were
// half empty beside new titles three lines tall and cut file names).
// From a 1600 px main window the batch's new titles take two lines at
// most, and its file names are whole. No column moves as they are
// committed.
void UiDialogsTest::editTagsGivesTheTagsRoomToTitleAndFileName() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    const qreal scale = std::max(1.0, pointSize / 10.0);
    const QStringList keys{QStringLiteral("trackNo"), QStringLiteral("fileName"), QStringLiteral("title"),
                           QStringLiteral("artist"), QStringLiteral("album"), QStringLiteral("genre"),
                           QStringLiteral("year"), QStringLiteral("discNo"), QStringLiteral("formatKind"),
                           QStringLiteral("directory")};
    const auto column = [tags](const QString &key) { return named(tags, QStringLiteral("tagEditorColumn_") + key); };
    const auto describeColumns = [&]() {
        QStringList all;
        for (const QString &key : keys) {
            all << QStringLiteral("%1 %2").arg(key).arg(column(key)->width());
        }
        return all.join(QStringLiteral(", ")) + QStringLiteral(" in ") + describeItem(table);
    };
    const auto cellsOf = [&](const QString &key) {
        QList<QQuickItem *> cells;
        for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_") + key)) {
            if (cell->isVisible() && tagEditorRowOf(cell)->isVisible()) {
                cells << cell;
            }
        }
        return cells;
    };
    const qreal revertRoom = dialog->property("columnRevertRoom").toReal();
    const QList<std::tuple<QString, QString, qreal>> giving{{QStringLiteral("artist"), QStringLiteral("Orchid Static"), 100},
                                                            {QStringLiteral("album"), QStringLiteral("Loose Ends"), 100},
                                                            {QStringLiteral("genre"), QStringLiteral("Electronic"), 70}};
    for (const auto &[key, value, least] : giving) {
        QList<QQuickItem *> cells = cellsOf(key);
        QVERIFY(!cells.isEmpty());
        const qreal text = QFontMetricsF(cells.first()->property("font").value<QFont>()).horizontalAdvance(value);
        QQuickItem *label = itemsNamed(column(key), QStringLiteral("tagEditorColumnLabel")).at(0);
        const qreal most = std::max({least * scale, label->implicitWidth() + 8 + revertRoom, text + 2 * 8 + 2});
        QVERIFY2(column(key)->width() <= std::ceil(most) + 1,
                 qPrintable(QStringLiteral("%1 wider than %2: ").arg(key).arg(most) + describeColumns()));
        for (QQuickItem *cell : cells) {
            QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell) + describeColumns()));
        }
    }

    QHash<QString, QRectF> placed;
    for (const QString &key : keys) {
        placed.insert(key, sceneRect(column(key)));
    }
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(table));
    for (const QString &key : keys) {
        QVERIFY2(sceneRect(column(key)) == placed.value(key),
                 qPrintable(QStringLiteral("the commit moved %1: ").arg(key) + describeColumns()));
    }
    if (width < 1600 || pointSize > 10) {
        QVERIFY(closeTagEditor(main));
        return;
    }
    QVERIFY2(table->property("contentWidth").toReal() <= table->width() + 0.5, qPrintable(describeColumns()));
    table->setProperty("contentY", -1e6);
    for (int index = 0; index < retitledBatch().size(); ++index) {
        evaluate(table, QStringLiteral("positionViewAtIndex(%1, ListView.Contain)").arg(index));
        QTRY_VERIFY(!layoutPendingUnder(table));
        for (QQuickItem *cell : cellsOf(QStringLiteral("title"))) {
            QVERIFY2(cell->property("lineCount").toInt() <= 2, qPrintable(describeItem(cell) + describeColumns()));
        }
        for (QQuickItem *cell : cellsOf(QStringLiteral("fileName"))) {
            QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell) + describeColumns()));
        }
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsGivesTheTableRoomAtLargeFonts_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
}

// At large fonts the fields' column is as narrow as its labels, a field
// that shows a name of some 12 characters, and Track and Disc with
// "Mixed" whole need, so the table has the rest: at 24 pt it took 540 px
// of a 1600 px window, Title had 329 px and its titles took four lines.
// Where the column is narrower than a pair on one line, the total is on a
// line of its own under the number, as wide and 4 px under it, with "of"
// before it where the labels end, and Tab still goes from the number to
// its total. A wrapped value's last line has room under it that grows with
// the font, clear of the current row's ring. With the default font,
// nothing changes: the fields are 19 grid units wide, each pair on one
// line.
void UiDialogsTest::editTagsGivesTheTableRoomAtLargeFonts() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    main.editor.selectAllRows();
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(tags->contentItem()));
    QQuickItem *fields = visibleNamed(tags, QStringLiteral("tagEditorFields"));
    QVERIFY(fields != nullptr);
    const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    const qreal smallSpacing = evaluate(dialog, QStringLiteral("Kirigami.Units.smallSpacing")).toReal();
    const auto field = [&](const QString &key) { return visibleNamed(tags, QStringLiteral("tagEditorField_") + key); };
    QQuickItem *titleField = field(QStringLiteral("title"));
    QVERIFY(titleField != nullptr);
    const QString at = QStringLiteral("fields %1 wide, table %2").arg(fields->width()).arg(table->width());
    if (pointSize <= 10) {
        QCOMPARE(fields->width(), 19 * gridUnit);
    } else {
        // 435 px with the test's font, from 540.
        QVERIFY2(fields->width() <= 440, qPrintable(at));
        QVERIFY2(table->width() >= width - 2 * dialog->property("contentPadding").toReal() - 440
                                       - dialog->property("contentSpacing").toReal() - 2.5,
                 qPrintable(at));
        if (width == 1600) {
            QQuickItem *title = named(tags, QStringLiteral("tagEditorColumn_title"));
            QVERIFY2(title->width() >= 370, qPrintable(at + QStringLiteral(", Title %1").arg(title->width())));
        }
        // An artist's name whole in its field.
        QQuickItem *artist = field(QStringLiteral("artist"));
        QVERIFY(artist != nullptr);
        QVERIFY2(artist->property("contentWidth").toReal()
                     <= artist->width() - artist->property("leftPadding").toReal()
                            - artist->property("rightPadding").toReal() + 0.5,
                 qPrintable(describeItem(artist)));
    }
    for (const auto &[number, total] : {std::pair{QStringLiteral("trackNo"), QStringLiteral("totalTracks")},
                                        std::pair{QStringLiteral("discNo"), QStringLiteral("totalDiscs")}}) {
        QQuickItem *of = visibleNamed(tags, QStringLiteral("tagEditorOf_") + number);
        QQuickItem *numberField = field(number);
        QQuickItem *totalField = field(total);
        QQuickItem *label = visibleNamed(tags, QStringLiteral("tagEditorLabel_") + number);
        QVERIFY2(of && numberField && totalField && label, qPrintable(number));
        const QRectF numberAt = sceneRect(numberField);
        const QRectF totalAt = sceneRect(totalField);
        // The number where the other fields are.
        QCOMPARE(numberAt.left(), sceneRect(titleField).left());
        if (pointSize <= 10) {
            QCOMPARE(totalAt.top(), numberAt.top());
            QCOMPARE(sceneRect(of).left() - numberAt.right(), smallSpacing);
            QCOMPARE(totalAt.right(), sceneRect(titleField).right());
            continue;
        }
        QCOMPARE(totalAt.left(), numberAt.left());
        QCOMPARE(totalAt.right(), numberAt.right());
        QCOMPARE(numberAt.right(), sceneRect(titleField).right());
        QCOMPARE(totalAt.top() - numberAt.bottom(), smallSpacing);
        QVERIFY2(std::abs(sceneRect(of).right() - sceneRect(label).right()) <= 1.0,
                 qPrintable(describeItem(of) + describeItem(label)));
        QVERIFY2(std::abs(sceneRect(of).center().y() - totalAt.center().y()) <= 1.0, qPrintable(describeItem(of)));
        QVERIFY(sceneRect(of).right() < totalAt.left());
        // Tab goes on from the number to its total.
        numberField->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(tags, Qt::Key_Tab);
        QTRY_VERIFY2(totalField->hasActiveFocus(), qPrintable(number));
    }
    // A wrapped title's last line: 4 px over the row's foot with the
    // default font, 10 px at 24 pt, where the ring is 2 px.
    int wrapped = 0;
    for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_title"))) {
        if (!cell->isVisible() || cell->property("lineCount").toInt() < 2) {
            continue;
        }
        ++wrapped;
        const qreal under = cell->height() - cell->property("topPadding").toReal()
            - cell->property("contentHeight").toReal();
        QVERIFY2(std::abs(under - (pointSize <= 10 ? 4.0 : 10.0)) <= 1.0,
                 qPrintable(QStringLiteral("%1 px under: ").arg(under) + describeItem(cell)));
        QCOMPARE(cell->property("topPadding").toReal(), dialog->property("cellLineInset").toReal());
    }
    QVERIFY(wrapped > 0);
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsFileNameWrapsBeforeItIsCut_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// A file name too long for its column wraps to a second line before it is
// cut, and its row grows by it as by a wrapped change: at 1000 px the
// batch's first name read "01 - Overture for Strings and a ..." beside a
// title that had made the row two lines tall. A name that fits keeps one
// line and its row's height; one still too long for three lines is cut at
// its end, whole in its tooltip.
void UiDialogsTest::editTagsFileNameWrapsBeforeItIsCut() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QList<QStringList> files;
    for (const auto &[fileName, title] : retitledBatch()) {
        files.push_back({fileName, QStringLiteral("Brief Signal"), QStringLiteral("Orchid Static"),
                         QStringLiteral("Loose Ends")});
    }
    const QString unbroken = QStringLiteral("13-") + QString(QLatin1Char('x')).repeated(160) + QStringLiteral(".flac");
    files.push_back({unbroken, QStringLiteral("Brief Signal"), QStringLiteral("Orchid Static"),
                     QStringLiteral("Loose Ends")});
    QQuickWindow *tags = openTagEditor(main, tagRowsWith(files));
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    const qreal rowHeight = dialog->property("tableRowHeight").toReal();
    const auto rowAt = [&](int index) -> QQuickItem * {
        evaluate(table, QStringLiteral("positionViewAtIndex(%1, ListView.Contain)").arg(index));
        if (!QTest::qWaitFor([&]() { return !layoutPendingUnder(table); })) {
            return nullptr;
        }
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && row->property("index").toInt() == index) {
                return row;
            }
        }
        return nullptr;
    };
    const auto cellOf = [](QQuickItem *row, const QString &key) {
        return itemNamed(row, QStringLiteral("tagEditorCell_") + key);
    };
    // Each name: three lines at most, as many as it needs, in a row as tall
    // as its tallest cell; cut only past three, with its tooltip.
    bool retitled = false;
    const auto checkNames = [&]() {
        for (int index = 0; index < files.size(); ++index) {
            QQuickItem *row = rowAt(index);
            QVERIFY(row != nullptr);
            QQuickItem *name = cellOf(row, QStringLiteral("fileName"));
            QVERIFY(name != nullptr);
            const QString at = QStringLiteral("row %1: ").arg(index) + describeItem(name);
            const qreal room = name->width() - name->property("leftPadding").toReal()
                - name->property("rightPadding").toReal();
            const qreal needs = QFontMetricsF(name->property("font").value<QFont>()).horizontalAdvance(files.at(index).at(0));
            const int lines = name->property("lineCount").toInt();
            QCOMPARE(name->property("text").toString(), files.at(index).at(0));
            // (Within a pixel of its room, the layout may go either way.)
            QVERIFY2(std::abs(needs - room) < 1 || (needs <= room ? lines == 1 : lines >= 2 && lines <= 3),
                     qPrintable(at));
            QVERIFY2(name->property("contentHeight").toReal() <= name->height() - name->property("topPadding").toReal() + 0.5,
                     qPrintable(at));
            QVERIFY2(name->height() <= row->height() + 0.5, qPrintable(at + describeItem(row)));
            qreal tallest = rowHeight;
            for (const QString &key : {QStringLiteral("trackNo"), QStringLiteral("fileName"), QStringLiteral("title"),
                                       QStringLiteral("artist"), QStringLiteral("album")}) {
                QQuickItem *cell = cellOf(row, key);
                if (cell != nullptr && cell->isVisible()
                    && sceneRect(cell).left() + cell->property("leftPadding").toReal() + 1 < sceneRect(table).right()) {
                    tallest = std::max(tallest, cell->height());
                }
            }
            QVERIFY2(std::abs(row->height() - tallest) <= 0.5, qPrintable(at + describeItem(row)));
            if (index == files.size() - 1) {
                QVERIFY2(name->property("truncated").toBool(), qPrintable(at));
                QCOMPARE(name->property("toolTipText").toString(), unbroken);
            } else if (lines == 1 && !retitled) {
                QVERIFY2(row->height() == rowHeight, qPrintable(at + describeItem(row)));
            }
            if (!name->property("truncated").toBool()) {
                QVERIFY2(name->property("toolTipText").toString().isEmpty(), qPrintable(at));
            }
            // It starts on the row's first line, as the other cells do.
            QQuickItem *title = cellOf(row, QStringLiteral("title"));
            QVERIFY2(std::abs(sceneRect(name).top() + name->baselineOffset()
                              - (sceneRect(title).top() + title->baselineOffset())) <= 1.0,
                     qPrintable(at + describeItem(title)));
        }
    };
    checkNames();
    QVERIFY(!QTest::currentTestFailed());

    // Retitled, the batch's first name takes the second line its title
    // made: "01 - Overture for Strings and a / Distant Thunderstorm.flac".
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    main.editor.notifyRowMutation();
    retitled = true;
    QTRY_VERIFY(!layoutPendingUnder(table));
    checkNames();
    QVERIFY(!QTest::currentTestFailed());
    if (pointSize <= 10 && width <= 1000) {
        QQuickItem *row = rowAt(0);
        QVERIFY(row != nullptr);
        QQuickItem *name = cellOf(row, QStringLiteral("fileName"));
        QQuickItem *title = cellOf(row, QStringLiteral("title"));
        QCOMPARE(name->property("lineCount").toInt(), 2);
        QVERIFY2(!name->property("truncated").toBool(), qPrintable(describeItem(name)));
        QCOMPARE(title->property("lineCount").toInt(), 2);
        QCOMPARE(row->height(), title->height());
    }
    QVERIFY(closeTagEditor(main));
}


void UiDialogsTest::editTagsFileNameKeepsItsEndAtLargeFonts_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::addColumn<bool>("allWhole");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000 << true;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000 << false;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600 << true;
}

// A file name takes a third line before it is cut: at 24 pt in a 1600 px
// window the retitled batch's first name read "01 - Overture for Strings /
// and a Distant Thunderst…", its ".flac" gone, beside a title that had
// made the row three lines tall. There every name of the batch reads
// whole, its row as tall as it; in a narrower window a name is cut only
// at the end of its third line, as one too long for three always is.
void UiDialogsTest::editTagsFileNameKeepsItsEndAtLargeFonts() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    QFETCH(bool, allWhole);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QList<QStringList> files;
    for (const auto &[fileName, title] : retitledBatch()) {
        files.push_back({fileName, QStringLiteral("Brief Signal"), QStringLiteral("Orchid Static"),
                         QStringLiteral("Loose Ends")});
    }
    const QString unbroken = QStringLiteral("13-") + QString(QLatin1Char('x')).repeated(400) + QStringLiteral(".flac");
    files.push_back({unbroken, QStringLiteral("Brief Signal"), QStringLiteral("Orchid Static"),
                     QStringLiteral("Loose Ends")});
    QQuickWindow *tags = openTagEditor(main, tagRowsWith(files));
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(table));
    const auto rowAt = [&](int index) -> QQuickItem * {
        evaluate(table, QStringLiteral("positionViewAtIndex(%1, ListView.Contain)").arg(index));
        if (!QTest::qWaitFor([&]() { return !layoutPendingUnder(table); })) {
            return nullptr;
        }
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && row->property("index").toInt() == index) {
                return row;
            }
        }
        return nullptr;
    };
    int mostLines = 0;
    for (int index = 0; index < files.size(); ++index) {
        QQuickItem *row = rowAt(index);
        QVERIFY(row != nullptr);
        QQuickItem *name = itemNamed(row, QStringLiteral("tagEditorCell_fileName"));
        QVERIFY(name != nullptr);
        const QString at = QStringLiteral("row %1: ").arg(index) + describeItem(name);
        const int lines = name->property("lineCount").toInt();
        QVERIFY2(lines <= 3, qPrintable(at));
        QVERIFY2(name->property("contentHeight").toReal() <= name->height() - name->property("topPadding").toReal() + 0.5,
                 qPrintable(at));
        QVERIFY2(name->height() <= row->height() + 0.5, qPrintable(at + describeItem(row)));
        if (index == files.size() - 1) {
            QCOMPARE(lines, 3);
            QVERIFY2(name->property("truncated").toBool(), qPrintable(at));
            QCOMPARE(name->property("toolTipText").toString(), unbroken);
        } else {
            if (name->property("truncated").toBool()) {
                QVERIFY2(!allWhole && lines == 3, qPrintable(at));
            } else {
                QVERIFY2(name->property("toolTipText").toString().isEmpty(), qPrintable(at));
            }
            mostLines = std::max(mostLines, lines);
        }
    }
    // The name that was cut takes its third line.
    if (pointSize >= 24) {
        QCOMPARE(mostLines, 3);
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsDownBarStartsUnderTheHeader_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// The table's vertical bar runs from under its header to its foot, as the
// Configure Keyboard Shortcuts list's does, and clear of the sideways bar
// under the rows: it ran through the header row, its thumb level with the
// column names.
void UiDialogsTest::editTagsDownBarStartsUnderTheHeader() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(table));
    QQuickItem *header = visibleNamed(tags, QStringLiteral("tagEditorTableHeader"));
    QVERIFY(header != nullptr);
    // The table's bars, wherever they are parented.
    QQuickItem *down = nullptr;
    QQuickItem *across = nullptr;
    QList<QQuickItem *> pending{table->parentItem()};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeFirst();
        if (item->inherits("QQuickScrollBar")) {
            (item->property("orientation").toInt() == Qt::Vertical ? down : across) = item;
        }
        pending.append(item->childItems());
    }
    QVERIFY(down != nullptr && across != nullptr);
    QTRY_VERIFY(down->isVisible());
    QVERIFY(down->property("size").toReal() < 1.0);
    const QString at = describeItem(down) + QStringLiteral(" under ") + describeItem(header);
    QVERIFY2(std::abs(sceneRect(down).top() - sceneRect(header).bottom()) <= 0.5, qPrintable(at));
    QVERIFY2(std::abs(sceneRect(down).bottom() - sceneRect(table).bottom()) <= 0.5,
             qPrintable(at + QStringLiteral(" in ") + describeItem(table)));
    QVERIFY2(std::abs(sceneRect(down).right() - sceneRect(table).right()) <= 0.5,
             qPrintable(at + QStringLiteral(" in ") + describeItem(table)));
    if (across->isVisible()) {
        QVERIFY2(sceneRect(down).bottom() <= sceneRect(across).top() + 0.5,
                 qPrintable(at + QStringLiteral(" over ") + describeItem(across)));
    }
    // Its thumb reaches the foot when End takes the rows there.
    table->forceActiveFocus();
    QTest::keyClick(tags, Qt::Key_End);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QTRY_VERIFY(std::abs(down->property("position").toReal() + down->property("size").toReal() - 1.0) < 0.01);
    QVERIFY(closeTagEditor(main));
}

// Where the table scrolls down but not sideways, the vertical bar lies over
// the rows' right end: the text of the last column keeps clear of it, and
// the selection, hover and focus ring end at its lane, as in the library
// and the queue (the last column's text met the bar, and the selection ran
// under it).
void UiDialogsTest::editTagsRowsLeaveTheDownBarItsLane() {
    const ScopedNotoSans font(10);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    tags->resize(1600, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), 1600.0);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QVERIFY(dialog != nullptr);
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    main.editor.selectAllRows();
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(table));
    auto *down = qvariant_cast<QQuickItem *>(evaluate(table, QStringLiteral("ScrollBar.vertical")));
    QVERIFY(down != nullptr);
    QTRY_VERIFY(down->isVisible() && down->property("size").toReal() < 1.0);
    QVERIFY(!dialog->property("tableScrolls").toBool());
    const qreal barLeft = sceneRect(down).left();
    QVERIFY2(barLeft < sceneRect(table).right() - 1, qPrintable(describeItem(down)));

    const QList<QQuickItem *> backgrounds = itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRowBackground"));
    QVERIFY(!backgrounds.isEmpty());
    for (QQuickItem *background : backgrounds) {
        if (!background->isVisible()) {
            continue;
        }
        QVERIFY2(background->property("selected").toBool(), qPrintable(describeItem(background)));
        QVERIFY2(sceneRect(background).right() <= barLeft + 0.5, qPrintable(describeItem(background)));
    }
    // The column that ends at the view's edge, the last, keeps its text
    // clear of the bar.
    const QString edgeKey = dialog->property("scrollBarEdgeKey").toString();
    const qreal inset = dialog->property("tableInset").toReal();
    QQuickItem *edgeColumn = named(tags, QStringLiteral("tagEditorColumn_") + edgeKey);
    QVERIFY2(edgeColumn != nullptr, qPrintable(edgeKey));
    QVERIFY2(std::abs(sceneRect(edgeColumn).right() - (sceneRect(table).right() - inset)) <= 1.0,
             qPrintable(describeItem(edgeColumn)));
    const QList<QQuickItem *> edgeCells = itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_") + edgeKey);
    QVERIFY(!edgeCells.isEmpty());
    for (QQuickItem *cell : edgeCells) {
        QVERIFY2(sceneRect(cell).right() - cell->property("rightPadding").toReal() <= barLeft + 0.5,
                 qPrintable(describeItem(cell)));
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsSelectedRowsKeepTheirBoundaries_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// A selected row under another selected row has a 1 px rule across its
// top, inset 8 px from the row's ends, in its pinned cells as in the cells
// that scroll: with wrapped titles, a run of selected rows had no gap of
// text between them and read as one slab. A row alone in the selection,
// the first of a run and rows not selected have none, so the table at rest
// is as it was, and the current row's ring is the boundary beside it.
void UiDialogsTest::editTagsSelectedRowsKeepTheirBoundaries() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QVERIFY(table != nullptr && dialog != nullptr);
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    main.editor.notifyRowMutation();
    const qreal rowHeight = dialog->property("tableRowHeight").toReal();
    const bool pins = dialog->property("pinsColumns").toBool();
    const auto rows = [&]() {
        QList<QQuickItem *> shown;
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && sceneRect(row).intersects(sceneRect(table))) {
                shown.push_back(row);
            }
        }
        return shown;
    };
    const auto ruleOf = [](QQuickItem *row, const QString &background) -> QQuickItem * {
        QQuickItem *under = itemNamed(row, background);
        return under == nullptr ? nullptr : itemNamed(under, QStringLiteral("rowBackgroundSelectionRule"));
    };
    // Each row in view has a rule where it and the row above it are both
    // selected, and neither is the current row of a focused table; then
    // in the image, at the rule's place, its colour, in the pinned cells
    // and in those that scroll.
    int ruled = 0;
    int ruledWrapped = 0;
    const auto check = [&](const QSet<int> &selected, const QString &when) {
        ruled = 0;
        ruledWrapped = 0;
        QTRY_VERIFY(!layoutPendingUnder(table));
        const QImage shown = tags->grabWindow().convertToFormat(QImage::Format_RGB32);
        const qreal scale = shown.devicePixelRatio();
        const int current = table->hasActiveFocus() ? table->property("currentIndex").toInt() : -1;
        for (QQuickItem *row : rows()) {
            const int index = row->property("index").toInt();
            const QString where = when + QStringLiteral(", row %1").arg(index);
            const bool expected = selected.contains(index) && selected.contains(index - 1) && current != index
                && current != index - 1;
            const QRectF at = sceneRect(row);
            QQuickItem *rule = ruleOf(row, QStringLiteral("tagEditorRowBackground"));
            QVERIFY2(rule != nullptr, qPrintable(where));
            QCOMPARE(rule->isVisible(), expected);
            QQuickItem *pinnedRule = ruleOf(row, QStringLiteral("tagEditorPinnedRowBackground"));
            QVERIFY2(pinnedRule != nullptr, qPrintable(where));
            QCOMPARE(pinnedRule->isVisible(), expected && pins);
            // Rows whose top is in view, under the header and above the
            // sideways bar.
            if (!expected || at.top() < sceneRect(table).top() + rowHeight || at.top() + 2 > sceneRect(table).bottom()) {
                continue;
            }
            ++ruled;
            if (row->height() > rowHeight) {
                ++ruledWrapped;
            }
            const QRectF line = sceneRect(rule);
            QCOMPARE(line.top(), at.top());
            QCOMPARE(line.height(), 1.0);
            QQuickItem *background = itemNamed(row, QStringLiteral("tagEditorRowBackground"));
            QCOMPARE(line.left(), sceneRect(background).left() + 8.0);
            QCOMPARE(line.right(), sceneRect(background).right() - 8.0);
            const QColor color = rule->property("color").value<QColor>();
            const QColor tint = itemNamed(background, QStringLiteral("rowBackgroundTint"))->property("color").value<QColor>();
            const auto pixel = [&](qreal x, qreal y) { return QColor(shown.pixel(QPoint(int(x * scale), int(y * scale)))); };
            // Past the pinned cells, where the cells scroll, and under them.
            // Short of the down bar, which lies over the rows' right end.
            auto *down = qvariant_cast<QQuickItem *>(evaluate(table, QStringLiteral("ScrollBar.vertical")));
            const qreal right = std::min({sceneRect(table).right(), line.right(),
                                          down != nullptr && down->isVisible() ? sceneRect(down).left() : line.right()});
            QList<qreal> xs{right - 4.0};
            if (pins) {
                QCOMPARE(sceneRect(pinnedRule).left(), at.left() + table->property("contentX").toReal() + 8.0);
                xs.push_back(sceneRect(table).left() + 12.0);
            }
            for (const qreal x : xs) {
                QVERIFY2(channelDistance(pixel(x, line.top()), color) <= 2,
                         qPrintable(where + QStringLiteral(" at x %1: %2, not the rule's %3")
                                        .arg(x).arg(hex(pixel(x, line.top())), hex(color))));
                QVERIFY2(channelDistance(pixel(x, line.top() + 1), tint) <= 2,
                         qPrintable(where + QStringLiteral(" at x %1 under the rule: %2, not the tint's %3")
                                        .arg(x).arg(hex(pixel(x, line.top() + 1)), hex(tint))));
            }
        }
    };

    main.editor.selectAllRows();
    QSet<int> all;
    for (int i = 0; i < retitledBatch().size(); ++i) {
        all.insert(i);
    }
    check(all, QStringLiteral("all selected"));
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY2(ruled >= 2, qPrintable(QString::number(ruled)));
    // A wrapped row keeps its rule at its top.
    QVERIFY2(ruledWrapped >= 1, qPrintable(QString::number(ruledWrapped)));
    // Scrolled sideways, the pinned cells keep it over those that scroll
    // under them.
    if (pins && dialog->property("tableScrolls").toBool()) {
        table->setProperty("contentX", table->property("contentWidth").toReal() - table->width());
        QVERIFY(table->property("contentX").toReal() > 0);
        check(all, QStringLiteral("all selected, scrolled sideways"));
        if (QTest::currentTestFailed()) {
            return;
        }
        table->setProperty("contentX", 0);
    }

    // A row alone, and a run broken by a row not selected.
    main.editor.setSelectedRows({2});
    check({2}, QStringLiteral("one selected"));
    if (QTest::currentTestFailed()) {
        return;
    }
    main.editor.setSelectedRows({0, 1, 3});
    check({0, 1, 3}, QStringLiteral("a run and a row"));
    if (QTest::currentTestFailed()) {
        return;
    }
    // The current row of a focused table has its ring, and the row under
    // it no rule beside the ring.
    main.editor.setSelectedRows({0, 1, 2, 3});
    table->forceActiveFocus();
    table->setProperty("currentIndex", 1);
    QTRY_VERIFY(table->hasActiveFocus());
    check({0, 1, 2, 3}, QStringLiteral("row 1 current"));
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsKeysShowTheLastRowWhole_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// End, Ctrl+End, Page Down and Down show the row they reach whole, under
// the header, when the rows near the end wrap taller than the ones at the
// top: Qt's ListView stopped End short of the last row's foot, by an
// estimate made from the rows it had loaded (#751).
void UiDialogsTest::editTagsKeysShowTheLastRowWhole() {
    QFETCH(qreal, pointSize);
    const int width = 1000;
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    // Short one-line rows at the top, more than the view and its cache hold,
    // and then the batch twice, retitled, with long names: the rows near the
    // end wrap taller than the first ones.
    const int shortRows = 48;
    QList<std::pair<QString, QString>> batch;
    for (int i = 0; i < shortRows; ++i) {
        batch.push_back({QStringLiteral("%1.flac").arg(i + 1, 2, 10, QLatin1Char('0')), QString()});
    }
    for (int i = 0; i < 2; ++i) {
        for (const auto &[fileName, title] : retitledBatch()) {
            batch.push_back({QStringLiteral("%1 - %2").arg(batch.size() + 1).arg(fileName), title});
        }
    }
    QList<QStringList> files;
    for (const auto &file : batch) {
        files.push_back({file.first, QStringLiteral("Brief Signal"), QStringLiteral("Orchid Static"),
                         QStringLiteral("Loose Ends")});
    }
    QQuickWindow *tags = openTagEditor(main, tagRowsWith(files));
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    const int count = int(batch.size());
    for (int i = shortRows; i < count; ++i) {
        main.editor.setCell(i, QStringLiteral("title"), batch.at(i).second);
    }
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(table));
    QQuickItem *header = visibleNamed(tags, QStringLiteral("tagEditorTableHeader"));
    QVERIFY(header != nullptr);
    const auto rowAt = [&](int index) -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && row->property("index").toInt() == index) {
                return row;
            }
        }
        return nullptr;
    };
    // The row is whole between the header's foot and the table's.
    const auto whole = [&](int index) {
        QQuickItem *row = rowAt(index);
        return row != nullptr && sceneRect(row).top() >= sceneRect(header).bottom() - 0.5
            && sceneRect(row).bottom() <= sceneRect(table).bottom() + 0.5;
    };
    const auto describeRow = [&](int index) {
        QQuickItem *row = rowAt(index);
        return QStringLiteral("row %1 of %2: ").arg(index).arg(count)
            + (row != nullptr ? describeItem(row) : QStringLiteral("not made")) + QStringLiteral(" in ")
            + describeItem(table) + QStringLiteral(" under ") + describeItem(header);
    };
    // The first rows, which Qt estimates the rest from.
    QQuickItem *first = rowAt(0);
    QVERIFY(first != nullptr);
    const qreal firstHeight = first->height();

    // From the top each time, before Qt has made the rows near the end.
    const auto fromTheTop = [&]() {
        table->forceActiveFocus();
        QTest::keyClick(tags, Qt::Key_Home);
        QTRY_VERIFY(whole(0) && !layoutPendingUnder(table));
        QVERIFY2(rowAt(count - 1) == nullptr, qPrintable(describeRow(count - 1)));
    };
    for (const Qt::KeyboardModifiers modifiers : {Qt::KeyboardModifiers(Qt::NoModifier),
                                                  Qt::KeyboardModifiers(Qt::ControlModifier)}) {
        fromTheTop();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTest::keyClick(tags, Qt::Key_End, modifiers);
        QCOMPARE(table->property("currentIndex").toInt(), count - 1);
        QTRY_VERIFY(!layoutPendingUnder(table));
        QVERIFY2(whole(count - 1), qPrintable(describeRow(count - 1)));
        // At 24 pt the changes wrap; at 10 pt every row is one line.
        if (pointSize >= 24) {
            QVERIFY2(rowAt(count - 1)->height() > firstHeight, qPrintable(describeRow(count - 1)));
        }
    }

    fromTheTop();
    if (QTest::currentTestFailed()) {
        return;
    }
    for (int presses = 0; table->property("currentIndex").toInt() < count - 1 && presses < count; ++presses) {
        QTest::keyClick(tags, Qt::Key_PageDown);
        const int current = table->property("currentIndex").toInt();
        QTRY_VERIFY(!layoutPendingUnder(table));
        QVERIFY2(whole(current), qPrintable(describeRow(current)));
    }
    QCOMPARE(table->property("currentIndex").toInt(), count - 1);

    fromTheTop();
    if (QTest::currentTestFailed()) {
        return;
    }
    for (int index = 1; index < count; ++index) {
        QTest::keyClick(tags, Qt::Key_Down);
        QCOMPARE(table->property("currentIndex").toInt(), index);
        QTRY_VERIFY(!layoutPendingUnder(table));
        QVERIFY2(whole(index), qPrintable(describeRow(index)));
    }

    // Home, from the end, shows the first row whole again.
    QTest::keyClick(tags, Qt::Key_Home);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QVERIFY2(whole(0), qPrintable(describeRow(0)));
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsSetsChangedValuesInDemiBold_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
}

// The table tells a changed value from a kept one at the value: a change
// is DemiBold and a kept value regular, in one ink, as the form's labels
// are (the cells were alike, and only the row's mark and the column's
// header said a change was there). A value typed in turns DemiBold as it
// is applied, and a DemiBold change still reads whole.
void UiDialogsTest::editTagsSetsChangedValuesInDemiBold() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    const auto cellAt = [&](int index, const QString &key) -> QQuickItem * {
        evaluate(table, QStringLiteral("positionViewAtIndex(%1, ListView.Contain)").arg(index));
        if (!QTest::qWaitFor([&]() { return !layoutPendingUnder(table); })) {
            return nullptr;
        }
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && row->property("index").toInt() == index) {
                return itemNamed(row, QStringLiteral("tagEditorCell_") + key);
            }
        }
        return nullptr;
    };
    const auto weightOf = [](QQuickItem *cell) { return cell->property("font").value<QFont>().weight(); };

    // Rows 0 and 1 get new titles, and row 0 the widest track number its
    // column holds; row 2 keeps its title.
    main.editor.setCell(0, QStringLiteral("title"), retitledBatch().at(0).second);
    main.editor.setCell(1, QStringLiteral("title"), retitledBatch().at(1).second);
    main.editor.setCell(0, QStringLiteral("trackNo"), QStringLiteral("888"));
    main.editor.setCell(1, QStringLiteral("discNo"), QStringLiteral("88"));
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(table));
    QQuickItem *kept = cellAt(2, QStringLiteral("title"));
    QVERIFY(kept != nullptr);
    QCOMPARE(weightOf(kept), QFont::Normal);
    const QColor ink = kept->property("color").value<QColor>();
    for (const auto &[index, key] : QList<std::pair<int, QString>>{{0, QStringLiteral("title")},
                                                                   {1, QStringLiteral("title")},
                                                                   {0, QStringLiteral("trackNo")},
                                                                   {1, QStringLiteral("discNo")}}) {
        QQuickItem *cell = cellAt(index, key);
        QVERIFY(cell != nullptr);
        const QString at = QStringLiteral("row %1, %2: ").arg(index).arg(key) + describeItem(cell);
        QVERIFY2(weightOf(cell) == QFont::DemiBold, qPrintable(at));
        if (key == QStringLiteral("title")) {
            QVERIFY2(cell->property("color").value<QColor>() == ink, qPrintable(at));
        } else {
            QVERIFY2(cell->property("lineCount").toInt() == 1, qPrintable(at));
        }
        QVERIFY2(!cell->property("truncated").toBool(), qPrintable(at));
        QVERIFY2(cell->property("contentWidth").toReal()
                     <= cell->width() - cell->property("leftPadding").toReal() - cell->property("rightPadding").toReal() + 0.5,
                 qPrintable(at));
        QVERIFY2(cell->property("contentHeight").toReal() <= cell->height() + 0.5, qPrintable(at));
    }
    // The kept values beside them, and every other row's, stay regular.
    for (const QString &key : {QStringLiteral("fileName"), QStringLiteral("artist"), QStringLiteral("album")}) {
        QQuickItem *cell = cellAt(0, key);
        QVERIFY(cell != nullptr);
        QVERIFY2(weightOf(cell) == QFont::Normal, qPrintable(describeItem(cell)));
    }
    QCOMPARE(weightOf(cellAt(2, QStringLiteral("trackNo"))), QFont::Normal);

    // Typed into row 2's title, the value turns DemiBold as it is applied.
    table->forceActiveFocus();
    main.editor.setSelectedRows({2});
    QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_title"));
    QVERIFY(field != nullptr);
    field->forceActiveFocus();
    QTest::keyClick(tags, Qt::Key_End);
    QTest::keyClick(tags, Qt::Key_Space);
    QTest::keyClick(tags, 'x');
    QTRY_COMPARE(cellAt(2, QStringLiteral("title"))->property("text").toString(), QStringLiteral("Brief Signal x"));
    QTest::keyClick(tags, Qt::Key_Tab);
    QTRY_COMPARE(weightOf(cellAt(2, QStringLiteral("title"))), QFont::DemiBold);
    QCOMPARE(cellAt(2, QStringLiteral("title"))->property("color").value<QColor>(), ink);

    // A revert gives the regular weight back.
    main.editor.revertField(QStringLiteral("title"));
    QTRY_COMPARE(weightOf(cellAt(0, QStringLiteral("title"))), QFont::Normal);
    QCOMPARE(weightOf(cellAt(2, QStringLiteral("title"))), QFont::Normal);
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsSetsTypedValuesInDemiBold_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
}

// A value being typed is DemiBold in the table at once, as the row's mark,
// the column's heading and the field's label already show it changed: it
// stayed regular until it was committed. Its row keeps its height while it
// is typed, the value eliding within it, and other rows keep their weight.
void UiDialogsTest::editTagsSetsTypedValuesInDemiBold() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    const auto rowAt = [&](int index) -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && row->property("index").toInt() == index) {
                return row;
            }
        }
        return nullptr;
    };
    const auto titleAt = [&](int index) {
        QQuickItem *row = rowAt(index);
        return row != nullptr ? itemNamed(row, QStringLiteral("tagEditorCell_title")) : nullptr;
    };
    const auto weightOf = [](QQuickItem *cell) { return cell->property("font").value<QFont>().weight(); };
    QVERIFY(titleAt(2) != nullptr && titleAt(3) != nullptr);
    const qreal rowHeight = rowAt(2)->height();
    QCOMPARE(weightOf(titleAt(2)), QFont::Normal);

    table->forceActiveFocus();
    main.editor.setSelectedRows({2});
    QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_title"));
    QVERIFY(field != nullptr);
    field->forceActiveFocus();
    QTest::keyClick(tags, Qt::Key_End);
    for (const char c : QByteArray(" (Live at the Harbour Hall, Second Night, Encore)")) {
        QTest::keyClick(tags, c);
    }
    QTRY_COMPARE(titleAt(2)->property("text").toString(),
                 QStringLiteral("Brief Signal (Live at the Harbour Hall, Second Night, Encore)"));
    QTRY_VERIFY(!layoutPendingUnder(table));
    // Typed, not yet committed: DemiBold, on its one line.
    QQuickItem *typed = titleAt(2);
    QVERIFY2(weightOf(typed) == QFont::DemiBold, qPrintable(describeItem(typed)));
    QCOMPARE(typed->property("lineCount").toInt(), 1);
    QVERIFY2(typed->property("truncated").toBool(), qPrintable(describeItem(typed)));
    QCOMPARE(rowAt(2)->height(), rowHeight);
    QCOMPARE(weightOf(titleAt(3)), QFont::Normal);

    // Cleared again before it is committed, it is regular once more.
    QTest::keyClick(tags, 'a', Qt::ControlModifier);
    for (const char c : QByteArray("Brief Signal")) {
        QTest::keyClick(tags, c);
    }
    QTRY_COMPARE(weightOf(titleAt(2)), QFont::Normal);
    QCOMPARE(rowAt(2)->height(), rowHeight);
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsToolsButtonHasAGlyph_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Tools has a glyph, as Reload, Save and Cancel beside it have, at their
// size and in both Breeze themes, and stays a menu button with Breeze's
// arrow: without one, with its arrow, it read as a combo box.
void UiDialogsTest::editTagsToolsButtonHasAGlyph() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1000, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRows(2));
    QVERIFY(tags != nullptr);
    QQuickItem *tools = visibleNamed(tags, QStringLiteral("tagEditorToolsButton"));
    QQuickItem *reload = visibleNamed(tags, QStringLiteral("tagEditorReloadButton"));
    QVERIFY(tools != nullptr && reload != nullptr);
    const QString glyph = evaluate(tools, QStringLiteral("icon.name")).toString();
    QCOMPARE(glyph, QStringLiteral("tools-wizard"));
    QVERIFY(glyph != evaluate(reload, QStringLiteral("icon.name")).toString());
    for (const QString &side : {QStringLiteral("width"), QStringLiteral("height")}) {
        const qreal size = evaluate(tools, QStringLiteral("icon.") + side).toReal();
        QVERIFY2(size > 0, qPrintable(side));
        QCOMPARE(size, evaluate(reload, QStringLiteral("icon.") + side).toReal());
    }
    QCOMPARE(evaluate(tools, QStringLiteral("display")).toInt(),
             evaluate(reload, QStringLiteral("display")).toInt());
    QCOMPARE(evaluate(tools, QStringLiteral("Accessible.role")).toInt(), int(QAccessible::ButtonMenu));
    // It reads as one row with Reload: their heights alike.
    QCOMPARE(tools->height(), reload->height());
    const QString iconTheme = QIcon::themeName();
    const auto restoreTheme = qScopeGuard([&iconTheme] { QIcon::setThemeName(iconTheme); });
    for (const QString &theme : {QStringLiteral("breeze"), QStringLiteral("breeze-dark")}) {
        QIcon::setThemeName(theme);
        QVERIFY2(QIcon::hasThemeIcon(glyph), qPrintable(theme));
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsFolderKeepsItsEnd_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// A folder too long for its column is cut at its start, so the end of its
// name stays, where folders of one batch differ ("…Disc 1)", "…Disc 2)"):
// cut at the end, every row of a batch read "ferrous-ren…", and cut in the
// middle, the column held neither the album nor the disc. A file name is
// still cut at its end, keeping the track number and title, and either
// reads whole in its tooltip.
void UiDialogsTest::editTagsFolderKeepsItsEnd() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    const QString directory = QStringLiteral("/fixture/Orchid Static - Loose Ends (Deluxe Edition, Disc 2)");
    const QString fileName = QStringLiteral("01 - ") + QStringLiteral("Long Title ").repeated(30) + QStringLiteral(".flac");
    const QString path = directory + QLatin1Char('/') + fileName;
    const QByteArray rows = QJsonDocument(QJsonObject{
        {QStringLiteral("resolvedPaths"), QJsonArray{path}},
        {QStringLiteral("rows"), QJsonArray{QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("fileName"), fileName},
            {QStringLiteral("directory"), directory},
            {QStringLiteral("formatKind"), QStringLiteral("FLAC")},
            {QStringLiteral("title"), QStringLiteral("Brief Signal")},
            {QStringLiteral("artist"), QStringLiteral("Orchid Static")},
            {QStringLiteral("album"), QStringLiteral("Loose Ends")},
        }}}}).toJson(QJsonDocument::Compact);
    QQuickWindow *tags = openTagEditor(main, rows);
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QQuickItem *folder = visibleNamed(tags, QStringLiteral("tagEditorCell_directory"));
    QQuickItem *name = visibleNamed(tags, QStringLiteral("tagEditorCell_fileName"));
    QVERIFY(folder != nullptr && name != nullptr);
    QCOMPARE(folder->property("text").toString(), QStringLiteral("Orchid Static - Loose Ends (Deluxe Edition, Disc 2)"));
    // Cut at its start, the folder keeps the end of its name, "…Disc 2)",
    // where a batch's folders differ.
    QCOMPARE(folder->property("elide").toInt(), int(Qt::ElideLeft));
    QVERIFY2(folder->property("truncated").toBool(), qPrintable(describeItem(folder)));
    QCOMPARE(folder->property("lineCount").toInt(), 1);
    QCOMPARE(folder->property("toolTipText").toString(), directory);
    QCOMPARE(name->property("elide").toInt(), int(Qt::ElideRight));
    QVERIFY2(name->property("truncated").toBool(), qPrintable(describeItem(name)));
    QCOMPARE(name->property("toolTipText").toString(), fileName);
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsFolderShowsItsWholeName_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Folder holds a batch's folder name whole, where it is no wider than the
// column holds, before Title and File Name share the room: on the reviews'
// 2000 px screen, from a 1600 px main window, every row read "…amebatch",
// "ferrous-renamebatch" cut in the middle of a word, while File Name had
// room to spare. Where the table scrolls, the name is whole once scrolled
// to.
void UiDialogsTest::editTagsFolderShowsItsWholeName() {
    QFETCH(qreal, pointSize);
    QScreen *review = nullptr;
    for (QScreen *screen : QGuiApplication::screens()) {
        if (screen->name() == QLatin1String("Review")) {
            review = screen;
        }
    }
    if (review == nullptr) {
        // main() adds it to the offscreen platform, which the tests run on.
        QVERIFY(QGuiApplication::platformName() != QLatin1String("offscreen"));
        QSKIP("needs the offscreen platform's review screen; see main()");
    }
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QVERIFY(dialog != nullptr);
    const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    for (QQuickWindow *on : {main.window, windowOf(dialog)}) {
        on->setScreen(review);
        on->setPosition(review->geometry().topLeft() + QPoint(qCeil(gridUnit), qCeil(gridUnit)));
    }
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    QCOMPARE(tags->screen(), review);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(tags->contentItem()));
    int shown = 0;
    for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_directory"))) {
        if (!cell->isVisible()) {
            continue;
        }
        ++shown;
        const QString at = describeItem(cell) + describeItem(table);
        QCOMPARE(cell->property("text").toString(), QStringLiteral("ferrous-renamebatch"));
        QVERIFY2(!cell->property("truncated").toBool(), qPrintable(at));
        QCOMPARE(cell->property("lineCount").toInt(), 1);
        QVERIFY2(cell->property("toolTipText").toString().isEmpty(), qPrintable(at));
    }
    QVERIFY(shown > 0);
    // On a screen of the main window's size, where the window is shorter
    // than its rows and the vertical bar shows, and in windows narrower
    // than the batch's: while File Name has room to give, the name stays
    // whole. It lost 5 px to the bar where Folder had no more than its
    // name ("…rous-renamebatch"), and, both giving, Folder cut its name
    // beside File Name's spare room.
    if (pointSize == 10) {
        // Breeze's bar, 21 px, which reaches 13 px past the table's inset;
        // the offscreen style's reaches less.
        QQuickItem *downBar = nullptr;
        for (QQuickItem *child : table->parentItem()->childItems()) {
            if (QByteArray(child->metaObject()->className()).contains("ScrollBar")
                && child->property("orientation").toInt() == Qt::Vertical) {
                downBar = child;
            }
        }
        QVERIFY(downBar != nullptr);
        QVERIFY(downBar->setProperty("implicitWidth", 21.0));
        QTRY_COMPARE(dialog->property("scrollBarClearance").toReal(), 13.0);
        int checked = 0;
        int edged = 0;
        // From wider than the main window, as File Name has its room to
        // give from there.
        for (int width = 1640; width >= 1400; width -= 4) {
            tags->resize(width, tags->minimumHeight());
            QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
            QTRY_VERIFY(!layoutPendingUnder(tags->contentItem()));
            QTRY_VERIFY(dialog->property("downBarShows").toBool());
            const qreal name = evaluate(dialog, QStringLiteral("shownColumnWidths[1]")).toReal();
            const qreal nameLeast = evaluate(dialog, QStringLiteral("tableColumnLeastWidths[1]")).toReal();
            QCOMPARE(evaluate(dialog, QStringLiteral("tableColumns[1].key")).toString(), QStringLiteral("fileName"));
            if (name <= nameLeast) {
                continue;
            }
            ++checked;
            for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_directory"))) {
                if (cell->isVisible()) {
                    QVERIFY2(!cell->property("truncated").toBool(),
                             qPrintable(QStringLiteral("%1 px, File Name %2 of at least %3: ")
                                            .arg(width).arg(name).arg(nameLeast) + describeItem(cell)));
                    // At the view's edge, its text ends a cell's padding,
                    // 8 px, short of the bar's lane, as every column's
                    // ends short of the next (it ended 0 px from it).
                    if (dialog->property("scrollBarEdgeKey").toString() == QLatin1String("directory")) {
                        ++edged;
                        const qreal textEnd = sceneRect(cell).right() - cell->property("rightPadding").toReal();
                        QVERIFY2(std::abs(textEnd - (sceneRect(downBar).left() - 8.0)) <= 0.5,
                                 qPrintable(QStringLiteral("%1 px: text to %2, the lane from %3: ")
                                                .arg(width).arg(textEnd).arg(sceneRect(downBar).left())
                                            + describeItem(cell)));
                    }
                }
            }
        }
        QVERIFY(checked > 10);
        QVERIFY(edged > 10);
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsPinsWhatIdentifiesARowAsItScrolls_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::addColumn<bool>("pins");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000 << true;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000 << false;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600 << true;
}

// Where the table scrolls sideways, #, with the change mark, and File Name
// stay at its left, header and all, with a 1 px seam after them, while the
// other columns scroll under them: a change in Disc is checked beside its
// file (it was checked with the file scrolled out of view). Not one pinned
// pixel moves, and a selected row's fill runs on across the seam. Where
// the two would take more than about half the view (at 24 pt from a
// 1000 px window, they left 123 px to scroll the rest through), they
// scroll with the rest.
void UiDialogsTest::editTagsPinsWhatIdentifiesARowAsItScrolls() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    QFETCH(bool, pins);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QVERIFY2(table->property("contentWidth").toReal() > table->width() + 0.5, "the table doesn't scroll");
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QCOMPARE(dialog->property("pinsColumns").toBool(), pins);
    if (!pins) {
        QVERIFY(itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRowSeam")).at(0)->isVisible() == false);
        QVERIFY(closeTagEditor(main));
        return;
    }
    QObject *palette = paletteOf(main.window);
    main.editor.selectAllRows();
    main.editor.setCell(0, QStringLiteral("discNo"), QStringLiteral("2"));
    main.editor.setCell(0, QStringLiteral("title"), retitledBatch().at(6).second);
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(table));
    const auto firstRow = [&]() -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && row->property("index").toInt() == 0) {
                return row;
            }
        }
        return nullptr;
    };
    const QStringList pinned{QStringLiteral("tagEditorColumn_trackNo"), QStringLiteral("tagEditorColumn_fileName"),
                             QStringLiteral("tagEditorCell_trackNo"), QStringLiteral("tagEditorCell_fileName"),
                             QStringLiteral("tagEditorRowModifiedMark")};
    const auto pinnedRects = [&]() {
        QList<QRectF> rects;
        for (const QString &name : pinned) {
            QQuickItem *item = name.startsWith(QStringLiteral("tagEditorColumn_")) ? named(tags, name)
                                                                                    : itemNamed(firstRow(), name);
            rects << (item != nullptr ? sceneRect(item) : QRectF());
        }
        return rects;
    };
    const QList<QRectF> before = pinnedRects();
    const qreal pinnedRight = sceneRect(named(tags, QStringLiteral("tagEditorColumn_fileName"))).right();
    const QRect pinnedArea = QRectF(QPointF(sceneRect(table).left(), sceneRect(table).top()),
                                    QPointF(pinnedRight, sceneRect(firstRow()).top()
                                                             + dialog->property("tableRowHeight").toReal() - 1))
                                 .toAlignedRect();
    const QImage still = tags->grabWindow().copy(pinnedArea);

    // Scrolled to the far end, and back to where Disc's change is in view
    // beside its file, from the seam on.
    const qreal end = table->property("contentWidth").toReal() - table->width();
    QQuickItem *disc = itemNamed(firstRow(), QStringLiteral("tagEditorCell_discNo"));
    QVERIFY(disc != nullptr);
    const qreal discAt = std::min(end, sceneRect(disc).left() - pinnedRight);
    table->setProperty("contentX", end);
    QTRY_VERIFY(!layoutPendingUnder(table));
    // The pinned cells' places, and their pixels (the header and the
    // row's first line, above the current row's frame: the row is one line
    // tall once its new title is out of view).
    const auto sameAsBefore = [&](const QList<QRectF> &now) {
        for (qsizetype i = 0; i < now.size(); ++i) {
            if (now.at(i).topLeft() != before.at(i).topLeft() || now.at(i).width() != before.at(i).width()) {
                return false;
            }
        }
        return true;
    };
    QVERIFY(sameAsBefore(pinnedRects()));
    QCOMPARE(tags->grabWindow().copy(pinnedArea), still);
    table->setProperty("contentX", discAt);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QVERIFY(sameAsBefore(pinnedRects()));
    QVERIFY((disc = itemNamed(firstRow(), QStringLiteral("tagEditorCell_discNo"))) != nullptr);
    QVERIFY2(sceneRect(disc).left() >= pinnedRight - 0.5 && sceneRect(disc).right() <= sceneRect(table).right(),
             qPrintable(describeItem(disc)));
    const QImage grabbed = tags->grabWindow();
    QCOMPARE(grabbed.copy(pinnedArea), still);
    // The seam, in the seam's colour, in the header and the row; the row's
    // selection on both sides of it.
    const QColor seam = palette->property("seam").value<QColor>();
    const QRectF row = sceneRect(firstRow());
    const int seamX = int(std::floor(pinnedRight)) - 1;
    const int headerY = int(sceneRect(named(tags, QStringLiteral("tagEditorColumn_fileName"))).center().y());
    for (const QPoint &at : {QPoint(seamX, headerY), QPoint(seamX, int(row.center().y()))}) {
        QCOMPARE(hex(grabbed.pixelColor(at)), hex(seam));
    }
    const QColor beforeSeam = grabbed.pixelColor(QPoint(int(pinnedRight) - 3, int(row.bottom()) - 2));
    const QColor afterSeam = grabbed.pixelColor(QPoint(int(pinnedRight) + 3, int(row.bottom()) - 2));
    QCOMPARE(hex(beforeSeam), hex(afterSeam));
    QVERIFY(hex(beforeSeam) != hex(palette->property("view").value<QColor>()));
    // The new title, wrapped, is under the pinned columns now: out of
    // view, it leaves its row one line tall, or as tall as its file name
    // as that wraps.
    QQuickItem *title = itemNamed(firstRow(), QStringLiteral("tagEditorCell_title"));
    QVERIFY(title != nullptr && title->property("lineCount").toInt() > 1);
    if (sceneRect(title).right() - title->property("rightPadding").toReal() <= pinnedRight + 1) {
        QQuickItem *name = itemNamed(firstRow(), QStringLiteral("tagEditorCell_fileName"));
        QVERIFY(name != nullptr);
        QCOMPARE(firstRow()->height(), std::max(dialog->property("tableRowHeight").toReal(), name->height()));
    }
    QVERIFY(closeTagEditor(main));
}


void UiDialogsTest::editTagsRowsEndAtTheDownBarAsTheTableScrolls_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// Where the table scrolls sideways under its vertical bar, each row's
// selection, hover and the current row's ring end at the bar's lane, in
// view, the ring closed at its right side, and the cells are cut there
// too, wherever the table is scrolled to: drawn on the rows' whole width,
// the tint ran on under the bar, and the ring's right side, inset from the
// lane at the rows' far end, was out of view. The seam after the pinned
// columns passes between the ring's sides, not over them (it notched the
// ring's top and bottom). Only the rows the table has laid out are
// checked, while it makes the next ones in the background (#1017).
void UiDialogsTest::editTagsRowsEndAtTheDownBarAsTheTableScrolls() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    // Short enough for the vertical bar, as the default window opens it at
    // 10 pt.
    tags->resize(width, 480);
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    main.editor.notifyRowMutation();
    main.editor.selectAllRows();
    table->setProperty("currentIndex", 0);
    table->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QVERIFY2(table->property("contentWidth").toReal() > table->width() + 0.5, "the table doesn't scroll");
    QTRY_VERIFY(dialog->property("downBarShows").toBool());
    auto *down = qvariant_cast<QQuickItem *>(evaluate(table, QStringLiteral("ScrollBar.vertical")));
    QVERIFY(down != nullptr && down->isVisible());
    const bool pins = dialog->property("pinsColumns").toBool();
    QCOMPARE(pins, width == 1600 || pointSize < 12);
    const QColor ring = paletteOf(main.window)->property("focusRing").value<QColor>();
    const qreal end = table->property("contentWidth").toReal() - table->width();
    // A row the table begins in the background is held half made while
    // the rows are checked, as a busy machine leaves it.
    HeldIncubation incubation(main.engine);
    bool sawHalfMadeRow = false;
    for (const qreal scrolled : {0.0, std::round(end / 2), end}) {
        const QString at = QStringLiteral("scrolled %1 of %2 px").arg(scrolled).arg(end);
        table->setProperty("contentX", scrolled);
        QTRY_VERIFY(!layoutPendingUnder(table));
        // Scrolled past the new titles at 24 pt, the rows are one line
        // tall, and the table makes more of them than it had.
        if (pointSize > 12 && scrolled == end) {
            QTRY_VERIFY(incubation.incubatingObjectCount() > 0);
        }
        if (incubation.incubatingObjectCount() > 0) {
            incubation.step();
        }
        const QRectF view = sceneRect(table);
        // Scrolled past the new titles, the rows are one line tall and may
        // all fit: then there is no lane, and the states end at the view's
        // edge, the ring 1 px in from it.
        const bool barShows = dialog->property("downBarShows").toBool();
        const qreal lane = barShows ? sceneRect(down).left() : view.right();
        const qreal ringEnd = barShows ? lane : lane - 1;
        QVERIFY2(std::abs(view.right() - sceneRect(down).right()) <= 0.5, qPrintable(describeItem(down)));
        const QImage shown = tags->grabWindow().convertToFormat(QImage::Format_RGB32);
        const qreal scale = shown.devicePixelRatio();
        const auto pixel = [&](qreal x, qreal y) {
            return QColor(shown.pixel(QPoint(int(std::floor(x * scale)), int(std::floor(y * scale)))));
        };
        const auto inView = [&](QQuickItem *row) {
            return row->isVisible() && sceneRect(row).bottom() > view.top() && sceneRect(row).top() < view.bottom();
        };
        const QList<QQuickItem *> rows = tagEditorRowsOf(table);
        sawHalfMadeRow = sawHalfMadeRow
            || std::ranges::any_of(itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow")),
                                   [&](QQuickItem *row) { return !rows.contains(row) && inView(row); });
        for (QQuickItem *row : rows) {
            if (!inView(row)) {
                continue;
            }
            const QString where = at + QStringLiteral(", row %1").arg(row->property("index").toInt());
            QQuickItem *background = itemNamed(row, QStringLiteral("tagEditorRowBackground"));
            QQuickItem *tint = background != nullptr ? itemNamed(background, QStringLiteral("rowBackgroundTint")) : nullptr;
            QVERIFY2(tint != nullptr && tint->isVisible(), qPrintable(where));
            const qreal tintEnd = tint->property("border").value<QObject *>()->property("width").toReal() > 0
                ? ringEnd : lane;
            QVERIFY2(sceneRect(tint).left() >= view.left() - 0.5 && std::abs(sceneRect(tint).right() - tintEnd) <= 0.5,
                     qPrintable(where + QStringLiteral(": ") + describeItem(tint)));
            QQuickItem *cells = itemNamed(row, QStringLiteral("tagEditorRowCellsView"));
            QVERIFY2(cells != nullptr && cells->clip(), qPrintable(where));
            // Inside the ring's sides, which they ran over: on the left,
            // where no pinned cells hold the row's states, and on the right.
            const qreal ringStroke = std::max(1.0, std::round(pointSize / 10));
            QVERIFY2(std::abs(sceneRect(cells).left() - (view.left() + (pins ? 0 : 1 + ringStroke))) <= 0.5
                         && std::abs(sceneRect(cells).right() - (barShows ? lane - ringStroke : lane - 1 - ringStroke))
                                <= 0.5,
                     qPrintable(where + QStringLiteral(": ") + describeItem(cells)));
        }
        // The current row's ring: closed at its right side, short of the
        // lane, and whole across the seam.
        QQuickItem *first = rows.isEmpty() ? nullptr : rows.first();
        QVERIFY(first != nullptr && first->property("index").toInt() == 0 && first->property("current").toBool());
        const QRectF row = sceneRect(first);
        if (row.top() < view.top() + dialog->property("tableRowHeight").toReal() - 0.5) {
            continue;
        }
        QQuickItem *tint = itemNamed(itemNamed(first, QStringLiteral("tagEditorRowBackground")),
                                     QStringLiteral("rowBackgroundTint"));
        const qreal ringWidth = tint->property("border").value<QObject *>()->property("width").toReal();
        QVERIFY(ringWidth >= 1);
        for (const qreal y : {row.top() + row.height() / 2, row.top() + 4, row.bottom() - 4}) {
            QVERIFY2(channelDistance(pixel(ringEnd - 1, y), ring) <= 2,
                     qPrintable(at + QStringLiteral(": at the ring's end, y %1 is %2, not the ring's %3")
                                   .arg(y).arg(hex(pixel(ringEnd - 1, y)), hex(ring))));
        }
        QVERIFY2(channelDistance(pixel(ringEnd - 1 - ringWidth, row.center().y()), ring) > 2,
                 qPrintable(at + QStringLiteral(": the ring is wider than its stroke")));
        if (pins) {
            QQuickItem *seam = itemNamed(first, QStringLiteral("tagEditorRowSeam"));
            QVERIFY(seam != nullptr && seam->isVisible());
            const qreal seamX = sceneRect(seam).left();
            for (const qreal y : {row.top(), row.bottom() - 1}) {
                QVERIFY2(channelDistance(pixel(seamX, y), ring) <= 2,
                         qPrintable(at + QStringLiteral(": the seam at y %1 is %2, not the ring's %3")
                                        .arg(y).arg(hex(pixel(seamX, y)), hex(ring))));
            }
            QVERIFY2(channelDistance(pixel(seamX, row.center().y()), ring) > 2, qPrintable(at));
        }
    }
    // At 24 pt, a row was half made in the view's bounds as the rows were
    // checked, where it was taken for one.
    QVERIFY(sawHalfMadeRow || pointSize < 12);
    QVERIFY(incubation.finish());
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsRowsKeepTheirContentInsideAsTheTableScrolls_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt, pinned") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Scrolled sideways, a row keeps what it draws inside where it is cut: the
// last column's text, a long folder's elided name, ends a cell's padding
// short of the vertical bar's lane at the table's end (it ran 6 px into
// it); an edit's dot, scrolled to the view's edge, stays under the current
// row's ring (it was drawn over it); and a change whose text is behind the
// bar's lane doesn't grow its row before any of it is in view.
void UiDialogsTest::editTagsRowsKeepTheirContentInsideAsTheTableScrolls() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1000, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch(
        QStringLiteral("/fixture/2005 - Small Hours (Deluxe Edition, Remastered with Bonus Material)")));
    QVERIFY(tags != nullptr);
    // At its least height, shorter than the rows, so the vertical bar shows.
    tags->resize(1000, tags->minimumHeight());
    QTRY_COMPARE(tags->contentItem()->width(), 1000.0);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    // Breeze's bar, 21 px wide; the offscreen style's is narrower.
    auto *down = qvariant_cast<QQuickItem *>(evaluate(table, QStringLiteral("ScrollBar.vertical")));
    QVERIFY(down != nullptr);
    QVERIFY(down->setProperty("implicitWidth", 21.0));
    main.editor.setCell(0, QStringLiteral("album"),
                        QStringLiteral("Loose Ends, Gathered from the Spring Sessions and Played Again"));
    main.editor.notifyRowMutation();
    table->setProperty("currentIndex", 0);
    table->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(!layoutPendingUnder(table));
    QTRY_VERIFY(dialog->property("downBarShows").toBool());
    const qreal end = table->property("contentWidth").toReal() - table->width();
    QVERIFY2(end > 0, "the table doesn't scroll");
    const bool pins = dialog->property("pinsColumns").toBool();
    QCOMPARE(pins, pointSize < 12);
    const auto firstRow = [&]() -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->isVisible() && row->property("index").toInt() == 0) {
                return row;
            }
        }
        return nullptr;
    };
    const auto cellOf = [&](QQuickItem *row, const QString &key) -> QQuickItem * {
        for (QQuickItem *cell : tagEditorCellsOf(row)) {
            if (cell->objectName() == QStringLiteral("tagEditorCell_") + key) {
                return cell;
            }
        }
        return nullptr;
    };
    const auto scrollTo = [&](qreal x) {
        table->setProperty("contentX", std::clamp(x, 0.0, end));
        QTRY_VERIFY(!layoutPendingUnder(table));
    };

    // The folder's name at the table's end.
    scrollTo(end);
    int folders = 0;
    for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
        QQuickItem *cell = row->isVisible() ? cellOf(row, QStringLiteral("directory")) : nullptr;
        if (cell == nullptr || !cell->isVisible() || cell->width() <= 0) {
            continue;
        }
        ++folders;
        QVERIFY2(cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
        const qreal textEnd = sceneRect(cell).right() - cell->property("rightPadding").toReal();
        QVERIFY2(textEnd <= sceneRect(down).left() - 8 + 0.5,
                 qPrintable(QStringLiteral("text to %1, the lane from %2: ").arg(textEnd).arg(sceneRect(down).left())
                            + describeItem(cell)));
    }
    QVERIFY(folders > 0);

    // The album's change, its text behind the lane: the row as tall as
    // with the change just past the view's edge (a file name in view may
    // make it taller than a line); once in view, the change wraps and
    // grows the row.
    scrollTo(0);
    QQuickItem *row = firstRow();
    QVERIFY(row != nullptr);
    QQuickItem *album = cellOf(row, QStringLiteral("album"));
    QVERIFY(album != nullptr);
    const qreal albumText = sceneRect(album).left() + album->property("leftPadding").toReal();
    const qreal behindLane = albumText - (sceneRect(table).right() - down->implicitWidth() / 2);
    QVERIFY2(behindLane > down->implicitWidth() && behindLane < end, qPrintable(describeItem(album)));
    scrollTo(behindLane - down->implicitWidth());
    QTRY_VERIFY(!layoutPendingUnder(table));
    const qreal restHeight = row->height();
    scrollTo(behindLane);
    QTRY_COMPARE(row->height(), restHeight);
    scrollTo(behindLane + 3 * down->implicitWidth());
    QTRY_VERIFY2(row->height() > restHeight, qPrintable(describeItem(row)));

    // The dot of the first row's edit on the ring's left side, where the
    // columns aren't pinned and so scroll with the row.
    if (!pins) {
        scrollTo(0);
        QQuickItem *dot = itemNamed(row, QStringLiteral("tagEditorRowModifiedMark"));
        QVERIFY(dot != nullptr && dot->isVisible());
        QQuickItem *tint = itemNamed(itemNamed(row, QStringLiteral("tagEditorRowBackground")),
                                     QStringLiteral("rowBackgroundTint"));
        const qreal ringWidth = tint->property("border").value<QObject *>()->property("width").toReal();
        const qreal stroke = sceneRect(table).left() + 1 + ringWidth / 2;
        const QPointF centre = sceneRect(dot).center();
        scrollTo(centre.x() - stroke);
        QTRY_VERIFY(std::abs(sceneRect(dot).center().x() - stroke) <= 1);
        const QImage shown = tags->grabWindow().convertToFormat(QImage::Format_RGB32);
        const QColor ring = paletteOf(main.window)->property("focusRing").value<QColor>();
        const QColor drawn(shown.pixel((QPointF(stroke, sceneRect(dot).center().y()) * shown.devicePixelRatio())
                                           .toPoint()));
        QVERIFY2(channelDistance(drawn, ring) <= 2,
                 qPrintable(QStringLiteral("%1, not the ring's %2").arg(hex(drawn), hex(ring))));
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsWrapsChangesOfOnlyTheRowsInView() {
    const ScopedNotoSans font(10);
    DialogsWindow main(1000, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    constexpr int count = 1000;
    QList<QStringList> files;
    for (int i = 0; i < count; ++i) {
        files.push_back({QStringLiteral("%1.flac").arg(i), QStringLiteral("Song"), QStringLiteral("Ash"),
                         QStringLiteral("EP")});
    }
    QQuickWindow *tags = openTagEditor(main, tagRowsWith(files));
    QVERIFY(tags != nullptr);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPending(table));
    const qreal rowHeight = object(main.window, QStringLiteral("tagEditorDialog"))->property("tableRowHeight").toReal();
    const auto rows = [&]() { return itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow")); };
    const auto rowAt = [&](int index) -> QQuickItem * {
        for (QQuickItem *row : rows()) {
            if (row->property("index").toInt() == index) {
                return row;
            }
        }
        return nullptr;
    };
    QVERIFY2(rows().size() < 100, qPrintable(QString::number(rows().size())));

    main.editor.selectAllRows();
    evaluate(table, QStringLiteral("positionViewAtIndex(500, ListView.Center)"));
    QTRY_VERIFY(rowAt(500) != nullptr && !layoutPendingUnder(table));
    // The first row wholly under the header.
    QQuickItem *top = nullptr;
    for (QQuickItem *row : rows()) {
        if (row->isVisible() && sceneRect(row).top() >= sceneRect(table).top() + rowHeight - 0.5
            && (top == nullptr || sceneRect(row).top() < sceneRect(top).top())) {
            top = row;
        }
    }
    QVERIFY(top != nullptr);
    const int topIndex = top->property("index").toInt();
    const qreal scrolled = table->property("contentY").toReal();
    const auto topRowInView = [&]() {
        const QRectF at = sceneRect(rowAt(topIndex));
        return at.top() >= sceneRect(table).top() && at.top() < sceneRect(table).center().y();
    };
    const QString title = QStringLiteral("A Quiet Meridian, Seen from the Northbound Platform at Dawn, Again, "
                                         "as the Last Train Left");
    main.editor.applyBulkField(QStringLiteral("title"), title);
    QTRY_VERIFY(rowAt(topIndex) != nullptr && rowAt(topIndex)->height() > rowHeight && !layoutPendingUnder(table));
    QCOMPARE(table->property("contentY").toReal(), scrolled);
    QVERIFY2(topRowInView(), qPrintable(describeItem(rowAt(topIndex))));
    QCOMPARE(main.editor.selectedCount(), count);
    QVERIFY2(rows().size() < 100, qPrintable(QString::number(rows().size())));

    main.editor.revertField(QStringLiteral("title"));
    QTRY_VERIFY(rowAt(topIndex) != nullptr && rowAt(topIndex)->height() == rowHeight && !layoutPendingUnder(table));
    QCOMPARE(table->property("contentY").toReal(), scrolled);
    QVERIFY2(topRowInView(), qPrintable(describeItem(rowAt(topIndex))));
    QVERIFY2(rows().size() < 100, qPrintable(QString::number(rows().size())));

    // Page Down passes no row by, and End shows the last one whole.
    main.editor.applyBulkField(QStringLiteral("title"), title);
    QTRY_VERIFY(rowAt(topIndex) != nullptr && !layoutPendingUnder(table));
    table->forceActiveFocus();
    QTest::keyClick(tags, Qt::Key_Home);
    QTRY_VERIFY(rowAt(0) != nullptr && !layoutPendingUnder(table));
    QRectF view = sceneRect(table);
    view.setTop(view.top() + rowHeight);
    int fitting = 0;
    for (QQuickItem *row : rows()) {
        if (row->isVisible() && within(QRectF(view.left(), sceneRect(row).top(), 1, row->height()), view)) {
            ++fitting;
        }
    }
    QTest::keyClick(tags, Qt::Key_PageDown);
    const int paged = table->property("currentIndex").toInt();
    QVERIFY2(paged >= 1 && paged <= std::max(1, fitting),
             qPrintable(QStringLiteral("to row %1 with %2 in view").arg(paged).arg(fitting)));
    QTest::keyClick(tags, Qt::Key_End);
    QTRY_VERIFY(rowAt(count - 1) != nullptr && !layoutPendingUnder(table));
    QQuickItem *last = rowAt(count - 1);
    QVERIFY2(sceneRect(last).top() >= view.top() - 0.5 && sceneRect(last).bottom() <= view.bottom() + 0.5,
             qPrintable(describeItem(last)));
    QVERIFY(last->height() > rowHeight);
    QVERIFY(!itemNamed(last, QStringLiteral("tagEditorCell_title"))->property("truncated").toBool());
    QVERIFY2(rows().size() < 100, qPrintable(QString::number(rows().size())));
    QVERIFY(closeTagEditor(main));
}

// Breeze's scroll bars are 21 px wide, wider than the inset and a cell's
// padding: Title still ends at the view's edge, with a change clear of the
// bar (5 px short of the edge, it let slivers of Artist show beside it).
void UiDialogsTest::editTagsTitleMeetsTheEdgeUnderAWideScrollBar() {
    const ScopedNotoSans font(10);
    DialogsWindow main(1000, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheBatch());
    QVERIFY(tags != nullptr);
    // At the main window's width, which it opens wider than.
    tags->resize(1000, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), 1000.0);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    auto *down = qvariant_cast<QQuickItem *>(evaluate(table, QStringLiteral("ScrollBar.vertical")));
    QVERIFY(down != nullptr);
    constexpr qreal barWidth = 21;
    down->setImplicitWidth(barWidth);
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
    }
    QTRY_VERIFY(!layoutPendingUnder(table));
    const qreal inset = object(main.window, QStringLiteral("tagEditorDialog"))->property("tableInset").toReal();
    const qreal edge = sceneRect(table).right();
    // Title, then Disc beside it, which meets the view's edge.
    QQuickItem *title = named(tags, QStringLiteral("tagEditorColumn_title"));
    QQuickItem *disc = named(tags, QStringLiteral("tagEditorColumn_discNo"));
    QVERIFY(title != nullptr && disc != nullptr);
    QVERIFY2(std::abs(sceneRect(disc).left() - sceneRect(title).right()) <= 1.0, qPrintable(describeItem(disc)));
    QVERIFY2(std::abs(sceneRect(disc).right() - (edge - inset)) <= 1.0, qPrintable(describeItem(disc)));
    for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_artist"))) {
        QVERIFY2(sceneRect(cell).left() + cell->property("leftPadding").toReal() >= edge - 1.0,
                 qPrintable(describeItem(cell)));
    }
    for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_title"))) {
        QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
    }
    // The text at the edge, Disc's, a cell's padding clear of the bar.
    for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_discNo"))) {
        QVERIFY2(sceneRect(cell).right() - cell->property("rightPadding").toReal() <= edge - barWidth - 8.0 + 0.5,
                 qPrintable(describeItem(cell)));
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsShowsAChangedDiscBesideTheTitles_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::addColumn<QString>("screen");
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600 << QString();
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000 << QString();
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600 << QString();
    QTest::newRow("24 pt, 1600 px, 2000 px screen") << 24.0 << 1600 << QStringLiteral("Review");
    QTest::newRow("10 pt, 1600 px, 2000 px screen") << 10.0 << 1600 << QStringLiteral("Review");
}

// Disc follows Title, so a batch's new disc numbers are checked in the
// view it opens with, beside the new titles, while # and File Name stay
// pinned at the left (at 24 pt from a 1600 px window, Title took the view
// to its edge and the changed Disc was past it, on the reviews' 2000 px
// screen too). Title keeps at least 128 px, and File Name 120, scaled with
// the font, and both wrap further; with less room, Title has it all.
void UiDialogsTest::editTagsShowsAChangedDiscBesideTheTitles() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    QFETCH(QString, screen);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    if (!screen.isEmpty()) {
        QScreen *on = nullptr;
        for (QScreen *candidate : QGuiApplication::screens()) {
            if (candidate->name() == screen) {
                on = candidate;
            }
        }
        if (on == nullptr) {
            // main() adds it to the offscreen platform, which the tests run on.
            QVERIFY(QGuiApplication::platformName() != QLatin1String("offscreen"));
            QSKIP("needs the offscreen platform's review screen; see main()");
        }
        QObject *editor = object(main.window, QStringLiteral("tagEditorDialog"));
        QVERIFY(editor != nullptr);
        const qreal gridUnit = evaluate(editor, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
        for (QQuickWindow *window : {main.window, windowOf(editor)}) {
            window->setScreen(on);
            window->setPosition(on->geometry().topLeft() + QPoint(qCeil(gridUnit), qCeil(gridUnit)));
        }
    }
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheBatch());
    QVERIFY(tags != nullptr);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    main.editor.selectAllRows();
    for (int i = 0; i < retitledBatch().size(); ++i) {
        main.editor.setCell(i, QStringLiteral("title"), retitledBatch().at(i).second);
        main.editor.setCell(i, QStringLiteral("discNo"), i < 6 ? QStringLiteral("1") : QStringLiteral("2"));
    }
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!layoutPendingUnder(table));
    QCOMPARE(table->property("contentX").toReal(), 0.0);
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    const QStringList order = evaluate(dialog, QStringLiteral("tableColumns.map(c => c.key)")).toStringList();
    QCOMPARE(order.mid(0, 4), (QStringList{QStringLiteral("trackNo"), QStringLiteral("fileName"),
                                          QStringLiteral("title"), QStringLiteral("discNo")}));
    QCOMPARE(dialog->property("pinnedColumnCount").toInt(), 2);
    QQuickItem *title = named(tags, QStringLiteral("tagEditorColumn_title"));
    QQuickItem *disc = named(tags, QStringLiteral("tagEditorColumn_discNo"));
    QVERIFY(title != nullptr && disc != nullptr);
    const QString at = describeItem(title) + describeItem(disc) + describeItem(table);
    QVERIFY2(std::abs(sceneRect(disc).left() - sceneRect(title).right()) <= 1.0, qPrintable(at));
    // Disc whole in the opening view, Title and File Name no narrower than
    // they keep beside it.
    const qreal scale = std::max(1.0, pointSize / 10);
    QQuickItem *name = named(tags, QStringLiteral("tagEditorColumn_fileName"));
    QVERIFY(name != nullptr);
    QVERIFY2(sceneRect(disc).right() <= sceneRect(table).right() + 0.5, qPrintable(at));
    QVERIFY2(title->width() >= std::round(128 * scale) - 0.5, qPrintable(at));
    QVERIFY2(name->width() >= std::round(120 * scale) - 0.5, qPrintable(at + describeItem(name)));
    if (table->property("contentWidth").toReal() > table->width() + 0.5) {
        QVERIFY2(dialog->property("pinsColumns").toBool(), qPrintable(at));
    }
    // Each new disc number in view and whole, on its title's row.
    int shown = 0;
    for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_discNo"))) {
        if (!cell->isVisible() || sceneRect(cell).bottom() > sceneRect(table).bottom()) {
            continue;
        }
        ++shown;
        QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
        QVERIFY2(sceneRect(cell).right() <= sceneRect(table).right() + 0.5, qPrintable(describeItem(cell)));
    }
    QVERIFY(shown > 0);
    QVERIFY(closeTagEditor(main));
}

// At 24 pt, at every width where the table scrolls with # and File Name
// pinned, Disc is whole in the view beside Title wherever # and Disc leave
// Title 128 px and File Name 120 px, scaled with the font (or File Name its
// width, where that is less): Title gives way to that first, then File
// Name. Where they don't, Title has the room to the view's edge.
void UiDialogsTest::editTagsKeepsDiscInViewWhereTheRoomAllows() {
    const ScopedNotoSans font(24);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheBatch());
    QVERIFY(tags != nullptr);
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(dialog != nullptr && table != nullptr);
    const qreal scale = 2.4;
    const qreal inset = dialog->property("tableInset").toReal();
    const qreal titleFloor = std::round(128 * scale);
    const qreal nameFloor = std::max(qreal(std::round(120 * scale)),
                                     evaluate(dialog, QStringLiteral("columnNeed(tableColumns[1])")).toReal());
    int besideDisc = 0;
    int titleAlone = 0;
    // From narrower than the fields at large fonts leave Title alone (they
    // took 540 px, and the crossing was past 1400 px).
    for (int width = 1200; width <= 1640; width += 10) {
        tags->resize(width, tags->height());
        QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
        QTRY_VERIFY(!layoutPendingUnder(table));
        if (!dialog->property("pinsColumns").toBool()) {
            continue;
        }
        const auto widthOf = [&](const QString &key) {
            return named(tags, QStringLiteral("tagEditorColumn_") + key)->width();
        };
        const qreal room = table->width() - 2 * inset;
        const qreal number = widthOf(QStringLiteral("trackNo"));
        const qreal name = widthOf(QStringLiteral("fileName"));
        const qreal title = widthOf(QStringLiteral("title"));
        const qreal disc = widthOf(QStringLiteral("discNo"));
        const QString at = QStringLiteral("%1 px: room %2, # %3, File Name %4, Title %5, Disc %6")
                               .arg(width).arg(room).arg(number).arg(name).arg(title).arg(disc);
        if (number + name + title + disc <= room + 1) {
            ++besideDisc;
            QVERIFY2(title >= titleFloor - 0.5, qPrintable(at));
            QVERIFY2(name >= nameFloor - 0.5 || name >= room, qPrintable(at));
        } else {
            ++titleAlone;
            // Title to the view's edge, and no room for Disc at the floors.
            QVERIFY2(std::abs(number + name + title - std::floor(room)) <= 1, qPrintable(at));
            QVERIFY2(number + std::min(name, nameFloor) + titleFloor + disc > room, qPrintable(at));
        }
    }
    // The sweep crosses from the one to the other.
    QVERIFY(besideDisc > 0);
    QVERIFY(titleAlone > 0);
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsDetailsHasAGlyphAsItsPeers_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Details…, beside Reload's, Save's and Cancel's glyphs, has one too, of
// their size at either font (it was the footer's one caption alone).
void UiDialogsTest::editTagsDetailsHasAGlyphAsItsPeers() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    // A load that failed for a file gives the status its details.
    QJsonObject response = QJsonDocument::fromJson(tagRows(2)).object();
    response.insert(QStringLiteral("failures"),
                    QJsonArray{QJsonObject{{QStringLiteral("path"), QStringLiteral("/fixture/Album/03 Song.flac")},
                                           {QStringLiteral("error"), QStringLiteral("not audio")}}});
    QQuickWindow *tags = openTagEditor(main, QJsonDocument(response).toJson(QJsonDocument::Compact));
    QVERIFY(tags != nullptr);
    QQuickItem *details = nullptr;
    QTRY_VERIFY((details = visibleNamed(tags, QStringLiteral("tagEditorDetailsButton"))) != nullptr);
    QQuickItem *reload = visibleNamed(tags, QStringLiteral("tagEditorReloadButton"));
    QVERIFY(reload != nullptr);
    QCOMPARE(evaluate(details, QStringLiteral("icon.name")).toString(), QStringLiteral("documentinfo"));
    for (const QString &property : {QStringLiteral("icon.width"), QStringLiteral("icon.height")}) {
        QCOMPARE(evaluate(details, property).toReal(), evaluate(reload, property).toReal());
    }
    QTRY_VERIFY(!layoutPending(details));
    QVERIFY(details->width() >= details->implicitWidth() - 0.5);
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsDetailsFollowsItsFailure_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// Details… follows the failure it explains, 8 px after its text, which is
// at the body size in the negative colour, with the footer's room before
// Save and Cancel (it was beside Save, 975 px from the message in a 1600 px
// window). A failure too long for the room elides with its tooltip. Save
// and Cancel stay where they are as a failure appears and clears.
void UiDialogsTest::editTagsDetailsFollowsItsFailure() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRows(2));
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    TagEditorController &editor = main.editor;
    editor.setStatusText({});
    QQuickItem *save = visibleNamed(tags, QStringLiteral("tagEditorSaveButton"));
    QQuickItem *cancel = visibleNamed(tags, QStringLiteral("tagEditorCancelButton"));
    QQuickItem *status = visibleNamed(tags, QStringLiteral("tagEditorStatusLabel"));
    QQuickItem *details = named(tags, QStringLiteral("tagEditorDetailsButton"));
    QQuickItem *reload = visibleNamed(tags, QStringLiteral("tagEditorReloadButton"));
    QVERIFY(save && cancel && status && details && reload);
    QTRY_VERIFY(!details->isVisible() && !layoutPending(save) && !layoutPending(status));
    const QRectF saveAt = sceneRect(save);
    const QRectF cancelAt = sceneRect(cancel);
    QObject *palette = paletteOf(main.window);
    const QVariantList why{QVariantMap{{QStringLiteral("heading"), QStringLiteral("Failed:")}}};
    const QString message = QStringLiteral("Saved 1 file; 1 failed.");
    const QString longMessage = QStringLiteral("Saved 1 file; 1 failed, as its folder is on a file system that "
                                               "takes no writes, and so is every folder above it up to the top of "
                                               "the disk it is on, which was mounted read-only as the session began.");
    for (const QString &text : {message, longMessage}) {
        editor.setStatusText(text, why, true);
        QTRY_VERIFY(details->isVisible() && !layoutPending(details) && !layoutPending(status));
        const QString at = describeItem(status) + describeItem(details);
        QCOMPARE(status->property("text").toString(), text);
        QCOMPARE(status->property("font").value<QFont>().pointSizeF(), palette->property("basePointSize").toReal());
        QCOMPARE(hex(status->property("color").value<QColor>()), hex(palette->property("negative").value<QColor>()));
        // The 8 px are from the drawn text, or from the ellipsis's room.
        const bool cut = status->property("truncated").toBool();
        const qreal drawnRight = sceneRect(status).left()
            + (cut ? status->width() : status->property("contentWidth").toReal());
        QVERIFY2(std::abs(sceneRect(details).left() - drawnRight - 8) <= 1.5, qPrintable(at));
        QVERIFY2(details->width() >= details->implicitWidth() - 0.5, qPrintable(at));
        QVERIFY2(sceneRect(status).left() >= sceneRect(reload).right(), qPrintable(at));
        QVERIFY2(sceneRect(details).right() < saveAt.left(), qPrintable(at));
        QCOMPARE(sceneRect(save), saveAt);
        QCOMPARE(sceneRect(cancel), cancelAt);
        if (text == longMessage) {
            QVERIFY2(cut, qPrintable(at));
            QObject *toolTip = object(main.window, QStringLiteral("tagEditorStatusToolTip"));
            QVERIFY(toolTip != nullptr);
            QCOMPARE(toolTip->property("message").toString(), text);
        } else if (width >= 1600) {
            QVERIFY2(!cut, qPrintable(at));
        }
    }
    editor.setStatusText({});
    QTRY_VERIFY(!details->isVisible() && !layoutPending(save) && !layoutPending(status));
    QCOMPARE(sceneRect(save), saveAt);
    QCOMPARE(sceneRect(cancel), cancelAt);
    QCOMPARE(status->property("font").value<QFont>().pointSizeF(), palette->property("smallPointSize").toReal());
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsSummaryNamesTheChangedFields_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// Under a batch edit, the footer names the fields that changed, by the
// form's labels and in its order, a total in its number's ("5 fields
// changed." named none, and some were out of the table's view); past four,
// the first three and how many more. It takes two lines where one is too
// short, and Save and Cancel stay where they are as it grows.
void UiDialogsTest::editTagsSummaryNamesTheChangedFields() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(12));
    QVERIFY(tags != nullptr);
    editor.selectAllRows();
    QQuickItem *status = visibleNamed(tags, QStringLiteral("tagEditorStatusLabel"));
    QQuickItem *save = visibleNamed(tags, QStringLiteral("tagEditorSaveButton"));
    QQuickItem *cancel = visibleNamed(tags, QStringLiteral("tagEditorCancelButton"));
    QVERIFY(status && save && cancel);
    QTRY_COMPARE(status->property("text").toString(), QStringLiteral("12 files selected."));
    QTRY_VERIFY(!layoutPending(save) && !layoutPending(status));
    const QRectF saveAt = sceneRect(save);
    const QRectF cancelAt = sceneRect(cancel);
    // One field: its old value.
    editor.applyBulkField(QStringLiteral("discNo"), QStringLiteral("1"));
    QTRY_COMPARE(status->property("text").toString(), QStringLiteral("12 files selected. Disc changed."));
    // A number and its total are their row's: "Track", once.
    editor.applyBulkField(QStringLiteral("totalDiscs"), QStringLiteral("2"));
    QTRY_COMPARE(status->property("text").toString(), QStringLiteral("12 files selected. Changed: Disc."));
    editor.applyBulkField(QStringLiteral("title"), QStringLiteral("Edited"));
    editor.applyBulkField(QStringLiteral("trackNo"), QStringLiteral("1"));
    editor.applyBulkField(QStringLiteral("totalTracks"), QStringLiteral("12"));
    QTRY_COMPARE(status->property("text").toString(),
                 QStringLiteral("12 files selected. Changed: Title, Track, Disc."));
    // In the form's order, as the form labels them.
    editor.applyBulkField(QStringLiteral("albumArtist"), QStringLiteral("Various"));
    QTRY_COMPARE(status->property("text").toString(),
                 QStringLiteral("12 files selected. Changed: Title, Album artist, Track, Disc."));
    editor.applyBulkField(QStringLiteral("genre"), QStringLiteral("Ambient"));
    QTRY_COMPARE(status->property("text").toString(),
                 QStringLiteral("12 files selected. Changed: Title, Album artist, Genre and 2 more."));
    editor.applyBulkField(QStringLiteral("comment"), QStringLiteral("Checked"));
    QTRY_COMPARE(status->property("text").toString(),
                 QStringLiteral("12 files selected. Changed: Title, Album artist, Genre and 3 more."));
    QTRY_VERIFY(!layoutPending(save) && !layoutPending(status));
    QString at = describeItem(status) + QStringLiteral(" in a window %1 wide").arg(tags->width());
    QVERIFY2(!status->property("truncated").toBool(), qPrintable(at));
    QVERIFY2(status->property("lineCount").toInt() == 1, qPrintable(at));
    QCOMPARE(sceneRect(save), saveAt);
    QCOMPARE(sceneRect(cancel), cancelAt);
    // In a window too narrow for one line: two, whole where they hold it,
    // and the buttons still.
    tags->resize(qCeil(tags->minimumWidth()), tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(qCeil(tags->minimumWidth())));
    QTRY_VERIFY(!layoutPending(save) && !layoutPending(status));
    for (const char *field : {"comment", "genre", "albumArtist", "title", "trackNo", "totalTracks", "totalDiscs"}) {
        editor.revertBulkField(QString::fromLatin1(field));
    }
    QTRY_COMPARE(status->property("text").toString(), QStringLiteral("12 files selected. Disc changed."));
    QTRY_VERIFY(!layoutPending(save) && !layoutPending(status));
    const QRectF narrowSaveAt = sceneRect(save);
    editor.applyBulkField(QStringLiteral("title"), QStringLiteral("Edited"));
    editor.applyBulkField(QStringLiteral("trackNo"), QStringLiteral("1"));
    editor.applyBulkField(QStringLiteral("totalDiscs"), QStringLiteral("2"));
    QTRY_COMPARE(status->property("text").toString(),
                 QStringLiteral("12 files selected. Changed: Title, Track, Disc."));
    QTRY_VERIFY(!layoutPending(save) && !layoutPending(status));
    at = describeItem(status) + QStringLiteral(" in a window %1 wide").arg(tags->width());
    QVERIFY2(status->property("lineCount").toInt() <= 2, qPrintable(at));
    QVERIFY2(status->property("lineCount").toInt() == 2 || !status->property("truncated").toBool(), qPrintable(at));
    QCOMPARE(sceneRect(save), narrowSaveAt);
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsTrackColumnSaysWhatItNumbers_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The track numbers' column reads "Track" ("#" read as the rows' own
// numbering in a batch numbered in order), whole, with its Revert's room
// after it, and as wide as that or a number with its total, "00/00", needs:
// the Revert, shown as the numbers change, doesn't move it.
void UiDialogsTest::editTagsTrackColumnSaysWhatItNumbers() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheShotBatch());
    QVERIFY(tags != nullptr);
    QQuickItem *column = named(tags, QStringLiteral("tagEditorColumn_trackNo"));
    QVERIFY(column != nullptr);
    QQuickItem *label = itemsNamed(column, QStringLiteral("tagEditorColumnLabel")).at(0);
    QQuickItem *revert = named(tags, QStringLiteral("tagEditorColumnRevert_trackNo"));
    QVERIFY(label != nullptr && revert != nullptr);
    QTRY_VERIFY(!layoutPending(column) && !layoutPending(label));
    QCOMPARE(label->property("text").toString(), QStringLiteral("Track"));
    const qreal leading = dialog->property("numberLeadingRoom").toReal();
    const qreal revertRoom = dialog->property("columnRevertRoom").toReal();
    // DemiBold, as the header is once its field changed.
    QFont demiBold = label->property("font").value<QFont>();
    demiBold.setWeight(QFont::DemiBold);
    const qreal header = QFontMetricsF(demiBold).horizontalAdvance(QStringLiteral("Track")) + leading + revertRoom;
    const qreal smallSpacing = evaluate(dialog, QStringLiteral("Kirigami.Units.smallSpacing")).toReal();
    const qreal pair = QFontMetricsF(paletteOf(main.window)->property("baseFont").value<QFont>())
                           .horizontalAdvance(QStringLiteral("00/00")) + leading + smallSpacing + revertRoom;
    const QString at = describeItem(column) + describeItem(label)
        + QStringLiteral(" header %1, pair %2").arg(header).arg(pair);
    QVERIFY2(column->width() >= std::max(header, pair) - 0.5
                 && column->width() <= std::ceil(std::max(header, pair)) + 3, qPrintable(at));
    QVERIFY2(!label->property("truncated").toBool(), qPrintable(at));
    QVERIFY(!revert->isVisible());
    const qreal width = column->width();
    main.editor.selectAllRows();
    main.editor.applyBulkField(QStringLiteral("trackNo"), QStringLiteral("1"));
    QTRY_VERIFY(revert->isVisible());
    QTRY_VERIFY(!layoutPending(column) && !layoutPending(label));
    QCOMPARE(label->property("text").toString(), QStringLiteral("Track"));
    QCOMPARE(label->property("font").value<QFont>().weight(), QFont::DemiBold);
    QVERIFY2(!label->property("truncated").toBool(), qPrintable(describeItem(label)));
    QCOMPARE(column->width(), width);
    // The Revert after the header, within the column.
    QVERIFY2(sceneRect(revert).left() >= sceneRect(label).left() + label->property("contentWidth").toReal()
                 && sceneRect(revert).right() <= sceneRect(column).right() + 0.5,
             qPrintable(describeItem(revert) + describeItem(label) + describeItem(column)));
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsMarksAFailedRowBesideItsName_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// A row whose save or rename failed has a light error mark, a ring with a
// cross, where an unsaved edit's dot is, beside the file name, in the
// negative colour (it had the dot of an edit not yet saved, and its failure
// only in Status at the table's far end): its cell's tooltip and its
// description say what failed, and Status still does. On the selection, the
// glyph's colour is the one that reads there.
void UiDialogsTest::editTagsMarksAFailedRowBesideItsName() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRows(4));
    QVERIFY(tags != nullptr);
    QObject *dialog = object(main.window, QStringLiteral("tagEditorDialog"));
    QObject *palette = paletteOf(main.window);
    const QStringList paths = editor.loadedPaths();
    QVERIFY(paths.size() == 4);
    const QString saveError = QStringLiteral("The folder is read-only.");
    const QString renameError = QStringLiteral("A file of that name is already there.");
    editor.setCell(0, QStringLiteral("genre"), QStringLiteral("Jazz"));
    editor.setCell(2, QStringLiteral("genre"), QStringLiteral("Jazz"));
    editor.m_tableModel.applySaveResults({{paths.at(0), saveError}}, {});
    editor.m_tableModel.applyRenameResults({}, {{paths.at(1), renameError}});
    editor.setSelectedRows({});
    const auto rowAt = [&](int index) -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->property("index").toInt() == index) {
                return row;
            }
        }
        return nullptr;
    };
    const auto partOf = [](QQuickItem *row, const QString &name) -> QQuickItem * {
        return row != nullptr ? itemsNamed(row, name).value(0) : nullptr;
    };
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(rowAt(2) != nullptr && !layoutPendingUnder(table));
    const qreal glyphSize = dialog->property("failureGlyphSize").toReal();
    const qreal rowHeight = palette->property("rowHeight").toReal();
    QVERIFY(glyphSize >= 16 * pointSize / 10 - 2);
    for (const auto &[index, status, error] : {std::tuple{0, QStringLiteral("Not saved"), saveError},
                                               std::tuple{1, QStringLiteral("Not renamed"), renameError}}) {
        QQuickItem *row = rowAt(index);
        QQuickItem *glyph = partOf(row, QStringLiteral("tagEditorRowFailureMark"));
        QQuickItem *dot = partOf(row, QStringLiteral("tagEditorRowModifiedMark"));
        QQuickItem *number = partOf(row, QStringLiteral("tagEditorCell_trackNo"));
        QQuickItem *statusCell = partOf(row, QStringLiteral("tagEditorCell_status"));
        QVERIFY2(glyph != nullptr, qPrintable(status));
        QVERIFY(dot != nullptr && number != nullptr && statusCell != nullptr);
        const QString at = describeItem(glyph) + describeItem(number);
        QVERIFY2(glyph->isVisible() && !dot->isVisible(), qPrintable(at));
        QCOMPARE(glyph->property("source").toUrl().fileName(), QStringLiteral("status-error.svg"));
        QVERIFY(glyph->property("isMask").toBool());
        QCOMPARE(hex(glyph->property("color").value<QColor>()), hex(palette->property("negative").value<QColor>()));
        QCOMPARE(glyph->width(), glyphSize);
        // A light mark: a ring and a cross about a pixel in weight, as
        // wide as the dot's slot, and not a filled square (Breeze's
        // dialog-error, which outweighed the dot it stands for). Its ink,
        // pixel by pixel, as a share of its strongest pixel's difference
        // from the row, whatever the colour it is drawn in.
        {
            const QImage shown = tags->grabWindow().convertToFormat(QImage::Format_RGB32);
            const QRect box = sceneRect(glyph).toAlignedRect() & shown.rect();
            const QColor ground = shown.pixelColor(box.topLeft());
            const auto difference = [&](int x, int y) {
                const QColor pixel = shown.pixelColor(x, y);
                return std::max({std::abs(pixel.red() - ground.red()), std::abs(pixel.green() - ground.green()),
                                 std::abs(pixel.blue() - ground.blue())});
            };
            int strongest = 0;
            for (int y = box.top(); y <= box.bottom(); ++y) {
                for (int x = box.left(); x <= box.right(); ++x) {
                    strongest = std::max(strongest, difference(x, y));
                }
            }
            QVERIFY2(strongest > 40, qPrintable(at));
            qreal coverage = 0;
            int left = box.right();
            int right = box.left();
            for (int y = box.top(); y <= box.bottom(); ++y) {
                for (int x = box.left(); x <= box.right(); ++x) {
                    const qreal share = qreal(difference(x, y)) / strongest;
                    coverage += share;
                    if (share > 0.3) {
                        left = std::min(left, x);
                        right = std::max(right, x);
                    }
                }
            }
            const qreal slot = dialog->property("markSlotWidth").toReal();
            const QString inkAt = at + QStringLiteral(" ink %1 of a %2 px slot, %3 px across")
                                            .arg(coverage).arg(slot).arg(right - left + 1);
            QVERIFY2(coverage <= 0.45 * slot * slot, qPrintable(inkAt));
            QVERIFY2(coverage >= 0.15 * slot * slot, qPrintable(inkAt));
            QVERIFY2(right - left + 1 <= slot + 1 && right - left + 1 >= slot - 2, qPrintable(inkAt));
        }
        // On the first line, within the number's column and clear of its
        // digits (its square is three quarters of its size).
        QVERIFY2(std::abs(sceneRect(glyph).center().y() - (sceneRect(row).top() + rowHeight / 2)) <= 1.0, qPrintable(at));
        const qreal squareRight = sceneRect(glyph).right() - glyphSize / 8;
        QVERIFY2(sceneRect(glyph).left() + glyphSize / 8 >= sceneRect(number).left() - 0.5, qPrintable(at));
        const qreal digits = sceneRect(number).right() - number->property("rightPadding").toReal()
            - number->property("contentWidth").toReal();
        QVERIFY2(digits >= squareRight + 1, qPrintable(at));
        // What failed: its cell's tooltip, and its description.
        QCOMPARE(number->property("toolTipText").toString(), error);
        QCOMPARE(evaluate(glyph, QStringLiteral("Accessible.name")).toString(), status);
        QCOMPARE(evaluate(glyph, QStringLiteral("Accessible.description")).toString(), error);
        QCOMPARE(evaluate(row, QStringLiteral("Accessible.description")).toString(), status);
        QCOMPARE(statusCell->property("text").toString(), status);
        QCOMPARE(statusCell->property("toolTipText").toString(), error);
    }
    // An edit not yet saved keeps its dot, in the glyph's slot.
    QQuickItem *dot = partOf(rowAt(2), QStringLiteral("tagEditorRowModifiedMark"));
    QVERIFY(dot != nullptr && dot->isVisible());
    QVERIFY(!partOf(rowAt(2), QStringLiteral("tagEditorRowFailureMark"))->isVisible());
    QVERIFY(std::abs(sceneRect(dot).center().x()
                     - sceneRect(partOf(rowAt(0), QStringLiteral("tagEditorRowFailureMark"))).center().x()) <= 1.0);
    QCOMPARE(partOf(rowAt(2), QStringLiteral("tagEditorCell_trackNo"))->property("toolTipText").toString(),
             QStringLiteral("Modified"));
    QVERIFY(!partOf(rowAt(3), QStringLiteral("tagEditorRowFailureMark"))->isVisible());
    // Selected, in the colour that reads on the selection.
    editor.setSelectedRows({0});
    QTRY_COMPARE(hex(partOf(rowAt(0), QStringLiteral("tagEditorRowFailureMark"))->property("color").value<QColor>()),
                 hex(palette->property("negativeSelected").value<QColor>()));
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::editTagsNumberRevertFollowsItsHeader_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
}

// The # column's Revert reads as its column's, "# ↺" as "Title ↺", clear of
// the change dots (before the #, over the dots, it read as reverting all),
// and the digits end where the # does, with the Revert shown and without.
void UiDialogsTest::editTagsNumberRevertFollowsItsHeader() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(width, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfTheBatch());
    QVERIFY(tags != nullptr);
    tags->resize(width, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(width));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    // Where a label's text is drawn, across.
    const auto drawn = [](QQuickItem *label) {
        const qreal text = label->property("contentWidth").toReal();
        const qreal left = label->property("horizontalAlignment").toInt() == Qt::AlignRight
            ? label->width() - label->property("rightPadding").toReal() - text
            : label->property("leftPadding").toReal();
        return std::pair{sceneRect(label).left() + left, sceneRect(label).left() + left + text};
    };
    const auto labelOf = [&](const QString &key) {
        return itemsNamed(named(tags, QStringLiteral("tagEditorColumn_") + key),
                          QStringLiteral("tagEditorColumnLabel")).at(0);
    };
    const auto checkDigits = [&] {
        QTRY_VERIFY(!layoutPendingUnder(table));
        const qreal right = drawn(labelOf(QStringLiteral("trackNo"))).second;
        int numbered = 0;
        for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_trackNo"))) {
            if (!cell->isVisible() || cell->property("text").toString().isEmpty()) {
                continue;
            }
            ++numbered;
            QVERIFY2(std::abs(drawn(cell).second - right) <= 1.0,
                     qPrintable(describeItem(cell) + QStringLiteral(" # ends at %1").arg(right)));
        }
        QVERIFY(numbered > 0);
    };
    main.editor.selectAllRows();
    main.editor.applyBulkField(QStringLiteral("trackNo"), QStringLiteral("10"));
    main.editor.m_tableModel.applySaveResults(
        {}, QSet<QString>(main.editor.loadedPaths().cbegin(), main.editor.loadedPaths().cend()));
    main.editor.notifyRowMutation();
    QTRY_VERIFY(!named(tags, QStringLiteral("tagEditorColumnRevert_trackNo"))->isVisible());
    checkDigits();
    QVERIFY(!QTest::currentTestFailed());
    const qreal hashRight = drawn(labelOf(QStringLiteral("trackNo"))).second;

    main.editor.applyBulkField(QStringLiteral("trackNo"), QStringLiteral("123"));
    main.editor.applyBulkField(QStringLiteral("title"), QStringLiteral("Cinder Lumen"));
    QQuickItem *revert = nullptr;
    QTRY_VERIFY((revert = visibleNamed(tags, QStringLiteral("tagEditorColumnRevert_trackNo"))) != nullptr);
    QQuickItem *titleRevert = named(tags, QStringLiteral("tagEditorColumnRevert_title"));
    QVERIFY(titleRevert != nullptr);
    checkDigits();
    QVERIFY(!QTest::currentTestFailed());
    QQuickItem *hash = labelOf(QStringLiteral("trackNo"));
    const QString at = describeItem(hash) + describeItem(revert);
    QVERIFY2(sceneRect(revert).left() >= drawn(hash).second, qPrintable(at));
    QVERIFY2(std::abs((sceneRect(revert).left() - drawn(hash).second)
                      - (sceneRect(titleRevert).left() - drawn(labelOf(QStringLiteral("title"))).second)) <= 1.0,
             qPrintable(at));
    QVERIFY(std::abs(drawn(hash).second - hashRight) <= 1.0);
    QVERIFY2(sceneRect(named(tags, QStringLiteral("tagEditorColumn_trackNo"))).adjusted(-0.5, -0.5, 0.5, 0.5)
                 .contains(sceneRect(revert)), qPrintable(at));

    int marks = 0;
    for (QQuickItem *mark : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRowModifiedMark"))) {
        if (!mark->isVisible()) {
            continue;
        }
        ++marks;
        const qreal dots = sceneRect(mark).right();
        QVERIFY2(sceneRect(revert).left() > dots && drawn(hash).first > dots, qPrintable(at));
        QQuickItem *number = itemNamed(tagEditorRowOf(mark), QStringLiteral("tagEditorCell_trackNo"));
        QVERIFY(number != nullptr);
        QCOMPARE(number->property("lineCount").toInt(), 1);
        QVERIFY2(drawn(number).first >= dots + 1, qPrintable(describeItem(number)));
    }
    QVERIFY(marks > 0);
    QVERIFY(closeTagEditor(main));
}

// Edit Tags' warnings take one form of the contractions, as its reasons a
// file couldn't be saved do: what discarding loses, named noun first
// ("If you discard them, the changes are lost." had the pronoun before
// its noun), and why a preview of new names failed.
void UiDialogsTest::editTagsWordsItsWarningsAlike() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *confirm = object(main.window, QStringLiteral("tagEditorCloseConfirmDialog"));
    QObject *preview = object(main.window, QStringLiteral("renamePreviewDialog"));
    QVERIFY(confirm != nullptr && preview != nullptr);
    QObject *details = confirm->findChild<QObject *>(QStringLiteral("tagEditorCloseConfirmDetails"));
    QVERIFY(details != nullptr);
    for (const char *purpose : {"close", "quit", "reload"}) {
        confirm->setProperty("purpose", QString::fromLatin1(purpose));
        QCOMPARE(details->property("text").toString(), QStringLiteral("Discarded changes can’t be recovered."));
    }
    preview->setProperty("errorText", QStringLiteral("no such folder"));
    QCOMPARE(evaluate(preview, QStringLiteral("summarySentences()[0]")).toString(),
             QStringLiteral("The new names couldn’t be worked out: no such folder"));
}

void UiDialogsTest::renameFilesKeepsABatchsRowsApart_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Rename Files over a twelve-file batch, five of which keep their names:
// at 10 pt the longest old name is on one line beside the longest new one
// (at a 42 grid unit limit the window opened 707 px wide and wrapped the
// first row's name, the one ragged row); at any font the rows are 4 px
// apart, scaled with the font, so a wrapped pair's last line is set apart
// from the next pair (at 24 pt the fixed 4 px was no more than the lines'
// own leading).
void UiDialogsTest::renameFilesKeepsABatchsRowsApart() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRows(4));
    QVERIFY(tags != nullptr);
    tags->resize(1600, tags->height());
    QTRY_COMPARE(tags->width(), 1600);
    QObject *preview = object(main.window, QStringLiteral("renamePreviewDialog"));
    QVERIFY(preview != nullptr);
    QVariantList rows;
    for (qsizetype i = 0; i < retitledBatch().size(); ++i) {
        const QString oldName = retitledBatch().at(i).first;
        QString newName = QStringLiteral("%1 - %2.flac").arg(i + 1, 2, 10, QLatin1Char('0'))
                              .arg(retitledBatch().at(i).second);
        newName.replace(QStringLiteral(" / "), QStringLiteral(" "));
        const bool kept = newName == oldName || i % 4 == 2;
        rows << QVariantMap{{QStringLiteral("oldName"), oldName},
                            {QStringLiteral("newName"), kept ? oldName : newName},
                            {QStringLiteral("ok"), true},
                            {QStringLiteral("unchanged"), kept}};
    }
    QVERIFY(preview->setProperty("rows", rows));
    QVERIFY(QMetaObject::invokeMethod(preview, "open"));
    QVERIFY(waitForDialogWindow(preview));
    QQuickWindow *renames = windowOf(preview);
    QQuickItem *list = visibleNamed(renames, QStringLiteral("renamePreviewList"));
    QVERIFY(list != nullptr);
    QTRY_COMPARE(list->property("count").toInt(), int(rows.size()));
    QTRY_VERIFY(!layoutPendingUnder(list));
    const qreal spacing = evaluate(preview, QStringLiteral("uiPalette.scaledSize(4)")).toReal();
    QCOMPARE(list->property("spacing").toReal(), spacing);
    QCOMPARE(spacing, std::max(4.0, std::round(4 * std::max(1.0, pointSize / 10))));
    QList<QQuickItem *> shown = itemsNamed(list, QStringLiteral("renamePreviewFileRow"));
    shown.erase(std::remove_if(shown.begin(), shown.end(), [&](QQuickItem *row) {
                    return !row->isVisible() || sceneRect(row).top() >= sceneRect(list).bottom();
                }),
                shown.end());
    std::sort(shown.begin(), shown.end(),
              [](QQuickItem *a, QQuickItem *b) { return sceneRect(a).top() < sceneRect(b).top(); });
    QVERIFY(shown.size() > 2);
    const QString where = QStringLiteral("Rename Files %1 px wide").arg(renames->width());
    // Each row's lines, the next row's spacing below the last of them.
    for (qsizetype i = 1; i < shown.size(); ++i) {
        QQuickItem *before = shown.at(i - 1);
        qreal bottom = sceneRect(before).bottom();
        for (const QString &part : {QStringLiteral("renamePreviewOldName"), QStringLiteral("renamePreviewNewName")}) {
            bottom = std::max(bottom, sceneRect(itemNamed(before, part)).bottom());
        }
        QVERIFY2(sceneRect(shown.at(i)).top() - bottom >= spacing - 0.5,
                 qPrintable(where + describeItem(before) + describeItem(shown.at(i))));
    }
    if (pointSize <= 10) {
        // The first row, the longest old name, on one line, whole.
        QQuickItem *first = itemNamed(shown.first(), QStringLiteral("renamePreviewOldName"));
        QVERIFY(first != nullptr);
        QCOMPARE(first->property("text").toString(), retitledBatch().at(0).first);
        QVERIFY2(first->property("lineCount").toInt() == 1, qPrintable(where + describeItem(first)));
        QVERIFY(renames->width() <= preview->property("maximumDefaultWidth").toReal() + 0.5);
    }
    QVERIFY(QMetaObject::invokeMethod(preview, "dismiss"));
    QTRY_VERIFY(!preview->property("visible").toBool());
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::renameFilesOpensNoWiderThanEditTags_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("editorWidth");
    QTest::newRow("10 pt") << 10.0 << 700;
    QTest::newRow("24 pt") << 24.0 << 1600;
}

// Rename Files opens no wider than Edit Tags under it, less a 24 px inset on
// either side scaled with the font, where long new names wrap in their
// column and the arrows keep theirs (at 24 pt, long new names opened it at
// 1691 px over a 1600 px Edit Tags).
void UiDialogsTest::renameFilesOpensNoWiderThanEditTags() {
    QFETCH(qreal, pointSize);
    QFETCH(int, editorWidth);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRows(4));
    QVERIFY(tags != nullptr);
    tags->resize(editorWidth, tags->height());
    QTRY_COMPARE(tags->width(), editorWidth);
    QObject *preview = object(main.window, QStringLiteral("renamePreviewDialog"));
    QVERIFY(preview != nullptr);
    QVariantList rows;
    constexpr int kFiles = 4;
    for (int i = 0; i < kFiles; ++i) {
        const QString number = QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0'));
        rows << QVariantMap{
            {QStringLiteral("oldName"), number + QStringLiteral(" Song.flac")},
            {QStringLiteral("newName"),
             number + QStringLiteral(" An Unusually Long Song Title for a Preview Row, Extended Remaster with "
                                     "Bonus Material, Alternate Takes and a Live Encore.flac")},
            {QStringLiteral("ok"), true},
            {QStringLiteral("unchanged"), false},
        };
    }
    QVERIFY(preview->setProperty("rows", rows));
    const qreal inset = evaluate(preview, QStringLiteral("uiPalette.scaledSize(24)")).toReal();
    // Its limit, once Edit Tags' resize has reached it: Edit Tags less the
    // insets, within 50 grid units scaled with the font.
    QCOMPARE(preview->property("widthLimitGridUnits").toInt(), 50);
    const qreal fontLimit = evaluate(preview, QStringLiteral("uiPalette.scaledSize(Kirigami.Units.gridUnit * 50)")).toReal();
    QVERIFY(editorWidth - 2 * inset < fontLimit);
    QTRY_COMPARE(preview->property("maximumDefaultWidth").toReal(), editorWidth - 2 * inset);
    QVERIFY(QMetaObject::invokeMethod(preview, "open"));
    QVERIFY(waitForDialogWindow(preview));
    QQuickWindow *renames = windowOf(preview);
    const int room = qFloor(editorWidth - 2 * inset);
    const QString where = QStringLiteral("Rename Files %1 px wide over a %2 px Edit Tags")
        .arg(renames->width()).arg(editorWidth);
    QVERIFY2(renames->width() == std::max(room, renames->minimumWidth()), qPrintable(where));
    QCOMPARE(preview->property("parentInset").toReal(), inset);
    QQuickItem *list = visibleNamed(renames, QStringLiteral("renamePreviewList"));
    QVERIFY(list != nullptr);
    QTRY_COMPARE(list->property("count").toInt(), kFiles);
    QList<QQuickItem *> arrows;
    QTRY_VERIFY((arrows = itemsNamed(list, QStringLiteral("renamePreviewArrow"))).size() == kFiles);
    const QList<QQuickItem *> newNames = itemsNamed(list, QStringLiteral("renamePreviewNewName"));
    QCOMPARE(newNames.size(), kFiles);
    QTRY_VERIFY(!layoutPendingUnder(list));
    // The new names wrap, whole, in their column, which starts at one x
    // after the arrows' one column, inside the list.
    for (qsizetype i = 0; i < kFiles; ++i) {
        QTRY_VERIFY2(newNames.at(i)->property("lineCount").toInt() > 1, qPrintable(where));
        QVERIFY(!newNames.at(i)->property("truncated").toBool());
        QCOMPARE(sceneRect(arrows.at(i)).left(), sceneRect(arrows.first()).left());
        QCOMPARE(sceneRect(newNames.at(i)).left(), sceneRect(newNames.first()).left());
        QVERIFY(sceneRect(newNames.at(i)).left() >= sceneRect(arrows.at(i)).right());
        QVERIFY2(sceneRect(newNames.at(i)).right() <= sceneRect(list).right(), qPrintable(where));
    }
    QVERIFY(reject(preview));
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::autoNumberGroupsStandApartAtAnyFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<qreal>("gap");
    QTest::newRow("10 pt") << 10.0 << 16.0;
    QTest::newRow("24 pt") << 24.0 << 38.0;
}

// The room between Auto Number's groups grows with the font, 16 px at
// 10 pt (it stayed 16 px between 44 px lines at 24 pt, and the groups
// nearly merged), and the dialog stays within a 1000 px screen's height.
void UiDialogsTest::autoNumberGroupsStandApartAtAnyFont() {
    QFETCH(qreal, pointSize);
    QFETCH(qreal, gap);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main(1600, 1000);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QVERIFY(openTagEditor(main, tagRows(4)) != nullptr);
    QObject *dialog = object(main.window, QStringLiteral("autoNumberDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *numbers = windowOf(dialog);
    const auto rectOf = [&](const char *name) {
        QQuickItem *item = visibleNamed(numbers, QString::fromLatin1(name));
        return item != nullptr ? sceneRect(item) : QRectF();
    };
    QTRY_VERIFY(!layoutPendingUnder(numbers->contentItem()));
    for (const auto &[above, below] : {std::pair{"autoNumberWriteTotalsCheck", "autoNumberWriteDiscCheck"},
                                       std::pair{"autoNumberResetOnDiscCheck", "autoNumberResetOnFolderCheck"}}) {
        const qreal between = rectOf(below).top() - rectOf(above).bottom();
        QVERIFY2(between >= gap - 0.01 && between < gap + 1,
                 qPrintable(QStringLiteral("%1: %2 px, not %3").arg(QLatin1String(below)).arg(between).arg(gap)));
    }
    QVERIFY2(numbers->height() <= 1000, qPrintable(QString::number(numbers->height())));
    QVERIFY(reject(dialog));
    QVERIFY(closeTagEditor(main));
}

// Auto Number's totals say which it writes, as the editor does: the tracks'
// total, and the discs' too while it writes disc numbers ("Write totals"
// left the reader to guess which).
void UiDialogsTest::autoNumberTotalsSayWhichTheyWrite() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QVERIFY(openTagEditor(main, tagRows(4)) != nullptr);
    QObject *dialog = object(window, QStringLiteral("autoNumberDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *numbers = windowOf(dialog);
    QQuickItem *totals = visibleNamed(numbers, QStringLiteral("autoNumberWriteTotalsCheck"));
    QQuickItem *discs = visibleNamed(numbers, QStringLiteral("autoNumberWriteDiscCheck"));
    QVERIFY(totals != nullptr && discs != nullptr);
    QVERIFY(!discs->property("checked").toBool());
    QCOMPARE(totals->property("text").toString(), QStringLiteral("Write track totals"));
    QTest::mouseClick(numbers, Qt::LeftButton, Qt::NoModifier, sceneRect(discs).center().toPoint());
    QTRY_VERIFY(discs->property("checked").toBool());
    QCOMPARE(totals->property("text").toString(), QStringLiteral("Write track and disc totals"));
    // Whole, within the window.
    QQuickItem *body = visibleNamed(numbers, QStringLiteral("dialogBody"));
    QVERIFY(body != nullptr);
    QTRY_VERIFY(!layoutPending(body));
    QVERIFY2(sceneRect(totals).left() >= 0 && sceneRect(totals).left() + totals->implicitWidth() <= numbers->width(),
             qPrintable(describeItem(totals)));
    QTest::mouseClick(numbers, Qt::LeftButton, Qt::NoModifier, sceneRect(discs).center().toPoint());
    QTRY_VERIFY(!discs->property("checked").toBool());
    QCOMPARE(totals->property("text").toString(), QStringLiteral("Write track totals"));
    QVERIFY(reject(dialog));
    QVERIFY(closeTagEditor(main));
}

// A row whose save failed says "Not saved" in its Status cell, and one
// whose rename failed "Not renamed", whole, in the negative colour, with
// the system's words in its tooltip and for screen readers (they are in
// Details… too); the column holds them whole at either font and width
// (the system's text was elided to "failed to …").
void UiDialogsTest::editTagsRevertToolTipsStandAboveTheirGlyphs_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// A Revert's tooltip is above its glyph, their right edges in line, also
// the top field's and a column's, which rise past the dialog's edge (under
// the glyph, the top field's covered Artist, and a column's the first row).
void UiDialogsTest::editTagsRevertToolTipsStandAboveTheirGlyphs() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    // Room on the screen over the dialog.
    tags->setPosition(300, 300);
    main.editor.setSelectedRows({1});
    main.editor.applyBulkFieldToRows({1}, QStringLiteral("title"), QStringLiteral("Rain Over Fields (Live)"));
    main.editor.applyBulkFieldToRows({1}, QStringLiteral("artist"), QStringLiteral("The Lantern Trio"));
    QTRY_VERIFY(visibleNamed(tags, QStringLiteral("tagEditorColumnRevert_title")) != nullptr);
    const auto onScreen = [tags](QQuickItem *item) { return sceneRect(item).translated(tags->position()); };
    const QList<std::pair<QString, QString>> reverts{
        {QStringLiteral("tagEditorRevert_title"), QStringLiteral("tagEditorField_artist")},
        {QStringLiteral("tagEditorRevert_artist"), QStringLiteral("tagEditorField_album")},
        {QStringLiteral("tagEditorColumnRevert_title"), QStringLiteral("tagEditorRow")},
    };
    for (const auto &[name, under] : reverts) {
        QQuickItem *revert = visibleNamed(tags, name);
        QQuickItem *below = visibleNamed(tags, under);
        QVERIFY2(revert != nullptr && below != nullptr, qPrintable(name));
        QTRY_VERIFY(!layoutPending(revert));
        // The focus Tab gives shows it, after its delay.
        revert->forceActiveFocus(Qt::TabFocusReason);
        auto *tip = revert->findChild<QObject *>(QStringLiteral("tagEditorRevertToolTip"));
        QVERIFY2(tip != nullptr, qPrintable(name));
        QTRY_VERIFY2(tip->property("opened").toBool(), qPrintable(name));
        QQuickWindow *shownIn = qvariant_cast<QQuickItem *>(tip->property("contentItem"))->window();
        QVERIFY2(shownIn != tags, qPrintable(name + QStringLiteral(": cut at the dialog's edge")));
        const QRectF glyph = onScreen(revert);
        const QRectF shown = QRectF(shownIn->geometry());
        const QString at = QStringLiteral("%1: tooltip %2,%3 %4x%5 over a glyph at %6,%7")
                               .arg(name).arg(shown.x()).arg(shown.y()).arg(shown.width()).arg(shown.height())
                               .arg(glyph.x()).arg(glyph.y());
        QVERIFY2(shown.bottom() <= glyph.top() + 1, qPrintable(at));
        QVERIFY2(qAbs(shown.right() - glyph.right()) <= 1.5, qPrintable(at));
        QVERIFY2(!shown.intersects(onScreen(below)), qPrintable(at));
        // Whole, and the glyph keeps the keyboard.
        QVERIFY2(shown.width() >= tip->property("implicitWidth").toReal() - 0.5
                     && shown.height() >= tip->property("implicitHeight").toReal() - 0.5,
                 qPrintable(at));
        QVERIFY2(revert->hasActiveFocus(), qPrintable(name));
        if (name == QLatin1String("tagEditorRevert_title")) {
            QVERIFY2(shown.top() < tags->y(), qPrintable(at));
        }
        // To a field: the table is a focus scope, which would give the
        // keyboard back to its column's Revert.
        QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_comment"));
        QVERIFY2(field != nullptr, qPrintable(name));
        field->forceActiveFocus();
        QTRY_VERIFY2(!tip->property("visible").toBool(), qPrintable(name));
        // Gone, it leaves the keyboard where it went: a popup's window hands
        // it back to what had it as the popup showed, once it has faded.
        QVERIFY2(field->hasActiveFocus(),
                 qPrintable(QStringLiteral("%1: the tooltip took the keyboard to %2")
                                .arg(name, describe(tags->activeFocusItem()))));
    }

    // Shown by the pointer while one field has the keyboard, it leaves it
    // with the field clicked next, and with the buttons' row.
    QQuickItem *revert = visibleNamed(tags, QStringLiteral("tagEditorRevert_title"));
    QQuickItem *album = visibleNamed(tags, QStringLiteral("tagEditorField_album"));
    QQuickItem *comment = visibleNamed(tags, QStringLiteral("tagEditorField_comment"));
    QQuickItem *tools = visibleNamed(tags, QStringLiteral("tagEditorToolsButton"));
    QVERIFY(revert != nullptr && album != nullptr && comment != nullptr && tools != nullptr);
    auto *tip = revert->findChild<QObject *>(QStringLiteral("tagEditorRevertToolTip"));
    QVERIFY(tip != nullptr);
    // As in a desktop's session, whose platform theme asks for hover
    // effects; the offscreen platform has none.
    QVERIFY(revert->setProperty("hoverEnabled", true));
    for (QQuickItem *next : {album, tools}) {
        comment->forceActiveFocus();
        // In two moves: a window's first one only brings the pointer in.
        QTest::mouseMove(tags, sceneRect(album).center().toPoint());
        QTest::mouseMove(tags, sceneRect(revert).center().toPoint());
        QTRY_VERIFY2(tip->property("opened").toBool(),
                     qPrintable(QStringLiteral("hovered %1, shown %2, at %3, pressed on %4")
                                    .arg(revert->property("hovered").toBool())
                                    .arg(revert->isVisible())
                                    .arg(describeItem(revert), describe(pressTargetAt(tags, sceneRect(revert).center())))));
        next->forceActiveFocus(Qt::MouseFocusReason);
        QTest::mouseMove(tags, sceneRect(album).center().toPoint());
        QTRY_VERIFY(!tip->property("visible").toBool());
        QVERIFY2(next->hasActiveFocus(), qPrintable(describe(tags->activeFocusItem())));
    }
    QVERIFY(closeTagEditor(main));
}

void UiDialogsTest::checkEditTagsStatusSaysWhatFailedWhole(DialogsWindow &main, qreal pointSize) {
    QQuickWindow *window = main.window;
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRows(4));
    QVERIFY(tags != nullptr);
    const QStringList paths = editor.loadedPaths();
    QVERIFY(paths.size() >= 2);
    const QString saveError = QStringLiteral("failed to create temporary file in /fixture/a/rather/long/folder/"
                                             "for/the/save: Permission denied (os error 13)");
    const QString renameError = QStringLiteral("a file of that name is already there");
    editor.setCell(0, QStringLiteral("genre"), QStringLiteral("Jazz"));
    editor.m_tableModel.applySaveResults({{paths.at(0), saveError}}, {});
    editor.m_tableModel.applyRenameResults({}, {{paths.at(1), renameError}});
    QVERIFY(editor.hasRowErrors());
    QObject *palette = paletteOf(window);
    const QString negative = hex(palette->property("negative").value<QColor>());
    // The Status cell of the row at `index`.
    const auto statusCell = [&](int index) -> QQuickItem * {
        for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
            if (row->property("index").toInt() == index) {
                return itemsNamed(row, QStringLiteral("tagEditorCell_status")).value(0);
            }
        }
        return nullptr;
    };
    for (const QSize size : {QSize(1600, 1000), QSize(1000, 720)}) {
        tags->resize(size);
        QTRY_COMPARE(tags->contentItem()->width(), qreal(size.width()));
        QQuickItem *saved = nullptr;
        QQuickItem *renamed = nullptr;
        QTRY_VERIFY((saved = statusCell(0)) != nullptr && (renamed = statusCell(1)) != nullptr
                    && saved->width() > 0 && !layoutPending(saved));
        for (const auto &[cell, text, error] : {std::tuple{saved, QStringLiteral("Not saved"), saveError},
                                                std::tuple{renamed, QStringLiteral("Not renamed"), renameError}}) {
            const QString at = QStringLiteral("%1 pt, %2 px: %3").arg(pointSize).arg(size.width()).arg(describeItem(cell));
            QCOMPARE(cell->property("text").toString(), text);
            QTRY_VERIFY2(!cell->property("truncated").toBool(), qPrintable(at));
            QCOMPARE(hex(cell->property("color").value<QColor>()), negative);
            QCOMPARE(cell->property("toolTipText").toString(), error);
            QCOMPARE(evaluate(cell, QStringLiteral("Accessible.description")).toString(), error);
        }
        // A row with no failure says nothing there.
        QQuickItem *other = statusCell(2);
        QVERIFY(other != nullptr);
        QCOMPARE(other->property("text").toString(), QString());
        QCOMPARE(other->property("toolTipText").toString(), QString());
    }
    // With the default font, Status is as wide as it was.
    if (pointSize <= 10) {
        tags->resize(2000, tags->height());
        QTRY_COMPARE(statusCell(0)->width(), 120.0);
    }
    QVERIFY(closeTagEditor(main));
}

// The dialogs share one look, at the default font: each footer has its
// buttons in KDE's order, on the content's inset and with glyphs that
// follow the font; their texts use one-character ellipses; and every modal
// dialog is a window of its own, with its title in KWin's title bar only.
void UiDialogsTest::dialogsShareOneLook() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    checkDialogsUseOneCharacterEllipsesAndNoTextGlyphs(window);
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY(openTheParentDialogs(main));
    runInTurn({[&] { checkDialogsPutTheirButtonsInKdesOrder(window); },
               [&] { checkDialogsPutTheirButtonsOnTheContentInset(window, 0); },
               [&] { checkDialogButtonGlyphsFollowTheFont(window, 0); },
               [&] { checkDialogsShareOneHeadingStyle(window); }});
    closeTheParentDialogs(main);
}

// The affirmative button first, then the destructive one, then Cancel, on
// the right, as KDE orders them.
void UiDialogsTest::checkDialogsPutTheirButtonsInKdesOrder(QQuickWindow *window) {
    struct Order { const char *dialog; QStringList buttons; };
    const QList<Order> orders{
        {"quitSaveFailedDialog", {QStringLiteral("quitSaveFailedRetryButton"), QStringLiteral("quitSaveFailedQuitButton")}},
        {"tagEditorCloseConfirmDialog", {QStringLiteral("tagEditorCloseConfirmSaveButton"),
                                         QStringLiteral("tagEditorCloseConfirmDiscardButton"),
                                         QStringLiteral("tagEditorCloseConfirmKeepEditingButton")}},
        {"autoNumberDialog", {QStringLiteral("autoNumberApplyButton"), QStringLiteral("autoNumberCancelButton")}},
        {"renamePreviewDialog", {QStringLiteral("renamePreviewRenameButton"), QStringLiteral("renamePreviewCancelButton")}},
        {"removeLibraryRootConfirmDialog", {QStringLiteral("confirmDialogConfirmButton"),
                                            QStringLiteral("confirmDialogCancelButton")}},
    };
    for (const Order &order : orders) {
        QObject *dialog = object(window, QString::fromLatin1(order.dialog));
        QVERIFY2(dialog != nullptr, order.dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY2(dialog->property("opened").toBool(), order.dialog);
        qreal right = -1;
        for (const QString &name : order.buttons) {
            QQuickItem *button = nullptr;
            for (QQuickItem *candidate : itemsNamed(qvariant_cast<QQuickItem *>(dialog->property("footer")), name)) {
                button = candidate;
            }
            QVERIFY2(button != nullptr && button->isVisible(), qPrintable(name));
            QVERIFY2(sceneRect(button).left() > right, qPrintable(name));
            right = sceneRect(button).right();
        }
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }
}

// A dialog's buttons sit on its content's inset, as far from the window's
// sides and bottom as the content is from its sides and top (the compact
// dialogs' buttons were 9 px from the edges, their content 19 px).
// Buttons that share the row, such as Configure's Defaults, start on the
// inset too, on the same line. The inset is a grid unit with the default
// font and follows a larger one, up to 32 px at 24 pt (it stayed 18 px
// around 24 pt text, which crowded the window's edge).
void UiDialogsTest::checkDialogsPutTheirButtonsOnTheContentInset(QQuickWindow *window, qreal pointSize) {
    const qreal gridUnit = evaluate(object(window, QStringLiteral("quitSaveFailedDialog")),
                                    QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    QVERIFY(gridUnit > 0);
    const qreal inset = pointSize >= 24 ? 32.0 : gridUnit;
    // Every dialog in a window of its own has the one inset.
    for (const char *name : {"quitSaveFailedDialog", "libraryRootNameDialog", "removeLibraryRootConfirmDialog",
                             "tagEditorCloseConfirmDialog", "tagEditorQuitWaitDialog", "autoNumberDialog",
                             "renamePreviewDialog", "tagEditorStatusDetailsDialog", "clearDiagnosticsConfirmDialog",
                             "itunesArtworkDialog", "aboutDialog", "aboutKdeDialog", "diagnosticsDialog",
                             "propertiesDialog", "keyboardShortcutsDialog", "preferencesDialog", "tagEditorDialog"}) {
        QObject *dialog = object(window, QString::fromLatin1(name));
        QVERIFY2(dialog != nullptr, name);
        QCOMPARE(dialog->property("contentPadding").toReal(), inset);
    }
    // The dialogs with buttons on the left of the row too.
    const QStringList leftButtons{QStringLiteral("aboutDialog"), QStringLiteral("preferencesDialog"),
                                  QStringLiteral("tagEditorDialog")};
    forEachDialogWithButtons(window, [&](QObject *dialog, const QList<QQuickItem *> &buttons) {
        const QString name = dialog->objectName();
        QQuickWindow *dialogWindow = windowOf(dialog);
        const QRectF last = sceneRect(buttons.constLast());
        const QString where = QStringLiteral("%1: %2 buttons, the last at %3,%4 %5x%6 in a window %7x%8")
            .arg(name).arg(buttons.size()).arg(last.x()).arg(last.y()).arg(last.width()).arg(last.height())
            .arg(dialogWindow->width()).arg(dialogWindow->height());
        QVERIFY2(qAbs(dialogWindow->width() - last.right() - inset) <= 1.0, qPrintable(where));
        QVERIFY2(qAbs(dialogWindow->height() - last.bottom() - inset) <= 1.0, qPrintable(where));
        for (QQuickItem *button : buttons) {
            QVERIFY2(qAbs(sceneRect(button).top() - last.top()) <= 1.0, qPrintable(where));
        }
        if (leftButtons.contains(name)) {
            QVERIFY2(qAbs(sceneRect(buttons.constFirst()).left() - inset) <= 1.0,
                     qPrintable(where + QStringLiteral(", the first at %1").arg(sceneRect(buttons.constFirst()).left())));
        }
        // A compact dialog's content starts on the same inset.
        if (QQuickItem *body = visibleNamed(dialogWindow, QStringLiteral("dialogBody"))) {
            QCOMPARE(sceneRect(body).left(), inset);
            QCOMPARE(sceneRect(body).top(), inset);
            QVERIFY2(qAbs(last.top() - sceneRect(body).bottom() - inset) <= 1.0,
                     qPrintable(where + QStringLiteral(", the content ends at %1").arg(sceneRect(body).bottom())));
        }
    });
}

// The dialogs' buttons have glyphs as large as their captions' font calls
// for, Kirigami's size for labels: 16 px with the default font, larger at
// 24 pt, as the iTunes rows' (the footers kept 16 px glyphs beside 24 pt
// captions). So do Configure's Defaults, the library folders' buttons and
// the Diagnostics actions.
void UiDialogsTest::checkDialogButtonGlyphsFollowTheFont(QQuickWindow *window, qreal pointSize) {
    QObject *preferences = object(window, QStringLiteral("preferencesDialog"));
    const qreal forLabels = evaluate(preferences, QStringLiteral("Kirigami.Units.iconSizes.sizeForLabels")).toReal();
    if (pointSize > 0) {
        QVERIFY2(forLabels > 16, qPrintable(QString::number(forLabels)));
    } else {
        QCOMPARE(forLabels, 16.0);
    }
    QStringList wrong;
    const auto checkGlyph = [&](QQuickItem *button, const QString &where) {
        const QString name = evaluate(button, QStringLiteral("icon.name")).toString();
        const qreal width = evaluate(button, QStringLiteral("icon.width")).toReal();
        const qreal height = evaluate(button, QStringLiteral("icon.height")).toReal();
        if (!name.isEmpty() && (width != forLabels || height != forLabels)) {
            wrong << QStringLiteral("%1: %2 has a %3x%4 glyph, not %5")
                         .arg(where, describeItem(button)).arg(width).arg(height).arg(forLabels);
        }
    };
    int glyphs = 0;
    forEachDialogWithButtons(window, [&](QObject *dialog, const QList<QQuickItem *> &buttons) {
        for (QQuickItem *button : buttons) {
            checkGlyph(button, dialog->objectName());
            ++glyphs;
        }
    });
    QVERIFY(glyphs >= 20);

    // Beside the footers: the library folders' buttons and the Diagnostics
    // actions.
    QQuickWindow *prefs = windowOf(preferences);
    for (const char *buttonName : {"libraryRootAddButton", "libraryRootRenameButton", "libraryRootRescanButton",
                                   "libraryRootRemoveButton"}) {
        QQuickItem *button = nullptr;
        QTRY_VERIFY2((button = visibleNamed(prefs, QString::fromLatin1(buttonName))) != nullptr, buttonName);
        checkGlyph(button, QStringLiteral("Library"));
    }
    QQuickWindow *diagnosticsWindow = windowOf(object(window, QStringLiteral("diagnosticsDialog")));
    for (const char *buttonName : {"diagnosticsReloadButton", "diagnosticsClearButton", "diagnosticsOpenFolderButton",
                                   "diagnosticsCopyAllButton", "diagnosticsCopyWithoutPathsButton"}) {
        QQuickItem *button = visibleNamed(diagnosticsWindow, QString::fromLatin1(buttonName));
        QVERIFY2(button != nullptr, buttonName);
        checkGlyph(button, QStringLiteral("Diagnostics"));
    }
    QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(QLatin1Char('\n'))));
}

void UiDialogsTest::checkDialogsUseOneCharacterEllipsesAndNoTextGlyphs(QQuickWindow *window) {
    for (const char *name : {"preferencesDialog", "aboutDialog", "tagEditorDialog", "recentErrorsDialog",
                             "quitSaveFailedDialog", "autoNumberDialog", "renamePreviewDialog",
                             "tagEditorCloseConfirmDialog", "tagEditorQuitWaitDialog", "libraryRootNameDialog",
                             "propertiesDialog"}) {
        QObject *dialog = object(window, QString::fromLatin1(name));
        QVERIFY2(dialog != nullptr, name);
        if (QString::fromLatin1(name) == QStringLiteral("preferencesDialog")) {
            QVERIFY(openPreferences(window, kLibraryPage) != nullptr);
            QTRY_VERIFY(visibleNamed(windowOf(dialog), QStringLiteral("preferencesPages")) != nullptr);
        }
        const QStringList dots = textsHolding(dialog, QStringLiteral("..."));
        QVERIFY2(dots.isEmpty(), qPrintable(dots.join(QLatin1Char('\n'))));
        for (const QString &glyph : {QStringLiteral("×"), QStringLiteral("✕")}) {
            const QStringList glyphs = textsHolding(dialog, glyph);
            QVERIFY2(glyphs.isEmpty(), qPrintable(glyphs.join(QLatin1Char('\n'))));
        }
        QMetaObject::invokeMethod(dialog, "close");
    }
}

// The dialogs have one heading style: every modal dialog is a window of its
// own, with its title in KWin's title bar only, whose close button Cancels.
void UiDialogsTest::checkDialogsShareOneHeadingStyle(QQuickWindow *window) {
    // Configure's page title: the style.
    QObject *preferences = object(window, QStringLiteral("preferencesDialog"));
    QQuickItem *pageTitle = nullptr;
    QTRY_VERIFY((pageTitle = visibleNamed(windowOf(preferences), QStringLiteral("preferencesPageTitle"))) != nullptr);
    QCOMPARE(pageTitle->property("font").value<QFont>().weight(), QFont::DemiBold);

    // The windows: no heading of their own.
    for (const char *name : {"preferencesDialog", "aboutDialog", "aboutKdeDialog", "tagEditorDialog",
                             "itunesArtworkDialog"}) {
        QQuickWindow *dialogWindow = windowOf(object(window, QString::fromLatin1(name)));
        QVERIFY2(dialogWindow != nullptr, name);
        QVERIFY2(itemsNamed(dialogWindow->contentItem(), QStringLiteral("dialogHeaderTitle")).isEmpty(), name);
        QVERIFY2(textsHolding(dialogWindow->contentItem(), dialogWindow->title()).isEmpty(), name);
    }

    // Every other modal dialog is a window of its own too, above the window
    // that opens it: the main window, Configure, Edit Tags, or Diagnostics.
    // No heading of its own: KWin's title bar has the title, and its close
    // button Cancels. Configure's library page asks over it.
    QQuickWindow *prefs = windowOf(preferences);
    QQuickWindow *diagnostics = windowOf(object(window, QStringLiteral("diagnosticsDialog")));
    QQuickWindow *tags = windowOf(object(window, QStringLiteral("tagEditorDialog")));
    struct Case { const char *name; QWindow *over; };
    for (const Case &test : {Case{"quitSaveFailedDialog", window}, Case{"libraryRootNameDialog", prefs},
                             Case{"removeLibraryRootConfirmDialog", prefs}, Case{"tagEditorCloseConfirmDialog", tags},
                             Case{"tagEditorQuitWaitDialog", tags}, Case{"autoNumberDialog", tags},
                             Case{"renamePreviewDialog", tags}, Case{"tagEditorStatusDetailsDialog", tags},
                             Case{"clearDiagnosticsConfirmDialog", diagnostics}}) {
        const char *name = test.name;
        QObject *dialog = object(window, QString::fromLatin1(name));
        QVERIFY2(dialog != nullptr, name);
        QQuickWindow *dialogWindow = windowOf(dialog);
        QVERIFY2(dialogWindow != nullptr, name);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QVERIFY2(waitForDialogWindow(dialog), name);
        QVERIFY2(dialogWindow->isTopLevel(), name);
        QVERIFY2(dialogWindow->transientParent() == test.over, name);
        QCOMPARE(dialogWindow->modality(), Qt::ApplicationModal);
        QCOMPARE(dialogWindow->flags() & Qt::WindowType_Mask, Qt::Dialog);
        QVERIFY2(!dialogWindow->title().isEmpty(), name);
        QVERIFY2(textsHolding(dialogWindow->contentItem(), dialogWindow->title()).isEmpty(), name);
        QVERIFY2(itemsNamed(dialogWindow->contentItem(), QStringLiteral("dialogHeaderTitle")).isEmpty(), name);
        // The title bar's close button: a Cancel.
        QSignalSpy rejected(dialog, SIGNAL(rejected()));
        dialogWindow->close();
        QTRY_VERIFY2(!dialogWindow->isVisible(), name);
        QVERIFY2(rejected.count() == 1, name);
    }
}

namespace {

QString describeItem(QQuickItem *item) {
    const QRectF rect = sceneRect(item);
    return QStringLiteral("%1 \"%2\" %3 at %4,%5 %6x%7 (implicit %8x%9)")
        .arg(QString::fromLatin1(item->metaObject()->className()), item->objectName(),
             item->property("text").toString())
        .arg(rect.x()).arg(rect.y()).arg(rect.width()).arg(rect.height())
        .arg(item->implicitWidth()).arg(item->implicitHeight());
}

// The visible items of `window` that lie outside it, across or also down,
// or are text cut short.
QStringList itemsCrossingWindow(QQuickWindow *window, bool acrossOnly) {
    const QRectF bounds(0, 0, window->width(), window->height());
    QStringList crossing;
    const std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
        if (!item->isVisible() || item->opacity() <= 0) {
            return;
        }
        const QRectF rect = sceneRect(item);
        const bool outside = acrossOnly
            ? rect.left() < bounds.left() - 0.5 || rect.right() > bounds.right() + 0.5
            : !within(rect, bounds);
        if (item->width() > 0 && item->height() > 0 && outside) {
            crossing << describeItem(item);
        }
        if (item->property("truncated").toBool()) {
            crossing << QStringLiteral("cut short: ") + describeItem(item);
        }
        for (QQuickItem *child : item->childItems()) {
            visit(child);
        }
    };
    for (QQuickItem *child : window->contentItem()->childItems()) {
        visit(child);
    }
    return crossing;
}

// Every page of Configure Ferrous, `preferences` in `prefs`, holds its
// contents across: nothing runs past the page's visible width, in the
// form's wide layout or its narrow one; help texts wrap to the fields'
// column, the dynamic range keeps its value in view, and the page scrolls
// only down. The page list's titles and the pages' titles are whole.
void checkPreferencesPages(QObject *preferences, QQuickWindow *prefs, QQuickItem *stack, const QString &size) {
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("preferencesPageList"));
    QVERIFY(list != nullptr);
    for (int page = 0; page < 5; ++page) {
        const QString at = QStringLiteral("%1, page %2").arg(size).arg(page);
        preferences->setProperty("pageIndex", page);
        QTRY_COMPARE(stack->property("currentIndex").toInt(), page);
        QQuickItem *pageItem = configurePage(stack, page);
        // Laid out for the window's width: the form places its rows on a
        // timer of no delay, then its layouts on their polish.
        QCoreApplication::processEvents();
        QTRY_VERIFY2(!layoutPendingUnder(pageItem), qPrintable(at));
        for (QQuickItem *row : itemsNamed(list, QStringLiteral("preferencesPage_%1").arg(page))) {
            for (QQuickItem *label : itemsNamed(row, QString())) {
                QVERIFY2(!label->property("truncated").toBool(), qPrintable(describeItem(label)));
            }
        }
        QQuickItem *title = itemsNamed(pageItem, QStringLiteral("preferencesPageTitle")).value(0);
        QVERIFY(title != nullptr);
        QVERIFY2(!title->property("truncated").toBool(), qPrintable(describeItem(title)));
        const qreal pageRight = sceneRect(pageItem).left() + pageItem->property("leftPadding").toReal()
            + pageItem->property("availableWidth").toReal();
        const std::function<void(QQuickItem *)> checkWidth = [&](QQuickItem *item) {
            if (!item->isVisible() || item->opacity() <= 0) {
                return;
            }
            if (item->width() > 0) {
                QVERIFY2(sceneRect(item).right() <= pageRight + 0.5,
                         qPrintable(QStringLiteral("%1 ends at %2: ").arg(at).arg(pageRight)
                                    + describeItem(item)));
            }
            if (item->objectName().endsWith(QStringLiteral("ComboBox"))) {
                QVERIFY2(item->width() >= item->implicitWidth() - 0.5, qPrintable(describeItem(item)));
            }
            if (item->objectName() == QStringLiteral("formHelpTextLabel")) {
                // Wrapped, not cut short: Text.Wrap.
                QCOMPARE(item->property("wrapMode").toInt(), 4);
                QVERIFY2(!item->property("truncated").toBool(), qPrintable(describeItem(item)));
            }
            for (QQuickItem *child : item->childItems()) {
                checkWidth(child);
            }
        };
        for (QQuickItem *form : itemsNamed(pageItem, QStringLiteral("preferencesForm"))) {
            checkWidth(form);
        }
        if (page == kVisualizationPage) {
            QQuickItem *value = visibleNamed(prefs, QStringLiteral("dbRangeValueLabel"));
            QQuickItem *slider = visibleNamed(prefs, QStringLiteral("dbRangeSlider"));
            QVERIFY2(value != nullptr && slider != nullptr, qPrintable(at));
            QVERIFY2(value->width() >= value->implicitWidth() - 0.5, qPrintable(describeItem(value)));
            QVERIFY2(sceneRect(slider).right() <= sceneRect(value).left(), qPrintable(at));
            QVERIFY2(sceneRect(value).right() <= pageRight + 0.5, qPrintable(describeItem(value)));
        }
    }
}

// Whether each page of Configure Ferrous has its labels beside its fields.
QList<bool> formModes(QObject *preferences, QQuickItem *stack) {
    QList<bool> modes;
    for (int page = 0; page < 5; ++page) {
        preferences->setProperty("pageIndex", page);
        QQuickItem *pageItem = configurePage(stack, page);
        for (QQuickItem *form : itemsNamed(pageItem, QStringLiteral("preferencesForm"))) {
            modes.push_back(form->property("wideMode").toBool());
        }
    }
    return modes;
}

} // namespace

// The dialogs at 24 pt: Configure's lists, the buttons' glyphs and inset,
// and About, Configure and Edit Tags whole. The last check widens Configure.
void UiDialogsTest::dialogsHoldTheirContentsWithALargeFont() {
    const ScopedApplicationFont font(24);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QCOMPARE(paletteOf(window)->property("basePointSize").toReal(), 24.0);
    runInTurn({[&] { checkConfigurePageIcons(window, 24); }, [&] { checkConfigureListRowsAreAlike(window); },
               [&] { checkLibraryFolderPathsShareOneColumn(window, 24); },
               [&] { checkLibraryFoldersLabelSitsOnTheFirstFoldersBaseline(window, 1); },
               [&] { checkLibraryFoldersLabelSitsOnTheFirstFoldersBaseline(window, 3); },
               [&] {
                   QVERIFY(openTheParentDialogs(main));
                   checkDialogButtonGlyphsFollowTheFont(window, 24);
                   checkDialogsPutTheirButtonsOnTheContentInset(window, 24);
                   closeTheParentDialogs(main);
               },
               [&] { checkDialogsHoldTheirContents(main); }});
}

// At 24 pt, About, Configure and Edit Tags hold their contents: no tab,
// text or button crosses a dialog's edge or is cut short, Configure's page
// list and combo boxes fit their words, its pages fit across at any width
// of its window, and Edit Tags' fields show about 16 characters, with the
// table taking the rest.
void UiDialogsTest::checkDialogsHoldTheirContents(DialogsWindow &main) {
    QQuickWindow *window = main.window;
    TagEditorController &editor = main.editor;

    // About, on each of its tabs: nothing crosses its window's edges.
    QObject *about = object(window, QStringLiteral("aboutDialog"));
    QVERIFY(about != nullptr);
    QVERIFY(QMetaObject::invokeMethod(about, "open"));
    QVERIFY(waitForDialogWindow(about));
    QQuickWindow *aboutWindow = windowOf(about);
    QQuickItem *aboutTabs = visibleNamed(aboutWindow, QStringLiteral("aboutTabs"));
    QVERIFY(aboutTabs != nullptr);
    QQuickItem *aboutPages = visibleNamed(aboutWindow, QStringLiteral("aboutPagesView"));
    QVERIFY(aboutPages != nullptr);
    for (int tab = 0; tab < 4; ++tab) {
        about->setProperty("tabIndex", tab);
        QTRY_VERIFY(!layoutPending(aboutPages));
        const QStringList crossing = itemsCrossingWindow(aboutWindow, false);
        QVERIFY2(crossing.isEmpty(), qPrintable(QStringLiteral("tab %1:\n").arg(tab) + crossing.join(QLatin1Char('\n'))));
    }
    // Every tab whole, side by side.
    for (int i = 0; i < aboutTabs->property("count").toInt(); ++i) {
        QQuickItem *tab = nullptr;
        QMetaObject::invokeMethod(aboutTabs, "itemAt", Q_RETURN_ARG(QQuickItem *, tab), Q_ARG(int, i));
        QVERIFY(tab != nullptr);
        QVERIFY2(within(sceneRect(tab), sceneRect(aboutTabs)), qPrintable(describeItem(tab)));
    }
    QVERIFY(within(sceneRect(visibleNamed(aboutWindow, QStringLiteral("aboutCloseButton"))),
                   QRectF(0, 0, aboutWindow->width(), aboutWindow->height())));
    QMetaObject::invokeMethod(about, "close");
    QTRY_VERIFY(!about->property("visible").toBool());

    // Configure, on each of its pages: the page list as wide as its
    // longest title, and every combo box as wide as its longest option.
    QObject *preferences = openPreferences(window, kLibraryPage);
    QVERIFY(preferences != nullptr);
    QQuickWindow *prefs = windowOf(preferences);
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("preferencesPageList"));
    QVERIFY(list != nullptr);
    QVERIFY(list->width() > 176.0);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    // It opens wide enough for every page's labels beside its fields.
    QCOMPARE(formModes(preferences, stack), QList<bool>(5, true));
    checkPreferencesPages(preferences, prefs, stack, QStringLiteral("24 pt, default size"));
    QVERIFY(!QTest::currentTestFailed());
    // In a larger window too. (Narrower, configureFitsItsPagesAtAnyWidth
    // checks it.)
    prefs->resize(2200, prefs->height());
    QTRY_COMPARE(prefs->width(), 2200);
    QCOMPARE(formModes(preferences, stack), QList<bool>(5, true));
    checkPreferencesPages(preferences, prefs, stack, QStringLiteral("24 pt, wide"));
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY(reject(preferences));

    // Edit Tags: the fields' column holds its labels and a field of 11
    // average characters, a name of about 12, and the table starts after
    // it (with 16, the column took 540 px of a 1600 px window).
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(12));
    QVERIFY(tags != nullptr);
    QQuickItem *title = nullptr;
    QTRY_VERIFY((title = visibleNamed(tags, QStringLiteral("tagEditorField_title"))) != nullptr);
    const qreal eleven = 11 * QFontMetricsF(title->property("font").value<QFont>()).averageCharWidth();
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    for (const QString &key : {QStringLiteral("title"), QStringLiteral("artist"), QStringLiteral("album"),
                               QStringLiteral("albumArtist"), QStringLiteral("genre"), QStringLiteral("year"),
                               QStringLiteral("comment")}) {
        QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_") + key);
        QQuickItem *label = visibleNamed(tags, QStringLiteral("tagEditorLabel_") + key);
        QVERIFY2(field != nullptr && label != nullptr, qPrintable(key));
        QVERIFY2(field->width() >= eleven, qPrintable(QStringLiteral("%1: %2 < %3").arg(key).arg(field->width()).arg(eleven)));
        QVERIFY2(!label->property("truncated").toBool(), qPrintable(describeItem(label)));
        QVERIFY2(sceneRect(label).right() <= sceneRect(field).left(), qPrintable(key));
        QVERIFY2(sceneRect(field).right() < sceneRect(table).left(), qPrintable(key));
    }
    // Track and Disc end where the other fields do, at a large font too.
    for (const QString &total : {QStringLiteral("totalTracks"), QStringLiteral("totalDiscs")}) {
        QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_") + total);
        QVERIFY2(field != nullptr, qPrintable(total));
        QCOMPARE(sceneRect(field).right(), sceneRect(title).right());
    }

    // The table's headers whole, with their Revert beside them once the
    // edits change their column: at 24 pt Year and Disc elided to a letter.
    // The columns are wider for them, and the table scrolls sideways
    // rather than squeeze them; the track numbers are whole too.
    QVariantList everyRow;
    for (int row = 0; row < 12; ++row) {
        everyRow << row;
    }
    editor.applyBulkFieldToRows(everyRow, QStringLiteral("year"), QStringLiteral("2001"));
    editor.applyBulkFieldToRows(everyRow, QStringLiteral("discNo"), QStringLiteral("1"));
    editor.applyBulkFieldToRows(everyRow, QStringLiteral("trackNo"), QStringLiteral("10"));
    QQuickItem *header = visibleNamed(tags, QStringLiteral("tagEditorTableHeader"));
    QVERIFY(header != nullptr);
    qreal columnsWidth = 0;
    for (const QString &key : {QStringLiteral("trackNo"), QStringLiteral("title"), QStringLiteral("artist"),
                               QStringLiteral("album"), QStringLiteral("genre"), QStringLiteral("year"),
                               QStringLiteral("discNo"), QStringLiteral("fileName"), QStringLiteral("formatKind"),
                               QStringLiteral("directory"), QStringLiteral("status")}) {
        QQuickItem *column = named(tags, QStringLiteral("tagEditorColumn_") + key);
        QVERIFY2(column != nullptr, qPrintable(key));
        if (key == QStringLiteral("status")) {
            // The edits bring no Status column.
            QCOMPARE(column->width(), 0.0);
            QVERIFY(!column->isVisible());
            continue;
        }
        columnsWidth += column->width();
        QQuickItem *label = itemsNamed(column, QStringLiteral("tagEditorColumnLabel")).at(0);
        QTRY_VERIFY2(!label->property("truncated").toBool() && label->width() >= label->implicitWidth() - 0.5,
                     qPrintable(describeItem(label)));
        QVERIFY2(within(sceneRect(label), sceneRect(column)), qPrintable(describeItem(label)));
        if (QQuickItem *revert = named(tags, QStringLiteral("tagEditorColumnRevert_") + key)) {
            if (revert->isVisible()) {
                QVERIFY2(within(sceneRect(revert), sceneRect(column)), qPrintable(key));
                // Beside the label once the header row lays it out.
                QTRY_VERIFY2(sceneRect(label).right() <= sceneRect(revert).left() + 0.5
                                 || sceneRect(revert).right() <= sceneRect(label).left() + 0.5,
                             qPrintable(key));
            }
        }
    }
    QVERIFY(named(tags, QStringLiteral("tagEditorColumnRevert_year"))->isVisible());
    // Title, Artist and Album as much wider as the font is larger than the
    // default 10 pt, which once left them their 10 pt widths and cut
    // ordinary values to a few letters. The table scrolls sideways at this
    // font, with each at its least: 100 px scaled, or what its values need.
    for (const QString &key : {QStringLiteral("title"), QStringLiteral("artist"), QStringLiteral("album")}) {
        QQuickItem *column = named(tags, QStringLiteral("tagEditorColumn_") + key);
        QVERIFY2(column->width() >= std::round(100 * 2.4) - 0.5, qPrintable(describeItem(column)));
        // An ordinary value is whole.
        for (QQuickItem *cell : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_") + key)) {
            QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
        }
    }
    QVERIFY(table->property("contentWidth").toReal() >= columnsWidth);
    QVERIFY(table->property("contentWidth").toReal() > table->width());
    for (QQuickItem *row : itemsNamed(tags->contentItem(), QStringLiteral("tagEditorRow"))) {
        for (QQuickItem *cell : tagEditorCellsOf(row)) {
            if (cell->property("text").toString() == QStringLiteral("10")
                || cell->property("text").toString() == QStringLiteral("2001")) {
                QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
            }
        }
    }
    QVERIFY(closeTagEditor(main));
}

// A compact dialog's measure is about 46 characters of the body font: at
// 24 pt, a confirmation's question is on one line, rather than broken after
// 28 characters in the 450 px it had. With KDE's default 10 pt font, it
// opens at 450 px, as before.
void UiDialogsTest::checkCompactDialogsKeepTheirMeasure(QQuickWindow *window, qreal pointSize) {
    QObject *diagnostics = object(window, QStringLiteral("diagnosticsDialog"));
    QVERIFY(diagnostics != nullptr);
    QVERIFY(QMetaObject::invokeMethod(diagnostics, "open"));
    QVERIFY(waitForDialogWindow(diagnostics));
    QObject *confirm = object(window, QStringLiteral("clearDiagnosticsConfirmDialog"));
    QVERIFY(confirm != nullptr);
    QVERIFY(QMetaObject::invokeMethod(confirm, "open"));
    QVERIFY(waitForDialogWindow(confirm));
    QQuickWindow *confirmWindow = windowOf(confirm);
    QQuickItem *message = visibleNamed(confirmWindow, QStringLiteral("confirmDialogMessage"));
    QVERIFY(message != nullptr);
    QCOMPARE(message->property("text").toString(), QStringLiteral("Delete the diagnostics log?"));
    const QFontMetricsF body(paletteOf(window)->property("baseFont").value<QFont>());
    const qreal padding = confirm->property("contentPadding").toReal();
    const qreal measure = confirm->property("measureWidth").toReal();
    QCOMPARE(measure, std::ceil(46 * body.averageCharWidth() + 2 * padding));
    if (pointSize > 10) {
        // The measure, wider than 450 px, within the screen's room.
        QVERIFY2(measure > 450, qPrintable(QString::number(measure)));
        QCOMPARE(confirmWindow->width(), int(measure));
    } else {
        QVERIFY2(measure < 450, qPrintable(QString::number(measure)));
        QCOMPARE(confirmWindow->width(), 450);
    }
    // The question on one line, and nothing cut short or over an edge.
    QTRY_COMPARE(message->property("lineCount").toInt(), 1);
    const QStringList crossing = itemsCrossingWindow(confirmWindow, false);
    QVERIFY2(crossing.isEmpty(), qPrintable(crossing.join(QLatin1Char('\n'))));
    QVERIFY(reject(confirm));
    QVERIFY(QMetaObject::invokeMethod(diagnostics, "reject"));
}

void UiDialogsTest::dialogsScaleWithKdesFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The dialogs in KDE's default font, Noto Sans, at its default 10 pt and at
// 24 pt: their glyphs and measures, and Edit Tags' text whole in its fields
// and its Status column.
void UiDialogsTest::dialogsScaleWithKdesFont() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkDialogGlyphsAndMeasuresFollowTheFont(main, pointSize); },
               [&] { checkEditTagsNumberPairsShowMultipleValuesWhole(main, pointSize); },
               [&] { checkEditTagsStatusSaysWhatFailedWhole(main, pointSize); }});
}

// The dialogs' glyphs beside text are as large as a line of the font holds
// (UiPalette.labelIconSize, Kirigami's size for labels), and their measures
// tuned at 10 pt grow with the font (UiPalette.scaledSize); the default
// 10 pt font draws them as they were (at 24 pt Configure's folder list
// stopped at its buttons and cut the path beside free room, with a 16 px
// folder glyph; Recent Issues kept 460 px and a 16 px severity glyph;
// About's icon stayed 48 px).
void UiDialogsTest::checkDialogGlyphsAndMeasuresFollowTheFont(DialogsWindow &main, qreal pointSize) {
    QQuickWindow *window = main.window;
    TagEditorController &editor = main.editor;
    const bool large = pointSize > 10;
    QObject *palette = paletteOf(window);
    const qreal labelIcon = palette->property("labelIconSize").toReal();
    const qreal fontScale = palette->property("fontScale").toReal();
    const auto scaled = [&](qreal size) { return std::max(size, qreal(std::round(size * fontScale))); };
    const qreal gridUnit = evaluate(palette, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    if (large) {
        QCOMPARE(labelIcon, evaluate(palette, QStringLiteral("Kirigami.Units.iconSizes.sizeForLabels")).toReal());
        QVERIFY2(labelIcon >= 32, qPrintable(QString::number(labelIcon)));
        QCOMPARE(fontScale, pointSize / 10);
    } else {
        QCOMPARE(labelIcon, 16.0);
        QCOMPARE(fontScale, 1.0);
    }

    // Configure's library folders: the list as wide as 29 grid units scaled
    // with the font where the page has the room, the folder glyph as large
    // as the row's text holds, and the note under a folder on its text's x.
    QVERIFY(bridgeOf(window)->setProperty("libraryRootEntries", QVariantList{
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/a/folder/with/a/rather/long/path/to/its/music")},
                    {QStringLiteral("name"), QStringLiteral("Shelf")},
                    {QStringLiteral("trackCount"), 3},
                    {QStringLiteral("unwatchedReason"), QStringLiteral("a network share")}},
    }));
    QObject *preferences = openPreferences(window, kLibraryPage);
    QVERIFY(preferences != nullptr);
    QQuickWindow *prefs = windowOf(preferences);
    prefs->resize(2400, prefs->height());
    QTRY_COMPARE(prefs->width(), 2400);
    QQuickItem *frame = nullptr;
    QQuickItem *buttons = nullptr;
    QTRY_VERIFY((frame = visibleNamed(prefs, QStringLiteral("libraryRootListFrame"))) != nullptr);
    QTRY_VERIFY((buttons = visibleNamed(prefs, QStringLiteral("libraryRootAddButton"))) != nullptr);
    const qreal listWidth = std::max(scaled(29 * gridUnit),
                                     buttons->parentItem()->implicitWidth());
    QTRY_COMPARE(frame->width(), listWidth);
    if (!large) {
        QCOMPARE(listWidth, 29 * gridUnit);
    }
    QQuickItem *row = nullptr;
    QTRY_VERIFY((row = visibleNamed(prefs, QStringLiteral("libraryRootRow"))) != nullptr && !layoutPending(row));
    QQuickItem *folderIcon = itemsNamed(row, QStringLiteral("libraryRootIcon")).value(0);
    QQuickItem *name = itemsNamed(row, QStringLiteral("libraryRootName")).value(0);
    QQuickItem *path = itemsNamed(row, QStringLiteral("libraryRootPath")).value(0);
    QQuickItem *note = itemsNamed(row, QStringLiteral("libraryRootUnwatchedLabel")).value(0);
    QVERIFY(folderIcon != nullptr && name != nullptr && path != nullptr && note != nullptr);
    QCOMPARE(folderIcon->width(), labelIcon);
    QCOMPARE(folderIcon->height(), labelIcon);
    // Drawn in one colour at either size: Breeze's 32 px folder is in full
    // colour.
    {
        QTRY_VERIFY(folderIcon->property("valid").toBool());
        QTest::qWait(50);
        const QImage shown = prefs->grabWindow().convertToFormat(QImage::Format_RGB32);
        const qreal dpr = shown.devicePixelRatio();
        const QRect pixels = QRectF(sceneRect(folderIcon).topLeft() * dpr, sceneRect(folderIcon).size() * dpr).toRect();
        int saturated = 0;
        for (int y = pixels.top(); y <= pixels.bottom(); ++y) {
            for (int x = pixels.left(); x <= pixels.right(); ++x) {
                saturated += QColor(shown.pixel(x, y)).hsvSaturation() > 80;
            }
        }
        QVERIFY2(saturated == 0, qPrintable(QStringLiteral("%1 coloured pixels").arg(saturated)));
    }
    QVERIFY(note->isVisible());
    QVERIFY2(qAbs(sceneRect(note).left() - sceneRect(name).left()) < 0.5,
             qPrintable(describeItem(note) + QStringLiteral(" / ") + describeItem(name)));
    // The name and the path 10 px apart, scaled with the font (a fixed
    // 10 px between them at 24 pt).
    {
        const qreal rowSpacing = evaluate(palette, QStringLiteral("Kirigami.Units.largeSpacing")).toReal() + 2;
        QCOMPARE(rowSpacing, 10.0);
        // Within the pixel the name's measured width leaves.
        const qreal gap = sceneRect(path).left() - sceneRect(name).right();
        QVERIFY2(gap >= scaled(rowSpacing) && gap < scaled(rowSpacing) + 1,
                 qPrintable(QStringLiteral("%1 px").arg(gap)));
    }
    // With the room, the path is whole.
    QTRY_VERIFY2(!path->property("truncated").toBool(),
                 qPrintable(describeItem(path)));
    QVERIFY(reject(preferences));

    // Recent Issues: 460 px, or with a larger font what it needs up to
    // that scaled with it, within the window, and its severity glyph as
    // large as a line holds, centred on the title's lowercase.
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QVERIFY(openIssues(window));
    QObject *issues = object(window, QStringLiteral("recentErrorsDialog"));
    QVERIFY(issues != nullptr);
    const qreal edgeMargin = issues->property("edgeMargin").toReal();
    const qreal issuesWidth = issues->property("width").toReal();
    if (large) {
        QVERIFY2(issuesWidth > 460 && issuesWidth <= scaled(460) + 0.5, qPrintable(QString::number(issuesWidth)));
        QVERIFY2(issuesWidth <= window->width() - 2 * edgeMargin + 0.5, qPrintable(QString::number(issuesWidth)));
    } else {
        QCOMPARE(issuesWidth, 460.0);
    }
    QList<QQuickItem *> rows;
    QTRY_COMPARE((rows = itemsNamed(window->contentItem(), QStringLiteral("errorHistoryRow"))).size(), 1);
    QQuickItem *glyph = itemsNamed(rows.first(), QStringLiteral("errorHistoryGlyph")).value(0);
    QQuickItem *heading = itemsNamed(rows.first(), QStringLiteral("errorHistoryHeading")).value(0);
    QVERIFY(glyph != nullptr && heading != nullptr);
    QTRY_VERIFY(!layoutPending(rows.first()));
    QCOMPARE(glyph->width(), labelIcon);
    QCOMPARE(glyph->height(), labelIcon);
    const qreal xMiddle = sceneRect(heading).top() + heading->baselineOffset()
        - QFontMetricsF(heading->property("font").value<QFont>()).xHeight() / 2;
    QVERIFY2(qAbs(sceneRect(glyph).center().y() - xMiddle) <= 0.5,
             qPrintable(describeItem(glyph) + QStringLiteral(", the title's x-height centred at %1").arg(xMiddle)));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!issues->property("visible").toBool());

    // About's icon, 48 px with the default font, larger with a larger one.
    QObject *about = object(window, QStringLiteral("aboutDialog"));
    QVERIFY(about != nullptr);
    QVERIFY(QMetaObject::invokeMethod(about, "open"));
    QVERIFY(waitForDialogWindow(about));
    QQuickItem *icon = visibleNamed(windowOf(about), QStringLiteral("aboutIcon"));
    QVERIFY(icon != nullptr);
    QCOMPARE(icon->width(), scaled(48));
    QCOMPARE(icon->height(), scaled(48));
    if (large) {
        QVERIFY(icon->width() > 48);
    }
    QVERIFY(QMetaObject::invokeMethod(about, "close"));
    QTRY_VERIFY(!about->property("visible").toBool());

    // Edit Tags: a changed field's Revert, in the field, has a glyph as
    // large as a line holds, as the column's Revert has, and 16 px with the
    // default font (not 16 px beside 32 px text at 24 pt).
    QQuickWindow *tags = openTagEditor(main, tagRows(8));
    QVERIFY(tags != nullptr);
    editor.selectAllRows();
    QQuickItem *field = nullptr;
    QTRY_VERIFY((field = visibleNamed(tags, QStringLiteral("tagEditorField_genre"))) != nullptr);
    QQuickItem *revert = named(tags, QStringLiteral("tagEditorRevert_genre"));
    QVERIFY(revert != nullptr);
    field->forceActiveFocus();
    QTest::keyClick(tags, Qt::Key_A, Qt::ControlModifier);
    for (const char letter : QByteArrayLiteral("Ambient")) {
        QTest::keyClick(tags, letter);
    }
    QTest::keyClick(tags, Qt::Key_Tab);
    QTRY_VERIFY(revert->isVisible());
    const qreal smallSpacing = evaluate(palette, QStringLiteral("Kirigami.Units.smallSpacing")).toReal();
    QCOMPARE(revert->width(), labelIcon + 2 * smallSpacing);
    QCOMPARE(revert->height(), revert->width());
    QCOMPARE(evaluate(revert, QStringLiteral("icon.width")).toReal(), labelIcon);
    QCOMPARE(evaluate(revert, QStringLiteral("icon.height")).toReal(), labelIcon);
    // Within the field, clear of its text.
    QVERIFY2(sceneRect(field).contains(sceneRect(revert)),
             qPrintable(describeItem(revert) + QStringLiteral(" / ") + describeItem(field)));
    QCOMPARE(field->property("rightPadding").toReal(), revert->width() + smallSpacing);
    QVERIFY(closeTagEditor(main));
}

// A Recent Issues link's states are three steps: hover the quietest, a
// faint accent fill in a half-strength ring of the focus colour (the
// accent's outline alone read as the keyboard's focus); Breeze's pressed
// fill, the accent at 30 %, within the accent's outline on the first frame
// of the press, as the other flat actions have it; and the focus ring. The
// link's ink reads on each.
void UiDialogsTest::checkRecentIssuesLinkPressShowsAtOnce(QQuickWindow *window) {
    clearIssues(window);
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QVERIFY(openIssues(window));
    QQuickItem *action = visibleNamed(window, QStringLiteral("errorHistoryActionButton"));
    QVERIFY(action != nullptr);
    auto *background = qvariant_cast<QQuickItem *>(action->property("background"));
    auto *caption = qvariant_cast<QQuickItem *>(action->property("contentItem"));
    QVERIFY(background != nullptr && caption != nullptr);
    const auto fill = [&]() { return background->property("color").value<QColor>(); };
    const auto outline = [&]() { return QQmlProperty(background, QStringLiteral("border.width")).read().toReal(); };
    const auto outlineColor = [&]() {
        return hex(QQmlProperty(background, QStringLiteral("border.color")).read().value<QColor>());
    };
    const QColor chrome = tokenOf(window, "chrome");
    const QColor accent = tokenOf(window, "accent");
    const auto inkReadsOn = [&](const QColor &under) {
        const QColor ink = caption->property("color").value<QColor>();
        if (contrastRatio(ink, under) >= 4.5) {
            return true;
        }
        qWarning().noquote() << describeContrast(QStringLiteral("link"), ink, under);
        return false;
    };
    // As in a desktop's session, whose platform theme asks for hover
    // effects; the offscreen platform has none.
    QVERIFY(action->setProperty("hoverEnabled", true));
    // At rest, with the keyboard in the content, nothing but the link.
    visibleNamed(window, QStringLiteral("errorHistoryContent"))->forceActiveFocus(Qt::OtherFocusReason);
    QTRY_VERIFY(!action->property("visualFocus").toBool());
    const QPoint centre = action->mapToScene(QPointF(action->width() / 2, action->height() / 2)).toPoint();
    const QPoint away = action->mapToScene(QPointF(action->width() / 2, -action->height())).toPoint();
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!action->property("hovered").toBool());
    QCOMPARE(fill().alpha(), 0);
    QCOMPARE(outline(), 0.0);
    QVERIFY(inkReadsOn(chrome));
    // Hovered: the quietest step, the accent at 8 % in a 1 px ring of the
    // focus colour at half strength (the accent's outline alone read as the
    // keyboard's focus).
    const QColor focusRing = tokenOf(window, "focusRing");
    const auto ring = [&]() { return QQmlProperty(background, QStringLiteral("border.color")).read().value<QColor>(); };
    QTest::mouseMove(window, centre);
    QTRY_VERIFY(action->property("hovered").toBool());
    QCOMPARE(fill().rgb(), accent.rgb());
    QVERIFY2(qAbs(fill().alphaF() - 0.08F) < 0.01F, qPrintable(hex(fill())));
    QCOMPARE(outline(), 1.0);
    QCOMPARE(ring().rgb(), focusRing.rgb());
    QVERIFY2(qAbs(ring().alphaF() - 0.5F) < 0.01F, qPrintable(hex(ring())));
    QVERIFY(inkReadsOn(drawnOver(fill(), chrome)));
    const QImage hoverFrame = window->grabWindow().convertToFormat(QImage::Format_RGB32);
    const QColor hoverDrawn(hoverFrame.pixel(
        (action->mapToScene(QPointF(3, action->height() / 2)) * hoverFrame.devicePixelRatio()).toPoint()));
    const int hoverStep = qAbs(hoverDrawn.red() - chrome.red()) + qAbs(hoverDrawn.green() - chrome.green())
        + qAbs(hoverDrawn.blue() - chrome.blue());
    QVERIFY2(hoverStep > 0, qPrintable(QStringLiteral("%1 on %2").arg(hex(hoverDrawn), hex(chrome))));
    // Pressed: the fill at once, within the accent's outline, a clear step
    // from the hover.
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, centre);
    QVERIFY(action->property("down").toBool());
    QColor pressed = accent;
    pressed.setAlphaF(0.3F);
    const QColor expected = drawnOver(pressed, chrome);
    QVERIFY2(qAbs(fill().alphaF() - 0.3F) < 0.01F, qPrintable(hex(fill())));
    QCOMPARE(outline(), 1.0);
    QCOMPARE(outlineColor(), hex(accent));
    const QImage frame = window->grabWindow().convertToFormat(QImage::Format_RGB32);
    const QPointF inside = action->mapToScene(QPointF(3, action->height() / 2)) * frame.devicePixelRatio();
    // Drawn in that first frame, give or take the blend's rounding.
    const QColor drawn(frame.pixel(inside.toPoint()));
    QVERIFY2(qAbs(drawn.red() - expected.red()) <= 3 && qAbs(drawn.green() - expected.green()) <= 3
                 && qAbs(drawn.blue() - expected.blue()) <= 3,
             qPrintable(QStringLiteral("%1, not %2").arg(hex(drawn), hex(expected))));
    // A clear step from the hover's faint fill.
    const int step = qAbs(drawn.red() - hoverDrawn.red()) + qAbs(drawn.green() - hoverDrawn.green())
        + qAbs(drawn.blue() - hoverDrawn.blue());
    QVERIFY2(step >= 45, qPrintable(QStringLiteral("%1 on %2").arg(hex(drawn), hex(hoverDrawn))));
    QVERIFY(inkReadsOn(drawn));
    // With a margin that rounding to pixels cannot take away.
    QVERIFY(contrastRatio(caption->property("color").value<QColor>(), expected) >= 4.55);
    // The release, off the button so it does nothing: back to rest at once.
    QTest::mouseMove(window, away);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, away);
    QTRY_VERIFY(!action->property("down").toBool());
    QTRY_VERIFY(!action->property("hovered").toBool());
    QCOMPARE(fill().alpha(), 0);
    QCOMPARE(outline(), 0.0);
    // The keyboard's ring. The press left it the pointer's focus.
    visibleNamed(window, QStringLiteral("errorHistoryContent"))->forceActiveFocus(Qt::OtherFocusReason);
    action->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(action->property("visualFocus").toBool());
    QCOMPARE(outline(), 2.0);
    QCOMPARE(ring().rgba(), focusRing.rgba());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!object(window, QStringLiteral("recentErrorsDialog"))->property("visible").toBool());
}

void UiDialogsTest::autoNumberCheckBoxesStartOnTheFieldsEdge_data() {
    QTest::addColumn<QString>("widgetStyle");
    QTest::newRow("default style") << QString();
    QTest::newRow("Breeze") << QStringLiteral("Breeze");
}

// Auto Number's check boxes are drawn from the fields' left edge: their
// boxes start in the column the fields' frames do. Breeze draws a 16 px box
// in the middle of a 20 px indicator, which left them 2 px in.
void UiDialogsTest::autoNumberCheckBoxesStartOnTheFieldsEdge() {
    QFETCH(QString, widgetStyle);
    const QString previousStyle = QApplication::style()->name();
    const auto restoreStyle = qScopeGuard([&] { QApplication::setStyle(previousStyle); });
    if (!widgetStyle.isEmpty()) {
        if (!QStyleFactory::keys().contains(widgetStyle, Qt::CaseInsensitive)) {
            QSKIP("The Breeze widget style is not installed.");
        }
        QApplication::setStyle(widgetStyle);
    }
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QVERIFY(openTagEditor(main, tagRows(4)) != nullptr);
    QObject *dialog = object(window, QStringLiteral("autoNumberDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
    QVERIFY(waitForDialogWindow(dialog));
    QQuickWindow *numbers = windowOf(dialog);
    QQuickItem *body = visibleNamed(numbers, QStringLiteral("dialogBody"));
    QVERIFY(body != nullptr);
    QTRY_VERIFY(!layoutPending(body));
    QQuickItem *field = visibleNamed(numbers, QStringLiteral("autoNumberStartingTrackField"));
    QVERIFY(field != nullptr);
    QTest::qWait(100);
    const QImage shown = numbers->grabWindow().convertToFormat(QImage::Format_RGB32);
    const qreal dpr = shown.devicePixelRatio();
    // The first column, from a little left of `item`, drawn in other than
    // the window's colour on the line through its middle.
    const auto inkStart = [&](QQuickItem *item) {
        const QRectF rect = sceneRect(item);
        const int y = int((rect.top() + rect.height() / 2) * dpr);
        const QRgb window = shown.pixel(1, y);
        for (int x = std::max(0, int((rect.left() - 8) * dpr)); x < int(rect.right() * dpr); ++x) {
            const QColor pixel(shown.pixel(x, y));
            const QColor background(window);
            if (qAbs(pixel.red() - background.red()) + qAbs(pixel.green() - background.green())
                    + qAbs(pixel.blue() - background.blue()) > 24) {
                return x;
            }
        }
        return -1;
    };
    const int fieldInk = inkStart(field);
    QVERIFY(fieldInk >= 0);
    for (const QString &name : {QStringLiteral("autoNumberWriteTotalsCheck"), QStringLiteral("autoNumberWriteDiscCheck"),
                                QStringLiteral("autoNumberResetOnDiscCheck"), QStringLiteral("autoNumberResetOnFolderCheck")}) {
        QQuickItem *check = visibleNamed(numbers, name);
        QVERIFY2(check != nullptr, qPrintable(name));
        auto *indicator = qvariant_cast<QQuickItem *>(check->property("indicator"));
        QVERIFY(indicator != nullptr);
        // The box's own column, in the indicator.
        const int boxInk = inkStart(indicator);
        QVERIFY2(boxInk == fieldInk, qPrintable(QStringLiteral("%1: its box from x %2, the field's frame from %3 (%4)")
                                                    .arg(name).arg(boxInk).arg(fieldInk).arg(describeItem(indicator))));
    }
    QVERIFY(reject(dialog));
    main.editor.close();
}

namespace {

// The strongest ink of `text` as drawn in `shown`: the pixel in its box
// furthest in contrast from `background`, as the reviews measure it.
std::pair<double, QColor> strongestInk(const QImage &shown, QQuickItem *text, const QColor &background) {
    const qreal dpr = shown.devicePixelRatio();
    const QRect pixels = QRectF(sceneRect(text).topLeft() * dpr, sceneRect(text).size() * dpr).toAlignedRect()
        .intersected(shown.rect());
    double best = 1;
    QColor ink = background;
    for (int y = pixels.top(); y <= pixels.bottom(); ++y) {
        for (int x = pixels.left(); x <= pixels.right(); ++x) {
            const QColor pixel(shown.pixel(x, y));
            const double ratio = contrastRatio(pixel, background);
            if (ratio > best) {
                best = ratio;
                ink = pixel;
            }
        }
    }
    return {best, ink};
}

// The colour drawn at `scenePoint` of `window`.
QColor drawnAt(const QImage &shown, const QPointF &scenePoint) {
    return QColor(shown.pixel((scenePoint * shown.devicePixelRatio()).toPoint()));
}

} // namespace

// The quiet numbers of the dialogs' lists read at 4.5:1 or more as drawn,
// on their row at rest, under the pointer and selected, with the list
// focused or not: Configure's library folders' track counts and Edit
// Tags' track numbers (in Breeze Light, "3 tracks" on a hovered
// folder drew at 4.48:1 and a selected row's "1" at 4.39:1, their
// colours at 4.64:1 and 5.08:1, which small figures lose to subpixel
// antialiasing). Their colours are rowFigureContrast on the row as drawn,
// which keeps that margin, and quieter than the text.
void UiDialogsTest::dialogListNumbersReadAsDrawn() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    const QColor text = tokenOf(window, "text");
    const double figureContrast = paletteOf(window)->property("rowFigureContrast").toDouble();
    QVERIFY(figureContrast >= 5.0);
    QStringList failures;
    // Measures `number` on its row, whose background shows at `clear`.
    const auto check = [&](QQuickWindow *shownIn, QQuickItem *number, const QPointF &clear, const QString &where) {
        const QImage shown = shownIn->grabWindow().convertToFormat(QImage::Format_RGB32);
        const QColor background = drawnAt(shown, clear);
        const QString name = QStringLiteral("%1: \"%2\"").arg(where, number->property("text").toString());
        const auto [ratio, ink] = strongestInk(shown, number, background);
        if (ratio < 4.5) {
            failures << QStringLiteral("%1 drawn %2 on %3, %4:1").arg(name, ink.name(), background.name())
                            .arg(ratio, 0, 'f', 2);
        }
        const QColor color = number->property("color").value<QColor>();
        const double declared = contrastRatio(color, background);
        // Half a step of a colour channel's rounding either way.
        if (declared < figureContrast - 0.05) {
            failures << QStringLiteral("%1 is %2 on %3, %4:1").arg(name, color.name(), background.name())
                            .arg(declared, 0, 'f', 2);
        }
        if (declared >= contrastRatio(text, background)) {
            failures << QStringLiteral("%1 (%2) is not quieter than the text (%3)").arg(name, color.name(), text.name());
        }
    };

    // Configure's library folders.
    QVERIFY(bridgeOf(window)->setProperty("libraryRootEntries", QVariantList{
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/one")}, {QStringLiteral("name"), QStringLiteral("Shelf")},
                    {QStringLiteral("trackCount"), 3}},
        QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture/two")}, {QStringLiteral("trackCount"), 180}},
    }));
    QObject *preferences = openPreferences(window, kLibraryPage);
    QVERIFY(preferences != nullptr);
    QQuickWindow *prefs = windowOf(preferences);
    QQuickItem *list = nullptr;
    QTRY_VERIFY((list = visibleNamed(prefs, QStringLiteral("libraryRootList"))) != nullptr);
    QList<QQuickItem *> folders;
    QTRY_COMPARE((folders = itemsNamed(list, QStringLiteral("libraryRootRow"))).size(), 2);
    std::sort(folders.begin(), folders.end(), [](QQuickItem *a, QQuickItem *b) { return a->y() < b->y(); });
    QTRY_VERIFY(!layoutPending(folders.at(1)));
    // Whether a row's hover tint has faded all the way in or out.
    const auto settled = [](QQuickItem *row) {
        for (QQuickItem *tint : itemsNamed(row, QStringLiteral("rowBackgroundHover"))) {
            if (tint->opacity() != (tint->parentItem()->property("hovered").toBool() ? 1.0 : 0.0)) {
                return false;
            }
        }
        return true;
    };
    const auto folderCheck = [&](const QString &state) {
        for (QQuickItem *row : folders) {
            QTRY_VERIFY(settled(row));
        }
        for (QQuickItem *row : folders) {
            QQuickItem *count = itemsNamed(row, QStringLiteral("libraryRootTrackCount")).value(0);
            QVERIFY(count != nullptr);
            // Between the path and the count.
            const QPointF clear(sceneRect(count).left() - 3, sceneRect(count).center().y());
            check(prefs, count, clear, QStringLiteral("library folder, %1").arg(state));
        }
    };
    folderCheck(QStringLiteral("at rest"));
    for (QQuickItem *row : folders) {
        QTest::mouseMove(prefs, sceneRect(row).center().toPoint());
        QTRY_VERIFY(row->property("hovered").toBool());
        QTRY_VERIFY(settled(row));
        folderCheck(QStringLiteral("hovered"));
    }
    click(prefs, folders.at(1));
    QTRY_VERIFY(folders.at(1)->property("highlighted").toBool() && list->hasActiveFocus());
    QTRY_VERIFY(settled(folders.at(1)));
    folderCheck(QStringLiteral("selected, hovered"));
    QTest::mouseMove(prefs, QPoint(2, 2));
    QTRY_VERIFY(!folders.at(1)->property("hovered").toBool() && settled(folders.at(1)));
    folderCheck(QStringLiteral("selected"));
    visibleNamed(prefs, QStringLiteral("libraryWatchCheckBox"))->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(!list->hasActiveFocus());
    folderCheck(QStringLiteral("selected, the list unfocused"));
    QVERIFY(reject(preferences));

    // Edit Tags' track numbers.
    QQuickWindow *tags = openTagEditor(main, tagRows(3));
    QVERIFY(tags != nullptr);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QList<QQuickItem *> rows;
    QTRY_COMPARE((rows = itemsNamed(table, QStringLiteral("tagEditorRow"))).size(), 3);
    std::sort(rows.begin(), rows.end(), [](QQuickItem *a, QQuickItem *b) { return a->y() < b->y(); });
    QTRY_VERIFY(!layoutPending(rows.at(0)));
    const auto rowCheck = [&](const QString &state) {
        for (QQuickItem *row : rows) {
            QTRY_VERIFY(settled(row));
        }
        for (QQuickItem *row : rows) {
            QQuickItem *number = itemsNamed(row, QStringLiteral("tagEditorCell_trackNo")).value(0);
            QVERIFY(number != nullptr);
            // The cell's left padding, clear of the number at its right.
            const QPointF clear(sceneRect(number).left() + 2, sceneRect(number).center().y());
            check(tags, number, clear, QStringLiteral("track number, %1").arg(state));
        }
    };
    rowCheck(QStringLiteral("at rest"));
    for (QQuickItem *row : rows) {
        // Over its cells: the row's tint shows there too.
        QTest::mouseMove(tags, sceneRect(row).center().toPoint());
        QTRY_VERIFY(itemsNamed(row, QStringLiteral("rowBackgroundHover")).value(0)->opacity() == 1.0);
        rowCheck(QStringLiteral("hovered"));
    }
    click(tags, rows.at(0));
    QTRY_VERIFY(rows.at(0)->property("selected").toBool() && table->hasActiveFocus());
    rowCheck(QStringLiteral("selected, hovered"));
    QTest::mouseMove(tags, QPoint(2, 2));
    QTRY_VERIFY(settled(rows.at(0)) && itemsNamed(rows.at(0), QStringLiteral("rowBackgroundHover")).value(0)->opacity() == 0);
    rowCheck(QStringLiteral("selected"));
    visibleNamed(tags, QStringLiteral("tagEditorField_title"))->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(!table->hasActiveFocus());
    rowCheck(QStringLiteral("selected, the table unfocused"));
    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QLatin1Char('\n'))));
    main.editor.close();
}

// Severity is one system: an error's ring with a cross in the negative
// colour, a warning's triangle in the text colour, as the status bar's
// issues button draws it, so that shape and colour both tell them apart and
// one issue has one colour wherever it shows (the triangle in two colours
// told them apart by colour alone, the status bar's red and grey for new and
// seen; a grey triangle beside a red ring read as an ordinary icon; Breeze's
// neutral orange here beside the button's text colour gave one warning two
// colours). Scrobbles that wait
// keep the Last.fm slot's offline glyph, in the secondary colour. Each glyph sits beside the entry's title, centred on its
// lowercase, not beside the quiet category line over it; and a hairline
// sets the header apart from the list, as one sets the footer apart. A
// quieter hairline, in the seam's colour, sets each entry but the first
// apart from the one above it, from the text's left edge past the glyph
// column to the text's right edge (space alone ran entries of several
// lines together).
void UiDialogsTest::recentIssuesMarkSeverityByShapeAndColour() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    // Category, severity, glyph, colour.
    const QList<std::tuple<int, int, QString, const char *>> issues{
        {2, 0, QStringLiteral("status-warning.svg"), "text"},
        {2, 1, QStringLiteral("status-error.svg"), "negative"},
        {1, 0, QStringLiteral("status-warning.svg"), "text"},
        {1, 1, QStringLiteral("status-error.svg"), "negative"},
        {5, 0, QStringLiteral("status-offline.svg"), "textSecondary"},
        {5, 1, QStringLiteral("status-error.svg"), "negative"},
        {6, 0, QStringLiteral("status-warning.svg"), "text"},
    };
    for (qsizetype i = 0; i < issues.size(); ++i) {
        report(window, std::get<0>(issues[i]), std::get<1>(issues[i]), QString(),
               QStringLiteral("Something went wrong, %1").arg(i));
    }
    QVERIFY(openIssues(window));
    QList<QQuickItem *> rows;
    QTRY_COMPARE((rows = itemsNamed(window->contentItem(), QStringLiteral("errorHistoryRow"))).size(), issues.size());
    for (qsizetype i = 0; i < issues.size(); ++i) {
        const auto &[category, severity, file, token] = issues[i];
        QQuickItem *glyph = nullptr;
        for (QQuickItem *row : std::as_const(rows)) {
            if (row->property("message").toString().endsWith(QString::number(i))) {
                glyph = itemsNamed(row, QStringLiteral("errorHistoryGlyph")).value(0);
            }
        }
        QVERIFY(glyph != nullptr);
        QVERIFY2(glyph->property("source").toString().endsWith(file),
                 qPrintable(QStringLiteral("%1/%2: %3").arg(category).arg(severity).arg(glyph->property("source").toString())));
        QCOMPARE(hex(glyph->property("color").value<QColor>()), hex(tokenOf(window, token)));
        QVERIFY(glyph->property("isMask").toBool());
    }
    // The warning's colour is apart from the error's and the secondary ink,
    // and a mark's 3:1 on the popup and the view.
    const QColor warning = tokenOf(window, "text");
    QVERIFY(hex(warning) != hex(tokenOf(window, "negative")));
    QVERIFY(hex(warning) != hex(tokenOf(window, "textSecondary")));
    for (const char *background : {"chrome", "view"}) {
        QVERIFY2(contrastRatio(warning, tokenOf(window, background)) >= 3.0,
                 qPrintable(QStringLiteral("%1 on %2: %3").arg(hex(warning), QLatin1String(background))
                                .arg(contrastRatio(warning, tokenOf(window, background)))));
    }
    // Beside the title, centred on its lowercase, in every row.
    for (QQuickItem *row : std::as_const(rows)) {
        QTRY_VERIFY(!layoutPending(row));
        QQuickItem *glyph = itemsNamed(row, QStringLiteral("errorHistoryGlyph")).value(0);
        QQuickItem *heading = itemsNamed(row, QStringLiteral("errorHistoryHeading")).value(0);
        QQuickItem *category = itemsNamed(row, QStringLiteral("errorHistoryCategory")).value(0);
        QVERIFY(glyph && heading && category);
        const qreal xMiddle = sceneRect(heading).top() + heading->baselineOffset()
            - QFontMetricsF(heading->property("font").value<QFont>()).xHeight() / 2;
        QVERIFY2(qAbs(sceneRect(glyph).center().y() - xMiddle) <= 0.5,
                 qPrintable(describeItem(glyph) + QStringLiteral(", the title's x-height centred at %1").arg(xMiddle)));
        // Clear of the category's line over it.
        QVERIFY2(sceneRect(glyph).top() >= sceneRect(category).center().y(),
                 qPrintable(describeItem(glyph) + describeItem(category)));
    }
    // A hairline under the header, across the popup, in the footer rule's
    // colour, with the list under it.
    QQuickItem *header = visibleNamed(window, QStringLiteral("errorHistoryHeader"));
    QQuickItem *line = visibleNamed(window, QStringLiteral("errorHistoryHeaderLine"));
    QQuickItem *footerLine = visibleNamed(window, QStringLiteral("errorHistoryFooterLine"));
    QQuickItem *list = visibleNamed(window, QStringLiteral("errorHistoryView"));
    QVERIFY(header && line && footerLine && list);
    QCOMPARE(line->height(), 1.0);
    QCOMPARE(line->width(), footerLine->width());
    QCOMPARE(sceneRect(line).left(), sceneRect(footerLine).left());
    QCOMPARE(hex(line->property("color").value<QColor>()), hex(footerLine->property("color").value<QColor>()));
    QVERIFY2(sceneRect(line).top() >= sceneRect(header).bottom() - 0.5
                 && sceneRect(line).bottom() <= sceneRect(list).top() + 0.5,
             qPrintable(describeItem(header) + describeItem(line) + describeItem(list)));
    // Between the entries, by their place in the list.
    std::sort(rows.begin(), rows.end(),
              [](QQuickItem *a, QQuickItem *b) { return sceneRect(a).top() < sceneRect(b).top(); });
    const QColor chrome = tokenOf(window, "chrome");
    const QColor rule = footerLine->property("color").value<QColor>();
    for (qsizetype i = 0; i < rows.size(); ++i) {
        QQuickItem *row = rows[i];
        QQuickItem *entryLine = itemsNamed(row, QStringLiteral("errorHistoryEntryLine")).value(0);
        QVERIFY(entryLine != nullptr);
        if (i == 0) {
            // The header's rule is over the first.
            QVERIFY(!entryLine->isVisible());
            continue;
        }
        QVERIFY2(entryLine->isVisible(), qPrintable(QString::number(i)));
        QQuickItem *glyph = itemsNamed(row, QStringLiteral("errorHistoryGlyph")).value(0);
        QQuickItem *heading = itemsNamed(row, QStringLiteral("errorHistoryHeading")).value(0);
        QQuickItem *category = itemsNamed(row, QStringLiteral("errorHistoryCategory")).value(0);
        const QRectF lineRect = sceneRect(entryLine);
        QCOMPARE(lineRect.height(), 1.0);
        QCOMPARE(lineRect.left(), sceneRect(heading).left());
        QCOMPARE(lineRect.right(), sceneRect(heading).right());
        QVERIFY2(lineRect.left() > sceneRect(glyph).right(), qPrintable(describeItem(entryLine) + describeItem(glyph)));
        // Under everything of the entry above, over this one's first line.
        QQuickItem *above = rows[i - 1];
        for (QQuickItem *item : above->findChildren<QQuickItem *>()) {
            if (item->isVisible() && item->objectName().startsWith(QStringLiteral("errorHistory"))
                && item->objectName() != QStringLiteral("errorHistoryEntryLine")) {
                QVERIFY2(sceneRect(item).bottom() <= lineRect.top() + 0.5,
                         qPrintable(describeItem(item) + describeItem(entryLine)));
            }
        }
        QVERIFY2(lineRect.bottom() <= sceneRect(category).top() + 0.5,
                 qPrintable(describeItem(entryLine) + describeItem(category)));
        // In the seam's colour: seen, and a step quieter than the rules.
        const QColor seam = entryLine->property("color").value<QColor>();
        QCOMPARE(hex(seam), hex(tokenOf(window, "seam")));
        QVERIFY2(contrastRatio(seam, chrome) > 1.15 && contrastRatio(seam, chrome) < contrastRatio(rule, chrome),
                 qPrintable(describeContrast(QStringLiteral("entry line"), seam, chrome)
                            + describeContrast(QStringLiteral(", rule"), rule, chrome)));
    }
    QTest::keyClick(window, Qt::Key_Escape);
}

// Delete Diagnostics Log sends a bug report to the copy made for sharing,
// by its button's name: Copy With Paths, which it named, copies every path
// (#547).
void UiDialogsTest::deletingTheLogPointsBugReportsAtTheCopyWithoutPaths() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *diagnostics = object(main.window, QStringLiteral("diagnosticsDialog"));
    QVERIFY(diagnostics != nullptr && QMetaObject::invokeMethod(diagnostics, "open"));
    QVERIFY(waitForDialogWindow(diagnostics));
    QQuickWindow *log = windowOf(diagnostics);
    QQuickItem *all = visibleNamed(log, QStringLiteral("diagnosticsCopyAllButton"));
    QQuickItem *withoutPaths = visibleNamed(log, QStringLiteral("diagnosticsCopyWithoutPathsButton"));
    QObject *confirm = object(main.window, QStringLiteral("clearDiagnosticsConfirmDialog"));
    QVERIFY(all != nullptr && withoutPaths != nullptr && confirm != nullptr);
    const QString details = confirm->property("details").toString();
    QVERIFY2(details.contains(withoutPaths->property("text").toString()), qPrintable(details));
    QVERIFY2(details.contains(QStringLiteral("bug report")), qPrintable(details));
    QVERIFY2(!details.contains(all->property("text").toString()), qPrintable(details));
}

// The widths the giving columns come to where the table scrolls: Artist and
// Album no narrower than their values or their header, up to 160 px, Title
// as wide as the room left beside # and File Name (see editTagsTitlesCanBeCheckedBeforeSaving), and File Name up to
// 220 (from a 1000 px main window three of F04's four file names were cut
// beside Title, Artist and Album at 160 px with room to spare). A tag keeps
// 100 px for what is typed over a short value, or none at all.
// They are measured as the files load, over the first 200, so typing moves
// none.
void UiDialogsTest::editTagsColumnsHoldTheirValuesBeforeTheTableScrolls_data() {
    QTest::addColumn<QList<QStringList>>("files"); // file name, title, artist, album
    QTest::addColumn<bool>("allWhole");
    QTest::newRow("an album") << QList<QStringList>{
        {QStringLiteral("01 - Lantern Signal.flac"), QStringLiteral("Lantern Signal"), QStringLiteral("The Quiet Meridian"), QStringLiteral("Small Hours")},
        {QStringLiteral("02 - Morning Tide Field.flac"), QStringLiteral("Morning Tide Field"), QStringLiteral("The Quiet Meridian"), QStringLiteral("Small Hours")},
        {QStringLiteral("03 - Cinder Lumen.flac"), QStringLiteral("Cinder Lumen"), QStringLiteral("The Quiet Meridian"), QStringLiteral("Small Hours")},
        {QStringLiteral("04 - Static.flac"), QStringLiteral("Static"), QStringLiteral("The Quiet Meridian"), QStringLiteral("Small Hours")}} << true;
    QTest::newRow("a compilation") << QList<QStringList>{
        {QStringLiteral("01 - Halden - Ember.flac"), QStringLiteral("Ember"), QStringLiteral("Halden"), QStringLiteral("Harbour Lights")},
        {QStringLiteral("02 - Mara Voss - Orchard.flac"), QStringLiteral("Orchard"), QStringLiteral("Mara Voss"), QStringLiteral("Harbour Lights")},
        {QStringLiteral("03 - Moth Arc - Shore.flac"), QStringLiteral("Shore"), QStringLiteral("Moth Arc"), QStringLiteral("Harbour Lights")}} << true;
    QTest::newRow("long and varied") << QList<QStringList>{
        {QStringLiteral("01 - Overture for Strings and a Distant Thunderstorm.flac"), QStringLiteral("Overture for Strings and a Distant Thunderstorm"), QStringLiteral("The Northbound Platform Chamber Orchestra"), QStringLiteral("Songs of the Harbour, Volume Two")},
        {QStringLiteral("02 - Shore.flac"), QStringLiteral("Shore"), QStringLiteral("Ash"), QStringLiteral("Loose Ends")}} << false;
    QTest::newRow("no tags") << QList<QStringList>{
        {QStringLiteral("Lantern Signal (demo).flac"), QString(), QString(), QString()},
        {QStringLiteral("track02.flac"), QString(), QString(), QString()}} << true;
}

void UiDialogsTest::editTagsColumnsHoldTheirValuesBeforeTheTableScrolls() {
    QFETCH(QList<QStringList>, files);
    QFETCH(bool, allWhole);
    const ScopedNotoSans font(10);
    DialogsWindow main(1000, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsWith(files));
    QVERIFY(tags != nullptr);
    // At the main window's width, which it opens wider than.
    tags->resize(1000, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), 1000.0);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPending(table));
    QTRY_VERIFY(table->property("contentWidth").toReal() > table->width());
    const auto column = [tags](const QString &key) {
        return named(tags, QStringLiteral("tagEditorColumn_") + key);
    };
    const QFont valueFont = paletteOf(main.window)->property("baseFont").value<QFont>();
    const QStringList keys{QStringLiteral("fileName"), QStringLiteral("title"), QStringLiteral("artist"), QStringLiteral("album")};
    for (qsizetype i = 0; i < keys.size(); ++i) {
        const QString &key = keys.at(i);
        const qreal most = i == 0 ? 220 : 160;
        QTRY_VERIFY(!itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_") + key).isEmpty());
        qreal widest = 0;
        for (const QStringList &file : files) {
            widest = std::max(widest, QFontMetricsF(valueFont).horizontalAdvance(file.at(i)));
        }
        const qreal width = column(key)->width();
        const QString at = QStringLiteral("%1: %2 px for values of %3").arg(key).arg(width).arg(widest);
        if (key == QStringLiteral("title")) {
            const qreal left = table->width() - 16 - column(QStringLiteral("trackNo"))->width()
                - column(QStringLiteral("fileName"))->width();
            QVERIFY(left >= 150);
            // All the room beside # and File Name but Disc's, which follows
            // it, where that leaves Title its least.
            const qreal disc = column(QStringLiteral("discNo"))->width();
            const qreal expected = left - disc >= 160 ? left - disc : left;
            QVERIFY2(std::abs(width - expected) <= 2, qPrintable(at));
            continue;
        }
        // Its values whole, or as much of them as the most it holds.
        QVERIFY2(width >= std::min(most, widest + 16) - 1 && width <= most + 1, qPrintable(at));
        // No wider than they or its header need.
        QQuickItem *label = itemsNamed(column(key), QStringLiteral("tagEditorColumnLabel")).at(0);
        QVERIFY2(!label->property("truncated").toBool(), qPrintable(at));
        const qreal headerRoom = QFontMetricsF(valueFont).horizontalAdvance(label->property("text").toString()) + 60;
        QVERIFY2(width <= std::max({widest + 20, headerRoom, i == 0 ? 141.0 : 101.0}), qPrintable(at));
        QVERIFY2(i == 0 || width >= 100, qPrintable(at));
        int cut = 0;
        const QList<QQuickItem *> cells = itemsNamed(tags->contentItem(), QStringLiteral("tagEditorCell_") + key);
        for (QQuickItem *cell : cells) {
            cut += cell->property("truncated").toBool() ? 1 : 0;
        }
        QVERIFY2(allWhole ? cut == 0 : cut < cells.size(), qPrintable(at));
    }
    // What identifies a row is in view, the table not scrolled.
    QVERIFY(sceneRect(column(QStringLiteral("fileName"))).right() <= sceneRect(table).right());
    QVERIFY(sceneRect(column(QStringLiteral("title"))).right() <= sceneRect(table).right());

    // Typing moves no column, whatever the length; Reload measures again.
    QHash<QString, QRectF> placed;
    for (const QString &key : keys) {
        placed.insert(key, sceneRect(column(key)));
    }
    main.editor.setCell(0, QStringLiteral("artist"), QStringLiteral("A Far Longer Artist Name Than Was Loaded"));
    main.editor.setCell(1, QStringLiteral("title"), QStringLiteral("A Longer Title Than Was Loaded"));
    QTRY_VERIFY(!layoutPending(table));
    for (const QString &key : keys) {
        QCOMPARE(sceneRect(column(key)), placed.value(key));
    }
    QList<QStringList> reloaded = files;
    reloaded.first()[2] = QStringLiteral("A Far Longer Artist Name Than Was Loaded");
    answerWith(main.editor, tagRowsWith(reloaded));
    main.editor.reload();
    QTRY_VERIFY(!main.editor.loading());
    QTRY_COMPARE(column(QStringLiteral("artist"))->width(), 160.0);
    QVERIFY(closeTagEditor(main));
}

// Only the first 200 files are measured, so that a large batch opens as
// fast as a small one.
void UiDialogsTest::editTagsMeasuresABoundedNumberOfRows() {
    const ScopedNotoSans font(10);
    DialogsWindow main(1000, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QList<QStringList> files;
    for (int i = 0; i < 200; ++i) {
        files.push_back({QStringLiteral("%1.flac").arg(i), QStringLiteral("Song"), QStringLiteral("Ash"), QStringLiteral("EP")});
    }
    files.push_back({QStringLiteral("200.flac"), QStringLiteral("Song"),
                     QStringLiteral("The Northbound Platform Chamber Orchestra"), QStringLiteral("EP")});
    QQuickWindow *tags = openTagEditor(main, tagRowsWith(files));
    QVERIFY(tags != nullptr);
    // At the main window's width, which it opens wider than.
    tags->resize(1000, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), 1000.0);
    QTRY_VERIFY(named(tags, QStringLiteral("tagEditorColumn_artist")) != nullptr);
    QTRY_COMPARE(named(tags, QStringLiteral("tagEditorColumn_artist"))->width(), 100.0);
    QVERIFY(closeTagEditor(main));
}

// With too little room beside # for a file name, as at 24 pt from a 1000 px
// main window, the name elides in the view (its end was past the view's
// edge, cut with no ellipsis).
void UiDialogsTest::editTagsFileNameElidesWithinANarrowView() {
    const ScopedNotoSans font(24);
    DialogsWindow main(1000, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    tags->resize(1000, tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), 1000.0);
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(table != nullptr);
    QTRY_VERIFY(!layoutPending(table));
    QQuickItem *fileName = named(tags, QStringLiteral("tagEditorColumn_fileName"));
    QVERIFY(fileName != nullptr);
    QTRY_VERIFY2(sceneRect(fileName).right() <= sceneRect(table).right(), qPrintable(describeItem(fileName)));
    QVERIFY(closeTagEditor(main));
}

// Configure's widths follow a larger font: the Visualization combo boxes,
// and Playback's, keep one width, the widest's need and 9 grid units at least (at 24 pt they were
// 208, 158, 170 and 173 px), the slider gets no narrower as its value's
// text grows (270 px became 208), and the Last.fm account's line wraps only
// for want of room (it wrapped at 432 px beside twice that free). With the
// default font nothing changes; at 24 pt Playback's helps, set a sentence
// a line, run on as one paragraph where the fields' column can't hold
// their lines.
void UiDialogsTest::configureWidthsFollowTheFont() {
    qreal sliderAtDefault = 0;
    for (const qreal pointSize : {10.0, 24.0}) {
        const ScopedNotoSans font(pointSize);
        DialogsWindow main;
        QVERIFY2(main.window != nullptr, "Main.qml failed to show");
        QObject *dialog = openPreferences(main.window, kVisualizationPage);
        QVERIFY(dialog != nullptr);
        QQuickWindow *prefs = windowOf(dialog);
        QQuickItem *stack = nullptr;
        QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
        QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kVisualizationPage)));
        QList<QQuickItem *> combos;
        qreal widest = 9 * 18;
        for (const char *name : {"spectrogramViewComboBox", "spectrogramFftComboBox", "spectrogramDisplayComboBox",
                                 "channelButtonsComboBox"}) {
            QQuickItem *combo = visibleNamed(prefs, QString::fromLatin1(name));
            QVERIFY2(combo != nullptr, name);
            widest = std::max(widest, combo->implicitWidth());
            combos << combo;
        }
        for (QQuickItem *combo : combos) {
            QVERIFY2(std::abs(combo->width() - widest) <= 1.0, qPrintable(describeItem(combo)));
            if (pointSize <= 10) {
                QCOMPARE(combo->width(), 9.0 * 18);
            }
        }
        QQuickItem *slider = visibleNamed(prefs, QStringLiteral("dbRangeSlider"));
        QQuickItem *row = visibleNamed(prefs, QStringLiteral("dbRangeRow"));
        QVERIFY(slider != nullptr && row != nullptr);
        if (pointSize <= 10) {
            sliderAtDefault = slider->width();
            QCOMPARE(row->width(), 18.0 * 18);
        } else {
            QVERIFY2(slider->width() >= sliderAtDefault,
                     qPrintable(QStringLiteral("%1 of %2").arg(slider->width()).arg(sliderAtDefault)));
        }

        // Playback's two combo boxes keep one width too (at 24 pt they were
        // some 206 and 302 px), and its help under the modes and under the
        // gains keeps a sentence a line.
        QVERIFY(dialog->setProperty("pageIndex", kPlaybackPage));
        QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kPlaybackPage)));
        QQuickItem *mode = nullptr;
        QTRY_VERIFY((mode = visibleNamed(prefs, QStringLiteral("replayGainModeComboBox"))) != nullptr);
        QQuickItem *show = visibleNamed(prefs, QStringLiteral("replayGainShowComboBox"));
        QVERIFY(show != nullptr);
        const qreal playbackWidest = std::max({11.0 * 18, mode->implicitWidth(), show->implicitWidth()});
        for (QQuickItem *combo : {mode, show}) {
            QVERIFY2(std::abs(combo->width() - playbackWidest) <= 1.0, qPrintable(describeItem(combo)));
        }
        if (pointSize <= 10) {
            QCOMPARE(mode->width(), 11.0 * 18);
        } else {
            QVERIFY2(show->implicitWidth() > 11.0 * 18, qPrintable(describeItem(show)));
        }
        // Its gain fields hold their widest value, "−15.0 dB", with a
        // character's room before the arrows, also where the style's arrows
        // take more of the field than the tests' style's, as Breeze's do (at
        // 24 pt Breeze's width left some 3 px).
        for (const char *name : {"replayGainPreampSpinBox", "replayGainFallbackSpinBox"}) {
            QQuickItem *gain = visibleNamed(prefs, QString::fromLatin1(name));
            QVERIFY2(gain != nullptr, name);
            QQuickItem *field = gain->property("contentItem").value<QQuickItem *>();
            QVERIFY2(field != nullptr, name);
            const QFontMetricsF gainMetrics(field->property("font").value<QFont>());
            const auto holdsTheWidest = [&] {
                const qreal room = field->width() - field->property("leftPadding").toReal()
                    - field->property("rightPadding").toReal();
                for (const QString &value : {QStringLiteral("\u221215.0 dB"), QStringLiteral("+15.0 dB")}) {
                    if (gainMetrics.horizontalAdvance(value) + gainMetrics.averageCharWidth() > room + 0.5) {
                        qWarning().noquote() << QStringLiteral("%1: %2 px for \"%3\" in %4 at %5 pt")
                                                    .arg(QString::fromLatin1(name))
                                                    .arg(gainMetrics.horizontalAdvance(value))
                                                    .arg(value).arg(room).arg(pointSize);
                        return false;
                    }
                }
                return true;
            };
            QVERIFY(holdsTheWidest());
            QVERIFY(gain->setProperty("rightPadding", gain->property("rightPadding").toReal() + 16));
            QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kPlaybackPage)));
            QTRY_VERIFY(holdsTheWidest());
        }
        // The helps under the modes and under the gains: a sentence a line,
        // neither wrapped, where the field column holds the longer whole,
        // as with the default font; at 24 pt, in the width the labels
        // beside the fields need, one paragraph, which wraps where it must
        // (each sentence wrapped on its own, leaving "rsgain." and
        // "fallback." alone on a line).
        for (const char *name : {"replayGainHelp", "replayGainGainsHelp"}) {
            QQuickItem *help = visibleNamed(prefs, QString::fromLatin1(name));
            QVERIFY2(help != nullptr, name);
            QQuickItem *label = itemsNamed(help, QStringLiteral("formHelpTextLabel")).value(0);
            QVERIFY2(label != nullptr, name);
            const QString set = help->property("text").toString();
            QCOMPARE(set.count(QLatin1Char('\n')), 1);
            const QFontMetricsF metrics(label->property("font").value<QFont>());
            qreal longest = 0;
            for (const QString &line : set.split(QLatin1Char('\n'))) {
                longest = std::max(longest, metrics.horizontalAdvance(line));
            }
            const QString at = QStringLiteral("%1 at %2 pt: ").arg(QString::fromLatin1(name)).arg(pointSize)
                + describeItem(label);
            if (pointSize <= 10) {
                QVERIFY2(label->width() >= longest, qPrintable(at));
            }
            if (label->width() >= longest + 1) {
                QCOMPARE(label->property("text").toString(), set);
                QVERIFY2(label->property("lineCount").toInt() == 2, qPrintable(at));
            } else {
                const QString paragraph = QString(set).replace(QLatin1Char('\n'), QLatin1Char(' '));
                QCOMPARE(label->property("text").toString(), paragraph);
                QVERIFY2(label->property("lineCount").toInt()
                             <= qCeil(metrics.horizontalAdvance(paragraph) / label->width()) + 1,
                         qPrintable(at));
                QVERIFY2(label->property("lineCount").toInt() <= 3, qPrintable(at));
            }
        }

        QObject *bridge = bridgeOf(main.window);
        QVERIFY(dialog->setProperty("pageIndex", kLastFmPage));
        for (const bool configured : {false, true}) {
            QVERIFY(bridge->setProperty("lastFmBuildConfigured", configured));
            QVERIFY(bridge->setProperty("lastFmAuthState", configured ? 1 : 0));
            QQuickItem *account = nullptr;
            const QString line = configured ? QStringLiteral("lastFmAccountLabel")
                                            : QStringLiteral("lastFmUnavailableLabel");
            QTRY_VERIFY((account = visibleNamed(prefs, line)) != nullptr);
            QTRY_VERIFY(!layoutPendingUnder(configurePage(stack, kLastFmPage)));
            if (pointSize <= 10) {
                QVERIFY2(account->width() <= 24.0 * 18, qPrintable(describeItem(account)));
                QTRY_VERIFY2(account->property("lineCount").toInt() == 1, qPrintable(describeItem(account)));
            } else {
                // One line, or as wide as the form lets it be: at 24 pt
                // Configure is as wide as its labels beside their fields
                // need, not as the longest of its lines.
                QQuickItem *form = itemsNamed(configurePage(stack, kLastFmPage), QStringLiteral("preferencesForm")).value(0);
                QVERIFY(form != nullptr);
                QTRY_VERIFY2(account->property("lineCount").toInt() == 1
                                 || sceneRect(account).right() >= sceneRect(form).right() - 0.5,
                             qPrintable(describeItem(account) + QStringLiteral(" in ") + describeItem(form)));
            }
        }
        QVERIFY(reject(dialog));
    }
}

// At 24 pt on the reviews' 2000 × 1400 screen, Configure opens within its
// limit, not as large as the screen (1964 by 1351 px, with General's last
// setting 780 px over the buttons), as wide as its pages need for their
// labels beside their fields, narrower than the 1600 px main window (it
// opened 1612 by 838 px), and as tall as the screen's room allows. Its
// tallest page, Visualization, scrolls by two rows or more (in Breeze its
// last setting was once 58 px under the page's foot, and then 14 px), and
// Tab scrolls each setting into view, the last one too. Its help says
// where a right-click seeks ("that point" had nothing to refer to).
void UiDialogsTest::configureOpensWithinItsLimitOnTheReviewScreenAt24pt() {
    QScreen *review = nullptr;
    for (QScreen *screen : QGuiApplication::screens()) {
        if (screen->name() == QLatin1String("Review")) {
            review = screen;
        }
    }
    if (review == nullptr) {
        // main() adds it to the offscreen platform, which the tests run on.
        QVERIFY(QGuiApplication::platformName() != QLatin1String("offscreen"));
        QSKIP("needs the offscreen platform's review screen; see main()");
    }
    const ScopedNotoSans font(24);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(main.window, QStringLiteral("preferencesDialog"));
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QVERIFY(prefs != nullptr);
    const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    QVERIFY(gridUnit > 0);
    prefs->setScreen(review);
    prefs->setPosition(review->geometry().topLeft() + QPoint(qCeil(gridUnit), qCeil(gridUnit)));
    QVERIFY(QMetaObject::invokeMethod(dialog, "openPage", Q_ARG(QVariant, kVisualizationPage)));
    QVERIFY(waitForDialogWindow(dialog));
    QCOMPARE(prefs->screen(), review);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    QQuickItem *page = configurePage(stack, kVisualizationPage);
    QTRY_VERIFY(page->isVisible() && !layoutPendingUnder(page));
    // Within its limit and the screen's room, well inside the screen's
    // width, as wide as its pages need, and spending the height first:
    // within two rows and a scroll bar's worth of the screen's room, of
    // which an 810 px limit left 550 px unused.
    const QString size = QStringLiteral("%1 by %2").arg(prefs->width()).arg(prefs->height());
    const qreal room = review->availableGeometry().height() - 2 * gridUnit;
    const qreal row = paletteOf(main.window)->property("rowHeight").toReal();
    QVERIFY2(prefs->height() <= dialog->property("openingHeightLimit").toReal(), qPrintable(size));
    QVERIFY2(prefs->height() <= room && prefs->height() >= room - 3 * row, qPrintable(size));
    QVERIFY2(prefs->width() < review->geometry().width() - 2 * gridUnit - 300, qPrintable(size));
    QVERIFY2(prefs->width() < 1600, qPrintable(size));
    QCOMPARE(prefs->width(), qCeil(dialog->property("pageListWidth").toReal() + 1
                                   + stack->property("wideWidth").toReal()));

    QQuickItem *crosshair = visibleNamed(prefs, QStringLiteral("crosshairHelp"));
    QQuickItem *crosshairLabel =
        crosshair != nullptr ? itemsNamed(crosshair, QStringLiteral("formHelpTextLabel")).value(0) : nullptr;
    QVERIFY(crosshairLabel != nullptr);
    QCOMPARE(crosshairLabel->property("text").toString(),
             QStringLiteral("In centered mode, a right-click seeks to the crosshair."));

    // Scrolls by two rows or more, from its top.
    auto *flickable = qvariant_cast<QQuickItem *>(page->property("contentItem"));
    QVERIFY(flickable != nullptr);
    const qreal scroll = flickable->property("contentHeight").toReal() - flickable->height();
    QVERIFY2(scroll >= 2 * row - 0.5, qPrintable(QStringLiteral("the page scrolls %1 px").arg(scroll)));
    QCOMPARE(flickable->property("contentY").toReal(), 0.0);
    // Tab from the page list reaches the last setting and scrolls it into
    // view, whole, above the buttons; Shift+Tab back to the first scrolls
    // back up.
    QQuickItem *list = visibleNamed(prefs, QStringLiteral("preferencesPageList"));
    QQuickItem *stretch = visibleNamed(prefs, QStringLiteral("stretchShortTracksCheckBox"));
    QQuickItem *first = visibleNamed(prefs, QStringLiteral("spectrogramViewComboBox"));
    QVERIFY(list != nullptr && stretch != nullptr && first != nullptr);
    const auto inView = [&](QQuickItem *item) {
        return within(sceneRect(item), sceneRect(page));
    };
    QVERIFY(!inView(stretch));
    list->forceActiveFocus(Qt::TabFocusReason);
    QVERIFY(tabTo(prefs, stretch));
    QTRY_VERIFY2(inView(stretch), qPrintable(describeItem(stretch) + QStringLiteral(" in ")
                                             + describeRect(sceneRect(page))));
    QVERIFY(flickable->property("contentY").toReal() > 0);
    QVERIFY(tabTo(prefs, first, 60, Qt::ShiftModifier));
    QTRY_VERIFY2(inView(first), qPrintable(describeItem(first)));
    QVERIFY(reject(dialog));
}

// At 24 pt from the narrow 1000 × 720 main window, on its session's
// 1400 × 1120 screen, Configure opens as tall as the screen's room and as
// wide (its labels beside the fields need more), with Library's labels
// above its fields for a folder's path. Every page fits whole but
// Visualization, which scrolls by two rows or more with the buttons
// docked: with an 810 px limit, Library ran past its room by a row and a
// bit, and the buttons cut its "Sort albums by" box in half.
void UiDialogsTest::configureFitsItsPagesOnANarrowSessionsScreenAt24pt() {
    QScreen *narrowScreen = nullptr;
    for (QScreen *screen : QGuiApplication::screens()) {
        if (screen->name() == QLatin1String("NarrowReview")) {
            narrowScreen = screen;
        }
    }
    if (narrowScreen == nullptr) {
        // main() adds it to the offscreen platform, which the tests run on.
        QVERIFY(QGuiApplication::platformName() != QLatin1String("offscreen"));
        QSKIP("needs the offscreen platform's narrow review screen; see main()");
    }
    const ScopedNotoSans font(24);
    DialogsWindow main(1000, 720);
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QVERIFY(bridgeOf(main.window)->setProperty("libraryRootEntries", QVariantList{QVariantMap{
        {QStringLiteral("path"), QStringLiteral("/srv/fixtures/music/library")},
        {QStringLiteral("name"), QStringLiteral("Fixtures")}, {QStringLiteral("trackCount"), 180}}}));
    QObject *dialog = object(main.window, QStringLiteral("preferencesDialog"));
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QVERIFY(prefs != nullptr);
    const qreal gridUnit = evaluate(dialog, QStringLiteral("Kirigami.Units.gridUnit")).toReal();
    QVERIFY(gridUnit > 0);
    for (QQuickWindow *on : {main.window, prefs}) {
        on->setScreen(narrowScreen);
        on->setPosition(narrowScreen->geometry().topLeft() + QPoint(qCeil(gridUnit), qCeil(gridUnit)));
    }
    QVERIFY(QMetaObject::invokeMethod(dialog, "openPage", Q_ARG(QVariant, kLibraryPage)));
    QVERIFY(waitForDialogWindow(dialog));
    QCOMPARE(prefs->screen(), narrowScreen);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    QQuickItem *library = configurePage(stack, kLibraryPage);
    QTRY_VERIFY(library != nullptr && library->isVisible() && !layoutPendingUnder(library));
    // The screen's room, both ways.
    const QRect available = narrowScreen->availableGeometry();
    const QString at = QStringLiteral("%1 by %2").arg(prefs->width()).arg(prefs->height());
    QCOMPARE(prefs->width(), qCeil(available.width() - 2 * gridUnit));
    QCOMPARE(prefs->height(), qCeil(available.height() - 2 * gridUnit));
    QVERIFY2(prefs->height() > 18 * 45, qPrintable(at));
    // Library with its labels above its fields, whole: its last setting
    // above the buttons.
    QVERIFY(!evaluate(library, QStringLiteral("measures.wideMode")).toBool());
    QQuickItem *sort = visibleNamed(prefs, QStringLiteral("librarySortComboBox"));
    QVERIFY(sort != nullptr);
    const QRectF footer = sceneRect(qvariant_cast<QQuickItem *>(dialog->property("footer")));
    QVERIFY2(sceneRect(sort).bottom() <= footer.top(), qPrintable(describeItem(sort)));
    const QList<qreal> overflows = checkConfigurePagesFitOrScroll(dialog, prefs, stack, at);
    QVERIFY(!QTest::currentTestFailed());
    for (const int index : {kGeneralPage, kLibraryPage, kPlaybackPage, kLastFmPage}) {
        QVERIFY2(overflows.value(index) <= 0.5, qPrintable(QStringLiteral("%1, page %2").arg(at).arg(index)));
    }
    QVERIFY2(overflows.value(kVisualizationPage) > 0.5, qPrintable(at));
    QCOMPARE(sceneRect(stack).bottom(), footer.top());
    QCOMPARE(footer.bottom(), qreal(prefs->height()));
    QVERIFY(reject(dialog));
}

namespace {

// The name of the item with the keyboard in `window`, or of the named item
// it is in, as a table's row is.
QString focusedName(QQuickWindow *window) {
    QQuickItem *item = window->activeFocusItem();
    while (item != nullptr && item->objectName().isEmpty()) {
        item = item->parentItem();
    }
    if (item == nullptr) {
        return QString();
    }
    return item->objectName() == QLatin1String("tagEditorRow") ? QStringLiteral("tagEditorTable") : item->objectName();
}

void typeInto(QQuickWindow *window, const QByteArray &text) {
    QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
    for (const char letter : text) {
        QTest::keyClick(window, letter);
    }
}

} // namespace

// Tab from an edited field goes to the next field, and Shift+Tab to the one
// before, past its Revert (#737). The fields' Reverts follow the last field
// in their order, then the files and their columns' Reverts; Shift+Tab goes
// back the same way, every step.
void UiDialogsTest::editTagsTabsFromFieldToField() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    main.editor.setSelectedRows({1});
    QQuickItem *title = visibleNamed(tags, QStringLiteral("tagEditorField_title"));
    QVERIFY(title != nullptr);
    title->forceActiveFocus(Qt::TabFocusReason);

    // Each edit, Tab, and the field it lands on.
    typeInto(tags, "Rain");
    QVERIFY(visibleNamed(tags, QStringLiteral("tagEditorRevert_title")) != nullptr);
    QTest::keyClick(tags, Qt::Key_Tab);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_artist"));
    typeInto(tags, "Trio");
    QTest::keyClick(tags, Qt::Key_Backtab, Qt::ShiftModifier);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_title"));
    QTest::keyClick(tags, Qt::Key_Tab);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_artist"));
    for (const char *next : {"album", "albumArtist", "genre", "year", "trackNo"}) {
        QTest::keyClick(tags, Qt::Key_Tab);
        QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_") + QLatin1String(next));
    }
    typeInto(tags, "9");
    for (const char *next : {"totalTracks", "discNo", "totalDiscs", "comment"}) {
        QTest::keyClick(tags, Qt::Key_Tab);
        QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_") + QLatin1String(next));
    }
    // The last field's own Revert too, though its edit is still being typed.
    typeInto(tags, "Live");

    QTRY_VERIFY(visibleNamed(tags, QStringLiteral("tagEditorColumnRevert_artist")) != nullptr);
    QTRY_VERIFY(!layoutPending(visibleNamed(tags, QStringLiteral("tagEditorColumnRevert_artist"))));
    const QStringList forward{
        QStringLiteral("tagEditorRevert_title"), QStringLiteral("tagEditorRevert_artist"),
        QStringLiteral("tagEditorRevert_trackNo"), QStringLiteral("tagEditorRevert_comment"),
        QStringLiteral("tagEditorTable"),
        QStringLiteral("tagEditorColumnRevert_trackNo"), QStringLiteral("tagEditorColumnRevert_title"),
        QStringLiteral("tagEditorColumnRevert_artist"),
        QStringLiteral("tagEditorToolsButton"),
    };
    for (const QString &next : forward) {
        QTest::keyClick(tags, Qt::Key_Tab);
        QCOMPARE(focusedName(tags), next);
    }
    for (qsizetype i = forward.size() - 2; i >= 0; --i) {
        QTest::keyClick(tags, Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(focusedName(tags), forward.at(i));
    }
    for (const char *previous : {"comment", "totalDiscs", "discNo", "totalTracks", "trackNo", "year", "genre",
                                 "albumArtist", "album", "artist", "title"}) {
        QTest::keyClick(tags, Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_") + QLatin1String(previous));
    }

    // Round again after a column's Revert had the keyboard: the files
    // themselves come first, not that Revert.
    visibleNamed(tags, QStringLiteral("tagEditorColumnRevert_title"))->forceActiveFocus(Qt::TabFocusReason);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorColumnRevert_title"));
    visibleNamed(tags, QStringLiteral("tagEditorRevert_comment"))->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(tags, Qt::Key_Tab);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorTable"));

    // With nothing edited, the files follow the last field.
    main.editor.revertField(QStringLiteral("title"));
    main.editor.revertField(QStringLiteral("artist"));
    main.editor.revertField(QStringLiteral("trackNo"));
    main.editor.revertField(QStringLiteral("comment"));
    QTRY_VERIFY(visibleNamed(tags, QStringLiteral("tagEditorRevert_comment")) == nullptr);
    visibleNamed(tags, QStringLiteral("tagEditorField_comment"))->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(tags, Qt::Key_Tab);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorTable"));
    QTest::keyClick(tags, Qt::Key_Backtab, Qt::ShiftModifier);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_comment"));
    QVERIFY(closeTagEditor(main));
}

// Every Revert works from the keyboard (#737): Space or Enter presses it
// (Enter saved), and the keyboard goes on from its field, or from the files
// for a column's, which comes into view as it takes the keyboard.
void UiDialogsTest::editTagsRevertsWorkFromTheKeyboard() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    TagEditorController &editor = main.editor;
    QQuickWindow *tags = openTagEditor(main, tagRowsOfAnAlbum(4));
    QVERIFY(tags != nullptr);
    // Narrow: the Genre column is out of view.
    tags->resize(std::max(tags->minimumWidth(), 900), tags->height());
    QTRY_COMPARE(tags->contentItem()->width(), qreal(tags->width()));
    editor.setSelectedRows({1});
    editor.applyBulkFieldToRows({1}, QStringLiteral("title"), QStringLiteral("Rain"));
    editor.applyBulkFieldToRows({1}, QStringLiteral("artist"), QStringLiteral("Trio"));
    editor.applyBulkFieldToRows({0, 1}, QStringLiteral("genre"), QStringLiteral("Jazz"));
    const auto value = [&](int row, const char *key) {
        return editor.m_tableModel.fieldValue(row, QLatin1String(key));
    };
    QTRY_VERIFY(visibleNamed(tags, QStringLiteral("tagEditorColumnRevert_genre")) != nullptr);

    QQuickItem *comment = visibleNamed(tags, QStringLiteral("tagEditorField_comment"));
    QVERIFY(comment != nullptr);
    comment->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(tags, Qt::Key_Tab);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorRevert_title"));
    QTest::keyClick(tags, Qt::Key_Space);
    QTRY_COMPARE(value(1, "title"), QStringLiteral("Rain Over Fields"));
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_title"));

    QQuickItem *artistRevert = visibleNamed(tags, QStringLiteral("tagEditorRevert_artist"));
    QVERIFY(artistRevert != nullptr);
    QVERIFY(tabTo(tags, artistRevert));
    QTest::keyClick(tags, Qt::Key_Return);
    QTRY_COMPARE(value(1, "artist"), QStringLiteral("The Lantern Assembly"));
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorField_artist"));
    QVERIFY(!editor.saving() && editor.dirty() && tags->isVisible());

    // A column's reverts every file, in view.
    QQuickItem *genreRevert = visibleNamed(tags, QStringLiteral("tagEditorColumnRevert_genre"));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(genreRevert != nullptr && table != nullptr);
    QVERIFY(sceneRect(genreRevert).right() > sceneRect(table).right());
    QVERIFY(tabTo(tags, genreRevert));
    QTRY_VERIFY2(sceneRect(genreRevert).left() >= sceneRect(table).left()
                     && sceneRect(genreRevert).right() <= sceneRect(table).right() + 0.5,
                 qPrintable(describeItem(genreRevert)));
    // A dialog over it gives the keyboard back to it.
    QObject *numbering = object(main.window, QStringLiteral("autoNumberDialog"));
    QVERIFY(numbering != nullptr);
    QVERIFY(QMetaObject::invokeMethod(numbering, "open"));
    QVERIFY(waitForDialogWindow(numbering));
    QVERIFY(reject(numbering));
    // isActive() holds for the window of a dialog over it: the focus window
    // says when the keyboard is back.
    QTRY_COMPARE(QGuiApplication::focusWindow(), tags);
    QTRY_COMPARE(focusedName(tags), QStringLiteral("tagEditorColumnRevert_genre"));
    // A click on a file takes the keyboard from it, on the current file
    // too; then back to it.
    QQuickItem *firstRow = visibleNamed(tags, QStringLiteral("tagEditorRow"));
    QVERIFY(firstRow != nullptr);
    table->setProperty("currentIndex", 0);
    genreRevert->forceActiveFocus(Qt::TabFocusReason);
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorColumnRevert_genre"));
    QTest::mouseClick(tags, Qt::LeftButton, Qt::NoModifier,
                      QPoint(qRound(sceneRect(table).left() + 20), qRound(sceneRect(firstRow).center().y())));
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorTable"));
    QVERIFY(tabTo(tags, genreRevert));
    QTest::keyClick(tags, Qt::Key_Enter, Qt::KeypadModifier);
    QTRY_COMPARE(value(0, "genre"), QStringLiteral("Classical"));
    QCOMPARE(value(1, "genre"), QStringLiteral("Classical"));
    QCOMPARE(focusedName(tags), QStringLiteral("tagEditorTable"));
    QVERIFY(!editor.saving() && !editor.dirty() && tags->isVisible());
    // And the files' keys work on.
    QTest::keyClick(tags, Qt::Key_Down);
    QCOMPARE(editor.selectedRows().size(), 1);
    QVERIFY(closeTagEditor(main));
}

namespace {

// The x of the first pixel drawn in `rect` of `frame` over `ground`, from
// the left or, mirrored, from the right; -1 with none.
int drawnEdge(const QImage &frame, const QRectF &rect, const QColor &ground, bool mirrored) {
    const QRect area = rect.toAlignedRect().intersected(frame.rect());
    for (int i = 0; i < area.width(); ++i) {
        const int x = mirrored ? area.right() - i : area.left() + i;
        for (int y = area.top(); y <= area.bottom(); ++y) {
            const QColor pixel = frame.pixelColor(x, y);
            if (qAbs(pixel.red() - ground.red()) + qAbs(pixel.green() - ground.green())
                    + qAbs(pixel.blue() - ground.blue()) > 150) {
                return x;
            }
        }
    }
    return -1;
}

} // namespace

void UiDialogsTest::configureHelpStartsAtItsBoxsText_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<bool>("mirrored");
    QTest::newRow("10 pt") << 10.0 << false;
    QTest::newRow("10 pt, mirrored") << 10.0 << true;
    QTest::newRow("24 pt") << 24.0 << false;
    QTest::newRow("24 pt, mirrored") << 24.0 << true;
}

// A help under a check box starts where the box's text is drawn, on every
// page, at any font and mirrored. Measured in the drawing: the box's content
// item starts at the indicator, 24 px before its text, so the items' x agreed
// while the help hung under the indicator. Both say the same for the
// measure, so that their first glyphs' bearings are the same.
void UiDialogsTest::configureHelpStartsAtItsBoxsText() {
    QFETCH(qreal, pointSize);
    QFETCH(bool, mirrored);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("lastFmBuildConfigured", true));
    QVERIFY(bridge->setProperty("lastFmStatusText", QStringLiteral("All scrobbles have been sent.")));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *stack = nullptr;
    QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
    if (mirrored) {
        evaluate(stack, QStringLiteral("LayoutMirroring.childrenInherit = true"));
        evaluate(stack, QStringLiteral("LayoutMirroring.enabled = true"));
    }
    const QColor ground = tokenOf(window, "chrome");
    const QString sample = QStringLiteral("HHHH");
    int underBoxes = 0;
    for (int index = 0; index < 5; ++index) {
        QVERIFY(dialog->setProperty("pageIndex", index));
        QQuickItem *page = configurePage(stack, index);
        QTRY_VERIFY(page != nullptr && page->isVisible() && !layoutPendingUnder(page));
        QQuickItem *form = itemsNamed(page, QStringLiteral("preferencesForm")).value(0);
        QVERIFY(form != nullptr);
        QQuickItem *above = nullptr;
        const QList<QQuickItem *> rows = form->childItems();
        for (QQuickItem *row : rows) {
            if (row->property("formLabel").toBool() || !row->isVisible()) {
                continue;
            }
            QQuickItem *control = above;
            above = row;
            if (!row->property("formHelpText").toBool()) {
                continue;
            }
            const QString where = QStringLiteral("page %1, %2").arg(index).arg(row->objectName());
            QQuickItem *help = itemsNamed(row, QStringLiteral("formHelpTextLabel")).value(0);
            QVERIFY2(help != nullptr && control != nullptr, qPrintable(where));
            if (!control->property("checkState").isValid()) {
                // Under another control, on the fields' edge.
                QCOMPARE(sceneRect(help).left(), sceneRect(row).left());
                continue;
            }
            ++underBoxes;
            auto *text = qvariant_cast<QQuickItem *>(control->property("contentItem"));
            auto *indicator = qvariant_cast<QQuickItem *>(control->property("indicator"));
            QVERIFY2(text != nullptr && indicator != nullptr, qPrintable(where));
            QVERIFY(control->setProperty("text", sample));
            QVERIFY(row->setProperty("text", sample));
            indicator->setOpacity(0);
            prefs->contentItem()->forceActiveFocus();
            QTRY_VERIFY2(!layoutPendingUnder(page), qPrintable(where));
            // A page longer than the window, as Visualization at 24 pt,
            // scrolled to the box and its help.
            auto *flickable = qvariant_cast<QQuickItem *>(page->property("contentItem"));
            auto *content = flickable != nullptr ? qvariant_cast<QQuickItem *>(flickable->property("contentItem")) : nullptr;
            QVERIFY2(content != nullptr, qPrintable(where));
            const qreal end = std::max(0.0, flickable->property("contentHeight").toReal() - flickable->height());
            QVERIFY(flickable->setProperty(
                "contentY", std::clamp(control->mapToItem(content, QPointF(0, 0)).y() - 8.0, 0.0, end)));
            QTRY_VERIFY2(within(sceneRect(help), sceneRect(page)), qPrintable(where));
            const QImage shown = prefs->grabWindow();
            const int boxX = drawnEdge(shown, sceneRect(text), ground, mirrored);
            const int helpX = drawnEdge(shown, sceneRect(help), ground, mirrored);
            QVERIFY2(boxX >= 0 && helpX >= 0, qPrintable(where));
            QVERIFY2(qAbs(boxX - helpX) <= 1,
                     qPrintable(QStringLiteral("%1: the box's text at %2, the help at %3").arg(where).arg(boxX).arg(helpX)));
        }
    }
    QCOMPARE(underBoxes, 6);
    QVERIFY(reject(dialog));
}

void UiDialogsTest::shortcutsOpenTallEnoughToShowTheirList_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<bool>("smallScreen");
    QTest::newRow("10 pt") << 10.0 << false;
    QTest::newRow("10 pt, small screen") << 10.0 << true;
    QTest::newRow("24 pt, small screen") << 24.0 << true;
}

// Configure Keyboard Shortcuts opens tall enough to show a list: 828 px at
// 10 pt, about half again the rows of the 684 px it had, within a 1000 px
// screen, and within a smaller one.
void UiDialogsTest::shortcutsOpenTallEnoughToShowTheirList() {
    QFETCH(qreal, pointSize);
    QFETCH(bool, smallScreen);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *dialog = object(window, QStringLiteral("keyboardShortcutsDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(dialog->setProperty("keyConflictChecks", 0));
    QQuickWindow *shortcuts = windowOf(dialog);
    QVERIFY(shortcuts != nullptr);
    if (smallScreen) {
        for (QScreen *screen : QGuiApplication::screens()) {
            if (screen->name() == QLatin1String("Small")) {
                shortcuts->setScreen(screen);
                shortcuts->setPosition(screen->geometry().topLeft() + QPoint(18, 18));
            }
        }
        if (shortcuts->screen()->name() != QLatin1String("Small")) {
            QSKIP("needs the offscreen platform's small screen; see main()");
        }
    }
    QVERIFY(QMetaObject::invokeMethod(object(window, QStringLiteral("configureShortcutsAction")), "trigger"));
    QVERIFY(waitForDialogWindow(dialog));
    if (smallScreen) {
        QVERIFY2(shortcuts->height() <= 720 - 2 * 18, qPrintable(QString::number(shortcuts->height())));
    } else {
        QCOMPARE(shortcuts->height(), 828);
        // With a title bar, within the 1000 px screen of the reviews.
        QVERIFY(shortcuts->height() <= 1000 - 2 * 18 - 28);
        QQuickItem *list = visibleNamed(shortcuts, QStringLiteral("keyboardShortcutsList"));
        QVERIFY(list != nullptr);
        QTRY_VERIFY2(list->height() >= 342 + 140, qPrintable(describeItem(list)));
    }
    QVERIFY(reject(dialog));
}

void UiDialogsTest::recentIssuesAreAsWideAsTheyNeed_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Recent Issues is as wide as its content needs at a large font, from 460
// px to that scaled with the font, which a long path gets, and holds the
// width while it is open (it was about 1100 px for half as much content).
void UiDialogsTest::recentIssuesAreAsWideAsTheyNeed() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    const qreal cap = std::round(460 * std::max(1.0, pointSize / 10));
    report(window, 2, 1, QString(), QStringLiteral("Couldn\u2019t read the disk"));
    QVERIFY(openIssues(window));
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    QVERIFY(popup != nullptr);
    const qreal opened = popup->property("width").toReal();
    QVERIFY2(opened >= 460, qPrintable(QString::number(opened)));
    if (pointSize > 10) {
        QVERIFY2(opened < cap - 100, qPrintable(QStringLiteral("%1 of %2").arg(opened).arg(cap)));
    } else {
        QCOMPARE(opened, 460.0);
    }
    // Wide enough: no line wraps or is cut.
    for (const char *name : {"errorHistoryTitle", "errorHistoryCategory", "errorHistoryHeading"}) {
        QQuickItem *label = visibleNamed(window, QString::fromLatin1(name));
        QVERIFY2(label != nullptr, name);
        QTRY_VERIFY2(label->property("lineCount").toInt() == 1 && !label->property("truncated").toBool(),
                     qPrintable(describeItem(label)));
    }
    QQuickItem *clear = visibleNamed(window, QStringLiteral("errorHistoryClearButton"));
    QVERIFY(clear != nullptr && clear->width() >= clear->implicitWidth() - 0.5);

    // A longer one that arrives wraps in the width it opened at.
    const QString folder = QStringLiteral("/music/The Quiet Meridian/2005 - Small Hours (Deluxe Edition)/Disc One/"
                                          "04 - Static (Live at the Harbour Hall).flac");
    report(window, 1, 1, folder, QStringLiteral("The file could not be opened: No such file or directory"));
    QTRY_COMPARE(itemsNamed(window->contentItem(), QStringLiteral("errorHistoryRow")).size(), 2);
    QCOMPARE(popup->property("width").toReal(), opened);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());

    // Opened with it, the long path gets the cap.
    QVERIFY(openIssues(window));
    QCOMPARE(popup->property("width").toReal(), cap);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());
}

// Every item of a library folder's menu has a glyph, and no two the same:
// Rescan All Folders had none, a hole in the icon column, and Rescan's
// would not tell the two apart. Breeze has the glyph, light and dark.
void UiDialogsTest::libraryFolderMenuGivesEachItemItsOwnGlyph() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QVERIFY(bridgeOf(window)->setProperty("libraryRootEntries", QVariantList{oneLibraryFolder()}));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QObject *menu = openLibraryFolderMenu(windowOf(dialog), window);
    QVERIFY(menu != nullptr);
    QStringList glyphs;
    QString rescanAll;
    const int count = menu->property("count").toInt();
    QVERIFY(count > 0);
    for (int i = 0; i < count; ++i) {
        QQuickItem *item = nullptr;
        QVERIFY(QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, i)));
        QVERIFY(item != nullptr);
        if (QString::fromLatin1(item->metaObject()->className()).contains(QStringLiteral("Separator"))) {
            continue;
        }
        const QString text = item->property("text").toString();
        const QString glyph = evaluate(item, QStringLiteral("icon.name")).toString();
        QVERIFY2(!glyph.isEmpty(), qPrintable(text));
        QVERIFY2(!glyphs.contains(glyph), qPrintable(QStringLiteral("%1: %2 again").arg(text, glyph)));
        glyphs.append(glyph);
        if (item->objectName() == QStringLiteral("libraryRootRescanAllMenuItem")) {
            rescanAll = glyph;
        }
    }
    QCOMPARE(rescanAll, QStringLiteral("folder-sync"));
    QVERIFY(closeMenu(menu));
    const QString iconTheme = QIcon::themeName();
    const auto restoreTheme = qScopeGuard([&iconTheme] { QIcon::setThemeName(iconTheme); });
    for (const QString &theme : {QStringLiteral("breeze"), QStringLiteral("breeze-dark")}) {
        QIcon::setThemeName(theme);
        QVERIFY2(QIcon::hasThemeIcon(QStringLiteral("folder-sync")), qPrintable(theme));
    }
    QVERIFY(reject(dialog));
}

// Configure makes every page before its first frame, so the lists and menus
// of its pages are made as they first open (#734): each combo box's rows,
// which are empty items until then, and the library folders' menu. A list
// opened the first time shows every row, highlights the box's choice, and
// leaves that choice as it was; a row picked from it is the box's choice.
// The menu is made once.
void UiDialogsTest::configureMakesListsAndMenusAsTheyFirstOpen() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge->setProperty("libraryRootEntries", QVariantList{oneLibraryFolder()}));
    QVERIFY(bridge->setProperty("fftSize", 2048));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    QVERIFY(object(window, QStringLiteral("libraryRootContextMenu")) == nullptr);

    const auto rowsOf = [](QObject *combo) {
        QList<QQuickItem *> rows;
        QObject *list = qvariant_cast<QObject *>(combo->property("popup"));
        const int count = list != nullptr ? list->property("count").toInt() : 0;
        for (int i = 0; i < count; ++i) {
            QQuickItem *row = nullptr;
            QMetaObject::invokeMethod(list, "itemAt", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, i));
            rows.append(row);
        }
        return rows;
    };
    // Each on its page, which is made as it first shows.
    const QList<QPair<int, const char *>> combos{
        {kLibraryPage, "librarySortComboBox"},        {kVisualizationPage, "spectrogramViewComboBox"}, {kVisualizationPage, "spectrogramFftComboBox"},
        {kVisualizationPage, "spectrogramDisplayComboBox"}, {kVisualizationPage, "channelButtonsComboBox"},  {kGeneralPage, "viewerFullscreenComboBox"},
        {kPlaybackPage, "replayGainModeComboBox"},     {kPlaybackPage, "replayGainShowComboBox"}};
    for (const auto &[page, name] : combos) {
        QVERIFY(dialog->setProperty("pageIndex", page));
        QObject *combo = object(prefs, QString::fromLatin1(name));
        QVERIFY2(combo != nullptr, name);
        const QList<QQuickItem *> rows = rowsOf(combo);
        QVERIFY2(rows.size() == combo->property("count").toInt() && !rows.isEmpty(), name);
        for (QQuickItem *row : rows) {
            QVERIFY2(row != nullptr && !row->inherits("QQuickAbstractButton"), name);
        }
    }

    QVERIFY(dialog->setProperty("pageIndex", kVisualizationPage));
    QQuickItem *fft = nullptr;
    QTRY_VERIFY((fft = visibleNamed(prefs, QStringLiteral("spectrogramFftComboBox"))) != nullptr);
    const int choice = fft->property("currentIndex").toInt();
    QCOMPARE(fft->property("displayText").toString(), QStringLiteral("2048"));
    QSignalSpy indexChanges(fft, SIGNAL(currentIndexChanged()));
    QObject *list = qvariant_cast<QObject *>(fft->property("popup"));
    fft->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(prefs, Qt::Key_Space);
    QTRY_VERIFY(list->property("opened").toBool());
    const QList<QQuickItem *> rows = rowsOf(fft);
    QCOMPARE(rows.size(), 5);
    for (int i = 0; i < rows.size(); ++i) {
        QVERIFY(rows[i] != nullptr && rows[i]->inherits("QQuickAbstractButton"));
        QString text;
        QVERIFY(QMetaObject::invokeMethod(fft, "textAt", Q_RETURN_ARG(QString, text), Q_ARG(int, i)));
        QCOMPARE(rows[i]->property("text").toString(), text);
        QCOMPARE(rows[i]->property("highlighted").toBool(), i == choice);
    }
    QCOMPARE(fft->property("currentIndex").toInt(), choice);
    QCOMPARE(fft->property("displayText").toString(), QStringLiteral("2048"));
    QCOMPARE(indexChanges.count(), 0);
    QVERIFY(emitClicked(rows[1]));
    QTRY_VERIFY(!list->property("visible").toBool());
    QCOMPARE(fft->property("displayText").toString(), QStringLiteral("1024"));
    QCOMPARE(pendingValue(dialog, QStringLiteral("fftSize")).toInt(), 1024);

    QVERIFY(dialog->setProperty("pageIndex", kLibraryPage));
    QObject *menu = openLibraryFolderMenu(prefs, window);
    QVERIFY(menu != nullptr);
    QVERIFY(closeMenu(menu));
    QCOMPARE(openLibraryFolderMenu(prefs, window), menu);
    QVERIFY(closeMenu(menu));
    QVERIFY(reject(dialog));
}

void UiDialogsTest::configureListsAreAsWideAsTheirBoxes_data() {
    QTest::addColumn<int>("pointSize");
    QTest::addColumn<bool>("mirrored");
    QTest::addRow("10 pt") << 10 << false;
    QTest::addRow("24 pt") << 24 << false;
    QTest::addRow("10 pt, mirrored") << 10 << true;
}

// The open list of each of Configure's combo boxes is at least as wide as
// its box, its rows' words where the box's are (ReplayGain's list was some
// 50 px narrower than its box, with its words 10 px right of the box's, and
// at 24 pt, in a window as wide as the labels beside the fields need, 5 px
// left of it, for want of room),
// and ReplayGain's modes each say what they do under their names, a line
// each in the secondary colour, where the help under the box, which the
// list covers, said it.
void UiDialogsTest::configureListsAreAsWideAsTheirBoxes() {
    QFETCH(int, pointSize);
    QFETCH(bool, mirrored);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QVERIFY(bridgeOf(window)->setProperty("libraryRootEntries", QVariantList{oneLibraryFolder()}));
    QObject *dialog = openPreferences(window, kLibraryPage);
    QVERIFY(dialog != nullptr);
    QQuickWindow *prefs = windowOf(dialog);
    if (mirrored) {
        QQuickItem *stack = nullptr;
        QTRY_VERIFY((stack = visibleNamed(prefs, QStringLiteral("preferencesPages"))) != nullptr);
        evaluate(stack, QStringLiteral("LayoutMirroring.childrenInherit = true"));
        evaluate(stack, QStringLiteral("LayoutMirroring.enabled = true"));
    }
    const QColor secondary = tokenOf(window, "textSecondary");
    const QList<QPair<int, const char *>> combos{
        {kLibraryPage, "librarySortComboBox"},        {kVisualizationPage, "spectrogramViewComboBox"}, {kVisualizationPage, "spectrogramFftComboBox"},
        {kVisualizationPage, "spectrogramDisplayComboBox"}, {kVisualizationPage, "channelButtonsComboBox"},  {kGeneralPage, "viewerFullscreenComboBox"},
        {kPlaybackPage, "replayGainModeComboBox"},     {kPlaybackPage, "replayGainShowComboBox"}};
    for (const auto &[page, name] : combos) {
        QVERIFY(dialog->setProperty("pageIndex", page));
        QQuickItem *combo = nullptr;
        QTRY_VERIFY2((combo = visibleNamed(prefs, QString::fromLatin1(name))) != nullptr, name);
        QTRY_VERIFY(!layoutPendingUnder(combo->parentItem()));
        if (!combo->isEnabled()) {
            QVERIFY(combo->setProperty("enabled", true));
        }
        QObject *list = qvariant_cast<QObject *>(combo->property("popup"));
        QVERIFY(list != nullptr);
        if (mirrored) {
            // As in a right-to-left session, where the list, in the window's
            // overlay, is mirrored as well as the page.
            auto *rows = list->property("contentItem").value<QQuickItem *>();
            QVERIFY(rows != nullptr);
            evaluate(rows, QStringLiteral("LayoutMirroring.childrenInherit = true"));
            evaluate(rows, QStringLiteral("LayoutMirroring.enabled = true"));
        }
        combo->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(prefs, Qt::Key_Space);
        QTRY_VERIFY2(list->property("opened").toBool(), name);
        const QRectF box = sceneRect(combo);
        // Where the box's words start: its leading padding in, on the right
        // where it is mirrored.
        const qreal wordsX = mirrored ? box.right() - combo->property("rightPadding").toReal()
                                      : box.left() + combo->property("leftPadding").toReal();
        const bool described = qstrcmp(name, "replayGainModeComboBox") == 0;
        const int count = combo->property("count").toInt();
        // A list with descriptions says how far it reaches from the box's
        // leading edge, which Configure opens wide enough for; the others,
        // as wide as their boxes, nothing.
        const QRectF listRect = sceneRect(qvariant_cast<QQuickItem *>(list->property("background")));
        const qreal reach = combo->property("listReach").toReal();
        if (described) {
            QVERIFY2(std::abs((mirrored ? box.right() - listRect.left() : listRect.right() - box.left()) - reach) <= 1.0,
                     qPrintable(QStringLiteral("%1: reaches %2, list %3, box %4").arg(QString::fromLatin1(name)).arg(reach)
                                    .arg(describeRect(listRect), describeRect(box))));
        } else {
            QCOMPARE(reach, 0.0);
        }
        for (int i = 0; i < count; ++i) {
            QQuickItem *row = nullptr;
            QVERIFY(QMetaObject::invokeMethod(list, "itemAt", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, i)));
            QVERIFY2(row != nullptr, name);
            QTRY_VERIFY2(row->width() > 0, name);
            const QRectF rowRect = sceneRect(row);
            const QString where = QStringLiteral("%1 row %2: %3 for the box's %4")
                                      .arg(QString::fromLatin1(name)).arg(i).arg(describeItem(row)).arg(box.width());
            // From the box's leading edge.
            QVERIFY2(mirrored ? std::abs(rowRect.right() - box.right()) <= 1.0
                              : std::abs(rowRect.left() - box.left()) <= 1.0,
                     qPrintable(where));
            QVERIFY2(rowRect.width() >= box.width() - 1.0, qPrintable(where));
            QQuickItem *words = itemsNamed(row, QStringLiteral("appMenuItemLabel")).value(0);
            QQuickItem *description = itemsNamed(row, QStringLiteral("appMenuItemDescription")).value(0);
            QVERIFY2(words != nullptr && description != nullptr, qPrintable(where));
            QVERIFY2(row->property("mirrored").toBool() == mirrored, qPrintable(where));
            // The words' leading edge, as drawn: a mirrored label fills its
            // column and draws its words on the right.
            const qreal wordsEdge = mirrored ? sceneRect(words).right() : sceneRect(words).left();
            QVERIFY2(std::abs(wordsEdge - wordsX) <= 1.0,
                     qPrintable(QStringLiteral("%1 at %2").arg(where).arg(wordsEdge - wordsX)));
            QCOMPARE(description->isVisible(), described);
            if (described) {
                QCOMPARE(description->property("lineCount").toInt(), 1);
                QVERIFY2(description->property("implicitWidth").toReal() <= description->width() + 0.5,
                         qPrintable(describeItem(description)));
                // The secondary colour, but on the highlighted row (see
                // UiMenusTest::comboDescriptionReadsOnTheHighlight).
                if (!row->property("highlighted").toBool()) {
                    QCOMPARE(description->property("color").value<QColor>().name(), secondary.name());
                }
                QVERIFY(sceneRect(description).top() >= sceneRect(words).bottom() - 0.5);
            }
        }
        QTest::keyClick(prefs, Qt::Key_Escape);
        QTRY_VERIFY2(!list->property("visible").toBool(), name);
    }
    QVERIFY(reject(dialog));
}

// The stretch setting says the track fills the view: "to its full width"
// could be read as the track's own width.
void UiDialogsTest::visualizationStretchSaysWhatItFills() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *preferences = openPreferences(window, kVisualizationPage);
    QVERIFY(preferences != nullptr);
    QQuickItem *stretch = nullptr;
    QTRY_VERIFY((stretch = named(windowOf(preferences), QStringLiteral("stretchShortTracksCheckBox"))) != nullptr);
    QCOMPARE(stretch->property("text").toString(), QStringLiteral("Stretch tracks shorter than the view to fill it"));
    QVERIFY(reject(preferences));
}

// Diagnostics names its two copies on one axis, with paths and without,
// in its buttons, in the log's menu and in Delete Log's explanation: "Copy
// All" and "Copy Log Without Paths" named them on two.
void UiDialogsTest::diagnosticsCopiesAreNamedByTheirPaths() {
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    QObject *diagnostics = object(main.window, QStringLiteral("diagnosticsDialog"));
    QVERIFY(diagnostics != nullptr && QMetaObject::invokeMethod(diagnostics, "open"));
    QVERIFY(waitForDialogWindow(diagnostics));
    QQuickWindow *log = windowOf(diagnostics);
    const QString withPaths = QStringLiteral("Copy With Paths");
    const QString withoutPaths = QStringLiteral("Copy Without Paths");
    QQuickItem *withButton = visibleNamed(log, QStringLiteral("diagnosticsCopyAllButton"));
    QQuickItem *withoutButton = visibleNamed(log, QStringLiteral("diagnosticsCopyWithoutPathsButton"));
    QVERIFY(withButton != nullptr && withoutButton != nullptr);
    QCOMPARE(withButton->property("text").toString(), withPaths);
    QCOMPARE(withoutButton->property("text").toString(), withoutPaths);
    QObject *withItem = object(main.window, QStringLiteral("diagnosticsCopyWithPathsMenuItem"));
    QObject *withoutItem = object(main.window, QStringLiteral("diagnosticsCopyWithoutPathsMenuItem"));
    QVERIFY(withItem != nullptr && withoutItem != nullptr);
    QCOMPARE(withItem->property("text").toString(), withPaths);
    QCOMPARE(withoutItem->property("text").toString(), withoutPaths);
    QObject *confirm = object(main.window, QStringLiteral("clearDiagnosticsConfirmDialog"));
    QVERIFY(confirm != nullptr);
    const QString details = confirm->property("details").toString();
    QVERIFY2(details.contains(QStringLiteral("use Copy Without Paths first")), qPrintable(details));
    QVERIFY(QMetaObject::invokeMethod(diagnostics, "dismiss"));
}

void UiDialogsTest::recentIssuesDiagnosticsCaptionIsOnTheTextColumn_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Open Diagnostics…' caption starts on the entries' text column, its glyph
// on the header's x and the entries' glyphs': the caption sat 6 px left of
// the headings, a second text column. The popup still holds it whole.
void UiDialogsTest::recentIssuesDiagnosticsCaptionIsOnTheTextColumn() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    report(window, 1, 0, kStaticPath, kEndsEarly);
    QVERIFY(openIssues(window));
    QQuickItem *diagnostics = visibleNamed(window, QStringLiteral("errorHistoryDiagnosticsButton"));
    QQuickItem *title = visibleNamed(window, QStringLiteral("errorHistoryTitle"));
    QQuickItem *heading = visibleNamed(window, QStringLiteral("errorHistoryHeading"));
    QQuickItem *entryGlyph = visibleNamed(window, QStringLiteral("errorHistoryGlyph"));
    QVERIFY(diagnostics != nullptr && title != nullptr && heading != nullptr && entryGlyph != nullptr);
    QQuickItem *glyph = itemsNamed(diagnostics, QStringLiteral("textToolButtonIcon")).first();
    QQuickItem *caption = itemsNamed(diagnostics, QStringLiteral("textToolButtonCaption")).first();
    QTRY_VERIFY(!layoutPending(diagnostics) && glyph->isVisible());
    const QString where = QStringLiteral("glyph at %1, caption at %2; header at %3, entry glyph at %4, "
                                         "heading at %5")
        .arg(sceneRect(glyph).left()).arg(sceneRect(caption).left()).arg(sceneRect(title).left())
        .arg(sceneRect(entryGlyph).left()).arg(sceneRect(heading).left());
    QVERIFY2(qAbs(sceneRect(glyph).left() - sceneRect(title).left()) < 0.5, qPrintable(where));
    QVERIFY2(qAbs(sceneRect(glyph).left() - sceneRect(entryGlyph).left()) < 0.5, qPrintable(where));
    QVERIFY2(qAbs(sceneRect(caption).left() - sceneRect(heading).left()) < 0.5, qPrintable(where));
    // Whole, inside the popup it widens.
    QObject *popup = object(window, QStringLiteral("recentErrorsDialog"));
    const qreal popupRight = popup->property("x").toReal() + popup->property("width").toReal();
    QVERIFY(!caption->property("truncated").toBool());
    QVERIFY2(sceneRect(caption).right() <= sceneRect(diagnostics).right() + 0.5
                 && sceneRect(diagnostics).right() <= popupRight + 0.5,
             qPrintable(QStringLiteral("caption to %1, button to %2, popup to %3")
                            .arg(sceneRect(caption).right()).arg(sceneRect(diagnostics).right()).arg(popupRight)));
    QVERIFY(diagnostics->width() >= diagnostics->implicitWidth() - 0.5);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());
}

void UiDialogsTest::compactDialogsSpaceParagraphsWithTheFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The compact dialogs' room between paragraphs grows with the font, 12 px
// at 10 pt (at 24 pt 12 px between 44 px lines ran the blocks together),
// as does their inset, 18 px at 10 pt and 32 px at 24 pt, and each still
// fits a 1000 px screen.
void UiDialogsTest::compactDialogsSpaceParagraphsWithTheFont() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QVERIFY(openTheParentDialogs(main));
    const qreal spacing = std::round(12 * std::max(1.0, pointSize / 10));
    // Each as full as it gets.
    const auto fill = [&](const char *name, const char *property, const QVariant &value) {
        QObject *dialog = object(window, QString::fromLatin1(name));
        return dialog != nullptr && dialog->setProperty(property, value);
    };
    QVERIFY(fill("removeLibraryRootConfirmDialog", "message",
                 QStringLiteral("Remove the library folder “Fixtures”?")));
    QVERIFY(fill("removeLibraryRootConfirmDialog", "path", QStringLiteral("/fixture/music/library")));
    QVERIFY(fill("removeLibraryRootConfirmDialog", "details",
                 QStringLiteral("This removes its 180 tracks from the library. The files themselves stay on disk, "
                                "and adding the folder again brings them back.")));
    QVERIFY(fill("replaceCoverConfirmDialog", "message",
                 QStringLiteral("Replace the album art of “Small Hours” by The Quiet Meridian?")));
    QVERIFY(fill("keyboardShortcutsReassignDialog", "message",
                 QStringLiteral("Reassign “Ctrl+F” to “Open Files…”?")));
    QVERIFY(fill("quitSaveFailedDialog", "failure",
                 quitSaveFailure(QStringLiteral("failed to create temporary file in "
                                                "/fixture/configuration/ferrous-settings/read-only: "
                                                "Permission denied (os error 13)"),
                                 QStringLiteral("permission"))));
    QVERIFY(fill("replaceCoverConfirmDialog", "suggestion", QVariantMap{
        {QStringLiteral("albumTitle"), QStringLiteral("Small Hours (Twentieth Anniversary Deluxe Edition, "
                                                      "Remastered from the Original Tapes)")},
        {QStringLiteral("artistName"), QStringLiteral("The Quiet Meridian")}}));
    QObject *quitWait = object(window, QStringLiteral("tagEditorQuitWaitDialog"));
    QVERIFY(quitWait != nullptr);
    QStringList files;
    for (int i = 1; i <= 7; ++i) {
        files << QStringLiteral("0%1 - Morning Tide Field.flac").arg(i);
    }
    const QVariant editor = quitWait->property("tagEditorApi");
    QVERIFY(quitWait->setProperty("tagEditorApi", QVariantMap{{QStringLiteral("operationFiles"), files}}));
    QVERIFY(quitWait->setProperty("offerChoice", true));
    const auto restoreEditor = qScopeGuard([&] { quitWait->setProperty("tagEditorApi", editor); });
    for (const char *name : {"clearDiagnosticsConfirmDialog", "removeLibraryRootConfirmDialog",
                             "replaceCoverConfirmDialog", "keyboardShortcutsReassignDialog", "quitSaveFailedDialog",
                             "libraryRootNameDialog", "autoNumberDialog", "tagEditorCloseConfirmDialog",
                             "tagEditorQuitWaitDialog"}) {
        QObject *dialog = object(window, QString::fromLatin1(name));
        QVERIFY2(dialog != nullptr, name);
        QVERIFY2(QMetaObject::invokeMethod(dialog, "open"), name);
        QVERIFY2(waitForDialogWindow(dialog), name);
        auto *content = qvariant_cast<QQuickItem *>(dialog->property("body"));
        QVERIFY2(content != nullptr, name);
        QTRY_VERIFY2(!layoutPendingUnder(content), name);
        QCOMPARE(content->property("spacing").toReal(), spacing);
        QCOMPARE(dialog->property("contentPadding").toReal(), pointSize >= 24 ? 32.0 : 18.0);
        const int fitted = dialog->property("fittedHeight").toInt();
        QVERIFY2(fitted <= 1000 - 2 * 18 - 28, qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(name)).arg(fitted)));
        QVERIFY2(QMetaObject::invokeMethod(dialog, "dismiss"), name);
        QTRY_VERIFY2(!dialog->property("visible").toBool(), name);
    }
    closeTheParentDialogs(main);
}

// General names what its media controls' setting sets, its box saying where
// Ferrous appears ("Show Ferrous" did not) and named with the words it
// shows; the quit failure says what quitting loses; and these dialogs
// contract "not" as the others do.
void UiDialogsTest::dialogsWordTheirSettingsAndFailures() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *preferences = openPreferences(window, kGeneralPage);
    QVERIFY(preferences != nullptr);
    QQuickItem *media = nullptr;
    QTRY_VERIFY((media = visibleNamed(windowOf(preferences), QStringLiteral("systemMediaControlsCheckBox"))) != nullptr);
    QCOMPARE(evaluate(media, QStringLiteral("Kirigami.FormData.label")).toString(), QStringLiteral("Media controls:"));
    const QString shown = media->property("text").toString();
    QCOMPARE(shown, QStringLiteral("Show Ferrous in Plasma and answer media keys"));
    QAccessibleInterface *spoken = QAccessible::queryAccessibleInterface(media);
    QVERIFY(spoken != nullptr);
    const QString name = spoken->text(QAccessible::Name);
    QCOMPARE(name, QStringLiteral("Media controls: Show Ferrous in Plasma and answer media keys"));
    QVERIFY(name.contains(shown));
    QVERIFY(reject(preferences));

    QObject *quit = object(window, QStringLiteral("quitSaveFailedDialog"));
    QVERIFY(quit != nullptr);
    const QString system = QStringLiteral("failed to replace /fixture/settings: Permission denied (os error 13)");
    QVERIFY(QMetaObject::invokeMethod(window, "showQuitSaveFailedDialog",
                                      Q_ARG(QVariant, quitSaveFailure(system, QStringLiteral("permission"),
                                                                      QStringLiteral("/fixture")))));
    QVERIFY(waitForDialogWindow(quit));
    const auto textOf = [quit](const char *item) {
        QQuickItem *label = visibleNamed(windowOf(quit), QString::fromLatin1(item));
        return label != nullptr ? label->property("text").toString() : QString();
    };
    QCOMPARE(textOf("quitSaveFailedHeading"), QStringLiteral("Ferrous couldn\u2019t save its settings."));
    QCOMPARE(textOf("quitSaveFailedReasonText"),
             QStringLiteral("You don\u2019t have permission to write in this folder:"));
    QCOMPARE(textOf("quitSaveFailedReasonFolder"), QStringLiteral("/fixture"));
    QCOMPARE(quit->property("detailText").toString(), system);
    QCOMPARE(textOf("quitSaveFailedConsequence"), QStringLiteral("Quit Anyway loses unsaved settings."));
    QCOMPARE(textOf("quitSaveFailedDetailsButton"), QStringLiteral("Details"));
    QVERIFY(QMetaObject::invokeMethod(quit, "dismiss"));

    QObject *shortcuts = object(window, QStringLiteral("keyboardShortcutsDialog"));
    QVERIFY(shortcuts != nullptr);
    for (const char *key : {"Return", "Del", "Tab", "Esc", "Up", "Menu", "Ctrl+M"}) {
        QVariant refusal;
        QVERIFY(QMetaObject::invokeMethod(shortcuts, "refusalFor", Q_RETURN_ARG(QVariant, refusal),
                                          Q_ARG(QVariant, QVariantMap()), Q_ARG(QVariant, QString::fromLatin1(key))));
        QVERIFY2(refusal.toString().contains(QStringLiteral("can\u2019t be a shortcut")),
                 qPrintable(QString::fromLatin1(key) + QStringLiteral(": ") + refusal.toString()));
    }
    QQuickItem *failed = named(windowOf(shortcuts), QStringLiteral("keyboardShortcutsSaveFailed"));
    QVERIFY(failed != nullptr);
    QVERIFY2(failed->property("text").toString().startsWith(QStringLiteral("Ferrous couldn\u2019t take")),
             qPrintable(failed->property("text").toString()));
}

// The quit failure's consequence names what the lead says wasn't saved,
// from the same flags (one fixed sentence named Last.fm's scrobbles under a
// lead that said only the settings and the queue had failed), and says
// "may" where Ferrous can't tell. Each reason says why in plain words, as a
// lead-in to the folder it names where it has one, which is what the user
// has to fix ("Ferrous's settings folder" named none); a cause it can't
// name points to the system's text under Details.
void UiDialogsTest::quitFailureSaysWhatQuittingLosesAndWhere() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *quit = object(window, QStringLiteral("quitSaveFailedDialog"));
    QVERIFY(quit != nullptr);
    struct Case {
        bool settings;
        bool queue;
        bool scrobbles;
        // A backend's cause, with `folder`; or one Ferrous tells of itself.
        const char *cause;
        const char *folder;
        bool ownCause;
        const char *consequence;
        // The reason's sentence, or the cause's; empty for none.
        const char *reason;
    };
    const Case cases[] = {
        {true, true, false, "permission", "/c/ferrous", false,
         "Quit Anyway loses unsaved settings and queue changes.",
         "You don’t have permission to write in this folder:"},
        {false, false, true, "permission", "", false, "Quit Anyway loses unsent Last.fm scrobbles.",
         "You don’t have permission to write in Ferrous’s settings folder."},
        {true, true, true, "readOnlyFileSystem", "/c/ferrous", false,
         "Quit Anyway loses unsaved settings, queue changes and unsent Last.fm scrobbles.",
         "This folder is on a read-only file system:"},
        {true, false, true, "noSpace", "/c/ferrous", false,
         "Quit Anyway loses unsaved settings and unsent Last.fm scrobbles.",
         "The disk that holds this folder is full:"},
        {true, false, false, "noSpace", "", false, "Quit Anyway loses unsaved settings.",
         "There isn’t enough free space on the disk."},
        {false, true, true, "", "/c/ferrous", false,
         "Quit Anyway loses unsaved queue changes and unsent Last.fm scrobbles.",
         "The system reported an error while saving in this folder:"},
        {false, false, true, "busy", "", false, "Quit Anyway loses unsent Last.fm scrobbles.",
         "Last.fm is busy, possibly waiting for the network, and didn’t save its unsent scrobbles in time."},
        {true, false, false, "", "", false, "Quit Anyway loses unsaved settings.", ""},
        {false, true, false, "", "", false, "Quit Anyway loses unsaved queue changes.", ""},
        {false, false, false, "", "", false, "Quit Anyway loses the changes that weren’t saved.", ""},
        {true, true, false, "notAnswered", "", true, "Quit Anyway may lose unsaved settings and queue changes.",
         "Saving didn’t finish in time."},
        {true, true, false, "engineStopped", "", true, "Quit Anyway may lose unsaved settings and queue changes.",
         "The playback engine has stopped."},
    };
    for (const Case &test : cases) {
        QVariantMap failure{{QStringLiteral("settings"), test.settings},
                            {QStringLiteral("queue"), test.queue},
                            {QStringLiteral("scrobbles"), test.scrobbles},
                            {QStringLiteral("detail"), QString()}};
        if (test.ownCause) {
            failure.insert(QStringLiteral("cause"), QString::fromLatin1(test.cause));
        } else {
            failure.insert(QStringLiteral("reasons"),
                           QVariantList{QVariantMap{{QStringLiteral("cause"), QString::fromLatin1(test.cause)},
                                                    {QStringLiteral("folder"), QString::fromLatin1(test.folder)}}});
        }
        QVERIFY(quit->setProperty("failure", failure));
        const QString what = QStringLiteral("settings %1, queue %2, scrobbles %3, cause %4 in \"%5\"")
                                 .arg(test.settings)
                                 .arg(test.queue)
                                 .arg(test.scrobbles)
                                 .arg(QString::fromLatin1(test.cause), QString::fromLatin1(test.folder));
        QVERIFY2(quit->property("consequenceText").toString() == QString::fromUtf8(test.consequence),
                 qPrintable(what + QStringLiteral(": ") + quit->property("consequenceText").toString()));
        QVERIFY2(!quit->property("leadText").toString().isEmpty(), qPrintable(what));
        const QVariantList reasons = quit->property("shownReasons").toList();
        const QString reason = QString::fromUtf8(test.reason);
        if (test.ownCause) {
            QVERIFY2(reasons.isEmpty(), qPrintable(what));
            QCOMPARE(quit->property("causeText").toString(), reason);
        } else {
            QCOMPARE(quit->property("causeText").toString(), QString());
            QVERIFY2(reasons.size() == (reason.isEmpty() ? 0 : 1), qPrintable(what));
            if (!reason.isEmpty()) {
                const QVariantMap shown = reasons.first().toMap();
                QCOMPARE(shown.value(QStringLiteral("text")).toString(), reason);
                QCOMPARE(shown.value(QStringLiteral("folder")).toString(), QString::fromLatin1(test.folder));
                // A sentence that leads to a folder ends where the folder
                // follows it.
                QCOMPARE(reason.endsWith(QLatin1Char(':')), *test.folder != '\0');
            }
        }
        // Scrobbles are named only where they weren't saved.
        QCOMPARE(quit->property("consequenceText").toString().contains(QStringLiteral("scrobbles")),
                 test.scrobbles);
    }
    // A cause it can't name, with no folder, points to the system's text.
    QVERIFY(quit->setProperty("failure", quitSaveFailure(QStringLiteral("failed to read the queue"))));
    QCOMPARE(quit->property("shownReasons").toList().value(0).toMap().value(QStringLiteral("text")).toString(),
             QStringLiteral("The system reported an error while saving."));

    // As the dialog shows them: each folder and cause once, in order, each
    // sentence over its folder, all in the secondary ink under the lead,
    // which names both failures with "and" ("or" could be read as one of
    // the two).
    QVariantMap two = quitSaveFailure(QStringLiteral("a: denied\nb: busy"), QStringLiteral("permission"),
                                      QStringLiteral("/fixture/configuration/ferrous"));
    two.insert(QStringLiteral("scrobbles"), true);
    two.insert(QStringLiteral("reasons"),
               QVariantList{QVariantMap{{QStringLiteral("cause"), QStringLiteral("permission")},
                                        {QStringLiteral("folder"), QStringLiteral("/fixture/configuration/ferrous")}},
                            QVariantMap{{QStringLiteral("cause"), QStringLiteral("busy")},
                                        {QStringLiteral("folder"), QString()}}});
    QVERIFY(QMetaObject::invokeMethod(window, "showQuitSaveFailedDialog", Q_ARG(QVariant, two)));
    QVERIFY(waitForDialogWindow(quit));
    QQuickWindow *dialogWindow = windowOf(quit);
    QQuickItem *heading = visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedHeading"));
    QQuickItem *consequence = visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedConsequence"));
    QVERIFY(heading != nullptr && consequence != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(consequence->parentItem()));
    QCOMPARE(heading->property("text").toString(),
             QStringLiteral("Ferrous couldn’t save its settings and unsent Last.fm scrobbles."));
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedCause")) == nullptr);
    QList<QQuickItem *> texts;
    QList<QQuickItem *> folders;
    for (QQuickItem *item : itemsNamed(dialogWindow->contentItem(), QStringLiteral("quitSaveFailedReasonText"))) {
        if (item->isVisible()) {
            texts << item;
        }
    }
    for (QQuickItem *item : itemsNamed(dialogWindow->contentItem(), QStringLiteral("quitSaveFailedReasonFolder"))) {
        if (item->isVisible()) {
            folders << item;
        }
    }
    const auto byTop = [](QQuickItem *a, QQuickItem *b) { return sceneRect(a).top() < sceneRect(b).top(); };
    std::sort(texts.begin(), texts.end(), byTop);
    QCOMPARE(texts.size(), 2);
    // The busy one has no folder.
    QCOMPARE(folders.size(), 1);
    QCOMPARE(texts.at(0)->property("text").toString(), QStringLiteral("You don’t have permission to write in this folder:"));
    QCOMPARE(folders.at(0)->property("path").toString(), QStringLiteral("/fixture/configuration/ferrous"));
    QVERIFY(texts.at(1)->property("text").toString().startsWith(QStringLiteral("Last.fm is busy")));
    const QString secondary = hex(tokenOf(window, "textSecondary"));
    QVERIFY(sceneRect(texts.at(0)).top() >= sceneRect(heading).bottom());
    QVERIFY(sceneRect(folders.at(0)).top() >= sceneRect(texts.at(0)).bottom());
    QVERIFY(sceneRect(texts.at(1)).top() > sceneRect(folders.at(0)).bottom());
    QVERIFY(sceneRect(consequence).top() > sceneRect(texts.at(1)).bottom());
    // The reasons sit the dialog's spacing under the lead, as a
    // confirmation's body does (2 px under it, the first read as its
    // subtitle), and as far over what Quit Anyway loses; each keeps its
    // folder close.
    const qreal spacing = quit->property("contentSpacing").toReal();
    QVERIFY(spacing >= 8);
    QCOMPARE(sceneRect(texts.at(0)).top() - sceneRect(heading).bottom(), spacing);
    QCOMPARE(sceneRect(consequence).top() - sceneRect(texts.at(1)).bottom(), spacing);
    QCOMPARE(sceneRect(folders.at(0)).top() - sceneRect(texts.at(0)).bottom(), 2.0);
    for (QQuickItem *item : {texts.at(0), folders.at(0), texts.at(1), consequence}) {
        QCOMPARE(hex(item->property("color").value<QColor>()), secondary);
        QCOMPARE(item->property("textFormat").toInt(), int(Qt::PlainText));
        QCOMPARE(sceneRect(item).left(), sceneRect(heading).left());
    }
    QCOMPARE(consequence->property("text").toString(),
             QStringLiteral("Quit Anyway loses unsaved settings and unsent Last.fm scrobbles."));
    QVERIFY(QMetaObject::invokeMethod(quit, "dismiss"));
}

void UiDialogsTest::quitFailureSetsEachSystemErrorApart_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The system's errors are behind Details, as KDE's detailed errors keep
// them: closed as the dialog opens (two near-identical raw errors filled the
// dialog between the cause and what quitting loses), and opened, each a
// selectable paragraph of its own, in the small font and the secondary
// ink, 6 px apart at 10 pt and further with a larger font (two errors ran
// together as one grey block, one's wrapped line starting on the next's
// edge). The window grows to hold them, and they are closed again when it
// reopens.
void UiDialogsTest::quitFailureSetsEachSystemErrorApart() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *quit = object(window, QStringLiteral("quitSaveFailedDialog"));
    QVERIFY(quit != nullptr);
    const QStringList errors{
        QStringLiteral("failed to create a temporary file for /fixture/configuration/ferrous/settings.txt: "
                       "Permission denied (os error 13)"),
        QStringLiteral("failed to create a temporary file for /fixture/configuration/ferrous/session.txt: "
                       "Permission denied (os error 13)")};
    QVariantMap failure = quitSaveFailure(errors.join(QLatin1Char('\n')) + QLatin1Char('\n'),
                                          QStringLiteral("permission"), QStringLiteral("/fixture/configuration/ferrous"));
    failure.insert(QStringLiteral("queue"), true);
    QVERIFY(QMetaObject::invokeMethod(window, "showQuitSaveFailedDialog", Q_ARG(QVariant, failure)));
    QVERIFY(waitForDialogWindow(quit));
    QQuickWindow *dialogWindow = windowOf(quit);
    QQuickItem *consequence = visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedConsequence"));
    QQuickItem *button = visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedDetailsButton"));
    QQuickItem *message = named(dialogWindow, QStringLiteral("quitSaveFailedMessage"));
    QVERIFY(consequence != nullptr && button != nullptr && message != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(consequence->parentItem()));
    // Closed, under what quitting loses.
    QVERIFY(!message->isVisible());
    QVERIFY(sceneRect(button).top() > sceneRect(consequence).bottom());
    QCOMPARE(evaluate(button, QStringLiteral("icon.name")).toString(), QStringLiteral("arrow-right"));
    // Its glyph on the text's edge.
    QQuickItem *buttonIcon = itemsNamed(button, QStringLiteral("textToolButtonIcon")).value(0);
    QVERIFY(buttonIcon != nullptr);
    QCOMPARE(sceneRect(buttonIcon).left(), sceneRect(consequence).left());
    const int closedHeight = dialogWindow->height();

    click(dialogWindow, button);
    QTRY_VERIFY(message->isVisible());
    QTRY_VERIFY(!layoutPendingUnder(message));
    QCOMPARE(evaluate(button, QStringLiteral("icon.name")).toString(), QStringLiteral("arrow-down"));
    QList<QQuickItem *> lines;
    for (QQuickItem *item : itemsNamed(dialogWindow->contentItem(), QStringLiteral("quitSaveFailedMessageLine"))) {
        if (item->isVisible()) {
            lines << item;
        }
    }
    std::sort(lines.begin(), lines.end(),
              [](QQuickItem *a, QQuickItem *b) { return sceneRect(a).top() < sceneRect(b).top(); });
    // One a line as the backend joins them; no empty paragraph for the
    // trailing line break.
    QCOMPARE(lines.size(), 2);
    QTRY_VERIFY(sceneRect(lines.at(1)).top() > sceneRect(lines.at(0)).bottom());
    QObject *palette = paletteOf(window);
    const qreal scale = std::max(1.0, pointSize / 10);
    for (int i = 0; i < lines.size(); ++i) {
        QQuickItem *line = lines.at(i);
        QCOMPARE(line->property("message").toString(), errors.at(i));
        QCOMPARE(line->property("font").value<QFont>().pointSizeF(), palette->property("smallPointSize").toReal());
        QVERIFY(line->property("font").value<QFont>().pointSizeF()
                < consequence->property("font").value<QFont>().pointSizeF());
        QCOMPARE(hex(line->property("color").value<QColor>()), hex(tokenOf(window, "textSecondary")));
        QCOMPARE(sceneRect(line).left(), sceneRect(consequence).left());
        // Selectable, as plain text.
        QVERIFY(line->property("readOnly").toBool());
        QVERIFY(line->property("selectByMouse").toBool());
        QCOMPARE(line->property("textFormat").toInt(), int(Qt::PlainText));
    }
    // 6 px between the errors at 10 pt, scaled with the font, once they
    // are laid out at their width.
    QTRY_COMPARE(sceneRect(lines.at(1)).top() - sceneRect(lines.at(0)).bottom(), std::round(6 * scale));
    // 4 px under Details, scaled.
    QCOMPARE(sceneRect(lines.at(0)).top() - sceneRect(button).bottom(), std::round(4 * scale));
    // The window grew to hold them, buttons and all.
    QTRY_VERIFY(dialogWindow->height() >= closedHeight + qFloor(sceneRect(lines.at(1)).bottom()
                                                                - sceneRect(button).bottom()));
    QVERIFY(waitForSceneSize(dialogWindow));
    QVERIFY(!visibleNamed(dialogWindow, QStringLiteral("dialogBodyView"))->property("interactive").toBool());

    // Copy gives an error as it is, without the characters that only shape
    // its lines.
    QClipboard *clipboard = QGuiApplication::clipboard();
    clipboard->clear();
    QVERIFY(QMetaObject::invokeMethod(lines.at(0), "selectAll"));
    QVERIFY(QMetaObject::invokeMethod(lines.at(0), "copy"));
    QCOMPARE(clipboard->text(), errors.at(0));

    // Closed again as it reopens.
    QVERIFY(QMetaObject::invokeMethod(quit, "dismiss"));
    QTRY_VERIFY(!dialogWindow->isVisible());
    QVERIFY(QMetaObject::invokeMethod(window, "showQuitSaveFailedDialog", Q_ARG(QVariant, failure)));
    QVERIFY(waitForDialogWindow(quit));
    QVERIFY(!message->isVisible());
    QTRY_COMPARE(dialogWindow->height(), closedHeight);
    QVERIFY(QMetaObject::invokeMethod(quit, "dismiss"));
}


// Details, closed, is in the secondary ink, caption and glyph, under the
// consequence it follows, as the system's errors behind it are (in the
// text's ink it read as a second action beside the dialog's buttons); in
// the text's ink under the pointer and while open.
void UiDialogsTest::quitFailureDetailsStaysQuietUntilWanted() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *quit = object(window, QStringLiteral("quitSaveFailedDialog"));
    QVERIFY(quit != nullptr);
    const QVariantMap failure = quitSaveFailure(
        QStringLiteral("failed to create a temporary file for /fixture/configuration/ferrous/settings.txt: "
                       "Permission denied (os error 13)\n"),
        QStringLiteral("permission"), QStringLiteral("/fixture/configuration/ferrous"));
    QVERIFY(QMetaObject::invokeMethod(window, "showQuitSaveFailedDialog", Q_ARG(QVariant, failure)));
    QVERIFY(waitForDialogWindow(quit));
    QQuickWindow *dialogWindow = windowOf(quit);
    QQuickItem *button = visibleNamed(dialogWindow, QStringLiteral("quitSaveFailedDetailsButton"));
    QVERIFY(button != nullptr);
    QQuickItem *caption = itemsNamed(button, QStringLiteral("textToolButtonCaption")).value(0);
    QQuickItem *glyph = itemsNamed(button, QStringLiteral("textToolButtonIcon")).value(0);
    QVERIFY(caption != nullptr && glyph != nullptr);
    const QString secondary = hex(tokenOf(window, "textSecondary"));
    const QString text = hex(tokenOf(window, "text"));
    QVERIFY(secondary != text);
    // As in a desktop's session, whose platform theme asks for hover
    // effects; the offscreen platform has none.
    QVERIFY(button->setProperty("hoverEnabled", true));
    const auto inks = [&] {
        return QStringList{hex(caption->property("color").value<QColor>()),
                           hex(glyph->property("color").value<QColor>())};
    };
    // Away from the pointer, closed.
    QTest::mouseMove(dialogWindow, QPoint(1, 1));
    QTRY_COMPARE(inks(), QStringList({secondary, secondary}));
    // Under the pointer: the caption in the text's ink and the glyph the
    // theme's, as any tool button's.
    QTest::mouseMove(dialogWindow, sceneRect(button).center().toPoint());
    QTRY_VERIFY(button->property("hovered").toBool());
    QTRY_COMPARE(hex(caption->property("color").value<QColor>()), text);
    QCOMPARE(glyph->property("color").value<QColor>().alpha(), 0);
    // Open, with the pointer away again.
    click(dialogWindow, button);
    QTRY_VERIFY(quit->property("detailsShown").toBool());
    QTest::mouseMove(dialogWindow, QPoint(1, 1));
    QTRY_VERIFY(!button->property("hovered").toBool());
    QCOMPARE(hex(caption->property("color").value<QColor>()), text);
    QCOMPARE(glyph->property("color").value<QColor>().alpha(), 0);
    // Closed again, quiet again (by the keyboard: a second click this
    // soon would be a double click).
    QTest::keyClick(dialogWindow, Qt::Key_Tab);
    QTRY_VERIFY(!button->hasActiveFocus());
    QVERIFY(tabTo(dialogWindow, button, 20));
    QVERIFY(button->property("visualFocus").toBool());
    QTest::keyClick(dialogWindow, Qt::Key_Space);
    QTRY_VERIFY(!quit->property("detailsShown").toBool());
    // Keyboard focus shows on it, in the text's ink, until it moves on.
    QTRY_COMPARE(hex(caption->property("color").value<QColor>()), text);
    QTest::keyClick(dialogWindow, Qt::Key_Tab);
    QTRY_VERIFY(!button->property("visualFocus").toBool());
    QTest::mouseMove(dialogWindow, QPoint(1, 1));
    QTRY_COMPARE(inks(), QStringList({secondary, secondary}));
    QVERIFY(QMetaObject::invokeMethod(quit, "dismiss"));
}

int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("KDE_KIRIGAMI_TABLET_MODE", "0");
    // The app's controls style and Breeze icons, whatever the desktop the
    // tests run in; TestSessionIsolation.h.
    isolateFromDesktopSessionWithAppLook();
    // Settings, data and caches of the test's own: no developer's colours,
    // fonts, layout or caches reach the tests.
    QTemporaryDir fixtures;
    if (!fixtures.isValid()) {
        return 1;
    }
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("config"))));
    qputenv("XDG_CONFIG_DIRS", QFile::encodeName(fixtures.filePath(QStringLiteral("config-dirs"))));
    qputenv("XDG_DATA_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("data"))));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("cache"))));
    // A desktop's screen, rather than the offscreen platform's 800 × 600:
    // the dialogs in windows of their own size themselves within it. Beside
    // it, a small one, for the dialogs on a screen with little room, and
    // the reviews' 2000 × 1400 one.
    if (qgetenv("QT_QPA_PLATFORM") == QByteArrayLiteral("offscreen")) {
        const QString screens = fixtures.filePath(QStringLiteral("offscreen-screens.json"));
        QFile file(screens);
        if (!file.open(QIODevice::WriteOnly)
            || file.write(R"({"screens": [{"name": "Desktop", "x": 0, "y": 0, "width": 2560, "height": 1600,
                "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1},
                {"name": "Small", "x": 2560, "y": 0, "width": 1000, "height": 720,
                "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1},
                {"name": "Review", "x": 3560, "y": 0, "width": 2000, "height": 1400,
                "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1},
                {"name": "NarrowReview", "x": 5560, "y": 0, "width": 1400, "height": 1120,
                "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1}]})") < 0) {
            return 1;
        }
        file.close();
        qputenv("QT_QPA_PLATFORM", QFile::encodeName(QStringLiteral("offscreen:configfile=") + screens));
    }
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    UiDialogsTest test;
    return qExecShard(&test, argc, argv);
}

#include "tst_ui_dialogs.moc"
