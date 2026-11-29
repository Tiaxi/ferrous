// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <limits>

// How a zoomed plot's view is placed against the playhead: it follows the
// playhead, stays where a middle-drag moved it, or glides back to the
// playhead from there. The waveform editor and the centered spectrogram
// share this arithmetic; each reckons from its own view where a detached
// view's playhead starts the glide back.
namespace ViewFollow {

enum class Mode { Playhead, Detached, Gliding };

// Where in a detached view's width the playhead, moving through it, starts
// the glide back to following it.
inline constexpr double kReattachViewFraction = 0.85;
// The playback, in seconds of the track, over which the glide brings the
// playhead from where it began to the middle: about 2 s at normal speed.
inline constexpr double kReattachGlideSeconds = 2.0;

struct State {
    Mode mode{Mode::Playhead};
    // Gliding: where the playhead was as the glide began, in the track and
    // in the view's width.
    double glideFrom{0.0};
    double glideFromFraction{kReattachViewFraction};
};

// Which point of a detached view glides it back, as the user lets go of it
// (#798). A playhead left of the re-attach point glides it back there. One
// past that point but still drawn in the view leaves it where it is until
// the playhead reaches the view's edge, where it would leave the view, and
// glides it back from there, its playhead easing from the last column that
// draws it, so that a playhead in sight stays in sight. One past the view
// leaves it where it is.
enum class Arm { None, ReattachPoint, Edge };

// A detached view's edge: `columns` wide, of which the first `shownColumns`
// draw the playhead.
struct Edge {
    double columns{0.0};
    double shownColumns{0.0};

    // Where in the view's width the playhead stops being drawn: the glide
    // from the edge begins there. In a view a few columns wide, never short
    // of the re-attach point, which then glides it back alone.
    double end() const {
        return columns >= 2.0 ? std::clamp(shownColumns, 1.0, columns) / columns
                              : kReattachViewFraction;
    }
    // Where in the view's width the playhead is on the last column that
    // draws it, where the glide from the edge holds it as it begins.
    double last() const {
        return columns >= 2.0 ? end() - 1.0 / columns : kReattachViewFraction;
    }
};

// Where a detached view's playhead starts the glide back: the time, or
// infinity for none, and where in the view's width it is then.
struct Reattach {
    double seconds{std::numeric_limits<double>::infinity()};
    double fraction{kReattachViewFraction};
};

// How a detached view starting at `start`, `span` seconds wide, with its
// `edge`, is armed as the user lets go of it with the playhead at
// `position`.
inline Arm armFor(double position, double start, double span, const Edge &edge) {
    if (position < start + kReattachViewFraction * span) return Arm::ReattachPoint;
    if (position < start + edge.end() * span) return Arm::Edge;
    return Arm::None;
}

// Where the playhead starts the glide back in a view so armed.
inline Reattach reattachOf(Arm arm, double start, double span, const Edge &edge) {
    switch (arm) {
    case Arm::ReattachPoint:
        return {start + kReattachViewFraction * span, kReattachViewFraction};
    case Arm::Edge:
        return {start + edge.end() * span, edge.last()};
    case Arm::None:
        break;
    }
    return {};
}

// Whichever of two points the playhead reaches first.
inline Reattach earlier(Reattach a, Reattach b) {
    return b.seconds < a.seconds ? b : a;
}

// How near the time the plot asked to seek to a jump of the playhead lands
// for it to be that seek, which keeps a detached view.
inline constexpr double kOwnSeekToleranceSeconds = 0.5;

// The glide's ease, from 0 to 1 as `progress` goes from 0 to 1, and its
// slope: smooth at both ends, so that the view takes up the playhead where
// the glide begins at playback's speed and hands it over at the middle at
// the same.
inline double glideEase(double progress) {
    return progress * progress * (3.0 - 2.0 * progress);
}

inline double glideEaseSlope(double progress) {
    return 6.0 * progress * (1.0 - progress);
}

// How far a glide begun with the playhead at `from` has come with the
// playhead at `position`, from 0 to 1.
inline double glideProgress(double position, double from) {
    return std::clamp((position - from) / kReattachGlideSeconds, 0.0, 1.0);
}

// Where in the view's width the playhead is while the view glides back in
// `state`: from where the glide began to the middle, never further right,
// so that it never leaves the view, however deep the zoom.
inline double glidePlayheadFraction(double position, const State &state) {
    return state.glideFromFraction
        + (0.5 - state.glideFromFraction) * glideEase(glideProgress(position, state.glideFrom));
}

// How fast a view `span` seconds wide moves while it glides back in
// `state`, over playback's speed: faster than playback, as the playhead
// moves to the middle, and at playback's at both ends.
inline double glideViewSpeed(double span, double position, const State &state) {
    return 1.0 + (state.glideFromFraction - 0.5) * span
        * glideEaseSlope(glideProgress(position, state.glideFrom)) / kReattachGlideSeconds;
}

// How a view in `state` is placed with the playhead at `position`, purely
// from the playhead: a detached view whose playhead has reached `reattach`
// (infinity for none) glides back from there, and a glide that has taken
// kReattachGlideSeconds of playback follows. The frame that finds the
// playhead there glides, whenever the state takes that in.
inline State advance(State state, double position, Reattach reattach) {
    if (state.mode == Mode::Detached && position >= reattach.seconds) {
        state = {Mode::Gliding, reattach.seconds, reattach.fraction};
    }
    if (state.mode == Mode::Gliding && position >= state.glideFrom + kReattachGlideSeconds) {
        state = {};
    }
    return state;
}

} // namespace ViewFollow
