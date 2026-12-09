// SPDX-License-Identifier: GPL-3.0-or-later

// The main window as one sheet (#373): the content on the view colour with
// four seams, the now-playing sidebar in its three layouts, the region
// headers of the library and the queue, the shared rows of the tree and the
// queue, the one-step library tree with its playing marks, the queue's
// columns, and the first run.

#include <QAccessible>
#include <QHash>
#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QImage>
#include <QJSValue>
#include <QPalette>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlListReference>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QStyleHints>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTextLayout>
#include <QUrl>
#include <QtEndian>
#include <QtQuickTest/quicktest.h>
#include <QtTest/QtTest>
#include <qqml.h>

#include <algorithm>
#include <utility>
#include <cmath>
#include <functional>
#include <tuple>
#include <initializer_list>
#include <optional>

#include "../src/DiagnosticsLogView.h"
#include "../src/GlobalMenu.h"
#include "../src/InputModality.h"
#include "../src/LevelMeterItem.h"
#include "../src/LibraryTreeModel.h"
#include "../src/Localization.h"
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

// A test's window size: the default window's, 1600 by 1000, unless given.
MainWindowOptions sized(int width = 1600, int height = 1000) {
    MainWindowOptions options;
    options.width = width;
    options.height = height;
    return options;
}

QObject *bridgeOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("uiBridge"));
}

QObject *paletteOf(QQuickWindow *window) {
    return qvariant_cast<QObject *>(window->property("uiPalette"));
}

QColor tokenOf(QQuickWindow *window, const char *name) {
    return paletteOf(window)->property(name).value<QColor>();
}

QString colorOf(const QObject *object) {
    return hex(object->property("color").value<QColor>());
}

QString tokenHex(QQuickWindow *window, const char *name) {
    return hex(tokenOf(window, name));
}

// The palette's scaledSize(size): a glyph's size at the window's font.
int scaledSize(QQuickWindow *window, int size) {
    QVariant scaled;
    QMetaObject::invokeMethod(paletteOf(window), "scaledSize", Q_RETURN_ARG(QVariant, scaled), Q_ARG(QVariant, size));
    return scaled.toInt();
}

// A state glyph's icon: a theme icon's name, or "status-error" or
// "status-warning" for the app's own error and warning marks, the status
// bar's.
QString stateGlyphName(QQuickItem *glyph) {
    const QString source = glyph->property("source").toString();
    for (const QString &own : {QStringLiteral("status-error"), QStringLiteral("status-warning")}) {
        if (source.endsWith(QStringLiteral("/assets/") + own + QStringLiteral(".svg"))) {
            return own;
        }
    }
    return source;
}

// Where the now-playing cover is: at the panel's corner, in every layout
// but the large-font header, where it is the panel's 12 px inset in from
// it, as every line of that block is.
QPointF coverCorner(QQuickItem *panel) {
    const qreal inset = panel->property("largeHeader").toBool() ? 12.0 : 0.0;
    return panel->mapToScene(QPointF(inset, inset));
}

// Whether `item` and every item above it are visible.
bool shown(QQuickItem *item) {
    return item != nullptr && item->isVisible();
}

// The window as drawn, read at points of its own coordinates.
class Drawn {
public:
    explicit Drawn(QQuickWindow *window)
        : m_image(window->grabWindow().convertToFormat(QImage::Format_RGB32)),
          m_scale(static_cast<qreal>(m_image.width()) / window->width()) {}

    QColor at(const QPointF &point) const {
        return m_image.pixelColor(static_cast<int>(std::floor(point.x() * m_scale)),
                                  static_cast<int>(std::floor(point.y() * m_scale)));
    }
    QColor at(qreal x, qreal y) const { return at(QPointF(x, y)); }
    qreal scale() const { return m_scale; }

private:
    QImage m_image;
    qreal m_scale;
};
// Whether two drawn colours are the same, give or take the rounding of
// blending.
bool near(const QColor &a, const QColor &b) {
    return channelDistance(a, b) <= 2;
}

// The first row of the library tree whose type is `rowType`, as the view
// shows it (not one of its pooled delegates).
QQuickItem *libraryRow(QQuickWindow *window, const QString &rowType) {
    QQuickItem *view = named(window, "libraryView");
    const int count = view != nullptr ? view->property("count").toInt() : 0;
    for (int index = 0; index < count; ++index) {
        QQuickItem *row = nullptr;
        QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
        if (row != nullptr && row->property("rowTypeResolved").toString() == rowType) {
            return row;
        }
    }
    return nullptr;
}

// Row `index` of a list view, if it has one in place.
QQuickItem *viewRowAt(QQuickItem *view, int index) {
    QQuickItem *row = nullptr;
    QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, row), Q_ARG(int, index));
    return row;
}

// The rows of a list view that show the current-row ring.
QList<int> ringedRowsOf(QQuickItem *view) {
    QList<int> rows;
    for (int index = 0; index < view->property("count").toInt(); ++index) {
        QQuickItem *row = viewRowAt(view, index);
        QQuickItem *tint = row != nullptr ? itemNamed(row, QStringLiteral("rowBackgroundTint")) : nullptr;
        if (shown(tint) && QQmlProperty(tint, QStringLiteral("border.width")).read().toReal() > 0) {
            rows.push_back(index);
        }
    }
    return rows;
}

// Whether row `index` of a list view shows the selection tint.
bool rowTinted(QQuickItem *view, int index) {
    QQuickItem *row = viewRowAt(view, index);
    QQuickItem *tint = row != nullptr ? itemNamed(row, QStringLiteral("rowBackgroundTint")) : nullptr;
    return shown(tint) && tint->property("color").value<QColor>().alpha() > 0;
}

// Gives `view` the keyboard's focus as Tab would, from the transport.
void tabInto(QQuickWindow *window, QQuickItem *view) {
    named(window, "transportButton_playPause")->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(!view->hasActiveFocus());
    view->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(view->hasActiveFocus());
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

// A row of the library tree, in the bridge's tree format.
struct TreeRow {
    quint8 rowType;
    quint16 depth;
    quint32 trackNumber;
    quint32 childCount;
    qint32 year;
    QString title;
    QString key;
    QString artist;
    QString path;
    QString trackPath;
};

QByteArray treeOf(const QList<TreeRow> &rows) {
    QByteArray out;
    appendLe<quint32>(out, static_cast<quint32>(rows.size()));
    for (const TreeRow &row : rows) {
        out.append(static_cast<char>(row.rowType));
        appendLe<quint16>(out, row.depth);
        appendLe<qint32>(out, -1);
        appendLe<quint32>(out, row.trackNumber);
        appendLe<quint32>(out, row.childCount);
        appendLe<qint32>(out, row.year);
        appendUtf8(out, row.title);
        appendUtf8(out, row.key);
        appendUtf8(out, row.artist);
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

const QString kTrackPath = QStringLiteral("/music/Artist A/Album A/02.flac");

const QString kRootKey = QStringLiteral("root|/music");
const QString kArtistKey = QStringLiteral("artist|Artist A");
const QString kAlbumKey = QStringLiteral("album|Artist A|Album A");

// An artist with an album from 2005 of one track, number 2, in the bridge's
// tree format. The artist row's path is that of the folder of whichever of
// its tracks the backend met first.
QByteArray artistAlbumTrackTree(const QString &artistPath = QStringLiteral("/music/Artist A"),
                                const QString &albumTitle = QStringLiteral("Album A"),
                                const QString &rootTitle = QString()) {
    const QString artist = QStringLiteral("Artist A");
    QList<TreeRow> rows{
        {1, 0, 0, 1, 0, QStringLiteral("Artist A (1)"), kArtistKey, artist, artistPath, {}},
        {2, 1, 0, 1, 2005, albumTitle, kAlbumKey, artist, QStringLiteral("/music/Artist A/Album A"), {}},
        {4, 2, 2, 0, 0, QStringLiteral("Second"), QStringLiteral("track|") + kTrackPath, artist, kTrackPath,
         kTrackPath},
    };
    // Under a library folder's row, as with more than one folder.
    if (!rootTitle.isEmpty()) {
        for (TreeRow &row : rows) {
            ++row.depth;
        }
        rows.prepend({0, 0, 0, 1, 0, rootTitle, kRootKey, artist, QStringLiteral("/music"), {}});
    }
    return treeOf(rows);
}

void showTree(LibraryTreeModel &model, const QStringList &expanded,
              const QString &artistPath = QStringLiteral("/music/Artist A"),
              const QString &albumTitle = QStringLiteral("Album A")) {
    model.setExpandedKeys(expanded);
    model.setLibraryTreeFromBinary(artistAlbumTrackTree(artistPath, albumTitle));
}

const QStringList kAllExpanded{kArtistKey, kAlbumKey};

// `count` artists, collapsed, each with one album, in the bridge's tree
// format: a tree longer than the library's view.
QByteArray manyArtistsTree(int count) {
    QList<TreeRow> rows;
    for (int index = 0; index < count; ++index) {
        const QString name = QStringLiteral("Artist %1").arg(index, 2, 10, QLatin1Char('0'));
        rows.push_back({1, 0, 0, 1, 0, name, QStringLiteral("artist|") + name, name, QStringLiteral("/music/") + name,
                        {}});
    }
    return treeOf(rows);
}

// How a collapsed row that holds the playing track shows it: its name amber
// and semibold, quieter while paused, and no glyph anywhere on the row,
// which read as a play button. Empty when it is so, else what is wrong.
QString nameMarksNow(QQuickWindow *window, QQuickItem *row, bool paused) {
    QQuickItem *title = itemNamed(row, QStringLiteral("libraryRowTitle"));
    if (title == nullptr) {
        return QStringLiteral("no title");
    }
    QObject *palette = paletteOf(window);
    // A selected row's amber is made readable on the selection.
    const bool selected = row->property("rowSelected").toBool();
    QColor expected = palette->property(selected ? "nowSelected" : "now").value<QColor>();
    if (paused) {
        expected.setAlphaF(static_cast<float>(
            palette->property(selected ? "nowSelectedPausedOpacity" : "nowPausedOpacity").toReal()));
    }
    const QColor color = title->property("color").value<QColor>();
    if (hex(color) != hex(expected)) {
        return QStringLiteral("the name is %1, not %2").arg(hex(color), hex(expected));
    }
    if (title->property("font").value<QFont>().weight() != QFont::DemiBold) {
        return QStringLiteral("the name is not semibold");
    }
    if (itemNamed(row, QStringLiteral("libraryRowNowMark")) != nullptr) {
        return QStringLiteral("the row still has a now mark");
    }
    QQuickItem *state = itemNamed(row, QStringLiteral("libraryRowState"));
    if (shown(state)) {
        return QStringLiteral("the row shows a state glyph");
    }
    // 4.5:1 on every background the row can have, selected or not.
    const QList<const char *> backgrounds =
        selected ? QList<const char *>{"selection", "selectionInactive", "selectionHovered", "selectionInactiveHovered"}
                 : QList<const char *>{"view", "hoveredRow"};
    for (const char *background : backgrounds) {
        const QColor under = palette->property(background).value<QColor>();
        const double ratio = contrastRatio(drawnOver(color, under), under);
        if (ratio < 4.5) {
            return QStringLiteral("%1:1 on %2").arg(ratio).arg(QString::fromLatin1(background));
        }
    }
    return {};
}

QVariantList sampleQueueRows(int count) {
    QVariantList rows;
    for (int i = 0; i < count; ++i) {
        rows.push_back(QVariantMap{
            {QStringLiteral("title"), QStringLiteral("Track %1").arg(i)},
            {QStringLiteral("artist"), QStringLiteral("Artist %1").arg(i)},
            {QStringLiteral("album"), QStringLiteral("Album")},
            {QStringLiteral("lengthText"), QStringLiteral("1:00")},
            {QStringLiteral("path"), QStringLiteral("/music/%1.flac").arg(i)},
        });
    }
    return rows;
}

void setQueue(QObject *bridge, const QVariantList &rows) {
    bridge->setProperty("queueRows", rows);
    bridge->setProperty("queueLength", static_cast<int>(rows.size()));
}

// A cover for the playing track, made once in a temporary directory of the
// test's own: the panel takes its wide layout only for a track with one.
QString testCoverUrl() {
    static QTemporaryDir dir;
    static const QString url = [] {
        const QString path = dir.filePath(QStringLiteral("cover.png"));
        QImage image(64, 64, QImage::Format_RGB32);
        image.fill(QColor(200, 120, 40));
        image.save(path);
        return QUrl::fromLocalFile(path).toString();
    }();
    return url;
}

// The state first, as BridgeClient tells a snapshot's changes once all of
// them are in: a track that plays never shows as stopped, which the
// now-playing panel takes for one that was there before the window.
void playTrack(QObject *bridge, const QString &state = QStringLiteral("Playing")) {
    bridge->setProperty("playbackState", state);
    bridge->setProperty("currentTrackPath", kTrackPath);
    bridge->setProperty("currentTrackCoverPath", testCoverUrl());
    bridge->setProperty("currentTrackTitle", QStringLiteral("Morning Tide Field"));
    bridge->setProperty("currentTrackArtist", QStringLiteral("The Quiet Meridian"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Small Hours"));
    bridge->setProperty("currentTrackGenre", QStringLiteral("Classical"));
    bridge->setProperty("currentTrackYear", 2005);
    bridge->setProperty("currentTrackNumber", 2);
    bridge->setProperty("currentTrackTotal", 8);
    // The rows that hold it, as the backend names them.
    bridge->setProperty("currentTrackTreeKeys", QStringList{QStringLiteral("root|/music"), kArtistKey, kAlbumKey});
}

// The playing track's tags all gone, as for a file without them.
void clearTrackTags(QObject *bridge) {
    for (const char *property : {"currentTrackTitle", "currentTrackArtist", "currentTrackAlbum", "currentTrackGenre"}) {
        bridge->setProperty(property, QString());
    }
    bridge->setProperty("currentTrackYear", QVariant());
    bridge->setProperty("currentTrackNumber", 0);
    bridge->setProperty("currentTrackTotal", 0);
}

// Clears playback, as when the queue is cleared: nothing loaded.
void clearPlayback(QObject *bridge) {
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    for (const char *property : {"currentTrackPath", "currentTrackTitle", "currentTrackArtist", "currentTrackAlbum",
                                 "currentTrackCoverPath"}) {
        bridge->setProperty(property, QString());
    }
}

QObject *panelAnimation(QQuickItem *panel, const char *name) {
    return qvariant_cast<QObject *>(panel->property(name));
}

bool running(QQuickItem *panel, const char *animation) {
    QObject *object = panelAnimation(panel, animation);
    return object != nullptr && object->property("running").toBool();
}

// Ends the now-playing panel's growth or cross-fade where one runs, as it
// would end, for checks of where it leaves the panel: tst_ui_motion has
// their motion.
void finishMotion(QQuickItem *panel) {
    for (const char *name : {"presenceAnimation", "handoverAnimation"}) {
        if (running(panel, name)) {
            QMetaObject::invokeMethod(panelAnimation(panel, name), "complete");
        }
    }
}

// Whether the now-playing panel shows the playing track's layout whole: the
// first track grows it from the compact row of nothing loaded, which this
// ends, and the sidebar has laid it out at its whole height. The growth's
// last step sets `presence` to 1 after the polish of its frame, so the
// panel's whole height reaches the sidebar's layout only at the next one:
// until then the panel, and the library under it, are where the last step
// put them, as at 456 px of 457.
bool grown(QQuickWindow *window) {
    QQuickItem *panel = named(window, "nowPlayingPanel");
    if (panel == nullptr) {
        return false;
    }
    if (running(panel, "presenceAnimation")) {
        QMetaObject::invokeMethod(panelAnimation(panel, "presenceAnimation"), "complete");
    }
    return QTest::qWaitFor([&]() {
        return panel->property("presence").toDouble() == 1.0 && !layoutPending(panel);
    }, 5000);
}

// Whether the now-playing panel has settled: its growth and cross-fade
// ended, and laid out where they leave it.
bool settled(QQuickItem *panel) {
    finishMotion(panel);
    return QTest::qWaitFor([&]() {
        return !running(panel, "presenceAnimation") && !running(panel, "handoverAnimation")
            && !layoutPending(panel);
    }, 5000);
}

// Why the now-playing panel is not the compact row of nothing loaded, or "":
// one list row's height and the seam, the library's header right under it;
// Ferrous's 16 px mark, larger with a larger font, at the 12 px inset, and
// "Nothing playing" where a library row's text starts, 6 px after it, that
// gap too larger with a larger font (a fixed 6 px pressed the label against
// the 32 px mark at 24 pt), both in the secondary text colour and centred in
// the row; no cover's square and none of a track's lines.
QString compactRowProblem(QQuickWindow *window) {
    QObject *palette = paletteOf(window);
    QQuickItem *panel = named(window, "nowPlayingPanel");
    QQuickItem *row = named(window, "nowPlayingIdleRow");
    QQuickItem *glyph = named(window, "nowPlayingIdleGlyph");
    QQuickItem *label = named(window, "nowPlayingIdleLabel");
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *seam = named(window, "nowPlayingSeam");
    if (!panel || !row || !glyph || !label || !header || !seam) {
        return QStringLiteral("an item is missing");
    }
    const qreal rowHeight = palette->property("rowHeight").toReal();
    const QRectF block = sceneRect(panel);
    const QRectF rowRect = sceneRect(row);
    const QRectF glyphRect = sceneRect(glyph);
    const QRectF labelRect = sceneRect(label);
    const auto at = [](qreal got, qreal want) { return std::abs(got - want) <= 0.5; };
    if (!panel->property("idle").toBool()) {
        return QStringLiteral("not idle");
    }
    if (!at(panel->height(), rowHeight + 1)) {
        return QStringLiteral("panel %1 px high").arg(panel->height());
    }
    if (!at(sceneRect(header).top(), block.bottom()) || !at(sceneRect(seam).bottom(), block.bottom())) {
        return QStringLiteral("the library is not right under the seam");
    }
    if (!shown(row) || row->opacity() != 1.0 || !at(rowRect.top(), block.top()) || !at(rowRect.height(), rowHeight)) {
        return QStringLiteral("row at %1, %2 px high").arg(rowRect.top() - block.top()).arg(rowRect.height());
    }
    if (shown(named(window, "nowPlayingCoverArea")) || shown(named(window, "nowPlayingCover"))) {
        return QStringLiteral("the cover's square shows");
    }
    for (const char *name : {"nowPlayingWideText", "nowPlayingNarrowText"}) {
        if (shown(named(window, name))) {
            return QStringLiteral("%1 shows").arg(QString::fromLatin1(name));
        }
    }
    const qreal glyphSize = palette->property("toolIconSize").toReal();
    if (!shown(glyph) || glyph->width() != glyphSize || glyph->height() != glyphSize) {
        return QStringLiteral("glyph %1 px, not %2").arg(glyph->width()).arg(glyphSize);
    }
    if (!at(glyphRect.left(), block.left() + 12) || !at(glyphRect.center().y(), rowRect.center().y())) {
        return QStringLiteral("glyph at %1, %2").arg(glyphRect.left() - block.left()).arg(glyphRect.top() - block.top());
    }
    // Drawn for its size: two traces at 20 px and under, three above.
    const QString drawing = glyphSize <= 20 ? QStringLiteral("/ferrous-mark-small-symbolic.svg")
                                            : QStringLiteral("/ferrous-mark-symbolic.svg");
    if (!glyph->property("source").toUrl().toString().endsWith(drawing)
        || !glyph->property("isMask").toBool() || colorOf(glyph) != tokenHex(window, "textSecondary")) {
        return QStringLiteral("glyph %1 in %2").arg(glyph->property("source").toString(), colorOf(glyph));
    }
    if (!shown(label) || label->property("text").toString() != QStringLiteral("Nothing playing")
        || colorOf(label) != tokenHex(window, "textSecondary")
        || label->property("font").value<QFont>().weight() != QFont::Normal
        || label->property("truncated").toBool() || label->implicitHeight() > label->height() + 0.5) {
        return QStringLiteral("label \"%1\" in %2").arg(label->property("text").toString(), colorOf(label));
    }
    const qreal fontScale = std::max(1.0, palette->property("basePointSize").toReal() / 10.0);
    const qreal gap = std::max<qreal>(6, std::round(6 * fontScale));
    if (!at(labelRect.left(), glyphRect.right() + gap) || labelRect.right() > block.right() - 12 + 0.5
        || !at(labelRect.center().y(), rowRect.center().y()) || labelRect.bottom() > block.bottom()) {
        return QStringLiteral("label at %1, %2").arg(labelRect.left() - block.left()).arg(labelRect.top() - block.top());
    }
    return {};
}

// Breeze Dark's window, view and text for the application, until the guard
// it returns goes.
auto useDarkPalette(bool dark) {
    const QPalette before = QGuiApplication::palette();
    if (dark) {
        QPalette palette = before;
        palette.setColor(QPalette::Window, QColor(QStringLiteral("#202326")));
        palette.setColor(QPalette::Base, QColor(QStringLiteral("#141618")));
        palette.setColor(QPalette::Text, QColor(QStringLiteral("#fcfcfc")));
        palette.setColor(QPalette::WindowText, QColor(QStringLiteral("#fcfcfc")));
        QGuiApplication::setPalette(palette);
    }
    return qScopeGuard([before]() { QGuiApplication::setPalette(before); });
}

// Breeze Dark as Plasma gives it, the Kirigami theme's colour sets too,
// while it lasts: the desktop style's Kirigami theme takes its colours from
// KDE's colour scheme, the one the application's KDE_COLOR_SCHEME_PATH
// names, and not from the palette, so with useDarkPalette() alone the
// Header and Tooltip sets stay Breeze Light's. From a scheme file of its
// own, with Breeze Dark's Window, View, Button, Header and Tooltip sets,
// the Tooltip set's text `toolTipText` ("r,g,b").
class BreezeDarkScheme {
public:
    explicit BreezeDarkScheme(const QByteArray &toolTipText = QByteArrayLiteral("252,252,252"))
        : m_before(qApp->property(kSchemePath)), m_palette(QGuiApplication::palette()) {
        const QString path = m_dir.filePath(QStringLiteral("BreezeDark.colors"));
        QFile file(path);
        if (!m_dir.isValid() || !file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return;
        }
        const auto group = [&](const char *name, const char *background, const char *alternate,
                               const QByteArray &text = QByteArrayLiteral("252,252,252")) {
            file.write(QByteArrayLiteral("[Colors:") + name + QByteArrayLiteral("]\nBackgroundNormal=") + background
                       + QByteArrayLiteral("\nBackgroundAlternate=") + alternate
                       + QByteArrayLiteral("\nForegroundNormal=") + text
                       + QByteArrayLiteral("\nForegroundInactive=161,169,177\n"
                                           "DecorationFocus=61,174,233\nDecorationHover=61,174,233\n\n"));
        };
        group("Window", "32,35,38", "41,44,48");
        group("View", "20,22,24", "29,31,34");
        group("Button", "41,44,48", "32,35,38");
        group("Header", "41,44,48", "32,35,38");
        group("Tooltip", "41,44,48", "32,35,38", toolTipText);
        file.write("[Colors:Selection]\nBackgroundNormal=61,174,233\nForegroundNormal=252,252,252\n");
        file.close();
        qApp->setProperty(kSchemePath, path);
        // The theme follows the scheme at a change of the palette.
        QPalette palette = m_palette;
        palette.setColor(QPalette::Window, QColor(QStringLiteral("#202326")));
        palette.setColor(QPalette::Base, QColor(QStringLiteral("#141618")));
        palette.setColor(QPalette::Text, QColor(QStringLiteral("#fcfcfc")));
        palette.setColor(QPalette::WindowText, QColor(QStringLiteral("#fcfcfc")));
        QGuiApplication::setPalette(palette);
        m_set = true;
    }
    ~BreezeDarkScheme() {
        qApp->setProperty(kSchemePath, m_before);
        QGuiApplication::setPalette(m_palette);
    }
    Q_DISABLE_COPY_MOVE(BreezeDarkScheme)
    bool isSet() const { return m_set; }

private:
    static constexpr const char *kSchemePath = "KDE_COLOR_SCHEME_PATH";
    QTemporaryDir m_dir;
    QVariant m_before;
    QPalette m_palette;
    bool m_set = false;
};

// Where in the large-font header's cover a text of the title sits, of the
// room it leaves: on two lines in its middle, on one halfway between the
// cover's middle and its foot (NowPlayingPanel's seatAlignment).
qreal titleSeatAlignment(QQuickItem *text) {
    const int lines = std::max(text->property("lineCount").toInt(), text->property("textLineCount").toInt());
    return lines > 1 ? 0.5 : 0.65;
}

} // namespace

class UiMainWindowTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void cleanupTestCase();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void seekTimeBoxGivesWayToAnOpenMenu_data();
    void seekTimeBoxGivesWayToAnOpenMenu();
    void nowPlayingNarrowShowsEveryLineAtAnyFontSize_data();
    void nowPlayingNarrowShowsEveryLineAtAnyFontSize();
    void nowPlayingNarrowBlockIsOneHeightForEveryTrack_data();
    void nowPlayingNarrowBlockIsOneHeightForEveryTrack();
    void nowPlayingHoldsItsHeightOnEveryFrameOfACoverChange_data();
    void nowPlayingHoldsItsHeightOnEveryFrameOfACoverChange();
    void nowPlayingNarrowDetailsKeepTheAlbumPosition();
    void nowPlayingTakesTheNarrowLayoutWhereTheLibraryWouldBeShort_data();
    void nowPlayingTakesTheNarrowLayoutWhereTheLibraryWouldBeShort();
    void showInLibraryBringsThePlayingRowIntoView();
    void showInLibraryOpensTheCollapsedLibraryFolderOfTheTrack();
    void showInLibraryGivesWayToTheUserBrowsingTheLibrary();
    void nowPlayingShowsTheFileNameOfATrackWithoutTitleOrArtist();
    void nowPlayingCoverIsAKeyboardStop();
    void libraryCollapseAllIsEnabledOnlyWithAnExpandedRow();
    void libraryCollapseAllLeavesNoRowDrawn();
    void regionHeadersNameTheRegionAndItsTotals();
    void libraryHeaderSaysItHasNoFolders_data();
    void libraryHeaderSaysItHasNoFolders();
    void selectedQueueRowsNumberIsReadableAsDrawn_data();
    void selectedQueueRowsNumberIsReadableAsDrawn();
    void libraryTreeMarksThePlayingTrackAndItsCollapsedAncestors();
    void collapsedRowNameElidesBeforeTheYear();
    void libraryRowShowsItsCutTitleWholeInItsToolTip();
    void collapsedArtistMarkFollowsTheBackendsGroupingNotItsPath();
    void queueScrollThumbReadsOnTheView_data();
    void queueScrollThumbReadsOnTheView();
    void libraryRingsTheEnterTargetWhileTheQueueIsEmpty();
    void listsRingARowAsTheKeyboardComesIn();
    void tabIntoTheQueueFocusesItsCurrentRow();
    void tabIntoTheLibraryFocusesItsCurrentRow();
    void listsRingTheCurrentRowOnlyForTheKeyboard();
    void unreadableTracksAreMarkedFromTheIssueHistory();
    void aTrackThatFailsToPlayShowsTheWarningWhileCurrent();
    void anUnreadableRowTellsWhyToThePointerAndTheKeyboard();
    void unreadableRowsTellWhatFailedNotWhatPlaybackDid();
    void rowsAreMarkedForATrackThatFailedNotForTheSeverity();
    void narrowWindowAtALargeFontFitsTheQueue();
    void firstRunShowsOneMessage();
    void nothingSaysFirstRunBeforeTheLibraryLoads();
    void queueHeaderHandlesAreOneTabStopBeforeTheRows();
    void tabIntoTheQueueSelectsNothing_data();
    void tabIntoTheQueueSelectsNothing();
    void queueHeaderTotalsReadAlikeInEveryWindow_data();
    void queueHeaderTotalsReadAlikeInEveryWindow();
};

void UiMainWindowTest::initTestCase() {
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

void UiMainWindowTest::init() {
    clearCapturedMessages();
}

void UiMainWindowTest::cleanup() {
    // A window resize below the minimum size: the offscreen platform warns
    // that it does not pass size hints on.
    dropCapturedMessages(offscreenSizeHintsWarning());
    const QString messages = takeCapturedMessagesText();
    QVERIFY2(messages.isEmpty(), qPrintable(messages));
}

void UiMainWindowTest::cleanupTestCase() {
    stopCapturingMessages();
}

void UiMainWindowTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

void UiMainWindowTest::seekTimeBoxGivesWayToAnOpenMenu_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The transport's popups borrow the menu bar's row, so while the menu bar
// is in use they give the row back: with the pointer resting on the seek
// bar under the Playback title, a menu opened from the keyboard (Alt+P)
// hides the time box, which stood over that title, and closed, the box
// shows again; so does the keyboard in the menu bar. A button's tooltip,
// under the band, gives way to an open menu too.
void UiMainWindowTest::seekTimeBoxGivesWayToAnOpenMenu() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    MainWindowFixture fixture(sized(1600, 1000));
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QTRY_COMPARE(paletteOf(window)->property("basePointSize").toReal(), pointSize);
    QObject *bridge = bridgeOf(window);
    QVERIFY(bridge != nullptr);
    bridge->setProperty("durationText", QStringLiteral("03:49"));
    bridge->setProperty("durationSeconds", 229.0);
    // A queue, so Previous can act and take the focus.
    bridge->setProperty("queueLength", 3);
    playTrack(bridge);
    QQuickItem *seek = named(window, "seekSlider");
    QQuickItem *menuBar = named(window, "mainMenuBar");
    QObject *playbackMenu = window->findChild<QObject *>(QStringLiteral("playbackMenu"));
    QObject *tip = window->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QVERIFY(seek && menuBar && playbackMenu && tip);
    QTRY_VERIFY(seek->isEnabled());
    auto *tipBox = tip->property("background").value<QQuickItem *>();
    QVERIFY(tipBox != nullptr);
    QQuickItem *playbackTitle = nullptr;
    for (int i = 0; i < menuBar->property("count").toInt() && playbackTitle == nullptr; ++i) {
        QQuickItem *title = nullptr;
        QVERIFY(QMetaObject::invokeMethod(menuBar, "itemAt", Q_RETURN_ARG(QQuickItem *, title), Q_ARG(int, i)));
        if (title && title->property("menu").value<QObject *>() == playbackMenu) {
            playbackTitle = title;
        }
    }
    QVERIFY(playbackTitle != nullptr);
    const QRectF bar = sceneRect(seek);
    const QRectF titleRect = sceneRect(playbackTitle);
    const QPoint at = QPointF(std::max(bar.left() + 4, titleRect.center().x()), bar.center().y()).toPoint();
    QTest::mouseMove(window, at);
    QTRY_VERIFY(tip->property("opened").toBool());
    QVERIFY2(sceneRect(tipBox).intersects(titleRect),
             qPrintable(describeRect(sceneRect(tipBox)) + QStringLiteral(", the title ") + describeRect(titleRect)));

    QTest::keyClick(window, Qt::Key_P, Qt::AltModifier);
    QTRY_VERIFY(playbackMenu->property("opened").toBool());
    QTRY_VERIFY2(!tip->property("visible").toBool(),
                 qPrintable(QStringLiteral("the box ") + describeRect(sceneRect(tipBox)) + QStringLiteral(" over ")
                            + describeRect(titleRect)));

    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!playbackMenu->property("visible").toBool());
    QTRY_VERIFY(tip->property("opened").toBool());

    // And while the keyboard is in the menu bar with no menu open.
    menuBar->forceActiveFocus(Qt::ShortcutFocusReason);
    QTRY_VERIFY(menuBar->hasActiveFocus());
    QTRY_VERIFY2(!tip->property("visible").toBool(),
                 qPrintable(QStringLiteral("the box ") + describeRect(sceneRect(tipBox))));
    seek->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(!menuBar->hasActiveFocus());
    QTRY_VERIFY(tip->property("opened").toBool());

    // The buttons' tooltips give way too: Previous's, under the band,
    // while the File menu is open.
    QQuickItem *previous = named(window, "transportButton_previous");
    QObject *fileMenu = window->findChild<QObject *>(QStringLiteral("fileMenu"));
    QVERIFY(previous && fileMenu);
    QObject *previousTip = previous->findChild<QObject *>(QStringLiteral("transportButtonToolTip"));
    QVERIFY(previousTip != nullptr);
    // Hover as on the desktop, which the offscreen platform's hints leave off.
    previous->setProperty("hoverEnabled", true);
    QTest::mouseMove(window, sceneRect(previous).center().toPoint());
    QTRY_VERIFY(previousTip->property("opened").toBool());
    QTest::keyClick(window, Qt::Key_F, Qt::AltModifier);
    QTRY_VERIFY(fileMenu->property("opened").toBool());
    QTRY_VERIFY(!previousTip->property("visible").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!fileMenu->property("visible").toBool());
    QTRY_VERIFY(previousTip->property("opened").toBool());

    // And while the pointer is on a title, with no menu open: the time box,
    // which a held arrow key shows at the playhead near the bar's start,
    // under the titles, goes while the pointer rests on a title past it,
    // which the backdrop hid with every other title, and its backdrop goes
    // at once, so the title shows as the pointer meets it; both come back
    // as the pointer leaves the menu bar. The backdrop takes no input: a
    // click there opens the menu under it, and a click on the last title,
    // far from the box, opens its own.
    const QPoint away(sceneRect(seek).center().x(), sceneRect(menuBar).bottom() + 200);
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!tip->property("visible").toBool());
    auto *backdrop = window->findChild<QQuickItem *>(QStringLiteral("transportLaneBackdrop"));
    QVERIFY(backdrop != nullptr);
    QTRY_VERIFY(!backdrop->isVisible());
    seek->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyPress(window, Qt::Key_Right);
    QTRY_VERIFY(tip->property("opened").toBool());
    QTRY_VERIFY(backdrop->isVisible() && backdrop->opacity() == 1.0);
    // The first title the box leaves room beside.
    QQuickItem *besideTitle = nullptr;
    for (int i = 0; i < menuBar->property("count").toInt() && besideTitle == nullptr; ++i) {
        QQuickItem *title = nullptr;
        QVERIFY(QMetaObject::invokeMethod(menuBar, "itemAt", Q_RETURN_ARG(QQuickItem *, title), Q_ARG(int, i)));
        if (title && sceneRect(title).right() - 2 > sceneRect(tipBox).right() + 4) {
            besideTitle = title;
        }
    }
    QVERIFY(besideTitle != nullptr);
    QObject *besideMenu = besideTitle->property("menu").value<QObject *>();
    QVERIFY(besideMenu != nullptr);
    const QRectF besideRect = sceneRect(besideTitle);
    const QPoint besideBox(std::max(sceneRect(tipBox).right() + 4, besideRect.left() + 2), besideRect.center().y());
    QVERIFY2(sceneRect(backdrop).contains(besideBox),
             qPrintable(describeRect(sceneRect(tipBox)) + QStringLiteral(", the title ") + describeRect(besideRect)));
    QTest::mouseMove(window, besideBox);
    QTRY_VERIFY(besideTitle->property("hovered").toBool());
    QVERIFY(!backdrop->isVisible());
    QVERIFY(!besideMenu->property("visible").toBool());
    QTRY_VERIFY(!tip->property("visible").toBool());
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!besideTitle->property("hovered").toBool());
    QTRY_VERIFY(tip->property("opened").toBool());
    QTRY_COMPARE(tip->property("opacity").toReal(), 1.0);
    QTRY_VERIFY(backdrop->isVisible() && backdrop->opacity() == 1.0);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, besideBox);
    QTRY_VERIFY(besideMenu->property("opened").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!besideMenu->property("visible").toBool());
    QTest::keyRelease(window, Qt::Key_Right);

    QQuickItem *lastTitle = nullptr;
    QVERIFY(QMetaObject::invokeMethod(menuBar, "itemAt", Q_RETURN_ARG(QQuickItem *, lastTitle),
                                      Q_ARG(int, menuBar->property("count").toInt() - 1)));
    QVERIFY(lastTitle != nullptr);
    QObject *lastMenu = lastTitle->property("menu").value<QObject *>();
    QVERIFY(lastMenu != nullptr);
    QTest::mouseMove(window, away);
    // The keyboard's focus back on the bar, a key held again.
    seek->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(seek->hasActiveFocus());
    QTest::keyPress(window, Qt::Key_Right);
    QTRY_VERIFY(tip->property("opened").toBool());
    QTRY_VERIFY(backdrop->isVisible() && backdrop->opacity() == 1.0);
    const QPoint onLastTitle = sceneRect(lastTitle).center().toPoint();
    QVERIFY2(!sceneRect(tipBox).adjusted(-4, -4, 4, 4).intersects(sceneRect(lastTitle))
                 && sceneRect(backdrop).contains(onLastTitle),
             qPrintable(describeRect(sceneRect(lastTitle)) + QStringLiteral(", the backdrop ")
                        + describeRect(sceneRect(backdrop))));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, onLastTitle);
    QTRY_VERIFY(lastMenu->property("opened").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!lastMenu->property("visible").toBool());
    QTest::keyRelease(window, Qt::Key_Right);

    // From the pointer's time box at the bar's start, across the last
    // title, onto the empty chrome past it: the backdrop gives way as the
    // title is reached and stays gone, as no box is left in the lane (it
    // went on fading out under the title and showed again past it).
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!tip->property("visible").toBool());
    QTest::mouseMove(window, QPointF(bar.left() + 2, bar.center().y()).toPoint());
    QTRY_COMPARE(tip->property("opacity").toReal(), 1.0);
    QTRY_COMPARE(backdrop->opacity(), 1.0);
    QTest::mouseMove(window, onLastTitle);
    QTRY_VERIFY(lastTitle->property("hovered").toBool());
    QVERIFY(!backdrop->isVisible());
    QCOMPARE(backdrop->opacity(), 0.0);
    QTest::mouseMove(window, QPointF(sceneRect(menuBar).right() - 20, sceneRect(menuBar).center().y()).toPoint());
    QTRY_VERIFY(!lastTitle->property("hovered").toBool());
    QVERIFY(!backdrop->isVisible());
    QTest::qWait(50);
    QVERIFY(!backdrop->isVisible());

    // A drag of the seek bar holds the backdrop from its press to its
    // release, past the last title and back (it faded out as the time box
    // crossed the last title, and in again on its way back). Let go past
    // the titles, it goes. A drag from past the titles holds it at once.
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!tip->property("visible").toBool());
    QTRY_VERIFY(!backdrop->isVisible());
    const qreal titlesEnd = sceneRect(lastTitle).right();
    const qreal pastTitles = std::min(bar.right() - 2, titlesEnd + 200);
    QVERIFY(pastTitles > titlesEnd + 100);
    qreal least = 1.0;
    const QMetaObject::Connection opacityWatch = connect(backdrop, &QQuickItem::opacityChanged, backdrop, [&]() {
        least = std::min(least, backdrop->isVisible() ? backdrop->opacity() : 0.0);
    });
    const QMetaObject::Connection visibleWatch = connect(backdrop, &QQuickItem::visibleChanged, backdrop, [&]() {
        least = std::min(least, backdrop->isVisible() ? backdrop->opacity() : 0.0);
    });
    auto unwatch = qScopeGuard([&]() {
        disconnect(opacityWatch);
        disconnect(visibleWatch);
    });
    const auto dragTo = [&](qreal x) {
        QTest::mouseMove(window, QPointF(x, bar.center().y()).toPoint());
        return backdrop->property("held").toBool();
    };
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, QPointF(bar.left() + 2, bar.center().y()).toPoint());
    QVERIFY(seek->property("pressed").toBool());
    QVERIFY(backdrop->property("held").toBool());
    QTRY_COMPARE(backdrop->opacity(), 1.0);
    least = 1.0;
    for (qreal x = bar.left() + 2; x < pastTitles; x += 40) {
        QVERIFY2(dragTo(x), qPrintable(QStringLiteral("let go at %1").arg(x)));
    }
    QVERIFY(dragTo(pastTitles));
    QTRY_VERIFY(sceneRect(tipBox).left() > titlesEnd + 4);
    QVERIFY(backdrop->property("held").toBool());
    QVERIFY(dragTo(titlesEnd - 40));
    QVERIFY(dragTo(pastTitles));
    QTRY_VERIFY(sceneRect(tipBox).left() > titlesEnd + 4);
    QVERIFY2(least >= 0.99, qPrintable(QStringLiteral("the backdrop at %1 during the drag").arg(least)));
    unwatch.dismiss();
    disconnect(opacityWatch);
    disconnect(visibleWatch);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, QPointF(pastTitles, bar.center().y()).toPoint());
    QTRY_VERIFY(!seek->property("pressed").toBool());
    QVERIFY(!backdrop->property("held").toBool());
    QTRY_VERIFY(!backdrop->isVisible());
    const qreal farRight = bar.right() - 2;
    QTest::mouseMove(window, QPointF(farRight, bar.center().y()).toPoint());
    QTRY_VERIFY(sceneRect(tipBox).left() > titlesEnd + 4);
    QTRY_VERIFY(!backdrop->isVisible());
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, QPointF(farRight, bar.center().y()).toPoint());
    QVERIFY(seek->property("pressed").toBool());
    QVERIFY(backdrop->property("held").toBool());
    QTRY_VERIFY(backdrop->isVisible() && backdrop->opacity() == 1.0);
    QVERIFY(sceneRect(backdrop).contains(sceneRect(lastTitle).center()));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, QPointF(farRight, bar.center().y()).toPoint());
    QTRY_VERIFY(!backdrop->property("held").toBool());
    QTRY_VERIFY(!backdrop->isVisible());
}

