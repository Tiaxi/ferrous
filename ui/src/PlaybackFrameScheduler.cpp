// SPDX-License-Identifier: GPL-3.0-or-later

#include "PlaybackFrameScheduler.h"

#include "PlaybackClock.h"

#include <QVector>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {

// A frame that starts further than this part of a refresh from the grid
// the frames before it kept to started late, the GUI thread being busy.
constexpr qint64 kGridSlackParts = 16;

// The grid is taken as gone once no frame has started on it for this long,
// as the refresh rate the display reports may differ from its own a little,
// or the window moved to another display.
constexpr qint64 kGridStaleNs = 1'000'000'000;

qint64 roundUpToMillisecond(qint64 ns) {
    return (ns / 1'000'000 + (ns % 1'000'000 > 0 ? 1 : 0)) * 1'000'000;
}

} // namespace

PlaybackFrameScheduler::PlaybackFrameScheduler(QObject *parent)
    : QObject(parent),
      m_nowNs(monotonicNowNs) {
    m_timer.setSingleShot(true);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QChronoTimer::timeout, this, &PlaybackFrameScheduler::fire);
}

PlaybackFrameScheduler *PlaybackFrameScheduler::of(QObject *owner) {
    auto *scheduler = owner->findChild<PlaybackFrameScheduler *>(
        QString(), Qt::FindDirectChildrenOnly);
    return scheduler != nullptr ? scheduler : new PlaybackFrameScheduler(owner);
}

qint64 PlaybackFrameScheduler::refreshIntervalNs(double refreshRateHz) {
    return std::isfinite(refreshRateHz) && refreshRateHz > 0.0
        ? std::llround(1e9 / refreshRateHz) : 0;
}

void PlaybackFrameScheduler::frameStarted(qint64 startNs, qint64 refreshNs, bool withRefresh) {
    // Each item of the window tells of its frames, reading the clock apart
    // by the work the items before it do: the same frame started with a
    // refresh if any of them asked for it so. A frame the window starts at
    // once less than half a refresh after another leaves the next callback
    // where it was.
    if (startNs >= m_latestStartNs + refreshNs / 2) {
        m_latestStartNs = startNs;
        m_latestStartedWithRefresh = withRefresh;
    } else if (startNs >= m_latestStartNs - refreshNs / 2) {
        m_latestStartedWithRefresh = m_latestStartedWithRefresh || withRefresh;
    }
    if (refreshNs <= 0 || !withRefresh) return;
    if (gridKnown(startNs, refreshNs)) {
        // A frame the GUI thread started late, being busy, or one the
        // window started at once, is off the grid the frames before it kept
        // to.
        const qint64 offset = (startNs - m_gridNs) % refreshNs;
        const qint64 slack = refreshNs / kGridSlackParts;
        const qint64 phase = offset < 0 ? offset + refreshNs : offset;
        if (phase > slack && phase < refreshNs - slack) return;
        // The GUI thread starts a frame only after its callback, a little
        // later at times: the grid follows the frames that start earliest,
        // and later ones only by as little as the display's refresh may
        // differ from the one it reports.
        if (phase > slack / 4 && phase <= slack) {
            m_gridSeenNs = startNs;
            return;
        }
    }
    m_gridNs = startNs;
    m_gridSeenNs = startNs;
    m_gridRefreshNs = refreshNs;
}

void PlaybackFrameScheduler::forgetGrid() {
    m_gridNs = 0;
    m_gridSeenNs = 0;
    m_gridRefreshNs = 0;
}

bool PlaybackFrameScheduler::gridKnown(qint64 nowNs, qint64 refreshNs) const {
    return m_gridNs > 0 && refreshNs > 0 && m_gridRefreshNs == refreshNs
        && nowNs - m_gridSeenNs <= kGridStaleNs;
}

qint64 PlaybackFrameScheduler::gridPointAtOrAfter(qint64 ns) const {
    const qint64 since = ns - m_gridNs;
    if (since <= 0) return m_gridNs + (since / m_gridRefreshNs) * m_gridRefreshNs;
    return m_gridNs + ((since + m_gridRefreshNs - 1) / m_gridRefreshNs) * m_gridRefreshNs;
}

