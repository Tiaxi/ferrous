// SPDX-License-Identifier: GPL-3.0-or-later

// Loads the FerrousUi QML module as the app does: from the library that the
// app links, which holds the files qt_add_qml_module lists, rather than from
// the source tree. A file left out of that list fails here.

#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QIcon>
#include <QMutex>
#include <QMutexLocker>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStyle>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include "../src/BridgeClient.h"
#include "../src/DisplaySleepInhibitor.h"
#include "../src/LibraryTreeModel.h"
#include "../src/PropertiesController.h"
#include "../src/QmlTypes.h"
#include "../src/TagEditorController.h"
#include "TestMainWindowLoads.h"
#include "TestMessages.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"
#include "TestServices.h"
#include "TestUserDirectories.h"

namespace {

// Where the module's files are in the resources, as in the app.
const QString kModuleFiles = QStringLiteral(":/qt/qml/FerrousUi/qml");

// The paths of the files under `root`, relative to it.
QStringList filesUnder(const QString &root, const QStringList &nameFilters = {}) {
    QStringList files;
    QDirIterator it(root, nameFilters, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        files.push_back(QDir(root).relativeFilePath(it.next()));
    }
    files.sort();
    return files;
}

// The blocks of `text` that open with `opening` ("HoverHandler {"), to their
// closing brace.
QStringList blocksOf(const QString &text, const QString &opening) {
    QStringList blocks;
    const QRegularExpression start(QStringLiteral("\\b") + QRegularExpression::escape(opening));
    for (auto it = start.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        int depth = 0;
        for (qsizetype i = match.capturedEnd() - 1; i < text.size(); ++i) {
            if (text.at(i) == u'{') {
                ++depth;
            } else if (text.at(i) == u'}' && --depth == 0) {
                blocks.push_back(text.mid(match.capturedStart(), i + 1 - match.capturedStart()));
                break;
            }
        }
    }
    return blocks;
}

// QML functions and var properties have dynamic types. Check the concrete
// types QML does declare, including the arguments of explicit signals.
bool compatible(QMetaType qml, QMetaType cpp) {
    return qml == cpp || qml.id() == QMetaType::QVariant
        || (qml.id() == QMetaType::Int && cpp.id() == QMetaType::UInt)
        || (qml.id() == QMetaType::Double && cpp.id() == QMetaType::Float)
        || (qml.flags().testFlag(QMetaType::PointerToQObject) && cpp.id() == QMetaType::QObjectStar);
}

QStringList serviceDifferences(const QObject *fake, const QMetaObject &real) {
    if (!fake) {
        return {QStringLiteral("missing test service for %1").arg(real.className())};
    }
    const QMetaObject &qml = *fake->metaObject();
    QStringList differences;
    QSet<int> notifications;
    for (int i = qml.propertyOffset(); i < qml.propertyCount(); ++i) {
        const auto property = qml.property(i);
        notifications.insert(property.notifySignalIndex());
        const auto original = real.property(real.indexOfProperty(property.name()));
        if (!original.isValid()) {
            differences << QStringLiteral("extra property %1").arg(property.name());
        } else if (!compatible(property.metaType(), original.metaType())) {
            differences << QStringLiteral("wrong type for %1").arg(property.name());
        }
    }
    for (int i = real.propertyOffset(); i < real.propertyCount(); ++i) {
        if (qml.indexOfProperty(real.property(i).name()) < 0) {
            differences << QStringLiteral("missing property %1").arg(real.property(i).name());
        }
    }
    // A default argument gives Qt another entry for a shorter call.
    QHash<QByteArray, QMetaMethod> methods;
    for (int i = real.methodOffset(); i < real.methodCount(); ++i) {
        const auto method = real.method(i);
        if (method.access() == QMetaMethod::Public && !(method.attributes() & QMetaMethod::Cloned)) {
            methods.insert(method.name(), method);
        }
    }
    for (int i = qml.methodOffset(); i < qml.methodCount(); ++i) {
        const auto method = qml.method(i);
        if (notifications.contains(i) && !methods.contains(method.name())) {
            continue;
        }
        const auto original = methods.take(method.name());
        const bool signal = method.methodType() == QMetaMethod::Signal;
        bool matches = original.isValid() && signal == (original.methodType() == QMetaMethod::Signal)
            && method.parameterCount() == original.parameterCount();
        for (int p = 0; matches && p < method.parameterCount(); ++p) {
            matches = compatible(method.parameterMetaType(p), original.parameterMetaType(p));
        }
        if (!matches) {
            differences << QStringLiteral("unexpected signature %1 (real %2)")
                .arg(method.methodSignature(), original.methodSignature());
        }
    }
    for (const auto &method : std::as_const(methods)) {
        differences << QStringLiteral("missing %1").arg(method.methodSignature());
    }
    return differences;
}

} // namespace

class QmlModuleTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void cleanupTestCase();
    void smokeServicesMatchDesktopServices();
    void loadsMainFromTheModule();
    void theModuleHasEveryFileOfTheQmlSourceTree();
    void everyQmlFileOfTheModuleCompiles();
    void hoverPositionIsToldOnlyWhenThePointerMoves();
    void noQmlFollowsAHoverHandlersPoint();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void sessionIsolationClearsTheDesktopAndPlatformTheme();
    void looksTheSameWhateverTheDesktopSession();
};

void QmlModuleTest::initTestCase() {
    startCapturingMessages();
    registerFerrousQmlTypes();
}

void QmlModuleTest::init() {
    takeCapturedMessagesText();
}

void QmlModuleTest::cleanup() {
    const QString warnings = takeCapturedMessagesText();
    QVERIFY2(warnings.isEmpty(), qPrintable(warnings));
}

void QmlModuleTest::cleanupTestCase() {
    stopCapturingMessages();
}

void QmlModuleTest::smokeServicesMatchDesktopServices() {
    QQmlEngine engine;
    QVERIFY(installTestServices(engine));
    const auto service = [&](const QString &name) {
        return engine.rootContext()->contextProperty(name).value<QObject *>();
    };
    QObject *bridge = service(QStringLiteral("bridge"));
    QStringList differences = serviceDifferences(bridge, BridgeClient::staticMetaObject);
    differences += serviceDifferences(service(QStringLiteral("tagEditor")), TagEditorController::staticMetaObject);
    differences += serviceDifferences(service(QStringLiteral("itemProperties")), PropertiesController::staticMetaObject);
    QVERIFY2(differences.isEmpty(), qPrintable(differences.join('\n')));

    QVariant defaults;
    QVERIFY(QMetaObject::invokeMethod(bridge, "settingDefaults", Q_RETURN_ARG(QVariant, defaults)));
    QCOMPARE(qjsvalue_cast<QVariantMap>(defaults.value<QJSValue>()), BridgeClient().settingDefaults());
}

void QmlModuleTest::loadsMainFromTheModule() {
    BridgeClient bridge;
    TagEditorController editor(&bridge);
    PropertiesController properties(&bridge);
    DisplaySleepInhibitor inhibitor;
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("bridge"), &bridge);
    engine.rootContext()->setContextProperty(QStringLiteral("tagEditor"), &editor);
    engine.rootContext()->setContextProperty(QStringLiteral("itemProperties"), &properties);
    engine.rootContext()->setContextProperty(QStringLiteral("displaySleepInhibitor"), &inhibitor);
    engine.rootContext()->setContextProperty(QStringLiteral("libraryModel"), &libraryModel);
    engine.rootContext()->setContextProperty(QStringLiteral("appVersion"), QStringLiteral("test"));
    QList<QQmlError> errors;
    connect(&engine, &QQmlEngine::warnings, this, [&errors](const QList<QQmlError> &warnings) {
        errors += warnings;
    });

    MainWindowLoads::count(__FILE__, __LINE__);
    engine.loadFromModule("FerrousUi", "Main");
    QCOMPARE(engine.rootObjects().size(), 1);
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QVERIFY(window != nullptr);
    QCOMPARE(qmlContext(window)->baseUrl(), QUrl(QStringLiteral("qrc:/qt/qml/FerrousUi/qml/Main.qml")));

    QCOMPARE(window->property("uiBridge").value<QObject *>(), &bridge);
    QCOMPARE(window->property("tagEditorApi").value<QObject *>(), &editor);
    QCOMPARE(window->property("propertiesApi").value<QObject *>(), &properties);

    // What the window makes as it shows and draws its first frames loads too.
    QSignalSpy frames(window, &QQuickWindow::frameSwapped);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QTRY_VERIFY(frames.count() >= 2);

    QStringList errorText;
    for (const QQmlError &error : std::as_const(errors)) {
        errorText.push_back(error.toString());
    }
    QVERIFY2(errors.isEmpty(), qPrintable(errorText.join('\n')));
}

