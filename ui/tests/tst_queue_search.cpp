// SPDX-License-Identifier: GPL-3.0-or-later

// Find in Queue (#814): the results model, a view of the queue's rows that
// follows them through the queue's edits, and the palette's rows and keys:
// Enter plays the row found without replacing the queue, Shift+Enter or
// Ctrl+Enter marks it to play next, Alt+Enter shows it in the queue, and
// Esc closes.

#include <QApplication>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <numeric>

#include "Localization.h"
#include "QueueRows.h"
#include "QueueSearchResultsModel.h"
#include "TestMessages.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"

namespace {

QueueRowData queueRow(const QString &title, const QString &path, const QString &artist = QString()) {
    QueueRowData row;
    row.title = title;
    row.artist = artist;
    row.album = QStringLiteral("Fixture Album");
    row.path = path;
    row.lengthText = QStringLiteral("3:21");
    return row;
}

// A queue of `titles`, each in a file of its own, but "Beta" twice in one.
QVector<QueueRowData> queueOf(const QStringList &titles) {
    QVector<QueueRowData> rows;
    for (const QString &title : titles) {
        rows.push_back(queueRow(title, QStringLiteral("/fixture/%1.flac").arg(title.toLower())));
    }
    return rows;
}

QVector<int> queueRowsOf(const QueueSearchResultsModel &model) {
    QVector<int> rows;
    for (int i = 0; i < model.rowCount(); ++i) {
        rows.push_back(model.index(i, 0).data(QueueSearchResultsModel::QueueRowRole).toInt());
    }
    return rows;
}

QStringList titlesOf(const QueueSearchResultsModel &model) {
    QStringList titles;
    for (int i = 0; i < model.rowCount(); ++i) {
        titles.push_back(model.index(i, 0).data(QueueSearchResultsModel::TitleRole).toString());
    }
    return titles;
}

QString formatErrors(const QList<QQmlError> &errors) {
    QStringList lines;
    for (const QQmlError &error : errors) {
        lines << error.toString();
    }
    return lines.join(QLatin1Char('\n'));
}

// A window with a transport band, the palette, and a fake bridge over the
// test's own queue and results models.
const char *kHarnessQml = R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import "components" as Components
import "dialogs" as Dialogs

ApplicationWindow {
    id: window
    width: 1400
    height: 900
    visible: true
    property alias bridge: bridge
    property alias dialog: dialog
    property var shown: []
    property var properties: []
    property int queueFocused: 0
    QtObject {
        id: bridge
        property var queueSearchModel: searchModel
        property bool queueSearchBusy: false
        property string queueSearchResultsQuery: ""
        property int queueLength: queueModel.rowCount()
        property int playingQueueIndex: -1
        property int playNextCount: 0
        property string playbackState: "Stopped"
        property var queries: []
        property var commands: []
        // As the bridge's: clearing the query leaves results of none.
        function setQueueSearchQuery(query) {
            queries = queries.concat([query])
            if (query.trim().length === 0) queueSearchResultsQuery = ""
        }
        function jumpToQueueRow(row) { commands = commands.concat(["jump to " + row]) }
        function togglePlayNext(rows) { commands = commands.concat(["play next " + rows.join(",")]) }
        function queuePathAt(row) { return "/fixture/queue/" + row + ".flac" }
    }
    Components.UiPalette {
        id: tokens
        windowRoot: window
    }
    Rectangle {
        id: transport
        width: parent.width
        height: 48
    }
    Dialogs.QueueSearchDialog {
        id: dialog
        uiBridge: bridge
        uiPalette: tokens
        windowRoot: window
        anchorItem: transport
        showQueueRow: function(row) { window.shown = window.shown.concat([row]) }
        focusQueue: function() { window.queueFocused += 1 }
        openProperties: function(request) { window.properties = window.properties.concat([request]) }
        snappyScrollFlickDeceleration: 18000
        snappyScrollMaxFlickVelocity: 1400
    }
}
)QML";

void visit(QQuickItem *item, const std::function<void(QQuickItem *)> &function) {
    function(item);
    for (QQuickItem *child : item->childItems()) {
        visit(child, function);
    }
}

QList<QQuickItem *> visibleNamed(QQuickItem *root, const QString &name) {
    QList<QQuickItem *> items;
    visit(root, [&](QQuickItem *item) {
        if (item->objectName() == name && item->isVisible()) {
            items << item;
        }
    });
    return items;
}

struct Harness {
    QueueRowsModel queue;
    QueueSearchResultsModel results{&queue};
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QQuickWindow *window = nullptr;
    QObject *bridge = nullptr;
    QObject *dialog = nullptr;

    bool load(QString *errorText) {
        engine.rootContext()->setContextProperty(QStringLiteral("searchModel"), &results);
        engine.rootContext()->setContextProperty(QStringLiteral("queueModel"), &queue);
        QQmlComponent component(&engine);
        component.setData(kHarnessQml,
                          QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/QueueSearchHarness.qml")));
        root.reset(component.create());
        if (!root) {
            *errorText = formatErrors(component.errors());
            return false;
        }
        window = qobject_cast<QQuickWindow *>(root.get());
        bridge = root->property("bridge").value<QObject *>();
        dialog = root->property("dialog").value<QObject *>();
        if (window == nullptr || bridge == nullptr || dialog == nullptr || !QTest::qWaitForWindowExposed(window)) {
            *errorText = QStringLiteral("the harness did not show");
            return false;
        }
        window->requestActivate();
        if (!QTest::qWaitForWindowActive(window)) {
            *errorText = QStringLiteral("the harness did not become active");
            return false;
        }
        dialog->setProperty("fadeDuration", 0);
        return true;
    }

    QQuickItem *item(const QString &name) const {
        const auto items = visibleNamed(window->contentItem(), name);
        return items.isEmpty() ? nullptr : items.first();
    }
    // Also while the palette is closed.
    QQuickItem *field() const { return dialog->findChild<QQuickItem *>(QStringLiteral("queueSearchQueryField")); }
    QList<QQuickItem *> rows() const {
        QList<QQuickItem *> rows = visibleNamed(window->contentItem(),
                                                 QStringLiteral("queueSearchResultRow"));
        std::sort(rows.begin(), rows.end(), [](QQuickItem *a, QQuickItem *b) {
            return a->property("index").toInt() < b->property("index").toInt();
        });
        return rows;
    }

    bool open() {
        QMetaObject::invokeMethod(dialog, "openPalette");
        return QTest::qWaitFor([this] { return dialog->property("opened").toBool(); }) && field() != nullptr
            && field()->hasActiveFocus();
    }
    // Types `query`, and shows `found` as its results, `best` the best
    // match of them, as the bridge does once its search ends.
    void search(const QString &query, const QVector<int> &found, int best = -1) {
        bridge->setProperty("queueSearchBusy", true);
        field()->setProperty("text", query);
        results.setRows(found, best);
        bridge->setProperty("queueSearchResultsQuery", query.simplified());
        bridge->setProperty("queueSearchBusy", false);
    }
    QStringList strings(const char *name) const { return bridge->property(name).toStringList(); }
    QString takeCommands() {
        const QString taken = strings("commands").join(QStringLiteral("; "));
        bridge->setProperty("commands", QStringList());
        return taken;
    }
    int selected() const { return dialog->property("selectedIndex").toInt(); }
    QStringList hints() const {
        QStringList pairs;
        for (QQuickItem *hint : visibleNamed(window->contentItem(), QStringLiteral("queueSearchKeyHint"))) {
            pairs << hint->property("keyText").toString() + QLatin1Char(' ') + hint->property("actionText").toString();
        }
        return pairs;
    }
};

QRectF sceneRect(QQuickItem *item) {
    return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
}

QString textOf(QQuickItem *row, const QString &name) {
    const auto items = visibleNamed(row, name);
    return items.isEmpty() ? QString() : items.first()->property("text").toString();
}

} // namespace

class QueueSearchTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void resultsFollowTheirRowsThroughTheQueuesEdits();
    void resultsShowTheirRowsDetailsAndMarks();
    void paletteSearchesOnlyWhileOpenAndShowsRowsInQueueOrder();
    void enterPlaysTheRowFoundAndCloses();
    void ctrlEnterMarksTheRowToPlayNextAndStaysOpen();
    void shiftEnterMarksTheRowToPlayNextAsInTheLibrary();
    void altEnterShowsTheRowInTheQueue();
    void keysPressedDuringASearchActOnItsResults();
    void thePlayingRowIsMarkedNotOtherRowsOfItsFile();
    void theSelectionStaysOnItsRowThroughTheQueuesEdits();
    void rowsReadAsTheQueuesWithTheMarkInFront();
    void contextShowsWhyARowWasFoundAsGlobalSearchDoes();
    void propertiesShowsTheFoundRowsTrack();
    void nextLaneOpensOnlyWithTheQueuesMarks_data();
    void nextLaneOpensOnlyWithTheQueuesMarks();
    void columnsShareTheirRoomByContent_data();
    void columnsShareTheirRoomByContent();
};

void QueueSearchTest::initTestCase() {
    startCapturingMessages();
    QVERIFY2(!QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                     QStringLiteral("icons/breeze/index.theme"))
                  .isEmpty(),
             "The Breeze icon theme is missing: install breeze-icon-theme (docs/INSTALL.md)");
}

void QueueSearchTest::cleanup() {
    const QStringList list = takeCapturedMessages();
    QVERIFY2(list.isEmpty(), qPrintable(list.join(QLatin1Char('\n'))));
}

void QueueSearchTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

// A result keeps to its row: rows put before it move it down, a removal
// before it moves it up, a move takes it along and keeps the results in
// queue order, and a result whose row is removed leaves them. Rows the
// queue gains are no results until a search finds them, and a whole new
// queue leaves none.
void QueueSearchTest::resultsFollowTheirRowsThroughTheQueuesEdits() {
    QueueRowsModel queue;
    queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma"),
                           QStringLiteral("Delta"), QStringLiteral("Epsilon")}));
    QueueSearchResultsModel results(&queue);
    QSignalSpy count(&results, &QueueSearchResultsModel::countChanged);
    // Rows the queue does not have are left out.
    results.setRows({1, 3, 9});
    QCOMPARE(queueRowsOf(results), (QVector<int>{1, 3}));
    QCOMPARE(count.count(), 1);
    QCOMPARE(results.indexOfQueueRow(3), 1);
    QCOMPARE(results.indexOfQueueRow(2), -1);
    QCOMPARE(results.queueRowAt(5), -1);

    QSignalSpy changed(&results, &QAbstractItemModel::dataChanged);
    queue.insertRowsAt(0, {queueRow(QStringLiteral("New"), QStringLiteral("/fixture/new.flac"))});
    QCOMPARE(queueRowsOf(results), (QVector<int>{2, 4}));
    QCOMPARE(titlesOf(results), (QStringList{QStringLiteral("Beta"), QStringLiteral("Delta")}));
    QCOMPARE(changed.count(), 1);

    // Delta moves to the top, before Beta: the results follow the queue.
    QSignalSpy moves(&results, &QAbstractItemModel::rowsMoved);
    QVERIFY(queue.moveRow(4, 0));
    QCOMPARE(moves.count(), 1);
    // Delta's result, the second, goes before the first.
    QCOMPARE(moves[0][1].toInt(), 1);
    QCOMPARE(moves[0][2].toInt(), 1);
    QCOMPARE(moves[0][4].toInt(), 0);
    QCOMPARE(queueRowsOf(results), (QVector<int>{0, 3}));
    QCOMPARE(titlesOf(results), (QStringList{QStringLiteral("Delta"), QStringLiteral("Beta")}));
    // A move that keeps their order changes only their places.
    QVERIFY(queue.moveRows(1, 2, 4));
    QCOMPARE(moves.count(), 1);
    QCOMPARE(titlesOf(results), (QStringList{QStringLiteral("Delta"), QStringLiteral("Beta")}));
    QCOMPARE(queueRowsOf(results), (QVector<int>{0, 1}));

    // Beta's row goes: it leaves the results, and nothing takes its place.
    QSignalSpy removed(&results, &QAbstractItemModel::rowsRemoved);
    QVERIFY(queue.removeRowsAt(1, 1));
    QCOMPARE(removed.count(), 1);
    QCOMPARE(titlesOf(results), (QStringList{QStringLiteral("Delta")}));
    QCOMPARE(count.count(), 2);

    queue.setRows(queueOf({QStringLiteral("Other")}));
    QCOMPARE(results.rowCount(), 0);
    QCOMPARE(count.count(), 3);
}