void UiMainWindowTest::nowPlayingNarrowShowsEveryLineAtAnyFontSize_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<QString>("arrangement");
    QTest::addColumn<qreal>("coverSide");
    // Beside the cover, which fills the block where the lines keep a dozen
    // characters beside it (0: the block's height less the seam), and is
    // 96 px where they would not.
    QTest::newRow("10 pt") << 10.0 << QStringLiteral("beside") << 0.0;
    QTest::newRow("14 pt") << 14.0 << QStringLiteral("beside") << 96.0;
    QTest::newRow("18 pt") << 18.0 << QStringLiteral("stacked") << 96.0;
    // (-1: two lines of the title.)
    QTest::newRow("24 pt") << 24.0 << QStringLiteral("header") << -1.0;
}

// In a narrow window, at any font size, the now-playing lines all show,
// each with at least 8 characters of its text (24 pt in 1000 by 720 too),
// the artist and the album on lines of their own: beside the cover, the
// block as tall as the 96 px cover or as its lines, whichever is taller,
// the cover filling it where the lines keep a dozen characters beside it;
// under the 96 px cover, on the whole width, once the room beside it is
// under about 12 characters; and with a large font, the header: the title
// beside a cover two of its lines high, the artist and the album under it
// on the whole width, and no details. Then 12 px and the seam before the
// library.
void UiMainWindowTest::nowPlayingNarrowShowsEveryLineAtAnyFontSize() {
    QFETCH(qreal, pointSize);
    QFETCH(QString, arrangement);
    QFETCH(qreal, coverSide);
    const bool stacked = arrangement == QStringLiteral("stacked");
    const bool headerRow = arrangement == QStringLiteral("header");
    const ScopedApplicationFont font(pointSize);
    MainWindowFixture fixture(sized(1000, 720));
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QTRY_COMPARE(paletteOf(window)->property("basePointSize").toReal(), pointSize);
    QObject *bridge = bridgeOf(window);
    playTrack(bridge);
    bridge->setProperty("currentTrackTitle", QStringLiteral("Lantern Signal"));
    QQuickItem *panel = named(window, "nowPlayingPanel");
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("narrow"));
    QCOMPARE(panel->property("narrowStacked").toBool(), stacked);
    QCOMPARE(panel->property("largeHeader").toBool(), headerRow);
    QCOMPARE(panel->property("narrowBeside").toBool(), arrangement == QStringLiteral("beside"));
    QQuickItem *cover = named(window, "nowPlayingCover");
    QQuickItem *seam = named(window, "nowPlayingSeam");
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *title = named(window, "nowPlayingNarrowTitle");
    QQuickItem *artist = named(window, "nowPlayingNarrowArtist");
    QQuickItem *album = named(window, "nowPlayingNarrowAlbum");
    QQuickItem *details = named(window, "nowPlayingNarrowDetails");
    QVERIFY(cover && seam && header && title && artist && album && details);
    QVERIFY(grown(window));
    QVERIFY(settled(panel));
    QTRY_VERIFY(QQuickTest::qWaitForPolish(window));
    if (coverSide == 0.0) {
        coverSide = panel->height() - 1;
    } else if (coverSide < 0) {
        const QFontMetricsF titleMetrics(title->property("font").value<QFont>());
        coverSide = panel->property("headerCoverSize").toReal();
        // Two lines of the title, never under 96 px (at the base size in a
        // 360 px sidebar, 96 px).
        QVERIFY2(coverSide >= 96.0 && std::abs(coverSide - std::max(96.0, 2 * titleMetrics.height())) <= 6.0,
                 qPrintable(QString::number(coverSide)));
    }
    QTRY_COMPARE(cover->width(), coverSide);
    QCOMPARE(cover->height(), coverSide);
    // The artist and the album, each on its own line, laid out for the
    // font, one under the other.
    QCOMPARE(artist->property("text").toString(), QStringLiteral("The Quiet Meridian"));
    QVERIFY(album->property("text").toString().startsWith(QStringLiteral("Small Hours")));
    QTRY_VERIFY(sceneRect(artist).top() >= sceneRect(title).bottom()
                && sceneRect(album).top() >= sceneRect(artist).bottom()
                && (headerRow || sceneRect(details).top() >= sceneRect(album).bottom()));
    const QRectF tile = sceneRect(cover);
    const QRectF block = sceneRect(panel);
    QCOMPARE(tile.topLeft(), coverCorner(panel));
    // The header leaves the details to the tooltip.
    QCOMPARE(details->isVisible(), !headerRow);
    const QList<QQuickItem *> lines = headerRow ? QList<QQuickItem *>{title, artist, album}
                                                : QList<QQuickItem *>{title, artist, album, details};

    qreal bottom = 0;
    for (QQuickItem *line : lines) {
        const QByteArray name = line->objectName().toLatin1();
        QVERIFY2(shown(line), name);
        const QRectF rect = sceneRect(line);
        const QString text = line->property("text").toString();
        QVERIFY2(!text.isEmpty(), name);
        // In the panel, clear of the cover, with its font's height; the
        // large-font header's title to 8 px from its right side.
        const qreal end = line == title && panel->property("largeHeader").toBool() ? 8 : 12;
        QVERIFY2(rect.left() >= block.left() + 12 && rect.right() <= block.right() - end, name);
        QVERIFY2(!rect.intersects(tile), name);
        QVERIFY2(rect.height() >= QFontMetricsF(line->property("font").value<QFont>()).height() - 1, name);
        if (stacked) {
            QVERIFY2(rect.top() >= tile.bottom() + 12, name);
            QCOMPARE(rect.left(), block.left() + 12);
        } else if (headerRow && line != title) {
            // Under the header, 12 px under the cover, at the inset, on the
            // whole width.
            QVERIFY2(rect.top() >= tile.bottom() + 8, name);
            QCOMPARE(rect.left(), block.left() + 12);
            QCOMPARE(rect.width(), block.width() - 24);
        } else {
            // 12 px after the cover, in the header too.
            QCOMPARE(rect.left(), tile.right() + 12);
        }
        // Whole, or at least 8 characters of it and the ellipsis.
        const QFontMetricsF metrics(line->property("font").value<QFont>());
        QVERIFY2(metrics.horizontalAdvance(text) <= rect.width()
                     || metrics.horizontalAdvance(text.left(8) + QStringLiteral("…")) <= rect.width(),
                 qPrintable(QStringLiteral("%1: %2 in %3 px").arg(line->objectName(), text).arg(rect.width())));
        bottom = std::max(bottom, rect.bottom());
    }
    // The seam 12 px or more under the lowest of them, and under the cover
    // but where the cover fills the block beside the lines, flush with the
    // seam: the block keeps the room of a title on two lines, whatever the
    // track.
    const bool fillsBlock = arrangement == QStringLiteral("beside") && coverSide > 96.0;
    QTRY_VERIFY(sceneRect(seam).top() - bottom >= (fillsBlock ? 6.0 : 12.0) - 0.5);
    if (fillsBlock) {
        // A title on one line and the three under it centred on the cover,
        // as far as the room for a title's second line lets them (10 px
        // down, they had some 14 px over and 36 under).
        const qreal above = sceneRect(title).top() - tile.top();
        const qreal below = tile.bottom() - sceneRect(details).bottom();
        QVERIFY2(above > 10.0 && below - above <= 14.0 && below >= above - 1.0,
                 qPrintable(QStringLiteral("%1 over and %2 under").arg(above).arg(below)));
        QCOMPARE(tile.bottom(), sceneRect(seam).top());
    } else {
        QVERIFY(sceneRect(seam).top() - tile.bottom() >= 12.0);
    }
    QCOMPARE(sceneRect(seam).bottom(), sceneRect(header).top());
    const qreal seamAt = sceneRect(seam).top();
    if (headerRow) {
        // The cover the panel's 12 px inset in from its corner, the title
        // within it, a title on one line halfway between its middle and
        // its foot; the artist
        // the panel's 12 px inset under the cover and at that inset, lined
        // up with the cover, the album 4 px under it, then 12 px.
        const QRectF titleRect = sceneRect(title);
        QCOMPARE(sceneRect(artist).left(), tile.left());
        QCOMPARE(tile.topLeft(), block.topLeft() + QPointF(12, 12));
        const qreal seatedTop = tile.top()
            + std::floor(std::max(0.0, tile.height() - titleRect.height()) * titleSeatAlignment(title));
        QVERIFY2(std::abs(titleRect.top() - seatedTop) <= 1.0 && titleRect.top() >= tile.top()
                     && titleRect.bottom() <= tile.bottom(),
                 qPrintable(QStringLiteral("%1 to %2 by %3 to %4").arg(titleRect.top()).arg(titleRect.bottom())
                                .arg(tile.top()).arg(tile.bottom())));
        QTRY_COMPARE(sceneRect(artist).top(), tile.bottom() + 12);
        QCOMPARE(sceneRect(album).top(), sceneRect(artist).bottom() + 4);
        QCOMPARE(seamAt - sceneRect(album).bottom(), 12.0);
        return;
    }
    if (!stacked) {
        // Beside the cover, the title 4 px over the artist (at 2 px it ran
        // into the small lines), and the block no taller for it.
        QCOMPARE(sceneRect(artist).top() - sceneRect(title).bottom(), 4.0);
        return;
    }

    // Under the cover, the lines are 4 px apart, and a title too long for
    // one line wraps onto a second rather than be cut off; under a title
    // on one line, an artist too long for one does, or else an album; the
    // details stay on one line. The block keeps its height.
    const auto lineText = [](QQuickItem *line) {
        return itemNamed(line, line->objectName());
    };
    const auto gapsAreFour = [&]() {
        const auto four = [](qreal gap) { return std::abs(gap - 4.0) < 0.01; };
        return four(sceneRect(artist).top() - sceneRect(title).bottom())
            && four(sceneRect(album).top() - sceneRect(artist).bottom())
            && four(sceneRect(details).top() - sceneRect(album).bottom());
    };
    QTRY_VERIFY(gapsAreFour());
    for (QQuickItem *line : {title, artist, album, details}) {
        QCOMPARE(lineText(line) != nullptr ? lineText(line)->property("lineCount").toInt() : 0, 1);
    }
    const auto wraps = [&](QQuickItem *line) {
        QQuickItem *text = lineText(line);
        QVERIFY(text != nullptr);
        QTRY_COMPARE(text->property("lineCount").toInt(), 2);
        QTRY_VERIFY2(!line->property("elided").toBool(), qPrintable(line->objectName()));
        const QFontMetricsF metrics(text->property("font").value<QFont>());
        // (Text lays a line out on whole pixels, up to one under the
        // font's height.)
        QTRY_VERIFY2(line->height() >= 2 * metrics.height() - 2, qPrintable(line->objectName()));
    };
    const auto gapsText = [&]() {
        return QStringLiteral("%1 %2 %3").arg(sceneRect(artist).top() - sceneRect(title).bottom())
            .arg(sceneRect(album).top() - sceneRect(artist).bottom()).arg(sceneRect(details).top() - sceneRect(album).bottom());
    };
    const auto blockKept = [&]() {
        QVERIFY(settled(panel));
        QTRY_VERIFY2(gapsAreFour(), qPrintable(gapsText()));
        QVERIFY(QQuickTest::qWaitForPolish(window));
        QCOMPARE(sceneRect(seam).top(), seamAt);
        QVERIFY(sceneRect(seam).top() - sceneRect(details).bottom() >= 12.0);
        QCOMPARE(sceneRect(seam).bottom(), sceneRect(header).top());
    };
    bridge->setProperty("currentTrackArtist", QStringLiteral("The Quiet Meridian Chamber Ensemble"));
    wraps(artist);
    blockKept();
    // Under a title on two lines, the artist takes one, elided, with the
    // whole of it in the tooltip.
    bridge->setProperty("currentTrackTitle", QStringLiteral("Lantern Signal Over Harbour"));
    wraps(title);
    QTRY_COMPARE(lineText(artist)->property("lineCount").toInt(), 1);
    QTRY_VERIFY(artist->property("elided").toBool());
    QVERIFY(panel->property("textTruncated").toBool());
    blockKept();
    // A long album wraps under a title and an artist on one line each, its
    // year onto the second line with its end, rather than keep a fifth of
    // its text.
    bridge->setProperty("currentTrackTitle", QStringLiteral("Lantern Signal"));
    bridge->setProperty("currentTrackArtist", QStringLiteral("The Quiet Meridian"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Small Hours at the Harbour"));
    QTRY_COMPARE(lineText(album)->property("lineCount").toInt(), 2);
    QTRY_VERIFY(!album->property("elided").toBool());
    QVERIFY(lineText(album)->property("wholeText").toString().endsWith(QStringLiteral(" · 2005")));
    blockKept();
    // A title too long even for two lines is cut off at the second's end.
    bridge->setProperty("currentTrackTitle", QStringLiteral("A Remarkably Long Track Title ").repeated(4));
    QTRY_VERIFY(title->property("elided").toBool());
    QCOMPARE(lineText(title)->property("lineCount").toInt(), 2);
}

void UiMainWindowTest::nowPlayingNarrowBlockIsOneHeightForEveryTrack_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("windowWidth");
    QTest::addColumn<int>("windowHeight");
    QTest::addColumn<QString>("arrangement");
    QTest::newRow("beside, default font, 1000x720") << 10.0 << 1000 << 720 << QStringLiteral("beside");
    QTest::newRow("beside, 12 pt, 1000x720") << 12.0 << 1000 << 720 << QStringLiteral("beside");
    QTest::newRow("beside, 14 pt, 1000x720") << 14.0 << 1000 << 720 << QStringLiteral("beside");
    // In a 270 px sidebar, too narrow for the title beside the header's
    // cover. At 16 pt, too, in the 267 px the queue's least width leaves,
    // its gaps holding the column handles' focus frame 4 px clear of the
    // labels.
    QTest::newRow("stacked, 18 pt, 1000x720") << 18.0 << 1000 << 720 << QStringLiteral("stacked");
    QTest::newRow("stacked, 16 pt, 1000x720") << 16.0 << 1000 << 720 << QStringLiteral("stacked");
    QTest::newRow("header, 24 pt, 1000x720") << 24.0 << 1000 << 720 << QStringLiteral("header");
    QTest::newRow("compact, default font, 1600x700") << 10.0 << 1600 << 700 << QStringLiteral("compact");
    QTest::newRow("header, 24 pt, 1600x1000") << 24.0 << 1600 << 1000 << QStringLiteral("header");
}

