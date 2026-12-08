// SPDX-License-Identifier: GPL-3.0-or-later

#include "QmlSmokeTest.h"

#include <QFontInfo>

#include <algorithm>
#include <optional>
#include <utility>

// The library tree, the queue and global search.
class LibraryQueueSmokeTest : public QmlSmokeTest {
    Q_OBJECT

public:
    using QmlSmokeTest::QmlSmokeTest;

private slots:
    void libraryTreeStartsCollapsedByDefault();
    void libraryTreeRowsCarryTheirCoverStamp();
    void rootRowsStartExpandedByDefault();
    void artistExpansionPopulatesInBatches();
    void lazyArtistRowRequestsBackendExpansion();
    void libraryTreeSeedsExpandedKeysBeforeFirstFrame();
    void libraryTreeCollapsesAllExpandedBranches();
    void artistPrefixSearchUsesModelLookup();
    void libraryTreeAppliesALargeUpdateWithoutAReset();
    void libraryTreeMovesRowsWithoutAReset();
    void libraryTreeFollowsRootChanges();
    void libraryControllerExtendsSelectionWithShiftArrows();
    void libraryControllerRestoresExpandedSelectionAndViewport();
    void libraryControllerUsesDelegateCoordinatesForViewportAnchor();
    void libraryControllerForwardsShowTrackRequest();
    void libraryControllerCentersBridgeRevealAfterExpansion();
    void shiftSelectingTenThousandLibraryRowsStaysFast();
    void librarySelectionFollowsItsRowsThroughTreeUpdates();
    void playingALibrarySelectionSendsOneBatch();
    void ctrlEnterAddsTheLibrarySelectionToTheQueue();
    void shiftEnterMarksTheLibrarySelectionToPlayNext();
    void revealKeyExpandsADeepKeyInOneCall();
    void revealKeyWaitsForRowsTheBackendHasNotSentWithoutTimers();
    void revealKeyOpensTheCollapsedLibraryFolderOfTheRow();
    void revealKeyGivesWayToTheUserTogglingRows();
    void revealKeyAsksForTheRowsOfAnExpandedRowTheBackendForgot();
    void revealKeyDuringAScanEndsWithTheTreeThatAnswersIt();
    void queueMovesAndDropsActOnEveryHighlightedRow();
    void queueSelectionFollowsRowRangeMoves();
    void emptyLibraryAndFileMenuAddALibraryFolder();
    void aLibraryThatCannotBeOpenedOffersNoFirstRun();
    void draggingAHighlightedQueueRowMovesEveryHighlightedRow();
    void queueRowsShowTheirStatesInThePaletteColours();
    void queueStateGlyphGrowsWithTheFont_data();
    void queueStateGlyphGrowsWithTheFont();
    void queueDropsFollowTheRowsAfterRowsAboveAreRemoved();
    void queueDropLineKeepsTheScrollbarLaneOnlyWhileItShows();
    void aRevealDuringTheSavedViewRestoreKeepsSavingTheView();
    void aFocusedLibraryGetsACurrentRowItShows();
    void theFirstTreeBringsBackTheSavedViewBeforeTheTrackCount();
    void whatTheUserDoesBeforeTheSavedViewComesStays_data();
    void whatTheUserDoesBeforeTheSavedViewComesStays();
    void showInLibraryWithTheFirstTreeOfRowsShowsItsRow();
    void aRowRevealedBeforeTheFirstTreeKeepsTheSavedSectionsOpen();
    void escapeCancelsAQueueRowDrag();
    void aClickBelowTheQueueRowsOrEscapeClearsTheSelection();
    void shiftDownFillsEveryRowItSelects_data();
    void shiftDownFillsEveryRowItSelects();
    void aRevealBeforeTheFirstTreeWinsOverTheSavedViewRestore();
    void openingOrClosingARowEndsTheSavedViewRestore();
    void trackIdentityChangedSignalTriggersQmlHandler();
    void queueAutoCenterIsDeferredOffHandlerStack();
    void queueRemovalSendsOneBatch();
    void queueEditsKeepSelectionAndViewport();
    void queuePointedRowFollowsRowsMovingUnderARestingPointer();
    void queueRemovalsKeepActionsOnHighlightedRows();
    void qMarksTheQueueSelectionToPlayNext();
    void jOpensFindInQueueFromTheQueue();
    void queueContainIndexSkipsScrollWhenVisible();
    void queueContainIndexScrollsUpWhenAboveViewport();
    void queueContainIndexClampsAtListEnd();
    void mainWindowQueueAnswersTheWheelTheKeysAndUndo();
    void mainWindowLibraryLaysOutItsRowsAndAnswersTheKeys();
    void removingALibraryRootAsksFirstAndNamesIt();

private:
    // The checks that the main window tests above run in turn in one
    // window; each says what it checks where it is defined.
    void checkWheelScrollsListsByTheWheelDelta(QQuickWindow *window);
    void checkQueueKeysReachBothEndsAndOpenTheContextMenu(QQuickWindow *window);
    void checkDeleteRemovesQueueTracksOnlyWhileTheQueueHasFocus(QQuickWindow *window);
    void checkQueueChangesShowNoNoticeAndEditUndoRestoresThem(QQuickWindow *window);
    void checkCtrlZUndoesAQueueChangeAsSearchFadesOut(QQuickWindow *window);
    void checkCtrlZWalksTheHistoryBackAndCtrlShiftZForward(QQuickWindow *window);
    void checkLibraryRowsLayOutTheirYearsWithoutWarnings(QQuickWindow *window, LibraryTreeModel &libraryModel);
    void checkLibraryKeysReachBothEndsAndOpenTheContextMenu(QQuickWindow *window, LibraryTreeModel &libraryModel);
    void checkAClickBelowTheLibraryRowsOrEscapeClearsTheSelection(QQuickWindow *window,
                                                                  LibraryTreeModel &libraryModel);
};

namespace {

// `source`, with its imports resolved from the QML sources.
QObject *createHarness(QQmlEngine &engine, const QByteArray &source, QString *errorText) {
    return createQmlObjectFromSource(
        engine, source,
        QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml")),
        errorText);
}

QByteArray artistWithManyAlbumsBinary(int albumCount) {
    QVector<BinaryTreeRow> rows;
    rows.reserve(1 + albumCount * 2);
    rows.push_back(BinaryTreeRow{
        1,
        0,
        -1,
        0,
        static_cast<quint32>(albumCount),
        QStringLiteral("Artist A (%1)").arg(albumCount),
        QStringLiteral("artist|Artist A"),
        QStringLiteral("Artist A"),
        QStringLiteral("/music/Artist A"),
        {},
        {},
        {},
    });

    for (int i = 0; i < albumCount; ++i) {
        const QString albumName = QStringLiteral("Album %1").arg(i + 1);
        const QString albumPath = QStringLiteral("/music/artist/%1").arg(albumName.toLower().replace(' ', ""));
        const QString trackPath = albumPath + QStringLiteral("/track.flac");
        rows.push_back(BinaryTreeRow{
            2,
            1,
            i,
            0,
            1,
            albumName,
            QStringLiteral("album|Artist A|%1").arg(albumName),
            QStringLiteral("Artist A"),
            albumPath,
            albumPath + QStringLiteral("/cover.jpg"),
            {},
            {},
        });
        rows.push_back(BinaryTreeRow{
            4,
            2,
            -1,
            1,
            0,
            QStringLiteral("01 - Track %1").arg(i + 1),
            QStringLiteral("track|%1").arg(trackPath),
            QStringLiteral("Artist A"),
            trackPath,
            {},
            trackPath,
            QStringList{trackPath},
        });
    }

    return encodeRows(rows);
}

QByteArray artistOnlyLazyBinary() {
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{
        1,
        0,
        -1,
        0,
        2,
        QStringLiteral("Artist A (2)"),
        QStringLiteral("artist|/music|Artist A"),
        QStringLiteral("Artist A"),
        QStringLiteral("/music/Artist A"),
        {},
        {},
        {},
    });
    return encodeRows(rows);
}

QByteArray multiRootBinary() {
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{
        0,
        0,
        -1,
        0,
        1,
        QStringLiteral("/music-a"),
        QStringLiteral("root|/music-a"),
        {},
        QStringLiteral("/music-a"),
        {},
        {},
        {},
    });
    rows.push_back(BinaryTreeRow{
        1,
        1,
        -1,
        0,
        0,
        QStringLiteral("Artist A (0)"),
        QStringLiteral("artist|/music-a|Artist A"),
        QStringLiteral("Artist A"),
        QStringLiteral("/music-a/Artist A"),
        {},
        {},
        {},
    });
    rows.push_back(BinaryTreeRow{
        0,
        0,
        -1,
        0,
        1,
        QStringLiteral("/music-b"),
        QStringLiteral("root|/music-b"),
        {},
        QStringLiteral("/music-b"),
        {},
        {},
        {},
    });
    rows.push_back(BinaryTreeRow{
        1,
        1,
        -1,
        0,
        0,
        QStringLiteral("Artist B (0)"),
        QStringLiteral("artist|/music-b|Artist B"),
        QStringLiteral("Artist B"),
        QStringLiteral("/music-b/Artist B"),
        {},
        {},
        {},
    });
    return encodeRows(rows);
}

// A tree like the bridge sends for expanded artists: under `root`, each
// artist in `artists` has one album of `tracksPerAlbum` tracks. `title`
// names each track. With `withRootRow`, the root has a row of its own.
QVector<BinaryTreeRow> artistAlbumRows(
    const QString &root,
    const QVector<int> &artists,
    int tracksPerAlbum,
    const std::function<QString(int, int)> &title,
    bool withRootRow = false) {
    QVector<BinaryTreeRow> rows;
    const quint16 base = withRootRow ? 1 : 0;
    if (withRootRow) {
        rows.push_back(BinaryTreeRow{0, 0, -1, 0, static_cast<quint32>(artists.size()), root,
            QStringLiteral("root|%1").arg(root), {}, root, {}, {}, {}});
    }
    for (int artist : artists) {
        const QString name = QStringLiteral("Artist %1").arg(artist, 4, 10, QLatin1Char('0'));
        const QString artistPath = root + QLatin1Char('/') + name;
        const QString albumPath = artistPath + QStringLiteral("/Album");
        rows.push_back(BinaryTreeRow{1, base, -1, 0, 1, name + QStringLiteral(" (1)"),
            QStringLiteral("artist|%1|%2").arg(root, name), name, artistPath, {}, {}, {}});
        rows.push_back(BinaryTreeRow{2, static_cast<quint16>(base + 1), -1, 0,
            static_cast<quint32>(tracksPerAlbum), QStringLiteral("Album"),
            QStringLiteral("album|%1|%2|Album").arg(root, name), name, albumPath,
            albumPath + QStringLiteral("/cover.jpg"), {}, {}});
        for (int track = 1; track <= tracksPerAlbum; ++track) {
            const QString path = albumPath + QStringLiteral("/%1.flac").arg(track, 2, 10, QLatin1Char('0'));
            rows.push_back(BinaryTreeRow{4, static_cast<quint16>(base + 2), -1,
                static_cast<quint32>(track), 0, title(artist, track),
                QStringLiteral("track|%1").arg(path), name, path, {}, path, QStringList{path}});
        }
    }
    return rows;
}

QVector<int> artistRange(int first, int last) {
    QVector<int> artists;
    for (int artist = first; artist <= last; ++artist) {
        artists.push_back(artist);
    }
    return artists;
}

QStringList expandedArtistAlbumKeys(const QString &root, const QVector<int> &artists) {
    QStringList keys;
    for (int artist : artists) {
        const QString name = QStringLiteral("Artist %1").arg(artist, 4, 10, QLatin1Char('0'));
        keys.push_back(QStringLiteral("artist|%1|%2").arg(root, name));
        keys.push_back(QStringLiteral("album|%1|%2|Album").arg(root, name));
    }
    return keys;
}

QString plainTrackTitle(int, int track) {
    return QStringLiteral("%1 - Track").arg(track, 2, 10, QLatin1Char('0'));
}

// Applies `treeBytes` and waits for the model to take it.
bool applyLibraryTree(LibraryTreeModel &model, const QByteArray &treeBytes) {
    QSignalSpy applied(&model, &LibraryTreeModel::treeApplied);
    model.setLibraryTreeFromBinary(treeBytes);
    return applied.count() > 0 || applied.wait(10000);
}

// Every row of `model`, as a list of its roles, to compare with a model
// that parsed the same tree from scratch.
QVector<QVariantMap> modelRows(const LibraryTreeModel &model) {
    QVector<QVariantMap> rows;
    rows.reserve(model.rowCount());
    for (int row = 0; row < model.rowCount(); ++row) {
        rows.push_back(model.rowDataForRow(row));
    }
    return rows;
}

} // namespace

void LibraryQueueSmokeTest::libraryTreeRowsCarryTheirCoverStamp() {
    LibraryTreeModel model;
    model.setExpandedKeys(QStringList{QStringLiteral("artist|Artist A")});
    // Above 2^53, which a QML number could not hold exactly.
    model.setLibraryTreeFromBinary(sampleArtistAlbumTreeBinary(0x0102030405060708ULL));
    QTRY_COMPARE(model.rowCount(), 2);
    const QModelIndex album = model.index(1, 0);
    QCOMPARE(model.data(album, LibraryTreeModel::RowTypeRole).toString(), QStringLiteral("album"));
    QCOMPARE(model.data(album, LibraryTreeModel::CoverStampRole).toString(),
             QString::number(0x0102030405060708ULL));
    QVERIFY(model.roleNames().value(LibraryTreeModel::CoverStampRole) == "coverStamp");

    // The cover was replaced at the same path: the row changes in place, so
    // its delegate binds the new stamp and loads the new image.
    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
    QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
    model.setLibraryTreeFromBinary(sampleArtistAlbumTreeBinary(9));
    QTRY_COMPARE(model.data(album, LibraryTreeModel::CoverStampRole).toString(), QStringLiteral("9"));
    QCOMPARE(reset.count(), 0);
    QVERIFY(std::any_of(changed.cbegin(), changed.cend(), [](const QList<QVariant> &arguments) {
        const auto topLeft = arguments.at(0).value<QModelIndex>();
        const auto bottomRight = arguments.at(1).value<QModelIndex>();
        return topLeft.row() <= 1 && bottomRight.row() >= 1;
    }));
    QCOMPARE(model.data(album, LibraryTreeModel::CoverPathRole).toString(),
             QStringLiteral("/music/Artist A/Album A/cover.jpg"));
}

void LibraryQueueSmokeTest::libraryTreeStartsCollapsedByDefault() {
    LibraryTreeModel model;
    model.setLibraryTreeFromBinary(sampleArtistAlbumTreeBinary());

    QTRY_COMPARE(model.rowCount(), 1);
    QCOMPARE(model.data(model.index(0, 0), LibraryTreeModel::RowTypeRole).toString(), QStringLiteral("artist"));
}

void LibraryQueueSmokeTest::rootRowsStartExpandedByDefault() {
    LibraryTreeModel model;
    model.setLibraryTreeFromBinary(multiRootBinary());

    QTRY_COMPARE(model.rowCount(), 4);
    QCOMPARE(model.data(model.index(0, 0), LibraryTreeModel::RowTypeRole).toString(), QStringLiteral("root"));
    QCOMPARE(model.data(model.index(1, 0), LibraryTreeModel::RowTypeRole).toString(), QStringLiteral("artist"));
    QCOMPARE(model.data(model.index(2, 0), LibraryTreeModel::RowTypeRole).toString(), QStringLiteral("root"));
    QCOMPARE(model.data(model.index(3, 0), LibraryTreeModel::RowTypeRole).toString(), QStringLiteral("artist"));
}

void LibraryQueueSmokeTest::artistExpansionPopulatesInBatches() {
    LibraryTreeModel model;

    model.setLibraryTreeFromBinary(artistWithManyAlbumsBinary(80));
    QTRY_COMPARE(model.rowCount(), 1);

    model.toggleArtist(QStringLiteral("Artist A"));

    QTRY_COMPARE(model.rowCount(), 81);
}

void LibraryQueueSmokeTest::lazyArtistRowRequestsBackendExpansion() {
    LibraryTreeModel model;
    QSignalSpy spy(&model, SIGNAL(nodeExpansionRequested(QString,bool)));

    model.setLibraryTreeFromBinary(artistOnlyLazyBinary());
    QTRY_COMPARE(model.rowCount(), 1);
    QCOMPARE(model.data(model.index(0, 0), LibraryTreeModel::ExpandedRole).toBool(), false);

    model.toggleArtist(QStringLiteral("Artist A"));
    QTRY_COMPARE(spy.count(), 1);
    const QList<QVariant> args = spy.takeFirst();
    QCOMPARE(args.value(0).toString(), QStringLiteral("artist|/music|Artist A"));
    QCOMPARE(args.value(1).toBool(), true);
    QCOMPARE(model.data(model.index(0, 0), LibraryTreeModel::ExpandedRole).toBool(), true);
}

void LibraryQueueSmokeTest::libraryTreeSeedsExpandedKeysBeforeFirstFrame() {
    LibraryTreeModel model;
    QSignalSpy expansionSpy(&model, SIGNAL(nodeExpansionRequested(QString,bool)));

    model.setExpandedKeys(QStringList{
        QStringLiteral("artist|Artist A"),
        QStringLiteral("album|Artist A|Album A"),
    });
    model.setLibraryTreeFromBinary(sampleArtistAlbumTreeBinary());

    QTRY_COMPARE(model.rowCount(), 3);
    QCOMPARE(model.data(model.index(0, 0), LibraryTreeModel::ExpandedRole).toBool(), true);
    QCOMPARE(model.data(model.index(1, 0), LibraryTreeModel::ExpandedRole).toBool(), true);
    QCOMPARE(expansionSpy.count(), 0);
}

void LibraryQueueSmokeTest::libraryTreeCollapsesAllExpandedBranches() {
    LibraryTreeModel model;
    model.setExpandedKeys(QStringList{
        QStringLiteral("artist|Artist A"),
        QStringLiteral("album|Artist A|Album A"),
    });
    model.setLibraryTreeFromBinary(sampleArtistAlbumTreeBinary());
    QTRY_COMPARE(model.rowCount(), 3);

    QSignalSpy expansionSpy(&model, SIGNAL(nodeExpansionRequested(QString,bool)));
    model.collapseAll();

    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(expansionSpy.count(), 2);
    for (const QList<QVariant> &arguments : expansionSpy) {
        QCOMPARE(arguments.value(1).toBool(), false);
    }

    LibraryTreeModel rootedModel;
    rootedModel.setLibraryTreeFromBinary(multiRootBinary());
    QTRY_COMPARE(rootedModel.rowCount(), 4);
    rootedModel.collapseAll();
    QCOMPARE(rootedModel.rowCount(), 2);
}

void LibraryQueueSmokeTest::artistPrefixSearchUsesModelLookup() {
    LibraryTreeModel model;
    model.setLibraryTreeFromBinary(multiRootBinary());

    QTRY_COMPARE(model.rowCount(), 4);
    QCOMPARE(model.findArtistRowByPrefix(QStringLiteral("artist b"), 0), 3);
    QCOMPARE(model.findArtistRowByPrefix(QStringLiteral("artist a"), 2), 1);
    QCOMPARE(model.findArtistRowByPrefix(QStringLiteral("missing"), 0), -1);
}

void LibraryQueueSmokeTest::libraryTreeAppliesALargeUpdateWithoutAReset() {
    const QString root = QStringLiteral("/music");
    // 500 expanded artists of 38 tracks: 20,000 rows.
    const QVector<int> before = artistRange(200, 699);
    // 125 new artists sort before them, adding 5,000 rows above the view;
    // the last 10 artists go, and one artist's titles change.
    QVector<int> after = artistRange(0, 124);
    after += artistRange(200, 689);
    const auto changedTitles = [](int artist, int track) {
        return artist == 400 ? QStringLiteral("%1 - Retagged").arg(track) : plainTrackTitle(artist, track);
    };
    QStringList expanded = expandedArtistAlbumKeys(root, before);
    expanded += expandedArtistAlbumKeys(root, artistRange(0, 124));

    LibraryTreeModel model;
    model.setExpandedKeys(expanded);
    QVERIFY(applyLibraryTree(model, encodeRows(artistAlbumRows(root, before, 38, plainTrackTitle))));
    QCOMPARE(model.rowCount(), 20000);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    QString errorText;
    QScopedPointer<QObject> window(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    width: 320
    height: 240
    visible: true
    property alias view: view

    // As the library pane's view: reused delegates bound to the roles.
    ListView {
        id: view
        anchors.fill: parent
        model: testLibraryModel
        reuseItems: true
        cacheBuffer: 200
        delegate: Rectangle {
            property string rowKey: selectionKey || ""
            property bool rowExpanded: expanded
            width: ListView.view.width
            height: 24
            color: index % 2 === 0 ? "white" : "lightgray"
            Text { text: title || "" }
        }
    }
}
)QML"), &errorText));
    QVERIFY2(window != nullptr, qPrintable(errorText));
    auto *view = qvariant_cast<QQuickItem *>(window->property("view"));
    QVERIFY(view != nullptr);

    const QString currentKey = QStringLiteral("track|/music/Artist 0450/Album/05.flac");
    const QString expandedArtist = QStringLiteral("artist|/music|Artist 0450");
    const int currentRow = model.indexForSelectionKey(currentKey);
    QVERIFY(currentRow > 0);
    view->setProperty("currentIndex", currentRow);
    QVERIFY(QMetaObject::invokeMethod(
        view, "positionViewAtIndex", Q_ARG(int, currentRow), Q_ARG(int, 0 /* ListView.Beginning */)));
    const auto topKey = [&]() {
        int top = -1;
        QMetaObject::invokeMethod(view, "indexAt", Q_RETURN_ARG(int, top),
            Q_ARG(qreal, 1.0), Q_ARG(qreal, view->property("contentY").toReal() + 1.0));
        return model.selectionKeyForRow(top);
    };
    QTRY_COMPARE(topKey(), currentKey);

    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    QSignalSpy inserts(&model, &QAbstractItemModel::rowsInserted);
    QSignalSpy removals(&model, &QAbstractItemModel::rowsRemoved);
    QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);
    const QByteArray next = encodeRows(artistAlbumRows(root, after, 38, changedTitles));
    QVERIFY(applyLibraryTree(model, next));

    QCOMPARE(resets.count(), 0);
    QVERIFY(inserts.count() > 0);
    QVERIFY(removals.count() > 0);
    QVERIFY(changes.count() > 0);
    QCOMPARE(model.rowCount(), 20000 + 5000 - 400);
    // The view keeps its current item and what it shows, once it lays out
    // the changes.
    QTRY_COMPARE(view->property("currentIndex").toInt(), currentRow + 5000);
    QCOMPARE(model.selectionKeyForRow(view->property("currentIndex").toInt()), currentKey);
    QTRY_COMPARE(topKey(), currentKey);
    const int artistRow = model.indexForSelectionKey(expandedArtist);
    QVERIFY(model.data(model.index(artistRow, 0), LibraryTreeModel::ExpandedRole).toBool());
    const int retagged = model.indexForSelectionKey(QStringLiteral("track|/music/Artist 0400/Album/07.flac"));
    QCOMPARE(model.data(model.index(retagged, 0), LibraryTreeModel::TitleRole).toString(),
        QStringLiteral("7 - Retagged"));

    // The rows are those of a model that parsed the tree from scratch.
    LibraryTreeModel fresh;
    fresh.setExpandedKeys(expanded);
    QVERIFY(applyLibraryTree(fresh, next));
    QVERIFY(modelRows(model) == modelRows(fresh));
}

void LibraryQueueSmokeTest::libraryTreeMovesRowsWithoutAReset() {
    const QString root = QStringLiteral("/music");
    const QVector<int> artists = artistRange(0, 199);
    LibraryTreeModel model;
    model.setExpandedKeys(expandedArtistAlbumKeys(root, artists));
    QVERIFY(applyLibraryTree(model, encodeRows(artistAlbumRows(root, artists, 10, plainTrackTitle))));
    const QPersistentModelIndex kept(model.index(model.indexForSelectionKey(
        QStringLiteral("track|/music/Artist 0150/Album/03.flac")), 0));
    QVERIFY(kept.isValid());

    // As a sort order or rename that changes where rows go: the first
    // artists' rows come last, and one album's tracks reverse.
    QVector<BinaryTreeRow> rows = artistAlbumRows(root, artistRange(5, 199), 10, plainTrackTitle);
    rows += artistAlbumRows(root, artistRange(0, 4), 10, plainTrackTitle);
    const int album = static_cast<int>(std::find_if(rows.begin(), rows.end(), [](const BinaryTreeRow &row) {
        return row.key == QStringLiteral("album|/music|Artist 0020|Album");
    }) - rows.begin());
    std::reverse(rows.begin() + album + 1, rows.begin() + album + 11);
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    const QByteArray next = encodeRows(rows);
    QVERIFY(applyLibraryTree(model, next));

    QCOMPARE(resets.count(), 0);
    QVERIFY(kept.isValid());
    QCOMPARE(kept.data(LibraryTreeModel::SelectionKeyRole).toString(),
        QStringLiteral("track|/music/Artist 0150/Album/03.flac"));
    LibraryTreeModel fresh;
    fresh.setExpandedKeys(expandedArtistAlbumKeys(root, artists));
    QVERIFY(applyLibraryTree(fresh, next));
    QVERIFY(modelRows(model) == modelRows(fresh));
}

void LibraryQueueSmokeTest::libraryTreeFollowsRootChanges() {
    const QVector<int> artists = artistRange(0, 9);
    QStringList expanded = expandedArtistAlbumKeys(QStringLiteral("/music"), artists);
    expanded += expandedArtistAlbumKeys(QStringLiteral("/more"), artists);
    const QByteArray single = encodeRows(artistAlbumRows(QStringLiteral("/music"), artists, 3, plainTrackTitle));
    QVector<BinaryTreeRow> twoRoots = artistAlbumRows(QStringLiteral("/more"), artists, 3, plainTrackTitle, true);
    twoRoots += artistAlbumRows(QStringLiteral("/music"), artists, 3, plainTrackTitle, true);
    const QByteArray multi = encodeRows(twoRoots);
    const QByteArray other = encodeRows(artistAlbumRows(QStringLiteral("/more"), artists, 3, plainTrackTitle));

    LibraryTreeModel model;
    model.setExpandedKeys(expanded);
    QVERIFY(applyLibraryTree(model, single));
    for (const QByteArray &tree : {multi, single, other, QByteArray{}, single}) {
        QVERIFY(applyLibraryTree(model, tree));
        LibraryTreeModel fresh;
        fresh.setExpandedKeys(expanded);
        QVERIFY(applyLibraryTree(fresh, tree));
        QVERIFY(modelRows(model) == modelRows(fresh));
    }
    // A root added beside the first keeps its artists' rows, at a new depth.
    QVERIFY(applyLibraryTree(model, single));
    const QPersistentModelIndex artist(model.index(0, 0));
    QVERIFY(applyLibraryTree(model, multi));
    QVERIFY(artist.isValid());
    QCOMPARE(artist.data(LibraryTreeModel::SelectionKeyRole).toString(),
        QStringLiteral("artist|/music|Artist 0000"));
    QCOMPARE(artist.data(LibraryTreeModel::DepthRole).toInt(), 1);
}

void LibraryQueueSmokeTest::libraryControllerExtendsSelectionWithShiftArrows() {
    LibraryTreeModel model;
    model.setExpandedKeys(QStringList{
        QStringLiteral("artist|Artist A"),
        QStringLiteral("album|Artist A|Album A"),
    });
    model.setLibraryTreeFromBinary(sampleArtistAlbumTreeBinary());
    QTRY_COMPARE(model.rowCount(), 3);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    property alias controllerRef: controller
    property bool lastAccepted: false

    function pressShiftDown() {
        const event = { key: Qt.Key_Down, modifiers: Qt.ShiftModifier, text: "", accepted: false }
        controller.handleKeyPress(event)
        lastAccepted = event.accepted
    }

    function pressShiftUp() {
        const event = { key: Qt.Key_Up, modifiers: Qt.ShiftModifier, text: "", accepted: false }
        controller.handleKeyPress(event)
        lastAccepted = event.accepted
    }

    QtObject {
        id: bridge
        property int libraryTrackCount: 1
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) {}
    }
    QtObject { id: tagEditorApi }

    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: testLibraryModel
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
    }

    Component.onCompleted: controller.selectIndex(0)
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    QObject *controller = qvariant_cast<QObject *>(root->property("controllerRef"));
    QVERIFY(controller != nullptr);
    QCOMPARE(model.selectedKeys(), QStringList({
        QStringLiteral("artist|Artist A"),
    }));

    QVERIFY(QMetaObject::invokeMethod(root.get(), "pressShiftDown"));
    QCOMPARE(root->property("lastAccepted").toBool(), true);
    QCOMPARE(model.selectedKeys(), QStringList({
        QStringLiteral("artist|Artist A"),
        QStringLiteral("album|Artist A|Album A"),
    }));

    QVERIFY(QMetaObject::invokeMethod(root.get(), "pressShiftDown"));
    QCOMPARE(model.selectedKeys(), QStringList({
        QStringLiteral("artist|Artist A"),
        QStringLiteral("album|Artist A|Album A"),
        QStringLiteral("track|/music/artist/album/track01.flac"),
    }));

    QVERIFY(QMetaObject::invokeMethod(root.get(), "pressShiftUp"));
    QCOMPARE(model.selectedKeys(), QStringList({
        QStringLiteral("artist|Artist A"),
        QStringLiteral("album|Artist A|Album A"),
    }));
    QCOMPARE(model.anchorRow(), 0);
}