void QueueSearchTest::resultsShowTheirRowsDetailsAndMarks() {
    QueueRowsModel queue;
    auto rows = queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta")});
    rows[1].artist = QStringLiteral("Fixture Artist");
    rows[1].coverPath = QStringLiteral("/fixture/cover.png");
    rows[1].coverStamp = 7;
    queue.setRows(rows);
    QueueSearchResultsModel results(&queue);
    results.setRows({1});
    const QVariantMap data = results.rowDataAt(0);
    QCOMPARE(data.value(QStringLiteral("title")).toString(), QStringLiteral("Beta"));
    QCOMPARE(data.value(QStringLiteral("artist")).toString(), QStringLiteral("Fixture Artist"));
    QCOMPARE(data.value(QStringLiteral("lengthText")).toString(), QStringLiteral("3:21"));
    QCOMPARE(data.value(QStringLiteral("queueRow")).toInt(), 1);
    QCOMPARE(data.value(QStringLiteral("playNext")).toInt(), 0);
    // Through the image provider, which reads the cover off the GUI thread.
    QVERIFY(data.value(QStringLiteral("coverUrl")).toString().startsWith(QStringLiteral("image://")));
    QVERIFY(results.rowDataAt(1).isEmpty());

    // A mark tells the result of its row.
    QSignalSpy changed(&results, &QAbstractItemModel::dataChanged);
    queue.setPlayNext({1});
    QCOMPARE(changed.count(), 1);
    QCOMPARE(changed[0][2].value<QList<int>>(), QList<int>{QueueSearchResultsModel::PlayNextRole});
    QCOMPARE(results.rowDataAt(0).value(QStringLiteral("playNext")).toInt(), 1);
    // A mark of another row, after its own, tells it nothing.
    queue.setPlayNext({1, 0});
    QCOMPARE(changed.count(), 1);
    // A change of its row's details does.
    QueueRowData renamed = rows[1];
    renamed.title = QStringLiteral("Beta (Live)");
    QVERIFY(queue.updateRow(1, renamed));
    QCOMPARE(changed.count(), 2);
    QCOMPARE(titlesOf(results), (QStringList{QStringLiteral("Beta (Live)")}));

    // Its matches, as global search cuts them.
    const QVariantList segments = results.highlightSegments(QStringLiteral("Night Café"), QStringLiteral("cafe"));
    QCOMPARE(segments.size(), 2);
    QCOMPARE(segments[1].toMap().value(QStringLiteral("text")).toString(), QStringLiteral("Café"));
    QVERIFY(segments[1].toMap().value(QStringLiteral("match")).toBool());
}

// The palette asks the bridge for its query only while open, and for none
// once closed. Its rows are the queue rows found, in queue order, each with
// its place in the queue, the first selected; with none, it says so.
void QueueSearchTest::paletteSearchesOnlyWhileOpenAndShowsRowsInQueueOrder() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma"),
                                   QStringLiteral("Beta Two"), QStringLiteral("Delta")}));
    QVERIFY(harness.open());
    QCOMPARE(harness.strings("queries"), QStringList{QString()});
    QCOMPARE(harness.dialog->property("title").toString(), QStringLiteral("Find in Queue"));
    QCOMPARE(harness.hints(), QStringList{QStringLiteral("Esc Close")});

    harness.search(QStringLiteral("beta"), {1, 3});
    QCOMPARE(harness.strings("queries").last(), QStringLiteral("beta"));
    QTRY_COMPARE(harness.rows().size(), 2);
    const auto rows = harness.rows();
    QCOMPARE(textOf(rows[0], QStringLiteral("queueSearchResultPlace")), QStringLiteral("2"));
    QCOMPARE(textOf(rows[1], QStringLiteral("queueSearchResultPlace")), QStringLiteral("4"));
    QCOMPARE(harness.selected(), 0);
    QCOMPARE(harness.hints(), (QStringList{QStringLiteral("Enter Play"), QStringLiteral("Shift+Enter Play Next"),
                                           QStringLiteral("Alt+Enter Show in Queue"), QStringLiteral("Esc Close")}));
    // Matches in the title are semibold.
    bool semibold = false;
    for (QQuickItem *run : visibleNamed(rows[0], QStringLiteral("queueSearchResultTitle"))) {
        if (run->property("text").toString() == QStringLiteral("Beta")) {
            semibold = run->property("font").value<QFont>().weight() == QFont::DemiBold;
        }
    }
    QVERIFY(semibold);

    harness.search(QStringLiteral("nothing"), {});
    QTRY_VERIFY(harness.item(QStringLiteral("queueSearchNoResults")) != nullptr);
    QCOMPARE(textOf(harness.item(QStringLiteral("queueSearchNoResults")), QStringLiteral("queueSearchNoResultsTitle")),
             QStringLiteral("No matches for “nothing” in the queue"));
    // Typing on keeps the message, and the palette's height, while the new
    // query's search runs; it names the new query once its results arrive
    // (#1039).
    const qreal noResultsHeight = harness.dialog->property("height").toReal();
    harness.bridge->setProperty("queueSearchBusy", true);
    harness.field()->setProperty("text", QStringLiteral("nothingx"));
    QVERIFY(harness.item(QStringLiteral("queueSearchNoResults")) != nullptr);
    QCOMPARE(textOf(harness.item(QStringLiteral("queueSearchNoResults")), QStringLiteral("queueSearchNoResultsTitle")),
             QStringLiteral("No matches for “nothing” in the queue"));
    QCOMPARE(harness.dialog->property("height").toReal(), noResultsHeight);
    harness.search(QStringLiteral("nothingx"), {});
    QCOMPARE(textOf(harness.item(QStringLiteral("queueSearchNoResults")), QStringLiteral("queueSearchNoResultsTitle")),
             QStringLiteral("No matches for “nothingx” in the queue"));
    QCOMPARE(harness.dialog->property("height").toReal(), noResultsHeight);
    // Clear empties the field and leaves it the keys.
    QQuickItem *clear = harness.item(QStringLiteral("queueSearchClearButton"));
    QVERIFY(clear != nullptr);
    QTest::mouseClick(harness.window, Qt::LeftButton, {}, sceneRect(clear).center().toPoint());
    QCOMPARE(harness.field()->property("text").toString(), QString());
    QCOMPARE(harness.strings("queries").last(), QString());
    QVERIFY(harness.field()->hasActiveFocus());
    QTRY_VERIFY(harness.item(QStringLiteral("queueSearchClearButton")) == nullptr);

    // Closing ends the search: an empty query after "beta".
    harness.search(QStringLiteral("beta"), {1, 3});
    QCOMPARE(harness.strings("queries").last(), QStringLiteral("beta"));
    QTest::keyClick(harness.window, Qt::Key_Escape);
    QTRY_VERIFY(!harness.dialog->property("visible").toBool());
    QCOMPARE(harness.strings("queries").last(), QString());
    // Typing while closed searches nothing.
    harness.field()->setProperty("text", QStringLiteral("gamma"));
    QCOMPARE(harness.strings("queries").last(), QString());
    // A press on the dim closes it too.
    QVERIFY(harness.open());
    QTest::mouseClick(harness.window, Qt::LeftButton, {}, QPoint(8, harness.window->height() - 8));
    QTRY_VERIFY(!harness.dialog->property("visible").toBool());
    QVERIFY(harness.takeCommands().isEmpty());
}