// The narrow block is one height for every track, in each of its
// arrangements, so a track change never moves the library (at 24 pt in a
// 1000 by 720 window the lines under the cover took as many lines as the
// track's text needed, and a longer title moved the library's header by
// 28 px): an untagged track's, a title's alone, a common one's and those
// with a long title, artist or album take the same height, the lines that
// wrap wrapping within the room the block keeps for them.
void UiMainWindowTest::nowPlayingNarrowBlockIsOneHeightForEveryTrack() {
    QFETCH(qreal, pointSize);
    QFETCH(int, windowWidth);
    QFETCH(int, windowHeight);
    QFETCH(QString, arrangement);
    const ScopedApplicationFont font(pointSize);
    MainWindowFixture fixture(sized(windowWidth, windowHeight));
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QTRY_COMPARE(paletteOf(window)->property("basePointSize").toReal(), pointSize);
    QObject *bridge = bridgeOf(window);
    QQuickItem *panel = named(window, "nowPlayingPanel");
    QQuickItem *header = named(window, "libraryHeader");
    QQuickItem *seam = named(window, "nowPlayingSeam");
    QQuickItem *details = named(window, "nowPlayingNarrowDetails");
    QVERIFY(panel && header && seam && details);
    playTrack(bridge);
    QVERIFY(grown(window));
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("narrow"));
    QCOMPARE(panel->property("narrowStacked").toBool(), arrangement == QStringLiteral("stacked"));
    QCOMPARE(panel->property("compactLayout").toBool(),
             (arrangement == QStringLiteral("compact") || arrangement == QStringLiteral("header"))
                 && !panel->property("narrow").toBool());
    QCOMPARE(panel->property("largeHeader").toBool(), arrangement == QStringLiteral("header"));
    QCOMPARE(panel->property("narrowBeside").toBool(), arrangement == QStringLiteral("beside"));
    // The lines laid out (the column places them when it is polished),
    // the block at the height they give it, and the sidebar at that.
    const auto settle = [&]() {
        QVERIFY(settled(panel));
        QVERIFY(QQuickTest::qWaitForPolish(window));
        QTRY_COMPARE(panel->height(), panel->implicitHeight());
        QVERIFY(QQuickTest::qWaitForPolish(window));
    };
    settle();
    if (QTest::currentTestFailed()) {
        return;
    }
    const auto sample = [&]() {
        return QStringLiteral("panel %1 px, library header at %2").arg(panel->height()).arg(sceneRect(header).top());
    };
    const QString common = sample();
    // The large-font header's block, from the fonts alone: its cover, in
    // the panel's corner, as high as two lines of the title and never under
    // 96 px, 12 px, the artist and the album, 4 px apart, and the details
    // as far under them where the sidebar has the height for them (they
    // give way to the library where it has not), then 12 px and the seam.
    if (arrangement == QStringLiteral("header")) {
        QQuickItem *title = named(window, "nowPlayingNarrowTitle");
        const qreal titleLine = QFontMetricsF(title->property("font").value<QFont>()).height();
        const qreal side = panel->property("headerCoverSize").toReal();
        QVERIFY2(side >= 96.0 && side >= std::round(2 * titleLine) - 1 && side <= std::max(96.0, 2 * titleLine + 6),
                 qPrintable(QStringLiteral("%1 for a title line of %2").arg(side).arg(titleLine)));
        QCOMPARE(named(window, "nowPlayingCover")->width(), side);
        const qreal smallLine = named(window, "nowPlayingNarrowAlbum")->height();
        const int lines = panel->property("headerDetails").toBool() ? 3 : 2;
        QCOMPARE(panel->height(), 12 + side + 12 + lines * smallLine + (lines - 1) * 4 + 12 + 1);
        QCOMPARE(panel->height(), panel->property("largeHeaderHeight").toReal() + 12 + 1);
        QCOMPARE(details->isVisible(), lines == 3);
    }
    // Ranked in every arrangement: the artist primary, the album secondary
    // (both primary, they read as one name that wrapped), the details
    // tertiary.
    QCOMPARE(colorOf(named(window, "nowPlayingNarrowArtist")), tokenHex(window, "text"));
    QCOMPARE(colorOf(named(window, "nowPlayingNarrowAlbum")), tokenHex(window, "textSecondary"));
    QCOMPARE(colorOf(details), tokenHex(window, "textTertiary"));
    QVERIFY(tokenHex(window, "textSecondary") != tokenHex(window, "text"));
    // The lines stay in the block, 12 px or more over the seam, or 6 beside
    // a cover that fills the block, whose middle they keep to; and their
    // top is the same for every track, so a track change moves no title.
    const qreal coverSide = named(window, "nowPlayingCover")->width();
    const bool fillsBlock = arrangement == QStringLiteral("beside") && coverSide > 96.0;
    const qreal leastFoot = fillsBlock ? 5.0 : 11.0;
    QQuickItem *titleLine = named(window, "nowPlayingNarrowTitle");
    const qreal titleTop = sceneRect(titleLine).top();
    // The lowest line: the details, or under the header the album.
    QQuickItem *lowest = arrangement == QStringLiteral("header") ? named(window, "nowPlayingNarrowAlbum") : details;
    const auto linesInside = [&]() {
        return sceneRect(seam).top() - sceneRect(lowest).bottom() >= leastFoot
            && (!fillsBlock || sceneRect(titleLine).top() == titleTop);
    };
    QVERIFY(linesInside());

    // Under the cover, a title on one line leaves its second line to the
    // artist, or else to the album, which wrap into it.
    const bool stacked = arrangement == QStringLiteral("stacked");
    QQuickItem *artist = named(window, "nowPlayingNarrowArtist");
    QQuickItem *album = named(window, "nowPlayingNarrowAlbum");
    QVERIFY(artist && album);
    struct Track {
        const char *name;
        std::function<void()> set;
        QQuickItem *wraps = nullptr;
    };
    const QString longTitle = QStringLiteral("Lantern Signal Over The Harbour At Night");
    const QString longArtist = QStringLiteral("The Quiet Meridian Chamber Ensemble Of The North");
    const QString longAlbum = QStringLiteral("Small Hours at the Harbour Before the Morning Tide");
    const auto playWith = [&](std::initializer_list<std::pair<const char *, QString>> tags) {
        playTrack(bridge);
        for (const auto &[property, value] : tags) {
            bridge->setProperty(property, value);
        }
    };
    const QList<Track> tracks{
        {"untagged", [&]() { clearTrackTags(bridge); }},
        {"title alone",
         [&]() {
             clearTrackTags(bridge);
             bridge->setProperty("currentTrackTitle", QStringLiteral("Morning Tide Field"));
         }},
        {"long title", [&]() { playWith({{"currentTrackTitle", longTitle}}); }},
        {"long artist", [&]() { playWith({{"currentTrackArtist", longArtist}}); }},
        {"long album", [&]() { playWith({{"currentTrackAlbum", longAlbum}}); }},
        {"short title, long artist",
         [&]() {
             playWith({{"currentTrackTitle", QStringLiteral("Tide")},
                       {"currentTrackArtist", QStringLiteral("The Quiet Meridian Chamber Ensemble")}});
         },
         stacked ? artist : nullptr},
        {"short title, long album",
         [&]() {
             playWith({{"currentTrackTitle", QStringLiteral("Tide")},
                       {"currentTrackAlbum", QStringLiteral("Small Hours at the Harbour")}});
         },
         stacked ? album : nullptr},
        {"all long",
         [&]() {
             playWith({{"currentTrackTitle", longTitle.repeated(2)},
                       {"currentTrackArtist", longArtist.repeated(2)},
                       {"currentTrackAlbum", longAlbum.repeated(2)}});
         }},
        {"no cover", [&]() { playWith({{"currentTrackCoverPath", QString()}}); }},
        {"common again", [&]() { playTrack(bridge); }},
    };
    for (const Track &track : tracks) {
        track.set();
        settle();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY2(sample() == common,
                 qPrintable(QStringLiteral("%1: %2, a common track's %3")
                                .arg(QString::fromLatin1(track.name), sample(), common)));
        QVERIFY2(linesInside(), track.name);
        if (track.wraps != nullptr) {
            QVERIFY2(track.wraps->property("lineCount").toInt() == 2, track.name);
            QVERIFY2(!track.wraps->property("elided").toBool(), track.name);
        }
    }

    // The large-font header's title, cut off on its second line, reads
    // whole.
    if (arrangement == QStringLiteral("header")) {
        const QString cutTitle = longTitle.repeated(3);
        playWith({{"currentTrackTitle", cutTitle}});
        QTRY_VERIFY(titleLine->property("elided").toBool());
        QCOMPARE(titleLine->property("lineCount").toInt(), 2);
        QCOMPARE(QQmlProperty(titleLine, QStringLiteral("Accessible.name"), qmlContext(titleLine)).read().toString(),
                 cutTitle);
    }

    // A long album cut off keeps its year whole after the ellipsis, within
    // the inset, and reads whole (on one line a long album was cut off and
    // its year lost).
    if (arrangement == QStringLiteral("compact")) {
        const QString cutAlbum = QStringLiteral("A Remarkably Long Album Title That Runs On ").repeated(3).trimmed();
        playWith({{"currentTrackAlbum", cutAlbum}});
        QTRY_VERIFY(album->property("elided").toBool());
        QCOMPARE(album->property("wholeText").toString(), cutAlbum + QStringLiteral(" · 2005"));
        QQuickItem *tail = itemNamed(album, QStringLiteral("nowPlayingLineTail"));
        QVERIFY(tail != nullptr);
        QTRY_VERIFY(shown(tail));
        QCOMPARE(tail->property("text").toString(), QStringLiteral(" · 2005"));
        QVERIFY2(sceneRect(tail).right() <= sceneRect(panel).right() - 12 + 1,
                 qPrintable(QStringLiteral("%1 past %2").arg(sceneRect(tail).right()).arg(sceneRect(panel).right() - 12)));
        QCOMPARE(QQmlProperty(album, QStringLiteral("Accessible.name"), qmlContext(album)).read().toString(),
                 cutAlbum + QStringLiteral(" · 2005"));

        // An album that fills its first line: the year at the start of the
        // next, without the separator before it (a line that started
        // "· 2005" read as a stray mark), and the details under it.
        const QFontMetricsF metrics(album->property("font").value<QFont>());
        const qreal width = album->width();
        QString filling = QStringLiteral("Harbour");
        for (const QString &word : {QStringLiteral(" Harbour"), QStringLiteral(" i")}) {
            while (metrics.horizontalAdvance(filling + word) < width - 2) {
                filling += word;
            }
        }
        QVERIFY(metrics.horizontalAdvance(filling + QStringLiteral(" · 2005")) > width);
        playWith({{"currentTrackAlbum", filling}});
        QTRY_COMPARE(album->property("text").toString(), filling);
        QTRY_COMPARE(album->property("lineCount").toInt(), 1);
        QVERIFY(!album->property("elided").toBool());
        QTRY_COMPARE(tail->property("text").toString(), QStringLiteral("2005"));
        QVERIFY(shown(tail));
        QCOMPARE(sceneRect(tail).left(), sceneRect(album).left());
        QTRY_VERIFY(sceneRect(tail).top() >= sceneRect(album).bottom() - 1);
        QTRY_VERIFY(sceneRect(details).top() >= sceneRect(tail).bottom());
        // Within the block, which keeps its height.
        settle();
        QCOMPARE(sample(), common);
    }
}

void UiMainWindowTest::nowPlayingHoldsItsHeightOnEveryFrameOfACoverChange_data() {
    QTest::addColumn<bool>("narrow");
    QTest::addColumn<bool>("dark");
    QTest::addColumn<qreal>("pointSize");
    // The wide layout, the narrow one beside the cover, and the large-font
    // header in a narrow sidebar and, with its details line, in a tall
    // window.
    QTest::newRow("1600x1000, light, default font") << false << false << 0.0;
    QTest::newRow("1000x720, dark, default font") << true << true << 0.0;
    QTest::newRow("1000x720, light, 24 pt") << true << false << 24.0;
    QTest::newRow("1600x1000, dark, 24 pt") << false << true << 24.0;
}

// The now-playing panel is one height, and the library under it in one
// place, on every frame drawn while a cover goes or comes, as the stand-in
// and the cover cross-fade: for the playing track and for a track without
// one after a track with one, and back, in the wide layout and the narrow
// one, at any font size. Once grown, the panel is as high as its layout
// (the growth's last step reached the sidebar a frame late, and a panel
// read in between was 1 px short of it).
void UiMainWindowTest::nowPlayingHoldsItsHeightOnEveryFrameOfACoverChange() {
    const KeepKirigamiDurations kirigamiDurations;
    QFETCH(bool, narrow);
    QFETCH(bool, dark);
    QFETCH(qreal, pointSize);
    const auto restorePalette = useDarkPalette(dark);
    const ScopedApplicationFont font(pointSize);
    MainWindowFixture fixture(narrow ? sized(1000, 720) : sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QQuickItem *panel = named(window, "nowPlayingPanel");
    QQuickItem *cover = named(window, "nowPlayingCover");
    QQuickItem *header = named(window, "libraryHeader");
    QVERIFY(panel && cover && header);
    QObject *handover = panelAnimation(panel, "handoverAnimation");
    QVERIFY(handover != nullptr);

    // Grown, the panel is as high as its layout, and the library under it.
    // The growth ends here between two frames, as its last step does after
    // its frame's polish: the sidebar lays the whole height out only at
    // the next one, which grown() waits for.
    QObject *growth = panelAnimation(panel, "presenceAnimation");
    QVERIFY(growth != nullptr);
    playTrack(bridge);
    QTRY_VERIFY(panel->property("presence").toDouble() > 0.0);
    QVERIFY(growth->property("running").toBool());
    QVERIFY(QMetaObject::invokeMethod(growth, "complete"));
    QCOMPARE(panel->property("presence").toDouble(), 1.0);
    QVERIFY(grown(window));
    QCOMPARE(panel->height(), panel->property("layoutHeight").toReal());
    const QRectF panelRect = sceneRect(panel);
    const qreal headerTop = sceneRect(header).top();
    QCOMPARE(headerTop, panelRect.bottom());
    QTRY_VERIFY(cover->property("hasCover").toBool());
    QVERIFY(settled(panel));
    QCOMPARE(sceneRect(panel), panelRect);

    int frames = 0;
    QStringList moved;
    const FrameSampler sampler(window, [&]() {
        ++frames;
        const QRectF now = sceneRect(panel);
        const qreal top = sceneRect(header).top();
        if (now != panelRect || top != headerTop) {
            moved.push_back(QStringLiteral("frame %1: the panel %2 px high at %3, the library's header at %4")
                                .arg(frames).arg(now.height()).arg(now.top()).arg(top));
        }
    });
    // Each change cross-fades over frames of its own, every one sampled.
    const auto crossFaded = [&](int before) {
        return QTest::qWaitFor([&]() { return !handover->property("running").toBool() && frames > before + 2; },
                               5000);
    };
    // The cover gone, then back; another track without a cover after the
    // one with it (its tags the same: the narrow layout's height follows
    // the lines' text, which this leaves out); and the track with the
    // cover after it.
    const std::pair<const char *, std::function<void()>> changes[] = {
        {"the cover gone", [&]() { bridge->setProperty("currentTrackCoverPath", QString()); }},
        {"the cover back", [&]() { bridge->setProperty("currentTrackCoverPath", testCoverUrl()); }},
        {"a track without one",
         [&]() {
             bridge->setProperty("currentTrackPath", QStringLiteral("/music/Artist A/Album A/03.flac"));
             bridge->setProperty("currentTrackCoverPath", QString());
         }},
        {"the track with one", [&]() { playTrack(bridge); }},
    };
    bool hasCover = true;
    for (const auto &[change, apply] : changes) {
        const int before = frames;
        apply();
        hasCover = !hasCover;
        QVERIFY2(handover->property("running").toBool(), change);
        QVERIFY2(crossFaded(before), change);
        QCOMPARE(cover->property("hasCover").toBool(), hasCover);
    }

    QVERIFY2(moved.isEmpty(), qPrintable(moved.join(QLatin1Char('\n'))));
    QCOMPARE(sceneRect(panel), panelRect);
    QCOMPARE(sceneRect(header).top(), headerTop);
}

// The narrow details keep the track's place on its album before they drop
// its total ("Classical · Track 1" lost it in the narrow sidebar, with the
// room for "Classical · 1 of 4"): the whole, then "Track n of m", then
// "Track n", each where the one before does not fit. The narrow and compact
// layouts' whole is the wide layout's wording, "Genre · Track n of m" (as
// "Jazz · 1 of 8" on every track, the narrow window worded the wide one's
// facts another way, and "1 of 8" alone was not plainly the track's place
// on its album), and the genre gives way before the word "Track" does, so
// the place reads one way on every track (dropping "Track" first put
// "Classical · 1 of 4" beside "Jazz · Track 1 of 8"). In the narrow
// sidebar, without a cover, the line shows the longest of them that fits.
void UiMainWindowTest::nowPlayingNarrowDetailsKeepTheAlbumPosition() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QQuickItem *panel = named(window, "nowPlayingPanel");
    QQuickItem *details = named(window, "nowPlayingNarrowDetails");
    QVERIFY(panel && details);
    playTrack(bridge);
    bridge->setProperty("currentTrackCoverPath", QString());
    window->resize(1000, 720);
    QVERIFY(grown(window));
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("narrow"));
    QVERIFY(settled(panel));
    QCOMPARE(panel->property("narrowDetailsText").toString(), QStringLiteral("Classical · Track 2 of 8"));

    const QFontMetricsF metrics(details->property("font").value<QFont>());
    QChar widest = QLatin1Char('0');
    for (char digit = '1'; digit <= '9'; ++digit) {
        if (metrics.horizontalAdvance(QLatin1Char(digit)) > metrics.horizontalAdvance(widest)) {
            widest = QLatin1Char(digit);
        }
    }
    const auto tabular = [&](QString text) {
        return std::ceil(metrics.horizontalAdvance(text.replace(QRegularExpression(QStringLiteral("[0-9]")), widest)));
    };
    const auto fitting = [&](double width) {
        QVariant result;
        const bool called = QMetaObject::invokeMethod(panel, "_fittingDetails", Q_RETURN_ARG(QVariant, result),
                                                      Q_ARG(QVariant, QString()), Q_ARG(QVariant, QStringLiteral(" · ")),
                                                      Q_ARG(QVariant, width));
        return called ? result.toString() : QStringLiteral("(no call)");
    };
    const QStringList candidates{QStringLiteral("Classical · Track 2 of 8"), QStringLiteral("Track 2 of 8"),
                                 QStringLiteral("Track 2")};
    for (qsizetype index = 0; index < candidates.size(); ++index) {
        const double width = tabular(candidates.at(index));
        QCOMPARE(fitting(width), candidates.at(index));
        QCOMPARE(fitting(width - 1.0), candidates.at(std::min(index + 1, candidates.size() - 1)));
    }
    // Without a genre, no bare "2 of 8": the number with "Track".
    bridge->setProperty("currentTrackGenre", QString());
    QTRY_COMPARE(panel->property("narrowDetailsText").toString(), QStringLiteral("Track 2 of 8"));
    QCOMPARE(fitting(tabular(QStringLiteral("Track 2 of 8")) - 1.0), QStringLiteral("Track 2"));
    // Without a total, the number alone after the genre.
    bridge->setProperty("currentTrackGenre", QStringLiteral("Classical"));
    bridge->setProperty("currentTrackTotal", 0);
    QTRY_COMPARE(panel->property("narrowDetailsText").toString(), QStringLiteral("Classical · Track 2"));
    QCOMPARE(fitting(tabular(QStringLiteral("Classical · Track 2")) - 1.0), QStringLiteral("Track 2"));

    // A short genre whose line fits with "Track" keeps it, as the wide
    // layout words it.
    bridge->setProperty("currentTrackTotal", 8);
    bridge->setProperty("currentTrackGenre", QStringLiteral("Jazz"));
    QTRY_COMPARE(panel->property("narrowDetailsText").toString(), QStringLiteral("Jazz · Track 2 of 8"));
    QVERIFY(settled(panel));
    QVERIFY(tabular(QStringLiteral("Jazz · Track 2 of 8")) <= details->width());
    QCOMPARE(details->property("text").toString(), QStringLiteral("Jazz · Track 2 of 8"));
    QCOMPARE(panel->property("shownNarrowDetailsText").toString(), panel->property("narrowDetailsText").toString());
    QVERIFY(!panel->property("textTruncated").toBool());

    // In the narrow sidebar, a genre whose line with "Track" would not fit,
    // but does without: the genre goes, "Track" and the album position
    // stay, never "Genre · 2 of 8", and the tooltip has the whole.
    const double width = details->width();
    QString genre;
    for (const QString &each : {QStringLiteral("Ambient"), QStringLiteral("Classical"), QStringLiteral("Chamber Music"),
                                QStringLiteral("Modern Classical"), QStringLiteral("Contemporary Jazz"),
                                QStringLiteral("Progressive Rock Fusion")}) {
        if (tabular(each + QStringLiteral(" · Track 2 of 8")) > width && tabular(each + QStringLiteral(" · 2 of 8")) <= width) {
            genre = each;
            break;
        }
    }
    QVERIFY2(!genre.isEmpty(), qPrintable(QString::number(width)));
    bridge->setProperty("currentTrackGenre", genre);
    QTRY_COMPARE(panel->property("narrowDetailsText").toString(), genre + QStringLiteral(" · Track 2 of 8"));
    QVERIFY(settled(panel));
    QCOMPARE(details->property("text").toString(), QStringLiteral("Track 2 of 8"));
    QVERIFY(!details->property("elided").toBool());
    QVERIFY(panel->property("textTruncated").toBool());
}

void UiMainWindowTest::nowPlayingTakesTheNarrowLayoutWhereTheLibraryWouldBeShort_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("windowWidth");
    QTest::addColumn<int>("shortHeight");
    QTest::addColumn<int>("tallHeight");
    // The default font: wide in 1000 px of height, narrow in 700.
    QTest::newRow("default font") << 0.0 << 1600 << 700 << 1000;
    // 24 pt: narrow in 1000 px of height, wide in 1400.
    QTest::newRow("24 pt") << 24.0 << 1600 << 1000 << 1400;
    // The wide panel's larger cover at 1920 px, under a band whose lane
    // keeps 3 px clear of the focus rings: wide from 1440.
    QTest::newRow("24 pt, 1920 px") << 24.0 << 1920 << 1000 << 1440;
}

// Where the wide layout would leave the library fewer than six rows under
// its header, as with a large font or in a short window, the now-playing
// panel takes its narrow layout, with its 96 px cover (at 24 pt in 1600 by
// 1000 the library showed three rows). It is decided by the font, the
// sidebar's width and height, not by the layout it chooses nor by the
// track, so it does not switch back and forth: once as the window gets
// short, once as it gets tall again, never for a track. The sidebar being
// wide, the cover sits beside the lines, however far past its foot they
// run, not on a row of its own above them (at 24 pt it stood alone, with
// its width empty beside it).
void UiMainWindowTest::nowPlayingTakesTheNarrowLayoutWhereTheLibraryWouldBeShort() {
    QFETCH(qreal, pointSize);
    QFETCH(int, windowWidth);
    QFETCH(int, shortHeight);
    QFETCH(int, tallHeight);
    const ScopedApplicationFont font(pointSize);
    MainWindowFixture fixture(sized(windowWidth, tallHeight));
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *palette = paletteOf(window);
    QQuickItem *panel = named(window, "nowPlayingPanel");
    QQuickItem *cover = named(window, "nowPlayingCover");
    QQuickItem *library = named(window, "libraryView");
    QVERIFY(panel && cover && library);
    const qreal rowHeight = palette->property("rowHeight").toReal();
    // How many library rows show.
    const auto rows = [&]() { return library->height() / rowHeight; };

    // Tall: wide, and nothing playing the compact row, whatever the
    // layout.
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("wide"));
    QVERIFY(!panel->property("shortHeight").toBool());
    QTRY_VERIFY2(compactRowProblem(window).isEmpty(), qPrintable(compactRowProblem(window)));
    QSignalSpy switches(panel, SIGNAL(layoutModeChanged()));
    QVERIFY(switches.isValid());

    // A track: the library has its rows. The height the switch is decided
    // by is the wide layout's own, all its lines counted.
    QObject *bridge = bridgeOf(window);
    playTrack(bridge);
    // An artist and album that share a line at any font.
    bridge->setProperty("currentTrackArtist", QStringLiteral("Ann"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Dusk"));
    QVERIFY(grown(window));
    QTRY_COMPARE(cover->width(), panel->width());
    const qreal reserved = panel->property("wideReservedHeight").toReal();
    QVERIFY(settled(panel));
    QTRY_VERIFY2(std::abs(panel->height() - reserved) <= 1.0,
                 qPrintable(QStringLiteral("%1 against %2").arg(panel->height()).arg(reserved)));
    QVERIFY2(rows() >= 6, qPrintable(QString::number(rows())));

    // Short: narrow, the compact cover, 96 px with the default font and
    // with a large one the header's, as high as two lines of the title,
    // and at least six rows of the library.
    window->resize(windowWidth, shortHeight);
    QTRY_COMPARE(window->height(), shortHeight);
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("narrow"));
    QVERIFY(panel->property("shortHeight").toBool());
    const qreal coverSide = panel->property("narrowLayoutCoverSize").toReal();
    QVERIFY2(pointSize > 0 ? coverSide >= 96.0 && coverSide == panel->property("headerCoverSize").toReal()
                           : coverSide == 96.0,
             qPrintable(QString::number(coverSide)));
    QCOMPARE(panel->property("largeHeader").toBool(), pointSize > 0);
    QTRY_COMPARE(cover->width(), coverSide);
    QCOMPARE(panel->property("wideReservedHeight").toReal(), reserved);
    QTRY_VERIFY2(rows() >= 6, qPrintable(QString::number(rows())));
    QTest::qWait(100);
    QCOMPARE(switches.count(), 1);
    // The lines beside the cover, 12 px after it, and the seam 12 px under
    // the lowest of them or the cover. The cover is at the panel's corner,
    // as in a narrow sidebar and as the wide one is, at every font size.
    QVERIFY(!panel->property("narrow").toBool());
    QVERIFY(!panel->property("narrowStacked").toBool());
    QVERIFY(grown(window));
    QVERIFY(settled(panel));
    const QRectF tile = sceneRect(cover);
    QQuickItem *seam = named(window, "nowPlayingSeam");
    QVERIFY(seam != nullptr);
    qreal lowest = tile.bottom();
    for (const char *name : {"nowPlayingNarrowTitle", "nowPlayingNarrowArtist", "nowPlayingNarrowAlbum",
                             "nowPlayingNarrowDetails"}) {
        QQuickItem *line = named(window, name);
        // The large-font header has the details where the sidebar has
        // the height for them, and leaves them to the tooltip where it has not.
        if (pointSize > 0 && qstrcmp(name, "nowPlayingNarrowDetails") == 0
            && !panel->property("headerDetails").toBool()) {
            QVERIFY(line != nullptr && !line->isVisible());
            continue;
        }
        QVERIFY2(line != nullptr && shown(line), name);
        // With a large font, all but the title under the header row, at
        // the panel's inset.
        const bool under = pointSize > 0 && qstrcmp(name, "nowPlayingNarrowTitle") != 0;
        QTRY_COMPARE(sceneRect(line).left(), under ? sceneRect(panel).left() + 12 : tile.right() + 12);
        // The large-font header's title to 8 px from the panel's right side.
        QVERIFY2(sceneRect(line).right() <= sceneRect(panel).right() - (pointSize > 0 && !under ? 8 : 12), name);
        lowest = std::max(lowest, sceneRect(line).bottom());
    }
    QQuickItem *narrowTitle = named(window, "nowPlayingNarrowTitle");
    // Beside the large-font header's cover, within it, a title on one line
    // halfway between its middle and its foot; beside the narrow cover,
    // from its top.
    if (pointSize > 0) {
        const QRectF titleRect = sceneRect(narrowTitle);
        QVERIFY(titleRect.top() >= sceneRect(panel).top());
        const qreal seatedTop = tile.top()
            + std::floor(std::max(0.0, tile.height() - titleRect.height()) * titleSeatAlignment(narrowTitle));
        QVERIFY2(std::abs(titleRect.top() - seatedTop) <= 1.0 && titleRect.bottom() <= tile.bottom(),
                 qPrintable(QStringLiteral("%1 to %2 by %3 to %4").arg(titleRect.top()).arg(titleRect.bottom())
                                .arg(tile.top()).arg(tile.bottom())));
    } else {
        QCOMPARE(sceneRect(narrowTitle).top(), sceneRect(panel).top() + panel->property("narrowTextTop").toReal());
    }
    QVERIFY(sceneRect(narrowTitle).top() < tile.bottom());
    QCOMPARE(tile.topLeft(), coverCorner(panel));
    QCOMPARE(sceneRect(narrowTitle).left(), tile.right() + 12);
    if (pointSize > 0) {
        // The lines run past the cover's foot at 24 pt.
        QVERIFY2(lowest > tile.bottom(), qPrintable(QString::number(lowest - tile.bottom())));
    }
    // The block keeps the room of every line at its most, two lines for
    // the title and the album and one for the artist (the header's: the
    // cover, then the artist and the album), then 12 px.
    QVERIFY(panel->property("compactLayout").toBool());
    const qreal reservedLines = pointSize > 0 ? panel->property("largeHeaderHeight").toReal()
                                              : std::max(coverSide, panel->property("compactLinesHeight").toReal());
    QTRY_COMPARE(sceneRect(seam).top(), sceneRect(panel).top() + reservedLines + 12);
    QVERIFY(sceneRect(seam).top() - lowest >= 12.0);

    // A track, with tags and then without, switches nothing; nor does
    // nothing playing, which is the compact row in it too.
    clearTrackTags(bridge);
    QTRY_COMPARE(panel->property("artistAlbumText").toString(), QString());
    playTrack(bridge);
    clearPlayback(bridge);
    QVERIFY(settled(panel));
    QTRY_VERIFY2(compactRowProblem(window).isEmpty(), qPrintable(compactRowProblem(window)));
    playTrack(bridge);
    QVERIFY(grown(window));
    QTest::qWait(100);
    QCOMPARE(panel->property("layoutMode").toString(), QStringLiteral("narrow"));
    QCOMPARE(switches.count(), 1);

    // Tall again: wide again, once.
    window->resize(windowWidth, tallHeight);
    QTRY_COMPARE(window->height(), tallHeight);
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("wide"));
    QTRY_COMPARE(cover->width(), panel->width());
    QTest::qWait(100);
    QCOMPARE(switches.count(), 2);
}

// Show in Library brings the playing track's row into the library's view
// (at 24 pt in a 1920 by 1200 window the tree opened but the row stayed out
// of sight, as the view held fewer rows than the tree had above it). The
// backend sends the rows of a collapsed artist only once it is told to open
// it, so the reveal ends as that tree is applied: the row is centred then,
// and the view's place from before the tree, which a tree otherwise keeps,
// must not be put back over it.
void UiMainWindowTest::showInLibraryBringsThePlayingRowIntoView() {
    const ScopedApplicationFont font(24.0);
    MainWindowFixture fixture(sized(1920, 1200));
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    LibraryTreeModel &libraryModel = fixture.libraryModel;
    QObject *bridge = bridgeOf(window);
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(view != nullptr);

    // Sixty artists of one album each, collapsed, as the backend sends
    // them: an artist's album and its track only once `open` says so.
    constexpr int artists = 60;
    constexpr int playing = 47;
    const auto artistKey = [](int index) { return QStringLiteral("artist|Artist %1").arg(index, 2, 10, QLatin1Char('0')); };
    const QString albumKey = QStringLiteral("album|Artist %1|Album").arg(playing);
    const QString trackPath = QStringLiteral("/music/Artist %1/Album/01.flac").arg(playing);
    const QString trackKey = QStringLiteral("track|") + trackPath;
    const auto tree = [&](bool open) {
        QList<TreeRow> rows;
        const QString artist = QStringLiteral("Artist");
        for (int index = 0; index < artists; ++index) {
            const QString folder = QStringLiteral("/music/Artist %1").arg(index);
            rows.push_back(
                {1, 0, 0, 1, 0, QStringLiteral("Artist %1 (1)").arg(index), artistKey(index), artist, folder, {}});
            if (open && index == playing) {
                rows.push_back(
                    {2, 1, 0, 1, 0, QStringLiteral("Album"), albumKey, artist, folder + QStringLiteral("/Album"), {}});
                rows.push_back({4, 2, 1, 0, 0, QStringLiteral("First"), trackKey, artist, trackPath, trackPath});
            }
        }
        return treeOf(rows);
    };
    const auto frame = [&](int version, bool open) {
        return QMetaObject::invokeMethod(bridge, "libraryTreeFrameReceived", Q_ARG(int, version),
                                         Q_ARG(QVariant, QVariant(tree(open))));
    };
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    // The track plays, and the now-playing panel has its place.
    bridge->setProperty("currentTrackPath", trackPath);
    bridge->setProperty("currentTrackTitle", QStringLiteral("First"));
    bridge->setProperty("currentTrackTreeKeys", QStringList{artistKey(playing), albumKey});
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QVERIFY(grown(window));
    QVERIFY(frame(1, false));
    QTRY_COMPARE(view->property("count").toInt(), artists);
    const qreal rowHeight = paletteOf(window)->property("rowHeight").toReal();
    // The view shows the tree's start, and far fewer rows than are above
    // the playing artist's.
    QCOMPARE(view->property("contentY").toReal(), 0.0);
    QVERIFY2(view->height() < (playing - 4) * rowHeight, qPrintable(QString::number(view->height())));

    // Show in Library asks for the playing track's row: its artist and
    // album open, which the model does not have the rows of yet.
    QVERIFY(QMetaObject::invokeMethod(bridge, "libraryRevealRequested",
                                      Q_ARG(QVariant, QVariant(QStringList{artistKey(playing), albumKey})),
                                      Q_ARG(QString, trackKey)));
    QCOMPARE(libraryModel.indexForSelectionKey(trackKey), -1);
    QVERIFY(libraryModel.property("revealPending").toBool());
    // The backend's answer: the tree with them.
    QVERIFY(frame(2, true));
    QTRY_VERIFY(libraryModel.indexForSelectionKey(trackKey) >= 0);
    QTRY_VERIFY(!libraryModel.property("parsing").toBool());
    const int row = libraryModel.indexForSelectionKey(trackKey);
    QCOMPARE(row, playing + 2);

    // The row is in the view, whole, now and once the tree has settled.
    const auto inView = [&]() {
        const qreal top = row * rowHeight - view->property("contentY").toReal();
        return top >= 0 && top + rowHeight <= view->height() + 0.5;
    };
    QTRY_VERIFY2(inView(), qPrintable(QStringLiteral("contentY %1, the row at %2, the view %3 high")
                                          .arg(view->property("contentY").toReal()).arg(row * rowHeight)
                                          .arg(view->height())));
    QTest::qWait(200);
    QVERIFY2(inView(), qPrintable(QStringLiteral("contentY %1 after the tree settled")
                                      .arg(view->property("contentY").toReal())));
    // As drawn: the row's item is the playing track's, amber.
    QQuickItem *item = viewRowAt(view, row);
    QVERIFY(item != nullptr);
    QTRY_VERIFY(item->property("isNow").toBool());
    QVERIFY(sceneRect(item).top() >= sceneRect(view).top() - 0.5);
    QVERIFY(sceneRect(item).bottom() <= sceneRect(view).bottom() + 0.5);
    // And selected, as Show in Library leaves it.
    QVERIFY(item->property("rowSelected").toBool());
}

