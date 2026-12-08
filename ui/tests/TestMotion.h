// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QAbstractAnimation>
#include <QAnimationDriver>
#include <QCoreApplication>
#include <QEvent>
#include <QMetaObject>
#include <QObject>
#include <QQuickWindow>
#include <QtTest/QtTest>

#include <algorithm>
#include <utility>

// Watching what a window draws frame by frame, and stepping animation time.

// Calls `sample` after each frame that `window` draws, in the window's
// thread, until stop() or the end of its scope: what it captures by
// reference must live as long.
class FrameSampler {
public:
    template <typename Sample>
    FrameSampler(QQuickWindow *window, Sample sample)
        : m_connection(QObject::connect(window, &QQuickWindow::frameSwapped, window, std::move(sample))) {}
    ~FrameSampler() { stop(); }
    FrameSampler(const FrameSampler &) = delete;
    FrameSampler &operator=(const FrameSampler &) = delete;

    void stop() { QObject::disconnect(m_connection); }

private:
    QMetaObject::Connection m_connection;
};

// The frames `window` draws over `ms` of wall time.
inline int framesOver(QQuickWindow *window, int ms) {
    int frames = 0;
    const FrameSampler counter(window, [&frames]() { ++frames; });
    QTest::qWait(ms);
    return frames;
}

// Whether Qt runs animations of the GUI thread on its animation driver now:
// false while none run, or only pauses and QML Timers, which Qt then times
// on real time. Not under a SteppedAnimationDriver, which keeps it running.
inline bool animationsDriven() {
    QAnimationDriver probe;
    probe.install();
    const bool driven = probe.isRunning();
    probe.uninstall();
    return driven;
}

// The time of every animation of the GUI thread, while it lives: it stands
// still but for the steps the test takes, however busy the machine. For the
// lists' transitions, whose animations cannot be paused or set to a point,
// and for checks along a whole fade, which a slow frame would skip on real
// time.
// Qt takes it only while no other driver is installed: the test's main()
// must keep Qt Quick on the basic render loop, whose window installs none.
// Pauses and QML Timers, which are pauses to Qt, run on its steps too:
// while only pauses run, such as a list's scroll bar waiting to fade, Qt
// stops the driver and times them on real time, and an animation starting
// beside them took that real time since Qt's last frame, up to 50 ms, in
// its first frame (#1022). So the driver keeps an animation of its own
// running, which is never a pause.
class SteppedAnimationDriver : public QAnimationDriver {
public:
    SteppedAnimationDriver() {
        install();
        // Qt starts the driver at once where animations already run, such
        // as a window's own from its start. They ran on real time, and take
        // what has passed of it since their last frame here: Qt otherwise
        // gives up to 50 ms of it to the animations that start next, which
        // then end that much before the steps of their duration.
        if (isRunning()) {
            advance();
        }
        // Qt starts the driver for its own animation over two queued
        // calls, the second posted by the first, before any the test starts
        // next: from pauses alone, Qt brings its real time into its clock as
        // it starts the driver, and this frame takes it.
        m_running.start();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        if (isRunning()) {
            advance();
        }
    }
    ~SteppedAnimationDriver() override {
        m_running.stop();
        // Qt stops the timer of its own animation, and the driver where
        // nothing else runs, over two queued calls: under this driver, not
        // later under Qt's own, which Qt may have stopped by then, warning
        // that it stopped a driver that was not running.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        uninstall();
    }
    SteppedAnimationDriver(const SteppedAnimationDriver &) = delete;
    SteppedAnimationDriver &operator=(const SteppedAnimationDriver &) = delete;

    // Since Qt last started the driver, which is what Qt adds to its own
    // time at that start.
    qint64 elapsed() const override { return m_elapsed - m_startedAt; }

    // Lets `ms` of animation time pass, a frame of 16 ms at a time, as the
    // window would draw them. Whether this driver ran the animations, as Qt
    // runs it from its start to its end: false had Qt left it out, and the
    // animations run on real time instead.
    [[nodiscard]] bool step(int ms) {
        bool drove = false;
        for (int done = 0; done < ms; done += kFrame) {
            // The animations that started since: they run from the next
            // frame on. Qt starts them, and their kind's timer on its clock
            // for the first of them, over two queued calls, the second
            // posted by the first, and a pass of the event loop delivers
            // one. With the driver running for an animation of Qt Core's,
            // its own, a Qt Quick animation that started alone otherwise
            // missed its first frame.
            QCoreApplication::processEvents();
            QCoreApplication::processEvents();
            m_elapsed += std::min(kFrame, ms - done);
            // Frames only while Qt runs the driver, as a window draws them.
            // A frame of a stopped driver started it again with Qt's clock
            // unset, and the next animation took every frame since in its
            // first one (#637).
            if (isRunning()) {
                drove = true;
                advance();
            }
        }
        return drove;
    }

protected:
    void start() override {
        if (!isRunning()) {
            m_startedAt = m_elapsed;
        }
        QAnimationDriver::start();
    }

private:
    // Runs, doing nothing, until it is stopped.
    class Running : public QAbstractAnimation {
    public:
        int duration() const override { return -1; }

    protected:
        void updateCurrentTime(int) override {}
    };

    static constexpr int kFrame = 16;
    qint64 m_elapsed = 0;
    qint64 m_startedAt = 0;
    Running m_running;
};