void QueueSearchTest::enterPlaysTheRowFoundAndCloses() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma"),
                                   QStringLiteral("Beta Two")}));
    QVERIFY(harness.open());
    harness.search(QStringLiteral("beta"), {1, 3});
    QTRY_COMPARE(harness.rows().size(), 2);
    QTest::keyClick(harness.window, Qt::Key_Down);
    QCOMPARE(harness.selected(), 1);
    // Down from the last wraps to the first, and Up back.
    QTest::keyClick(harness.window, Qt::Key_Down);
    QCOMPARE(harness.selected(), 0);
    QTest::keyClick(harness.window, Qt::Key_Up);
    QCOMPARE(harness.selected(), 1);
    QTest::keyClick(harness.window, Qt::Key_Return);
    QCOMPARE(harness.takeCommands(), QStringLiteral("jump to 3"));
    QTRY_VERIFY(!harness.dialog->property("visible").toBool());
    // The queue's selection is not the palette's to change.
    QVERIFY(harness.root->property("shown").toList().isEmpty());

    // Once a row moved, Enter plays it where it is now.
    QVERIFY(harness.open());
    harness.search(QStringLiteral("gamma"), {2});
    QTRY_COMPARE(harness.rows().size(), 1);
    harness.queue.insertRowsAt(0, {queueRow(QStringLiteral("First"), QStringLiteral("/fixture/first.flac"))});
    QTRY_COMPARE(textOf(harness.rows().value(0), QStringLiteral("queueSearchResultPlace")), QStringLiteral("4"));
    QTest::keyClick(harness.window, Qt::Key_Enter);
    QCOMPARE(harness.takeCommands(), QStringLiteral("jump to 3"));

    // The best match is selected and scrolled into view, the rows staying
    // in queue order, and Enter plays it (#1040): an album named for its
    // last track finds every track.
    QStringList album;
    for (int track = 1; track < 40; ++track) {
        album << QStringLiteral("Part %1").arg(track);
    }
    album << QStringLiteral("Apnea");
    harness.queue.setRows(queueOf(album));
    QVector<int> everyRow(album.size());
    std::iota(everyRow.begin(), everyRow.end(), 0);
    QVERIFY(harness.open());
    harness.search(QStringLiteral("apnea"), everyRow, 39);
    QCOMPARE(harness.selected(), 39);
    QQuickItem *view = harness.item(QStringLiteral("queueSearchResultsView"));
    QVERIFY(view != nullptr);
    const auto shownBest = [&harness, view]() {
        for (QQuickItem *row : harness.rows()) {
            if (row->property("index").toInt() == 39) {
                return sceneRect(view).contains(sceneRect(row));
            }
        }
        return false;
    };
    QTRY_VERIFY(shownBest());
    QVector<int> places;
    for (QQuickItem *row : harness.rows()) {
        places << textOf(row, QStringLiteral("queueSearchResultPlace")).toInt();
    }
    QVERIFY(places.size() > 1);
    QVERIFY(std::is_sorted(places.cbegin(), places.cend()));
    QCOMPARE(places.last(), 40);
    // A selection moved by hand stays through the same query's next
    // results, as the queue's edits bring them.
    QTest::keyClick(harness.window, Qt::Key_Up);
    QCOMPARE(harness.selected(), 38);
    harness.search(QStringLiteral("apnea"), everyRow, 39);
    QCOMPARE(harness.selected(), 38);
    // A new query's results select their own best.
    harness.search(QStringLiteral("part 1"), {0, 9, 10}, 0);
    QCOMPARE(harness.selected(), 0);
    harness.search(QStringLiteral("apnea"), everyRow, 39);
    QCOMPARE(harness.selected(), 39);
    QTRY_VERIFY(shownBest());
    QTest::keyClick(harness.window, Qt::Key_Return);
    QCOMPARE(harness.takeCommands(), QStringLiteral("jump to 39"));
}

void QueueSearchTest::ctrlEnterMarksTheRowToPlayNextAndStaysOpen() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma")}));
    QVERIFY(harness.open());
    harness.search(QStringLiteral("a"), {0, 1, 2});
    QTRY_COMPARE(harness.rows().size(), 3);
    QTest::keyClick(harness.window, Qt::Key_Down);
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(harness.takeCommands(), QStringLiteral("play next 1"));
    QVERIFY(harness.dialog->property("visible").toBool());

    // The mark shows on the row, and Ctrl+Enter then unmarks it.
    harness.queue.setPlayNext({1});
    QTRY_COMPARE(textOf(harness.rows().value(1), QStringLiteral("queueSearchResultPlayNext")), QStringLiteral("1"));
    QCOMPARE(harness.rows().value(1)->property("playNextText").toString(), QStringLiteral("plays next, number 1"));
    QTRY_VERIFY(harness.hints().contains(QStringLiteral("Shift+Enter Remove from Play Next")));
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(harness.takeCommands(), QStringLiteral("play next 1"));
    // The keypad's Enter too.
    QTest::keyClick(harness.window, Qt::Key_Enter, Qt::ControlModifier | Qt::KeypadModifier);
    QCOMPARE(harness.takeCommands(), QStringLiteral("play next 1"));
    QVERIFY(harness.dialog->property("visible").toBool());
}