// Show in Library on a track in a library folder the user collapsed opens
// that folder, and leaves the track's row selected in view (#629).
void UiMainWindowTest::showInLibraryOpensTheCollapsedLibraryFolderOfTheTrack() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    LibraryTreeModel &libraryModel = fixture.libraryModel;
    QObject *bridge = bridgeOf(window);
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(view != nullptr);

    const QString rootA = QStringLiteral("root|/music-a");
    const QString rootB = QStringLiteral("root|/music-b");
    const QString artistB = QStringLiteral("artist|/music-b|Artist B");
    const QString albumB = QStringLiteral("album|/music-b|Artist B|Album");
    const QString trackPath = QStringLiteral("/music-b/Artist B/Album/01.flac");
    const QString trackKey = QStringLiteral("track|") + trackPath;
    // The backend sends artist B's rows once it is told to open it.
    const auto frame = [&](int version, bool open) {
        QList<TreeRow> rows{
            {0, 0, 0, 1, 0, QStringLiteral("/music-a"), rootA, {}, QStringLiteral("/music-a"), {}},
            {1, 1, 0, 1, 0, QStringLiteral("Artist A (1)"), QStringLiteral("artist|/music-a|Artist A"),
             QStringLiteral("Artist A"), QStringLiteral("/music-a/Artist A"), {}},
            {0, 0, 0, 1, 0, QStringLiteral("/music-b"), rootB, {}, QStringLiteral("/music-b"), {}},
            {1, 1, 0, 1, 0, QStringLiteral("Artist B (1)"), artistB, QStringLiteral("Artist B"),
             QStringLiteral("/music-b/Artist B"), {}},
        };
        if (open) {
            rows.push_back({2, 2, 0, 1, 0, QStringLiteral("Album"), albumB, QStringLiteral("Artist B"),
                            QStringLiteral("/music-b/Artist B/Album"), {}});
            rows.push_back({4, 3, 1, 0, 0, QStringLiteral("First"), trackKey, QStringLiteral("Artist B"),
                            trackPath, trackPath});
        }
        return QMetaObject::invokeMethod(bridge, "libraryTreeFrameReceived", Q_ARG(int, version),
                                         Q_ARG(QVariant, QVariant(treeOf(rows))));
    };
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music-a"), QStringLiteral("/music-b")});
    QVERIFY(frame(1, false));
    QTRY_COMPARE(view->property("count").toInt(), 4);
    // The user collapses both library folders.
    libraryModel.toggleKey(rootA);
    libraryModel.toggleKey(rootB);
    QTRY_COMPARE(view->property("count").toInt(), 2);

    // Show in Library asks with the keys the backend holds expanded.
    QVERIFY(QMetaObject::invokeMethod(bridge, "libraryRevealRequested",
                                      Q_ARG(QVariant, QVariant(QStringList{artistB, albumB})),
                                      Q_ARG(QString, trackKey)));
    QVERIFY(libraryModel.property("revealPending").toBool());
    QVERIFY(frame(2, true));
    QTRY_VERIFY(libraryModel.indexForSelectionKey(trackKey) >= 0);
    QTRY_VERIFY(!libraryModel.property("parsing").toBool());
    const int row = libraryModel.indexForSelectionKey(trackKey);
    // Folder B opened; folder A stayed collapsed above it.
    QCOMPARE(row, 4);
    QCOMPARE(libraryModel.indexForSelectionKey(QStringLiteral("artist|/music-a|Artist A")), -1);

    QTRY_VERIFY(viewRowAt(view, row) != nullptr);
    QQuickItem *item = viewRowAt(view, row);
    QTRY_VERIFY(sceneRect(item).top() >= sceneRect(view).top() - 0.5
                && sceneRect(item).bottom() <= sceneRect(view).bottom() + 0.5);
    QTRY_VERIFY(item->property("rowSelected").toBool());

    // Collapsing the folder again still works.
    libraryModel.toggleKey(rootB);
    QTRY_COMPARE(view->property("count").toInt(), 2);
}

// Show in Library still waiting for its track's rows gives way to the user
// browsing the library: the user closes the track's library folder and
// opens an album in another, and when the rows come, the view stays where
// the user is, the folder stays closed, and the track is not selected
// (#649).
void UiMainWindowTest::showInLibraryGivesWayToTheUserBrowsingTheLibrary() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    LibraryTreeModel &libraryModel = fixture.libraryModel;
    QObject *bridge = bridgeOf(window);
    QObject *controller = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QVERIFY(controller != nullptr);
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(view != nullptr);

    const QString rootA = QStringLiteral("root|/music-a");
    const QString artistA = QStringLiteral("artist|/music-a|Artist A");
    const QString albumA = QStringLiteral("album|/music-a|Artist A|Album");
    const QString trackPathA = QStringLiteral("/music-a/Artist A/Album/01.flac");
    const QString trackKeyA = QStringLiteral("track|") + trackPathA;
    const QString rootB = QStringLiteral("root|/music-b");
    const QString artistB = QStringLiteral("artist|/music-b|Artist B");
    const QString albumB = QStringLiteral("album|/music-b|Artist B|Album");
    const QString trackPathB = QStringLiteral("/music-b/Artist B/Album/01.flac");
    constexpr int kFillerArtists = 40;
    // Folder B, with more artists than the view shows, above folder A. The
    // backend sends the rows of each artist and album it was told is open.
    const auto frame = [&](int version, bool openA, bool openArtistB, bool openAlbumB) {
        QList<TreeRow> rows{
            {0, 0, 0, 1, 0, QStringLiteral("/music-b"), rootB, {}, QStringLiteral("/music-b"), {}},
            {1, 1, 0, 1, 0, QStringLiteral("Artist B (1)"), artistB, QStringLiteral("Artist B"),
             QStringLiteral("/music-b/Artist B"), {}},
        };
        if (openArtistB) {
            rows.push_back({2, 2, 0, 1, 0, QStringLiteral("Album"), albumB, QStringLiteral("Artist B"),
                            QStringLiteral("/music-b/Artist B/Album"), {}});
            if (openAlbumB) {
                rows.push_back({4, 3, 1, 0, 0, QStringLiteral("First"), QStringLiteral("track|") + trackPathB,
                                QStringLiteral("Artist B"), trackPathB, trackPathB});
            }
        }
        for (int i = 0; i < kFillerArtists; ++i) {
            const QString name = QStringLiteral("Other Artist %1").arg(i, 2, 10, QLatin1Char('0'));
            rows.push_back({1, 1, 0, 1, 0, name, QStringLiteral("artist|/music-b|") + name, name,
                            QStringLiteral("/music-b/") + name, {}});
        }
        rows.push_back({0, 0, 0, 1, 0, QStringLiteral("/music-a"), rootA, {}, QStringLiteral("/music-a"), {}});
        rows.push_back({1, 1, 0, 1, 0, QStringLiteral("Artist A (1)"), artistA, QStringLiteral("Artist A"),
                        QStringLiteral("/music-a/Artist A"), {}});
        if (openA) {
            rows.push_back({2, 2, 0, 1, 0, QStringLiteral("Album"), albumA, QStringLiteral("Artist A"),
                            QStringLiteral("/music-a/Artist A/Album"), {}});
            rows.push_back({4, 3, 1, 0, 0, QStringLiteral("First"), trackKeyA, QStringLiteral("Artist A"),
                            trackPathA, trackPathA});
        }
        return QMetaObject::invokeMethod(bridge, "libraryTreeFrameReceived", Q_ARG(int, version),
                                         Q_ARG(QVariant, QVariant(treeOf(rows))));
    };
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music-b"), QStringLiteral("/music-a")});
    QVERIFY(frame(1, false, false, false));
    QTRY_COMPARE(view->property("count").toInt(), kFillerArtists + 4);
    QTRY_VERIFY(!libraryModel.property("parsing").toBool());
    QCOMPARE(view->property("contentY").toReal(), 0.0);

    // Show in Library on track A, whose rows the backend has not sent yet.
    QVERIFY(QMetaObject::invokeMethod(bridge, "libraryRevealRequested",
                                      Q_ARG(QVariant, QVariant(QStringList{artistA, albumA})),
                                      Q_ARG(QString, trackKeyA)));
    QVERIFY(libraryModel.property("revealPending").toBool());

    // The user closes folder A, then opens artist B and its album, and the
    // trees with their rows, and those of track A, come.
    QVERIFY(QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, rootA)));
    QVERIFY(!libraryModel.property("revealPending").toBool());
    QCOMPARE(controller->property("pendingRevealKey").toString(), QString());
    QVERIFY(QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, artistB)));
    QVERIFY(frame(2, true, true, false));
    QTRY_VERIFY(libraryModel.indexForSelectionKey(albumB) >= 0);
    QVERIFY(QMetaObject::invokeMethod(controller, "toggleNode", Q_ARG(QVariant, albumB)));
    QVERIFY(frame(3, true, true, true));
    QTRY_VERIFY(libraryModel.indexForSelectionKey(QStringLiteral("track|") + trackPathB) >= 0);
    QTRY_VERIFY(!libraryModel.property("parsing").toBool());

    // Folder A stays closed, the view stays at the top, where the user is,
    // and track A is not selected.
    QCOMPARE(view->property("count").toInt(), kFillerArtists + 5);
    QCOMPARE(libraryModel.indexForSelectionKey(artistA), -1);
    QCOMPARE(libraryModel.indexForSelectionKey(trackKeyA), -1);
    QVERIFY(!libraryModel.property("revealPending").toBool());
    QVERIFY(!libraryModel.isKeySelected(trackKeyA));
    QVERIFY(controller->property("selectedSelectionKey").toString() != trackKeyA);
    QCOMPARE(view->property("contentY").toReal(), 0.0);
}

// A track whose tag lacks its title and artist shows its file name as the
// title and its album alone, with no stand-in for the artist (#560).
void UiMainWindowTest::nowPlayingShowsTheFileNameOfATrackWithoutTitleOrArtist() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    playTrack(bridge);
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/Artist A/Album A/untitled take.flac"));
    bridge->setProperty("currentTrackTitle", QString());
    bridge->setProperty("currentTrackArtist", QString());
    QQuickItem *panel = named(window, "nowPlayingPanel");
    QVERIFY(panel != nullptr);
    QTRY_COMPARE(panel->property("layoutMode").toString(), QStringLiteral("wide"));
    QQuickItem *title = named(window, "nowPlayingTitle");
    QQuickItem *artistAlbum = named(window, "nowPlayingArtistAlbum");
    QVERIFY(title && artistAlbum);
    QTRY_COMPARE(title->property("text").toString(), QStringLiteral("untitled take.flac"));
    QTRY_COMPARE(artistAlbum->property("text").toString(), QStringLiteral("Small Hours"));
}

// The cover is a keyboard stop while a track plays: Tab reaches it
// after the transport and leaves it for the library, a 2 px ring with a
// 1 px casing inside it shows its focus, over any art, only while the
// keyboard is in use, the Menu key and Shift+F10 open
// its context menu, and the pointer lays a faint veil on it.
void UiMainWindowTest::nowPlayingCoverIsAKeyboardStop() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    showTree(fixture.libraryModel, kAllExpanded);
    QTRY_VERIFY(libraryRow(window, QStringLiteral("track")) != nullptr);
    playTrack(bridge);
    QQuickItem *cover = named(window, "nowPlayingCover");
    QQuickItem *stop = named(window, "albumArtFocusTarget");
    QQuickItem *volume = named(window, "volumeSlider");
    QQuickItem *library = named(window, "libraryView");
    QQuickItem *ring = named(window, "albumArtFocusRing");
    QQuickItem *veil = named(window, "albumArtHoverVeil");
    QVERIFY(cover && stop && volume && library && ring && veil);
    QTRY_VERIFY(stop->isEnabled());
    QVERIFY(grown(window));
    QVERIFY(stop->activeFocusOnTab());
    QCOMPARE(sceneRect(stop), sceneRect(cover));

    // After the transport's last control, before the library.
    volume->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(volume->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY2(stop->hasActiveFocus(),
                 qPrintable(QStringLiteral("Tab went to %1")
                                .arg(window->activeFocusItem() ? window->activeFocusItem()->objectName()
                                                               : QStringLiteral("nothing"))));
    // The ring: 2 px, inside the tile, in the focus ring's colour, with
    // 1 px of the view's inside it.
    QTRY_VERIFY(shown(ring));
    QCOMPARE(QQmlProperty(ring, QStringLiteral("border.width")).read().toReal(), 2.0);
    QCOMPARE(hex(QQmlProperty(ring, QStringLiteral("border.color")).read().value<QColor>()),
             tokenHex(window, "focusRing"));
    QCOMPARE(sceneRect(ring), sceneRect(cover));
    QQuickItem *casing = named(window, "albumArtFocusCasing");
    QVERIFY(shown(casing));
    QCOMPARE(sceneRect(casing), sceneRect(cover).adjusted(2, 2, -2, -2));
    QCOMPARE(QQmlProperty(casing, QStringLiteral("border.width")).read().toReal(), 1.0);
    QCOMPARE(hex(QQmlProperty(casing, QStringLiteral("border.color")).read().value<QColor>()),
             tokenHex(window, "view"));
    // On art of the ring's own colour (a 1 px ring alone was 1.2:1 on such
    // art): the casing parts the two by 3:1, as drawn.
    const QColor ringColour = tokenOf(window, "focusRing");
    QTemporaryDir artDir;
    QImage sameAsRing(64, 64, QImage::Format_RGB32);
    sameAsRing.fill(ringColour);
    QVERIFY(sameAsRing.save(artDir.filePath(QStringLiteral("ring.png"))));
    bridge->setProperty("currentTrackCoverPath",
                        QUrl::fromLocalFile(artDir.filePath(QStringLiteral("ring.png"))).toString());
    QVERIFY(settled(named(window, "nowPlayingPanel")));
    const QRectF tile = sceneRect(cover);
    QTRY_VERIFY2(near(Drawn(window).at(tile.center()), ringColour), qPrintable(hex(Drawn(window).at(tile.center()))));
    {
        const Drawn drawn(window);
        const qreal y = tile.center().y();
        QVERIFY(near(drawn.at(tile.left() + 0.5, y), ringColour));
        QVERIFY(near(drawn.at(tile.left() + 1.5, y), ringColour));
        const QColor line = drawn.at(tile.left() + 2.5, y);
        QVERIFY(near(line, tokenOf(window, "view")));
        QVERIFY2(contrastRatio(line, ringColour) >= 3.0, qPrintable(QString::number(contrastRatio(line, ringColour))));
    }
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(library->hasActiveFocus());
    QVERIFY(!shown(ring));
    QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY(stop->hasActiveFocus());
    QTRY_VERIFY(shown(ring));

    // Its context menu from the keyboard: the Menu key, then Shift+F10.
    const auto openMenu = [&]() -> QObject * {
        for (QObject *menu : window->findChildren<QObject *>(QStringLiteral("albumArtMenu"))) {
            if (menu->property("opened").toBool()) {
                return menu;
            }
        }
        return nullptr;
    };
    for (const auto &[key, modifiers] : {std::pair{Qt::Key_Menu, Qt::NoModifier},
                                         std::pair{Qt::Key_F10, Qt::ShiftModifier}}) {
        QTest::keyClick(window, key, modifiers);
        QObject *menu = nullptr;
        QTRY_VERIFY((menu = openMenu()) != nullptr);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(openMenu() == nullptr);
        QTRY_VERIFY(stop->hasActiveFocus());
    }

    // The pointer: no ring, as the keyboard is not in use, and the veil, in
    // the hover tint, over the whole tile; gone once the pointer leaves.
    QVERIFY(!shown(veil));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(cover).center().toPoint());
    QTRY_VERIFY(!shown(ring));
    QTRY_VERIFY(shown(veil));
    QTRY_COMPARE(veil->opacity(), 1.0);
    QCOMPARE(colorOf(veil), tokenHex(window, "hover"));
    QCOMPARE(sceneRect(veil), sceneRect(cover));
    QTest::mouseMove(window, QPoint(window->width() - 10, window->height() - 60));
    QTRY_VERIFY(!shown(veil));

    // A track without a cover: its stand-in is the same stop, with the
    // menu from the keyboard and the right button, as the mark of such a
    // track had; the pointer lays no veil on it and a double-click opens no
    // viewer, as there is no art to show.
    QObject *viewer = window->findChild<QObject *>(QStringLiteral("viewerController"));
    QVERIFY(viewer != nullptr);
    bridge->setProperty("currentTrackCoverPath", QString());
    QTRY_VERIFY(!cover->property("hasCover").toBool());
    QVERIFY(stop->isEnabled());
    QVERIFY(stop->activeFocusOnTab());
    QCOMPARE(sceneRect(stop), sceneRect(cover));
    const QPoint onStandIn = sceneRect(cover).center().toPoint();
    QTest::mouseMove(window, onStandIn);
    QTRY_VERIFY(cover->property("hovered").toBool());
    QVERIFY(!shown(veil));
    QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, onStandIn);
    QTest::qWait(50);
    QVERIFY(!viewer->property("albumArtViewerOpen").toBool());
    QVERIFY(!shown(veil));
    // Past the double-click's time, so that the press is one of its own.
    QTest::mouseMove(window, onStandIn, QGuiApplication::styleHints()->mouseDoubleClickInterval() + 50);
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, onStandIn);
    QObject *pointerMenu = nullptr;
    QTRY_VERIFY((pointerMenu = openMenu()) != nullptr);
    QTest::keyClick(window, Qt::Key_Escape);
    // Gone, not only closing, before the keyboard opens it again.
    QTRY_VERIFY(!pointerMenu->property("visible").toBool());
    library->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(library->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY(stop->hasActiveFocus());
    QTRY_VERIFY(shown(ring));
    QTest::keyClick(window, Qt::Key_Menu);
    QObject *keyboardMenu = nullptr;
    QTRY_VERIFY((keyboardMenu = openMenu()) != nullptr);
    QTest::keyClick(window, Qt::Key_Escape);
    // Gone, not only closing: a menu gives the focus back to where it was
    // when its window goes, after the focus moves on below.
    QTRY_VERIFY(!keyboardMenu->property("visible").toBool());
    QTest::mouseMove(window, QPoint(window->width() - 10, window->height() - 60));
    bridge->setProperty("currentTrackCoverPath", testCoverUrl());
    QTRY_VERIFY(cover->property("hasCover").toBool());

    // Playback ends while the cover has the keyboard's focus: the idle tile
    // shows no ring and opens no menu, and Tab passes it by.
    library->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(library->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY(stop->hasActiveFocus());
    QTRY_VERIFY(shown(ring));
    for (const char *property : {"currentTrackPath", "currentTrackTitle", "currentTrackArtist", "currentTrackAlbum"}) {
        bridge->setProperty(property, QString());
    }
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_VERIFY(named(window, "nowPlayingPanel")->property("idle").toBool());
    QVERIFY(!shown(ring));
    QVERIFY(!stop->hasActiveFocus());
    QVERIFY(!stop->isEnabled());
    volume->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(volume->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(library->hasActiveFocus());
}

// The x of item `name` in `row`, from the row's left edge; -1 where it does
// not show.
qreal xIn(QQuickItem *row, const char *name) {
    QQuickItem *item = itemNamed(row, QString::fromLatin1(name));
    return shown(item) ? item->mapToItem(row, QPointF()).x() : -1.0;
}

// Where a tree row's text ends, as the view lays it out: 4 px in from its
// right end, which is the 12 px content inset clear of the scrollbar's
// 8 px lane.
qreal textEndIn(QQuickItem *row) {
    return row->width() - 8 - 12 - 4;
}

// The library's Collapse All is enabled only while a row shows expanded: an
// artist's, an album's or a library folder's, which shows expanded unless
// it was collapsed. With every row collapsed, or none, it would do nothing
// (it was enabled whenever the tree had rows).
void UiMainWindowTest::libraryCollapseAllIsEnabledOnlyWithAnExpandedRow() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    LibraryTreeModel &model = fixture.libraryModel;
    QObject *item = window->findChild<QObject *>(QStringLiteral("libraryCollapseAllItem"));
    QObject *controller = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QVERIFY(item && controller);
    const auto enabled = [item]() { return item->property("enabled").toBool(); };
    QVERIFY(!model.hasExpandedRows());
    QVERIFY(!enabled());

    QSignalSpy changes(&model, &LibraryTreeModel::hasExpandedRowsChanged);
    showTree(model, kAllExpanded);
    QTRY_COMPARE(model.rowCount(), 3);
    QVERIFY(model.hasExpandedRows());
    QVERIFY(enabled());
    QCOMPARE(changes.count(), 1);
    QVERIFY(QMetaObject::invokeMethod(controller, "collapseAll"));
    QTRY_COMPARE(model.rowCount(), 1);
    QVERIFY(!model.hasExpandedRows());
    QVERIFY(!enabled());
    // One row opened, and closed again.
    model.toggleKey(kArtistKey);
    QTRY_COMPARE(model.rowCount(), 2);
    QVERIFY(enabled());
    model.toggleKey(kArtistKey);
    QTRY_COMPARE(model.rowCount(), 1);
    QVERIFY(!enabled());
    QCOMPARE(changes.count(), 4);

    // Library folders show expanded until collapsed, the rows under them
    // collapsed.
    model.setExpandedKeys({});
    model.setLibraryTreeFromBinary(artistAlbumTrackTree(QStringLiteral("/music/Artist A"), QStringLiteral("Album A"),
                                                        QStringLiteral("Music")));
    QTRY_COMPARE(model.rowCount(), 2);
    QVERIFY(enabled());
    QVERIFY(QMetaObject::invokeMethod(controller, "collapseAll"));
    QTRY_COMPARE(model.rowCount(), 1);
    QVERIFY(!enabled());
}

// Where row `index` of a list view would be drawn, but no row is, the view
// shows its own colour: empty when it does, else the first pixel that
// does not.
QString slotIsBlank(QQuickWindow *window, QQuickItem *view, int index) {
    const qreal rowHeight = view->property("rowHeight").toReal();
    const QRectF viewRect = sceneRect(view);
    const qreal top = viewRect.top() + index * rowHeight - view->property("contentY").toReal();
    const QColor background = tokenOf(window, "view");
    const Drawn drawn(window);
    for (qreal y = top + 0.5; y < top + rowHeight; y += 1.0) {
        for (qreal x = viewRect.left() + 0.5; x < viewRect.right(); x += 1.0) {
            if (!near(drawn.at(x, y), background)) {
                return QStringLiteral("row slot %1 drawn at (%2, %3): %4")
                    .arg(index)
                    .arg(x)
                    .arg(y)
                    .arg(drawn.at(x, y).name());
            }
        }
    }
    return {};
}

// Collapse All takes out the rows of each library folder in a run of its
// own. The rows it took out leave the view, also those of a later folder:
// the view displaced them for the earlier run and then pooled them, and Qt
// left a pooled row it had marked to move drawn where it was (it hides a
// pooled row only when no transition is due, and the library's view has
// transitions for its toggles). Collapsing one row with Left, and opening
// the rows again from the pool, draw the rows where they are.
void UiMainWindowTest::libraryCollapseAllLeavesNoRowDrawn() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    bridgeOf(window)->setProperty("libraryRoots", QStringList{QStringLiteral("/music"), QStringLiteral("/shelf")});
    const QString first = QStringLiteral("/music/Artist A/Album A/01.flac");
    const QString second = QStringLiteral("/shelf/Artist B/Album B/01.flac");
    const QString artistB = QStringLiteral("artist|Artist B");
    const QStringList allExpanded{kRootKey, QStringLiteral("root|/shelf"), kArtistKey, kAlbumKey, artistB,
                                  QStringLiteral("album|Artist B|Album B")};
    LibraryTreeModel &model = fixture.libraryModel;
    model.setExpandedKeys(allExpanded);
    model.setLibraryTreeFromBinary(treeOf({
        {0, 0, 0, 1, 0, QStringLiteral("Music"), kRootKey, QString(), QStringLiteral("/music"), {}},
        {1, 1, 0, 1, 0, QStringLiteral("Artist A (1)"), kArtistKey, QStringLiteral("Artist A"),
         QStringLiteral("/music/Artist A"), {}},
        {2, 2, 0, 1, 2005, QStringLiteral("Album A"), kAlbumKey, QStringLiteral("Artist A"),
         QStringLiteral("/music/Artist A/Album A"), {}},
        {4, 3, 1, 0, 0, QStringLiteral("First"), QStringLiteral("track|") + first, QStringLiteral("Artist A"), first,
         first},
        {0, 0, 0, 1, 0, QStringLiteral("Shelf"), QStringLiteral("root|/shelf"), QString(), QStringLiteral("/shelf"), {}},
        {1, 1, 0, 1, 0, QStringLiteral("Artist B (1)"), artistB, QStringLiteral("Artist B"),
         QStringLiteral("/shelf/Artist B"), {}},
        {2, 2, 0, 1, 2010, QStringLiteral("Album B"), QStringLiteral("album|Artist B|Album B"),
         QStringLiteral("Artist B"), QStringLiteral("/shelf/Artist B/Album B"), {}},
        {4, 3, 1, 0, 0, QStringLiteral("Other"), QStringLiteral("track|") + second, QStringLiteral("Artist B"), second,
         second},
    }));
    QQuickItem *view = named(window, "libraryView");
    QObject *controller = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QObject *collapseAll = window->findChild<QObject *>(QStringLiteral("libraryCollapseAllItem"));
    QVERIFY(view && controller && collapseAll);
    const qreal rowHeight = view->property("rowHeight").toReal();
    // Each row in its place, and nothing below the last.
    const auto drawnAsTheRows = [&](int count) -> QString {
        if (view->property("count").toInt() != count) {
            return QStringLiteral("%1 rows").arg(view->property("count").toInt());
        }
        for (int index = 0; index < count; ++index) {
            QQuickItem *row = viewRowAt(view, index);
            if (row == nullptr || !shown(row) || row->y() != index * rowHeight) {
                return QStringLiteral("row %1 out of place").arg(index);
            }
        }
        for (int index = count; index < 8; ++index) {
            const QString drawn = slotIsBlank(window, view, index);
            if (!drawn.isEmpty()) {
                return drawn;
            }
        }
        return {};
    };
    QTRY_COMPARE(drawnAsTheRows(8), QString());

    // From the library's menu: the two folders' rows alone.
    QVERIFY(collapseAll->property("enabled").toBool());
    QVERIFY(QMetaObject::invokeMethod(collapseAll, "click"));
    QTRY_COMPARE(drawnAsTheRows(2), QString());
    QCOMPARE(viewRowAt(view, 1)->property("rowTitle").toString(), QStringLiteral("Shelf"));

    // Opened again, from the pool, and collapsed by the controller as the
    // shortcut does.
    model.setExpandedKeys(allExpanded);
    QTRY_COMPARE(drawnAsTheRows(8), QString());
    QVERIFY(QMetaObject::invokeMethod(controller, "collapseAll"));
    QTRY_COMPARE(drawnAsTheRows(2), QString());

    // Left on one artist: its album and track leave, the rows below close
    // up over them.
    model.setExpandedKeys(allExpanded);
    QTRY_COMPARE(drawnAsTheRows(8), QString());
    QVERIFY(QMetaObject::invokeMethod(controller, "selectIndex", Q_ARG(QVariant, 1)));
    view->forceActiveFocus();
    QTRY_VERIFY(view->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Left);
    QTRY_COMPARE(drawnAsTheRows(6), QString());
    QCOMPARE(viewRowAt(view, 2)->property("rowTitle").toString(), QStringLiteral("Shelf"));
}

void UiMainWindowTest::regionHeadersNameTheRegionAndItsTotals() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QQuickItem *libraryHeader = named(window, "libraryHeader");
    QQuickItem *queueHeader = named(window, "queueHeader");
    QVERIFY(libraryHeader && queueHeader);
    QQuickItem *libraryTitle = itemNamed(libraryHeader, QStringLiteral("regionHeaderTitle"));
    QQuickItem *libraryTotals = itemNamed(libraryHeader, QStringLiteral("regionHeaderTotals"));
    QQuickItem *queueTitle = itemNamed(queueHeader, QStringLiteral("regionHeaderTitle"));
    QQuickItem *queueTotals = itemNamed(queueHeader, QStringLiteral("regionHeaderTotals"));
    QVERIFY(libraryTitle && libraryTotals && queueTitle && queueTotals);

    bridge->setProperty("libraryRootCount", 1);
    bridge->setProperty("libraryArtistCount", 12);
    bridge->setProperty("libraryAlbumCount", 28);
    bridge->setProperty("libraryTrackCount", 176);
    QTRY_COMPARE(libraryTotals->property("text").toString(),
                 QStringLiteral("12 artists · 28 albums · 176 tracks"));
    QCOMPARE(libraryTitle->property("text").toString(), QStringLiteral("Library"));
    QVERIFY(!libraryTitle->property("truncated").toBool());
    QCOMPARE(colorOf(libraryTotals), tokenHex(window, "textTertiary"));
    bridge->setProperty("libraryArtistCount", 1);
    QTRY_COMPARE(libraryTotals->property("text").toString(),
                 QStringLiteral("1 artist · 28 albums · 176 tracks"));
    // A scan shows its progress in the status bar, not after the totals.
    QQuickItem *scanCount = named(window, "statusBarScanCount");
    QVERIFY(scanCount != nullptr);
    // The status bar shows the scan of a connected bridge.
    bridge->setProperty("connected", true);
    bridge->setProperty("libraryScanProcessed", 41);
    bridge->setProperty("libraryScanDiscovered", 41);
    bridge->setProperty("libraryScanTotal", 120);
    bridge->setProperty("libraryScanInProgress", true);
    QTRY_VERIFY(shown(scanCount));
    QCOMPARE(scanCount->property("text").toString(), QStringLiteral("34%"));
    QCOMPARE(libraryTotals->property("text").toString(),
             QStringLiteral("1 artist · 28 albums · 176 tracks"));
    bridge->setProperty("libraryScanInProgress", false);
    QTRY_VERIFY(!shown(scanCount));

    // The queue's name and totals.
    setQueue(bridge, sampleQueueRows(3));
    bridge->setProperty("queueDurationText", QStringLiteral("3:00"));
    QTRY_COMPARE(queueTotals->property("text").toString(), QStringLiteral("3 tracks · 3:00"));
    QCOMPARE(queueTitle->property("text").toString(), QStringLiteral("Queue"));

    // Narrow: the library's totals keep the tracks only.
    window->resize(1000, 720);
    QTRY_COMPARE(libraryTotals->property("text").toString(), QStringLiteral("176 tracks"));
    QVERIFY(!libraryTitle->property("truncated").toBool());
}

