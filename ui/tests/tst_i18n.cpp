// SPDX-License-Identifier: GPL-3.0-or-later

// The user interface under x-test, a pseudo-translation that wraps every
// message in ⟦ and ⟧: what Ferrous shows comes from the catalog, plurals
// follow the count, and no logic depends on the English text.

#include <KLocalizedString>
#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include <clocale>
#include <cstring>
#include <memory>

#define private public
#include "../src/BridgeClient.h"
#include "../src/TagEditorController.h"
#undef private
#include "../src/FerrousBridgeFfi.h"
#include "../src/LibraryTreeModel.h"
#include "../src/Localization.h"
#include "../src/QmlTypes.h"
#include "TestBridgeStart.h"
#include "TestMainWindowLoads.h"
#include "TestServices.h"
#include "TestMessages.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"
#include "TestUserDirectories.h"

namespace {

// `english` as the x-test catalog has it.
QString pseudo(const QString &english) {
    return QStringLiteral("⟦") + english + QStringLiteral("⟧");
}

QUrl sourceUrl(const QString &relativePath) {
    return QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR) + QLatin1Char('/') + relativePath);
}

// Evaluates the QML `expression` in a component next to Main.qml, with
// `imports`, and returns its value as text.
QString evaluateQml(QQmlEngine &engine, const QString &imports, const QString &expression) {
    QQmlComponent component(&engine);
    component.setData(
        (QStringLiteral("import QtQml\nimport FerrousUi 1.0\n") + imports
         + QStringLiteral("\nQtObject { property string value: ") + expression + QStringLiteral(" }"))
            .toUtf8(),
        sourceUrl(QStringLiteral("qml/I18nHarness.qml")));
    std::unique_ptr<QObject> object(component.create());
    if (object == nullptr) {
        return QStringLiteral("<error: %1>").arg(component.errorString());
    }
    return object->property("value").toString();
}

// Stops the in-process bridge that `client` started, as the bridge tests do.
void isolateBridgeClient(BridgeClient &client) {
    client.updateSpectrogramActivity();
    client.m_bridgePollTimer.stop();
    if (client.m_bridgeWakeNotifier != nullptr) {
        client.m_bridgeWakeNotifier->setEnabled(false);
        delete client.m_bridgeWakeNotifier;
        client.m_bridgeWakeNotifier = nullptr;
    }
    client.m_bridgeWakeFd = -1;
    client.shutdownBridgeGracefully();
    if (client.m_ffiBridge != nullptr) {
        ferrous_ffi_bridge_destroy(client.m_ffiBridge);
        client.m_ffiBridge = nullptr;
    }
    client.m_connected = false;
}

// Two rows whose titles differ and whose albums are both the text that the
// tag editor shows for different values.
QByteArray mixedTagRows() {
    QJsonArray rows;
    QJsonArray paths;
    for (int i = 0; i < 2; ++i) {
        const QString path = QStringLiteral("/fixture/Album/%1 Song.flac").arg(i + 1);
        paths.push_back(path);
        rows.push_back(QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("fileName"), QStringLiteral("%1 Song.flac").arg(i + 1)},
            {QStringLiteral("directory"), QStringLiteral("/fixture/Album")},
            {QStringLiteral("formatKind"), QStringLiteral("FLAC")},
            {QStringLiteral("title"), QStringLiteral("Song %1").arg(i)},
            {QStringLiteral("artist"), QStringLiteral("Artist")},
            {QStringLiteral("album"), QStringLiteral("<keep>")},
        });
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("resolvedPaths"), paths},
                                     {QStringLiteral("rows"), rows}})
        .toJson(QJsonDocument::Compact);
}

// Searches the visual tree, where a dialog's delegates are, unlike the
// object tree.
QQuickItem *findQuickItemByObjectName(QQuickItem *root, const QString &objectName) {
    if (root == nullptr || root->objectName() == objectName) {
        return root;
    }
    const QList<QQuickItem *> children = root->childItems();
    for (QQuickItem *child : children) {
        if (QQuickItem *match = findQuickItemByObjectName(child, objectName)) {
            return match;
        }
    }
    return nullptr;
}