// Shift+Enter is Play Next's key, as in the library and global search
// (#829): it marks the row, or unmarks it, as Ctrl+Enter does, and the
// hints name it. Shift with Meta does nothing rather than play the row.
void QueueSearchTest::shiftEnterMarksTheRowToPlayNextAsInTheLibrary() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma")}));
    QVERIFY(harness.open());
    harness.search(QStringLiteral("a"), {0, 1, 2});
    QTRY_COMPARE(harness.rows().size(), 3);
    QTest::keyClick(harness.window, Qt::Key_Down);
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(harness.takeCommands(), QStringLiteral("play next 1"));
    QVERIFY(harness.dialog->property("visible").toBool());

    // Marked, the hints offer to unmark it, and Shift+Enter does.
    harness.queue.setPlayNext({1});
    QTRY_VERIFY(harness.hints().contains(QStringLiteral("Shift+Enter Remove from Play Next")));
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(harness.takeCommands(), QStringLiteral("play next 1"));
    // The keypad's Enter too.
    QTest::keyClick(harness.window, Qt::Key_Enter, Qt::ShiftModifier | Qt::KeypadModifier);
    QCOMPARE(harness.takeCommands(), QStringLiteral("play next 1"));
    // Shift with Meta neither marks nor plays the row.
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ShiftModifier | Qt::MetaModifier);
    QTest::keyClick(harness.window, Qt::Key_Enter, Qt::ShiftModifier | Qt::MetaModifier | Qt::KeypadModifier);
    QVERIFY(harness.takeCommands().isEmpty());
    QVERIFY(harness.dialog->property("visible").toBool());

    // The menu's Play Next and the help name Shift+Enter, not Ctrl+Enter.
    QObject *playNextItem = harness.dialog->findChild<QObject *>(QStringLiteral("queueSearchPlayNextItem"));
    QVERIFY(playNextItem != nullptr);
    QCOMPARE(playNextItem->property("keyHint").toString(), QStringLiteral("Shift+Enter"));
    QCOMPARE(playNextItem->property("text").toString(), QStringLiteral("Remove from Play Next"));
    // In the queue's words and glyphs: unmarking in the feature's name
    // ("Don’t Play Next" read as a promise the queue's order could break),
    // with the glyph for "none", and marking with "add next", not the
    // forward chevron.
    QCOMPARE(QQmlProperty::read(playNextItem, QStringLiteral("icon.name")).toString(), QStringLiteral("dialog-cancel"));
    harness.queue.setPlayNext({});
    QTRY_COMPARE(playNextItem->property("text").toString(), QStringLiteral("Play Next"));
    QCOMPARE(QQmlProperty::read(playNextItem, QStringLiteral("icon.name")).toString(),
             QStringLiteral("media-playlist-append-next"));
    const QString help = harness.dialog->property("helpText").toString();
    QVERIFY2(help.contains(QStringLiteral("Shift+Enter: play next")), qPrintable(help));
    QVERIFY2(!help.contains(QStringLiteral("Ctrl+Enter")), qPrintable(help));
}

void QueueSearchTest::altEnterShowsTheRowInTheQueue() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma")}));
    QVERIFY(harness.open());
    harness.search(QStringLiteral("gamma"), {2});
    QTRY_COMPARE(harness.rows().size(), 1);
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::AltModifier);
    QCOMPARE(harness.root->property("shown").toList(), QVariantList{2});
    QTRY_VERIFY(!harness.dialog->property("visible").toBool());
    // The queue has the keyboard once the palette has closed.
    QTRY_COMPARE(harness.root->property("queueFocused").toInt(), 1);
    QVERIFY(harness.takeCommands().isEmpty());

    // Escape closes without showing anything.
    QVERIFY(harness.open());
    QTest::keyClick(harness.window, Qt::Key_Escape);
    QTRY_VERIFY(!harness.dialog->property("visible").toBool());
    QCOMPARE(harness.root->property("shown").toList(), QVariantList{2});
    QCOMPARE(harness.root->property("queueFocused").toInt(), 1);
}

// Enter pressed while the search for the query as typed runs plays the
// first row it finds, never a row of the older query's results (#723), and
// Shift+Enter marks that row to play next (#829).
void QueueSearchTest::keysPressedDuringASearchActOnItsResults() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma")}));
    QVERIFY(harness.open());
    harness.search(QStringLiteral("alpha"), {0});
    QTRY_COMPARE(harness.rows().size(), 1);
    harness.bridge->setProperty("queueSearchBusy", true);
    harness.field()->setProperty("text", QStringLiteral("gamma"));
    QTest::keyClick(harness.window, Qt::Key_Return);
    QVERIFY(harness.takeCommands().isEmpty());
    harness.results.setRows({2});
    harness.bridge->setProperty("queueSearchBusy", false);
    QCOMPARE(harness.takeCommands(), QStringLiteral("jump to 2"));
    QTRY_VERIFY(!harness.dialog->property("visible").toBool());

    // Shift+Enter waits for the results as Ctrl+Enter does, marks the row
    // they find, and leaves the palette open.
    QVERIFY(harness.open());
    harness.bridge->setProperty("queueSearchBusy", true);
    harness.field()->setProperty("text", QStringLiteral("beta"));
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ShiftModifier);
    QVERIFY(harness.takeCommands().isEmpty());
    harness.results.setRows({1});
    harness.bridge->setProperty("queueSearchBusy", false);
    QCOMPARE(harness.takeCommands(), QStringLiteral("play next 1"));
    QVERIFY(harness.dialog->property("visible").toBool());
    // Shift with Meta holds nothing for the results.
    harness.bridge->setProperty("queueSearchBusy", true);
    harness.field()->setProperty("text", QStringLiteral("gamma"));
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ShiftModifier | Qt::MetaModifier);
    harness.results.setRows({2});
    harness.bridge->setProperty("queueSearchBusy", false);
    QVERIFY(harness.takeCommands().isEmpty());
    QTest::keyClick(harness.window, Qt::Key_Escape);
    QTRY_VERIFY(!harness.dialog->property("visible").toBool());

    // Editing the query drops the held key.
    QVERIFY(harness.open());
    harness.bridge->setProperty("queueSearchBusy", true);
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ControlModifier);
    harness.field()->setProperty("text", QStringLiteral("beta"));
    harness.results.setRows({1});
    harness.bridge->setProperty("queueSearchBusy", false);
    QVERIFY(harness.takeCommands().isEmpty());
}

// The playing track's row shows the play glyph, not another row of its
// file, and keeps it as the queue changes around it.
void QueueSearchTest::thePlayingRowIsMarkedNotOtherRowsOfItsFile() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    auto rows = queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma")});
    rows.push_back(rows[1]);
    harness.queue.setRows(rows);
    harness.bridge->setProperty("playingQueueIndex", 3);
    harness.bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QVERIFY(harness.open());
    harness.search(QStringLiteral("beta"), {1, 3});
    QTRY_COMPARE(harness.rows().size(), 2);
    const auto nowIn = [&harness](int index) {
        return !visibleNamed(harness.rows().value(index), QStringLiteral("queueSearchNowGlyph")).isEmpty();
    };
    QTRY_VERIFY(nowIn(1));
    QVERIFY(!nowIn(0));
    // Stopped, no row is now.
    harness.bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_VERIFY(!nowIn(1));
}