void UiMainWindowTest::libraryHeaderSaysItHasNoFolders_data() {
    QTest::addColumn<qreal>("points");
    QTest::addColumn<bool>("narrow");
    QTest::newRow("10 pt") << 10.0 << false;
    QTest::newRow("10 pt, narrow") << 10.0 << true;
    QTest::newRow("24 pt") << 24.0 << false;
}

// Without a library folder the library's header says so where its totals
// go, in their quiet colour, and nothing else: no line under it and no
// button (the empty header read as a library that had not loaded); the
// queue's first-run message stays the one call to action. With a folder,
// the totals as ever, none while it has no tracks.
void UiMainWindowTest::libraryHeaderSaysItHasNoFolders() {
    QFETCH(qreal, points);
    QFETCH(bool, narrow);
    const ScopedApplicationFont font(points);
    MainWindowFixture fixture(narrow ? sized(1000, 720) : sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QCOMPARE(bridge->property("libraryRootCount").toInt(), 0);
    QQuickItem *header = named(window, "libraryHeader");
    QVERIFY(header != nullptr);
    QQuickItem *title = itemNamed(header, QStringLiteral("regionHeaderTitle"));
    QQuickItem *totals = itemNamed(header, QStringLiteral("regionHeaderTotals"));
    QVERIFY(title && totals);
    QTRY_VERIFY(shown(totals));
    QCOMPARE(totals->property("text").toString(), QStringLiteral("No folders"));
    QVERIFY(!totals->property("truncated").toBool());
    QVERIFY(!title->property("truncated").toBool());
    QCOMPARE(colorOf(totals), tokenHex(window, "textTertiary"));
    QVERIFY(!named(window, "libraryEmptyStateLabel")->isVisible());
    QVERIFY(shown(named(window, "queueFirstRunMessage")));

    // A folder, scanning: no totals until it has tracks.
    bridge->setProperty("libraryRootCount", 1);
    QTRY_COMPARE(totals->property("text").toString(), QString());
    bridge->setProperty("libraryArtistCount", 1);
    bridge->setProperty("libraryAlbumCount", 2);
    bridge->setProperty("libraryTrackCount", 9);
    // (At 24 pt the header shows the track total when they don't all fit.)
    QTRY_COMPARE(header->property("totals").toString(),
                 narrow ? QStringLiteral("9 tracks") : QStringLiteral("1 artist · 2 albums · 9 tracks"));
    // The folder removed again.
    bridge->setProperty("libraryRootCount", 0);
    bridge->setProperty("libraryTrackCount", 0);
    QTRY_COMPARE(totals->property("text").toString(), QStringLiteral("No folders"));
}

void UiMainWindowTest::queueHeaderTotalsReadAlikeInEveryWindow_data() {
    QTest::addColumn<qreal>("points");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, wide") << 10.0 << 1600;
    QTest::newRow("10 pt, narrow") << 10.0 << 1000;
    QTest::newRow("16 pt, wide") << 16.0 << 1600;
    QTest::newRow("16 pt, narrow") << 16.0 << 1000;
    QTest::newRow("24 pt, wide") << 24.0 << 1600;
    QTest::newRow("24 pt, narrow") << 24.0 << 1000;
    QTest::newRow("24 pt, 1650 px") << 24.0 << 1650;
    // Room for the library's totals whole at 24 pt.
    QTest::newRow("24 pt, 2400 px") << 24.0 << 2400;
}

// The queue's header reads the same in the wide window and the narrow one:
// at the default font its whole summary, the track count and the total
// length; at a font where the summary would not fit from the panes' inset
// to the end of the title column at its least width, as at 24 pt, the
// track count alone, in every window, as the library's header has it. The
// columns give the summary no room: the gaps are the font's, and Album
// keeps its default (at 24 pt in the default window the summary took Album
// down to nine characters, "Small Ho…" on every row, and pressed the
// focused Artist handle against "Artist"; before that, the wide window
// alone dropped the length). The header's accessible name keeps the whole
// totals. The columns stay put as the queue grows, from none to 99 tracks,
// and as the length passes an hour. The library's header shortens to its
// track total the same way.
void UiMainWindowTest::queueHeaderTotalsReadAlikeInEveryWindow() {
    QFETCH(qreal, points);
    QFETCH(int, width);
    const ScopedApplicationFont font(points);
    MainWindowFixture fixture(sized(width, 1000));
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QQuickItem *header = named(window, "queueRegionHeader");
    QQuickItem *pane = named(window, "queueHeader");
    QVERIFY(header != nullptr && pane != nullptr);
    QQuickItem *totals = itemNamed(header, QStringLiteral("regionHeaderTotals"));
    QQuickItem *title = itemNamed(header, QStringLiteral("regionHeaderTitle"));
    QQuickItem *length = named(window, "queueHeader_length");
    QQuickItem *artist = named(window, "queueHeader_artist");
    QQuickItem *album = named(window, "queueHeader_album");
    QVERIFY(totals && title && length && artist && album);
    QQuickItem *queuePane = named(window, "mainQueuePane");
    QVERIFY(queuePane != nullptr);
    const auto columnEdges = [&] {
        QList<qreal> edges;
        for (QQuickItem *column : {artist, album, length}) {
            edges << (column->isVisible() ? sceneRect(column).left() : -1.0)
                  << (column->isVisible() ? column->width() : -1.0);
        }
        return edges;
    };
    QTRY_VERIFY(!layoutPending(pane));
    const QList<qreal> empty = columnEdges();

    // Whole at the default font, the count alone at 24 pt; at 16 pt as the
    // font's summary has it, whatever the window's width.
    const bool whole = queuePane->property("summaryFits").toBool();
    if (points <= 10.0) {
        QVERIFY(whole);
    } else if (points >= 24.0) {
        QVERIFY(!whole);
    }
    const auto expected = [&](const QString &count, const QString &duration) {
        return whole ? count + QStringLiteral(" · ") + duration : count;
    };

    bridge->setProperty("queueDurationText", QStringLiteral("58:10"));
    setQueue(bridge, sampleQueueRows(9));
    QTRY_COMPARE(totals->property("text").toString(), expected(QStringLiteral("9 tracks"), QStringLiteral("58:10")));
    QTRY_VERIFY(!layoutPending(pane));
    QCOMPARE(columnEdges(), empty);

    bridge->setProperty("queueDurationText", QStringLiteral("1:05:52"));
    setQueue(bridge, sampleQueueRows(50));
    QTRY_COMPARE(totals->property("text").toString(),
                 expected(QStringLiteral("50 tracks"), QStringLiteral("1:05:52")));
    QTRY_VERIFY(!layoutPending(pane));
    QVERIFY(shown(totals));
    QVERIFY(!totals->property("truncated").toBool());
    QVERIFY(!title->property("truncated").toBool());
    QCOMPARE(columnEdges(), empty);
    // Clear of the next column's label.
    QQuickItem *next = artist->isVisible() ? artist : length;
    QVERIFY2(sceneRect(totals).left() + totals->property("contentWidth").toReal() < sceneRect(next).left(),
             qPrintable(describeRect(sceneRect(totals))));
    // The heading still names every total.
    QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(header);
    QVERIFY(accessible != nullptr);
    QVERIFY2(accessible->text(QAccessible::Name).endsWith(QStringLiteral("50 tracks · 1:05:52")),
             qPrintable(accessible->text(QAccessible::Name)));

    setQueue(bridge, sampleQueueRows(99));
    QTRY_COMPARE(totals->property("text").toString(),
                 expected(QStringLiteral("99 tracks"), QStringLiteral("1:05:52")));
    QTRY_VERIFY(!layoutPending(pane));
    QCOMPARE(columnEdges(), empty);

    // The font's gaps, which hold the resize handles' frames at their full
    // clearance, and Album at its default.
    if (!queuePane->property("compactColumns").toBool()) {
        const qreal scale = paletteOf(window)->property("rowHeight").toReal() / 26;
        QCOMPARE(queuePane->property("columnGap").toReal(), queuePane->property("standardColumnGap").toReal());
        QCOMPARE(queuePane->property("titleGap").toReal(), std::round(12 * scale));
        QCOMPARE(queuePane->property("handleClearance").toReal(),
                 std::max(4.0, std::round(2 + 2 * std::min(scale, 2.0))));
    }
    if (points <= 10.0) {
        // The handle's 15 px frame and 4 px either side of it.
        QCOMPARE(queuePane->property("columnGap").toReal(), 23.0);
        QCOMPARE(queuePane->property("titleGap").toReal(), 12.0);
        QVERIFY(album->isVisible() == (width > 1000));
    }
    if (album->isVisible()) {
        QCOMPARE(album->width(), queuePane->property("defaultAlbumColumnWidth").toReal());
    }
    if (width > 1000) {
        QVERIFY(artist->isVisible() && album->isVisible());
    }

    // The library's header likewise: its totals whole, or the track total
    // alone where they don't fit, never cut short (at a large font in a wide
    // window it dropped totals from the end and kept "13 artists", which
    // said less than "180 tracks" and differed from the narrow window).
    QQuickItem *libraryHeader = named(window, "libraryHeader");
    QVERIFY(libraryHeader != nullptr);
    QQuickItem *libraryTitle = itemNamed(libraryHeader, QStringLiteral("regionHeaderTitle"));
    QQuickItem *libraryTotals = itemNamed(libraryHeader, QStringLiteral("regionHeaderTotals"));
    QVERIFY(libraryTitle && libraryTotals);
    bridge->setProperty("libraryRootCount", 1);
    bridge->setProperty("libraryArtistCount", 13);
    bridge->setProperty("libraryAlbumCount", 29);
    bridge->setProperty("libraryTrackCount", 180);
    const QString all = QStringLiteral("13 artists · 29 albums · 180 tracks");
    const QString shortened = QStringLiteral("180 tracks");
    QTRY_VERIFY(shown(libraryTotals));
    QTRY_VERIFY(!layoutPending(libraryHeader));
    const QString libraryText = libraryTotals->property("text").toString();
    QVERIFY2(libraryText == all || libraryText == shortened, qPrintable(libraryText));
    if (points <= 10.0) {
        QCOMPARE(libraryText, width > 1000 ? all : shortened);
    } else if (points >= 24.0) {
        QCOMPARE(libraryText, width >= 2400 ? all : shortened);
    }
    QVERIFY(!libraryTotals->property("truncated").toBool());
    QVERIFY(!libraryTitle->property("truncated").toBool());
    // The heading still names every total where there is room for them.
    QAccessibleInterface *libraryAccessible = QAccessible::queryAccessibleInterface(libraryHeader);
    QVERIFY(libraryAccessible != nullptr);
    QVERIFY2(libraryAccessible->text(QAccessible::Name).endsWith(width > 1000 ? all : shortened),
             qPrintable(libraryAccessible->text(QAccessible::Name)));
}

void UiMainWindowTest::selectedQueueRowsNumberIsReadableAsDrawn_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
}

// A queue row's marks step up with its state, and its number, measured on
// the window as drawn, reads on each: its strongest pixel is over 4.5:1 on
// the row's tint under the pointer, on the focused list's selection and on
// the selection of a list without the focus. (A review measured 3.40:1, the
// plain tertiary colour on the selection: the queue row it read was under
// the search palette's selected result.) A selected row draws its length,
// artist and album in the selected row's colours, which stay over its
// number's contrast, and an unselected one in the plain ones. The place to
// play next steps up with the number beside it: the hovered row's colour
// under the pointer (the plain one drew a light hovered "1" at 3.86:1), the
// selected row's on the selection, and a step past it on a selected row
// under the pointer. A selected playing row's title and glyph take the amber
// made readable on the selection (on dark the map's amber is 4.18:1 on the
// hovered selection), an unselected one the map's own.
void UiMainWindowTest::selectedQueueRowsNumberIsReadableAsDrawn() {
    const KeepKirigamiDurations kirigamiDurations;
    QFETCH(bool, dark);
    const auto restorePalette = useDarkPalette(dark);
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QVariantList rows = sampleQueueRows(3);
    QVariantMap second = rows.at(1).toMap();
    second.insert(QStringLiteral("playNext"), 1);
    rows[1] = second;
    setQueue(bridge, rows);
    QObject *controller = window->findChild<QObject *>(QStringLiteral("queueController"));
    QQuickItem *view = named(window, "playlistView");
    QQuickItem *library = named(window, "libraryView");
    QVERIFY(controller && view && library);
    QTRY_VERIFY(viewRowAt(view, 2) != nullptr);
    const QPoint away =
        sceneRect(itemNamed(window->contentItem(), QStringLiteral("queueHeader"))).center().toPoint();
    const auto cellColor = [view](int row, const char *cell) {
        return colorOf(itemNamed(viewRowAt(view, row), QLatin1String(cell)));
    };

    const auto measure = [&](const QString &what, int row, const char *token) {
        QQuickItem *cell = itemNamed(viewRowAt(view, row), QStringLiteral("queueCell_order"));
        QVERIFY(cell != nullptr);
        QCOMPARE(colorOf(cell), tokenHex(window, token));
        QCOMPARE(cell->property("text").toString(), QString::number(row + 1));
        const QImage image = window->grabWindow().convertToFormat(QImage::Format_RGB32);
        const qreal scale = static_cast<qreal>(image.width()) / window->width();
        const QRectF rect = cell->mapRectToScene(QRectF(0, 0, cell->width(), cell->height()));
        const QRect device(QPoint(static_cast<int>(std::ceil(rect.left() * scale)),
                                  static_cast<int>(std::ceil(rect.top() * scale))),
                           QPoint(static_cast<int>(std::floor(rect.right() * scale)) - 1,
                                  static_cast<int>(std::floor(rect.bottom() * scale)) - 1));
        // The row's tint is the colour most of the cell is drawn in.
        QHash<QRgb, int> counts;
        for (int y = device.top(); y <= device.bottom(); ++y) {
            for (int x = device.left(); x <= device.right(); ++x) {
                ++counts[image.pixel(x, y)];
            }
        }
        QRgb tint = 0;
        int most = 0;
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
            if (it.value() > most) {
                most = it.value();
                tint = it.key();
            }
        }
        const QColor background = QColor::fromRgb(tint);
        QVERIFY2(!near(background, tokenOf(window, "view")),
                 qPrintable(what + QStringLiteral(": the row is not tinted")));
        QColor strongest = background;
        for (int y = device.top(); y <= device.bottom(); ++y) {
            for (int x = device.left(); x <= device.right(); ++x) {
                const QColor candidate = image.pixelColor(x, y);
                if (contrastRatio(candidate, background) > contrastRatio(strongest, background)) {
                    strongest = candidate;
                }
            }
        }
        qInfo("%s", qPrintable(describeContrast(what, strongest, background)));
        QVERIFY2(contrastRatio(strongest, background) >= 4.5,
                 qPrintable(describeContrast(what, strongest, background)));
    };

    // Under the pointer: the hover's tint, the number and the place to
    // play next stepped up.
    QCOMPARE(cellColor(1, "queueRowPlayNext"), tokenHex(window, "playNext"));
    QTest::mouseMove(window, sceneRect(viewRowAt(view, 1)).center().toPoint());
    QTRY_COMPARE(cellColor(1, "queueCell_order"), tokenHex(window, "textTertiaryHovered"));
    QTRY_VERIFY(itemNamed(viewRowAt(view, 1), QStringLiteral("rowBackgroundHover"))->opacity() == 1.0);
    QCOMPARE(cellColor(1, "queueRowPlayNext"), tokenHex(window, "playNextHovered"));
    measure(QStringLiteral("hovered row"), 1, "textTertiaryHovered");
    // Selected under the pointer, then with the pointer gone.
    QVERIFY(QMetaObject::invokeMethod(controller, "setSingleSelection", Q_ARG(QVariant, 1)));
    QTRY_VERIFY(rowTinted(view, 1));
    QTRY_COMPARE(cellColor(1, "queueCell_order"), tokenHex(window, "textTertiarySelected"));
    QCOMPARE(cellColor(1, "queueRowPlayNext"), tokenHex(window, "playNextSelectedHovered"));
    // The selection's tint drawn over the hover's, at the row's left end,
    // where it has no text.
    {
        QQuickItem *row = viewRowAt(view, 1);
        QQuickItem *tint = itemNamed(row, QStringLiteral("rowBackgroundTint"));
        QVERIFY(tint != nullptr && shown(tint));
        QVERIFY(itemNamed(row, QStringLiteral("rowBackgroundHover"))->isVisible());
        const QPointF corner = sceneRect(row).topLeft() + QPointF(2.5, 2.5);
        const QColor selected = tint->property("color").value<QColor>();
        QVERIFY(!near(selected, tokenOf(window, "hoveredRow")));
        QTRY_VERIFY2(near(Drawn(window).at(corner), selected),
                     qPrintable(Drawn(window).at(corner).name() + QStringLiteral(" for ") + selected.name()));
    }
    // With the pointer gone, the place to play next stays readable on the
    // selection's tint in every step of the hover's fade (#937: the
    // selected row's colour, at once, read 4.35:1 on the fading tint on
    // dark), and once the fade is done it is the selected row's.
    {
        QQuickItem *row = viewRowAt(view, 1);
        QQuickItem *hoverTint = itemNamed(row, QStringLiteral("rowBackgroundHover"));
        QQuickItem *tint = itemNamed(row, QStringLiteral("rowBackgroundTint"));
        QQuickItem *place = itemNamed(row, QStringLiteral("queueRowPlayNext"));
        QVERIFY(hoverTint && tint && place);
        // The fade a frame at a time, on the test's clock.
        SteppedAnimationDriver animations;
        QTest::mouseMove(window, away);
        QVERIFY(hoverTint->isVisible());
        int fading = 0;
        QString unreadable;
        for (int frame = 0; frame < 120 && hoverTint->isVisible(); ++frame) {
            const QColor ink = place->property("color").value<QColor>();
            const QColor ground = tint->property("color").value<QColor>();
            fading += hoverTint->opacity() > 0.0 && hoverTint->opacity() < 1.0 ? 1 : 0;
            if (unreadable.isEmpty() && contrastRatio(ink, ground) < 4.5) {
                unreadable = describeContrast(QStringLiteral("at hover %1").arg(hoverTint->opacity()), ink, ground);
            }
            QVERIFY(animations.step(16));
        }
        QVERIFY(!hoverTint->isVisible());
        QVERIFY2(unreadable.isEmpty(), qPrintable(unreadable));
        QVERIFY(fading > 0);
    }
    QTRY_COMPARE(cellColor(1, "queueRowPlayNext"), tokenHex(window, "playNextSelected"));

    // The queue has the focus: the selection's own tint.
    view->forceActiveFocus(Qt::MouseFocusReason);
    QTRY_VERIFY(view->hasActiveFocus());
    measure(QStringLiteral("focused list"), 1, "textTertiarySelected");
    // The selected row's other marks, and an unselected row's.
    QCOMPARE(cellColor(1, "queueCell_length"), tokenHex(window, "textSecondarySelected"));
    QCOMPARE(cellColor(2, "queueCell_length"), tokenHex(window, "textSecondary"));
    QCOMPARE(cellColor(1, "queueCell_artist"), tokenHex(window, "textColumnSelected"));
    QCOMPARE(cellColor(2, "queueCell_artist"), tokenHex(window, "textColumn"));
    // Another list has it: the inactive selection's tint.
    library->forceActiveFocus(Qt::MouseFocusReason);
    QTRY_VERIFY(!view->hasActiveFocus());
    measure(QStringLiteral("list without the focus"), 1, "textTertiarySelected");

    // The playing row's amber, made readable on the selection.
    bridge->setProperty("playingQueueIndex", 1);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(cellColor(1, "queueCell_title"), tokenHex(window, "nowSelected"));
    QCOMPARE(cellColor(1, "queueRowState"), tokenHex(window, "nowSelected"));
    QVERIFY(QMetaObject::invokeMethod(controller, "setSingleSelection", Q_ARG(QVariant, 2)));
    QTRY_VERIFY(rowTinted(view, 2));
    QTRY_COMPARE(cellColor(1, "queueCell_title"), tokenHex(window, "now"));
    QCOMPARE(cellColor(1, "queueRowState"), tokenHex(window, "now"));
    QCOMPARE(cellColor(1, "queueRowPlayNext"), tokenHex(window, "playNext"));
}

void UiMainWindowTest::libraryTreeMarksThePlayingTrackAndItsCollapsedAncestors() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    LibraryTreeModel &libraryModel = fixture.libraryModel;
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    showTree(libraryModel, kAllExpanded);
    QTRY_VERIFY(libraryRow(window, QStringLiteral("track")) != nullptr);
    const auto glyph = [](QQuickItem *row) { return itemNamed(row, QStringLiteral("libraryRowState")); };
    const auto glyphName = [&glyph](QQuickItem *row) {
        QQuickItem *item = row != nullptr ? glyph(row) : nullptr;
        return shown(item) ? item->property("source").toString() : QString();
    };
    const auto title = [](QQuickItem *row) { return itemNamed(row, QStringLiteral("libraryRowTitle")); };

    // Playing: an amber glyph in the album's chevron column, centred in it,
    // and a semibold amber title.
    playTrack(bridge);
    QQuickItem *track = libraryRow(window, QStringLiteral("track"));
    QTRY_COMPARE(glyphName(track), QStringLiteral("media-playback-start"));
    QCOMPARE(colorOf(glyph(track)), tokenHex(window, "now"));
    QCOMPARE(glyph(track)->width(), qreal(scaledSize(window, 12)));
    const qreal chevronSize = scaledSize(window, 16);
    QCOMPARE(xIn(track, "libraryRowState") + glyph(track)->width() / 2,
             xIn(libraryRow(window, QStringLiteral("album")), "libraryRowChevron") + chevronSize / 2);
    QCOMPARE(colorOf(title(track)), tokenHex(window, "now"));
    QCOMPARE(title(track)->property("font").value<QFont>().weight(), QFont::DemiBold);
    // Its expanded album and artist show nothing.
    QCOMPARE(glyphName(libraryRow(window, QStringLiteral("album"))), QString());
    QCOMPARE(glyphName(libraryRow(window, QStringLiteral("artist"))), QString());
    // Paused: the pause glyph, still amber.
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_COMPARE(glyphName(track), QStringLiteral("media-playback-pause"));
    QCOMPARE(colorOf(title(track)), tokenHex(window, "now"));
    // Stopped: a neutral stop mark, and the title as any other.
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_COMPARE(glyphName(track), QStringLiteral("media-playback-stop"));
    QCOMPARE(colorOf(glyph(track)), tokenHex(window, "textSecondary"));
    QCOMPARE(colorOf(title(track)), tokenHex(window, "text"));
    bridge->setProperty("playbackState", QStringLiteral("Playing"));

    // Expanded rows that hold it keep their names plain: the track shows.
    QTRY_COMPARE(colorOf(title(track)), tokenHex(window, "now"));
    QCOMPARE(colorOf(title(libraryRow(window, QStringLiteral("album")))), tokenHex(window, "text"));
    QCOMPARE(colorOf(title(libraryRow(window, QStringLiteral("artist")))), tokenHex(window, "text"));

    // A collapsed album that holds the playing track: its name amber and
    // semibold, as the queue's playing title, and no glyph at all, which
    // read as a play button. Its year stays tertiary.
    const auto checkName = [&](QQuickItem *row, bool paused) {
        const QString wrong = nameMarksNow(window, row, paused);
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
    };
    // Assistive technology hears it as well: the amber alone told nothing.
    const auto description = [](QQuickItem *row) {
        QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(row);
        return accessible != nullptr ? accessible->text(QAccessible::Description) : QString();
    };
    libraryModel.toggleKey(kAlbumKey);
    QTRY_VERIFY(libraryRow(window, QStringLiteral("track")) == nullptr);
    QQuickItem *album = libraryRow(window, QStringLiteral("album"));
    QVERIFY(album != nullptr);
    QTRY_COMPARE(colorOf(title(album)), tokenHex(window, "now"));
    checkName(album, false);
    QCOMPARE(description(album), QStringLiteral("Album, collapsed, contains the playing track"));
    QCOMPARE(glyphName(album), QString());
    QCOMPARE(colorOf(itemNamed(album, QStringLiteral("libraryRowYear"))), tokenHex(window, "textTertiary"));
    // On a hovered and a selected row too: the same amber, over both tints.
    QObject *controller = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QVERIFY(QMetaObject::invokeMethod(controller, "selectIndex", Q_ARG(QVariant, 1)));
    named(window, "libraryView")->forceActiveFocus();
    QTest::mouseMove(window, sceneRect(album).center().toPoint());
    QTRY_VERIFY(shown(itemNamed(album, QStringLiteral("rowBackgroundHover"))));
    QTRY_VERIFY(shown(itemNamed(album, QStringLiteral("rowBackgroundTint"))));
    checkName(album, false);
    // Paused there, quieter by the selection's own opacity, still 4.5:1
    // on the hovered selection.
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_VERIFY(colorOf(title(album)) != tokenHex(window, "nowSelected"));
    checkName(album, true);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(colorOf(title(album)), tokenHex(window, "nowSelected"));
    // The row's drawing, under the clip it has while it folds.
    const QList<QQuickItem *> children = itemNamed(album, QStringLiteral("libraryRowContent"))->childItems();
    QVERIFY(children.indexOf(title(album))
            > children.indexOf(itemNamed(album, QStringLiteral("rowBackgroundTint"))->parentItem()));
    QTest::mouseMove(window, QPoint(window->width() - 10, window->height() - 60));
    QVERIFY(QMetaObject::invokeMethod(controller, "clearPrimarySelection"));
    libraryModel.clearSelection();
    // So does a collapsed artist.
    libraryModel.collapseAll();
    QTRY_VERIFY(libraryRow(window, QStringLiteral("album")) == nullptr);
    QQuickItem *artist = libraryRow(window, QStringLiteral("artist"));
    QVERIFY(artist != nullptr);
    QTRY_COMPARE(colorOf(title(artist)), tokenHex(window, "now"));
    checkName(artist, false);
    // Paused: the same amber, quieter, still 4.5:1 on the row; stopped,
    // the name as any other: amber means now.
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_VERIFY(colorOf(title(artist)) != tokenHex(window, "now"));
    checkName(artist, true);
    QCOMPARE(description(artist), QStringLiteral("Artist, collapsed, contains the paused track"));
    const qreal pausedOpacity = paletteOf(window)->property("nowPausedOpacity").toReal();
    QVERIFY2(pausedOpacity >= 0.7 && pausedOpacity < 1.0, qPrintable(QString::number(pausedOpacity)));
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_COMPARE(colorOf(title(artist)), tokenHex(window, "text"));
    QCOMPARE(title(artist)->property("font").value<QFont>().weight(), QFont::Normal);
    QCOMPARE(description(artist), QStringLiteral("Artist, collapsed"));
    // Another track, in other rows: nothing.
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(colorOf(title(artist)), tokenHex(window, "now"));
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/Artist B/Album/01.flac"));
    bridge->setProperty("currentTrackTreeKeys", QStringList{QStringLiteral("artist|Artist B")});
    QTRY_COMPARE(colorOf(title(artist)), tokenHex(window, "text"));
    QCOMPARE(description(artist), QStringLiteral("Artist, collapsed"));
}

// A name too long for its row elides before the year, which keeps its
// place, and turns amber as it is, with nothing after it.
void UiMainWindowTest::collapsedRowNameElidesBeforeTheYear() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    const QString longName = QStringLiteral("An Album Whose Name Runs On ") + QStringLiteral("And On ").repeated(30);
    showTree(fixture.libraryModel, {kArtistKey}, QStringLiteral("/music/Artist A"), longName);
    QQuickItem *album = nullptr;
    QTRY_VERIFY((album = libraryRow(window, QStringLiteral("album"))) != nullptr);
    QQuickItem *title = itemNamed(album, QStringLiteral("libraryRowTitle"));
    QQuickItem *year = itemNamed(album, QStringLiteral("libraryRowYear"));
    QVERIFY(title != nullptr && shown(year));
    QVERIFY(title->property("implicitWidth").toReal() > title->width());
    // The year at the text's right end, the name's box a gap before it.
    QCOMPARE(year->x() + year->width(), textEndIn(album));
    QCOMPARE(title->x() + title->width(), year->x() - 8);
    const QRectF yearRect = sceneRect(year);

    playTrack(bridge);
    QTRY_COMPARE(colorOf(title), tokenHex(window, "now"));
    const QString wrong = nameMarksNow(window, album, false);
    QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
    QVERIFY(title->property("truncated").toBool());
    QCOMPARE(title->x() + title->width(), year->x() - 8);
    QCOMPARE(sceneRect(year), yearRect);
}

void UiMainWindowTest::collapsedArtistMarkFollowsTheBackendsGroupingNotItsPath() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    const auto artistMark = [&]() {
        QQuickItem *artist = libraryRow(window, QStringLiteral("artist"));
        QQuickItem *title = artist != nullptr ? itemNamed(artist, QStringLiteral("libraryRowTitle")) : nullptr;
        return title != nullptr && colorOf(title) == tokenHex(window, "now");
    };
    // One artist gathers a loose file right in the library folder, tagged
    // with its name, and an album track in its own folder. Its row has the
    // path of whichever the backend met first, which a rescan can change.
    for (const QString &artistPath : {QStringLiteral("/music"), QStringLiteral("/music/Artist A")}) {
        showTree(fixture.libraryModel, {}, artistPath);
        QTRY_VERIFY(libraryRow(window, QStringLiteral("artist")) != nullptr);
        QCOMPARE(libraryRow(window, QStringLiteral("artist"))->property("openPathResolved").toString(),
                 artistPath);
        // The loose file.
        bridge->setProperty("currentTrackPath", QStringLiteral("/music/single.flac"));
        bridge->setProperty("currentTrackTreeKeys", QStringList{QStringLiteral("root|/music"), kArtistKey});
        QTRY_VERIFY(artistMark());
        // The album track.
        bridge->setProperty("currentTrackPath", kTrackPath);
        bridge->setProperty("currentTrackTreeKeys",
                            QStringList{QStringLiteral("root|/music"), kArtistKey, kAlbumKey});
        QTRY_VERIFY(artistMark());
        // A track the library does not have: no rows hold it.
        bridge->setProperty("currentTrackPath", QStringLiteral("/music/Artist A/elsewhere.flac"));
        bridge->setProperty("currentTrackTreeKeys", QStringList{});
        QTRY_VERIFY(!artistMark());
    }
}