QQuickWindow *loadMainWindow(QQmlApplicationEngine &engine, LibraryTreeModel &libraryModel) {
    engine.rootContext()->setContextProperty(QStringLiteral("libraryModel"), &libraryModel);
    engine.rootContext()->setContextProperty(QStringLiteral("appVersion"), QStringLiteral("test"));
    if (!installTestServices(engine)) {
        return nullptr;
    }
    MainWindowLoads::count(__FILE__, __LINE__);
    engine.load(sourceUrl(QStringLiteral("qml/Main.qml")));
    if (engine.rootObjects().isEmpty()) {
        return nullptr;
    }
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    if (window == nullptr || !QTest::qWaitForWindowExposed(window)) {
        return nullptr;
    }
    return window;
}

} // namespace

class TranslationTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void cleanupTestCase();
    void cppMessagesComeFromTheCatalog();
    void qmlMessagesComeFromTheCatalog();
    void pluralsFollowTheCount();
    void javaScriptLibrariesTranslate();
    void channelLayoutIconFollowsTheLayoutNotItsText();
    void albumArtRefusalsAreTranslated();
    void failedPlaybackNamesTheFileInTheTranslation();
    void failedScanNamesTheFolderInTheTranslation();
    void tagFailuresAreTranslated();
    void backendCountsAndPathsAreTranslated();
    void backendStopWithoutAReasonIsTranslated();
    void backendStartFailureIsTranslated();
    void lastFmStatusIsTranslated();
    void mainWindowShowsTranslatedText();
    void tagEditorTellsMixedValuesByAFlag();
    void drawsOffscreenUnlessAPlatformIsChosen();
};

void TranslationTest::initTestCase() {
    startCapturingMessages();
    // Gettext ignores the language KI18n asks for under the C locale.
    const char *messages = std::setlocale(LC_MESSAGES, nullptr);
    QVERIFY2(messages != nullptr && std::strcmp(messages, "C") != 0
                 && std::strcmp(messages, "POSIX") != 0 && std::strcmp(messages, "C.UTF-8") != 0,
             "The en_US.UTF-8 locale is missing; on Fedora, install glibc-langpack-en.");
    KLocalizedString::addDomainLocaleDir(
        FerrousLocalization::kTranslationDomain, QStringLiteral(FERROUS_PSEUDO_LOCALE_DIR));
    KLocalizedString::setLanguages({QStringLiteral("x-test")});
    // As the app does; registerFerrousQmlTypes() registers the I18n singleton.
    FerrousLocalization::setUpApplicationDomain();
    registerFerrousQmlTypes();
}

void TranslationTest::init() {
    takeCapturedMessagesText();
}

void TranslationTest::cleanup() {
    KLocalizedString::setLanguages({QStringLiteral("x-test")});
    const QString warnings = takeCapturedMessagesText();
    QVERIFY2(warnings.isEmpty(), qPrintable(warnings));
}

void TranslationTest::cleanupTestCase() {
    stopCapturingMessages();
}

