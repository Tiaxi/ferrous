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
    void propertiesOpensAtTheHeightOfItsKind();
    void propertiesScrollsFromTheKeyboard_data();
    void propertiesScrollsFromTheKeyboard();
    void propertiesClosesOnEnterEachTimeItOpens();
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
    void playbackPageKeepsTheDeviceWhenOutputsChange();
    void playbackPageSetsReplayGainOnOkAndShowsItsSettings();
    void configureLeavesAPageTallerThanTheScreenTwoRowsToScroll_data();
    void configureLeavesAPageTallerThanTheScreenTwoRowsToScroll();
    void configureMeasuresAPageThatGrowsOutOfView();
    void configureMakesAPageAsItFirstShows_data();
    void configureMakesAPageAsItFirstShows();
    void configureFitsItsPagesOnANarrowSessionsScreenAt24pt();
    void configureStacksLibraryWherePathsDoNotFit_data();
    void configureStacksLibraryWherePathsDoNotFit();
    void compactDialogsHoldTheirText_data();
    void compactDialogsHoldTheirText();
    void dialogsWordTheirSettingsAndFailures();
    void quitFailureSaysWhatQuittingLosesAndWhere();
    void quitFailureSetsEachSystemErrorApart_data();
    void quitFailureSetsEachSystemErrorApart();
    void compactDialogStaysWithinASmallScreenAsItGrows();
    void shortcutsOpenTallEnoughToShowTheirList_data();
    void shortcutsOpenTallEnoughToShowTheirList();
    void breakableTextKeepsNamesAndErrorCodesWhole();
    void lastFmPageFollowsTheBuildAndTheAccount();
    void aboutDialogsLayOutTheirPages_data();
    void aboutDialogsLayOutTheirPages();
    void recentIssuesLayOutTheirRows();
    void recentIssuesHeaderFollowsALargeFont();
    void configureMakesListsAndMenusAsTheyFirstOpen();
    void recentIssuesActionsShowTheFileOrOpenTheSettings();
    void recentIssuesClearAllDiagnosticsAndKeyboard();
    void recentIssuesOpenWithTheirFocusShown();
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
    void editTagsLoadShowsInTheStatusBar_data();
    void editTagsLoadShowsInTheStatusBar();
    void editTagsOpensAtTheSizeOfItsBatch_data();
    void editTagsOpensAtTheSizeOfItsBatch();
    void editTagsShowsTheNumbersAsTheirFilesHoldThem_data();
    void editTagsShowsTheNumbersAsTheirFilesHoldThem();
    void editTagsHeaderRevertsAChangedTotal();
    void editTagsMeasuresABoundedNumberOfRows();
    void editTagsFileNameElidesWithinANarrowView();
    void editTagsTabsFromFieldToField();
    void editTagsRevertsWorkFromTheKeyboard();
    void editTagsKeepsItsRulesAtALargeFont();
    void editTagsOutlinesOnlyTheFieldWithTheKeyboard();
    void editTagsShowsStartOfLongValues();
    void editTagsShowsEachChangeWhole_data();
    void editTagsShowsEachChangeWhole();
    void editTagsWrapsChangesOfOnlyTheRowsInView();
    void editTagsFileNameWrapsBeforeItIsCut_data();
    void editTagsFileNameWrapsBeforeItIsCut();
    void editTagsKeysShowTheLastRowWhole_data();
    void editTagsKeysShowTheLastRowWhole();
    void editTagsSetsChangedValuesInDemiBold_data();
    void editTagsSetsChangedValuesInDemiBold();
    void editTagsPinsWhatIdentifiesARowAsItScrolls_data();
    void editTagsPinsWhatIdentifiesARowAsItScrolls();
    void editTagsRowsEndAtTheDownBarAsTheTableScrolls_data();
    void editTagsRowsEndAtTheDownBarAsTheTableScrolls();
    void editTagsSummaryNamesTheChangedFields_data();
    void editTagsSummaryNamesTheChangedFields();
    void editTagsMarksAFailedRowBesideItsName_data();
    void editTagsMarksAFailedRowBesideItsName();
    void autoNumberTotalsSayWhichTheyWrite();
    void dialogsShareOneLook();
    void dialogsHoldTheirContentsWithALargeFont();
    void dialogsScaleWithKdesFont_data();
    void dialogsScaleWithKdesFont();
    void dialogListNumbersReadAsDrawn();
    void recentIssuesMarkSeverityByShapeAndColour();