void UiMainWindowTest::queueScrollThumbReadsOnTheView_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
}

// The lists' scrollbar thumb, as drawn on the view: at rest 3:1 and more,
// the least for a mark that is not text, as the position cue of a long
// list (at 22 % of the text it was 2.0:1 on dark and 1.56:1 on light, and
// faded into the view); under the pointer, as it widens, a clear step
// stronger, and held down a step stronger still.
void UiMainWindowTest::queueScrollThumbReadsOnTheView() {
    QFETCH(bool, dark);
    // Breeze Dark's Kirigami colours too: the thumb is mixed from its text.
    std::optional<BreezeDarkScheme> breezeDark;
    if (dark) {
        breezeDark.emplace();
        QVERIFY(breezeDark->isSet());
    }
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QCOMPARE(paletteOf(window)->property("themeIsDark").toBool(), dark);
    QQuickItem *queueView = named(window, "playlistView");
    QQuickItem *scrollBar = named(window, "queueScrollBar");
    QVERIFY(queueView && scrollBar);
    setQueue(bridgeOf(window), sampleQueueRows(80));
    QTRY_VERIFY(scrollBar->isVisible());
    QQuickItem *thumb = itemNamed(scrollBar, QStringLiteral("laneScrollBarThumb"));
    QVERIFY(thumb != nullptr);
    // The pointer off the lane: a test before this one may have left it there.
    QTest::mouseMove(window, QPoint(2, window->height() - 2));
    QTRY_VERIFY(!scrollBar->property("engaged").toBool());
    const QColor view = tokenOf(window, "view");
    const auto drawnThumb = [&]() { return Drawn(window).at(sceneRect(thumb).center()); };

    QCOMPARE(sceneRect(thumb).width(), 4.0);
    QCOMPARE(colorOf(thumb), tokenHex(window, "scrollThumb"));
    QTRY_VERIFY(near(drawnThumb(), tokenOf(window, "scrollThumb")));
    const QColor rest = drawnThumb();
    QVERIFY2(contrastRatio(rest, view) >= 3.0, qPrintable(describeContrast(QStringLiteral("resting thumb"), rest, view)));

    const QPoint onThumb = sceneRect(thumb).center().toPoint();
    QTest::mouseMove(window, onThumb);
    QTRY_VERIFY(scrollBar->property("engaged").toBool());
    QCOMPARE(colorOf(thumb), tokenHex(window, "scrollThumbHovered"));
    QTRY_VERIFY(near(drawnThumb(), tokenOf(window, "scrollThumbHovered")));
    const QColor hovered = drawnThumb();
    QVERIFY2(contrastRatio(hovered, view) >= contrastRatio(rest, view) + 1.0,
             qPrintable(describeContrast(QStringLiteral("hovered thumb"), hovered, view)));

    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, onThumb);
    QTRY_VERIFY(scrollBar->property("pressed").toBool());
    QCOMPARE(colorOf(thumb), tokenHex(window, "scrollThumbPressed"));
    QTRY_VERIFY(near(drawnThumb(), tokenOf(window, "scrollThumbPressed")));
    const QColor pressed = drawnThumb();
    QVERIFY2(contrastRatio(pressed, view) >= contrastRatio(hovered, view) + 1.0,
             qPrintable(describeContrast(QStringLiteral("pressed thumb"), pressed, view)));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, onThumb);
    QTRY_VERIFY(!scrollBar->property("pressed").toBool());
    QTest::mouseMove(window, QPoint(2, window->height() - 2));
    QTRY_VERIFY(!scrollBar->property("engaged").toBool());
}

// While the queue is empty, its hint says to press Enter to play the
// library's selection, and the library has the keyboard from the start:
// the row Enter plays is ringed then, with the pointer in use too (nothing
// showed which row it was). With tracks in the queue, a pointer user's
// library rings nothing, as before.
void UiMainWindowTest::libraryRingsTheEnterTargetWhileTheQueueIsEmpty() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRootCount", 1);
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(view != nullptr);
    fixture.libraryModel.setLibraryTreeFromBinary(manyArtistsTree(3));
    QTRY_COMPARE(view->property("count").toInt(), 3);
    QTRY_VERIFY(view->hasActiveFocus());
    QQuickItem *library = named(window, "libraryPane");
    QVERIFY(library != nullptr);
    QVERIFY(!library->property("keyboardInUse").toBool());
    QTRY_VERIFY(shown(named(window, "queueEmptyExplanation")));
    QTRY_COMPARE(ringedRowsOf(view).size(), 1);
    // Enter plays the ringed row.
    const QList<int> ringed = ringedRowsOf(view);
    QQuickItem *enterRow = viewRowAt(view, ringed.first());
    QVERIFY(enterRow->property("rowRinged").toBool());
    // It is not the keyboard's row: an unreadable track's reason stays off
    // until the pointer or the keyboard asks for it.
    QVERIFY(!enterRow->property("rowCurrent").toBool());

    setQueue(bridge, sampleQueueRows(3));
    QTRY_VERIFY(ringedRowsOf(view).isEmpty());
    QVERIFY(view->hasActiveFocus());

    setQueue(bridge, {});
    QTRY_COMPARE(ringedRowsOf(view), ringed);

    // Elsewhere, the library's row is not where Enter acts: no ring.
    named(window, "playlistView")->forceActiveFocus(Qt::OtherFocusReason);
    QTRY_VERIFY(ringedRowsOf(view).isEmpty());
}

// Tab into the queue gives the focus to the row the keyboard is on, the
// one with the ring, so a screen reader reads its number, title, artist and
// state, and the keys go on from it. The bare list had the focus when the
// queue's rows came after the window opened, and a screen reader read only
// "Queue, list"; otherwise its first row did, wherever the ring was.
void UiMainWindowTest::tabIntoTheQueueFocusesItsCurrentRow() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    const bool accessibilityWasActive = QAccessible::isActive();
    QAccessible::setActive(true);
    const auto restoreAccessibility = qScopeGuard([accessibilityWasActive] {
        QAccessible::setActive(accessibilityWasActive);
    });
    QObject *bridge = bridgeOf(window);
    QQuickItem *queueView = named(window, "playlistView");
    QObject *queue = window->findChild<QObject *>(QStringLiteral("queueController"));
    QVERIFY(queueView && queue);
    // What the focus is on, as a screen reader is told: the item with the
    // keyboard's focus, or the nearest item above it with a role.
    const auto focused = [window]() -> QAccessibleInterface * {
        for (QQuickItem *item = window->activeFocusItem(); item != nullptr; item = item->parentItem()) {
            QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(item);
            if (accessible != nullptr && accessible->role() != QAccessible::NoRole
                && accessible->role() != QAccessible::Client) {
                return accessible;
            }
        }
        return nullptr;
    };
    const auto focusedName = [&focused]() {
        QAccessibleInterface *accessible = focused();
        return accessible != nullptr ? accessible->text(QAccessible::Name) : QString();
    };

    // The rows come after the window has opened; the fourth plays.
    setQueue(bridge, sampleQueueRows(20));
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/3.flac"));
    bridge->setProperty("playingQueueIndex", 3);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(queueView->property("count").toInt(), 20);
    tabInto(window, queueView);
    QTRY_COMPARE(ringedRowsOf(queueView), QList<int>{3});
    QTRY_COMPARE(window->activeFocusItem(), viewRowAt(queueView, 3));
    QVERIFY(focused() != nullptr);
    QCOMPARE(focused()->role(), QAccessible::ListItem);
    QCOMPARE(focusedName(), QStringLiteral("Track 4: Track 3, Artist 3, Album, 1:00, playing"));
    QVERIFY(focused()->state().focused);

    // Down goes on from it, and the focus with the ring.
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(queue->property("selectedIndices").toList(), QVariantList{4});
    QTRY_COMPARE(ringedRowsOf(queueView), QList<int>{4});
    QTRY_COMPARE(window->activeFocusItem(), viewRowAt(queueView, 4));
    QCOMPARE(focusedName(), QStringLiteral("Track 5: Track 4, Artist 4, Album, 1:00"));

    // Emptied, the list itself; filled again, stopped, the first row.
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    bridge->setProperty("playingQueueIndex", -1);
    setQueue(bridge, QVariantList{});
    QVERIFY(QMetaObject::invokeMethod(queue, "clearSelection"));
    queue->setProperty("focusRowIndex", -1);
    QTRY_COMPARE(queueView->property("count").toInt(), 0);
    QTRY_VERIFY(queueView->hasActiveFocus());
    QCOMPARE(window->activeFocusItem(), queueView);
    QCOMPARE(focused()->role(), QAccessible::List);
    setQueue(bridge, sampleQueueRows(5));
    QTRY_COMPARE(queueView->property("count").toInt(), 5);
    tabInto(window, queueView);
    QTRY_COMPARE(ringedRowsOf(queueView), QList<int>{0});
    QTRY_COMPARE(window->activeFocusItem(), viewRowAt(queueView, 0));
    QCOMPARE(focusedName(), QStringLiteral("Track 1: Track 0, Artist 0, Album, 1:00"));
}

// Tab into the library gives the focus to the row the keyboard is on, the
// one with the ring, so a screen reader reads its title and kind, and the
// keys go on from it. Its first row had the focus wherever the ring was:
// on the playing track's row, a clicked row, or one Show in Library chose.
// The focus stays with the row as rows above it open and close, as the row
// moves in a new tree, and through Collapse All.
void UiMainWindowTest::tabIntoTheLibraryFocusesItsCurrentRow() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    const bool accessibilityWasActive = QAccessible::isActive();
    QAccessible::setActive(true);
    const auto restoreAccessibility = qScopeGuard([accessibilityWasActive] {
        QAccessible::setActive(accessibilityWasActive);
    });
    QObject *bridge = bridgeOf(window);
    LibraryTreeModel &model = fixture.libraryModel;
    QQuickItem *view = named(window, "libraryView");
    QObject *library = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QVERIFY(view && library);
    // What the focus is on, as a screen reader is told: the item with the
    // keyboard's focus, or the nearest item above it with a role.
    const auto focused = [window]() -> QAccessibleInterface * {
        for (QQuickItem *item = window->activeFocusItem(); item != nullptr; item = item->parentItem()) {
            QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(item);
            if (accessible != nullptr && accessible->role() != QAccessible::NoRole
                && accessible->role() != QAccessible::Client) {
                return accessible;
            }
        }
        return nullptr;
    };
    // Empty when the focus is on row `index`, whose title is `title`, and
    // it has the ring; else what is wrong.
    const auto focusIsOn = [&](int index, const QString &title) -> QString {
        QQuickItem *row = viewRowAt(view, index);
        if (row == nullptr) {
            return QStringLiteral("no row %1").arg(index);
        }
        if (window->activeFocusItem() != row) {
            const QQuickItem *item = window->activeFocusItem();
            return QStringLiteral("the focus is on %1 (%2), not row %3")
                .arg(item != nullptr ? item->property("rowTitle").toString() : QStringLiteral("nothing"),
                     item != nullptr ? QString::fromLatin1(item->metaObject()->className()) : QString())
                .arg(index);
        }
        QAccessibleInterface *accessible = focused();
        if (accessible == nullptr || accessible->role() != QAccessible::TreeItem) {
            return QStringLiteral("not a tree item");
        }
        if (accessible->text(QAccessible::Name) != title) {
            return QStringLiteral("read as \"%1\"").arg(accessible->text(QAccessible::Name));
        }
        if (!accessible->state().focused) {
            return QStringLiteral("not read as focused");
        }
        if (ringedRowsOf(view) != QList<int>{index}) {
            return QStringLiteral("the ring is elsewhere");
        }
        return {};
    };

    // Two library folders, each an artist with an album of one track.
    const QString first = QStringLiteral("/music/Artist A/Album A/01.flac");
    const QString second = QStringLiteral("/shelf/Artist B/Album B/01.flac");
    const QString shelfKey = QStringLiteral("root|/shelf");
    const QString artistB = QStringLiteral("artist|Artist B");
    const QString albumB = QStringLiteral("album|Artist B|Album B");
    const QString firstKey = QStringLiteral("track|") + first;
    const QList<TreeRow> music{
        {0, 0, 0, 1, 0, QStringLiteral("Music"), kRootKey, QString(), QStringLiteral("/music"), {}},
        {1, 1, 0, 1, 0, QStringLiteral("Artist A (1)"), kArtistKey, QStringLiteral("Artist A"),
         QStringLiteral("/music/Artist A"), {}},
        {2, 2, 0, 1, 2005, QStringLiteral("Album A"), kAlbumKey, QStringLiteral("Artist A"),
         QStringLiteral("/music/Artist A/Album A"), {}},
        {4, 3, 1, 0, 0, QStringLiteral("First"), firstKey, QStringLiteral("Artist A"), first, first},
    };
    const QList<TreeRow> shelf{
        {0, 0, 0, 1, 0, QStringLiteral("Shelf"), shelfKey, QString(), QStringLiteral("/shelf"), {}},
        {1, 1, 0, 1, 0, QStringLiteral("Artist B (1)"), artistB, QStringLiteral("Artist B"),
         QStringLiteral("/shelf/Artist B"), {}},
        {2, 2, 0, 1, 2010, QStringLiteral("Album B"), albumB, QStringLiteral("Artist B"),
         QStringLiteral("/shelf/Artist B/Album B"), {}},
        {4, 3, 1, 0, 0, QStringLiteral("Other"), QStringLiteral("track|") + second, QStringLiteral("Artist B"), second,
         second},
    };
    const QStringList allExpanded{kRootKey, shelfKey, kArtistKey, kAlbumKey, artistB, albumB};
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music"), QStringLiteral("/shelf")});
    model.setExpandedKeys(allExpanded);
    model.setLibraryTreeFromBinary(treeOf(music + shelf));
    QTRY_COMPARE(view->property("count").toInt(), 8);

    // The second folder's track plays: Tab lands on its row.
    bridge->setProperty("currentTrackPath", second);
    bridge->setProperty("currentTrackTreeKeys", QStringList{shelfKey, artistB, albumB});
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    tabInto(window, view);
    QTRY_COMPARE(focusIsOn(7, QStringLiteral("Other")), QString());
    // Up goes on from it, and the focus with the ring.
    QTest::keyClick(window, Qt::Key_Up);
    QTRY_COMPARE(library->property("selectedSelectionKey").toString(), albumB);
    QTRY_COMPARE(focusIsOn(6, QStringLiteral("Album B")), QString());

    // Rows above it close and open: the focus stays on it.
    model.toggleKey(kArtistKey);
    QTRY_COMPARE(view->property("count").toInt(), 6);
    QTRY_COMPARE(focusIsOn(4, QStringLiteral("Album B")), QString());
    model.toggleKey(kArtistKey);
    QTRY_COMPARE(view->property("count").toInt(), 8);
    QTRY_COMPARE(focusIsOn(6, QStringLiteral("Album B")), QString());

    // A clicked row, Tab coming back to the library.
    QQuickItem *clicked = viewRowAt(view, 2);
    QVERIFY(clicked != nullptr);
    const QRectF clickedRect = sceneRect(clicked);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      QPointF(clickedRect.right() - 48, clickedRect.center().y()).toPoint());
    QTRY_COMPARE(library->property("selectedSelectionKey").toString(), kAlbumKey);
    tabInto(window, view);
    QTRY_COMPARE(focusIsOn(2, QStringLiteral("Album A")), QString());

    // Show in Library, from elsewhere.
    named(window, "transportButton_playPause")->forceActiveFocus(Qt::TabFocusReason);
    QVERIFY(QMetaObject::invokeMethod(bridge, "libraryRevealRequested",
                                      Q_ARG(QVariant, QVariant(QStringList{kRootKey, kArtistKey, kAlbumKey})),
                                      Q_ARG(QString, firstKey)));
    QTRY_COMPARE(library->property("selectedSelectionKey").toString(), firstKey);
    tabInto(window, view);
    QTRY_COMPARE(focusIsOn(3, QStringLiteral("First")), QString());

    // New trees: the shelf gains an album, then comes first. Its rows
    // stay, and the music folder's leave and come back after them, the
    // row with the focus among them.
    const QString third = QStringLiteral("/shelf/Artist B/Album C/01.flac");
    const QString albumC = QStringLiteral("album|Artist B|Album C");
    QList<TreeRow> largerShelf = shelf;
    largerShelf[1].childCount = 2;
    largerShelf.push_back({2, 2, 0, 1, 2012, QStringLiteral("Album C"), albumC, QStringLiteral("Artist B"),
                           QStringLiteral("/shelf/Artist B/Album C"), {}});
    largerShelf.push_back({4, 3, 1, 0, 0, QStringLiteral("Third"), QStringLiteral("track|") + third,
                           QStringLiteral("Artist B"), third, third});
    model.setExpandedKeys(allExpanded + QStringList{albumC});
    model.setLibraryTreeFromBinary(treeOf(music + largerShelf));
    QTRY_COMPARE(view->property("count").toInt(), 10);
    QTRY_COMPARE(focusIsOn(3, QStringLiteral("First")), QString());
    model.setLibraryTreeFromBinary(treeOf(largerShelf + music));
    QTRY_COMPARE(model.indexForSelectionKey(firstKey), 9);
    QTRY_COMPARE(focusIsOn(9, QStringLiteral("First")), QString());

    // Collapse All leaves the folders' rows; the row went with its
    // folder's children, so its folder's row has the focus at once.
    QVERIFY(QMetaObject::invokeMethod(library, "collapseAll"));
    QTRY_COMPARE(view->property("count").toInt(), 2);
    QTRY_COMPARE(focusIsOn(1, QStringLiteral("Music")), QString());
    QCOMPARE(library->property("currentRowKey").toString(), kRootKey);
}

// Tab into the library or the queue with no row selected: a row it shows
// becomes the current one and has the 1 px ring, so the keyboard's place
// shows. Nothing is selected and the view stays where it is.
void UiMainWindowTest::listsRingARowAsTheKeyboardComesIn() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    LibraryTreeModel &libraryModel = fixture.libraryModel;
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    showTree(libraryModel, kAllExpanded);
    QTRY_VERIFY(libraryRow(window, QStringLiteral("track")) != nullptr);
    QQuickItem *libraryView = named(window, "libraryView");
    QQuickItem *queueView = named(window, "playlistView");
    QObject *library = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QObject *queue = window->findChild<QObject *>(QStringLiteral("queueController"));
    QVERIFY(libraryView && queueView && library && queue);
    // Whether row `index` of `view` has the ring alone: no selection tint.
    const auto ringedAlone = [](QQuickItem *view, int index) {
        QQuickItem *row = viewRowAt(view, index);
        QQuickItem *tint = row != nullptr ? itemNamed(row, QStringLiteral("rowBackgroundTint")) : nullptr;
        return shown(tint) && QQmlProperty(tint, QStringLiteral("border.width")).read().toReal() == 1.0
            && tint->property("color").value<QColor>().alpha() == 0;
    };

    // The library: its first row, with nothing selected.
    tabInto(window, libraryView);
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{0});
    QVERIFY(ringedAlone(libraryView, 0));
    QCOMPARE(library->property("selectedSelectionKey").toString(), QString());
    QCOMPARE(libraryModel.selectedKeys(), QStringList());
    // The keys go on from it: Down selects the next row.
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(library->property("selectedSelectionKey").toString(),
                 viewRowAt(libraryView, 1)->property("selectionKeyResolved").toString());
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{1});
    QVERIFY(!ringedAlone(libraryView, 1));
    // Deselected, the row stays the current one.
    QVERIFY(QMetaObject::invokeMethod(library, "clearPrimarySelection"));
    libraryModel.clearSelection();
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{1});
    QVERIFY(ringedAlone(libraryView, 1));

    // Playing, a fresh tree rings the playing track's row,
    playTrack(bridge);
    library->setProperty("focusSelectionKey", QString());
    tabInto(window, libraryView);
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{2});
    QVERIFY(ringedAlone(libraryView, 2));
    // or the collapsed row that holds it.
    library->setProperty("focusSelectionKey", QString());
    libraryModel.toggleKey(kAlbumKey);
    QTRY_VERIFY(libraryRow(window, QStringLiteral("track")) == nullptr);
    tabInto(window, libraryView);
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{1});
    QCOMPARE(libraryModel.selectedKeys(), QStringList());
    // Without the keyboard, no ring.
    tabInto(window, queueView);
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{});

    // The queue, scrolled down: its first row shown, and it stays put.
    setQueue(bridge, sampleQueueRows(80));
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_COMPARE(queueView->property("count").toInt(), 80);
    const qreal rowHeight = queueView->property("rowHeight").toReal();
    QVERIFY(rowHeight > 0);
    named(window, "transportButton_playPause")->forceActiveFocus(Qt::TabFocusReason);
    queueView->setProperty("contentY", 10 * rowHeight);
    QTRY_VERIFY(viewRowAt(queueView, 10) != nullptr);
    tabInto(window, queueView);
    QTRY_COMPARE(ringedRowsOf(queueView), QList<int>{10});
    QVERIFY(ringedAlone(queueView, 10));
    QCOMPARE(queueView->property("contentY").toReal(), 10 * rowHeight);
    QCOMPARE(queue->property("selectedIndices").toList().size(), 0);
    // Enter plays the ringed row.
    QJSValue played = fixture.engine.newObject();
    queue->setProperty("playAt", QVariant::fromValue(
        fixture.engine.evaluate(QStringLiteral("(function(played) { return function(index) { played.index = index } })"))
            .call({played})));
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(played.property(QStringLiteral("index")).toInt(), 10);
    // The playing row, when it shows,
    bridge->setProperty("playingQueueIndex", 14);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    queue->setProperty("focusRowIndex", -1);
    tabInto(window, queueView);
    QTRY_COMPARE(ringedRowsOf(queueView), QList<int>{14});
    QCOMPARE(queueView->property("contentY").toReal(), 10 * rowHeight);
    // but not one off the view: the queue does not move to it.
    bridge->setProperty("playingQueueIndex", 2);
    queue->setProperty("focusRowIndex", -1);
    tabInto(window, queueView);
    QTRY_COMPARE(ringedRowsOf(queueView), QList<int>{10});
    QCOMPARE(queueView->property("contentY").toReal(), 10 * rowHeight);
    QCOMPARE(queue->property("selectedIndices").toList().size(), 0);
    // Down goes on from it, selecting the next row.
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(queue->property("selectedIndices").toList(), QVariantList{11});
    QTRY_COMPARE(ringedRowsOf(queueView), QList<int>{11});
}

// The current-row ring shows where the keyboard is, so it shows only
// while the keyboard is in use: at launch, where the library has the
// focus, no row is ringed, as the user has chosen none (the library's
// current row had a focus box at launch, a third row state beside the
// selection and "now"), and the first arrow key rings the row it moves
// to; after a click, which selects with the tint alone, no list rings a
// row, the library's nor the queue's. Tab or a key press brings it back.
void UiMainWindowTest::listsRingTheCurrentRowOnlyForTheKeyboard() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    showTree(fixture.libraryModel, kAllExpanded);
    QTRY_VERIFY(libraryRow(window, QStringLiteral("track")) != nullptr);
    setQueue(bridge, sampleQueueRows(5));
    QQuickItem *libraryView = named(window, "libraryView");
    QQuickItem *queueView = named(window, "playlistView");
    QVERIFY(libraryView && queueView);
    QTRY_COMPARE(queueView->property("count").toInt(), 5);
    const auto clickRow = [window](QQuickItem *view, int index, const char *cell) {
        QQuickItem *row = viewRowAt(view, index);
        QVERIFY(row != nullptr);
        QQuickItem *target = itemNamed(row, QString::fromLatin1(cell));
        QVERIFY(target != nullptr);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(target).center().toPoint());
    };

    // At launch: the library has the focus and a current row, the first,
    // but neither list rings a row.
    QTRY_VERIFY(libraryView->hasActiveFocus());
    QTRY_COMPARE(libraryView->property("currentIndex").toInt(), 0);
    QCOMPARE(ringedRowsOf(libraryView), QList<int>{});
    QCOMPARE(ringedRowsOf(queueView), QList<int>{});
    // The first arrow key rings the row it moves to.
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{1});
    QCOMPARE(ringedRowsOf(queueView), QList<int>{});

    // A click selects with the tint alone, and the ring goes.
    clickRow(libraryView, 1, "libraryRowTitle");
    QTRY_VERIFY(rowTinted(libraryView, 1));
    QVERIFY(libraryView->hasActiveFocus());
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{});
    QCOMPARE(ringedRowsOf(queueView), QList<int>{});
    // A key in the list rings the row it moves to.
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{2});
    // A modifier alone, as for a Ctrl+click, is not the keyboard taking over.
    clickRow(libraryView, 1, "libraryRowTitle");
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{});
    QTest::keyClick(window, Qt::Key_Control);
    QCOMPARE(ringedRowsOf(libraryView), QList<int>{});

    // Tab into the queue: its current row is ringed, and the library's
    // ring is gone with the focus.
    queueView->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(queueView->hasActiveFocus());
    QTRY_COMPARE(ringedRowsOf(queueView), QList<int>{0});
    QCOMPARE(ringedRowsOf(libraryView), QList<int>{});
    // A click on a queue row selects it with the tint alone.
    clickRow(queueView, 3, "queueCell_title");
    QTRY_VERIFY(rowTinted(queueView, 3));
    QCOMPARE(ringedRowsOf(queueView), QList<int>{});
    // Backtab to the library: its selected row is ringed again.
    libraryView->forceActiveFocus(Qt::BacktabFocusReason);
    QTRY_VERIFY(libraryView->hasActiveFocus());
    QTRY_COMPARE(ringedRowsOf(libraryView), QList<int>{1});
    QVERIFY(rowTinted(libraryView, 1));
}

