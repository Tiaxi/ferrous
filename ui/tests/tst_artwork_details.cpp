// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArtworkDetailsController.h"
#include "CoverImageProvider.h"
#include "TestSessionIsolation.h"
#include "TestUserDirectories.h"

#include <QImage>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QThreadPool>
#include <QtTest/QtTest>

class ArtworkDetailsTest : public QObject {
    Q_OBJECT

private slots:
    void asyncImageFileDetailsAcceptsImageProviderUrl();
    void imageFileDetailsTellEmbeddedCoversFromFolderImages();
};

void ArtworkDetailsTest::asyncImageFileDetailsAcceptsImageProviderUrl() {
    ArtworkDetailsController controller;

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString sourcePath = tempDir.filePath(QStringLiteral("front #1? %20.png"));
    QImage image(80, 60, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(sourcePath, "PNG"));

    const QString providerUrl = CoverImageProvider::urlForPath(sourcePath, 9);
    QSignalSpy detailsSpy(&controller, &ArtworkDetailsController::detailsChanged);

    // Qt waits for the global pool at exit. A stalled mount must not
    // hold up quit, so the read must run even with that pool occupied.
    {
        auto *pool = QThreadPool::globalInstance();
        const int threads = pool->maxThreadCount();
        QSemaphore release;
        pool->setMaxThreadCount(1);
        pool->start([&release] { release.acquire(); });
        const auto restore = qScopeGuard([&] {
            release.release();
            pool->waitForDone();
            pool->setMaxThreadCount(threads);
        });
        controller.request(providerUrl);
        QTRY_VERIFY_WITH_TIMEOUT(!detailsSpy.isEmpty(), 3000);
    }

    const QVariantMap byLocalPath = controller.cached(sourcePath);
    const QVariantMap byProviderUrl = controller.cached(providerUrl);
    QCOMPARE(byLocalPath.value(QStringLiteral("fileName")).toString(), QStringLiteral("front #1? %20.png"));
    QCOMPARE(byLocalPath.value(QStringLiteral("width")).toInt(), 80);
    QCOMPARE(byLocalPath.value(QStringLiteral("height")).toInt(), 60);
    QCOMPARE(byProviderUrl, byLocalPath);
    QCOMPARE(byLocalPath.value(QStringLiteral("fileSizeBytes")).toLongLong(), QFileInfo(sourcePath).size());

    // A replacement can have a smaller stamp: it identifies the file, not its age.
    QImage replacement(240, 240, QImage::Format_RGB32);
    replacement.fill(Qt::red);
    QVERIFY(replacement.save(sourcePath, "PNG"));
    const QString nextUrl = CoverImageProvider::urlForPath(sourcePath, 4);
    QVERIFY(controller.cached(nextUrl).isEmpty());
    controller.request(nextUrl);
    QVERIFY(controller.cached(nextUrl).isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(!controller.cached(nextUrl).isEmpty(), 3000);
    const QVariantMap updated = controller.cached(nextUrl);
    QCOMPARE(updated.value(QStringLiteral("width")).toInt(), 240);
    QCOMPARE(updated.value(QStringLiteral("height")).toInt(), 240);
    QCOMPARE(updated.value(QStringLiteral("fileSizeBytes")).toLongLong(), QFileInfo(sourcePath).size());
    QCOMPARE(controller.cached(sourcePath), updated);
    const QString canonical = QFileInfo(sourcePath).canonicalFilePath();
    QCOMPARE(detailsSpy.last().at(0).toString(), canonical);

    // A dialog can still show the previous cover while the viewer follows
    // playback. Revisiting its revision must leave the viewer's details alone.
    controller.request(providerUrl);
    QCOMPARE(controller.cached(nextUrl), updated);
    QCOMPARE(controller.cached(providerUrl), byLocalPath);

    // A worker still reading an older revision may complete after a new
    // download has supplied details for the same path. Its stamped entry
    // remains available, but it must not overwrite the unversioned one.
    const QString pending = CoverImageProvider::urlForPath(sourcePath, 10);
    controller.request(pending);
    controller.remember(sourcePath, byLocalPath);
    QTRY_COMPARE(controller.cached(pending), updated);
    QCOMPARE(controller.cached(sourcePath), byLocalPath);
    QCOMPARE(controller.cached(canonical), byLocalPath);
}

// The album art viewer names where its image is from: the backend's cache
// of the art tracks embed, or a folder image.
void ArtworkDetailsTest::imageFileDetailsTellEmbeddedCoversFromFolderImages() {
    ArtworkDetailsController controller;

    // The test's own cache directory.
    const QString cache = qEnvironmentVariable("XDG_CACHE_HOME");
    QVERIFY(!cache.isEmpty());
    const QString embeddedDir = QDir(cache).filePath(QStringLiteral("ferrous/embedded_covers"));
    QVERIFY(QDir().mkpath(embeddedDir));
    QTemporaryDir folder;
    QVERIFY(folder.isValid());

    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::red);
    const QString embedded = QDir(embeddedDir).filePath(QStringLiteral("0123abcd.png"));
    const QString folderImage = folder.filePath(QStringLiteral("cover.png"));
    // A folder whose name only starts like the cache's.
    const QString lookalikeDir = embeddedDir + QStringLiteral("-old");
    QVERIFY(QDir().mkpath(lookalikeDir));
    const QString lookalike = QDir(lookalikeDir).filePath(QStringLiteral("cover.png"));
    for (const QString &path : {embedded, folderImage, lookalike}) {
        QVERIFY(image.save(path, "PNG"));
    }

    controller.request(embedded);
    controller.request(QUrl::fromLocalFile(folderImage).toString());
    controller.request(lookalike);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.cached(embedded).isEmpty()
                             && !controller.cached(folderImage).isEmpty()
                             && !controller.cached(lookalike).isEmpty(),
                             3000);

    const auto embeddedCover = [&controller](const QString &path) {
        const QVariantMap details = controller.cached(path);
        return details.contains(QStringLiteral("embeddedCover"))
            && details.value(QStringLiteral("embeddedCover")).toBool();
    };
    QVERIFY(embeddedCover(embedded));
    QVERIFY(!embeddedCover(folderImage));
    QVERIFY(controller.cached(folderImage).contains(QStringLiteral("embeddedCover")));
    QVERIFY(!embeddedCover(lookalike));
}

int main(int argc, char **argv) {
    isolateFromDesktopSession();
    TestUserDirectories directories(QDir::tempPath());
    if (!directories.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    ArtworkDetailsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_artwork_details.moc"
