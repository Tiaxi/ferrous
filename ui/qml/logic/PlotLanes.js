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
// 1 shown and 0 hidden, as one gesture: the title strip's band, its
// buttons and the lanes' heads, the first lane's label in its head under
// the strip among them, fade on the level itself (the label stayed whole
// while Mute and Solo faded, its own plate's edge coming in behind it, and
// the strip's track text had gone while its band and buttons were still
// two-thirds there). The track text and the first lane's label at rest
// share the top left corner and take it in turn: the text fades with the
// band, reaching nothing as the level reaches LABEL_RESTS, and from there
// the label fades in at rest, so the two never show at once (both fading
// over the level, the chip came in under the title's first letters), and
// the head and the label at rest are never both more than a quarter
// shown. The level suits both the 250 ms hide, which eases in and out,
// and the 100 ms show, which eases out.
var LABEL_RESTS = 0.3

// How much of the strip's track text shows besides the strip's own level:
// so much that the two together fall in a line from 1 to none at
// LABEL_RESTS.
function stripTextLevel(level) {
    if (level <= LABEL_RESTS) {
        return 0
    }
    return Math.min(1, (level - LABEL_RESTS) / ((1 - LABEL_RESTS) * level))
}

// How much of the first lane's label shows in its head, under the strip.
function labelUnderStripLevel(level) {
    return Math.max(0, Math.min(1, level))
}

// How much of it shows in its place at rest.
function labelAtRestLevel(level) {
    return Math.max(0, Math.min(1, 1 - level / LABEL_RESTS))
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