void UiMainWindowTest::unreadableTracksAreMarkedFromTheIssueHistory() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QObject *errors = window->findChild<QObject *>(QStringLiteral("errorController"));
    QVERIFY(errors != nullptr);
    showTree(fixture.libraryModel, kAllExpanded);
    QVariantList rows = sampleQueueRows(2);
    QVariantMap second = rows.at(1).toMap();
    second.insert(QStringLiteral("path"), kTrackPath);
    // Marked to play next too (its place's tooltip yields to the reason).
    second.insert(QStringLiteral("playNext"), 1);
    rows[1] = second;
    setQueue(bridge, rows);
    QQuickItem *track = nullptr;
    QTRY_VERIFY((track = libraryRow(window, QStringLiteral("track"))) != nullptr);
    const auto unreadablePaths = [errors]() { return errors->property("unreadablePaths").toMap(); };

    // A playback error about the file that did not fail to play, or an
    // error about another kind of thing, marks nothing. Category 1 is
    // playback, 2 the library; severity 0 a warning, 1 an error.
    QVERIFY(QMetaObject::invokeMethod(errors, "report", Q_ARG(QVariant, 1), Q_ARG(QVariant, 1),
                                      Q_ARG(QVariant, kTrackPath), Q_ARG(QVariant, QStringLiteral("Slow")),
                                      Q_ARG(QVariant, QString()), Q_ARG(QVariant, false)));
    QVERIFY(QMetaObject::invokeMethod(errors, "report", Q_ARG(QVariant, 2), Q_ARG(QVariant, 1),
                                      Q_ARG(QVariant, kTrackPath), Q_ARG(QVariant, QStringLiteral("Scan")),
                                      Q_ARG(QVariant, QString()), Q_ARG(QVariant, true)));
    QVERIFY(unreadablePaths().isEmpty());
    // A track that failed to play marks its rows: the status bar's error
    // mark at its size, in the negative colour, centred where the other
    // marks are, and the title in the secondary colour.
    QVERIFY(QMetaObject::invokeMethod(errors, "report", Q_ARG(QVariant, 1), Q_ARG(QVariant, 1),
                                      Q_ARG(QVariant, kTrackPath),
                                      Q_ARG(QVariant, QStringLiteral("The file cannot be read.")),
                                      Q_ARG(QVariant, QString()), Q_ARG(QVariant, true)));
    QCOMPARE(unreadablePaths().value(kTrackPath).toString(), QStringLiteral("The file cannot be read."));
    QQuickItem *treeGlyph = itemNamed(track, QStringLiteral("libraryRowState"));
    QTRY_VERIFY(shown(treeGlyph));
    QCOMPARE(stateGlyphName(treeGlyph), QStringLiteral("status-error"));
    QCOMPARE(colorOf(treeGlyph), tokenHex(window, "negative"));
    QVERIFY(treeGlyph->property("isMask").toBool());
    const int markSize = scaledSize(window, 16);
    QCOMPARE(treeGlyph->width(), qreal(markSize));
    QCOMPARE(treeGlyph->height(), qreal(markSize));
    // In the middle of the row, in the chevron column it fills, clear of
    // the thumbnail after it.
    QVERIFY(std::abs(treeGlyph->y() + treeGlyph->height() / 2 - track->height() / 2) <= 0.5);
    QCOMPARE(treeGlyph->x(), track->property("stateX").toReal());
    QQuickItem *thumbnail = itemNamed(track, QStringLiteral("libraryRowThumbnail"));
    QVERIFY(thumbnail != nullptr);
    QVERIFY2(treeGlyph->x() + treeGlyph->width() < thumbnail->x(),
             qPrintable(QStringLiteral("%1 + %2 vs %3").arg(treeGlyph->x()).arg(treeGlyph->width()).arg(thumbnail->x())));
    QCOMPARE(colorOf(itemNamed(track, QStringLiteral("libraryRowTitle"))), tokenHex(window, "textSecondary"));
    QCOMPARE(QQmlProperty(track, QStringLiteral("Accessible.description"), qmlContext(track)).read().toString(),
             QStringLiteral("Track, The file cannot be read."));
    QQuickItem *queueRow = nullptr;
    QTRY_VERIFY(([&]() {
        for (QQuickItem *row : itemsNamed(named(window, "playlistView"), QStringLiteral("queueRow"))) {
            if (row->property("queueRowIndex").toInt() == 1) {
                queueRow = row;
            }
        }
        return queueRow != nullptr;
    })());
    QQuickItem *queueGlyph = itemNamed(queueRow, QStringLiteral("queueRowState"));
    QTRY_VERIFY(shown(queueGlyph));
    QCOMPARE(stateGlyphName(queueGlyph), QStringLiteral("status-error"));
    QCOMPARE(colorOf(queueGlyph), tokenHex(window, "negative"));
    QVERIFY(queueGlyph->property("isMask").toBool());
    QCOMPARE(queueGlyph->width(), qreal(markSize));
    QCOMPARE(queueGlyph->height(), qreal(markSize));
    // Centred in its lane of the state column, and on the middle of the
    // figures beside it, on whole pixels, clear of the number column.
    QQuickItem *indicatorCell = itemNamed(queueRow, QStringLiteral("queueCell_indicator"));
    QVERIFY(indicatorCell != nullptr);
    QQuickItem *queuePane = named(window, "mainQueuePane");
    const qreal laneCentre = queuePane->property("stateGlyphLaneCentre").toReal();
    const QPointF glyphCentre = queueGlyph->mapToItem(queueRow, QPointF(markSize / 2.0, markSize / 2.0));
    QVERIFY(std::abs(glyphCentre.x() - (indicatorCell->x() + laneCentre)) <= 0.5);
    QQuickItem *numberCell = itemNamed(queueRow, QStringLiteral("queueCell_order"));
    const qreal figuresMiddle = numberCell->y() + numberCell->property("baselineOffset").toReal()
        - queuePane->property("figureMiddle").toReal();
    QVERIFY2(std::abs(glyphCentre.y() - figuresMiddle) <= 0.5,
             qPrintable(QStringLiteral("%1 vs %2").arg(glyphCentre.y()).arg(figuresMiddle)));
    QVERIFY(queueGlyph->mapToItem(queueRow, QPointF()).y() >= 0
            && queueGlyph->mapToItem(queueRow, QPointF(0, markSize)).y() <= queueRow->height());
    QCOMPARE(queueGlyph->x(), std::round(queueGlyph->x()));
    QCOMPARE(queueGlyph->y(), std::round(queueGlyph->y()));
    QVERIFY(queueGlyph->mapToItem(queueRow, QPointF(markSize, 0)).x()
            <= itemNamed(queueRow, QStringLiteral("queueCell_order"))->x());
    // The reason is the row's, for the pointer anywhere on it and for the
    // keyboard.
    QObject *reason = nullptr;
    QTRY_VERIFY((reason = queueRow->findChild<QObject *>(QStringLiteral("queueRowReason"))) != nullptr);
    QCOMPARE(reason->property("message").toString(), QStringLiteral("The file cannot be read."));
    // Marked to play next, the pointer on its place still shows the reason
    // alone, not the place's tooltip beside it.
    QQuickItem *place = itemNamed(queueRow, QStringLiteral("queueRowPlayNext"));
    QTRY_VERIFY(shown(place));
    QTest::mouseMove(window, place->mapToScene(QPointF(place->width() - 2, place->height() / 2)).toPoint());
    QTRY_VERIFY(queueRow->property("reasonShown").toBool());
    QTRY_VERIFY(queueRow->findChild<QObject *>(QStringLiteral("queueRowReason")) != nullptr);
    QCOMPARE(place->findChild<QObject *>(QStringLiteral("playNextMarkToolTip")), nullptr);
    QCOMPARE(colorOf(itemNamed(queueRow, QStringLiteral("queueCell_title"))), tokenHex(window, "textSecondary"));
    QCOMPARE(colorOf(itemNamed(queueRow, QStringLiteral("queueCell_artist"))), tokenHex(window, "textSecondary"));
    QVERIFY(QQmlProperty(queueRow, QStringLiteral("Accessible.name"), qmlContext(queueRow))
                .read().toString().endsWith(QStringLiteral(", The file cannot be read.")));
    // Selected, the unreadable titles step up with the rows' other secondary
    // text, over their figures.
    QObject *queueController = window->findChild<QObject *>(QStringLiteral("queueController"));
    QVERIFY(queueController != nullptr);
    QVERIFY(QMetaObject::invokeMethod(queueController, "setSingleSelection", Q_ARG(QVariant, 1)));
    QTRY_COMPARE(colorOf(itemNamed(queueRow, QStringLiteral("queueCell_title"))),
                 tokenHex(window, "textSecondarySelected"));
    QCOMPARE(colorOf(itemNamed(queueRow, QStringLiteral("queueCell_artist"))), tokenHex(window, "textSecondarySelected"));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, sceneRect(track).center().toPoint());
    QTRY_VERIFY(track->property("rowSelected").toBool());
    QCOMPARE(colorOf(itemNamed(track, QStringLiteral("libraryRowTitle"))), tokenHex(window, "textSecondarySelected"));
    // Clearing the history clears the marks.
    QVERIFY(QMetaObject::invokeMethod(errors, "clear"));
    QTRY_VERIFY(!treeGlyph->isVisible());
    QTRY_VERIFY(!queueGlyph->isVisible());
    // Still selected.
    QCOMPARE(colorOf(itemNamed(queueRow, QStringLiteral("queueCell_artist"))), tokenHex(window, "textColumnSelected"));
}

// A file that fails to play stays the current row, stopped, as the backend
// leaves it when it was the queue's last: the queue's row and the tree's
// show the unreadable error mark, whose tooltip gives the reason, not the
// stop mark (the mark came only once another row played). Played again, the
// row shows what the playback does; a readable track that stops keeps the
// stop mark.
void UiMainWindowTest::aTrackThatFailsToPlayShowsTheWarningWhileCurrent() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QObject *errors = window->findChild<QObject *>(QStringLiteral("errorController"));
    QQuickItem *queueView = named(window, "playlistView");
    QVERIFY(bridge && errors && queueView);
    showTree(fixture.libraryModel, kAllExpanded);
    QVariantList rows = sampleQueueRows(4);
    QVariantMap last = rows.at(3).toMap();
    last.insert(QStringLiteral("path"), kTrackPath);
    rows[3] = last;
    setQueue(bridge, rows);
    QQuickItem *track = nullptr;
    QTRY_VERIFY((track = libraryRow(window, QStringLiteral("track"))) != nullptr);
    QTRY_COMPARE(queueView->property("count").toInt(), 4);
    const auto queueGlyph = [queueView](int index) {
        QQuickItem *row = viewRowAt(queueView, index);
        QQuickItem *glyph = row != nullptr ? itemNamed(row, QStringLiteral("queueRowState")) : nullptr;
        return shown(glyph) ? stateGlyphName(glyph) : QString();
    };
    QQuickItem *treeGlyph = itemNamed(track, QStringLiteral("libraryRowState"));
    QVERIFY(treeGlyph != nullptr);
    const auto treeGlyphName = [treeGlyph]() {
        return shown(treeGlyph) ? stateGlyphName(treeGlyph) : QString();
    };

    // The last row starts to play, and fails: the bridge's playback error
    // about the file, and playback stops with the row still current.
    bridge->setProperty("currentTrackPath", kTrackPath);
    bridge->setProperty("playingQueueIndex", 3);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(queueGlyph(3), QStringLiteral("media-playback-start"));
    QTRY_COMPARE(treeGlyphName(), QStringLiteral("media-playback-start"));
    // What playback did is the message's, why the file failed its system
    // text; the row tells only the latter.
    QVERIFY(QMetaObject::invokeMethod(bridge, "bridgeError",
                                      Q_ARG(QString, QStringLiteral("Couldn't play “02.flac”; playback stopped.")),
                                      Q_ARG(int, 1), Q_ARG(int, 1), Q_ARG(QString, kTrackPath),
                                      Q_ARG(QString, QStringLiteral("No valid frames found before end of stream")),
                                      Q_ARG(bool, true)));
    const QString reason = QStringLiteral("Couldn't play “02.flac” (No valid frames found before end of stream).");
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_COMPARE(queueGlyph(3), QStringLiteral("status-error"));
    QCOMPARE(treeGlyphName(), QStringLiteral("status-error"));
    QQuickItem *row = viewRowAt(queueView, 3);
    QVERIFY(row != nullptr && row->property("isCurrentQueueRow").toBool());
    QQuickItem *glyph = itemNamed(row, QStringLiteral("queueRowState"));
    QCOMPARE(colorOf(glyph), tokenHex(window, "negative"));
    QCOMPARE(glyph->width(), qreal(scaledSize(window, 16)));
    QCOMPARE(colorOf(itemNamed(row, QStringLiteral("queueCell_title"))), tokenHex(window, "textSecondary"));
    QCOMPARE(row->property("unreadableReason").toString(), reason);
    QCOMPARE(colorOf(treeGlyph), tokenHex(window, "negative"));
    // The other rows show nothing.
    for (int index = 0; index < 3; ++index) {
        QCOMPARE(queueGlyph(index), QString());
    }

    // Another row plays: the failed one keeps its mark.
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/2.flac"));
    bridge->setProperty("playingQueueIndex", 2);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(queueGlyph(2), QStringLiteral("media-playback-start"));
    QCOMPARE(queueGlyph(3), QStringLiteral("status-error"));
    QCOMPARE(treeGlyphName(), QStringLiteral("status-error"));
    // A readable track that stops shows the stop mark.
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_COMPARE(queueGlyph(2), QStringLiteral("media-playback-stop"));
    QCOMPARE(queueGlyph(3), QStringLiteral("status-error"));

    // Played again, say once the file is fixed, the row shows the playback
    // until it stops.
    bridge->setProperty("currentTrackPath", kTrackPath);
    bridge->setProperty("playingQueueIndex", 3);
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_COMPARE(queueGlyph(3), QStringLiteral("media-playback-pause"));
    QCOMPARE(colorOf(itemNamed(viewRowAt(queueView, 3), QStringLiteral("queueRowState"))), tokenHex(window, "now"));
    // The transport's marks keep their size.
    QCOMPARE(itemNamed(viewRowAt(queueView, 3), QStringLiteral("queueRowState"))->width(),
             qreal(scaledSize(window, 12)));
    QTRY_COMPARE(treeGlyphName(), QStringLiteral("media-playback-pause"));
    QCOMPARE(queueGlyph(2), QString());

    // With the issue cleared, a stopped current row is the stop mark again.
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_COMPARE(queueGlyph(3), QStringLiteral("status-error"));
    QVERIFY(QMetaObject::invokeMethod(errors, "clear"));
    QTRY_COMPARE(queueGlyph(3), QStringLiteral("media-playback-stop"));
    QTRY_COMPARE(treeGlyphName(), QStringLiteral("media-playback-stop"));
}

// A file's rows are marked unreadable when the track failed to play, as
// the bridge tells, whatever the severity: a failed track that was skipped
// is a warning, as playback went on, and its rows were left unmarked; a
// file that played but whose drive was slow to close it is an error, and
// its rows were marked unreadable. Recent Issues keeps both as they came.
// Mirrored by events::tests::a_track_that_failed_to_play_is_marked_whatever_its_severity.
void UiMainWindowTest::rowsAreMarkedForATrackThatFailedNotForTheSeverity() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QObject *errors = window->findChild<QObject *>(QStringLiteral("errorController"));
    QQuickItem *queueView = named(window, "playlistView");
    QVERIFY(bridge && errors && queueView);
    showTree(fixture.libraryModel, kAllExpanded);
    QVariantList rows = sampleQueueRows(3);
    QVariantMap file = rows.at(1).toMap();
    file.insert(QStringLiteral("path"), kTrackPath);
    rows[1] = file;
    setQueue(bridge, rows);
    QTRY_COMPARE(queueView->property("count").toInt(), 3);
    QQuickItem *track = nullptr;
    QTRY_VERIFY((track = libraryRow(window, QStringLiteral("track"))) != nullptr);
    const auto queueRowUnreadable = [queueView]() {
        QQuickItem *row = viewRowAt(queueView, 1);
        return row != nullptr && row->property("unreadable").toBool();
    };
    const auto treeRowMarked = [track]() {
        QQuickItem *glyph = itemNamed(track, QStringLiteral("libraryRowState"));
        return shown(glyph) && stateGlyphName(glyph) == QStringLiteral("status-error");
    };
    // Category 1 is playback; severity 0 a warning, 1 an error.
    const auto send = [bridge](const QString &message, int severity, const QString &detail,
                               bool failedToPlay) {
        return QMetaObject::invokeMethod(bridge, "bridgeError", Q_ARG(QString, message), Q_ARG(int, 1),
                                         Q_ARG(int, severity), Q_ARG(QString, kTrackPath),
                                         Q_ARG(QString, detail), Q_ARG(bool, failedToPlay));
    };

    // The file played, but its drive has yet to close it: an error about
    // the file, in Recent Issues, that marks no row.
    const QString notReleased = QStringLiteral("Can't release “%1”: the drive does not answer.").arg(kTrackPath);
    QVERIFY(send(notReleased, 1, QString(), false));
    QTRY_COMPARE(errors->property("count").toInt(), 1);
    QCOMPARE(qvariant_cast<QObject *>(errors->property("latest"))->property("message").toString(), notReleased);
    QCOMPARE(errors->property("unseenErrorCount").toInt(), 1);
    QVERIFY(errors->property("unreadablePaths").toMap().isEmpty());
    QVERIFY(!queueRowUnreadable());
    QVERIFY(!treeRowMarked());

    // The file failed, and playback went on to the next track: a warning
    // that marks the file's rows in the queue and in the library.
    QVERIFY(send(QStringLiteral("Couldn't play “02.flac”; skipped it."), 0,
                 QStringLiteral("Resource not found"), true));
    QTRY_COMPARE(errors->property("count").toInt(), 2);
    QCOMPARE(errors->property("unseenErrorCount").toInt(), 1);
    QTRY_VERIFY(queueRowUnreadable());
    QTRY_VERIFY(treeRowMarked());
    QCOMPARE(errors->property("unreadablePaths").toMap().value(kTrackPath).toString(),
             QStringLiteral("Couldn't play “02.flac” (Resource not found)."));
}

// The tooltip that says why the row `row` of a list is marked unreadable,
// or null while it has none.
QObject *rowReasonOf(QQuickItem *row, const QString &name) {
    return row != nullptr ? row->findChild<QObject *>(name) : nullptr;
}

bool reasonOpen(QObject *reason) {
    return reason != nullptr && reason->property("opened").toBool();
}

// Where the tooltip `reason` of the row `row` is, in the window.
QRectF reasonSceneRect(QQuickItem *row, QObject *reason) {
    return row->mapRectToScene(QRectF(reason->property("x").toReal(), reason->property("y").toReal(),
                                      reason->property("width").toReal(), reason->property("height").toReal()));
}

// An unreadable row of the queue and of the library tells why it is marked
// to the pointer anywhere on the row and to the keyboard on it, not only on
// its 16 px glyph, where the pointer had to find it and the keyboard never
// could. The reason sits over the row from its title, and goes while the
// pointer holds the row down, and when the pointer or the keyboard leaves
// it. A list gives one reason at a time: the keyboard's row gives way to
// the pointer's. A readable row has none.
void UiMainWindowTest::anUnreadableRowTellsWhyToThePointerAndTheKeyboard() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QObject *errors = window->findChild<QObject *>(QStringLiteral("errorController"));
    QQuickItem *queueView = named(window, "playlistView");
    QQuickItem *libraryView = named(window, "libraryView");
    QObject *controller = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QVERIFY(bridge && errors && queueView && libraryView && controller);
    showTree(fixture.libraryModel, kAllExpanded);
    QVariantList rows = sampleQueueRows(4);
    QVariantMap last = rows.at(3).toMap();
    last.insert(QStringLiteral("path"), kTrackPath);
    rows[3] = last;
    setQueue(bridge, rows);
    QTRY_COMPARE(queueView->property("count").toInt(), 4);
    QQuickItem *track = nullptr;
    QTRY_VERIFY((track = libraryRow(window, QStringLiteral("track"))) != nullptr);
    const QString why = QStringLiteral("The file cannot be read.");
    QVERIFY(QMetaObject::invokeMethod(errors, "report", Q_ARG(QVariant, 1), Q_ARG(QVariant, 1),
                                      Q_ARG(QVariant, kTrackPath), Q_ARG(QVariant, why),
                                      Q_ARG(QVariant, QString()), Q_ARG(QVariant, true)));
    QQuickItem *row = viewRowAt(queueView, 3);
    QTRY_VERIFY(row != nullptr && row->property("unreadable").toBool());
    QObject *reason = nullptr;
    QTRY_VERIFY((reason = rowReasonOf(row, QStringLiteral("queueRowReason"))) != nullptr);
    QCOMPARE(reason->property("message").toString(), why);
    QCOMPARE(reason->property("text").toString(), why);
    for (int index = 0; index < 3; ++index) {
        QCOMPARE(rowReasonOf(viewRowAt(queueView, index), QStringLiteral("queueRowReason")), nullptr);
    }
    const QPoint away(window->width() - 10, window->height() - 60);
    QTest::mouseMove(window, away);
    QVERIFY(!reasonOpen(reason));

    // The pointer on the title, far from the glyph: the reason, from the
    // title's start, below the row, where the view has room.
    QQuickItem *title = itemNamed(row, QStringLiteral("queueCell_title"));
    QVERIFY(title != nullptr);
    const QPoint onTitle = sceneRect(title).center().toPoint();
    QTest::mouseMove(window, onTitle - QPoint(8, 0));
    QTest::mouseMove(window, onTitle);
    QTRY_VERIFY(reasonOpen(reason));
    QCOMPARE(reason->property("x").toReal(), title->x());
    QCOMPARE(reason->property("y").toReal(), row->height() + 3);
    // Held down, as a drag starts: none; let go: again.
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, onTitle);
    QTRY_VERIFY(!reasonOpen(reason));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, onTitle);
    QTRY_VERIFY(reasonOpen(reason));
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!reasonOpen(reason));

    // The keyboard on the row: the reason; off it: none.
    tabInto(window, queueView);
    QTest::keyClick(window, Qt::Key_Home);
    QTRY_VERIFY(viewRowAt(queueView, 0)->property("rowCurrent").toBool());
    QVERIFY(!reasonOpen(reason));
    QTest::keyClick(window, Qt::Key_End);
    QTRY_VERIFY(row->property("rowCurrent").toBool());
    QTRY_VERIFY(reasonOpen(reason));
    QTest::keyClick(window, Qt::Key_Up);
    QTRY_VERIFY(!reasonOpen(reason));

    // The same file twice: the pointer on the one, the keyboard on the
    // other. The pointer's reason alone, then, off it, the keyboard's.
    QVariantMap first = rows.at(1).toMap();
    first.insert(QStringLiteral("path"), kTrackPath);
    rows[1] = first;
    setQueue(bridge, rows);
    QQuickItem *other = nullptr;
    QTRY_VERIFY((other = viewRowAt(queueView, 1)) != nullptr && other->property("unreadable").toBool());
    row = viewRowAt(queueView, 3);
    QObject *otherReason = nullptr;
    QTRY_VERIFY((otherReason = rowReasonOf(other, QStringLiteral("queueRowReason"))) != nullptr);
    QTRY_VERIFY((reason = rowReasonOf(row, QStringLiteral("queueRowReason"))) != nullptr);
    QTest::keyClick(window, Qt::Key_End);
    QTRY_VERIFY(row->property("rowCurrent").toBool());
    QTRY_VERIFY(reasonOpen(reason));
    const QPoint onOther = sceneRect(itemNamed(other, QStringLiteral("queueCell_title"))).center().toPoint();
    QTest::mouseMove(window, onOther - QPoint(8, 0));
    QTest::mouseMove(window, onOther);
    QTRY_VERIFY(reasonOpen(otherReason));
    QTRY_VERIFY(!reasonOpen(reason));
    QVERIFY(row->property("rowCurrent").toBool());
    const QPoint onReadable = sceneRect(itemNamed(viewRowAt(queueView, 0), QStringLiteral("queueCell_title")))
                                  .center().toPoint();
    QTest::mouseMove(window, onReadable);
    QTRY_VERIFY(!reasonOpen(otherReason));
    QTRY_VERIFY(reasonOpen(reason));
    QTest::mouseMove(window, away);

    // The library's track row, alike.
    QObject *treeReason = nullptr;
    QTRY_VERIFY((treeReason = rowReasonOf(track, QStringLiteral("libraryRowReason"))) != nullptr);
    QCOMPARE(treeReason->property("message").toString(), why);
    QCOMPARE(rowReasonOf(libraryRow(window, QStringLiteral("album")), QStringLiteral("libraryRowReason")), nullptr);
    QQuickItem *treeTitle = itemNamed(track, QStringLiteral("libraryRowTitle"));
    QVERIFY(treeTitle != nullptr);
    const QPoint onTreeTitle = sceneRect(treeTitle).center().toPoint();
    QTest::mouseMove(window, onTreeTitle - QPoint(8, 0));
    QTest::mouseMove(window, onTreeTitle);
    QTRY_VERIFY(reasonOpen(treeReason));
    QCOMPARE(treeReason->property("x").toReal(), track->property("titleX").toReal());
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!reasonOpen(treeReason));
    int trackIndex = -1;
    for (int index = 0; index < libraryView->property("count").toInt(); ++index) {
        if (viewRowAt(libraryView, index) == track) {
            trackIndex = index;
        }
    }
    QVERIFY(trackIndex > 0);
    tabInto(window, libraryView);
    QVERIFY(QMetaObject::invokeMethod(controller, "selectIndex", Q_ARG(QVariant, 0)));
    QTRY_VERIFY(!track->property("rowCurrent").toBool());
    QVERIFY(!reasonOpen(treeReason));
    QVERIFY(QMetaObject::invokeMethod(controller, "selectIndex", Q_ARG(QVariant, trackIndex)));
    QTRY_VERIFY(track->property("rowCurrent").toBool());
    QTRY_VERIFY(reasonOpen(treeReason));

    // In a long queue: the reason keeps clear of the playing row just below
    // its row, above it then, and at the view's bottom it opens above its
    // row, inside the view, where below would be cut off.
    QVariantList longRows = sampleQueueRows(60);
    for (const int index : {3, 59}) {
        QVariantMap unreadable = longRows.at(index).toMap();
        unreadable.insert(QStringLiteral("path"), kTrackPath);
        longRows[index] = unreadable;
    }
    setQueue(bridge, longRows);
    QTRY_COMPARE(queueView->property("count").toInt(), 60);
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/4.flac"));
    bridge->setProperty("playingQueueIndex", 4);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    tabInto(window, queueView);
    QTest::keyClick(window, Qt::Key_Home);
    for (int step = 0; step < 3; ++step) {
        QTest::keyClick(window, Qt::Key_Down);
    }
    QTRY_VERIFY((row = viewRowAt(queueView, 3)) != nullptr && row->property("rowCurrent").toBool());
    QTRY_VERIFY((reason = rowReasonOf(row, QStringLiteral("queueRowReason"))) != nullptr);
    QTRY_VERIFY(reasonOpen(reason));
    QTRY_VERIFY(viewRowAt(queueView, 4) != nullptr && viewRowAt(queueView, 4)->property("isNow").toBool());
    QTRY_VERIFY2(!reasonSceneRect(row, reason).intersects(sceneRect(viewRowAt(queueView, 4))),
                 qPrintable(describeRect(reasonSceneRect(row, reason)) + QStringLiteral(" over the playing row ")
                            + describeRect(sceneRect(viewRowAt(queueView, 4)))));
    QTest::keyClick(window, Qt::Key_End);
    QQuickItem *lastRow = nullptr;
    QTRY_VERIFY((lastRow = viewRowAt(queueView, 59)) != nullptr && lastRow->property("rowCurrent").toBool());
    QObject *lastReason = nullptr;
    QTRY_VERIFY((lastReason = rowReasonOf(lastRow, QStringLiteral("queueRowReason"))) != nullptr);
    QTRY_VERIFY(reasonOpen(lastReason));
    QTRY_VERIFY2(reasonSceneRect(lastRow, lastReason).bottom() <= sceneRect(queueView).bottom(),
                 qPrintable(describeRect(reasonSceneRect(lastRow, lastReason)) + QStringLiteral(" in the view ")
                            + describeRect(sceneRect(queueView))));
}

// The reason on an unreadable file's rows says what failed and why, the
// system's text that came apart from the message, and not what playback
// did then: "playback stopped" was stale once another row played, beside
// that row's play mark. Recent Issues keeps the whole message.
void UiMainWindowTest::unreadableRowsTellWhatFailedNotWhatPlaybackDid() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QObject *errors = window->findChild<QObject *>(QStringLiteral("errorController"));
    QQuickItem *queueView = named(window, "playlistView");
    QVERIFY(bridge && errors && queueView);
    showTree(fixture.libraryModel, kAllExpanded);
    QVariantList rows = sampleQueueRows(4);
    QVariantMap failed = rows.at(1).toMap();
    failed.insert(QStringLiteral("path"), kTrackPath);
    rows[1] = failed;
    setQueue(bridge, rows);
    QTRY_COMPARE(queueView->property("count").toInt(), 4);
    QVERIFY(QMetaObject::invokeMethod(bridge, "bridgeError",
                                      Q_ARG(QString, QStringLiteral("Couldn't play “02.flac”; playback stopped.")),
                                      Q_ARG(int, 1), Q_ARG(int, 1), Q_ARG(QString, kTrackPath),
                                      Q_ARG(QString, QStringLiteral("No valid frames found before end of stream")),
                                      Q_ARG(bool, true)));
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/2.flac"));
    bridge->setProperty("playingQueueIndex", 2);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    const QString why = QStringLiteral("Couldn't play “02.flac” (No valid frames found before end of stream).");
    QQuickItem *row = nullptr;
    QTRY_VERIFY((row = viewRowAt(queueView, 1)) != nullptr && row->property("unreadable").toBool());
    QObject *reason = nullptr;
    QTRY_VERIFY((reason = rowReasonOf(row, QStringLiteral("queueRowReason"))) != nullptr);
    QCOMPARE(reason->property("message").toString(), why);
    QVERIFY(QQmlProperty(row, QStringLiteral("Accessible.name"), qmlContext(row))
                .read().toString().endsWith(QStringLiteral(", ") + why));
    QQuickItem *track = nullptr;
    QTRY_VERIFY((track = libraryRow(window, QStringLiteral("track"))) != nullptr);
    QObject *treeReason = nullptr;
    QTRY_VERIFY((treeReason = rowReasonOf(track, QStringLiteral("libraryRowReason"))) != nullptr);
    QCOMPARE(treeReason->property("message").toString(), why);
    // Recent Issues has the message as it came, and the system's text.
    QCOMPARE(errors->property("count").toInt(), 1);
    QObject *latest = qvariant_cast<QObject *>(errors->property("latest"));
    QVERIFY(latest != nullptr);
    QCOMPARE(latest->property("message").toString(), QStringLiteral("Couldn't play “02.flac”; playback stopped."));
    QCOMPARE(latest->property("detail").toString(), QStringLiteral("No valid frames found before end of stream"));
}

// A library row whose title is cut short shows it whole to the pointer
// anywhere on the row, after the style's delay, in the tooltip an
// unreadable row's reason has, at its place: from the title's start, below
// the row, never over it. A title that fits has none, and an unreadable
// row's reason takes the title's place. The accessible name has the whole
// title as well.
void UiMainWindowTest::libraryRowShowsItsCutTitleWholeInItsToolTip() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QObject *errors = window->findChild<QObject *>(QStringLiteral("errorController"));
    QVERIFY(bridge && errors);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    const QString longAlbum = QStringLiteral("An Album Whose Name Runs On ") + QStringLiteral("And On ").repeated(12);
    const QString longTrack = QStringLiteral("A Track Whose Title Runs On ") + QStringLiteral("And On ").repeated(12);
    const QString later = QStringLiteral("/music/Artist A/Album A/03.flac");
    fixture.libraryModel.setExpandedKeys(kAllExpanded);
    fixture.libraryModel.setLibraryTreeFromBinary(treeOf({
        {1, 0, 0, 1, 0, QStringLiteral("Artist A (1)"), kArtistKey, QStringLiteral("Artist A"),
         QStringLiteral("/music/Artist A"), {}},
        {2, 1, 0, 2, 2005, longAlbum, kAlbumKey, QStringLiteral("Artist A"), QStringLiteral("/music/Artist A/Album A"),
         {}},
        {4, 2, 2, 0, 0, longTrack, QStringLiteral("track|") + kTrackPath, QStringLiteral("Artist A"), kTrackPath,
         kTrackPath},
        {4, 2, 3, 0, 0, QStringLiteral("Third"), QStringLiteral("track|") + later, QStringLiteral("Artist A"), later,
         later},
    }));
    QQuickItem *view = named(window, "libraryView");
    QVERIFY(view != nullptr);
    QQuickItem *artist = nullptr;
    QQuickItem *album = nullptr;
    QQuickItem *track = nullptr;
    QTRY_VERIFY((artist = viewRowAt(view, 0)) != nullptr && (album = viewRowAt(view, 1)) != nullptr
                && (track = viewRowAt(view, 2)) != nullptr && viewRowAt(view, 3) != nullptr);
    QQuickItem *albumTitle = itemNamed(album, QStringLiteral("libraryRowTitle"));
    QVERIFY(albumTitle != nullptr);
    QVERIFY(albumTitle->property("truncated").toBool());
    QVERIFY(!itemNamed(artist, QStringLiteral("libraryRowTitle"))->property("truncated").toBool());
    QCOMPARE(QQmlProperty(album, QStringLiteral("Accessible.name"), qmlContext(album)).read().toString(), longAlbum);
    // None made before the pointer comes.
    QCOMPARE(rowReasonOf(album, QStringLiteral("libraryRowTitleToolTip")), nullptr);
    const QPoint away(window->width() - 10, window->height() - 60);

    // On the row's year, away from the title: after the style's delay, the
    // whole title, from the title's start, below the row.
    QQuickItem *year = itemNamed(album, QStringLiteral("libraryRowYear"));
    QVERIFY(shown(year));
    QTest::mouseMove(window, sceneRect(year).center().toPoint() - QPoint(4, 0));
    QTest::mouseMove(window, sceneRect(year).center().toPoint());
    QObject *tip = nullptr;
    QTRY_VERIFY((tip = rowReasonOf(album, QStringLiteral("libraryRowTitleToolTip"))) != nullptr);
    // The style's delay, which a test's window has at a millisecond.
    Kirigami::Platform::Units *units = kirigamiUnitsOf(window);
    QVERIFY(units != nullptr);
    const int testDelay = units->toolTipDelay();
    units->setToolTipDelay(700);
    QCOMPARE(tip->property("delay").toInt(), 700);
    units->setToolTipDelay(testDelay);
    QTRY_VERIFY(reasonOpen(tip));
    QCOMPARE(tip->property("message").toString(), longAlbum);
    QCOMPARE(tip->property("text").toString(), longAlbum);
    QCOMPARE(tip->property("x").toReal(), album->property("titleX").toReal());
    QCOMPARE(tip->property("y").toReal(), album->height() + 3);
    QVERIFY(!reasonSceneRect(album, tip).intersects(sceneRect(album)));
    QVERIFY(reasonSceneRect(album, tip).right() <= sceneRect(view).right());
    // Held down, as a drag starts: none.
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, sceneRect(year).center().toPoint());
    QTRY_VERIFY(!reasonOpen(tip));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, sceneRect(year).center().toPoint());

    // A title that fits: none; the cut one's fades out.
    const QPoint onArtist = sceneRect(artist).center().toPoint();
    QTest::mouseMove(window, onArtist);
    QTRY_VERIFY(!reasonOpen(tip));
    QTRY_VERIFY(!tip->property("visible").toBool());
    QCOMPARE(rowReasonOf(artist, QStringLiteral("libraryRowTitleToolTip")), nullptr);
    QCOMPARE(rowReasonOf(artist, QStringLiteral("libraryRowReason")), nullptr);

    // Another cut title: its own, and the view keeps one.
    QVERIFY(itemNamed(track, QStringLiteral("libraryRowTitle"))->property("truncated").toBool());
    QTest::mouseMove(window, sceneRect(track).center().toPoint());
    QObject *trackTip = nullptr;
    QTRY_VERIFY((trackTip = rowReasonOf(track, QStringLiteral("libraryRowTitleToolTip"))) != nullptr);
    QTRY_VERIFY(reasonOpen(trackTip));
    QCOMPARE(trackTip->property("message").toString(), longTrack);
    QCOMPARE(rowReasonOf(album, QStringLiteral("libraryRowTitleToolTip")), nullptr);
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!reasonOpen(trackTip));

    // An unreadable row cut short: its reason, not its title.
    const QString why = QStringLiteral("The file cannot be read.");
    QVERIFY(QMetaObject::invokeMethod(errors, "report", Q_ARG(QVariant, 1), Q_ARG(QVariant, 1),
                                      Q_ARG(QVariant, kTrackPath), Q_ARG(QVariant, why), Q_ARG(QVariant, QString()),
                                      Q_ARG(QVariant, true)));
    QObject *reason = nullptr;
    QTRY_VERIFY((reason = rowReasonOf(track, QStringLiteral("libraryRowReason"))) != nullptr);
    QTest::mouseMove(window, sceneRect(track).center().toPoint());
    QTRY_VERIFY(reasonOpen(reason));
    QCOMPARE(reason->property("message").toString(), why);
    QCOMPARE(rowReasonOf(track, QStringLiteral("libraryRowTitleToolTip")), nullptr);
    QTest::mouseMove(window, away);
    QTRY_VERIFY(!reasonOpen(reason));
}

