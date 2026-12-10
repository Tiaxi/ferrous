// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArrayView>
#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QHash>
#include <QObject>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QWindow>
#include <QtTest/QtTest>

// Makes a test binary that is run without a platform chosen draw offscreen,
// so that running one directly never opens windows on the desktop. Call it
// in main(), with main()'s arguments, before the application object is made.
//
// A run that needs a native platform chooses it, with QT_QPA_PLATFORM or
// with -platform (or --platform), as CI's comparison of native waveform
// rendering does.
inline bool &offscreenPlatformChosenByDefault() {
    static bool chosen = false;
    return chosen;
}

inline void useOffscreenPlatformByDefault(int argc, char **argv) {
    for (int i = 1; i + 1 < argc; ++i) {
        const QByteArrayView argument(argv[i]);
        if (argument == "-platform" || argument == "--platform") {
            return;
        }
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
        offscreenPlatformChosenByDefault() = true;
    }
}

// GPU drivers write shader caches into the cache directory from threads of
// their own, and at exit: Mesa while a test removes its directories, which
// fails the test, and AMD's compiler after main() has removed the process's.
// Call this in main() so that tests write none.
inline void disableGpuShaderCaches() {
    qputenv("MESA_SHADER_CACHE_DISABLE", "true");
    qputenv("AMD_COMGR_CACHE", "0");
}

// Puts the offscreen platform's pointer where no window is, so that a
// window a test shows next starts with nothing hovered. Call it once the
// application exists, before showing the window.
//
// The platform keeps a pointer of its own, at (10, 10) on its screen until
// something sets it; QTest's mouse events leave it there. It shows each
// window at (2, 2), inside the screen by the window frame's width, and
// sends the window an Enter at that pointer: (8, 8) in the window, on the
// first title of a menu bar. Qt Quick then hovers the item there, and on
// each frame after, one that has moved there, so a fresh window's first
// title was lit or not by when its first frames were drawn.
inline void movePointerOffTheWindows() {
    if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
        return;
    }
    // Above and left of the screen, where the platform places no window.
    QCursor::setPos(QPoint(-1, -1));
}

// Gives the keyboard back to the window a popup window opened from when the
// popup closes, as a compositor does. Call it once the application exists.
//
// Menus are windows of their own (AppMenu.qml), which take the keyboard
// while open. The offscreen platform leaves a closed popup the focus
// window, so the window under it took no keys after a menu had closed.
//
// The platform hands a popup the keyboard with an event that waits in the
// queue, and a popup can close before it is handled: a QTRY whose wait ran
// out in the pass that opened a menu returns with the event still queued,
// and the test's Escape closes the menu. The closed popup then took the
// keyboard, and kept it (#1070), so the keyboard goes back from a closed
// popup that is handed it too.
inline void returnFocusFromClosedPopups() {
    if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
        return;
    }
    class PopupFocusReturn : public QObject {
    public:
        using QObject::QObject;

        // To the window the popup opened from.
        static void returnFocus(QWindow *popup) {
            if (popup->transientParent() != nullptr) {
                popup->transientParent()->requestActivate();
            }
        }

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override {
            if (event->type() == QEvent::Hide) {
                auto *window = qobject_cast<QWindow *>(watched);
                if (window != nullptr && window->type() == Qt::Popup && QGuiApplication::focusWindow() == window) {
                    returnFocus(window);
                }
            }
            return false;
        }
    };
    static PopupFocusReturn *installed = nullptr;
    if (installed == nullptr) {
        installed = new PopupFocusReturn(QCoreApplication::instance());
        QCoreApplication::instance()->installEventFilter(installed);
        QObject::connect(qGuiApp, &QGuiApplication::focusWindowChanged, installed, [](QWindow *window) {
            if (window != nullptr && window->type() == Qt::Popup && !window->isVisible()) {
                PopupFocusReturn::returnFocus(window);
            }
        });
    }
}

// Records the size each popup window has as it is shown, while it lives.
//
// QWindow sends its Show event before the platform shows the window, so
// this is the size the platform first shows it at: on Wayland, the size the
// compositor is first asked for and answers with, which Qt applies even
// when the popup has asked for another size since (#646).
class PopupShowSizes : public QObject {
public:
    PopupShowSizes() { QCoreApplication::instance()->installEventFilter(this); }
    ~PopupShowSizes() override { QCoreApplication::instance()->removeEventFilter(this); }
    PopupShowSizes(const PopupShowSizes &) = delete;
    PopupShowSizes &operator=(const PopupShowSizes &) = delete;

    // The size the window had when it was last shown; invalid if it never was.
    QSize lastShown(const QWindow *window) const { return m_sizes.value(window); }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::Show) {
            auto *window = qobject_cast<QWindow *>(watched);
            if (window != nullptr && window->type() == Qt::Popup) {
                m_sizes.insert(window, window->size());
            }
        }
        return false;
    }

private:
    QHash<const QWindow *, QSize> m_sizes;
};

// The test of the default, for a test slot of each binary that shows windows.
inline void verifyOffscreenPlatformByDefault() {
    if (!offscreenPlatformChosenByDefault()) {
        QSKIP("QT_QPA_PLATFORM or -platform chose the platform");
    }
    QCOMPARE(QGuiApplication::platformName(), QStringLiteral("offscreen"));
}