qint64 PlaybackFrameScheduler::framesUntilShown(
    qint64 dueNs, qint64 nowNs, qint64 refreshNs, bool keepsRefreshes) const {
    if (refreshNs <= 0) return 0;
    // The frame callback the window now waits for comes with the next
    // refresh: a refresh after the latest frame started with one, or, in
    // a view whose frames the timer wakes, with the next refresh after one
    // the window started at once; within a refresh from now in any case.
    // The items draw a frame at its start. Taken as that late, a frame due
    // a little after the next frame starts is asked for with it, and shown
    // with the one after it, which that frame's swap asks for: never later
    // than due, as a grid a little off could make it, which is why a frame
    // the window started at once counts the GUI thread's slack in starting
    // it.
    const bool latestRecent = m_latestStartNs > nowNs - refreshNs && m_latestStartNs <= nowNs;
    qint64 nextFrameNs = nowNs + refreshNs;
    if (latestRecent && !keepsRefreshes && !m_latestStartedWithRefresh
        && gridKnown(nowNs, refreshNs)) {
        // The refresh it started with or after: the last grid point at its
        // start, but for the slack.
        const qint64 slack = refreshNs / kGridSlackParts;
        const qint64 refreshOfLatest = gridPointAtOrAfter(m_latestStartNs + slack + 1) - refreshNs;
        nextFrameNs = std::min(nextFrameNs, refreshOfLatest + refreshNs + slack);
    } else if (latestRecent) {
        nextFrameNs = m_latestStartNs + refreshNs;
    }
    if (dueNs <= nextFrameNs) return 1;
    return 1 + (dueNs - nextFrameNs + refreshNs - 1) / refreshNs;
}

qint64 PlaybackFrameScheduler::wakeNs(qint64 dueNs, qint64 nowNs, qint64 refreshNs) const {
    if (!gridKnown(nowNs, refreshNs)) return roundUpToMillisecond(dueNs);
    // With the refresh whose frame shows it, or as soon after it as the
    // event loop wakes: a frame the window then starts at once is shown
    // with the frames that start with that refresh's callback.
    return gridPointAtOrAfter(dueNs);
}

void PlaybackFrameScheduler::schedule(Client *client, qint64 dueNs, qint64 nowNs, qint64 refreshNs) {
    const qint64 wake = wakeNs(dueNs, nowNs, refreshNs);
    const auto it = m_wakeNs.constFind(client);
    if (it != m_wakeNs.cend() && it.value() == wake && m_timer.isActive()) {
        return;
    }
    m_wakeNs.insert(client, wake);
    arm(nowNs);
}

void PlaybackFrameScheduler::cancel(const Client *client) {
    if (m_wakeNs.remove(const_cast<Client *>(client)) == 0) {
        return;
    }
    if (m_wakeNs.isEmpty()) {
        m_timer.stop();
    }
}

qint64 PlaybackFrameScheduler::dueNs(const Client *client) const {
    return m_wakeNs.value(const_cast<Client *>(client), -1);
}

void PlaybackFrameScheduler::arm(qint64 nowNs) {
    if (m_wakeNs.isEmpty()) {
        m_timer.stop();
        return;
    }
    const qint64 first = *std::min_element(m_wakeNs.cbegin(), m_wakeNs.cend());
    if (m_timer.isActive() && m_armedNs == first) {
        return;
    }
    m_armedNs = first;
    // An hour at most, as for a frame of a clock that hardly moves.
    m_timer.setInterval(std::chrono::nanoseconds(
        std::clamp<qint64>(first - nowNs, 0, 3'600'000'000'000)));
    m_timer.start();
}

void PlaybackFrameScheduler::fire() {
    // The timer fires at the time it was armed for or after it, as late as
    // the event loop lets it: every frame woken by then is asked for now,
    // in the same frame of the window.
    const qint64 nowNs = std::max(m_nowNs(), m_armedNs);
    QVector<Client *> due;
    for (auto it = m_wakeNs.begin(); it != m_wakeNs.end();) {
        if (it.value() <= nowNs) {
            due.push_back(it.key());
            it = m_wakeNs.erase(it);
        } else {
            ++it;
        }
    }
    arm(nowNs);
    for (Client *client : due) {
        client->requestPlaybackFrame();
    }
}