void TranslationTest::cppMessagesComeFromTheCatalog() {
    QCOMPARE(i18nc("@info:status", "Loading tags..."), pseudo(QStringLiteral("Loading tags...")));

    // A status the tag editor makes, through the catalog of its domain.
    TagEditorController editor(nullptr);
    editor.m_executeOperation = [](TagEditorController::Operation, const QByteArray &,
                                   const TagEditorController::RenameGate &) {
        return mixedTagRows();
    };
    QVERIFY(editor.openSelection(
        QVariantList{QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture")}}}));
    QCOMPARE(editor.statusText(), pseudo(QStringLiteral("Loading tags...")));
    QTRY_VERIFY(!editor.loading());
}

void TranslationTest::qmlMessagesComeFromTheCatalog() {
    QQmlEngine engine;
    QCOMPARE(evaluateQml(engine, {}, QStringLiteral(R"qml(I18n.i18nc("@title:window", "Edit Tags"))qml")),
             pseudo(QStringLiteral("Edit Tags")));
    // Arguments go into the translation.
    QCOMPARE(evaluateQml(engine, {}, QStringLiteral(R"qml(I18n.i18nc("@info:status bitrate", "%1 kbps", 320))qml")),
             pseudo(QStringLiteral("320 kbps")));
    // A message missing from the catalog shows as written.
    QCOMPARE(evaluateQml(engine, {}, QStringLiteral(R"qml(I18n.i18nc("@info", "Not in the template"))qml")),
             QStringLiteral("Not in the template"));
}

void TranslationTest::pluralsFollowTheCount() {
    // The new issues of the status bar, `count` of them.
    const auto newIssues = [](QQmlEngine &engine, int count) {
        return evaluateQml(
            engine, {},
            QStringLiteral(R"qml(I18n.i18ncp("@action:button", "%1 new issue", "%1 new issues", )qml")
                + QString::number(count) + QStringLiteral(")"));
    };
    {
        QQmlEngine engine;
        QCOMPARE(newIssues(engine, 1), pseudo(QStringLiteral("1 new issue")));
        QCOMPARE(newIssues(engine, 5), pseudo(QStringLiteral("5 new issues")));
        QCOMPARE(newIssues(engine, 0), pseudo(QStringLiteral("0 new issues")));
        QCOMPARE(i18ncp("@info:status", "Saved %1 file.", "Saved %1 files.", 1),
                 pseudo(QStringLiteral("Saved 1 file.")));
        QCOMPARE(i18ncp("@info:status", "Saved %1 file.", "Saved %1 files.", 3),
                 pseudo(QStringLiteral("Saved 3 files.")));
    }

    // In English, without a catalog, the same forms.
    KLocalizedString::setLanguages({QStringLiteral("en_US")});
    QQmlEngine engine;
    QCOMPARE(newIssues(engine, 1), QStringLiteral("1 new issue"));
    QCOMPARE(newIssues(engine, 5), QStringLiteral("5 new issues"));
    QCOMPARE(i18ncp("@info:status", "Saved %1 file.", "Saved %1 files.", 1), QStringLiteral("Saved 1 file."));
    QCOMPARE(i18ncp("@info:status", "Saved %1 file.", "Saved %1 files.", 3), QStringLiteral("Saved 3 files."));
}

void TranslationTest::javaScriptLibrariesTranslate() {
    QQmlEngine engine;
    const QString errorUtils = QStringLiteral(R"qml(import "logic/ErrorUtils.js" as ErrorUtils)qml");
    QCOMPARE(evaluateQml(engine, errorUtils, QStringLiteral("ErrorUtils.categoryLabel(ErrorUtils.CategoryTags)")),
             pseudo(QStringLiteral("Tags")));
    // An unknown category is the system's.
    QCOMPARE(evaluateQml(engine, errorUtils, QStringLiteral("ErrorUtils.categoryLabel(99)")),
             pseudo(QStringLiteral("System")));
    const QString formatUtils = QStringLiteral(R"qml(import "logic/FormatUtils.js" as FormatUtils)qml");
    QCOMPARE(evaluateQml(engine, formatUtils, QStringLiteral("FormatUtils.repeatModeText(1)")),
             pseudo(QStringLiteral("Repeat one")));
}

void TranslationTest::channelLayoutIconFollowsTheLayoutNotItsText() {
    BridgeClient client;
    isolateBridgeClient(client);

    client.m_currentTrackChannels = 2;
    QCOMPARE(client.currentTrackChannelLayoutText(), pseudo(QStringLiteral("Stereo")));
    QCOMPARE(client.currentTrackChannelLayoutIconKey(), QStringLiteral("stereo"));

    client.m_currentTrackChannels = 1;
    QCOMPARE(client.currentTrackChannelLayoutText(), pseudo(QStringLiteral("Mono")));
    QCOMPARE(client.currentTrackChannelLayoutIconKey(), QStringLiteral("mono"));

    client.m_currentTrackChannels = 6;
    QCOMPARE(client.currentTrackChannelLayoutText(), pseudo(QStringLiteral("6 ch")));
    QVERIFY(client.currentTrackChannelLayoutIconKey().isEmpty());
}

void TranslationTest::albumArtRefusalsAreTranslated() {
    BridgeClient client;
    isolateBridgeClient(client);
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    client.m_itunesArtworkResults = {
        QVariantMap{{QStringLiteral("normalizedPath"), QStringLiteral("/fixture/cache/a.jpg")}}};

    // The search has not yet found the track's file.
    client.m_itunesArtworkTarget = {{QStringLiteral("trackPath"), QStringLiteral("/fixture/a.flac")}};
    client.applyItunesArtworkSuggestion(0);
    QCOMPARE(errors.size(), 1);
    QCOMPARE(errors.takeFirst().first().toString(),
             pseudo(QStringLiteral("The album art was not applied: the track is still being "
                                   "checked. Try again in a moment.")));

    // The search did not find it.
    client.m_itunesArtworkTarget.insert(QStringLiteral("revision"), QString());
    client.applyItunesArtworkSuggestion(0);
    QCOMPARE(errors.size(), 1);
    QCOMPARE(errors.takeFirst().first().toString(),
             pseudo(QStringLiteral("The album art was not applied because the track or "
                                   "its cover couldn’t be checked. Search again.")));
}

void TranslationTest::failedPlaybackNamesTheFileInTheTranslation() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    TestUserDirectories directories(dir.path());
    QVERIFY(directories.isValid());
    QFile file(dir.filePath(QStringLiteral("Ääni %1.flac")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("not audio");
    file.close();

    BridgeClient client;
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    client.replaceWithPaths({file.fileName()});
    const auto failed = [&]() {
        for (const auto &error : errors) {
            if (error.at(5).toBool() && error.at(3).toString() == file.fileName()) return error;
        }
        return QList<QVariant>{};
    };
    QTRY_VERIFY(!failed().isEmpty());
    QCOMPARE(failed().first().toString(), pseudo(QStringLiteral("Couldn’t play “Ääni %1.flac”. Playback stopped.")));
    QVERIFY(!failed().at(4).toString().isEmpty());
}

void TranslationTest::failedScanNamesTheFolderInTheTranslation() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    TestUserDirectories directories(dir.path());
    QVERIFY(directories.isValid());
    const QString folder = dir.filePath(QStringLiteral("Missing %1"));
    BridgeClient client;
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    client.addLibraryRoot(folder);
    QTRY_VERIFY(!errors.isEmpty());
    const auto lines = errors.first().first().toString().split(QLatin1Char('\n'));
    QCOMPARE(lines.first(), pseudo(QStringLiteral("Couldn’t add “%1” to the library.").arg(folder)));
    QVERIFY(lines.last().contains(QStringLiteral("os error 2")));
}

void TranslationTest::backendCountsAndPathsAreTranslated() {
    BridgeClient client;
    isolateBridgeClient(client);
    QSignalSpy errors(&client, &BridgeClient::bridgeError);
    BinaryBridgeCodec::DecodedSnapshot event;
    event.errorCategory = BinaryBridgeCodec::ErrorCategoryPlayback;
    event.errorSubject = QStringLiteral("/fixture/Track %2.flac");
    event.errorMessage = QStringLiteral("log only");
    event.errorText = {{"code", "stoppedAfterFailures"}, {"count", 3}};
    client.processBinarySnapshot(event);
    QCOMPARE(errors.size(), 1);
    QCOMPARE(errors.takeFirst().first().toString(),
             pseudo(QStringLiteral("Couldn’t play “Track %2.flac”. Playback stopped after 3 tracks in a row failed.")));

    BinaryBridgeCodec::DecodedSnapshot snapshot;
    snapshot.library.present = true;
    BinaryBridgeCodec::DecodedLibraryRoot root;
    root.path = QStringLiteral("/fixture/Musiikki");
    root.scanProblem = QStringLiteral("diagnostic");
    root.scanMessages = {QJsonObject{{"code", "offline"}, {"root", root.path}, {"count", 1}}};
    snapshot.library.rootEntries = {root};
    snapshot.library.lastError = root.scanProblem;
    snapshot.library.lastErrorMessages = root.scanMessages;
    client.processBinarySnapshot(snapshot);
    const QString message = pseudo(QStringLiteral(
        "Found no audio files in “/fixture/Musiikki”. Kept 1 indexed track in case the folder is offline. "
        "Remove the folder from the library to remove the track."));
    QCOMPARE(errors.size(), 1);
    QCOMPARE(errors.first().first().toString(), message);
    QCOMPARE(client.libraryRootEntries().first().toMap().value("scanProblem").toString(), message);
}

void TranslationTest::tagFailuresAreTranslated() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile file(dir.filePath(QStringLiteral("Rikki %1.flac")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("not audio");
    file.close();
    TagEditorController editor(nullptr);
    QVERIFY(editor.openForPaths({file.fileName()}));
    QTRY_VERIFY(!editor.loading());
    QVERIFY(editor.statusDetails().contains(QStringLiteral("Rikki %1.flac")));
    QVERIFY2(editor.statusDetails().contains(pseudo(QStringLiteral("Couldn’t read the tags."))),
             qPrintable(editor.statusDetails()));

    QVERIFY(editor.openForPaths({dir.filePath(QStringLiteral("missing.flac"))}));
    QTRY_VERIFY(!editor.loading());
    QVERIFY(editor.statusDetails().contains(QStringLiteral("os error 2")));

    editor.applySaveResult(R"({"results":[{"path":"file:///fixture/%FF.flac","code":"saveTags","system":"EACCES",
                            "cause":"folderNotWritable","error":"log only","ok":false}]})");
    QVERIFY(editor.statusDetails().contains(pseudo(QStringLiteral("Couldn’t create a temporary file in /fixture: EACCES"))));
    QVERIFY(!editor.statusDetails().contains(QStringLiteral("log only")));
    QCOMPARE(editor.statusDetailSections().first().toMap().value("items").toList().first().toMap().value("folder").toString(),
             QStringLiteral("/fixture"));

    editor.applyRenameResult(R"({"results":[{"path":"/fixture/song.flac","code":"renameRestored",
                              "system":"ENAMETOOLONG","error":"log only","ok":false}]})");
    QVERIFY(editor.statusDetails().contains(pseudo(QStringLiteral("Renaming failed. The file has its original name."))));
    QVERIFY(editor.statusDetails().contains(QStringLiteral("ENAMETOOLONG")));

    editor.applySaveResult(R"({"results":[{"path":"/fixture/song.flac","code":"saveTags",
                            "cause":"cannotPreserveTags","error":"log only","ok":false}]})");
    QVERIFY(editor.statusDetails().contains(pseudo(QStringLiteral("Saving would change or delete other data in this file."))));

    editor.applySaveResult(R"({"results":[{"path":"/fixture/song.flac","code":"saveTags",
                            "cause":"fileChanged","error":"log only","ok":false}]})");
    QVERIFY(editor.statusDetails().contains(pseudo(QStringLiteral(
        "The file changed since its tags were loaded. Reload the tags before editing it again."))));
}