void QmlModuleTest::theModuleHasEveryFileOfTheQmlSourceTree() {
    // A file the app uses but qt_add_qml_module does not list is missing
    // from the app; one that nothing uses should be deleted.
    const QStringList sources = filesUnder(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml"));
    QVERIFY(sources.contains(QStringLiteral("Main.qml")));
    QStringList missing;
    for (const QString &file : sources) {
        if (!QFile::exists(kModuleFiles + '/' + file)) {
            missing.push_back(file);
        }
    }
    QVERIFY2(missing.isEmpty(),
             qPrintable(QStringLiteral("Not in the QML module: ") + missing.join(QStringLiteral(", "))));
}

void QmlModuleTest::everyQmlFileOfTheModuleCompiles() {
    // Main.qml makes some of its parts only when they are first shown.
    QQmlEngine engine;
    const QStringList files = filesUnder(kModuleFiles, {QStringLiteral("*.qml")});
    QVERIFY(files.size() > 1);
    for (const QString &file : files) {
        QQmlComponent component(&engine, QUrl(QStringLiteral("qrc") + kModuleFiles + '/' + file));
        QVERIFY2(component.isReady(), qPrintable(file + QStringLiteral(": ") + component.errorString()));
    }
}

// #907: a HoverHandler can report the same point again as often as every
// frame of playback. HoverPosition tells a move of the pointer or of the
// item under it once, and nothing while both rest.
void QmlModuleTest::hoverPositionIsToldOnlyWhenThePointerMoves() {
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(R"(
        import QtQuick
        import FerrousUi
        Window {
            width: 200
            height: 200
            // Stands for a view that playback moves at every frame.
            Rectangle { objectName: "moving"; x: 150; width: 10; height: 10 }
            Item {
                id: area
                objectName: "area"
                x: 20; y: 20; width: 100; height: 100
                HoverHandler { id: hover; objectName: "hover" }
                // Where the pointer was when the hover was told: when any
                // of the three is told, all three are already new.
                property point hoverToldAt
                HoverPosition {
                    objectName: "position"
                    handler: hover
                    onHoveredChanged: area.hoverToldAt = position
                }
            }
        }
    )", QUrl());
    std::unique_ptr<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    auto *moving = window->findChild<QQuickItem *>(QStringLiteral("moving"));
    auto *area = window->findChild<QQuickItem *>(QStringLiteral("area"));
    QObject *hover = window->findChild<QObject *>(QStringLiteral("hover"));
    QObject *position = window->findChild<QObject *>(QStringLiteral("position"));
    QVERIFY(moving && area && hover && position);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QSignalSpy frames(window, &QQuickWindow::frameSwapped);
    // A frame in which an item changed: the moving view's.
    bool movedOn = false;
    const auto drawFrames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            movedOn = !movedOn;
            moving->setX(movedOn ? 151 : 150);
            if (!frames.wait()) return false;
        }
        return true;
    };

    const QMetaObject *meta = position->metaObject();
    QSignalSpy hoveredTold(position, meta->property(meta->indexOfProperty("hovered")).notifySignal());
    QSignalSpy positionTold(position, meta->property(meta->indexOfProperty("position")).notifySignal());
    QSignalSpy sceneTold(position, meta->property(meta->indexOfProperty("scenePosition")).notifySignal());
    const QMetaObject *hoverMeta = hover->metaObject();
    const QMetaMethod pointChanged = hoverMeta->property(hoverMeta->indexOfProperty("point")).notifySignal();
    QVERIFY(hoveredTold.isValid() && positionTold.isValid() && sceneTold.isValid());

    QTest::mouseMove(window, QPoint(50, 60));
    QTRY_VERIFY(position->property("hovered").toBool());
    QCOMPARE(area->property("hoverToldAt").toPointF(), QPointF(30, 40));
    QCOMPARE(position->property("position").toPointF(), QPointF(30, 40));
    QCOMPARE(position->property("scenePosition").toPointF(), QPointF(50, 60));
    QVERIFY(drawFrames(2));
    hoveredTold.clear();
    positionTold.clear();
    sceneTold.clear();

    // The pointer rests while the view moves. Qt can coalesce its hovers,
    // so repeat the point notification explicitly as well (#1143).
    constexpr int kFrames = 20;
    QVERIFY(drawFrames(kFrames));
    QVERIFY(pointChanged.invoke(hover));
    QCOMPARE(hoveredTold.count(), 0);
    QCOMPARE(positionTold.count(), 0);
    QCOMPARE(sceneTold.count(), 0);

    // The item moves under the resting pointer: the position in it changes,
    // the one in the scene doesn't. Qt may deliver the hover after the frame.
    area->setX(25);
    QVERIFY(drawFrames(1));
    QTRY_COMPARE(positionTold.count(), 1);
    QCOMPARE(position->property("position").toPointF(), QPointF(25, 40));
    QCOMPARE(sceneTold.count(), 0);

    // The pointer moves: told once, then nothing while it rests again.
    QTest::mouseMove(window, QPoint(53, 60));
    QTRY_COMPARE(sceneTold.count(), 1);
    QVERIFY(drawFrames(kFrames));
    QCOMPARE(positionTold.count(), 2);
    QCOMPARE(sceneTold.count(), 1);
    QCOMPARE(position->property("position").toPointF(), QPointF(28, 40));
    QCOMPARE(position->property("scenePosition").toPointF(), QPointF(53, 60));
    QCOMPARE(hoveredTold.count(), 0);

    // It leaves the item, with the leave's position already told.
    QTest::mouseMove(window, QPoint(180, 60));
    QTRY_COMPARE(hoveredTold.count(), 1);
    QVERIFY(!position->property("hovered").toBool());
    QCOMPARE(area->property("hoverToldAt").toPointF(), position->property("position").toPointF());
}

