// SPDX-License-Identifier: GPL-3.0-or-later
.pragma library

// The lanes of a visualization `height` pixels tall: `count` lanes with a
// 1 px seam between them, on the rows at k * height / count, as the
// waveform draws its seams and LevelMeterItem::laneRows lays out its
// columns. Each lane starts on the row after its seam.
function top(index, count, height) {
    const lanes = Math.max(1, count)
    return index > 0 ? Math.round(index * height / lanes) + 1 : 0
}

function bottom(index, count, height) {
    const lanes = Math.max(1, count)
    return index + 1 < lanes ? Math.round((index + 1) * height / lanes) : height
}

function laneHeight(index, count, height) {
    return Math.max(0, bottom(index, count, height) - top(index, count, height))
}

// Over the whole screen, the viewer's controls hide and show on one level,
// 1 shown and 0 hidden, and each thing on it fades as one: the title
// strip's band, its text and its buttons together (its text went with a
// third of the level left, and its glyphs stood bare over the plot for
// some 70 ms after it), and every lane head's Mute and Solo on the same
// curve, the first lane's among them (fading over the whole level, they
// stayed some 120 ms after the other lanes'). The strip and the first
// lane's label at rest share the top left corner and take it in turn: the
// strip fades out as the level falls to LABEL_RESTS, and from there the
// label, which stays whole in its head under the strip as the other
// lanes' labels do, cross-fades into its place at rest, done at
// LABEL_SETTLED, about 50 ms of the hide. It never travels, and the two
// places share it, so one of them always shows at least half of it (both
// under half for some 67 ms, it read as lost; the strip's text and the
// label at rest together, the label came in under the title's first
// letters). The level suits both the 250 ms hide, which eases in and out,
// and the 100 ms show, which eases out.
var LABEL_RESTS = 0.3
var LABEL_SETTLED = 0.07

function clamped(value) {
    return Math.max(0, Math.min(1, value))
}

// How much of the title strip shows, its band, text and buttons as one.
function stripLevel(level) {
    return clamped((level - LABEL_RESTS) / (1 - LABEL_RESTS))
}

// How much of the first lane's label shows in its head, under the strip.
function labelUnderStripLevel(level) {
    return clamped((level - LABEL_SETTLED) / (LABEL_RESTS - LABEL_SETTLED))
}

// How much of it shows in its place at rest: the rest of it.
function labelAtRestLevel(level) {
    return 1 - labelUnderStripLevel(level)
}

// The lane at `y`, or -1 off the lanes.
function laneAt(y, count, height) {
    for (let index = 0; index < Math.max(1, count); ++index) {
        if (y >= top(index, count, height) && y < bottom(index, count, height)) {
            return index
        }
    }
    return -1
}