// Two results of one file swap places: the selection stays on its row,
// and a menu open on a result whose row goes is closed, so it acts on no
// other row.
void QueueSearchTest::theSelectionStaysOnItsRowThroughTheQueuesEdits() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    auto rows = queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma")});
    rows.insert(2, rows[1]);
    harness.queue.setRows(rows);
    QVERIFY(harness.open());
    harness.search(QStringLiteral("beta"), {1, 2});
    QTRY_COMPARE(harness.rows().size(), 2);
    QTest::keyClick(harness.window, Qt::Key_Down);
    QCOMPARE(harness.selected(), 1);
    // The selected row 2 moves up above row 1.
    QVERIFY(harness.queue.moveRow(2, 1));
    QCOMPARE(harness.selected(), 0);
    QCOMPARE(harness.results.queueRowAt(0), 1);
    QTest::keyClick(harness.window, Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(harness.takeCommands(), QStringLiteral("play next 1"));
    // A move that keeps the results' order keeps the selection.
    QVERIFY(harness.queue.moveRow(3, 0));
    QCOMPARE(harness.selected(), 0);
    QCOMPARE(harness.results.queueRowAt(0), 2);

    QObject *menu = harness.dialog->findChild<QObject *>(QStringLiteral("queueSearchResultMenu"));
    QVERIFY(menu != nullptr);
    QTest::keyClick(harness.window, Qt::Key_Menu);
    QTRY_VERIFY(menu->property("visible").toBool());
    QVERIFY(harness.queue.removeRowsAt(2, 1));
    QTRY_VERIFY(!menu->property("visible").toBool());
    QCOMPARE(harness.results.rowCount(), 1);
    QCOMPARE(harness.selected(), 0);
    QVERIFY(harness.takeCommands().isEmpty());
}

// A row reads as the queue's does, from the front: the place among the
// rows marked to play next, in a lane every row keeps, then the place in
// the queue, the cover and the title. The mark is the queue's, with its
// tooltip, and marking a row moves nothing in it. (It sat at the row's far
// end, beside the length, where a bare number read as part of it.)
void QueueSearchTest::rowsReadAsTheQueuesWithTheMarkInFront() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma")}));
    QVERIFY(harness.open());
    harness.search(QStringLiteral("a"), {0, 1, 2});
    QTRY_COMPARE(harness.rows().size(), 3);
    QQuickItem *row = harness.rows().value(1);
    const auto rectOf = [row](const QString &name) {
        const auto items = visibleNamed(row, name);
        return items.isEmpty() ? QRectF() : sceneRect(items.first());
    };
    QVERIFY(visibleNamed(row, QStringLiteral("queueSearchResultPlayNext")).isEmpty());
    // The queue's first mark opens the marks' lane; a second moves nothing.
    harness.queue.setPlayNext({2});
    harness.bridge->setProperty("playNextCount", 1);
    QTRY_VERIFY(!visibleNamed(harness.rows().value(2), QStringLiteral("queueSearchResultPlayNext")).isEmpty());
    const QRectF place = rectOf(QStringLiteral("queueSearchResultPlace"));
    const QRectF tile = rectOf(QStringLiteral("queueSearchCoverPlaceholder"));
    const QRectF title = rectOf(QStringLiteral("queueSearchResultTitle"));
    QVERIFY(!place.isNull() && !tile.isNull() && !title.isNull());
    QVERIFY(visibleNamed(row, QStringLiteral("queueSearchResultPlayNext")).isEmpty());

    harness.queue.setPlayNext({2, 1});
    harness.bridge->setProperty("playNextCount", 2);
    QTRY_VERIFY(!visibleNamed(row, QStringLiteral("queueSearchResultPlayNext")).isEmpty());
    QQuickItem *mark = visibleNamed(row, QStringLiteral("queueSearchResultPlayNext")).first();
    QCOMPARE(mark->property("text").toString(), QStringLiteral("2"));
    QCOMPARE(mark->property("toolTipText").toString(), QStringLiteral("Marked to play next: 2 of 2"));
    QCOMPARE(mark->property("font").value<QFont>().weight(), QFont::DemiBold);
    QCOMPARE(mark->property("horizontalAlignment").toInt(), int(Qt::AlignRight));
    const QRectF palette = sceneRect(harness.dialog->property("contentItem").value<QQuickItem *>());
    // Before the place, on the frame's side inset, apart from the place,
    // and the place no further left than the query.
    QVERIFY(sceneRect(mark).left() >= palette.left() + 15);
    QVERIFY(sceneRect(mark).right() + 10 <= place.left());
    QVERIFY(place.left() >= sceneRect(harness.field()).left());
    // Nothing else in the row moved for the mark.
    QCOMPARE(rectOf(QStringLiteral("queueSearchResultPlace")), place);
    QCOMPARE(rectOf(QStringLiteral("queueSearchCoverPlaceholder")), tile);
    QCOMPARE(rectOf(QStringLiteral("queueSearchResultTitle")), title);
    // Nothing at the far end but the length.
    const QRectF length = rectOf(QStringLiteral("queueSearchResultLength"));
    for (QQuickItem *context : visibleNamed(row, QStringLiteral("queueSearchResultContext"))) {
        QVERIFY(sceneRect(context).right() <= length.left() - 12);
    }
    // Every row's marks on one axis.
    const auto other = visibleNamed(harness.rows().value(2), QStringLiteral("queueSearchResultPlayNext"));
    QCOMPARE(other.size(), 1);
    QCOMPARE(sceneRect(other.first()).right(), sceneRect(mark).right());
    // Its tooltip counts every mark, not just up to its own.
    QCOMPARE(other.first()->property("toolTipText").toString(), QStringLiteral("Marked to play next: 1 of 2"));
}