void LibraryQueueSmokeTest::libraryControllerRestoresExpandedSelectionAndViewport() {
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    engine.rootContext()->setContextProperty(
        QStringLiteral("treeBytes"),
        sampleArtistAlbumTreeBinary());
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    width: 320
    height: 24
    property alias controllerRef: controller
    property alias viewRef: view
    property alias saveCount: bridge.saveCount
    property alias restoreStartedBeforePublish: publishTimer.restoreStartedBeforePublish

    QtObject {
        id: bridge
        property int libraryTrackCount: 1
        property bool libraryViewStateAvailable: false
        property var libraryExpandedKeys: ["artist|Artist A", "album|Artist A|Album A"]
        property string libraryViewSelectionKey: "track|/music/artist/album/track01.flac"
        property string libraryViewAnchorKey: "album|Artist A|Album A"
        property real libraryViewAnchorOffset: 3
        property int saveCount: 0
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) { saveCount += 1 }
        function setLibraryNodeExpanded(key, expanded) {}
        function showTrackInLibrary(path) {}
    }

    QtObject {
        id: tagEditorApi
        function openSelection(selections) { return false }
    }

    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: testLibraryModel
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
    }

    ListView {
        id: view
        readonly property real rowHeight: 24
        anchors.fill: parent
        model: testLibraryModel
        delegate: Item { width: view.width; height: view.rowHeight }
        Component.onCompleted: controller.registerView(view)
    }

    Timer {
        id: publishTimer
        interval: 40
        repeat: false
        property bool restoreStartedBeforePublish: false
        onTriggered: {
            restoreStartedBeforePublish = controller.restoredViewStateApplied
            bridge.libraryViewStateAvailable = true
            controller.tryApplyPersistedViewState()
        }
    }

    Component.onCompleted: {
        controller.requestTreeApply(1, treeBytes)
        controller.tryApplyPersistedViewState()
        publishTimer.start()
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    QObject *controller = qvariant_cast<QObject *>(root->property("controllerRef"));
    QObject *view = qvariant_cast<QObject *>(root->property("viewRef"));
    QVERIFY(controller != nullptr);
    QVERIFY(view != nullptr);
    QTRY_COMPARE(model.rowCount(), 3);
    QCOMPARE(root->property("restoreStartedBeforePublish").toBool(), false);
    QTRY_COMPARE(
        controller->property("selectedSelectionKey").toString(),
        QStringLiteral("track|/music/artist/album/track01.flac"));
    QTRY_VERIFY(std::abs(view->property("contentY").toDouble() - 27.0) < 0.5);
    QTRY_COMPARE(root->property("saveCount").toInt(), 1);
}

void LibraryQueueSmokeTest::libraryControllerUsesDelegateCoordinatesForViewportAnchor() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    property alias controllerRef: controller
    property alias contentY: mockView.contentY
    property var capturedAnchor: ({})

    function restoreCapturedAnchor() {
        mockView.contentY = 0
        controller.restoreViewAnchor(capturedAnchor)
    }

    QtObject {
        id: bridge
        property int libraryTrackCount: 1
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) {}
    }
    QtObject {
        id: model
        property int count: 20
        function selectionKeyForRow(row) { return row === 10 ? "anchor-key" : "other-key" }
        function indexForSelectionKey(key) { return key === "anchor-key" ? 10 : -1 }
    }
    QtObject { id: tagEditorApi }
    QtObject {
        id: mockView
        property real contentY: 350
        property real contentHeight: 1000
        property real height: 100
        property real originY: 100
        property real rowHeight: 24
        property bool activeFocus: false
        function indexAt(x, y) { return 10 }
        function itemAtIndex(index) { return index === 10 ? ({ y: 340 }) : null }
        function positionViewAtIndex(index, mode) { contentY = index === 10 ? 340 : 0 }
    }

    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: model
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
    }

    Component.onCompleted: {
        controller.registerView(mockView)
        capturedAnchor = controller.captureViewAnchor()
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    const QVariantMap anchor = root->property("capturedAnchor").toMap();
    QCOMPARE(anchor.value(QStringLiteral("key")).toString(), QStringLiteral("anchor-key"));
    QCOMPARE(anchor.value(QStringLiteral("offset")).toDouble(), 10.0);
    QVERIFY(QMetaObject::invokeMethod(root.get(), "restoreCapturedAnchor"));
    QTRY_COMPARE(root->property("contentY").toDouble(), 350.0);
}

void LibraryQueueSmokeTest::libraryControllerForwardsShowTrackRequest() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    property alias controllerRef: controller
    property alias shownPath: bridge.shownPath

    QtObject {
        id: bridge
        property string shownPath: ""
        function showTrackInLibrary(path) { shownPath = path }
    }
    QtObject {
        id: model
        property int count: 0
    }
    QtObject {
        id: tagEditorApi
    }
    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: model
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    QObject *controller = qvariant_cast<QObject *>(root->property("controllerRef"));
    QVERIFY(controller != nullptr);
    QVERIFY(QMetaObject::invokeMethod(
        controller,
        "showTrackInLibrary",
        Q_ARG(QVariant, QStringLiteral("/music/song.flac"))));
    QCOMPARE(root->property("shownPath").toString(), QStringLiteral("/music/song.flac"));
}

void LibraryQueueSmokeTest::libraryControllerCentersBridgeRevealAfterExpansion() {
    LibraryTreeModel model;
    model.setLibraryTreeFromBinary(artistWithManyAlbumsBinary(20));
    QTRY_COMPARE(model.rowCount(), 1);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    width: 320
    height: 120
    property alias controllerRef: controller
    property alias viewRef: view

    QtObject {
        id: bridge
        property int libraryTrackCount: 20
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) {}
        function setLibraryNodeExpanded(key, expanded) {}
        function showTrackInLibrary(path) {}
    }
    QtObject { id: tagEditorApi }

    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: testLibraryModel
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
    }

    ListView {
        id: view
        readonly property real rowHeight: 24
        anchors.fill: parent
        model: testLibraryModel
        delegate: Item { width: view.width; height: view.rowHeight }
        Component.onCompleted: controller.registerView(view)
    }

    function reveal() {
        controller.requestBridgeReveal(
            ["artist|Artist A", "album|Artist A|Album 20"],
            "track|/music/artist/album20/track.flac")
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    QObject *controller = qvariant_cast<QObject *>(root->property("controllerRef"));
    QObject *view = qvariant_cast<QObject *>(root->property("viewRef"));
    QVERIFY(controller != nullptr);
    QVERIFY(view != nullptr);
    // The rows are in the model, so the reveal selects and centers the
    // track in the call, with no retries.
    QVERIFY(QMetaObject::invokeMethod(root.get(), "reveal"));
    QCOMPARE(
        controller->property("selectedSelectionKey").toString(),
        QStringLiteral("track|/music/artist/album20/track.flac"));
    QVERIFY(view->property("contentY").toDouble() > 300.0);
}

void LibraryQueueSmokeTest::trackIdentityChangedSignalTriggersQmlHandler() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15

Item {
    id: harness
    property int trackIdentityChangedCount: 0

    QtObject {
        id: bridge
        objectName: "bridge"
        property int playingQueueIndex: -1
        signal trackIdentityChanged()
        signal trackMetadataChanged()
        signal snapshotChanged()
    }

    Connections {
        target: bridge
        function onTrackIdentityChanged() {
            harness.trackIdentityChangedCount++
        }
    }

    function emitTrackIdentityChanged() {
        bridge.playingQueueIndex = 5
        bridge.trackIdentityChanged()
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    QCOMPARE(root->property("trackIdentityChangedCount").toInt(), 0);

    QVERIFY(QMetaObject::invokeMethod(root.data(), "emitTrackIdentityChanged"));
    QCOMPARE(root->property("trackIdentityChangedCount").toInt(), 1);
}

void LibraryQueueSmokeTest::queueRemovalSendsOneBatch() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers
Item {
    id: harness
    property int batches: 0
    property string removed: ""
    QtObject {
        id: bridge
        property int queueLength: 10000
        property int selectedQueueIndex: 1
        function removeIndices(indices) { harness.batches++; harness.removed = indices.join(",") }
    }
    Controllers.QueueController {
        id: controller
        uiBridge: bridge
        tagEditorApi: null
        openTagEditorDialog: function() {}
    }
    function removeSelection() {
        controller.setSelectedIndices([1, 200, 9999])
        controller.removeSelectedTrack()
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QVERIFY(QMetaObject::invokeMethod(root.data(), "removeSelection"));
    QCOMPARE(root->property("batches").toInt(), 1);
    QCOMPARE(root->property("removed").toString(), QStringLiteral("9999,200,1"));
}

namespace {

// The queue pane with its controller, over `queueRowsModel`, and a bridge
// that records the queue commands.
const QByteArray kQueuePaneHarness = QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Window 2.15
import "components" as Components
import "controllers" as Controllers
import "panes" as Panes

Window {
    id: harness
    width: 900
    height: 400
    visible: true
    property alias controller: queueController
    property var commands: []

    function takeCommands() {
        const taken = harness.commands.join("; ")
        harness.commands = []
        return taken
    }

    QtObject {
        id: bridge
        objectName: "bridge"
        property var queueRows: queueRowsModel
        property int queueLength: queueRowsModel.rowCount()
        property int selectedQueueIndex: -1
        property int playingQueueIndex: -1
        property string playbackState: "Stopped"
        property string currentTrackPath: ""
        property bool profileLogsEnabled: false
        signal snapshotChanged()
        signal trackIdentityChanged()
        function record(command) { harness.commands = harness.commands.concat([command]) }
        function selectQueueIndex(index) { selectedQueueIndex = index }
        function queuePathAt(index) { return "" }
        function playAt(index) { record("play " + index) }
        function moveQueueRows(rows, before) { record("move " + rows.join(",") + " before " + before) }
        function shiftQueueRows(rows, direction) {}
        function insertPaths(paths, row) {}
        function removeAt(index) {}
        function removeIndices(indices) {}
        function clearQueue() {}
        function openContainingFolder(path) {}
    }

    Components.UiPalette {
        id: palette
        windowRoot: harness
    }

    Controllers.QueueController {
        id: queueController
        objectName: "queueController"
        uiBridge: bridge
        tagEditorApi: QtObject { function openSelection(selection) { return false } }
        openTagEditorDialog: function() {}
        autoCenterSelection: false
    }

    QtObject {
        id: libraryControllerStub
        function insertRowItems(rowMap, row) {}
        function showTrackInLibrary(path) {}
    }

    // The tracks the playback could not read, as the error history has them.
    QtObject {
        id: errorControllerStub
        objectName: "errorController"
        property var unreadablePaths: ({})
    }

    Panes.QueuePane {
        objectName: "queuePane"
        anchors.fill: parent
        controller: queueController
        uiBridge: bridge
        uiPalette: palette
        errorController: errorControllerStub
        preferredHeight: height
        playlistIndicatorColumnWidth: 22
        playlistOrderColumnWidth: 34
        playlistOrderText: function(index) { return String(index + 1) }
        libraryController: libraryControllerStub
        stepScrollView: function(view, wheel, stepSize, stepsPerWheel) {}
        snappyScrollFlickDeceleration: 18000
        snappyScrollMaxFlickVelocity: 1400
        droppedExternalPaths: function(drop) { return [] }
    }
}
)QML");

// The harness as an application window, whose palette and font the
// palette follows.
QByteArray asApplicationWindow(QByteArray source) {
    return source.replace("Window {\n    id: harness", "ApplicationWindow {\n    id: harness");
}

QueueRowData queueRow(int number) {
    QueueRowData data;
    data.title = QStringLiteral("Track %1").arg(number);
    data.path = QStringLiteral("/music/%1.flac").arg(number);
    data.lengthText = QStringLiteral("1:00");
    return data;
}

// Rows `first` up to `end`.
QVector<QueueRowData> queueRows(int first, int end) {
    QVector<QueueRowData> rows;
    for (int number = first; number < end; ++number) {
        rows.push_back(queueRow(number));
    }
    return rows;
}

void loadQueueRows(QueueRowsModel &rows, int count) {
    rows.setRows(queueRows(0, count));
}

// The scene position `fraction` of the way down row `row` of `view`.
QPoint queueRowPoint(QQuickItem *view, int row, double fraction) {
    QQuickItem *item = nullptr;
    QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, row));
    if (item == nullptr) {
        return {};
    }
    return item->mapToScene(QPointF(item->width() / 2, item->height() * fraction)).toPoint();
}

// Presses at `from`, moves in small steps to `to`, and releases there, as a
// drag with the mouse does.
// QTest dates each release past the double-click interval, so the next press
// does not make a double click.
void dragWithMouse(QQuickWindow *window, QPoint from, QPoint to) {
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
    const int steps = std::max(4, std::abs(to.y() - from.y()) / 4);
    for (int step = 1; step <= steps; ++step) {
        QTest::mouseMove(window, from + (to - from) * step / steps);
    }
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, to);
}

QList<int> queueSelection(QObject *controller) {
    QList<int> indices;
    for (const QVariant &value : controller->property("selectedIndices").toList()) {
        indices.push_back(value.toInt());
    }
    return indices;
}

// A queue pane harness over a rows model that outlives it, shown, with its
// controller, bridge and list view.
struct QueuePane {
    QQmlApplicationEngine engine;
    QScopedPointer<QObject> root;
    QQuickWindow *window = nullptr;
    QObject *controller = nullptr;
    QObject *bridge = nullptr;
    QQuickItem *view = nullptr;

    // `source` is kQueuePaneHarness or a variant of it.
    bool load(QueueRowsModel &rows, const QByteArray &source, QString *errorText) {
        engine.rootContext()->setContextProperty(QStringLiteral("queueRowsModel"), &rows);
        root.reset(createHarness(engine, source, errorText));
        if (root == nullptr) {
            return false;
        }
        window = qobject_cast<QQuickWindow *>(root.get());
        controller = root->property("controller").value<QObject *>();
        bridge = root->findChild<QObject *>(QStringLiteral("bridge"));
        if (window == nullptr || controller == nullptr || bridge == nullptr || !QTest::qWaitForWindowExposed(window)
            || !QTest::qWaitFor([this] { return controller->property("view").value<QObject *>() != nullptr; })) {
            *errorText = QStringLiteral("the queue pane did not show");
            return false;
        }
        view = qobject_cast<QQuickItem *>(controller->property("view").value<QObject *>());
        return view != nullptr;
    }

    // The commands the bridge recorded since the last call.
    QString takeCommands() {
        QVariant taken;
        QMetaObject::invokeMethod(root.get(), "takeCommands", Q_RETURN_ARG(QVariant, taken));
        return taken.toString();
    }
};

} // namespace

// The row under the pointer, whose tooltip the keyboard's row gives way to,
// is the one there after an edit moves the rows under a resting pointer: the
// pointer's position, which the list follows (#907), stays as it was.
void LibraryQueueSmokeTest::queuePointedRowFollowsRowsMovingUnderARestingPointer() {
    QueueRowsModel rows;
    loadQueueRows(rows, 20);
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, kQueuePaneHarness, &errorText), qPrintable(errorText));
    QQuickItem *view = pane.view;
    QTRY_VERIFY(!queueRowPoint(view, 2, 0.5).isNull());
    const auto pointedIndex = [view]() {
        auto *row = view->property("pointedRow").value<QQuickItem *>();
        return row != nullptr ? row->property("queueRowIndex").toInt() : -1;
    };

    QTest::mouseMove(pane.window, queueRowPoint(view, 2, 0.5));
    QTRY_COMPARE(pointedIndex(), 2);
    QVERIFY(rows.insertRowsAt(0, {queueRow(1000), queueRow(1001)}));
    QTRY_COMPARE(pointedIndex(), 2);
    QVERIFY(rows.removeRowsAt(0, 1));
    QTRY_COMPARE(pointedIndex(), 2);
}

void LibraryQueueSmokeTest::queueEditsKeepSelectionAndViewport() {
    QueueRowsModel rows;
    const QVector<QueueRowData> initial = queueRows(0, 200);
    rows.setRows(initial);
    // The backend's selection is row 50.
    QByteArray source = kQueuePaneHarness;
    source.replace("property int selectedQueueIndex: -1", "property int selectedQueueIndex: 50");
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, source, &errorText), qPrintable(errorText));
    QObject *controller = pane.controller;
    QQuickItem *view = pane.view;
    QTRY_VERIFY(view->height() > 0);
    const auto selection = [controller]() { return queueSelection(controller); };
    // The title of the row at the top of the viewport.
    const auto topRowTitle = [view, &rows]() {
        int index = -1;
        QMetaObject::invokeMethod(view, "indexAt", Q_RETURN_ARG(int, index),
            Q_ARG(qreal, 10.0), Q_ARG(qreal, view->property("contentY").toReal() + 1.0));
        const QueueRowData *top = rows.rowAt(index);
        return top != nullptr ? top->title : QString{};
    };

    const QVariantList selected{40, 60, 120};
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
        Q_ARG(QVariant, QVariant(selected))));
    controller->setProperty("selectionAnchorIndex", 60);
    view->setProperty("contentY", 50 * view->property("rowHeight").toReal());
    QTRY_COMPARE(topRowTitle(), QStringLiteral("Track 50"));
    QSignalSpy resets(&rows, &QAbstractItemModel::modelReset);

    // Edits elsewhere in the queue keep both where the user left them.
    QVERIFY(rows.removeRowsAt(10, 1));
    QCOMPARE(selection(), (QList<int>{39, 59, 119}));
    QVERIFY(rows.insertRowsAt(5, {queueRow(1000), queueRow(1001)}));
    QCOMPARE(selection(), (QList<int>{41, 61, 121}));
    QVERIFY(rows.moveRow(150, 0));
    QCOMPARE(selection(), (QList<int>{42, 62, 122}));
    QVERIFY(rows.moveRow(62, 190));
    QCOMPARE(selection(), (QList<int>{42, 122 - 1, 190}));
    QVERIFY(rows.updateRow(42, queueRow(2000)));
    QCOMPARE(selection(), (QList<int>{42, 121, 190}));
    QCOMPARE(controller->property("selectionAnchorIndex").toInt(), 190);
    QCoreApplication::processEvents();
    QCOMPARE(topRowTitle(), QStringLiteral("Track 50"));

    // Removing a selected row drops only that row from the selection.
    QVERIFY(rows.removeRowsAt(121, 1));
    QCOMPARE(selection(), (QList<int>{42, 189}));
    // Removing a row in view, as the context menu does, keeps the rows
    // above it in place.
    int topIndex = -1;
    QMetaObject::invokeMethod(view, "indexAt", Q_RETURN_ARG(int, topIndex),
        Q_ARG(qreal, 10.0), Q_ARG(qreal, view->property("contentY").toReal() + 1.0));
    QVERIFY(rows.removeRowsAt(topIndex + 2, 1));
    QCoreApplication::processEvents();
    QCOMPARE(topRowTitle(), QStringLiteral("Track 50"));
    QCOMPARE(resets.count(), 0);

    // A whole new queue starts from the backend's selection.
    rows.setRows(initial);
    QCOMPARE(resets.count(), 1);
    QCOMPARE(selection(), (QList<int>{50}));
}

// Q alone, the queue's list key for Play Next, marks the highlighted rows
// to play next, or, with none highlighted, the ringed row; with a
// modifier it is no key of the queue's, so the window's shortcuts keep it.
void LibraryQueueSmokeTest::qMarksTheQueueSelectionToPlayNext() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers
Item {
    id: harness
    property var commands: []
    property alias controller: controller
    property bool lastAccepted: false
    QtObject {
        id: bridge
        property int queueLength: 5
        property int selectedQueueIndex: -1
        property int playingQueueIndex: -1
        property string playbackState: "Stopped"
        property string currentTrackPath: ""
        function selectQueueIndex(index) { selectedQueueIndex = index }
        function playAt(index) {}
        function togglePlayNext(rows) {
            harness.commands = harness.commands.concat(["play next " + rows.join(",")])
        }
        function allPlayNext(rows) { return false }
    }
    Controllers.QueueController {
        id: controller
        uiBridge: bridge
        tagEditorApi: null
        openTagEditorDialog: function() {}
        autoCenterSelection: false
    }
    function press(key, modifiers) {
        const event = { key: key, modifiers: modifiers, accepted: false }
        controller.handlePlaylistKeyPress(event)
        lastAccepted = event.accepted
        return controller.isPlayNextKey({ key: key, modifiers: modifiers })
    }
    function takeCommands() {
        const taken = harness.commands.join("; ")
        harness.commands = []
        return taken
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controller").value<QObject *>();
    QVERIFY(controller != nullptr);
    const auto press = [&root](Qt::Key key, Qt::KeyboardModifiers modifiers) {
        QVariant claimed;
        QVERIFY(QMetaObject::invokeMethod(root.data(), "press", Q_RETURN_ARG(QVariant, claimed),
                                          Q_ARG(QVariant, int(key)), Q_ARG(QVariant, modifiers.toInt())));
        // The shortcut override claims the key exactly when the key acts.
        QCOMPARE(claimed.toBool(), root->property("lastAccepted").toBool());
    };
    const auto takeCommands = [&root]() {
        QVariant taken;
        QMetaObject::invokeMethod(root.data(), "takeCommands", Q_RETURN_ARG(QVariant, taken));
        return taken.toString();
    };

    // The highlighted rows, as the user highlighted them; the bridge sends
    // them in the queue's order.
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
                                      Q_ARG(QVariant, QVariant(QVariantList{3, 1}))));
    press(Qt::Key_Q, Qt::NoModifier);
    QVERIFY(root->property("lastAccepted").toBool());
    QCOMPARE(takeCommands(), QStringLiteral("play next 3,1"));

    // With a modifier, the key is not the queue's.
    for (const Qt::KeyboardModifiers modifiers :
         {Qt::KeyboardModifiers(Qt::ShiftModifier), Qt::KeyboardModifiers(Qt::ControlModifier),
          Qt::KeyboardModifiers(Qt::AltModifier), Qt::KeyboardModifiers(Qt::MetaModifier)}) {
        press(Qt::Key_Q, modifiers);
        QVERIFY(!root->property("lastAccepted").toBool());
    }
    QCOMPARE(takeCommands(), QString());

    // Nothing highlighted: the ringed row.
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
                                      Q_ARG(QVariant, QVariant(QVariantList{}))));
    controller->setProperty("focusRowIndex", 2);
    press(Qt::Key_Q, Qt::NoModifier);
    QCOMPARE(takeCommands(), QStringLiteral("play next 2"));
    // And no row at all: the key does nothing, but is still the queue's.
    controller->setProperty("focusRowIndex", -1);
    press(Qt::Key_Q, Qt::NoModifier);
    QVERIFY(root->property("lastAccepted").toBool());
    QCOMPARE(takeCommands(), QString());
}

// J alone, the queue's key for Find in Queue, as Winamp's Jump to File;
// with a modifier the window's shortcuts keep it, Ctrl+J among them.
void LibraryQueueSmokeTest::jOpensFindInQueueFromTheQueue() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers
Item {
    id: harness
    property int opened: 0
    property bool lastAccepted: false
    QtObject {
        id: bridge
        property int queueLength: 5
        property int selectedQueueIndex: -1
        property int playingQueueIndex: -1
        property string playbackState: "Stopped"
        property string currentTrackPath: ""
        function selectQueueIndex(index) { selectedQueueIndex = index }
        function playAt(index) {}
        function togglePlayNext(rows) {}
    }
    Controllers.QueueController {
        id: controller
        uiBridge: bridge
        tagEditorApi: null
        openTagEditorDialog: function() {}
        openFindInQueue: function() { harness.opened += 1 }
        autoCenterSelection: false
    }
    function press(key, modifiers) {
        const event = { key: key, modifiers: modifiers, accepted: false }
        controller.handlePlaylistKeyPress(event)
        lastAccepted = event.accepted
        return controller.isFindInQueueKey({ key: key, modifiers: modifiers })
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    const auto press = [&root](Qt::Key key, Qt::KeyboardModifiers modifiers) {
        QVariant claimed;
        QVERIFY(QMetaObject::invokeMethod(root.data(), "press", Q_RETURN_ARG(QVariant, claimed),
                                          Q_ARG(QVariant, int(key)), Q_ARG(QVariant, modifiers.toInt())));
        // The shortcut override claims the key exactly when the key acts.
        QCOMPARE(claimed.toBool(), root->property("lastAccepted").toBool());
    };
    press(Qt::Key_J, Qt::NoModifier);
    QVERIFY(root->property("lastAccepted").toBool());
    QCOMPARE(root->property("opened").toInt(), 1);
    for (const Qt::KeyboardModifiers modifiers :
         {Qt::KeyboardModifiers(Qt::ShiftModifier), Qt::KeyboardModifiers(Qt::ControlModifier),
          Qt::KeyboardModifiers(Qt::AltModifier), Qt::KeyboardModifiers(Qt::MetaModifier)}) {
        press(Qt::Key_J, modifiers);
        QVERIFY(!root->property("lastAccepted").toBool());
    }
    QCOMPARE(root->property("opened").toInt(), 1);
}

void LibraryQueueSmokeTest::queueRemovalsKeepActionsOnHighlightedRows() {
    QueueRowsModel rows;
    const auto row = [](int number) {
        QueueRowData data;
        data.title = QStringLiteral("Track %1").arg(number);
        data.path = QStringLiteral("/music/%1.flac").arg(number);
        return data;
    };
    const auto load = [&rows, &row](int count) {
        QVector<QueueRowData> initial;
        for (int number = 0; number < count; ++number) {
            initial.push_back(row(number));
        }
        rows.setRows(initial);
    };

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("queueRowsModel"), &rows);
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers
Item {
    id: harness
    property var commands: []
    property alias bridge: bridge
    property alias controller: controller
    QtObject {
        id: bridge
        objectName: "bridge"
        property var queueRows: queueRowsModel
        property int queueLength: 0
        property int selectedQueueIndex: -1
        property int playingQueueIndex: -1
        property string playbackState: "Stopped"
        property string currentTrackPath: ""
        function record(command) { harness.commands = harness.commands.concat([command]) }
        function selectQueueIndex(index) {
            if (index < 0 || index === selectedQueueIndex) return
            selectedQueueIndex = index
            record("select " + index)
        }
        function playAt(index) { record("play " + index) }
        function removeAt(index) { record("remove " + index) }
        function removeIndices(indices) { record("remove " + indices.join(",")) }
        function moveQueue(from, to) { record("move " + from + "," + to) }
        function shiftQueueRows(rows, direction) {
            record("shift " + rows.join(",") + " by " + direction)
        }
        function clearQueue() { record("clear") }
        function queuePathAt(index) { return "" }
    }
    Controllers.QueueController {
        id: controller
        uiBridge: bridge
        tagEditorApi: null
        openTagEditorDialog: function() {}
        autoCenterSelection: false
    }
    // Delete as the focused queue view gets it.
    function pressDelete() {
        controller.handlePlaylistKeyPress({ key: Qt.Key_Delete, modifiers: Qt.NoModifier })
    }
    function pressEnter() {
        controller.handlePlaylistKeyPress({ key: Qt.Key_Return, modifiers: Qt.NoModifier })
    }
    function takeCommands() {
        const taken = harness.commands.join("; ")
        harness.commands = []
        return taken
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *bridge = root->property("bridge").value<QObject *>();
    QObject *controller = root->property("controller").value<QObject *>();
    QVERIFY(bridge != nullptr);
    QVERIFY(controller != nullptr);

    const auto selection = [controller]() {
        QList<int> indices;
        for (const QVariant &value : controller->property("selectedIndices").toList()) {
            indices.push_back(value.toInt());
        }
        return indices;
    };
    const auto call = [&root](const char *method) {
        QVERIFY(QMetaObject::invokeMethod(root.data(), method));
    };
    const auto takeCommands = [&root]() {
        QVariant taken;
        QMetaObject::invokeMethod(root.data(), "takeCommands", Q_RETURN_ARG(QVariant, taken));
        return taken.toString();
    };
    const auto titleAt = [&rows](int index) {
        const QueueRowData *data = rows.rowAt(index);
        return data != nullptr ? data->title : QString{};
    };
    const auto start = [&](int count, const QVariantList &selected, int bridgeSelected) {
        bridge->setProperty("queueLength", count);
        bridge->setProperty("selectedQueueIndex", bridgeSelected);
        load(count);
        QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
            Q_ARG(QVariant, QVariant(selected))));
        controller->setProperty("selectionAnchorIndex", bridgeSelected);
        QVERIFY(QMetaObject::invokeMethod(controller, "handleBridgeSnapshotUpdate"));
        takeCommands();
    };
    // What the backend sends back for a removal, wherever it came from: the
    // selection it remapped, in place before the rows change as
    // BridgeClient does, then the removed ranges last first.
    const auto backendRemove = [&](QList<int> removed) {
        std::sort(removed.begin(), removed.end());
        int length = bridge->property("queueLength").toInt();
        int selected = bridge->property("selectedQueueIndex").toInt();
        if (selected >= 0) {
            const auto below = std::lower_bound(removed.begin(), removed.end(), selected);
            selected -= static_cast<int>(below - removed.begin());
            const int remaining = length - static_cast<int>(removed.size());
            selected = remaining > 0 ? std::min(selected, remaining - 1) : -1;
        }
        bridge->setProperty("selectedQueueIndex", selected);
        for (qsizetype end = removed.size(); end > 0;) {
            qsizetype first = end - 1;
            while (first > 0 && removed[first - 1] == removed[first] - 1) {
                --first;
            }
            const int count = static_cast<int>(end - first);
            length -= count;
            bridge->setProperty("queueLength", length);
            QVERIFY(rows.removeRowsAt(removed[first], count));
            end = first;
        }
    };
    const auto snapshotArrives = [controller]() {
        QVERIFY(QMetaObject::invokeMethod(controller, "handleBridgeSnapshotUpdate"));
    };

    // Deleting the highlighted row highlights the row that moves into its
    // place, the one the backend now has selected.
    start(5, {1}, 1);
    call("pressDelete");
    QCOMPARE(takeCommands(), QStringLiteral("remove 1"));
    // The row stays highlighted until the removal arrives.
    QCOMPARE(selection(), (QList<int>{1}));
    backendRemove({1});
    QCOMPARE(selection(), (QList<int>{1}));
    QCOMPARE(titleAt(1), QStringLiteral("Track 2"));
    // Before the snapshot's notification, Enter and Delete already act on
    // the highlighted row.
    call("pressEnter");
    QCOMPARE(takeCommands(), QStringLiteral("play 1"));
    snapshotArrives();
    QCOMPARE(takeCommands(), QString{});
    QCOMPARE(selection(), (QList<int>{1}));
    call("pressDelete");
    QCOMPARE(takeCommands(), QStringLiteral("remove 1"));
    backendRemove({1});
    snapshotArrives();
    QCOMPARE(selection(), (QList<int>{1}));
    QCOMPARE(titleAt(1), QStringLiteral("Track 3"));
    QCOMPARE(bridge->property("selectedQueueIndex").toInt(), 1);
    QCOMPARE(takeCommands(), QString{});

    // Deleting the last row highlights the new last row.
    start(3, {2}, 2);
    call("pressDelete");
    backendRemove({2});
    QCOMPARE(selection(), (QList<int>{1}));
    snapshotArrives();
    QCOMPARE(takeCommands(), QStringLiteral("remove 2"));
    QCOMPARE(bridge->property("selectedQueueIndex").toInt(), 1);

    // Deleting a multi-selection highlights the row that moves into the
    // place of the first one, and the backend is told so.
    start(6, {1, 3}, 3);
    call("pressDelete");
    QCOMPARE(takeCommands(), QStringLiteral("remove 3,1"));
    backendRemove({1, 3});
    QCOMPARE(selection(), (QList<int>{1}));
    QCOMPARE(titleAt(1), QStringLiteral("Track 2"));
    call("pressEnter");
    QCOMPARE(takeCommands(), QStringLiteral("play 1"));
    snapshotArrives();
    QCOMPARE(takeCommands(), QStringLiteral("select 1"));

    // A removal from elsewhere of one row of a multi-selection keeps the
    // rest. The backend's selection was that row, so it moved to a row
    // that is not highlighted; moving acts on the highlighted rows anyway.
    start(10, {2, 5, 7}, 5);
    backendRemove({5});
    QCOMPARE(selection(), (QList<int>{2, 6}));
    QCOMPARE(bridge->property("selectedQueueIndex").toInt(), 5);
    QVERIFY(QMetaObject::invokeMethod(controller, "moveSelected", Q_ARG(QVariant, 1)));
    QCOMPARE(takeCommands(), QStringLiteral("shift 2,6 by 1"));
    snapshotArrives();
    QCOMPARE(takeCommands(), QStringLiteral("select 6"));
    QCOMPARE(selection(), (QList<int>{2, 6}));
    call("pressDelete");
    QCOMPARE(takeCommands(), QStringLiteral("remove 6,2"));

    // A removal elsewhere keeps the selection on its rows.
    start(6, {3}, 3);
    backendRemove({0});
    QCOMPARE(selection(), (QList<int>{2}));
    QCOMPARE(titleAt(2), QStringLiteral("Track 3"));
    snapshotArrives();
    QCOMPARE(takeCommands(), QString{});
    QCOMPARE(bridge->property("selectedQueueIndex").toInt(), 2);

    // A move from elsewhere carries the highlighted row and the backend's
    // selection along together.
    start(6, {1}, 1);
    bridge->setProperty("selectedQueueIndex", 4);
    QVERIFY(rows.moveRow(1, 4));
    QCOMPARE(selection(), (QList<int>{4}));
    snapshotArrives();
    QCOMPARE(takeCommands(), QString{});
    call("pressEnter");
    QCOMPARE(takeCommands(), QStringLiteral("play 4"));

    // With nothing highlighted, Delete and Enter do nothing, whatever the
    // backend last had selected.
    start(4, {}, 2);
    QCOMPARE(selection(), QList<int>{});
    call("pressDelete");
    call("pressEnter");
    QVERIFY(QMetaObject::invokeMethod(controller, "moveSelected", Q_ARG(QVariant, 1)));
    QCOMPARE(takeCommands(), QString{});
}

