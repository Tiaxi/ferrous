// SPDX-License-Identifier: GPL-3.0-or-later

#include "SpectrogramViewFollow.h"

#include <QMutexLocker>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {

qint64 steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool sameClockState(const PlaybackClockState &a, const PlaybackClockState &b) {
    return a.anchorSeconds == b.anchorSeconds && a.anchorNs == b.anchorNs && a.rate == b.rate
        && a.durationSeconds == b.durationSeconds && a.trackToken == b.trackToken
        && a.epoch == b.epoch && a.scrubbing == b.scrubbing
        && a.markerPlaySerial == b.markerPlaySerial;
}

} // namespace

SpectrogramViewFollow::SpectrogramViewFollow(QObject *parent)
    : QObject(parent) {
    m_anchorTimer.setSingleShot(true);
    connect(&m_anchorTimer, &QTimer::timeout, this, &SpectrogramViewFollow::sendBackendAnchor);
}

SpectrogramViewFollow::Snapshot SpectrogramViewFollow::snapshot() const {
    QMutexLocker lock(&m_mutex);
    Snapshot snapshot;
    snapshot.state = m_state;
    snapshot.anchorSeconds = m_anchorSeconds;
    snapshot.anchorFraction = m_anchorFraction;
    if (m_state.mode == ViewFollow::Mode::Detached && m_panning) {
        snapshot.panPointerSeconds = m_panPointerSeconds;
    }
    const ViewFollow::Reattach reattach = reattachPointLocked();
    snapshot.reattachSeconds = reattach.seconds;
    snapshot.reattachFraction = reattach.fraction;
    return snapshot;
}

ViewFollow::State SpectrogramViewFollow::stateAt(const Snapshot &snapshot, double position) {
    return ViewFollow::advance(
        snapshot.state, position, {snapshot.reattachSeconds, snapshot.reattachFraction});
}

void SpectrogramViewFollow::detach(double anchorSeconds, double fraction, double panPointerSeconds) {
    {
        QMutexLocker lock(&m_mutex);
        if (m_state.mode != ViewFollow::Mode::Detached) {
            m_ownSeekSeconds = std::numeric_limits<double>::quiet_NaN();
            m_reattachArm = ViewFollow::Arm::None;
        }
        m_state = {ViewFollow::Mode::Detached};
        m_anchorSeconds = std::max(0.0, anchorSeconds);
        m_anchorFraction = std::clamp(fraction, 0.0, 1.0);
        m_panPointerSeconds = panPointerSeconds;
    }
    emit changed();
    publish();
}

void SpectrogramViewFollow::setPanning(bool panning) {
    QMutexLocker lock(&m_mutex);
    m_panning = panning;
    if (panning) {
        // Nothing glides back until the user lets go.
        m_reattachArm = ViewFollow::Arm::None;
    } else {
        m_panPointerSeconds = std::numeric_limits<double>::quiet_NaN();
    }
}

void SpectrogramViewFollow::setAutoscrolling(bool autoscrolling) {
    {
        QMutexLocker lock(&m_mutex);
        m_autoscrolling = autoscrolling;
        if (autoscrolling) {
            // Nothing glides back until autoscroll stops.
            m_reattachArm = ViewFollow::Arm::None;
        }
    }
    publishAutoscrolling();
}

bool SpectrogramViewFollow::autoscrolling() const {
    QMutexLocker lock(&m_mutex);
    return m_autoscrolling;
}

void SpectrogramViewFollow::setGeometry(double spanSeconds, ViewFollow::Edge edge,
    double endSeconds, bool wholeTrack, double position) {
    {
        QMutexLocker lock(&m_mutex);
        if (!wholeTrack && spanSeconds == m_spanSeconds && endSeconds == m_endSeconds
            && edge.columns == m_edge.columns && edge.shownColumns == m_edge.shownColumns) {
            return;
        }
        // Playback can cross a parked view. Zoom around the playhead
        // where it is now, even if it has moved away from the marker.
        if (m_state.mode == ViewFollow::Mode::Parked && m_spanSeconds > 0.0 && spanSeconds != m_spanSeconds) {
            m_anchorFraction = (position - detachedLeftLocked()) / m_spanSeconds;
            m_anchorSeconds = position;
        }
        m_spanSeconds = spanSeconds;
        m_edge = edge;
        m_endSeconds = endSeconds;
        if (m_state.mode == ViewFollow::Mode::Playhead) {
            return;
        }
        if (wholeTrack) {
            // A view of the whole track has nothing to follow.
            reattachLocked();
        } else {
            // Armed for where the new width puts the playhead.
            armLocked(position);
        }
    }
    emit changed();
    publish();
}

void SpectrogramViewFollow::arm(double position) {
    {
        QMutexLocker lock(&m_mutex);
        armLocked(position);
    }
    emit changed();
    publish();
}

