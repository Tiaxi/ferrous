// SPDX-License-Identifier: GPL-3.0-or-later

// The motion of the main window (#373): the hand-over of amber on a track
// change in the queue and the library tree, the now-playing panel's
// cross-fades, the tree's expand and collapse, and the queue's reorder by
// drag. Each uses Kirigami's durations with an OutCubic curve, is instant
// with Plasma's animations off, and leaves nothing running once it is done.

#include <QAbstractAnimation>
#include <QApplication>
#include <QColor>
#include <QEasingCurve>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QMutex>
#include <QMutexLocker>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QVariantAnimation>
#include <QtEndian>
#include <QtQuickTest/quicktest.h>
#include <QtTest/QtTest>
#include <qqml.h>

#include <Kirigami/Platform/Units>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include "../src/DiagnosticsLogView.h"
#include "../src/GlobalMenu.h"
#include "../src/InputModality.h"
#include "../src/LevelMeterItem.h"
#include "../src/LibraryTreeModel.h"
#include "../src/Localization.h"
#include "../src/QueueRows.h"
#include "../src/SpectrogramItem.h"
#include "../src/StandardKeys.h"
#include "../src/WaveformEditorItem.h"
#include "../src/WaveformItem.h"
#include "../src/WindowPresence.h"
#include "TestColor.h"
#include "TestItems.h"
#include "TestMainWindow.h"
#include "TestMessages.h"
#include "TestMotion.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"
#include "TestShard.h"

namespace {

// The tests' window: 1600 by 1000, with the now-playing panel's wide
// layout, or 1000 by 720, with its narrow one.
MainWindowOptions windowSize(bool narrow = false) {
    MainWindowOptions options;
    options.width = narrow ? 1000 : 1600;
    options.height = narrow ? 720 : 1000;
    options.activate = false;
    return options;
}

QObject *bridgeOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("uiBridge"));
}

QString nowHex(QQuickWindow *window) {
    auto *palette = qvariant_cast<QObject *>(window->property("uiPalette"));
    return hex(palette->property("now").value<QColor>());
}

QString colorOf(const QObject *object) {
    return hex(object->property("color").value<QColor>());
}

QQuickItem *itemAtIndex(QQuickItem *view, int index) {
    QQuickItem *row = nullptr;
    QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
    return row;
}

// The engine's Kirigami.Units, whose durations Plasma's animation speed
// sets: 0 with animations off.
Kirigami::Platform::Units *unitsOf(QQuickWindow *window) {
    QQmlExpression expression(qmlContext(window), window, QStringLiteral("Kirigami.Units"));
    const QVariant value = expression.evaluate();
    return qobject_cast<Kirigami::Platform::Units *>(qvariant_cast<QObject *>(value));
}

// The main window of a test, and what the tests drive and read in it: the
// bridge, the now-playing panel and its fade, and Kirigami's durations.
struct Motion : MainWindowFixture {
    explicit Motion(bool narrow = false)
        : MainWindowFixture(windowSize(narrow)) {
        if (window != nullptr) {
            bridge = bridgeOf(window);
            panel = named(window, "nowPlayingPanel");
            handover = panel != nullptr ? qvariant_cast<QObject *>(panel->property("handoverAnimation")) : nullptr;
            units = unitsOf(window);
        }
    }

    bool loaded() const {
        return window != nullptr && bridge != nullptr && panel != nullptr && handover != nullptr && units != nullptr;
    }
    std::tuple<QQuickWindow *, QObject *, QQuickItem *, QObject *, Kirigami::Platform::Units *> parts() const {
        return {window, bridge, panel, handover, units};
    }

    QObject *bridge = nullptr;
    QQuickItem *panel = nullptr;
    QObject *handover = nullptr;
    Kirigami::Platform::Units *units = nullptr;
};

QEasingCurve::Type easingOf(const QObject *animation) {
    return animation->property("easing").value<QEasingCurve>().type();
}

QObject *animationOf(QObject *owner) {
    return qvariant_cast<QObject *>(owner->property("animation"));
}

// The queue: five tracks of one album.
QVariantList queueRows() {
    QVariantList rows;
    for (int i = 0; i < 5; ++i) {
        rows.push_back(QVariantMap{
            {QStringLiteral("title"), QStringLiteral("Track %1").arg(i)},
            {QStringLiteral("artist"), QStringLiteral("Artist")},
            {QStringLiteral("album"), QStringLiteral("Album")},
            {QStringLiteral("lengthText"), QStringLiteral("1:00")},
            {QStringLiteral("path"), QStringLiteral("/music/%1.flac").arg(i)},
        });
    }
    return rows;
}

QString queuePath(int index) {
    return QStringLiteral("/music/%1.flac").arg(index);
}

// Plays queue row `index`, as the backend says it at once: its index, its
// path and the state. A gapless change sets them while playing.
void playQueueRow(QObject *bridge, int index, const QString &state = QStringLiteral("Playing")) {
    bridge->setProperty("currentTrackPath", queuePath(index));
    bridge->setProperty("playingQueueIndex", index);
    bridge->setProperty("playbackState", state);
}

template <typename T>
void appendLe(QByteArray &out, T value) {
    const T little = qToLittleEndian(value);
    out.append(reinterpret_cast<const char *>(&little), static_cast<int>(sizeof(T)));
}

void appendUtf8(QByteArray &out, const QString &value) {
    const QByteArray utf8 = value.toUtf8();
    appendLe<quint32>(out, static_cast<quint32>(utf8.size()));
    out.append(utf8);
}

const QString kArtistKey = QStringLiteral("artist|Artist A");
const QString kAlbumAKey = QStringLiteral("album|Artist A|Album A");
const QString kAlbumBKey = QStringLiteral("album|Artist A|Album B");
const QString kTrackA1 = QStringLiteral("/music/Artist A/Album A/01.flac");
const QString kTrackA2 = QStringLiteral("/music/Artist A/Album A/02.flac");
const QString kTrackB1 = QStringLiteral("/music/Artist A/Album B/01.flac");

// An artist with two albums: Album A of two tracks, Album B of one, in the
// bridge's tree format. Without `albumATracks`, Album A's tracks are left
// out, as the backend leaves out the children of a row it has not been
// told is expanded.
QByteArray libraryTree(bool albumATracks = true) {
    struct Row {
        quint8 rowType;
        quint16 depth;
        quint32 trackNumber;
        quint32 childCount;
        qint32 year;
        QString title;
        QString key;
        QString path;
        QString trackPath;
    };
    const QList<Row> rows{
        {1, 0, 0, 2, 0, QStringLiteral("Artist A (2)"), kArtistKey, QStringLiteral("/music/Artist A"), {}},
        {2, 1, 0, 2, 2005, QStringLiteral("Album A"), kAlbumAKey, QStringLiteral("/music/Artist A/Album A"), {}},
        {4, 2, 1, 0, 0, QStringLiteral("First"), QStringLiteral("track|") + kTrackA1, kTrackA1, kTrackA1},
        {4, 2, 2, 0, 0, QStringLiteral("Second"), QStringLiteral("track|") + kTrackA2, kTrackA2, kTrackA2},
        {2, 1, 0, 1, 2007, QStringLiteral("Album B"), kAlbumBKey, QStringLiteral("/music/Artist A/Album B"), {}},
        {4, 2, 1, 0, 0, QStringLiteral("Third"), QStringLiteral("track|") + kTrackB1, kTrackB1, kTrackB1},
    };
    QList<Row> sent;
    for (const Row &row : rows) {
        if (albumATracks || !row.trackPath.startsWith(QStringLiteral("/music/Artist A/Album A/"))) {
            sent.push_back(row);
        }
    }
    QByteArray out;
    appendLe<quint32>(out, static_cast<quint32>(sent.size()));
    for (const Row &row : sent) {
        out.append(static_cast<char>(row.rowType));
        appendLe<quint16>(out, row.depth);
        appendLe<qint32>(out, -1);
        appendLe<quint32>(out, row.trackNumber);
        appendLe<quint32>(out, row.childCount);
        appendLe<qint32>(out, row.year);
        appendUtf8(out, row.title);
        appendUtf8(out, row.key);
        appendUtf8(out, QStringLiteral("Artist A"));
        appendUtf8(out, row.path);
        appendUtf8(out, QString());
        appendLe<quint64>(out, 0);
        appendUtf8(out, row.trackPath);
        appendLe<quint32>(out, row.trackPath.isEmpty() ? 0 : 1);
        if (!row.trackPath.isEmpty()) {
            appendUtf8(out, row.trackPath);
        }
    }
    return out;
}

void showTree(LibraryTreeModel &model, const QStringList &expanded) {
    model.setExpandedKeys(expanded);
    model.setLibraryTreeFromBinary(libraryTree());
}

// Plays a library track, as the backend says it: the path and state at
// once, the rows that hold it a moment later with its metadata.
void playTreeTrack(QObject *bridge, const QString &path, const QString &albumKey) {
    bridge->setProperty("currentTrackPath", path);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    bridge->setProperty("currentTrackTreeKeys", QStringList{kArtistKey, albumKey});
}

// The row of the library tree that shows `key`, as the view shows it.
QQuickItem *libraryRowWithKey(QQuickWindow *window, const QString &key) {
    QQuickItem *view = named(window, "libraryView");
    const int count = view != nullptr ? view->property("count").toInt() : 0;
    for (int index = 0; index < count; ++index) {
        QQuickItem *row = itemAtIndex(view, index);
        if (row != nullptr && row->property("selectionKeyResolved").toString() == key) {
            return row;
        }
    }
    return nullptr;
}

QQuickItem *libraryRowWithPath(QQuickWindow *window, const QString &path) {
    QQuickItem *view = named(window, "libraryView");
    const int count = view != nullptr ? view->property("count").toInt() : 0;
    for (int index = 0; index < count; ++index) {
        QQuickItem *row = itemAtIndex(view, index);
        if (row != nullptr && row->property("trackPathResolved").toString() == path) {
            return row;
        }
    }
    return nullptr;
}

// What a queue or tree row shows of its state: its live glyph, the glyph
// fading out, and its title.
struct RowLook {
    QQuickItem *glyph = nullptr;
    QQuickItem *fadingGlyph = nullptr;
    QQuickItem *title = nullptr;
};

RowLook queueRowLook(QQuickItem *row) {
    return {itemNamed(row, QStringLiteral("queueRowState")),
            itemNamed(row, QStringLiteral("queueRowFadingState")),
            itemNamed(row, QStringLiteral("queueCell_title"))};
}

RowLook libraryRowLook(QQuickItem *row) {
    return {itemNamed(row, QStringLiteral("libraryRowState")),
            itemNamed(row, QStringLiteral("libraryRowFadingState")),
            itemNamed(row, QStringLiteral("libraryRowTitle"))};
}

// Whether a row of a list shows its children's y as they are once its
// transitions are done: `y` of row `index` is `index` rows down.
bool rowsSettled(QQuickItem *view, int count) {
    const double rowHeight = view->property("rowHeight").toDouble();
    for (int index = 0; index < count; ++index) {
        QQuickItem *row = itemAtIndex(view, index);
        if (row == nullptr || !qFuzzyCompare(row->y() + 1.0, index * rowHeight + 1.0)) {
            return false;
        }
    }
    return true;
}

// Covers, as image files of the test's own, each of one colour: `first`
// and `second`, then more for the tracks after them, all square; and
// `landscape`, twice as wide as it is high.
struct Covers {
    QTemporaryDir dir;
    QString first;
    QString second;
    QStringList all;
    QString landscape;

    Covers() {
        const QList<QColor> colors{QColor(200, 40, 40), QColor(40, 40, 200), QColor(40, 160, 40),
                                   QColor(200, 160, 40), QColor(120, 40, 160)};
        for (qsizetype index = 0; index < colors.size(); ++index) {
            const QString name = QStringLiteral("cover%1.png").arg(index);
            QImage image(64, 64, QImage::Format_RGB32);
            image.fill(colors.at(index));
            image.save(dir.filePath(name));
            all.push_back(QUrl::fromLocalFile(dir.filePath(name)).toString());
        }
        first = all.at(0);
        second = all.at(1);
        QImage wide(128, 64, QImage::Format_RGB32);
        wide.fill(QColor(40, 160, 160));
        wide.save(dir.filePath(QStringLiteral("landscape.png")));
        landscape = QUrl::fromLocalFile(dir.filePath(QStringLiteral("landscape.png"))).toString();
    }
};

// One cover every track shows unless a test gives it another: the panel
// takes its wide layout only for a track with a cover, and a cover that stays
// the same changes nothing of a track change's fade.
QString steadyCover() {
    static QTemporaryDir dir;
    static const QString url = [] {
        const QString path = dir.filePath(QStringLiteral("steady.png"));
        QImage image(64, 64, QImage::Format_RGB32);
        image.fill(QColor(90, 90, 90));
        image.save(path);
        return QUrl::fromLocalFile(path).toString();
    }();
    return url;
}

// The order a track's properties change in. The backend changes them in one
// snapshot, but BridgeClient tells the track's identity (its path) before
// its metadata (title, album, cover); the fallback bridge tells each as it
// is set.
enum class Order { PathFirst, CoverFirst };

// Plays a track for the now-playing panel, by default in BridgeClient's
// order. The state first: BridgeClient tells a snapshot's changes once all
// of them are in, so a track that plays never shows as stopped, which the
// panel takes for one that was there before (see showStoppedTrack).
void showTrack(QObject *bridge, const QString &path, const QString &title, const QString &album,
               const QString &cover = steadyCover(), Order order = Order::PathFirst) {
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    if (order == Order::CoverFirst) {
        bridge->setProperty("currentTrackCoverPath", cover);
    }
    bridge->setProperty("currentTrackPath", path);
    bridge->setProperty("currentTrackTitle", title);
    bridge->setProperty("currentTrackAlbum", album);
    bridge->setProperty("currentTrackCoverPath", cover);
}

// Shows a track that does not play, as the backend tells the one the
// session before left: its path and its text, stopped.
void showStoppedTrack(QObject *bridge, const QString &path, const QString &title, const QString &album,
                      const QString &cover = steadyCover()) {
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    bridge->setProperty("currentTrackPath", path);
    bridge->setProperty("currentTrackTitle", title);
    bridge->setProperty("currentTrackAlbum", album);
    bridge->setProperty("currentTrackCoverPath", cover);
}

QString textOf(QQuickItem *panel, const char *name) {
    return itemNamed(panel, QString::fromLatin1(name))->property("text").toString();
}

bool shownIn(QQuickItem *panel, const char *name) {
    return itemNamed(panel, QString::fromLatin1(name))->isVisible();
}

// The lines of the now-playing panel, by their items' names.
const QStringList kWideLines{QStringLiteral("Title"), QStringLiteral("ArtistAlbum"), QStringLiteral("Details")};
const QStringList kNarrowLines{QStringLiteral("NarrowTitle"), QStringLiteral("NarrowArtist"),
                               QStringLiteral("NarrowAlbum"), QStringLiteral("NarrowDetails")};

// The glyph of `text`, laid out from the left, whose advance takes in `x`;
// null past its end.
QChar glyphAt(const QFontMetricsF &metrics, const QString &text, double x) {
    double left = 0.0;
    for (qsizetype index = 0; index < text.size(); ++index) {
        const double right = metrics.horizontalAdvance(text.left(index + 1));
        if (x >= left && x < right) {
            return text.at(index);
        }
        left = right;
    }
    return {};
}

using Window = std::pair<double, double>;

// A line of the now-playing panel as it draws: the playing track's text
// whole while nothing fades; while it fades, the playing track's text in
// windows where it stays still and, fading in as one, in windows where it
// changes, and under that the lines before fading out piece by piece. Looked
// up anew each time: a fade that starts again makes its pieces again.
struct PanelLine {
    QQuickItem *panel = nullptr;
    QString name;

    QQuickItem *stillText() const { return itemNamed(panel, QStringLiteral("nowPlaying") + name); }
    QQuickItem *still() const { return stillText()->parentItem(); }
    QQuickItem *line() const { return still()->parentItem(); }
    QQuickItem *incoming() const { return itemNamed(line(), QStringLiteral("nowPlayingIncoming") + name); }
    bool valid() const { return stillText() != nullptr; }
    // The pieces of the lines before, oldest first.
    QList<QQuickItem *> parts() const {
        return itemsNamed(line(), QStringLiteral("nowPlayingOutgoing") + name + QStringLiteral("Part"));
    }
    QString text() const { return stillText()->property("text").toString(); }
    // The oldest line before's text, or "" when none fades.
    QString outgoingText() const {
        const QList<QQuickItem *> layers =
            itemsNamed(line(), QStringLiteral("nowPlayingOutgoing") + name + QStringLiteral("Layer"));
        return layers.isEmpty() ? QString() : layers.first()->property("text").toString();
    }
    // The opacity of the piece of the lines before that shows most, 0 when
    // none fades.
    double outgoingOpacity() const {
        double opacity = 0.0;
        for (QQuickItem *part : parts()) {
            opacity = std::max(opacity, part->opacity());
        }
        return opacity;
    }
    double incomingOpacity() const { return incoming()->isVisible() ? incoming()->opacity() : 1.0; }
    bool fades() const { return outgoingOpacity() > 0; }
    QFont font() const { return stillText()->property("font").value<QFont>(); }
    // Where the playing track's text shows whole: all of the line while
    // nothing fades.
    QList<Window> stillWindows() const {
        QList<Window> windows;
        if (!still()->clip()) {
            windows.push_back({0.0, line()->width()});
        }
        for (QQuickItem *window : itemsNamed(line(), QStringLiteral("nowPlayingStill") + name)) {
            windows.push_back({window->x(), window->x() + window->width()});
        }
        return windows;
    }
    // Where the playing track's text fades in.
    QList<Window> incomingWindows() const {
        QList<Window> windows;
        if (incoming()->isVisible()) {
            for (QQuickItem *window :
                 itemsNamed(incoming(), QStringLiteral("nowPlayingIncoming") + name + QStringLiteral("Window"))) {
                windows.push_back({window->x(), window->x() + window->width()});
            }
        }
        return windows;
    }
    bool stillAt(double x) const {
        const QList<Window> windows = stillWindows();
        return std::any_of(windows.begin(), windows.end(),
                           [x](const Window &window) { return x >= window.first && x < window.second; });
    }
    // What of the playing track's text shows in each still window: the
    // glyphs wholly in it, from the first to the last.
    QStringList stillTexts() const {
        const QFontMetricsF metrics(font());
        const QString shown = text();
        QStringList texts;
        for (const auto &[from, to] : stillWindows()) {
            qsizetype first = -1;
            qsizetype last = -1;
            double left = 0.0;
            for (qsizetype index = 0; index < shown.size(); ++index) {
                const double right = metrics.horizontalAdvance(shown.left(index + 1));
                if (!shown.at(index).isSpace() && left >= from - 1e-6 && right <= to + 1e-6) {
                    first = first < 0 ? index : first;
                    last = index;
                }
                left = right;
            }
            texts.push_back(first < 0 ? QString() : shown.mid(first, last - first + 1));
        }
        return texts;
    }
    // The opacities the line before and the playing track's line show with
    // at `x`, in the line: both whole where the line stays still.
    std::pair<double, double> opacitiesAt(double x) const {
        if (stillAt(x)) {
            return {1.0, 1.0};
        }
        for (QQuickItem *part : parts()) {
            if (x >= part->x() && x < part->x() + part->width()) {
                return {part->opacity(), incomingOpacity()};
            }
        }
        return {0.0, incomingOpacity()};
    }
    // Where the pieces of the lines before start, past the first.
    QList<double> innerEdges() const {
        QList<double> edges;
        const QList<QQuickItem *> all = parts();
        for (qsizetype index = 1; index < all.size(); ++index) {
            edges.push_back(all.at(index)->x());
        }
        return edges;
    }
};

PanelLine panelLine(QQuickItem *panel, const QString &name) {
    return PanelLine{panel, name};
}

// The opacity `item` draws with, up to `top`.
double opacityUpTo(QQuickItem *item, QQuickItem *top) {
    double opacity = 1.0;
    for (QQuickItem *at = item; at != nullptr && at != top; at = at->parentItem()) {
        opacity *= at->opacity();
    }
    return opacity;
}

// Whether `name` shows the playing track's line whole, at full opacity,
// with nothing of the line before over it: none fades, or none of the
// line is left to.
bool lineStill(QQuickItem *panel, const QString &name) {
    const PanelLine line = panelLine(panel, name);
    if (!line.valid()) {
        return false;
    }
    const QList<Window> windows = line.stillWindows();
    // Up to the line, which comes in with the first track's move from the
    // compact row (nowPlayingGrowsFromTheCompactRowOnTheFirstPlay).
    return windows.size() == 1 && qFuzzyIsNull(windows.first().first)
        && qFuzzyCompare(windows.first().second + 1.0, line.line()->width() + 1.0)
        && qFuzzyCompare(opacityUpTo(line.still(), line.line()), 1.0);
}

bool anyLineFades(QQuickItem *panel) {
    for (const QString &name : kWideLines + kNarrowLines) {
        if (panelLine(panel, name).fades()) {
            return true;
        }
    }
    return false;
}

bool allLinesStill(QQuickItem *panel) {
    for (const QString &name : kWideLines + kNarrowLines) {
        if (!lineStill(panel, name)) {
            return false;
        }
    }
    return true;
}

// What draws at a point of a line of the now-playing panel: a glyph of one
// of its layers and the opacity it draws with.
struct Drawn {
    QChar glyph;
    double opacity = 0.0;
};

// The lines before of `line`, oldest first.
QList<QQuickItem *> layersOf(const PanelLine &line) {
    return itemsNamed(line.line(), QStringLiteral("nowPlayingOutgoing") + line.name + QStringLiteral("Layer"));
}

QList<QQuickItem *> partsOf(const PanelLine &line, QQuickItem *layer) {
    return itemsNamed(layer, QStringLiteral("nowPlayingOutgoing") + line.name + QStringLiteral("Part"));
}

QString partText(const PanelLine &line, QQuickItem *part) {
    return itemNamed(part, QStringLiteral("nowPlayingOutgoing") + line.name)->property("text").toString();
}

// Where an edge of what `line` draws cuts a glyph in two, or "": each edge
// of a still window in a gap of every text the line shows, each edge of a
// window the playing track's text fades in in a gap of that text, and each
// edge of a piece of a line before in a gap of its own text. The ends of
// the line need no gap.
QString cutGlyph(const PanelLine &line) {
    const QFontMetricsF metrics(line.font());
    const double width = line.line()->width();
    QStringList texts{line.text()};
    for (QQuickItem *layer : layersOf(line)) {
        texts.push_back(layer->property("text").toString());
    }
    QString cut;
    const auto check = [&](double x, const QStringList &in, const QString &what) {
        if (!cut.isEmpty() || x <= 0.0 || x >= width) {
            return;
        }
        for (const QString &text : in) {
            const QChar glyph = glyphAt(metrics, text, x);
            if (!glyph.isNull() && !glyph.isSpace()) {
                cut = QStringLiteral("%1 edge at %2 px cuts \"%3\" of \"%4\"").arg(what).arg(x).arg(glyph).arg(text);
                return;
            }
        }
    };
    for (const auto &[from, to] : line.stillWindows()) {
        check(from, texts, QStringLiteral("still"));
        check(to, texts, QStringLiteral("still"));
    }
    for (const auto &[from, to] : line.incomingWindows()) {
        check(from, {line.text()}, QStringLiteral("incoming"));
        check(to, {line.text()}, QStringLiteral("incoming"));
    }
    for (QQuickItem *layer : layersOf(line)) {
        const QString text = layer->property("text").toString();
        for (QQuickItem *part : partsOf(line, layer)) {
            check(part->x(), {text}, QStringLiteral("part"));
            check(part->x() + part->width(), {text}, QStringLiteral("part"));
        }
    }
    return cut;
}

// What `line` draws at `x`, bottom to top: the playing track's text where
// it stays still, each piece of the lines before, oldest first, then the
// playing track's text fading in; leaving out what is at opacity 0. The
// glyph is null past the end of its text.
QList<Drawn> drawnAt(const PanelLine &line, double x) {
    const QFontMetricsF metrics(line.font());
    QList<Drawn> drawn;
    const auto add = [&](const QString &text, double opacity) {
        if (opacity > 0) {
            drawn.push_back({glyphAt(metrics, text, x), opacity});
        }
    };
    if (line.stillAt(x)) {
        add(line.text(), 1.0);
    }
    for (QQuickItem *layer : layersOf(line)) {
        for (QQuickItem *part : partsOf(line, layer)) {
            if (x >= part->x() && x < part->x() + part->width()) {
                add(partText(line, part), part->opacity());
            }
        }
    }
    for (const auto &[from, to] : line.incomingWindows()) {
        if (x >= from && x < to) {
            add(line.text(), line.incoming()->opacity());
        }
    }
    return drawn;
}

// What draws on `line` as it is now, read once for the many points of it a
// check looks at: where the playing track's text stays still, each piece of
// the lines before with its opacity, and where the playing track's text
// fades in, with the opacity it fades in at.
struct LineInk {
    double width = 0.0;
    QList<Window> still;
    QList<std::pair<Window, double>> parts;
    QList<Window> incoming;
    double incomingOpacity = 0.0;
};

LineInk lineInk(const PanelLine &line) {
    LineInk ink;
    ink.width = line.line()->width();
    ink.still = line.stillWindows();
    for (QQuickItem *part : line.parts()) {
        ink.parts.push_back({{part->x(), part->x() + part->width()}, part->opacity()});
    }
    ink.incoming = line.incomingWindows();
    ink.incomingOpacity = line.incoming()->opacity();
    return ink;
}

// The ink a line draws with at `x`, as a share of one whole text's, and the
// sum of the opacities there: whole where the line stays still; elsewhere
// each piece of the lines before and the playing track's text fading in,
// one over the other, as the eye blends them over the line.
std::pair<double, double> inkAt(const LineInk &line, double x) {
    const auto in = [x](const Window &window) { return x >= window.first && x < window.second; };
    if (std::any_of(line.still.begin(), line.still.end(), in)) {
        return {1.0, 1.0};
    }
    double clear = 1.0;
    double sum = 0.0;
    const auto add = [&](double opacity) {
        clear *= 1.0 - opacity;
        sum += opacity;
    };
    for (const auto &[window, opacity] : line.parts) {
        if (in(window)) {
            add(opacity);
        }
    }
    for (const Window &window : line.incoming) {
        if (in(window)) {
            add(line.incomingOpacity);
        }
    }
    return {1.0 - clear, sum};
}

// How many texts `line` draws with at `x`: one where it stays still;
// elsewhere each piece of the lines before and the playing track's text
// fading in that is over 0 there.
int textsAt(const LineInk &line, double x) {
    const auto in = [x](const Window &window) { return x >= window.first && x < window.second; };
    if (std::any_of(line.still.begin(), line.still.end(), in)) {
        return 1;
    }
    int texts = 0;
    for (const auto &[window, opacity] : line.parts) {
        texts += in(window) && opacity > 0 ? 1 : 0;
    }
    for (const Window &window : line.incoming) {
        texts += in(window) && line.incomingOpacity > 0 ? 1 : 0;
    }
    return texts;
}

// What the panel draws, line by line at points 2 px apart across each,
// then the cover: each line's draws and the cover's layers, bottom to top.
struct PanelLook {
    QList<QList<QList<Drawn>>> lines;
    // Each cover that shows, by its image ("" for the stand-in for one), from
    // the one that hides all under it up.
    QList<std::pair<QString, double>> cover;
};

QList<std::pair<QString, double>> coverLook(QQuickItem *panel) {
    QQuickItem *tile = itemNamed(panel, QStringLiteral("nowPlayingCover"));
    QList<std::pair<QString, double>> layers{
        {tile->childItems().first()->property("source").toUrl().toString(), 1.0}};
    QList<QQuickItem *> outgoing = itemsNamed(tile, QStringLiteral("albumArtOutgoing"));
    std::stable_sort(outgoing.begin(), outgoing.end(),
                     [](QQuickItem *left, QQuickItem *right) { return left->z() < right->z(); });
    for (QQuickItem *cover : outgoing) {
        if (cover->isVisible()) {
            layers.push_back({cover->childItems().first()->property("source").toUrl().toString(),
                              cover->opacity()});
        }
    }
    // A cover image draws on the colour behind the tile, around it too, and
    // the stand-in for one on the plot's floor: one at full opacity hides
    // all under it, whatever its shape.
    qsizetype whole = 0;
    for (qsizetype index = 0; index < layers.size(); ++index) {
        if (qFuzzyCompare(layers.at(index).second, 1.0)) {
            whole = index;
        }
    }
    return layers.mid(whole);
}

PanelLook panelLook(QQuickItem *panel, const QStringList &names) {
    PanelLook look;
    for (const QString &name : names) {
        const PanelLine line = panelLine(panel, name);
        QList<QList<Drawn>> points;
        for (double x = 0.5; x < line.line()->width(); x += 2.0) {
            points.push_back(drawnAt(line, x));
        }
        look.lines.push_back(points);
    }
    look.cover = coverLook(panel);
    return look;
}

// The now-playing fade's curves, as NowPlayingPanel has them: its handover
// runs over the fade's time, linearly; the lines before go out first,
// InQuad, and the playing track's come in as they end, OutCubic, so a line
// that changes never shows two texts at once; the covers before go out over
// all of it, OutCubic.
double eased(double progress) {
    const double rest = 1.0 - std::clamp(progress, 0.0, 1.0);
    return 1.0 - rest * rest * rest;
}

double goneOut(double progress) {
    const double at = std::clamp(progress, 0.0, 1.0);
    return 1.0 - at * at;
}

// The times over which the lines before go out and, after that, the playing
// track's come in: 30 % and 70 % of shortDuration, in the long fade too.
double linesOutTime(const QObject *panel) {
    return panel->property("linesOutTime").toDouble();
}

double linesInTime(const QObject *panel) {
    return panel->property("linesInTime").toDouble();
}

// The ms the fade has run at `at` of it.
double fadeTime(const QObject *panel, double at) {
    const auto *animation = qvariant_cast<QObject *>(panel->property("handoverAnimation"));
    return at * animation->property("duration").toDouble();
}

// The share of the running fade over which the lines before go out.
double linesOutSpan(const QObject *panel) {
    return linesOutTime(panel) / fadeTime(panel, 1.0);
}

// At `at` of a fade that a line starts with its text before at `outFrom`
// (the part of it that shows most) and the playing track's come in to
// `inFrom`: each goes on along its curve from where it is, the text before
// out, then the playing track's in.
double lineOut(const QObject *panel, double outFrom, double at) {
    if (outFrom <= 0.0) {
        return 0.0;
    }
    return goneOut(std::sqrt(1.0 - outFrom) + fadeTime(panel, at) / linesOutTime(panel));
}

double lineIn(const QObject *panel, double outFrom, double inFrom, double at) {
    const double outAt = std::sqrt(1.0 - std::clamp(outFrom, 0.0, 1.0));
    const double start = linesOutTime(panel) * (1.0 - outAt);
    return eased(1.0 - std::cbrt(1.0 - inFrom) + std::max(0.0, fadeTime(panel, at) - start) / linesInTime(panel));
}

// A line whose fade starts with the whole of its text before and none of
// the playing track's.
double linesOut(const QObject *panel, double at) {
    return lineOut(panel, 1.0, at);
}

double linesIn(const QObject *panel, double at) {
    return lineIn(panel, 1.0, 0.0, at);
}

double coversOut(double at) {
    return 1.0 - eased(at);
}

bool sameOpacity(double left, double right) {
    return std::abs(left - right) < 1e-9;
}

// Where `after` differs from `before`, or "": the same layers in the same
// order, at the same opacities; with `glyphs`, the same glyphs at the same
// opacities, leaving out the layers that draw none there, and with
// `images`, the covers the same images.
QString lookChange(const PanelLook &before, const PanelLook &after, const QStringList &names, bool glyphs,
                   bool images) {
    for (qsizetype line = 0; line < names.size(); ++line) {
        for (qsizetype point = 0; point < before.lines.at(line).size(); ++point) {
            const auto drawing = [glyphs](QList<Drawn> drawn) {
                if (glyphs) {
                    drawn.removeIf([](const Drawn &each) { return each.glyph.isNull() || each.glyph.isSpace(); });
                }
                return drawn;
            };
            const QList<Drawn> was = drawing(before.lines.at(line).at(point));
            const QList<Drawn> now = drawing(after.lines.at(line).at(point));
            bool same = was.size() == now.size();
            for (qsizetype index = 0; same && index < was.size(); ++index) {
                same = sameOpacity(was.at(index).opacity, now.at(index).opacity)
                    && (!glyphs || was.at(index).glyph == now.at(index).glyph);
            }
            if (!same) {
                const auto describe = [](const QList<Drawn> &drawn) {
                    QStringList all;
                    for (const Drawn &each : drawn) {
                        all.push_back(QStringLiteral("%1 %2").arg(each.glyph).arg(each.opacity));
                    }
                    return all.join(QStringLiteral(", "));
                };
                return QStringLiteral("%1 at %2 px: [%3] -> [%4]")
                    .arg(names.at(line)).arg(0.5 + 2.0 * point).arg(describe(was), describe(now));
            }
        }
    }
    bool same = before.cover.size() == after.cover.size();
    for (qsizetype index = 0; same && index < before.cover.size(); ++index) {
        same = sameOpacity(before.cover.at(index).second, after.cover.at(index).second)
            && (!images || before.cover.at(index).first == after.cover.at(index).first);
    }
    if (!same) {
        QStringList was;
        QStringList now;
        for (const auto &[source, opacity] : before.cover) {
            was.push_back(QStringLiteral("%1 %2").arg(QFileInfo(QUrl(source).toLocalFile()).fileName()).arg(opacity));
        }
        for (const auto &[source, opacity] : after.cover) {
            now.push_back(QStringLiteral("%1 %2").arg(QFileInfo(QUrl(source).toLocalFile()).fileName()).arg(opacity));
        }
        return QStringLiteral("cover: [%1] -> [%2]").arg(was.join(QStringLiteral(", ")), now.join(QStringLiteral(", ")));
    }
    return {};
}

// Ends `animation` as its last frame would, on its end value, and lets the
// event loop delete what the end leaves, as it would after that frame:
// whether it stopped. For a test whose point is the end state, not the way
// there.
bool finish(QObject *animation) {
    if (animation->property("running").toBool() && !QMetaObject::invokeMethod(animation, "complete")) {
        return false;
    }
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    return !animation->property("running").toBool();
}

// Runs `animation` to its end on the test's time under `driver`, a frame of
// 16 ms at a time, and calls `look` at each frame, with the window laid out
// as the frame drawn then shows it: whether it ended within `limitMs`, every
// frame on the driver's time.
bool framesToEnd(SteppedAnimationDriver &driver, QQuickWindow *window, const QObject *animation,
                 const std::function<void()> &look, int limitMs = 5000) {
    for (int ms = 0; animation->property("running").toBool(); ms += 16) {
        if (ms >= limitMs || !driver.step(16) || !QQuickTest::qWaitForPolish(window)) {
            return false;
        }
        look();
    }
    return true;
}

// Whether the panel shows the playing track's layout whole: the first
// track grows it from the compact row of nothing playing, which this ends,
// and the sidebar has laid it out at its whole height, which the growth's
// last step reaches only at the frame after it (see tst_ui_main_window's
// grown()).
bool grown(QQuickItem *panel) {
    return finish(qvariant_cast<QObject *>(panel->property("presenceAnimation"))) && QTest::qWaitFor([&]() {
        return panel->property("presence").toDouble() == 1.0 && !layoutPending(panel);
    }, 5000);
}

// Whether the panel shows the playing track alone: every line whole and
// still, with no line before; the cover alone, at full opacity.
bool panelIdle(QQuickItem *panel, const QStringList &names) {
    for (const QString &name : names) {
        const PanelLine line = panelLine(panel, name);
        if (!lineStill(panel, name) || !layersOf(line).isEmpty() || line.incoming()->isVisible()) {
            return false;
        }
    }
    QQuickItem *tile = itemNamed(panel, QStringLiteral("nowPlayingCover"));
    for (QQuickItem *cover : itemsNamed(tile, QStringLiteral("albumArtOutgoing"))) {
        if (cover->isVisible()) {
            return false;
        }
    }
    // A cover, or the stand-in for one, in the cover's place.
    return qFuzzyCompare(opacityUpTo(tile->childItems().first(), panel), 1.0);
}

// Plays a track as BridgeClient tells it: the path, then the metadata, then
// the cover.
void tellTrack(QObject *bridge, const QString &path, const QString &title, const QString &album, int year,
               int number, const QString &cover) {
    bridge->setProperty("currentTrackPath", path);
    bridge->setProperty("currentTrackTitle", title);
    bridge->setProperty("currentTrackAlbum", album);
    bridge->setProperty("currentTrackYear", year);
    bridge->setProperty("currentTrackNumber", number);
    bridge->setProperty("currentTrackCoverPath", cover);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
}

// Plays a track as BridgeClient tells it, the path, then the metadata, with
// details of `year`, `genre`, and the number of `total`; a year or a number
// of 0, or an empty genre, are not known.
void tellDetails(QObject *bridge, const QString &path, const QString &title, const QString &album, int year,
                 const QString &genre, int number, int total) {
    bridge->setProperty("currentTrackPath", path);
    bridge->setProperty("currentTrackTitle", title);
    bridge->setProperty("currentTrackAlbum", album);
    bridge->setProperty("currentTrackYear", year > 0 ? QVariant(year) : QVariant());
    bridge->setProperty("currentTrackGenre", genre);
    bridge->setProperty("currentTrackNumber", number);
    bridge->setProperty("currentTrackTotal", total);
    bridge->setProperty("currentTrackCoverPath", steadyCover());
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
}

// Where the runs a line keeps still, as [start, end) ranges of `before` and
// `after`, are not `still`, or are not the same in both lines; or "".
QString stillRunsApart(const QString &before, const QString &after, const QVariant &runs, const QStringList &still) {
    QStringList kept;
    for (const QVariant &run : runs.toList()) {
        const QVariantList range = run.toList();
        if (range.size() != 2) {
            return QStringLiteral("a run of %1 ends").arg(range.size());
        }
        const int start = range.at(0).toInt();
        const int end = range.at(1).toInt();
        if (before.mid(start, end - start) != after.mid(start, end - start)) {
            return QStringLiteral("\"%1\" kept still for \"%2\"")
                .arg(after.mid(start, end - start), before.mid(start, end - start));
        }
        kept.push_back(after.mid(start, end - start));
    }
    return kept == still ? QString()
                         : QStringLiteral("%1 still, not %2").arg(kept.join(QLatin1Char('|')), still.join(QLatin1Char('|')));
}

// The mean of a picture's sRGB values as the compositor blends them, by
// Rec. 709's weights, over `part` of it.
double meanLuma(const QImage &picture, const QRect &part) {
    double sum = 0.0;
    int counted = 0;
    for (int y = part.top(); y <= part.bottom(); y += 2) {
        const auto *line = reinterpret_cast<const QRgb *>(picture.constScanLine(y));
        for (int x = part.left(); x <= part.right(); x += 2) {
            sum += 0.2126 * qRed(line[x]) + 0.7152 * qGreen(line[x]) + 0.0722 * qBlue(line[x]);
            ++counted;
        }
    }
    return sum / std::max(1, counted);
}

// The share of `frame`'s pixels further than rounding from `under` with
// `over` on it at `opacity`, as one picture.
double notTheMix(const QImage &frame, const QImage &under, const QImage &over, double opacity) {
    constexpr double rounding = 3.0;
    int off = 0;
    int counted = 0;
    for (int y = 0; y < frame.height(); y += 2) {
        const auto *drawn = reinterpret_cast<const QRgb *>(frame.constScanLine(y));
        const auto *below = reinterpret_cast<const QRgb *>(under.constScanLine(y));
        const auto *above = reinterpret_cast<const QRgb *>(over.constScanLine(y));
        for (int x = 0; x < frame.width(); x += 2) {
            const auto differs = [&](int (*channel)(QRgb)) {
                return std::abs(channel(drawn[x])
                                - ((1.0 - opacity) * channel(below[x]) + opacity * channel(above[x]))) > rounding;
            };
            off += differs(qRed) || differs(qGreen) || differs(qBlue);
            ++counted;
        }
    }
    return static_cast<double>(off) / std::max(1, counted);
}

// Feeds each of the spectrogram's `lanes` its first 200 columns of a track
// of 2,000, of `level`, as a session's first chunk.
void feedFirstColumns(const QList<QQuickItem *> &lanes, char level) {
    constexpr int bins = 4'097;
    constexpr int columns = 200;
    for (qsizetype index = 0; index < lanes.size(); ++index) {
        qobject_cast<SpectrogramItem *>(lanes.at(index))
            ->feedPrecomputedChunk(QByteArray(bins * columns, level), bins, static_cast<int>(index), columns, 0,
                                   2'000, 48'000, 1'024, false, true, 1, false);
    }
}

// Five rows of the queue's model, as the bridge gives them.
QVector<QueueRowData> fiveQueueRows() {
    QVector<QueueRowData> rows;
    for (int i = 0; i < 5; ++i) {
        QueueRowData data;
        data.title = QStringLiteral("Track %1").arg(i);
        data.path = queuePath(i);
        data.lengthText = QStringLiteral("1:00");
        rows.push_back(data);
    }
    return rows;
}

// How much of a library row shows through its clip, 0 while it is hidden.
double libraryRowShown(QQuickItem *row) {
    auto *clip = row->findChild<QQuickItem *>(QStringLiteral("libraryRowClip"));
    return clip != nullptr && clip->isVisible() ? clip->height() : 0.0;
}

// The advance of what of `text` shows before the ellipsis, elided to `width`.
double advanceBeforeEllipsis(const QFontMetricsF &metrics, const QString &text, double width) {
    QString shown = metrics.elidedText(text, Qt::ElideRight, width);
    if (shown != text) {
        shown.chop(1);
    }
    return metrics.horizontalAdvance(shown);
}

// The weight of a queue or tree row's title.
QFont::Weight titleWeight(const RowLook &row) {
    return row.title->property("font").value<QFont>().weight();
}

} // namespace

class UiMotionTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void cleanupTestCase();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void steppedDriverTakesNoRealTimeFromBeforeIt();
    void steppedDriverTakesNoRealTimeFromBeforeIt_data();
    void steppedDriverGoesOnBetweenAnimations();
    void steppedDriverGoesOnPastAnAnimationsEnd();
    void steppedDriverTakesNoRealTimeFromAPause();
    void steppedDriverTakesNoRealTimeFromAPause_data();
    void steppedDriverRunsAQtQuickAnimationFromItsNextFrame();
    void queueTrackChangeHandsTheAmberOver();
    void queueTrackChangeHandsTheAmberOver_data();
    void queueRepeatOneKeepsTheRowAmber();
    void queuePlayNextPlaceKeepsItsHoverStepWhileTheHoverFades();
    void queueEditsMovingThePlayingRowFadeNothing();
    void treeTrackChangeHandsTheAmberOver();
    void treeMarksATrackTheLibraryHoldsThroughALink();
    void reusedTreeRowsShowNoStaleFade();
    void nowPlayingNextTrackOfAnAlbumFadesOnlyWhatChanges();
    void nowPlayingNextTrackOfAnAlbumFadesOnlyWhatChanges_data();
    void nowPlayingCrossFadesCoverAndTextForAnotherAlbum();
    void nowPlayingLineThatComesToDifferJoinsTheFade();
    void nowPlayingStillFieldThatChangesLateFadesFromWhole();
    void nowPlayingStillFieldThatChangesLateFadesFromWhole_data();
    void nowPlayingRightToLeftLineFadesWhole();
    void nowPlayingLineThatTurnsRightToLeftFadesInWhole();
    void nowPlayingElidedLineKeepsEdgesOffTheEllipsis();
    void nowPlayingAlbumCutOffKeepsItsYearThroughATrackChange();
    void nowPlayingStillRunsAreFieldsAndWordsInPlace();
    void nowPlayingOnlyTheNumberThatChangesFades();
    void nowPlayingOnlyTheNumberThatChangesFades_data();
    void nowPlayingFieldThatMovesFades();
    void nowPlayingFieldThatMovesFades_data();
    void nowPlayingElidedLineKeepsWhatStaysStillAfterAChange();
    void nowPlayingRightToLeftDetailsFadeWhole();
    void nowPlayingInterruptionKeepsWhatStaysStill();
    void nowPlayingInterruptionKeepsWhatStaysStill_data();
    void nowPlayingClearedAndReloadedMidFadeShowsNoStaleTrack();
    void nowPlayingLateCoverJoinsTheFadeOfTheLines();
    void nowPlayingRapidChangesFadeFromWhatShows();
    void nowPlayingRapidChangesFadeFromWhatShows_data();
    void nowPlayingCoverAfterTheFadeFadesAlone();
    void nowPlayingLeavesNothingPlayingWithoutAFade();
    void nowPlayingLeavesNothingPlayingWithoutAFade_data();
    void nowPlayingGrowsFromTheCompactRowOnTheFirstPlay_data();
    void nowPlayingGrowsFromTheCompactRowOnTheFirstPlay();
    void nowPlayingGrowsAtOnceWithAnimationsOff();
    void nowPlayingShowsATrackThatDoesNotPlayAtOnce_data();
    void nowPlayingShowsATrackThatDoesNotPlayAtOnce();
    void nowPlayingLibrarySlidesWithTheCoversPlace_data();
    void nowPlayingLibrarySlidesWithTheCoversPlace();
    void nowPlayingCoverAndStandInCrossFadeInPlace_data();
    void nowPlayingCoverAndStandInCrossFadeInPlace();
    void nowPlayingCoverAndStandInChangeAtOnceWithAnimationsOff();
    void nowPlayingShrinksBackIntoTheCompactRow();
    void nowPlayingGoingIdleClosesWithoutATrailingBand_data();
    void nowPlayingGoingIdleClosesWithoutATrailingBand();
    void nowPlayingMoveTurnedBackJumpsNowhere_data();
    void nowPlayingMoveTurnedBackJumpsNowhere();
    void nowPlayingGoingIdleIsTheFirstPlayReversed_data();
    void nowPlayingGoingIdleIsTheFirstPlayReversed();
    void nowPlayingPlayDuringTheShrinkReversesIntoTheNextTrack();
    void nowPlayingFirstPlayShowsTheTitleEarly();
    void nowPlayingNarrowFirstPlayClipsNoLine_data();
    void nowPlayingNarrowFirstPlayClipsNoLine();
    void nowPlayingFirstPlayBandIsNeverEmpty_data();
    void nowPlayingFirstPlayBandIsNeverEmpty();
    void nowPlayingBandMovesFromTheFirstFrame_data();
    void nowPlayingBandMovesFromTheFirstFrame();
    void nowPlayingLateCoverKeepsEveryLayerContinuous();
    void nowPlayingLateCoverKeepsEveryLayerContinuous_data();
    void nowPlayingThirdTrackGoesOnFromEveryLayer();
    void nowPlayingThirdTrackGoesOnFromEveryLayer_data();
    void nowPlayingSkippingThroughTracksKeepsEveryLayer();
    void nowPlayingRepeatOneDuringAJoinedFadeChangesNothing();
    void nowPlayingThirdTrackWithAnimationsOffIsInstant();
    void nowPlayingInterruptedFadeAddsNoPlaceholderOverItself();
    void nowPlayingAnotherAlbumWithoutCoversFadesItsLinesLong();
    void nowPlayingCoverOfAnotherShapeHidesWhatIsUnderIt();
    void treeToggleOpensDownwardAndKeepsTheRowPut();
    void treeToggleOpensChildrenThatArriveLater();
    void treeToggleIsInstantWithAnimationsOff();
    void treeChangesOtherThanAToggleAreInstant();
    void queueRowsADragDisplacesSlide();
    void queueRowsTheKeyboardMovesMoveAtOnce();
    void animationsOffMakeEveryChangeInstant();
    void nothingAnimatesOnceTheMotionIsDone();
    void nowPlayingKeepsTheCoverUntilTheNextTracksIsKnown();
    void nowPlayingChangedLinesShowOneTextAtATime();
    void nowPlayingChangedLinesShowOneTextAtATime_data();
    void nowPlayingLineFadesWholeUnlessOnlyAWordChanges();
    void nowPlayingAnotherAlbumLeavesNoWordAlone();
    void nowPlayingAnotherAlbumLeavesNoWordAlone_data();
    void nowPlayingLinesGoOutThenComeIn();
    void nowPlayingTrackChangeShowsNoDoubleText_data();
    void nowPlayingTrackChangeShowsNoDoubleText();
    void visualizationModeSwitchKeepsAPlotOnScreen();
    void visualizationModeSwitchKeepsAPlotOnScreen_data();
    void visualizationPaneFloorFollowsTheMode();
    void visualizationPaneFloorFollowsTheMode_data();
    void viewerControlsFadeWithTheStrip();
    void viewerControlsFadeWithTheStrip_data();
    void viewerPlatesAndGlyphsRevealOnOneLevel();
    void viewerLaneHeadsKeepMuteAndSoloOnTheirBacking_data();
    void viewerLaneHeadsKeepMuteAndSoloOnTheirBacking();
    void viewerLaneHeadsTakeNoClickOnceFaded_data();
    void viewerLaneHeadsTakeNoClickOnceFaded();
    void windowedViewerOpensOverThePanesLastFrame();
    void paneControlsStayStillAsTheWindowedViewerComesAndGoes();
    void windowedViewerRevealsTheSpectrogramAtItsSize();
    void viewerTakesTheVisualizationWholeIntoEitherWindow();
    void viewerTakesTheVisualizationWholeIntoEitherWindow_data();
    void viewerPlatesAndGlyphsRevealOnOneLevel_data();
    void albumArtViewerFadesWithItsArt_data();
    void albumArtViewerFadesWithItsArt();
    void albumArtGlidesAsideForItsDetails();
    void albumArtDetailsRestAsTheViewerOpens_data();
    void albumArtDetailsRestAsTheViewerOpens();
    void windowedViewerClosesOverItsLastFrame();
    void windowedViewerGivesThePlotBackOnEveryClose_data();
    void windowedViewerGivesThePlotBackOnEveryClose();
    void windowedViewersFadeAsOnePicture_data();
    void windowedViewersFadeAsOnePicture();
    void windowedViewersOpenOnAShortEasedFade_data();
    void windowedViewersOpenOnAShortEasedFade();
    void windowedViewersCloseOnAShortEasedFade_data();
    void windowedViewersCloseOnAShortEasedFade();
    void albumArtViewerControlsFadeOnOneLevel_data();
    void albumArtViewerControlsFadeOnOneLevel();
    void viewerControlsHideAsAFadeAndShowQuicker_data();
    void viewerControlsHideAsAFadeAndShowQuicker();
    void firstLanesLabelRestsWhereTheOtherLanesDo_data();
    void firstLanesLabelRestsWhereTheOtherLanesDo();
    void albumArtDetailsToggleGlides();
    void albumArtPreviewColumnKeepsItsWidthThroughTheSlide();
    void albumArtPlateGivesWayToTheDetailsColumn_data();
    void albumArtPlateGivesWayToTheDetailsColumn();
};

void UiMotionTest::initTestCase() {
    startCapturingMessages();
    FerrousLocalization::setUpApplicationDomain();
    FerrousLocalization::registerQmlTypes();
    qmlRegisterType<SpectrogramItem>("FerrousUi", 1, 0, "SpectrogramItem");
    qmlRegisterType<SpectrogramViewFollow>("FerrousUi", 1, 0, "SpectrogramViewFollow");
    qmlRegisterType<WaveformItem>("FerrousUi", 1, 0, "WaveformItem");
    qmlRegisterType<WaveformEditorItem>("FerrousUi", 1, 0, "WaveformEditorItem");
    qmlRegisterType<DiagnosticsLogView>("FerrousUi", 1, 0, "DiagnosticsLogView");
    qmlRegisterType<LevelMeterItem>("FerrousUi", 1, 0, "LevelMeterItem");
    qmlRegisterType<WindowPresence>("FerrousUi", 1, 0, "WindowPresence");
    InputModality::registerQmlTypes();
    GlobalMenu::registerQmlTypes();
    StandardKeys::registerQmlTypes();
}

void UiMotionTest::init() {
    clearCapturedMessages();
}

void UiMotionTest::cleanup() {
    // A larger font raises the window's minimum size: the offscreen
    // platform warns that it does not pass size hints on.
    dropCapturedMessages(offscreenSizeHintsWarning());
    const QString messages = takeCapturedMessagesText();
    QVERIFY2(messages.isEmpty(), qPrintable(messages));
}

void UiMotionTest::cleanupTestCase() {
    stopCapturingMessages();
}

void UiMotionTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

// The time `animation` runs for under `driver`, in the driver's frames.
// -1 where Qt left the driver out, or the animation ran on past `limitMs`.
int steppedRunMs(SteppedAnimationDriver &driver, const QAbstractAnimation &animation, int limitMs) {
    int ms = 0;
    while (animation.state() == QAbstractAnimation::Running) {
        if (!driver.step(16) || ms >= limitMs) {
            return -1;
        }
        ms += 16;
    }
    return ms;
}

void UiMotionTest::steppedDriverTakesNoRealTimeFromBeforeIt_data() {
    QTest::addColumn<int>("busyMs");
    QTest::newRow("at once") << 0;
    // Up to 50 ms Qt hands the time on; past that it brings its clock up to
    // date itself before an animation starts. So the rows under 50 ms
    // catch a driver that lets the time in only when their sleep ends
    // within 50 ms, which a busy machine can overrun.
    QTest::newRow("after 30 ms") << 30;
    QTest::newRow("after 45 ms") << 45;
    QTest::newRow("after 80 ms") << 80;
}

// A driver made while animations run on real time, as a window's own do
// from its start, gives the animations that start under it the test's steps
// only: none of the real time that passed since Qt's last frame, which Qt
// hands on when it is 50 ms or less (#611: in CI, where the test's thread
// waits for a CPU, a 200 ms transition ended within 176 ms of steps).
void UiMotionTest::steppedDriverTakesNoRealTimeFromBeforeIt() {
    QFETCH(int, busyMs);
    QVariantAnimation before;
    before.setStartValue(0.0);
    before.setEndValue(1.0);
    before.setDuration(60'000);
    before.start();
    // On real time, with a frame behind it.
    QVERIFY(QTest::qWaitFor([&]() { return before.currentTime() > 0; }));
    // The thread is busy, or waits for a CPU: no frame meanwhile.
    QTest::qSleep(busyMs);

    SteppedAnimationDriver driver;
    QVariantAnimation stepped;
    stepped.setStartValue(0.0);
    stepped.setEndValue(1.0);
    stepped.setDuration(200);
    stepped.start();
    // 200 ms in frames of 16 ms.
    QCOMPARE(steppedRunMs(driver, stepped, 400), 208);
    QCOMPARE(before.state(), QAbstractAnimation::Running);
}

// The driver runs on between animations, which Qt would otherwise stop
// once nothing runs and start again for the next: the next animation runs
// for its own duration, not past all the time stepped before.
void UiMotionTest::steppedDriverGoesOnBetweenAnimations() {
    SteppedAnimationDriver driver;
    QVariantAnimation first;
    first.setStartValue(0.0);
    first.setEndValue(1.0);
    first.setDuration(200);
    first.start();
    QCOMPARE(steppedRunMs(driver, first, 400), 208);
    QTest::qWait(20);
    QVERIFY(driver.isRunning());

    QVariantAnimation second;
    second.setStartValue(0.0);
    second.setEndValue(1.0);
    second.setDuration(200);
    second.start();
    QCOMPARE(steppedRunMs(driver, second, 400), 208);
}

// An animation that ends part way through a step leaves the rest of the
// step to the next, which runs for its own duration. A frame of a stopped
// driver started it again with Qt's clock unset, and the next animation
// took every frame since in its first one (#637: the crosshair's fade ended
// in one frame).
void UiMotionTest::steppedDriverGoesOnPastAnAnimationsEnd() {
    SteppedAnimationDriver driver;
    QVariantAnimation first;
    first.setStartValue(0.0);
    first.setEndValue(1.0);
    first.setDuration(100);
    first.start();
    QVERIFY(driver.step(1000));
    QCOMPARE(first.state(), QAbstractAnimation::Stopped);

    QVariantAnimation second;
    second.setStartValue(0.0);
    second.setEndValue(1.0);
    second.setDuration(200);
    second.start();
    QCOMPARE(steppedRunMs(driver, second, 400), 208);
}

void UiMotionTest::steppedDriverTakesNoRealTimeFromAPause_data() {
    QTest::addColumn<int>("busyMs");
    // Within the 50 ms that Qt hands on, as in
    // steppedDriverTakesNoRealTimeFromBeforeIt.
    QTest::newRow("after 30 ms") << 30;
    QTest::newRow("after 45 ms") << 45;
}

// While only pauses run, such as a list's scroll bar waiting to fade, Qt
// stops the driver and times them on real time; an animation that starts
// beside them took that real time since Qt's last frame, up to 50 ms, in
// its first frame under a driver made before (#1022: a growth of 50 ms
// whole at its second frame of three, and a fade of 100 ms over before its
// seventh). The driver keeps Qt on the test's steps from its start to its
// end, a pause or not.
void UiMotionTest::steppedDriverTakesNoRealTimeFromAPause() {
    QFETCH(int, busyMs);
    SteppedAnimationDriver driver;
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData("import QtQuick\nPauseAnimation { duration: 60000 }", QUrl());
    const std::unique_ptr<QObject> pause(component.create());
    QVERIFY2(pause != nullptr, qPrintable(component.errorString()));
    QVERIFY(QMetaObject::invokeMethod(pause.get(), "start"));
    // Qt starts it over two queued calls.
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    // Not left to the pause's real time, however long the sleep below.
    QVERIFY(driver.isRunning());
    // The thread is busy, or waits for a CPU: no frame meanwhile.
    QTest::qSleep(busyMs);

    QVariantAnimation stepped;
    stepped.setStartValue(0.0);
    stepped.setEndValue(1.0);
    stepped.setDuration(200);
    stepped.start();
    // 200 ms in frames of 16 ms.
    QCOMPARE(steppedRunMs(driver, stepped, 400), 208);
}

// A Qt Quick animation that starts while no other runs moves in the next
// step, as one of Qt Core's does, and runs for its duration: Qt Quick's
// animations have a timer of their own, which joins Qt's clock over a
// second queued call, and the driver runs on for its own animation, which
// is Qt Core's.
void UiMotionTest::steppedDriverRunsAQtQuickAnimationFromItsNextFrame() {
    SteppedAnimationDriver driver;
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData("import QtQuick\n"
                      "QtObject {\n"
                      "    id: root\n"
                      "    property real level: 0\n"
                      "    property NumberAnimation motion: NumberAnimation {\n"
                      "        target: root; property: \"level\"; from: 0; to: 1; duration: 200\n"
                      "    }\n"
                      "}",
                      QUrl());
    const std::unique_ptr<QObject> holder(component.create());
    QVERIFY2(holder != nullptr, qPrintable(component.errorString()));
    auto *motion = holder->property("motion").value<QObject *>();
    QVERIFY(motion != nullptr);
    // No Qt Quick animation left running, nor its timer on Qt's clock.
    QVERIFY(driver.step(32));
    QVERIFY(QMetaObject::invokeMethod(motion, "start"));
    QVERIFY(driver.step(16));
    QVERIFY2(holder->property("level").toDouble() > 0.0, qPrintable(holder->property("level").toString()));
    int ms = 16;
    while (motion->property("running").toBool() && ms < 400) {
        QVERIFY(driver.step(16));
        ms += 16;
    }
    // 200 ms in frames of 16 ms.
    QCOMPARE(ms, 208);
}

void UiMotionTest::queueTrackChangeHandsTheAmberOver_data() {
    QTest::addColumn<bool>("gapless");
    // A track the user starts: the state goes on playing either way.
    QTest::newRow("next") << false;
    // The next track starting at the end of this one, gaplessly.
    QTest::newRow("gapless") << true;
}

// The old row's amber glyph and title fade out as the new row's fade in,
// over the same shortDuration on the same OutCubic curve: the two rows'
// amber never adds up to more than one row's, so no frame shows two fully
// amber rows.
void UiMotionTest::queueTrackChangeHandsTheAmberOver() {
    QFETCH(bool, gapless);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("queueRows", queueRows());
    bridge->setProperty("queueLength", 5);
    playQueueRow(bridge, 1);
    QQuickItem *view = named(window, "playlistView");
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 2) != nullptr; }));
    QQuickItem *pane = named(window, "mainQueuePane");
    QObject *fade = qvariant_cast<QObject *>(pane->property("nowFade"));
    QVERIFY(fade != nullptr);
    QVERIFY(units->shortDuration() > 0);
    QCOMPARE(animationOf(fade)->property("duration").toInt(), units->shortDuration());
    QCOMPARE(easingOf(animationOf(fade)), QEasingCurve::OutCubic);

    const RowLook oldRow = queueRowLook(itemAtIndex(view, 1));
    const RowLook newRow = queueRowLook(itemAtIndex(view, 2));
    QCOMPARE(colorOf(oldRow.title), nowHex(window));
    QVERIFY(!oldRow.fadingGlyph->isVisible());

    if (gapless) {
        // The backend moves on in one step: index and path together.
        bridge->setProperty("playingQueueIndex", 2);
        bridge->setProperty("currentTrackPath", queuePath(2));
    } else {
        playQueueRow(bridge, 2);
    }

    // At once, before a frame: the old row is amber, the new one not yet.
    QVERIFY(animationOf(fade)->property("running").toBool());
    QVERIFY(oldRow.fadingGlyph->isVisible());
    QCOMPARE(oldRow.fadingGlyph->property("source").toString(), QStringLiteral("media-playback-start"));
    QCOMPARE(colorOf(oldRow.fadingGlyph), nowHex(window));
    QCOMPARE(oldRow.fadingGlyph->opacity(), 1.0);
    QCOMPARE(colorOf(oldRow.title), nowHex(window));
    QVERIFY(colorOf(newRow.title) != nowHex(window));
    QCOMPARE(colorOf(newRow.glyph), nowHex(window));
    QCOMPARE(newRow.glyph->opacity(), 0.0);
    QVERIFY(!newRow.fadingGlyph->isVisible());
    // The weights go with the amber, not the state: the new row is not
    // semibold in the text colour, nor the old one regular in amber.
    QCOMPARE(titleWeight(newRow), QFont::Normal);
    QCOMPARE(titleWeight(oldRow), QFont::DemiBold);
    QVERIFY(!oldRow.glyph->isVisible());

    // Every frame of the hand-over: the glyphs' opacities add up to one,
    // and so do the titles' shares of the amber, so never are two rows
    // fully amber.
    const QColor now(nowHex(window));
    const QColor plain = qvariant_cast<QObject *>(window->property("uiPalette"))
        ->property("text").value<QColor>();
    // How far a title is from the text colour towards the amber, 0 to 1,
    // along the channel where the two differ most.
    const auto amberShare = [&](QQuickItem *title) {
        const QColor color = title->property("color").value<QColor>();
        const qreal channels[3][3] = {{plain.redF(), now.redF(), color.redF()},
                                      {plain.greenF(), now.greenF(), color.greenF()},
                                      {plain.blueF(), now.blueF(), color.blueF()}};
        int widest = 0;
        for (int channel = 1; channel < 3; ++channel) {
            if (std::abs(channels[channel][1] - channels[channel][0])
                > std::abs(channels[widest][1] - channels[widest][0])) {
                widest = channel;
            }
        }
        return (channels[widest][2] - channels[widest][0]) / (channels[widest][1] - channels[widest][0]);
    };
    // Whether a title's weight agrees with its colour in this frame: it is
    // semibold while it is mostly amber and regular while it is mostly the
    // text colour, so the two change in the same frame.
    const auto weightFollowsAmber = [&](const RowLook &row) {
        const qreal share = amberShare(row.title);
        return titleWeight(row) == QFont::DemiBold ? share >= 0.48 : share <= 0.52;
    };
    QVERIFY(weightFollowsAmber(oldRow) && weightFollowsAmber(newRow));
    int frames = 0;
    qreal worstGlyphs = 0;
    qreal worstTitles = 0;
    int weightMismatches = 0;
    QVERIFY(QTest::qWaitFor([&]() {
        if (!animationOf(fade)->property("running").toBool()) {
            return true;
        }
        ++frames;
        worstGlyphs = std::max(worstGlyphs,
                               std::abs(oldRow.fadingGlyph->opacity() + newRow.glyph->opacity() - 1.0));
        worstTitles = std::max(worstTitles, amberShare(oldRow.title) + amberShare(newRow.title) - 1.0);
        weightMismatches += (weightFollowsAmber(oldRow) ? 0 : 1) + (weightFollowsAmber(newRow) ? 0 : 1);
        return false;
    }, 2000));
    QVERIFY(frames > 0);
    QVERIFY2(worstGlyphs < 0.02, qPrintable(QString::number(worstGlyphs)));
    QVERIFY2(worstTitles < 0.03, qPrintable(QString::number(worstTitles)));
    QCOMPARE(weightMismatches, 0);

    // Then the old row is plain, the new one wholly amber, and nothing runs.
    QVERIFY(!oldRow.fadingGlyph->isVisible());
    QVERIFY(colorOf(oldRow.title) != nowHex(window));
    QVERIFY(fade->property("target").isNull() || !fade->property("target").value<QJSValue>().isObject());
    QCOMPARE(colorOf(newRow.title), nowHex(window));
    QCOMPARE(newRow.glyph->opacity(), 1.0);
    QCOMPARE(titleWeight(newRow), QFont::DemiBold);
    QCOMPARE(titleWeight(oldRow), QFont::Normal);
}

// Repeat-One plays the same row again: it stays amber, nothing fades.
void UiMotionTest::queueRepeatOneKeepsTheRowAmber() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("queueRows", queueRows());
    bridge->setProperty("queueLength", 5);
    bridge->setProperty("repeatMode", 1);
    playQueueRow(bridge, 3);
    QQuickItem *view = named(window, "playlistView");
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 3) != nullptr; }));
    QObject *fade = qvariant_cast<QObject *>(named(window, "mainQueuePane")->property("nowFade"));

    // The backend says the same track again, as at the start of a repeat.
    playQueueRow(bridge, 3);
    const RowLook row = queueRowLook(itemAtIndex(view, 3));
    QCOMPARE(colorOf(row.title), nowHex(window));
    QVERIFY(row.glyph->isVisible());
    QVERIFY(!row.fadingGlyph->isVisible());
    QVERIFY(!animationOf(fade)->property("running").toBool());
}

// A selected row's place to play next keeps the step it takes under the
// pointer while the row's hover tint fades out after the pointer leaves:
// the resting blue, at once, stood at 4.35:1 on the fading tint on dark.
// Once the tint is gone, it is the selected row's blue.
void UiMotionTest::queuePlayNextPlaceKeepsItsHoverStepWhileTheHoverFades() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QVERIFY(units->shortDuration() > 0);
    QVariantList rows = queueRows();
    QVariantMap marked = rows.at(1).toMap();
    marked.insert(QStringLiteral("playNext"), 1);
    rows[1] = marked;
    bridge->setProperty("queueRows", rows);
    bridge->setProperty("queueLength", 5);
    bridge->setProperty("playNextCount", 1);
    QQuickItem *view = named(window, "playlistView");
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 1) != nullptr; }));
    QQuickItem *row = itemAtIndex(view, 1);
    QQuickItem *place = nullptr;
    QQuickItem *hoverTint = nullptr;
    QVERIFY(QTest::qWaitFor([&]() {
        place = itemNamed(row, QStringLiteral("queueRowPlayNext"));
        hoverTint = itemNamed(row, QStringLiteral("rowBackgroundHover"));
        return place != nullptr && place->isVisible() && hoverTint != nullptr;
    }));
    auto *palette = qvariant_cast<QObject *>(window->property("uiPalette"));
    const auto token = [palette](const char *name) { return hex(palette->property(name).value<QColor>()); };
    QObject *controller = window->findChild<QObject *>(QStringLiteral("queueController"));
    QVERIFY(controller != nullptr);
    QVERIFY(QMetaObject::invokeMethod(controller, "setSelectedIndices", Q_ARG(QVariant, QVariant(QVariantList{1}))));

    const QPointF rowMiddle = row->mapToScene(QPointF(row->width() / 2, row->height() / 2));
    QTest::mouseMove(window, rowMiddle.toPoint());
    QVERIFY(QTest::qWaitFor([&]() { return hoverTint->opacity() == 1.0; }));
    QCOMPARE(colorOf(place), token("playNextSelectedHovered"));

    QTest::mouseMove(window, QPoint(window->width() / 2, 4));
    QVERIFY(hoverTint->isVisible() && hoverTint->opacity() > 0);
    int fadingFrames = 0;
    QVERIFY(QTest::qWaitFor([&]() {
        if (!hoverTint->isVisible()) {
            return true;
        }
        ++fadingFrames;
        return colorOf(place) != token("playNextSelectedHovered");
    }, 2000));
    QVERIFY(!hoverTint->isVisible());
    QVERIFY(fadingFrames > 0);
    QCOMPARE(colorOf(place), token("playNextSelected"));
}

// A queue edit that moves the playing row changes its index but not the
// track: no other row takes its amber, not even for a moment.
void UiMotionTest::queueEditsMovingThePlayingRowFadeNothing() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("queueRows", queueRows());
    bridge->setProperty("queueLength", 5);
    playQueueRow(bridge, 3);
    QQuickItem *view = named(window, "playlistView");
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 4) != nullptr; }));

    // Row 1 is removed: the playing track is row 2 now, and row 3 is the
    // track that followed it.
    QVariantList rows = queueRows();
    rows.removeAt(1);
    bridge->setProperty("queueRows", rows);
    bridge->setProperty("queueLength", 4);
    bridge->setProperty("playingQueueIndex", 2);
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 3) != nullptr; }));
    for (int index = 0; index < 4; ++index) {
        QVERIFY2(!queueRowLook(itemAtIndex(view, index)).fadingGlyph->isVisible(),
                 qPrintable(QStringLiteral("row %1 fades").arg(index)));
    }
    QCOMPARE(colorOf(queueRowLook(itemAtIndex(view, 2)).title), nowHex(window));
}

// The tree hands the amber over as the queue does: the new track row at
// once, the old one fading; a collapsed album that held the old track
// fades its mark out.
void UiMotionTest::treeTrackChangeHandsTheAmberOver() {
    LibraryTreeModel libraryModel;
    showTree(libraryModel, {kArtistKey, kAlbumAKey});
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    QObject *bridge = bridgeOf(window);
    playTreeTrack(bridge, kTrackA1, kAlbumAKey);
    QVERIFY(QTest::qWaitFor([&]() { return libraryRowWithPath(window, kTrackA2) != nullptr; }));
    QQuickItem *pane = named(window, "libraryPane");
    QObject *fade = qvariant_cast<QObject *>(pane->property("nowFade"));
    QVERIFY(fade != nullptr);
    Kirigami::Platform::Units *units = unitsOf(window);
    QVERIFY(units != nullptr);
    QCOMPARE(animationOf(fade)->property("duration").toInt(), units->shortDuration());
    QCOMPARE(easingOf(animationOf(fade)), QEasingCurve::OutCubic);

    const RowLook first = libraryRowLook(libraryRowWithPath(window, kTrackA1));
    const RowLook second = libraryRowLook(libraryRowWithPath(window, kTrackA2));
    QCOMPARE(colorOf(first.title), nowHex(window));

    // The next track of the album: its row is amber at once. The backend
    // names the rows that hold it with its metadata, after its path.
    bridge->setProperty("currentTrackPath", kTrackA2);
    bridge->setProperty("currentTrackTreeKeys", QStringList{});
    QCOMPARE(colorOf(second.title), nowHex(window));
    QVERIFY(second.glyph->isVisible());
    QVERIFY(!second.fadingGlyph->isVisible());
    QVERIFY(first.fadingGlyph->isVisible());
    QCOMPARE(first.fadingGlyph->opacity(), 1.0);
    QCOMPARE(colorOf(first.title), nowHex(window));
    // The weights go with the amber: the new row semibold at once, as it is
    // amber at once, and the old one semibold while it is mostly amber.
    QCOMPARE(titleWeight(second), QFont::DemiBold);
    QCOMPARE(titleWeight(first), QFont::DemiBold);
    QQuickItem *firstTitle = first.title;
    int weightMismatches = 0;
    bridge->setProperty("currentTrackTreeKeys", QStringList{kArtistKey, kAlbumAKey});
    QVERIFY(QTest::qWaitFor([&]() {
        if (!animationOf(fade)->property("running").toBool()) {
            return true;
        }
        const qreal amber = firstTitle->property("amber").toReal();
        const bool semibold = titleWeight(first) == QFont::DemiBold;
        weightMismatches += semibold == (amber >= 0.5) ? 0 : 1;
        return false;
    }));
    QCOMPARE(weightMismatches, 0);
    QVERIFY(!first.fadingGlyph->isVisible());
    QVERIFY(colorOf(first.title) != nowHex(window));
    QCOMPARE(titleWeight(first), QFont::Normal);

    // Album B is collapsed and holds the next track: its name is amber,
    // with no glyph on the row. Then Album A plays again, and Album B's name
    // fades back, its weight with its colour, as a track row's does.
    QQuickItem *albumB = libraryRowWithKey(window, kAlbumBKey);
    QVERIFY(albumB != nullptr);
    playTreeTrack(bridge, kTrackB1, kAlbumBKey);
    const RowLook album = libraryRowLook(albumB);
    QVERIFY(itemNamed(albumB, QStringLiteral("libraryRowNowMark")) == nullptr);
    QCOMPARE(colorOf(album.title), nowHex(window));
    QCOMPARE(titleWeight(album), QFont::DemiBold);
    QVERIFY(!album.glyph->isVisible());
    QVERIFY(finish(animationOf(fade)));
    playTreeTrack(bridge, kTrackA1, kAlbumAKey);
    QVERIFY(animationOf(fade)->property("running").toBool());
    QCOMPARE(colorOf(album.title), nowHex(window));
    QVERIFY(!album.glyph->isVisible());
    QVERIFY(!album.fadingGlyph->isVisible());
    QCOMPARE(colorOf(libraryRowLook(libraryRowWithPath(window, kTrackA1)).title), nowHex(window));
    QQuickItem *albumTitle = album.title;
    weightMismatches = 0;
    bool faded = false;
    QVERIFY(QTest::qWaitFor([&]() {
        if (!animationOf(fade)->property("running").toBool()) {
            return true;
        }
        const qreal amber = albumTitle->property("amber").toReal();
        faded = faded || (amber > 0 && amber < 1);
        weightMismatches += (titleWeight(album) == QFont::DemiBold) == (amber >= 0.5) ? 0 : 1;
        return false;
    }));
    QVERIFY(faded);
    QCOMPARE(weightMismatches, 0);
    QVERIFY(colorOf(album.title) != nowHex(window));
    QCOMPARE(titleWeight(album), QFont::Normal);
}

// A track opened by another path than the library holds it under, as when
// a link in the library folder leads to its album, is the library's row
// once the backend names that path (#588). Finding it later is no track
// change: nothing fades. The next track fades the row out as usual.
void UiMotionTest::treeMarksATrackTheLibraryHoldsThroughALink() {
    LibraryTreeModel libraryModel;
    showTree(libraryModel, {kArtistKey, kAlbumAKey});
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    QObject *bridge = bridgeOf(window);
    QVERIFY(QTest::qWaitFor([&]() { return libraryRowWithPath(window, kTrackA1) != nullptr; }));
    QObject *fade = qvariant_cast<QObject *>(named(window, "libraryPane")->property("nowFade"));
    QVERIFY(fade != nullptr);
    QQuickItem *rowItem = libraryRowWithPath(window, kTrackA1);
    const RowLook row = libraryRowLook(rowItem);

    const QString linkTarget = QStringLiteral("/elsewhere/Album A/01.flac");
    bridge->setProperty("currentTrackPath", linkTarget);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QVERIFY(!rowItem->property("isNow").toBool());
    QVERIFY(colorOf(row.title) != nowHex(window));

    bridge->setProperty("currentTrackLibraryPath", kTrackA1);
    bridge->setProperty("currentTrackTreeKeys", QStringList{kArtistKey, kAlbumAKey});
    QVERIFY(rowItem->property("isNow").toBool());
    QCOMPARE(colorOf(row.title), nowHex(window));
    QVERIFY(row.glyph->isVisible());
    QVERIFY(!animationOf(fade)->property("running").toBool());

    // The next track, which the library does not hold yet as far as the
    // backend has said.
    bridge->setProperty("currentTrackPath", QStringLiteral("/elsewhere/Album A/02.flac"));
    bridge->setProperty("currentTrackLibraryPath", QString());
    bridge->setProperty("currentTrackTreeKeys", QStringList{});
    QVERIFY(!rowItem->property("isNow").toBool());
    QVERIFY(animationOf(fade)->property("running").toBool());
    QVERIFY(row.fadingGlyph->isVisible());
    QVERIFY(finish(animationOf(fade)));
    QVERIFY(colorOf(row.title) != nowHex(window));
}

// The tree reuses its rows: a row that comes back for another track never
// shows the fade of the track it showed, nor a transition's leftovers.
void UiMotionTest::reusedTreeRowsShowNoStaleFade() {
    LibraryTreeModel libraryModel;
    showTree(libraryModel, {kArtistKey, kAlbumAKey});
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    QObject *bridge = bridgeOf(window);
    playTreeTrack(bridge, kTrackA1, kAlbumAKey);
    QVERIFY(QTest::qWaitFor([&]() { return libraryRowWithPath(window, kTrackA2) != nullptr; }));
    QObject *controller = qvariant_cast<QObject *>(named(window, "libraryPane")->property("controller"));
    QObject *fade = qvariant_cast<QObject *>(named(window, "libraryPane")->property("nowFade"));

    // A1's amber fades; Album A closes while it does, and Album B opens in
    // its rows.
    playTreeTrack(bridge, kTrackB1, kAlbumBKey);
    QVERIFY(animationOf(fade)->property("running").toBool());
    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumBKey));
    QVERIFY(QTest::qWaitFor([&]() { return libraryRowWithPath(window, kTrackB1) != nullptr; }));
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(QTest::qWaitFor([&]() { return rowsSettled(view, view->property("count").toInt()); }));
    for (int index = 0; index < view->property("count").toInt(); ++index) {
        QQuickItem *row = itemAtIndex(view, index);
        QVERIFY(row != nullptr);
        QCOMPARE(row->opacity(), 1.0);
        QCOMPARE(row->z(), 1.0);
        const bool fadingA1 = row->property("trackPathResolved").toString() == kTrackA1;
        QVERIFY2(fadingA1 || !libraryRowLook(row).fadingGlyph->isVisible(),
                 qPrintable(QStringLiteral("row %1 shows a fade").arg(index)));
    }
    QCOMPARE(colorOf(libraryRowLook(libraryRowWithPath(window, kTrackB1)).title), nowHex(window));
}

void UiMotionTest::nowPlayingNextTrackOfAnAlbumFadesOnlyWhatChanges_data() {
    QTest::addColumn<bool>("narrow");
    QTest::newRow("wide") << false;
    QTest::newRow("narrow") << true;
}

// The next track of the same album: the cover stays, and of the lines only
// what changes fades, in place, over shortDuration: the title, and the
// track number in the details, between "Track" and "of 2", which stay still
// with the year and the genre. What changes cross-fades, the text before
// going out as the playing track's comes in, on one progress. The artist and
// the album stay at full opacity in every frame, and no edge cuts a glyph.
void UiMotionTest::nowPlayingNextTrackOfAnAlbumFadesOnlyWhatChanges() {
    QFETCH(bool, narrow);
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("currentTrackPath", kTrackA1);
    bridge->setProperty("currentTrackTitle", QStringLiteral("First"));
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Album A"));
    bridge->setProperty("currentTrackYear", 2005);
    bridge->setProperty("currentTrackGenre", QStringLiteral("Classical"));
    bridge->setProperty("currentTrackNumber", 1);
    bridge->setProperty("currentTrackTotal", 2);
    bridge->setProperty("currentTrackCoverPath", steadyCover());
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(panel->property("layoutMode").toString(),
                 narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(allLinesStill(panel));
    QTRY_VERIFY(panelLine(panel, narrow ? QStringLiteral("NarrowDetails") : QStringLiteral("Details")).line()->width() > 0);

    const QString title = narrow ? QStringLiteral("NarrowTitle") : QStringLiteral("Title");
    const QString details = narrow ? QStringLiteral("NarrowDetails") : QStringLiteral("Details");
    const QStringList stillDetails = narrow
        ? QStringList{QStringLiteral("Classical · Track"), QStringLiteral("of 2")}
        : QStringList{QStringLiteral("2005 · Classical · Track"), QStringLiteral("of 2")};
    const QStringList stillLines = narrow
        ? QStringList{QStringLiteral("NarrowArtist"), QStringLiteral("NarrowAlbum")}
        : QStringList{QStringLiteral("ArtistAlbum")};
    QString failure;
    // The frames the window drew while the fade ran, and the looks
    // checked, at those frames and at the points the test sets.
    int frames = 0;
    int checks = 0;
    const auto checkFrame = [&]() {
        if (!failure.isEmpty() || !handover->property("running").toBool()) {
            return;
        }
        ++checks;
        for (const QString &name : stillLines) {
            if (!lineStill(panel, name)) {
                failure = QStringLiteral("%1 is not still in check %2").arg(name).arg(checks);
            }
        }
        for (const QString &name : {title, details}) {
            const PanelLine line = panelLine(panel, name);
            // In sequence: out, then in, over shortDuration,
            // each from whole.
            const double at = panel->property("handover").toDouble();
            if (std::abs(line.incomingOpacity() - linesIn(panel, at)) > 1e-9
                || std::abs(line.outgoingOpacity() - linesOut(panel, at)) > 1e-9) {
                failure = QStringLiteral("%1 fades in at %2 and out at %3 in check %4")
                              .arg(name).arg(line.incomingOpacity()).arg(line.outgoingOpacity()).arg(checks);
            }
        }
        const PanelLine titleLine = panelLine(panel, title);
        if (titleLine.fades() && !titleLine.stillTexts().isEmpty()) {
            failure = QStringLiteral("the title keeps %1 still").arg(titleLine.stillTexts().join(QLatin1Char('|')));
        }
        const PanelLine detailsLine = panelLine(panel, details);
        if (detailsLine.fades() && detailsLine.stillTexts() != stillDetails) {
            failure = QStringLiteral("the details keep %1 still").arg(detailsLine.stillTexts().join(QLatin1Char('|')));
        }
        for (const QString &name : {title, details}) {
            const QString cut = cutGlyph(panelLine(panel, name));
            if (!cut.isEmpty()) {
                failure = name + QStringLiteral(": ") + cut;
            }
        }
    };
    FrameSampler connection(window, [&]() {
        if (handover->property("running").toBool()) {
            ++frames;
        }
        checkFrame();
    });

    // As BridgeClient tells it: the path, then the metadata.
    bridge->setProperty("currentTrackPath", kTrackA2);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Second"));
    bridge->setProperty("currentTrackNumber", 2);

    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->shortDuration());
    QCOMPARE(easingOf(handover), QEasingCurve::Linear);
    // The playing track's lines, coming in; the track before's going out
    // where they differ.
    const PanelLine titleLine = panelLine(panel, title);
    const PanelLine detailsLine = panelLine(panel, details);
    QCOMPARE(titleLine.text(), QStringLiteral("Second"));
    QVERIFY(titleLine.fades());
    QCOMPARE(titleLine.outgoingText(), QStringLiteral("First"));
    QVERIFY(detailsLine.fades());
    QCOMPARE(detailsLine.text(),
             narrow ? QStringLiteral("Classical · Track 2 of 2") : QStringLiteral("2005 · Classical · Track 2 of 2"));
    QCOMPARE(detailsLine.outgoingText(),
             narrow ? QStringLiteral("Classical · Track 1 of 2") : QStringLiteral("2005 · Classical · Track 1 of 2"));
    QCOMPARE(detailsLine.stillTexts(), stillDetails);
    for (const QString &name : stillLines) {
        QVERIFY2(lineStill(panel, name), qPrintable(name));
    }
    QVERIFY(!itemNamed(panel, QStringLiteral("albumArtOutgoing"))->isVisible());

    // Along the way, as the fade stands at each point of it, and as the
    // window draws it there: held there, a frame comes whatever the load.
    // The test asks for it, as a point can draw what the one before drew.
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    for (const double at : {0.25, 0.5, 0.75}) {
        const int framesBefore = frames;
        panel->setProperty("handover", at);
        window->update();
        checkFrame();
        QVERIFY(QTest::qWaitFor([&]() { return frames > framesBefore; }));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QCOMPARE(titleLine.outgoingOpacity(), linesOut(panel, at));
        QCOMPARE(detailsLine.outgoingOpacity(), linesOut(panel, at));
        QCOMPARE(titleLine.incomingOpacity(), linesIn(panel, at));
        QCOMPARE(detailsLine.incomingOpacity(), linesIn(panel, at));
    }
    panel->setProperty("handover", 0.0);
    connection.stop();
    QVERIFY(frames > 0);
    // Then every frame of it, on the test's time.
    SteppedAnimationDriver driver;
    QVERIFY(QMetaObject::invokeMethod(handover, "resume"));
    QVERIFY(framesToEnd(driver, window, handover, checkFrame));
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(allLinesStill(panel));

    // Metadata that comes later changes the lines in place.
    bridge->setProperty("currentTrackGenre", QStringLiteral("Baroque"));
    QVERIFY(!handover->property("running").toBool());
    QCOMPARE(detailsLine.text(),
             narrow ? QStringLiteral("Baroque · Track 2 of 2") : QStringLiteral("2005 · Baroque · Track 2 of 2"));
    QVERIFY(allLinesStill(panel));

    // Repeat-One: the same track again, its metadata told again, fades
    // nothing.
    bridge->setProperty("currentTrackPath", kTrackA2);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Second"));
    bridge->setProperty("currentTrackNumber", 2);
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(allLinesStill(panel));
}

// Another album: every line that differs fades with the cover over
// longDuration, the cover and the lines cross-fading over all of it; the
// artist both share
// stays still, and the details, whose year and number change, fade whole.
void UiMotionTest::nowPlayingCrossFadesCoverAndTextForAnotherAlbum() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("currentTrackPath", kTrackA2);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Second"));
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Album A"));
    bridge->setProperty("currentTrackYear", 2005);
    bridge->setProperty("currentTrackNumber", 2);
    bridge->setProperty("currentTrackCoverPath", covers.first);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_VERIFY(panelLine(panel, QStringLiteral("ArtistAlbum")).line()->width() > 0);
    QVERIFY(grown(panel));

    bridge->setProperty("currentTrackPath", kTrackB1);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Third"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Album B"));
    bridge->setProperty("currentTrackYear", 2007);
    bridge->setProperty("currentTrackNumber", 1);
    bridge->setProperty("currentTrackCoverPath", covers.second);

    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->longDuration());
    QCOMPARE(easingOf(handover), QEasingCurve::Linear);
    QQuickItem *outgoingCover = itemNamed(panel, QStringLiteral("albumArtOutgoing"));
    QVERIFY(outgoingCover->isVisible());
    // Every point of the fade: the cover on its curve, every line on its.
    const auto onTheCurves = [&](double at) {
        for (const QString &name : kWideLines) {
            const PanelLine line = panelLine(panel, name);
            if (!sameOpacity(line.outgoingOpacity(), linesOut(panel, at))
                || !sameOpacity(line.incomingOpacity(), linesIn(panel, at))) {
                return false;
            }
        }
        return sameOpacity(outgoingCover->opacity(), coversOut(at));
    };
    QVERIFY(onTheCurves(0.0));
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    for (const double at : {0.25, 0.5, 0.75}) {
        panel->setProperty("handover", at);
        QVERIFY2(onTheCurves(at), qPrintable(QString::number(at)));
    }
    panel->setProperty("handover", 0.25);
    QCOMPARE(textOf(panel, "nowPlayingOutgoingTitle"), QStringLiteral("Second"));
    QCOMPARE(textOf(panel, "nowPlayingOutgoingArtistAlbum"), QStringLiteral("Artist A — Album A"));
    QCOMPARE(textOf(panel, "nowPlayingOutgoingDetails"), QStringLiteral("2005 · Track 2"));
    QCOMPARE(panelLine(panel, QStringLiteral("Title")).stillTexts(), QStringList());
    // The year and the number change, in two places: the line fades whole,
    // with nothing between them left alone.
    QCOMPARE(panelLine(panel, QStringLiteral("Details")).stillTexts(), QStringList());
    QCOMPARE(panelLine(panel, QStringLiteral("Details")).incomingWindows(),
             (QList<Window>{{0.0, panelLine(panel, QStringLiteral("Details")).line()->width()}}));
    // Only the album changes, and most of the line stays: the artist stays
    // still.
    QCOMPARE(panelLine(panel, QStringLiteral("ArtistAlbum")).stillTexts(), QStringList{QStringLiteral("Artist A —")});
    QVERIFY(finish(handover));
    QVERIFY(!outgoingCover->isVisible());
    QVERIFY(allLinesStill(panel));
}

// A line of the track change that was still and comes to differ while the
// others fade (its metadata comes late) joins the fade: the line before
// fades out from full opacity, the lines fading go on from where they are,
// and nothing jumps.
void UiMotionTest::nowPlayingLineThatComesToDifferJoinsTheFade() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"));
    // Laid out: a line draws what fades in pieces of its width.
    QTRY_VERIFY(panelLine(panel, QStringLiteral("Title")).line()->width() > 0);
    showTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"));
    QVERIFY(handover->property("running").toBool());
    const PanelLine title = panelLine(panel, QStringLiteral("Title"));
    const PanelLine artistAlbum = panelLine(panel, QStringLiteral("ArtistAlbum"));
    // Part of the way.
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.2);
    QCOMPARE(title.outgoingOpacity(), linesOut(panel, 0.2));
    QVERIFY(title.outgoingOpacity() > 0.0);
    QVERIFY(lineStill(panel, QStringLiteral("ArtistAlbum")));
    const double titleBefore = title.outgoingOpacity();

    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist B"));
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->shortDuration());
    QCOMPARE(panel->property("handover").toDouble(), 0.0);
    // At once: the line before shows whole, as the line did; the title
    // where it was.
    QVERIFY(artistAlbum.fades());
    QCOMPARE(artistAlbum.outgoingOpacity(), 1.0);
    QCOMPARE(artistAlbum.incomingOpacity(), 0.0);
    QCOMPARE(artistAlbum.stillTexts(), QStringList());
    QCOMPARE(artistAlbum.outgoingText(), QStringLiteral("Artist A — Album A"));
    QCOMPARE(artistAlbum.text(), QStringLiteral("Artist B — Album A"));
    QCOMPARE(title.outgoingOpacity(), titleBefore);
    QCOMPARE(title.outgoingText(), QStringLiteral("First"));

    // Then each goes one way only, on its curve, to the playing track.
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    double titleOut = titleBefore;
    double albumOut = 1.0;
    for (const double at : {0.25, 0.5, 0.9}) {
        panel->setProperty("handover", at);
        const double nextTitle = title.outgoingOpacity();
        const double nextLine = artistAlbum.outgoingOpacity();
        QVERIFY(nextTitle <= titleOut);
        QVERIFY(nextLine < albumOut || nextLine == 0.0);
        // The title on from where it was, not from the top again.
        QCOMPARE(nextTitle, lineOut(panel, titleBefore, at));
        QCOMPARE(title.incomingOpacity(), lineIn(panel, titleBefore, 0.0, at));
        QCOMPARE(nextLine, linesOut(panel, at));
        QCOMPARE(artistAlbum.incomingOpacity(), linesIn(panel, at));
        titleOut = nextTitle;
        albumOut = nextLine;
    }
    QVERIFY(finish(handover));
    QVERIFY(allLinesStill(panel));
}

void UiMotionTest::nowPlayingStillFieldThatChangesLateFadesFromWhole_data() {
    QTest::addColumn<QString>("genre");
    QTest::newRow("as long") << QStringLiteral("Jazz");
    QTest::newRow("much longer") << QStringLiteral("Progressive Electronic Ambient");
}

// A field that stayed still while the rest of its line fades, and that the
// playing track's metadata changes later, fades out from full opacity, as
// it showed, and so does all else that stayed still: the line now changes
// in two places, so it fades whole, with no word left alone. What stayed
// still does not take on the rest's progress, and nothing jumps. The
// playing track's text fades in as one, from nothing, as all that goes out
// goes, so none of its glyphs is cut where the line before's pieces are,
// however long its new field.
void UiMotionTest::nowPlayingStillFieldThatChangesLateFadesFromWhole() {
    QFETCH(QString, genre);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(1500);
    bridge->setProperty("currentTrackYear", 2005);
    bridge->setProperty("currentTrackGenre", QStringLiteral("Rock"));
    bridge->setProperty("currentTrackNumber", 1);
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"));
    const PanelLine details = panelLine(panel, QStringLiteral("Details"));
    QTRY_VERIFY(details.line()->width() > 0);

    bridge->setProperty("currentTrackPath", kTrackA2);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Second"));
    bridge->setProperty("currentTrackNumber", 2);
    QVERIFY(details.fades());
    QCOMPARE(details.stillTexts(), QStringList{QStringLiteral("2005 · Rock · Track")});
    // Past the line before's going out: the number before gone, the next
    // coming in.
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.6);
    const double numberLeft = linesOut(panel, 0.6);
    const double numberIn = linesIn(panel, 0.6);
    QVERIFY(numberLeft == 0.0 && numberIn > 0.0 && numberIn < 1.0);
    const QFontMetricsF metrics(details.font());
    const double inGenre = metrics.horizontalAdvance(QStringLiteral("2005 · R"));
    const double inTrack = metrics.horizontalAdvance(QStringLiteral("2005 · Rock · Tr"));
    const double inNumber = (metrics.horizontalAdvance(QStringLiteral("2005 · Rock · Track "))
                             + metrics.horizontalAdvance(QStringLiteral("2005 · Rock · Track 1"))) / 2;
    QCOMPARE(details.opacitiesAt(inGenre), std::make_pair(1.0, 1.0));
    QCOMPARE(details.opacitiesAt(inTrack), std::make_pair(1.0, 1.0));
    QCOMPARE(details.opacitiesAt(inNumber), std::make_pair(numberLeft, numberIn));
    QCOMPARE(details.opacitiesAt(metrics.horizontalAdvance(QStringLiteral("20"))), std::make_pair(1.0, 1.0));

    // The file's genre replaces the queue's.
    bridge->setProperty("currentTrackGenre", genre);
    QCOMPARE(details.text(), QStringLiteral("2005 · %1 · Track 2").arg(genre));
    QCOMPARE(details.outgoingText(), QStringLiteral("2005 · Rock · Track 2"));
    // At once: the year, the genre before and "Track" after it show whole,
    // as they did, and fade out from there; the playing track's number,
    // which had begun to come in, goes on from where it was, in a layer of
    // its own: the playing track's text then comes in again, from nothing,
    // as one, once all of that has gone.
    const double inYear = metrics.horizontalAdvance(QStringLiteral("20"));
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(panel->property("handover").toDouble(), 0.0);
    QCOMPARE(details.opacitiesAt(inYear), std::make_pair(1.0, 0.0));
    QCOMPARE(details.opacitiesAt(inGenre), std::make_pair(1.0, 0.0));
    QCOMPARE(details.opacitiesAt(inTrack), std::make_pair(1.0, 0.0));
    QCOMPARE(details.opacitiesAt(inNumber), std::make_pair(numberIn, 0.0));
    const QList<Drawn> number = drawnAt(details, inNumber);
    QCOMPARE(number.size(), 1);
    QCOMPARE(number.at(0).glyph, QLatin1Char('2'));
    QCOMPARE(number.at(0).opacity, numberIn);
    // Nothing stays still: the playing track's text comes in as one, and
    // the line before's pieces are cut only in its own gaps.
    QCOMPARE(details.stillTexts(), QStringList());
    QCOMPARE(itemsNamed(details.line(), QStringLiteral("nowPlayingIncomingDetails")).size(), 1);
    QCOMPARE(details.incomingWindows(), (QList<Window>{{0.0, details.line()->width()}}));
    // The playing track's line before, whole where it stayed still and at
    // where its number had come in to elsewhere.
    QCOMPARE(details.parts().size(), 2);
    QVERIFY2(cutGlyph(details).isEmpty(), qPrintable(cutGlyph(details)));

    // Then each goes on, on its curve, out, then the playing track's in.
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    for (const double at : {0.25, 0.6}) {
        panel->setProperty("handover", at);
        QCOMPARE(details.opacitiesAt(inYear), std::make_pair(linesOut(panel, at), linesIn(panel, at)));
        QCOMPARE(details.opacitiesAt(inGenre), std::make_pair(linesOut(panel, at), linesIn(panel, at)));
        QCOMPARE(details.opacitiesAt(inTrack), std::make_pair(linesOut(panel, at), linesIn(panel, at)));
        QCOMPARE(details.opacitiesAt(inNumber), std::make_pair(numberIn * linesOut(panel, at), linesIn(panel, at)));
    }
    QVERIFY(finish(handover));
    QVERIFY(allLinesStill(panel));
}

// A line with right-to-left text is not laid out from the left: none of it
// stays still, and the whole of it fades out, then in, as one.
void UiMotionTest::nowPlayingRightToLeftLineFadesWhole() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setLongDuration(1500);
    // An artist named in Hebrew, with two albums of different lengths.
    bridge->setProperty("currentTrackArtist", QStringLiteral("להקת הים"));
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("שירים"));
    const PanelLine artistAlbum = panelLine(panel, QStringLiteral("ArtistAlbum"));
    QTRY_VERIFY(artistAlbum.line()->width() > 0);

    showTrack(bridge, kTrackB1, QStringLiteral("Third"), QStringLiteral("שירים ארוכים מן הים"));
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(artistAlbum.outgoingText(), QStringLiteral("להקת הים — שירים"));
    QCOMPARE(artistAlbum.text(), QStringLiteral("להקת הים — שירים ארוכים מן הים"));
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    for (const double at : {0.0, 0.3, 0.7}) {
        panel->setProperty("handover", at);
        QCOMPARE(artistAlbum.stillWindows(), QList<Window>());
        const QList<QQuickItem *> parts = artistAlbum.parts();
        QCOMPARE(parts.size(), 1);
        QCOMPARE(parts.first()->x(), 0.0);
        QCOMPARE(parts.first()->width(), artistAlbum.line()->width());
        QCOMPARE(parts.first()->opacity(), linesOut(panel, at));
        QCOMPARE(artistAlbum.incomingWindows(), (QList<Window>{{0.0, artistAlbum.line()->width()}}));
        QCOMPARE(artistAlbum.incomingOpacity(), linesIn(panel, at));
    }
    QVERIFY(finish(handover));
    QVERIFY(allLinesStill(panel));
}

// A line that comes to have right-to-left text while it fades is not laid
// out from the left any more: none of it stays still. What it showed goes
// out, from the opacity it had, the start that showed whole from there, and
// the playing track's text comes in as one, from nothing, once it has gone.
void UiMotionTest::nowPlayingLineThatTurnsRightToLeftFadesInWhole() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"));
    const PanelLine artistAlbum = panelLine(panel, QStringLiteral("ArtistAlbum"));
    QTRY_VERIFY(artistAlbum.line()->width() > 0);
    showTrack(bridge, kTrackB1, QStringLiteral("Third"), QStringLiteral("Album Bee"));
    QCOMPARE(artistAlbum.stillTexts(), QStringList{QStringLiteral("Artist A —")});
    // The album before gone, the next part of the way in.
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.3);
    const double cameIn = linesIn(panel, 0.3);
    const double albumLeft = linesOut(panel, 0.3);
    QCOMPARE(albumLeft, 0.0);
    QVERIFY(cameIn > 0.0 && cameIn < 1.0);
    QCOMPARE(artistAlbum.incomingOpacity(), cameIn);
    QCOMPARE(artistAlbum.outgoingOpacity(), albumLeft);

    // The file names the artist in Hebrew.
    bridge->setProperty("currentTrackArtist", QStringLiteral("להקת הים"));
    QCOMPARE(artistAlbum.text(), QStringLiteral("להקת הים — Album Bee"));
    // What showed goes out: the playing track's album as far as it came in,
    // and the artist, which was still, whole.
    QCOMPARE(layersOf(artistAlbum).size(), 1);
    QCOMPARE(artistAlbum.outgoingText(), QStringLiteral("Artist A — Album Bee"));
    QCOMPARE(panel->property("handover").toDouble(), 0.0);
    QCOMPARE(artistAlbum.stillWindows(), QList<Window>());
    QCOMPARE(itemsNamed(artistAlbum.line(), QStringLiteral("nowPlayingIncomingArtistAlbum")).size(), 1);
    QCOMPARE(artistAlbum.incomingWindows(), (QList<Window>{{0.0, artistAlbum.line()->width()}}));
    QCOMPARE(artistAlbum.incomingOpacity(), 0.0);
    const QFontMetricsF metrics(artistAlbum.font());
    const double inArtist = metrics.horizontalAdvance(QStringLiteral("Art"));
    const double inAlbum = metrics.horizontalAdvance(QStringLiteral("Artist A — Al"));
    // The opacities `line` draws with at `x`, bottom to top.
    const auto opacities = [](const PanelLine &line, double x) {
        QList<double> drawn;
        for (const Drawn &each : drawnAt(line, x)) {
            drawn.push_back(each.opacity);
        }
        return drawn;
    };
    QCOMPARE(opacities(artistAlbum, inArtist), QList<double>{1.0});
    QCOMPARE(opacities(artistAlbum, inAlbum), QList<double>{cameIn});
    QVERIFY2(cutGlyph(artistAlbum).isEmpty(), qPrintable(cutGlyph(artistAlbum)));

    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    // While the lines before go out, then as the playing track's comes in.
    const double outEnd = linesOutSpan(panel);
    for (const double at : {0.5 * outEnd, 0.9 * outEnd, outEnd + 0.1}) {
        panel->setProperty("handover", at);
        const double out = linesOut(panel, at);
        const double in = linesIn(panel, at);
        QVERIFY(out == 0.0 || in == 0.0);
        const auto shown = [](QList<double> all) {
            all.removeIf([](double each) { return each <= 0.0; });
            return all;
        };
        QCOMPARE(opacities(artistAlbum, inArtist), shown({out, in}));
        QCOMPARE(opacities(artistAlbum, inAlbum), shown({cameIn * out, in}));
    }
    QVERIFY(finish(handover));
    QVERIFY(allLinesStill(panel));
}

// A line whose parts fade on their own, elided ever shorter: no edge, of
// the still windows or between the pieces, falls where the ellipsis is, or
// past the gap it stands for.
void UiMotionTest::nowPlayingElidedLineKeepsEdgesOffTheEllipsis() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    const QString genre = QStringLiteral("Contemporary Classical Chamber Music");
    bridge->setProperty("currentTrackYear", 2005);
    bridge->setProperty("currentTrackGenre", genre);
    bridge->setProperty("currentTrackNumber", 1);
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"));
    const PanelLine details = panelLine(panel, QStringLiteral("Details"));
    QTRY_VERIFY(details.line()->width() > 0);
    bridge->setProperty("currentTrackPath", kTrackA2);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Second"));
    bridge->setProperty("currentTrackNumber", 2);
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.6);
    // A late genre, once the number before has gone: the playing track's
    // line before in two pieces, split after "Track", which stayed still
    // with the genre before.
    bridge->setProperty("currentTrackGenre", QStringLiteral("Jazz"));
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    QCOMPARE(details.parts().size(), 2);
    const QString before = details.outgoingText();
    const QString shared = QStringLiteral("2005 ·");
    const QString split = QStringLiteral("2005 · ") + genre + QStringLiteral(" · Track");
    const QFontMetricsF metrics(details.font());
    const double splitEdge = (metrics.horizontalAdvance(split) + metrics.horizontalAdvance(split + QLatin1Char(' '))) / 2;
    const auto shownUpTo = [&](const QString &text, double width) {
        return advanceBeforeEllipsis(metrics, text, width);
    };

    int moved = 0;
    int kept = 0;
    for (int width = static_cast<int>(std::ceil(metrics.horizontalAdvance(before))) + 4; width > 40; --width) {
        // The sidebar narrowing as the window does.
        details.line()->setWidth(width);
        const QString where = QStringLiteral(" at %1 px").arg(width);
        const QList<double> edges = details.innerEdges();
        for (const double edge : edges) {
            QVERIFY2(edge <= shownUpTo(before, width), qPrintable(QStringLiteral("part edge %1").arg(edge) + where));
            ++kept;
        }
        // An edge whose gap the ellipsis took is at the end, where the
        // piece after it has nothing left to draw.
        if (edges.isEmpty() && splitEdge < width) {
            ++moved;
        }
        for (const Window &window : details.stillWindows()) {
            const double still = window.second;
            if (still < width) {
                QVERIFY2(still <= shownUpTo(before, width) && still <= shownUpTo(details.text(), width),
                         qPrintable(QStringLiteral("still edge %1").arg(still) + where));
                QCOMPARE(details.stillTexts(), QStringList{shared});
            }
        }
        QVERIFY2(cutGlyph(details).isEmpty(), qPrintable(cutGlyph(details) + where));
    }
    // Both kinds came up: the edge in a gap that shows, and an edge whose
    // gap the ellipsis took, at the end.
    QVERIFY(kept > 0);
    QVERIFY(moved > 0);
    QVERIFY(finish(handover));
}

// The album's line beside the narrow cover keeps its year whole after an
// album cut off (cut off with it, a track with another year would look the
// same): a track of the same album with another year fades the line whole, as
// any line that changes, from the year before to the new one, and then it is
// still.
void UiMotionTest::nowPlayingAlbumCutOffKeepsItsYearThroughATrackChange() {
    Motion ui(true);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    const QString album = QStringLiteral(
        "An Album Named At Such Length That No Sidebar Will Ever Show All Of It, Not Even The Widest One");
    bridge->setProperty("currentTrackYear", 2005);
    bridge->setProperty("currentTrackNumber", 1);
    showTrack(bridge, kTrackA1, QStringLiteral("First"), album);
    QVERIFY(grown(panel));
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("narrow"));
    const PanelLine line = panelLine(panel, QStringLiteral("NarrowAlbum"));
    QTRY_VERIFY(line.stillText()->property("elided").toBool());
    QQuickItem *tail = itemNamed(line.stillText(), QStringLiteral("nowPlayingLineTail"));
    QVERIFY(tail != nullptr && tail->isVisible());
    QCOMPARE(tail->property("text").toString(), QStringLiteral(" · 2005"));
    QCOMPARE(line.text(), album);

    bridge->setProperty("currentTrackPath", kTrackA2);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Second"));
    bridge->setProperty("currentTrackYear", 2006);
    QVERIFY(handover->property("running").toBool());
    QVERIFY(panelLine(panel, QStringLiteral("NarrowTitle")).fades());
    QCOMPARE(line.outgoingText(), album + QStringLiteral(" · 2005"));
    QVERIFY(line.fades());
    QCOMPARE(tail->property("text").toString(), QStringLiteral(" · 2006"));
    QVERIFY(finish(handover));
    QVERIFY(allLinesStill(panel));
    QVERIFY(tail->isVisible());
}

// What stays still of a line that changes: its fields that are the same and
// do not move, and in a field where only numbers change, its words that are
// the same and do not move. A number keeps its width in tabular figures
// when it keeps its number of digits. Nothing stays still in right-to-left
// text.
void UiMotionTest::nowPlayingStillRunsAreFieldsAndWordsInPlace() {
    struct Case {
        const char *name;
        QString before;
        QString after;
        QString separator;
        bool tabular;
        QStringList still;
    };
    const QString dot = QStringLiteral(" · ");
    const QList<Case> cases{
        {"the number", "2005 · Rock · Track 1", "2005 · Rock · Track 2", dot, true, {"2005 · Rock · Track"}},
        {"the number of a total", "Track 4 of 8", "Track 5 of 8", dot, true, {"Track", "of 8"}},
        {"the year", "2019 · Synth-pop", "2020 · Synth-pop", dot, true, {"· Synth-pop"}},
        {"the year and the number", "2019 · Synth-pop · Track 3 of 10", "2020 · Synth-pop · Track 1 of 12", dot, true,
         {"· Synth-pop · Track", "of"}},
        {"the year, not in tabular figures", "2019 · Synth-pop", "2020 · Synth-pop", dot, false, {}},
        {"a number that gets wider", "Track 9 of 12", "Track 10 of 12", dot, true, {"Track"}},
        {"a field that gets wider", "2005 · Rock · Track 2", "2005 · Electronic · Track 2", dot, true, {"2005 ·"}},
        {"a field more", "2005 · Rock", "2005 · Rock · Track 2", dot, true, {"2005 · Rock"}},
        {"a field fewer", "2005 · Rock · Track 1", "2005 · Rock", dot, true, {"2005 · Rock"}},
        {"a word that is not a number", "Album A · 2005", "Album B · 2005", "", true, {}},
        {"the year with the album", "Album A · 2005", "Album A · 2007", "", true, {"Album A ·"}},
        {"the artist", "Artist — Album A", "Artist — Album B", " — ", false, {"Artist —"}},
        {"the same", "2005 · Rock", "2005 · Rock", dot, true, {"2005 · Rock"}},
        {"one field, the same", "First", "First", "", false, {"First"}},
        {"one field, another", "First", "Firsts", "", false, {}},
        {"right to left", "להקה — שירים", "להקה — שירים נוספים", " — ", false, {}},
        {"right to left later", "Artist — שירים", "Artist — Album", " — ", false, {}},
        {"right to left, the year", "2019 · רוק", "2020 · רוק", dot, true, {}},
        {"right to left, the same", "להקה", "להקה", "", false, {}},
    };
    Motion ui;
    QVERIFY(ui.loaded());
    QStringList failures;
    for (const Case &each : cases) {
        QVariant result;
        QVERIFY(QMetaObject::invokeMethod(ui.panel, "_stillRuns", Q_RETURN_ARG(QVariant, result),
                                          Q_ARG(QVariant, each.before), Q_ARG(QVariant, each.after),
                                          Q_ARG(QVariant, each.separator), Q_ARG(QVariant, each.tabular)));
        const QString wrong = stillRunsApart(each.before, each.after, result, each.still);
        if (!wrong.isEmpty()) {
            failures.push_back(QStringLiteral("%1: %2").arg(QLatin1String(each.name), wrong));
        }
    }
    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QLatin1Char('\n'))));
}

void UiMotionTest::nowPlayingOnlyTheNumberThatChangesFades_data() {
    QTest::addColumn<bool>("narrow");
    QTest::addColumn<int>("yearBefore");
    QTest::addColumn<int>("yearAfter");
    QTest::addColumn<QString>("genre");
    QTest::addColumn<int>("numberBefore");
    QTest::addColumn<int>("numberAfter");
    QTest::addColumn<int>("total");
    // Where the word that changes starts, and what it is before and after.
    QTest::addColumn<QString>("prefix");
    QTest::addColumn<QString>("was");
    QTest::addColumn<QString>("is");
    QTest::newRow("the number") << false << 0 << 0 << QString() << 4 << 5 << 8 << "Track " << "4" << "5";
    QTest::newRow("the number, narrow") << true << 0 << 0 << QString() << 4 << 5 << 8 << "Track " << "4" << "5";
    // Another album of the artist, a year later, of the same genre.
    QTest::newRow("the year") << false << 2019 << 2020 << "Synth-pop" << 0 << 0 << 0 << "" << "2019" << "2020";
}

// The issue's two cases (#537): "Track 4 of 8" to "Track 5 of 8", and
// "2019 · Synth-pop" to "2020 · Synth-pop". In tabular figures the new
// number takes the old one's place: only it cross-fades, and every other
// glyph of the line shows once, at full opacity, in every frame of the fade
// and at each point the test sets.
void UiMotionTest::nowPlayingOnlyTheNumberThatChangesFades() {
    QFETCH(bool, narrow);
    QFETCH(int, yearBefore);
    QFETCH(int, yearAfter);
    QFETCH(QString, genre);
    QFETCH(int, numberBefore);
    QFETCH(int, numberAfter);
    QFETCH(int, total);
    QFETCH(QString, prefix);
    QFETCH(QString, was);
    QFETCH(QString, is);
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    const QString name = narrow ? QStringLiteral("NarrowDetails") : QStringLiteral("Details");
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    tellDetails(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), yearBefore, genre,
                numberBefore, total);
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    const PanelLine line = panelLine(panel, name);
    QTRY_VERIFY(line.line()->width() > 0);
    QVERIFY(grown(panel));
    QVERIFY(panelIdle(panel, narrow ? kNarrowLines : kWideLines));
    const QString before = line.text();
    QCOMPARE(before.mid(prefix.size(), was.size()), was);

    // The word that changes, where it is in both lines.
    const QFontMetricsF metrics(line.font());
    const double from = metrics.horizontalAdvance(prefix);
    const double to = metrics.horizontalAdvance(prefix + was);
    // What draws other than the playing track's line at full opacity, with
    // only that word cross-fading on the curve at `at`, or "".
    const auto onlyTheWord = [&](double at) -> QString {
        const QString after = line.text();
        if (line.outgoingText() != before) {
            return QStringLiteral("the line before is \"%1\"").arg(line.outgoingText());
        }
        for (double x = 0.5; x < line.line()->width(); x += 1.0) {
            QList<Drawn> drawn = drawnAt(line, x);
            drawn.removeIf([](const Drawn &each) { return each.glyph.isNull() || each.glyph.isSpace(); });
            QList<Drawn> expected;
            const auto expect = [&](QChar glyph, double opacity) {
                if (!glyph.isNull() && !glyph.isSpace() && opacity > 0) {
                    expected.push_back({glyph, opacity});
                }
            };
            if (x >= from && x < to) {
                expect(glyphAt(metrics, before, x), linesOut(panel, at));
                expect(glyphAt(metrics, after, x), linesIn(panel, at));
            } else {
                expect(glyphAt(metrics, after, x), 1.0);
            }
            bool same = drawn.size() == expected.size();
            for (qsizetype index = 0; same && index < drawn.size(); ++index) {
                same = drawn.at(index).glyph == expected.at(index).glyph
                    && sameOpacity(drawn.at(index).opacity, expected.at(index).opacity);
            }
            if (!same) {
                QStringList shown;
                for (const Drawn &each : drawn) {
                    shown.push_back(QStringLiteral("%1 %2").arg(each.glyph).arg(each.opacity));
                }
                return QStringLiteral("at %1 px, at %2: [%3]").arg(x).arg(at).arg(shown.join(QStringLiteral(", ")));
            }
        }
        return cutGlyph(line);
    };
    QString failure;
    int frames = 0;
    const auto checkFrame = [&]() {
        if (failure.isEmpty() && handover->property("running").toBool()) {
            ++frames;
            failure = onlyTheWord(panel->property("handover").toDouble());
        }
    };
    FrameSampler connection(window, checkFrame);

    tellDetails(bridge, yearAfter != yearBefore ? kTrackB1 : kTrackA2, QStringLiteral("Second"),
                yearAfter != yearBefore ? QStringLiteral("Album B") : QStringLiteral("Album A"), yearAfter, genre,
                numberAfter, total);
    QVERIFY(handover->property("running").toBool());
    QVERIFY(line.fades());
    const QString after = line.text();
    QCOMPARE(after, QString(before).replace(prefix.size(), was.size(), is));
    // In tabular figures, in the same place.
    QCOMPARE(metrics.horizontalAdvance(prefix + is), to);
    QCOMPARE(metrics.horizontalAdvance(after), metrics.horizontalAdvance(before));
    // At each point of the fade, held there, and as the window draws it.
    // The test asks for that frame: a point can draw what the one before
    // drew, and then nothing else asks for one (a new year comes with a new
    // album, whose fade is long; its lines have faded by 0.75 of it, and
    // the cover stays).
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    for (const double at : {0.0, 0.25, 0.5, 0.75}) {
        const int framesBefore = frames;
        panel->setProperty("handover", at);
        window->update();
        const QString each = onlyTheWord(at);
        QVERIFY2(each.isEmpty(), qPrintable(each));
        QVERIFY(QTest::qWaitFor([&]() { return frames > framesBefore; }));
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
    }
    panel->setProperty("handover", 0.0);
    connection.stop();
    QVERIFY(frames > 0);
    // Then every frame of it, on the test's time.
    SteppedAnimationDriver driver;
    QVERIFY(QMetaObject::invokeMethod(handover, "resume"));
    QVERIFY(framesToEnd(driver, window, handover, checkFrame));
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(panelIdle(panel, narrow ? kNarrowLines : kWideLines));
}

void UiMotionTest::nowPlayingFieldThatMovesFades_data() {
    QTest::addColumn<QString>("genreBefore");
    QTest::addColumn<QString>("genreAfter");
    QTest::addColumn<int>("year");
    QTest::addColumn<int>("numberBefore");
    QTest::addColumn<int>("numberAfter");
    QTest::addColumn<int>("total");
    QTest::addColumn<QStringList>("still");
    // A word that moves, as each line lays it out up to it.
    QTest::addColumn<QString>("movedBefore");
    QTest::addColumn<QString>("movedAfter");
    QTest::newRow("a number with a digit more") << "Classical" << "Classical" << 2005 << 9 << 10 << 12
                                                << QStringList{QStringLiteral("2005 · Classical · Track")}
                                                << "2005 · Classical · Track 9 o" << "2005 · Classical · Track 10 o";
    // Less than half of it would stay: it fades whole.
    QTest::newRow("a wider genre") << "Rock" << "Electronic" << 2005 << 2 << 3 << 8 << QStringList{}
                                   << "2005 · Rock · Tr" << "2005 · Electronic · Tr";
}

// A field, or a word of one, that is the same but moves, because what is
// before it on the line changed its width, fades: what is after the change
// fades whole, and only what is before it can stay still.
void UiMotionTest::nowPlayingFieldThatMovesFades() {
    QFETCH(QString, genreBefore);
    QFETCH(QString, genreAfter);
    QFETCH(int, year);
    QFETCH(int, numberBefore);
    QFETCH(int, numberAfter);
    QFETCH(int, total);
    QFETCH(QStringList, still);
    QFETCH(QString, movedBefore);
    QFETCH(QString, movedAfter);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    tellDetails(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), year, genreBefore,
                numberBefore, total);
    const PanelLine details = panelLine(panel, QStringLiteral("Details"));
    QTRY_VERIFY(details.line()->width() > 0);
    QVERIFY(grown(panel));
    tellDetails(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), year, genreAfter,
                numberAfter, total);
    QVERIFY(handover->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    const QFontMetricsF metrics(details.font());
    // In the word that moves, in each line.
    const double inBefore = metrics.horizontalAdvance(movedBefore) - 1.0;
    const double inAfter = metrics.horizontalAdvance(movedAfter) - 1.0;
    QVERIFY(std::abs(inBefore - inAfter) > 1.0);
    for (const double at : {0.0, 0.5, 0.8}) {
        panel->setProperty("handover", at);
        QCOMPARE(details.stillTexts(), still);
        QCOMPARE(details.opacitiesAt(inBefore), std::make_pair(linesOut(panel, at), linesIn(panel, at)));
        QCOMPARE(details.opacitiesAt(inAfter), std::make_pair(linesOut(panel, at), linesIn(panel, at)));
        QVERIFY2(cutGlyph(details).isEmpty(), qPrintable(cutGlyph(details)));
    }
    QVERIFY(finish(handover));
    // The first track's growth, if the change came during it, ends on its
    // own time.
    QVERIFY(grown(panel));
    QVERIFY(panelIdle(panel, kWideLines));
}

// A line elided ever shorter, where what stays still is on both sides of
// the number that changes: no edge falls where the ellipsis is, or past the
// gap it stands for, and none cuts a glyph. What stays still stays still up
// to a gap while the line shows one after it, and to the end of the line
// when every text is cut off within it alike; the number, where it shows,
// always fades.
void UiMotionTest::nowPlayingElidedLineKeepsWhatStaysStillAfterAChange() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    const QString genre = QStringLiteral("Contemporary Classical Chamber Music");
    tellDetails(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2019, genre, 4, 8);
    const PanelLine details = panelLine(panel, QStringLiteral("Details"));
    QTRY_VERIFY(details.line()->width() > 0);
    tellDetails(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), 2019, genre, 5, 8);
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.25);
    const QString before = details.outgoingText();
    const QString after = details.text();
    const QFontMetricsF metrics(details.font());
    const QString upToNumber = QStringLiteral("2019 · ") + genre + QStringLiteral(" · Track ");
    const double inNumber = metrics.horizontalAdvance(upToNumber) + 1.0;
    const double pastNumber = metrics.horizontalAdvance(upToNumber + QLatin1Char('5'));
    const auto shownUpTo = [&](const QString &text, double width) {
        return advanceBeforeEllipsis(metrics, text, width);
    };

    int toAGap = 0;
    int toTheEnd = 0;
    for (int width = static_cast<int>(std::ceil(metrics.horizontalAdvance(before))) + 4; width > 40; --width) {
        // The sidebar narrowing as the window does.
        details.line()->setWidth(width);
        const QString where = QStringLiteral(" at %1 px").arg(width);
        if (shownUpTo(before, width) >= pastNumber && shownUpTo(after, width) >= pastNumber) {
            QVERIFY2(!details.stillAt(inNumber), qPrintable(QStringLiteral("the number is still") + where));
            QVERIFY2(details.opacitiesAt(inNumber) == std::make_pair(linesOut(panel, 0.25), linesIn(panel, 0.25)),
                     qPrintable(QStringLiteral("number") + where));
        }
        QVERIFY2(cutGlyph(details).isEmpty(), qPrintable(cutGlyph(details) + where));
        for (const Window &window : details.stillWindows()) {
            if (window.second < width) {
                QVERIFY2(window.second <= shownUpTo(before, width) && window.second <= shownUpTo(after, width),
                         qPrintable(QStringLiteral("still edge %1").arg(window.second) + where));
                ++toAGap;
            } else if (metrics.horizontalAdvance(after) > width) {
                // Cut off within it, as the line before is.
                QVERIFY2(metrics.horizontalAdvance(before) > width, qPrintable(QStringLiteral("cut off") + where));
                ++toTheEnd;
            }
        }
        if (width > metrics.horizontalAdvance(before)) {
            QCOMPARE(details.stillTexts(),
                     (QStringList{QStringLiteral("2019 · ") + genre + QStringLiteral(" · Track"), QStringLiteral("of 8")}));
        }
    }
    QVERIFY(toAGap > 0);
    QVERIFY(toTheEnd > 0);
    QVERIFY(finish(handover));
}

// A details line with a genre in Hebrew is laid out from the right: when
// only its year changes, none of it stays still, and the whole of it
// cross-fades, as one.
void UiMotionTest::nowPlayingRightToLeftDetailsFadeWhole() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    tellDetails(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2019, QStringLiteral("רוק"), 0, 0);
    const PanelLine details = panelLine(panel, QStringLiteral("Details"));
    QTRY_VERIFY(details.line()->width() > 0);
    tellDetails(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), 2020, QStringLiteral("רוק"), 0, 0);
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(details.outgoingText(), QStringLiteral("2019 · רוק"));
    QCOMPARE(details.text(), QStringLiteral("2020 · רוק"));
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    for (const double at : {0.0, 0.3, 0.7}) {
        panel->setProperty("handover", at);
        QCOMPARE(details.stillWindows(), QList<Window>());
        const QList<QQuickItem *> parts = details.parts();
        QCOMPARE(parts.size(), 1);
        QCOMPARE(parts.first()->x(), 0.0);
        QCOMPARE(parts.first()->width(), details.line()->width());
        QCOMPARE(parts.first()->opacity(), linesOut(panel, at));
        QCOMPARE(details.incomingWindows(), (QList<Window>{{0.0, details.line()->width()}}));
        QCOMPARE(details.incomingOpacity(), linesIn(panel, at));
    }
    QVERIFY(finish(handover));
    // The first track's growth, if the change came during it, ends on its
    // own time.
    QVERIFY(grown(panel));
    QVERIFY(panelIdle(panel, kWideLines));
}

void UiMotionTest::nowPlayingInterruptionKeepsWhatStaysStill_data() {
    QTest::addColumn<QList<int>>("years");
    QTest::addColumn<QStringList>("genres");
    QTest::addColumn<QList<int>>("numbers");
    QTest::addColumn<int>("total");
    // What stays still from B's arrival, and from C's: C's genre changes
    // too, so its line fades whole, with no lone "·" left.
    QTest::addColumn<QStringList>("stillForB");
    QTest::addColumn<QStringList>("stillForC");
    // Where a word that stayed still and changes for C is.
    QTest::addColumn<QString>("givenUp");
    QTest::newRow("the number") << QList<int>{0, 0, 0} << QStringList{QString(), QString(), QString()}
                                << QList<int>{4, 5, 6} << 8 << QStringList{"Track", "of 8"}
                                << QStringList{"Track", "of 8"} << QString();
    QTest::newRow("a field after the year") << QList<int>{2019, 2020, 2021}
                                            << QStringList{"Synth-pop", "Synth-pop", "Pop"} << QList<int>{0, 0, 0}
                                            << 0 << QStringList{"· Synth-pop"} << QStringList{}
                                            << "2019 · Syn";
}

// A → B, then C while A goes out or while B comes in (#463 with #537):
// every layer goes on from what it showed, what stays still for all three
// stays still, at full opacity, all along, and what C no longer has in
// place goes out whole, in B's layer, as it showed. C's text comes in as
// one, from nothing, as they go out. Nothing cuts a glyph.
void UiMotionTest::nowPlayingInterruptionKeepsWhatStaysStill() {
    QFETCH(QList<int>, years);
    QFETCH(QStringList, genres);
    QFETCH(QList<int>, numbers);
    QFETCH(int, total);
    QFETCH(QStringList, stillForB);
    QFETCH(QStringList, stillForC);
    QFETCH(QString, givenUp);
    // While A goes out, over the fade's first 30 %, before B comes in, and
    // once it has gone, while B comes in.
    for (const double interruptAt : {0.15, 0.75}) {
        const QString where = QStringLiteral(" (C at %1)").arg(interruptAt);
        Motion ui;
        QVERIFY(ui.loaded());
        const auto [window, bridge, panel, handover, units] = ui.parts();
        units->setShortDuration(1000);
        units->setLongDuration(1000);
        const QStringList paths{kTrackA1, kTrackA2, QStringLiteral("/music/Artist A/Album A/03.flac")};
        const QStringList titles{QStringLiteral("First"), QStringLiteral("Second"), QStringLiteral("Third")};
        // Another year is another album.
        const auto album = [&](int index) {
            return years.at(index) == years.first() ? QStringLiteral("Album A")
                                                    : QStringLiteral("Album %1").arg(index);
        };
        const auto tell = [&](int index) {
            tellDetails(bridge, paths.at(index), titles.at(index), album(index), years.at(index),
                        genres.at(index), numbers.at(index), total);
        };
        tell(0);
        const PanelLine details = panelLine(panel, QStringLiteral("Details"));
        QTRY_VERIFY(details.line()->width() > 0);
        tell(1);
        QVERIFY(handover->property("running").toBool());
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
        QCOMPARE(details.stillTexts(), stillForB);
        panel->setProperty("handover", interruptAt);
        // A as far as it has gone out, B as far as it has come in, in
        // sequence: one of them.
        const double leftOfA = linesOut(panel, interruptAt);
        const double inOfB = linesIn(panel, interruptAt);
        QVERIFY2(interruptAt < linesOutSpan(panel) ? leftOfA > 0.0 && inOfB == 0.0 : leftOfA == 0.0 && inOfB > 0.0,
                 qPrintable(where));
        const PanelLook before = panelLook(panel, kWideLines);
        const QString textB = details.text();

        tell(2);
        QVERIFY(handover->property("running").toBool());
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
        QCOMPARE(panel->property("handover").toDouble(), 0.0);
        // At once: every layer where it was, drawing what it drew.
        const QString change = lookChange(before, panelLook(panel, kWideLines), kWideLines, true, false);
        QVERIFY2(change.isEmpty(), qPrintable(change + where));
        QCOMPARE(details.stillTexts(), stillForC);
        // A's layer while it still shows; B's while it shows. The newest
        // draws what goes out whole: what stayed still is the same in both;
        // B's holds it when A's is gone.
        const QList<QQuickItem *> layers = layersOf(details);
        const bool hasA = leftOfA > 0.0;
        const bool hasB = inOfB > 0.0 || (!givenUp.isEmpty() && !hasA);
        QCOMPARE(layers.size(), (hasA ? 1 : 0) + (hasB ? 1 : 0));
        if (hasB) {
            QCOMPARE(layers.last()->property("text").toString(), textB);
        }
        QCOMPARE(details.incomingOpacity(), 0.0);
        QVERIFY2(cutGlyph(details).isEmpty(), qPrintable(cutGlyph(details) + where));
        const QFontMetricsF metrics(details.font());
        const double inGivenUp = metrics.horizontalAdvance(givenUp);
        // What shows most of what goes out: what goes out whole, or A's
        // or B's as far as it got, which goes on along the curve from there.
        const double outFrom = givenUp.isEmpty() ? std::max(hasA ? leftOfA : 0.0, hasB ? inOfB : 0.0) : 1.0;
        for (const double at : {0.25, 0.5, 0.9}) {
            panel->setProperty("handover", at);
            const double level = lineOut(panel, outFrom, at) / outFrom;
            // A's and B's pieces from where they were, and C's text from 0.
            if (!givenUp.isEmpty()) {
                QCOMPARE(details.opacitiesAt(inGivenUp), std::make_pair(level, lineIn(panel, outFrom, 0.0, at)));
            }
            for (qsizetype index = 0; index < layers.size(); ++index) {
                const double from = hasA && index == 0 ? leftOfA : inOfB;
                for (QQuickItem *part : partsOf(details, layers.at(index))) {
                    const bool whole = index == layers.size() - 1 && !givenUp.isEmpty()
                        && inGivenUp >= part->x() && inGivenUp < part->x() + part->width();
                    QVERIFY(sameOpacity(part->opacity(), (whole ? 1.0 : from) * level));
                }
            }
            QCOMPARE(details.incomingOpacity(), lineIn(panel, outFrom, 0.0, at));
            QCOMPARE(details.stillTexts(), stillForC);
            QVERIFY2(cutGlyph(details).isEmpty(), qPrintable(cutGlyph(details) + where));
        }
        QVERIFY(finish(handover));
        // The first track's growth, which the changes came during.
        QVERIFY(grown(panel));
        QVERIFY(panelIdle(panel, kWideLines));
    }
}

// Playback cleared and a track loaded while a fade runs: nothing of the
// tracks before comes back over the new one.
void UiMotionTest::nowPlayingClearedAndReloadedMidFadeShowsNoStaleTrack() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    showTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), covers.second);
    QVERIFY(handover->property("running").toBool());

    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    bridge->setProperty("currentTrackPath", QString());
    bridge->setProperty("currentTrackTitle", QString());
    bridge->setProperty("currentTrackAlbum", QString());
    bridge->setProperty("currentTrackCoverPath", QString());
    QVERIFY(panel->property("idle").toBool());
    QVERIFY(!handover->property("running").toBool());

    showTrack(bridge, kTrackA2, QStringLiteral("Third"), QStringLiteral("Album C"), covers.first);
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(!anyLineFades(panel));
    QVERIFY(!shownIn(panel, "albumArtOutgoing"));
    QCOMPARE(textOf(panel, "nowPlayingTitle"), QStringLiteral("Third"));
    QVERIFY(allLinesStill(panel));
    // And none comes later either.
    QTest::qWait(300);
    QVERIFY(!anyLineFades(panel));
    QVERIFY(!shownIn(panel, "albumArtOutgoing"));
}

// The next track of the album, whose own cover comes during the fade of the
// lines: the cover joins them, over longDuration, the cover on its curve
// over all of it, the lines on theirs.
void UiMotionTest::nowPlayingLateCoverJoinsTheFadeOfTheLines() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    // Laid out: a line draws what fades in pieces of its width.
    QTRY_VERIFY(panelLine(panel, QStringLiteral("Title")).line()->width() > 0);
    QVERIFY(grown(panel));
    showTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), covers.first);
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->shortDuration());
    QVERIFY(!shownIn(panel, "albumArtOutgoing"));

    bridge->setProperty("currentTrackCoverPath", covers.second);
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->longDuration());
    QQuickItem *outgoingCover = itemNamed(panel, QStringLiteral("albumArtOutgoing"));
    const PanelLine title = panelLine(panel, QStringLiteral("Title"));
    QVERIFY(outgoingCover->isVisible());
    QVERIFY(title.fades());
    QCOMPARE(textOf(panel, "nowPlayingOutgoingTitle"), QStringLiteral("First"));
    QCOMPARE(outgoingCover->opacity(), title.outgoingOpacity());
    // Along the way, together.
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    for (const double at : {0.25, 0.5, 0.75}) {
        panel->setProperty("handover", at);
        QCOMPARE(outgoingCover->opacity(), coversOut(at));
        QCOMPARE(title.outgoingOpacity(), linesOut(panel, at));
        QCOMPARE(title.incomingOpacity(), linesIn(panel, at));
    }
    // The album line is the same: it stays still all along.
    QVERIFY(lineStill(panel, QStringLiteral("ArtistAlbum")));
    QVERIFY(finish(handover));
    QVERIFY(!outgoingCover->isVisible());
    QVERIFY(allLinesStill(panel));
}

void UiMotionTest::nowPlayingRapidChangesFadeFromWhatShows_data() {
    QTest::addColumn<double>("at");
    // C comes while A's lines go out, once they have gone, while B's come
    // in, and once B's are in, while the covers still cross-fade.
    QTest::newRow("A's lines going out") << 0.1;
    QTest::newRow("B's lines coming in") << 0.3;
    QTest::newRow("B's lines in") << 0.7;
}

// A → B → C within one fade: the next fade starts from what shows, A's
// layers or B's as far as each got, never from a track that was gone, and
// ends on C alone.
void UiMotionTest::nowPlayingRapidChangesFadeFromWhatShows() {
    QFETCH(double, at);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    const PanelLine title = panelLine(panel, QStringLiteral("Title"));
    QTRY_VERIFY(title.line()->width() > 0);
    QVERIFY(grown(panel));
    showTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), covers.second);
    QVERIFY(handover->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", at);
    const PanelLook before = panelLook(panel, kWideLines);

    showTrack(bridge, kTrackA2, QStringLiteral("Third"), QStringLiteral("Album C"), covers.first);
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(panel->property("handover").toDouble(), 0.0);
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    const QString change = lookChange(before, panelLook(panel, kWideLines), kWideLines, true, true);
    QVERIFY2(change.isEmpty(), qPrintable(change));
    QCOMPARE(title.text(), QStringLiteral("Third"));
    // A's title as far as it went out while it still shows, or B's as far
    // as it came in, where it was; C's to come in from nothing once it has
    // gone out.
    const double out = linesOut(panel, at);
    const double in = linesIn(panel, at);
    QVERIFY(out == 0.0 || in == 0.0);
    const QList<QQuickItem *> layers = layersOf(title);
    QCOMPARE(layers.size(), 1);
    QCOMPARE(partText(title, partsOf(title, layers.first()).first()),
             out > 0.0 ? QStringLiteral("First") : QStringLiteral("Second"));
    QCOMPARE(partsOf(title, layers.first()).first()->opacity(), out > 0.0 ? out : in);
    QCOMPARE(title.incomingOpacity(), 0.0);
    // B's cover whole, as it showed, under A's.
    const QList<std::pair<QString, double>> cover = coverLook(panel);
    QCOMPARE(cover.size(), 2);
    QCOMPARE(cover.at(0).first, covers.second);
    QCOMPARE(cover.at(0).second, 1.0);
    QCOMPARE(cover.at(1).first, covers.first);
    QCOMPARE(cover.at(1).second, coversOut(at));

    QVERIFY(finish(handover));
    QVERIFY(!anyLineFades(panel));
    QVERIFY(panelIdle(panel, kWideLines));
}

// A cover that comes after the fade of the lines is done fades in alone,
// over longDuration; the lines stay as they are.
void UiMotionTest::nowPlayingCoverAfterTheFadeFadesAlone() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    showTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), covers.first);
    QVERIFY(finish(handover));
    QVERIFY(grown(panel));

    bridge->setProperty("currentTrackCoverPath", covers.second);
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->longDuration());
    QCOMPARE(easingOf(handover), QEasingCurve::Linear);
    QQuickItem *outgoingCover = itemNamed(panel, QStringLiteral("albumArtOutgoing"));
    QVERIFY(outgoingCover->isVisible());
    QCOMPARE(outgoingCover->childItems().first()->property("source").toUrl().toString(), covers.first);
    // The lines did not change: they neither fade nor dim.
    QVERIFY(!anyLineFades(panel));
    QVERIFY(allLinesStill(panel));
    QVERIFY(finish(handover));
    QVERIFY(!outgoingCover->isVisible());
}

void UiMotionTest::nowPlayingLeavesNothingPlayingWithoutAFade_data() {
    QTest::addColumn<bool>("coverFirst");
    // BridgeClient's order: the path, then the metadata with the cover.
    QTest::newRow("path first") << false;
    QTest::newRow("cover first") << true;
}

QRectF sceneRectOf(QQuickItem *item) {
    return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
}

// Clears playback, as when the queue is cleared: nothing loaded.
void clearPlayback(QObject *bridge) {
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    for (const char *property : {"currentTrackPath", "currentTrackTitle", "currentTrackArtist", "currentTrackAlbum",
                                 "currentTrackCoverPath"}) {
        bridge->setProperty(property, QString());
    }
}

// The panel's height at `presence` of the way from the compact row to the
// playing track's layout of `full` px.
double grownHeight(QQuickItem *panel, double presence, double full) {
    const double rest = panel->property("restHeight").toDouble();
    return rest + (full - rest) * presence;
}

// The compact row's and the cover's opacity `elapsed` ms into the move
// from the compact row, by its time, both from its first frame (from 20 ms,
// "Nothing playing" stood whole beside a queue already playing): the row
// out over 45 % of shortDuration, linear; the cover in over all of it,
// OutCubic.
double idleRowOpacityAt(double elapsed, double shortDuration) {
    return 1.0 - std::clamp(elapsed / (0.45 * shortDuration), 0.0, 1.0);
}
double coverOpacityAt(double elapsed, double shortDuration) {
    const double rest = 1.0 - std::clamp(elapsed / shortDuration, 0.0, 1.0);
    return 1.0 - rest * rest * rest;
}
// The panel's move curve, in speeds of its mean: off at once at 0.9 times
// it, up to 1.15 times it by a tenth of the way, held, then an even
// deceleration into place, so the whole way is covered by its end.
constexpr double kMoveStart = 0.9;
constexpr double kMoveTop = 1.15;
constexpr double kMoveRise = 0.1;
constexpr double kMoveCruise = (1 - kMoveRise * (kMoveStart + kMoveTop) / 2 + kMoveTop * kMoveRise - kMoveTop / 2)
    / (kMoveTop / 2);
constexpr double kMoveRisen = kMoveRise * (kMoveStart + kMoveTop) / 2;
constexpr double kMoveCruised = 1 - kMoveTop * (1 - kMoveCruise) / 2;
double movePresenceAt(double time) {
    const double t = std::clamp(time, 0.0, 1.0);
    if (t <= kMoveRise) {
        return kMoveStart * t + (kMoveTop - kMoveStart) * t * t / (2 * kMoveRise);
    }
    if (t <= kMoveCruise) {
        return kMoveRisen + kMoveTop * (t - kMoveRise);
    }
    return 1 - kMoveTop * (1 - t) * (1 - t) / (2 * (1 - kMoveCruise));
}
// How far into the move, from 0 to 1, it is `presence` of the way.
double moveTimeAt(double presence) {
    const double p = std::clamp(presence, 0.0, 1.0);
    if (p >= kMoveCruised) {
        return 1 - std::sqrt(2 * (1 - kMoveCruise) * (1 - p) / kMoveTop);
    }
    if (p >= kMoveRisen) {
        return kMoveRise + (p - kMoveRisen) / kMoveTop;
    }
    const double gain = (kMoveTop - kMoveStart) / kMoveRise;
    return (std::sqrt(kMoveStart * kMoveStart + 2 * gain * p) - kMoveStart) / gain;
}
// Where a wide line's text has its baseline, in the scene: under the wide
// cover a line comes in, and goes, as the seam passes its baseline, its
// descenders clipped by the seam.
double baselineOf(const PanelLine &line) {
    return sceneRectOf(line.stillText()).top() + line.stillText()->baselineOffset();
}
// Whether `animation` runs on the panel's move curve: the animation's own
// curve is the one movePresenceAt computes.
bool onTheMoveCurve(const QObject *animation) {
    const QEasingCurve curve = animation->property("easing").value<QEasingCurve>();
    if (curve.type() != QEasingCurve::BezierSpline) {
        return false;
    }
    for (int step = 0; step <= 20; ++step) {
        const double time = step / 20.0;
        if (std::abs(curve.valueForProgress(time) - movePresenceAt(time)) > 1e-3) {
            return false;
        }
    }
    return true;
}

// Whether the library's header is laid out right under the panel.
bool libraryFollows(QQuickItem *panel, QQuickItem *header) {
    return std::abs(sceneRectOf(header).top() - sceneRectOf(panel).bottom()) < 0.01
        && std::abs(panel->height() - panel->implicitHeight()) < 0.01;
}

void UiMotionTest::nowPlayingGrowsFromTheCompactRowOnTheFirstPlay_data() {
    QTest::addColumn<bool>("narrow");
    QTest::newRow("wide") << false;
    QTest::newRow("narrow") << true;
}

// The first track after nothing loaded grows the cover's place from the
// compact row to its full size, on the panel's move curve (OutCubic would
// start off at some 3,100 px/s, InOutQuad held ~100 ms): the panel's height and the cover's band follow one
// progress, the lines and the library's header move down with it, and the
// compact row and the cover hand over by the move's time, both from its
// first frame: the row out over 45 ms, the cover in over 100 ms, OutCubic,
// with Kirigami's shortDuration, so the band always shows one of them at
// least half (by
// presence the row would be gone by 12 % and the cover faint until past
// it, an empty band for some 60 to 140 ms) and the row's text is not drawn
// across the art for long. The band uncovers the cover, which lies at its
// full size at the band's top left in every frame: a reveal, not a zoom (a
// square growing in the middle of the band, with empty flanks). Under the
// wide cover the move opens the lines' room first and then the cover
// (nowPlayingFirstPlayShowsTheTitleEarly), and beside and under the narrow
// one each line comes in once it has room over the seam
// (nowPlayingNarrowFirstPlayClipsNoLine), whole as the move ends. Nothing
// jumps: the header goes down frame by frame, one way, to where the full
// layout puts it.
void UiMotionTest::nowPlayingGrowsFromTheCompactRowOnTheFirstPlay() {
    QFETCH(bool, narrow);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *area = named(window, "nowPlayingCoverArea");
    QQuickItem *cover = named(window, "nowPlayingCover");
    QQuickItem *row = named(window, "nowPlayingIdleRow");
    QVERIFY(panel && header && area && cover && row);
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(growth != nullptr);
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    QVERIFY(panel->property("idle").toBool());
    QTRY_VERIFY(libraryFollows(panel, header));
    const double rest = panel->property("restHeight").toDouble();
    const double rowHeight = panel->property("idleRowHeight").toDouble();
    QCOMPARE(panel->height(), rest);
    QVERIFY(!area->isVisible());
    QVERIFY(row->isVisible());
    const double idleTop = sceneRectOf(header).top();

    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    QVERIFY(!panel->property("idle").toBool());
    QVERIFY(growth->property("running").toBool());
    // Under the wide cover, over veryLongDuration, 400 ms with Kirigami's
    // own (see nowPlayingLibrarySlidesWithTheCoversPlace).
    QCOMPARE(growth->property("duration").toInt(),
             narrow ? units->longDuration() : units->veryLongDuration());
    QVERIFY(onTheMoveCurve(growth));
    QCOMPARE(growth->property("from").toDouble(), 0.0);
    QCOMPARE(growth->property("to").toDouble(), 1.0);

    // Frame by frame, at Kirigami's durations, on the test's time: down,
    // one way, from near where it was, to the end; the cover at its full
    // size at the band's top left in every frame, only the band's height
    // changing.
    const double side = narrow ? panel->property("narrowLayoutCoverSize").toDouble() : panel->width();
    QList<double> tops;
    QList<double> bands;
    QString unsquare;
    {
        SteppedAnimationDriver driver;
        QVERIFY(framesToEnd(driver, window, growth, [&]() {
            if (libraryFollows(panel, header)) {
                tops.push_back(sceneRectOf(header).top());
            }
            if (!unsquare.isEmpty() || !area->isVisible()) {
                return;
            }
            const QRectF band = sceneRectOf(area);
            const QRectF tile = sceneRectOf(cover);
            bands.push_back(band.height());
            if (cover->width() != side || cover->height() != side || tile.topLeft() != band.topLeft()
                || band.width() != side || (band.height() < side && !area->clip())) {
                unsquare = QStringLiteral("%1x%2 at %3,%4 in a %5x%6 band at %7,%8").arg(tile.width())
                               .arg(tile.height()).arg(tile.left()).arg(tile.top()).arg(band.width())
                               .arg(band.height()).arg(band.left()).arg(band.top());
            }
        }));
    }
    QVERIFY2(unsquare.isEmpty(), qPrintable(unsquare));
    // The band grew over several frames, from about the row's height.
    QVERIFY2(bands.size() >= 5 && bands.first() < side / 2, qPrintable(QString::number(bands.size())));
    QVERIFY(panel->property("presence").toDouble() == 1.0);
    QTRY_VERIFY(libraryFollows(panel, header));
    const double full = panel->property("layoutHeight").toDouble();
    const double fullTop = idleTop + full - rest;
    // At least the band's growth, from the row's height to the cover's.
    QVERIFY2(full - rest >= side - rowHeight - 0.5, qPrintable(QStringLiteral("%1 to %2").arg(rest).arg(full)));
    QCOMPARE(panel->height(), full);
    QCOMPARE(sceneRectOf(header).top(), fullTop);
    QVERIFY2(tops.size() >= 5, qPrintable(QString::number(tops.size())));
    QVERIFY2(tops.first() < idleTop + (fullTop - idleTop) / 2, qPrintable(QString::number(tops.first())));
    for (qsizetype index = 1; index < tops.size(); ++index) {
        QVERIFY(tops.at(index) >= tops.at(index - 1));
    }
    QCOMPARE(area->height(), side);
    QCOMPARE(cover->height(), side);
    QCOMPARE(sceneRectOf(cover), sceneRectOf(area));
    QCOMPARE(cover->opacity(), 1.0);
    QVERIFY(!row->isVisible());

    // Every point of the growth, paused there.
    clearPlayback(bridge);
    QVERIFY(QMetaObject::invokeMethod(growth, "complete"));
    QTRY_VERIFY(libraryFollows(panel, header));
    QCOMPARE(sceneRectOf(header).top(), idleTop);
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    QVERIFY(growth->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    const QStringList lines = narrow ? kNarrowLines : kWideLines;
    QQuickItem *linesItem = named(window, "nowPlayingLines");
    QVERIFY(linesItem != nullptr);
    const double duration = growth->property("duration").toDouble();
    for (const double at : {0.0001, 0.0005, 0.001, 0.002, 0.005, 0.05, 0.1, 0.12, 0.15, 0.25, 0.5, 0.75, 0.8,
                            0.9, 0.93, 0.97}) {
        panel->setProperty("presence", at);
        const QString where = QString::number(at);
        QVERIFY2(QTest::qWaitFor([&]() { return libraryFollows(panel, header); }), qPrintable(where));
        // On whole pixels.
        QVERIFY2(std::abs(panel->height() - grownHeight(panel, at, full)) <= 0.5, qPrintable(where));
        QCOMPARE(panel->height(), std::round(panel->height()));
        if (narrow) {
            QVERIFY2(std::abs(area->height() - (rowHeight + (side - rowHeight) * at)) <= 0.5, qPrintable(where));
        } else {
            // The band and the lines' room are the panel down to its seam.
            const double room = panel->property("wideTextRoom").toDouble();
            QVERIFY2(std::abs(area->height() + room + 1 - panel->height()) <= 1.5 && area->height() >= rowHeight - 0.5,
                     qPrintable(where));
        }
        const double elapsed = moveTimeAt(at) * duration;
        QVERIFY2(std::abs(cover->opacity() - coverOpacityAt(elapsed, units->shortDuration())) < 1e-6,
                 qPrintable(QStringLiteral("cover %1 at %2").arg(cover->opacity()).arg(where)));
        // The cover whole, at its full size, at the band's top left: the
        // band uncovers it.
        QVERIFY2(cover->width() == side && cover->height() == side
                     && sceneRectOf(cover).topLeft() == sceneRectOf(area).topLeft(),
                 qPrintable(where));
        // Its stand-in's mark is drawn for the place's size all the way.
        QCOMPARE(cover->property("layoutSize").toDouble(), side);
        QVERIFY2(area->clip(), qPrintable(where));
        QVERIFY2(std::abs(row->opacity() - idleRowOpacityAt(elapsed, units->shortDuration())) < 1e-6,
                 qPrintable(QStringLiteral("row %1 at %2").arg(row->opacity()).arg(where)));
        QCOMPARE(row->isVisible(), row->opacity() > 0.0);
        // The band never shows neither.
        QVERIFY2(std::max(row->opacity(), cover->opacity()) >= 0.5,
                 qPrintable(QStringLiteral("row %1, cover %2 at %3").arg(row->opacity()).arg(cover->opacity()).arg(where)));
        // The lines, the title under the cover's band or, beside the narrow
        // cover, under the compact row while that shows; never with
        // "Nothing playing", so no two texts show at once, and each once it
        // has room, inside the panel, over the seam: beside and under the
        // narrow cover the whole line, under the wide one its capitals.
        for (const QString &name : lines) {
            const PanelLine line = panelLine(panel, name);
            const double shown = line.text().isEmpty() ? 0.0 : linesItem->opacity() * line.line()->opacity();
            if (shown > 0.0) {
                QVERIFY2((narrow ? sceneRectOf(line.stillText()).bottom() : baselineOf(line))
                             <= sceneRectOf(panel).bottom() + 0.5,
                         qPrintable(QStringLiteral("%1 under the seam at %2").arg(name, where)));
                QVERIFY2(!row->isVisible(), qPrintable(where));
            }
        }
        for (const QString &name : lines) {
            // Still: one window over the whole line, unfaded under the
            // lines' own opacity.
            const PanelLine line = panelLine(panel, name);
            QVERIFY2(line.valid(), qPrintable(name + QLatin1Char(' ') + where));
            const QList<Window> windows = line.stillWindows();
            QVERIFY2(windows.size() == 1 && qFuzzyIsNull(windows.first().first)
                         && qFuzzyCompare(windows.first().second + 1.0, line.line()->width() + 1.0)
                         && qFuzzyCompare(opacityUpTo(line.still(), line.line()), 1.0),
                     qPrintable(name + QLatin1Char(' ') + where));
        }
        const PanelLine title = panelLine(panel, lines.first());
        if (narrow) {
            QVERIFY2(row->opacity() <= 0.3
                         || sceneRectOf(title.line()).top() >= sceneRectOf(row).bottom(),
                     qPrintable(where));
        } else {
            QCOMPARE(sceneRectOf(title.line()).top(),
                     sceneRectOf(area).bottom() + panel->property("wideTextTop").toDouble());
        }
    }
    // Whole as the move ends.
    QVERIFY(QMetaObject::invokeMethod(growth, "resume"));
    QVERIFY(grown(panel));
    QCOMPARE(linesItem->opacity(), 1.0);
    QVERIFY(panelIdle(panel, lines));
}

// The first Play under the wide cover names the track in the move's first
// part, while the cover is still opening (the title was at nothing 276 ms
// into the 450): at two fifths of it the title is nine tenths in, and by
// three fifths every line. The lines come in as one group, on one frame
// (the title, the artist and the details came in three beats, 33 ms apart,
// and the first Play read as several arrivals), as the last one's baseline
// clears the seam: each is drawn only where it has room, its capitals whole
// over the seam and the library (it waited for its whole height, a band of
// some 25 px of nothing under the growing cover) and under the band of the
// cover, never a dip on the way, and the band never turns back nor starts
// with a jolt.
void UiMotionTest::nowPlayingFirstPlayShowsTheTitleEarly() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *area = named(window, "nowPlayingCoverArea");
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *seam = named(window, "nowPlayingSeam");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(area && header && seam && growth);
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("wide"));
    QTRY_VERIFY(libraryFollows(panel, header));
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    const int duration = growth->property("duration").toInt();
    // 400 ms with Kirigami's own.
    QCOMPARE(duration, units->veryLongDuration());
    QList<PanelLine> lines;
    for (const QString &name : kWideLines) {
        lines.push_back(panelLine(panel, name));
    }
    QList<double> before(lines.size(), 0.0);
    // When each line starts to come in, in ms of the move.
    QList<double> starts(lines.size(), -1.0);
    double bandBefore = panel->property("idleRowHeight").toDouble();
    for (int frame = 1;; ++frame) {
        const double progress = std::min(1.0, frame * 1000.0 / 60.0 / duration);
        const QString where = QStringLiteral("%1 ms").arg(progress * duration);
        panel->setProperty("presence", movePresenceAt(progress));
        QVERIFY2(QTest::qWaitFor([&]() { return libraryFollows(panel, header); }), qPrintable(where));
        QVERIFY(QQuickTest::qWaitForPolish(window));
        const double band = area->height();
        QVERIFY2(band >= bandBefore, qPrintable(where));
        // A start, not a jolt: its first steps under half the seam's, which
        // moves some 16 and 18 px in them.
        if (frame <= 2) {
            QVERIFY2(band - bandBefore <= 10.0, qPrintable(QStringLiteral("the band's first step %1").arg(band - bandBefore)));
        }
        bandBefore = band;
        for (qsizetype index = 0; index < lines.size(); ++index) {
            QQuickItem *line = lines.at(index).line();
            const double shown = opacityUpTo(line, panel);
            QVERIFY2(shown >= before.at(index), qPrintable(where));
            before[index] = shown;
            if (shown > 0.0) {
                QVERIFY2(baselineOf(lines.at(index)) <= sceneRectOf(seam).top() + 1.0
                             && sceneRectOf(line).top() >= sceneRectOf(area).bottom(),
                         qPrintable(QStringLiteral("line %1 from %2, its baseline at %3, the seam at %4, at %5")
                                        .arg(index).arg(sceneRectOf(line).top()).arg(baselineOf(lines.at(index)))
                                        .arg(sceneRectOf(seam).top()).arg(where)));
                if (starts.at(index) < 0) {
                    starts[index] = progress * duration;
                    // The last comes in as its baseline clears the seam,
                    // within a frame's travel, not once its whole height
                    // has.
                    QVERIFY2(index < lines.size() - 1 || baselineOf(lines.at(index)) >= sceneRectOf(seam).top() - 24.0,
                             qPrintable(QStringLiteral("line %1 came in with its baseline %2 over the seam at %3")
                                            .arg(index).arg(sceneRectOf(seam).top() - baselineOf(lines.at(index)))
                                            .arg(where)));
                }
            }
            if ((index == 0 && progress >= 0.4) || progress >= 0.6) {
                QVERIFY2(shown >= 0.9, qPrintable(QStringLiteral("line %1 at %2 at %3").arg(index).arg(shown).arg(where)));
            }
        }
        if (progress >= 1.0) {
            break;
        }
    }
    // All on one frame, within the move's first 85 ms, as the compact row
    // has gone (in three beats, the details came in some 117 ms in).
    QVERIFY2(starts.first() >= 0 && starts.first() <= 85.0, qPrintable(QString::number(starts.first())));
    for (const double start : starts) {
        QCOMPARE(start, starts.first());
    }
    QVERIFY(finish(growth));
}

void UiMotionTest::nowPlayingNarrowFirstPlayClipsNoLine_data() {
    QTest::addColumn<double>("points");
    QTest::newRow("beside") << 10.0;
    QTest::newRow("stacked, 18 pt") << 18.0;
    QTest::newRow("header, 24 pt") << 24.0;
}

// The narrow first Play: each line fades in once the seam is past its foot,
// so none is drawn under the seam, cut across its letters (in as one from
// 60 % of the way, the large-font header's lines were), and the title,
// first, reads by three quarters of the 200 ms.
void UiMotionTest::nowPlayingNarrowFirstPlayClipsNoLine() {
    QFETCH(double, points);
    const ScopedApplicationFont font(points);
    Covers covers;
    Motion ui(true);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *seam = named(window, "nowPlayingSeam");
    QQuickItem *header = named(window, "libraryHeader");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(seam && header && growth);
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("narrow"));
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    const int duration = growth->property("duration").toInt();
    QCOMPARE(duration, units->longDuration());
    for (int frame = 1;; ++frame) {
        const double progress = std::min(1.0, frame * 1000.0 / 60.0 / duration);
        const QString where = QStringLiteral("%1 ms").arg(progress * duration);
        panel->setProperty("presence", movePresenceAt(progress));
        QVERIFY2(QTest::qWaitFor([&]() { return libraryFollows(panel, header); }), qPrintable(where));
        QVERIFY(QQuickTest::qWaitForPolish(window));
        for (const QString &name : kNarrowLines) {
            const PanelLine line = panelLine(panel, name);
            if (line.text().isEmpty()) {
                continue;
            }
            const double shown = opacityUpTo(line.line(), panel);
            if (shown > 0.02) {
                QVERIFY2(sceneRectOf(line.stillText()).bottom() <= sceneRectOf(seam).top() + 1.5,
                         qPrintable(QStringLiteral("%1 at %2 to %3, the seam at %4, at %5").arg(name).arg(shown)
                                        .arg(sceneRectOf(line.stillText()).bottom())
                                        .arg(sceneRectOf(seam).top()).arg(where)));
            }
            if (name == kNarrowLines.first() && progress >= 0.75) {
                QVERIFY2(shown >= 0.7, qPrintable(QStringLiteral("the title at %1 at %2").arg(shown).arg(where)));
            }
        }
        if (progress >= 1.0) {
            break;
        }
    }
    QVERIFY(finish(growth));
}

void UiMotionTest::nowPlayingFirstPlayBandIsNeverEmpty_data() {
    QTest::addColumn<bool>("narrow");
    QTest::newRow("wide") << false;
    QTest::newRow("narrow") << true;
}

// On the first Play, at Kirigami's own durations, every frame drawn shows
// the compact row or the cover at least at half, from the first frame of
// the move on: no blink of an empty band, not even for 60 ms, and the cover
// at its full size all along.
void UiMotionTest::nowPlayingFirstPlayBandIsNeverEmpty() {
    QFETCH(bool, narrow);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *cover = named(window, "nowPlayingCover");
    QQuickItem *row = named(window, "nowPlayingIdleRow");
    QVERIFY(panel && cover && row);
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(growth != nullptr);
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    QVERIFY(panel->property("idle").toBool());
    const double side = narrow ? panel->property("narrowLayoutCoverSize").toDouble() : panel->width();
    QList<double> shown;
    QString problem;
    // Every frame of the move, on the test's time.
    SteppedAnimationDriver driver;
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    QVERIFY(growth->property("running").toBool());
    QVERIFY(framesToEnd(driver, window, growth, [&]() {
        const double rowOpacity = row->isVisible() ? row->opacity() : 0.0;
        const double coverOpacity = cover->isVisible() ? cover->opacity() : 0.0;
        shown.push_back(std::max(rowOpacity, coverOpacity));
        if (problem.isEmpty() && (cover->width() != side || cover->height() != side)) {
            problem = QStringLiteral("the cover %1x%2").arg(cover->width()).arg(cover->height());
        }
    }));
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    QVERIFY2(shown.size() >= 5, qPrintable(QString::number(shown.size())));
    for (qsizetype index = 1; index < shown.size(); ++index) {
        QVERIFY2(shown.at(index) >= 0.49, qPrintable(QStringLiteral("frame %1 of %2: %3").arg(index)
                                                         .arg(shown.size()).arg(shown.at(index))));
    }
    QCOMPARE(cover->opacity(), 1.0);
    QVERIFY(!row->isVisible());
}

void UiMotionTest::nowPlayingBandMovesFromTheFirstFrame_data() {
    QTest::addColumn<bool>("narrow");
    QTest::addColumn<bool>("closing");
    QTest::newRow("wide, first play") << false << false;
    QTest::newRow("wide, stop to idle") << false << true;
    QTest::newRow("narrow, first play") << true << false;
}

// The first Play, and its reverse under the wide cover, move the cover's
// band and the library from the first frame of the move to its end, at
// Kirigami's own durations, on the test's time: the band grew or shrank in
// every frame until it was within 2 px of its end (on InOutQuad, with the
// lines' room taking all of the seam's first travel, it held at the
// compact row's 26 to 28 px from +107 to +204 ms, then swept), and its
// first steps are no more than the seam's on the move's curve, a start
// rather than a jump (OutCubic jumped some 100 px). Closing under the wide
// cover it goes all the way up, the lines under it in their room, to the
// panel's top.
void UiMotionTest::nowPlayingBandMovesFromTheFirstFrame() {
    QFETCH(bool, narrow);
    QFETCH(bool, closing);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *area = named(window, "nowPlayingCoverArea");
    QQuickItem *header = named(window, "libraryHeader");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(area && header && growth);
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    QTRY_VERIFY(libraryFollows(panel, header));
    const double side = narrow ? panel->property("narrowLayoutCoverSize").toDouble() : panel->width();
    const double rowHeight = panel->property("idleRowHeight").toDouble();
    if (closing) {
        showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
        bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
        QVERIFY(grown(panel));
        QVERIFY(finish(handover));
        QTRY_VERIFY(libraryFollows(panel, header));
    }
    QList<double> bands;
    QList<double> tops;
    SteppedAnimationDriver driver;
    if (closing) {
        clearPlayback(bridge);
    } else {
        showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    }
    QVERIFY(growth->property("running").toBool());
    QVERIFY(onTheMoveCurve(growth));
    // The seam's whole way, as the move starts.
    const double travel = panel->property("moveTravel").toDouble();
    QVERIFY(travel > 0);
    QVERIFY(framesToEnd(driver, window, growth, [&]() {
        if (growth->property("running").toBool() && area->isVisible()) {
            bands.push_back(area->height());
            tops.push_back(sceneRectOf(header).top());
        }
    }));
    QVERIFY2(bands.size() >= 10, qPrintable(QString::number(bands.size())));
    // The seam's step in frame `index` of 16 ms, on the move's curve.
    const double duration = growth->property("duration").toDouble();
    const auto seamStep = [&](qsizetype index) {
        return std::abs(travel) * (movePresenceAt((index + 1) * 16.0 / duration) - movePresenceAt(index * 16.0 / duration));
    };
    const double start = closing ? side : std::min(side, rowHeight);
    const double end = closing ? 0.0 : side;
    QString steps;
    for (qsizetype index = 0; index < bands.size(); ++index) {
        steps += QStringLiteral(" %1").arg(bands.at(index));
    }
    for (qsizetype index = 0; index < bands.size(); ++index) {
        const double before = index == 0 ? start : bands.at(index - 1);
        const double step = closing ? before - bands.at(index) : bands.at(index) - before;
        if (std::abs(before - end) <= 2.0) {
            break;
        }
        QVERIFY2(step >= 1.0, qPrintable(QStringLiteral("frame %1:%2").arg(index).arg(steps)));
        // At most the seam's own first steps, some 16 px under the wide
        // cover.
        if (index < 2) {
            QVERIFY2(step <= seamStep(index) + 1.5 && step <= 20.0,
                     qPrintable(QStringLiteral("a jump in frame %1 (the seam's %2):%3")
                                    .arg(index).arg(seamStep(index)).arg(steps)));
        }
        if (index > 0 && index < 6) {
            QVERIFY2(std::abs(tops.at(index) - tops.at(index - 1)) >= 1.0,
                     qPrintable(QStringLiteral("the library held in frame %1").arg(index)));
        }
    }
}

void UiMotionTest::nowPlayingLibrarySlidesWithTheCoversPlace_data() {
    QTest::addColumn<bool>("narrow");
    QTest::addColumn<QString>("move");
    // A track without a cover grows its stand-in's place the same way. A
    // cover that comes or goes moves nothing (see
    // nowPlayingCoverAndStandInCrossFadeInPlace).
    for (const bool narrow : {false, true}) {
        for (const char *move : {"first play", "first play, no cover"}) {
            QTest::addRow("%s, %s", narrow ? "1000x720" : "1600x1000", move) << narrow << QString::fromLatin1(move);
        }
    }
}

// The library slides with the cover's place, at Kirigami's own speed, frame
// by frame at 60 Hz, on the curve and over the time the panel gives its
// move (a jump of some 100 px, four rows, in the first frames of the first
// Play reads as the library cross-fading between two places): at whole
// opacity, one way, never more than two of its rows in a frame, and,
// under the wide cover, over many frames, more than half of the way in the
// move's first 200 ms (over 450 ms with a quarter of OutQuad it was still
// over half of its way, some 330 px, from its place then, while the queue
// and the plot already read as playing), and never faster than 1.2 times
// its mean speed, some 1,250 px/s (peaking mid-way at 1.55 times it, some
// 1,600 px/s, its rows smeared).
void UiMotionTest::nowPlayingLibrarySlidesWithTheCoversPlace() {
    QFETCH(bool, narrow);
    QFETCH(QString, move);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QVERIFY(units->longDuration() > 0);
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *library = named(window, "libraryView");
    QVERIFY(panel && header && library);
    const double rowHeight = qvariant_cast<QObject *>(window->property("uiPalette"))->property("rowHeight").toDouble();
    QVERIFY(rowHeight > 0);
    QObject *animation = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(animation != nullptr);
    const char *driven = "presence";
    QTRY_COMPARE(panel->property("wideRoom").toBool(), !narrow);
    QTRY_VERIFY(libraryFollows(panel, header));

    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"),
              move == QStringLiteral("first play") ? covers.first : QString());
    QVERIFY(animation->property("running").toBool());
    const int duration = animation->property("duration").toInt();
    QCOMPARE(duration, panel->property("moveDuration").toInt());
    QCOMPARE(duration, narrow ? units->longDuration() : units->veryLongDuration());
    QVERIFY(QMetaObject::invokeMethod(animation, "pause"));
    if (handover->property("running").toBool()) {
        // The lines' fade runs with the move.
        QCOMPARE(handover->property("duration").toInt(), duration);
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    }
    const QEasingCurve curve = animation->property("easing").value<QEasingCurve>();
    const double from = animation->property("from").toDouble();
    const double to = animation->property("to").toDouble();

    QList<double> tops;
    const double frame = 1000.0 / 60.0;
    for (int index = 0;; ++index) {
        const double progress = std::min(1.0, index * frame / duration);
        panel->setProperty(driven, from + (to - from) * curve.valueForProgress(progress));
        if (handover->property("running").toBool()) {
            panel->setProperty("handover", progress);
        }
        QVERIFY(QTest::qWaitFor([&]() { return libraryFollows(panel, header); }));
        QCOMPARE(opacityUpTo(library, window->contentItem()), 1.0);
        tops.push_back(sceneRectOf(header).top());
        if (progress >= 1.0) {
            break;
        }
    }
    // The library follows the panel's whole growth.
    const double travel = tops.last() - tops.first();
    QVERIFY2(std::abs(travel - (panel->property("layoutHeight").toDouble() - panel->property("restHeight").toDouble()))
                 < 0.5,
             qPrintable(QString::number(travel)));
    QVERIFY2(std::abs(travel) > rowHeight, qPrintable(QString::number(travel)));
    double largest = 0;
    for (qsizetype index = 1; index < tops.size(); ++index) {
        const double step = tops.at(index) - tops.at(index - 1);
        QVERIFY2(step * travel >= 0, qPrintable(QString::number(index)));
        largest = std::max(largest, std::abs(step));
    }
    // Two rows, or the curve's own first frame where that is a hair more:
    // an eighth of the way, which is under two rows up to sixteen rows of
    // travel, as the default font's wide layout has on the row grid; a
    // smaller font's rows are a few more to the same cover.
    QVERIFY2(largest <= std::max(2 * rowHeight, 0.125 * std::abs(travel)),
             qPrintable(QStringLiteral("%1 px in a frame of %2 px over %3 ms").arg(largest).arg(travel).arg(duration)));
    if (!narrow) {
        // At least the band's growth from the row to the wide cover, as
        // wide as the sidebar.
        QVERIFY2(std::abs(travel) >= panel->width() - panel->property("idleRowHeight").toDouble() - 0.5,
                 qPrintable(QString::number(travel)));
        QVERIFY2(tops.size() >= 20, qPrintable(QString::number(tops.size())));
        // 200 ms in, more than half of the way.
        const qsizetype at200 = qsizetype(std::floor(200.0 / frame));
        QVERIFY(at200 < tops.size());
        const double done = (tops.at(at200) - tops.first()) / travel;
        QVERIFY2(done >= 0.5, qPrintable(QStringLiteral("%1 of the way at %2 ms").arg(done).arg(at200 * frame)));
        // Its fastest frame, in px/s, against 1.2 times its mean speed,
        // with a pixel's rounding.
        const double peak = largest * 60.0;
        const double meanSpeed = std::abs(travel) * 1000.0 / duration;
        QVERIFY2(peak <= 1.2 * meanSpeed + 60.0,
                 qPrintable(QStringLiteral("%1 px/s over %2 px, its mean %3").arg(peak).arg(travel).arg(meanSpeed)));
    }
    QVERIFY(finish(animation));
    QVERIFY(finish(handover));
}

// With animations off, the first track shows the full layout at once, and
// nothing loaded the compact row.
void UiMotionTest::nowPlayingGrowsAtOnceWithAnimationsOff() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(0);
    units->setLongDuration(0);
    QQuickItem *header = named(window, "libraryHeader");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(growth != nullptr);
    QTRY_VERIFY(libraryFollows(panel, header));
    const double rest = panel->property("restHeight").toDouble();
    QCOMPARE(panel->height(), rest);

    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"));
    QVERIFY(!growth->property("running").toBool());
    QCOMPARE(panel->property("presence").toDouble(), 1.0);
    QCOMPARE(panel->implicitHeight(), panel->property("layoutHeight").toDouble());
    QTRY_VERIFY(libraryFollows(panel, header));
    QCOMPARE(panel->height(), panel->property("layoutHeight").toDouble());
    QVERIFY(!named(window, "nowPlayingIdleRow")->isVisible());

    clearPlayback(bridge);
    QVERIFY(!growth->property("running").toBool());
    QCOMPARE(panel->property("presence").toDouble(), 0.0);
    QCOMPARE(panel->implicitHeight(), rest);
    QTRY_VERIFY(libraryFollows(panel, header));
    QVERIFY(named(window, "nowPlayingIdleRow")->isVisible());
    QVERIFY(!named(window, "nowPlayingCoverArea")->isVisible());
}

void UiMotionTest::nowPlayingShowsATrackThatDoesNotPlayAtOnce_data() {
    QTest::addColumn<bool>("narrow");
    QTest::newRow("wide") << false;
    QTest::newRow("narrow") << true;
}

// The track the session before left comes from the backend after the window
// has loaded, stopped: it shows at once, whole, with Kirigami's durations
// too, the cover, the lines and the library in place and nothing moving (it
// grew from the compact row as the first Play does, and pushed the library
// some 400 px down in a window that had only just opened). Clearing the
// queue still shrinks it into the compact row, and the first Play after
// that still grows from it.
void UiMotionTest::nowPlayingShowsATrackThatDoesNotPlayAtOnce() {
    QFETCH(bool, narrow);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *area = named(window, "nowPlayingCoverArea");
    QQuickItem *cover = named(window, "nowPlayingCover");
    QQuickItem *row = named(window, "nowPlayingIdleRow");
    QVERIFY(header && area && cover && row);
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(growth != nullptr);
    QVERIFY(units->longDuration() > 0 && units->veryLongDuration() > 0);
    QTRY_VERIFY(libraryFollows(panel, header));
    QVERIFY(panel->property("idle").toBool());
    QCOMPARE(panel->property("presence").toDouble(), 0.0);
    QCOMPARE(panel->height(), panel->property("restHeight").toDouble());
    QSignalSpy started(growth, SIGNAL(started()));

    showStoppedTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    QVERIFY(!panel->property("idle").toBool());
    // In the frame the backend told it: no move runs, and none did.
    QVERIFY(!growth->property("running").toBool());
    QCOMPARE(started.count(), 0);
    QCOMPARE(panel->property("presence").toDouble(), 1.0);
    QCOMPARE(panel->implicitHeight(), panel->property("layoutHeight").toDouble());
    QVERIFY(!row->isVisible());
    QVERIFY(area->isVisible());
    QCOMPARE(area->height(), panel->property("coverSize").toDouble());
    QCOMPARE(cover->opacity(), 1.0);
    for (const QString &name : narrow ? kNarrowLines : kWideLines) {
        QQuickItem *text = itemNamed(panel, QStringLiteral("nowPlaying") + name);
        QVERIFY2(text != nullptr, qPrintable(name));
        if (text->isVisible()) {
            QCOMPARE(text->parentItem()->parentItem()->opacity(), 1.0);
        }
    }
    QCOMPARE(textOf(panel, narrow ? "nowPlayingNarrowTitle" : "nowPlayingTitle"), QStringLiteral("First"));
    QTRY_VERIFY(libraryFollows(panel, header));
    QCOMPARE(panel->height(), panel->property("layoutHeight").toDouble());
    QCOMPARE(started.count(), 0);

    // Its Play changes nothing of the layout.
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QVERIFY(!growth->property("running").toBool());
    QCOMPARE(panel->property("presence").toDouble(), 1.0);
    QCOMPARE(started.count(), 0);

    // The queue cleared: the move back to the compact row.
    clearPlayback(bridge);
    QVERIFY(panel->property("idle").toBool());
    QVERIFY(growth->property("running").toBool());
    QCOMPARE(growth->property("to").toDouble(), 0.0);
    QVERIFY(finish(growth));
    QCOMPARE(panel->property("presence").toDouble(), 0.0);

    // And the first Play after it: the move from the row.
    showTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), covers.first);
    QVERIFY(growth->property("running").toBool());
    QCOMPARE(growth->property("from").toDouble(), 0.0);
    QCOMPARE(growth->property("to").toDouble(), 1.0);
    QVERIFY(finish(growth));
    QVERIFY(finish(handover));
}

void UiMotionTest::nowPlayingCoverAndStandInCrossFadeInPlace_data() {
    QTest::addColumn<bool>("narrow");
    QTest::addColumn<bool>("nextTrack");
    for (const bool narrow : {false, true}) {
        QTest::addRow("%s, the next track has no cover", narrow ? "1000x720" : "1600x1000") << narrow << true;
        QTest::addRow("%s, the track's cover goes", narrow ? "1000x720" : "1600x1000") << narrow << false;
    }
}

// Between a track with a cover and one without, wide or narrow, nothing of
// the panel moves (without a cover's place for a track without a cover, the
// change would move the library some 360 to 400 px and slide the lines
// sideways): the track without one has a stand-in in the cover's place, and
// the two cross-fade there as two covers do, over longDuration, the one
// before fading out over the playing track's, which shows whole under it. In
// every frame of the change the panel's height, the library's place, the
// cover's place and where the lines are stay as they were; the stand-in going
// out keeps its own title.
void UiMotionTest::nowPlayingCoverAndStandInCrossFadeInPlace() {
    QFETCH(bool, narrow);
    QFETCH(bool, nextTrack);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QVERIFY(units->longDuration() > 0);
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *area = named(window, "nowPlayingCoverArea");
    QQuickItem *cover = named(window, "nowPlayingCover");
    QVERIFY(panel && header && area && cover);
    // The layout of a track without a cover is gone, with its mark and its
    // animation.
    QVERIFY(named(window, "nowPlayingBareMark") == nullptr);
    QVERIFY(!panel->property("coverGrowthAnimation").isValid());
    QQuickItem *standIn = itemNamed(cover, QStringLiteral("albumArtStandIn"));
    QQuickItem *standInMark = itemNamed(cover, QStringLiteral("albumArtStandInMark"));
    QVERIFY(standIn && standInMark);
    // No text in it.
    QVERIFY(itemNamed(cover, QStringLiteral("albumArtStandInTitle")) == nullptr);
    QObject *presence = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(handover && presence);
    const QStringList lines = narrow ? kNarrowLines : kWideLines;
    const QString layout = narrow ? QStringLiteral("narrow") : QStringLiteral("wide");
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    QVERIFY(grown(panel));
    QTRY_COMPARE(panel->property("layoutMode").toString(), layout);
    QTRY_VERIFY(libraryFollows(panel, header));
    QTRY_VERIFY(panelIdle(panel, lines));
    const double sourceSize = cover->property("coverSourceSize").toDouble();
    QQuickItem *column = itemNamed(panel, narrow ? QStringLiteral("nowPlayingNarrowText")
                                                 : QStringLiteral("nowPlayingWideText"));
    QVERIFY(column != nullptr);
    // The panel, the library's header, the cover's place and the lines'
    // column, in the window.
    const auto geometry = [&]() {
        return QList<QRectF>{sceneRectOf(panel), sceneRectOf(header), sceneRectOf(area), sceneRectOf(cover),
                             sceneRectOf(column)};
    };
    const QList<QRectF> still = geometry();
    QCOMPARE(cover->width(), narrow ? panel->property("narrowLayoutCoverSize").toDouble() : panel->width());

    // The outgoing covers that show, the oldest first.
    const auto outgoing = [&]() {
        QList<QQuickItem *> found;
        for (QQuickItem *item : itemsNamed(cover, QStringLiteral("albumArtOutgoing"))) {
            if (item->isVisible()) {
                found.push_back(item);
            }
        }
        return found;
    };
    // The track with a cover, then one without, then one with, ...
    bool second = false;
    const auto change = [&](bool toCover) {
        second = !second;
        if (nextTrack) {
            showTrack(bridge, second ? kTrackA2 : kTrackA1, second ? QStringLiteral("Second") : QStringLiteral("First"),
                      QStringLiteral("Album A"), toCover ? covers.first : QString());
        } else {
            bridge->setProperty("currentTrackCoverPath", toCover ? covers.first : QString());
        }
    };
    // Sampled through the change, paused at each point.
    const auto sampled = [&](bool toCover) {
        change(toCover);
        // A cross-fade of covers, not a move: nothing grows or shrinks.
        QVERIFY(!presence->property("running").toBool());
        QVERIFY(handover->property("running").toBool());
        QCOMPARE(handover->property("duration").toInt(), units->longDuration());
        QCOMPARE(panel->property("layoutMode").toString(), layout);
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
        double lastOut = 1.0;
        const int steps = 40;
        for (int step = 0; step < steps; ++step) {
            const double at = double(step) / steps;
            const QString where = QStringLiteral("%1 at %2").arg(toCover ? "to a cover" : "to none").arg(at);
            panel->setProperty("handover", at);
            QVERIFY2(QTest::qWaitFor([&]() { return libraryFollows(panel, header); }), qPrintable(where));
            // Nothing moves.
            QVERIFY2(geometry() == still, qPrintable(where));
            QCOMPARE(panel->property("presence").toDouble(), 1.0);
            QCOMPARE(cover->property("coverSourceSize").toDouble(), sourceSize);
            // The playing track's, whole, under the one before going out.
            QCOMPARE(cover->opacity(), 1.0);
            QCOMPARE(cover->property("hasCover").toBool(), toCover);
            QCOMPARE(standIn->isVisible(), !toCover);
            const QList<QQuickItem *> before = outgoing();
            QVERIFY2(before.size() == 1, qPrintable(where));
            QVERIFY2(before.first()->opacity() <= lastOut && before.first()->opacity() > 0.0, qPrintable(where));
            lastOut = before.first()->opacity();
            // What goes out is what showed: the cover, or the stand-in
            // with its mark, and no text.
            QQuickItem *outgoingStandIn = itemNamed(before.first(), QStringLiteral("albumArtOutgoingStandIn"));
            QVERIFY(outgoingStandIn != nullptr);
            QCOMPARE(outgoingStandIn->isVisible(), toCover);
            QQuickItem *shownStandIn = toCover ? outgoingStandIn : standIn;
            QQuickItem *shownMark = itemNamed(shownStandIn, QStringLiteral("albumArtStandInMark"));
            QVERIFY2(shownMark != nullptr && shownMark->isVisible(), qPrintable(where));
            QVERIFY(!shownStandIn->property("title").isValid());
            QVERIFY(!shownStandIn->property("subtitle").isValid());
        }
        QVERIFY2(lastOut < 0.05, qPrintable(QString::number(lastOut)));
        QVERIFY(finish(handover));
        QTRY_VERIFY(panelIdle(panel, lines));
        QVERIFY(outgoing().isEmpty());
        QCOMPARE(geometry(), still);
    };
    sampled(false);
    if (QTest::currentTestFailed()) return;
    sampled(true);
    if (QTest::currentTestFailed()) return;

    // At Kirigami's speed, frame by frame, on the test's time: the
    // library's header and the panel never move.
    QString moved;
    for (const bool toCover : {false, true}) {
        SteppedAnimationDriver driver;
        change(toCover);
        QVERIFY(handover->property("running").toBool());
        QVERIFY(framesToEnd(driver, window, handover, [&]() {
            if (moved.isEmpty() && geometry() != still) {
                moved = QStringLiteral("header at %1, panel %2 high")
                            .arg(sceneRectOf(header).top()).arg(panel->height());
            }
        }));
        QTRY_VERIFY(panelIdle(panel, lines));
        QVERIFY2(moved.isEmpty(), qPrintable(moved));
    }

    // A track without a cover of another album: the same stand-in, which
    // does not fade over itself, as every track without a cover has the
    // same mark.
    bridge->setProperty("currentTrackCoverPath", QString());
    QTRY_VERIFY(panelIdle(panel, lines));
    showTrack(bridge, kTrackB1, QStringLiteral("Third"), QStringLiteral("Album B"), QString());
    if (handover->property("running").toBool()) {
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
        panel->setProperty("handover", 0.5);
        QVERIFY(outgoing().isEmpty());
        QVERIFY(standIn->isVisible());
        QVERIFY(QMetaObject::invokeMethod(handover, "resume"));
    }
    QCOMPARE(geometry(), still);
    QTRY_VERIFY(panelIdle(panel, lines));
    showTrack(bridge, kTrackA1, QStringLiteral("Fourth"), QStringLiteral("Album B"), QString());
    QVERIFY(outgoing().isEmpty());
    QCOMPARE(geometry(), still);
}

// With animations off, a cover and the stand-in for one change at once, in
// place.
void UiMotionTest::nowPlayingCoverAndStandInChangeAtOnceWithAnimationsOff() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(0);
    units->setLongDuration(0);
    QQuickItem *cover = named(window, "nowPlayingCover");
    QQuickItem *header = named(window, "libraryHeader");
    QVERIFY(panel && cover && header);
    QQuickItem *standIn = itemNamed(cover, QStringLiteral("albumArtStandIn"));
    QVERIFY(standIn && handover);
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    QCOMPARE(panel->property("layoutMode").toString(), QStringLiteral("wide"));
    QCOMPARE(cover->width(), panel->width());
    QVERIFY(!standIn->isVisible());
    QTRY_VERIFY(libraryFollows(panel, header));
    const double height = panel->implicitHeight();
    const double headerTop = sceneRectOf(header).top();

    showTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), QString());
    QVERIFY(!handover->property("running").toBool());
    QCOMPARE(panel->property("layoutMode").toString(), QStringLiteral("wide"));
    QVERIFY(standIn->isVisible());
    QVERIFY(!shownIn(panel, "albumArtOutgoing"));
    QCOMPARE(cover->width(), panel->width());
    QCOMPARE(cover->opacity(), 1.0);
    QCOMPARE(panel->implicitHeight(), height);
    QVERIFY(panelIdle(panel, kWideLines));
    QTRY_VERIFY(libraryFollows(panel, header));
    QCOMPARE(sceneRectOf(header).top(), headerTop);

    bridge->setProperty("currentTrackCoverPath", covers.second);
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(!standIn->isVisible());
    QVERIFY(!shownIn(panel, "albumArtOutgoing"));
    QCOMPARE(cover->width(), panel->width());
    QCOMPARE(cover->opacity(), 1.0);
    QCOMPARE(panel->implicitHeight(), height);
    QCOMPARE(panel->implicitHeight(), panel->property("wideLayoutHeight").toDouble());
    QCOMPARE(sceneRectOf(header).top(), headerTop);
}

// Back to nothing loaded, as when the queue is cleared, the full layout
// shrinks into the compact row over longDuration, from the height it showed,
// so the library does not jump; and so does a growth cut short.
void UiMotionTest::nowPlayingShrinksBackIntoTheCompactRow() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setLongDuration(1000);
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *row = named(window, "nowPlayingIdleRow");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(growth != nullptr);
    QTRY_VERIFY(libraryFollows(panel, header));
    const double rest = panel->property("restHeight").toDouble();
    const double idleTop = sceneRectOf(header).top();
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    QVERIFY(grown(panel));
    QTRY_VERIFY(libraryFollows(panel, header));
    const double full = panel->height();
    const double fullTop = sceneRectOf(header).top();

    // From the height it showed, though the lines that gave it are gone.
    clearPlayback(bridge);
    QVERIFY(panel->property("idle").toBool());
    QVERIFY(growth->property("running").toBool());
    QCOMPARE(growth->property("to").toDouble(), 0.0);
    QVERIFY(onTheMoveCurve(growth));
    QCOMPARE(panel->implicitHeight(), full);
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    QTRY_VERIFY(libraryFollows(panel, header));
    QCOMPARE(sceneRectOf(header).top(), fullTop);
    for (const double at : {0.75, 0.5, 0.25, 0.1, 0.05}) {
        panel->setProperty("presence", at);
        const QString where = QString::number(at);
        QVERIFY2(QTest::qWaitFor([&]() { return libraryFollows(panel, header); }), qPrintable(where));
        QVERIFY2(std::abs(panel->height() - grownHeight(panel, at, full)) <= 0.5, qPrintable(where));
        // The row back only as the cover goes, by the move's time.
        const double elapsed = moveTimeAt(at) * growth->property("duration").toDouble();
        QCOMPARE(row->isVisible(), elapsed < 0.45 * units->shortDuration());
    }
    QVERIFY(finish(growth));
    QTRY_VERIFY(libraryFollows(panel, header));
    QCOMPARE(panel->height(), rest);
    QCOMPARE(sceneRectOf(header).top(), idleTop);
    QVERIFY(row->isVisible());
    QCOMPARE(row->opacity(), 1.0);
    QVERIFY(!named(window, "nowPlayingCoverArea")->isVisible());

    // A growth cut short shrinks from where it got to.
    showTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), covers.first);
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    panel->setProperty("presence", 0.6);
    QTRY_VERIFY(libraryFollows(panel, header));
    const double partway = panel->height();
    QVERIFY(partway > rest && partway < full);
    clearPlayback(bridge);
    QVERIFY(growth->property("running").toBool());
    QCOMPARE(growth->property("from").toDouble(), 0.6);
    QCOMPARE(panel->implicitHeight(), partway);
    QVERIFY(QMetaObject::invokeMethod(growth, "complete"));
    QCOMPARE(panel->implicitHeight(), rest);
}

void UiMotionTest::nowPlayingGoingIdleClosesWithoutATrailingBand_data() {
    QTest::addColumn<bool>("narrow");
    QTest::newRow("wide") << false;
    QTest::newRow("narrow") << true;
}

// Stop to nothing loaded closes with no band of nothing trailing the cover
// (the lines were out at some 200 ms, and a band of 38 px, shrinking,
// followed the cover for some 150): beside and under the narrow cover the
// cover stays until the seam comes up to its foot and then goes up with it,
// each line staying where it was until then; under the wide one the
// cover's foot goes up from the first frame, the seam less the lines' room,
// the lines with it, in all their room until the cover has gone. Each line
// is gone as the seam reaches it (under the wide cover, its baseline),
// never under it, and no more than three frames, some 50 ms, show a gap
// between the cover and the seam with no line in it, shrinking; under the
// wide cover five, the last of the move, in which "Nothing playing" comes
// back over it, as the lines stay until then (they went in the move's
// first part, and the cover alone shrank for some 180 ms, naming nothing).
// The time is as it was.
void UiMotionTest::nowPlayingGoingIdleClosesWithoutATrailingBand() {
    QFETCH(bool, narrow);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *area = named(window, "nowPlayingCoverArea");
    QQuickItem *seam = named(window, "nowPlayingSeam");
    QQuickItem *header = named(window, "libraryHeader");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(area && seam && header && growth);
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    QVERIFY(grown(panel));
    QVERIFY(finish(handover));
    QTRY_VERIFY(libraryFollows(panel, header));
    const double side = area->height();
    const double coverTop = sceneRectOf(area).top();
    QList<PanelLine> lines;
    QList<double> tops;
    for (const QString &name : narrow ? kNarrowLines : kWideLines) {
        const PanelLine line = panelLine(panel, name);
        // A row kept with no text draws nothing.
        if (line.text().isEmpty()) {
            continue;
        }
        lines.push_back(line);
        // Under the wide cover, from its foot.
        tops.push_back(sceneRectOf(line.line()).top() - (narrow ? 0.0 : coverTop + side));
    }
    QList<double> before(lines.size(), 1.0);

    clearPlayback(bridge);
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    QVERIFY(onTheMoveCurve(growth));
    const int duration = growth->property("duration").toInt();
    QCOMPARE(duration, narrow ? units->longDuration() : units->veryLongDuration());
    int blankFrames = 0;
    for (int frame = 1;; ++frame) {
        const double progress = frame * 1000.0 / 60.0 / duration;
        if (progress >= 1.0) {
            break;
        }
        const QString where = QStringLiteral("%1 ms").arg(progress * duration);
        panel->setProperty("presence", 1.0 - movePresenceAt(progress));
        QVERIFY2(QTest::qWaitFor([&]() { return libraryFollows(panel, header); }), qPrintable(where));
        QVERIFY(QQuickTest::qWaitForPolish(window));
        const double seamTop = sceneRectOf(seam).top();
        const QRectF band = sceneRectOf(area);
        // Narrow, the cover whole until the seam is at its foot, then up
        // with it; wide, the seam less the lines' room, from the start.
        const double foot = narrow ? std::min(band.top() + side, seamTop)
                                   : std::min(band.top() + side, seamTop - panel->property("wideTextRoom").toDouble());
        QVERIFY2(std::abs(band.bottom() - foot) <= 1.5,
                 qPrintable(QStringLiteral("the cover to %1, the seam at %2, at %3").arg(band.bottom()).arg(seamTop).arg(where)));
        if (!narrow && frame <= 3) {
            QVERIFY2(band.bottom() < coverTop + side - 0.5,
                     qPrintable(QStringLiteral("the cover whole at %1").arg(where)));
        }
        double shownMost = 0.0;
        for (qsizetype index = 0; index < lines.size(); ++index) {
            QQuickItem *line = lines.at(index).line();
            const double shown = opacityUpTo(line, panel);
            QVERIFY2(shown <= before.at(index), qPrintable(where));
            // Under the wide cover the lines name the track until the move's
            // last part, where "Nothing playing" comes back (they faded from
            // the first frame, some 0.2 at three tenths of the way).
            QVERIFY2(narrow || panel->property("presence").toDouble() < 0.3 || shown >= 0.9,
                     qPrintable(QStringLiteral("line %1 at %2 at %3").arg(index).arg(shown).arg(where)));
            before[index] = shown;
            if (shown > 0.0) {
                QVERIFY2((narrow ? sceneRectOf(line).bottom() : baselineOf(lines.at(index))) <= seamTop + 1.5
                             && std::abs(sceneRectOf(line).top() - (narrow ? 0.0 : band.bottom()) - tops.at(index)) <= 1.0,
                         qPrintable(QStringLiteral("line %1 from %2 to %3, the seam at %4, at %5")
                                        .arg(index).arg(sceneRectOf(line).top()).arg(sceneRectOf(line).bottom())
                                        .arg(seamTop).arg(where)));
            }
            shownMost = std::max(shownMost, shown);
        }
        blankFrames += seamTop - band.bottom() > 1.5 && shownMost < 0.05 ? 1 : 0;
    }
    QVERIFY2(blankFrames <= (narrow ? 2 : 5), qPrintable(QStringLiteral("%1 frames of a blank band").arg(blankFrames)));
    QVERIFY(finish(growth));
}

void UiMotionTest::nowPlayingMoveTurnedBackJumpsNowhere_data() {
    QTest::addColumn<bool>("narrow");
    QTest::addColumn<bool>("closing");
    QTest::addColumn<double>("at");
    QTest::newRow("wide, play as it closes") << false << true << 0.92;
    QTest::newRow("wide, play late as it closes") << false << true << 0.4;
    QTest::newRow("narrow, play as it closes") << true << true << 0.9;
    QTest::newRow("wide, clear as it opens") << false << false << 0.2;
    QTest::newRow("wide, clear late as it opens") << false << false << 0.7;
    QTest::newRow("narrow, clear as it opens") << true << false << 0.9;
}

// The first Play and its reverse are drawn by different rules, so a move
// that turns back goes on from what shows: the cover's band, each line's
// place and opacity and the panel's height are the same the moment it turns.
void UiMotionTest::nowPlayingMoveTurnedBackJumpsNowhere() {
    QFETCH(bool, narrow);
    QFETCH(bool, closing);
    QFETCH(double, at);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(400);
    units->setLongDuration(1000);
    units->setVeryLongDuration(2000);
    QQuickItem *area = named(window, "nowPlayingCoverArea");
    QQuickItem *header = named(window, "libraryHeader");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(area && header && growth);
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    const auto play = [&]() {
        showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    };
    play();
    if (closing) {
        QVERIFY(grown(panel));
        QVERIFY(finish(handover));
        clearPlayback(bridge);
    }
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    panel->setProperty("presence", at);
    QVERIFY(QTest::qWaitFor([&]() { return libraryFollows(panel, header); }));
    QVERIFY(QQuickTest::qWaitForPolish(window));
    const QStringList names = narrow ? kNarrowLines : kWideLines;
    const auto state = [&]() {
        QList<double> values{panel->implicitHeight(), area->height()};
        for (const QString &name : names) {
            QQuickItem *line = panelLine(panel, name).line();
            const double shown = line->opacity();
            values.push_back(shown);
            values.push_back(shown > 0.05 ? line->parentItem()->y() : 0.0);
        }
        return values;
    };
    const QList<double> turning = state();
    if (closing) {
        play();
    } else {
        clearPlayback(bridge);
    }
    QVERIFY(growth->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    panel->setProperty("presence", at);
    const QList<double> turned = state();
    QCOMPARE(turned.size(), turning.size());
    for (qsizetype index = 0; index < turned.size(); ++index) {
        // Places to a pixel, opacities to a hundredth.
        const bool place = index < 2 || index % 2 == 1;
        QVERIFY2(std::abs(turned.at(index) - turning.at(index)) <= (place ? 1.0 : 0.01),
                 qPrintable(QStringLiteral("value %1 from %2 to %3").arg(index).arg(turning.at(index)).arg(turned.at(index))));
    }
    QVERIFY(QMetaObject::invokeMethod(growth, "resume"));
    QVERIFY(finish(growth));
}

void UiMotionTest::nowPlayingGoingIdleIsTheFirstPlayReversed_data() {
    QTest::addColumn<bool>("narrow");
    QTest::addColumn<bool>("withCover");
    QTest::addColumn<bool>("runsOut");
    // Each pair of the three: the layout, a cover or its stand-in, and the
    // order the backend empties the track in.
    QTest::newRow("wide, cover, stop and clear") << false << true << false;
    QTest::newRow("wide, no cover, queue runs out") << false << false << true;
    QTest::newRow("narrow, cover, queue runs out") << true << true << true;
    QTest::newRow("narrow, no cover, stop and clear") << true << false << false;
}

// Back to nothing loaded, as when Stop and Clear empty the queue or it runs
// out, is the first Play backwards (not the cover and the lines gone in one
// frame, the tile's own disc mark alone in the band as it shrinks, and
// "Nothing playing" only at its end): the track that showed, its cover or its
// stand-in and its lines, stays while the panel shrinks, the lines fading out
// as the seam comes up to them, before the row comes back, and the row and the cover
// handing over by the move's time. Every frame shows that track, the two
// handing over, or the row: never neither, never a tile with nothing of the
// track in it, and never the disc mark, which is gone. Once shrunk, the panel
// holds nothing more.
void UiMotionTest::nowPlayingGoingIdleIsTheFirstPlayReversed() {
    QFETCH(bool, narrow);
    QFETCH(bool, withCover);
    QFETCH(bool, runsOut);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *area = named(window, "nowPlayingCoverArea");
    QQuickItem *tile = named(window, "nowPlayingCover");
    QQuickItem *row = named(window, "nowPlayingIdleRow");
    QQuickItem *lines = named(window, "nowPlayingLines");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(panel && area && tile && row && lines && handover && growth);
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    // The disc mark is gone from the tile.
    QVERIFY(itemNamed(window->contentItem(), QStringLiteral("albumArtPlaceholderGlyph")) == nullptr);
    const QString cover = withCover ? covers.first : QString();
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), cover);
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    QVERIFY(grown(panel));
    QVERIFY(finish(handover));
    const PanelLine title = panelLine(panel, narrow ? QStringLiteral("NarrowTitle") : QStringLiteral("Title"));
    QCOMPARE(title.text(), QStringLiteral("First"));
    QCOMPARE(tile->property("hasCover").toBool(), withCover);
    QCOMPARE(tile->property("standInShown").toBool(), !withCover);

    struct Frame {
        double presence;
        double cover;
        double row;
        double lines;
        QString problem;
    };
    QList<Frame> frames;
    const auto look = [&]() {
        Frame frame;
        frame.presence = panel->property("presence").toDouble();
        frame.cover = area->isVisible() && tile->isVisible() ? tile->opacity() : 0.0;
        frame.row = row->isVisible() ? row->opacity() : 0.0;
        frame.lines = lines->isVisible() && title.line()->isVisible() ? lines->opacity() * title.line()->opacity() : 0.0;
        // What the tile shows is the track that went: its cover, or the
        // stand-in for one, never the tile at rest.
        if (frame.cover > 0) {
            const bool held = !tile->property("idle").toBool()
                && (withCover ? tile->property("hasCover").toBool()
                                    && tile->property("coverPath").toString() == cover
                              : tile->property("standInShown").toBool());
            if (!held) {
                frame.problem = QStringLiteral("the tile at %1 shows %2").arg(frame.cover)
                    .arg(tile->property("idle").toBool() ? QStringLiteral("nothing")
                                                         : tile->property("coverPath").toString());
            }
        }
        // The lines are the track's that went, whole.
        if (frame.lines > 0 && title.text() != QStringLiteral("First")) {
            frame.problem = QStringLiteral("the title \"%1\" at %2").arg(title.text()).arg(frame.lines);
        }
        frames.push_back(frame);
    };
    // Every frame of the move, at Kirigami's durations, on the test's time.
    SteppedAnimationDriver driver;
    if (runsOut) {
        // The last track ends: no track, then stopped.
        for (const char *property : {"currentTrackPath", "currentTrackTitle", "currentTrackArtist",
                                     "currentTrackAlbum", "currentTrackCoverPath"}) {
            bridge->setProperty(property, QString());
        }
        bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    } else {
        clearPlayback(bridge);
    }
    QVERIFY(panel->property("idle").toBool());
    QVERIFY(growth->property("running").toBool());
    QVERIFY(panel->property("holdsTrack").toBool());
    QVERIFY(QQuickTest::qWaitForPolish(window));
    look();
    QVERIFY(framesToEnd(driver, window, growth, look));
    QVERIFY2(frames.size() >= 10, qPrintable(QString::number(frames.size())));
    for (qsizetype index = 0; index < frames.size(); ++index) {
        const Frame &frame = frames.at(index);
        const QString where = QStringLiteral("frame %1 of %2 at %3").arg(index).arg(frames.size()).arg(frame.presence);
        QVERIFY2(frame.problem.isEmpty(), qPrintable(where + QStringLiteral(": ") + frame.problem));
        // The track, the row, or the two handing over: never neither.
        QVERIFY2(std::max(frame.cover, frame.row) >= 0.49,
                 qPrintable(where + QStringLiteral(": the cover %1, the row %2").arg(frame.cover).arg(frame.row)));
        // The lines gone before the row comes, as they come after it.
        QVERIFY2(frame.lines <= 0 || frame.row <= 0,
                 qPrintable(where + QStringLiteral(": the lines %1 over the row %2").arg(frame.lines).arg(frame.row)));
        if (index > 0) {
            const Frame &before = frames.at(index - 1);
            QVERIFY2(frame.lines <= before.lines && frame.cover <= before.cover && frame.row >= before.row,
                     qPrintable(where + QStringLiteral(": the lines %1 to %2, the cover %3 to %4, the row %5 to %6")
                                    .arg(before.lines).arg(frame.lines).arg(before.cover).arg(frame.cover)
                                    .arg(before.row).arg(frame.row)));
        }
    }
    // The lines and the cover went out over the move, not at its start.
    QVERIFY(frames.first().lines > 0.5);
    QVERIFY(frames.first().cover == 1.0);
    QVERIFY(std::any_of(frames.begin(), frames.end(),
                        [](const Frame &frame) { return frame.lines > 0 && frame.lines < 1; }));
    QVERIFY(std::any_of(frames.begin(), frames.end(),
                        [](const Frame &frame) { return frame.cover > 0 && frame.row > 0; }));
    QCOMPARE(frames.last().row, 1.0);
    // Shrunk: the row alone, and nothing held.
    QCOMPARE(panel->property("presence").toDouble(), 0.0);
    QVERIFY(!panel->property("holdsTrack").toBool());
    const QVariant held = panel->property("heldTrack");
    QVERIFY(!held.isValid() || held.isNull() || held.value<QJSValue>().isNull());
    QVERIFY(!area->isVisible());
    QVERIFY(row->isVisible());
    QCOMPARE(row->opacity(), 1.0);
    QVERIFY(tile->property("idle").toBool());
}

// Play while the panel shrinks into the compact row turns the move back
// from where it got to, into the next track: its cover and lines, not the
// ones of the track that went, and the tile never at rest.
void UiMotionTest::nowPlayingPlayDuringTheShrinkReversesIntoTheNextTrack() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setLongDuration(1000);
    units->setVeryLongDuration(2000);
    QQuickItem *tile = named(window, "nowPlayingCover");
    auto *growth = qvariant_cast<QObject *>(panel->property("presenceAnimation"));
    QVERIFY(panel && tile && growth);
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    QVERIFY(grown(panel));
    const PanelLine title = panelLine(panel, QStringLiteral("Title"));
    clearPlayback(bridge);
    QVERIFY(growth->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(growth, "pause"));
    panel->setProperty("presence", 0.8);
    QVERIFY(panel->property("holdsTrack").toBool());
    QCOMPARE(title.text(), QStringLiteral("First"));
    QCOMPARE(tile->property("coverPath").toString(), covers.first);
    QVERIFY(!tile->property("idle").toBool());

    showTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), covers.second);
    QVERIFY(!panel->property("idle").toBool());
    QVERIFY(!panel->property("holdsTrack").toBool());
    QVERIFY(growth->property("running").toBool());
    QCOMPARE(growth->property("from").toDouble(), 0.8);
    QCOMPARE(growth->property("to").toDouble(), 1.0);
    QCOMPARE(title.text(), QStringLiteral("Second"));
    QCOMPARE(tile->property("coverPath").toString(), covers.second);
    QVERIFY(!tile->property("idle").toBool());
    QVERIFY(grown(panel));
    QCOMPARE(title.text(), QStringLiteral("Second"));
    QCOMPARE(tile->property("coverPath").toString(), covers.second);
    QCOMPARE(tile->opacity(), 1.0);
}

// The first track after "Nothing playing" shows its cover and lines
// together, at once, whatever order they come in; a cover that changes
// after that is a late one and fades.
void UiMotionTest::nowPlayingLeavesNothingPlayingWithoutAFade() {
    QFETCH(bool, coverFirst);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QVERIFY(panel->property("idle").toBool());

    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first,
              coverFirst ? Order::CoverFirst : Order::PathFirst);
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(!shownIn(panel, "albumArtOutgoing"));
    QVERIFY(!anyLineFades(panel));
    QVERIFY(allLinesStill(panel));
    QVERIFY(grown(panel));

    bridge->setProperty("currentTrackCoverPath", covers.second);
    QVERIFY(handover->property("running").toBool());
    QVERIFY(shownIn(panel, "albumArtOutgoing"));
    QVERIFY(!anyLineFades(panel));
}

void UiMotionTest::nowPlayingLateCoverKeepsEveryLayerContinuous_data() {
    QTest::addColumn<double>("at");
    // The cover comes while the lines before go out, and while the playing
    // track's come in.
    QTest::newRow("going out") << 0.25;
    QTest::newRow("coming in") << 0.75;
}

// The next track's own cover comes while its lines fade in: no layer jumps.
// The lines go on from the opacity they have onto the cover's long curve;
// the cover before, which showed whole, fades out from 1.
void UiMotionTest::nowPlayingLateCoverKeepsEveryLayerContinuous() {
    QFETCH(double, at);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QVERIFY(units->longDuration() != units->shortDuration());
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    // Laid out: a line draws what fades in pieces of its width.
    QTRY_VERIFY(panelLine(panel, QStringLiteral("Title")).line()->width() > 0);
    QVERIFY(grown(panel));
    showTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), covers.first);
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->shortDuration());
    const PanelLine title = panelLine(panel, QStringLiteral("Title"));
    QQuickItem *outgoingCover = itemNamed(panel, QStringLiteral("albumArtOutgoing"));
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", at);
    const double outgoingBefore = title.outgoingOpacity();
    const double liveBefore = title.incomingOpacity();
    QCOMPARE(outgoingBefore, linesOut(panel, at));
    QCOMPARE(liveBefore, linesIn(panel, at));
    QVERIFY(!outgoingCover->isVisible());

    bridge->setProperty("currentTrackCoverPath", covers.second);
    // At once: every layer where it was; the cover before shows whole over
    // the new one, as it did before.
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->longDuration());
    QCOMPARE(panel->property("handover").toDouble(), 0.0);
    QCOMPARE(title.fades(), outgoingBefore > 0.0);
    if (title.fades()) {
        QCOMPARE(textOf(panel, "nowPlayingOutgoingTitle"), QStringLiteral("First"));
    }
    QCOMPARE(title.outgoingOpacity(), outgoingBefore);
    QCOMPARE(title.incomingOpacity(), liveBefore);
    QVERIFY(outgoingCover->isVisible());
    QCOMPARE(outgoingCover->opacity(), 1.0);
    QCOMPARE(outgoingCover->childItems().first()->property("source").toUrl().toString(), covers.first);

    // Then each goes one way only, on its curve, to the playing track: the
    // lines before out, then the playing track's in, from where they were.
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    double lines = outgoingBefore;
    double live = liveBefore;
    double cover = 1.0;
    for (const double next : {0.25, 0.5, 0.9}) {
        panel->setProperty("handover", next);
        const double nextLines = title.outgoingOpacity();
        const double nextLive = title.incomingOpacity();
        QVERIFY(outgoingCover->isVisible());
        const double nextCover = outgoingCover->opacity();
        QVERIFY(nextLines <= lines);
        QVERIFY(nextLive >= live);
        QVERIFY(nextCover < cover);
        QCOMPARE(nextLines, lineOut(panel, outgoingBefore, next));
        QCOMPARE(nextLive, lineIn(panel, outgoingBefore, liveBefore, next));
        QCOMPARE(nextCover, coversOut(next));
        // In sequence, never both texts at once.
        QVERIFY(nextLines == 0.0 || nextLive == 0.0);
        QVERIFY(lineStill(panel, QStringLiteral("ArtistAlbum")));
        lines = nextLines;
        live = nextLive;
        cover = nextCover;
    }
    QVERIFY(finish(handover));
    QVERIFY(!outgoingCover->isVisible());
    QVERIFY(allLinesStill(panel));
}

void UiMotionTest::nowPlayingThirdTrackGoesOnFromEveryLayer_data() {
    QTest::addColumn<double>("at");
    // C comes while A's lines go out, and once they have gone, while B's
    // come in.
    QTest::newRow("going out") << 0.1;
    QTest::newRow("coming in") << 0.3;
}

// A → B, B's own cover late, then C during that joined fade (#463): C's fade
// starts from what shows. A's lines go on out from where they got to; B's,
// as far as they came in, go out as layers of their own, each part from
// where it got to and cut in B's own gaps; what stayed still and C's lines
// change, B's go out whole; B's cover goes out whole, as it showed, under
// A's. No layer jumps, each then goes one way only, C's lines come in from
// nothing once the others have gone out, and the fade ends on C alone.
void UiMotionTest::nowPlayingThirdTrackGoesOnFromEveryLayer() {
    QFETCH(double, at);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(1000);
    units->setLongDuration(1500);
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    bridge->setProperty("currentTrackGenre", QStringLiteral("Rock"));
    tellTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2005, 1, covers.all.at(0));
    const PanelLine title = panelLine(panel, QStringLiteral("Title"));
    const PanelLine artistAlbum = panelLine(panel, QStringLiteral("ArtistAlbum"));
    const PanelLine details = panelLine(panel, QStringLiteral("Details"));
    QTRY_VERIFY(details.line()->width() > 0);
    QVERIFY(grown(panel));
    QVERIFY(panelIdle(panel, kWideLines));

    // B, the next track of the album, with the album's cover for now.
    tellTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), 2005, 2, covers.all.at(0));
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), 1000);
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.25);
    const double aWhenTheCoverCame = linesOut(panel, 0.25);
    const double bWhenTheCoverCame = linesIn(panel, 0.25);
    // B's own cover, late: it joins the fade.
    bridge->setProperty("currentTrackCoverPath", covers.all.at(1));
    QCOMPARE(handover->property("duration").toInt(), 1500);
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", at);
    // A's lines, from where they were when the cover came, going out, then
    // B's coming in, on their curves: one of them.
    const double a = lineOut(panel, aWhenTheCoverCame, at);
    const double b = lineIn(panel, aWhenTheCoverCame, bWhenTheCoverCame, at);
    QVERIFY(a > 0.0 ? b == 0.0 : b > 0.0);
    QCOMPARE(title.outgoingOpacity(), a);
    QCOMPARE(title.incomingOpacity(), b);
    QCOMPARE(details.stillTexts(), QStringList{QStringLiteral("2005 · Rock · Track")});
    QVERIFY(lineStill(panel, QStringLiteral("ArtistAlbum")));
    const PanelLook before = panelLook(panel, kWideLines);
    QCOMPARE(before.cover.size(), 2);

    // C, of another album, in BridgeClient's order.
    tellTrack(bridge, kTrackB1, QStringLiteral("Third"), QStringLiteral("Album C"), 2007, 3, covers.all.at(2));
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(panel->property("handover").toDouble(), 0.0);
    QCOMPARE(handover->property("duration").toInt(), 1500);
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    // At once: every layer where it was, drawing what it drew.
    const QString change = lookChange(before, panelLook(panel, kWideLines), kWideLines, true, true);
    QVERIFY2(change.isEmpty(), qPrintable(change));

    // The title: A's as far as it went out, or B's as far as it came in;
    // C's, from 0.
    QCOMPARE(title.text(), QStringLiteral("Third"));
    const QList<QQuickItem *> titleLayers = layersOf(title);
    QCOMPARE(titleLayers.size(), 1);
    QCOMPARE(partText(title, partsOf(title, titleLayers.first()).first()),
             a > 0.0 ? QStringLiteral("First") : QStringLiteral("Second"));
    const double titleFrom = a > 0.0 ? a : b;
    QCOMPARE(partsOf(title, titleLayers.first()).first()->opacity(), titleFrom);
    QCOMPARE(title.incomingOpacity(), 0.0);
    // C's details have another year and another number: they change in two
    // places, so the line fades whole, with nothing of it left still. What
    // A's and B's kept still goes out whole, in B's layer, as it showed, and
    // B's number as far as it came in; A's, while it shows, draws nothing
    // there, which B's covers, and A's number goes on where it was.
    QCOMPARE(details.stillTexts(), QStringList());
    const QList<QQuickItem *> detailsLayers = layersOf(details);
    QCOMPARE(detailsLayers.size(), a > 0.0 ? 2 : 1);
    const QList<QQuickItem *> partsA = a > 0.0 ? partsOf(details, detailsLayers.first()) : QList<QQuickItem *>{};
    const QList<QQuickItem *> partsB = partsOf(details, detailsLayers.last());
    QCOMPARE(partsA.size(), a > 0.0 ? 1 : 0);
    // B's number only where it had come in.
    QCOMPARE(partsB.size(), b > 0.0 ? 2 : 1);
    QCOMPARE(partText(details, partsB.first()), QStringLiteral("2005 · Rock · Track 2"));
    const QFontMetricsF metrics(details.font());
    const QString shared = QStringLiteral("2005 · Rock · Track");
    // Where a number starts: in the gap after what A and B share.
    const auto inTheNumbersGap = [&](double x) {
        return x > metrics.horizontalAdvance(shared) && x < metrics.horizontalAdvance(shared + QLatin1Char(' '));
    };
    QCOMPARE(partsB.at(0)->x(), 0.0);
    QVERIFY(inTheNumbersGap(partsB.at(0)->x() + partsB.at(0)->width()));
    QCOMPARE(partsB.at(0)->opacity(), 1.0);
    if (b > 0.0) {
        QVERIFY(inTheNumbersGap(partsB.at(1)->x()));
        QCOMPARE(partsB.at(1)->opacity(), b);
    }
    if (a > 0.0) {
        QCOMPARE(partText(details, partsA.first()), QStringLiteral("2005 · Rock · Track 1"));
        QVERIFY(inTheNumbersGap(partsA.first()->x()));
        QCOMPARE(partsA.first()->opacity(), a);
    }
    QCOMPARE(details.incomingOpacity(), 0.0);
    QVERIFY2(cutGlyph(details).isEmpty(), qPrintable(cutGlyph(details)));
    // The album line was the same for A and B: B's goes out from full
    // opacity, past the artist they share with C's.
    QCOMPARE(layersOf(artistAlbum).size(), 1);
    QCOMPARE(artistAlbum.outgoingOpacity(), 1.0);
    QCOMPARE(artistAlbum.stillTexts(), QStringList{QStringLiteral("Artist A —")});
    // The covers: B's whole over C's, A's over it where it was.
    QList<std::pair<QString, double>> cover = coverLook(panel);
    QCOMPARE(cover.size(), 2);
    QCOMPARE(cover.at(0).first, covers.all.at(1));
    QCOMPARE(cover.at(1).first, covers.all.at(0));
    QCOMPARE(cover.at(1).second, coversOut(at));

    // Then each goes one way only, on its curve, to C.
    for (const double next : {0.25, 0.5, 0.9}) {
        panel->setProperty("handover", next);
        const double level = linesOut(panel, next);
        QCOMPARE(partsOf(title, titleLayers.first()).first()->opacity(), lineOut(panel, titleFrom, next));
        QCOMPARE(title.incomingOpacity(), lineIn(panel, titleFrom, 0.0, next));
        QCOMPARE(partsB.at(0)->opacity(), level);
        if (b > 0.0) {
            QCOMPARE(partsB.at(1)->opacity(), b * level);
        }
        if (a > 0.0) {
            QCOMPARE(partsA.first()->opacity(), a * level);
        }
        QCOMPARE(details.incomingOpacity(), linesIn(panel, next));
        QCOMPARE(artistAlbum.outgoingOpacity(), level);
        cover = coverLook(panel);
        QCOMPARE(cover.size(), 3);
        QCOMPARE(cover.at(0).first, covers.all.at(2));
        QCOMPARE(cover.at(1).first, covers.all.at(1));
        QCOMPARE(cover.at(1).second, coversOut(next));
        QCOMPARE(cover.at(2).second, coversOut(at) * coversOut(next));
    }
    QVERIFY(finish(handover));
    // C alone: one layer of each line, and one cover, at full opacity.
    QVERIFY(panelIdle(panel, kWideLines));
    QCOMPARE(title.text(), QStringLiteral("Third"));
    cover = coverLook(panel);
    QCOMPARE(cover.size(), 1);
    QCOMPARE(cover.first().first, covers.all.at(2));
}

// Skipping through five tracks, each during the fade before (or, for the
// third, at once): every change starts from what shows, and no layer jumps.
// A layer that is at 0 when the next track comes is dropped. A line, or the
// cover, fades out no more than two layers at once; past that, the playing
// track's own layer takes the next track's text, or cover, at the opacity
// it has. The fade ends on the last track alone.
void UiMotionTest::nowPlayingSkippingThroughTracksKeepsEveryLayer() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(1000);
    units->setLongDuration(1500);
    QCOMPARE(panel->property("maxOutgoingLayers").toInt(), 2);
    bridge->setProperty("currentTrackArtist", QStringLiteral("Artist A"));
    struct Track {
        QString path;
        QString title;
        QString album;
        int year;
        // Where the fade before stands when it comes, or < 0 for at once.
        double at;
        // Whether it can add a layer to every line, and to the cover.
        bool linesLayer;
        bool coverLayer;
    };
    const QList<Track> tracks{
        {kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2001, 0.0, true, true},
        {kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), 2002, 0.0, true, true},
        // At once: B's lines, at 0, are dropped.
        {QStringLiteral("/music/Artist A/Album C/01.flac"), QStringLiteral("Third"), QStringLiteral("Album C"), 2003,
         -1.0, true, true},
        // Early in C's fade, while its lines before still go out: A's go on
        // out, and C's, not yet come in, are dropped; the covers are two
        // already.
        {QStringLiteral("/music/Artist A/Album D/01.flac"), QStringLiteral("Fourth"), QStringLiteral("Album D"), 2004,
         0.1, true, false},
        // Late in D's fade, once A's title has gone: D's goes out from as
        // far as it came in.
        {QStringLiteral("/music/Artist A/Album E/01.flac"), QStringLiteral("Fifth"), QStringLiteral("Album E"), 2005,
         0.5, true, false},
    };
    const PanelLine title = panelLine(panel, QStringLiteral("Title"));
    for (qsizetype index = 0; index < tracks.size(); ++index) {
        const Track &track = tracks.at(index);
        if (index > 1 && track.at >= 0) {
            QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
            panel->setProperty("handover", track.at);
        }
        const PanelLook before = index > 0 ? panelLook(panel, kWideLines) : PanelLook{};
        tellTrack(bridge, track.path, track.title, track.album, track.year, 1, covers.all.at(index));
        if (index == 0) {
            QTRY_VERIFY(title.line()->width() > 0);
            QVERIFY(grown(panel));
            QVERIFY(panelIdle(panel, kWideLines));
            continue;
        }
        QVERIFY(handover->property("running").toBool());
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
        QCOMPARE(panel->property("handover").toDouble(), 0.0);
        const QString change =
            lookChange(before, panelLook(panel, kWideLines), kWideLines, track.linesLayer, track.coverLayer);
        QVERIFY2(change.isEmpty(), qPrintable(track.title + QStringLiteral(": ") + change));
        QCOMPARE(title.text(), track.title);
        for (const QString &name : kWideLines) {
            QVERIFY2(layersOf(panelLine(panel, name)).size() <= 2, qPrintable(track.title + QStringLiteral(" ") + name));
        }
        // The title's lines before, oldest first.
        QStringList outgoing;
        for (QQuickItem *layer : layersOf(title)) {
            outgoing.push_back(partText(title, partsOf(title, layer).first()));
        }
        const QStringList expected = index <= 3 ? QStringList{QStringLiteral("First")}
                                                : QStringList{QStringLiteral("Fourth")};
        QCOMPARE(outgoing, expected);
    }
    QVERIFY(finish(handover));
    QVERIFY(panelIdle(panel, kWideLines));
    QCOMPARE(title.text(), QStringLiteral("Fifth"));
    const QList<std::pair<QString, double>> cover = coverLook(panel);
    QCOMPARE(cover.size(), 1);
    QCOMPARE(cover.first().first, covers.all.at(4));
}

// Repeat-One during a joined fade: the same track told again, as the
// backend tells it when it starts over, changes nothing and does not start
// the fade again.
void UiMotionTest::nowPlayingRepeatOneDuringAJoinedFadeChangesNothing() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    tellTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2005, 1, covers.all.at(0));
    QTRY_VERIFY(panelLine(panel, QStringLiteral("Title")).line()->width() > 0);
    tellTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), 2005, 2, covers.all.at(0));
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.3);
    bridge->setProperty("currentTrackCoverPath", covers.all.at(1));
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.5);
    const PanelLook before = panelLook(panel, kWideLines);

    tellTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), 2005, 2, covers.all.at(1));
    QCOMPARE(panel->property("handover").toDouble(), 0.5);
    QVERIFY(handover->property("paused").toBool());
    const QString change = lookChange(before, panelLook(panel, kWideLines), kWideLines, true, true);
    QVERIFY2(change.isEmpty(), qPrintable(change));
    QVERIFY(finish(handover));
    // The first track's growth, if the change came during it, ends on its
    // own time.
    QVERIFY(grown(panel));
    QVERIFY(panelIdle(panel, kWideLines));
}

// With Plasma's animations off, A → B, B's late cover and C are each
// instant: nothing fades, and C alone shows.
void UiMotionTest::nowPlayingThirdTrackWithAnimationsOffIsInstant() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(0);
    units->setLongDuration(0);
    const PanelLine title = panelLine(panel, QStringLiteral("Title"));
    tellTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2005, 1, covers.all.at(0));
    QTRY_VERIFY(title.line()->width() > 0);
    tellTrack(bridge, kTrackA2, QStringLiteral("Second"), QStringLiteral("Album A"), 2005, 2, covers.all.at(0));
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(panelIdle(panel, kWideLines));
    bridge->setProperty("currentTrackCoverPath", covers.all.at(1));
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(panelIdle(panel, kWideLines));
    tellTrack(bridge, kTrackB1, QStringLiteral("Third"), QStringLiteral("Album C"), 2007, 3, covers.all.at(2));
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(panelIdle(panel, kWideLines));
    QCOMPARE(title.text(), QStringLiteral("Third"));
    const QList<std::pair<QString, double>> cover = coverLook(panel);
    QCOMPARE(cover.size(), 1);
    QCOMPARE(cover.first().first, covers.all.at(2));
}

// A, with a cover, changes to B, without one, and C, of another album and
// without a cover either, comes during that change: A's cover goes on out
// from the opacity it has over the stand-in, which B and C share (one mark
// for every track without a cover), so it stays; the tile's mark, of nothing
// playing, never shows, and the lines go on from what they show. Nothing of
// the panel moves. In the narrow window too.
void UiMotionTest::nowPlayingInterruptedFadeAddsNoPlaceholderOverItself() {
    Covers covers;
    Motion ui(true);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *tile = itemNamed(panel, QStringLiteral("nowPlayingCover"));
    QQuickItem *standIn = itemNamed(tile, QStringLiteral("albumArtStandIn"));
    QVERIFY(handover && tile && standIn && header);
    // The tile has no mark of its own for nothing playing.
    QVERIFY(itemNamed(tile, QStringLiteral("albumArtPlaceholderGlyph")) == nullptr);
    tellTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2005, 1, covers.first);
    QTRY_VERIFY(panelLine(panel, QStringLiteral("NarrowTitle")).line()->width() > 0);
    QVERIFY(grown(panel));
    QTRY_VERIFY(libraryFollows(panel, header));
    const double headerTop = sceneRectOf(header).top();
    tellTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), 2007, 1, QString());
    QVERIFY(handover->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.45);
    // B's stand-in, whole, and A's cover going out over it.
    QList<std::pair<QString, double>> look = coverLook(panel);
    QCOMPARE(look.size(), 2);
    QCOMPARE(look.at(0), (std::pair<QString, double>{QString(), 1.0}));
    QCOMPARE(look.at(1).first, covers.first);
    const double coverAt = look.at(1).second;
    QVERIFY(coverAt > 0 && coverAt < 1);
    QVERIFY(standIn->isVisible());
    QVERIFY(!tile->property("idle").toBool());
    const PanelLook before = panelLook(panel, kNarrowLines);

    tellTrack(bridge, QStringLiteral("/music/Artist A/Album C/01.flac"), QStringLiteral("Third"),
              QStringLiteral("Album C"), 2009, 1, QString());
    QVERIFY(handover->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    QCOMPARE(panel->property("handover").toDouble(), 0.0);
    const QString lineChange = lookChange(before, panelLook(panel, kNarrowLines), kNarrowLines, true, true);
    QVERIFY2(lineChange.isEmpty(), qPrintable(lineChange));
    // The stand-in, the same for C as for B, and A's cover over it from
    // where it had got to.
    QVERIFY(standIn->isVisible());
    look = coverLook(panel);
    QCOMPARE(look.size(), 2);
    QCOMPARE(look.at(0), (std::pair<QString, double>{QString(), 1.0}));
    QCOMPARE(look.at(1).first, covers.first);
    QVERIFY(qFuzzyCompare(look.at(1).second, coverAt));
    int outgoingStandIns = 0;
    for (QQuickItem *outgoing : itemsNamed(tile, QStringLiteral("albumArtOutgoing"))) {
        if (outgoing->isVisible() && outgoing->property("coverPath").toString().isEmpty()) {
            ++outgoingStandIns;
        }
    }
    QCOMPARE(outgoingStandIns, 0);
    QVERIFY(!tile->property("idle").toBool());

    QVERIFY(QMetaObject::invokeMethod(handover, "resume"));
    bool placeholderShown = false;
    QVERIFY(QTest::qWaitFor([&]() {
        placeholderShown = placeholderShown || (tile->property("idle").toBool() && tile->isVisible());
        return !handover->property("running").toBool();
    }, 5000));
    QVERIFY(!placeholderShown);
    QCOMPARE(panel->property("layoutMode").toString(), QStringLiteral("narrow"));
    QVERIFY(panelIdle(panel, kNarrowLines));
    QVERIFY(!shownIn(panel, "albumArtOutgoing"));
    QCOMPARE(sceneRectOf(header).top(), headerTop);
}

// Another album, neither with a cover: the stand-in stays, the same for
// both, and the lines fade over longDuration.
void UiMotionTest::nowPlayingAnotherAlbumWithoutCoversFadesItsLinesLong() {
    Motion ui(true);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    tellTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2005, 1, QString());
    QTRY_VERIFY(panelLine(panel, QStringLiteral("NarrowTitle")).line()->width() > 0);
    QVERIFY(grown(panel));
    tellTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), 2007, 1, QString());
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->longDuration());
    QVERIFY(panelLine(panel, QStringLiteral("NarrowTitle")).fades());
    QVERIFY(!shownIn(panel, "albumArtOutgoing"));
    QVERIFY(itemNamed(panel, QStringLiteral("albumArtStandIn"))->isVisible());
    QVERIFY(QTest::qWaitFor([&]() { return !handover->property("running").toBool(); }, 5000));
    QVERIFY(panelIdle(panel, kNarrowLines));
    QCOMPARE(coverLook(panel), (QList<std::pair<QString, double>>{{QString(), 1.0}}));
}

// A, with a square cover, fades to B, with a landscape one, and A comes
// back during that fade. B's cover goes out whole, as it showed, over A's
// own: around B's image, where the tile shows the colour behind it, A's
// cover must not show through, or A would jump there from its opacity to
// full. Read from the drawn pixels, above B's image and in it, on both
// sides; idle, the space around a landscape cover is the sidebar's colour.
void UiMotionTest::nowPlayingCoverOfAnotherShapeHidesWhatIsUnderIt() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *tile = itemNamed(panel, QStringLiteral("nowPlayingCover"));
    const QColor view =
        qvariant_cast<QObject *>(panel->property("uiPalette"))->property("view").value<QColor>();
    QCOMPARE(view.alpha(), 255);
    // Whether every cover image that shows has loaded.
    const auto loaded = [&]() {
        QList<QQuickItem *> images{tile->childItems().first()};
        for (QQuickItem *cover : itemsNamed(tile, QStringLiteral("albumArtOutgoing"))) {
            if (cover->isVisible()) {
                images.push_back(cover->childItems().first());
            }
        }
        return std::all_of(images.begin(), images.end(), [](QQuickItem *image) {
            return image->property("source").toUrl().isEmpty() || image->property("status").toInt() == 1;
        });
    };
    // The colours drawn above the middle of the tile, where a landscape
    // cover leaves it bare, and at its middle.
    const auto drawn = [&]() {
        const QImage frame = window->grabWindow();
        const qreal ratio = frame.devicePixelRatio();
        const auto at = [&](double x, double y) {
            const QPointF point = tile->mapToScene(QPointF(x, y)) * ratio;
            return frame.pixelColor(point.toPoint());
        };
        return std::pair{at(tile->width() / 2, tile->height() * 0.1), at(tile->width() / 2, tile->height() / 2)};
    };
    const auto near = [](const QColor &left, const QColor &right) {
        return std::abs(left.red() - right.red()) <= 3 && std::abs(left.green() - right.green()) <= 3
            && std::abs(left.blue() - right.blue()) <= 3;
    };
    const auto mixed = [](const QColor &over, double opacity, const QColor &under) {
        return QColor::fromRgbF(over.redF() * opacity + under.redF() * (1 - opacity),
                                over.greenF() * opacity + under.greenF() * (1 - opacity),
                                over.blueF() * opacity + under.blueF() * (1 - opacity));
    };
    const QColor squareColor(200, 40, 40);
    const QColor wideColor(40, 160, 160);

    tellTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), 2007, 1, covers.landscape);
    QTRY_VERIFY(tile->width() > 0 && loaded());
    // Grown from the compact row, so the tile is in the window.
    QVERIFY(grown(panel));
    // Idle, around a landscape cover: the sidebar's colour, as before.
    QTRY_VERIFY(near(drawn().first, view) && near(drawn().second, wideColor));

    tellTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2005, 1, covers.first);
    QVERIFY(finish(handover));
    QVERIFY(panelIdle(panel, kWideLines));
    tellTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), 2007, 1, covers.landscape);
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    panel->setProperty("handover", 0.4);
    QTRY_VERIFY(loaded());
    // A going out over B, around B's image over the colour behind it.
    const double leftOfA = coversOut(0.4);
    const QColor bare = mixed(squareColor, leftOfA, view);
    const QColor inImage = mixed(squareColor, leftOfA, wideColor);
    QTRY_VERIFY(near(drawn().first, bare) && near(drawn().second, inImage));

    // A again.
    tellTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), 2005, 1, covers.first);
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    QCOMPARE(panel->property("handover").toDouble(), 0.0);
    QCOMPARE(coverLook(panel), (QList<std::pair<QString, double>>{{covers.landscape, 1.0}, {covers.first, leftOfA}}));
    // B's cover shows at once, not its backdrop: the image cache has it, as
    // it showed.
    QVERIFY(loaded());
    const auto [above, middle] = drawn();
    QVERIFY2(near(above, bare), qPrintable(QStringLiteral("around B's image: %1, not %2").arg(above.name(), bare.name())));
    QVERIFY2(near(middle, inImage), qPrintable(QStringLiteral("in B's image: %1, not %2").arg(middle.name(), inImage.name())));

    // Half-way: B's cover going out over A's own, A's before going out over it.
    panel->setProperty("handover", 0.5);
    const QColor overA = mixed(squareColor, leftOfA * coversOut(0.5), mixed(view, coversOut(0.5), squareColor));
    QTRY_VERIFY(near(drawn().first, overA));
    QVERIFY(finish(handover));
    QVERIFY(panelIdle(panel, kWideLines));
    QTRY_VERIFY(near(drawn().first, squareColor) && near(drawn().second, squareColor));
}

// Expanding a row opens its children downward: the toggled row stays put,
// the rows below slide down from where they were over longDuration with
// OutCubic, uncovering the children. Collapsing is the same played back, on
// the same duration and curve (an instant expand looks broken beside the
// collapse's slide). The children show only above the fold, the top of the
// rows sliding, at full opacity: no child's text is ever under a sliding
// row's, as it would be if they faded under them.
void UiMotionTest::treeToggleOpensDownwardAndKeepsTheRowPut() {
    LibraryTreeModel libraryModel;
    showTree(libraryModel, {kArtistKey});
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(QTest::qWaitFor([&]() { return view->property("count").toInt() == 3; }));
    QObject *controller = qvariant_cast<QObject *>(named(window, "libraryPane")->property("controller"));
    Kirigami::Platform::Units *units = unitsOf(window);
    QVERIFY(units != nullptr);
    auto *open = qvariant_cast<QObject *>(view->property("openAnimation"));
    auto *close = qvariant_cast<QObject *>(view->property("closeAnimation"));
    auto *fold = qvariant_cast<QObject *>(view->property("foldAnimation"));
    QVERIFY(open != nullptr && close != nullptr && fold != nullptr);
    for (QObject *animation : {open, close, fold}) {
        QCOMPARE(animation->property("duration").toInt(), units->longDuration());
        QCOMPARE(easingOf(animation), QEasingCurve::OutCubic);
    }

    QQuickItem *albumA = libraryRowWithKey(window, kAlbumAKey);
    QQuickItem *albumB = libraryRowWithKey(window, kAlbumBKey);
    const double rowHeight = view->property("rowHeight").toDouble();
    const double albumAY = albumA->y();
    QCOMPARE(albumB->y(), 2 * rowHeight);
    // The children's drawn part ends at the top of the row sliding, or
    // above it, and they never fade.
    const auto checkFold = [&](const QList<QQuickItem *> &children, const QString &where) {
        for (QQuickItem *child : children) {
            QVERIFY2(libraryRowShown(child) == 0.0 || child->y() + libraryRowShown(child) <= albumB->y() + 0.01,
                     qPrintable(QStringLiteral("%1: a child to %2 under Album B at %3")
                                    .arg(where).arg(child->y() + libraryRowShown(child)).arg(albumB->y())));
            QCOMPARE(child->opacity(), 1.0);
        }
        QCOMPARE(albumB->opacity(), 1.0);
    };

    SteppedAnimationDriver driver;
    const int duration = units->longDuration();
    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    // Laid out at once: the children are in place, Album A has not moved,
    // and Album B starts where it was, over the children, which show none
    // of themselves yet.
    QCOMPARE(view->property("count").toInt(), 5);
    QCOMPARE(albumA->y(), albumAY);
    QQuickItem *firstChild = libraryRowWithPath(window, kTrackA1);
    QQuickItem *secondChild = libraryRowWithPath(window, kTrackA2);
    QVERIFY(firstChild != nullptr && secondChild != nullptr);
    QCOMPARE(firstChild->y(), 2 * rowHeight);
    QCOMPARE(albumB->y(), 2 * rowHeight);
    QVERIFY(albumB->z() > firstChild->z());
    QCOMPARE(libraryRowShown(firstChild), 0.0);
    QCOMPARE(libraryRowShown(secondChild), 0.0);
    // Frame by frame, Album B on its way down uncovers the children.
    int expandMs = 0;
    bool halfShown = false;
    while (albumB->y() < 4 * rowHeight || view->property("folding").toBool()) {
        QVERIFY(driver.step(16));
        expandMs += 16;
        QVERIFY2(expandMs <= duration + 48, qPrintable(QString::number(albumB->y())));
        checkFold({firstChild, secondChild}, QStringLiteral("expand at %1 ms").arg(expandMs));
        QCOMPARE(albumA->y(), albumAY);
        halfShown = halfShown || (libraryRowShown(firstChild) > 0 && libraryRowShown(secondChild) < rowHeight);
    }
    QVERIFY(halfShown);
    QCOMPARE(albumB->y(), 4 * rowHeight);
    QCOMPARE(albumB->z(), 1.0);
    QCOMPARE(libraryRowShown(firstChild), rowHeight);
    QCOMPARE(libraryRowShown(secondChild), rowHeight);

    // Collapsing: Album B slides back up over the children, the expand
    // played back, over the same time.
    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    QCOMPARE(view->property("count").toInt(), 3);
    QCOMPARE(albumA->y(), albumAY);
    QCOMPARE(albumB->y(), 4 * rowHeight);
    QCOMPARE(libraryRowShown(firstChild), rowHeight);
    int collapseMs = 0;
    halfShown = false;
    while (albumB->y() > 2 * rowHeight || view->property("folding").toBool()) {
        QVERIFY(driver.step(16));
        collapseMs += 16;
        QVERIFY2(collapseMs <= duration + 48, qPrintable(QString::number(albumB->y())));
        if (firstChild->isVisible() && secondChild->isVisible()) {
            checkFold({firstChild, secondChild}, QStringLiteral("collapse at %1 ms").arg(collapseMs));
            halfShown = halfShown || (libraryRowShown(firstChild) > 0 && libraryRowShown(secondChild) < rowHeight);
        }
    }
    QVERIFY(halfShown);
    // As long, to the test's frame.
    QVERIFY2(std::abs(collapseMs - expandMs) <= 16,
             qPrintable(QStringLiteral("collapse %1 ms, expand %2 ms").arg(collapseMs).arg(expandMs)));
    QCOMPARE(albumB->y(), 2 * rowHeight);
    QCOMPARE(albumA->y(), albumAY);
}

// The backend sends a collapsed row's children only once the row is
// expanded, with a later tree: they open then as a toggle's, Album B
// sliding down from where it was and uncovering them, not at once. A tree
// without them, sent before the backend was asked, moves nothing.
void UiMotionTest::treeToggleOpensChildrenThatArriveLater() {
    LibraryTreeModel libraryModel;
    libraryModel.setExpandedKeys({kArtistKey});
    libraryModel.setLibraryTreeFromBinary(libraryTree(false));
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(QTest::qWaitFor([&]() { return view->property("count").toInt() == 3; }));
    QObject *controller = qvariant_cast<QObject *>(named(window, "libraryPane")->property("controller"));
    Kirigami::Platform::Units *units = unitsOf(window);
    QVERIFY(units != nullptr);
    QQuickItem *albumA = libraryRowWithKey(window, kAlbumAKey);
    QQuickItem *albumB = libraryRowWithKey(window, kAlbumBKey);
    const double rowHeight = view->property("rowHeight").toDouble();
    const double albumAY = albumA->y();
    QCOMPARE(albumB->y(), 2 * rowHeight);
    // A tree as the bridge delivers it.
    const auto applyTree = [&](int version, bool albumATracks) {
        return QMetaObject::invokeMethod(controller, "requestTreeApply", Q_ARG(QVariant, version),
                                         Q_ARG(QVariant, QVariant(libraryTree(albumATracks))));
    };

    SteppedAnimationDriver driver;
    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    // Nothing to open yet.
    QCOMPARE(view->property("count").toInt(), 3);
    QVERIFY(!view->property("folding").toBool());
    QCOMPARE(albumB->y(), 2 * rowHeight);

    // A tree from before the backend was asked: still nothing.
    QVERIFY(applyTree(2, false));
    QCOMPARE(view->property("count").toInt(), 3);
    QVERIFY(!view->property("folding").toBool());

    // The children come: in place at once, under Album B, which starts
    // where it was.
    QVERIFY(applyTree(3, true));
    QCOMPARE(view->property("count").toInt(), 5);
    QCOMPARE(albumA->y(), albumAY);
    QQuickItem *firstChild = libraryRowWithPath(window, kTrackA1);
    QQuickItem *secondChild = libraryRowWithPath(window, kTrackA2);
    QVERIFY(firstChild != nullptr && secondChild != nullptr);
    QCOMPARE(firstChild->y(), 2 * rowHeight);
    QCOMPARE(albumB->y(), 2 * rowHeight);
    QVERIFY(view->property("folding").toBool());
    QCOMPARE(libraryRowShown(firstChild), 0.0);
    QCOMPARE(libraryRowShown(secondChild), 0.0);
    // Then as a toggle with its children loaded: over longDuration, the
    // children never under Album B.
    int expandMs = 0;
    bool halfShown = false;
    while (albumB->y() < 4 * rowHeight || view->property("folding").toBool()) {
        QVERIFY(driver.step(16));
        expandMs += 16;
        QVERIFY2(expandMs <= units->longDuration() + 48, qPrintable(QString::number(albumB->y())));
        for (QQuickItem *child : {firstChild, secondChild}) {
            QVERIFY(libraryRowShown(child) == 0.0 || child->y() + libraryRowShown(child) <= albumB->y() + 0.01);
        }
        halfShown = halfShown || (libraryRowShown(firstChild) > 0 && libraryRowShown(secondChild) < rowHeight);
    }
    QVERIFY(halfShown);
    QVERIFY2(expandMs >= units->longDuration() - 16, qPrintable(QStringLiteral("%1 ms").arg(expandMs)));
    QCOMPARE(albumB->y(), 4 * rowHeight);
    QCOMPARE(libraryRowShown(secondChild), rowHeight);

    // The next tree, the same rows again, moves nothing.
    QVERIFY(applyTree(4, true));
    QVERIFY(!view->property("folding").toBool());
    QCOMPARE(albumB->y(), 4 * rowHeight);
}

// With animations off, a toggle moves the rows at once, both ways, and the
// children show whole.
void UiMotionTest::treeToggleIsInstantWithAnimationsOff() {
    LibraryTreeModel libraryModel;
    showTree(libraryModel, {kArtistKey});
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    Kirigami::Platform::Units *units = unitsOf(window);
    QVERIFY(units != nullptr);
    units->setShortDuration(0);
    units->setLongDuration(0);
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(QTest::qWaitFor([&]() { return view->property("count").toInt() == 3; }));
    QObject *controller = qvariant_cast<QObject *>(named(window, "libraryPane")->property("controller"));
    QQuickItem *albumB = libraryRowWithKey(window, kAlbumBKey);
    const double rowHeight = view->property("rowHeight").toDouble();

    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    QCOMPARE(view->property("count").toInt(), 5);
    QCOMPARE(albumB->y(), 4 * rowHeight);
    QVERIFY(!view->property("folding").toBool());
    QQuickItem *firstChild = libraryRowWithPath(window, kTrackA1);
    QVERIFY(firstChild != nullptr);
    auto *clip = firstChild->findChild<QQuickItem *>(QStringLiteral("libraryRowClip"));
    QVERIFY(clip != nullptr && clip->isVisible());
    QCOMPARE(clip->height(), rowHeight);
    QCOMPARE(firstChild->opacity(), 1.0);

    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    QCOMPARE(view->property("count").toInt(), 3);
    QCOMPARE(albumB->y(), 2 * rowHeight);
    QVERIFY(!view->property("folding").toBool());
}

// Rows that change other than by a toggle, as when a scan or a restore
// brings them, move at once.
void UiMotionTest::treeChangesOtherThanAToggleAreInstant() {
    LibraryTreeModel libraryModel;
    showTree(libraryModel, {kArtistKey});
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(QTest::qWaitFor([&]() { return view->property("count").toInt() == 3; }));
    QQuickItem *albumB = libraryRowWithKey(window, kAlbumBKey);
    const double rowHeight = view->property("rowHeight").toDouble();

    showTree(libraryModel, {kArtistKey, kAlbumAKey});
    QVERIFY(QMetaObject::invokeMethod(view, "forceLayout"));
    QCOMPARE(view->property("count").toInt(), 5);
    QCOMPARE(albumB->y(), 4 * rowHeight);
}

// Rows a drag drops elsewhere: the rows they displace slide to their places
// over shortDuration with OutCubic, under the dropped row.
void UiMotionTest::queueRowsADragDisplacesSlide() {
    QueueRowsModel rows;
    rows.setRows(fiveQueueRows());
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("queueRows", QVariant::fromValue<QObject *>(&rows));
    bridge->setProperty("queueLength", 5);
    QQuickItem *view = named(window, "playlistView");
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 4) != nullptr; }));
    QObject *controller = qvariant_cast<QObject *>(named(window, "mainQueuePane")->property("controller"));
    auto *slide = qvariant_cast<QObject *>(view->property("slideAnimation"));
    QVERIFY(slide != nullptr);
    QCOMPARE(slide->property("duration").toInt(), units->shortDuration());
    QCOMPARE(easingOf(slide), QEasingCurve::OutCubic);
    const double rowHeight = view->property("rowHeight").toDouble();
    // The slide's time, in the test's steps.
    SteppedAnimationDriver driver;

    // Row 0 dropped before row 3; the backend moves it there.
    QMetaObject::invokeMethod(controller, "dropQueueRows", Q_ARG(QVariant, 0), Q_ARG(QVariant, 3));
    QVERIFY(controller->property("movesSlide").toBool());
    QQuickItem *moved = itemAtIndex(view, 0);
    QQuickItem *displaced = itemAtIndex(view, 1);
    QVERIFY(rows.moveRow(0, 2));
    QVERIFY(QMetaObject::invokeMethod(view, "forceLayout"));
    // The dropped row is in place at once, over the row it displaces,
    // which starts where it was.
    QCOMPARE(moved->y(), 2 * rowHeight);
    QCOMPARE(displaced->y(), 1 * rowHeight);
    QVERIFY(moved->z() > displaced->z());
    QVERIFY(driver.step(units->shortDuration() / 2));
    QVERIFY2(displaced->y() < rowHeight && displaced->y() > 0, qPrintable(QString::number(displaced->y())));
    QVERIFY(driver.step(units->shortDuration()));
    QVERIFY(rowsSettled(view, 5));
    QCOMPARE(itemAtIndex(view, 2), moved);
}

// Moves by the keyboard are instant, so repeated moves never lag, also
// after a drag.
void UiMotionTest::queueRowsTheKeyboardMovesMoveAtOnce() {
    QueueRowsModel rows;
    rows.setRows(fiveQueueRows());
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("queueRows", QVariant::fromValue<QObject *>(&rows));
    bridge->setProperty("queueLength", 5);
    QQuickItem *view = named(window, "playlistView");
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 4) != nullptr; }));
    QObject *controller = qvariant_cast<QObject *>(named(window, "mainQueuePane")->property("controller"));
    const double rowHeight = view->property("rowHeight").toDouble();

    QMetaObject::invokeMethod(controller, "dropQueueRows", Q_ARG(QVariant, 0), Q_ARG(QVariant, 3));
    QVERIFY(controller->property("movesSlide").toBool());
    QMetaObject::invokeMethod(controller, "setSingleSelection", Q_ARG(QVariant, 3));
    QMetaObject::invokeMethod(controller, "moveSelected", Q_ARG(QVariant, -1));
    QVERIFY(!controller->property("movesSlide").toBool());
    QQuickItem *displaced = itemAtIndex(view, 2);
    QVERIFY(rows.moveRow(3, 2));
    QVERIFY(QMetaObject::invokeMethod(view, "forceLayout"));
    QCOMPARE(displaced->y(), 3 * rowHeight);
    QVERIFY(rowsSettled(view, 5));
}

// With Plasma's animations off, Kirigami's durations are 0: every change
// above is instant, and nothing is left to fade.
void UiMotionTest::animationsOffMakeEveryChangeInstant() {
    LibraryTreeModel libraryModel;
    showTree(libraryModel, {kArtistKey, kAlbumAKey});
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    Kirigami::Platform::Units *units = unitsOf(window);
    QVERIFY(units != nullptr);
    units->setShortDuration(0);
    units->setLongDuration(0);
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", queueRows());
    bridge->setProperty("queueLength", 5);
    playQueueRow(bridge, 1);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Track 1"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Album"));
    playTreeTrack(bridge, kTrackA1, kAlbumAKey);
    QQuickItem *view = named(window, "playlistView");
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 2) != nullptr; }));
    QVERIFY(QTest::qWaitFor([&]() { return libraryRowWithPath(window, kTrackA2) != nullptr; }));

    // The queue and the tree.
    playQueueRow(bridge, 2);
    playTreeTrack(bridge, kTrackA2, kAlbumAKey);
    const RowLook oldQueueRow = queueRowLook(itemAtIndex(view, 1));
    QVERIFY(!oldQueueRow.fadingGlyph->isVisible());
    QVERIFY(colorOf(oldQueueRow.title) != nowHex(window));
    QCOMPARE(colorOf(queueRowLook(itemAtIndex(view, 2)).title), nowHex(window));
    const RowLook oldTreeRow = libraryRowLook(libraryRowWithPath(window, kTrackA1));
    QVERIFY(!oldTreeRow.fadingGlyph->isVisible());
    QVERIFY(colorOf(oldTreeRow.title) != nowHex(window));

    // Now playing, for another album.
    bridge->setProperty("currentTrackTitle", QStringLiteral("Third"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Album B"));
    QQuickItem *panel = named(window, "nowPlayingPanel");
    QObject *handover = qvariant_cast<QObject *>(panel->property("handoverAnimation"));
    playQueueRow(bridge, 3);
    QVERIFY(!handover->property("running").toBool());
    QVERIFY(!anyLineFades(panel));
    QVERIFY(!itemNamed(panel, QStringLiteral("albumArtOutgoing"))->isVisible());
    QVERIFY(allLinesStill(panel));

    // The tree's toggle.
    QQuickItem *tree = named(window, "libraryView");
    QObject *controller = qvariant_cast<QObject *>(named(window, "libraryPane")->property("controller"));
    QQuickItem *albumB = libraryRowWithKey(window, kAlbumBKey);
    const double rowHeight = tree->property("rowHeight").toDouble();
    QCOMPARE(albumB->y(), 4 * rowHeight);
    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    QCOMPARE(albumB->y(), 2 * rowHeight);
    QVERIFY(rowsSettled(tree, tree->property("count").toInt()));
    // And open again: the children whole at once, as the collapse left
    // nothing to fade.
    QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    QCOMPARE(albumB->y(), 4 * rowHeight);
    QVERIFY(rowsSettled(tree, tree->property("count").toInt()));
    QQuickItem *child = libraryRowWithPath(window, kTrackA1);
    QVERIFY(child != nullptr);
    QCOMPARE(child->opacity(), 1.0);
}

// Once a change is done, nothing runs: no animation, no frame.
void UiMotionTest::nothingAnimatesOnceTheMotionIsDone() {
    LibraryTreeModel libraryModel;
    showTree(libraryModel, {kArtistKey, kAlbumAKey});
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindow(engine, libraryModel, windowSize());
    QVERIFY(window != nullptr);
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("queueRows", queueRows());
    bridge->setProperty("queueLength", 5);
    playQueueRow(bridge, 1);
    playTreeTrack(bridge, kTrackA1, kAlbumAKey);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Track 1"));

    QQuickItem *view = named(window, "playlistView");
    QVERIFY(QTest::qWaitFor([&]() { return itemAtIndex(view, 2) != nullptr; }));

    playQueueRow(bridge, 2);
    playTreeTrack(bridge, kTrackA2, kAlbumAKey);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Track 2"));
    QMetaObject::invokeMethod(qvariant_cast<QObject *>(named(window, "libraryPane")->property("controller")),
                              "toggleNode", Q_ARG(QVariant, kAlbumAKey));
    QObject *queueFade = qvariant_cast<QObject *>(named(window, "mainQueuePane")->property("nowFade"));
    QObject *treeFade = qvariant_cast<QObject *>(named(window, "libraryPane")->property("nowFade"));
    QObject *handover = qvariant_cast<QObject *>(named(window, "nowPlayingPanel")->property("handoverAnimation"));
    QVERIFY(animationOf(queueFade)->property("running").toBool());
    QVERIFY(QTest::qWaitFor([&]() {
        return !animationOf(queueFade)->property("running").toBool()
            && !animationOf(treeFade)->property("running").toBool()
            && !handover->property("running").toBool()
            && rowsSettled(named(window, "libraryView"), 3);
    }));
    // The last frames of the motion, and of the scrollbar the style shows
    // as the tree's height changes, then none.
    QTest::qWait(1000);
    QCOMPARE(framesOver(window, 500), 0);
}

// A track change in BridgeClient's order (#466): the new path and lines,
// with the cover before kept while the new track's is not known, then its
// cover. The cover before shows until the new one fades in over the long
// curve; the stand-in for a cover shows only for a track known to have
// none, fading in under the cover before as that goes, and the tile's mark,
// of nothing playing, never shows.
void UiMotionTest::nowPlayingKeepsTheCoverUntilTheNextTracksIsKnown() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QQuickItem *standIn = itemNamed(panel, QStringLiteral("albumArtStandIn"));
    // The tile at rest, as for nothing playing, never shows; it has no
    // mark of its own.
    QQuickItem *tile = itemNamed(panel, QStringLiteral("nowPlayingCover"));
    QVERIFY(tile != nullptr);
    QVERIFY(itemNamed(panel, QStringLiteral("albumArtPlaceholderGlyph")) == nullptr);
    QQuickItem *outgoingCover = itemNamed(panel, QStringLiteral("albumArtOutgoing"));
    QVERIFY(standIn != nullptr);
    QVERIFY(outgoingCover != nullptr);
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"), covers.first);
    QVERIFY(grown(panel));
    QVERIFY(!standIn->isVisible());
    int standInShown = 0;
    const QMetaObject::Connection connection =
        QObject::connect(standIn, &QQuickItem::visibleChanged, standIn, [&]() {
            if (standIn->isVisible()) {
                ++standInShown;
            }
        });

    // Another album, whose cover the bridge does not know yet.
    showTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"), covers.first);
    QVERIFY(handover->property("running").toBool());
    QVERIFY(!standIn->isVisible());
    QTest::qWait(units->shortDuration() / 2);
    QVERIFY(!standIn->isVisible());
    // Its cover comes and fades in over the cover before.
    bridge->setProperty("currentTrackCoverPath", covers.second);
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->longDuration());
    QVERIFY(outgoingCover->isVisible());
    QVERIFY(QTest::qWaitFor([&]() { return !handover->property("running").toBool(); }));
    QVERIFY(!outgoingCover->isVisible());
    QCOMPARE(standInShown, 0);

    // A track known to have no cover: the stand-in shows once its metadata
    // says so, and not before, under the cover before as that goes out.
    showTrack(bridge, kTrackA2, QStringLiteral("Third"), QStringLiteral("Album A"), covers.second);
    QVERIFY(!standIn->isVisible());
    QCOMPARE(standInShown, 0);
    bridge->setProperty("currentTrackCoverPath", QString());
    QCOMPARE(panel->property("layoutMode").toString(), QStringLiteral("wide"));
    QVERIFY(standIn->isVisible());
    QVERIFY(outgoingCover->isVisible());
    QCOMPARE(outgoingCover->property("coverPath").toString(), covers.second);
    bool tilePlaceholder = false;
    QVERIFY(QTest::qWaitFor([&]() {
        tilePlaceholder = tilePlaceholder || (tile->property("idle").toBool() && tile->isVisible());
        return !handover->property("running").toBool();
    }, 5000));
    QVERIFY(!tilePlaceholder);
    QVERIFY(!outgoingCover->isVisible());
    QVERIFY(named(window, "nowPlayingCover")->isVisible());
    QCOMPARE(named(window, "nowPlayingCover")->opacity(), 1.0);
    QCOMPARE(standInShown, 1);
    QObject::disconnect(connection);
}

namespace {

} // namespace

int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("KDE_KIRIGAMI_TABLET_MODE", "0");
    // The basic render loop, whatever the environment asks for: the threaded
    // one installs an animation driver of its own for the GUI thread, and Qt
    // then takes no SteppedAnimationDriver.
    qputenv("QSG_RENDER_LOOP", "basic");
    // The app's controls style and Breeze icons, whatever the desktop the
    // tests run in; TestSessionIsolation.h.
    isolateFromDesktopSessionWithAppLook();
    // Settings, data and caches of the test's own.
    QTemporaryDir fixtures;
    if (!fixtures.isValid()) {
        return 1;
    }
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("config"))));
    qputenv("XDG_CONFIG_DIRS", QFile::encodeName(fixtures.filePath(QStringLiteral("config-dirs"))));
    qputenv("XDG_DATA_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("data"))));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("cache"))));
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    UiMotionTest test;
    return qExecShard(&test, argc, argv);
}

void UiMotionTest::nowPlayingChangedLinesShowOneTextAtATime_data() {
    QTest::addColumn<bool>("narrow");
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("wide") << false << 0.0;
    QTest::newRow("narrow") << true << 0.0;
    // 18 pt in a 270 px sidebar: the lines under the cover, the title and
    // the artist wrapping.
    QTest::newRow("narrow, stacked") << true << 18.0;
    // 24 pt in a 360 px one: the large-font header, the title beside the
    // cover and the rest under it.
    QTest::newRow("narrow, header") << true << 24.0;
}

// A line that changes shows one text at a time (a cross-fade showed two
// titles at once for ~50 ms, a ghost at real speed): the line before goes
// out before the playing track's comes in, so at every point of every line,
// in every frame and at every point of the fade the test sets, at most one
// text draws over 0. At the fade's end the playing track's is at exactly 1
// and the line before at 0. Lines that do not change stay still. In the
// wide, narrow, stacked and large-font layouts (the wrapped title too);
// through the next track of an album, another album, metadata that comes
// late, and a third track early and late in the fade.
void UiMotionTest::nowPlayingChangedLinesShowOneTextAtATime() {
    QFETCH(bool, narrow);
    QFETCH(qreal, pointSize);
    Covers covers;
    // The font, then the narrow size: the narrow layout follows both.
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    if (pointSize > 0) {
        QFont font = window->property("font").value<QFont>();
        font.setPointSizeF(pointSize);
        QVERIFY(window->setProperty("font", font));
        QObject *palette = qvariant_cast<QObject *>(window->property("uiPalette"));
        QVERIFY(palette != nullptr);
        QTRY_COMPARE(palette->property("basePointSize").toReal(), pointSize);
    }
    if (narrow) {
        window->resize(1000, 720);
    }
    const QStringList names = narrow ? kNarrowLines : kWideLines;
    bridge->setProperty("currentTrackArtist", QStringLiteral("Lantern Signal"));
    bridge->setProperty("currentTrackGenre", QStringLiteral("Ambient"));
    tellTrack(bridge, kTrackA1, QStringLiteral("Moth Copper"), QStringLiteral("Album A"), 2005, 1, covers.all.at(0));
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    QCOMPARE(panel->property("narrowStacked").toBool(), pointSize > 0 && pointSize < 20);
    QCOMPARE(panel->property("largeHeader").toBool(), pointSize >= 20);
    QTRY_VERIFY(panelLine(panel, names.first()).line()->width() > 0);
    QVERIFY(grown(panel));
    QVERIFY(panelIdle(panel, names));

    // The lines that must stay still through the fade at hand.
    QStringList stillNames;
    // Where a line that fades draws two texts at once, or more than one
    // text's opacity, or a line that does not change does not stay still;
    // or "".
    int changing = 0;
    const auto blink = [&]() -> QString {
        for (const QString &name : names) {
            const PanelLine line = panelLine(panel, name);
            if (stillNames.contains(name)) {
                if (!lineStill(panel, name)) {
                    return QStringLiteral("%1 does not stay still").arg(name);
                }
                continue;
            }
            if (!line.fades() && !line.incoming()->isVisible()) {
                continue;
            }
            if ((line.outgoingOpacity() > 0 && line.outgoingOpacity() < 1)
                || (line.incomingOpacity() > 0 && line.incomingOpacity() < 1)) {
                ++changing;
            }
            const LineInk layers = lineInk(line);
            for (double x = 0.5; x < layers.width; x += 1.0) {
                const int texts = textsAt(layers, x);
                const double sum = inkAt(layers, x).second;
                if (texts > 1 || sum > 1.0 + 1e-9) {
                    return QStringLiteral("%1 at %2 px, handover %3: %4 texts, opacities %5")
                        .arg(name).arg(x).arg(panel->property("handover").toDouble()).arg(texts).arg(sum);
                }
            }
        }
        return {};
    };
    QString failure;
    int frames = 0;
    // Along a fade at the points the test sets, at its very end, then to
    // its end in frames, at Kirigami's durations, on the test's time.
    const auto followTheFade = [&](const char *what) {
        QVERIFY2(handover->property("running").toBool(), what);
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
        changing = 0;
        for (const double at : {0.0, 0.05, 0.1, 0.2, 0.25, 0.3, 0.4, 0.5, 0.6, 0.75, 0.9, 0.95}) {
            panel->setProperty("handover", at);
            const QString each = blink();
            QVERIFY2(each.isEmpty(), qPrintable(QString::fromLatin1(what) + QStringLiteral(": ") + each));
        }
        QVERIFY2(changing > 0, what);
        // At its end: each text whole or gone, exactly.
        panel->setProperty("handover", 1.0);
        for (const QString &name : names) {
            const PanelLine line = panelLine(panel, name);
            for (QQuickItem *part : line.parts()) {
                QVERIFY2(part->opacity() == 0.0, qPrintable(QString::fromLatin1(what) + QLatin1Char(' ') + name));
            }
            QVERIFY2(line.incomingOpacity() == 1.0, qPrintable(QString::fromLatin1(what) + QLatin1Char(' ') + name));
        }
        panel->setProperty("handover", 0.0);
        SteppedAnimationDriver driver;
        QVERIFY(QMetaObject::invokeMethod(handover, "resume"));
        QVERIFY(framesToEnd(driver, window, handover, [&]() {
            if (failure.isEmpty() && handover->property("running").toBool()) {
                ++frames;
                failure = blink();
            }
        }));
        QVERIFY2(failure.isEmpty(), qPrintable(QString::fromLatin1(what) + QStringLiteral(": ") + failure));
        QVERIFY(panelIdle(panel, names));
        stillNames.clear();
    };

    // The next track of the album: the artist and the album stay still.
    stillNames = narrow ? QStringList{QStringLiteral("NarrowArtist"), QStringLiteral("NarrowAlbum")}
                        : QStringList{QStringLiteral("ArtistAlbum")};
    tellTrack(bridge, kTrackA2, QStringLiteral("Hollow Arc"), QStringLiteral("Album A"), 2005, 2, covers.all.at(0));
    followTheFade("the next track");

    // Another album, with its cover.
    bridge->setProperty("currentTrackArtist", QStringLiteral("Mlantern Signal"));
    tellTrack(bridge, kTrackB1, QStringLiteral("Moth Copper"), QStringLiteral("Album B"), 2007, 1, covers.all.at(1));
    followTheFade("another album");

    // Metadata that comes late, early and late in the fade.
    for (const double lateAt : {0.25, 0.75}) {
        tellTrack(bridge, lateAt < 0.5 ? kTrackA1 : kTrackA2, QStringLiteral("Hollow Arc"), QStringLiteral("Album B"),
                  2007, lateAt < 0.5 ? 2 : 3, covers.all.at(1));
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
        panel->setProperty("handover", lateAt);
        bridge->setProperty("currentTrackGenre", lateAt < 0.5 ? QStringLiteral("Drone") : QStringLiteral("Ambient"));
        // The large-font header has no details line: a late artist there.
        if (pointSize >= 20) {
            bridge->setProperty("currentTrackArtist",
                                lateAt < 0.5 ? QStringLiteral("Lantern Signal") : QStringLiteral("Mlantern Signal"));
        }
        followTheFade("late metadata");
    }

    // A third track, early and late in the fade.
    for (const double thirdAt : {0.25, 0.75}) {
        tellTrack(bridge, kTrackA1, QStringLiteral("Lantern"), QStringLiteral("Album A"), 2005, 4, covers.all.at(0));
        QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
        panel->setProperty("handover", thirdAt);
        const QString each = blink();
        QVERIFY2(each.isEmpty(), qPrintable(each));
        bridge->setProperty("currentTrackArtist", QStringLiteral("Signal"));
        tellTrack(bridge, kTrackB1, QStringLiteral("Copper Moth"), QStringLiteral("Album C"), 2009, 5,
                  covers.all.at(2));
        followTheFade("a third track");
    }
    QVERIFY(frames > 0);
}

// What stays still of a line that changes: where only a word or a number of
// it changes, the rest of it, as #537 has it; otherwise nothing, and the line
// fades whole: when it changes in more than one place, when less than half of
// it would stay, or when it has more or fewer fields. No word or separator is
// left alone in a line that is otherwise gone.
void UiMotionTest::nowPlayingLineFadesWholeUnlessOnlyAWordChanges() {
    struct Case {
        const char *name;
        QString key;
        QString before;
        QString after;
        QStringList still;
    };
    const QList<Case> cases{
        {"the number", "details", "2005 · Classical · Track 1 of 2", "2005 · Classical · Track 2 of 2",
         {"2005 · Classical · Track", "of 2"}},
        {"the number of a total", "narrowDetails", "Track 1 of 8", "Track 2 of 8", {"Track", "of 8"}},
        {"the year", "details", "2019 · Synth-pop", "2020 · Synth-pop", {"· Synth-pop"}},
        {"the album", "artistAlbum", "Artist A — Album A", "Artist A — Album B", {"Artist A —"}},
        // Another album: the year, the number and the total change, and
        // "· Classical · Track" and "of" would be left alone.
        {"in three places", "details", "2006 · Classical · Track 1 of 4", "2005 · Classical · Track 8 of 8", {}},
        {"in two places", "details", "2005 · Track 2", "2007 · Track 1", {}},
        {"most of it", "artistAlbum", "Lumen Drift — Afterimage", "Lumen Drift — The Quiet Meridian Hours", {}},
        {"a number that gets wider", "narrowDetails", "Track 9 of 12", "Track 10 of 12", {}},
        {"a field more", "details", "2005 · Rock", "2005 · Rock · Track 2", {}},
        {"a field fewer", "details", "2005 · Rock · Track 1", "2005 · Rock", {}},
        // The number comes before the total: "Classical ·" would be left
        // alone.
        {"the total goes", "narrowDetails", "Classical · Track 1 of 4", "Classical · Track 8", {}},
        {"the total comes", "narrowDetails", "Classical · Track 8", "Classical · Track 8 of 8", {}},
        {"the year with the album", "narrowAlbum", "Album A · 2005", "Album A · 2007", {"Album A ·"}},
        {"the same", "details", "2005 · Rock", "2005 · Rock", {"2005 · Rock"}},
    };
    Motion ui;
    QVERIFY(ui.loaded());
    QStringList failures;
    for (const Case &each : cases) {
        const QVariantList whole{
            QVariant(QVariantList{0, static_cast<int>(std::max(each.before.size(), each.after.size()))})};
        QVariant result;
        QVERIFY(QMetaObject::invokeMethod(ui.panel, "_keptStill", Q_RETURN_ARG(QVariant, result),
                                          Q_ARG(QVariant, each.key), Q_ARG(QVariant, whole),
                                          Q_ARG(QVariant, each.before), Q_ARG(QVariant, each.after)));
        const QString wrong = stillRunsApart(each.before, each.after, result, each.still);
        if (!wrong.isEmpty()) {
            failures.push_back(QStringLiteral("%1: %2").arg(QLatin1String(each.name), wrong));
        }
    }
    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QLatin1Char('\n'))));
}

void UiMotionTest::nowPlayingAnotherAlbumLeavesNoWordAlone_data() {
    QTest::addColumn<bool>("narrow");
    QTest::newRow("wide") << false;
    QTest::newRow("narrow") << true;
}

// Another album, told as BridgeClient tells it (with no "· Classical ·" left
// alone in the strip): the details, whose year, number and total change, and
// the artist and album, fade whole: in every frame and at each point the test
// sets, nothing of them stays still, every piece of the line before goes out
// at one opacity, the playing track's comes in as one, and the two cross-fade
// on one progress, in sequence. The title fades whole too.
void UiMotionTest::nowPlayingAnotherAlbumLeavesNoWordAlone() {
    QFETCH(bool, narrow);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    bridge->setProperty("currentTrackArtist", QStringLiteral("Lumen Drift"));
    tellDetails(bridge, kTrackA1, QStringLiteral("Moth Copper"), QStringLiteral("Afterimage"), 2006,
                QStringLiteral("Classical"), 1, 4);
    bridge->setProperty("currentTrackCoverPath", covers.all.at(0));
    const QStringList names = narrow ? kNarrowLines : kWideLines;
    QTRY_COMPARE(panel->property("layoutMode").toString(), narrow ? QStringLiteral("narrow") : QStringLiteral("wide"));
    QTRY_VERIFY(panelLine(panel, names.last()).line()->width() > 0);
    QVERIFY(grown(panel));
    // The cover that came during the growth fades in on its own time.
    QTRY_VERIFY(panelIdle(panel, names));

    // Where a line that changes keeps a word still, goes out in pieces at
    // more than one opacity, or goes out and comes in on two progresses;
    // or "".
    const auto apart = [&]() -> QString {
        for (const QString &name : names) {
            const PanelLine line = panelLine(panel, name);
            if (!line.fades() && !line.incoming()->isVisible()) {
                continue;
            }
            if (!line.stillTexts().isEmpty()) {
                return QStringLiteral("%1 keeps %2 still").arg(name, line.stillTexts().join(QLatin1Char('|')));
            }
            if (line.incomingWindows() != QList<Window>{{0.0, line.line()->width()}}) {
                return QStringLiteral("%1 comes in in pieces").arg(name);
            }
            QList<double> levels;
            for (QQuickItem *part : line.parts()) {
                if (part->opacity() > 0 && !levels.contains(part->opacity())) {
                    levels.push_back(part->opacity());
                }
            }
            if (levels.size() > 1) {
                return QStringLiteral("%1 goes out at %2 opacities").arg(name).arg(levels.size());
            }
            // On one progress, in sequence.
            const double at = panel->property("handover").toDouble();
            if (std::abs(line.outgoingOpacity() - linesOut(panel, at)) > 1e-9
                || std::abs(line.incomingOpacity() - linesIn(panel, at)) > 1e-9) {
                return QStringLiteral("%1 goes out and comes in apart").arg(name);
            }
        }
        return {};
    };
    QString failure;
    int frames = 0;

    // The path, then the metadata, the total after the number, then the
    // cover.
    bridge->setProperty("currentTrackPath", kTrackB1);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Hollow Arc"));
    bridge->setProperty("currentTrackArtist", QStringLiteral("The Quiet Meridian"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Small Hours"));
    bridge->setProperty("currentTrackYear", 2005);
    bridge->setProperty("currentTrackNumber", 8);
    bridge->setProperty("currentTrackTotal", 8);
    bridge->setProperty("currentTrackCoverPath", covers.all.at(1));
    QVERIFY(handover->property("running").toBool());
    QCOMPARE(handover->property("duration").toInt(), units->longDuration());
    for (const QString &name : names) {
        QVERIFY2(panelLine(panel, name).fades(), qPrintable(name));
    }
    QCOMPARE(panelLine(panel, narrow ? QStringLiteral("NarrowDetails") : QStringLiteral("Details")).text(),
             narrow ? QStringLiteral("Classical · Track 8 of 8") : QStringLiteral("2005 · Classical · Track 8 of 8"));

    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    for (const double at : {0.0, 0.1, 0.2, 0.3, 0.39, 0.4, 0.41, 0.5, 0.7, 0.9}) {
        panel->setProperty("handover", at);
        const QString each = apart();
        QVERIFY2(each.isEmpty(), qPrintable(QStringLiteral("at %1: %2").arg(at).arg(each)));
    }
    panel->setProperty("handover", 0.0);
    // Then every frame of it, on the test's time.
    SteppedAnimationDriver driver;
    QVERIFY(QMetaObject::invokeMethod(handover, "resume"));
    QVERIFY(framesToEnd(driver, window, handover, [&]() {
        if (failure.isEmpty() && handover->property("running").toBool()) {
            ++frames;
            failure = apart();
        }
    }));
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(frames > 0);
    QVERIFY(panelIdle(panel, names));
}

// A line that changes goes out, then comes in: over the fade, at points 1 %
// apart, the line before goes out over 30 % of shortDuration, InQuad, and
// only then the playing track's comes in over 70 % of it, OutCubic, so the
// two are never both over 0, and the lines' change takes shortDuration in
// the long fade too; at its ends one text is whole and the other gone,
// exactly.
void UiMotionTest::nowPlayingLinesGoOutThenComeIn() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    showTrack(bridge, kTrackA1, QStringLiteral("First"), QStringLiteral("Album A"));
    QTRY_VERIFY(panelLine(panel, QStringLiteral("Title")).line()->width() > 0);
    showTrack(bridge, kTrackB1, QStringLiteral("Second"), QStringLiteral("Album B"));
    QVERIFY(handover->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(handover, "pause"));
    const int duration = handover->property("duration").toInt();
    QCOMPARE(duration, units->longDuration());
    QVERIFY(duration > units->shortDuration());
    const double outEnd = 0.3 * units->shortDuration() / duration;
    const double inEnd = double(units->shortDuration()) / duration;
    QCOMPARE(linesOutTime(panel), 0.3 * units->shortDuration());
    QCOMPARE(linesInTime(panel), 0.7 * units->shortDuration());
    for (const QString &name : {QStringLiteral("Title"), QStringLiteral("ArtistAlbum")}) {
        const PanelLine line = panelLine(panel, name);
        for (int step = 0; step <= 100; ++step) {
            panel->setProperty("handover", step / 100.0);
            const double out = line.outgoingOpacity();
            const double in = line.incomingOpacity();
            const QString where = QStringLiteral("%1 at %2: out %3, in %4").arg(name).arg(step).arg(out).arg(in);
            QVERIFY2(std::abs(out - linesOut(panel, step / 100.0)) < 1e-9 && std::abs(in - linesIn(panel, step / 100.0)) < 1e-9,
                     qPrintable(where));
            QVERIFY2(out == 0.0 || in == 0.0, qPrintable(where));
            const double at = step / 100.0;
            if (step == 0) {
                QVERIFY2(out == 1.0 && in == 0.0, qPrintable(where));
            } else if (at < outEnd) {
                QVERIFY2(out > 0.0 && in == 0.0, qPrintable(where));
            } else if (at < inEnd) {
                QVERIFY2(out == 0.0 && (at == outEnd ? in == 0.0 : in > 0.0 && in < 1.0), qPrintable(where));
            } else {
                QVERIFY2(out == 0.0 && in == 1.0, qPrintable(where));
            }
        }
    }
    QVERIFY(finish(handover));
    QVERIFY(allLinesStill(panel));
}

void UiMotionTest::nowPlayingTrackChangeShowsNoDoubleText_data() {
    QTest::addColumn<int>("change");
    // For the untagged file's change, how long after its path the rest of
    // the tags and the cover come: while the file's name goes out, and once
    // the playing track's title has begun to come in.
    QTest::addColumn<int>("tagsAfter");
    // 24 pt in a 360 px sidebar, the large-font header: the title beside
    // the cover and the artist and the album under it.
    QTest::addColumn<bool>("header");
    for (const bool header : {false, true}) {
        const char *layout = header ? "narrow, 24 pt: " : "wide: ";
        QTest::addRow("%suntagged to tagged, the tags 25 ms late", layout) << 0 << 25 << header;
        QTest::addRow("%suntagged to tagged, the tags 50 ms late", layout) << 0 << 50 << header;
        QTest::addRow("%sanother album", layout) << 1 << 0 << header;
        QTest::addRow("%sthe next track of the album", layout) << 2 << 0 << header;
        // Two files without tags in one folder, whose titles are their
        // names: the lines follow the path, whose change used to reach
        // them before the panel's track key, so the title switched in
        // place as the same track's.
        QTest::addRow("%sthe next untagged file of the folder", layout) << 3 << 0 << header;
        QTest::addRow("%sthe next untagged file, its name as the title", layout) << 4 << 0 << header;
    }
}

// No double-exposed text on a track change (an outgoing and an incoming title
// both showing for 50 ms read superimposed): at the fades' real lengths,
// 100 and 200 ms, looked at every 5 ms of the change's animation time, as a
// frame drawn then shows it, no line shows its text before and the playing
// track's both over 0 at any point, and the line is under half of a text's
// ink for no more than two frames, 33 ms (it was ~50 ms, a blink, and ~75
// where the tags came 25 ms after the path and the lines' change started
// again from the top). From an untagged file to a tagged track whose tags
// and cover come after its path, to another album, and to the next track of
// the album; in the wide layout and in the large-font header, whose four
// lines change together. The test steps the animations' time itself: the frame that
// makes a change's lines before is slow in a Debug build, and on real time
// the fade ran all but out within it, leaving a frame or two to look at.
void UiMotionTest::nowPlayingTrackChangeShowsNoDoubleText() {
    QFETCH(int, change);
    QFETCH(int, tagsAfter);
    QFETCH(bool, header);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(100);
    units->setLongDuration(200);
    QVERIFY(handover != nullptr);
    if (header) {
        // The font, then the narrow size: the narrow layout follows both.
        QFont font = window->property("font").value<QFont>();
        font.setPointSizeF(24.0);
        QVERIFY(window->setProperty("font", font));
        QObject *palette = qvariant_cast<QObject *>(window->property("uiPalette"));
        QVERIFY(palette != nullptr);
        QTRY_COMPARE(palette->property("basePointSize").toReal(), 24.0);
        window->resize(1000, 720);
    }
    const QStringList names = header ? kNarrowLines : kWideLines;
    // Changes 3 and 4 are from one untagged file to the next of its folder:
    // in 4 the title is the file's name, as BridgeClient tells it for a file
    // without a title tag, told after the path.
    const bool untaggedNext = change == 3 || change == 4;
    bridge->setProperty("currentTrackArtist",
                        change == 0 || untaggedNext ? QString() : QStringLiteral("Lantern Signal"));
    if (change == 0 || untaggedNext) {
        showTrack(bridge, kTrackA1, change == 4 ? QStringLiteral("01.flac") : QString(), QString(), QString());
    } else {
        tellTrack(bridge, kTrackA1, QStringLiteral("Moth Copper"), QStringLiteral("Album A"), 2005, 1,
                  covers.all.at(0));
    }
    QTRY_COMPARE(panel->property("largeHeader").toBool(), header);
    QTRY_VERIFY(panelLine(panel, names.first()).line()->width() > 0);
    QVERIFY(grown(panel));
    QVERIFY(finish(handover));

    // The fade's time, in the test's steps.
    SteppedAnimationDriver driver;
    constexpr int kStep = 5;
    double lastAt = -1.0;
    QHash<QString, bool> wasFaint;
    QHash<QString, double> faintFor;
    QString failure;
    // The points looked at strictly inside the fade.
    int inside = 0;
    const auto look = [&]() {
        const double now = double(driver.elapsed());
        const double progress = panel->property("handover").toDouble();
        if (progress > 0.0 && progress < 1.0) {
            ++inside;
        }
        for (const QString &name : names) {
            const PanelLine line = panelLine(panel, name);
            if (lastAt >= 0 && wasFaint.value(name)) {
                faintFor[name] += now - lastAt;
            }
            const bool fading = line.fades() || line.incoming()->isVisible();
            const double out = line.outgoingOpacity();
            const double in = line.incoming()->isVisible() ? line.incomingOpacity() : 0.0;
            wasFaint[name] = fading && out < 0.5 && in < 0.5 && !line.outgoingText().isEmpty();
            if (!fading || !failure.isEmpty() || line.outgoingText().isEmpty() || line.text().isEmpty()) {
                continue;
            }
            if (out > 0.0 && in > 0.0) {
                failure = QStringLiteral("%1 shows both texts: out %2, in %3").arg(name).arg(out).arg(in);
            }
            const LineInk layers = lineInk(line);
            for (double x = 0.5; x < layers.width && failure.isEmpty(); x += 2.0) {
                if (textsAt(layers, x) > 1) {
                    failure = QStringLiteral("%1 at %2 px draws %3 texts").arg(name).arg(x).arg(textsAt(layers, x));
                }
            }
        }
        lastAt = now;
    };
    // What a frame drawn now shows: the panel laid out, then looked at.
    const auto drawn = [&]() {
        if (!QQuickTest::qWaitForPolish(window)) {
            return false;
        }
        look();
        return true;
    };
    // A step of the fade's time, then what a frame drawn at it shows.
    const auto stepped = [&]() { return driver.step(kStep) && drawn(); };
    if (change == 0) {
        // The path with the queue row's title and artist first, as
        // BridgeClient tells them, which starts the lines' change; then the
        // file's tags and its cover a frame or two later, which join it
        // while the lines before go out or the next come in.
        bridge->setProperty("currentTrackPath", kTrackB1);
        bridge->setProperty("currentTrackTitle", QStringLiteral("Hollow Arc"));
        bridge->setProperty("currentTrackArtist", QStringLiteral("Lantern Signal"));
        QVERIFY(handover->property("running").toBool());
        QVERIFY(drawn());
        while (driver.elapsed() < tagsAfter) {
            QVERIFY(stepped());
        }
        QVERIFY(handover->property("running").toBool());
        bridge->setProperty("currentTrackAlbum", QStringLiteral("Album B"));
        bridge->setProperty("currentTrackYear", 2007);
        bridge->setProperty("currentTrackNumber", 3);
        bridge->setProperty("currentTrackCoverPath", covers.all.at(1));
    } else if (untaggedNext) {
        QCOMPARE(panelLine(panel, QStringLiteral("Title")).text(), QStringLiteral("01.flac"));
        bridge->setProperty("currentTrackPath", kTrackA2);
        if (change == 4) {
            bridge->setProperty("currentTrackTitle", QStringLiteral("02.flac"));
        }
        // A track change: the file's name goes out, and the next one's
        // comes in, rather than switching in place.
        QVERIFY(handover->property("running").toBool());
        const PanelLine title = panelLine(panel, QStringLiteral("Title"));
        QCOMPARE(title.text(), QStringLiteral("02.flac"));
        QVERIFY(title.fades());
        QCOMPARE(title.outgoingText(), QStringLiteral("01.flac"));
    } else {
        tellTrack(bridge, change == 1 ? kTrackB1 : kTrackA2, QStringLiteral("Hollow Arc"),
                  change == 1 ? QStringLiteral("Album B") : QStringLiteral("Album A"), 2005, 2,
                  covers.all.at(change == 1 ? 1 : 0));
    }
    QVERIFY(handover->property("running").toBool());
    QVERIFY(drawn());
    while (handover->property("running").toBool()) {
        QVERIFY(stepped());
        // The fades are 200 ms at most, the tags' 25 ms before them.
        QVERIFY2(driver.elapsed() <= 300, qPrintable(QString::number(driver.elapsed())));
    }
    QVERIFY2(inside >= 3, qPrintable(QString::number(inside)));
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    // The lines that change and had a text before: at least two.
    int faded = 0;
    QStringList faint;
    for (const QString &name : names) {
        if (faintFor.value(name) > 33.0) {
            faint.push_back(QStringLiteral("%1: under half its ink for %2 ms").arg(name).arg(faintFor.value(name)));
        }
        faded += faintFor.value(name) > 0.0 ? 1 : 0;
    }
    QVERIFY2(faint.isEmpty(), qPrintable(faint.join(QStringLiteral("; "))));
    // The next untagged file of the folder changes its title alone, and so
    // does the next track of the album under the large-font header, which
    // has no details line.
    QVERIFY2(faded >= (untaggedNext || (header && change == 2) ? 1 : 2), qPrintable(QString::number(faded)));
    QVERIFY(panelIdle(panel, names));
}

void UiMotionTest::visualizationModeSwitchKeepsAPlotOnScreen_data() {
    QTest::addColumn<int>("displayMode");
    QTest::addColumn<int>("channels");
    QTest::addColumn<bool>("animated");
    QTest::newRow("rolling, stereo") << 0 << 2 << true;
    QTest::newRow("centered, stereo") << 1 << 2 << true;
    QTest::newRow("centered, 5.1") << 1 << 6 << true;
    QTest::newRow("rolling, 5.1") << 0 << 6 << true;
    QTest::newRow("animations off") << 1 << 2 << false;
}

// The visualization mode switch (with no black frame on the way back to the
// spectrogram): in every frame, a plot that has its data shows whole. The
// waveform is always over the spectrogram: it fades in over it, and back to
// the spectrogram it fades out from over it, over shortDuration on OutCubic,
// as one picture, and goes. The spectrogram stays live and whole under the
// waveform, taking no input, so that switching back while playing shows it at
// the click with its whole view drawn (not some 250 ms later, with a fresh
// session's columns): the first frame after the click shows it, and no frame
// is darker than both plots. Whole, and never faded itself, it is drawn under
// the waveform on every frame and needs no layer of its own, so the click
// starts nothing for it: at 0 its whole tree was left out of the rendering,
// and the fade's first frame took it in again and drew it into a new layer,
// the frame that held the plot 80 to 140 ms on a busy machine. With
// animations off the chosen plot shows at once, with no blank frame.
void UiMotionTest::visualizationModeSwitchKeepsAPlotOnScreen() {
    QFETCH(int, displayMode);
    QFETCH(int, channels);
    QFETCH(bool, animated);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    // Long enough for frames along the fade.
    units->setShortDuration(animated ? 400 : 0);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QQuickItem *surface = named(window, "visualizationSurface");
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QQuickItem *waveform = named(window, "mainWaveformSurface");
    QVERIFY(viewer && surface && spectrogram && waveform);
    QObject *fade = qvariant_cast<QObject *>(surface->property("modeFadeAnimation"));
    QVERIFY(fade != nullptr);
    QCOMPARE(fade->property("duration").toInt(), units->shortDuration());
    QCOMPARE(easingOf(fade), QEasingCurve::OutCubic);

    bridge->setProperty("spectrogramDisplayMode", displayMode);
    bridge->setProperty("spectrogramViewMode", channels > 2 ? 1 : 0);
    bridge->setProperty("durationSeconds", 60.0);
    bridge->setProperty("currentTrackChannels", channels);
    playQueueRow(bridge, 0);
    // The waveform has its overview.
    bridge->setProperty("waveformCoverageSeconds", 60.0);
    bridge->setProperty("waveformComplete", true);
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, channels),
                                      Q_ARG(bool, true)));
    // The spectrogram's lanes, and their columns.
    const auto panes = [&]() {
        QList<SpectrogramItem *> found;
        for (QQuickItem *item : itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))) {
            found.push_back(qobject_cast<SpectrogramItem *>(item));
        }
        return found;
    };
    QTRY_COMPARE(panes().size(), channels);
    // The track's columns from `first` on, `count` of them, every lane's
    // in one chunk, as a session sends them: the first chunk of a session
    // resets it.
    constexpr int trackColumns = 2'000;
    const auto feedColumns = [&](int first, int count) {
        constexpr int bins = 4'097;
        const QList<SpectrogramItem *> lanes = panes();
        const QByteArray columns(bins * count * static_cast<int>(lanes.size()), '\x80');
        for (qsizetype index = 0; index < lanes.size(); ++index) {
            lanes.at(index)->feedPrecomputedChunk(columns, bins,
                                                  static_cast<int>(index), count, first, trackColumns,
                                                  48'000, 1'024, false, first == 0, 1, false);
        }
    };
    feedColumns(0, trackColumns);
    QTRY_VERIFY(!spectrogram->property("awaitingData").toBool());
    QVERIFY(!waveform->property("awaitingData").toBool());
    QTRY_VERIFY(spectrogram->isVisible() && !waveform->isVisible());
    QCOMPARE(spectrogram->opacity(), 1.0);

    // Whether a plot with data shows whole: visible, at full opacity.
    const auto whole = [](QQuickItem *plot) {
        return plot->isVisible() && plot->opacity() == 1.0 && !plot->property("awaitingData").toBool();
    };
    // The playheads drawn: those of the plots that show, at any opacity, and
    // draw theirs; the spectrogram's only where the waveform over it is not
    // whole. Every spectrogram lane draws the same one.
    QQuickItem *waveformItem = itemNamed(waveform, QStringLiteral("waveformEditorItem"));
    QVERIFY(waveformItem != nullptr);
    const auto spectrogramShows = [&]() {
        return spectrogram->isVisible() && spectrogram->opacity() > 0.0
            && !(waveform->isVisible() && waveform->opacity() == 1.0);
    };
    // The spectrogram's own layer: none, ever.
    QObject *spectrogramLayer = spectrogram->property("layer").value<QObject *>();
    QVERIFY(spectrogramLayer != nullptr);
    const auto playheads = [&]() {
        int drawn = 0;
        if (spectrogramShows()) {
            bool lanesDraw = false;
            for (SpectrogramItem *pane : panes()) {
                lanesDraw = lanesDraw || pane->playheadVisible();
            }
            drawn += lanesDraw ? 1 : 0;
        }
        if (waveform->isVisible() && waveform->opacity() > 0.0
            && waveformItem->property("playheadVisible").toBool()) {
            ++drawn;
        }
        return drawn;
    };
    QString failure;
    int frames = 0;
    FrameSampler connection(window, [&]() {
        ++frames;
        if (failure.isEmpty() && !whole(spectrogram) && !whole(waveform)) {
            failure = QStringLiteral("no plot whole at frame %1: spectrogram %2 at %3, waveform %4 at %5")
                          .arg(frames)
                          .arg(spectrogram->isVisible()).arg(spectrogram->opacity())
                          .arg(waveform->isVisible()).arg(waveform->opacity());
        }
        if (failure.isEmpty() && playheads() != 1) {
            failure = QStringLiteral("%1 playheads at frame %2").arg(playheads()).arg(frames);
        }
        // A spectrogram that the waveform goes out from shows its whole
        // view, never its black floor or part of its columns.
        if (failure.isEmpty() && waveform->isVisible() && waveform->opacity() < 1.0
            && viewer->property("visualizationMode").toInt() == 0
            && !spectrogram->property("viewFilled").toBool()) {
            failure = QStringLiteral("the waveform went out at %1 before the spectrogram filled its view, at frame %2")
                          .arg(waveform->opacity()).arg(frames);
        }
        // The spectrogram whole, under the waveform, with no layer of its
        // own, in every frame: nothing of it starts at a switch.
        if (failure.isEmpty() && (spectrogram->opacity() != 1.0 || spectrogram->z() >= waveform->z()
                                  || spectrogramLayer->property("enabled").toBool())) {
            failure = QStringLiteral("the spectrogram at %1, z %2 under the waveform's %3, layer %4, at frame %5")
                          .arg(spectrogram->opacity()).arg(spectrogram->z()).arg(waveform->z())
                          .arg(spectrogramLayer->property("enabled").toBool()).arg(frames);
        }
    });
    const auto check = [&](const char *where) {
        QVERIFY2(whole(spectrogram) || whole(waveform), where);
        QCOMPARE(playheads(), 1);
        QVERIFY2(failure.isEmpty(), qPrintable(QString::fromLatin1(where) + QStringLiteral(": ") + failure));
    };

    // Whether the next frame drawn after `nextFrameAfter` (while it is 0
    // or more) showed the spectrogram, once it has been drawn.
    int nextFrameAfter = -1;
    std::optional<bool> nextFrameShowed;
    FrameSampler shownConnection(window, [&]() {
        if (nextFrameAfter >= 0 && frames > nextFrameAfter) {
            nextFrameShowed = spectrogramShows();
            nextFrameAfter = -1;
        }
    });
    // Waits for `count` more frames.
    const auto waitFrames = [&](int count) {
        const int before = frames;
        window->update();
        return QTest::qWaitFor([&]() {
            if (frames < before + count) window->update();
            return frames >= before + count;
        }, 5000);
    };
    // The spectrogram live under the waveform: shown and whole, so that its
    // analysis runs and each lane draws its view, under the opaque
    // waveform, taking no input; assistive technology skips it.
    const auto standing = [&]() {
        bool lanesShown = true;
        for (SpectrogramItem *pane : panes()) {
            lanesShown = lanesShown && pane->isVisible() && !pane->storageReleased();
        }
        return spectrogram->isVisible() && spectrogram->opacity() == 1.0 && !spectrogram->isEnabled()
            && spectrogram->property("standby").toBool() && lanesShown
            && waveform->isVisible() && waveform->opacity() == 1.0 && waveform->z() > spectrogram->z();
    };

    for (int round = 0; round < 2; ++round) {
        // To the waveform, which has its data: it comes in over the
        // spectrogram once it has drawn its first frame of the track, at 0
        // until then, or with animations off replaces it then.
        QVERIFY(QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 1)));
        QVERIFY(waveform->isVisible());
        QVERIFY(spectrogram->isVisible());
        QCOMPARE(waveform->opacity(), 0.0);
        QVERIFY(whole(spectrogram));
        check("to the waveform");
        QTRY_VERIFY(waveform->property("pictureReady").toBool());
        check("the waveform's first frame");
        if (animated) {
            QVERIFY(fade->property("running").toBool());
            QVERIFY(waveform->z() > spectrogram->z());
            if (round == 0) {
                QVERIFY(QMetaObject::invokeMethod(fade, "pause"));
                surface->setProperty("modeFade", 0.5);
                QCOMPARE(waveform->opacity(), 0.5);
                QCOMPARE(spectrogram->opacity(), 1.0);
                // One playhead: the incoming waveform's; the spectrogram's
                // went as the fade started.
                QVERIFY(waveformItem->property("playheadVisible").toBool());
                for (SpectrogramItem *pane : panes()) {
                    QVERIFY(!pane->playheadVisible());
                }
                // Its floor and its lanes as one picture.
                QObject *layer = waveform->property("layer").value<QObject *>();
                QVERIFY(layer != nullptr && layer->property("enabled").toBool());
                QVERIFY(QMetaObject::invokeMethod(fade, "resume"));
            }
            QTRY_VERIFY(!fade->property("running").toBool());
        } else {
            QVERIFY(!fade->property("running").toBool());
        }
        QVERIFY(standing());
        QCOMPARE(waveform->opacity(), 1.0);
        check("on the waveform");

        // Playing on, the spectrogram goes on drawing its view under the
        // waveform: its view is whole when it is chosen.
        QVERIFY(waitFrames(3));
        QTRY_VERIFY(spectrogram->property("viewFilled").toBool());
        QVERIFY(standing());
        check("the spectrogram under the waveform");

        // Back to the spectrogram: it shows at the click, whole, with
        // nothing to wait for: its view is drawn, and the waveform's fade out
        // starts with the click, leaving the pointer to the spectrogram. The
        // fade runs on the test's time, a frame at a time, so that how fast
        // the machine draws changes nothing of what a frame shows.
        QVERIFY(spectrogram->property("viewFilled").toBool());
        SteppedAnimationDriver driver;
        QVERIFY(QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 0)));
        QVERIFY(spectrogram->isEnabled());
        QCOMPARE(spectrogram->opacity(), 1.0);
        if (animated) {
            QVERIFY(fade->property("running").toBool());
            QVERIFY(waveform->z() > spectrogram->z());
            QVERIFY(!waveform->isEnabled());
        } else {
            QVERIFY(!fade->property("running").toBool());
            QVERIFY(!waveform->isVisible());
            QCOMPARE(spectrogram->opacity(), 1.0);
        }
        // The first frame of the fade (none with animations off) shows it:
        // the frame drawn next. Frames, not a session's columns (some
        // 250 ms), away: the test sends no columns after the click, so a
        // spectrogram that waited for them would not show in it.
        if (animated) {
            QVERIFY(driver.step(16));
        }
        nextFrameAfter = frames;
        nextFrameShowed.reset();
        QVERIFY(waitFrames(1));
        QVERIFY(nextFrameShowed.has_value());
        QVERIFY2(*nextFrameShowed, qPrintable(QStringLiteral("the fade's first frame showed no spectrogram: "
                                                             "visible %1, at %2")
                                                  .arg(spectrogram->isVisible())
                                                  .arg(spectrogram->opacity())));
        check("the spectrogram's view");
        if (animated) {
            if (round == 0) {
                QVERIFY(QMetaObject::invokeMethod(fade, "pause"));
                surface->setProperty("modeFade", 0.5);
                QCOMPARE(waveform->opacity(), 0.5);
                QVERIFY(whole(spectrogram));
                // Its floor and its lanes go out as one picture.
                QObject *layer = waveform->property("layer").value<QObject *>();
                QVERIFY(layer != nullptr && layer->property("enabled").toBool());
                QVERIFY(!waveformItem->property("playheadVisible").toBool());
                for (SpectrogramItem *pane : panes()) {
                    QVERIFY(pane->playheadVisible());
                }
                QVERIFY(QMetaObject::invokeMethod(fade, "resume"));
            }
            // The rest of the fade, a frame drawn at each step.
            QVERIFY(framesToEnd(driver, window, fade, [&]() { QVERIFY(waitFrames(1)); }));
            QTRY_VERIFY(!waveform->isVisible());
        }
        QCOMPARE(spectrogram->opacity(), 1.0);
        QVERIFY(!spectrogram->property("standby").toBool());
        check("on the spectrogram");
        // Settled, the plot under it draws its playhead again, for the next
        // switch.
        QVERIFY(waveformItem->property("playheadVisible").toBool());
    }

    connection.stop();
    shownConnection.stop();
    QVERIFY(frames > 0);

    // Cold, with no columns yet, as when the pane comes back with the
    // window and its analysis starts afresh: the spectrogram still comes
    // in at the click, with what it has, and its columns come in as they
    // would were it shown.
    QVERIFY(QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 1)));
    QTRY_VERIFY(finish(fade) && !surface->property("modeSwitching").toBool());
    for (SpectrogramItem *pane : panes()) {
        pane->releaseStorage();
    }
    QTRY_VERIFY(spectrogram->property("awaitingData").toBool());
    QVERIFY(QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 0)));
    if (animated) {
        QVERIFY(fade->property("running").toBool());
    }
    QVERIFY(finish(fade));
    QTRY_VERIFY(!waveform->isVisible());
    QCOMPARE(spectrogram->opacity(), 1.0);
    for (SpectrogramItem *pane : panes()) {
        pane->retainStorage();
    }
    feedColumns(0, trackColumns);
    QTRY_VERIFY(!spectrogram->property("awaitingData").toBool());

    // Stopped, nothing is waited for: the waveform, with its overview,
    // shows at once.
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QVERIFY(QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, 1)));
    QVERIFY(waveform->isVisible());
    if (animated) {
        QVERIFY(fade->property("running").toBool());
    }
    QVERIFY(finish(fade));
    QTRY_COMPARE(waveform->opacity(), 1.0);
    QTRY_VERIFY(spectrogram->property("standby").toBool());
    QCOMPARE(spectrogram->opacity(), 1.0);
    QVERIFY(waveform->z() > spectrogram->z());
}

void UiMotionTest::visualizationPaneFloorFollowsTheMode_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<bool>("animated");
    QTest::newRow("light") << false << true;
    QTest::newRow("light, animations off") << false << false;
    QTest::newRow("dark") << true << true;
    QTest::newRow("dark, animations off") << true << false;
}

// The empty pane's ground follows the mode and whether a track is loaded:
// while none is, the spectrogram's pane is the indigo rest ground
// (plotRestFloor) with its own rest lines; from the moment one is, at
// once, while it is analysed, once its columns come, where a rolling view
// is not yet filled, across a track change and when stopped with the track
// still loaded, the plot's black floor, as silence within a track is drawn,
// so the two never show together; with the track gone, indigo again. The
// waveform's is the view colour throughout, in both themes. Switching modes
// on the empty pane switches the ground with the mode's cross-fade, and the
// first data never changes it. What is drawn on it, the mode switch, takes
// the mode's plot colours.
void UiMotionTest::visualizationPaneFloorFollowsTheMode() {
    QFETCH(bool, dark);
    QFETCH(bool, animated);
    const QPalette before = QGuiApplication::palette();
    if (dark) {
        // Breeze Dark's window, view and text.
        QPalette palette = before;
        palette.setColor(QPalette::Window, QColor(QStringLiteral("#202326")));
        palette.setColor(QPalette::Base, QColor(QStringLiteral("#141618")));
        palette.setColor(QPalette::Text, QColor(QStringLiteral("#fcfcfc")));
        palette.setColor(QPalette::WindowText, QColor(QStringLiteral("#fcfcfc")));
        QGuiApplication::setPalette(palette);
    }
    const auto restorePalette = qScopeGuard([&]() { QGuiApplication::setPalette(before); });
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(animated ? 150 : 0);
    units->setLongDuration(animated ? 400 : 1);
    auto *tokens = qvariant_cast<QObject *>(window->property("uiPalette"));
    QVERIFY(tokens != nullptr);
    QCOMPARE(tokens->property("themeIsDark").toBool(), dark);
    const QColor view = tokens->property("view").value<QColor>();
    QQuickItem *pane = named(window, "spectrogramPane");
    QQuickItem *layer = named(window, "plotLayer");
    QQuickItem *surface = named(window, "visualizationSurface");
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QQuickItem *waveform = named(window, "mainWaveformSurface");
    QVERIFY(pane && layer && surface && spectrogram && waveform);
    // No layer of the view colour under the plots.
    QVERIFY(itemNamed(window->contentItem(), QStringLiteral("plotViewFloor")) == nullptr);
    QObject *fade = qvariant_cast<QObject *>(surface->property("modeFadeAnimation"));
    QVERIFY(fade != nullptr);
    auto *spectrogramSet = qvariant_cast<QObject *>(tokens->property("spectrogramPlot"));
    auto *waveformSet = qvariant_cast<QObject *>(tokens->property("waveformPlot"));
    // The plot's floor and the rest ground, the same in both themes.
    const QColor floor(QStringLiteral("#000000"));
    const QColor rest(QStringLiteral("#14062e"));
    QCOMPARE(tokens->property("plotFloor").value<QColor>(), floor);
    QCOMPARE(tokens->property("plotRestFloor").value<QColor>(), rest);
    QCOMPARE(tokens->property("coverStandIn").value<QColor>(), rest);
    QCOMPARE(spectrogramSet->property("plotBg").value<QColor>(), floor);
    QCOMPARE(waveformSet->property("plotBg").value<QColor>(), view);
    const QColor restLine = tokens->property("plotRestLine").value<QColor>();
    const QColor floorLine = tokens->property("plotFloorLine").value<QColor>();
    // Each tuned to its ground: the rest lines a step clearer on indigo
    // (1.38:1) than the loaded track's on black (1.2:1), both under the
    // rest seam's lit edge.
    QCOMPARE(restLine.name(), QStringLiteral("#332649"));
    QCOMPARE(floorLine.name(), QStringLiteral("#1c1c1c"));
    // Whether a track is loaded, for the spectrogram's ground.
    bool loaded = false;
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QVERIFY(viewer != nullptr);
    QCOMPARE(viewer->property("visualizationMode").toInt(), 0);
    QQuickItem *modeSwitch = itemNamed(layer, QStringLiteral("visualizationModeSwitch"));
    QVERIFY(modeSwitch != nullptr);

    // Clear of the mode switch in the top right corner, and under the
    // spectrogram's rest lines, the lowest of which is at most four fifths
    // of the way down.
    const auto drawnInPane = [&]() {
        const QImage image = window->grabWindow();
        const qreal scale = image.width() / static_cast<qreal>(window->width());
        const QPointF at = pane->mapToScene(QPointF(pane->width() * 0.25, pane->height() * 0.9)) * scale;
        return image.pixelColor(at.toPoint());
    };
    // The mode's floor, as the pane says it, as the layer's colours say it,
    // and as drawn.
    const auto expectFloor = [&](int mode, const char *when) -> bool {
        const QColor spectrogramFloor = loaded ? floor : rest;
        const QColor wanted = mode == 1 ? view : spectrogramFloor;
        QObject *set = mode == 1 ? waveformSet : spectrogramSet;
        if (pane->property("color").value<QColor>() != wanted) {
            qWarning() << when << "pane" << pane->property("color").value<QColor>() << "wanted" << wanted;
            return false;
        }
        // The lanes' ground and the lines the items draw on it, in either
        // mode, ready for a switch.
        for (QQuickItem *lane : itemsNamed(spectrogram, QStringLiteral("spectrogramLaneFloor"))) {
            if (lane->property("color").value<QColor>() != spectrogramFloor) {
                qWarning() << when << "lane floor" << lane->property("color").value<QColor>();
                return false;
            }
        }
        for (QQuickItem *item : itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))) {
            auto *plot = qobject_cast<SpectrogramItem *>(item);
            if (plot->floorColor() != spectrogramFloor
                || plot->restLineColor() != (loaded ? floorLine : restLine)) {
                qWarning() << when << "item" << plot->floorColor() << plot->restLineColor();
                return false;
            }
        }
        if (layer->property("plotColors").value<QObject *>() != set
            || modeSwitch->property("plotColors").value<QObject *>() != set) {
            qWarning() << when << "the layer is not in the mode's plot colours";
            return false;
        }
        // The level meter's column, on the same ground.
        auto *meter = layer->findChild<QQuickItem *>(QStringLiteral("levelMeter"));
        if (mode == 0 && (meter == nullptr || meter->property("backgroundColor").value<QColor>() != wanted)) {
            qWarning() << when << "meter" << (meter ? meter->property("backgroundColor").value<QColor>() : QColor());
            return false;
        }
        const QColor drawn = drawnInPane();
        if (drawn != wanted) {
            qWarning() << when << "drawn" << drawn << "wanted" << wanted;
            return false;
        }
        return true;
    };
    // Switches to `mode` on an empty pane: with animations, the chosen plot
    // comes in over the other, its floor over the other's; then it settles.
    const auto switchTo = [&](int mode) {
        QVERIFY(QMetaObject::invokeMethod(viewer, "setVisualizationMode", Q_ARG(QVariant, mode)));
        if (animated) {
            QVERIFY(fade->property("running").toBool());
            QVERIFY(QMetaObject::invokeMethod(fade, "pause"));
            surface->setProperty("modeFade", 0.5);
            // Halfway between the two floors.
            const QColor drawn = drawnInPane();
            const QColor spectrogramFloor = loaded ? floor : rest;
            const QColor from = mode == 1 ? spectrogramFloor : view;
            const QColor to = mode == 1 ? view : spectrogramFloor;
            const auto between = [](int value, int a, int b) {
                return value > std::min(a, b) && value < std::max(a, b);
            };
            // In green and blue: the dark view's red is the floor's.
            QVERIFY2(between(drawn.green(), from.green(), to.green())
                         && between(drawn.blue(), from.blue(), to.blue()),
                     qPrintable(drawn.name()));
            QVERIFY(finish(fade));
        } else {
            QVERIFY(!fade->property("running").toBool());
        }
        QTRY_VERIFY(!surface->property("modeSwitching").toBool());
        // The lane heads dim for the shown plot's playhead (PlotLayer's
        // playheadX).
        QObject *shownPlot = mode == 1 ? waveform->property("waveformItem").value<QObject *>()
                                       : spectrogram->property("viewPlot").value<QObject *>();
        QVERIFY(shownPlot != nullptr);
        QCOMPARE(layer->property("playheadPlot").value<QObject *>(), shownPlot);
        if (mode == 1) {
            // The spectrogram stays live and whole under the waveform.
            QTRY_VERIFY(spectrogram->property("standby").toBool());
            QCOMPARE(spectrogram->opacity(), 1.0);
            QVERIFY(waveform->z() > spectrogram->z());
            QVERIFY(!spectrogram->isEnabled());
        } else {
            QTRY_VERIFY(!waveform->isVisible());
        }
    };

    // Before any audio: the rest ground, with the mode switch on it.
    QTest::qWait(50);
    QVERIFY(modeSwitch->isVisible());
    QTRY_VERIFY(expectFloor(0, "before audio"));

    // The waveform, on the empty pane: its floor, the view colour.
    switchTo(1);
    QTRY_VERIFY(expectFloor(1, "before audio, waveform"));
    // And back.
    switchTo(0);
    QTRY_VERIFY(expectFloor(0, "before audio, back to the spectrogram"));

    // A track loaded from rest, while it is analysed: still the rest
    // ground, so that the pane goes from indigo to the track's columns on
    // black, not through a black pane with none.
    bridge->setProperty("durationSeconds", 60.0);
    bridge->setProperty("currentTrackChannels", 2);
    playQueueRow(bridge, 0);
    QCOMPARE(pane->property("color").value<QColor>(), rest);
    QTest::qWait(50);
    QVERIFY(spectrogram->property("awaitingData").toBool());
    QVERIFY(expectFloor(0, "analysing, from rest"));
    // Paused before any column: still at rest.
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QVERIFY(expectFloor(0, "paused, analysing"));
    bridge->setProperty("playbackState", QStringLiteral("Playing"));

    // The first data: the spectrogram's columns, at the floor's level, and
    // the black floor in the frame they are first drawn, everywhere. In the
    // ring, not yet rasterized, they leave the rest ground, which would
    // otherwise go black for the frames before they show.
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QList<QQuickItem *> lanes;
    QTRY_COMPARE((lanes = itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))).size(), 2);
    QCOMPARE(pane->property("color").value<QColor>(), rest);
    auto *firstLane = qobject_cast<SpectrogramItem *>(lanes.first());
    QVERIFY(firstLane != nullptr);
    // As the drawn columns are installed, before the frame that shows them:
    // the ground has changed with them.
    QColor paneAsShown;
    const QMetaObject::Connection shownWatch =
        QObject::connect(firstLane, &SpectrogramItem::columnsShownChanged, firstLane, [&]() {
            if (firstLane->columnsShown()) {
                paneAsShown = pane->property("color").value<QColor>();
            }
        });
    const auto unwatch = qScopeGuard([&]() { QObject::disconnect(shownWatch); });
    feedFirstColumns(lanes, '\0');
    QVERIFY(!spectrogram->property("awaitingData").toBool());
    QVERIFY(!firstLane->columnsShown());
    QCOMPARE(pane->property("color").value<QColor>(), rest);
    QTRY_VERIFY(firstLane->columnsShown());
    QCOMPARE(paneAsShown, floor);
    loaded = true;
    QCOMPARE(pane->property("color").value<QColor>(), floor);
    QTRY_VERIFY(expectFloor(0, "the first columns"));
    QCOMPARE(layer->property("plotColors").value<QObject *>(), spectrogramSet);
    {
        // Past the longest fade, on the test's time, then a few frames.
        SteppedAnimationDriver driver;
        // False where nothing runs, as it should.
        static_cast<void>(driver.step(450));
    }
    QTest::qWait(50);
    QCOMPARE(pane->property("color").value<QColor>(), floor);
    // The rolling view at the track's start has its newest columns at its
    // right edge: the part not yet filled is the black floor, not the
    // rest ground.
    QCOMPARE(bridge->property("spectrogramDisplayMode").toInt(), 0);
    QVERIFY(expectFloor(0, "rolling, not yet filled"));

    // A track change, gapless or Repeat One's restart: the path goes from
    // one track to the next, never through none, so the ground stays black.
    playQueueRow(bridge, 1);
    QCOMPARE(pane->property("color").value<QColor>(), floor);
    QVERIFY(expectFloor(0, "next track"));
    playQueueRow(bridge, 1);
    QVERIFY(expectFloor(0, "the same track again"));
    // Stopped with the track still loaded (Stop alone): its spectrogram
    // stays, and so does the black floor.
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QVERIFY(expectFloor(0, "stopped, the track loaded"));

    // The queue cleared, the track's data gone: indigo again, in the frame
    // the track goes, in each mode.
    bridge->setProperty("currentTrackPath", QString());
    loaded = false;
    QCOMPARE(pane->property("color").value<QColor>(), rest);
    QTRY_VERIFY(spectrogram->property("awaitingData").toBool());
    QTRY_VERIFY(expectFloor(0, "no track"));
    switchTo(1);
    QTRY_VERIFY(expectFloor(1, "no track, waveform"));

    // A track drawn in one mixed lane, stopped, then the queue cleared: the
    // rest's one lane is the same item, and the track's columns go with the
    // track, not left on the rest ground.
    switchTo(0);
    bridge->setProperty("spectrogramViewMode", 0);
    playQueueRow(bridge, 0);
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 1),
                                      Q_ARG(bool, true)));
    QTRY_COMPARE((lanes = itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))).size(), 1);
    QVERIFY(expectFloor(0, "mixed, from rest"));
    feedFirstColumns(lanes, '\x60');
    QVERIFY(!spectrogram->property("awaitingData").toBool());
    auto *mixedLane = qobject_cast<SpectrogramItem *>(lanes.first());
    QTRY_VERIFY(mixedLane->columnsShown());
    loaded = true;
    QCOMPARE(pane->property("color").value<QColor>(), floor);
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QVERIFY(mixedLane->precomputedReady());
    bridge->setProperty("currentTrackPath", QString());
    loaded = false;
    QCOMPARE(itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem")), lanes);
    QVERIFY(!mixedLane->precomputedReady());
    QVERIFY(!mixedLane->columnsShown());
    QVERIFY(spectrogram->property("awaitingData").toBool());
    QTRY_VERIFY(expectFloor(0, "stopped, then cleared"));
}

void UiMotionTest::viewerControlsFadeWithTheStrip_data() {
    QTest::addColumn<bool>("wholeScreen");
    QTest::newRow("whole screen") << true;
    QTest::newRow("in the window") << false;
}

// The viewer's controls hide and show together (not the strip fading as the
// corner controls cut): the title strip over the whole screen, the corner
// plate in the window, the mode switch and the lanes' Mute and Solo all fade
// on one curve, in step in every frame (Mute and Solo beside a label that
// stays on the fade's first half, before their backing goes), shown at once for the key
// that wakes them and hidden only once faded out. The plots' crosshair and
// its readouts fade with them too, not going at once. All of them take the
// auto-hide's one level as their opacity, and the pointer hides once it is 0,
// not as the fade starts.
void UiMotionTest::viewerControlsFadeWithTheStrip() {
    QFETCH(bool, wholeScreen);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    // Long enough for frames along the fade.
    units->setShortDuration(400);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *autoHide = window->findChild<QObject *>(QStringLiteral("spectrogramFullscreenControlsAutoHide"));
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QVERIFY(viewer && autoHide && spectrogram);
    // Two named lanes, with Mute and Solo always shown.
    bridge->setProperty("viewerFullscreenMode", wholeScreen ? 1 : 0);
    bridge->setProperty("showFullscreenTitleStrip", true);
    bridge->setProperty("spectrogramViewMode", 1);
    bridge->setProperty("channelButtonsVisibility", 2);
    bridge->setProperty("currentTrackChannels", 2);
    bridge->setProperty("showSpectrogramCrosshair", true);
    playQueueRow(bridge, 0, QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(viewer->property("spectrogramViewerOpen").toBool());
    QQuickWindow *host = window;
    if (wholeScreen) {
        QTRY_VERIFY(spectrogram->window() != nullptr && spectrogram->window() != window);
        host = spectrogram->window();
        QVERIFY(QTest::qWaitForWindowExposed(host));
    } else {
        QTRY_VERIFY(itemNamed(window->contentItem(), QStringLiteral("spectrogramPopupControls")) != nullptr);
    }
    // The controls that hide with the viewer's: the strip, or the corner
    // plate, then the mode switch and the lanes' buttons.
    QQuickItem *controls = itemNamed(host->contentItem(), wholeScreen ? QStringLiteral("spectrogramFullscreenStrip")
                                                                       : QStringLiteral("spectrogramPopupControls"));
    QQuickItem *modeSwitch = itemNamed(host->contentItem(), QStringLiteral("visualizationModeSwitch"));
    QVERIFY(controls && modeSwitch);
    // The mode switch is in the viewer's controls, the strip or the corner
    // plate, which it fades with as their part.
    QList<QQuickItem *> followers;
    QVERIFY(controls->isAncestorOf(itemNamed(controls, wholeScreen ? QStringLiteral("spectrogramStripModeSwitch")
                                                                   : QStringLiteral("spectrogramPopupModeSwitch"))));
    QTRY_VERIFY(!modeSwitch->isVisible());
    QTRY_COMPARE(itemsNamed(host->contentItem(), QStringLiteral("plotLaneButtons")).size(), 2);
    followers.append(itemsNamed(host->contentItem(), QStringLiteral("plotLaneButtons")));
    // The pointer resting on the view, which reveals the mode switch.
    QTest::mouseMove(host, QPoint(host->width() / 2, host->height() / 2));
    QTRY_VERIFY(autoHide->property("controlsVisible").toBool());
    QTRY_COMPARE(controls->opacity(), 1.0);
    for (QQuickItem *follower : followers) {
        QTRY_COMPARE(follower->opacity(), 1.0);
        QVERIFY(follower->isVisible());
    }
    // The crosshair, which each plot draws: the spectrogram's lanes, and
    // the waveform beside them.
    QList<QQuickItem *> crosshairs = itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"));
    QVERIFY(!crosshairs.isEmpty());
    QQuickItem *waveform = itemNamed(spectrogram->parentItem(), QStringLiteral("waveformEditorItem"));
    QVERIFY(waveform != nullptr);
    crosshairs.append(waveform);
    for (QQuickItem *crosshair : crosshairs) {
        QCOMPARE(crosshair->property("crosshairOpacity").toDouble(), 1.0);
        QVERIFY(crosshair->property("crosshairEnabled").toBool());
    }

    // The pointer over each plot.
    QObject *waveformHover = waveform->findChild<QObject *>(QStringLiteral("waveformSurfaceHoverHandler"));
    QVERIFY(waveformHover != nullptr);

    QString failure;
    int frames = 0;
    int fadingFrames = 0;
    // Where a follower is not at the controls' opacity, or "".
    const auto apart = [&]() -> QString {
        const double level = autoHide->property("level").toDouble();
        // Over the whole screen, the strip is out of the corner, band, text
        // and buttons, by the time the level is at 0.3, where the first
        // lane's label goes over to its place at rest; see
        // firstLanesLabelRestsWhereTheOtherLanesDo.
        const double controlsExpected = wholeScreen ? std::clamp((level - 0.3) / 0.7, 0.0, 1.0) : level;
        if (std::abs(controls->opacity() - controlsExpected) > 1e-9) {
            return QStringLiteral("the controls at %1, the level at %2").arg(controls->opacity()).arg(level);
        }
        // The pointer shows while anything does.
        const int shape = controls->isVisible() ? Qt::ArrowCursor : Qt::BlankCursor;
        if (spectrogram->property("pointerCursorShape").toInt() != shape
            || waveformHover->property("cursorShape").toInt() != shape) {
            return QStringLiteral("the pointer %1 / %2, the controls at %3 (%4)")
                .arg(spectrogram->property("pointerCursorShape").toInt())
                .arg(waveformHover->property("cursorShape").toInt())
                .arg(controls->opacity()).arg(controls->isVisible());
        }
        for (QQuickItem *follower : followers) {
            // Every lane's Mute and Solo fade over the first half of the
            // fade out, on their whole backing, which goes back to the label
            // over its second half; see
            // viewerLaneHeadsKeepMuteAndSoloOnTheirBacking.
            const double expected = std::clamp(2 * level - 1, 0.0, 1.0);
            if (std::abs(follower->opacity() - expected) > 1e-9
                || follower->isVisible() != controls->isVisible()) {
                return QStringLiteral("%1 at %2 (%3), the controls at %4 (%5)")
                    .arg(follower->objectName()).arg(follower->opacity()).arg(follower->isVisible())
                    .arg(controls->opacity()).arg(controls->isVisible());
            }
        }
        for (QQuickItem *crosshair : crosshairs) {
            const double opacity = crosshair->property("crosshairOpacity").toDouble();
            const bool enabled = crosshair->property("crosshairEnabled").toBool();
            if (std::abs(opacity - level) > 1e-9 || enabled != controls->isVisible()) {
                return QStringLiteral("the crosshair of %1 at %2 (%3), the controls at %4 (%5)")
                    .arg(crosshair->objectName()).arg(opacity).arg(enabled)
                    .arg(controls->opacity()).arg(controls->isVisible());
            }
        }
        return {};
    };
    FrameSampler connection(host, [&]() {
        ++frames;
        const double level = autoHide->property("level").toDouble();
        if (level > 0.0 && level < 1.0) {
            ++fadingFrames;
        }
        if (failure.isEmpty()) {
            failure = apart();
        }
    });

    // The pointer resting: they fade out together, and hide once out.
    autoHide->setProperty("hideDelay", 1);
    QTRY_VERIFY(!autoHide->property("controlsVisible").toBool());
    QVERIFY(controls->isVisible());
    QTRY_VERIFY(controls->opacity() > 0.0 && controls->opacity() < 1.0);
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));
    // The pointer stays while they fade.
    QCOMPARE(spectrogram->property("pointerCursorShape").toInt(), int(Qt::ArrowCursor));
    QTRY_VERIFY(!controls->isVisible());
    QCOMPARE(autoHide->property("level").toDouble(), 0.0);
    QCOMPARE(spectrogram->property("pointerCursorShape").toInt(), int(Qt::BlankCursor));
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    // Frames along the fade, not only its ends.
    QVERIFY2(fadingFrames >= 3, qPrintable(QString::number(fadingFrames)));

    // A key wakes them: shown at once, fading in together.
    autoHide->setProperty("hideDelay", 600000);
    QVERIFY(QMetaObject::invokeMethod(autoHide, "wake"));
    QVERIFY(controls->isVisible());
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));
    QTRY_VERIFY(controls->opacity() > 0.0 && controls->opacity() < 1.0);
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));
    QTRY_COMPARE(controls->opacity(), 1.0);
    connection.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(frames > 0);
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
}

void UiMotionTest::viewerPlatesAndGlyphsRevealOnOneLevel_data() {
    QTest::addColumn<bool>("wholeScreen");
    QTest::newRow("whole screen") << true;
    QTest::newRow("in the window") << false;
}

namespace {

// How opaque `item` is drawn: its opacity and that of every item it is in,
// or 0 while any of them is hidden.
double drawnOpacity(const QQuickItem *item) {
    double opacity = 1.0;
    for (; item != nullptr; item = item->parentItem()) {
        if (!item->isVisible()) {
            return 0.0;
        }
        opacity *= item->opacity();
    }
    return opacity;
}

} // namespace

// The viewer's controls come back as one (no plate's fill some 130 ms before
// the lanes' M and S): with the pointer moving on a lane, the title strip or
// the corner plate, the mode switch and the lane's Mute and Solo, each
// plate's fill and each button's glyph, are at the auto-hide's one level in
// every frame, from hidden to shown. A lane head takes that level in two
// parts (PlotLaneHead): its backing grows back from the chip over the first
// half, and its M and S fade in over the second. Over the whole screen the
// strip, band, text and buttons, comes in over the level's part past 0.3.
// The lanes' buttons show on the pointer (the default), not always.
void UiMotionTest::viewerPlatesAndGlyphsRevealOnOneLevel() {
    QFETCH(bool, wholeScreen);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    // Long enough for frames along the fade.
    units->setShortDuration(400);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *autoHide = window->findChild<QObject *>(QStringLiteral("spectrogramFullscreenControlsAutoHide"));
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QVERIFY(viewer && autoHide && spectrogram);
    bridge->setProperty("viewerFullscreenMode", wholeScreen ? 1 : 0);
    bridge->setProperty("showFullscreenTitleStrip", true);
    bridge->setProperty("spectrogramViewMode", 1);
    bridge->setProperty("channelButtonsVisibility", 1);
    bridge->setProperty("currentTrackChannels", 2);
    playQueueRow(bridge, 0, QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(viewer->property("spectrogramViewerOpen").toBool());
    QQuickWindow *host = window;
    if (wholeScreen) {
        QTRY_VERIFY(spectrogram->window() != nullptr && spectrogram->window() != window);
        host = spectrogram->window();
        QVERIFY(QTest::qWaitForWindowExposed(host));
    }
    QQuickItem *controls = nullptr;
    QTRY_VERIFY((controls = itemNamed(host->contentItem(), wholeScreen ? QStringLiteral("spectrogramFullscreenStrip")
                                                                         : QStringLiteral("spectrogramPopupControls")))
                != nullptr);
    QTRY_VERIFY(spectrogram->window() == host);
    QObject *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
    if (!wholeScreen) {
        QTRY_VERIFY(popup->property("opened").toBool());
        // Its fade, once the plot is drawn at its size, is over.
        QTRY_COMPARE(popup->property("opacity").toDouble(), 1.0);
    }
    QQuickItem *modeSwitch = itemNamed(host->contentItem(), QStringLiteral("visualizationModeSwitch"));
    QVERIFY(modeSwitch != nullptr);
    QTRY_COMPARE(itemsNamed(host->contentItem(), QStringLiteral("plotLaneButtons")).size(), 2);
    QQuickItem *laneButtons = itemsNamed(host->contentItem(), QStringLiteral("plotLaneButtons")).first();
    // Each plate's fill and a glyph on it. In the window, the mode switch
    // and the viewer's other controls are on the corner's one plate.
    // Over the whole screen, the mode switch is on the strip, with no plate
    // of its own.
    QQuickItem *cornerPlate = wholeScreen ? nullptr : itemNamed(controls, QStringLiteral("viewerCornerPlate"));
    QList<QPair<QString, QQuickItem *>> drawn{
        {QStringLiteral("the mode switch's icon"),
         itemNamed(itemNamed(controls, wholeScreen ? QStringLiteral("spectrogramStripModeButton0")
                                                   : QStringLiteral("spectrogramPopupModeButton0")),
                   QStringLiteral("viewerToolButtonIcon"))},
        {QStringLiteral("the lane's M"), itemNamed(laneButtons, QStringLiteral("plotToolButtonGlyph"))},
        {QStringLiteral("the viewer's controls"), controls},
        {QStringLiteral("the viewer's Close"),
         itemNamed(itemNamed(controls, wholeScreen ? QStringLiteral("spectrogramFullscreenCloseButton")
                                                   : QStringLiteral("spectrogramPopupCloseButton")),
                   QStringLiteral("viewerToolButtonIcon"))},
    };
    if (!wholeScreen) {
        drawn.append({QStringLiteral("the mode switch's plate"), itemNamed(cornerPlate, QStringLiteral("plotPlateFill"))});
        drawn.append({QStringLiteral("the corner plate's divider"),
                      itemNamed(controls, QStringLiteral("viewerControlsCloseDivider"))});
    } else {
        drawn.append({QStringLiteral("the strip's divider before Close"),
                      itemNamed(controls, QStringLiteral("viewerControlsCloseDivider"))});
    }
    for (const auto &[what, item] : drawn) {
        QVERIFY2(item != nullptr, qPrintable(what));
    }
    // The pointer resting on the first lane, away from every control.
    const QPoint onLane(host->width() / 2, host->height() / 4);
    QTest::mouseMove(host, onLane);
    QTRY_COMPARE(controls->opacity(), 1.0);
    QTRY_COMPARE(laneButtons->opacity(), 1.0);

    QString failure;
    int fadingFrames = 0;
    double popupOpacity = 1.0;
    // Where a plate or a glyph is not at the level, or "".
    // The lane's plate is one shape with its label's chip (PlotLaneHead's
    // backing): where the label stays, it goes back to the chip on the
    // controls' level rather than fading out over it.
    QQuickItem *laneHead = laneButtons->parentItem();
    QVERIFY(laneHead != nullptr && laneHead->objectName() == QStringLiteral("plotLaneHead"));
    const auto apart = [&]() -> QString {
        const double controlsLevel = autoHide->property("level").toDouble();
        const double level = controlsLevel * popupOpacity;
        // Over the whole screen, the strip is out of the corner by the
        // time the level is at 0.3; see firstLanesLabelRestsWhereTheOtherLanesDo.
        const double stripLevel = wholeScreen ? std::clamp((controlsLevel - 0.3) / 0.7, 0.0, 1.0) : controlsLevel;
        for (const auto &[what, item] : drawn) {
            const double opacity = drawnOpacity(item);
            // M and S on the fade's second half, the strip on its own part
            // of it.
            const double expected = what == QStringLiteral("the lane's M")
                ? std::clamp(2 * controlsLevel - 1, 0.0, 1.0) * popupOpacity
                : stripLevel * popupOpacity;
            if (std::abs(opacity - expected) > 1e-9) {
                return QStringLiteral("%1 at %2, the level at %3").arg(what).arg(opacity).arg(level);
            }
        }
        // The backing grows from the chip on the fade's first half, the
        // first lane's under the strip too.
        const double plate = laneHead->property("plateProgress").toDouble() * drawnOpacity(laneHead);
        const double expectedPlate = std::min(1.0, 2 * controlsLevel) * popupOpacity;
        if (std::abs(plate - expectedPlate) > 1e-9) {
            return QStringLiteral("the lane's plate at %1, the level at %2").arg(plate).arg(level);
        }
        return {};
    };
    if (!wholeScreen) {
        popupOpacity = drawnOpacity(qobject_cast<QQuickItem *>(controls->parentItem()));
    }
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));

    // Hidden, with the pointer resting.
    autoHide->setProperty("hideDelay", 1);
    QTRY_VERIFY(!controls->isVisible());
    QTRY_COMPARE(autoHide->property("level").toDouble(), 0.0);
    autoHide->setProperty("hideDelay", 600000);

    FrameSampler connection(host, [&]() {
        const double level = autoHide->property("level").toDouble();
        if (level > 0.0 && level < 1.0) {
            ++fadingFrames;
        }
        if (failure.isEmpty()) {
            failure = apart();
        }
    });
    // The pointer moving on the lane wakes them; then, hidden again, the
    // pointer comes back onto the lane from outside the view. In a viewer
    // the plates that show on the pointer show with its controls (not the
    // mode switch, then the lane's buttons, on their own curves after the
    // strip), so the pointer leaving the view leaves them as they are.
    for (const bool fromOutside : {false, true}) {
        if (fromOutside) {
            autoHide->setProperty("hideDelay", 1);
            QTRY_VERIFY(!controls->isVisible());
            QTest::mouseMove(host, QPoint(-20, -20));
            QTest::qWait(50);
            QCOMPARE(laneButtons->property("shownLevel").toDouble(), 1.0);
            // The pane's own switch stays at rest under the viewer.
            QCOMPARE(modeSwitch->property("revealLevel").toDouble(), 0.0);
            autoHide->setProperty("hideDelay", 600000);
            fadingFrames = 0;
        }
        const QByteArray where = fromOutside ? "from outside" : "on the lane";
        QTest::mouseMove(host, onLane + QPoint(fromOutside ? 0 : 3, 0));
        QTRY_VERIFY2(autoHide->property("controlsVisible").toBool(), where.constData());
        QVERIFY2(apart().isEmpty(), qPrintable(where + ": " + apart()));
        QTRY_VERIFY(autoHide->property("level").toDouble() > 0.0 && autoHide->property("level").toDouble() < 1.0);
        QVERIFY2(apart().isEmpty(), qPrintable(where + ": " + apart()));
        QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);
        QVERIFY2(apart().isEmpty(), qPrintable(where + ": " + apart()));
        QVERIFY2(failure.isEmpty(), qPrintable(where + ": " + failure));
        QVERIFY2(fadingFrames >= 3, qPrintable(where + ": " + QString::number(fadingFrames)));
    }
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY2(fadingFrames >= 3, qPrintable(QString::number(fadingFrames)));

    // The controls shown, the pointer comes onto the lane from outside the
    // view, as when it reaches a viewer that has just opened: nothing comes
    // in on a curve of its own after them.
    QTest::mouseMove(host, QPoint(-20, -20));
    QVERIFY(QMetaObject::invokeMethod(autoHide, "wake"));
    QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);
    QVERIFY2(apart().isEmpty(), qPrintable(QStringLiteral("shown, the pointer outside: ") + apart()));
    // Sampled along what would be a fade, and as long again, on the test's
    // time, as no frame need be drawn.
    {
        SteppedAnimationDriver driver;
        QTest::mouseMove(host, onLane);
        for (int sample = 0; sample < 20; ++sample) {
            // False where nothing runs, as it should.
            static_cast<void>(driver.step(units->shortDuration() / 10));
            QVERIFY2(apart().isEmpty(), qPrintable(QStringLiteral("the pointer arrived, sample %1: %2")
                                                       .arg(sample).arg(apart())));
        }
    }
    QCOMPARE(modeSwitch->property("revealLevel").toDouble(), 0.0);
    QCOMPARE(laneButtons->property("shownLevel").toDouble(), 1.0);
    QVERIFY2(failure.isEmpty(), qPrintable(QStringLiteral("the pointer arrived: ") + failure));
    connection.stop();
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
}

void UiMotionTest::viewerLaneHeadsKeepMuteAndSoloOnTheirBacking_data() {
    QTest::addColumn<bool>("wholeScreen");
    // Whether the opening's animations are done as the controls hide, and
    // only timers run, as they were on a busy machine.
    QTest::addColumn<bool>("openingDone");
    QTest::newRow("whole screen") << true << false;
    QTest::newRow("in the window") << false << false;
    QTest::newRow("whole screen, the opening done") << true << true;
    QTest::newRow("in the window, the opening done") << false << true;
}

// As a viewer's controls hide with the pointer resting on a lane, every lane
// head whose label stays, the one under the pointer among them, fades its
// Mute and Solo out on its whole plate first and only then takes its backing
// back to the label's chip, on the controls' one fade: at no step of the
// fade is M or S drawn past the backing's edge (on one level, the backing
// passed S while S was a third there, and S stood bare on the plot for some
// 80 ms), and each such head is at the same point of the fade as the
// others. Coming back, the backing grows first and M and S fade in on it.
// On the test's own animation time, step by step.
void UiMotionTest::viewerLaneHeadsKeepMuteAndSoloOnTheirBacking() {
    QFETCH(bool, wholeScreen);
    QFETCH(bool, openingDone);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    // The controls' fades as the app has them.
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *autoHide = window->findChild<QObject *>(QStringLiteral("spectrogramFullscreenControlsAutoHide"));
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QVERIFY(viewer && autoHide && spectrogram);
    // The controls stay up until the test hides them, on its own time: on
    // real time, they hid after their 5 s of it, however far the test was
    // by then (CI, #994).
    autoHide->setProperty("hideDelay", 600000);
    bridge->setProperty("viewerFullscreenMode", wholeScreen ? 1 : 0);
    bridge->setProperty("spectrogramViewMode", 1);
    bridge->setProperty("channelButtonsVisibility", 1);
    bridge->setProperty("currentTrackChannels", 2);
    playQueueRow(bridge, 0, QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(viewer->property("spectrogramViewerOpen").toBool());
    QQuickWindow *host = window;
    if (wholeScreen) {
        QTRY_VERIFY(spectrogram->window() != nullptr && spectrogram->window() != window);
        host = spectrogram->window();
        QVERIFY(QTest::qWaitForWindowExposed(host));
    } else {
        QObject *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QTRY_COMPARE(popup->property("opacity").toDouble(), 1.0);
    }
    QTRY_VERIFY(spectrogram->window() == host);
    QList<QQuickItem *> heads;
    QTRY_COMPARE((heads = itemsNamed(host->contentItem(), QStringLiteral("plotLaneHead"))).size(), 2);
    // The pointer resting on the second lane, away from every control.
    const QPoint onLane(host->width() / 2, host->height() * 3 / 4);
    QTest::mouseMove(host, onLane - QPoint(3, 0));
    QTest::mouseMove(host, onLane);
    QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);
    QTRY_VERIFY(heads[1]->property("laneHovered").toBool());

    // Every head, the first one's under the strip over the whole screen
    // too (its Mute and Solo stayed some 120 ms after the other lanes').
    struct Head {
        QQuickItem *head;
        QQuickItem *backing;
        QList<QQuickItem *> buttons;
    };
    QList<Head> staying;
    for (QQuickItem *head : heads) {
        Head each{head, itemNamed(head, QStringLiteral("plotLaneBackingFill")),
                  {itemNamed(head, QStringLiteral("plotLaneMuteButton")),
                   itemNamed(head, QStringLiteral("plotLaneSoloButton"))}};
        QVERIFY(each.backing != nullptr && each.buttons[0] != nullptr && each.buttons[1] != nullptr);
        staying.push_back(each);
    }
    QCOMPARE(staying.size(), 2);
    QVERIFY(staying.last().head == heads[1]);
    for (const Head &each : staying) {
        QTRY_COMPARE(each.head->property("plateProgress").toDouble(), 1.0);
    }

    // Where a step went wrong, or "".
    const auto apart = [&](const QString &when) -> QString {
        const double level = autoHide->property("level").toDouble();
        for (const Head &each : staying) {
            const QRectF backing = sceneRect(each.backing);
            for (QQuickItem *button : each.buttons) {
                QQuickItem *glyph = itemNamed(button, QStringLiteral("plotToolButtonGlyph"));
                const double shown = drawnOpacity(glyph);
                if (shown > 0.0 && sceneRect(button).right() > backing.right() + 1e-6) {
                    return QStringLiteral("%1, level %2: %3 at %4 past the backing's edge, %5 > %6")
                        .arg(when).arg(level).arg(button->objectName()).arg(shown)
                        .arg(sceneRect(button).right()).arg(backing.right());
                }
                // M and S on the fade's second half, whole on the plate.
                const double expected = std::clamp(2 * level - 1, 0.0, 1.0);
                if (std::abs(shown / std::max(1e-9, drawnOpacity(each.head)) - expected) > 1e-9) {
                    return QStringLiteral("%1, level %2: %3 at %4, not %5")
                        .arg(when).arg(level).arg(button->objectName()).arg(shown).arg(expected);
                }
            }
            // The backing on the fade's first half, the same in every head.
            const double progress = each.head->property("plateProgress").toDouble();
            if (std::abs(progress - std::min(1.0, 2 * level)) > 1e-9) {
                return QStringLiteral("%1, level %2: the plate at %3").arg(when).arg(level).arg(progress);
            }
        }
        return {};
    };
    QVERIFY2(apart(QStringLiteral("shown")).isEmpty(), qPrintable(apart(QStringLiteral("shown"))));

    if (openingDone) {
        // Qt stops the animation driver once only timers run.
        QTRY_VERIFY(!animationsDriven());
    }

    int fading = 0;
    double narrowest = 1.0;
    {
        SteppedAnimationDriver driver;
        // Hiding. The hide's timer, a QML Timer, runs on the stepped time:
        // steps of 1 ms until it fires, and no step once the fade is on.
        // Qt timed it on real time while only timers ran, and on a driver
        // that stopped with them, with the opening's animations already
        // done (on a busy machine), 100 steps took 0.5 ms of real time and
        // it never fired (#998).
        autoHide->setProperty("hideDelay", 1);
        QVERIFY(QTest::qWaitFor([&]() {
            if (autoHide->property("controlsVisible").toBool()) {
                static_cast<void>(driver.step(1));
            }
            return !autoHide->property("controlsVisible").toBool();
        }));
        for (int step = 0; step < 60 && autoHide->property("level").toDouble() > 0.0; ++step) {
            static_cast<void>(driver.step(10));
            const double level = autoHide->property("level").toDouble();
            if (level > 0.0 && level < 1.0) {
                ++fading;
            }
            narrowest = std::min(narrowest, staying.last().head->property("plateProgress").toDouble());
            const QString failure = apart(QStringLiteral("hiding, step %1").arg(step));
            QVERIFY2(failure.isEmpty(), qPrintable(failure));
        }
        QCOMPARE(autoHide->property("level").toDouble(), 0.0);
        QVERIFY2(fading >= 10, qPrintable(QString::number(fading)));
        // Back at the chip.
        QCOMPARE(narrowest, 0.0);
        for (const Head &each : staying) {
            QCOMPARE(sceneRect(each.backing).width(), each.head->property("labelWidth").toDouble());
        }

        // Coming back: the backing first, then M and S on it. A new delay
        // shows them, and keeps them.
        autoHide->setProperty("hideDelay", 600000);
        QVERIFY(autoHide->property("controlsVisible").toBool());
        fading = 0;
        for (int step = 0; step < 60 && autoHide->property("level").toDouble() < 1.0; ++step) {
            static_cast<void>(driver.step(10));
            const double level = autoHide->property("level").toDouble();
            if (level > 0.0 && level < 1.0) {
                ++fading;
            }
            const QString failure = apart(QStringLiteral("showing, step %1").arg(step));
            QVERIFY2(failure.isEmpty(), qPrintable(failure));
        }
        QCOMPARE(autoHide->property("level").toDouble(), 1.0);
        QVERIFY2(fading >= 3, qPrintable(QString::number(fading)));
    }
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
}

void UiMotionTest::viewerLaneHeadsTakeNoClickOnceFaded_data() {
    // 0 in the window, 1 over the whole screen, 2 there with the strip.
    QTest::addColumn<int>("where");
    QTest::addColumn<int>("channels");
    QTest::addColumn<int>("displayMode");
    for (const int where : {0, 1, 2}) {
        for (const int channels : {2, 6}) {
            for (const int displayMode : {0, 1}) {
                QTest::addRow("%s, %s, %s",
                              where == 0 ? "in the window" : where == 1 ? "whole screen" : "whole screen, strip",
                              channels == 2 ? "stereo" : "5.1", displayMode == 0 ? "rolling" : "centred")
                    << where << channels << displayMode;
            }
        }
    }
}

// As a viewer's controls hide, every lane head's Mute and Solo take no
// pointer once they have faded from sight, over the second half of the hide,
// while the backing goes back to the label's chip: a click there on the plot
// muted or soloed a lane the listener could not see (#1014). They take it
// again as soon as the controls come back, and a key, which brings them
// back, reaches them. On the test's own animation time, step by step.
void UiMotionTest::viewerLaneHeadsTakeNoClickOnceFaded() {
    QFETCH(int, where);
    QFETCH(int, channels);
    QFETCH(int, displayMode);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    // The controls' fades as the app has them.
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *autoHide = window->findChild<QObject *>(QStringLiteral("spectrogramFullscreenControlsAutoHide"));
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QVERIFY(viewer && autoHide && spectrogram);
    QObject *state = qvariant_cast<QObject *>(autoHide->property("state"));
    QVERIFY(state != nullptr);
    autoHide->setProperty("hideDelay", 600000);
    bridge->setProperty("viewerFullscreenMode", where == 0 ? 0 : 1);
    bridge->setProperty("showFullscreenTitleStrip", where == 2);
    bridge->setProperty("spectrogramViewMode", 1);
    bridge->setProperty("spectrogramDisplayMode", displayMode);
    bridge->setProperty("channelButtonsVisibility", 1);
    bridge->setProperty("currentTrackChannels", channels);
    playQueueRow(bridge, 0, QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, channels),
                                      Q_ARG(bool, true)));
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(viewer->property("spectrogramViewerOpen").toBool());
    QQuickWindow *host = window;
    if (where != 0) {
        QTRY_VERIFY(spectrogram->window() != nullptr && spectrogram->window() != window);
        host = spectrogram->window();
        QVERIFY(QTest::qWaitForWindowExposed(host));
    } else {
        QObject *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QTRY_COMPARE(popup->property("opacity").toDouble(), 1.0);
    }
    QTRY_VERIFY(spectrogram->window() == host);
    QList<QQuickItem *> heads;
    QTRY_COMPARE((heads = itemsNamed(host->contentItem(), QStringLiteral("plotLaneHead"))).size(), channels);

    struct Head {
        QQuickItem *head;
        QQuickItem *plate;
        QList<QQuickItem *> buttons;
    };
    QList<Head> all;
    for (QQuickItem *head : heads) {
        Head each{head, itemNamed(head, QStringLiteral("plotLaneButtons")),
                  {itemNamed(head, QStringLiteral("plotLaneMuteButton")),
                   itemNamed(head, QStringLiteral("plotLaneSoloButton"))}};
        QVERIFY(each.plate != nullptr && each.buttons[0] != nullptr && each.buttons[1] != nullptr);
        all.push_back(each);
    }

    // Where a step went wrong, or "": a button that shows takes the pointer,
    // and so does every one while the controls show (hidden at rest, a
    // short lane's stay Tab stops); one the hide has faded out takes none.
    const auto takesPointerOnlyShown = [&](const QString &when) -> QString {
        const double level = autoHide->property("level").toDouble();
        const bool shows = autoHide->property("controlsVisible").toBool();
        for (const Head &each : all) {
            if (!each.head->isVisible() || !each.plate->isVisible()) {
                continue;
            }
            const bool fadedOut = each.head->property("buttonsFadeLevel").toDouble() <= 0.0;
            for (QQuickItem *button : each.buttons) {
                const double drawn = drawnOpacity(itemNamed(button, QStringLiteral("plotToolButtonGlyph")));
                const bool takes = button->isEnabled();
                const bool wanted = drawn > 0.0 || shows;
                const bool unwanted = !shows && fadedOut;
                if ((wanted && !takes) || (unwanted && takes)) {
                    return QStringLiteral("%1, level %2: lane %3's %4 drawn at %5 %6 the pointer")
                        .arg(when).arg(level).arg(each.head->property("channelIndex").toInt())
                        .arg(button->objectName()).arg(drawn).arg(takes ? "takes" : "takes no");
                }
            }
        }
        return {};
    };

    // The first lane's and the last one's Mute and Solo, each with the
    // pointer resting on it as the controls hide.
    for (const int lane : {0, channels - 1}) {
        for (const int which : {0, 1}) {
            QQuickItem *button = all[lane].buttons[which];
            QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);
            const QPoint on = sceneRectOf(button).center().toPoint();
            QTest::mouseMove(host, on - QPoint(1, 0));
            QTest::mouseMove(host, on);
            QTRY_VERIFY(button->property("hovered").toBool());
            QTRY_VERIFY2(drawnOpacity(button) > 0.99, qPrintable(QString::number(drawnOpacity(button))));
            QVERIFY2(takesPointerOnlyShown(QStringLiteral("shown")).isEmpty(),
                     qPrintable(takesPointerOnlyShown(QStringLiteral("shown"))));

            // Hiding, to past the point where Mute and Solo are gone.
            SteppedAnimationDriver driver;
            state->setProperty("controlsVisible", false);
            QVERIFY(!autoHide->property("controlsVisible").toBool());
            for (int step = 0; step < 60 && autoHide->property("level").toDouble() > 0.25; ++step) {
                static_cast<void>(driver.step(8));
                const QString failure = takesPointerOnlyShown(QStringLiteral("hiding, step %1").arg(step));
                QVERIFY2(failure.isEmpty(), qPrintable(failure));
            }
            const double level = autoHide->property("level").toDouble();
            QVERIFY2(level > 0.0 && level <= 0.25, qPrintable(QString::number(level)));
            QCOMPARE(drawnOpacity(itemNamed(button, QStringLiteral("plotToolButtonGlyph"))), 0.0);
            // The backing still shows, on its way back to the chip.
            QVERIFY(all[lane].head->property("plateProgress").toDouble() > 0.0);

            // A click there takes nothing of the gone button.
            QSignalSpy pressed(button, SIGNAL(pressed()));
            QSignalSpy clicked(button, SIGNAL(clicked()));
            QTest::mouseClick(host, Qt::LeftButton, Qt::NoModifier, on);
            QCOMPARE(pressed.count(), 0);
            QCOMPARE(clicked.count(), 0);

            // Hidden whole, and back: the buttons take the pointer at once.
            state->setProperty("controlsVisible", false);
            for (int step = 0; step < 60 && autoHide->property("level").toDouble() > 0.0; ++step) {
                static_cast<void>(driver.step(8));
                const QString failure = takesPointerOnlyShown(QStringLiteral("hidden, step %1").arg(step));
                QVERIFY2(failure.isEmpty(), qPrintable(failure));
            }
            QCOMPARE(autoHide->property("level").toDouble(), 0.0);
            QVERIFY(!button->isVisible() || !button->isEnabled());
            state->setProperty("controlsVisible", true);
            QVERIFY2(button->isVisible() && button->isEnabled(), qPrintable(QString::number(lane)));
            for (int step = 0; step < 60 && autoHide->property("level").toDouble() < 1.0; ++step) {
                static_cast<void>(driver.step(8));
                const QString failure = takesPointerOnlyShown(QStringLiteral("showing, step %1").arg(step));
                QVERIFY2(failure.isEmpty(), qPrintable(failure));
            }
        }
    }

    // A key brings the controls back over the second half of the hide, so
    // Tab reaches Mute and Solo, which take it again at once.
    QTest::mouseMove(host, QPoint(host->width() / 2, host->height() * 3 / 4));
    QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);
    {
        SteppedAnimationDriver driver;
        state->setProperty("controlsVisible", false);
        for (int step = 0; step < 60 && autoHide->property("level").toDouble() > 0.25; ++step) {
            static_cast<void>(driver.step(8));
        }
        for (const Head &each : all) {
            for (QQuickItem *button : each.buttons) {
                QVERIFY2(!button->isEnabled() || !button->isVisible(), qPrintable(button->objectName()));
            }
        }
        QTest::keyClick(host, Qt::Key_Tab);
        QVERIFY(autoHide->property("controlsVisible").toBool());
        QVERIFY2(takesPointerOnlyShown(QStringLiteral("woken")).isEmpty(),
                 qPrintable(takesPointerOnlyShown(QStringLiteral("woken"))));
        QQuickItem *focused = host->activeFocusItem();
        QVERIFY(focused != nullptr && focused->isVisible() && focused->isEnabled());
        // On to a lane's Mute or Solo, which shows, takes the pointer, and
        // holds the controls while it has the keyboard's focus.
        const auto onLaneButton = [&]() {
            for (const Head &each : all) {
                if (each.buttons.contains(host->activeFocusItem())) {
                    return true;
                }
            }
            return false;
        };
        for (int press = 0; press < 30 && !onLaneButton(); ++press) {
            QTest::keyClick(host, Qt::Key_Tab);
        }
        QVERIFY(onLaneButton());
        focused = host->activeFocusItem();
        QCOMPARE(focused->property("focusReason").toInt(), int(Qt::TabFocusReason));
        QVERIFY(autoHide->property("held").toBool());
        for (int step = 0; step < 60 && autoHide->property("level").toDouble() < 1.0; ++step) {
            static_cast<void>(driver.step(8));
        }
        QCOMPARE(autoHide->property("level").toDouble(), 1.0);
        QVERIFY(focused->isEnabled());
        QVERIFY2(drawnOpacity(itemNamed(focused, QStringLiteral("plotToolButtonGlyph"))) > 0.99,
                 qPrintable(focused->objectName()));
        state->setProperty("controlsVisible", false);
        QVERIFY(autoHide->property("controlsVisible").toBool());
        static_cast<void>(driver.step(100));
        QCOMPARE(autoHide->property("level").toDouble(), 1.0);
        QVERIFY(focused->isEnabled() && focused->hasActiveFocus());
    }

    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
}

// The viewer in the window opens over the pane's last frame (not a blank pane
// for some 46 ms, as the visualization leaves it at once and the viewer fades
// in over the empty pane). In every frame from the open, the visualization is
// either still in the pane or the pane has kept its last frame; under the
// open viewer, the pane shows what it showed before. Closed, the
// visualization is back and the kept frame goes. The pane makes
// the frame only while it keeps one.
void UiMotionTest::windowedViewerOpensOverThePanesLastFrame() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QQuickItem *pane = named(window, "spectrogramPane");
    QQuickItem *surface = named(window, "visualizationSurface");
    const auto lastFrame = [window]() { return named(window, "spectrogramPaneLastFrame"); };
    QObject *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
    QVERIFY(bridge && viewer && pane && surface && popup);
    bridge->setProperty("viewerFullscreenMode", 0);
    // Before any audio, the pane shows its mode switch on its floor.
    QQuickItem *modeSwitch = itemNamed(surface, QStringLiteral("visualizationModeSwitch"));
    QVERIFY(modeSwitch != nullptr);
    QTRY_COMPARE(modeSwitch->opacity(), 1.0);
    QVERIFY(pane->isAncestorOf(surface));
    QVERIFY(lastFrame() == nullptr);

    // The window's layout settles first: the pane keeps its place for a
    // while.
    const auto paneSceneRect = [pane]() { return pane->mapRectToScene(QRectF(0, 0, pane->width(), pane->height())); };
    QRectF settled = paneSceneRect();
    QElapsedTimer still;
    still.start();
    QVERIFY(QTest::qWaitFor([&]() {
        if (paneSceneRect() != settled) {
            settled = paneSceneRect();
            still.restart();
        }
        return still.elapsed() >= 300;
    }, 5000));
    const QRectF paneRect = pane->mapRectToScene(QRectF(0, 0, pane->width(), pane->height()));
    const auto paneImage = [&]() {
        const QImage image = window->grabWindow();
        const double scale = double(image.width()) / window->width();
        return image.copy(QRectF(paneRect.topLeft() * scale, paneRect.size() * scale).toAlignedRect())
            .convertToFormat(QImage::Format_RGB32);
    };
    const QImage before = paneImage();
    QVERIFY(!before.isNull());
    const QColor floor = pane->property("color").value<QColor>();
    // The pane shows something besides its floor, which a blank pane would
    // not.
    int drawn = 0;
    for (int y = 0; y < before.height(); ++y) {
        for (int x = 0; x < before.width(); ++x) {
            const QColor at = before.pixelColor(x, y);
            drawn += std::abs(at.red() - floor.red()) + std::abs(at.green() - floor.green())
                    + std::abs(at.blue() - floor.blue()) > 24;
        }
    }
    QVERIFY2(drawn > 100, qPrintable(QString::number(drawn)));

    QString failure;
    int frames = 0;
    FrameSampler connection(window, [&]() {
        ++frames;
        if (failure.isEmpty() && !pane->isAncestorOf(surface)
            && !(lastFrame() != nullptr && lastFrame()->isVisible() && pane->property("lastFrameKept").toBool())) {
            failure = QStringLiteral("frame %1: the visualization gone from the pane, its frame not kept").arg(frames);
        }
    });
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    // The pane keeps the frame first; the visualization goes after.
    QVERIFY(pane->isAncestorOf(surface));
    QTRY_VERIFY(!pane->isAncestorOf(surface));
    QVERIFY(pane->property("lastFrameKept").toBool());
    QTRY_VERIFY(popup->property("opened").toBool());
    connection.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(frames > 0);

    // Under the viewer, the pane shows what it showed before.
    QCOMPARE(paneSceneRect(), paneRect);
    popup->setProperty("opacity", 0.0);
    const QImage under = paneImage();
    popup->setProperty("opacity", 1.0);
    QCOMPARE(under.size(), before.size());
    int differing = 0;
    for (int y = 0; y < under.height(); ++y) {
        for (int x = 0; x < under.width(); ++x) {
            const QColor a = under.pixelColor(x, y);
            const QColor b = before.pixelColor(x, y);
            differing += std::abs(a.red() - b.red()) > 3 || std::abs(a.green() - b.green()) > 3
                         || std::abs(a.blue() - b.blue()) > 3;
        }
    }
    QVERIFY2(differing <= under.width() * under.height() / 1000,
             qPrintable(QStringLiteral("%1 of %2 pixels differ").arg(differing).arg(under.width() * under.height())));

    // Closed: the pane's kept frame goes, and the visualization is back
    // once the closing viewer keeps a frame of its own.
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
    QVERIFY(lastFrame() == nullptr);
    QTRY_VERIFY(pane->isAncestorOf(surface));
    QVERIFY(!pane->property("lastFrameKept").toBool());
    QVERIFY(!pane->property("holdsVisualization").toBool());

    // Opened again, it keeps a frame again.
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(!pane->isAncestorOf(surface));
    QVERIFY(lastFrame() != nullptr && lastFrame()->isVisible());
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
}

// The viewer in the window shows the spectrogram only once it is drawn at
// the viewer's size. Its canvas is rasterized for a new size on a worker,
// and until then the pane's canvas, smaller, stays on screen: the viewer's
// first visible frame showed it (up to 5 % darker than the next). In every
// frame from the open, while any of the viewer's content shows, every
// lane's frame drew its canvas at its size (SpectrogramItem's
// canvasCurrent), which the move into the viewer made untrue at first; the
// viewer comes in once it is, on its usual fade.
void UiMotionTest::windowedViewerRevealsTheSpectrogramAtItsSize() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    auto *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
    QVERIFY(bridge && viewer && spectrogram && popup);
    bridge->setProperty("viewerFullscreenMode", 0);
    bridge->setProperty("durationSeconds", 60.0);
    bridge->setProperty("currentTrackChannels", 2);
    bridge->setProperty("waveformCoverageSeconds", 60.0);
    bridge->setProperty("waveformComplete", true);
    playQueueRow(bridge, 0);
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QList<QQuickItem *> lanes;
    QTRY_COMPARE((lanes = itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))).size(), 2);
    feedFirstColumns(lanes, '\x80');
    QList<SpectrogramItem *> items;
    for (QQuickItem *lane : lanes) {
        items.push_back(qobject_cast<SpectrogramItem *>(lane));
        QVERIFY(items.last() != nullptr);
    }
    const auto allCurrent = [&]() {
        return std::all_of(items.cbegin(), items.cend(), [](SpectrogramItem *item) { return item->canvasCurrent(); });
    };
    QTRY_VERIFY(!spectrogram->property("awaitingData").toBool());
    // The first lane shows its columns: its canvas is the one to go stale.
    QTRY_VERIFY(items.first()->columnsShown());
    QTRY_VERIFY(allCurrent());
    const QSizeF paneSize = items.first()->size();

    QString failure;
    bool sawStale = false;
    int frames = 0;
    FrameSampler connection(window, [&]() {
        ++frames;
        sawStale = sawStale || !allCurrent();
        const bool shows = popup->property("visible").toBool() && popup->property("opacity").toReal() > 0.0;
        if (failure.isEmpty() && shows && !allCurrent()) {
            failure = QStringLiteral("frame %1: the viewer at %2 over a canvas of another size")
                          .arg(frames).arg(popup->property("opacity").toReal());
        }
    });
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QTRY_COMPARE(popup->property("opacity").toReal(), 1.0);
    connection.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    // The lanes did take the viewer's size, and their canvas was the pane's
    // for a while.
    QVERIFY(items.first()->size() != paneSize);
    QVERIFY(sawStale);
    QVERIFY(allCurrent());

    // Opened again, the same.
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!popup->property("visible").toBool());
    QTRY_VERIFY(allCurrent());
    failure.clear();
    sawStale = false;
    FrameSampler again(window, [&]() {
        ++frames;
        sawStale = sawStale || !allCurrent();
        if (failure.isEmpty() && popup->property("visible").toBool() && popup->property("opacity").toReal() > 0.0
            && !allCurrent()) {
            failure = QStringLiteral("reopened, frame %1: the viewer's content over a canvas of another size")
                          .arg(frames);
        }
    });
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_COMPARE(popup->property("opacity").toReal(), 1.0);
    again.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(sawStale);

    // Opened again as it fades out, still shown: it comes back whole.
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(popup->property("opacity").toDouble() < 1.0);
    QVERIFY(popup->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_COMPARE(popup->property("opacity").toDouble(), 1.0);
    QVERIFY(popup->property("visible").toBool());
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
    QTRY_VERIFY(!popup->property("visible").toBool());

    // Closed as it fades in, the fade gives way to the exit at once.
    QObject *reveal = window->findChild<QObject *>(QStringLiteral("spectrogramViewerReveal"));
    QVERIFY(reveal != nullptr);
    QTRY_VERIFY(allCurrent());
    // A fade long enough to be caught running.
    const int shortDuration = units->shortDuration();
    units->setShortDuration(2000);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(reveal->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QVERIFY(!reveal->property("running").toBool());
    QTRY_VERIFY(!popup->property("visible").toBool());
    units->setShortDuration(shortDuration);
    QTRY_VERIFY(allCurrent());

    // Opened as the waveform comes in over the spectrogram, which shows
    // through it until it has: the viewer waits for the spectrogram's
    // canvas as well. Here the waveform waits for its overview, at 0 over
    // the whole spectrogram, whose canvas the viewer's size makes stale.
    QQuickItem *surface = named(window, "visualizationSurface");
    QQuickItem *waveform = named(window, "mainWaveformSurface");
    QVERIFY(surface && waveform);
    bridge->setProperty("waveformCoverageSeconds", 0.0);
    bridge->setProperty("waveformComplete", false);
    QTRY_VERIFY(waveform->property("awaitingData").toBool());
    viewer->setProperty("visualizationMode", 1);
    QVERIFY(surface->property("modeSwitching").toBool());
    QCOMPARE(waveform->opacity(), 0.0);
    QTRY_VERIFY(allCurrent());
    QVERIFY(surface->property("plotCurrent").toBool());
    QSignalSpy plotCurrentChanges(surface, SIGNAL(plotCurrentChanged()));
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_COMPARE(popup->property("opacity").toReal(), 1.0);
    QVERIFY(surface->property("modeSwitching").toBool());
    QVERIFY(allCurrent());
    QVERIFY(surface->property("plotCurrent").toBool());
    QVERIFY2(plotCurrentChanges.size() >= 2, "the plot was never stale for the viewer");
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());

    // Closed with Escape before it is due, no fade starts through the
    // style's exit, though the canvas is drawn at its size meanwhile and
    // the visualization stays in the viewer until it has closed.
    const int longDuration = units->longDuration();
    units->setLongDuration(1000);
    bool revealedClosing = false;
    bool closedStale = false;
    FrameSampler closing(window, [&]() {
        revealedClosing = revealedClosing || reveal->property("running").toBool()
            || (closedStale && popup->property("revealDue").toBool());
    });
    const QMetaObject::Connection closeOnStale =
        connect(items.first(), &SpectrogramItem::canvasCurrentChanged, popup, [&]() {
            if (!closedStale && !items.first()->canvasCurrent() && popup->property("visible").toBool()) {
                closedStale = QMetaObject::invokeMethod(popup, "close");
            }
        });
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(closedStale);
    disconnect(closeOnStale);
    QTRY_VERIFY(allCurrent());
    QVERIFY(popup->property("visible").toBool());
    QTRY_VERIFY(!popup->property("visible").toBool());
    closing.stop();
    QVERIFY(!revealedClosing);
    QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
    units->setLongDuration(longDuration);
}

// The viewer takes the visualization whole into its window, whichever
// window it opened in before and when the setting changes while it is open
// (a frame the pane kept, a ShaderEffectSource of the visualization, would
// keep it in the main window's scene when the whole-screen window takes it,
// and the two windows' render threads, drawing its nodes at once, crash the
// app. The setting comes from the backend after it is set, so a viewer opened
// just after it is set opens in the window first). Wherever the viewer shows
// the visualization, every item of it is in that window; the pane keeps no
// frame of it, and has no frame, unless it is in the main window.
void UiMotionTest::viewerTakesTheVisualizationWholeIntoEitherWindow_data() {
    QTest::addColumn<bool>("wholeScreenFirst");
    QTest::addColumn<bool>("whileOpen");
    QTest::newRow("window, then whole screen") << false << false;
    QTest::newRow("whole screen, then window") << true << false;
    QTest::newRow("window, whole screen while open") << false << true;
    QTest::newRow("whole screen, window while open") << true << true;
}

void UiMotionTest::viewerTakesTheVisualizationWholeIntoEitherWindow() {
    QFETCH(bool, wholeScreenFirst);
    QFETCH(bool, whileOpen);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QQuickItem *pane = named(window, "spectrogramPane");
    QQuickItem *surface = named(window, "visualizationSurface");
    QObject *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QVERIFY(bridge && viewer && pane && surface && popup && spectrogram);
    // A track the spectrogram shows the columns of.
    bridge->setProperty("durationSeconds", 60.0);
    bridge->setProperty("currentTrackChannels", 2);
    bridge->setProperty("waveformCoverageSeconds", 60.0);
    bridge->setProperty("waveformComplete", true);
    playQueueRow(bridge, 0);
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QList<QQuickItem *> lanes;
    QTRY_COMPARE((lanes = itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))).size(), 2);
    feedFirstColumns(lanes, '\x80');
    QTRY_VERIFY(!spectrogram->property("awaitingData").toBool());

    // Whether the visualization is whole in `host`: every item of it there,
    // and, in another window, no frame of the pane's.
    const auto whole = [&](QQuickWindow *host) -> QString {
        QString failure;
        const std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
            if (failure.isEmpty() && item->window() != host) {
                failure = QStringLiteral("%1 (%2) in another window")
                              .arg(item->objectName(), QString::fromLatin1(item->metaObject()->className()));
            }
            for (QQuickItem *child : item->childItems()) {
                visit(child);
            }
        };
        visit(surface);
        if (failure.isEmpty() && host != window
            && (pane->property("holdsVisualization").toBool()
                || named(window, "spectrogramPaneLastFrame") != nullptr)) {
            failure = QStringLiteral("the pane keeps a frame of it");
        }
        return failure;
    };
    // The visualization is in the viewer, whole, for a few frames.
    const auto shownWhole = [&](bool wholeScreen, const QString &where) -> QString {
        if (!QTest::qWaitFor([&]() { return !pane->isAncestorOf(surface); })) {
            return where + QStringLiteral(": still in the pane");
        }
        QQuickWindow *host = window;
        if (wholeScreen) {
            if (!QTest::qWaitFor([&]() {
                    return surface->parentItem() != nullptr && surface->parentItem()->window() != nullptr
                           && surface->parentItem()->window() != window;
                })) {
                return where + QStringLiteral(": not in the whole-screen window");
            }
            host = surface->parentItem()->window();
            if (!QTest::qWaitForWindowExposed(host)) {
                return where + QStringLiteral(": the whole-screen window not shown");
            }
        } else if (!QTest::qWaitFor([&]() { return popup->property("opened").toBool(); })) {
            return where + QStringLiteral(": the viewer not open");
        }
        for (int frame = 0; frame < 3; ++frame) {
            QSignalSpy swapped(host, &QQuickWindow::frameSwapped);
            host->update();
            if (!swapped.wait(2000)) {
                return where + QStringLiteral(": no frame");
            }
        }
        const QString apart = whole(host);
        return apart.isEmpty() ? QString() : where + QStringLiteral(": ") + apart;
    };

    for (int round = 0; round < 2; ++round) {
        for (const bool wholeScreen : {wholeScreenFirst, !wholeScreenFirst}) {
            const QString where = QStringLiteral("round %1, %2").arg(round).arg(
                wholeScreen ? QStringLiteral("whole screen") : QStringLiteral("window"));
            bridge->setProperty("viewerFullscreenMode", (whileOpen ? !wholeScreen : wholeScreen) ? 1 : 0);
            QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
            QTRY_VERIFY(viewer->property("spectrogramViewerOpen").toBool());
            if (whileOpen) {
                // Open in the other mode, the setting then changes: once
                // the viewer shows, and then at once, while the pane may
                // still be keeping its frame.
                if (round == 0) {
                    const QString before = shownWhole(!wholeScreen, where + QStringLiteral(", before the change"));
                    QVERIFY2(before.isEmpty(), qPrintable(before));
                }
                bridge->setProperty("viewerFullscreenMode", wholeScreen ? 1 : 0);
            }
            const QString shown = shownWhole(wholeScreen, where);
            QVERIFY2(shown.isEmpty(), qPrintable(shown));

            QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
            QTRY_VERIFY(!viewer->property("spectrogramViewerOpen").toBool());
            QTRY_VERIFY2(pane->isAncestorOf(surface), qPrintable(where));
            QSignalSpy swapped(window, &QQuickWindow::frameSwapped);
            window->update();
            QVERIFY2(swapped.wait(2000), qPrintable(where));
            const QString back = whole(window);
            QVERIFY2(back.isEmpty(), qPrintable(where + QStringLiteral(", closed: ") + back));
            QVERIFY2(named(window, "spectrogramPaneLastFrame") == nullptr, qPrintable(where));
            QVERIFY(!pane->property("holdsVisualization").toBool());
        }
    }
}


namespace {

// The item a Popup draws itself and its content in.
QQuickItem *popupItemOf(QObject *popup) {
    auto *content = qvariant_cast<QQuickItem *>(popup->property("contentItem"));
    return content != nullptr ? content->parentItem() : nullptr;
}

} // namespace

void UiMotionTest::albumArtViewerFadesWithItsArt_data() {
    QTest::addColumn<bool>("opening");
    QTest::newRow("opening") << true;
    QTest::newRow("closing") << false;
}

// The album art viewer in the window fades in and out with its art and its
// details (were the art to go at once as it closes, the viewer's black floor
// would fade out alone, a blink of some 100 ms). In every frame the viewer
// draws, the art and the details are drawn at the viewer's own opacity, the
// art loaded: none of them shows before the viewer or goes before it.
void UiMotionTest::albumArtViewerFadesWithItsArt() {
    QFETCH(bool, opening);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    // Long enough for frames along the fade.
    units->setLongDuration(400);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *popup = window->findChild<QObject *>(QStringLiteral("albumArtViewerPopup"));
    QQuickItem *surface = named(window, "albumArtSurface");
    QQuickItem *preload = named(window, "albumArtViewerPreloadImage");
    QVERIFY(bridge && viewer && popup && surface && preload);
    QQuickItem *mainHost = surface->parentItem();
    QQuickItem *image = itemNamed(surface, QStringLiteral("albumArtImage"));
    QQuickItem *column = itemNamed(surface, QStringLiteral("albumArtInfoColumn"));
    QQuickItem *title = itemNamed(surface, QStringLiteral("albumArtInfoTitle"));
    QVERIFY(mainHost && image && column && title);
    bridge->setProperty("viewerFullscreenMode", 0);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    // The window holds the cover decoded as the viewer shows it.
    QTRY_COMPARE(preload->property("status").toInt(), 1);
    QVERIFY(!surface->isVisible());

    QQuickItem *popupItem = popupItemOf(popup);
    QVERIFY(popupItem != nullptr);
    QString failure;
    int frames = 0;
    int fadingFrames = 0;
    // What is not drawn at the viewer's opacity, or "".
    const auto apart = [&](bool details) -> QString {
        if (popupItem == nullptr || !popupItem->isVisible()) {
            return {};
        }
        const double shown = drawnOpacity(popupItem);
        if (!popupItem->isAncestorOf(surface)) {
            return QStringLiteral("the art out of the viewer, at %1").arg(shown);
        }
        if (shown > 0.0 && image->property("status").toInt() != 1) {
            return QStringLiteral("the art not loaded, the viewer at %1").arg(shown);
        }
        QList<QPair<QString, QQuickItem *>> drawn{{QStringLiteral("the art"), image}};
        if (details) {
            drawn.append({QStringLiteral("the details"), column});
            drawn.append({QStringLiteral("the file's name"), title});
        }
        for (const auto &[what, item] : drawn) {
            const double opacity = drawnOpacity(item);
            if (std::abs(opacity - shown) > 1e-9) {
                return QStringLiteral("%1 at %2, the viewer at %3").arg(what).arg(opacity).arg(shown);
            }
        }
        return {};
    };

    const auto sampleFade = [&](bool details) {
        // `details` by value: the sampler outlives this call.
        return FrameSampler(window, [&, details]() {
            ++frames;
            if (popupItem != nullptr && popupItem->isVisible()) {
                const double shown = drawnOpacity(popupItem);
                fadingFrames += shown > 0.0 && shown < 1.0;
            }
            if (failure.isEmpty()) {
                failure = apart(details);
            }
        });
    };

    if (opening) {
        FrameSampler connection = sampleFade(false);
        // Every step of the fade, on the test's time: it opens over 90 ms
        // that ease out, which leave it between 0.2 and 0.8 for some 30 ms,
        // and a poll on real time steps over that on a slow machine. Each
        // step is drawn, as the window would draw it.
        int halfway = 0;
        {
            SteppedAnimationDriver driver;
            QSignalSpy swapped(window, &QQuickWindow::frameSwapped);
            QVERIFY(QMetaObject::invokeMethod(viewer, "openAlbumArtViewer"));
            for (int ms = 0; !(popup->property("opened").toBool() && drawnOpacity(popupItem) == 1.0); ms += 16) {
                QVERIFY2(ms < 2000, qPrintable(QString::number(drawnOpacity(popupItem))));
                static_cast<void>(driver.step(16));
                window->update();
                QVERIFY(swapped.wait(2000));
                QVERIFY2(apart(false).isEmpty(), qPrintable(apart(false)));
                // Halfway, the art is there, at the viewer's opacity.
                const double shown = drawnOpacity(popupItem);
                halfway += shown > 0.2 && shown < 0.8 && drawnOpacity(image) > 0.2;
            }
        }
        connection.stop();
        QVERIFY2(failure.isEmpty(), qPrintable(failure));
        QVERIFY(halfway > 0);
        QVERIFY2(fadingFrames >= 3, qPrintable(QString::number(fadingFrames)));
        units->setLongDuration(0);
        QVERIFY(QMetaObject::invokeMethod(viewer, "closeAlbumArtViewer"));
        QTRY_VERIFY(!popup->property("visible").toBool());
        return;
    }

    units->setLongDuration(0);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openAlbumArtViewer"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QVERIFY(popupItem->isAncestorOf(surface));
    QVERIFY(QMetaObject::invokeMethod(viewer, "toggleAlbumArtInfoVisible", Q_ARG(QVariant, QVariant())));
    // The details at rest: the column in, and its text faded in after it.
    QTRY_VERIFY(column->isVisible());
    QTRY_COMPARE(surface->property("infoTextLevel").toDouble(), 1.0);
    QTRY_COMPARE(image->property("status").toInt(), 1);
    QCOMPARE(drawnOpacity(popupItem), 1.0);
    units->setLongDuration(400);

    FrameSampler connection = sampleFade(true);
    // Every step of the close, on the test's time, as when opening: its
    // 90 ms fade is between 0.2 and 0.8 for some 25 ms.
    int halfway = 0;
    {
        SteppedAnimationDriver driver;
        QSignalSpy swapped(window, &QQuickWindow::frameSwapped);
        QVERIFY(QMetaObject::invokeMethod(viewer, "closeAlbumArtViewer"));
        QVERIFY(!viewer->property("albumArtViewerOpen").toBool());
        // At once, the art is still in the viewer, which goes on showing.
        QVERIFY2(apart(true).isEmpty(), qPrintable(apart(true)));
        for (int ms = 0; popupItem->isVisible(); ms += 16) {
            QVERIFY2(ms < 2000, qPrintable(QString::number(drawnOpacity(popupItem))));
            static_cast<void>(driver.step(16));
            window->update();
            QVERIFY(swapped.wait(2000));
            QVERIFY2(apart(true).isEmpty(), qPrintable(apart(true)));
            // Halfway, the art and the details are there, at the viewer's opacity.
            const double shown = drawnOpacity(popupItem);
            halfway += shown > 0.2 && shown < 0.8 && drawnOpacity(image) > 0.2 && drawnOpacity(column) > 0.2;
        }
    }
    // Faded out, the art leaves the viewer.
    connection.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY(halfway > 0);
    QVERIFY2(fadingFrames >= 3, qPrintable(QString::number(fadingFrames)));
    QTRY_VERIFY(surface->parentItem() == mainHost);
    QVERIFY(!surface->isVisible());
    QVERIFY(frames > 0);
}

namespace {

// What the album art viewer draws of its art and its details in a frame.
struct ArtFrame {
    QRectF art;
    QRectF column;
    double seamLeft = 0;
    bool columnShown = false;
};

// The art as the viewer paints it, in the window.
QRectF paintedArtOf(QQuickItem *image) {
    const QSizeF painted(image->property("paintedWidth").toReal(), image->property("paintedHeight").toReal());
    const QPointF origin((image->width() - painted.width()) / 2, (image->height() - painted.height()) / 2);
    return QRectF(image->mapToScene(origin), image->mapToScene(origin + QPointF(painted.width(), painted.height())));
}

bool nearly(const QRectF &a, const QRectF &b) {
    return std::abs(a.left() - b.left()) < 0.01 && std::abs(a.top() - b.top()) < 0.01
           && std::abs(a.right() - b.right()) < 0.01 && std::abs(a.bottom() - b.bottom()) < 0.01;
}

// Whether `frames`, drawn from the resting `from` to the resting `to`, move
// the art and the details one way, a step at a time, the art always whole
// left of the details' seam and centred there: "" or what is wrong.
QString glideFault(const QList<ArtFrame> &frames, const ArtFrame &from, const ArtFrame &to, double viewRight) {
    const double artTravel = to.art.center().x() - from.art.center().x();
    const double widthTravel = to.art.width() - from.art.width();
    if (std::abs(artTravel) < 40) {
        return QStringLiteral("the art travels only %1 px").arg(artTravel);
    }
    int between = 0;
    double lastCentre = from.art.center().x();
    double lastWidth = from.art.width();
    double lastColumn = from.columnShown ? from.column.left() : viewRight + 1;
    for (qsizetype index = 0; index < frames.size(); ++index) {
        const ArtFrame &frame = frames.at(index);
        const QString at = QStringLiteral("frame %1: art %2, column %3: ")
                               .arg(index)
                               .arg(describeRect(frame.art), describeRect(frame.column));
        const double centre = frame.art.center().x();
        const double column = frame.columnShown ? frame.column.left() : viewRight + 1;
        // One way only.
        if ((centre - lastCentre) * artTravel < -0.01 || (frame.art.width() - lastWidth) * widthTravel < -0.01
            || (column - lastColumn) * artTravel < -0.01) {
            return at + QStringLiteral("moves back");
        }
        // A step at a time: no frame covers most of the way at once.
        if (std::abs(centre - lastCentre) > std::abs(artTravel) * 0.6) {
            return at + QStringLiteral("cuts %1 px of %2 at once").arg(centre - lastCentre).arg(artTravel);
        }
        if (frame.columnShown) {
            // The details whole and where they rest, from the top to the
            // bottom, the seam on their left: they fade in and out there,
            // over the art as it glides (they slid in empty over the view's
            // edge, their rows coming only as the art settled).
            const QRectF &resting = to.columnShown ? to.column : from.column;
            if (!nearly(frame.column, resting) || std::abs(frame.seamLeft - (frame.column.left() - 1)) > 0.01) {
                return at + QStringLiteral("the details are not whole where they rest");
            }
        }
        if (!nearly(frame.art, from.art) && !nearly(frame.art, to.art)) {
            ++between;
        }
        lastCentre = centre;
        lastWidth = frame.art.width();
        lastColumn = column;
    }
    if (between < 3) {
        return QStringLiteral("only %1 frames between the resting views").arg(between);
    }
    if (!nearly(frames.constLast().art, to.art)) {
        return QStringLiteral("ends at %1, not %2").arg(describeRect(frames.constLast().art), describeRect(to.art));
    }
    return {};
}

bool sendWheelAt(QQuickWindow *window, QPointF scenePosition, QPoint angleDelta) {
    QWheelEvent event(scenePosition, window->mapToGlobal(scenePosition), QPoint(), angleDelta, Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QSpontaneKeyEvent::setSpontaneous(&event);
    QCoreApplication::sendEvent(window, &event);
    return event.isAccepted();
}

} // namespace

// Showing the album art's details eases the art aside, and hiding them eases
// it back, rather than jumping some 170 px in one frame as they toggle: the
// space they take grows from nothing to their width with their seam, and
// the art fits and centres in what they leave, frame by frame, while the
// details fade in and out where they rest, whole, over it. The art moves one
// way only, never most of the way at once, and comes to rest where it rests
// with animations off, left of the seam; resizing the view and zooming are
// not eased.
void UiMotionTest::albumArtGlidesAsideForItsDetails() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *popup = window->findChild<QObject *>(QStringLiteral("albumArtViewerPopup"));
    QQuickItem *surface = named(window, "albumArtSurface");
    QVERIFY(bridge && viewer && popup && surface);
    QQuickItem *image = itemNamed(surface, QStringLiteral("albumArtImage"));
    QQuickItem *column = itemNamed(surface, QStringLiteral("albumArtInfoColumn"));
    QQuickItem *seam = itemNamed(surface, QStringLiteral("albumArtInfoSeam"));
    QQuickItem *viewport = itemNamed(surface, QStringLiteral("albumArtViewport"));
    QVERIFY(image && column && seam && viewport);
    bridge->setProperty("viewerFullscreenMode", 0);
    // Wide, so the details narrow the art as well as moving it.
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.landscape);
    units->setLongDuration(0);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openAlbumArtViewer"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QTRY_COMPARE(image->property("status").toInt(), 1);
    const QRectF viewRect = sceneRectOf(viewport);

    const auto frameNow = [&]() {
        return ArtFrame{paintedArtOf(image), sceneRectOf(column), sceneRectOf(seam).left(),
                        column->isVisible() && seam->isVisible()};
    };
    const auto toggle = [&]() {
        return QMetaObject::invokeMethod(viewer, "toggleAlbumArtInfoVisible", Q_ARG(QVariant, QVariant()));
    };

    // The resting views with animations off: the details shown at once.
    units->setShortDuration(0);
    const ArtFrame hidden = frameNow();
    QVERIFY(!hidden.columnShown);
    QVERIFY(std::abs(hidden.art.center().x() - viewRect.center().x()) < 0.5);
    QVERIFY(toggle());
    QVERIFY(viewer->property("albumArtInfoVisible").toBool());
    QVERIFY(column->isVisible());
    QCOMPARE(sceneRectOf(column).right(), viewRect.right());
    QTRY_VERIFY(std::abs(paintedArtOf(image).center().x() - (viewRect.left() + sceneRectOf(seam).left()) / 2)
                < 0.5);
    const ArtFrame shown = frameNow();
    QVERIFY(shown.columnShown);
    QVERIFY(shown.art.right() <= shown.seamLeft + 0.5);
    QVERIFY(toggle());
    QVERIFY(!column->isVisible());
    QTRY_VERIFY(nearly(paintedArtOf(image), hidden.art));

    // Eased, slowly enough for frames along the way.
    units->setShortDuration(500);
    QList<ArtFrame> frames;
    FrameSampler showing(window, [&]() { frames.append(frameNow()); });
    QVERIFY(toggle());
    // At once, nothing has moved.
    QVERIFY(nearly(paintedArtOf(image), hidden.art));
    QTRY_VERIFY(nearly(paintedArtOf(image), shown.art) && nearly(sceneRectOf(column), shown.column));
    window->update();
    QSignalSpy swapped(window, &QQuickWindow::frameSwapped);
    QVERIFY(swapped.wait(2000));
    showing.stop();
    QString fault = glideFault(frames, hidden, shown, viewRect.right());
    QVERIFY2(fault.isEmpty(), qPrintable(QStringLiteral("showing: ") + fault));

    // Resizing the view is not eased: the details keep to its edge and the
    // art to the middle of what they leave, at once.
    window->resize(1300, 1000);
    QTRY_COMPARE(window->width(), 1300);
    QCoreApplication::processEvents();
    QCOMPARE(sceneRectOf(column).right(), sceneRectOf(viewport).right());
    QVERIFY2(std::abs(paintedArtOf(image).center().x() - (sceneRectOf(viewport).left() + sceneRectOf(seam).left()) / 2)
                 < 0.5,
             qPrintable(describeRect(paintedArtOf(image))));
    window->resize(1600, 1000);
    QTRY_COMPARE(window->width(), 1600);
    QTRY_VERIFY(nearly(paintedArtOf(image), shown.art));

    // Nor is the zoom: a wheel notch on the art zooms it at once.
    const double zoom = surface->property("zoom").toDouble();
    QVERIFY(sendWheelAt(window, shown.art.center(), QPoint(0, 120)));
    QVERIFY(surface->property("zoom").toDouble() > zoom);
    QVERIFY(QMetaObject::invokeMethod(surface, "resetView"));
    QTRY_VERIFY(nearly(paintedArtOf(image), shown.art));

    frames.clear();
    FrameSampler hiding(window, [&]() { frames.append(frameNow()); });
    QVERIFY(toggle());
    QVERIFY(nearly(paintedArtOf(image), shown.art));
    QTRY_VERIFY(nearly(paintedArtOf(image), hidden.art) && !column->isVisible());
    window->update();
    QVERIFY(swapped.wait(2000));
    hiding.stop();
    fault = glideFault(frames, shown, hidden, viewRect.right());
    QVERIFY2(fault.isEmpty(), qPrintable(QStringLiteral("hiding: ") + fault));

    QVERIFY(QMetaObject::invokeMethod(viewer, "closeAlbumArtViewer"));
    QTRY_VERIFY(!popup->property("visible").toBool());
}

void UiMotionTest::albumArtDetailsRestAsTheViewerOpens_data() {
    QTest::addColumn<bool>("wholeScreen");
    QTest::newRow("window") << false;
    QTest::newRow("whole screen") << true;
}

// A viewer that opens with the album art's details shown, or hidden, has
// them at rest from the moment it opens: only showing or hiding them in the
// open viewer slides them. (They slid in as the viewer opened, and until the
// slide's first step they were hidden, Copy Path out of the Tab order of a
// viewer that already had the keyboard.)
void UiMotionTest::albumArtDetailsRestAsTheViewerOpens() {
    QFETCH(bool, wholeScreen);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    // A slide would take 1150 ms.
    units->setShortDuration(500);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QQuickItem *surface = named(window, "albumArtSurface");
    QVERIFY(bridge && viewer && surface);
    QQuickItem *column = itemNamed(surface, QStringLiteral("albumArtInfoColumn"));
    QQuickItem *copyPath = itemNamed(surface, QStringLiteral("albumArtCopyPathButton"));
    QVERIFY(column && copyPath);
    bridge->setProperty("viewerFullscreenMode", wholeScreen ? 1 : 0);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    // The image's details, as they come in for a folder's image.
    const QString coverFile = QUrl(covers.first).toLocalFile();
    const QVariantMap details{
        {QStringLiteral("path"), coverFile},
        {QStringLiteral("fileName"), QFileInfo(coverFile).fileName()},
        {QStringLiteral("embeddedCover"), false},
    };
    const auto reveal = [surface]() { return surface->property("infoReveal").toDouble(); };
    const int slide = surface->property("infoRevealDuration").toInt();
    QCOMPARE(slide, 1150);
    QVERIFY(!viewer->property("albumArtInfoVisible").toBool());

    // Opened on the current art from Replace from iTunes, with its details,
    // which were hidden; then from the album art, without them, which were
    // shown.
    for (const auto &[open, shown] : {std::pair{"openAlbumArtViewerForCurrentArt", true},
                                      std::pair{"openAlbumArtViewer", false}}) {
        const QByteArray at(open);
        QVERIFY2(viewer->property("albumArtInfoVisible").toBool() != shown, at.constData());
        QVERIFY2(QMetaObject::invokeMethod(viewer, open), at.constData());
        viewer->setProperty("albumArtViewerFileInfo", details);
        QVERIFY2(viewer->property("albumArtViewerOpen").toBool(), at.constData());
        QCOMPARE(viewer->property("albumArtInfoVisible").toBool(), shown);
        // At once, before the viewer has drawn a frame or taken a key.
        QCOMPARE(reveal(), shown ? 1.0 : 0.0);
        QCOMPARE(column->isVisible(), shown);
        QCOMPARE(copyPath->isVisible(), shown);
        QVERIFY2(copyPath->activeFocusOnTab(), at.constData());
        // And they stay there while the viewer shows: over the time a
        // slide would take, on the test's time, they do not move.
        QSignalSpy moved(surface, SIGNAL(infoRevealChanged()));
        QTRY_VERIFY2(surface->window() != nullptr && surface->window()->isExposed(), at.constData());
        QVERIFY2((surface->window() != window) == wholeScreen, at.constData());
        {
            SteppedAnimationDriver driver;
            // False where nothing runs, as it should.
            static_cast<void>(driver.step(slide + 100));
        }
        QVERIFY2(moved.isEmpty(), qPrintable(QStringLiteral("%1: %2 steps").arg(open).arg(moved.size())));
        QCOMPARE(reveal(), shown ? 1.0 : 0.0);
        QCOMPARE(column->isVisible(), shown);
        if (shown) {
            QCOMPARE(sceneRectOf(column).right(), sceneRectOf(surface).right());
        }
        if (!shown) {
            break;
        }
        QVERIFY(QMetaObject::invokeMethod(viewer, "closeAlbumArtViewer"));
        QTRY_VERIFY2(!surface->isVisible(), at.constData());
    }

    // In the open viewer, showing them still slides them in, over the
    // slide's time.
    QSignalSpy moved(surface, SIGNAL(infoRevealChanged()));
    {
        SteppedAnimationDriver driver;
        QVERIFY(QMetaObject::invokeMethod(viewer, "toggleAlbumArtInfoVisible", Q_ARG(QVariant, QVariant())));
        QVERIFY(viewer->property("albumArtInfoVisible").toBool());
        QCOMPARE(reveal(), 0.0);
        for (int ms = 0; reveal() < 1.0; ms += 16) {
            QVERIFY2(ms <= slide + 32, qPrintable(QString::number(reveal())));
            QVERIFY(driver.step(16));
        }
    }
    QVERIFY2(moved.size() >= 3, qPrintable(QStringLiteral("%1 steps").arg(moved.size())));

    QVERIFY(QMetaObject::invokeMethod(viewer, "closeAlbumArtViewer"));
    QTRY_VERIFY(!surface->isVisible());
}

void UiMotionTest::windowedViewersOpenOnAShortEasedFade_data() {
    QTest::addColumn<bool>("art");
    QTest::newRow("album art") << true;
    QTest::newRow("visualization") << false;
}

// A windowed viewer opens on a fade of 0.9 short durations that eases out,
// 90 ms at the default speed: the style's S-curve left it under 5 % for its
// first 70 ms and mixed the two views for most of 250 ms, and over 1.5
// short durations the window still read through the media, as a second
// view, for some 75 ms. At once with Plasma's animations off.
void UiMotionTest::windowedViewersOpenOnAShortEasedFade() {
    QFETCH(bool, art);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setLongDuration(200);
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *popup = window->findChild<QObject *>(
        art ? QStringLiteral("albumArtViewerPopup") : QStringLiteral("spectrogramViewerPopup"));
    QVERIFY(viewer && popup);
    bridge->setProperty("viewerFullscreenMode", 0);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    const char *open = art ? "openAlbumArtViewer" : "openSpectrogramViewer";
    const char *close = art ? "closeAlbumArtViewer" : "closeSpectrogramViewer";
    constexpr int duration = 90;
    const QEasingCurve curve(QEasingCurve::OutCubic);
    {
        SteppedAnimationDriver driver;
        QVERIFY(QMetaObject::invokeMethod(viewer, open));
        if (!art) {
            // The visualization's fade starts once its plot is drawn at the
            // viewer's size (windowedViewerRevealsTheSpectrogramAtItsSize),
            // the frames that draws on real time.
            QTRY_VERIFY((window->grabWindow(), popup->property("revealDue").toBool()));
            QCOMPARE(popup->property("opacity").toDouble(), 0.0);
        }
        int ended = -1;
        for (int ms = 16; ms <= 320 && ended < 0; ms += 16) {
            static_cast<void>(driver.step(16));
            const double opacity = popup->property("opacity").toDouble();
            // Within a frame of the curve: a third of the way in its first
            // frame, and no frame under the one before.
            const double least = curve.valueForProgress(std::clamp(double(ms - 17) / duration, 0.0, 1.0));
            const double most = curve.valueForProgress(std::clamp(double(ms + 17) / duration, 0.0, 1.0));
            QVERIFY2(opacity >= least - 1e-6 && opacity <= most + 1e-6,
                     qPrintable(QStringLiteral("at %1 ms: %2, not %3 to %4").arg(ms).arg(opacity).arg(least).arg(most)));
            if (popup->property("opened").toBool() && opacity >= 1.0) {
                ended = ms;
            }
        }
        QVERIFY2(ended > 0 && ended <= duration + 16, qPrintable(QString::number(ended)));
        QCOMPARE(popup->property("opacity").toDouble(), 1.0);
    }
    QVERIFY(QMetaObject::invokeMethod(viewer, close));
    QTRY_VERIFY(!popup->property("visible").toBool());

    // With animations off, at once.
    units->setLongDuration(0);
    units->setShortDuration(0);
    QVERIFY(QMetaObject::invokeMethod(viewer, open));
    QTRY_VERIFY(popup->property("visible").toBool());
    QTRY_COMPARE(popup->property("opacity").toDouble(), 1.0);
    QVERIFY(QMetaObject::invokeMethod(viewer, close));
    QTRY_VERIFY(!popup->property("visible").toBool());
}

void UiMotionTest::windowedViewersCloseOnAShortEasedFade_data() {
    QTest::addColumn<bool>("art");
    QTest::newRow("album art") << true;
    QTest::newRow("visualization") << false;
}

// A windowed viewer closes on the fade it opens on, 0.9 short durations
// that ease out, 90 ms at the default speed, from the first frame after
// Escape: on the style's S-curve it was still at 95 % 50 ms in, so Escape
// had no visible answer for its first 50 to 70 ms. At once with Plasma's
// animations off. The visualization goes back to the pane after it.
void UiMotionTest::windowedViewersCloseOnAShortEasedFade() {
    QFETCH(bool, art);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setLongDuration(200);
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *popup = window->findChild<QObject *>(
        art ? QStringLiteral("albumArtViewerPopup") : QStringLiteral("spectrogramViewerPopup"));
    QQuickItem *pane = named(window, "spectrogramPane");
    QQuickItem *surface = named(window, "visualizationSurface");
    QVERIFY(viewer && popup && pane && surface);
    bridge->setProperty("viewerFullscreenMode", 0);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    const char *open = art ? "openAlbumArtViewer" : "openSpectrogramViewer";
    const char *isOpen = art ? "albumArtViewerOpen" : "spectrogramViewerOpen";
    constexpr int duration = 90;
    const QEasingCurve curve(QEasingCurve::OutCubic);
    QVERIFY(QMetaObject::invokeMethod(viewer, open));
    QTRY_VERIFY(popup->property("opened").toBool());
    QTRY_COMPARE(popup->property("opacity").toDouble(), 1.0);
    {
        SteppedAnimationDriver driver;
        QTest::keyClick(window, Qt::Key_Escape);
        int ended = -1;
        for (int ms = 16; ms <= 320 && ended < 0; ms += 16) {
            static_cast<void>(driver.step(16));
            const bool visible = popup->property("visible").toBool();
            const double opacity = visible ? popup->property("opacity").toDouble() : 0.0;
            // Within a frame of the curve: a third of the way out in its
            // first frame, and no frame over the one before.
            const double most = 1.0 - curve.valueForProgress(std::clamp(double(ms - 17) / duration, 0.0, 1.0));
            const double least = 1.0 - curve.valueForProgress(std::clamp(double(ms + 17) / duration, 0.0, 1.0));
            QVERIFY2(opacity >= least - 1e-6 && opacity <= most + 1e-6,
                     qPrintable(QStringLiteral("at %1 ms: %2, not %3 to %4").arg(ms).arg(opacity).arg(least).arg(most)));
            if (!visible) {
                ended = ms;
            }
        }
        QVERIFY2(ended > 0 && ended <= duration + 16, qPrintable(QString::number(ended)));
    }
    QTRY_VERIFY(!viewer->property(isOpen).toBool());
    if (!art) {
        QTRY_VERIFY(pane->isAncestorOf(surface));
    }

    // With animations off, at once.
    units->setLongDuration(0);
    units->setShortDuration(0);
    QVERIFY(QMetaObject::invokeMethod(viewer, open));
    QTRY_VERIFY(popup->property("visible").toBool());
    QTRY_COMPARE(popup->property("opacity").toDouble(), 1.0);
    QTest::keyClick(window, Qt::Key_Escape);
    QVERIFY(!popup->property("visible").toBool());
    QTRY_VERIFY(!viewer->property(isOpen).toBool());
    if (!art) {
        QTRY_VERIFY(pane->isAncestorOf(surface));
    }
}

void UiMotionTest::windowedViewersFadeAsOnePicture_data() {
    QTest::addColumn<QString>("shows");
    QTest::addColumn<bool>("dark");
    QTest::addColumn<bool>("playing");
    for (const bool dark : {true, false}) {
        const char *theme = dark ? "dark" : "light";
        QTest::addRow("rolling spectrogram, %s", theme) << QStringLiteral("rolling") << dark << false;
        QTest::addRow("centred spectrogram, %s", theme) << QStringLiteral("centred") << dark << false;
        QTest::addRow("waveform, %s", theme) << QStringLiteral("waveform") << dark << false;
        QTest::addRow("album art, %s", theme) << QStringLiteral("art") << dark << false;
    }
    QTest::newRow("rolling spectrogram, playing") << QStringLiteral("rolling") << true << true;
    QTest::newRow("centred spectrogram, playing") << QStringLiteral("centred") << true << true;
}

// A viewer in the window opens and closes as one picture: each frame of the
// fade is the window under it and the viewer whole on that, mixed at the
// viewer's one opacity, so the window is never darker than the darker of
// the two (with the floors and what is on them each at the viewer's opacity
// apart, the visualization's dipped to 79 % of that end, and the album
// art's middle was 13 % under the mix). The layer that makes it one picture
// is off at rest, open and closed.
void UiMotionTest::windowedViewersFadeAsOnePicture() {
    QFETCH(QString, shows);
    QFETCH(bool, dark);
    QFETCH(bool, playing);
    const QPalette before = QGuiApplication::palette();
    if (dark) {
        QPalette palette = before;
        palette.setColor(QPalette::Window, QColor(QStringLiteral("#202326")));
        palette.setColor(QPalette::Base, QColor(QStringLiteral("#141618")));
        palette.setColor(QPalette::Text, QColor(QStringLiteral("#fcfcfc")));
        palette.setColor(QPalette::WindowText, QColor(QStringLiteral("#fcfcfc")));
        QGuiApplication::setPalette(palette);
    }
    const auto restorePalette = qScopeGuard([&]() { QGuiApplication::setPalette(before); });
    Covers covers;
    Motion ui(true);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setLongDuration(200);
    units->setShortDuration(100);
    const bool art = shows == QLatin1String("art");
    const bool waveform = shows == QLatin1String("waveform");
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *popup = window->findChild<QObject *>(
        art ? QStringLiteral("albumArtViewerPopup") : QStringLiteral("spectrogramViewerPopup"));
    QObject *autoHide = window->findChild<QObject *>(
        art ? QStringLiteral("albumArtFullscreenControlsAutoHide")
            : QStringLiteral("spectrogramFullscreenControlsAutoHide"));
    QQuickItem *pane = named(window, "spectrogramPane");
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QVERIFY(viewer && popup && autoHide && pane && spectrogram);
    autoHide->setProperty("hideDelay", 600000);

    bridge->setProperty("viewerFullscreenMode", 0);
    // The waveform mixed, which draws from the overview alone.
    const int plotLanes = waveform ? 1 : 2;
    bridge->setProperty("spectrogramViewMode", waveform ? 0 : 1);
    bridge->setProperty("spectrogramDisplayMode", shows == QLatin1String("centred") ? 1 : 0);
    viewer->setProperty("visualizationMode", waveform ? 1 : 0);
    bridge->setProperty("durationSeconds", 40.0);
    bridge->setProperty("currentTrackChannels", 2);
    bridge->setProperty("waveformPeaksPacked", QByteArray(1000, '\x90'));
    bridge->setProperty("waveformCoverageSeconds", 40.0);
    bridge->setProperty("waveformComplete", true);
    showTrack(bridge, queuePath(0), QStringLiteral("Track"), QStringLiteral("Album"), covers.first);
    // Paused: the test alone moves the position, so a frame and the two
    // pictures it mixes are of one moment.
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, plotLanes),
                                      Q_ARG(bool, true)));
    QList<QQuickItem *> lanes;
    QTRY_COMPARE((lanes = itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))).size(), plotLanes);
    feedFirstColumns(lanes, '\x80');
    double position = 2.0;
    bridge->setProperty("positionSeconds", position);
    if (art) {
        QQuickItem *preload = named(window, "albumArtViewerPreloadImage");
        QVERIFY(preload != nullptr);
        QTRY_COMPARE(preload->property("status").toInt(), 1);
    }
    // The fades a new track and the mode start are over: no animation runs.
    QTRY_VERIFY(!animationsDriven());

    const auto picture = [&]() {
        // What the first frame settles, such as a kept frame's grab, is in
        // the second.
        window->grabWindow();
        QCoreApplication::processEvents();
        return window->grabWindow().convertToFormat(QImage::Format_RGB32);
    };
    const auto layered = [&]() {
        QQuickItem *popupItem = popupItemOf(popup);
        const std::function<bool(QQuickItem *)> any = [&](QQuickItem *item) {
            auto *layer = qvariant_cast<QObject *>(item->property("layer"));
            if (layer != nullptr && layer->property("enabled").toBool()) {
                return true;
            }
            const QList<QQuickItem *> children = item->childItems();
            return std::any_of(children.cbegin(), children.cend(), any);
        };
        return popupItem != nullptr && any(popupItem);
    };

    for (const bool opening : {true, false}) {
        const char *way = opening ? "opening" : "closing";
        const QImage from = picture();
        const QRect whole = from.rect();
        const double dpr = static_cast<double>(from.width()) / window->width();
        const QRectF paneIn = sceneRect(pane);
        const QRect plot = QRectF(paneIn.topLeft() * dpr, paneIn.size() * dpr).toRect() & whole;

        struct Step {
            double opacity;
            double wholeLuma;
            double plotLuma;
        };
        QList<Step> fade;
        {
            SteppedAnimationDriver driver;
            const char *act = opening ? (art ? "openAlbumArtViewer" : "openSpectrogramViewer")
                                      : (art ? "closeAlbumArtViewer" : "closeSpectrogramViewer");
            QVERIFY(QMetaObject::invokeMethod(viewer, act));
            if (opening && !art) {
                // The fade starts once the plot is drawn at the viewer's
                // size, the frames that draws on real time.
                QTRY_VERIFY((window->grabWindow(), popup->property("revealDue").toBool()));
            }
            for (int ms = 16; ms <= 256; ms += 16) {
                static_cast<void>(driver.step(16));
                if (playing) {
                    position += 0.016;
                    bridge->setProperty("positionSeconds", position);
                }
                const double opacity = popup->property("opacity").toDouble();
                if (!popup->property("visible").toBool() || opacity <= 0.0 || opacity >= 1.0) {
                    continue;
                }
                const QImage drawn = picture();
                const bool asOneLayer = layered();
                popup->setProperty("opacity", 0.0);
                const QImage under = window->grabWindow().convertToFormat(QImage::Format_RGB32);
                popup->setProperty("opacity", 1.0);
                QVERIFY2(!layered(), "a layer under the whole viewer");
                const QImage over = window->grabWindow().convertToFormat(QImage::Format_RGB32);
                popup->setProperty("opacity", opacity);
                const double off = notTheMix(drawn, under, over, opacity);
                QVERIFY2(off < 0.002, qPrintable(QStringLiteral("%1 at %2 ms, opacity %3: %4 % of it is not the mix")
                                                     .arg(way).arg(ms).arg(opacity).arg(100.0 * off)));
                QVERIFY2(asOneLayer, qPrintable(QStringLiteral("%1 at %2 ms: not one layer").arg(way).arg(ms)));
                fade.append({opacity, meanLuma(drawn, whole), meanLuma(drawn, plot)});
            }
        }
        QVERIFY2(fade.size() >= 5, qPrintable(QString::number(fade.size())));
        if (opening) {
            QTRY_VERIFY(popup->property("opened").toBool());
        } else {
            QTRY_VERIFY(!popup->property("visible").toBool());
        }
        QVERIFY2(!layered(), "a layer at rest");
        // The chrome's reveals are over: no animation runs.
        QTRY_VERIFY(!animationsDriven());
        const QImage to = picture();
        const std::array<std::tuple<QRect, double Step::*, const char *>, 2> parts{
            {{whole, &Step::wholeLuma, "the window"}, {plot, &Step::plotLuma, "the plot"}}};
        for (const auto &[part, luma, what] : parts) {
            const double start = meanLuma(from, part);
            const double end = meanLuma(to, part);
            for (const Step &step : std::as_const(fade)) {
                const double shown = opening ? step.opacity : 1.0 - step.opacity;
                const double wanted = start + shown * (end - start);
                QVERIFY2(std::abs(step.*luma - wanted) <= std::max(1.5, 0.03 * wanted),
                         qPrintable(QStringLiteral("%1, %2 at %3: %4, the mix of the two ends %5")
                                        .arg(way, what).arg(step.opacity).arg(step.*luma).arg(wanted)));
            }
        }
    }
}

// The visualization viewer in the window fades out over its last frame as
// it closes, while the pane under it shows the visualization live again
// (rather than the visualization going back to the pane at once and the
// viewer's black floor fading out alone over it). In every frame the viewer
// draws, it shows the visualization, live or as its kept frame, at its own
// opacity; once the frame is kept, the pane has the visualization. Faded
// out, the frame goes. Opened over the whole screen while it fades, the
// viewer gives the visualization up whole to that window.
void UiMotionTest::windowedViewerClosesOverItsLastFrame() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
    QQuickItem *pane = named(window, "spectrogramPane");
    QQuickItem *surface = named(window, "visualizationSurface");
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QObject *shell = window->findChild<QObject *>(QStringLiteral("spectrogramViewerShell"));
    QVERIFY(bridge && viewer && popup && pane && surface && spectrogram && shell);
    bridge->setProperty("viewerFullscreenMode", 0);
    // Columns the spectrogram shows, in colour.
    bridge->setProperty("durationSeconds", 60.0);
    bridge->setProperty("currentTrackChannels", 2);
    bridge->setProperty("waveformCoverageSeconds", 60.0);
    bridge->setProperty("waveformComplete", true);
    playQueueRow(bridge, 0, QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QList<QQuickItem *> lanes;
    QTRY_COMPARE((lanes = itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))).size(), 2);
    feedFirstColumns(lanes, '\x80');
    QTRY_VERIFY(!spectrogram->property("awaitingData").toBool());

    // The exit is 0.9 short durations; the open's fade too.
    const int shortDuration = units->shortDuration();
    QQuickItem *popupItem = nullptr;
    QQuickItem *host = nullptr;
    const auto closingFrame = [&]() {
        return popupItem != nullptr ? itemNamed(popupItem, QStringLiteral("spectrogramViewerClosingFrame")) : nullptr;
    };
    const auto openInWindow = [&]() {
        units->setLongDuration(0);
        units->setShortDuration(shortDuration);
        QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QTRY_VERIFY(!pane->isAncestorOf(surface));
        popupItem = popupItemOf(popup);
        QVERIFY(popupItem != nullptr && popupItem->isAncestorOf(surface));
        host = surface->parentItem();
        // Its fade, once the plot is drawn at its size, is over.
        QTRY_COMPARE(drawnOpacity(popupItem), 1.0);
    };

    // What the viewer does not show at its opacity, or "".
    const auto apart = [&]() -> QString {
        if (!popupItem->isVisible()) {
            return {};
        }
        const double shown = drawnOpacity(popupItem);
        if (popupItem->isAncestorOf(surface)) {
            const double opacity = drawnOpacity(surface);
            return std::abs(opacity - shown) > 1e-9
                ? QStringLiteral("the visualization at %1, the viewer at %2").arg(opacity).arg(shown)
                : QString();
        }
        QQuickItem *frame = closingFrame();
        if (frame == nullptr || !frame->property("grabbed").toBool()) {
            return QStringLiteral("the visualization gone from the viewer, its frame not kept, at %1").arg(shown);
        }
        if (std::abs(drawnOpacity(frame) - shown) > 1e-9) {
            return QStringLiteral("the frame at %1, the viewer at %2").arg(drawnOpacity(frame)).arg(shown);
        }
        if (frame->size() != host->size()) {
            return QStringLiteral("the frame %1×%2, the view %3×%4").arg(frame->width()).arg(frame->height())
                .arg(host->width()).arg(host->height());
        }
        if (!pane->isAncestorOf(surface)) {
            return QStringLiteral("the visualization in neither the viewer nor the pane");
        }
        return {};
    };

    openInWindow();
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY(closingFrame() == nullptr);
    units->setShortDuration(400);
    QString failure;
    int fadingFrames = 0;
    FrameSampler connection(window, [&]() {
        const double shown = drawnOpacity(popupItem);
        fadingFrames += shown > 0.0 && shown < 1.0;
        if (failure.isEmpty()) {
            failure = apart();
        }
    });
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QVERIFY(!viewer->property("spectrogramViewerOpen").toBool());
    // At once, the visualization is still in the viewer; it goes back to
    // the pane once the viewer keeps its frame.
    QVERIFY(popupItem->isAncestorOf(surface));
    QTRY_VERIFY(pane->isAncestorOf(surface));
    QVERIFY(closingFrame() != nullptr && closingFrame()->property("grabbed").toBool());
    // Halfway, the frame shows at the viewer's opacity over the pane.
    QTRY_VERIFY(drawnOpacity(popupItem) > 0.2 && drawnOpacity(popupItem) < 0.8);
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));
    QVERIFY(drawnOpacity(closingFrame()) > 0.2);
    // Faded out, the frame goes.
    QTRY_VERIFY(!popupItem->isVisible());
    connection.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QVERIFY2(fadingFrames >= 3, qPrintable(QString::number(fadingFrames)));
    QTRY_VERIFY(closingFrame() == nullptr);
    QVERIFY(!shell->property("keepsVisualization").toBool());
    QVERIFY(pane->isAncestorOf(surface));

    // The kept frame shows what the viewer showed: with the fade too slow
    // to move, the window draws as it did before the viewer closed. The
    // viewer's controls stay while it is open, however slowly the test runs.
    QVERIFY(shell->setProperty("fullscreenControlsHideDelay", 600000));
    // With its scale, lanes at rest draw their lines and labels too, so the
    // frame has enough to compare (without the scale, the floor at rest is
    // plain).
    bridge->setProperty("showSpectrogramScale", true);
    openInWindow();
    if (QTest::currentTestFailed()) {
        return;
    }
    // Back in the viewer, the mode switch is in the viewer's controls; once
    // they show whole, nothing in the viewer moves.
    QQuickItem *modeSwitch = itemNamed(popupItem, QStringLiteral("spectrogramPopupModeSwitch"));
    QVERIFY(modeSwitch != nullptr);
    QTRY_COMPARE(drawnOpacity(modeSwitch), 1.0);
    window->update();
    QSignalSpy swapped(window, &QQuickWindow::frameSwapped);
    QVERIFY(swapped.wait(2000));
    const QImage before = window->grabWindow().convertToFormat(QImage::Format_RGB32);
    QColor floor(Qt::black);
    int drawn = 0;
    for (int y = 0; y < before.height(); y += 4) {
        for (int x = 0; x < before.width(); x += 4) {
            const QColor at = before.pixelColor(x, y);
            drawn += std::abs(at.red() - floor.red()) + std::abs(at.green() - floor.green())
                    + std::abs(at.blue() - floor.blue()) > 24;
        }
    }
    QVERIFY2(drawn > 1000, qPrintable(QString::number(drawn)));
    units->setShortDuration(600000);
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(pane->isAncestorOf(surface));
    QVERIFY(closingFrame() != nullptr && closingFrame()->isVisible());
    const QImage after = window->grabWindow().convertToFormat(QImage::Format_RGB32);
    QCOMPARE(after.size(), before.size());
    int differing = 0;
    // Where they differ, for the message.
    QRect differs;
    for (int y = 0; y < after.height(); ++y) {
        for (int x = 0; x < after.width(); ++x) {
            const QColor a = after.pixelColor(x, y);
            const QColor b = before.pixelColor(x, y);
            if (std::abs(a.red() - b.red()) > 8 || std::abs(a.green() - b.green()) > 8
                || std::abs(a.blue() - b.blue()) > 8) {
                ++differing;
                differs |= QRect(x, y, 1, 1);
            }
        }
    }
    QVERIFY2(differing <= after.width() * after.height() / 1000,
             qPrintable(QStringLiteral("%1 of %2 pixels differ, within %3×%4 at %5,%6")
                            .arg(differing)
                            .arg(after.width() * after.height())
                            .arg(differs.width())
                            .arg(differs.height())
                            .arg(differs.x())
                            .arg(differs.y())));

    // Opened over the whole screen while it fades: the viewer gives up its
    // frame, and the visualization goes whole into that window.
    bridge->setProperty("viewerFullscreenMode", 1);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(surface->window() != nullptr && surface->window() != window);
    QVERIFY(QTest::qWaitForWindowExposed(surface->window()));
    QVERIFY(closingFrame() == nullptr);
    QVERIFY(!shell->property("holdsVisualization").toBool());
    QVERIFY(!pane->property("holdsVisualization").toBool());
    units->setLongDuration(0);
    units->setShortDuration(0);
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(pane->isAncestorOf(surface));
}

void UiMotionTest::windowedViewerGivesThePlotBackOnEveryClose_data() {
    QTest::addColumn<QString>("how");
    // The exit's short duration: at once, as with Plasma's animations off,
    // or a fade.
    QTest::addColumn<int>("exitDuration");
    QTest::newRow("Close") << QStringLiteral("close") << 0;
    QTest::newRow("Close, fading out") << QStringLiteral("close") << 400;
    QTest::newRow("Escape") << QStringLiteral("escape") << 0;
    QTest::newRow("Escape, fading out") << QStringLiteral("escape") << 400;
    QTest::newRow("the popup's own close") << QStringLiteral("popup") << 0;
    QTest::newRow("Escape while it fades in") << QStringLiteral("escapeOpening") << 0;
    QTest::newRow("closed with the window hidden") << QStringLiteral("hidden") << 0;
    QTest::newRow("Escape over the whole screen") << QStringLiteral("wholeScreen") << 0;
}

// However the viewer closes, the visualization goes back to the pane, in
// the main window, and the pane draws it; and the viewer gives it back the
// next time too. A popup that closed on its own, as on Escape, left it
// with no window, and the pane black, until the viewer opened again (#978).
void UiMotionTest::windowedViewerGivesThePlotBackOnEveryClose() {
    QFETCH(QString, how);
    QFETCH(int, exitDuration);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
    QObject *shell = window->findChild<QObject *>(QStringLiteral("spectrogramViewerShell"));
    QQuickItem *pane = named(window, "spectrogramPane");
    QQuickItem *surface = named(window, "visualizationSurface");
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QVERIFY(bridge && viewer && popup && shell && pane && surface && spectrogram);
    const bool wholeScreen = how == QLatin1String("wholeScreen");
    bridge->setProperty("viewerFullscreenMode", wholeScreen ? 1 : 0);
    bridge->setProperty("durationSeconds", 60.0);
    bridge->setProperty("currentTrackChannels", 2);
    bridge->setProperty("waveformCoverageSeconds", 60.0);
    bridge->setProperty("waveformComplete", true);
    // With its scale, lanes draw their lines and labels on any floor.
    bridge->setProperty("showSpectrogramScale", true);
    playQueueRow(bridge, 0, QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QList<QQuickItem *> lanes;
    QTRY_COMPARE((lanes = itemsNamed(spectrogram, QStringLiteral("spectrogramPaneItem"))).size(), 2);
    feedFirstColumns(lanes, '\x80');
    QTRY_VERIFY(!spectrogram->property("awaitingData").toBool());
    // The viewer's controls stay while it is open, however slowly the test
    // runs.
    QVERIFY(shell->setProperty("fullscreenControlsHideDelay", 600000));

    // Whether the pane draws the visualization: more than its floor, the
    // commonest colour in it.
    const auto paneDraws = [&]() {
        window->update();
        QSignalSpy swapped(window, &QQuickWindow::frameSwapped);
        if (!swapped.wait(2000)) {
            return false;
        }
        const QImage shot = window->grabWindow().convertToFormat(QImage::Format_RGB32);
        const qreal dpr = window->effectiveDevicePixelRatio();
        const QRect area = pane->mapRectToScene(QRectF(0, 0, pane->width(), pane->height()))
                               .toAlignedRect()
                               .intersected(QRect(QPoint(0, 0), window->size()));
        QHash<QRgb, int> counts;
        for (int y = area.top(); y <= area.bottom(); y += 2) {
            for (int x = area.left(); x <= area.right(); x += 2) {
                ++counts[shot.pixel(qRound(x * dpr), qRound(y * dpr))];
            }
        }
        QRgb floor = 0;
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
            if (it.value() > counts.value(floor)) {
                floor = it.key();
            }
        }
        int drawn = 0;
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
            const QRgb at = it.key();
            const int off = std::abs(qRed(at) - qRed(floor)) + std::abs(qGreen(at) - qGreen(floor))
                + std::abs(qBlue(at) - qBlue(floor));
            drawn += off > 24 ? it.value() : 0;
        }
        return drawn > 500;
    };
    const auto openInWindow = [&](bool waitForReveal) {
        QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QTRY_VERIFY(!pane->isAncestorOf(surface));
        if (waitForReveal) {
            QTRY_COMPARE(drawnOpacity(popupItemOf(popup)), 1.0);
        }
    };
    // Closes the viewer in the window with its Close button.
    const auto clickClose = [&]() {
        QQuickItem *close = itemNamed(popupItemOf(popup), QStringLiteral("spectrogramPopupCloseButton"));
        QVERIFY(close != nullptr);
        QTRY_COMPARE(drawnOpacity(close), 1.0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          close->mapToScene(QPointF(close->width() / 2, close->height() / 2)).toPoint());
    };
    const auto backInThePane = [&]() {
        QTRY_VERIFY(!popup->property("visible").toBool());
        QVERIFY(!viewer->property("spectrogramViewerOpen").toBool());
        QTRY_VERIFY(pane->isAncestorOf(surface));
        QCOMPARE(surface->window(), window);
        QVERIFY(surface->isVisible());
        // The spectrogram's canvas is rasterized again for the pane's size
        // on a worker.
        QTRY_VERIFY(paneDraws());
    };

    QVERIFY(paneDraws());
    units->setLongDuration(0);
    const int shortDuration = units->shortDuration();
    if (wholeScreen) {
        QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
        QTRY_VERIFY(surface->window() != nullptr && surface->window() != window);
        QVERIFY(QTest::qWaitForWindowExposed(surface->window()));
        QTest::keyClick(surface->window(), Qt::Key_Escape);
        backInThePane();
        if (QTest::currentTestFailed()) {
            return;
        }
        bridge->setProperty("viewerFullscreenMode", 0);
    } else {
        const bool opening = how == QLatin1String("escapeOpening");
        if (opening) {
            // The fade in, 0.9 short durations: held at its start.
            units->setShortDuration(600000);
        }
        openInWindow(!opening);
        if (QTest::currentTestFailed()) {
            return;
        }
        if (opening) {
            QVERIFY(drawnOpacity(popupItemOf(popup)) < 1.0);
        }
        // The exit: 0.9 short durations.
        units->setShortDuration(exitDuration);
        if (how == QLatin1String("close")) {
            clickClose();
        } else if (how == QLatin1String("popup")) {
            QVERIFY(QMetaObject::invokeMethod(popup, "close"));
        } else if (how == QLatin1String("hidden")) {
            window->hide();
            QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
            QTRY_VERIFY(!popup->property("visible").toBool());
            window->show();
            QVERIFY(QTest::qWaitForWindowExposed(window));
        } else {
            QTest::keyClick(window, Qt::Key_Escape);
        }
        backInThePane();
        if (QTest::currentTestFailed()) {
            return;
        }
        units->setShortDuration(shortDuration);
    }

    // Opened in the window again and closed with Close, it gives the
    // visualization back too.
    units->setLongDuration(0);
    openInWindow(true);
    if (QTest::currentTestFailed()) {
        return;
    }
    clickClose();
    if (QTest::currentTestFailed()) {
        return;
    }
    backInThePane();
}

void UiMotionTest::albumArtViewerControlsFadeOnOneLevel_data() {
    QTest::addColumn<bool>("wholeScreen");
    QTest::newRow("whole screen") << true;
    QTest::newRow("in the window") << false;
}

// The album art viewer's controls hide while the pointer rests and come
// back as it moves, on the auto-hide's one level, as the visualization
// viewer's do: over the whole screen the title strip with its buttons, in
// the window the corner plate with its buttons. Each is drawn at the level in
// every frame of the fade.
void UiMotionTest::albumArtViewerControlsFadeOnOneLevel() {
    QFETCH(bool, wholeScreen);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setLongDuration(0);
    // Long enough for frames along the fade.
    units->setShortDuration(400);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *autoHide = window->findChild<QObject *>(QStringLiteral("albumArtFullscreenControlsAutoHide"));
    QObject *popup = window->findChild<QObject *>(QStringLiteral("albumArtViewerPopup"));
    QQuickItem *surface = named(window, "albumArtSurface");
    QVERIFY(viewer && autoHide && popup && surface);
    bridge->setProperty("viewerFullscreenMode", wholeScreen ? 1 : 0);
    bridge->setProperty("showFullscreenTitleStrip", true);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openAlbumArtViewer"));
    QTRY_VERIFY(viewer->property("albumArtViewerOpen").toBool());
    QQuickWindow *host = window;
    if (wholeScreen) {
        QTRY_VERIFY(surface->window() != nullptr && surface->window() != window);
        host = surface->window();
        QVERIFY(QTest::qWaitForWindowExposed(host));
    } else {
        QTRY_VERIFY(popup->property("opened").toBool());
    }
    QVERIFY(autoHide->property("active").toBool());
    QQuickItem *controls = nullptr;
    QTRY_VERIFY((controls = itemNamed(host->contentItem(), wholeScreen ? QStringLiteral("albumArtFullscreenStrip")
                                                                         : QStringLiteral("albumArtPopupControls")))
                != nullptr);
    QList<QPair<QString, QQuickItem *>> drawn{
        {QStringLiteral("the controls"), controls},
        {QStringLiteral("Image Details"),
         itemNamed(controls, wholeScreen ? QStringLiteral("albumArtFullscreenInfoButton")
                                         : QStringLiteral("albumArtPopupInfoButton"))},
        {QStringLiteral("Close"),
         itemNamed(controls, wholeScreen ? QStringLiteral("albumArtFullscreenCloseButton")
                                         : QStringLiteral("albumArtPopupCloseButton"))},
    };
    if (!wholeScreen) {
        drawn.append({QStringLiteral("the corner plate"), itemNamed(controls, QStringLiteral("plotPlateFill"))});
    }
    for (const auto &[what, item] : drawn) {
        QVERIFY2(item != nullptr, qPrintable(what));
    }
    QQuickItem *container = wholeScreen ? host->contentItem() : popupItemOf(popup);
    QVERIFY(container != nullptr);
    // Where a control is not at the level, or "".
    const auto apart = [&]() -> QString {
        const double level = autoHide->property("level").toDouble() * drawnOpacity(container);
        for (const auto &[what, item] : drawn) {
            const double opacity = drawnOpacity(item);
            if (std::abs(opacity - level) > 1e-9) {
                return QStringLiteral("%1 at %2, the level at %3").arg(what).arg(opacity).arg(level);
            }
        }
        return {};
    };
    const QPoint onArt(host->width() / 3, host->height() / 2);
    QTest::mouseMove(host, onArt);
    QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));

    QString failure;
    int fadingFrames = 0;
    FrameSampler connection(host, [&]() {
        const double level = autoHide->property("level").toDouble();
        fadingFrames += level > 0.0 && level < 1.0;
        if (failure.isEmpty()) {
            failure = apart();
        }
    });
    // The pointer resting: they fade out together, and hide once out.
    autoHide->setProperty("hideDelay", 1);
    QTRY_VERIFY(!autoHide->property("controlsVisible").toBool());
    QTRY_VERIFY(autoHide->property("level").toDouble() > 0.0 && autoHide->property("level").toDouble() < 1.0);
    QVERIFY(controls->isVisible());
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));
    QTRY_VERIFY(!controls->isVisible());
    QCOMPARE(autoHide->property("level").toDouble(), 0.0);
    QVERIFY2(failure.isEmpty(), qPrintable(QStringLiteral("hiding: ") + failure));
    QVERIFY2(fadingFrames >= 3, qPrintable(QString::number(fadingFrames)));

    // The pointer moving brings them back, shown at once, fading in.
    autoHide->setProperty("hideDelay", 600000);
    fadingFrames = 0;
    QTest::mouseMove(host, onArt + QPoint(5, 0));
    QTRY_VERIFY(autoHide->property("controlsVisible").toBool());
    QVERIFY(controls->isVisible());
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));
    QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);
    connection.stop();
    QVERIFY2(apart().isEmpty(), qPrintable(apart()));
    QVERIFY2(failure.isEmpty(), qPrintable(QStringLiteral("showing: ") + failure));
    QVERIFY2(fadingFrames >= 3, qPrintable(QString::number(fadingFrames)));
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeAlbumArtViewer"));
    QTRY_VERIFY(!viewer->property("albumArtViewerOpen").toBool());
}

void UiMotionTest::viewerControlsHideAsAFadeAndShowQuicker_data() {
    QTest::addColumn<QString>("autoHideName");
    QTest::addColumn<QByteArray>("open");
    QTest::newRow("visualization") << QStringLiteral("spectrogramFullscreenControlsAutoHide")
                                   << QByteArrayLiteral("openSpectrogramViewer");
    QTest::newRow("album art") << QStringLiteral("albumArtFullscreenControlsAutoHide")
                               << QByteArrayLiteral("openAlbumArtViewer");
}

// The controls leave as a fade, 250 ms InOutQuad, rather than in three
// frames at the top of the screen (81 ms of OutCubic), and still come back
// over 100 ms, OutCubic. Both follow Plasma's animation speed and are
// instant with animations off.
void UiMotionTest::viewerControlsHideAsAFadeAndShowQuicker() {
    QFETCH(QString, autoHideName);
    QFETCH(QByteArray, open);
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *autoHide = window->findChild<QObject *>(autoHideName);
    QVERIFY(bridge && viewer && autoHide);
    bridge->setProperty("viewerFullscreenMode", 0);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    autoHide->setProperty("hideDelay", 600000);
    QVERIFY(QMetaObject::invokeMethod(viewer, open.constData()));
    QTRY_VERIFY(autoHide->property("active").toBool());
    QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);
    QObject *state = qvariant_cast<QObject *>(autoHide->property("state"));
    QVERIFY(state != nullptr);
    const auto level = [autoHide]() { return autoHide->property("level").toDouble(); };

    struct Fade {
        bool shows;
        int duration;
        QEasingCurve::Type curve;
    };
    {
        SteppedAnimationDriver driver;
        for (const Fade &fade : {Fade{false, 250, QEasingCurve::InOutQuad}, Fade{true, 100, QEasingCurve::OutCubic}}) {
            // As the timer does as it runs out, and as the pointer does.
            state->setProperty("controlsVisible", fade.shows);
            QCOMPARE(autoHide->property("controlsVisible").toBool(), fade.shows);
            const QEasingCurve curve(fade.curve);
            for (int ms = 16; ms <= fade.duration + 32; ms += 16) {
                static_cast<void>(driver.step(16));
                const double gone = fade.shows ? level() : 1.0 - level();
                // Within a frame of the curve.
                const double least = curve.valueForProgress(std::clamp(double(ms - 17) / fade.duration, 0.0, 1.0));
                const double most = curve.valueForProgress(std::clamp(double(ms + 17) / fade.duration, 0.0, 1.0));
                QVERIFY2(gone >= least - 1e-6 && gone <= most + 1e-6,
                         qPrintable(QStringLiteral("%1 at %2 ms: %3, not %4 to %5")
                                        .arg(fade.shows ? QStringLiteral("showing") : QStringLiteral("hiding"))
                                        .arg(ms).arg(gone).arg(least).arg(most)));
            }
            QCOMPARE(level(), fade.shows ? 1.0 : 0.0);
        }
    }

    units->setShortDuration(0);
    for (const bool shows : {false, true}) {
        state->setProperty("controlsVisible", shows);
        QCOMPARE(level(), shows ? 1.0 : 0.0);
    }
    QVERIFY(QMetaObject::invokeMethod(viewer, open == QByteArrayLiteral("openSpectrogramViewer")
                                                  ? "closeSpectrogramViewer" : "closeAlbumArtViewer"));
    QTRY_VERIFY(!autoHide->property("active").toBool());
}

void UiMotionTest::firstLanesLabelRestsWhereTheOtherLanesDo_data() {
    QTest::addColumn<int>("plot");
    QTest::addColumn<int>("displayMode");
    QTest::addColumn<int>("channels");
    QTest::newRow("spectrogram, rolling") << 0 << 0 << 2;
    QTest::newRow("spectrogram, centred") << 0 << 1 << 2;
    QTest::newRow("spectrogram, 5.1") << 0 << 1 << 6;
    QTest::newRow("waveform, rolling") << 1 << 0 << 2;
    QTest::newRow("waveform, centred") << 1 << 1 << 2;
}

// Over the whole screen, with the controls hidden, the first lane's label
// is as far into its lane as the others' (it was left where the title strip
// puts it, a hole over it). As the strip shows and hides nothing travels or
// jumps: the label in either place holds still. The strip fades as one
// layer, its band, its text and its buttons together, gone as the level
// reaches 0.3 (its glyphs stood bare over the plot some 70 ms after its
// text); the label at rest takes the top left corner in turn from there:
// at no moment, hiding or showing, do the label there and the strip's text
// both show (the rest chip came in under the title's first letters as both
// faded at once). Between 0.3 and 0.07 the label cross-fades from under the
// strip to its place at rest, the two places sharing it, so one of them
// always shows at least half of it (both under half for some 67 ms, it read
// as lost).
void UiMotionTest::firstLanesLabelRestsWhereTheOtherLanesDo() {
    QFETCH(int, plot);
    QFETCH(int, displayMode);
    QFETCH(int, channels);
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *autoHide = window->findChild<QObject *>(QStringLiteral("spectrogramFullscreenControlsAutoHide"));
    QQuickItem *spectrogram = named(window, "mainSpectrogramSurface");
    QQuickItem *layer = named(window, "plotLayer");
    QVERIFY(viewer && autoHide && spectrogram && layer);
    autoHide->setProperty("hideDelay", 600000);
    viewer->setProperty("visualizationMode", plot);
    bridge->setProperty("viewerFullscreenMode", 1);
    bridge->setProperty("showFullscreenTitleStrip", true);
    bridge->setProperty("spectrogramDisplayMode", displayMode);
    bridge->setProperty("spectrogramViewMode", 1);
    bridge->setProperty("currentTrackChannels", channels);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Lantern Signal"));
    playQueueRow(bridge, 0, QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, channels),
                                      Q_ARG(bool, true)));
    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(layer->window() != nullptr && layer->window() != window);
    QVERIFY(QTest::qWaitForWindowExposed(layer->window()));
    QQuickItem *strip = itemNamed(layer->window()->contentItem(), QStringLiteral("spectrogramFullscreenStrip"));
    QVERIFY(strip != nullptr);
    QQuickItem *title = itemNamed(strip, QStringLiteral("viewerStripTitle"));
    QQuickItem *closeGlyph = itemNamed(itemNamed(strip, QStringLiteral("spectrogramFullscreenCloseButton")),
                                       QStringLiteral("viewerToolButtonIcon"));
    QVERIFY(title != nullptr && closeGlyph != nullptr);
    QTRY_VERIFY(title->isVisible());
    QTRY_COMPARE(layer->property("laneCount").toInt(), channels);
    QTRY_VERIFY(layer->property("topInset").toDouble() > 0.0);
    QTRY_COMPARE(autoHide->property("level").toDouble(), 1.0);

    // Every label's drawn plate, by its lane: its place in that lane and
    // how opaque it is.
    struct Drawn {
        double fromLaneTop;
        double opacity;
    };
    const auto labels = [&]() {
        QList<QList<Drawn>> found(channels);
        for (QQuickItem *text : itemsNamed(layer, QStringLiteral("plotPlateLabel"))) {
            const double opacity = drawnOpacity(text);
            if (opacity <= 1e-6 || text->property("text").toString().isEmpty()) {
                continue;
            }
            const double top = text->mapToItem(layer, QPointF(0, 0)).y();
            const int lane = std::clamp(int(top / (layer->height() / channels)), 0, channels - 1);
            QVariant laneTop;
            if (!QMetaObject::invokeMethod(layer, "laneTop", Q_RETURN_ARG(QVariant, laneTop),
                                           Q_ARG(QVariant, lane))) {
                continue;
            }
            found[lane].append({top - laneTop.toDouble(), opacity});
        }
        return found;
    };
    const QList<QList<Drawn>> shown = labels();
    QCOMPARE(shown.at(0).size(), 1);
    QCOMPARE(shown.at(1).size(), 1);
    const double resting = shown.at(1).first().fromLaneTop;
    const double underStrip = shown.at(0).first().fromLaneTop;
    QVERIFY2(underStrip > layer->property("topInset").toDouble(), qPrintable(QString::number(underStrip)));

    QObject *state = qvariant_cast<QObject *>(autoHide->property("state"));
    QVERIFY(state != nullptr);
    SteppedAnimationDriver driver;
    for (const bool shows : {false, true}) {
        state->setProperty("controlsVisible", shows);
        int fading = 0;
        int textFading = 0;
        int crossing = 0;
        double lastBelow = shows ? 0.0 : 1.0;
        double lastChip = 1.0;
        for (int ms = 0; ms <= 400; ms += 8) {
            const double level = autoHide->property("level").toDouble();
            const QList<QList<Drawn>> now = labels();
            double atRest = 0.0;
            double below = 0.0;
            for (const Drawn &drawn : now.at(0)) {
                const QString where = QStringLiteral("at %1 ms, level %2: a label at %3")
                                          .arg(ms).arg(level).arg(drawn.fromLaneTop);
                if (std::abs(drawn.fromLaneTop - resting) < 0.01) {
                    atRest += drawn.opacity;
                } else if (std::abs(drawn.fromLaneTop - underStrip) < 0.01) {
                    below += drawn.opacity;
                } else {
                    QFAIL(qPrintable(where + QStringLiteral(", in neither place")));
                }
            }
            const QString at = QStringLiteral("at %1 ms, level %2: %3 under the strip, %4 at rest")
                                   .arg(ms).arg(level).arg(below).arg(atRest);
            // Under the strip, the label stays whole until the level is at
            // 0.3, and goes over to its place at rest by 0.07, one way.
            const double handedOver = std::clamp((level - 0.07) / 0.23, 0.0, 1.0);
            QVERIFY2(std::abs(below - handedOver) < 1e-5, qPrintable(at));
            QVERIFY2(std::abs(atRest - (1.0 - handedOver)) < 1e-5, qPrintable(at));
            QVERIFY2(std::max(below, atRest) >= 0.5 - 1e-5, qPrintable(at));
            QVERIFY2(shows ? below >= lastBelow - 1e-5 : below <= lastBelow + 1e-5, qPrintable(at));
            lastBelow = below;
            // The strip as drawn, its band, its text and its glyphs as one:
            // in a line from whole to none at 0.3, and never with the label
            // on its pixels.
            const double text = drawnOpacity(title);
            QVERIFY2(std::abs(text - std::max(0.0, (level - 0.3) / 0.7)) < 1e-5,
                     qPrintable(QStringLiteral("%1, the strip's text at %2").arg(at).arg(text)));
            QVERIFY2(std::abs(drawnOpacity(closeGlyph) - text) < 1e-5 && std::abs(drawnOpacity(strip) - text) < 1e-5,
                     qPrintable(QStringLiteral("%1, the strip at %2, its Close at %3, its text at %4")
                                    .arg(at).arg(drawnOpacity(strip)).arg(drawnOpacity(closeGlyph)).arg(text)));
            // Drawn as one picture as it fades, and taking no click once
            // gone from sight.
            QCOMPARE(QQmlProperty::read(strip, QStringLiteral("layer.enabled")).toBool(), text > 0.0 && text < 1.0);
            QCOMPARE(strip->isEnabled(), shows || text > 0.0);
            QVERIFY2(text <= 1e-6 || atRest <= 1e-6,
                     qPrintable(QStringLiteral("%1, the strip's text at %2 with it").arg(at).arg(text)));
            // The label's own chip under the strip, its fill and edge, never
            // comes in as the head fades.
            double chip = 0.0;
            for (QQuickItem *plate : itemsNamed(layer, QStringLiteral("plotLaneLabel"))) {
                QQuickItem *label = itemNamed(plate, QStringLiteral("plotPlateLabel"));
                if (label == nullptr || plate->mapToItem(layer, QPointF(0, 0)).y() >= layer->height() / channels) {
                    continue;
                }
                QVariant laneTop;
                QVERIFY(QMetaObject::invokeMethod(layer, "laneTop", Q_RETURN_ARG(QVariant, laneTop),
                                                  Q_ARG(QVariant, 0)));
                if (std::abs(label->mapToItem(layer, QPointF(0, 0)).y() - laneTop.toDouble() - underStrip) > 0.01) {
                    continue;
                }
                for (const QString &part : {QStringLiteral("plotPlateEdge"), QStringLiteral("plotPlateFill")}) {
                    if (QQuickItem *background = itemNamed(plate, part)) {
                        chip = std::max(chip, drawnOpacity(background));
                    }
                }
            }
            if (!shows) {
                QVERIFY2(chip <= lastChip + 1e-5,
                         qPrintable(QStringLiteral("%1, the label's chip at %2 after %3").arg(at).arg(chip).arg(lastChip)));
            }
            lastChip = chip;
            textFading += text > 0.0 && text < 1.0;
            crossing += atRest > 0.0 && atRest < 1.0;
            for (int lane = 1; lane < channels; ++lane) {
                QCOMPARE(now.at(lane).size(), 1);
                QCOMPARE(now.at(lane).first().fromLaneTop, resting);
            }
            fading += level > 0.0 && level < 1.0;
            static_cast<void>(driver.step(8));
        }
        QVERIFY(fading >= 3);
        // A fade each, not a cut: hiding, over some 80 ms or more; showing,
        // as quick as the controls come, with a step between.
        QVERIFY2(textFading >= (shows ? 3 : 10), qPrintable(QString::number(textFading)));
        QVERIFY2(crossing >= (shows ? 1 : 5), qPrintable(QString::number(crossing)));
    }
    // With the strip turned off (#500) the label has the one place, at
    // rest, whole as the controls hide and show.
    bridge->setProperty("showFullscreenTitleStrip", false);
    static_cast<void>(driver.step(200));
    for (const bool shows : {false, true}) {
        state->setProperty("controlsVisible", shows);
        for (int ms = 0; ms <= 400; ms += 16) {
            const QList<Drawn> first = labels().at(0);
            QCOMPARE(first.size(), 1);
            QVERIFY(std::abs(first.first().fromLaneTop - resting) < 0.01);
            QVERIFY(std::abs(first.first().opacity - 1.0) < 1e-5);
            static_cast<void>(driver.step(16));
        }
    }

    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(layer->window() == window);
    // Back in the pane, the one label, whole.
    static_cast<void>(driver.step(200));
    QCOMPARE(labels().at(0).size(), 1);
}

// The details' toggle is one reveal: their column never slides, its backing
// and seam fading in where they rest over 120 ms of OutCubic, and their
// text, which never moves either, fading in over 65 ms once the backing is
// some 88 % there, so the first value can be read while the art still
// glides aside (the column slid in empty, and its rows came together as the
// art settled, two events). The art's glide is 2.3 short durations of
// OutCubic rather than a snap (it went 91 % of its way in 43 ms of 120 ms
// OutCubic, and the rest crept), so it settles into its place (at 1.8 of
// InOutQuad it stopped short), both ways, and instant with animations off.
// Its frames stay under a fifth of the way each, so the art never moves in
// one. Hiding, the text fades at once and the backing and the art follow
// when it is half gone. Each way ends within 250 ms.
void UiMotionTest::albumArtDetailsToggleGlides() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QQuickItem *surface = named(window, "albumArtSurface");
    QVERIFY(bridge && viewer && surface);
    bridge->setProperty("viewerFullscreenMode", 0);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openAlbumArtViewer"));
    QTRY_VERIFY(surface->property("viewerOpen").toBool() && surface->isVisible());
    QVERIFY(!viewer->property("albumArtInfoVisible").toBool());
    const auto toggle = [&]() {
        return QMetaObject::invokeMethod(viewer, "toggleAlbumArtInfoVisible", Q_ARG(QVariant, QVariant()));
    };
    constexpr int duration = 230;
    constexpr int backingDuration = 120;
    QCOMPARE(surface->property("infoRevealDuration").toInt(), duration);
    QCOMPARE(surface->property("infoBackingDuration").toInt(), backingDuration);
    QCOMPARE(surface->property("infoTextFadeDuration").toInt(), 65);
    const QEasingCurve curve(QEasingCurve::OutCubic);
    QQuickItem *content = itemNamed(surface, QStringLiteral("albumArtInfoContent"));
    QQuickItem *column = itemNamed(surface, QStringLiteral("albumArtInfoColumn"));
    QQuickItem *backing = itemNamed(surface, QStringLiteral("albumArtInfoBacking"));
    QQuickItem *seam = itemNamed(surface, QStringLiteral("albumArtInfoSeam"));
    // What draws them: the backing's own rect, so none of them shows past it.
    QQuickItem *clip = itemNamed(surface, QStringLiteral("albumArtInfoClip"));
    QVERIFY(content && column && backing && seam && clip);
    QVERIFY(clip->clip() && clip->isAncestorOf(content));
    const auto textLevel = [surface]() { return surface->property("infoTextLevel").toDouble(); };
    const auto backingLevel = [surface]() { return surface->property("infoBackingLevel").toDouble(); };
    const auto reveal = [surface]() { return surface->property("infoReveal").toDouble(); };
    // Where the text comes in on the backing.
    constexpr double underText = 0.875;
    // When the backing and the art start hiding: half of the text's 50 ms
    // fade.
    constexpr int hideWait = 25;
    // Whether `value`, `ms` into a fade of `length` that starts at `start`,
    // is within a frame of OutCubic.
    const auto onCurve = [&curve](double value, int ms, int start, int length) {
        const double least = curve.valueForProgress(std::clamp(double(ms - start - 17) / length, 0.0, 1.0));
        const double most = curve.valueForProgress(std::clamp(double(ms - start + 17) / length, 0.0, 1.0));
        return value >= least - 1e-6 && value <= most + 1e-6;
    };
    {
        SteppedAnimationDriver driver;
        for (const bool shows : {true, false}) {
            QVERIFY(toggle());
            const double restX = sceneRectOf(surface).right() - column->width();
            double before = shows ? reveal() : 1.0 - reveal();
            double level = textLevel();
            int ended = -1;
            int whole = -1;
            int settled = -1;
            for (int ms = 16; ms <= 400 && ended < 0; ms += 16) {
                static_cast<void>(driver.step(16));
                const QString when = QStringLiteral("%1 at %2 ms").arg(shows ? QStringLiteral("showing")
                                                                             : QStringLiteral("hiding")).arg(ms);
                const double moved = shows ? reveal() : 1.0 - reveal();
                const double backed = shows ? backingLevel() : 1.0 - backingLevel();
                // The column, the backing and the text stay where they rest,
                // and the backing and the seam are at its one level.
                if (column->isVisible()) {
                    QCOMPARE(sceneRectOf(column).left(), restX);
                    QCOMPARE(sceneRectOf(content).left(), restX);
                    QCOMPARE(sceneRectOf(clip), sceneRectOf(column));
                    QCOMPARE(backing->opacity(), backingLevel());
                    QCOMPARE(seam->opacity(), backingLevel());
                }
                // The text never on the art: showing, only once the backing
                // is nearly there; hiding, nearly gone before it is not.
                QVERIFY2(backingLevel() >= underText - 1e-6 || textLevel() <= (shows ? 0.0 : 0.1),
                         qPrintable(QStringLiteral("%1: the text at %2 on the backing at %3")
                                        .arg(when).arg(textLevel()).arg(backingLevel())));
                // The text only one way.
                QVERIFY(shows ? textLevel() >= level : textLevel() <= level);
                level = textLevel();
                // The backing and the art within a frame of their curves,
                // from their start, and no frame of the art a fifth of the
                // way.
                const int start = shows ? 0 : hideWait;
                QVERIFY2(onCurve(backed, ms, start, backingDuration),
                         qPrintable(QStringLiteral("%1: the backing at %2").arg(when).arg(backed)));
                QVERIFY2(onCurve(moved, ms, start, duration) && moved - before < 0.2,
                         qPrintable(QStringLiteral("%1: the art at %2, after %3").arg(when).arg(moved).arg(before)));
                before = moved;
                if (whole < 0 && textLevel() == (shows ? 1.0 : 0.0)) {
                    whole = ms;
                }
                if (settled < 0 && moved >= 1.0) {
                    settled = ms;
                }
                if (moved >= 1.0 && backed >= 1.0 && textLevel() == (shows ? 1.0 : 0.0)) {
                    ended = ms;
                }
            }
            // Over within 250 ms.
            QVERIFY2(ended > 0 && ended <= 256, qPrintable(QString::number(ended)));
            QCOMPARE(reveal(), shows ? 1.0 : 0.0);
            QCOMPARE(backingLevel(), shows ? 1.0 : 0.0);
            QCOMPARE(content->isVisible(), shows);
            QCOMPARE(column->isVisible(), shows);
            // Showing, the text is whole by some 125 ms, while the art still
            // moves.
            if (shows) {
                QVERIFY2(whole > 0 && whole <= 125 + 16 && whole < settled,
                         qPrintable(QStringLiteral("the text whole at %1 ms, the art settled at %2 ms")
                                        .arg(whole).arg(settled)));
            }
        }
        // Turned back as they hide, with a trace of the text left and the
        // backing no longer under it: the text comes back only once the
        // backing is nearly there again.
        QVERIFY(toggle());
        for (int ms = 0; ms <= 400 && reveal() < 1.0; ms += 16) {
            static_cast<void>(driver.step(16));
        }
        QCOMPARE(textLevel(), 1.0);
        QVERIFY(toggle());
        bool turned = false;
        for (int ms = 4; ms <= 200 && !turned; ms += 4) {
            static_cast<void>(driver.step(4));
            turned = backingLevel() < 0.75 && textLevel() > 0.0;
        }
        QVERIFY(turned);
        QVERIFY(toggle());
        double trace = textLevel();
        int uncovered = 0;
        for (int ms = 4; ms <= 400 && reveal() < 1.0; ms += 4) {
            static_cast<void>(driver.step(4));
            if (backingLevel() < underText) {
                ++uncovered;
                QVERIFY2(textLevel() <= trace,
                         qPrintable(QStringLiteral("at %1 ms, the backing at %2: %3, from %4")
                                        .arg(ms).arg(backingLevel()).arg(textLevel()).arg(trace)));
            }
            trace = std::min(trace, textLevel());
        }
        // The check above saw the backing short of the text.
        QVERIFY(uncovered > 0);
        for (int ms = 0; ms <= 64 && textLevel() < 1.0; ms += 16) {
            static_cast<void>(driver.step(16));
        }
        QCOMPARE(textLevel(), 1.0);
        QCOMPARE(backingLevel(), 1.0);
    }
    units->setShortDuration(0);
    for (const double at : {0.0, 1.0, 0.0}) {
        QVERIFY(toggle());
        QCOMPARE(reveal(), at);
        QCOMPARE(backingLevel(), at);
        QCOMPARE(textLevel(), at);
    }
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeAlbumArtViewer"));
    QTRY_VERIFY(!surface->property("viewerOpen").toBool());
}

// A candidate's preview with the details hidden: what its buttons want of
// the column's width is there from the slide's start, and the column keeps
// its width through the slide and the fade (hidden with the text until it
// faded in, the buttons counted only then, and where they widen the column,
// as at a large font on a small screen, the backing and art jumped after
// the slide).
void UiMotionTest::albumArtPreviewColumnKeepsItsWidthThroughTheSlide() {
    Covers covers;
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QQuickItem *surface = named(window, "albumArtSurface");
    QVERIFY(bridge && viewer && surface);
    bridge->setProperty("viewerFullscreenMode", 0);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openAlbumArtViewer"));
    QTRY_VERIFY(surface->property("viewerOpen").toBool() && surface->isVisible());
    QVERIFY(!viewer->property("albumArtInfoVisible").toBool());
    QQuickItem *column = itemNamed(surface, QStringLiteral("albumArtInfoColumn"));
    QVERIFY(column);
    const auto textLevel = [surface]() { return surface->property("infoTextLevel").toDouble(); };
    QCOMPARE(textLevel(), 0.0);
    surface->setProperty("previewLabel", QStringLiteral("iTunes Artwork"));
    surface->setProperty("previewHasCandidate", true);
    surface->setProperty("comparisonModeAvailable", true);
    surface->setProperty("previewActive", true);
    const qreal previewWidth = column->width();
    const qreal buttonsRow = column->property("buttonsRow").toReal();
    const qreal widestButton = column->property("widestButton").toReal();
    SteppedAnimationDriver driver;
    QVERIFY(QMetaObject::invokeMethod(viewer, "toggleAlbumArtInfoVisible", Q_ARG(QVariant, QVariant())));
    for (int ms = 0; textLevel() < 1.0; ms += 16) {
        QVERIFY2(ms <= 1000, qPrintable(QString::number(textLevel())));
        static_cast<void>(driver.step(16));
        QCOMPARE(column->width(), previewWidth);
    }
    QCOMPARE(column->property("buttonsRow").toReal(), buttonsRow);
    QCOMPARE(column->property("widestButton").toReal(), widestButton);
}

void UiMotionTest::albumArtPlateGivesWayToTheDetailsColumn_data() {
    QTest::addColumn<int>("points");
    QTest::addColumn<bool>("narrow");
    QTest::newRow("10 pt") << 10 << false;
    QTest::newRow("24 pt") << 24 << false;
    QTest::newRow("24 pt, narrow") << 24 << true;
}

// Windowed, the album art viewer's plate draws no box inside the details'
// column, which is its colour: its fill and edge go as the column comes
// under it, and it is as it was with the column closed. Wider than the
// column, zoomed with a large font in a narrow window, it keeps them, as it
// is over the art too.
void UiMotionTest::albumArtPlateGivesWayToTheDetailsColumn() {
    QFETCH(int, points);
    QFETCH(bool, narrow);
    const ScopedApplicationFont font(points);
    Covers covers;
    Motion ui(narrow);
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *autoHide = window->findChild<QObject *>(QStringLiteral("albumArtFullscreenControlsAutoHide"));
    QObject *popup = window->findChild<QObject *>(QStringLiteral("albumArtViewerPopup"));
    QQuickItem *surface = named(window, "albumArtSurface");
    QVERIFY(bridge && viewer && autoHide && popup && surface);
    autoHide->setProperty("hideDelay", 600000);
    bridge->setProperty("viewerFullscreenMode", 0);
    showTrack(bridge, QStringLiteral("/music/0.flac"), QStringLiteral("Track"), QStringLiteral("Album"),
              covers.first);
    QVERIFY(QMetaObject::invokeMethod(viewer, "openAlbumArtViewer"));
    QTRY_VERIFY(popup->property("opened").toBool());
    QQuickItem *controls = itemNamed(popupItemOf(popup), QStringLiteral("albumArtPopupControls"));
    QQuickItem *column = itemNamed(surface, QStringLiteral("albumArtInfoColumn"));
    QVERIFY(controls && column);
    QQuickItem *fill = itemNamed(controls, QStringLiteral("plotPlateFill"));
    QQuickItem *edge = itemNamed(controls, QStringLiteral("plotPlateEdge"));
    QQuickItem *close = itemNamed(controls, QStringLiteral("albumArtPopupCloseButton"));
    QVERIFY(fill && edge && close);
    QTRY_COMPARE(drawnOpacity(fill), 1.0);
    QCOMPARE(drawnOpacity(edge), 1.0);

    for (const bool zoomed : {false, true}) {
        surface->setProperty("zoom", zoomed ? 2.0 : 1.0);
        QTRY_COMPARE(itemNamed(controls, QStringLiteral("viewerZoomReadout"))->isVisible(), zoomed);
        for (const bool shows : {true, false}) {
            SteppedAnimationDriver driver;
            QVERIFY(QMetaObject::invokeMethod(viewer, "toggleAlbumArtInfoVisible", Q_ARG(QVariant, QVariant())));
            // The slide, 240 ms, and the text's fade, 100 ms, before it or
            // after it.
            for (int ms = 0; ms <= 360; ms += 16) {
                const double reveal = surface->property("infoReveal").toDouble();
                // Whether the column at rest is under the whole plate.
                const bool seated = column->width() >= surface->width() - controls->x();
                const double expected = seated ? 1.0 - reveal : 1.0;
                QVERIFY2(std::abs(drawnOpacity(fill) - expected) < 1e-5 && std::abs(drawnOpacity(edge) - expected) < 1e-5,
                         qPrintable(QStringLiteral("zoomed %1, reveal %2: the plate at %3, not %4")
                                        .arg(zoomed).arg(reveal).arg(drawnOpacity(fill)).arg(expected)));
                // Its buttons stay whole, and it still takes the presses
                // between them.
                QCOMPARE(drawnOpacity(close), 1.0);
                static_cast<void>(driver.step(16));
            }
            QCOMPARE(surface->property("infoReveal").toDouble(), shows ? 1.0 : 0.0);
        }
    }
    surface->setProperty("zoom", 1.0);
    QVERIFY(QMetaObject::invokeMethod(viewer, "toggleAlbumArtInfoVisible", Q_ARG(QVariant, QVariant())));
    QTRY_COMPARE(surface->property("infoReveal").toDouble(), 1.0);
    QTRY_COMPARE(drawnOpacity(fill), 0.0);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      controls->mapToScene(QPointF(1, controls->height() / 2)).toPoint());
    QCoreApplication::processEvents();
    QVERIFY(viewer->property("albumArtViewerOpen").toBool());
    QVERIFY(QMetaObject::invokeMethod(viewer, "closeAlbumArtViewer"));
    QTRY_VERIFY(!popup->property("visible").toBool());
}

// The pane's lane heads and its corner row stay still as the viewer in the
// window opens over them and closes, with the pointer away from the pane
// (under the closing viewer, the pane's heads shrank from L M S to L, and the
// corner row ran its reveal out after it had run it in under the opening
// one): in the viewer, the heads show with its controls at once, and the
// pane's own reveal stays at rest whatever the pointer does there, so none
// of it runs as the plot goes into the viewer and back.
void UiMotionTest::paneControlsStayStillAsTheWindowedViewerComesAndGoes() {
    Motion ui;
    QVERIFY(ui.loaded());
    const auto [window, bridge, panel, handover, units] = ui.parts();
    units->setShortDuration(100);
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QObject *popup = window->findChild<QObject *>(QStringLiteral("spectrogramViewerPopup"));
    QQuickItem *layer = named(window, "plotLayer");
    QQuickItem *pane = named(window, "spectrogramPane");
    QVERIFY(bridge && viewer && popup && layer && pane);
    bridge->setProperty("viewerFullscreenMode", 0);
    bridge->setProperty("spectrogramViewMode", 1);
    bridge->setProperty("channelButtonsVisibility", 1);
    bridge->setProperty("currentTrackChannels", 2);
    playQueueRow(bridge, 0, QStringLiteral("Paused"));
    QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady", Q_ARG(int, 2),
                                      Q_ARG(bool, true)));
    QTest::mouseMove(window, QPoint(-20, -20));
    QQuickItem *modeSwitch = itemNamed(layer, QStringLiteral("visualizationModeSwitch"));
    QQuickItem *zoomPlate = itemNamed(layer, QStringLiteral("plotZoomPlate"));
    QVERIFY(modeSwitch != nullptr && zoomPlate != nullptr);
    QTRY_COMPARE(itemsNamed(layer, QStringLiteral("plotLaneButtons")).size(), 2);
    const QList<QQuickItem *> heads = itemsNamed(layer, QStringLiteral("plotLaneButtons"));
    // At rest in the pane.
    QTRY_COMPARE(modeSwitch->property("revealLevel").toDouble(), 0.0);
    for (QQuickItem *head : heads) {
        QTRY_COMPARE(head->property("shownLevel").toDouble(), 0.0);
    }

    // Every change of a reveal, and of what the heads show by it.
    std::vector<std::unique_ptr<QSignalSpy>> reveals;
    std::vector<std::unique_ptr<QSignalSpy>> shown;
    QList<QQuickItem *> plates = heads;
    plates << modeSwitch << zoomPlate;
    for (QQuickItem *plate : plates) {
        reveals.push_back(std::make_unique<QSignalSpy>(plate, SIGNAL(revealLevelChanged())));
    }
    for (QQuickItem *head : heads) {
        shown.push_back(std::make_unique<QSignalSpy>(head, SIGNAL(shownLevelChanged())));
    }
    const auto revealsRan = [&]() {
        QStringList ran;
        for (const auto &spy : reveals) {
            if (!spy->isEmpty()) {
                ran << QStringLiteral("%1 %2 times").arg(spy->signal()).arg(spy->size());
            }
        }
        return ran.join(QStringLiteral(", "));
    };

    QVERIFY(QMetaObject::invokeMethod(viewer, "openSpectrogramViewer"));
    QTRY_VERIFY(popup->property("opened").toBool() && !pane->isAncestorOf(layer));
    QTRY_COMPARE(popup->property("opacity").toDouble(), 1.0);
    // In the viewer, the heads show with its controls, at once.
    for (std::size_t index = 0; index < shown.size(); ++index) {
        QCOMPARE(heads.at(int(index))->property("shownLevel").toDouble(), 1.0);
        QCOMPARE(shown.at(index)->size(), 1);
    }
    // The pointer on the viewer's first lane, and away again: the pane's
    // reveal stays where it was.
    const QPointF onLane = layer->mapToScene(QPointF(layer->width() / 2, layer->height() / 4));
    QTest::mouseMove(window, onLane.toPoint());
    QTest::mouseMove(window, onLane.toPoint() + QPoint(3, 0));
    QTRY_VERIFY(layer->property("plotPointerOn").toBool());
    QTest::qWait(150);
    QTest::mouseMove(window, QPoint(-20, -20));
    QTRY_VERIFY(!layer->property("plotPointerOn").toBool());
    QVERIFY2(revealsRan().isEmpty(), qPrintable(revealsRan()));
    // Keyboard focus coming to a head's Mute and leaving it in the viewer
    // moves the head's reveal at once, with no fade left running for the
    // pane.
    {
        SteppedAnimationDriver driver;
        QQuickItem *mute = itemNamed(heads.first(), QStringLiteral("plotLaneMuteButton"));
        QVERIFY(mute != nullptr);
        for (const bool focused : {true, false}) {
            if (focused) {
                mute->forceActiveFocus(Qt::TabFocusReason);
            } else {
                layer->forceActiveFocus(Qt::OtherFocusReason);
            }
            QCOMPARE(mute->hasActiveFocus(), focused);
            static_cast<void>(driver.step(16));
            QCOMPARE(heads.first()->property("revealLevel").toDouble(), focused ? 1.0 : 0.0);
            QCOMPARE(heads.first()->property("shownLevel").toDouble(), 1.0);
        }
    }
    reveals.front()->clear();

    QVERIFY(QMetaObject::invokeMethod(viewer, "closeSpectrogramViewer"));
    QTRY_VERIFY(!popup->property("visible").toBool() && pane->isAncestorOf(layer));
    QTest::qWait(150);
    // Back in the pane, the heads at rest at once, and nothing ran.
    for (std::size_t index = 0; index < shown.size(); ++index) {
        QCOMPARE(heads.at(int(index))->property("shownLevel").toDouble(), 0.0);
        QCOMPARE(shown.at(index)->size(), 2);
    }
    QCOMPARE(modeSwitch->property("revealLevel").toDouble(), 0.0);
    QVERIFY2(revealsRan().isEmpty(), qPrintable(revealsRan()));
}

#include "tst_ui_motion.moc"