void LibraryQueueSmokeTest::queueAutoCenterIsDeferredOffHandlerStack() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    id: harness
    property bool positionViewCalled: false
    property int positionViewIndex: -1

    QtObject {
        id: bridge
        objectName: "bridge"
        property string playbackState: "Playing"
        property string currentTrackPath: "/music/old.flac"
        property int playingQueueIndex: 5
        property int queueLength: 100
        property int selectedQueueIndex: -1
        property bool profileLogsEnabled: false
    }

    QtObject {
        id: stubView
        objectName: "stubView"
        property bool visible: true
        property real rowHeight: 24
        property real height: 400
        property real contentY: 0
        property real contentHeight: 2400
    }

    Controllers.QueueController {
        id: controller
        objectName: "controller"
        uiBridge: bridge
        tagEditorApi: QtObject { function openSelection(sel) { return false } }
        openTagEditorDialog: function() {}
    }

    function triggerTrackChange() {
        bridge.currentTrackPath = "/music/new.flac"
        bridge.playingQueueIndex = 42
        controller.handleSnapshotChanged(stubView)
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    // Initialize controller so it has a lastAutoCenterTrackPath to compare against.
    QObject *controller = root->findChild<QObject *>(QStringLiteral("controller"));
    QVERIFY(controller != nullptr);
    QVERIFY(QMetaObject::invokeMethod(controller, "initializeFromBridge"));

    // Trigger a track change — handleSnapshotChanged detects path changed
    // and should defer scroll via a 0ms Timer.
    QObject *stubView = root->findChild<QObject *>(QStringLiteral("stubView"));
    QVERIFY(stubView != nullptr);
    QCOMPARE(stubView->property("contentY").toDouble(), 0.0);

    QVERIFY(QMetaObject::invokeMethod(root.data(), "triggerTrackChange"));

    // Immediately after handler returns: contentY must NOT have changed yet.
    QCOMPARE(stubView->property("contentY").toDouble(), 0.0);

    // Process the event loop so the 0ms Timer fires.
    // Index 42 * 24px row height = 1008px row top. Since row is below
    // the viewport (400px), contentY should be set to rowBottom - viewHeight
    // = 1008 + 24 - 400 = 632.
    QTRY_VERIFY(stubView->property("contentY").toDouble() > 0.0);
    QCOMPARE(stubView->property("contentY").toDouble(), 632.0);
}

// Helper: create a QueueController + stub view and invoke _containIndex.
// Returns the resulting contentY.
static double invokeContainIndex(
    QQmlApplicationEngine &engine,
    double initialContentY,
    double viewHeight,
    double contentHeight,
    int targetIndex)
{
    QString errorText;
    const QByteArray qml = QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    id: harness

    QtObject {
        id: bridge
        objectName: "bridge"
        property string playbackState: "Playing"
        property string currentTrackPath: "/music/track.flac"
        property int playingQueueIndex: 0
        property int queueLength: 1000
        property int selectedQueueIndex: -1
        property bool profileLogsEnabled: false
    }

    QtObject {
        id: stubView
        objectName: "stubView"
        property bool visible: true
        property real rowHeight: 24
        property real height: 400
        property real contentY: 0
        property real contentHeight: 24000
    }

    Controllers.QueueController {
        id: controller
        objectName: "controller"
        uiBridge: bridge
        tagEditorApi: QtObject { function openSelection(sel) { return false } }
        openTagEditorDialog: function() {}
    }

    function callContainIndex(index) {
        controller._containIndex(stubView, index)
    }
}
)QML");
    QScopedPointer<QObject> root(createHarness(engine, qml, &errorText));
    if (!root) {
        qWarning("invokeContainIndex: %s", qPrintable(errorText));
        return -1.0;
    }
    QObject *view = root->findChild<QObject *>(QStringLiteral("stubView"));
    view->setProperty("contentY", initialContentY);
    view->setProperty("height", viewHeight);
    view->setProperty("contentHeight", contentHeight);
    QMetaObject::invokeMethod(root.data(), "callContainIndex",
        Q_ARG(QVariant, targetIndex));
    return view->property("contentY").toDouble();
}

void LibraryQueueSmokeTest::queueContainIndexSkipsScrollWhenVisible() {
    QQmlApplicationEngine engine;

    // Index 5 → rowTop = 120, rowBottom = 144.
    // Viewport: contentY=100, height=400 → visible range [100, 500].
    // Row is fully inside viewport → contentY must not change.
    const double result = invokeContainIndex(engine,
        /*initialContentY=*/100.0, /*viewHeight=*/400.0,
        /*contentHeight=*/24000.0, /*targetIndex=*/5);
    QCOMPARE(result, 100.0);
}

void LibraryQueueSmokeTest::queueContainIndexScrollsUpWhenAboveViewport() {
    QQmlApplicationEngine engine;

    // Index 2 → rowTop = 48.
    // Viewport: contentY=200, height=400 → visible range [200, 600].
    // Row is above viewport → contentY should snap to rowTop = 48.
    const double result = invokeContainIndex(engine,
        /*initialContentY=*/200.0, /*viewHeight=*/400.0,
        /*contentHeight=*/24000.0, /*targetIndex=*/2);
    QCOMPARE(result, 48.0);
}

void LibraryQueueSmokeTest::queueContainIndexClampsAtListEnd() {
    QQmlApplicationEngine engine;

    // Index 999 → rowTop = 23976, rowBottom = 24000.
    // contentHeight = 24000, viewHeight = 400.
    // maxY = 24000 - 400 = 23600.
    // Target would be rowBottom - viewHeight = 24000 - 400 = 23600.
    // Clamped to maxY = 23600.
    const double result = invokeContainIndex(engine,
        /*initialContentY=*/0.0, /*viewHeight=*/400.0,
        /*contentHeight=*/24000.0, /*targetIndex=*/999);
    QCOMPARE(result, 23600.0);
}

namespace {

QVariantList sampleQueueRows(int count) {
    QVariantList rows;
    for (int i = 0; i < count; ++i) {
        rows.push_back(QVariantMap{
            {QStringLiteral("title"), QStringLiteral("Track %1").arg(i)},
            {QStringLiteral("artist"), QStringLiteral("Artist")},
            {QStringLiteral("album"), QStringLiteral("Album")},
            {QStringLiteral("lengthText"), QStringLiteral("1:00")},
        });
    }
    return rows;
}

int callIntFunction(QObject *object, const char *function) {
    QVariant result;
    if (!QMetaObject::invokeMethod(object, function, Q_RETURN_ARG(QVariant, result))) {
        return -2;
    }
    return result.toInt();
}

} // namespace

// The queue's rows, the library's and their keys in the main window, each
// group in a window of its own. Each check sets the rows it needs.
void LibraryQueueSmokeTest::mainWindowQueueAnswersTheWheelTheKeysAndUndo() {
    MainWindowFixture main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkWheelScrollsListsByTheWheelDelta(main.window); },
               [&] { checkQueueKeysReachBothEndsAndOpenTheContextMenu(main.window); },
               [&] { checkDeleteRemovesQueueTracksOnlyWhileTheQueueHasFocus(main.window); },
               [&] { checkQueueChangesShowNoNoticeAndEditUndoRestoresThem(main.window); },
               [&] { checkCtrlZUndoesAQueueChangeAsSearchFadesOut(main.window); },
               [&] { checkCtrlZWalksTheHistoryBackAndCtrlShiftZForward(main.window); }});
}

// The rows first, from an empty library, as the app starts.
void LibraryQueueSmokeTest::mainWindowLibraryLaysOutItsRowsAndAnswersTheKeys() {
    MainWindowFixture main;
    QVERIFY2(main.window != nullptr, "Main.qml failed to show");
    runInTurn({[&] { checkLibraryRowsLayOutTheirYearsWithoutWarnings(main.window, main.libraryModel); },
               [&] {
                   // The view done with the rows it was making: Qt warns
                   // when it cancels one the tree no longer has.
                   QVERIFY(finishIncubation(main.engine));
                   checkLibraryKeysReachBothEndsAndOpenTheContextMenu(main.window, main.libraryModel);
               },
               [&] { checkAClickBelowTheLibraryRowsOrEscapeClearsTheSelection(main.window, main.libraryModel); }});
}

void LibraryQueueSmokeTest::checkWheelScrollsListsByTheWheelDelta(QQuickWindow *window) {
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    QVERIFY(bridge != nullptr);
    bridge->setProperty("queueRows", sampleQueueRows(300));
    auto *view = window->findChild<QQuickItem *>(QStringLiteral("playlistView"));
    QVERIFY(view != nullptr);
    QTRY_VERIFY(view->property("contentHeight").toReal() > view->height() * 3);
    const QPointF center = view->mapToScene(QPointF(view->width() / 2, view->height() / 2));
    const auto contentY = [view]() { return view->property("contentY").toReal(); };
    // The rows' height follows the font size.
    const qreal rowHeight = view->property("rowHeight").toReal();
    QVERIFY(rowHeight > 0);

    // A touchpad reports the pixels to scroll, along with an angle that
    // is a small part of a notch. The list scrolls by the pixels.
    qreal before = contentY();
    QVERIFY(sendWheel(window, center, QPoint(0, -3), QPoint(0, -24)));
    QCOMPARE(contentY() - before, 3.0);

    // A high-resolution wheel reports an eighth of a notch; a notch
    // scrolls three rows.
    before = contentY();
    QVERIFY(sendWheel(window, center, QPoint(), QPoint(0, -15)));
    QVERIFY2(std::abs(contentY() - before - 3 * rowHeight / 8) <= 1.0,
             qPrintable(QStringLiteral("scrolled %1").arg(contentY() - before)));

    // Steps smaller than a pixel add up instead of being rounded away.
    before = contentY();
    for (int i = 0; i < 10; ++i) {
        QVERIFY(sendWheel(window, center, QPoint(), QPoint(0, -2)));
    }
    QVERIFY2(std::abs(contentY() - before - rowHeight / 2) <= 1.0,
             qPrintable(QStringLiteral("scrolled %1").arg(contentY() - before)));

    // Scrolling back up works the same way.
    before = contentY();
    QVERIFY(sendWheel(window, center, QPoint(0, 5), QPoint(0, 40)));
    QVERIFY(std::abs(before - contentY() - 5.0) <= 1.0);

    // Horizontal scrolling does not scroll the list.
    before = contentY();
    sendWheel(window, center, QPoint(), QPoint(-120, 0));
    QCOMPARE(contentY(), before);
}

void LibraryQueueSmokeTest::checkQueueKeysReachBothEndsAndOpenTheContextMenu(QQuickWindow *window) {
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    bridge->setProperty("queueRows", sampleQueueRows(300));
    bridge->setProperty("queueLength", 300);
    QObject *controller = window->findChild<QObject *>(QStringLiteral("queueController"));
    auto *view = window->findChild<QQuickItem *>(QStringLiteral("playlistView"));
    QVERIFY(controller != nullptr && view != nullptr);
    QTRY_COMPARE(bridge->property("queueLength").toInt(), 300);
    QVERIFY(QMetaObject::invokeMethod(view, "forceActiveFocus"));
    QTRY_VERIFY(view->hasActiveFocus());

    QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_End);
    QTRY_COMPARE(callIntFunction(controller, "primarySelectedIndex"), 299);
    QTest::keyClick(window, Qt::Key_Home);
    QTRY_COMPARE(callIntFunction(controller, "primarySelectedIndex"), 0);

    // The menu's fades in animation time, each to its end.
    SteppedAnimationDriver animations;
    const auto settle = [&animations] { (void)animations.step(1000); };
    const auto menuVisible = [window] { return anyMenuVisible(window, QStringLiteral("playlistContextMenu")); };
    QVERIFY(!menuVisible());
    QTest::keyClick(window, Qt::Key_Menu);
    settle();
    QTRY_VERIFY(menuVisible());
    // Under the selected row, at its title's left edge, clear of the
    // pane's seam (at the row's start it lay against it).
    QObject *menu = window->findChild<QObject *>(QStringLiteral("playlistContextMenu"));
    QVERIFY(menu != nullptr);
    auto *anchor = menu->property("pointAnchor").value<QQuickItem *>();
    QVERIFY(anchor != nullptr);
    QQuickItem *row = nullptr;
    QVERIFY(QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, 0)));
    QVERIFY(row != nullptr);
    QCOMPARE(anchor->parentItem(), row);
    auto *title = row->findChild<QQuickItem *>(QStringLiteral("queueCell_title"));
    QVERIFY(title != nullptr);
    QCOMPARE(anchor->mapToScene(QPointF()), title->mapToScene(QPointF(0, row->height() - title->y())));
    QTest::keyClick(window, Qt::Key_Escape);
    settle();
    QTRY_VERIFY(!menuVisible());
    QTRY_VERIFY(view->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_F10, Qt::ShiftModifier);
    settle();
    QTRY_VERIFY(menuVisible());
    QTest::keyClick(window, Qt::Key_Escape);
    settle();
    QTRY_VERIFY(!menuVisible());
}

void LibraryQueueSmokeTest::checkLibraryKeysReachBothEndsAndOpenTheContextMenu(QQuickWindow *window,
                                                                                LibraryTreeModel &libraryModel) {
    libraryModel.setExpandedKeys(QStringList{
        QStringLiteral("artist|Artist A"),
        QStringLiteral("album|Artist A|Album A"),
    });
    libraryModel.setLibraryTreeFromBinary(sampleArtistAlbumTreeBinary());
    QTRY_COMPARE(libraryModel.rowCount(), 3);
    auto *libraryView = qvariant_cast<QQuickItem *>(window->property("libraryViewRef"));
    QObject *library = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QVERIFY(libraryView != nullptr && library != nullptr);
    QVERIFY(QMetaObject::invokeMethod(libraryView, "forceActiveFocus"));
    QTRY_VERIFY(libraryView->hasActiveFocus());
    QVERIFY(QMetaObject::invokeMethod(library, "selectIndex", Q_ARG(QVariant, 0)));
    const auto current = [library]() {
        return callIntFunction(library, "currentSelectionIndex");
    };
    // The rows share one context menu, which every row opens.
    const auto rowMenuVisible = [window]() {
        return anyMenuVisible(window, QStringLiteral("libraryContextMenu"));
    };
    const auto selectedCount = [&libraryModel]() {
        return libraryModel.selectionCount();
    };

    QTest::keyClick(window, Qt::Key_End);
    QTRY_COMPARE(current(), 2);
    QTest::keyClick(window, Qt::Key_Home);
    QTRY_COMPARE(current(), 0);
    // A page is more than these three rows.
    QTest::keyClick(window, Qt::Key_PageDown);
    QTRY_COMPARE(current(), 2);
    QTest::keyClick(window, Qt::Key_PageUp);
    QTRY_COMPARE(current(), 0);
    QTest::keyClick(window, Qt::Key_End, Qt::ShiftModifier);
    QTRY_COMPARE(selectedCount(), 3);
    QTest::keyClick(window, Qt::Key_Home);
    QTRY_COMPARE(selectedCount(), 1);

    // The menu's fades in animation time, each to its end.
    SteppedAnimationDriver animations;
    const auto settle = [&animations] { (void)animations.step(1000); };
    QVERIFY(!rowMenuVisible());
    QTest::keyClick(window, Qt::Key_Menu);
    settle();
    QTRY_VERIFY(rowMenuVisible());
    QTest::keyClick(window, Qt::Key_Escape);
    settle();
    QTRY_VERIFY(!rowMenuVisible());
    QTRY_VERIFY(libraryView->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_F10, Qt::ShiftModifier);
    settle();
    QTRY_VERIFY(rowMenuVisible());
    QTest::keyClick(window, Qt::Key_Escape);
    settle();
    QTRY_VERIFY(!rowMenuVisible());
}

// A click or right-click below the library's last row, or Escape, clears
// its selection and opens no menu; Ctrl and Shift keep it. The keys go on
// from the row they were on.
void LibraryQueueSmokeTest::checkAClickBelowTheLibraryRowsOrEscapeClearsTheSelection(QQuickWindow *window,
                                                                                      LibraryTreeModel &libraryModel) {
    libraryModel.setExpandedKeys(QStringList{
        QStringLiteral("artist|Artist A"),
        QStringLiteral("album|Artist A|Album A"),
    });
    libraryModel.setLibraryTreeFromBinary(sampleArtistAlbumTreeBinary());
    QTRY_COMPARE(libraryModel.rowCount(), 3);
    auto *view = qvariant_cast<QQuickItem *>(window->property("libraryViewRef"));
    QObject *library = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QVERIFY(view != nullptr && library != nullptr);
    QTRY_VERIFY(!queueRowPoint(view, 2, 0.5).isNull());
    // The empty area below the rows.
    const QPoint empty = view->mapToScene(QPointF(view->width() / 2, view->height() - 4)).toPoint();
    QVERIFY(queueRowPoint(view, 2, 1.0).y() < empty.y() - 4);
    const auto selectedCount = [&libraryModel] { return libraryModel.selectionCount(); };
    const auto currentKey = [library] { return library->property("currentRowKey").toString(); };
    const auto current = [library] { return callIntFunction(library, "currentSelectionIndex"); };
    const auto rowMenuVisible = [window] { return anyMenuVisible(window, QStringLiteral("libraryContextMenu")); };

    // Rows 0 and 1 are selected; row 0 is the one the keys are on.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, queueRowPoint(view, 0, 0.5));
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, queueRowPoint(view, 1, 0.5));
    QTRY_COMPARE(selectedCount(), 2);
    QTRY_VERIFY(view->hasActiveFocus());
    const QString keyRow = currentKey();
    QCOMPARE(current(), 0);

    // Ctrl and Shift keep the selection.
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, empty);
    QCOMPARE(selectedCount(), 2);
    QTest::mouseClick(window, Qt::LeftButton, Qt::ShiftModifier, empty);
    QCOMPARE(selectedCount(), 2);

    // A plain click clears it; the keys stay on their row, and go on from it.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, empty);
    QCOMPARE(selectedCount(), 0);
    QCOMPARE(currentKey(), keyRow);
    QCOMPARE(current(), 0);
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(current(), 1);
    QCOMPARE(selectedCount(), 1);

    // So does a right-click, which opens no menu.
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, empty);
    QCOMPARE(selectedCount(), 0);
    QCOMPARE(current(), 1);
    QCoreApplication::processEvents();
    QVERIFY(!rowMenuVisible());

    // And Escape.
    QTest::keyClick(window, Qt::Key_End, Qt::ShiftModifier);
    QTRY_COMPARE(selectedCount(), 2);
    const QString endRow = currentKey();
    QTest::keyClick(window, Qt::Key_Escape);
    QCOMPARE(selectedCount(), 0);
    QCOMPARE(currentKey(), endRow);
    QTest::keyClick(window, Qt::Key_Up);
    QTRY_COMPARE(selectedCount(), 1);
    QCOMPARE(current(), 1);
}

namespace {

// Artists with two albums each, one with a year and one without, and
// `tracksPerAlbum` tracks in each: the delegates the view reuses go from
// rows with a year to rows without one.
QByteArray artistsWithDatedAndUndatedAlbumsBinary(int artistCount, int tracksPerAlbum) {
    QVector<BinaryTreeRow> rows;
    for (int artist = 1; artist <= artistCount; ++artist) {
        const QString name = QStringLiteral("Artist %1").arg(artist, 2, 10, QLatin1Char('0'));
        const QString artistPath = QStringLiteral("/music/") + name;
        rows.push_back(BinaryTreeRow{1, 0, -1, 0, 2, name + QStringLiteral(" (2)"),
            QStringLiteral("artist|%1").arg(name), name, artistPath, {}, {}, {}});
        for (int album = 1; album <= 2; ++album) {
            // A long title, which a narrow pane elides before the year.
            const QString albumName = QStringLiteral("Album %1 With A Title Long Enough To Elide").arg(album);
            const QString albumPath = artistPath + QStringLiteral("/Album %1").arg(album);
            BinaryTreeRow albumRow{2, 1, -1, 0, static_cast<quint32>(tracksPerAlbum), albumName,
                QStringLiteral("album|%1|%2").arg(name, albumName), name, albumPath, {}, {}, {}};
            albumRow.year = album == 1 ? 1980 + artist : 0;
            rows.push_back(albumRow);
            for (int track = 1; track <= tracksPerAlbum; ++track) {
                const QString path = albumPath + QStringLiteral("/%1.flac").arg(track, 2, 10, QLatin1Char('0'));
                rows.push_back(BinaryTreeRow{4, 2, -1, static_cast<quint32>(track), 0,
                    QStringLiteral("%1 - Track").arg(track, 2, 10, QLatin1Char('0')),
                    QStringLiteral("track|%1").arg(path), name, path, {}, path, QStringList{path}});
            }
        }
    }
    return encodeRows(rows);
}

QStringList datedAndUndatedAlbumKeys(int artistCount) {
    QStringList keys;
    for (int artist = 1; artist <= artistCount; ++artist) {
        const QString name = QStringLiteral("Artist %1").arg(artist, 2, 10, QLatin1Char('0'));
        keys.push_back(QStringLiteral("artist|%1").arg(name));
        for (int album = 1; album <= 2; ++album) {
            keys.push_back(QStringLiteral("album|%1|Album %2 With A Title Long Enough To Elide").arg(name).arg(album));
        }
    }
    return keys;
}

} // namespace

// The rows lay out their years and titles without a QML warning, such as a
// binding loop, with and without a year, collapsed and expanded, and in a
// narrow pane (#474). The year stays right-aligned at the scrollbar lane,
// and the title ends before it.
void LibraryQueueSmokeTest::checkLibraryRowsLayOutTheirYearsWithoutWarnings(QQuickWindow *window,
                                                                            LibraryTreeModel &libraryModel) {
    constexpr int artistCount = 24;
    constexpr int tracksPerAlbum = 3;
    auto *libraryView = qvariant_cast<QQuickItem *>(window->property("libraryViewRef"));
    QVERIFY(libraryView != nullptr);
    QVERIFY2(takeCapturedMessagesText().isEmpty(), "the window warned before the rows came");

    // The pane's warnings so far, with the phase that caused them.
    QStringList warnings;
    const auto collect = [&warnings](const char *phase) {
        QStringList lines = takeCapturedMessagesText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        lines.removeDuplicates();
        if (!lines.isEmpty()) {
            warnings << QStringLiteral("%1: %2").arg(QLatin1String(phase), lines.join(QLatin1Char('\n')));
        }
    };
    // The next frame: the view lays out its rows when the window polishes.
    QSignalSpy frames(window, &QQuickWindow::frameSwapped);
    const auto settle = [window, &frames]() {
        frames.clear();
        window->update();
        QVERIFY(frames.wait(5000));
    };
    // Every row from top to bottom, and back, so the view reuses its
    // delegates for rows of each kind.
    const auto scrollThrough = [&]() {
        const qreal step = std::max<qreal>(1.0, libraryView->height() / 2.0);
        for (qreal y = 0.0;; y += step) {
            const qreal end = libraryView->property("contentHeight").toReal() - libraryView->height();
            libraryView->setProperty("contentY", std::min(y, std::max<qreal>(0.0, end)));
            settle();
            if (y >= end) {
                break;
            }
        }
        libraryView->setProperty("contentY", 0.0);
        settle();
    };
    // The visible rows with a year: every year ends the same distance,
    // the scrollbar lane and the inset, before its row's right end, and its
    // title ends before it.
    qreal yearRightGap = -1.0;
    const auto checkRowGeometry = [libraryView, &yearRightGap]() -> QString {
        const qreal rowInset = 12.0;
        int dated = 0;
        for (QQuickItem *row : visibleItemsNamed(libraryView, QStringLiteral("libraryRow"))) {
            QQuickItem *year = nullptr;
            QQuickItem *title = nullptr;
            // The row's drawing, under the clip it has while it folds.
            auto *content = row->findChild<QQuickItem *>(QStringLiteral("libraryRowContent"));
            if (content == nullptr) {
                return QStringLiteral("a row without its content");
            }
            for (QQuickItem *child : content->childItems()) {
                if (child->objectName() == QLatin1String("libraryRowYear")) {
                    year = child;
                } else if (child->objectName() == QLatin1String("libraryRowTitle")) {
                    title = child;
                }
            }
            if (year == nullptr || title == nullptr) {
                return QStringLiteral("a row without its year or title");
            }
            const QString yearText = year->property("text").toString();
            if (!year->isVisible()) {
                // A row without a year: its title reaches the year's place.
                if (!yearText.isEmpty()) {
                    return QStringLiteral("a hidden year with text %1").arg(yearText);
                }
                continue;
            }
            ++dated;
            if (yearText.size() != 4 || year->width() < 1.0) {
                return QStringLiteral("a year %1 of width %2").arg(yearText).arg(year->width());
            }
            const qreal gap = row->width() - (year->x() + year->width());
            if (yearRightGap < 0.0) {
                yearRightGap = gap;
            }
            if (gap <= rowInset || !qFuzzyCompare(gap, yearRightGap)) {
                return QStringLiteral("year %1 ends %2 px before its row's end, not %3")
                    .arg(yearText).arg(gap).arg(yearRightGap);
            }
            if (title->x() + title->width() > year->x()) {
                return QStringLiteral("a title overlapping year %1").arg(yearText);
            }
        }
        return dated > 0 ? QString() : QStringLiteral("no row with a year");
    };

    libraryModel.setExpandedKeys(datedAndUndatedAlbumKeys(artistCount));
    QVERIFY(applyLibraryTree(libraryModel, artistsWithDatedAndUndatedAlbumsBinary(artistCount, tracksPerAlbum)));
    QTRY_COMPARE(libraryModel.rowCount(), artistCount * (1 + 2 * (1 + tracksPerAlbum)));
    settle();
    collect("expanded");
    QCOMPARE(checkRowGeometry(), QString());
    scrollThrough();
    collect("scrolled expanded");

    // Collapsed albums: every album row shows, with and without a year.
    QStringList artistsOnly;
    for (int artist = 1; artist <= artistCount; ++artist) {
        artistsOnly << QStringLiteral("artist|Artist %1").arg(artist, 2, 10, QLatin1Char('0'));
    }
    libraryModel.setExpandedKeys(artistsOnly);
    QTRY_COMPARE(libraryModel.rowCount(), artistCount * 3);
    settle();
    collect("albums collapsed");
    QCOMPARE(checkRowGeometry(), QString());
    scrollThrough();
    collect("scrolled collapsed");

    // A narrow pane elides the titles before their years.
    const int wideWidth = window->width();
    window->resize(480, window->height());
    settle();
    collect("narrow");
    QCOMPARE(checkRowGeometry(), QString());
    const QList<QQuickItem *> titles = visibleItemsNamed(libraryView, QStringLiteral("libraryRowTitle"));
    QVERIFY(std::any_of(titles.cbegin(), titles.cend(), [](QQuickItem *title) {
        return title->property("truncated").toBool();
    }));
    scrollThrough();
    collect("scrolled narrow");

    // Expanded again in the narrow pane, then wide again.
    libraryModel.setExpandedKeys(datedAndUndatedAlbumKeys(artistCount));
    QTRY_COMPARE(libraryModel.rowCount(), artistCount * (1 + 2 * (1 + tracksPerAlbum)));
    settle();
    collect("expanded narrow");
    QCOMPARE(checkRowGeometry(), QString());
    scrollThrough();
    collect("scrolled expanded narrow");
    window->resize(wideWidth, window->height());
    settle();
    collect("wide again");
    QCOMPARE(checkRowGeometry(), QString());

    QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(QLatin1Char('\n'))));
}

