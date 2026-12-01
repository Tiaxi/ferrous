// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QChronoTimer>
#include <QHash>
#include <QObject>

#include <functional>

// Paces the playback frames of the items of a window that draw playback,
// such as the spectrogram panes and the waveform editor, with the window's
// refreshes (#799).
//
// Once a frame of the window is swapped, Qt's Wayland window delivers an
// update request only with the compositor's next frame callback, which
// comes with the next refresh. So a frame due by the window's next frame
// is asked for right after the swap (framesUntilShown): asked for a little
// after the callback it was due with, it would wait a whole refresh, and
// the view would then jump by two steps. That holds for a frame swapped
// with the callback it waited for, and for one that did not wait.
//
// While the view moves on with most refreshes, a frame due with the
// window's frame after the next is shown by keeping the window's frames
// going for one refresh: the next frame's swap then asks for it. A window
// that went without a frame for a refresh would start its next one at once
// rather than with a callback, a refresh sooner after its sample than the
// frames before it (Qt commits a frame at once when no callback is
// outstanding, and waits for one otherwise), and its view would jump.
//
// A frame due later than that is woken with one timer for all the items of
// the window. With nothing to draw in between, the window then has no frame
// callback to start it with, and starts it at once: so the timer wakes it
// with the refresh whose frame shows it, on the grid of the window's
// refreshes taken from the frames that started with a callback, and is then
// shown with the frames that start with a callback. Without the grid, it
// wakes the frame at a whole millisecond of the monotonic clock, rounded
// up, and the item keeps the window's frames going for a refresh, to learn
// it. Either way, items whose pixels change at the same time ask for the
// same frame of the window.
class PlaybackFrameScheduler : public QObject {
    Q_OBJECT

public:
    // An item the scheduler wakes. It cancels its frame before it goes.
    class Client {
    public:
        // Asks for the frame that is due.
        virtual void requestPlaybackFrame() = 0;

    protected:
        Client() = default;
        Client(const Client &) = default;
        Client &operator=(const Client &) = default;
        ~Client() = default;
    };

    explicit PlaybackFrameScheduler(QObject *parent = nullptr);

    // The scheduler of `owner`, a window, or an item outside one: made
    // the first time it is asked for, and owned by `owner`.
    static PlaybackFrameScheduler *of(QObject *owner);

    // The time from one refresh of a display at `refreshRateHz` to the
    // next, or 0 if the rate is unknown.
    static qint64 refreshIntervalNs(double refreshRateHz);
    // Whether a view that playback moves on by `devicePixelsPerSecond`
    // moves on with most refreshes every refreshNs, two of three or more:
    // then a frame due with the window's frame after the next keeps the
    // window's frames going for the refresh between, so that every frame
    // starts with a callback. One that moves on less often leaves every
    // refresh between its frames out alike, and its frames are woken by
    // the timer: keeping a refresh in now and then would show some of its
    // frames a refresh later after their samples than the others.
    static bool movesWithMostRefreshes(double devicePixelsPerSecond, qint64 refreshNs) {
        return refreshNs > 0 && devicePixelsPerSecond * static_cast<double>(refreshNs) >= 2e9 / 3.0;
    }

    // A frame of the window started at startNs, on a display refreshing
    // every refreshNs: `withRefresh` as one asked for right after a swap,
    // which starts with a frame callback, and whose start is a point of
    // the refresh grid. Others, such as those the timer wakes, which start
    // a little after their refreshes, tell nothing of the grid.
    void frameStarted(qint64 startNs, qint64 refreshNs, bool withRefresh);
    // The window moved to another screen, or its refresh rate changed: the
    // grid is learned again.
    void forgetGrid();
    // Whether the refresh grid is known for refreshNs and recent at nowNs:
    // until it is, a frame due later than the window's frame after the
    // next is not woken on it.
    bool gridKnown(qint64 nowNs, qint64 refreshNs) const;
    // Which of the window's frames from now, nowNs being right after a
    // frame of the window was swapped, is the first to show a frame due at
    // dueNs: 1 for the next one, which starts with the next refresh, 2 for
    // the one after it, and so on; 0 with the refresh unknown (refreshNs 0).
    // `keepsRefreshes` for a view that keeps the window's frames going
    // through a refresh it leaves out (see movesWithMostRefreshes), whose
    // frames start with a callback.
    qint64 framesUntilShown(
        qint64 dueNs, qint64 nowNs, qint64 refreshNs, bool keepsRefreshes = false) const;

    // Asks for `client`'s frame at dueNs, nowNs being now, on a display
    // refreshing every refreshNs (0 if unknown), in place of the one it
    // asked for before.
    void schedule(Client *client, qint64 dueNs, qint64 nowNs, qint64 refreshNs = 0);
    void cancel(const Client *client);
    // When `client`'s frame is woken: with its refresh on the grid, or at
    // its millisecond, rounded up; -1 for none.
    qint64 dueNs(const Client *client) const;
    bool timerActive() const { return m_timer.isActive(); }

private:
    // The grid's first point at `ns` or after it.
    qint64 gridPointAtOrAfter(qint64 ns) const;
    // When a frame due at dueNs is woken.
    qint64 wakeNs(qint64 dueNs, qint64 nowNs, qint64 refreshNs) const;
    void arm(qint64 nowNs);
    void fire();

    // Now on the monotonic clock; tests set their own.
    std::function<qint64()> m_nowNs;
    QChronoTimer m_timer;
    // When each client's frame is woken.
    QHash<Client *, qint64> m_wakeNs;
    // The time the timer fires for.
    qint64 m_armedNs{0};
    // The start of the frame the grid was taken from, and the display's
    // refresh then; 0 for none.
    qint64 m_gridNs{0};
    qint64 m_gridRefreshNs{0};
    // The start of the last frame that started with a refresh on the grid.
    qint64 m_gridSeenNs{0};
    // The start of the window's latest frame, and whether it started with
    // a refresh.
    qint64 m_latestStartNs{0};
    bool m_latestStartedWithRefresh{false};
};