// A narrow window at a large font, 1000 x 720 at 24 pt: the window's
// minimum, wide and high, stays within it, and the queue's columns fit the
// queue. Length keeps its measured width, the title its minimum, Album drops
// first, and nothing runs past the queue's right end. An empty queue's hint
// wraps within the queue, 24 px clear of its sides.
void UiMainWindowTest::narrowWindowAtALargeFontFitsTheQueue() {
    const ScopedApplicationFont font(24.0);
    MainWindowFixture fixture(sized(1000, 720));
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QVERIFY2(window->minimumWidth() <= 1000, qPrintable(QString::number(window->minimumWidth())));
    QVERIFY2(window->minimumHeight() <= 720, qPrintable(QString::number(window->minimumHeight())));
    QObject *bridge = bridgeOf(window);
    QQuickItem *queue = named(window, "mainQueuePane");
    QVERIFY(queue != nullptr);
    QTRY_VERIFY(sceneRect(queue).right() <= window->width() + 0.5);

    // The empty queue's hint.
    bridge->setProperty("libraryRootCount", 1);
    QQuickItem *hint = named(window, "queueEmptyMessage");
    QQuickItem *explanation = named(window, "queueEmptyExplanation");
    QVERIFY(hint && explanation);
    QTRY_VERIFY(shown(hint));
    const QRectF pane = sceneRect(queue);
    for (QQuickItem *item : {hint, named(window, "queueEmptyLabel"), explanation}) {
        const QRectF rect = sceneRect(item);
        QVERIFY2(rect.left() >= pane.left() + 24 - 0.5 && rect.right() <= pane.right() - 24 + 0.5,
                 qPrintable(QStringLiteral("%1: %2 in %3")
                                .arg(item->objectName(), describeRect(rect), describeRect(pane))));
    }
    QVERIFY2(explanation->property("lineCount").toInt() > 1,
             qPrintable(QString::number(explanation->property("lineCount").toInt())));

    // Fifty tracks: Title and Length fit in the compact columns; Album
    // and Artist drop, as the sidebar is wider at a large font, and the
    // title keeps more than its minimum.
    setQueue(bridge, sampleQueueRows(50));
    QQuickItem *view = named(window, "playlistView");
    QTRY_VERIFY(viewRowAt(view, 0) != nullptr);
    QTRY_VERIFY(!shown(named(window, "queueHeader_album")));
    QQuickItem *title = named(window, "queueHeader_title");
    QQuickItem *artist = named(window, "queueHeader_artist");
    QQuickItem *length = named(window, "queueHeader_length");
    QVERIFY(title && artist && length);
    QVERIFY(shown(length) && !shown(artist));
    QVERIFY(queue->property("compactColumns").toBool());
    const qreal titleMinimum = queue->property("minimumTitleColumnWidth").toReal();
    QVERIFY2(queue->width() - queue->property("standardReservedColumnsWidth").toReal() - titleMinimum
                     - queue->property("standardColumnGap").toReal()
                 < queue->property("minimumShownTextColumnWidth").toReal(),
             qPrintable(QString::number(queue->width())));
    QVERIFY2(title->width() > titleMinimum, qPrintable(QString::number(title->width())));
    QVERIFY(length->width() >= queue->property("minimumLengthColumnWidth").toReal() - 0.5);
    QVERIFY(sceneRect(length).left() >= sceneRect(title).right());
    QVERIFY2(sceneRect(length).right() <= pane.right() - 8 + 0.5,
             qPrintable(QStringLiteral("%1 > %2").arg(sceneRect(length).right()).arg(pane.right() - 8)));
    // The row's cells are where the header's columns are.
    QQuickItem *row = viewRowAt(view, 0);
    for (const char *cell : {"queueCell_title", "queueCell_length"}) {
        QQuickItem *item = itemNamed(row, QString::fromLatin1(cell));
        QVERIFY2(shown(item) && sceneRect(item).right() <= pane.right() - 8 + 0.5, cell);
    }
    QVERIFY(!shown(itemNamed(row, QStringLiteral("queueCell_album"))));
    QVERIFY(!shown(itemNamed(row, QStringLiteral("queueCell_artist"))));

    // At the window's minimum, the queue at its own: Length still fits.
    window->resize(window->minimumWidth(), 720);
    QTRY_COMPARE(window->width(), window->minimumWidth());
    QTRY_VERIFY(queue->width() <= queue->property("minimumContentWidth").toReal() + 0.5);
    const QRectF narrowPane = sceneRect(queue);
    QVERIFY(narrowPane.right() <= window->width() + 0.5);
    QVERIFY(shown(length));
    QVERIFY2(sceneRect(length).right() <= narrowPane.right() - 8 + 0.5,
             qPrintable(QStringLiteral("%1 > %2").arg(sceneRect(length).right()).arg(narrowPane.right() - 8)));
    QVERIFY2(title->width() >= titleMinimum - 1, qPrintable(QString::number(title->width())));
    // The window's minimum is the panes' and fits 1000 px beside the wider
    // sidebar: the queue's counts Length at its least width, as Length
    // gives up the two characters' room before it in a queue that narrow,
    // rather than its default.
    QVERIFY(length->width() >= queue->property("minimumLengthColumnWidth").toReal() - 0.5);
    QVERIFY(queue->property("minimumTitleOnlyWidth").toReal()
            < queue->property("minimumWidthLimit").toReal() + 0.5);
    const qreal panesMinimum = named(window, "sidebarPane")->property("minimumWidth").toReal()
        + queue->property("minimumContentWidth").toReal() + 1;
    QCOMPARE(window->minimumWidth(), static_cast<int>(std::ceil(panesMinimum)));
}

// The window opens before the backend has read the library, whose counts
// are zero until then: neither the queue's first-run message nor its empty
// line, and no "No folders", flash at the start of a library that has
// folders. Once the library is loaded, a new install's first run shows.
void UiMainWindowTest::nothingSaysFirstRunBeforeTheLibraryLoads() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryLoaded", false);
    QCOMPARE(bridge->property("libraryRootCount").toInt(), 0);
    QCOMPARE(bridge->property("queueLength").toInt(), 0);
    QQuickItem *firstRun = named(window, "queueFirstRunMessage");
    QQuickItem *queueEmpty = named(window, "queueEmptyMessage");
    QQuickItem *totals = itemNamed(named(window, "libraryHeader"),
                                   QStringLiteral("regionHeaderTotals"));
    QVERIFY(firstRun && queueEmpty && totals);
    QTRY_VERIFY(!firstRun->isVisible());
    QVERIFY(!queueEmpty->isVisible());
    QCOMPARE(totals->property("text").toString(), QString());
    QVERIFY(!named(window, "libraryEmptyStateLabel")->isVisible());
    // A restored queue as well: nothing over its rows.
    bridge->setProperty("queueLength", 3);
    QVERIFY(!firstRun->isVisible());
    QVERIFY(!queueEmpty->isVisible());
    bridge->setProperty("queueLength", 0);

    // A new install: the library is loaded and has no folders.
    bridge->setProperty("libraryLoaded", true);
    QTRY_VERIFY(shown(firstRun));
    QVERIFY(!queueEmpty->isVisible());
    QCOMPARE(totals->property("text").toString(), QStringLiteral("No folders"));

    // A library with folders, loaded with them: the empty queue's line.
    bridge->setProperty("libraryLoaded", false);
    bridge->setProperty("libraryRootCount", 1);
    QTRY_VERIFY(!firstRun->isVisible());
    QVERIFY(!queueEmpty->isVisible());
    bridge->setProperty("libraryLoaded", true);
    QTRY_VERIFY(shown(queueEmpty));
    QVERIFY(!firstRun->isVisible());
}

void UiMainWindowTest::firstRunShowsOneMessage() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    QCOMPARE(bridge->property("libraryRootCount").toInt(), 0);
    QCOMPARE(bridge->property("queueLength").toInt(), 0);

    // One message, the queue's: the app icon, the title, two lines and the
    // button that adds a library folder.
    QQuickItem *message = named(window, "queueFirstRunMessage");
    QVERIFY(shown(message));
    QQuickItem *icon = named(window, "queueFirstRunIcon");
    QCOMPARE(icon->width(), 48.0);
    // The app icon's own 48 px drawing, built in, so it shows whether or not
    // the icon is installed.
    QCOMPARE(icon->property("source").toUrl(), QUrl(QStringLiteral("qrc:/icons/hicolor/48x48/apps/ferrous.svg")));
    QTRY_VERIFY(icon->property("valid").toBool());
    QQuickItem *title = named(window, "queueFirstRunTitle");
    QCOMPARE(title->property("text").toString(), QStringLiteral("Start with your music folder"));
    QCOMPARE(title->property("font").value<QFont>().weight(), QFont::DemiBold);
    QQuickItem *explanation = named(window, "queueFirstRunExplanation");
    QCOMPARE(explanation->property("text").toString().count(QLatin1Char('\n')), 1);
    QCOMPARE(colorOf(explanation), tokenHex(window, "textSecondary"));
    QQuickItem *button = named(window, "firstRunAddFolderButton");
    QVERIFY(shown(button));
    QCOMPARE(qvariant_cast<QObject *>(button->property("action")),
             window->findChild<QObject *>(QStringLiteral("addLibraryFolderAction")));
    // Centred in the queue.
    QQuickItem *queue = named(window, "playlistView");
    QVERIFY(std::abs(sceneRect(message).center().x() - sceneRect(queue).center().x()) <= 1);
    // No other message: the library shows its header, whose totals say
    // it has no folders, with nothing
    // under it, and the queue no empty line; the pane, before any track, is
    // its mode's ground, the spectrogram's indigo.
    QVERIFY(!named(window, "libraryEmptyStateLabel")->isVisible());
    QVERIFY(!named(window, "queueEmptyLabel")->isVisible());
    QVERIFY(shown(named(window, "libraryHeader")));
    QCOMPARE(itemNamed(named(window, "libraryHeader"), QStringLiteral("regionHeaderTotals"))
                 ->property("text").toString(),
             QStringLiteral("No folders"));
    QCOMPARE(itemNamed(named(window, "queueHeader"), QStringLiteral("regionHeaderTotals"))
                 ->property("text").toString(),
             QString());
    QCOMPARE(colorOf(named(window, "spectrogramPane")), tokenHex(window, "plotRestFloor"));
    QVERIFY(!shown(named(window, "plotAnalysingText")));
    QVERIFY(named(window, "nowPlayingPanel")->property("idle").toBool());
    QTRY_VERIFY2(compactRowProblem(window).isEmpty(), qPrintable(compactRowProblem(window)));
    // The queue's header has "Queue" alone: no column labels or handles
    // over the welcome message, which they made an empty spreadsheet. They
    // come with the first track, and "Queue" stays where it is.
    QQuickItem *queueTitle = itemNamed(named(window, "queueHeader"), QStringLiteral("regionHeaderTitle"));
    QVERIFY(shown(queueTitle));
    const QRectF titlePlace = sceneRect(queueTitle);
    QList<QRectF> labelPlaces;
    for (const char *column : {"artist", "album", "length"}) {
        QQuickItem *label = named(window, QStringLiteral("queueHeader_") + QLatin1String(column));
        QVERIFY2(label->opacity() == 0.0, column);
        labelPlaces.append(sceneRect(label));
        QQuickItem *handle = named(window, QStringLiteral("queueColumnHandle_") + QLatin1String(column));
        QVERIFY2(!handle->isVisible() && !handle->activeFocusOnTab(), column);
    }
    // A screen reader hears "Queue" alone too: no column headers.
    for (const char *column : {"indicator", "order", "title", "artist", "album", "length"}) {
        QVERIFY2(evaluateOn(named(window, QStringLiteral("queueHeader_") + QLatin1String(column)),
                            QStringLiteral("Accessible.ignored")).toBool(), column);
    }

    // With a library folder, the first run is over: the library's quiet
    // line, and the queue's two-line hint, centred as the first-run
    // message is, in its type: what is empty, then what fills it, for the
    // pointer and the keyboard (it told of pointer gestures alone).
    bridge->setProperty("libraryRootCount", 1);
    QTRY_VERIFY(!message->isVisible());
    // The empty queue's header is the first run's: "Queue" alone, where it
    // was (its column labels and their dividers over "The queue is empty"
    // headed nothing, and the two empty states had two headers). The
    // handles stay out of the Tab chain, and a screen reader hears no
    // column headers.
    const auto labelsHidden = [&]() {
        for (const char *column : {"artist", "album", "length"}) {
            QQuickItem *label = named(window, QStringLiteral("queueHeader_") + QLatin1String(column));
            QVERIFY2(label->opacity() == 0.0, column);
            QQuickItem *handle = named(window, QStringLiteral("queueColumnHandle_") + QLatin1String(column));
            QVERIFY2(!handle->isVisible() && !handle->activeFocusOnTab(), column);
        }
        for (const char *column : {"indicator", "order", "title", "artist", "album", "length"}) {
            QVERIFY2(evaluateOn(named(window, QStringLiteral("queueHeader_") + QLatin1String(column)),
                                QStringLiteral("Accessible.ignored")).toBool(), column);
        }
        QCOMPARE(sceneRect(queueTitle), titlePlace);
    };
    labelsHidden();
    if (QTest::currentTestFailed()) {
        return;
    }
    QQuickItem *queueEmptyMessage = named(window, "queueEmptyMessage");
    QQuickItem *queueEmpty = named(window, "queueEmptyLabel");
    QQuickItem *queueEmptyExplanation = named(window, "queueEmptyExplanation");
    QTRY_VERIFY(shown(queueEmpty));
    QVERIFY(shown(queueEmptyExplanation));
    QCOMPARE(queueEmpty->property("text").toString(), QStringLiteral("The queue is empty"));
    QCOMPARE(queueEmptyExplanation->property("text").toString(),
             QStringLiteral("Drag a library item here to queue it.\nDouble-click it or press Enter to play it."));
    QCOMPARE(queueEmpty->property("font").value<QFont>().weight(), QFont::DemiBold);
    QCOMPARE(queueEmpty->property("font").value<QFont>().pointSizeF(),
             title->property("font").value<QFont>().pointSizeF());
    QCOMPARE(colorOf(queueEmpty), tokenHex(window, "text"));
    QCOMPARE(colorOf(queueEmptyExplanation), tokenHex(window, "textSecondary"));
    QCOMPARE(queueEmptyExplanation->property("font").value<QFont>().pointSizeF(),
             explanation->property("font").value<QFont>().pointSizeF());
    QVERIFY(sceneRect(queueEmptyExplanation).top() >= sceneRect(queueEmpty).bottom());
    // The first run's mark over the title, at the first run's gap, so the
    // two empty states are one family.
    QQuickItem *queueEmptyIcon = named(window, "queueEmptyIcon");
    QVERIFY(shown(queueEmptyIcon));
    QCOMPARE(queueEmptyIcon->size(), icon->size());
    QCOMPARE(queueEmptyIcon->property("source").toUrl(), icon->property("source").toUrl());
    QTRY_VERIFY(queueEmptyIcon->property("valid").toBool());
    QCOMPARE(sceneRect(queueEmpty).top() - sceneRect(queueEmptyIcon).bottom(),
             sceneRect(title).top() - sceneRect(icon).bottom());
    QVERIFY(std::abs(sceneRect(queueEmptyMessage).center().x() - sceneRect(queue).center().x()) <= 1);
    QVERIFY(std::abs(sceneRect(queueEmptyMessage).center().y() - sceneRect(queue).center().y()) <= 1);
    // Each sentence on one line in a window of the default size.
    const QFontMetricsF explanationMetrics(queueEmptyExplanation->property("font").value<QFont>());
    QCOMPARE(queueEmptyExplanation->property("lineCount").toInt(), 2);
    QVERIFY(queueEmptyExplanation->height() < 3 * explanationMetrics.lineSpacing());
    QQuickItem *libraryEmpty = named(window, "libraryEmptyStateLabel");
    QTRY_VERIFY(shown(libraryEmpty));
    QCOMPARE(libraryEmpty->property("text").toString(), QStringLiteral("Loading library…"));
    // Once the backend has sent its (empty) tree.
    QObject *libraryController = window->findChild<QObject *>(QStringLiteral("libraryController"));
    QVERIFY(QMetaObject::invokeMethod(libraryController, "requestTreeApply", Q_ARG(QVariant, 1),
                                      Q_ARG(QVariant, QByteArray())));
    QTRY_COMPARE(libraryEmpty->property("text").toString(),
                 QStringLiteral("No music found in the library folders"));
    // Queued tracks replace the line, and bring the column labels and
    // their handles; nothing moves but the labels' coming.
    setQueue(bridge, sampleQueueRows(1));
    QTRY_VERIFY(!queueEmpty->isVisible());
    for (const char *column : {"artist", "album", "length"}) {
        QQuickItem *label = named(window, QStringLiteral("queueHeader_") + QLatin1String(column));
        QTRY_VERIFY2(label->opacity() == 1.0 && shown(label), column);
        QVERIFY2(named(window, QStringLiteral("queueColumnHandle_") + QLatin1String(column))->isVisible(),
                 column);
    }
    // The handles' one Tab stop, the first.
    QVERIFY(named(window, "queueColumnHandle_artist")->activeFocusOnTab());
    for (const char *column : {"indicator", "order", "title", "artist", "album", "length"}) {
        QVERIFY2(!evaluateOn(named(window, QStringLiteral("queueHeader_") + QLatin1String(column)),
                             QStringLiteral("Accessible.ignored")).toBool(), column);
    }
    QCOMPARE(sceneRect(queueTitle), titlePlace);
    QList<QRectF> shownPlaces;
    for (const char *column : {"artist", "album", "length"})
        shownPlaces.append(sceneRect(named(window, QStringLiteral("queueHeader_") + QLatin1String(column))));
    QCOMPARE(shownPlaces, labelPlaces);
    // Emptied again, as by undoing the first tracks with a handle focused,
    // the header is "Queue" alone again: the hidden handle hands the
    // keyboard focus to the rows, and its keys no longer resize the column.
    QQuickItem *artistHandle = named(window, "queueColumnHandle_artist");
    artistHandle->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(artistHandle->hasActiveFocus());
    const auto widthsNow = [bridge]() { return bridge->property("queueColumnWidths").toMap(); };
    const QVariantMap widths = widthsNow();
    setQueue(bridge, {});
    QTRY_VERIFY(queueEmpty->isVisible());
    QTRY_COMPARE(named(window, "queueHeader_artist")->opacity(), 0.0);
    labelsHidden();
    QVERIFY(!artistHandle->hasActiveFocus());
    QVERIFY(named(window, "playlistView")->hasActiveFocus());
    QQuickItem *queuePane = named(window, "mainQueuePane");
    QTest::keyPress(window, Qt::Key_Left);
    QCOMPARE(queuePane->property("resizingColumn").toString(), QString());
    QTest::keyRelease(window, Qt::Key_Left);
    QCOMPARE(widthsNow(), widths);
    QCOMPARE(queuePane->property("resizingColumn").toString(), QString());
}

// The queue header's column handles are one Tab stop, in the header's place,
// before the rows, as the header is above them: Tab goes from the library to
// a handle, then to the rows and on to the visualization. Three stops after
// the rows sent the focus back up to the header and made every lap two stops
// longer. Up and Down move the focus between the handles, in the columns'
// order, while Left and Right still resize; the stop is the handle last
// focused. Shift+Tab goes back the same way. The focused handle shows a
// frame that reads as a focus indicator, moves nothing in the header, and
// says its keys.
void UiMainWindowTest::queueHeaderHandlesAreOneTabStopBeforeTheRows() {
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    showTree(fixture.libraryModel, kAllExpanded);
    setQueue(bridge, sampleQueueRows(3));
    QTRY_VERIFY(libraryRow(window, QStringLiteral("track")) != nullptr);
    QQuickItem *library = named(window, "libraryView");
    QQuickItem *queue = named(window, "playlistView");
    QQuickItem *handles = named(window, "queueColumnHandles");
    QQuickItem *artistHandle = named(window, "queueColumnHandle_artist");
    QQuickItem *albumHandle = named(window, "queueColumnHandle_album");
    QQuickItem *lengthHandle = named(window, "queueColumnHandle_length");
    QVERIFY(library && queue && handles && artistHandle && albumHandle && lengthHandle);
    QTRY_VERIFY(artistHandle->activeFocusOnTab());
    // One stop: the other handles are out of the Tab chain.
    QVERIFY(!albumHandle->activeFocusOnTab());
    QVERIFY(!lengthHandle->activeFocusOnTab());
    const auto focusName = [window]() {
        return window->activeFocusItem() != nullptr ? window->activeFocusItem()->objectName() : QStringLiteral("nothing");
    };

    library->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(library->hasActiveFocus());
    const auto headerPlaces = [window]() {
        QList<QRectF> places;
        for (const char *name : {"queueHeader_artist", "queueHeader_album", "queueHeader_length", "queueRegionHeader"}) {
            places.append(sceneRect(named(window, name)));
        }
        return places;
    };
    const QList<QRectF> before = headerPlaces();
    // The header first,
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY2(artistHandle->hasActiveFocus(), qPrintable(QStringLiteral("Tab went to %1").arg(focusName())));
    // its focused handle framed in the focus ring's colour, 3:1 at least on
    // the header, as a focus indicator, with nothing in the header moved for
    // it, and its tooltip says what it is and its keys;
    QQuickItem *frame = itemNamed(artistHandle, QStringLiteral("queueColumnHandleFocusFrame"));
    QVERIFY(frame != nullptr);
    QTRY_VERIFY(frame->isVisible());
    QCOMPARE(headerPlaces(), before);
    const QColor ink(tokenHex(window, "focusRing"));
    const QColor view(tokenHex(window, "view"));
    QVERIFY2(contrastRatio(ink, view) >= 3.0, qPrintable(describeContrast(QStringLiteral("focus frame"), ink, view)));
    QCOMPARE(evaluateOn(artistHandle, QStringLiteral("ToolTip.text")).toString(),
             QStringLiteral("Resize the Artist column · Left or Right to resize, Home for the default width, "
                            "Up or Down for another column"));
    // and opens on the focus, after the desktop's tooltip delay;
    QTRY_VERIFY(evaluateOn(artistHandle, QStringLiteral("ToolTip.visible")).toBool());
    // where Down and Up go from handle to handle, and stop at the ends,
    QTest::keyClick(window, Qt::Key_Up);
    QVERIFY2(artistHandle->hasActiveFocus(), qPrintable(focusName()));
    for (QQuickItem *handle : {albumHandle, lengthHandle, lengthHandle}) {
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY2(handle->hasActiveFocus(), qPrintable(QStringLiteral("Down went to %1").arg(focusName())));
    }
    // the tooltip of the handle left closing;
    QTRY_VERIFY(!evaluateOn(artistHandle, QStringLiteral("ToolTip.visible")).toBool());
    // Left and Right still resize the focused one,
    const qreal lengthWidth = named(window, "queueHeader_length")->width();
    QTest::keyClick(window, Qt::Key_Left);
    QTRY_VERIFY(named(window, "queueHeader_length")->width() > lengthWidth);
    QTest::keyClick(window, Qt::Key_Home);
    QTRY_COMPARE(named(window, "queueHeader_length")->width(), lengthWidth);
    QTest::keyClick(window, Qt::Key_Up);
    QTRY_VERIFY2(albumHandle->hasActiveFocus(), qPrintable(QStringLiteral("Up went to %1").arg(focusName())));
    // which is now the stop,
    QVERIFY(albumHandle->activeFocusOnTab());
    QVERIFY(!artistHandle->activeFocusOnTab() && !lengthHandle->activeFocusOnTab());
    // then the rows,
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY2(queue->hasActiveFocus(), qPrintable(QStringLiteral("Tab went to %1").arg(focusName())));
    // and on to the visualization, past the queue.
    QTest::keyClick(window, Qt::Key_Tab);
    QQuickItem *visualization = named(window, "visualizationModeSwitch");
    QVERIFY(visualization != nullptr);
    QTRY_VERIFY2(visualization->isAncestorOf(window->activeFocusItem()),
                 qPrintable(QStringLiteral("Tab went to %1").arg(focusName())));
    QQuickItem *afterQueue = window->activeFocusItem();
    // Shift+Tab goes back from there to the rows, then to the handle last
    // focused, and on to the library.
    QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY2(queue->hasActiveFocus(),
                 qPrintable(QStringLiteral("Shift+Tab from %1 went to %2")
                                .arg(afterQueue != nullptr ? afterQueue->objectName() : QString(), focusName())));
    QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY2(albumHandle->hasActiveFocus(), qPrintable(QStringLiteral("Shift+Tab went to %1").arg(focusName())));
    QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY2(library->hasActiveFocus(), qPrintable(QStringLiteral("Shift+Tab went to %1").arg(focusName())));

    // A narrower window drops Album: the stop falls back to the first
    // handle shown.
    window->resize(1000, window->height());
    QTRY_VERIFY(!named(window, "queueHeader_album")->isVisible());
    QTRY_VERIFY(artistHandle->activeFocusOnTab());
    QVERIFY(!albumHandle->activeFocusOnTab() && !lengthHandle->activeFocusOnTab());
}

void UiMainWindowTest::tabIntoTheQueueSelectsNothing_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The keyboard coming into the queue, with nothing selected, puts its
// current row, which a screen reader reads, on the playing track and
// selects nothing, at any font (a 24 pt capture walk reported the row
// selected, from a selection an earlier state had left).
void UiMainWindowTest::tabIntoTheQueueSelectsNothing() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    MainWindowFixture fixture(sized());
    QQuickWindow *window = fixture.window;
    QVERIFY2(window != nullptr, "Main.qml failed to show");
    QObject *bridge = bridgeOf(window);
    bridge->setProperty("libraryRoots", QStringList{QStringLiteral("/music")});
    showTree(fixture.libraryModel, kAllExpanded);
    setQueue(bridge, sampleQueueRows(3));
    bridge->setProperty("playingQueueIndex", 1);
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_VERIFY(libraryRow(window, QStringLiteral("track")) != nullptr);
    QQuickItem *library = named(window, "libraryView");
    QQuickItem *queue = named(window, "playlistView");
    QObject *controller = window->findChild<QObject *>(QStringLiteral("queueController"));
    QVERIFY(library && queue && controller);
    const auto selected = [controller]() {
        const QVariant indices = controller->property("selectedIndices");
        return indices.isValid() ? indices.toList().size() : -1;
    };
    QCOMPARE(selected(), 0);
    library->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(library->hasActiveFocus());
    // The header's handles, then the rows.
    QTest::keyClick(window, Qt::Key_Tab);
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(queue->hasActiveFocus());
    QTRY_COMPARE(queue->property("currentIndex").toInt(), 1);
    QCOMPARE(selected(), 0);
    QQuickItem *row = viewRowAt(queue, 1);
    QVERIFY(row != nullptr);
    QVERIFY(!row->property("rowSelected").toBool());
}

int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("KDE_KIRIGAMI_TABLET_MODE", "0");
    // The app's controls style and Breeze icons, whatever the desktop the
    // tests run in; TestSessionIsolation.h.
    isolateFromDesktopSessionWithAppLook();
    // Settings, data and caches of the test's own: no developer's colours,
    // fonts, layout or caches reach the tests.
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
    UiMainWindowTest test;
    return qExecShard(&test, argc, argv);
}

#include "tst_ui_main_window.moc"
