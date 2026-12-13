// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QMutex>
#include <QObject>
#include <QTimer>

#include <limits>
#include <utility>

#include "PlaybackClock.h"
#include "ViewFollow.h"

// Where a centered spectrogram's view is, shared by the lanes of a plot, which
// each draw one channel of the same view: following the playhead, where a
// middle-drag on any of them moved it, or gliding back to the playhead from
// there (see ViewFollow, which the waveform editor shares).
//
// The lanes drive it: each tells it of the playback clock's changes, of the
// view's width and the track's length, and of the playhead as frames show
// it; it takes each change once, whichever lane tells it first. It works out
// where a detached view starts the glide back, and tells the analysis, through
// backendAnchorChanged, where the view is centred, so that sessions decode the
// view rather than the playhead's.
//
// Its methods are for the GUI thread, except snapshot(), which any thread may
// call; it calls nothing of its lanes, and tells them of a change with a
// queued signal.
class SpectrogramViewFollow : public QObject {
    Q_OBJECT
    // Whether the view stays where a middle-drag or autoscroll moved it
    // rather than following the playhead. It glides back once the playhead,
    // moving through it, reaches the point it was armed with as the user let
    // go of it (see ViewFollow::Arm), and follows at once on
    // followPlayhead(), a seek other than the plot's own, a track change, or
    // a reset of the zoom. A view gliding back is not detached.
    Q_PROPERTY(bool detached READ detached NOTIFY detachedChanged)
    // Whether autoscroll runs. As one change is announced, this is never
    // false while detached is true for a view that autoscroll moves: it is
    // told as autoscroll starts before the view detaches, and as it stops
    // after the view follows again.
    Q_PROPERTY(bool autoscrolling READ autoscrollingShown NOTIFY autoscrollingChanged)

public:
    // How long the analysis waits at least between the anchors of a view
    // that moves, as a drag moves it: the last of them always reaches it.
    static constexpr int kBackendAnchorIntervalMs = 50;

    struct Snapshot {
        ViewFollow::State state;
        // Detached or parked: the time held at anchorFraction of the width.
        double anchorSeconds{0.0};
        double anchorFraction{0.5};
        // Where the playhead starts the glide back, or infinity for none,
        // and where in the view's width it is then.
        double reattachSeconds{std::numeric_limits<double>::infinity()};
        double reattachFraction{ViewFollow::kReattachViewFraction};
        // While a drag pans the view, the time at the pointer, from the
        // pan's continuous, clamped transform; NaN otherwise. The view is
        // placed on whole columns, so the time a lane reads at the pointer
        // from where it draws them wobbles by up to half a column.
        double panPointerSeconds{std::numeric_limits<double>::quiet_NaN()};
    };

    explicit SpectrogramViewFollow(QObject *parent = nullptr);

    bool detached() const { return m_detached; }
    bool autoscrollingShown() const { return m_autoscrollingShown; }
    Snapshot snapshot() const;
    // How a view of `snapshot` is placed with the playhead at `position`.
    static ViewFollow::State stateAt(const Snapshot &snapshot, double position);