private:
    // The checks that the tests above run in turn in one window; each says
    // what it checks where it is defined.
    void checkConfigureHelpTextAndSliderRange(QQuickWindow *window);
    void checkConfigureGroupsItsSettingsOnFourPages(QQuickWindow *window);
    void checkConfigureFitsItsPagesAtAnyWidth(QQuickWindow *window);
    void checkLibraryFoldersActOnTheSelectedFolderAtOnce(QQuickWindow *window);
    void checkLibraryFolderMenuOpensOnItsFolder(QQuickWindow *window);
    void checkReadOnlyPathsAreMiddleElidedLabelsWithATooltip(QQuickWindow *window);
    void checkAutoNumberIsOneFormInReadingOrder(DialogsWindow &main);
    void checkEditTagsRowsLeaveTheDownBarItsLane(DialogsWindow &main);
    void checkEditTagsRowsKeepTheirContentInsideAsTheTableScrolls(DialogsWindow &main, qreal pointSize);
    void checkEditTagsTitleMeetsTheEdgeUnderAWideScrollBar(DialogsWindow &main);
    void checkLastFmScrobblingNeedsABuildWithLastFm(QQuickWindow *window);
    void checkLastFmPageShowsOnlyTheButtonsThatApply(QQuickWindow *window);
    void checkLastFmStatusCountsDroppedScrobbles(QQuickWindow *window);
    void checkAboutShowsTheIconVersionTabsAndCopiesTheVersion(QQuickWindow *window);
    void checkAboutPagesNeverRunUnderTheButtons(QQuickWindow *window);
    void checkRecentIssuesRowsSplitTheMessageAndOfferOneAction(QQuickWindow *window);
    void checkRecentIssuesHeaderHoldsItsTitle(QQuickWindow *window);
    void checkEditTagsToolsMenuHoldsTheToolsAndCaseChanges(DialogsWindow &main);
    void checkEditTagsMultipleValuesPlaceholderReads(DialogsWindow &main);
    void checkEditTagsMarksAChangedFieldAndColumnAndReverts(DialogsWindow &main);
    void checkEditTagsColumnRevertIsClickedOnceTheHeaderIsLaidOut(DialogsWindow &main);
    void checkEditTagsNumberPairsShowMultipleValuesWhole(DialogsWindow &main, qreal pointSize);
    void checkEditTagsStatusSaysWhatFailedWhole(DialogsWindow &main, qreal pointSize);
    void checkDialogsUseOneCharacterEllipsesAndNoTextGlyphs(QQuickWindow *window);
    void checkDialogsPutTheirButtonsInKdesOrder(QQuickWindow *window);
    void checkDialogsShareOneHeadingStyle(QQuickWindow *window);
    void checkDialogsHoldTheirContents(DialogsWindow &main);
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

    // Copy the original path, without the indentation or line breaks.
    QQuickItem *copy = visibleNamed(dialogWindow, QStringLiteral("propertiesCopyPathButton"));
    QVERIFY(copy != nullptr && footer->isAncestorOf(copy));
    QVERIFY(sceneRect(openFolder).right() < sceneRect(copy).left());
    QVERIFY(sceneRect(copy).right() < sceneRect(close).left());
    QGuiApplication::clipboard()->clear();
    QVERIFY(tabTo(dialogWindow, copy));
    QTest::keyClick(dialogWindow, Qt::Key_Space);
    QCOMPARE(QGuiApplication::clipboard()->text(), path);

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

    // A nonbreaking space in a filename must survive the clipboard.
    const QString spaced = longFixturePath(QStringLiteral("Track\u00a0One.flac"));
    answerProperties(main, trackPropertiesJson(spaced));
    QVERIFY(openProperties(main, trackRequest(spaced)) != nullptr);
    QTRY_VERIFY((copy = visibleNamed(dialogWindow, QStringLiteral("propertiesCopyPathButton"))) != nullptr);
    QVERIFY(QMetaObject::invokeMethod(copy, "click"));
    QCOMPARE(QGuiApplication::clipboard()->text(), spaced);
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
    QVERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesCopyPathButton")) == nullptr);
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