void SpectrogramViewFollow::armLocked(double position) {
    // A view the user still drags, or autoscrolls, stays where it is put.
    if (m_state.mode != ViewFollow::Mode::Detached || heldLocked()) {
        return;
    }
    // Left of the re-attach point, the view glides back there; past it but
    // in the view, at the view's edge; past the view, it stays where it
    // was put.
    m_reattachArm = m_spanSeconds > 0.0
        ? ViewFollow::armFor(position, shownLeftLocked(), m_spanSeconds, m_edge)
        : ViewFollow::Arm::None;
}

void SpectrogramViewFollow::settle(double position) {
    {
        QMutexLocker lock(&m_mutex);
        if (m_state.mode == ViewFollow::Mode::Playhead) {
            return;
        }
        const ViewFollow::State next = ViewFollow::advance(m_state, position, reattachPointLocked());
        if (next.mode == m_state.mode) {
            return;
        }
        if (next.mode == ViewFollow::Mode::Playhead) {
            reattachLocked();
        } else {
            m_state = next;
            m_ownSeekSeconds = std::numeric_limits<double>::quiet_NaN();
        }
    }
    emit changed();
    publish();
}

void SpectrogramViewFollow::noteOwnSeek(double seconds) {
    QMutexLocker lock(&m_mutex);
    if (m_state.mode == ViewFollow::Mode::Detached) {
        m_ownSeekSeconds = seconds;
        m_ownSeekLanded = false;
    }
}

void SpectrogramViewFollow::clockChanged(const PlaybackClockState &next, qint64 nowNs,
                                         std::pair<double, double> drawnRange) {
    bool placementChanged = false;
    bool sameTrack = false;
    {
        QMutexLocker lock(&m_mutex);
        if (m_clockKnown && sameClockState(next, m_clockState)) {
            // Another lane told it already.
            return;
        }
        const PlaybackClockState previous = m_clockState;
        const bool known = m_clockKnown;
        m_clockState = next;
        m_clockKnown = true;
        if (!known) return;
        const bool trackChanged = next.trackToken != previous.trackToken;
        const bool explicitSeek = next.epoch != previous.epoch || trackChanged;
        const bool markerPlay = next.startsMarkerPlayAfter(previous);
        if (markerPlay || (previous.scrubbing && !next.scrubbing && !next.advancing() && !explicitSeek)) {
            reattachLocked();
            m_state = markerPlay
                ? ViewFollow::playMarker(next.markerSeconds, drawnRange.first, drawnRange.second,
                                         next.durationSeconds, next.advancing())
                : ViewFollow::parkScrub(next.positionAt(nowNs), drawnRange.first, drawnRange.second);
            // Keep the playhead at the same place in the width as zoom
            // changes. Holding the old left edge would zoom it out of view.
            m_anchorSeconds = m_state.glideFrom;
            m_anchorFraction = m_state.glideFromFraction;
            placementChanged = true;
        } else if (m_state.mode == ViewFollow::Mode::Parked && next.scrubbing) {
            // A new press can be close enough to leave the clock epoch
            // unchanged. The decoder follows the scrub again immediately.
            reattachLocked();
            placementChanged = true;
        } else if (m_state.mode == ViewFollow::Mode::Parked && next.advancing()
                   && (!explicitSeek || (!trackChanged && next.markerPlaySerial != 0))) {
            // Only a start in a margin glides immediately. Zoom may have
            // clamped the parked view to a track boundary since the cue.
            if (!previous.advancing()) {
                const double start = detachedLeftLocked();
                m_state = ViewFollow::playMarker(previous.positionAt(nowNs), start,
                                                 start + m_spanSeconds, m_endSeconds, true);
            }
            // Commit a crossing even if playback pauses before the next
            // frame can settle the view and release the decode anchor.
            m_state = ViewFollow::advance(m_state, next.positionAt(nowNs), reattachPointLocked());
            placementChanged = m_state.mode != ViewFollow::Mode::Parked;
        } else if (m_state.mode == ViewFollow::Mode::Playhead) {
            return;
        } else {
            const double previousPosition = previous.positionAt(nowNs);
            const double position = next.positionAt(nowNs);
            const auto near = [this](double seconds) {
                return std::abs(seconds - m_ownSeekSeconds) <= ViewFollow::kOwnSeekToleranceSeconds;
            };
            const bool ownSeek = !std::isnan(m_ownSeekSeconds) && near(position)
                && (!explicitSeek || !m_ownSeekLanded || near(previousPosition));
            if (explicitSeek) {
                // The plot's own seek, as it lands and as the engine confirms
                // it, keeps a detached view where it is. Any other jump, such
                // as a seek from the seek bar, the keyboard or MPRIS, a stop or
                // a track change, including a gapless successor and Repeat-One,
                // brings it back to the playhead.
                if (ownSeek && !trackChanged && m_state.mode == ViewFollow::Mode::Detached) {
                    m_ownSeekLanded = true;
                    armLocked(position);
                } else {
                    reattachLocked();
                    sameTrack = !trackChanged;
                }
                placementChanged = true;
            } else if (!ownSeek) {
                // Playback has moved on from it: a later seek there is another's.
                m_ownSeekSeconds = std::numeric_limits<double>::quiet_NaN();
            }
        }
    }
    if (placementChanged) {
        emit changed();
    }
    publish(sameTrack);
}