// #907: what follows a HoverHandler's point can run at every frame of playback
// while the pointer rests on it (see the test above), so the app's QML
// follows it through HoverPosition.
void QmlModuleTest::noQmlFollowsAHoverHandlersPoint() {
    const QString root = QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml");
    const QStringList files = filesUnder(root, {QStringLiteral("*.qml")});
    QVERIFY(files.size() > 1);
    const QRegularExpression handlerId(QStringLiteral("^\\s*id:\\s*(\\w+)"),
                                       QRegularExpression::MultilineOption);
    QStringList found;
    int handlers = 0;
    for (const QString &file : files) {
        QFile source(root + '/' + file);
        QVERIFY(source.open(QIODevice::ReadOnly | QIODevice::Text));
        const QString text = QString::fromUtf8(source.readAll());
        for (const QString &block : blocksOf(text, QStringLiteral("HoverHandler {"))) {
            ++handlers;
            if (block.contains(QStringLiteral("onPointChanged"))
                || block.contains(QRegularExpression(QStringLiteral("\\bpoint\\.")))) {
                found.push_back(file + QStringLiteral(": a HoverHandler's own point"));
            }
            const QRegularExpressionMatch id = handlerId.match(block);
            if (id.hasMatch()
                && text.contains(QRegularExpression(
                    QStringLiteral("\\b") + id.captured(1) + QStringLiteral("\\.point\\b")))) {
                found.push_back(file + QStringLiteral(": ") + id.captured(1) + QStringLiteral(".point"));
            }
        }
    }
    QVERIFY(handlers > 0);
    QVERIFY2(found.isEmpty(), qPrintable(found.join('\n')));
}

void QmlModuleTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

// The helper that every test program's main() calls; TestSessionIsolation.h.
void QmlModuleTest::sessionIsolationClearsTheDesktopAndPlatformTheme() {
    qputenv("XDG_CURRENT_DESKTOP", "KDE");
    qputenv("QT_QPA_PLATFORMTHEME", "kde");
    isolateFromDesktopSession();
    QVERIFY(!qEnvironmentVariableIsSet("XDG_CURRENT_DESKTOP"));
    QVERIFY(!qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME"));
}

// Run in a KDE session too, as CTest's ferrous_qml_module_kde_session does.
// No session's platform theme chooses the styles: the controls have the
// app's style and the icons Breeze, as without a session, and widgets
// Qt's own Fusion rather than the session's Breeze.
void QmlModuleTest::looksTheSameWhateverTheDesktopSession() {
    QVERIFY(!qEnvironmentVariableIsSet("XDG_CURRENT_DESKTOP"));
    QVERIFY(!qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME"));
    QCOMPARE(QQuickStyle::name(), QStringLiteral("org.kde.desktop"));
    QCOMPARE(QIcon::themeName(), QStringLiteral("breeze"));
    QCOMPARE(QApplication::style()->name(), QStringLiteral("fusion"));
}

int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    QTemporaryDir testStorage;
    if (!testStorage.isValid()) return 1;
    qputenv("XDG_DATA_HOME", QFile::encodeName(testStorage.filePath("data")));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(testStorage.filePath("config")));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(testStorage.filePath("cache")));
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("KDE_KIRIGAMI_TABLET_MODE", "0");

    // The app's controls style and Breeze icons, whatever the desktop the
    // tests run in; TestSessionIsolation.h.
    isolateFromDesktopSessionWithAppLook();
    keepGStreamerRegistryIn(testStorage.path());
    qputenv("FERROUS_GST_OUTPUT_SINK", "fakesink");
    QApplication app(argc, argv);
    BridgeClient::setFileBrowserNameDetector(nullptr);
    QmlModuleTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_qml_module.moc"