namespace {

QStringList queueCommands(QObject *bridge) {
    return bridge->property("queueCommands").toStringList();
}

} // namespace

void LibraryQueueSmokeTest::checkDeleteRemovesQueueTracksOnlyWhileTheQueueHasFocus(QQuickWindow *window) {
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    bridge->setProperty("queueCommands", QStringList{});
    bridge->setProperty("queueRows", sampleQueueRows(5));
    bridge->setProperty("queueLength", 5);
    QObject *controller = window->findChild<QObject *>(QStringLiteral("queueController"));
    auto *queueView = window->findChild<QQuickItem *>(QStringLiteral("playlistView"));
    auto *libraryView = qvariant_cast<QQuickItem *>(window->property("libraryViewRef"));
    QVERIFY(controller != nullptr && queueView != nullptr && libraryView != nullptr);
    QVERIFY(QMetaObject::invokeMethod(controller, "setSingleSelection", Q_ARG(QVariant, 1)));

    // The library has focus, as after a click on one of its rows: Delete
    // leaves the queue alone, also with every queue row highlighted.
    QVERIFY(QMetaObject::invokeMethod(libraryView, "forceActiveFocus"));
    QTRY_VERIFY(libraryView->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Delete);
    QVERIFY(QMetaObject::invokeMethod(controller, "selectAllItems"));
    QTest::keyClick(window, Qt::Key_Delete);
    QCoreApplication::processEvents();
    QCOMPARE(queueCommands(bridge), QStringList{});

    // So does a text field.
    QObject *search = nullptr;
    for (QObject *action : window->findChildren<QObject *>()) {
        if (action->property("text").toString() == QStringLiteral("&Find in Library…")) {
            search = action;
            break;
        }
    }
    QVERIFY(search != nullptr);
    // The search's fades in animation time, each to its end.
    std::optional<SteppedAnimationDriver> animations(std::in_place);
    const auto settle = [&animations] { (void)animations->step(1000); };
    QVERIFY(QMetaObject::invokeMethod(search, "trigger"));
    auto *field = window->findChild<QQuickItem *>(QStringLiteral("globalSearchQueryField"));
    QVERIFY(field != nullptr);
    settle();
    QTRY_VERIFY(field->hasActiveFocus());
    QTest::keyClick(window, 'a');
    QTest::keyClick(window, Qt::Key_Home);
    QTest::keyClick(window, Qt::Key_Delete);
    QTRY_COMPARE(field->property("text").toString(), QString());
    QTest::keyClick(window, Qt::Key_Escape);
    QCOMPARE(queueCommands(bridge), QStringList{});
    // Closed to the end of its fade, which gives the focus back, before
    // the next check.
    settle();
    QTRY_VERIFY(popupsSettled());
    animations.reset();

    // With the queue focused, Delete removes the highlighted rows.
    QVERIFY(QMetaObject::invokeMethod(controller, "setSingleSelection", Q_ARG(QVariant, 1)));
    QVERIFY(QMetaObject::invokeMethod(queueView, "forceActiveFocus"));
    QTRY_VERIFY(queueView->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Delete);
    QCOMPARE(queueCommands(bridge), QStringList{QStringLiteral("remove 1")});
    // No action takes Delete from the window: the queue's context menu
    // shows it beside Remove from Queue without taking it.
    for (QObject *object : window->findChildren<QObject *>()) {
        if (object->inherits("QQuickAction")) {
            // A ShortcutAction's keys are its bindings, which the window
            // takes.
            QStringList keys = object->property("keyBindings").toStringList();
            keys << object->property("shortcut").value<QKeySequence>().toString();
            for (const QString &key : std::as_const(keys)) {
                QVERIFY2(QKeySequence(key) != QKeySequence(QKeySequence::Delete),
                         qPrintable(object->property("text").toString()));
            }
        }
    }
    QObject *remove = window->findChild<QObject *>(QStringLiteral("queueRemoveItem"));
    QVERIFY(remove != nullptr);
    QVERIFY(qvariant_cast<QObject *>(remove->property("action")) == nullptr);
}

void LibraryQueueSmokeTest::checkQueueChangesShowNoNoticeAndEditUndoRestoresThem(QQuickWindow *window) {
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    bridge->setProperty("queueCommands", QStringList{});
    bridge->setProperty("queueRows", sampleQueueRows(5));
    bridge->setProperty("queueLength", 5);
    QObject *controller = window->findChild<QObject *>(QStringLiteral("queueController"));
    QObject *undoAction = window->findChild<QObject *>(QStringLiteral("undoQueueChangeAction"));
    auto *queueView = window->findChild<QQuickItem *>(QStringLiteral("playlistView"));
    QVERIFY(controller != nullptr && undoAction != nullptr && queueView != nullptr);
    QObject *undoMenuItem = nullptr;
    for (QObject *object : window->findChildren<QObject *>()) {
        if (object->inherits("QQuickMenuItem")
            && qvariant_cast<QObject *>(object->property("action")) == undoAction) {
            undoMenuItem = object;
            break;
        }
    }
    QVERIFY(undoMenuItem != nullptr);
    QVERIFY(!undoMenuItem->property("enabled").toBool());
    QCOMPARE(undoMenuItem->property("text").toString(), QStringLiteral("&Undo"));

    // The queue keeps its height: nothing takes its place for a change.
    const qreal queueHeight = queueView->height();
    QVERIFY(queueHeight > 0);
    const auto expectNoNotice = [&]() {
        QVERIFY(window->findChild<QObject *>(QStringLiteral("queueUndoNotice")) == nullptr);
        QVERIFY(window->findChild<QObject *>(QStringLiteral("queueUndoButton")) == nullptr);
        QVERIFY(window->findChild<QObject *>(QStringLiteral("queueUndoDismissButton")) == nullptr);
        QCOMPARE(queueView->height(), queueHeight);
    };
    const auto offerUndo = [&](int kind, double id) {
        bridge->setProperty("queueUndoKind", kind);
        bridge->setProperty("queueUndoId", id);
    };
    const auto takeBackOffer = [&]() {
        bridge->setProperty("queueUndoKind", int(BinaryBridgeCodec::QueueUndoNone));
        bridge->setProperty("queueUndoId", 0.0);
    };

    QVERIFY(QMetaObject::invokeMethod(controller, "setSingleSelection", Q_ARG(QVariant, 1)));
    QVERIFY(QMetaObject::invokeMethod(controller, "toggleSelection", Q_ARG(QVariant, 3)));
    QVERIFY(QMetaObject::invokeMethod(queueView, "forceActiveFocus"));
    QTRY_VERIFY(queueView->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Delete);
    QCOMPARE(queueCommands(bridge), QStringList{QStringLiteral("remove 3,1")});
    // The backend removed the rows and offers to undo it.
    bridge->setProperty("queueRows", sampleQueueRows(3));
    bridge->setProperty("queueLength", 3);
    offerUndo(2, 7.0);
    expectNoNotice();
    QVERIFY(undoMenuItem->property("enabled").toBool());
    QCOMPARE(undoMenuItem->property("text").toString(), QStringLiteral("&Undo Remove from Queue"));
    QVERIFY(QMetaObject::invokeMethod(undoAction, "trigger"));
    QCOMPARE(queueCommands(bridge).last(), QStringLiteral("undo 7"));
    // The rows come back, and with them their highlight.
    bridge->setProperty("queueRows", sampleQueueRows(5));
    bridge->setProperty("queueLength", 5);
    takeBackOffer();
    QVERIFY(QMetaObject::invokeMethod(bridge, "queueUndoRestored",
        Q_ARG(QVariant, QVariant(QVariantList{1, 3}))));
    QCOMPARE(controller->property("selectedIndices").toList(), (QVariantList{1, 3}));
    QVERIFY(!undoMenuItem->property("enabled").toBool());

    // Clear Playlist, from the menu and from Ctrl+Z.
    offerUndo(1, 8.0);
    expectNoNotice();
    QVERIFY(undoMenuItem->property("enabled").toBool());
    QCOMPARE(undoMenuItem->property("text").toString(), QStringLiteral("&Undo Clear Queue"));
    QVERIFY(QMetaObject::invokeMethod(undoAction, "trigger"));
    QCOMPARE(queueCommands(bridge).last(), QStringLiteral("undo 8"));
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(queueCommands(bridge).last(), QStringLiteral("undo 8"));
    QCOMPARE(queueCommands(bridge).count(QStringLiteral("undo 8")), 2);

    // A replaced queue, from the menu and from Ctrl+Z.
    offerUndo(3, 9.0);
    expectNoNotice();
    QVERIFY(undoMenuItem->property("enabled").toBool());
    QCOMPARE(undoMenuItem->property("text").toString(), QStringLiteral("&Undo Replace Queue"));
    QVERIFY(QMetaObject::invokeMethod(undoAction, "trigger"));
    QCOMPARE(queueCommands(bridge).last(), QStringLiteral("undo 9"));
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(queueCommands(bridge).count(QStringLiteral("undo 9")), 2);

    // Moved rows go back the same way, where they were and selected.
    offerUndo(int(BinaryBridgeCodec::QueueUndoMoved), 10.0);
    expectNoNotice();
    QVERIFY(undoMenuItem->property("enabled").toBool());
    QCOMPARE(undoMenuItem->property("text").toString(), QStringLiteral("&Undo Move in Queue"));
    QVERIFY(QMetaObject::invokeMethod(queueView, "forceActiveFocus"));
    QTRY_VERIFY(queueView->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(queueCommands(bridge).last(), QStringLiteral("undo 10"));
    takeBackOffer();
    QVERIFY(QMetaObject::invokeMethod(bridge, "queueUndoRestored",
        Q_ARG(QVariant, QVariant(QVariantList{0, 2}))));
    QCOMPARE(controller->property("selectedIndices").toList(), (QVariantList{0, 2}));
    QVERIFY(!undoMenuItem->property("enabled").toBool());
    QCOMPARE(undoMenuItem->property("text").toString(), QStringLiteral("&Undo"));

    // The undo leaves the move to redo, from Ctrl+Shift+Z, which selects
    // the rows where they went again.
    QObject *redoAction = window->findChild<QObject *>(QStringLiteral("redoQueueChangeAction"));
    QVERIFY(redoAction != nullptr);
    QVERIFY(!redoAction->property("enabled").toBool());
    bridge->setProperty("queueRedoKind", int(BinaryBridgeCodec::QueueUndoMoved));
    bridge->setProperty("queueRedoId", 11.0);
    expectNoNotice();
    QVERIFY(redoAction->property("enabled").toBool());
    QCOMPARE(redoAction->property("text").toString(), QStringLiteral("&Redo Move in Queue"));
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(queueCommands(bridge).last(), QStringLiteral("redo 11"));
    bridge->setProperty("queueRedoKind", int(BinaryBridgeCodec::QueueUndoNone));
    bridge->setProperty("queueRedoId", 0.0);
    offerUndo(int(BinaryBridgeCodec::QueueUndoMoved), 12.0);
    QVERIFY(QMetaObject::invokeMethod(bridge, "queueUndoRestored",
        Q_ARG(QVariant, QVariant(QVariantList{3, 4}))));
    QCOMPARE(controller->property("selectedIndices").toList(), (QVariantList{3, 4}));
    QVERIFY(!redoAction->property("enabled").toBool());
    QCOMPARE(redoAction->property("text").toString(), QStringLiteral("&Redo"));

    // A text field keeps Ctrl+Z and Ctrl+Shift+Z for its own text.
    bridge->setProperty("queueRedoKind", int(BinaryBridgeCodec::QueueUndoMoved));
    bridge->setProperty("queueRedoId", 13.0);
    QObject *search = window->findChild<QObject *>(QStringLiteral("findAction"));
    QVERIFY(search != nullptr);
    QVERIFY(QMetaObject::invokeMethod(search, "trigger"));
    auto *field = window->findChild<QQuickItem *>(QStringLiteral("globalSearchQueryField"));
    QVERIFY(field != nullptr);
    QTRY_VERIFY(field->hasActiveFocus());
    const qsizetype sent = queueCommands(bridge).size();
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(queueCommands(bridge).size(), sent);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(popupsSettled());
    takeBackOffer();
    bridge->setProperty("queueRedoKind", int(BinaryBridgeCodec::QueueUndoNone));
    bridge->setProperty("queueRedoId", 0.0);
}

// Search closes and fades out: the window's shortcuts work at once, so
// Ctrl+Z undoes a queue change while the palette still fades.
void LibraryQueueSmokeTest::checkCtrlZUndoesAQueueChangeAsSearchFadesOut(QQuickWindow *window) {
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    bridge->setProperty("queueCommands", QStringList{});
    bridge->setProperty("queueRows", sampleQueueRows(5));
    bridge->setProperty("queueLength", 5);
    QObject *controller = window->findChild<QObject *>(QStringLiteral("queueController"));
    QObject *search = window->findChild<QObject *>(QStringLiteral("findAction"));
    QObject *dialog = window->findChild<QObject *>(QStringLiteral("globalSearchDialog"));
    auto *queueView = window->findChild<QQuickItem *>(QStringLiteral("playlistView"));
    QVERIFY(controller != nullptr && search != nullptr && dialog != nullptr && queueView != nullptr);
    QVERIFY(QMetaObject::invokeMethod(controller, "setSingleSelection", Q_ARG(QVariant, 1)));
    QVERIFY(QMetaObject::invokeMethod(queueView, "forceActiveFocus"));
    QTRY_VERIFY(queueView->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Delete);
    QCOMPARE(queueCommands(bridge), QStringList{QStringLiteral("remove 1")});
    // The backend removed the row and offers to undo it.
    bridge->setProperty("queueRows", sampleQueueRows(4));
    bridge->setProperty("queueLength", 4);
    bridge->setProperty("queueUndoKind", 2);
    bridge->setProperty("queueUndoId", 12.0);

    // Search opens and closes with its fade, in animation time.
    QVERIFY(dialog->property("fadeDuration").toInt() > 0);
    std::optional<SteppedAnimationDriver> animations(std::in_place);
    QVERIFY(QMetaObject::invokeMethod(search, "trigger"));
    auto *field = window->findChild<QQuickItem *>(QStringLiteral("globalSearchQueryField"));
    QVERIFY(field != nullptr);
    (void)animations->step(1000);
    QTRY_VERIFY(field->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Escape);
    QVERIFY2(dialog->property("visible").toBool(), "search has no fade to close with");

    // Ctrl+Z at once, as the palette fades out.
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(queueCommands(bridge).last(), QStringLiteral("undo 12"));
    QVERIFY(dialog->property("visible").toBool());

    (void)animations->step(1000);
    QTRY_VERIFY(popupsSettled());
    animations.reset();
    bridge->setProperty("queueUndoKind", int(BinaryBridgeCodec::QueueUndoNone));
    bridge->setProperty("queueUndoId", 0.0);
}

// The backend keeps a history of queue changes: Ctrl+Z undoes them one
// after another, latest first, each named in the Edit menu, and Ctrl+Shift+Z
// redoes them in order. Each key sends the step the backend offers then.
void LibraryQueueSmokeTest::checkCtrlZWalksTheHistoryBackAndCtrlShiftZForward(QQuickWindow *window) {
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    bridge->setProperty("queueCommands", QStringList{});
    bridge->setProperty("queueRows", sampleQueueRows(5));
    bridge->setProperty("queueLength", 5);
    QObject *undoAction = window->findChild<QObject *>(QStringLiteral("undoQueueChangeAction"));
    QObject *redoAction = window->findChild<QObject *>(QStringLiteral("redoQueueChangeAction"));
    auto *queueView = window->findChild<QQuickItem *>(QStringLiteral("playlistView"));
    QVERIFY(undoAction != nullptr && redoAction != nullptr && queueView != nullptr);
    QVERIFY(QMetaObject::invokeMethod(queueView, "forceActiveFocus"));
    QTRY_VERIFY(queueView->hasActiveFocus());

    // What the backend offers: the step to undo and the step to redo, each
    // an ID and a kind; 0 for none.
    struct Offer {
        double undoId;
        int undoKind;
        double redoId;
        int redoKind;
    };
    const auto offer = [&](const Offer &offer) {
        bridge->setProperty("queueUndoKind", offer.undoKind);
        bridge->setProperty("queueUndoId", offer.undoId);
        bridge->setProperty("queueRedoKind", offer.redoKind);
        bridge->setProperty("queueRedoId", offer.redoId);
    };
    const auto names = [&]() {
        return QStringList{undoAction->property("text").toString(),
                           redoAction->property("text").toString()};
    };
    const int added = BinaryBridgeCodec::QueueUndoAdded;
    const int moved = BinaryBridgeCodec::QueueUndoMoved;
    const int removed = BinaryBridgeCodec::QueueUndoRemoved;
    const int none = BinaryBridgeCodec::QueueUndoNone;

    // Tracks were added, moved, then removed.
    offer({22.0, removed, 0.0, none});
    QCOMPARE(names(), (QStringList{QStringLiteral("&Undo Remove from Queue"), QStringLiteral("&Redo")}));
    QVERIFY(!redoAction->property("enabled").toBool());
    const QList<Offer> undone{
        {21.0, moved, 23.0, removed},
        {20.0, added, 24.0, moved},
        {0.0, none, 25.0, added},
    };
    const QList<QStringList> undoneNames{
        {QStringLiteral("&Undo Move in Queue"), QStringLiteral("&Redo Remove from Queue")},
        {QStringLiteral("&Undo Add to Queue"), QStringLiteral("&Redo Move in Queue")},
        {QStringLiteral("&Undo"), QStringLiteral("&Redo Add to Queue")},
    };
    const QStringList undos{QStringLiteral("undo 22"), QStringLiteral("undo 21"), QStringLiteral("undo 20")};
    for (qsizetype step = 0; step < undone.size(); ++step) {
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(queueCommands(bridge).last(), undos.at(step));
        offer(undone.at(step));
        QCOMPARE(names(), undoneNames.at(step));
    }
    QCOMPARE(queueCommands(bridge), undos);
    // Nothing is left to undo.
    QVERIFY(!undoAction->property("enabled").toBool());
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(queueCommands(bridge).size(), undos.size());

    // Ctrl+Shift+Z redoes them in the order they were made.
    const QList<Offer> redone{
        {26.0, added, 24.0, moved},
        {27.0, moved, 23.0, removed},
        {28.0, removed, 0.0, none},
    };
    const QList<QStringList> redoneNames{
        {QStringLiteral("&Undo Add to Queue"), QStringLiteral("&Redo Move in Queue")},
        {QStringLiteral("&Undo Move in Queue"), QStringLiteral("&Redo Remove from Queue")},
        {QStringLiteral("&Undo Remove from Queue"), QStringLiteral("&Redo")},
    };
    const QStringList redos{QStringLiteral("redo 25"), QStringLiteral("redo 24"), QStringLiteral("redo 23")};
    for (qsizetype step = 0; step < redone.size(); ++step) {
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(queueCommands(bridge).last(), redos.at(step));
        offer(redone.at(step));
        QCOMPARE(names(), redoneNames.at(step));
    }
    QCOMPARE(queueCommands(bridge), undos + redos);
    QVERIFY(!redoAction->property("enabled").toBool());
    QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(queueCommands(bridge).size(), undos.size() + redos.size());
    offer({0.0, none, 0.0, none});
}

void LibraryQueueSmokeTest::removingALibraryRootAsksFirstAndNamesIt() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import "components" as Components
import "preferences" as Preferences
ApplicationWindow {
    id: window
    width: 900
    height: 700
    visible: true
    property var removed: []
    Components.UiPalette { id: palette; windowRoot: window }
    QtObject {
        id: bridge
        property bool libraryWatchEnabled: true
        property var libraryRootEntries: [{
            path: "/fixture/Music/Jazz", name: "Jazz", displayName: "Jazz",
            unwatchedReason: "", trackCount: 1234
        }]
        function removeLibraryRoot(path) { window.removed = window.removed.concat([path]) }
        function setLibraryWatchEnabled(value) {}
        function openInFileBrowser(path) {}
        function rescanLibraryRoot(path) {}
        function rescanAllLibraryRoots() {}
    }
    QtObject {
        id: settings
        property int librarySortMode: 0
        function value(key) { return key === "librarySortMode" ? librarySortMode : bridge[key] }
        function setValue(key, value) {}
    }
    Preferences.LibraryPage {
        anchors.fill: parent
        uiBridge: bridge
        uiPalette: palette
        settings: settings
        windowRoot: window
        promptAddLibraryRoot: function() {}
        openLibraryRootNameDialog: function() {}
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QObject *confirm = root->findChild<QObject *>(QStringLiteral("removeLibraryRootConfirmDialog"));
    QVERIFY(confirm != nullptr);

    // Remove acts on the selected folder: none at first, then the one
    // clicked.
    QQuickItem *removeButton = visibleItemNamed(window, QStringLiteral("libraryRootRemoveButton"));
    QVERIFY(removeButton != nullptr);
    QVERIFY(!removeButton->isEnabled());
    QQuickItem *folder = visibleItemNamed(window, QStringLiteral("libraryRootRow"));
    QVERIFY(folder != nullptr);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, centerInWindow(folder));
    QTRY_VERIFY(removeButton->isEnabled());
    QVERIFY(clickVisibleButton(window, QStringLiteral("libraryRootRemoveButton")));
    QTRY_VERIFY(confirm->property("opened").toBool());
    // A window of its own above the page's.
    auto *confirmWindow = qobject_cast<QQuickWindow *>(confirm);
    QVERIFY(confirmWindow != nullptr);
    QCOMPARE(confirmWindow->transientParent(), window);
    QVERIFY(QTest::qWaitForWindowExposed(confirmWindow));
    QCOMPARE(root->property("removed").toStringList(), QStringList{});
    const QString message = confirm->property("message").toString();
    QVERIFY2(message.contains(QStringLiteral("Jazz")), qPrintable(message));
    // The path on a line of its own, elided in the middle, whole in its
    // tooltip.
    QCOMPARE(confirm->property("path").toString(), QStringLiteral("/fixture/Music/Jazz"));
    QQuickItem *path = visibleItemNamed(confirmWindow, QStringLiteral("confirmDialogPath"));
    QVERIFY(path != nullptr);
    QCOMPARE(path->property("text").toString(), QStringLiteral("/fixture/Music/Jazz"));
    QCOMPARE(path->property("elide").toInt(), int(Qt::ElideMiddle));
    QCOMPARE(path->property("lineCount").toInt(), 1);
    const QString details = confirm->property("details").toString();
    // Counts are written as the locale writes numbers.
    QVERIFY2(details.contains(QLocale().toString(1234) + QStringLiteral(" tracks"))
                 && details.contains(QStringLiteral("stay on disk")),
             qPrintable(details));

    QVERIFY(clickVisibleButton(confirmWindow, QStringLiteral("confirmDialogCancelButton")));
    QTRY_VERIFY(!confirm->property("visible").toBool());
    QCOMPARE(root->property("removed").toStringList(), QStringList{});

    // Removing takes the folder's tracks out of the library, so Cancel is
    // the default button, as KDE's guidelines ask, and has the keyboard:
    // Enter as the question shows keeps the folder.
    QVERIFY(confirm->property("destructive").toBool());
    QVERIFY(clickVisibleButton(window, QStringLiteral("libraryRootRemoveButton")));
    QTRY_VERIFY(confirm->property("opened").toBool());
    QVERIFY(QTest::qWaitForWindowExposed(confirmWindow));
    {
        auto *footer = qvariant_cast<QQuickItem *>(confirm->property("footer"));
        QQuickItem *cancelButton = visibleItemNamed(confirmWindow, QStringLiteral("confirmDialogCancelButton"));
        QVERIFY(footer != nullptr && cancelButton != nullptr);
        QCOMPARE(qvariant_cast<QQuickItem *>(footer->property("primary")), cancelButton);
        // The keyboard is on it as the question opens.
        QTRY_VERIFY(confirmWindow->isActive() && confirmWindow->activeFocusItem() == cancelButton);
    }
    QTest::keyClick(confirmWindow, Qt::Key_Return);
    QTRY_VERIFY(!confirm->property("visible").toBool());
    QCOMPARE(root->property("removed").toStringList(), QStringList{});

    QVERIFY(clickVisibleButton(window, QStringLiteral("libraryRootRemoveButton")));
    QTRY_VERIFY(confirm->property("opened").toBool());
    QVERIFY(QTest::qWaitForWindowExposed(confirmWindow));
    // A quick second click finds the window gone: the folder is removed
    // once.
    QQuickItem *confirmButton = visibleItemNamed(confirmWindow, QStringLiteral("confirmDialogConfirmButton"));
    QVERIFY(confirmButton != nullptr);
    const QPoint confirmCenter = centerInWindow(confirmButton);
    QTest::mouseClick(confirmWindow, Qt::LeftButton, Qt::NoModifier, confirmCenter);
    QVERIFY(!confirmWindow->isVisible());
    QTest::mouseClick(confirmWindow, Qt::LeftButton, Qt::NoModifier, confirmCenter);
    QTRY_COMPARE(root->property("removed").toStringList(),
                 QStringList{QStringLiteral("/fixture/Music/Jazz")});
    QCoreApplication::processEvents();
    QCOMPARE(root->property("removed").toStringList(), QStringList{QStringLiteral("/fixture/Music/Jazz")});
}

namespace {

// The library controller, with a bridge that records what it is asked to
// queue, over `testLibraryModel`.
const QByteArray kLibraryControllerHarness = QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    id: harness
    width: 320
    height: 240
    property alias controllerRef: controller
    property alias viewRef: view
    property var played: []
    property var appended: []
    property var playedNext: []
    property var inserted: []
    property var insertedRows: []
    property bool lastAccepted: false

    function pressKey(key, modifiers) {
        const event = { key: key, modifiers: modifiers, text: "\r", accepted: false }
        controller.handleKeyPress(event)
        lastAccepted = event.accepted
    }
    function clickRow(row, modifiers) {
        controller.handleRowSelection(
            row, testLibraryModel.rowDataForRow(row), Qt.LeftButton, modifiers)
    }
    function canPlay() { return controller.canPlaySelection() }
    function playSelection() { controller.playSelection() }
    function appendSelection() { controller.appendSelection() }
    function playRow(row) { controller.playRowItems(testLibraryModel.rowDataForRow(row)) }
    function playNextRow(row) { controller.playNextRowItems(testLibraryModel.rowDataForRow(row)) }
    function insertRow(row, at) {
        controller.insertRowItems(testLibraryModel.rowDataForRow(row), at)
    }
    function rowSelectedInView(row) {
        const item = view.itemAtIndex(row)
        return item ? item.rowSelected : null
    }

    QtObject {
        id: bridge
        property int libraryTrackCount: 1
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) {}
        function setLibraryNodeExpanded(key, expanded) {}
        function playLibraryItems(items) { harness.played = harness.played.concat([items]) }
        function appendLibraryItems(items) { harness.appended = harness.appended.concat([items]) }
        function playNextLibraryItems(items) { harness.playedNext = harness.playedNext.concat([items]) }
        function insertLibraryItems(items, row) {
            harness.inserted = harness.inserted.concat([items])
            harness.insertedRows = harness.insertedRows.concat([row])
        }
        function openInFileBrowser(path) {}
    }
    QtObject { id: tagEditorApi }

    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: testLibraryModel
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
    }

    // As the library pane's rows: reused delegates that show the role.
    ListView {
        id: view
        readonly property real rowHeight: 24
        anchors.fill: parent
        model: testLibraryModel
        reuseItems: true
        delegate: Rectangle {
            readonly property bool rowSelected: !!model.selected
            width: ListView.view.width
            height: view.rowHeight
            color: rowSelected ? "blue" : "white"
        }
        Component.onCompleted: controller.registerView(view)
    }
}
)QML");

QObject *createLibraryControllerHarness(QQmlApplicationEngine &engine, LibraryTreeModel &model,
                                        QString *errorText) {
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    return createHarness(engine, kLibraryControllerHarness, errorText);
}

void callWith(QObject *object, const char *method, const QVariant &first,
              const QVariant &second = {}) {
    if (second.isValid()) {
        QVERIFY(QMetaObject::invokeMethod(object, method, Q_ARG(QVariant, first),
                                          Q_ARG(QVariant, second)));
    } else {
        QVERIFY(QMetaObject::invokeMethod(object, method, Q_ARG(QVariant, first)));
    }
}

// The queue items each call of the harness bridge's `property` received.
QVector<BinaryBridgeCodec::LibraryQueueItems> recordedItems(QObject *harness, const char *property) {
    QVector<BinaryBridgeCodec::LibraryQueueItems> calls;
    for (const QVariant &call : harness->property(property).toList()) {
        calls.push_back(call.value<BinaryBridgeCodec::LibraryQueueItems>());
    }
    return calls;
}

BinaryBridgeCodec::LibraryQueueItem pathsItem(const QStringList &paths) {
    BinaryBridgeCodec::LibraryQueueItem item;
    item.paths = paths;
    return item;
}

} // namespace

