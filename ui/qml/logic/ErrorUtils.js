.pragma library
.import FerrousUi 1.0 as FerrousUi

// The categories and severities of the errors the UI shows. The values
// mirror ErrorCategory and ErrorSeverity in ui/src/BinaryBridgeCodec.h and
// src/frontend_bridge/errors.rs.
const CategorySystem = 0
const CategoryPlayback = 1
const CategoryLibrary = 2
const CategoryAnalysis = 3
const CategoryTags = 4
const CategoryLastFm = 5
const CategorySettings = 6

const SeverityWarning = 0
const SeverityError = 1

function categoryLabel(category) {
    const i18n = FerrousUi.I18n
    switch (category) {
    case CategoryPlayback:
        return i18n.i18nc("@title error category", "Playback")
    case CategoryLibrary:
        return i18n.i18nc("@title error category", "Library")
    case CategoryAnalysis:
        return i18n.i18nc("@title error category", "Waveform and spectrogram")
    case CategoryTags:
        return i18n.i18nc("@title error category", "Tags")
    case CategoryLastFm:
        return i18n.i18nc("@title error category", "Last.fm")
    case CategorySettings:
        return i18n.i18nc("@title error category", "Settings and saving")
    default:
        return i18n.i18nc("@title error category", "System")
    }
}

function countSuffix(count) {
    return count > 1
        ? FerrousUi.I18n.i18nc("@info how often an error was reported", " (×%1)", count)
        : ""
}

// Why the file `subject` is marked unreadable on its rows, from a playback
// error about it: the file and why it failed, the system's text of the
// error, as of now, without what playback did then ("playback stopped"),
// which is stale once another track plays; Recent Issues keeps that. An
// error with no system text gives its message.
function unreadableReason(subject, message, detail) {
    const why = String(detail || "").trim()
    if (why.length === 0) {
        return String(message || "")
    }
    return FerrousUi.I18n.i18nc("@info:tooltip why a track could not be played; file name, system's reason",
        "Couldn't play \u201c%1\u201d (%2).", String(subject || "").split("/").pop(), why)
}

// The heading and message of an entry, for one line of text.
function describe(entry) {
    if (!entry) {
        return ""
    }
    return FerrousUi.I18n.i18nc("@info error category, message, repeat count", "%1: %2%3",
        categoryLabel(entry.category), entry.message, countSuffix(entry.count))
}

function timeText(ms) {
    return Qt.formatTime(new Date(ms), "hh:mm:ss")
}

// Where a message's first sentence ends, when it has more than one and the
// first is short enough for a title: the index of its full stop, or -1.
function firstSentenceEnd(text) {
    const maximumTitleLength = 90
    for (let i = 1; i < Math.min(text.length - 2, maximumTitleLength); ++i) {
        const mark = text.charAt(i)
        if (mark !== "." && mark !== "!" && mark !== "?") {
            continue
        }
        if (text.charAt(i + 1) !== " ") {
            continue
        }
        // A sentence starts with anything but a lower-case letter.
        const next = text.charAt(i + 2)
        if (next === next.toUpperCase() || next !== next.toLowerCase()) {
            return i
        }
    }
    return -1
}

// The title of an entry in Recent Issues, which names the problem: the
// first sentence of a message of several ("04 - Static.flac ends early"),
// or else the whole message; with how often it was reported. Its category
// is a label of its own, above it.
function issueTitle(entry) {
    if (!entry) {
        return ""
    }
    const text = String(entry.message || "")
    const end = firstSentenceEnd(text)
    const title = end < 0
        ? text
        : text.slice(0, text.charAt(end) === "." ? end : end + 1)
    return title + countSuffix(entry.count)
}

// The rest of the message, under the title, if it has more than one
// sentence.
function issueDescription(entry) {
    if (!entry) {
        return ""
    }
    const text = String(entry.message || "")
    const end = firstSentenceEnd(text)
    return end < 0 ? "" : text.slice(end + 2)
}

// The time of an entry, "23:41", with its date when it is not today's.
function issueTimeText(ms, nowMs) {
    const date = new Date(ms)
    const now = new Date(nowMs === undefined ? Date.now() : nowMs)
    const time = Qt.formatTime(date, "hh:mm")
    return date.toDateString() === now.toDateString()
        ? time
        : FerrousUi.I18n.i18nc("@info date, time", "%1 %2",
            Qt.formatDate(date, Qt.locale().dateFormat(1 /* Locale.ShortFormat */)), time)
}

// The glyph of an entry, one per severity wherever an issue shows: an
// error's ring with a cross, in the negative colour; a warning's triangle,
// quiet, in the secondary colour; Last.fm's waiting scrobbles, a warning,
// the Last.fm slot's offline glyph in that colour. Shape and colour both
// say which (the triangle in two colours told them apart by colour alone).
const GlyphError = 0
const GlyphWarning = 1
const GlyphOffline = 2

function issueGlyph(category, severity) {
    if (severity === SeverityError) {
        return GlyphError
    }
    return category === CategoryLastFm ? GlyphOffline : GlyphWarning
}

// The asset of a glyph, in ui/qml/assets.
function glyphAsset(glyph) {
    return glyph === GlyphError ? "status-error.svg"
        : glyph === GlyphOffline ? "status-offline.svg"
        : "status-warning.svg"
}

// The colour of a glyph from `palette` (a UiPalette): an error's the
// negative colour; a warning's the text colour, wherever it shows, the
// status bar's issues button, Recent Issues and the seek bar's mark alike
// (Recent Issues drew it in Breeze's neutral orange while the button drew
// it in the text colour, one issue in two colours; orange in the status bar
// would read as amber, the colour of what plays now, and raise an alarm the
// plate already gives new issues quietly); the others the secondary one.
function glyphColor(glyph, palette) {
    return glyph === GlyphError ? palette.negative
        : glyph === GlyphWarning ? palette.text
        : palette.textSecondary
}

// A file that ends early: a playback warning, as the bridge records it
// (file_ends_early in src/frontend_bridge/events.rs, passed on unchanged by
// BridgeClient), so the seek bar's mark at the cut is the warning's glyph
// in its colour, as the issue is in the status bar and Recent Issues.
const EndsEarlyGlyph = issueGlyph(CategoryPlayback, SeverityWarning)