// One rule in both palettes: a row whose title has a match shows its
// context whole and regular, and a row found by its artist or album shows
// that match semibold in its context, which says why it is there.
void QueueSearchTest::contextShowsWhyARowWasFoundAsGlobalSearchDoes() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    auto rows = queueOf({QStringLiteral("Lumen"), QStringLiteral("Harbour")});
    rows[0].artist = QStringLiteral("Fixture Lumen Trio");
    rows[1].artist = QStringLiteral("Fixture Lumen Trio");
    harness.queue.setRows(rows);
    QVERIFY(harness.open());
    harness.search(QStringLiteral("lumen"), {0, 1});
    QTRY_COMPARE(harness.rows().size(), 2);
    QTRY_VERIFY(harness.dialog->property("resultsQuery").toString() == QStringLiteral("lumen"));
    const auto runsOf = [](QQuickItem *row) {
        QStringList runs;
        for (QQuickItem *run : visibleNamed(row, QStringLiteral("queueSearchResultContext"))) {
            const bool semibold = run->property("font").value<QFont>().weight() == QFont::DemiBold;
            runs << (semibold ? QStringLiteral("*%1*") : QStringLiteral("%1")).arg(run->property("text").toString());
        }
        return runs;
    };
    // The title has the match: the context is one regular text.
    QTRY_COMPARE(runsOf(harness.rows().value(0)), QStringList{QStringLiteral("Fixture Lumen Trio — Fixture Album")});
    // Found by its artist: the match in the context is semibold, in the
    // row's primary ink, and the rest stays secondary; selected, the rest
    // takes the selected secondary ink.
    QTRY_COMPARE(runsOf(harness.rows().value(1)),
                 (QStringList{QStringLiteral("Fixture "), QStringLiteral("*Lumen*"),
                              QStringLiteral(" Trio — Fixture Album")}));
    QObject *tokens = harness.dialog->property("uiPalette").value<QObject *>();
    const auto inks = [&](QQuickItem *row) {
        QStringList names;
        for (QQuickItem *run : visibleNamed(row, QStringLiteral("queueSearchResultContext"))) {
            names << run->property("color").value<QColor>().name();
        }
        return names;
    };
    const QString text = tokens->property("text").value<QColor>().name();
    const QString secondary = tokens->property("textSecondary").value<QColor>().name();
    const QString secondarySelected = tokens->property("textSecondarySelected").value<QColor>().name();
    QVERIFY(secondary != text && secondarySelected != text);
    QCOMPARE(harness.dialog->property("selectedIndex").toInt(), 0);
    QCOMPARE(inks(harness.rows().value(1)), (QStringList{secondary, text, secondary}));
    harness.dialog->setProperty("selectedIndex", 1);
    QTRY_COMPARE(inks(harness.rows().value(1)), (QStringList{secondarySelected, text, secondarySelected}));
}

// The result's menu ends with Properties, as the queue's does, which
// shows the found row's track.
void QueueSearchTest::propertiesShowsTheFoundRowsTrack() {
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.queue.setRows(queueOf({QStringLiteral("Alpha"), QStringLiteral("Beta"), QStringLiteral("Gamma")}));
    QVERIFY(harness.open());
    harness.search(QStringLiteral("beta"), {1});
    QTRY_COMPARE(harness.rows().size(), 1);
    QObject *menu = harness.dialog->findChild<QObject *>(QStringLiteral("queueSearchResultMenu"));
    QVERIFY(menu != nullptr);
    QTest::keyClick(harness.window, Qt::Key_Menu);
    QTRY_VERIFY(menu->property("opened").toBool());
    QQuickItem *last = nullptr;
    QVERIFY(QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem *, last),
                                      Q_ARG(int, menu->property("count").toInt() - 1)));
    QVERIFY(last != nullptr);
    QCOMPARE(last->objectName(), QStringLiteral("queueSearchPropertiesItem"));
    QCOMPARE(last->property("text").toString(), QStringLiteral("Properties"));
    QCOMPARE(QQmlProperty::read(last, QStringLiteral("icon.name")).toString(), QStringLiteral("document-properties"));
    QVERIFY(QMetaObject::invokeMethod(last, "triggered"));
    const QVariantList requests = harness.window->property("properties").toList();
    QCOMPARE(requests.size(), 1);
    const QVariantMap request = requests.first().toMap();
    QCOMPARE(request.value(QStringLiteral("subject")).toString(), QStringLiteral("track"));
    QCOMPARE(request.value(QStringLiteral("items")).toList(),
             (QVariantList{QVariantMap{{QStringLiteral("kind"), QStringLiteral("track")},
                                       {QStringLiteral("path"), QStringLiteral("/fixture/queue/1.flac")}}}));
    QVERIFY(harness.takeCommands().isEmpty());
}

void QueueSearchTest::nextLaneOpensOnlyWithTheQueuesMarks_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 0.0;
    QTest::newRow("24 pt") << 24.0;
}