void LibraryQueueSmokeTest::shiftSelectingTenThousandLibraryRowsStaysFast() {
    const QString root = QStringLiteral("/music");
    // 260 expanded artists of 38 tracks: 10,400 rows.
    const QVector<int> artists = artistRange(0, 259);
    LibraryTreeModel model;
    model.setExpandedKeys(expandedArtistAlbumKeys(root, artists));
    QVERIFY(applyLibraryTree(model, encodeRows(artistAlbumRows(root, artists, 38, plainTrackTitle))));
    QCOMPARE(model.rowCount(), 10400);

    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> harness(createLibraryControllerHarness(engine, model, &errorText));
    QVERIFY2(harness != nullptr, qPrintable(errorText));

    callWith(harness.get(), "clickRow", 0, int(Qt::NoModifier));
    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
    QElapsedTimer timer;
    timer.start();
    callWith(harness.get(), "clickRow", 9999, int(Qt::ShiftModifier));
    const qint64 rangeMs = timer.elapsed();
    QVERIFY2(rangeMs < 2000, qPrintable(QStringLiteral("Shift-select took %1 ms").arg(rangeMs)));
    QCOMPARE(model.selectionCount(), 10000);
    QVERIFY(model.isRowSelected(9999));
    QVERIFY(!model.isRowSelected(10000));
    // Views hear of the rows that changed as a run, not one by one.
    QVERIFY2(changed.count() <= 2, qPrintable(QString::number(changed.count())));
    QCOMPARE(harness->property("controllerRef").value<QObject *>()
                 ->property("selectedSelectionKey").toString(),
             model.selectionKeyForRow(9999));
    QVariant shown;
    QVERIFY(QMetaObject::invokeMethod(harness.get(), "rowSelectedInView",
                                      Q_RETURN_ARG(QVariant, shown), Q_ARG(QVariant, 3)));
    QCOMPARE(shown.toBool(), true);

    // The actions' enabled checks ask the model, which keeps the answer.
    timer.restart();
    for (int i = 0; i < 200; ++i) {
        QVariant enabled;
        QVERIFY(QMetaObject::invokeMethod(harness.get(), "canPlay", Q_RETURN_ARG(QVariant, enabled)));
        QVERIFY(enabled.toBool());
    }
    QVERIFY2(timer.elapsed() < 1000, qPrintable(QString::number(timer.elapsed())));

    // A row's check costs the same however many rows are selected.
    const auto timeRowChecks = [&model]() {
        QElapsedTimer checks;
        checks.start();
        int selected = 0;
        for (int pass = 0; pass < 10; ++pass) {
            for (int row = 0; row < model.rowCount(); ++row) {
                selected += model.data(model.index(row), LibraryTreeModel::SelectedRole).toBool();
            }
        }
        return std::pair{checks.nsecsElapsed(), selected};
    };
    const auto [withMany, manySelected] = timeRowChecks();
    QCOMPARE(manySelected, 10 * 10000);
    callWith(harness.get(), "clickRow", 5, int(Qt::NoModifier));
    QCOMPARE(model.selectionCount(), 1);
    QVERIFY(QMetaObject::invokeMethod(harness.get(), "rowSelectedInView",
                                      Q_RETURN_ARG(QVariant, shown), Q_ARG(QVariant, 3)));
    QCOMPARE(shown.toBool(), false);
    const auto [withOne, oneSelected] = timeRowChecks();
    QCOMPARE(oneSelected, 10);
    QVERIFY2(withMany < withOne * 4 + 100'000'000,
             qPrintable(QStringLiteral("%1 ns with 10,000 selected, %2 ns with one")
                            .arg(withMany)
                            .arg(withOne)));
}

void LibraryQueueSmokeTest::librarySelectionFollowsItsRowsThroughTreeUpdates() {
    const QString root = QStringLiteral("/music");
    LibraryTreeModel model;
    model.setExpandedKeys(expandedArtistAlbumKeys(root, artistRange(0, 20)));
    QVERIFY(applyLibraryTree(model, encodeRows(artistAlbumRows(root, artistRange(0, 9), 3, plainTrackTitle))));
    const QString removedKey = QStringLiteral("track|/music/Artist 0002/Album/01.flac");
    const QString movedKey = QStringLiteral("track|/music/Artist 0005/Album/02.flac");
    const QString keptKey = QStringLiteral("album|/music|Artist 0007|Album");
    model.selectRow(model.indexForSelectionKey(removedKey));
    model.toggleRowSelected(model.indexForSelectionKey(keptKey));
    model.toggleRowSelected(model.indexForSelectionKey(movedKey));
    QCOMPARE(model.selectionCount(), 3);

    // A new artist comes first, artist 2 goes, and artist 5's tracks are
    // in the opposite order, so its second track moves.
    QVector<BinaryTreeRow> rows = artistAlbumRows(root, {15}, 3, plainTrackTitle);
    rows += artistAlbumRows(root, {0, 1, 3, 4, 5, 6, 7, 8, 9}, 3, plainTrackTitle);
    const auto album = std::find_if(rows.begin(), rows.end(), [](const BinaryTreeRow &row) {
        return row.key == QStringLiteral("album|/music|Artist 0005|Album");
    });
    std::reverse(album + 1, album + 4);
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    QSignalSpy selection(&model, &LibraryTreeModel::selectionChanged);
    QVERIFY(applyLibraryTree(model, encodeRows(rows)));
    QCOMPARE(resets.count(), 0);
    QVERIFY(selection.count() > 0);

    QCOMPARE(model.selectedKeys(), (QStringList{movedKey, keptKey}));
    const int movedRow = model.indexForSelectionKey(movedKey);
    QVERIFY(model.isRowSelected(movedRow));
    QVERIFY(model.data(model.index(movedRow), LibraryTreeModel::SelectedRole).toBool());
    QVERIFY(!model.data(model.index(movedRow - 1), LibraryTreeModel::SelectedRole).toBool());
    QVERIFY(!model.data(model.index(movedRow + 1), LibraryTreeModel::SelectedRole).toBool());
    QVERIFY(model.isRowSelected(model.indexForSelectionKey(keptKey)));
    for (int row = 0; row < 5; ++row) {
        QVERIFY2(!model.isRowSelected(row), qPrintable(model.selectionKeyForRow(row)));
    }
    QCOMPARE(model.anchorRow(), movedRow);
    QCOMPARE(model.firstSelectedRow(), movedRow);
    // A range from the anchor starts at the row's new place.
    model.selectRange(movedRow + 1);
    QCOMPARE(model.selectedKeys(),
             (QStringList{movedKey, QStringLiteral("track|/music/Artist 0005/Album/01.flac")}));

    // Rows a collapse hides leave the selection too.
    model.toggleKey(QStringLiteral("artist|/music|Artist 0005"));
    QCOMPARE(model.selectionCount(), 0);
    QCOMPARE(model.anchorRow(), -1);
}