void TranslationTest::backendStopWithoutAReasonIsTranslated() {
    BridgeClient client;
    isolateBridgeClient(client);
    client.m_bridgeShutdownRequested = false;
    BinaryBridgeCodec::DecodedSnapshot decoded;
    decoded.hasStopped = true;
    QVERIFY(!client.processBinarySnapshot(decoded));
    QCOMPARE(client.backendFailure(),
             pseudo(QStringLiteral("The playback engine stopped unexpectedly. Restart Ferrous to continue.")));
}

void TranslationTest::backendStartFailureIsTranslated() {
    {
        // The backend's reason is English, and stays so.
        const ScopedFailingBridgeStart failing(QStringLiteral("no threads in this test"));
        BridgeClient client;
        QCOMPARE(client.backendFailure(),
                 pseudo(QStringLiteral("The playback engine couldn\u2019t start: no threads in this test. "
                                       "Restart Ferrous to try again.")));
    }
    const ScopedFailingBridgeStart failing{QString()};
    BridgeClient client;
    QCOMPARE(client.backendFailure(),
             pseudo(QStringLiteral("The playback engine couldn\u2019t start. Restart Ferrous to try again.")));
}

void TranslationTest::lastFmStatusIsTranslated() {
    BridgeClient client;
    isolateBridgeClient(client);
    BinaryBridgeCodec::DecodedSnapshot decoded;
    decoded.lastfm.present = true;
    BinaryBridgeCodec::DecodedLastFmStatus &status = decoded.lastfm.status;
    status.kind = BinaryBridgeCodec::LastFmStatusRetrying;
    status.failure = BinaryBridgeCodec::LastFmRequestFailureUnreachable;
    status.text = QStringLiteral("timed out");
    status.delayMs = 120000;
    status.queueSaveFailed = true;
    status.queueSavePath = QStringLiteral("/config/lastfm_queue.json");
    status.queueSaveReason = QStringLiteral("Permission denied");
    client.processBinarySnapshot(decoded);
    // The system's reasons and the path stay as they are.
    QCOMPARE(client.lastFmStatusText(),
             pseudo(QStringLiteral("Scrobbles waiting to be sent couldn\u2019t be saved to "
                                   "/config/lastfm_queue.json (Permission denied)."))
                 + QLatin1Char(' ')
                 + pseudo(pseudo(QStringLiteral("Couldn\u2019t reach Last.fm: timed out"))
                          + QStringLiteral("; trying again in 2 minutes.")));

    status = {};
    status.kind = BinaryBridgeCodec::LastFmStatusScrobblesIgnored;
    status.count = 2;
    status.code = 1;
    client.processBinarySnapshot(decoded);
    QCOMPARE(client.lastFmStatusText(),
             pseudo(QStringLiteral("Last.fm ignored 2 scrobbles: ") + pseudo(QStringLiteral("ignore code 1"))));
}