namespace {

// How `label`, a shown path, shows `path` against where its names start,
// empty if as it should: a path that fits on a line on one; otherwise every
// line starts where a name does, at the values' edge, or inside a name
// wider than the label, indented, after which the next name starts a line,
// and the file's name, the last, starts a line.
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
        if ((shown.at(l).indent > 0.5) != continues) {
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

    // A folder wider than a line shows on lines of its own, its further
    // lines indented, the next folder and the file's name each starting a
    // line (Qt's wrapping ran a folder's tail and the next folder onto a
    // line, and started the file's name halfway along the last), and a path
    // that fits stays on one line. The library folder's path shows the
    // same, and assistive technology reads each as it is.
    const QString folder = QStringLiteral("/fixture/music/Level Ground/2021 - Even Keel/"
                                          "Outtakes Kept From the Sessions in a Folder With a Considerably Long Name/"
                                          "Second Thoughts and Alternate Mixes, Sorted by the Day They Were Recorded");
    int continued = 0;
    for (const QString &path :
         {folder + QStringLiteral("/05 - Far Shore (Alternate Mix).flac"), QStringLiteral("/fixture/music/Song.flac")}) {
        QByteArray json = trackPropertiesJson(path);
        json.replace(R"("libraryFolder":"/fixture/music")", R"("libraryFolder":")" + folder.toUtf8() + '"');
        answerProperties(main, json);
        QObject *dialog = openProperties(main, trackRequest(path));
        QVERIFY(dialog != nullptr);
        QQuickWindow *dialogWindow = windowOf(dialog);
        dialogWindow->resize(dialogWindow->minimumWidth(), dialogWindow->height());
        QTRY_COMPARE(dialogWindow->width(), dialogWindow->minimumWidth());
        QQuickItem *scroll = visibleNamed(dialogWindow, QStringLiteral("propertiesScroll"));
        QVERIFY(scroll != nullptr);
        QTRY_VERIFY(visibleNamed(dialogWindow, QStringLiteral("propertiesSection_library")) != nullptr
                    && !layoutPendingUnder(scroll));
        const QList<QQuickItem *> paths = shownPaths(dialogWindow);
        QCOMPARE(paths.size(), 2);
        for (const auto &[label, text] : {std::pair{paths[0], path}, std::pair{paths[1], folder}}) {
            const QString where = QStringLiteral("%1 at %2 px: ").arg(text).arg(label->width());
            QTRY_VERIFY2(pathStructureFault(label, text).isEmpty(), qPrintable(where + pathStructureFault(label, text)));
            QCOMPARE(QAccessible::queryAccessibleInterface(label)->text(QAccessible::Name), text);
            QVERIFY2(pathFitsWhole(label), qPrintable(where + shownLines(label)));
            for (const PathLine &line : pathLines(label)) {
                continued += line.indent > 0 ? 1 : 0;
            }
        }
        QVERIFY(closeProperties(main));
    }
    // The long folder was wider than a line.
    QVERIFY(continued > 0);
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
    runInTurn({[&] { checkConfigureHelpTextAndSliderRange(window); },
               [&] { checkConfigureGroupsItsSettingsOnFourPages(window); },
               [&] { checkConfigureFitsItsPagesAtAnyWidth(window); }});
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
        {kLastFmPage, "lastFmNowPlayingShortTracksCheckBox", "lastFmNowPlayingShortTracks"},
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
        {kLastFmPage, "lastFmSendScrobblesComboBox", 1, "lastFmSendScrobblesAtPlayEnd", true},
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

void UiDialogsTest::playbackPageKeepsTheDeviceWhenOutputsChange() {
    DialogsWindow main;
    QVERIFY(main.window);
    QObject *bridge = bridgeOf(main.window);
    const QVariantMap dac{{QStringLiteral("id"), QStringLiteral("usb.1")}, {QStringLiteral("name"), QStringLiteral("DAC")}};
    const QVariantMap other{{QStringLiteral("id"), QStringLiteral("usb.2")}, {QStringLiteral("name"), QStringLiteral("DAC")}};
    QVERIFY(bridge->setProperty("audioDevices", QVariantList{dac, other}));
    QObject *dialog = openPreferences(main.window, kPlaybackPage);
    QVERIFY(dialog);
    QQuickWindow *prefs = windowOf(dialog);
    QQuickItem *output = nullptr;
    QTRY_VERIFY((output = visibleNamed(prefs, QStringLiteral("audioOutputComboBox"))));
    QQuickItem *pause = visibleNamed(prefs, QStringLiteral("pauseOnOutputDisconnectCheckBox"));
    QVERIFY(pause && !pause->isEnabled() && pause->property("checked").toBool());
    QCOMPARE(output->property("displayText").toString(), QStringLiteral("System default"));
    QVERIFY(QMetaObject::invokeMethod(output, "activated", Q_ARG(int, 2)));
    QTRY_COMPARE(output->property("displayText").toString(), QStringLiteral("DAC (usb.2)"));
    QVERIFY(pause->isEnabled());
    click(prefs, pause);
    QVERIFY(!pause->property("checked").toBool());
    QVERIFY(bridge->property("audioOutputId").toString().isEmpty());
    // Removing a pending device must not select the row that replaced it.
    QVERIFY(bridge->setProperty("audioDevices", QVariantList{dac}));
    QTRY_COMPARE(output->property("displayText").toString(), QStringLiteral("DAC (unavailable)"));
    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesApplyButton")));
    QTRY_COMPARE(bridge->property("audioOutputId").toString(), QStringLiteral("usb.2"));
    QVERIFY(!bridge->property("pauseOnOutputDisconnect").toBool());
    QQuickItem *help = visibleNamed(prefs, QStringLiteral("audioOutputHelp"));
    QVERIFY(help && help->property("text").toString().contains(QStringLiteral("unavailable")));
    QVERIFY(!dialog->property("modified").toBool());
    QVERIFY(QMetaObject::invokeMethod(output, "activated", Q_ARG(int, 2)));
    QVERIFY(dialog->property("modified").toBool());
    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesApplyButton")));
    QVERIFY(bridge->setProperty("audioDevices", QVariantList{other, dac}));
    QTRY_COMPARE(output->property("currentIndex").toInt(), 1);
    QVERIFY(help->property("text").toString().contains(QStringLiteral("desktop")));
    click(prefs, visibleNamed(prefs, QStringLiteral("preferencesDefaultsButton")));
    QTRY_COMPARE(output->property("currentIndex").toInt(), 0);
    QVERIFY(!pause->isEnabled() && pause->property("checked").toBool());
    QVERIFY(reject(dialog));
    QCOMPARE(bridge->property("audioOutputId").toString(), QStringLiteral("usb.2"));
    QVERIFY(!bridge->property("pauseOnOutputDisconnect").toBool());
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
    QVERIFY(secondBridge->setProperty("lastFmStatusText", status.mid(0, 25).join(QLatin1Char(' '))));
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
        {kPlaybackPage, {QStringLiteral("audioOutputComboBox"), QStringLiteral("pauseOnOutputDisconnectCheckBox"),
             QStringLiteral("replayGainModeComboBox"), QStringLiteral("replayGainHelp"),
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
    // No folder is selected at first, and the buttons that act on one wait
    // for it.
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
    QCOMPARE(list->property("currentIndex").toInt(), -1);
    QCOMPARE(buttonsEnabled(), QStringList{});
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
    QCOMPARE(buttonsEnabled(), folderButtons);

    // With nothing selected, the keyboard arriving with Shift+Tab selects
    // the first folder, and the buttons can act on it.
    list->setProperty("currentIndex", -1);
    QTRY_COMPARE(buttonsEnabled(), QStringList{});
    QQuickItem *add = visibleNamed(prefs, QStringLiteral("libraryRootAddButton"));
    QVERIFY(add != nullptr);
    add->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(add->hasActiveFocus());
    QTest::keyClick(prefs, Qt::Key_Backtab);
    QTRY_VERIFY(list->hasActiveFocus());
    QTRY_COMPARE(list->property("currentIndex").toInt(), 0);
    QCOMPARE(buttonsEnabled(), folderButtons);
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
    runInTurn({[&] { checkLibraryFoldersActOnTheSelectedFolderAtOnce(window); },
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

// Auto Number at KDE's default 10 pt and at 24 pt, in a window wide enough
// for its form.
void UiDialogsTest::compactDialogsHoldTheirText() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    checkAutoNumberIsOneFormInReadingOrder(main);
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
               [&] { checkLastFmPageShowsOnlyTheButtonsThatApply(window); },
               [&] { checkLastFmStatusCountsDroppedScrobbles(window); }});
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
    // The account line is a sentence in each state shown here.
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

// Recent Issues, a popup of rows over the main window.
void UiDialogsTest::recentIssuesLayOutTheirRows() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    checkRecentIssuesRowsSplitTheMessageAndOfferOneAction(window);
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
    checkRecentIssuesHeaderHoldsItsTitle(window);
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
    const KeepKirigamiDurations kirigamiDurations;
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
    runInTurn({[&] { checkEditTagsToolsMenuHoldsTheToolsAndCaseChanges(main); },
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

void UiDialogsTest::editTagsShowsTheNumbersAsTheirFilesHoldThem_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// A number tagged with its total, "7/12", beside a total of its own shows
// with that total once (it read "7/12/12"), and Track and Disc hold the pairs their
// files have as they load, "100/120" in a long audiobook, whole (sized for
// "00/00", the total was cut). A new total, committed or still being typed,
// shows at once, DemiBold as a changed number is, and whole in its column.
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

    // Track and Disc show a row's total after its number, "1/4", where it
    // has one, so the totals Save writes are checked in the rows as the
    // numbers are: the form showed "of 12", and the rows only the numbers.
    TagEditorController &editor = main.editor;
    QJsonObject album = QJsonDocument::fromJson(tagRowsOfAnAlbum(4)).object();
    QJsonArray albumRows = album.value(QStringLiteral("rows")).toArray();
    for (int i = 0; i < 3; ++i) {
        QJsonObject row = albumRows.at(i).toObject();
        row.insert(QStringLiteral("totalTracks"), QStringLiteral("04"));
        row.insert(QStringLiteral("discNo"), QStringLiteral("1"));
        row.insert(QStringLiteral("totalDiscs"), QStringLiteral("2"));
        albumRows.replace(i, row);
    }
    album.insert(QStringLiteral("rows"), albumRows);
    QVERIFY((tags = openTagEditor(main, QJsonDocument(album).toJson(QJsonDocument::Compact))) != nullptr);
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

    // A total committed to every row: each number with it, DemiBold, and
    // whole in its column.
    editor.selectAllRows();
    editor.applyBulkField(QStringLiteral("totalTracks"), QStringLiteral("12"));
    editor.applyBulkField(QStringLiteral("discNo"), QStringLiteral("2"));
    editor.applyBulkField(QStringLiteral("totalDiscs"), QStringLiteral("12"));
    editor.setCell(3, QStringLiteral("trackNo"), QStringLiteral("12"));
    QTRY_COMPARE(texts(QStringLiteral("trackNo")), (QStringList{QStringLiteral("1/12"), QStringLiteral("2/12"),
                                                               QStringLiteral("3/12"), QStringLiteral("12/12")}));
    QTRY_COMPARE(texts(QStringLiteral("discNo")), (QStringList{QStringLiteral("2/12"), QStringLiteral("2/12"),
                                                              QStringLiteral("2/12"), QStringLiteral("2/12")}));
    QVERIFY((table = visibleNamed(tags, QStringLiteral("tagEditorTable"))) != nullptr);
    QTRY_VERIFY(!layoutPendingUnder(table));
    for (int index = 0; index < 4; ++index) {
        for (const QString &key : {QStringLiteral("trackNo"), QStringLiteral("discNo")}) {
            QQuickItem *cell = rowCell(index, key);
            QCOMPARE(cell->property("font").value<QFont>().weight(), int(QFont::DemiBold));
            QVERIFY2(!cell->property("truncated").toBool(), qPrintable(describeItem(cell)));
            QVERIFY2(cell->property("contentWidth").toReal()
                         <= cell->width() - cell->property("leftPadding").toReal()
                                - cell->property("rightPadding").toReal() + 0.5,
                     qPrintable(describeItem(cell)));
        }
    }
    // The widest pair clears its row's mark ("10/12" met its dot).
    QQuickItem *widest = rowCell(3, QStringLiteral("trackNo"));
    QQuickItem *mark = itemNamed(tagEditorRowOf(widest), QStringLiteral("tagEditorRowModifiedMark"));
    QVERIFY(mark != nullptr && mark->isVisible());
    const qreal textLeft = sceneRect(widest).right() - widest->property("rightPadding").toReal()
        - widest->property("contentWidth").toReal();
    QVERIFY2(textLeft >= sceneRect(mark).right() - 0.5, qPrintable(describeItem(widest) + describeItem(mark)));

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

// An unfocused field used to scroll to the caret at the end of the value,
// cutting off its beginning on open, on a row change and after an edit.
void UiDialogsTest::editTagsShowsStartOfLongValues() {
    DialogsWindow main;
    QVERIFY(main.window != nullptr);
    const QString first = retitledBatch().at(0).second;
    const QString second = retitledBatch().at(1).second;
    QQuickWindow *tags = openTagEditor(main, tagRowsWith({
        {QStringLiteral("01.flac"), first, QString(), QString()},
        {QStringLiteral("02.flac"), second, QString(), QString()},
    }));
    QVERIFY(tags != nullptr);
    QQuickItem *title = visibleNamed(tags, QStringLiteral("tagEditorField_title"));
    QQuickItem *table = visibleNamed(tags, QStringLiteral("tagEditorTable"));
    QVERIFY(title != nullptr && table != nullptr);
    QTRY_VERIFY(table->hasActiveFocus() && !layoutPending(title));
    const auto start = [&] { return evaluate(title, QStringLiteral("positionToRectangle(0).x")).toReal(); };
    const auto checkStart = [&](const QString &value) {
        QVERIFY(!title->hasActiveFocus());
        QCOMPARE(title->property("text").toString(), value);
        QVERIFY(title->property("contentWidth").toReal() > title->width());
        QVERIFY2(start() >= 0, qPrintable(QString::number(start())));
        QQuickItem *preview = visibleNamed(tags, QStringLiteral("tagEditorPreview_title"));
        QVERIFY(preview != nullptr);
        QCOMPARE(preview->property("text").toString(), value);
        QVERIFY(preview->property("truncated").toBool());
        QCOMPARE(preview->property("elide").toInt(), int(Qt::ElideRight));
    };
    checkStart(first);
    QTest::keyClick(tags, Qt::Key_Down);
    checkStart(second);

    title->forceActiveFocus();
    QTest::keyClick(tags, Qt::Key_End);
    QTest::keyClick(tags, 'x');
    QVERIFY(start() < 0);
    QVERIFY(!visibleNamed(tags, QStringLiteral("tagEditorPreview_title")));
    QTest::keyClick(tags, Qt::Key_Tab);
    checkStart(second + QLatin1Char('x'));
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

void UiDialogsTest::editTagsFileNameWrapsBeforeItIsCut_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::addColumn<bool>("allWhole");
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000 << true;
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600 << true;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000 << false;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600 << true;
}

// A file name too long for its column wraps to a second line before it is
// cut, and its row grows by it as by a wrapped change: at 1000 px the
// batch's first name read "01 - Overture for Strings and a ..." beside a
// title that had made the row two lines tall. A name that fits keeps one
// line and its row's height; one still too long for three lines is cut at
// the end of its third, whole in its tooltip. At 24 pt a name takes a third
// line before it is cut: in a 1600 px window the retitled batch's first
// name read "01 - Overture for Strings / and a Distant Thunderst…", its
// ".flac" gone, beside a title that had made the row three lines tall.
void UiDialogsTest::editTagsFileNameWrapsBeforeItIsCut() {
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
    int mostLines = 0;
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
                QCOMPARE(lines, 3);
                QVERIFY2(name->property("truncated").toBool(), qPrintable(at));
                QCOMPARE(name->property("toolTipText").toString(), unbroken);
            } else if (lines == 1 && !retitled) {
                QVERIFY2(row->height() == rowHeight, qPrintable(at + describeItem(row)));
            } else if (retitled) {
                // Where the batch's names fit in three lines, each reads
                // whole; elsewhere, one is cut only at its third line's end.
                QVERIFY2(!name->property("truncated").toBool() || (!allWhole && lines == 3), qPrintable(at));
                mostLines = std::max(mostLines, lines);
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
    // At 24 pt, the name that was cut takes its third line.
    if (pointSize >= 24) {
        QCOMPARE(mostLines, 3);
    }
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


// Where the table scrolls down but not sideways, the vertical bar lies over
// the rows' right end: the text of the last column keeps clear of it, and
// the selection, hover and focus ring end at its lane, as in the library
// and the queue (the last column's text met the bar, and the selection ran
// under it).
void UiDialogsTest::checkEditTagsRowsLeaveTheDownBarItsLane(DialogsWindow &main) {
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
// header said a change was there; a changed track number stayed in the
// column's tertiary ink). A value being typed is DemiBold at once, before
// it is committed (it stayed regular until then), its row keeping its
// height as the value elides, and a DemiBold change still reads whole. A
// change of the total alone marks the track numbers of the rows it
// changes, and only those (it showed in no row).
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
    const auto cellAt = [&](int index, const QString &key) -> QQuickItem * {
        QQuickItem *row = rowAt(index);
        return row != nullptr ? itemNamed(row, QStringLiteral("tagEditorCell_") + key) : nullptr;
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
        QVERIFY2(cell->property("color").value<QColor>() == ink, qPrintable(at));
        if (key != QStringLiteral("title")) {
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

    // Typed into row 2's title, the value is DemiBold before it is
    // committed, on its one line in a row as tall as before, and row 3
    // stays regular.
    const qreal rowHeight = rowAt(2)->height();
    table->forceActiveFocus();
    main.editor.setSelectedRows({2});
    QQuickItem *field = visibleNamed(tags, QStringLiteral("tagEditorField_title"));
    QVERIFY(field != nullptr);
    field->forceActiveFocus();
    QTest::keyClick(tags, Qt::Key_End);
    for (const char c : QByteArray(" (Live at the Harbour Hall, Second Night, Encore)")) {
        QTest::keyClick(tags, c);
    }
    QTRY_COMPARE(cellAt(2, QStringLiteral("title"))->property("text").toString(),
                 QStringLiteral("Brief Signal (Live at the Harbour Hall, Second Night, Encore)"));
    QTRY_VERIFY(!layoutPendingUnder(table));
    QQuickItem *typed = cellAt(2, QStringLiteral("title"));
    QVERIFY2(weightOf(typed) == QFont::DemiBold, qPrintable(describeItem(typed)));
    QCOMPARE(typed->property("lineCount").toInt(), 1);
    QVERIFY2(typed->property("truncated").toBool(), qPrintable(describeItem(typed)));
    QCOMPARE(rowAt(2)->height(), rowHeight);
    QCOMPARE(weightOf(cellAt(3, QStringLiteral("title"))), QFont::Normal);
    // Typed back to the value it had, it is regular once more; changed
    // and committed, DemiBold in the kept values' ink.
    QTest::keyClick(tags, 'a', Qt::ControlModifier);
    for (const char c : QByteArray("Brief Signal")) {
        QTest::keyClick(tags, c);
    }
    QTRY_COMPARE(weightOf(cellAt(2, QStringLiteral("title"))), QFont::Normal);
    QCOMPARE(rowAt(2)->height(), rowHeight);
    QTest::keyClick(tags, Qt::Key_Space);
    QTest::keyClick(tags, 'x');
    QTRY_COMPARE(cellAt(2, QStringLiteral("title"))->property("text").toString(), QStringLiteral("Brief Signal x"));
    QTest::keyClick(tags, Qt::Key_Tab);
    QTRY_COMPARE(weightOf(cellAt(2, QStringLiteral("title"))), QFont::DemiBold);
    QCOMPARE(cellAt(2, QStringLiteral("title"))->property("color").value<QColor>(), ink);

    // The total alone, in row 2: its number as it was, with the new total,
    // marked, in the text's ink rather than the numbers' quieter one; row
    // 3's number stays regular.
    const QColor numberInk = cellAt(2, QStringLiteral("trackNo"))->property("color").value<QColor>();
    QVERIFY(numberInk != ink);
    main.editor.setCell(2, QStringLiteral("totalTracks"), QStringLiteral("12"));
    main.editor.notifyRowMutation();
    QTRY_COMPARE(weightOf(cellAt(2, QStringLiteral("trackNo"))), QFont::DemiBold);
    QCOMPARE(cellAt(2, QStringLiteral("trackNo"))->property("text").toString(), QStringLiteral("3/12"));
    QCOMPARE(cellAt(2, QStringLiteral("trackNo"))->property("color").value<QColor>(), ink);
    QCOMPARE(weightOf(cellAt(3, QStringLiteral("trackNo"))), QFont::Normal);

    // A revert gives the regular weight back.
    main.editor.revertField(QStringLiteral("title"));
    main.editor.revertField(QStringLiteral("totalTracks"));
    QTRY_COMPARE(weightOf(cellAt(0, QStringLiteral("title"))), QFont::Normal);
    QCOMPARE(weightOf(cellAt(2, QStringLiteral("title"))), QFont::Normal);
    QTRY_COMPARE(weightOf(cellAt(2, QStringLiteral("trackNo"))), QFont::Normal);
    QCOMPARE(cellAt(2, QStringLiteral("trackNo"))->property("color").value<QColor>(), numberInk);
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
    // The same lane where the table scrolls down only, at a long folder's
    // end and under Breeze's wider bar. The sideways scroll's last: it sets
    // the bar it keeps to Breeze's width.
    if (width == 1000) {
        runInTurn({[&] {
                       if (pointSize < 12) {
                           checkEditTagsRowsLeaveTheDownBarItsLane(main);
                       }
                   },
                   [&] {
                       if (pointSize < 12) {
                           checkEditTagsTitleMeetsTheEdgeUnderAWideScrollBar(main);
                       }
                   },
                   [&] { checkEditTagsRowsKeepTheirContentInsideAsTheTableScrolls(main, pointSize); }});
    }
}

// Scrolled sideways, a row keeps what it draws inside where it is cut: the
// last column's text, a long folder's elided name, ends a cell's padding
// short of the vertical bar's lane at the table's end (it ran 6 px into
// it); an edit's dot, scrolled to the view's edge, stays under the current
// row's ring (it was drawn over it); and a change whose text is behind the
// bar's lane doesn't grow its row before any of it is in view.
void UiDialogsTest::checkEditTagsRowsKeepTheirContentInsideAsTheTableScrolls(DialogsWindow &main, qreal pointSize) {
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
void UiDialogsTest::checkEditTagsTitleMeetsTheEdgeUnderAWideScrollBar(DialogsWindow &main) {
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
// buttons in KDE's order; their texts use one-character ellipses; and every
// modal dialog is a window of its own, with its title in KWin's title bar
// only.
void UiDialogsTest::dialogsShareOneLook() {
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    checkDialogsUseOneCharacterEllipsesAndNoTextGlyphs(window);
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY(openTheParentDialogs(main));
    runInTurn({[&] { checkDialogsPutTheirButtonsInKdesOrder(window); },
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

// The dialogs at 24 pt: About, Configure and Edit Tags whole.
void UiDialogsTest::dialogsHoldTheirContentsWithALargeFont() {
    const ScopedApplicationFont font(24);
    DialogsWindow main;
    QQuickWindow *window = main.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QCOMPARE(paletteOf(window)->property("basePointSize").toReal(), 24.0);
    checkDialogsHoldTheirContents(main);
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

void UiDialogsTest::dialogsScaleWithKdesFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The dialogs in KDE's default font, Noto Sans, at its default 10 pt and at
// 24 pt: Edit Tags' text whole in its fields and its Status column.
void UiDialogsTest::dialogsScaleWithKdesFont() {
    QFETCH(qreal, pointSize);
    const ScopedNotoSans font(pointSize);
    DialogsWindow main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkEditTagsNumberPairsShowMultipleValuesWhole(main, pointSize); },
               [&] { checkEditTagsStatusSaysWhatFailedWhole(main, pointSize); }});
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
    // Its tooltip, which the keyboard's focus shows in a window of its own,
    // leaves the keyboard where it goes next as it closes: a popup's window
    // handed the focus back to what had it as the popup showed.
    {
        QQuickItem *titleRevert = visibleNamed(tags, QStringLiteral("tagEditorRevert_title"));
        QVERIFY(titleRevert != nullptr);
        auto *tip = titleRevert->findChild<QObject *>(QStringLiteral("tagEditorRevertToolTip"));
        QVERIFY(tip != nullptr);
        tip->setProperty("delay", 0);
        QTRY_VERIFY(tip->property("opened").toBool());
        comment->forceActiveFocus();
        QTRY_VERIFY(!tip->property("visible").toBool());
        QVERIFY2(comment->hasActiveFocus(),
                 qPrintable(QStringLiteral("the tooltip took the keyboard to %1").arg(describe(tags->activeFocusItem()))));
        QTest::keyClick(tags, Qt::Key_Tab);
        QCOMPARE(focusedName(tags), QStringLiteral("tagEditorRevert_title"));
    }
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
        {true, true, false, "notLoaded", "/c/ferrous", false,
         "Quit Anyway loses unsaved settings and queue changes.",
         "Ferrous kept the files it couldn’t load at startup. Fix the problem shown in Details "
         "and restart Ferrous, or move those files aside and retry saving in this folder:"},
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
        // Read out as it is, without the characters that only shape its
        // lines.
        QCOMPARE(QAccessible::queryAccessibleInterface(line)->text(QAccessible::Name), errors.at(i));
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