void LibraryQueueSmokeTest::playingALibrarySelectionSendsOneBatch() {
    const QString a = QStringLiteral("/music/Artist/Album/01.flac");
    const QString b = QStringLiteral("/music/Artist/Album/02.flac");
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("Artist"),
        QStringLiteral("artist|/music|Artist"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist"), {}, {}, {}});
    rows.push_back(BinaryTreeRow{2, 1, -1, 0, 2, QStringLiteral("Album"),
        QStringLiteral("album|/music|Artist|Album"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist/Album"), {}, {}, QStringList{a, b}});
    for (const QString &path : {a, b}) {
        rows.push_back(BinaryTreeRow{4, 2, -1, 1, 0, QFileInfo(path).fileName(),
            QStringLiteral("track|") + path, QStringLiteral("Artist"), path, {}, path,
            QStringList{path}});
    }
    LibraryTreeModel model;
    model.setExpandedKeys(QStringList{QStringLiteral("artist|/music|Artist"),
                                      QStringLiteral("album|/music|Artist|Album")});
    QVERIFY(applyLibraryTree(model, encodeRows(rows)));
    QCOMPARE(model.rowCount(), 4);

    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> harness(createLibraryControllerHarness(engine, model, &errorText));
    QVERIFY2(harness != nullptr, qPrintable(errorText));

    // Selected from the last row up, played as one batch in tree order.
    callWith(harness.get(), "clickRow", 3, int(Qt::NoModifier));
    callWith(harness.get(), "clickRow", 0, int(Qt::ShiftModifier));
    QVERIFY(QMetaObject::invokeMethod(harness.get(), "playSelection"));
    BinaryBridgeCodec::LibraryQueueItem artist;
    artist.kind = BinaryBridgeCodec::LibraryQueueItem::Artist;
    artist.value = QStringLiteral("artist|/music|Artist");
    const BinaryBridgeCodec::LibraryQueueItems all{
        artist, pathsItem({a, b}), pathsItem({a}), pathsItem({b})};
    QCOMPARE(recordedItems(harness.get(), "played"), (QVector<BinaryBridgeCodec::LibraryQueueItems>{all}));
    QVERIFY(QMetaObject::invokeMethod(harness.get(), "appendSelection"));
    QCOMPARE(recordedItems(harness.get(), "appended"), (QVector<BinaryBridgeCodec::LibraryQueueItems>{all}));

    // A selected row acts for the selection; another row for itself.
    callWith(harness.get(), "playRow", 2);
    callWith(harness.get(), "clickRow", 1, int(Qt::ControlModifier));
    callWith(harness.get(), "insertRow", 1, 7);
    QCOMPARE(recordedItems(harness.get(), "played").size(), 2);
    QCOMPARE(recordedItems(harness.get(), "played").at(1), all);
    QCOMPARE(recordedItems(harness.get(), "inserted"),
             (QVector<BinaryBridgeCodec::LibraryQueueItems>{{pathsItem({a, b})}}));
    QCOMPARE(harness->property("insertedRows").toList(), (QVariantList{7}));
}

// Ctrl+Enter, on either Enter key, adds the library's selection to the
// end of the queue, as the context menu's Add to Queue does: a selected
// row, a range as one batch in tree order, or, with nothing selected, the
// focused row, which it selects. Playback and the selection stay; Ctrl
// with another modifier does nothing.
void LibraryQueueSmokeTest::ctrlEnterAddsTheLibrarySelectionToTheQueue() {
    const QString a = QStringLiteral("/music/Artist/Album/01.flac");
    const QString b = QStringLiteral("/music/Artist/Album/02.flac");
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("Artist"),
        QStringLiteral("artist|/music|Artist"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist"), {}, {}, {}});
    rows.push_back(BinaryTreeRow{2, 1, -1, 0, 2, QStringLiteral("Album"),
        QStringLiteral("album|/music|Artist|Album"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist/Album"), {}, {}, QStringList{a, b}});
    for (const QString &path : {a, b}) {
        rows.push_back(BinaryTreeRow{4, 2, -1, 1, 0, QFileInfo(path).fileName(),
            QStringLiteral("track|") + path, QStringLiteral("Artist"), path, {}, path,
            QStringList{path}});
    }
    LibraryTreeModel model;
    model.setExpandedKeys(QStringList{QStringLiteral("artist|/music|Artist"),
                                      QStringLiteral("album|/music|Artist|Album")});
    QVERIFY(applyLibraryTree(model, encodeRows(rows)));
    QCOMPARE(model.rowCount(), 4);

    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> harness(createLibraryControllerHarness(engine, model, &errorText));
    QVERIFY2(harness != nullptr, qPrintable(errorText));
    QObject *controller = harness->property("controllerRef").value<QObject *>();
    QVERIFY(controller != nullptr);
    const auto press = [&harness](Qt::Key key, Qt::KeyboardModifiers modifiers) {
        callWith(harness.get(), "pressKey", int(key), modifiers.toInt());
        return harness->property("lastAccepted").toBool();
    };
    const QString trackA = QStringLiteral("track|") + a;
    using Calls = QVector<BinaryBridgeCodec::LibraryQueueItems>;

    // A selected row.
    callWith(harness.get(), "clickRow", 2, int(Qt::NoModifier));
    QVERIFY(press(Qt::Key_Return, Qt::ControlModifier));
    QCOMPARE(recordedItems(harness.get(), "appended"), (Calls{{pathsItem({a})}}));
    QCOMPARE(model.selectedKeys(), QStringList{trackA});

    // A range selected from the last row up, as one batch in tree order,
    // with the keypad's Enter.
    callWith(harness.get(), "clickRow", 3, int(Qt::NoModifier));
    callWith(harness.get(), "clickRow", 0, int(Qt::ShiftModifier));
    const QStringList range = model.selectedKeys();
    QCOMPARE(range.size(), 4);
    QVERIFY(press(Qt::Key_Enter, Qt::ControlModifier | Qt::KeypadModifier));
    BinaryBridgeCodec::LibraryQueueItem artist;
    artist.kind = BinaryBridgeCodec::LibraryQueueItem::Artist;
    artist.value = QStringLiteral("artist|/music|Artist");
    const BinaryBridgeCodec::LibraryQueueItems all{
        artist, pathsItem({a, b}), pathsItem({a}), pathsItem({b})};
    QCOMPARE(recordedItems(harness.get(), "appended"), (Calls{{pathsItem({a})}, all}));
    QCOMPARE(model.selectedKeys(), range);

    // With Shift, Alt or Meta as well as Ctrl, or Alt alone, nothing.
    for (const Qt::KeyboardModifiers modifiers :
         {Qt::KeyboardModifiers(Qt::ControlModifier | Qt::ShiftModifier),
          Qt::KeyboardModifiers(Qt::ControlModifier | Qt::AltModifier),
          Qt::KeyboardModifiers(Qt::ControlModifier | Qt::MetaModifier), Qt::KeyboardModifiers(Qt::AltModifier)}) {
        QVERIFY(!press(Qt::Key_Return, modifiers));
        QVERIFY(!press(Qt::Key_Enter, modifiers | Qt::KeypadModifier));
    }
    QCOMPARE(recordedItems(harness.get(), "appended").size(), 2);
    QCOMPARE(model.selectedKeys(), range);

    // Nothing selected: the focused row, which it selects. A row still
    // being revealed gives way, as to Enter.
    callWith(harness.get(), "clickRow", 2, int(Qt::NoModifier));
    callWith(harness.get(), "clickRow", 2, int(Qt::ControlModifier));
    QCOMPARE(model.selectionCount(), 0);
    QCOMPARE(controller->property("focusSelectionKey").toString(), trackA);
    QVERIFY(controller->setProperty("pendingRevealKey", QStringLiteral("track|") + b));
    QVERIFY(controller->setProperty("pendingRevealPurpose", QStringLiteral("select")));
    QVERIFY(press(Qt::Key_Return, Qt::ControlModifier));
    QCOMPARE(recordedItems(harness.get(), "appended"), (Calls{{pathsItem({a})}, all, {pathsItem({a})}}));
    QCOMPARE(model.selectedKeys(), QStringList{trackA});
    QVERIFY(controller->property("pendingRevealKey").toString().isEmpty());

    // Playback never changed.
    QVERIFY(recordedItems(harness.get(), "played").isEmpty());

    // An empty library takes no key.
    QVERIFY(applyLibraryTree(model, QByteArray{}));
    QCOMPARE(model.rowCount(), 0);
    QVERIFY(!press(Qt::Key_Return, Qt::ControlModifier));
    QCOMPARE(recordedItems(harness.get(), "appended").size(), 3);
}

// Shift+Enter, on either Enter key, adds the library's selection to the
// end of the queue marked to play next, as the context menu's Play Next
// does: a selected row, a range as one batch in tree order, or, with nothing
// selected, the focused row, which it selects. It plays nothing and adds
// nothing unmarked; Shift with another modifier does nothing.
void LibraryQueueSmokeTest::shiftEnterMarksTheLibrarySelectionToPlayNext() {
    const QString a = QStringLiteral("/music/Artist/Album/01.flac");
    const QString b = QStringLiteral("/music/Artist/Album/02.flac");
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("Artist"),
        QStringLiteral("artist|/music|Artist"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist"), {}, {}, {}});
    rows.push_back(BinaryTreeRow{2, 1, -1, 0, 2, QStringLiteral("Album"),
        QStringLiteral("album|/music|Artist|Album"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist/Album"), {}, {}, QStringList{a, b}});
    for (const QString &path : {a, b}) {
        rows.push_back(BinaryTreeRow{4, 2, -1, 1, 0, QFileInfo(path).fileName(),
            QStringLiteral("track|") + path, QStringLiteral("Artist"), path, {}, path,
            QStringList{path}});
    }
    LibraryTreeModel model;
    model.setExpandedKeys(QStringList{QStringLiteral("artist|/music|Artist"),
                                      QStringLiteral("album|/music|Artist|Album")});
    QVERIFY(applyLibraryTree(model, encodeRows(rows)));
    QCOMPARE(model.rowCount(), 4);

    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> harness(createLibraryControllerHarness(engine, model, &errorText));
    QVERIFY2(harness != nullptr, qPrintable(errorText));
    QObject *controller = harness->property("controllerRef").value<QObject *>();
    QVERIFY(controller != nullptr);
    const auto press = [&harness](Qt::Key key, Qt::KeyboardModifiers modifiers) {
        callWith(harness.get(), "pressKey", int(key), modifiers.toInt());
        return harness->property("lastAccepted").toBool();
    };
    const QString trackA = QStringLiteral("track|") + a;
    using Calls = QVector<BinaryBridgeCodec::LibraryQueueItems>;

    // A selected row.
    callWith(harness.get(), "clickRow", 2, int(Qt::NoModifier));
    QVERIFY(press(Qt::Key_Return, Qt::ShiftModifier));
    QCOMPARE(recordedItems(harness.get(), "playedNext"), (Calls{{pathsItem({a})}}));
    QCOMPARE(model.selectedKeys(), QStringList{trackA});

    // A range, as one batch in tree order, with the keypad's Enter.
    callWith(harness.get(), "clickRow", 3, int(Qt::NoModifier));
    callWith(harness.get(), "clickRow", 0, int(Qt::ShiftModifier));
    const QStringList range = model.selectedKeys();
    QCOMPARE(range.size(), 4);
    QVERIFY(press(Qt::Key_Enter, Qt::ShiftModifier | Qt::KeypadModifier));
    BinaryBridgeCodec::LibraryQueueItem artist;
    artist.kind = BinaryBridgeCodec::LibraryQueueItem::Artist;
    artist.value = QStringLiteral("artist|/music|Artist");
    const BinaryBridgeCodec::LibraryQueueItems all{
        artist, pathsItem({a, b}), pathsItem({a}), pathsItem({b})};
    QCOMPARE(recordedItems(harness.get(), "playedNext"), (Calls{{pathsItem({a})}, all}));
    QCOMPARE(model.selectedKeys(), range);

    // With Alt or Meta as well as Shift, nothing.
    for (const Qt::KeyboardModifiers modifiers :
         {Qt::KeyboardModifiers(Qt::ShiftModifier | Qt::AltModifier),
          Qt::KeyboardModifiers(Qt::ShiftModifier | Qt::MetaModifier)}) {
        QVERIFY(!press(Qt::Key_Return, modifiers));
        QVERIFY(!press(Qt::Key_Enter, modifiers | Qt::KeypadModifier));
    }
    QCOMPARE(recordedItems(harness.get(), "playedNext").size(), 2);

    // Nothing selected: the focused row, which it selects.
    callWith(harness.get(), "clickRow", 2, int(Qt::NoModifier));
    callWith(harness.get(), "clickRow", 2, int(Qt::ControlModifier));
    QCOMPARE(model.selectionCount(), 0);
    QVERIFY(press(Qt::Key_Return, Qt::ShiftModifier));
    QCOMPARE(recordedItems(harness.get(), "playedNext"), (Calls{{pathsItem({a})}, all, {pathsItem({a})}}));
    QCOMPARE(model.selectedKeys(), QStringList{trackA});

    // The menu's Play Next acts on the row, or on the selection it is in.
    callWith(harness.get(), "playNextRow", 3);
    QCOMPARE(recordedItems(harness.get(), "playedNext").last(), (BinaryBridgeCodec::LibraryQueueItems{pathsItem({b})}));

    // It neither played nor added anything unmarked.
    QVERIFY(recordedItems(harness.get(), "played").isEmpty());
    QVERIFY(recordedItems(harness.get(), "appended").isEmpty());

    // An empty library takes no key.
    QVERIFY(applyLibraryTree(model, QByteArray{}));
    QVERIFY(!press(Qt::Key_Return, Qt::ShiftModifier));
    QCOMPARE(recordedItems(harness.get(), "playedNext").size(), 4);
}

void LibraryQueueSmokeTest::revealKeyExpandsADeepKeyInOneCall() {
    // root > artist > album > disc section > track, all collapsed below
    // the root.
    const QString track = QStringLiteral("/music/Artist/Album/CD 2/01.flac");
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{0, 0, -1, 0, 1, QStringLiteral("/music"),
        QStringLiteral("root|/music"), {}, QStringLiteral("/music"), {}, {}, {}});
    rows.push_back(BinaryTreeRow{1, 1, -1, 0, 1, QStringLiteral("Artist"),
        QStringLiteral("artist|/music|Artist"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist"), {}, {}, {}});
    rows.push_back(BinaryTreeRow{2, 2, -1, 0, 1, QStringLiteral("Album"),
        QStringLiteral("album|/music|Artist|Album"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist/Album"), {}, {}, QStringList{track}});
    rows.push_back(BinaryTreeRow{3, 3, -1, 0, 1, QStringLiteral("CD 2"),
        QStringLiteral("section|/music|Artist|Album|CD 2"), QStringLiteral("Artist"),
        QStringLiteral("/music/Artist/Album/CD 2"), {}, {}, QStringList{track}});
    rows.push_back(BinaryTreeRow{4, 4, -1, 1, 0, QStringLiteral("01"),
        QStringLiteral("track|") + track, QStringLiteral("Artist"), track, {}, track,
        QStringList{track}});
    LibraryTreeModel model;
    QVERIFY(applyLibraryTree(model, encodeRows(rows)));
    QCOMPARE(model.rowCount(), 2);

    QSignalSpy expansions(&model, &LibraryTreeModel::nodeExpansionRequested);
    QSignalSpy finished(&model, &LibraryTreeModel::revealFinished);
    const int row = model.revealKey(
        QStringList{QStringLiteral("root|/music"), QStringLiteral("artist|/music|Artist"),
                    QStringLiteral("album|/music|Artist|Album"),
                    QStringLiteral("section|/music|Artist|Album|CD 2")},
        QStringLiteral("track|") + track);
    QCOMPARE(row, 4);
    QCOMPARE(model.rowCount(), 5);
    QCOMPARE(model.selectionKeyForRow(row), QStringLiteral("track|") + track);
    QVERIFY(!model.revealPending());
    QCOMPARE(finished.count(), 0);
    // The backend hears of each expanded branch; the root is always whole.
    QCOMPARE(expansions.count(), 3);
    // A key the tree lacks is not waited for.
    QCOMPARE(model.revealKey({QStringLiteral("artist|/music|Artist")},
                             QStringLiteral("track|/music/missing.flac")),
             -1);
    QVERIFY(!model.revealPending());
}

void LibraryQueueSmokeTest::revealKeyWaitsForRowsTheBackendHasNotSentWithoutTimers() {
    // The artist's rows come once the backend knows it is expanded.
    const QString lazyArtist = QStringLiteral("artist|/music|Artist A");
    const QString trackKey = QStringLiteral("track|/music/Artist A/Album/02.flac");
    LibraryTreeModel model;
    QVERIFY(applyLibraryTree(model, artistOnlyLazyBinary()));
    QSignalSpy expansions(&model, &LibraryTreeModel::nodeExpansionRequested);
    QSignalSpy finished(&model, &LibraryTreeModel::revealFinished);
    const QStringList expandKeys{lazyArtist, QStringLiteral("album|/music|Artist A|Album")};
    QCOMPARE(model.revealKey(expandKeys, trackKey), -1);
    QVERIFY(model.revealPending());
    QCOMPARE(expansions.count(), 2);

    // A tree from before the expansion still lacks the rows: it waits.
    QVERIFY(applyLibraryTree(model, artistOnlyLazyBinary()));
    QCOMPARE(finished.count(), 0);
    QVERIFY(model.revealPending());

    // The tree with the artist's rows settles it as it is applied.
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("Artist A (2)"), lazyArtist,
        QStringLiteral("Artist A"), QStringLiteral("/music/Artist A"), {}, {}, {}});
    rows.push_back(BinaryTreeRow{2, 1, -1, 0, 2, QStringLiteral("Album"),
        QStringLiteral("album|/music|Artist A|Album"), QStringLiteral("Artist A"),
        QStringLiteral("/music/Artist A/Album"), {}, {}, {}});
    for (int number = 1; number <= 2; ++number) {
        const QString path = QStringLiteral("/music/Artist A/Album/%1.flac")
                                 .arg(number, 2, 10, QLatin1Char('0'));
        rows.push_back(BinaryTreeRow{4, 2, -1, static_cast<quint32>(number), 0,
            QStringLiteral("Track"), QStringLiteral("track|") + path,
            QStringLiteral("Artist A"), path, {}, path, QStringList{path}});
    }
    model.setLibraryTreeFromBinary(encodeRows(rows));
    QCOMPARE(finished.count(), 1);
    QCOMPARE(finished.at(0).at(0).toString(), trackKey);
    QCOMPARE(finished.at(0).at(1).toInt(), model.indexForSelectionKey(trackKey));
    QCOMPARE(finished.at(0).at(1).toInt(), 3);
    QVERIFY(!model.revealPending());

    // Once the rows are there and the key is not, the wait ends empty.
    model.collapseAll();
    QCOMPARE(model.revealKey(expandKeys, QStringLiteral("track|/music/gone.flac")), -1);
    QVERIFY(!model.revealPending());

    // A wait the user overrides is dropped.
    LibraryTreeModel lazy;
    QVERIFY(applyLibraryTree(lazy, artistOnlyLazyBinary()));
    QSignalSpy lazyFinished(&lazy, &LibraryTreeModel::revealFinished);
    QCOMPARE(lazy.revealKey({lazyArtist}, trackKey), -1);
    lazy.cancelReveal();
    QVERIFY(!lazy.revealPending());
    lazy.setLibraryTreeFromBinary(encodeRows(rows));
    QCOMPARE(lazyFinished.count(), 0);
}

// Show in Library on a track in a library folder the user collapsed opens
// that folder, and no other, so the track's row is shown (#629). The
// backend asks for the reveal with every key it holds expanded, which has
// no library folder in it: a folder's row is collapsed in the model alone.
void LibraryQueueSmokeTest::revealKeyOpensTheCollapsedLibraryFolderOfTheRow() {
    const QString rootA = QStringLiteral("root|/music-a");
    const QString artistA = QStringLiteral("artist|/music-a|Artist A");
    const QString albumA = QStringLiteral("album|/music-a|Artist A|Album");
    const QString trackA = QStringLiteral("/music-a/Artist A/Album/01.flac");
    const QString rootB = QStringLiteral("root|/music-b");
    const QString artistB = QStringLiteral("artist|/music-b|Artist B");
    const QString albumB = QStringLiteral("album|/music-b|Artist B|Album");
    const QString trackB = QStringLiteral("/music-b/Artist B/Album/01.flac");
    const QString trackKeyB = QStringLiteral("track|") + trackB;
    // Artist B's rows come once the backend knows it is expanded.
    const auto tree = [&](bool withArtistB) {
        QVector<BinaryTreeRow> rows;
        rows.push_back(BinaryTreeRow{0, 0, -1, 0, 1, QStringLiteral("/music-a"), rootA, {},
            QStringLiteral("/music-a"), {}, {}, {}});
        rows.push_back(BinaryTreeRow{1, 1, -1, 0, 1, QStringLiteral("Artist A"), artistA,
            QStringLiteral("Artist A"), QStringLiteral("/music-a/Artist A"), {}, {}, {}});
        rows.push_back(BinaryTreeRow{2, 2, -1, 0, 1, QStringLiteral("Album"), albumA,
            QStringLiteral("Artist A"), QStringLiteral("/music-a/Artist A/Album"), {}, {},
            QStringList{trackA}});
        rows.push_back(BinaryTreeRow{4, 3, -1, 1, 0, QStringLiteral("01"),
            QStringLiteral("track|") + trackA, QStringLiteral("Artist A"), trackA, {}, trackA,
            QStringList{trackA}});
        rows.push_back(BinaryTreeRow{0, 0, -1, 0, 1, QStringLiteral("/music-b"), rootB, {},
            QStringLiteral("/music-b"), {}, {}, {}});
        rows.push_back(BinaryTreeRow{1, 1, -1, 0, 1, QStringLiteral("Artist B"), artistB,
            QStringLiteral("Artist B"), QStringLiteral("/music-b/Artist B"), {}, {}, {}});
        if (withArtistB) {
            rows.push_back(BinaryTreeRow{2, 2, -1, 0, 1, QStringLiteral("Album"), albumB,
                QStringLiteral("Artist B"), QStringLiteral("/music-b/Artist B/Album"), {}, {},
                QStringList{trackB}});
            rows.push_back(BinaryTreeRow{4, 3, -1, 1, 0, QStringLiteral("01"), trackKeyB,
                QStringLiteral("Artist B"), trackB, {}, trackB, QStringList{trackB}});
        }
        return encodeRows(rows);
    };
    const auto expanded = [](const LibraryTreeModel &model, const QString &key) {
        const int row = model.indexForSelectionKey(key);
        return row >= 0 && model.data(model.index(row, 0), LibraryTreeModel::ExpandedRole).toBool();
    };

    LibraryTreeModel model;
    model.setExpandedKeys(QStringList{artistA, albumA});
    QVERIFY(applyLibraryTree(model, tree(false)));
    QCOMPARE(model.rowCount(), 6);
    // The user collapses both library folders.
    model.toggleKey(rootA);
    model.toggleKey(rootB);
    QCOMPARE(model.rowCount(), 2);

    QSignalSpy expansions(&model, &LibraryTreeModel::nodeExpansionRequested);
    QSignalSpy finished(&model, &LibraryTreeModel::revealFinished);
    const QStringList bridgeExpandedKeys{artistA, albumA, artistB, albumB};
    // Artist B's rows are not here yet: the reveal waits for them, though
    // its row is hidden in a collapsed folder.
    QCOMPARE(model.revealKey(bridgeExpandedKeys, trackKeyB), -1);
    QVERIFY(model.revealPending());
    QCOMPARE(finished.count(), 0);

    // The tree with them opens folder B, and the reveal ends on the row.
    model.setLibraryTreeFromBinary(tree(true));
    QCOMPARE(finished.count(), 1);
    QCOMPARE(finished.at(0).at(0).toString(), trackKeyB);
    const int row = model.indexForSelectionKey(trackKeyB);
    QCOMPARE(finished.at(0).at(1).toInt(), row);
    QCOMPARE(row, 4);
    QVERIFY(!model.revealPending());
    QVERIFY(expanded(model, rootB));
    // Folder A, where the reveal is not, stays collapsed.
    QVERIFY(!expanded(model, rootA));
    QCOMPARE(model.rowCount(), 5);
    // Folders open in the model alone: the backend hears of none.
    for (const QList<QVariant> &expansion : std::as_const(expansions)) {
        QVERIFY2(!expansion.at(0).toString().startsWith(QStringLiteral("root|")),
                 qPrintable(expansion.at(0).toString()));
    }

    // The user collapses folder B again, and it stays collapsed through
    // the backend's next tree.
    const qsizetype heard = expansions.count();
    model.toggleKey(rootB);
    QCOMPARE(model.rowCount(), 2);
    model.setLibraryTreeFromBinary(tree(true));
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(expansions.count(), heard);

    // With the rows already loaded, Show in Library opens the folder at once.
    QCOMPARE(model.revealKey(bridgeExpandedKeys, trackKeyB), 4);
    QVERIFY(!model.revealPending());
    QVERIFY(expanded(model, rootB));
    QVERIFY(!expanded(model, rootA));
    QCOMPARE(expansions.count(), heard);
    QCOMPARE(finished.count(), 1);
}

// A reveal still waiting for its rows gives way to the user's browsing:
// once the user collapses or expands a row, the rows that come later
// neither reopen the folder the user collapsed nor end the reveal (#649).
void LibraryQueueSmokeTest::revealKeyGivesWayToTheUserTogglingRows() {
    const QString rootA = QStringLiteral("root|/music-a");
    const QString artistA = QStringLiteral("artist|/music-a|Artist A");
    const QString albumA = QStringLiteral("album|/music-a|Artist A|Album");
    const QString trackA = QStringLiteral("/music-a/Artist A/Album/01.flac");
    const QString trackKeyA = QStringLiteral("track|") + trackA;
    const QString rootB = QStringLiteral("root|/music-b");
    const QString artistB = QStringLiteral("artist|/music-b|Artist B");
    const QString albumB = QStringLiteral("album|/music-b|Artist B|Album");
    const QString trackB = QStringLiteral("/music-b/Artist B/Album/01.flac");
    // The backend sends the rows of each artist and album it was told is
    // expanded.
    const auto tree = [&](bool openA, bool openArtistB, bool openAlbumB) {
        QVector<BinaryTreeRow> rows;
        rows.push_back(BinaryTreeRow{0, 0, -1, 0, 1, QStringLiteral("/music-a"), rootA, {},
            QStringLiteral("/music-a"), {}, {}, {}});
        rows.push_back(BinaryTreeRow{1, 1, -1, 0, 1, QStringLiteral("Artist A"), artistA,
            QStringLiteral("Artist A"), QStringLiteral("/music-a/Artist A"), {}, {}, {}});
        if (openA) {
            rows.push_back(BinaryTreeRow{2, 2, -1, 0, 1, QStringLiteral("Album"), albumA,
                QStringLiteral("Artist A"), QStringLiteral("/music-a/Artist A/Album"), {}, {},
                QStringList{trackA}});
            rows.push_back(BinaryTreeRow{4, 3, -1, 1, 0, QStringLiteral("01"), trackKeyA,
                QStringLiteral("Artist A"), trackA, {}, trackA, QStringList{trackA}});
        }
        rows.push_back(BinaryTreeRow{0, 0, -1, 0, 1, QStringLiteral("/music-b"), rootB, {},
            QStringLiteral("/music-b"), {}, {}, {}});
        rows.push_back(BinaryTreeRow{1, 1, -1, 0, 1, QStringLiteral("Artist B"), artistB,
            QStringLiteral("Artist B"), QStringLiteral("/music-b/Artist B"), {}, {}, {}});
        if (openArtistB) {
            rows.push_back(BinaryTreeRow{2, 2, -1, 0, 1, QStringLiteral("Album"), albumB,
                QStringLiteral("Artist B"), QStringLiteral("/music-b/Artist B/Album"), {}, {},
                QStringList{trackB}});
            if (openAlbumB) {
                rows.push_back(BinaryTreeRow{4, 3, -1, 1, 0, QStringLiteral("01"),
                    QStringLiteral("track|") + trackB, QStringLiteral("Artist B"), trackB, {},
                    trackB, QStringList{trackB}});
            }
        }
        return encodeRows(rows);
    };
    const auto expanded = [](const LibraryTreeModel &model, const QString &key) {
        const int row = model.indexForSelectionKey(key);
        return row >= 0 && model.data(model.index(row, 0), LibraryTreeModel::ExpandedRole).toBool();
    };

    LibraryTreeModel model;
    QVERIFY(applyLibraryTree(model, tree(false, false, false)));
    QCOMPARE(model.rowCount(), 4);
    QSignalSpy expansions(&model, &LibraryTreeModel::nodeExpansionRequested);
    QSignalSpy finished(&model, &LibraryTreeModel::revealFinished);
    QSignalSpy pendingChanges(&model, &LibraryTreeModel::revealPendingChanged);
    // Show in Library on track A, whose rows the backend has not sent.
    QCOMPARE(model.revealKey(QStringList{artistA, albumA}, trackKeyA), -1);
    QVERIFY(model.revealPending());

    // The user collapses folder A: the reveal ends there.
    model.toggleKey(rootA);
    QVERIFY(!model.revealPending());
    QCOMPARE(pendingChanges.count(), 2);
    QVERIFY(!expanded(model, rootA));
    QCOMPARE(model.rowCount(), 3);

    // The user expands artist B, then its album, and the trees with their
    // rows, and those of track A, come.
    model.toggleKey(artistB);
    QVERIFY(applyLibraryTree(model, tree(true, true, false)));
    model.toggleKey(albumB);
    QVERIFY(applyLibraryTree(model, tree(true, true, true)));
    QCOMPARE(finished.count(), 0);
    QVERIFY(!model.revealPending());
    // Folder A stays collapsed, and folder B shows what the user opened.
    QVERIFY(!expanded(model, rootA));
    QCOMPARE(model.indexForSelectionKey(trackKeyA), -1);
    QCOMPARE(model.rowCount(), 5);
    QVERIFY(expanded(model, albumB));

    // Expanding a row, as collapsing one, ends a reveal still waiting.
    model.toggleKey(rootA);
    model.toggleKey(artistA);
    model.toggleKey(artistB);
    QVERIFY(applyLibraryTree(model, tree(false, false, false)));
    QCOMPARE(model.revealKey(QStringList{artistA}, QStringLiteral("track|/music-a/Artist A/New.flac")),
        -1);
    QVERIFY(model.revealPending());
    model.toggleKey(artistB);
    QVERIFY(!model.revealPending());
    QVERIFY(applyLibraryTree(model, tree(true, true, false)));
    QCOMPARE(finished.count(), 0);

    // So does Collapse All.
    QCOMPARE(model.revealKey(QStringList{albumB}, QStringLiteral("track|/music-b/Artist B/Album/02.flac")),
        -1);
    QVERIFY(model.revealPending());
    model.collapseAll();
    QVERIFY(!model.revealPending());
    QVERIFY(applyLibraryTree(model, tree(true, true, true)));
    QCOMPARE(finished.count(), 0);
    // None of these asked the backend for a library folder's rows.
    for (const QList<QVariant> &expansion : std::as_const(expansions)) {
        QVERIFY2(!expansion.at(1).toBool()
                     || !expansion.at(0).toString().startsWith(QStringLiteral("root|")),
                 qPrintable(expansion.at(0).toString()));
    }
}

// A row the model holds expanded can come from the backend without its
// rows: the backend forgets the expansion of a row that leaves the library,
// the model does not, and the row may come back. A reveal through that row
// asks the backend for its rows, rather than waiting for rows no tree
// would bring and ending much later, while the user browses (#649).
void LibraryQueueSmokeTest::revealKeyAsksForTheRowsOfAnExpandedRowTheBackendForgot() {
    const QString artistX = QStringLiteral("artist|/music|Artist X");
    const QString albumX = QStringLiteral("album|/music|Artist X|Album");
    const QString trackX = QStringLiteral("/music/Artist X/Album/01.flac");
    const QString trackKeyX = QStringLiteral("track|") + trackX;
    const QString artistY = QStringLiteral("artist|/music|Artist Y");
    // Artist X absent (-1), sent collapsed (0), with its album collapsed
    // (1), or with the album's track (2).
    const auto tree = [&](int x) {
        QVector<BinaryTreeRow> rows;
        if (x >= 0) {
            rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("Artist X"), artistX,
                QStringLiteral("Artist X"), QStringLiteral("/music/Artist X"), {}, {}, {}});
        }
        if (x >= 1) {
            rows.push_back(BinaryTreeRow{2, 1, -1, 0, 1, QStringLiteral("Album"), albumX,
                QStringLiteral("Artist X"), QStringLiteral("/music/Artist X/Album"), {}, {},
                QStringList{trackX}});
        }
        if (x >= 2) {
            rows.push_back(BinaryTreeRow{4, 2, -1, 1, 0, QStringLiteral("01"), trackKeyX,
                QStringLiteral("Artist X"), trackX, {}, trackX, QStringList{trackX}});
        }
        rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("Artist Y"), artistY,
            QStringLiteral("Artist Y"), QStringLiteral("/music/Artist Y"), {}, {}, {}});
        return encodeRows(rows);
    };
    const auto askedKeys = [](const QSignalSpy &spy) {
        QStringList asked;
        for (const QList<QVariant> &expansion : spy) {
            if (expansion.at(1).toBool()) {
                asked.push_back(expansion.at(0).toString());
            }
        }
        return asked;
    };

    LibraryTreeModel model;
    QVERIFY(applyLibraryTree(model, tree(0)));
    // The user expands artist X and its album, and their rows come.
    model.toggleKey(artistX);
    QVERIFY(applyLibraryTree(model, tree(1)));
    model.toggleKey(albumX);
    QVERIFY(applyLibraryTree(model, tree(2)));
    QCOMPARE(model.rowCount(), 4);
    // Artist X leaves the library, and the backend forgets both expansions.
    QVERIFY(applyLibraryTree(model, tree(-1)));
    // It comes back, collapsed as far as the backend knows.
    QVERIFY(applyLibraryTree(model, tree(0)));
    const int artistRow = model.indexForSelectionKey(artistX);
    QVERIFY(model.data(model.index(artistRow, 0), LibraryTreeModel::ExpandedRole).toBool());

    QSignalSpy expansions(&model, &LibraryTreeModel::nodeExpansionRequested);
    QSignalSpy finished(&model, &LibraryTreeModel::revealFinished);
    QCOMPARE(model.revealKey(QStringList{artistX, albumX}, trackKeyX), -1);
    QVERIFY(model.revealPending());
    // It asks for the artist's rows; the album's row is not here yet.
    QCOMPARE(askedKeys(expansions), QStringList{artistX});
    // A tree from before the backend heard of it asks for nothing again.
    QVERIFY(applyLibraryTree(model, tree(0)));
    QVERIFY(model.revealPending());
    QCOMPARE(expansions.count(), 1);

    // The album comes without its track: the reveal asks for it, once.
    QVERIFY(applyLibraryTree(model, tree(1)));
    QVERIFY(model.revealPending());
    QCOMPARE(askedKeys(expansions), (QStringList{artistX, albumX}));
    QVERIFY(applyLibraryTree(model, tree(1)));
    QCOMPARE(expansions.count(), 2);
    QCOMPARE(finished.count(), 0);

    // The backend's answer ends the reveal on the row.
    QVERIFY(applyLibraryTree(model, tree(2)));
    QCOMPARE(finished.count(), 1);
    QCOMPARE(finished.at(0).at(0).toString(), trackKeyX);
    QCOMPARE(finished.at(0).at(1).toInt(), 2);
    QVERIFY(!model.revealPending());
    QCOMPARE(expansions.count(), 2);

    // Collapse All ends a waiting reveal also with no row expanded, as
    // before the first tree.
    LibraryTreeModel empty;
    QCOMPARE(empty.revealKey({}, trackKeyX), -1);
    QVERIFY(empty.revealPending());
    empty.collapseAll();
    QVERIFY(!empty.revealPending());
}

// A reveal asked for while a scan sends tree after tree ends with the first
// tree the model has parsed in full that answers it: when the track is not
// in it yet, as not found. The scan's later trees, which have the track,
// do not end it again, nor move to the row (#649).
void LibraryQueueSmokeTest::revealKeyDuringAScanEndsWithTheTreeThatAnswersIt() {
    const QString artistN = QStringLiteral("artist|/music|New Artist");
    const QString albumN = QStringLiteral("album|/music|New Artist|Album");
    const QString trackN = QStringLiteral("/music/New Artist/Album/01.flac");
    const QString trackKeyN = QStringLiteral("track|") + trackN;
    // Enough artists that the model parses each tree off the UI thread.
    const auto tree = [&](int artists, bool withNew) {
        QVector<BinaryTreeRow> rows;
        for (int i = 0; i < artists; ++i) {
            const QString name = QStringLiteral("Scanned Artist %1").arg(i, 4, 10, QLatin1Char('0'));
            rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, name, QStringLiteral("artist|/music|") + name,
                name, QStringLiteral("/music/") + name, {}, {}, {}});
        }
        if (withNew) {
            rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("New Artist"), artistN,
                QStringLiteral("New Artist"), QStringLiteral("/music/New Artist"), {}, {}, {}});
            rows.push_back(BinaryTreeRow{2, 1, -1, 0, 1, QStringLiteral("Album"), albumN,
                QStringLiteral("New Artist"), QStringLiteral("/music/New Artist/Album"), {}, {},
                QStringList{trackN}});
            rows.push_back(BinaryTreeRow{4, 2, -1, 1, 0, QStringLiteral("01"), trackKeyN,
                QStringLiteral("New Artist"), trackN, {}, trackN, QStringList{trackN}});
        }
        return encodeRows(rows);
    };
    QVERIFY(tree(200, false).size() > 16 * 1024);

    LibraryTreeModel model;
    QVERIFY(applyLibraryTree(model, tree(200, false)));
    QSignalSpy finished(&model, &LibraryTreeModel::revealFinished);
    // The scan's next tree is parsed, and one more waits, as the reveal comes.
    model.setLibraryTreeFromBinary(tree(220, false));
    QVERIFY(model.parsing());
    model.setLibraryTreeFromBinary(tree(240, false));
    QCOMPARE(model.revealKey(QStringList{artistN, albumN}, trackKeyN), -1);
    QVERIFY(model.revealPending());
    QCOMPARE(finished.count(), 0);

    // The tree that waited answers it: the track is not in the library yet.
    QTRY_VERIFY(!model.parsing());
    QCOMPARE(model.rowCount(), 240);
    QCOMPARE(finished.count(), 1);
    QCOMPARE(finished.at(0).at(0).toString(), trackKeyN);
    QCOMPARE(finished.at(0).at(1).toInt(), -1);
    QVERIFY(!model.revealPending());

    // The scan reaches the track: its rows come and nothing moves to them.
    QVERIFY(applyLibraryTree(model, tree(240, true)));
    QVERIFY(model.indexForSelectionKey(trackKeyN) >= 0);
    QCOMPARE(finished.count(), 1);
    QVERIFY(!model.revealPending());
}

void LibraryQueueSmokeTest::queueMovesAndDropsActOnEveryHighlightedRow() {
    QQmlApplicationEngine engine;
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers
Item {
    id: harness
    property var commands: []
    property alias controller: controller
    property var libraryInserts: []
    QtObject {
        id: bridge
        property var queueRows: null
        property int queueLength: 8
        property int selectedQueueIndex: -1
        property int playingQueueIndex: -1
        property string playbackState: "Stopped"
        property string currentTrackPath: ""
        function record(command) { harness.commands = harness.commands.concat([command]) }
        function selectQueueIndex(index) { selectedQueueIndex = index }
        function moveQueueRows(rows, before) { record("move " + rows.join(",") + " before " + before) }
        function shiftQueueRows(rows, direction) { record("shift " + rows.join(",") + " by " + direction) }
        function insertPaths(paths, row) { record("insert " + paths.join(",") + " at " + row) }
        function queuePathAt(index) { return "" }
    }
    QtObject {
        id: libraryController
        function insertRowItems(rowMap, row) {
            harness.libraryInserts = harness.libraryInserts.concat([rowMap.selectionKey + "@" + row])
        }
    }
    Controllers.QueueController {
        id: controller
        uiBridge: bridge
        tagEditorApi: null
        openTagEditorDialog: function() {}
        autoCenterSelection: false
    }
    function select(rows) { controller.setSelectedIndices(rows) }
    function dropQueueRows(from, at) { controller.dropQueueRows(from, at) }
    function dropLibraryRow(key, at) {
        controller.dropLibraryRow(libraryController, { selectionKey: key }, at)
    }
    function takeCommands() {
        const taken = harness.commands.join("; ")
        harness.commands = []
        return taken
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controller").value<QObject *>();
    QVERIFY(controller != nullptr);
    const auto takeCommands = [&root]() {
        QVariant taken;
        QMetaObject::invokeMethod(root.data(), "takeCommands", Q_RETURN_ARG(QVariant, taken));
        return taken.toString();
    };
    const auto select = [&root](const QVariantList &rows) {
        QVERIFY(QMetaObject::invokeMethod(root.data(), "select", Q_ARG(QVariant, QVariant(rows))));
    };
    const auto drop = [&root](int from, int at) {
        QVERIFY(QMetaObject::invokeMethod(root.data(), "dropQueueRows",
            Q_ARG(QVariant, from), Q_ARG(QVariant, at)));
    };

    // Move up and down take every highlighted row, contiguous or not.
    select({2, 3});
    QVERIFY(QMetaObject::invokeMethod(controller, "moveSelected", Q_ARG(QVariant, -1)));
    select({1, 4, 6});
    QVERIFY(QMetaObject::invokeMethod(controller, "moveSelected", Q_ARG(QVariant, 1)));
    // The context menu moves the selection it was opened on, or its row.
    QVERIFY(QMetaObject::invokeMethod(controller, "moveRowsOf", Q_ARG(QVariant, 4),
        Q_ARG(QVariant, -1)));
    QVERIFY(QMetaObject::invokeMethod(controller, "moveRowsOf", Q_ARG(QVariant, 5),
        Q_ARG(QVariant, 1)));
    QCOMPARE(takeCommands(), QStringLiteral(
        "shift 2,3 by -1; shift 1,4,6 by 1; shift 1,4,6 by -1; shift 5 by 1"));

    // A drag of a highlighted row moves all of them to the drop line:
    // before, after and between them.
    select({2, 3, 6});
    drop(3, 0);
    drop(2, 8);
    drop(6, 5);
    drop(6, 3);
    // A drag of another row moves that row alone.
    drop(4, 1);
    QCOMPARE(takeCommands(), QStringLiteral(
        "move 2,3,6 before 0; move 2,3,6 before 8; move 2,3,6 before 5; "
        "move 2,3,6 before 3; move 4 before 1"));

    // Library rows and files go in at the drop line too.
    QVERIFY(QMetaObject::invokeMethod(root.data(), "dropLibraryRow",
        Q_ARG(QVariant, QStringLiteral("album|/music|A|B")), Q_ARG(QVariant, 2)));
    QCOMPARE(root->property("libraryInserts").toStringList(),
             QStringList{QStringLiteral("album|/music|A|B@2")});
    QVERIFY(QMetaObject::invokeMethod(controller, "dropExternalPaths",
        Q_ARG(QVariant, QVariant(QStringList{QStringLiteral("/dropped.flac")})),
        Q_ARG(QVariant, 5)));
    QCOMPARE(takeCommands(), QStringLiteral("insert /dropped.flac at 5"));

    // The drop line is between the rows the drop is nearest.
    const auto insertIndex = [controller](double contentY) {
        QVariant index;
        QMetaObject::invokeMethod(controller, "dropInsertIndex", Q_RETURN_ARG(QVariant, index),
            Q_ARG(QVariant, contentY), Q_ARG(QVariant, 20.0));
        return index.toInt();
    };
    QCOMPARE(insertIndex(0.0), 0);
    QCOMPARE(insertIndex(9.0), 0);
    QCOMPARE(insertIndex(11.0), 1);
    QCOMPARE(insertIndex(75.0), 4);
    QCOMPARE(insertIndex(5000.0), 8);
    QCOMPARE(insertIndex(-40.0), 0);
}

void LibraryQueueSmokeTest::queueSelectionFollowsRowRangeMoves() {
    QueueRowsModel rows;
    QVector<QueueRowData> initial;
    for (int number = 0; number < 8; ++number) {
        QueueRowData row;
        row.title = QStringLiteral("Track %1").arg(number);
        row.path = QStringLiteral("/music/%1.flac").arg(number);
        initial.push_back(row);
    }
    rows.setRows(initial);
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("queueRowsModel"), &rows);
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers
Item {
    property alias controller: controller
    QtObject {
        id: bridge
        property var queueRows: queueRowsModel
        property int queueLength: 8
        property int selectedQueueIndex: 2
        property int playingQueueIndex: -1
        property string playbackState: "Stopped"
        property string currentTrackPath: ""
        function selectQueueIndex(index) { selectedQueueIndex = index }
        function queuePathAt(index) { return "" }
    }
    Controllers.QueueController {
        id: controller
        uiBridge: bridge
        tagEditorApi: null
        openTagEditorDialog: function() {}
        autoCenterSelection: false
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controller").value<QObject *>();
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
        Q_ARG(QVariant, QVariant(QVariantList{2, 3, 6}))));
    controller->setProperty("selectionAnchorIndex", 6);
    const auto selection = [controller]() {
        QList<int> indices;
        for (const QVariant &value : controller->property("selectedIndices").toList()) {
            indices.push_back(value.toInt());
        }
        return indices;
    };

    // The backend's row moves for gathering 2, 3 and 6 before row 1: the
    // unmoved rows between them move down past them.
    QVERIFY(rows.moveRows(2, 2, 1));
    QVERIFY(rows.moveRows(6, 1, 3));
    QCOMPARE(rows.rowAt(1)->title, QStringLiteral("Track 2"));
    QCOMPARE(rows.rowAt(3)->title, QStringLiteral("Track 6"));
    QCOMPARE(selection(), (QList<int>{1, 2, 3}));
    QCOMPARE(controller->property("selectionAnchorIndex").toInt(), 3);
    // Rows moved down past the selection leave it in place.
    QVERIFY(rows.moveRows(0, 1, 7));
    QCOMPARE(selection(), (QList<int>{0, 1, 2}));
}

void LibraryQueueSmokeTest::emptyLibraryAndFileMenuAddALibraryFolder() {
    // The bridge runs with the test's own data directories; see main().
    QTemporaryDir music;
    QVERIFY(music.isValid());
    QVERIFY(QDir(music.path()).mkpath(QStringLiteral("First")));
    QVERIFY(QDir(music.path()).mkpath(QStringLiteral("Second")));
    const QString first = QDir(music.path()).filePath(QStringLiteral("First"));
    const QString second = QDir(music.path()).filePath(QStringLiteral("Second"));

    BridgeClient bridge;
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("bridge"), &bridge);
    QQuickWindow *window = loadActiveMainWindow(engine, libraryModel);
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    // The backend tells the UI when it has read the library, also an empty
    // one; only then is no root a first run.
    QTRY_VERIFY_WITH_TIMEOUT(bridge.property("libraryLoaded").toBool(), 10000);
    QCOMPARE(bridge.property("libraryRootCount").toInt(), 0);

    QObject *folderDialog = window->findChild<QObject *>(QStringLiteral("scanFolderDialog"));
    QObject *nameDialog = window->findChild<QObject *>(QStringLiteral("libraryRootNameDialog"));
    QVERIFY(folderDialog != nullptr && nameDialog != nullptr);
    // Picks `folder` in the folder dialog the action opened, then keeps the
    // name the root gets by default.
    const auto chooseFolder = [&](const QString &folder) {
        QTRY_COMPARE(window->property("pendingFolderDialogContext").toString(),
                     QStringLiteral("add-library-root"));
        QVERIFY(QMetaObject::invokeMethod(window, "takeChosenFolder",
                                          Q_ARG(QVariant, folder)));
        QVERIFY(QMetaObject::invokeMethod(folderDialog, "close"));
        QTRY_VERIFY(nameDialog->property("opened").toBool());
        QCOMPARE(nameDialog->property("pathValue").toString(), folder);
        QVERIFY(QMetaObject::invokeMethod(nameDialog, "accept"));
        QTRY_VERIFY(!nameDialog->property("visible").toBool());
    };

    // The first run offers to add a folder, in the queue: the window's one
    // message. The library shows its header with nothing under it.
    QQuickItem *queuePane = window->findChild<QQuickItem *>(QStringLiteral("mainQueuePane"));
    QVERIFY(queuePane != nullptr);
    QTRY_VERIFY(shownItemNamed(queuePane, QStringLiteral("firstRunAddFolderButton")) != nullptr);
    QTRY_VERIFY(clickVisibleButton(window, QStringLiteral("firstRunAddFolderButton")));
    QCOMPARE(folderDialog->property("title").toString(), QStringLiteral("Add Library Folder"));
    chooseFolder(first);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.property("libraryRootCount").toInt(), 1, 10000);

    // So does the File menu, beside the item that adds a folder to the queue.
    QObject *action = window->findChild<QObject *>(QStringLiteral("addLibraryFolderAction"));
    QVERIFY(action != nullptr);
    QCOMPARE(action->property("text").toString(), QStringLiteral("Add Library Fol&der…"));
    QVERIFY(QMetaObject::invokeMethod(action, "trigger"));
    chooseFolder(second);
    QTRY_COMPARE_WITH_TIMEOUT(bridge.property("libraryRootCount").toInt(), 2, 10000);
    QStringList roots;
    for (const QVariant &entry : bridge.property("libraryRootEntries").toList()) {
        roots.push_back(entry.toMap().value(QStringLiteral("path")).toString());
    }
    roots.sort();
    QCOMPARE(roots, (QStringList{first, second}));
    bool queueItemFound = false;
    for (QObject *object : window->findChildren<QObject *>()) {
        if (object->property("text").toString() == QStringLiteral("Add &Folder to Queue…")) {
            queueItemFound = true;
        }
    }
    QVERIFY(queueItemFound);
    // The offscreen platform says so for the folder dialog's widget window.
    dropCapturedMessages(QStringLiteral("This plugin does not support propagateSizeHints()"));
}

// A library database that cannot be opened is an error the user sees, not
// a library without folders: nothing offers the first run for it (#759).
void LibraryQueueSmokeTest::aLibraryThatCannotBeOpenedOffersNoFirstRun() {
    // The bridge runs with the test's own data directories; see init(). A
    // folder where the database should be cannot be opened as one.
    const QString database = QDir(qEnvironmentVariable("XDG_DATA_HOME"))
        .filePath(QStringLiteral("ferrous/library.sqlite3"));
    QVERIFY(QDir().mkpath(database));

    BridgeClient bridge;
    QSignalSpy reported(&bridge, &BridgeClient::bridgeError);
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("bridge"), &bridge);
    QQuickWindow *window = loadActiveMainWindow(engine, libraryModel);
    QVERIFY2(window != nullptr, "Main.qml failed to show");

    // Recent Issues and the status bar have the failure.
    const auto openFailureReported = [&reported]() {
        return std::any_of(reported.cbegin(), reported.cend(), [](const QList<QVariant> &error) {
            return error.value(0).toString().contains(QStringLiteral("could not open the library database"))
                && error.value(1).toInt() == BinaryBridgeCodec::ErrorCategoryLibrary;
        });
    };
    QTRY_VERIFY_WITH_TIMEOUT(openFailureReported(), 10000);
    QObject *errors = window->findChild<QObject *>(QStringLiteral("errorController"));
    QVERIFY(errors != nullptr);
    auto *entries = qvariant_cast<QAbstractItemModel *>(errors->property("entries"));
    QVERIFY(entries != nullptr);
    const int messageRole = entries->roleNames().key("message", -1);
    QVERIFY(messageRole >= 0);
    const auto inRecentIssues = [entries, messageRole]() {
        for (int row = 0; row < entries->rowCount(); ++row) {
            if (entries->data(entries->index(row, 0), messageRole).toString().contains(
                    QStringLiteral("could not open the library database"))) {
                return true;
            }
        }
        return false;
    };
    QTRY_VERIFY(inRecentIssues());
    // The worker said why it stopped, so its end is not reported as a crash
    // as well (#774). The bridge answers a save after it has handled that
    // end, so whatever it reported of it has arrived by then.
    QSignalSpy saved(&bridge, &BridgeClient::stateSaveFinished);
    const quint32 save = bridge.saveStateBeforeQuit();
    QTRY_VERIFY(std::any_of(saved.cbegin(), saved.cend(), [save](const QList<QVariant> &answer) {
        return answer.value(0).value<quint32>() == save;
    }));
    const int categoryRole = entries->roleNames().key("category", -1);
    QVERIFY(categoryRole >= 0);
    QStringList libraryIssues;
    for (int row = 0; row < entries->rowCount(); ++row) {
        const QModelIndex entry = entries->index(row, 0);
        if (entry.data(categoryRole).toInt() == BinaryBridgeCodec::ErrorCategoryLibrary) {
            libraryIssues.append(entry.data(messageRole).toString());
        }
    }
    QVERIFY2(libraryIssues.size() == 1, qPrintable(libraryIssues.join(QStringLiteral(" | "))));
    QVERIFY2(libraryIssues.first().contains(QStringLiteral("could not open the library database")),
             qPrintable(libraryIssues.first()));
    QQuickItem *statusButton = window->findChild<QQuickItem *>(QStringLiteral("statusBarErrorsButton"));
    QVERIFY(statusButton != nullptr);
    QTRY_VERIFY(statusButton->isVisible());

    // The library is not known, so nothing says it has no folders.
    QVERIFY(!bridge.property("libraryLoaded").toBool());
    QQuickItem *queuePane = window->findChild<QQuickItem *>(QStringLiteral("mainQueuePane"));
    QQuickItem *header = window->findChild<QQuickItem *>(QStringLiteral("libraryHeader"));
    QVERIFY(queuePane != nullptr && header != nullptr);
    QVERIFY(shownItemNamed(queuePane, QStringLiteral("firstRunAddFolderButton")) == nullptr);
    QQuickItem *firstRun = itemNamed(queuePane, QStringLiteral("queueFirstRunMessage"));
    QQuickItem *totals = itemNamed(header, QStringLiteral("regionHeaderTotals"));
    QVERIFY(firstRun != nullptr && totals != nullptr);
    QVERIFY(!firstRun->isVisible());
    QCOMPARE(totals->property("text").toString(), QString());
}

void LibraryQueueSmokeTest::queueRowsShowTheirStatesInThePaletteColours() {
    // A length that is not known, as the transport writes it: en dashes,
    // from the bridge and in the row's own fallback.
    QCOMPARE(formatQueueDuration(-1.0), QStringLiteral("\u2013:\u2013\u2013"));
    QCOMPARE(formatQueueDuration(std::numeric_limits<double>::infinity()), QStringLiteral("\u2013:\u2013\u2013"));
    BinaryBridgeCodec::DecodedQueueTrack unknownTrack;
    unknownTrack.path = QStringLiteral("/music/unknown.flac");
    unknownTrack.lengthSeconds = -1.0f;
    QCOMPARE(queueRowFromTrack(unknownTrack).lengthText, QStringLiteral("\u2013:\u2013\u2013"));
    QueueRowsModel rows;
    loadQueueRows(rows, 6);
    QueueRowData unknownLength = *rows.rowAt(5);
    unknownLength.lengthText.clear();
    QVERIFY(rows.updateRow(5, unknownLength));
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, asApplicationWindow(kQueuePaneHarness), &errorText), qPrintable(errorText));
    QObject *root = pane.root.get();
    QQuickWindow *window = pane.window;
    QObject *controller = pane.controller;
    QObject *bridge = pane.bridge;
    QQuickItem *view = pane.view;
    QObject *palette = nullptr;
    for (QObject *object : root->findChildren<QObject *>()) {
        if (object->property("uiSelectionColor").isValid() && object->property("boldFont").isValid()) {
            palette = object;
        }
    }
    QVERIFY(palette != nullptr);
    QObject *errors = root->findChild<QObject *>(QStringLiteral("errorController"));
    QVERIFY(errors != nullptr);
    QTRY_VERIFY(!queueRowPoint(view, 5, 0.5).isNull());
    const auto row = [view](int index) {
        QQuickItem *item = nullptr;
        QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, index));
        return item;
    };
    // The first item named `name` in row `index`, at any depth.
    const auto inRow = [&row](int index, const QString &name) -> QQuickItem * {
        QQuickItem *item = row(index);
        if (item == nullptr) {
            return nullptr;
        }
        QList<QQuickItem *> pending{item};
        while (!pending.isEmpty()) {
            QQuickItem *next = pending.takeFirst();
            if (next->objectName() == name) {
                return next;
            }
            pending.append(next->childItems());
        }
        return nullptr;
    };
    const auto cell = [&inRow](int index, const QString &column) {
        return inRow(index, QStringLiteral("queueCell_") + column);
    };
    const auto glyph = [&inRow](int index) { return inRow(index, QStringLiteral("queueRowState")); };
    const auto glyphName = [&glyph](int index) {
        QQuickItem *item = glyph(index);
        return item != nullptr && item->isVisible() ? item->property("source").toString() : QString();
    };
    // The selection tint and ring of a row, or a transparent colour.
    const auto tint = [&inRow](int index) {
        QQuickItem *item = inRow(index, QStringLiteral("rowBackgroundTint"));
        return item != nullptr && item->isVisible()
            ? item->property("color").value<QColor>().name(QColor::HexArgb)
            : QStringLiteral("#00000000");
    };
    const auto ring = [&inRow](int index) {
        QQuickItem *item = inRow(index, QStringLiteral("rowBackgroundTint"));
        return item != nullptr && item->isVisible()
            && QQmlProperty(item, QStringLiteral("border.width")).read().toReal() > 0;
    };
    // As 8-bit ARGB: the palette mixes its colours at a finer precision.
    const auto color = [](QObject *object) {
        return object->property("color").value<QColor>().name(QColor::HexArgb);
    };
    const auto paletteColor = [palette](const char *name) {
        return palette->property(name).value<QColor>().name(QColor::HexArgb);
    };
    const auto weight = [](QObject *text) { return text->property("font").value<QFont>().weight(); };

    // The rows' data, in the tokens' colours, with no alternating rows.
    QCOMPARE(cell(0, "title")->property("text").toString(), QStringLiteral("Track 0"));
    QCOMPARE(cell(3, "order")->property("text").toString(), QStringLiteral("4"));
    QCOMPARE(cell(3, "length")->property("text").toString(), QStringLiteral("1:00"));
    QCOMPARE(cell(3, "artist")->property("text").toString(), QString());
    QCOMPARE(cell(5, "length")->property("text").toString(), QStringLiteral("\u2013:\u2013\u2013"));
    QCOMPARE(glyphName(0), QString());
    QCOMPARE(tint(0), QStringLiteral("#00000000"));
    QCOMPARE(tint(1), QStringLiteral("#00000000"));
    QCOMPARE(color(cell(1, "title")), paletteColor("text"));
    QCOMPARE(color(cell(1, "artist")), paletteColor("textColumn"));
    QCOMPARE(color(cell(1, "album")), paletteColor("textColumn"));
    QCOMPARE(color(cell(1, "order")), paletteColor("textTertiary"));
    QCOMPARE(color(cell(1, "length")), paletteColor("textSecondary"));
    QCOMPARE(cell(1, "title")->property("font").value<QFont>().family(),
             palette->property("baseFont").value<QFont>().family());
    QCOMPARE(weight(cell(1, "title")), QFont::Normal);
    // Text sits on whole pixels.
    QCOMPARE(cell(1, "title")->y(), std::round(cell(1, "title")->y()));

    // The playing row: an amber play glyph and a semibold amber title.
    bridge->setProperty("playingQueueIndex", 2);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(glyphName(2), QStringLiteral("media-playback-start"));
    QCOMPARE(color(glyph(2)), paletteColor("now"));
    QCOMPARE(color(cell(2, "title")), paletteColor("now"));
    QCOMPARE(weight(cell(2, "title")), QFont::DemiBold);
    QCOMPARE(glyphName(1), QString());
    QVERIFY(row(2)->property("isCurrentQueueRow").toBool());
    // Paused: the pause glyph; amber stays.
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_COMPARE(glyphName(2), QStringLiteral("media-playback-pause"));
    QCOMPARE(color(glyph(2)), paletteColor("now"));
    QCOMPARE(color(cell(2, "title")), paletteColor("now"));
    // Stopped: a neutral stop mark in the secondary text, and the title
    // without the amber but still semibold, so the loaded track stays easy
    // to find (in the plain weight only a small grey square marked it).
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_COMPARE(glyphName(2), QStringLiteral("media-playback-stop"));
    QCOMPARE(color(glyph(2)), paletteColor("textSecondary"));
    QTRY_COMPARE(color(cell(2, "title")), paletteColor("text"));
    QCOMPARE(weight(cell(2, "title")), QFont::DemiBold);
    QCOMPARE(weight(cell(1, "title")), QFont::Normal);
    // Another current row takes the weight with it.
    bridge->setProperty("playingQueueIndex", 1);
    QTRY_COMPARE(weight(cell(1, "title")), QFont::DemiBold);
    QCOMPARE(weight(cell(2, "title")), QFont::Normal);
    bridge->setProperty("playingQueueIndex", 2);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));

    // An unreadable file: the status bar's error mark, at its size and
    // in its negative colour, and a quieter title (Breeze's dialog-warning
    // as a mask was a solid grey triangle).
    QVERIFY(errors->setProperty("unreadablePaths",
                                QVariantMap{{QStringLiteral("/music/3.flac"),
                                             QStringLiteral("Cannot read the file")}}));
    QTRY_VERIFY(glyphName(3).endsWith(QStringLiteral("/assets/status-error.svg")));
    QCOMPARE(color(glyph(3)), paletteColor("negative"));
    QVERIFY(glyph(3)->property("isMask").toBool());
    QVariant warningSize;
    QVERIFY(QMetaObject::invokeMethod(palette, "scaledSize", Q_RETURN_ARG(QVariant, warningSize), Q_ARG(QVariant, 16)));
    QCOMPARE(glyph(3)->width(), warningSize.toReal());
    QCOMPARE(glyph(3)->height(), warningSize.toReal());
    QQuickItem *indicatorCell = cell(3, "indicator");
    const QPointF warningCentre = glyph(3)->mapToItem(row(3), QPointF(glyph(3)->width() / 2, glyph(3)->height() / 2));
    // Centred in the state glyph's lane, clear of the pane's seam.
    QQuickItem *queuePane = window->findChild<QQuickItem *>(QStringLiteral("queuePane"));
    QVERIFY(queuePane != nullptr);
    QVERIFY(std::abs(warningCentre.x() - (indicatorCell->x() + queuePane->property("stateGlyphLaneCentre").toReal()))
            <= 0.5);
    QVERIFY(glyph(3)->mapToItem(row(3), QPointF()).x() >= indicatorCell->x() + 4);
    // On the middle of the figures beside it.
    const qreal figuresMiddle = cell(3, "order")->y() + cell(3, "order")->property("baselineOffset").toReal()
        - queuePane->property("figureMiddle").toReal();
    QVERIFY2(std::abs(warningCentre.y() - figuresMiddle) <= 0.5,
             qPrintable(QStringLiteral("%1 vs %2").arg(warningCentre.y()).arg(figuresMiddle)));
    QVERIFY(glyph(3)->mapToItem(row(3), QPointF(glyph(3)->width(), 0)).x() <= cell(3, "order")->x());
    QCOMPARE(color(cell(3, "title")), paletteColor("textSecondary"));
    QCOMPARE(row(3)->property("unreadableReason").toString(), QStringLiteral("Cannot read the file"));
    QVERIFY(errors->setProperty("unreadablePaths", QVariantMap{}));
    QTRY_COMPARE(glyphName(3), QString());

    // Highlighted rows, the playing one among them: the inactive tint while
    // the queue has no focus, and tertiary text steps up to the selected
    // row's own.
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
        Q_ARG(QVariant, QVariant(QVariantList{2, 4}))));
    QTRY_COMPARE(tint(4), paletteColor("selectionInactive"));
    QCOMPARE(tint(2), paletteColor("selectionInactive"));
    QCOMPARE(tint(3), QStringLiteral("#00000000"));
    QCOMPARE(color(cell(4, "order")), paletteColor("textTertiarySelected"));
    QCOMPARE(color(cell(3, "order")), paletteColor("textTertiary"));
    QCOMPARE(color(cell(2, "title")), paletteColor("nowSelected"));
    QVERIFY(!ring(4));
    // With focus from the keyboard, in the active window: the active tint,
    // and a ring on the current row only.
    bridge->setProperty("selectedQueueIndex", 4);
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    // The activation may hand the queue the focus, which is not the
    // keyboard's: Tab brings it back.
    view->setFocus(false);
    QTRY_VERIFY(!view->hasActiveFocus());
    view->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(view->hasActiveFocus());
    QTRY_COMPARE(tint(4), paletteColor("selection"));
    QCOMPARE(tint(2), paletteColor("selection"));
    QVERIFY(ring(4));
    QVERIFY(!ring(2));
    // The pointer over a selected row steps its tint toward the text, with
    // the hover's fade, and back; the other selected row keeps its own.
    QTest::mouseMove(window, queueRowPoint(view, 4, 0.5));
    QTRY_COMPARE(tint(4), paletteColor("selectionHovered"));
    QCOMPARE(tint(2), paletteColor("selection"));
    QCOMPARE(color(cell(2, "title")), paletteColor("nowSelected"));
    QTest::mouseMove(window, queueRowPoint(view, 3, 0.5));
    QTRY_COMPARE(tint(4), paletteColor("selection"));
    QCOMPARE(tint(3), QStringLiteral("#00000000"));
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
        Q_ARG(QVariant, QVariant(QVariantList{4}))));
    QTRY_COMPARE(tint(2), QStringLiteral("#00000000"));

    // A palette change at runtime reaches the rows.
    const QString oldSelection = paletteColor("selection");
    QObject *windowPalette = root->property("palette").value<QObject *>();
    QVERIFY(windowPalette != nullptr);
    QVERIFY(windowPalette->setProperty("base", QColor("#203040")));
    QVERIFY(windowPalette->setProperty("window", QColor("#102030")));
    QTRY_COMPARE(paletteColor("view"), QStringLiteral("#ff203040"));
    QVERIFY(paletteColor("selection") != oldSelection);
    QTRY_COMPARE(tint(4), paletteColor("selection"));
    QCOMPARE(color(root->findChild<QQuickItem *>(QStringLiteral("queuePane"))),
             QStringLiteral("#ff203040"));

    // So does a font change, and the cells stay in their header's columns.
    QFont larger = root->property("font").value<QFont>();
    larger.setPointSizeF((larger.pointSizeF() > 0 ? larger.pointSizeF() : 10.0) * 2);
    QVERIFY(root->setProperty("font", larger));
    QTRY_COMPARE(cell(1, "title")->property("font").value<QFont>().pointSizeF(), larger.pointSizeF());
    QTRY_COMPARE(row(1)->height(), palette->property("rowHeight").toReal());
    QQuickItem *titleCell = cell(1, "title");
    QVERIFY(titleCell->y() >= 0 && titleCell->y() + titleCell->height() <= row(1)->height() + 0.5);
}

