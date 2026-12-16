// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <Kirigami/Platform/Units>
#include <QCoreApplication>
#include <QFont>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickWindow>
#include <QString>
#include <QUrl>
#include <QVariant>
#include <QtTest/QtTest>

#include <functional>
#include <initializer_list>

#include "../src/LibraryTreeModel.h"
#include "../src/QmlNetworkAccess.h"
#include "TestMainWindowLoads.h"
#include "TestServices.h"
#include "TestPlatform.h"

// Loading the main window from the QML sources, with the smoke bridge,
// the application font a test sets for its run, and a test's checks of one
// window run in turn.

// The application font at `pointSize` until the end of the scope, then the
// font it was; 0 or less keeps the font as it is.
class ScopedApplicationFont {
public:
    explicit ScopedApplicationFont(qreal pointSize)
        : m_font(QGuiApplication::font()) {
        if (pointSize > 0) {
            QFont font = m_font;
            font.setPointSizeF(pointSize);
            QGuiApplication::setFont(font);
        }
    }
    ~ScopedApplicationFont() { QGuiApplication::setFont(m_font); }
    ScopedApplicationFont(const ScopedApplicationFont &) = delete;
    ScopedApplicationFont &operator=(const ScopedApplicationFont &) = delete;

private:
    QFont m_font;
};

struct MainWindowOptions {
    // The window's size; 0 by 0 keeps the size Main.qml gives it.
    int width = 0;
    int height = 0;
    // Waits for the window to be active, as the keyboard needs.
    bool activate = true;
    // The context properties the app sets.
    QString appVersion = QStringLiteral("test");
    QVariant appComponents;
};

// While one lives, the main windows loadMainWindow loads keep Kirigami's
// durations: for a test of a fade or a move, which checks a frame of it or
// lets it run on the test's clock (TestMotion.h). Their tooltips still
// wait no longer than a millisecond.
class KeepKirigamiDurations {
public:
    KeepKirigamiDurations() { ++count(); }
    ~KeepKirigamiDurations() { --count(); }
    KeepKirigamiDurations(const KeepKirigamiDurations &) = delete;
    KeepKirigamiDurations &operator=(const KeepKirigamiDurations &) = delete;

    static bool any() { return count() > 0; }

private:
    static int &count() {
        static int keepers = 0;
        return keepers;
    }
};

// Kirigami's Units in `window`'s engine, which the app's and the style's
// tooltips, transitions and behaviours take their delay and durations from.
inline Kirigami::Platform::Units *kirigamiUnitsOf(QQuickWindow *window) {
    QQmlExpression expression(qmlContext(window), window, QStringLiteral("Kirigami.Units"));
    return qobject_cast<Kirigami::Platform::Units *>(qvariant_cast<QObject *>(expression.evaluate()));
}

// Makes the tooltips of `window`'s engine show a millisecond after the
// pointer comes and, unless a KeepKirigamiDurations lives, its fades and
// moves take no time, as with Plasma's animations turned off: no test waits
// for a tooltip or a fade it does not check, on any machine (#994). Whether
// it found the units.
//
// Not a delay of 0: Plasma's is never 0, and Qt opens a tooltip with none
// at once rather than on its timer, where the attached tooltip the level
// meter's lanes share never showed for the lane under the pointer.
inline bool useInstantKirigamiTimes(QQuickWindow *window) {
    Kirigami::Platform::Units *units = kirigamiUnitsOf(window);
    if (units == nullptr) {
        return false;
    }
    units->setToolTipDelay(1);
    if (!KeepKirigamiDurations::any()) {
        units->setVeryShortDuration(0);
        units->setShortDuration(0);
        units->setLongDuration(0);
        units->setVeryLongDuration(0);
    }
    return true;
}

// Main.qml, shown, at the options' size, and active unless they say not,
// with the pointer off it. Null when it failed to load or to show. Its
// engine loads nothing from the network, as the app's, unless the test has
// given it a network of its own.
inline QQuickWindow *loadMainWindow(QQmlApplicationEngine &engine, LibraryTreeModel &libraryModel,
                                    const MainWindowOptions &options = {}) {
    movePointerOffTheWindows();
    if (engine.networkAccessManagerFactory() == nullptr) {
        // Outlives every engine: the engines ask it from their own threads.
        static LocalOnlyNetworkAccessFactory localOnlyNetwork;
        engine.setNetworkAccessManagerFactory(&localOnlyNetwork);
    }
    QQmlContext *context = engine.rootContext();
    context->setContextProperty(QStringLiteral("libraryModel"), &libraryModel);
    context->setContextProperty(QStringLiteral("appVersion"), options.appVersion);
    if (options.appComponents.isValid()) {
        context->setContextProperty(QStringLiteral("appComponents"), options.appComponents);
    }
    if (!installTestServices(engine)) {
        return nullptr;
    }
    MainWindowLoads::count(__FILE__, __LINE__);
    engine.load(QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/Main.qml")));
    if (engine.rootObjects().isEmpty()) {
        return nullptr;
    }
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    if (window == nullptr || !useInstantKirigamiTimes(window)
        || !QTest::qWaitForWindowExposed(window)) {
        return nullptr;
    }
    const bool resize = options.width > 0 && options.height > 0;
    if (resize) {
        window->resize(options.width, options.height);
    }
    if (options.activate) {
        window->requestActivate();
        if (!QTest::qWaitForWindowActive(window)) {
            return nullptr;
        }
    }
    if (resize) {
        if (!QTest::qWaitFor(
                [&]() { return window->width() == options.width && window->height() == options.height; })) {
            return nullptr;
        }
        // The window reads its new size at once, but tells its bindings
        // with the window system's geometry event, which comes after.
        QCoreApplication::processEvents();
    }
    return window;
}

// The main window of one test: Main.qml's engine and the library model it
// shows, which outlives the engine.
struct MainWindowFixture {
    explicit MainWindowFixture(const MainWindowOptions &options = {})
        : window(loadMainWindow(engine, libraryModel, options)) {}

    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    QQuickWindow *window = nullptr;
};

// Runs the checks in turn, up to the first that fails: for a test that
// loads its window once for several checks.
inline void runInTurn(std::initializer_list<std::function<void()>> checks) {
    for (const auto &check : checks) {
        check();
        if (QTest::currentTestFailed()) {
            return;
        }
    }
}