void TranslationTest::mainWindowShowsTranslatedText() {
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel);
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    QVERIFY(bridge != nullptr);

    QObject *dialog = window->findChild<QObject *>(QStringLiteral("tagEditorDialog"));
    QVERIFY(dialog != nullptr);
    QCOMPARE(dialog->property("title").toString(), pseudo(QStringLiteral("Edit Tags")));
    // Properties, as nothing has been asked of it.
    QObject *properties = window->findChild<QObject *>(QStringLiteral("propertiesDialog"));
    QVERIFY(properties != nullptr);
    QCOMPARE(properties->property("title").toString(), pseudo(QStringLiteral("Properties")));
    QObject *libraryProperties = window->findChild<QObject *>(QStringLiteral("libraryPropertiesMenuItem"));
    QVERIFY(libraryProperties != nullptr);
    QCOMPARE(libraryProperties->property("text").toString(), pseudo(QStringLiteral("Library P&roperties")));

    // The bridge's playback state is a code; the status bar shows its text,
    // and with no track loaded, none: the now-playing panel says so.
    QObject *state = window->findChild<QObject *>(QStringLiteral("statusBarPlaybackStateLabel"));
    QVERIFY(state != nullptr);
    QCOMPARE(state->property("text").toString(), QString());
    QVERIFY(bridge->setProperty("playbackState", QStringLiteral("Playing")));
    QCOMPARE(state->property("text").toString(), pseudo(QStringLiteral("Playing")));
    QVERIFY(bridge->setProperty("playbackState", QStringLiteral("Paused")));
    QCOMPARE(state->property("text").toString(), pseudo(QStringLiteral("Paused")));
    QVERIFY(bridge->setProperty("playbackState", QStringLiteral("Stopped")));

    // A failed scrobble's tooltip: Last.fm's reason, as it is, labelled
    // as its reply, and where to go about it.
    QObject *scrobble = window->findChild<QObject *>(QStringLiteral("scrobbleIndicator"));
    QVERIFY(scrobble != nullptr);
    // The scrobbler runs in the engine: connected to it.
    QVERIFY(bridge->setProperty("connected", true));
    QVERIFY(bridge->setProperty("lastFmScrobbleMessage", QStringLiteral("Invalid session key")));
    QVERIFY(bridge->setProperty("lastFmScrobbleState", 4));
    QVERIFY(bridge->setProperty("lastFmScrobblingEnabled", true));
    QVERIFY(bridge->setProperty("lastFmAuthState", 2));
    QVERIFY(bridge->setProperty("lastFmShowScrobbleProgress", true));
    QTRY_COMPARE(scrobble->property("look").toString(), QStringLiteral("failed"));
    QCOMPARE(scrobble->property("toolTipText").toString(),
             pseudo(QStringLiteral("Last.fm didn't accept the scrobble.")) + QLatin1Char('\n')
                 + pseudo(QStringLiteral("Last.fm replied: Invalid session key")) + QLatin1Char('\n')
                 + pseudo(QStringLiteral("Right-click for Last.fm Settings to check your account.")));

    // Repeat, in words.
    QObject *repeat = window->findChild<QObject *>(QStringLiteral("statusBarRepeatLabel"));
    QVERIFY(repeat != nullptr);
    QVERIFY(bridge->setProperty("repeatMode", 1));
    QCOMPARE(repeat->property("text").toString(), pseudo(QStringLiteral("Repeat One Track")));
    QVERIFY(bridge->setProperty("repeatMode", 2));
    QCOMPARE(repeat->property("text").toString(), pseudo(QStringLiteral("Repeat Whole Queue")));
}