void LibraryQueueSmokeTest::queueStateGlyphGrowsWithTheFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The playing row's glyph grows with the font, from its 12 px at the
// default 10 pt, on whole pixels, and is drawn at that size (at 24 pt
// Kirigami rounded the 29 px glyph down to a 22 px theme icon, a 16 px
// triangle beside 33 px text).
void LibraryQueueSmokeTest::queueStateGlyphGrowsWithTheFont() {
    QFETCH(qreal, pointSize);
    const int side = qRound(12 * pointSize / 10);
    QueueRowsModel rows;
    loadQueueRows(rows, 4);
    // The glyph's column as wide as the app makes it, which grows with the
    // rows.
    QByteArray source = asApplicationWindow(kQueuePaneHarness);
    source.replace("playlistIndicatorColumnWidth: 22",
                   "playlistIndicatorColumnWidth: Math.round(palette.rowHeight * 28 / 26)");
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, source, &errorText), qPrintable(errorText));
    QQuickWindow *window = pane.window;
    QFont font = window->property("font").value<QFont>();
    font.setPointSizeF(pointSize);
    QVERIFY(window->setProperty("font", font));
    pane.bridge->setProperty("playingQueueIndex", 1);
    pane.bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QQuickItem *view = pane.view;
    QQuickItem *glyph = nullptr;
    QTRY_VERIFY([&]() {
        QQuickItem *row = nullptr;
        QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, 1));
        glyph = row != nullptr ? row->findChild<QQuickItem *>(QStringLiteral("queueRowState")) : nullptr;
        return glyph != nullptr && glyph->isVisible() && glyph->width() == side;
    }());
    QCOMPARE(glyph->height(), qreal(side));
    // At least 0.9 of the font's pixel size from 24 pt.
    const int fontPixels = QFontInfo(font).pixelSize();
    if (pointSize >= 24) {
        QVERIFY2(side >= 0.9 * fontPixels, qPrintable(QStringLiteral("%1 for %2 px").arg(side).arg(fontPixels)));
    }
    QTRY_COMPARE(glyph->property("source").toString(), QStringLiteral("media-playback-start"));
    // Painted at its size, not at a theme icon size under it.
    QCOMPARE(glyph->property("paintedWidth").toReal(), qreal(side));

    // As drawn: Breeze's play triangle is 3/4 of its 16 px icon's height
    // and 2/3 of its 24 px one's, less its thin tips; rounded down to 22 px,
    // it had 14 px of ink in the 29. The pixels at least half as strong as
    // the strongest, so that how the mask is coloured offscreen doesn't
    // count.
    const QRect inked = [&]() {
        const QImage image = window->grabWindow();
        const qreal scale = static_cast<qreal>(image.width()) / window->width();
        const QRectF rect(glyph->mapToScene(QPointF(0, 0)), glyph->size());
        const QRect device(QPoint(int(std::floor(rect.left() * scale)), int(std::floor(rect.top() * scale))),
                           QPoint(int(std::ceil(rect.right() * scale)) - 1, int(std::ceil(rect.bottom() * scale)) - 1));
        const QColor background = image.pixelColor(device.topLeft());
        const auto distance = [&background](const QColor &pixel) {
            return std::max({std::abs(pixel.red() - background.red()), std::abs(pixel.green() - background.green()),
                             std::abs(pixel.blue() - background.blue())});
        };
        int strongest = 0;
        for (int y = device.top(); y <= device.bottom(); ++y) {
            for (int x = device.left(); x <= device.right(); ++x) {
                strongest = std::max(strongest, distance(image.pixelColor(x, y)));
            }
        }
        QRect bounds;
        for (int y = device.top(); strongest >= 16 && y <= device.bottom(); ++y) {
            for (int x = device.left(); x <= device.right(); ++x) {
                if (distance(image.pixelColor(x, y)) * 2 >= strongest) {
                    bounds |= QRect(int(x / scale), int(y / scale), 1, 1);
                }
            }
        }
        return bounds;
    }();
    QVERIFY2(inked.height() >= 0.55 * side,
             qPrintable(QStringLiteral("%1 px of ink in a %2 px glyph").arg(inked.height()).arg(side)));
}

void LibraryQueueSmokeTest::draggingAHighlightedQueueRowMovesEveryHighlightedRow() {
    QueueRowsModel rows;
    loadQueueRows(rows, 10);
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, kQueuePaneHarness, &errorText), qPrintable(errorText));
    QQuickWindow *window = pane.window;
    QObject *controller = pane.controller;
    QQuickItem *view = pane.view;
    QTRY_VERIFY(!queueRowPoint(view, 9, 0.5).isNull());

    // Rows 2, 3 and 6 are highlighted; row 3 is dragged, with no modifier,
    // into the upper half of row 8.
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
        Q_ARG(QVariant, QVariant(QVariantList{2, 3, 6}))));
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, queueRowPoint(view, 3, 0.5));
    // The press alone keeps the highlight: it may be the start of a drag.
    QCOMPARE(queueSelection(controller), (QList<int>{2, 3, 6}));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, queueRowPoint(view, 3, 0.5));
    // A click that was not a drag selects the row alone.
    QCOMPARE(queueSelection(controller), (QList<int>{3}));
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
        Q_ARG(QVariant, QVariant(QVariantList{2, 3, 6}))));

    dragWithMouse(window, queueRowPoint(view, 3, 0.5), queueRowPoint(view, 8, 0.25));
    QCOMPARE(pane.takeCommands(), QStringLiteral("move 2,3,6 before 8"));
    QCOMPARE(queueSelection(controller), (QList<int>{2, 3, 6}));

    // A row that is not highlighted is dragged alone.
    dragWithMouse(window, queueRowPoint(view, 0, 0.5), queueRowPoint(view, 5, 0.75));
    QCOMPARE(pane.takeCommands(), QStringLiteral("move 0 before 6"));
    QCOMPARE(queueSelection(controller), (QList<int>{0}));
}

void LibraryQueueSmokeTest::queueDropsFollowTheRowsAfterRowsAboveAreRemoved() {
    QueueRowsModel rows;
    loadQueueRows(rows, 60);
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, kQueuePaneHarness, &errorText), qPrintable(errorText));
    QQuickItem *view = pane.view;
    QObject *bridge = pane.bridge;
    auto *dropArea = pane.root->findChild<QQuickItem *>(QStringLiteral("playlistDropArea"));
    QVERIFY(dropArea != nullptr);
    QTRY_VERIFY(view->height() > 0);
    const double rowHeight = view->property("rowHeight").toDouble();

    // Row 20 at the top; then the five rows at the top of the queue go,
    // which leaves row 15 there and the list's origin five rows down.
    QVERIFY(QMetaObject::invokeMethod(view, "positionViewAtIndex", Q_ARG(int, 20),
        Q_ARG(int, 0 /* ListView.Beginning */)));
    QCoreApplication::processEvents();
    QVERIFY(rows.removeRowsAt(0, 5));
    bridge->setProperty("queueLength", 55);
    QCoreApplication::processEvents();
    QVERIFY(QMetaObject::invokeMethod(view, "forceLayout"));
    QVERIFY2(std::abs(view->property("originY").toDouble()) > rowHeight,
             qPrintable(QString::number(view->property("originY").toDouble())));
    const double viewTop = dropArea->mapFromItem(view, QPointF(0, 0)).y();
    QQuickItem *top = nullptr;
    int topIndex = -1;
    QMetaObject::invokeMethod(view, "indexAt", Q_RETURN_ARG(int, topIndex), Q_ARG(qreal, 10.0),
        Q_ARG(qreal, view->property("contentY").toReal() + 1.0));
    QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, top), Q_ARG(int, topIndex));
    QVERIFY(top != nullptr);
    const double topRowY = dropArea->mapFromItem(top, QPointF(0, 0)).y();
    QCOMPARE(rows.rowAt(topIndex)->title, QStringLiteral("Track 20"));

    // A drop in the top row's upper half goes before it, one in the lower
    // half of the row three down after that row, and the line is there:
    // its 2 px straddle the boundary, one above it, inside the view at
    // its top (it lay in the lower row).
    const auto dropAt = [&](double y) {
        QVERIFY(QMetaObject::invokeMethod(dropArea, "updateQueueDropIndicator", Q_ARG(QVariant, y)));
    };
    dropAt(topRowY + rowHeight * 0.25);
    QCOMPARE(dropArea->property("queueDropInsertIndex").toInt(), topIndex);
    QVERIFY(std::abs(dropArea->property("queueDropIndicatorY").toDouble()
                     - std::max(viewTop, topRowY - 1)) < 0.5);
    dropAt(topRowY + rowHeight * 2.75);
    QCOMPARE(dropArea->property("queueDropInsertIndex").toInt(), topIndex + 3);
    QVERIFY(std::abs(dropArea->property("queueDropIndicatorY").toDouble()
                     - (topRowY + rowHeight * 3 - 1)) < 0.5);
}

// The drop line runs to the scrollbar's lane while the scrollbar shows,
// and to the queue's edge when it does not, as the focus ring does (it
// stopped 8 px short with no scrollbar).
void LibraryQueueSmokeTest::queueDropLineKeepsTheScrollbarLaneOnlyWhileItShows() {
    QueueRowsModel rows;
    loadQueueRows(rows, 4);
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, kQueuePaneHarness, &errorText), qPrintable(errorText));
    QQuickItem *view = pane.view;
    auto *indicator = pane.root->findChild<QQuickItem *>(QStringLiteral("queueDropIndicator"));
    auto *scrollBar = pane.root->findChild<QQuickItem *>(QStringLiteral("queueScrollBar"));
    auto *dropArea = pane.root->findChild<QQuickItem *>(QStringLiteral("playlistDropArea"));
    QVERIFY(indicator != nullptr && scrollBar != nullptr && dropArea != nullptr);
    QTRY_VERIFY(view->height() > 0);
    const double rowHeight = view->property("rowHeight").toDouble();
    const double lane = scrollBar->property("lane").toDouble();
    QVERIFY(lane > 0);

    // A short queue: no scrollbar, and the line runs to the edge.
    QTRY_VERIFY(view->property("count").toInt() == 4);
    QVERIFY(!scrollBar->isVisible());
    QCOMPARE(indicator->x(), dropArea->mapFromItem(view, QPointF(0, 0)).x());
    QCOMPARE(indicator->width(), view->width());
    QCOMPARE(indicator->height(), 2.0);
    // Between rows 2 and 3: one pixel above the boundary and one below.
    QVERIFY(QMetaObject::invokeMethod(dropArea, "updateQueueDropIndicator",
                                      Q_ARG(QVariant, dropArea->mapFromItem(view, QPointF(0, rowHeight * 2.75)).y())));
    QCOMPARE(dropArea->property("queueDropInsertIndex").toInt(), 3);
    const double boundary = dropArea->mapFromItem(view, QPointF(0, rowHeight * 3)).y();
    QCOMPARE(indicator->y(), boundary - 1);
    QCOMPARE(indicator->y() + indicator->height() / 2, boundary);

    // A long one: the scrollbar shows, and the line stops where the rows'
    // focus ring does, 2 px short of its lane.
    QVERIFY(rows.insertRowsAt(4, queueRows(4, 60)));
    pane.bridge->setProperty("queueLength", 60);
    QTRY_VERIFY(scrollBar->isVisible());
    QCOMPARE(indicator->width(), view->width() - lane - 2);
}

namespace {

// The library controller with a saved view state whose selection is in
// artist A, over `testLibraryModel`, with the bridge's saves in `savedKeys`.
// It saves at once: the tests check what it saves, not when.
const QByteArray kRestoreHarness = QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    width: 320
    height: 240
    property alias controllerRef: controller
    property alias savedKeys: bridge.savedKeys

    QtObject {
        id: bridge
        property int libraryTrackCount: 2
        property bool libraryViewStateAvailable: true
        property var libraryExpandedKeys: ["artist|/music|Artist A"]
        property string libraryViewSelectionKey: "track|/music/Artist A/01.flac"
        property string libraryViewAnchorKey: ""
        property real libraryViewAnchorOffset: 0
        property var savedKeys: []
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) {
            savedKeys = savedKeys.concat([selectionKey])
        }
        function setLibraryNodeExpanded(key, expanded) {}
    }
    QtObject { id: tagEditorApi }

    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: testLibraryModel
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
        viewStatePersistTimer.interval: 0
    }

    ListView {
        id: view
        readonly property real rowHeight: 24
        anchors.fill: parent
        model: testLibraryModel
        delegate: Item { width: view.width; height: view.rowHeight }
        Component.onCompleted: controller.registerView(view)
    }

    function start() { controller.requestTreeApply(1, treeBytes) }
    function searchReveal() {
        controller.requestRevealForSearchRow({ artistKey: "artist|/music|Artist B" })
    }
    function clickRow(row) {
        controller.handleRowSelection(
            row, testLibraryModel.rowDataForRow(row), Qt.LeftButton, Qt.NoModifier)
    }
}
)QML");

// Artist A's rows are not loaded yet; artist B's are.
QVector<BinaryTreeRow> restoreHarnessRows() {
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("Artist A (1)"),
        QStringLiteral("artist|/music|Artist A"), QStringLiteral("Artist A"),
        QStringLiteral("/music/Artist A"), {}, {}, {}});
    rows.push_back(BinaryTreeRow{1, 0, -1, 0, 1, QStringLiteral("Artist B (1)"),
        QStringLiteral("artist|/music|Artist B"), QStringLiteral("Artist B"),
        QStringLiteral("/music/Artist B"), {}, {}, {}});
    const QString trackB = QStringLiteral("/music/Artist B/01.flac");
    rows.push_back(BinaryTreeRow{4, 1, -1, 1, 0, QStringLiteral("01"),
        QStringLiteral("track|") + trackB, QStringLiteral("Artist B"), trackB, {}, trackB,
        QStringList{trackB}});
    return rows;
}

} // namespace

void LibraryQueueSmokeTest::aRevealDuringTheSavedViewRestoreKeepsSavingTheView() {
    const QString trackB = QStringLiteral("/music/Artist B/01.flac");
    const QVector<BinaryTreeRow> rows = restoreHarnessRows();
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    engine.rootContext()->setContextProperty(QStringLiteral("treeBytes"), encodeRows(rows));
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, kRestoreHarness, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controllerRef").value<QObject *>();

    // The saved selection is in artist A, whose rows the backend has not
    // sent, so the restore waits for them.
    QVERIFY(QMetaObject::invokeMethod(root.get(), "start"));
    QVERIFY(controller->property("restoringViewState").toBool());
    QVERIFY(model.revealPending());

    // The user reveals artist B from the search first: the restore ends.
    QVERIFY(QMetaObject::invokeMethod(root.get(), "searchReveal"));
    QCOMPARE(controller->property("selectedSelectionKey").toString(),
             QStringLiteral("artist|/music|Artist B"));
    QVERIFY(!controller->property("restoringViewState").toBool());
    QVERIFY(!model.revealPending());
    QTRY_COMPARE(root->property("savedKeys").toStringList().value(0),
                 QStringLiteral("artist|/music|Artist B"));

    // What the user selects next is saved too.
    const int trackRow = model.indexForSelectionKey(QStringLiteral("track|") + trackB);
    QVERIFY(trackRow > 0);
    QVERIFY(QMetaObject::invokeMethod(root.get(), "clickRow", Q_ARG(QVariant, trackRow)));
    QTRY_COMPARE(root->property("savedKeys").toStringList().last(), QStringLiteral("track|") + trackB);
}