// The marks' lane is there only while the queue has tracks marked to play
// next, as the queue's own Next column. Without it, nothing is kept for
// it: the places stand in the frame's lead column, on its side inset at
// the furthest, and the covers on the query's axis where the places fit
// before them, so the titles start one cover after the query (the empty
// lane left the places in a gutter and the titles 64 px past the query),
// at 24 pt too.
// The queue's marks open it, whether or not a result has one, so typing
// never moves the rows.
void QueueSearchTest::nextLaneOpensOnlyWithTheQueuesMarks() {
    QFETCH(qreal, pointSize);
    const QFont applicationFont = QGuiApplication::font();
    const auto restoreFont = qScopeGuard([&] { QGuiApplication::setFont(applicationFont); });
    if (pointSize > 0) {
        QFont large = applicationFont;
        large.setPointSizeF(pointSize);
        QGuiApplication::setFont(large);
    }
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    QStringList titles;
    for (int i = 0; i < 40; ++i) {
        titles << QStringLiteral("Track %1").arg(i);
    }
    harness.queue.setRows(queueOf(titles));
    harness.bridge->setProperty("queueLength", 40);
    QVERIFY(harness.open());
    harness.search(QStringLiteral("track"), {0, 20, 36});
    QTRY_COMPARE(harness.rows().size(), 3);
    QObject *tokens = harness.dialog->property("uiPalette").value<QObject *>();
    const qreal fontScale = tokens->property("fontScale").toReal();
    const auto scaled = [fontScale](qreal size) { return std::max(size, qreal(qRound(size * fontScale))); };
    const qreal inset = sceneRect(harness.item(QStringLiteral("queueSearchBackground"))).left() + 16;
    const qreal axis = sceneRect(harness.field()).left();
    const qreal leadSize = harness.dialog->property("leadSize").toReal();
    const qreal columnGap = harness.dialog->property("columnGap").toReal();
    const auto rectOf = [&](const QString &name) {
        const auto items = visibleNamed(harness.rows().value(1), name);
        return items.isEmpty() ? QRectF() : sceneRect(items.first());
    };

    // No marks: no lane, and no "Next".
    QVERIFY(harness.item(QStringLiteral("queueSearchResultsHeadingNext")) == nullptr);
    const QRectF place = rectOf(QStringLiteral("queueSearchResultPlace"));
    const QRectF tile = rectOf(QStringLiteral("queueSearchCoverPlaceholder"));
    const QRectF title = rectOf(QStringLiteral("queueSearchResultTitle"));
    QVERIFY(!place.isNull() && !tile.isNull() && !title.isNull());
    QVERIFY2(place.left() >= inset, qPrintable(QStringLiteral("%1 vs %2").arg(place.left()).arg(inset)));
    QVERIFY2(place.right() < axis, qPrintable(QStringLiteral("%1 vs %2").arg(place.right()).arg(axis)));
    QCOMPARE(tile.left() - place.right(), columnGap);
    QCOMPARE(tile.left(), axis);
    QCOMPARE(title.left() - axis, leadSize + columnGap);

    // A mark in the queue, on no result: the lane opens, with "Next" over
    // it, and the places take the query's axis where they fit after it.
    harness.queue.setPlayNext({5});
    harness.bridge->setProperty("playNextCount", 1);
    QTRY_VERIFY(harness.item(QStringLiteral("queueSearchResultsHeadingNext")) != nullptr);
    const QRectF next = sceneRect(harness.item(QStringLiteral("queueSearchResultsHeadingNext")));
    const QRectF openPlace = rectOf(QStringLiteral("queueSearchResultPlace"));
    QCOMPARE(next.left(), inset);
    QCOMPARE(openPlace.left(), std::max(axis, next.right() + scaled(10)));
    QCOMPARE(rectOf(QStringLiteral("queueSearchCoverPlaceholder")).left() - openPlace.right(), columnGap);
    QCOMPARE(rectOf(QStringLiteral("queueSearchResultTitle")).left() - title.left(), openPlace.left() - place.left());
    QVERIFY(openPlace.left() > place.left());
    // A result marked, then a query that leaves it out: the queue keeps its
    // marks, so the lane, "Next" and the rows stay where they are.
    harness.queue.setPlayNext({5, 20});
    harness.bridge->setProperty("playNextCount", 2);
    const QRectF openTitle = rectOf(QStringLiteral("queueSearchResultTitle"));
    harness.search(QStringLiteral("track 3"), {0, 36});
    QTRY_COMPARE(harness.rows().value(1)->property("queueRow").toInt(), 36);
    QVERIFY(harness.item(QStringLiteral("queueSearchResultsHeadingNext")) != nullptr);
    QCOMPARE(sceneRect(harness.item(QStringLiteral("queueSearchResultsHeadingNext"))), next);
    QCOMPARE(rectOf(QStringLiteral("queueSearchResultPlace")).left(), openPlace.left());
    QCOMPARE(rectOf(QStringLiteral("queueSearchResultTitle")).left(), openTitle.left());
    harness.search(QStringLiteral("track"), {0, 20, 36});
    QTRY_COMPARE(harness.rows().value(1)->property("queueRow").toInt(), 20);

    // The queue unmarked: the lane closes again, and the rows are as
    // before.
    harness.queue.setPlayNext({});
    harness.bridge->setProperty("playNextCount", 0);
    QTRY_VERIFY(harness.item(QStringLiteral("queueSearchResultsHeadingNext")) == nullptr);
    QCOMPARE(rectOf(QStringLiteral("queueSearchResultPlace")), place);
    QCOMPARE(rectOf(QStringLiteral("queueSearchResultTitle")), title);
}

void QueueSearchTest::columnsShareTheirRoomByContent_data() {
    QTest::addColumn<bool>("marked");
    QTest::newRow("without Next") << false;
    QTest::newRow("with Next") << true;
}

// At 24 pt the fixed split cut the album beside unused title space (#1081).
void QueueSearchTest::columnsShareTheirRoomByContent() {
    QFETCH(bool, marked);
    Harness harness;
    QString error;
    QVERIFY2(harness.load(&error), qPrintable(error));
    harness.window->resize(1600, 1000);
    QFont font = QGuiApplication::font();
    font.setPointSize(24);
    harness.window->setProperty("font", font);
    QVector<QueueRowData> tracks;
    for (int i = 0; i < 50; ++i) {
        tracks << queueRow(QStringLiteral("Signal %1").arg(i), QStringLiteral("/fixture/%1.flac").arg(i));
    }
    tracks[0].title = QStringLiteral("Lantern Signal");
    tracks[0].artist = QStringLiteral("The Quiet Meridian");
    tracks[0].album = QStringLiteral("Small Hours");
    tracks.last().title = QStringLiteral("A Long Journey Through the Evening Signal");
    tracks.last().album = QStringLiteral("Night");
    harness.queue.setRows(tracks);
    harness.bridge->setProperty("queueLength", tracks.size());
    if (marked) {
        harness.queue.setPlayNext({1});
        harness.bridge->setProperty("playNextCount", 1);
    }
    QVERIFY(harness.open());
    harness.search(QStringLiteral("signal"), {0, 1, 2, 3});
    QTRY_COMPARE(harness.rows().size(), 4);
    const qreal axis = harness.dialog->property("contextX").toReal();
    for (auto *row : harness.rows()) {
        const auto contexts = visibleNamed(row, QStringLiteral("queueSearchResultContext"));
        QCOMPARE(contexts.size(), 1);
        QCOMPARE(contexts.first()->x(), axis);
        QVERIFY2(!contexts.first()->property("truncated").toBool(), qPrintable(contexts.first()->property("text").toString()));
    }

    // A long title below the first page leaves the axis alone, even
    // when the selection wraps up to it and it starts playing.
    QVector<int> all(tracks.size());
    std::iota(all.begin(), all.end(), 0);
    harness.search(QStringLiteral("signal"), all);
    QCOMPARE(harness.dialog->property("contextX").toReal(), axis);
    QTest::keyClick(harness.window, Qt::Key_Up);
    QTRY_COMPARE(harness.selected(), all.last());
    harness.bridge->setProperty("playingQueueIndex", all.last());
    harness.bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QCOMPARE(harness.dialog->property("contextX").toReal(), axis);

    // On its own the long title can take the room its short album leaves.
    harness.bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    harness.search(QStringLiteral("signal"), {all.last()});
    const qreal need = harness.dialog->property("titleNeed").toReal();
    QVERIFY(need > harness.dialog->property("fixedTitleWidth").toReal());
    QVERIFY(harness.dialog->property("titleWidth").toReal() >= need);
}

int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("KDE_KIRIGAMI_TABLET_MODE", "0");
    qputenv("QSG_RENDER_LOOP", "basic");
    isolateFromDesktopSessionWithAppLook();
    QTemporaryDir fixtures;
    if (!fixtures.isValid()) {
        return 1;
    }
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("config"))));
    qputenv("XDG_CONFIG_DIRS", QFile::encodeName(fixtures.filePath(QStringLiteral("config-dirs"))));
    qputenv("XDG_DATA_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("data"))));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("cache"))));
    qputenv("LANGUAGE", "en_US");
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    FerrousLocalization::registerQmlTypes();
    QueueSearchTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_queue_search.moc"