    // The view stays where it is, with `anchorSeconds` at `fraction` of its
    // width: a pan or a zoom about the pointer. A view newly detached forgets
    // the plot's own seek, and glides back only once a pan has ended. A pan
    // tells the time at the pointer, `panPointerSeconds` (see Snapshot).
    void detach(double anchorSeconds, double fraction,
                double panPointerSeconds = std::numeric_limits<double>::quiet_NaN());
    // Whether a middle press holds the view, for the drag that pans it:
    // until it is let go, nothing glides back, so that the view never moves
    // under the user's hand. A view brought back to the playhead meanwhile
    // stays held.
    void setPanning(bool panning);
    // Whether autoscroll moves the view: until it stops, nothing glides
    // back. A view brought back to the playhead is not autoscrolled, and
    // the lane that autoscrolls it stops as it is told of that change.
    void setAutoscrolling(bool autoscrolling);
    bool autoscrolling() const;
    // The view `spanSeconds` wide at the zoom asked for, with its `edge`, of
    // a track `endSeconds` long, or showing the whole track, with the
    // playhead at `position`. A detached view of the whole track follows the
    // playhead; one whose width changed is armed again for the playhead
    // where it is in it now.
    void setGeometry(double spanSeconds, ViewFollow::Edge edge, double endSeconds,
                     bool wholeTrack, double position);
    // How a detached view glides back, from where the playhead is in it
    // now, at `position`: see ViewFollow::Arm.
    void arm(double position);
    // Takes a glide begun or ended with the playhead at `position`.
    void settle(double position);
    // The plot asked to seek to `seconds`: a detached view stays while that
    // seek lands.
    void noteOwnSeek(double seconds);
    // The clock moved to `next`, `nowNs` on its clock: a seek other than the
    // plot's own, a stop or a track change follows the playhead again. Each
    // lane tells it; it takes a state once. On scrub release it keeps
    // the last frame's drawnRange until playback advances again.
    void clockChanged(const PlaybackClockState &next, qint64 nowNs,
                      std::pair<double, double> drawnRange = {});
    // The view follows the playhead again, at once.
    void reattach();
    Q_INVOKABLE void followPlayhead() { reattach(); }

signals:
    // A detached view follows the playhead again: told before
    // detachedChanged, so that the lanes publish where their view is now
    // first, as the waveform does. `sameTrack` for a view brought back in
    // the track it was moved in, by Follow Playhead, a reset of the zoom or
    // a seek; not for a track change, a gapless successor or Repeat-One,
    // nor for a view that playback reached.
    void followingAgain(bool sameTrack);
    void detachedChanged();
    void autoscrollingChanged();
    // Where the view is placed changed; queued to the lanes.
    void changed();
    // Where the analysis decodes the view of the track of `trackToken`:
    // around `centerSeconds`, or around the playhead for NaN.
    void backendAnchorChanged(quint64 trackToken, double centerSeconds);

private:
    // Tells what changed; `sameTrack` as for followingAgain.
    void publish(bool sameTrack = false);
    void publishAutoscrolling();
    void sendBackendAnchor();
    ViewFollow::Reattach reattachPointLocked() const;
    // Whether the user holds the view where it is, dragging it or
    // autoscrolling it: nothing glides back meanwhile.
    bool heldLocked() const { return m_panning || m_autoscrolling; }
    // Whether playback goes on: paused, or held at a seek, nothing starts
    // to glide back, wherever a sample puts the playhead.
    bool playingLocked() const { return m_clockKnown && m_clockState.advancing(); }
    double detachedLeftLocked() const;
    // Where the lanes draw a detached view from: on a whole column.
    double shownLeftLocked() const;
    void reattachLocked();
    void armLocked(double position);

    mutable QMutex m_mutex;
    ViewFollow::State m_state;
    double m_anchorSeconds{0.0};
    double m_anchorFraction{0.5};
    double m_panPointerSeconds{std::numeric_limits<double>::quiet_NaN()};
    ViewFollow::Arm m_reattachArm{ViewFollow::Arm::None};
    bool m_panning{false};
    bool m_autoscrolling{false};
    double m_spanSeconds{0.0};
    ViewFollow::Edge m_edge;
    double m_endSeconds{0.0};
    // The time the plot last asked to seek to while detached, or NaN. Once a
    // jump has landed there, a later jump is the same seek only from there,
    // as the engine confirms it.
    double m_ownSeekSeconds{std::numeric_limits<double>::quiet_NaN()};
    bool m_ownSeekLanded{false};
    PlaybackClockState m_clockState;
    bool m_clockKnown{false};

    // GUI thread: what detached, autoscrolling and the analysis were last
    // told.
    bool m_detached{false};
    bool m_autoscrollingShown{false};
    quint64 m_sentToken{0};
    double m_sentCenter{std::numeric_limits<double>::quiet_NaN()};
    qint64 m_sentAtMs{0};
    QTimer m_anchorTimer;
};