// The library has the focus before its rows arrive, as at launch: they
// give the keyboard a current row it shows, and once the saved view comes
// back, scrolled past the first screen, the current row is again one it
// shows (the row picked before it was out of sight, and the first arrow key
// acted on a row the user could not see). A tree without that row gives it
// another one it shows.
void LibraryQueueSmokeTest::aFocusedLibraryGetsACurrentRowItShows() {
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Window 2.15
import "controllers" as Controllers

Window {
    width: 320
    height: 240
    visible: true
    property alias controllerRef: controller
    property alias viewRef: view
    property int version: 0

    QtObject {
        id: bridge
        property int libraryTrackCount: 30
        property bool libraryViewStateAvailable: false
        property var libraryExpandedKeys: ["artist|Artist A"]
        property string libraryViewSelectionKey: ""
        property string libraryViewAnchorKey: "album|Artist A|Album 20"
        property real libraryViewAnchorOffset: 0
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) {}
        function setLibraryNodeExpanded(key, expanded) {}
    }
    QtObject { id: tagEditorApi }

    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: testLibraryModel
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
    }

    // As the main window: a parsed tree finishes the apply.
    Connections {
        target: testLibraryModel
        function onTreeApplied() {
            controller.finishPendingTreeApply()
            controller.tryApplyPersistedViewState()
        }
    }

    ListView {
        id: view
        readonly property real rowHeight: 24
        anchors.fill: parent
        focus: true
        model: testLibraryModel
        delegate: Item { width: view.width; height: view.rowHeight }
        Component.onCompleted: controller.registerView(view)
    }

    function apply(bytes) {
        version += 1
        controller.requestTreeApply(version, bytes)
    }
    // The saved view comes after the tree, as from a later snapshot.
    function publishViewState() {
        bridge.libraryViewStateAvailable = true
        controller.tryApplyPersistedViewState()
    }
}
)QML"), &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    QObject *controller = root->property("controllerRef").value<QObject *>();
    auto *view = root->property("viewRef").value<QQuickItem *>();
    QVERIFY(controller != nullptr && view != nullptr);
    QTRY_VERIFY(view->hasActiveFocus());

    const auto currentRow = [&]() {
        return model.indexForSelectionKey(controller->property("currentRowKey").toString());
    };
    // The rows the view shows whole.
    const auto shown = [&](int row) {
        const qreal top = view->property("contentY").toReal();
        return row >= 0 && row * 24.0 >= top - 0.5 && (row + 1) * 24.0 <= top + view->height() + 0.5;
    };

    QVERIFY(QMetaObject::invokeMethod(root.get(), "apply",
        Q_ARG(QVariant, QVariant(artistWithManyAlbumsBinary(30)))));
    QTRY_COMPARE(currentRow(), 0);
    QVERIFY(QMetaObject::invokeMethod(root.get(), "publishViewState"));
    QTRY_VERIFY(!controller->property("restoringViewState").toBool());
    const int anchor = model.indexForSelectionKey(QStringLiteral("album|Artist A|Album 20"));
    QVERIFY(anchor > 10);
    QTRY_COMPARE(view->property("contentY").toReal(), anchor * 24.0);
    QCOMPARE(controller->property("selectedSelectionKey").toString(), QString());
    QVERIFY2(shown(currentRow()), qPrintable(QString::number(currentRow())));

    // The current row leaves the tree: the keyboard gets one it shows.
    const QString before = controller->property("currentRowKey").toString();
    QVERIFY(QMetaObject::invokeMethod(root.get(), "apply",
        Q_ARG(QVariant, QVariant(artistWithManyAlbumsBinary(8)))));
    QTRY_COMPARE(model.indexForSelectionKey(before), -1);
    QTRY_VERIFY2(shown(currentRow()), qPrintable(QString::number(currentRow())));
}

namespace {

// Artist A with 20 albums of a track each, then artist B with 2.
QByteArray twoArtistsBinary() {
    QVector<BinaryTreeRow> rows;
    const auto addArtist = [&rows](const QString &artist, int albumCount) {
        rows.push_back(BinaryTreeRow{1, 0, -1, 0, static_cast<quint32>(albumCount),
            QStringLiteral("%1 (%2)").arg(artist).arg(albumCount),
            QStringLiteral("artist|") + artist, artist, QStringLiteral("/music/") + artist,
            {}, {}, {}});
        for (int i = 1; i <= albumCount; ++i) {
            const QString album = QStringLiteral("Album %1").arg(i);
            const QString albumPath = QStringLiteral("/music/%1/%2").arg(artist, album);
            const QString trackPath = albumPath + QStringLiteral("/01.flac");
            rows.push_back(BinaryTreeRow{2, 1, i - 1, 0, 1, album,
                QStringLiteral("album|%1|%2").arg(artist, album), artist, albumPath,
                {}, {}, {}});
            rows.push_back(BinaryTreeRow{4, 2, -1, 1, 0, QStringLiteral("01"),
                QStringLiteral("track|") + trackPath, artist, trackPath, {}, trackPath,
                QStringList{trackPath}});
        }
    };
    addArtist(QStringLiteral("Artist A"), 20);
    addArtist(QStringLiteral("Artist B"), 2);
    return encodeRows(rows);
}

// The library controller over `testLibraryModel` as the main window has
// it, in a view of 10 rows. The saved view has artist A open, at its
// album 8; the bridge's saves of the view go to `savedAnchors`.
const QByteArray kSavedViewHarness = QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "controllers" as Controllers

Item {
    width: 320
    height: 240
    property alias controllerRef: controller
    property alias viewRef: view
    property alias bridgeRef: bridge
    property int version: 0

    QtObject {
        id: bridge
        property int libraryTrackCount: 22
        property bool libraryViewStateAvailable: false
        property var libraryExpandedKeys: ["artist|Artist A"]
        property string libraryViewSelectionKey: ""
        property string libraryViewAnchorKey: "album|Artist A|Album 8"
        property real libraryViewAnchorOffset: 0
        property var savedAnchors: []
        function setLibraryViewState(selectionKey, anchorKey, anchorOffset) {
            savedAnchors = savedAnchors.concat([anchorKey])
        }
        function setLibraryNodeExpanded(key, expanded) {}
    }
    QtObject { id: tagEditorApi }

    Controllers.LibraryController {
        id: controller
        uiBridge: bridge
        libraryModel: testLibraryModel
        tryCaptureGlobalSearchPrefill: function(event) { return false }
        tagEditorApi: tagEditorApi
        openTagEditorDialog: function() {}
        viewStatePersistTimer.interval: 0
    }

    Connections {
        target: testLibraryModel
        function onTreeApplied() {
            controller.finishPendingTreeApply()
            controller.tryApplyPersistedViewState()
        }
    }

    ListView {
        id: view
        readonly property real rowHeight: 24
        anchors.fill: parent
        model: testLibraryModel
        delegate: Item { width: view.width; height: view.rowHeight }
        Component.onCompleted: controller.registerView(view)
    }

    function apply() {
        applyBytes(treeBytes)
    }
    function applyBytes(bytes) {
        version += 1
        controller.requestTreeApply(version, bytes)
    }
    function act(action) {
        if (action === "expand") {
            controller.toggleNode("artist|Artist B")
        } else if (action === "collapse all") {
            controller.collapseAll()
        } else if (action === "select") {
            const row = testLibraryModel.indexForSelectionKey("artist|Artist B")
            controller.handleRowSelection(
                row, testLibraryModel.rowDataForRow(row), Qt.LeftButton, Qt.NoModifier)
        }
    }
}
)QML");

bool rowExpanded(LibraryTreeModel &model, const QString &key) {
    const int row = model.indexForSelectionKey(key);
    return row >= 0 && model.rowDataForRow(row).value(QStringLiteral("expanded")).toBool();
}

} // namespace

// The first tree with rows brings back the sections open at the last close
// and the place the view was at, as it comes with them, also before the
// snapshot that counts the library's tracks: the backend sends the tree
// and that snapshot apart, and the tree can come first (#990).
void LibraryQueueSmokeTest::theFirstTreeBringsBackTheSavedViewBeforeTheTrackCount() {
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    engine.rootContext()->setContextProperty(QStringLiteral("treeBytes"), twoArtistsBinary());
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, kSavedViewHarness, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controllerRef").value<QObject *>();
    auto *view = root->property("viewRef").value<QQuickItem *>();
    QObject *bridge = root->property("bridgeRef").value<QObject *>();
    bridge->setProperty("libraryTrackCount", 0);
    bridge->setProperty("libraryViewStateAvailable", true);

    QVERIFY(QMetaObject::invokeMethod(root.get(), "apply"));
    QTRY_VERIFY(!controller->property("restoringViewState").toBool());
    QVERIFY(rowExpanded(model, QStringLiteral("artist|Artist A")));
    QVERIFY(!rowExpanded(model, QStringLiteral("artist|Artist B")));
    QCOMPARE(model.rowCount(), 22);
    const int anchor = model.indexForSelectionKey(QStringLiteral("album|Artist A|Album 8"));
    QCOMPARE(anchor, 8);
    QTRY_COMPARE(view->property("contentY").toReal(), anchor * 24.0);
}

void LibraryQueueSmokeTest::whatTheUserDoesBeforeTheSavedViewComesStays_data() {
    QTest::addColumn<QString>("action");
    QTest::addColumn<int>("rows");
    QTest::newRow("expand") << QStringLiteral("expand") << 4;
    QTest::newRow("collapse all") << QStringLiteral("collapse all") << 2;
    QTest::newRow("select") << QStringLiteral("select") << 2;
}

// A tree the saved view did not come with shows every section closed. What
// the user does in it then wins: the saved view never comes back over it,
// with a later tree, as it did with the one that opening a section brought
// (#990). The backend's tree after the expand has the sections open at the
// last close too, but the view's own stay closed, and the view stays where
// the user is; that place is saved.
void LibraryQueueSmokeTest::whatTheUserDoesBeforeTheSavedViewComesStays() {
    QFETCH(QString, action);
    QFETCH(int, rows);
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    engine.rootContext()->setContextProperty(QStringLiteral("treeBytes"), twoArtistsBinary());
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, kSavedViewHarness, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controllerRef").value<QObject *>();
    auto *view = root->property("viewRef").value<QQuickItem *>();
    QObject *bridge = root->property("bridgeRef").value<QObject *>();

    QVERIFY(QMetaObject::invokeMethod(root.get(), "apply"));
    QTRY_COMPARE(model.rowCount(), 2);
    QVERIFY(QMetaObject::invokeMethod(root.get(), "act", Q_ARG(QVariant, QVariant(action))));
    QCOMPARE(model.rowCount(), rows);

    bridge->setProperty("libraryViewStateAvailable", true);
    bridge->setProperty("libraryExpandedKeys",
                        QStringList{QStringLiteral("artist|Artist A"), QStringLiteral("artist|Artist B")});
    QVERIFY(QMetaObject::invokeMethod(root.get(), "apply"));
    QTRY_VERIFY(!model.parsing());
    QVERIFY(QMetaObject::invokeMethod(controller, "tryApplyPersistedViewState"));
    QCOMPARE(model.rowCount(), rows);
    QVERIFY(!rowExpanded(model, QStringLiteral("artist|Artist A")));
    QCOMPARE(rowExpanded(model, QStringLiteral("artist|Artist B")), action == QStringLiteral("expand"));
    QCOMPARE(view->property("contentY").toReal(), 0.0);
    QVERIFY(!controller->property("restoringViewState").toBool());
    if (action == QStringLiteral("select")) {
        QCOMPARE(controller->property("selectedSelectionKey").toString(),
                 QStringLiteral("artist|Artist B"));
    }
    // The place the user is at is saved, not the saved view's.
    QTRY_VERIFY(!bridge->property("savedAnchors").toStringList().isEmpty());
    QCOMPARE(bridge->property("savedAnchors").toStringList().last(),
             QStringLiteral("artist|Artist A"));
}

// Show in Library before the library is read: the backend reveals the row
// with its first tree of rows, after the empty one it sent at startup. The
// bridge asks for the row once that tree is being applied, and the row is
// selected and shown; asked before, on the empty tree, the reveal ended
// there.
void LibraryQueueSmokeTest::showInLibraryWithTheFirstTreeOfRowsShowsItsRow() {
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    engine.rootContext()->setContextProperty(QStringLiteral("treeBytes"), twoArtistsBinary());
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, kSavedViewHarness, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controllerRef").value<QObject *>();
    auto *view = root->property("viewRef").value<QQuickItem *>();
    QObject *bridge = root->property("bridgeRef").value<QObject *>();
    bridge->setProperty("libraryViewStateAvailable", true);

    QVERIFY(QMetaObject::invokeMethod(root.get(), "applyBytes",
        Q_ARG(QVariant, QVariant(encodeRows({})))));
    QTRY_VERIFY(!model.parsing());
    QCOMPARE(model.rowCount(), 0);

    const QString target = QStringLiteral("album|Artist B|Album 2");
    bridge->setProperty("libraryExpandedKeys",
                        QStringList{QStringLiteral("artist|Artist A"), QStringLiteral("artist|Artist B")});
    QVERIFY(QMetaObject::invokeMethod(root.get(), "apply"));
    QVERIFY(QMetaObject::invokeMethod(controller, "requestBridgeReveal",
        Q_ARG(QVariant, QVariant(QStringList{QStringLiteral("artist|Artist B")})),
        Q_ARG(QVariant, QVariant(target))));
    QTRY_COMPARE(controller->property("selectedSelectionKey").toString(), target);
    QVERIFY(!controller->property("restoringViewState").toBool());
    const int row = model.indexForSelectionKey(target);
    QVERIFY(row > 0);
    const qreal top = view->property("contentY").toReal();
    QVERIFY2(row * 24.0 >= top && (row + 1) * 24.0 <= top + view->height(),
             qPrintable(QStringLiteral("row %1, view at %2").arg(row).arg(top)));
}

// A row revealed from the search before the first tree comes keeps its
// sections open, and the first tree opens the sections open at the last
// close as well, as the backend has them: the reveal ends the saved place's
// return, not the saved sections (the tree showed them closed, while the
// backend kept them open and saved them).
void LibraryQueueSmokeTest::aRowRevealedBeforeTheFirstTreeKeepsTheSavedSectionsOpen() {
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    engine.rootContext()->setContextProperty(QStringLiteral("treeBytes"), twoArtistsBinary());
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, kSavedViewHarness, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controllerRef").value<QObject *>();
    QObject *bridge = root->property("bridgeRef").value<QObject *>();

    const QString target = QStringLiteral("album|Artist B|Album 1");
    QVERIFY(QMetaObject::invokeMethod(controller, "requestRevealForSearchRow",
        Q_ARG(QVariant, QVariant(QVariantMap{
            {QStringLiteral("artistKey"), QStringLiteral("artist|Artist B")},
            {QStringLiteral("albumKey"), target},
        }))));
    QVERIFY(model.revealPending());

    bridge->setProperty("libraryViewStateAvailable", true);
    QVERIFY(QMetaObject::invokeMethod(root.get(), "apply"));
    QTRY_COMPARE(controller->property("selectedSelectionKey").toString(), target);
    QVERIFY(rowExpanded(model, QStringLiteral("artist|Artist A")));
    QVERIFY(rowExpanded(model, QStringLiteral("artist|Artist B")));
    QVERIFY(rowExpanded(model, target));
    QVERIFY(!controller->property("restoringViewState").toBool());
}

void LibraryQueueSmokeTest::escapeCancelsAQueueRowDrag() {
    QueueRowsModel rows;
    loadQueueRows(rows, 10);
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, kQueuePaneHarness, &errorText), qPrintable(errorText));
    QQuickWindow *window = pane.window;
    QObject *controller = pane.controller;
    QQuickItem *view = pane.view;
    auto *indicator = pane.root->findChild<QQuickItem *>(QStringLiteral("queueDropIndicator"));
    QVERIFY(indicator != nullptr);
    QTRY_VERIFY(!queueRowPoint(view, 9, 0.5).isNull());
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices",
        Q_ARG(QVariant, QVariant(QVariantList{2, 3, 6}))));

    // Highlighted row 3 is dragged over row 8, where the line shows.
    const QPoint from = queueRowPoint(view, 3, 0.5);
    const QPoint over = queueRowPoint(view, 8, 0.25);
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
    for (int step = 1; step <= 20; ++step) {
        QTest::mouseMove(window, from + (over - from) * step / 20);
    }
    QTRY_VERIFY(indicator->isVisible());

    // Escape stops the drag: the line goes, and moving on and letting go
    // there moves nothing and keeps the highlight.
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!indicator->isVisible());
    QTest::mouseMove(window, over + QPoint(0, 4));
    QVERIFY(!indicator->isVisible());
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, over + QPoint(0, 4));
    QCOMPARE(pane.takeCommands(), QString());
    QCOMPARE(queueSelection(controller), (QList<int>{2, 3, 6}));

    // The next drag works as before.
    dragWithMouse(window, queueRowPoint(view, 3, 0.5), queueRowPoint(view, 8, 0.25));
    QCOMPARE(pane.takeCommands(), QStringLiteral("move 2,3,6 before 8"));

    // With the focus moved on to a column's resize handle mid-drag, Escape
    // still stops the drag first and keeps the highlight.
    QQuickItem *handle = shownItemNamed(window->contentItem(), QStringLiteral("queueColumnHandle_artist"));
    QVERIFY(handle != nullptr);
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, from);
    for (int step = 1; step <= 20; ++step) {
        QTest::mouseMove(window, from + (over - from) * step / 20);
    }
    QTRY_VERIFY(indicator->isVisible());
    handle->forceActiveFocus();
    QTRY_VERIFY(handle->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!indicator->isVisible());
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, over);
    QCOMPARE(pane.takeCommands(), QString());
    QCOMPARE(queueSelection(controller), (QList<int>{2, 3, 6}));
    QVERIFY(QMetaObject::invokeMethod(view, "forceActiveFocus"));

    // With no drag, Escape clears the selection.
    QTest::keyClick(window, Qt::Key_Escape);
    QCOMPARE(queueSelection(controller), QList<int>());
}

// A click or right-click below the queue's last row, or Escape, clears the
// selection and opens no menu; Ctrl and Shift keep it. The keys go on from
// the row they were on, and the playing track stays as it was.
void LibraryQueueSmokeTest::aClickBelowTheQueueRowsOrEscapeClearsTheSelection() {
    QueueRowsModel rows;
    loadQueueRows(rows, 6);
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, kQueuePaneHarness, &errorText), qPrintable(errorText));
    QQuickWindow *window = pane.window;
    QObject *controller = pane.controller;
    QQuickItem *view = pane.view;
    pane.bridge->setProperty("playingQueueIndex", 0);
    pane.bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_VERIFY(!queueRowPoint(view, 5, 0.5).isNull());
    // The empty area below the rows.
    const QPoint empty = view->mapToScene(QPointF(view->width() / 2, view->height() - 4)).toPoint();
    QVERIFY(queueRowPoint(view, 5, 1.0).y() < empty.y() - 4);
    const auto current = [controller] { return controller->property("currentRowIndex").toInt(); };
    const auto menuVisible = [window] { return anyMenuVisible(window, QStringLiteral("playlistContextMenu")); };

    // Rows 1 and 3 are highlighted; row 3 is the one the keys are on.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, queueRowPoint(view, 1, 0.5));
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, queueRowPoint(view, 3, 0.5));
    QCOMPARE(queueSelection(controller), (QList<int>{1, 3}));
    QTRY_VERIFY(view->hasActiveFocus());
    QCOMPARE(current(), 3);

    // Ctrl and Shift keep the selection.
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, empty);
    QCOMPARE(queueSelection(controller), (QList<int>{1, 3}));
    QTest::mouseClick(window, Qt::LeftButton, Qt::ShiftModifier, empty);
    QCOMPARE(queueSelection(controller), (QList<int>{1, 3}));

    // A plain click clears it; the keys stay on their row, and go on from it.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, empty);
    QCOMPARE(queueSelection(controller), QList<int>());
    QCOMPARE(current(), 3);
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(queueSelection(controller), (QList<int>{4}));

    // So does a right-click, which opens no menu.
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, empty);
    QCOMPARE(queueSelection(controller), QList<int>());
    QCOMPARE(current(), 4);
    QCoreApplication::processEvents();
    QVERIFY(!menuVisible());

    // And Escape.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, queueRowPoint(view, 2, 0.5));
    QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, queueRowPoint(view, 4, 0.5));
    QCOMPARE(queueSelection(controller), (QList<int>{2, 4}));
    QTest::keyClick(window, Qt::Key_Escape);
    QCOMPARE(queueSelection(controller), QList<int>());
    QCOMPARE(current(), 4);
    QTest::keyClick(window, Qt::Key_Up);
    QCOMPARE(queueSelection(controller), (QList<int>{3}));
    // Shift goes on from that row too.
    QTest::keyClick(window, Qt::Key_Escape);
    QTest::keyClick(window, Qt::Key_Down, Qt::ShiftModifier);
    QCOMPARE(queueSelection(controller), (QList<int>{3, 4}));
    // Escape clears it from a column's resize handle too.
    QQuickItem *handle = shownItemNamed(window->contentItem(), QStringLiteral("queueColumnHandle_artist"));
    QVERIFY(handle != nullptr);
    handle->forceActiveFocus();
    QTRY_VERIFY(handle->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Escape);
    QCOMPARE(queueSelection(controller), QList<int>());

    // Nothing played, and the playing track stays.
    QCOMPARE(pane.takeCommands(), QString());
    QCOMPARE(pane.bridge->property("playingQueueIndex").toInt(), 0);
}

void LibraryQueueSmokeTest::shiftDownFillsEveryRowItSelects_data() {
    QTest::addColumn<int>("length");
    // The short queue fits the view, with room under its rows; the long
    // one fills it.
    QTest::newRow("short") << 8;
    QTest::newRow("long") << 50;
}

// A row Shift+Down adds to the selection is drawn with the selection's fill
// under the focus ring, as the row it started from is, in a short queue as
// in a long one, just after the queue was replaced (#919).
void LibraryQueueSmokeTest::shiftDownFillsEveryRowItSelects() {
    QFETCH(int, length);
    QueueRowsModel rows;
    loadQueueRows(rows, 14);
    QueuePane pane;
    QString errorText;
    QVERIFY2(pane.load(rows, asApplicationWindow(kQueuePaneHarness), &errorText), qPrintable(errorText));
    QQuickWindow *window = pane.window;
    QObject *controller = pane.controller;
    QQuickItem *view = pane.view;
    QObject *palette = nullptr;
    for (QObject *object : pane.root->findChildren<QObject *>()) {
        if (object->property("uiSelectionColor").isValid() && object->property("boldFont").isValid()) {
            palette = object;
        }
    }
    QVERIFY(palette != nullptr);
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(window));
    QTRY_VERIFY(!queueRowPoint(view, 5, 0.5).isNull());

    // The queue is replaced as a whole, as the harness's capture did.
    QVERIFY(rows.setRows(queueRows(100, 100 + length)));
    pane.bridge->setProperty("queueLength", length);
    QTRY_VERIFY(!queueRowPoint(view, 5, 0.5).isNull());

    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, queueRowPoint(view, 2, 0.5));
    QTRY_VERIFY(view->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Down, Qt::ShiftModifier);
    QCOMPARE(queueSelection(controller), (QList<int>{2, 3}));
    QCOMPARE(controller->property("currentRowIndex").toInt(), 3);
    // The pointer rests on a row that is not selected, so that neither
    // selected row is hovered.
    QTest::mouseMove(window, queueRowPoint(view, 5, 0.5));

    const auto tintOf = [view](int index) -> QQuickItem * {
        QQuickItem *row = nullptr;
        QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
        return row != nullptr ? row->findChild<QQuickItem *>(QStringLiteral("rowBackgroundTint")) : nullptr;
    };
    const auto tint = [&tintOf](int index) {
        QQuickItem *item = tintOf(index);
        return item != nullptr && item->isVisible() ? item->property("color").value<QColor>().name(QColor::HexArgb)
                                                    : QStringLiteral("#00000000");
    };
    const auto ring = [&tintOf](int index) {
        QQuickItem *item = tintOf(index);
        return item != nullptr && item->isVisible()
            && QQmlProperty(item, QStringLiteral("border.width")).read().toReal() > 0;
    };
    const QString selection = palette->property("selection").value<QColor>().name(QColor::HexArgb);
    // Row 2's hover, from the click, fades out.
    QTRY_COMPARE(tint(2), selection);
    QTRY_COMPARE(tint(3), selection);
    QCOMPARE(tint(4), QStringLiteral("#00000000"));
    QTRY_VERIFY(ring(3));
    QVERIFY(!ring(2));

    // As drawn, in one frame: the colour most of a row's inside has, clear
    // of its ring and of the text in its middle. The tint is opaque, so the
    // selected rows show it as it is.
    QCOMPARE(QColor(selection).alpha(), 255);
    const QImage image = window->grabWindow();
    QVERIFY(!image.isNull());
    const qreal scale = static_cast<qreal>(image.width()) / window->width();
    const auto drawn = [&image, scale, view](int index) {
        QQuickItem *row = nullptr;
        QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
        if (row == nullptr) {
            return QString();
        }
        const QRectF rect(row->mapToScene(QPointF(0, 0)), row->size());
        QHash<QRgb, int> counts;
        for (qreal y : {rect.top() + 3, rect.bottom() - 3}) {
            for (qreal x = rect.left() + 3; x < rect.right() - 3; x += 1) {
                ++counts[image.pixel(int(x * scale), int(y * scale))];
            }
        }
        QRgb most = 0;
        int mostCount = -1;
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
            if (it.value() > mostCount) {
                most = it.key();
                mostCount = it.value();
            }
        }
        return QColor::fromRgb(most).name();
    };
    const QString fill = QColor(selection).name();
    QCOMPARE(drawn(2), fill);
    QCOMPARE(drawn(3), fill);
    QVERIFY2(drawn(4) != fill, qPrintable(drawn(4)));
    QVERIFY2(drawn(1) != fill, qPrintable(drawn(1)));
}

void LibraryQueueSmokeTest::aRevealBeforeTheFirstTreeWinsOverTheSavedViewRestore() {
    const QString trackB = QStringLiteral("/music/Artist B/01.flac");
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    engine.rootContext()->setContextProperty(QStringLiteral("treeBytes"), encodeRows(restoreHarnessRows()));
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, kRestoreHarness, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controllerRef").value<QObject *>();

    // The user reveals artist B from the search before the first tree, and
    // with it the saved selection in artist A, arrives.
    QVERIFY(QMetaObject::invokeMethod(root.get(), "searchReveal"));
    QVERIFY(model.revealPending());
    QVERIFY(QMetaObject::invokeMethod(root.get(), "start"));
    QCOMPARE(controller->property("selectedSelectionKey").toString(),
             QStringLiteral("artist|/music|Artist B"));
    QVERIFY(!controller->property("restoringViewState").toBool());
    QVERIFY(!model.revealPending());
    QTRY_COMPARE(root->property("savedKeys").toStringList().value(0),
                 QStringLiteral("artist|/music|Artist B"));
    // A later tree does not bring the saved selection back.
    QVERIFY(QMetaObject::invokeMethod(controller, "requestTreeApply", Q_ARG(QVariant, 2),
        Q_ARG(QVariant, encodeRows(restoreHarnessRows()))));
    QCOMPARE(controller->property("selectedSelectionKey").toString(),
             QStringLiteral("artist|/music|Artist B"));

    // What the user selects next is saved.
    const int trackRow = model.indexForSelectionKey(QStringLiteral("track|") + trackB);
    QVERIFY(trackRow > 0);
    QVERIFY(QMetaObject::invokeMethod(root.get(), "clickRow", Q_ARG(QVariant, trackRow)));
    QTRY_COMPARE(root->property("savedKeys").toStringList().last(), QStringLiteral("track|") + trackB);
}

// The saved view's restore at start waits for the rows of the saved
// selection like any reveal. When the user opens or closes a row first,
// the restore ends there: the rows that come later do not select the saved
// row, and what the user does is saved (#649).
void LibraryQueueSmokeTest::openingOrClosingARowEndsTheSavedViewRestore() {
    const QString artistA = QStringLiteral("artist|/music|Artist A");
    const QString artistB = QStringLiteral("artist|/music|Artist B");
    const QString trackA = QStringLiteral("/music/Artist A/01.flac");
    LibraryTreeModel model;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("testLibraryModel"), &model);
    engine.rootContext()->setContextProperty(QStringLiteral("treeBytes"), encodeRows(restoreHarnessRows()));
    QString errorText;
    QScopedPointer<QObject> root(createHarness(engine, kRestoreHarness, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *controller = root->property("controllerRef").value<QObject *>();

    // The saved selection is in artist A, whose rows have not come.
    QVERIFY(QMetaObject::invokeMethod(root.get(), "start"));
    QVERIFY(controller->property("restoringViewState").toBool());
    QVERIFY(model.revealPending());

    // The user opens artist B: the restore ends, and the view is saved.
    QVERIFY(QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, artistB)));
    QVERIFY(!controller->property("restoringViewState").toBool());
    QVERIFY(!model.revealPending());
    QCOMPARE(controller->property("pendingRevealKey").toString(), QString());
    QTRY_VERIFY(!root->property("savedKeys").toStringList().isEmpty());

    // Artist A's rows come: the saved row is not selected.
    QVector<BinaryTreeRow> rows = restoreHarnessRows();
    rows.insert(1, BinaryTreeRow{4, 1, -1, 1, 0, QStringLiteral("01"), QStringLiteral("track|") + trackA,
        QStringLiteral("Artist A"), trackA, {}, trackA, QStringList{trackA}});
    QVERIFY(QMetaObject::invokeMethod(controller, "requestTreeApply", Q_ARG(QVariant, 2),
        Q_ARG(QVariant, encodeRows(rows))));
    QTRY_VERIFY(!model.parsing());
    QVERIFY(model.indexForSelectionKey(QStringLiteral("track|") + trackA) >= 0);
    QCOMPARE(controller->property("selectedSelectionKey").toString(), QString());
    QVERIFY(!model.isKeySelected(QStringLiteral("track|") + trackA));
    QVERIFY(model.indexForSelectionKey(artistA) >= 0);

    // Show in Library, which the backend saved as the view, waits for
    // artist A's rows. The user opens a row, and the view the user is at is
    // saved over it, though the selection did not change.
    QVERIFY(QMetaObject::invokeMethod(controller, "requestTreeApply", Q_ARG(QVariant, 3),
        Q_ARG(QVariant, encodeRows(restoreHarnessRows()))));
    QTRY_VERIFY(!model.parsing());
    const qsizetype saved = root->property("savedKeys").toStringList().size();
    QVERIFY(QMetaObject::invokeMethod(controller, "requestBridgeReveal",
        Q_ARG(QVariant, QVariant(QStringList{artistA})), Q_ARG(QVariant, QStringLiteral("track|") + trackA)));
    QVERIFY(model.revealPending());
    QVERIFY(QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, artistB)));
    QVERIFY(!model.revealPending());
    QTRY_COMPARE(root->property("savedKeys").toStringList().size(), saved + 1);
    QCOMPARE(root->property("savedKeys").toStringList().last(), QString());
}

std::unique_ptr<QmlSmokeTest> makeLibraryQueueSmokeTest(const QString &userDirectoriesParent) {
    return std::make_unique<LibraryQueueSmokeTest>(userDirectoriesParent);
}

#include "tst_qml_smoke_library_queue.moc"