void SpectrogramViewFollow::reattach() {
    {
        QMutexLocker lock(&m_mutex);
        if (m_state.mode == ViewFollow::Mode::Playhead) {
            return;
        }
        reattachLocked();
    }
    emit changed();
    publish(true);
}

void SpectrogramViewFollow::reattachLocked() {
    m_state = {};
    m_reattachArm = ViewFollow::Arm::None;
    // A press still holds the view, which its drag may move again: only
    // the lane it is on lets go of it (setPanning).
    m_panPointerSeconds = std::numeric_limits<double>::quiet_NaN();
    m_autoscrolling = false;
    m_ownSeekSeconds = std::numeric_limits<double>::quiet_NaN();
}

double SpectrogramViewFollow::detachedLeftLocked() const {
    const double left = m_anchorSeconds - m_anchorFraction * m_spanSeconds;
    const double lastLeft = m_endSeconds > 0.0
        ? std::max(0.0, m_endSeconds - m_spanSeconds)
        : std::numeric_limits<double>::infinity();
    return std::clamp(left, 0.0, lastLeft);
}

ViewFollow::Reattach SpectrogramViewFollow::reattachPointLocked() const {
    if (!ViewFollow::stationary(m_state.mode) || heldLocked() || !playingLocked() || m_spanSeconds <= 0.0) {
        return {};
    }
    if (m_state.mode == ViewFollow::Mode::Parked) {
        return ViewFollow::reattachPoint(detachedLeftLocked(), m_spanSeconds);
    }
    return ViewFollow::reattachOf(m_reattachArm, shownLeftLocked(), m_spanSeconds, m_edge);
}

double SpectrogramViewFollow::shownLeftLocked() const {
    // The lanes draw the view from a whole column, rounded from its anchor
    // (SpectrogramItem::followedDisplayRange), and stop drawing the playhead
    // at the edge from there.
    const double left = detachedLeftLocked();
    if (m_edge.columns <= 0.0 || m_spanSeconds <= 0.0) {
        return left;
    }
    const double column = m_spanSeconds / m_edge.columns;
    return std::round(left / column) * column;
}

void SpectrogramViewFollow::publish(bool sameTrack) {
    bool detached = false;
    {
        QMutexLocker lock(&m_mutex);
        detached = m_state.mode == ViewFollow::Mode::Detached;
    }
    if (detached != m_detached) {
        m_detached = detached;
        if (!detached) {
            emit followingAgain(sameTrack);
        }
        emit detachedChanged();
    }
    // After detached: following again ends autoscroll, and the view is
    // never told to be moved without it meanwhile.
    publishAutoscrolling();
    sendBackendAnchor();
}

void SpectrogramViewFollow::publishAutoscrolling() {
    const bool running = autoscrolling();
    if (running != m_autoscrollingShown) {
        m_autoscrollingShown = running;
        emit autoscrollingChanged();
    }
}

void SpectrogramViewFollow::sendBackendAnchor() {
    quint64 token = 0;
    double center = std::numeric_limits<double>::quiet_NaN();
    {
        QMutexLocker lock(&m_mutex);
        token = m_clockState.trackToken;
        // An off-center parked playhead can leave part of the view
        // outside a decode window centered on the playhead.
        if (ViewFollow::stationary(m_state.mode) && m_spanSeconds > 0.0) {
            center = detachedLeftLocked() + 0.5 * m_spanSeconds;
        }
    }
    const bool follows = std::isnan(center);
    if (follows && std::isnan(m_sentCenter)) {
        // The analysis follows the playhead of whichever track it decodes.
        m_anchorTimer.stop();
        return;
    }
    if (!follows && token == m_sentToken && center == m_sentCenter) {
        return;
    }
    const qint64 nowMs = steadyMs();
    const qint64 sinceMs = nowMs - m_sentAtMs;
    if (!follows && token == m_sentToken && !std::isnan(m_sentCenter)
        && sinceMs < kBackendAnchorIntervalMs) {
        // A drag: the latest anchor goes once the interval is over.
        if (!m_anchorTimer.isActive()) {
            m_anchorTimer.start(static_cast<int>(kBackendAnchorIntervalMs - sinceMs));
        }
        return;
    }
    m_anchorTimer.stop();
    m_sentToken = token;
    m_sentCenter = center;
    m_sentAtMs = nowMs;
    emit backendAnchorChanged(token, center);
}