void TranslationTest::tagEditorTellsMixedValuesByAFlag() {
    TagEditorController editor(nullptr);
    editor.m_executeOperation = [](TagEditorController::Operation, const QByteArray &,
                                   const TagEditorController::RenameGate &) {
        return mixedTagRows();
    };
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("tagEditor"), &editor);
    QQuickWindow *window = loadMainWindow(engine, libraryModel);
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *dialog = window->findChild<QObject *>(QStringLiteral("tagEditorDialog"));
    QVERIFY(dialog != nullptr);
    QVERIFY(editor.openSelection(
        QVariantList{QVariantMap{{QStringLiteral("path"), QStringLiteral("/fixture")}}}));
    QTRY_VERIFY(!editor.loading() && dialog->property("opened").toBool());
    // Loading selects the first row; the fields then show both.
    editor.selectAllRows();
    QVERIFY(editor.bulkValueMixed(QStringLiteral("title")));

    // The titles differ: the field is empty, and its placeholder, which is
    // translated, says the files keep their own.
    // Edit Tags has a window of its own.
    auto *tags = qobject_cast<QQuickWindow *>(dialog);
    QVERIFY(tags != nullptr);
    QQuickItem *title = findQuickItemByObjectName(tags->contentItem(), QStringLiteral("tagEditorField_title"));
    QVERIFY(title != nullptr);
    QTRY_COMPARE(title->property("placeholderText").toString(), pseudo(QStringLiteral("Mixed")));
    QCOMPARE(title->property("text").toString(), QString());

    // The albums are the same, whatever their text: it is the field's value.
    QQuickItem *album = findQuickItemByObjectName(tags->contentItem(), QStringLiteral("tagEditorField_album"));
    QVERIFY(album != nullptr);
    QCOMPARE(album->property("text").toString(), QStringLiteral("<keep>"));
    QCOMPARE(album->property("placeholderText").toString(), QString());

    editor.close();
    QTRY_VERIFY(!dialog->property("visible").toBool());
}

void TranslationTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    // Main.qml keeps its settings and caches here, away from the user's.
    QTemporaryDir testStorage;
    if (!testStorage.isValid()) return 1;
    qputenv("XDG_DATA_HOME", QFile::encodeName(testStorage.filePath("data")));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(testStorage.filePath("config")));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(testStorage.filePath("cache")));
    keepGStreamerRegistryIn(testStorage.path());
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("KDE_KIRIGAMI_TABLET_MODE", "0");
    qputenv("FERROUS_GST_OUTPUT_SINK", "fakesink");
    // A locale other than C, in which gettext uses the catalog of the language
    // that KI18n asks for; QApplication sets it up from the environment.
    qputenv("LC_ALL", "en_US.UTF-8");
    // The clients' file manager is the one guessed from $XDG_CURRENT_DESKTOP,
    // not the one that this desktop's xdg-mime names.
    BridgeClient::setFileBrowserNameDetector(nullptr);

    // The app's controls style and Breeze icons, whatever the desktop the
    // tests run in; TestSessionIsolation.h.
    isolateFromDesktopSessionWithAppLook();
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    TranslationTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_i18n.moc"
