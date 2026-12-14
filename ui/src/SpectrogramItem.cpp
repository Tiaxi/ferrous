// SPDX-License-Identifier: GPL-3.0-or-later

#include "SpectrogramItem.h"

#include "ApplicationFontWatch.h"
#include "SpectrogramColorMap.h"
#include "FerrousBridgeFfi.h"
#include "SceneGraphParentNode.h"

#include "SpectrogramSeekTrace.h"
#include "SpectrogramTraceLogging.h"
#include "ViewCorner.h"

#include <KLocalizedString>
#include <QGuiApplication>
#include <QFont>
#include <QFontMetrics>
#include <QDateTime>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QStyleHints>
#include <QWheelEvent>
#include <QMutexLocker>
#include <QPainter>
#include <QQuickWindow>
#include <QScreen>
#include <QSGNode>
#include <QSGOpacityNode>
#include <QSGSimpleRectNode>
#include <QSGSimpleTextureNode>
#include <QSGRendererInterface>
#include <QSGTexture>
#include <QScopeGuard>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QThreadPool>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFunctions>
#include <QPointer>
#include <QRunnable>
#include <QtQuick/qsgtexture_platform.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
#define FERROUS_SPECTROGRAM_LOGF(...)               \
    do {                                            \
        if (SpectrogramTraceLogging::detailedEnabled()) { \
            std::fprintf(__VA_ARGS__);              \
        }                                           \
    } while (false)
#else
#define FERROUS_SPECTROGRAM_LOGF(...) \
    do {                              \
    } while (false)
#endif

// Immutable frequency and color projection shared by equivalent channel panes.
// A draw pass holds its own reference, so later setting changes cannot mutate
// the inputs used by that pass. The global cache retains only weak references.
struct SpectrogramProjection {
    using Key = std::tuple<int, int, int, int, int, int, bool, double, bool, bool>;
    Key key;
    std::vector<std::pair<int, int>> binRanges;
    std::array<QRgb, 256> colors;
    bool paired{false};
    std::array<quint8, 256> levels{};
};

// How rasterizations reach their item, which may be gone by then. The item
// clears `owner` when it is destroyed; `latestSerial` is the one
// rasterization whose result it still wants.
struct SpectrogramRasterMailbox {
    QMutex mutex;
    SpectrogramItem *owner{nullptr};
    std::atomic<quint64> latestSerial{0};
};

namespace {
constexpr double kMinFreqHz = 25.0;
// The deepest zoom the wheel zooms to. The default zoom of a short track can
// be deeper, up to MAX_ZOOM in src/analysis/column_hop.rs.
constexpr double kMaxWheelZoom = 16.0;
constexpr double kBackendMinZoom = 0.05;
constexpr double kPositionJumpHoldThresholdSeconds = 0.75;

// The column hop of a session of audio at sampleRate at zoom 1, which zoom
// levels are relative to: 1024 samples at 44.1 or 48 kHz, as many more as
// the rate is higher, so a column is as long at every rate of a family
// (src/analysis/column_hop.rs).
double referenceHopSamples(int sampleRate) {
    return static_cast<double>(ferrous_ffi_spectrogram_reference_hop(
        static_cast<std::uint32_t>(std::max(0, sampleRate))));
}
// Last-resort fallback only: the hold is normally released by
// applyPrecomputedResetLocked() when the reset data arrives (~200–400 ms
// after a seek or track change).  The timeout must be long enough that the
// data-driven release always wins, while still being short enough to
// recover if the backend never sends a reset (e.g. stream interruption).
constexpr double kPositionJumpHoldTimeoutSeconds = 2.0;
// Canvas spans the scene node starts with: two for a canvas in one texture,
// whose ring wraps inside it. Tiles add more.
constexpr int kInitialTileFragments = 2;
// The widest canvas texture to make when the renderer does not tell: the
// least that OpenGL ES 3 allows.
constexpr int kFallbackMaxTextureSize = 2048;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
constexpr qint64 kSeekTraceWindowMs = 1800;
constexpr qint64 kSmoothnessWindowMs = 2000;
constexpr qint64 kSmoothnessIdleMs = 450;
#endif
// The spectrogram's plot set (UiPalette.spectrogramPlot), the same in both
// themes: what is drawn on the plot. Its floor, plotBg, is the item's
// floorColor.
// Where the canvas has no column, it is transparent: the backdrop, or the
// floor under it, shows there (see SpectrogramBackdrop).
constexpr QRgb kNoColumn = 0;
// The canvas's pixels: its missing columns are transparent.
constexpr QImage::Format kCanvasFormat = QImage::Format_ARGB32_Premultiplied;
const QColor kOverlayColor(190, 190, 200, 150);
// Scale text, 12 px plotText, in a 1 px outline of plotOutline.
const QColor kScaleTextColor(0xec, 0xec, 0xec);
const QColor kScaleOutlineColor(0, 0, 0);
// plotTick: the scale's ink at 60 %, a step under its labels, so beside the
// level meter its peak tick stays the one full-white mark at the edge.
const QColor kScaleTickColor(236, 236, 236, 153);
// The lane at rest, before it has columns: lines across it in its
// restLineColor (UiPalette's plotRestLine and plotFloorLine), evenly
// spaced, or while the scale shows, at its ticks, with the scale's text in
// plotTextSecondary.
const QColor kRestScaleTextColor(236, 236, 236, 184);
// The playhead: a 1 px light core cased in 1 px of black 60% on each side.
// The core is all but opaque, as the playhead has always been translucent:
// with an opaque one, Qt's software renderer leaves a seam of background in
// the canvas fragments a zoom preview scales (spectrogramSceneGraphDrawsTheCanvas).
const QColor kPlayheadColor(0xe8, 0xe8, 0xe8, 254);
const QColor kPlayheadCasingColor(0, 0, 0, 153);
// The crosshair: dashed in the plot's guide colour, white 62%
// (readoutLineColor), with the floor at 80% between the dashes. One carries
// the 1 px line over dark texture, the other over bright harmonics; at 35%
// and 60% white it was lost in mid-bright texture (2.3:1), and at 55% the
// shared time line faded over the brighter parts of both lanes.
constexpr double kCrosshairGapOpacity = 0.8;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
std::atomic<quint64> g_lastLoggedSeekProfileIncidentGeneration{0};
std::atomic<quint64> g_lastLoggedSeekProfileSummaryGeneration{0};

bool claimMonotonicGeneration(std::atomic<quint64> *lastClaimed, quint64 generation) {
    quint64 previous = lastClaimed->load(std::memory_order_relaxed);
    while (generation > previous) {
        if (lastClaimed->compare_exchange_weak(
                previous,
                generation,
                std::memory_order_relaxed,
                std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}
#endif

bool centeredDecodedTailLooksFinal(
    qint64 decodedColumnCount,
    qint64 estimatedColumnCount,
    double columnsPerSecond) {
    if (decodedColumnCount <= 0 || estimatedColumnCount <= 0) {
        return false;
    }
    // The decoded tail only "looks final" when the gap to the estimate is
    // small in TIME: the estimate overshoots real audio by trailing
    // container padding (~1 s) and the finalize chunk shrinks the
    // estimate to the decoded extent at EOF anyway.  The tolerance must
    // therefore scale with the column RATE, not with the visible window:
    // a window-scaled slack was tens of seconds wide at deep zoom-out, so
    // this clamp fired during zoom-out refills and dragged the viewport
    // along with the decode head (the decoded tail lagging the playhead
    // makes the second condition below trivially true mid-fill).
    const qint64 eofSlackColumns = columnsPerSecond > 0.0
        ? std::max<qint64>(
              1, static_cast<qint64>(std::ceil(columnsPerSecond * 2.0)))
        : 1;
    return decodedColumnCount + eofSlackColumns >= estimatedColumnCount;
}

// The furthest left a centered view of `windowColumns` goes, as
// SpectrogramItem::centeredDisplayRange holds it at the track's end: the
// estimate's, or the decoded end's once that looks final.
qint64 centeredLastLeft(qint64 decodedColumnCount, qint64 estimatedColumnCount,
    double columnsPerSecond, qint64 windowColumns) {
    const qint64 total = std::max(decodedColumnCount, estimatedColumnCount);
    const qint64 end =
        centeredDecodedTailLooksFinal(decodedColumnCount, estimatedColumnCount, columnsPerSecond)
        ? std::min(total, decodedColumnCount)
        : total;
    return std::max<qint64>(0, end - windowColumns);
}

// Centered mode shows the whole track once its window covers this many
// percent of it: see SpectrogramItem::centeredDisplayRange.
constexpr qint64 kCenteredWholeTrackPercent = 90;

// Whether a centered range scrolls smoothly under the playhead.  Near the
// whole track, at its ends, and once clamped to the decoded end it stays
// still and the playhead moves across it instead; sub-pixel scrolling
// would make it "swim".
bool centeredRangeScrolls(
    qint64 left,
    qint64 right,
    qint64 maxColCount,
    qint64 estimateCount,
    bool decodedTailLooksFinal) {
    const qint64 totalCols = std::max(maxColCount, std::max<qint64>(estimateCount, 1));
    const qint64 span = right - left + 1;
    const bool nearFullTrack =
        totalCols > 0 && span * 100 / totalCols >= kCenteredWholeTrackPercent;
    const bool eofClampedToDecodedContent =
        decodedTailLooksFinal && maxColCount > 0 && right >= maxColCount - 1;
    return !nearFullTrack
        && left > 0
        && !eofClampedToDecodedContent
        && right < totalCols - 1;
}

double linearInterpolate(double y1, double y2, double mu) {
    return y1 * (1.0 - mu) + y2 * mu;
}

quint8 spectrogramGetValue(const std::vector<quint8> &row, int start, int end) {
    if (row.empty()) {
        return 0;
    }
    const int last = static_cast<int>(row.size()) - 1;
    const int endClamped = std::clamp(end, 0, last);
    const int startClamped = std::clamp(start, 0, endClamped);
    if (startClamped >= endClamped) {
        return row[static_cast<size_t>(endClamped)];
    }

    quint8 value = 0;
    for (int i = startClamped; i < endClamped; ++i) {
        value = std::max(value, row[static_cast<size_t>(i)]);
    }
    return value;
}

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
bool shouldLogProfileSpike(
    std::chrono::steady_clock::time_point *lastLog,
    std::chrono::steady_clock::time_point now,
    double minIntervalSeconds = 0.20) {
    if (lastLog == nullptr) {
        return true;
    }
    if (lastLog->time_since_epoch().count() != 0) {
        const double elapsed = std::chrono::duration<double>(now - *lastLog).count();
        if (elapsed < minIntervalSeconds) {
            return false;
        }
    }
    *lastLog = now;
    return true;
}

bool seekTraceLooksIncident(
    int gapFrames,
    int stallClusters,
    int regressionCount) {
    return gapFrames >= 3 || stallClusters >= 2 || regressionCount > 0;
}

bool smoothnessLooksIncident(
    int gapFrames,
    int severeGapFrames,
    int stallClusters,
    int regressionCount,
    int paintSpikeCount) {
    return gapFrames >= 4
        || severeGapFrames >= 2
        || stallClusters >= 2
        || regressionCount > 0
        || paintSpikeCount >= 2;
}
#endif

bool configureTextureNode(
    QSGSimpleTextureNode *node,
    QSGTexture *texture,
    const QRectF &target,
    const QRectF &source,
    QSGTexture *placeholderTexture);

// A node that other nodes join while it is in the scene: the canvas's
// spans and an overlay's images, casings and lines.
QSGNode *newParentNode() {
    return new SceneGraphParentNode();
}

// An overlay image placed for a frame, with the image itself when the scene
// node has no texture of it yet.
struct SpectrogramPlacedOverlayImage {
    QString key;
    QRectF rect;
    QImage image;
    SpectrogramOverlayImage::Part part{SpectrogramOverlayImage::Own};
};

// What an overlay draws in a frame, in logical pixels.
struct SpectrogramOverlayFrame {
    QVector<QRectF> lines;
    // The lines' casings, in plotOutline under them.
    QVector<QRectF> casings;
    QVector<SpectrogramPlacedOverlayImage> images;

    // Takes its images of `part` out of it, in their order, into a frame
    // of their own, and with `withLines` its lines and their casings too.
    SpectrogramOverlayFrame takePart(SpectrogramOverlayImage::Part part, bool withLines = false) {
        SpectrogramOverlayFrame taken;
        if (withLines) {
            taken.lines = std::exchange(lines, {});
            taken.casings = std::exchange(casings, {});
        }
        QVector<SpectrogramPlacedOverlayImage> kept;
        kept.reserve(images.size());
        for (SpectrogramPlacedOverlayImage &image : images) {
            (image.part == part ? taken.images : kept).push_back(std::move(image));
        }
        images = std::move(kept);
        return taken;
    }
};

// An overlay's nodes: its images, then rectangles for its lines' casings
// and its lines above them, so a label's shade never dims a tick.
struct SpectrogramOverlayLayer {
    QSGNode *root{nullptr};
    // The root of a layer that fades as a whole, or null.
    QSGOpacityNode *opacity{nullptr};
    QSGNode *imagesRoot{nullptr};
    QSGNode *casingsRoot{nullptr};
    QSGNode *linesRoot{nullptr};
    QVector<QSGSimpleTextureNode *> images;
    QVector<QSGSimpleRectNode *> casings;
    QVector<QSGSimpleRectNode *> lines;

    explicit SpectrogramOverlayLayer(bool fades = false) {
        if (fades) {
            opacity = new QSGOpacityNode();
            root = opacity;
        } else {
            root = new QSGNode();
        }
        imagesRoot = newParentNode();
        casingsRoot = newParentNode();
        linesRoot = newParentNode();
        root->appendChildNode(imagesRoot);
        root->appendChildNode(casingsRoot);
        root->appendChildNode(linesRoot);
    }
};

#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_PIXEL_UNPACK_BUFFER
#define GL_PIXEL_UNPACK_BUFFER 0x88EC
#endif
#ifndef GL_PIXEL_UNPACK_BUFFER_BINDING
#define GL_PIXEL_UNPACK_BUFFER_BINDING 0x88EF
#endif

// The OpenGL context the window's scene graph renders with, when it is
// current on this thread: as it is on the render thread while the scene
// graph synchronizes. Null otherwise.
QOpenGLContext *currentSceneGraphContext(QQuickWindow *window) {
    if (window == nullptr
        || window->rendererInterface()->graphicsApi() != QSGRendererInterface::OpenGL) {
        return nullptr;
    }
    auto *context = static_cast<QOpenGLContext *>(window->rendererInterface()->getResource(
        window, QSGRendererInterface::OpenGLContextResource));
    return context != nullptr && context == QOpenGLContext::currentContext() ? context : nullptr;
}

// Deletes an OpenGL texture with its context: now, if that is current, or
// else on its window's render thread, where it is. A texture whose context
// is gone went with it.
void deleteGlTexture(GLuint texture, QOpenGLContext *context, const QPointer<QQuickWindow> &window) {
    if (texture == 0) {
        return;
    }
    if (QOpenGLContext::currentContext() == context) {
        context->functions()->glDeleteTextures(1, &texture);
        return;
    }
    if (window) {
        window->scheduleRenderJob(QRunnable::create([texture, context]() {
            // Compared, not dereferenced: only a live context is current.
            if (QOpenGLContext *current = QOpenGLContext::currentContext(); current == context) {
                current->functions()->glDeleteTextures(1, &texture);
            }
        }), QQuickWindow::NoStage);
    }
}

// A texture of canvas columns kept from frame to frame, with the OpenGL
// renderer: an OpenGL texture of the item's own, into which the columns that
// change are uploaded in place while the scene graph synchronizes, with its
// context current. The scene graph sees it through the texture wrapping it,
// to which this one hands everything on.
class SpectrogramGlCanvasTexture final : public QSGTexture {
public:
    // Makes the texture with the window's context, current on this thread.
    static SpectrogramGlCanvasTexture *create(QQuickWindow *window, QOpenGLContext *context, const QSize &size) {
        QOpenGLFunctions *gl = context->functions();
        GLuint id = 0;
        gl->glGenTextures(1, &id);
        if (id == 0) {
            return nullptr;
        }
        auto *texture = new SpectrogramGlCanvasTexture(window, context, id, size);
        GLint bound = 0;
        gl->glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        gl->glBindTexture(GL_TEXTURE_2D, id);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, texture->m_rgba ? GL_RGBA : GL_RGBA8,
            size.width(), size.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl->glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
        texture->m_shown = QNativeInterface::QSGOpenGLTexture::fromNative(
            id, window, size, QQuickWindow::TextureHasAlphaChannel);
        if (texture->m_shown == nullptr) {
            delete texture;
            return nullptr;
        }
        return texture;
    }

    ~SpectrogramGlCanvasTexture() override {
        delete m_shown;
        deleteGlTexture(m_id, m_context, m_window);
    }

    qint64 comparisonKey() const override { return m_shown->comparisonKey(); }
    QRhiTexture *rhiTexture() const override { return m_shown->rhiTexture(); }
    QSize textureSize() const override { return m_size; }
    // Its missing columns are transparent.
    bool hasAlphaChannel() const override { return true; }
    bool hasMipmaps() const override { return false; }
    void commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *resourceUpdates) override {
        m_shown->setFiltering(filtering());
        m_shown->setHorizontalWrapMode(horizontalWrapMode());
        m_shown->setVerticalWrapMode(verticalWrapMode());
        m_shown->commitTextureOperations(rhi, resourceUpdates);
    }

    // Uploads `source` of `image` (premultiplied ARGB32) to `to`. False,
    // uploading nothing, when the texture's context is not current.
    bool upload(const QImage &image, const QRect &source, const QPoint &to) {
        if (QOpenGLContext::currentContext() != m_context) {
            return false;
        }
        QOpenGLFunctions *gl = m_context->functions();
        // Rows of whole pixels, packed: copy a part narrower than the image.
        QImage pixels = source == image.rect() ? image : image.copy(source);
        if (m_rgba) {
            pixels = pixels.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        }
        // The scene graph's own state, which it expects as it left it.
        GLint bound = 0;
        GLint alignment = 4;
        GLint unpackBuffer = 0;
        gl->glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        gl->glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        if (m_unpackBuffers) {
            gl->glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
            if (unpackBuffer != 0) {
                m_context->extraFunctions()->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            }
        }
        gl->glBindTexture(GL_TEXTURE_2D, m_id);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl->glTexSubImage2D(GL_TEXTURE_2D, 0, to.x(), to.y(), pixels.width(), pixels.height(),
            m_rgba ? GL_RGBA : GL_BGRA, GL_UNSIGNED_BYTE, pixels.constBits());
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
        gl->glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
        if (unpackBuffer != 0) {
            m_context->extraFunctions()->glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(unpackBuffer));
        }
        return true;
    }

private:
    SpectrogramGlCanvasTexture(QQuickWindow *window, QOpenGLContext *context, GLuint id, const QSize &size)
        : m_window(window)
        , m_context(context)
        , m_id(id)
        , m_size(size) {
        // The canvas is premultiplied ARGB32, BGRA in memory, which desktop
        // OpenGL takes as it is; OpenGL ES gets it as RGBA.
        m_rgba = context->isOpenGLES();
        const QSurfaceFormat format = context->format();
        m_unpackBuffers = format.version() >= (context->isOpenGLES() ? qMakePair(3, 0) : qMakePair(2, 1));
    }

    QPointer<QQuickWindow> m_window;
    QOpenGLContext *m_context{nullptr};
    GLuint m_id{0};
    QSize m_size;
    QSGTexture *m_shown{nullptr};
    bool m_rgba{false};
    bool m_unpackBuffers{false};
};

// Canvas columns [x, x + width) and the texture they are drawn from.
struct SpectrogramCanvasBand {
    int x{0};
    int width{0};
    QSGTexture *texture{nullptr};
};

// A parent node, as the crosshair under it fades: the software renderer
// places a node whose opacity changes by what it keeps of its parent, and,
// of a plain node, kept nothing, so the faded crosshair drew at the
// window's origin (#755).
struct SpectrogramSceneNode final : public SceneGraphParentNode {
    SpectrogramSceneNode() {
        background = new QSGSimpleRectNode();
        tilesRoot = newParentNode();
        latest = new QSGSimpleTextureNode();
        pastEnd = new QSGSimpleRectNode();
        playheadCasing = new QSGSimpleRectNode();
        playhead = new QSGSimpleRectNode();
        overlay = new QSGSimpleTextureNode();
        // Over the floor, under the canvas: the reserve, then the
        // backdrop's spans, which wrap at most once.
        reserve = new QSGSimpleTextureNode();
        background->appendChildNode(reserve);
        for (QSGSimpleTextureNode *&span : backdrop) {
            span = new QSGSimpleTextureNode();
            background->appendChildNode(span);
        }
        // On the floor, under everything else: the lane at rest, which shows
        // only while nothing is drawn over it.
        background->appendChildNode(restGridLayer.root);
        appendChildNode(background);
        appendChildNode(tilesRoot);
        appendChildNode(latest);
        // Over the whole canvas, the latest span last: its child, so the
        // nodes after it keep their places.
        latest->appendChildNode(pastEnd);
        appendChildNode(playheadCasing);
        appendChildNode(playhead);
        appendChildNode(freqGridLayer.root);
        appendChildNode(timeGridLayer.root);
        appendChildNode(crosshairLayer.root);
        appendChildNode(crosshairValueLayer.root);
        appendChildNode(crosshairTimeLayer.root);
        appendChildNode(overlay);
        ensureTileFragments(kInitialTileFragments);
    }

    // Visible segments can outnumber source tiles by one, when the ring
    // buffer wraps inside a tile.
    void ensureTileFragments(int count) {
        tileFragments.reserve(count);
        while (tileFragments.size() < count) {
            auto *tileNode = new QSGSimpleTextureNode();
            // A renderer reads a node as soon as it joins its scene.
            if (placeholderTexture != nullptr) {
                tileNode->setTexture(placeholderTexture);
            }
            tilesRoot->appendChildNode(tileNode);
            tileFragments.push_back(tileNode);
        }
    }

    // Shows an overlay's frame, with textures of its images made from the
    // images given for them, or kept from earlier frames.
    void showOverlay(
        SpectrogramOverlayLayer &layer,
        const SpectrogramOverlayFrame &frame,
        const QColor &lineColor,
        QQuickWindow *window,
        const QColor &casingColor = QColor()) {
        const auto showRects = [](QSGNode *parent, QVector<QSGSimpleRectNode *> &nodes,
                                  const QVector<QRectF> &rects, const QColor &color) {
            while (nodes.size() < rects.size()) {
                auto *node = new QSGSimpleRectNode();
                parent->appendChildNode(node);
                nodes.push_back(node);
            }
            for (int i = 0; i < nodes.size(); ++i) {
                QSGSimpleRectNode *node = nodes[i];
                const QRectF rect = i < rects.size() ? rects[i] : QRectF();
                if (node->color() != color) {
                    node->setColor(color);
                }
                if (node->rect() != rect) {
                    node->setRect(rect);
                }
            }
        };
        showRects(layer.casingsRoot, layer.casings, frame.casings, casingColor);
        showRects(layer.linesRoot, layer.lines, frame.lines, lineColor);
        int shown = 0;
        for (const SpectrogramPlacedOverlayImage &placed : frame.images) {
            QSGTexture *texture = overlayTextures.value(placed.key);
            if (texture == nullptr && !placed.image.isNull() && window != nullptr) {
                texture = window->createTextureFromImage(placed.image);
                if (texture != nullptr) {
                    texture->setFiltering(QSGTexture::Nearest);
                    statistics.overlayTextures += 1;
                    statistics.overlayTextureBytes += placed.image.sizeInBytes();
                    overlayTextures.insert(placed.key, texture);
                }
            }
            if (texture == nullptr) {
                continue;
            }
            usedOverlayTextures.insert(placed.key);
            if (shown == layer.images.size()) {
                auto *imageNode = new QSGSimpleTextureNode();
                // A renderer reads a node as soon as it joins its scene.
                imageNode->setTexture(texture);
                layer.imagesRoot->appendChildNode(imageNode);
                layer.images.push_back(imageNode);
            }
            noteTextureNode(configureTextureNode(layer.images[shown++], texture, placed.rect,
                QRectF(QPointF(0.0, 0.0), texture->textureSize()), placeholderTexture));
        }
        for (int i = shown; i < layer.images.size(); ++i) {
            noteTextureNode(configureTextureNode(
                layer.images[i], nullptr, QRectF(), QRectF(), placeholderTexture));
        }
    }

    void noteTextureNode(bool changed) {
        statistics.textureNodeChanges += changed ? 1 : 0;
    }

    // Divides a canvas of `size` into bands of at most `bandWidth` columns,
    // unless they are its already, and returns whether they hold none of
    // it yet. A band kept in place gets its texture now, with the window's
    // context current; a tile gets one made of its image when that comes.
    // Without a texture kept in place, the node goes on in tiles.
    bool layOutCanvas(QQuickWindow *window, const QSize &size, int maxTextureSize) {
        // In place only with the window's context current, which it is not
        // in every synchronization: a frame without it, as the first after a
        // new scene graph may be, goes in tiles, and the next with it goes
        // back. A canvas taller than OpenGL's textures goes in tiles too,
        // which Qt scales down to fit.
        const bool inPlace = glCapable && currentSceneGraphContext(window) != nullptr
            && size.height() <= maxTextureSize;
        const int bandWidth = inPlace ? maxTextureSize : tileWidth;
        if (size == canvasSize && inPlace == canvasInPlace && bandWidth == canvasBandWidth
            && !bands.isEmpty() && !canvasLost) {
            return std::any_of(bands.begin(), bands.end(),
                [](const SpectrogramCanvasBand &band) { return band.texture == nullptr; });
        }
        canvasLost = false;
        canvasInPlace = inPlace;
        for (const SpectrogramCanvasBand &band : bands) {
            if (band.texture != nullptr) {
                retiredTextures.push_back(band.texture);
            }
        }
        bands.clear();
        canvasSize = size;
        canvasBandWidth = std::max(1, bandWidth);
        for (int x = 0; x < size.width(); x += canvasBandWidth) {
            SpectrogramCanvasBand band{x, std::min(canvasBandWidth, size.width() - x), nullptr};
            if (canvasInPlace) {
                QOpenGLContext *context = currentSceneGraphContext(window);
                band.texture = context != nullptr
                    ? SpectrogramGlCanvasTexture::create(window, context, QSize(band.width, size.height()))
                    : nullptr;
                if (band.texture == nullptr) {
                    qWarning("Spectrogram: cannot make a %dx%d canvas texture; drawing the canvas in tiles",
                        band.width, size.height());
                    for (const SpectrogramCanvasBand &made : bands) {
                        retiredTextures.push_back(made.texture);
                    }
                    bands.clear();
                    glCapable = false;
                    return layOutCanvas(window, size, maxTextureSize);
                }
                band.texture->setFiltering(QSGTexture::Nearest);
                statistics.canvasTextures += 1;
            }
            bands.push_back(band);
        }
        return true;
    }

    // Passes canvas pixels on to the bands' textures: uploads into the ones
    // kept in place, or new textures of tiles.
    void uploadCanvas(QQuickWindow *window, const SpectrogramCanvasUpload &upload) {
        for (const SpectrogramCanvasUpload::Part &part : upload.parts) {
            if (part.image.isNull()) {
                continue;
            }
            if (!canvasInPlace) {
                const int index = part.x / canvasBandWidth;
                if (index < 0 || index >= bands.size()) {
                    continue;
                }
                QSGTexture *texture = createCanvasTexture(window, part.image);
                if (bands[index].texture != nullptr) {
                    retiredTextures.push_back(bands[index].texture);
                }
                bands[index].texture = texture;
                continue;
            }
            const QRect partRect(part.x, 0, part.image.width(), part.image.height());
            for (const SpectrogramCanvasBand &band : bands) {
                const QRect overlap = partRect & QRect(band.x, 0, band.width, canvasSize.height());
                if (overlap.isEmpty()) {
                    continue;
                }
                // Not uploaded: the next frame lays out new textures and
                // takes the whole canvas.
                if (!static_cast<SpectrogramGlCanvasTexture *>(band.texture)->upload(
                        part.image, overlap.translated(-part.x, 0), QPoint(overlap.x() - band.x, 0))) {
                    canvasLost = true;
                    return;
                }
                statistics.canvasUploads += 1;
                statistics.canvasTextureBytes +=
                    static_cast<qint64>(overlap.width()) * overlap.height() * 4;
            }
        }
    }

    // What a canvas span shows while it shows nothing: in place, the
    // texture the others show, so that the renderer can draw them together.
    QSGTexture *canvasPlaceholder() const {
        return canvasInPlace && !bands.isEmpty() ? bands.first().texture : placeholderTexture;
    }

    // Makes a texture of a canvas tile, or part of one.
    QSGTexture *createCanvasTexture(QQuickWindow *window, const QImage &image) {
        if (image.isNull() || window == nullptr) {
            return nullptr;
        }
        QSGTexture *texture = window->createTextureFromImage(image);
        if (texture != nullptr) {
            texture->setFiltering(QSGTexture::Nearest);
            statistics.canvasTextures += 1;
            statistics.canvasTextureBytes += image.sizeInBytes();
        }
        return texture;
    }

    // Deletes the overlay textures no overlay showed this frame.
    QVector<QSGTexture *> takeUnusedOverlayTextures() {
        QVector<QSGTexture *> unused;
        for (auto it = overlayTextures.begin(); it != overlayTextures.end();) {
            if (!usedOverlayTextures.contains(it.key())) {
                unused.push_back(it.value());
                it = overlayTextures.erase(it);
            } else {
                ++it;
            }
        }
        usedOverlayTextures.clear();
        return unused;
    }

    ~SpectrogramSceneNode() override {
        for (const SpectrogramCanvasBand &band : bands) {
            delete band.texture;
        }
        qDeleteAll(retiredTextures);
        qDeleteAll(overlayTextures);
        delete overlayTexture;
        delete backdropTexture;
        delete reserveTexture;
        delete placeholderTexture;
    }

    QSGSimpleRectNode *background{nullptr};
    // The reserve and the backdrop (SpectrogramBackdrop), their textures,
    // and which they are of.
    QSGSimpleTextureNode *reserve{nullptr};
    QSGTexture *reserveTexture{nullptr};
    quint64 reserveSerial{0};
    std::array<QSGSimpleTextureNode *, 2> backdrop{};
    QSGTexture *backdropTexture{nullptr};
    quint64 backdropSerial{0};
    QSGNode *tilesRoot{nullptr};
    QSGSimpleTextureNode *latest{nullptr};
    // Over the canvas, from where the file is cut off (markerSeconds) to
    // the view's end: the floor, as the time after a track's end is not
    // the track's (the analysis's columns there are silence to the length
    // the file claims).
    QSGSimpleRectNode *pastEnd{nullptr};
    QSGSimpleRectNode *playheadCasing{nullptr};
    QSGSimpleRectNode *playhead{nullptr};
    // The lane at rest's lines and labels, on the floor.
    SpectrogramOverlayLayer restGridLayer;
    SpectrogramOverlayLayer freqGridLayer;
    SpectrogramOverlayLayer timeGridLayer;
    // The crosshair fades as a whole, its lines and plates alike, and its
    // value, the horizontal line and its plate, on its own too: its
    // vertical line, its value's line and plate over it, and its time's
    // plate over both (SpectrogramOverlayImage::Part).
    SpectrogramOverlayLayer crosshairLayer{true};
    SpectrogramOverlayLayer crosshairValueLayer{true};
    SpectrogramOverlayLayer crosshairTimeLayer{true};
    QSGSimpleTextureNode *overlay{nullptr};
    QVector<QSGSimpleTextureNode *> tileFragments;
    // How the canvas reaches the GPU: with the OpenGL renderer, in textures
    // of the node's own kept from frame to frame, a band each as wide as
    // OpenGL allows, into which the columns that change are uploaded; with
    // any other renderer, whose textures Qt's public API cannot update, in
    // tiles of kCanvasTileWidth columns, each made again when one of its
    // columns changes.
    bool canvasInPlace{false};
    // Whether the window renders with OpenGL, and the largest texture its
    // context takes, once known.
    bool glCapable{false};
    int glMaxTextureSize{0};
    // The tiles' width.
    int tileWidth{1};
    int canvasBandWidth{1};
    // An upload found the textures' context not current: they miss it.
    bool canvasLost{false};
    // The canvas its bands are of.
    QSize canvasSize;
    QVector<SpectrogramCanvasBand> bands;
    // Textures no node shows once this frame's nodes are set.
    QVector<QSGTexture *> retiredTextures;
    QSGTexture *overlayTexture{nullptr};
    // The overlays' small images' textures, by their keys, and the ones
    // shown this frame.
    QHash<QString, QSGTexture *> overlayTextures;
    QSet<QString> usedOverlayTextures;
    QSGTexture *placeholderTexture{nullptr};
    quintptr ownerWindowId{0};
    quint64 generation{0};
    // What the last frame did.
    SpectrogramSceneStatistics statistics;
};

QImage placeholderImage() {
    QImage image(1, 1, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    return image;
}

// How far short of a whole device pixel a scrolled position may be and
// still count as on it.
constexpr double kScrollPixelEpsilon = 1e-6;

// Where a canvas that scrolls left, at `x` device pixels, is drawn: on the
// device pixel it has reached, until it has gone a whole pixel further.
double scrolledPixel(double x) {
    return std::ceil(x - kScrollPixelEpsilon);
}

// Shows `source` of `texture` at `target`, or nothing. Only what differs
// from what the node shows is set: each change makes the renderer redo the
// node's geometry or material. Returns whether anything changed.
bool configureTextureNode(
    QSGSimpleTextureNode *node,
    QSGTexture *texture,
    const QRectF &target,
    const QRectF &source,
    QSGTexture *placeholderTexture) {
    if (node == nullptr) {
        return false;
    }
    QSGTexture *shown = texture;
    QRectF rect = target;
    QRectF sourceRect = source;
    if (texture == nullptr || target.isEmpty() || source.isEmpty()) {
        shown = placeholderTexture;
        rect = QRectF();
        sourceRect = QRectF(0.0, 0.0, 1.0, 1.0);
    }
    bool changed = false;
    if (shown != nullptr && node->texture() != shown) {
        node->setTexture(shown);
        changed = true;
    }
    if (node->filtering() != QSGTexture::Nearest) {
        node->setFiltering(QSGTexture::Nearest);
        changed = true;
    }
    if (node->rect() != rect) {
        node->setRect(rect);
        changed = true;
    }
    if (node->sourceRect() != sourceRect) {
        node->setSourceRect(sourceRect);
        changed = true;
    }
    return changed;
}

// Configures a texture node for a canvas span drawn through a zoom
// preview, cut to the item's width so that a zoomed-in preview does not
// draw over its neighbours. The target, the preview and the width are in
// canvas pixels, `pixelScale` to a logical pixel.
bool configurePreviewTextureNode(
    QSGSimpleTextureNode *node,
    QSGTexture *texture,
    const QRectF &target,
    const QRectF &source,
    const SpectrogramZoomPreview &preview,
    double itemWidth,
    double pixelScale,
    QSGTexture *placeholderTexture) {
    const auto logical = [pixelScale](const QRectF &rect) {
        return QRectF(rect.topLeft() / pixelScale, rect.size() / pixelScale);
    };
    if (!preview.active || target.isEmpty() || source.isEmpty()) {
        return configureTextureNode(node, texture, logical(target), source, placeholderTexture);
    }
    const double left = preview.map(target.left());
    const double right = preview.map(target.right());
    const double clippedLeft = std::max(0.0, left);
    const double clippedRight = std::min(itemWidth, right);
    if (clippedRight <= clippedLeft) {
        return configureTextureNode(node, nullptr, QRectF(), QRectF(), placeholderTexture);
    }
    const double sourcePerPixel = source.width() / (right - left);
    const QRectF clippedSource(
        source.left() + (clippedLeft - left) * sourcePerPixel,
        source.top(),
        (clippedRight - clippedLeft) * sourcePerPixel,
        source.height());
    return configureTextureNode(
        node,
        texture,
        logical(QRectF(clippedLeft, target.top(), clippedRight - clippedLeft, target.height())),
        clippedSource,
        placeholderTexture);
}
// The unit labels, translated once: they are drawn on every repaint.
const QString &hertzFormat() {
    static const QString format = i18nc("@item:intext frequency in hertz", "%1 Hz");
    return format;
}

const QString &kilohertzFormat() {
    static const QString format = i18nc("@item:intext frequency in kilohertz", "%1 kHz");
    return format;
}

QString formatFrequencyLabel(double hz) {
    if (hz < 0.0) {
        return {};
    }
    if (hz >= 1000.0) {
        const double kHz = hz / 1000.0;
        if (kHz >= 10.0 || std::abs(kHz - std::round(kHz)) < 1e-6) {
            return kilohertzFormat().arg(qRound(kHz));
        }
        return kilohertzFormat().arg(kHz, 0, 'f', 1);
    }
    return hertzFormat().arg(qRound(hz));
}

// A label of the time scale: "1:46", or with labels less than a second
// apart (`interval`), its tenths too, as the crosshair shows them: "0:00.5".
QString formatTimeLabel(double seconds, double interval) {
    if (seconds < 0.0) {
        return {};
    }
    if (interval < 1.0) {
        const long tenths = std::lround(seconds * 10.0);
        const long whole = tenths / 10;
        return QStringLiteral("%1:%2.%3")
            .arg(whole / 60)
            .arg(whole % 60, 2, 10, QLatin1Char('0'))
            .arg(tenths % 10);
    }
    const int totalSeconds = static_cast<int>(std::floor(seconds));
    const int h = totalSeconds / 3600;
    const int m = (totalSeconds % 3600) / 60;
    const int s = totalSeconds % 60;
    if (h > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(m)
        .arg(s, 2, 10, QLatin1Char('0'));
}

// Convert widget pixel X to track time, accounting for sub-pixel scroll phase.
// drawX is the widget X where canvas column displayLeft is rendered.
double pixelToTimeSeconds(
    double pixelX,
    qint64 displayLeft,
    bool rollingMode,
    qint64 rollingEpoch,
    double columnsPerSecond,
    double drawX,
    double zoomLevel = 1.0) {
    if (columnsPerSecond <= 0.0) {
        return -1.0;
    }
    const double columnsPerPixel = 1.0 / zoomLevel;
    const double columnF =
        static_cast<double>(displayLeft) + (pixelX - drawX) * columnsPerPixel;
    double trackColumn = columnF;
    if (rollingMode) {
        trackColumn -= static_cast<double>(rollingEpoch);
    }
    return trackColumn / columnsPerSecond;
}

// Convert track time to widget pixel X, accounting for sub-pixel scroll phase.
double timeToPixelX(
    double timeSeconds,
    qint64 displayLeft,
    bool rollingMode,
    qint64 rollingEpoch,
    double columnsPerSecond,
    double drawX,
    double zoomLevel = 1.0) {
    double column = timeSeconds * columnsPerSecond;
    if (rollingMode) {
        column += static_cast<double>(rollingEpoch);
    }
    return drawX + (column - static_cast<double>(displayLeft)) * zoomLevel;
}

// Select the smallest grid interval that keeps at least minPixelSpacing
// pixels between adjacent lines.
double selectGridInterval(
    const double *candidates,
    int candidateCount,
    double unitsPerPixel,
    int minPixelSpacing) {
    for (int i = 0; i < candidateCount; ++i) {
        if (candidates[i] / unitsPerPixel >= static_cast<double>(minPixelSpacing)) {
            return candidates[i];
        }
    }
    return candidates[candidateCount - 1];
}

// The bin each device row of a lane `height` rows tall shows, from its
// bottom row up: of `bins` bins `binHz` apart, spread linearly, or on a log
// scale from kMinFreqHz up to the top bin. `lowResEnd` gets the last row of
// the log scale that shows the same bin as the row below it.
std::vector<int> frequencyRowBins(int height, int bins, double binHz, bool logScale, int *lowResEnd) {
    std::vector<int> rowBins(static_cast<size_t>(std::max(0, height)));
    int lowRes = 0;
    if (height > 0 && bins > 0 && logScale) {
        // Up to the top bin: Nyquist, or with the frequency cap, the cap.
        const double topHz = std::max(static_cast<double>(bins - 1) * binHz, kMinFreqHz * 1.1);
        const double logStep = (std::log2(topHz) - std::log2(kMinFreqHz)) / std::max(1, height);
        const double freqRes = std::max(1.0, binHz);
        for (int i = 0; i < height; ++i) {
            const double freq = std::pow(2.0, static_cast<double>(i) * logStep + std::log2(kMinFreqHz));
            const int bin = std::clamp(static_cast<int>(std::lround(freq / freqRes)), 0, bins - 1);
            rowBins[static_cast<size_t>(i)] = bin;
            if (i > 0 && rowBins[static_cast<size_t>(i - 1)] == bin) {
                lowRes = i;
            }
        }
    } else if (height > 0 && bins > 0) {
        for (int i = 0; i < height; ++i) {
            const int bin = static_cast<int>(std::floor(
                (static_cast<double>(i) / std::max(1, height - 1))
                * static_cast<double>(bins - 1)));
            rowBins[static_cast<size_t>(i)] = std::clamp(bin, 0, bins - 1);
        }
    }
    if (lowResEnd != nullptr) {
        *lowResEnd = lowRes;
    }
    return rowBins;
}

// The device row, from the top, that shows `hz` in a lane whose rows show
// `rowBins` (frequencyRowBins), or -1 without bins.
int frequencyRowFromTop(const std::vector<int> &rowBins, int bins, double binHz, double hz) {
    const int height = static_cast<int>(rowBins.size());
    if (height <= 0 || bins <= 1 || binHz <= 0.0) {
        return -1;
    }
    const int targetBin = std::clamp(static_cast<int>(std::round(hz / binHz)), 0, bins - 1);
    // The rows' bins do not decrease: a binary search for targetBin.
    auto it = std::lower_bound(rowBins.begin(), rowBins.end(), targetBin);
    if (it == rowBins.end()) {
        return 0; // above range -> top pixel
    }
    int row = static_cast<int>(std::distance(rowBins.begin(), it));
    // If the row below's bin is closer, it is that row.
    if (row > 0
        && std::abs(rowBins[static_cast<size_t>(row - 1)] - targetBin) < std::abs(*it - targetBin)) {
        --row;
    }
    return height - 1 - row;
}

// The bins a session sends of an `fftSize`-point spectrum of audio at
// `sampleRateHz`: all of them, or with `capped`, those up to the audible
// band of the rate's family, half its base rate (as the analysis's
// frequency_cap::shown_bins).
int shownFrequencyBins(int fftSize, int sampleRateHz, bool capped) {
    const int all = fftSize / 2 + 1;
    if (!capped || sampleRateHz <= 0) {
        return all;
    }
    const qint64 familyBase = sampleRateHz % 11'025 == 0 ? 44'100 : 48'000;
    const qint64 topBin = familyBase / 2 * fftSize / sampleRateHz;
    return static_cast<int>(std::min<qint64>(all, topBin + 1));
}

// Rasterizations run here, off the UI and render threads. Each item has at
// most one that it still wants; the others stop at their next check.
class SpectrogramRasterPool final : public QThreadPool {
public:
    SpectrogramRasterPool() {
        setObjectName(QStringLiteral("SpectrogramRaster"));
        setMaxThreadCount(std::clamp(QThread::idealThreadCount() / 2, 1, 4));
    }
};

QThreadPool &spectrogramRasterPool() {
    static SpectrogramRasterPool pool;
    return pool;
}

// The display columns a canvas draws from, by display index: nullptr where
// a column is missing.
template <typename Lookup>
struct SpectrogramColumns {
    Lookup lookup;
    const quint8 *column(qint64 displayIndex) const { return lookup(displayIndex); }
};

template <typename Lookup>
SpectrogramColumns<Lookup> spectrogramColumns(Lookup lookup) {
    return {std::move(lookup)};
}

struct CanvasColumn {
    QRgb *destination;
    qsizetype rowStride;
    int height;

    void set(int y, QRgb color) const {
        destination[static_cast<qsizetype>(y) * rowStride] = color;
    }
};

CanvasColumn canvasColumn(QImage &canvas, int x) {
    // Detach once per column, not once for every pixel written.
    return {
        reinterpret_cast<QRgb *>(canvas.bits()) + x,
        canvas.bytesPerLine() / static_cast<qsizetype>(sizeof(QRgb)),
        canvas.height()};
}

bool canvasColumnDrawable(
    const QImage &canvas, int x, const SpectrogramProjection &projection) {
    return !canvas.isNull()
        && x >= 0
        && x < canvas.width()
        && static_cast<int>(projection.binRanges.size()) == canvas.height();
}

void fillCanvasColumn(const CanvasColumn &column) {
    for (int y = 0; y < column.height; ++y) {
        column.set(y, kNoColumn);
    }
}

// std::lround for a value that is not negative, without its library call:
// the same halves away from zero, as the blends below need many a frame.
int roundNonNegative(double value) {
    const int whole = static_cast<int>(value);
    return whole + (value - static_cast<double>(whole) >= 0.5 ? 1 : 0);
}

// The loudest bin of each canvas row of a display column, for the columns
// asked for last. At device pixels several pixels show one column, or blend
// it with its neighbour, and reduce its bins only once.
template <typename Source>
class SpectrogramRowMaxima {
public:
    // Only pixels that blend columns share them: `cache` is whether any do.
    SpectrogramRowMaxima(
        const Source &source, const SpectrogramProjection &projection, bool cache)
        : m_source(source)
        , m_projection(projection)
        , m_cache(cache) {}

    // nullptr where the column is missing.
    const quint8 *rows(qint64 displayIndex) {
        const Entry &entry = reduce(displayIndex, nullptr);
        return entry.present ? entry.rows.data() : nullptr;
    }

    // Draws the column into a canvas column, reducing it on the way if it
    // has not been yet. False where it is missing.
    bool draw(qint64 displayIndex, const CanvasColumn &out) {
        if (!m_cache) {
            return drawUncached(displayIndex, out);
        }
        const Entry &entry = reduce(displayIndex, &out);
        return entry.present;
    }

    const Source &source() const { return m_source; }
    const SpectrogramProjection &projection() const { return m_projection; }

private:
    struct Entry {
        qint64 index{0};
        bool filled{false};
        bool present{false};
        std::vector<quint8> rows;
    };

    bool drawUncached(qint64 displayIndex, const CanvasColumn &out) const {
        const quint8 *bins = m_source.column(displayIndex);
        if (bins == nullptr) {
            return false;
        }
        const auto &colors = m_projection.colors;
        for (int y = 0; y < out.height; ++y) {
            const auto [binLo, binHi] = m_projection.binRanges[static_cast<size_t>(y)];
            quint8 rawMax = 0;
            for (int b = binLo; b <= binHi; ++b) {
                rawMax = std::max(rawMax, bins[b]);
            }
            out.set(y, colors[static_cast<size_t>(rawMax)]);
        }
        return true;
    }

    const Entry &reduce(qint64 displayIndex, const CanvasColumn *out) {
        // Locals, which the byte stores below cannot alias.
        const QRgb *colors = m_projection.colors.data();
        QRgb *destination = out != nullptr ? out->destination : nullptr;
        const qsizetype rowStride = out != nullptr ? out->rowStride : 0;
        for (const Entry &entry : m_entries) {
            if (entry.index == displayIndex && entry.filled) {
                if (destination != nullptr && entry.present) {
                    const quint8 *rows = entry.rows.data();
                    const int height = out->height;
                    for (int y = 0; y < height; ++y) {
                        destination[static_cast<qsizetype>(y) * rowStride] = colors[rows[y]];
                    }
                }
                return entry;
            }
        }
        Entry &entry = m_entries[m_nextEntry];
        m_nextEntry = (m_nextEntry + 1) % m_entries.size();
        entry.index = displayIndex;
        entry.filled = true;
        const quint8 *bins = m_source.column(displayIndex);
        entry.present = bins != nullptr;
        if (!entry.present) {
            return entry;
        }
        const int height = static_cast<int>(m_projection.binRanges.size());
        entry.rows.resize(static_cast<size_t>(height));
        quint8 *rows = entry.rows.data();
        const std::pair<int, int> *ranges = m_projection.binRanges.data();
        for (int y = 0; y < height; ++y) {
            const auto [binLo, binHi] = ranges[y];
            quint8 rawMax = 0;
            for (int b = binLo; b <= binHi; ++b) {
                rawMax = std::max(rawMax, bins[b]);
            }
            rows[y] = rawMax;
            if (destination != nullptr) {
                destination[static_cast<qsizetype>(y) * rowStride] = colors[rawMax];
            }
        }
        return entry;
    }

    const Source &m_source;
    const SpectrogramProjection &m_projection;
    bool m_cache;
    // A pixel blends two neighbouring columns; the next pixel shares one.
    std::array<Entry, 2> m_entries{};
    size_t m_nextEntry{0};
};

// The crosshair and the raster must choose from the same rows when the
// plot is shorter than its axis.
std::pair<int, int> mappedBinRange(const std::vector<int> &map, int row, int bins) {
    const int size = static_cast<int>(map.size());
    if (row < 0 || row >= size) {
        return {0, 0};
    }
    const int center = map[static_cast<size_t>(row)];
    const int previous = row > 0 ? map[static_cast<size_t>(row - 1)] : center;
    const int next = row + 1 < size ? map[static_cast<size_t>(row + 1)] : center;
    int lo = previous + (center - previous) / 2;
    int hi = center + (next - center) / 2;
    if (lo == previous && previous != center) lo = center;
    if (hi == next && next != center) hi = center;
    if (lo > hi) std::swap(lo, hi);
    return {std::clamp(lo, 0, bins - 1), std::clamp(hi, 0, bins - 1)};
}

// A pair pixel is RGB, peak level and bin. Select one peak across all
// contributing rows and columns, just as the worker does across windows.
const quint8 *pairPeak(const quint8 *column, std::pair<int, int> range) {
    const auto *peak = column + 6 * range.first;
    for (int row = range.first + 1; row <= range.second; ++row) {
        const auto *candidate = column + 6 * row;
        if (candidate[3] > peak[3]) {
            peak = candidate;
        }
    }
    return peak;
}

// These are already three colour channels. Applying the spectrogram
// palette's contrast curve before their own makes quiet tails disappear.
// Shape the selected dB range once, leaving room for bright peaks.
quint8 pairIntensity(int level, double range) {
    if (!level) {
        return 0;
    }
    const double db = (level - 1) * 150.0 / 254.0 - 150.0;
    const double x = std::clamp(1.0 + db / SpectrogramColorMap::clampedDbRange(range), 0.0, 1.0);
    const double signal = std::pow(x, 2.5);
    const double headroom = 3.5 * std::pow(1.0 - x, 1.5);
    return static_cast<quint8>(qRound(255 * signal / (signal + headroom)));
}

void rasterPair(const CanvasColumn &out, const SpectrogramProjection &projection,
    const quint8 *const *columns, int count, double blend = -1.) {
    const auto &levels = projection.levels;
    for (int y = 0; y < out.height; ++y) {
        const auto range = projection.binRanges[static_cast<size_t>(y)];
        const auto *peak = pairPeak(columns[0], range);
        if (blend >= 0) {
            const auto *next = pairPeak(columns[1], range);
            const auto component = [&](int c) {
                return roundNonNegative(std::lerp(double(levels[peak[c]]), double(levels[next[c]]), blend));
            };
            out.set(y, qRgb(component(0), component(1), component(2)));
            continue;
        }
        for (int i = 1; i < count; ++i) {
            const auto *candidate = pairPeak(columns[i], range);
            if (candidate[3] > peak[3]) {
                peak = candidate;
            }
        }
        out.set(y, qRgb(levels[peak[0]], levels[peak[1]], levels[peak[2]]));
    }
}

template <typename Source>
void rasterColumn(
    QImage &canvas,
    int x,
    qint64 displayIndex,
    SpectrogramRowMaxima<Source> &maxima) {
    const CanvasColumn out = canvasColumn(canvas, x);
    if (maxima.projection().paired) {
        if (const auto *column = maxima.source().column(displayIndex)) {
            rasterPair(out, maxima.projection(), &column, 1);
        } else {
            fillCanvasColumn(out);
        }
        return;
    }
    if (!maxima.draw(displayIndex, out)) {
        fillCanvasColumn(out);
    }
}

// The loudest of up to 64 display columns, `stride` apart, that share one
// pixel.
template <typename Source>
void rasterPeakHold(
    QImage &canvas,
    int x,
    qint64 colFirst,
    qint64 colLast,
    SpectrogramRowMaxima<Source> &maxima,
    qint64 stride = 1) {
    if (colFirst == colLast) {
        rasterColumn(canvas, x, colFirst, maxima);
        return;
    }
    const Source &source = maxima.source();
    const SpectrogramProjection &projection = maxima.projection();
    // Cap to a reasonable max to avoid pathological cases.
    const int rangeCols = static_cast<int>(
        std::min((colLast - colFirst) / stride + 1, static_cast<qint64>(64)));
    std::array<const quint8 *, 64> columns{};
    int validCount = 0;
    for (int i = 0; i < rangeCols; ++i) {
        if (const quint8 *bins = source.column(colFirst + i * stride)) {
            columns[static_cast<size_t>(validCount++)] = bins;
        }
    }
    const CanvasColumn out = canvasColumn(canvas, x);
    if (validCount == 0) {
        fillCanvasColumn(out);
        return;
    }
    if (projection.paired) {
        rasterPair(out, projection, columns.data(), validCount);
        return;
    }
    for (int y = 0; y < out.height; ++y) {
        const auto [binLo, binHi] = projection.binRanges[static_cast<size_t>(y)];
        quint8 rawMax = 0;
        for (int c = 0; c < validCount; ++c) {
            const quint8 *bins = columns[static_cast<size_t>(c)];
            for (int b = binLo; b <= binHi; ++b) {
                rawMax = std::max(rawMax, bins[b]);
            }
        }
        out.set(y, projection.colors[static_cast<size_t>(rawMax)]);
    }
}

// A pixel between two display columns, when zoomed in.
template <typename Source>
void rasterInterpolated(
    QImage &canvas,
    int x,
    qint64 displayIndexL,
    qint64 displayIndexR,
    double t,
    SpectrogramRowMaxima<Source> &maxima) {
    if (maxima.projection().paired) {
        const quint8 *columns[] = {maxima.source().column(displayIndexL), maxima.source().column(displayIndexR)};
        if (columns[0] && columns[1]) {
            rasterPair(canvasColumn(canvas, x), maxima.projection(), columns, 2, t);
        } else {
            rasterColumn(canvas, x, columns[0] ? displayIndexL : displayIndexR, maxima);
        }
        return;
    }
    const quint8 *left = maxima.rows(displayIndexL);
    const quint8 *right = maxima.rows(displayIndexR);
    if (left == nullptr && right == nullptr) {
        fillCanvasColumn(canvasColumn(canvas, x));
        return;
    }
    if (left == nullptr || right == nullptr) {
        rasterColumn(canvas, x, left == nullptr ? displayIndexR : displayIndexL, maxima);
        return;
    }
    const CanvasColumn out = canvasColumn(canvas, x);
    const QRgb *colors = maxima.projection().colors.data();
    QRgb *destination = out.destination;
    const qsizetype rowStride = out.rowStride;
    if (t == 0.5) {
        // Halfway, as every other pixel is at a scale of 2: the rounded
        // mean, the same as below.
        for (int y = 0; y < out.height; ++y) {
            const int rawBlended = (left[y] + right[y] + 1) >> 1;
            destination[static_cast<qsizetype>(y) * rowStride] = colors[rawBlended];
        }
        return;
    }
    const double oneMinusT = 1.0 - t;
    for (int y = 0; y < out.height; ++y) {
        const int rawBlended = roundNonNegative(
            static_cast<double>(left[y]) * oneMinusT
            + static_cast<double>(right[y]) * t);
        destination[static_cast<qsizetype>(y) * rowStride] = colors[rawBlended];
    }
}

// Where the pixel that starts `pixelStart` pixels after display column
// `column` starts and ends, in columns after it: the column it starts in,
// how far into it, and the column it ends in. A pixel of the one grid from
// column 0 (SpectrogramItem::gridSubpixelOffset) is reckoned from its place
// on the grid, and a hair short of a column's start is on it: reckoned from
// each view's left, rounded otherwise, a pixel took another column, or
// blended two otherwise, in one view than in the next (#863).
struct PixelColumns {
    qint64 first{0};
    double into{0.0};
    qint64 last{0};
};

PixelColumns pixelColumns(double pixelStart, qint64 column, double canvasZoom) {
    constexpr double kOnColumn = 1e-6;
    const double columnsPerPixel = 1.0 / canvasZoom;
    const double gridPixel = static_cast<double>(column) * canvasZoom + pixelStart;
    const double wholePixel = std::round(gridPixel);
    const bool onGrid = std::abs(gridPixel - wholePixel) < 1e-6;
    const double rangeStart = onGrid
        ? wholePixel * columnsPerPixel
        : pixelStart * columnsPerPixel;
    const double rangeEnd = onGrid
        ? (wholePixel + 1.0) * columnsPerPixel
        : (pixelStart + 1.0) * columnsPerPixel;
    const double first = std::floor(rangeStart + kOnColumn);
    const qint64 origin = onGrid ? column : 0;
    return {static_cast<qint64>(first) - origin, std::max(0.0, rangeStart - first),
        static_cast<qint64>(std::ceil(rangeEnd - 1.0 - kOnColumn)) - origin};
}

// The canvas pixel that starts `pixelStart` pixels after display column
// displayLeft, drawn into canvas column canvasX. A canvas that has scrolled
// by part of a pixel has pixels that start between whole pixels.
template <typename Source>
void rasterPixel(
    QImage &canvas,
    int canvasX,
    double pixelStart,
    qint64 displayLeft,
    qint64 displayRight,
    double canvasZoom,
    SpectrogramRowMaxima<Source> &maxima) {
    if (canvasZoom <= 0.0 || displayRight < displayLeft) {
        return;
    }
    const PixelColumns columns = pixelColumns(pixelStart, displayLeft, canvasZoom);
    const qint64 colFirst = std::min(displayLeft + columns.first, displayRight);
    const qint64 colLast = std::min(displayLeft + columns.last, displayRight);

    const bool interpolate = canvasZoom > 1.001;
    if (colFirst < colLast && !interpolate) {
        rasterPeakHold(canvas, canvasX, colFirst, colLast, maxima);
    } else if (interpolate) {
        const double t = columns.into;
        if (t > 0.001) {
            const qint64 colR = std::min(colFirst + 1, displayRight);
            if (colR != colFirst) {
                rasterInterpolated(canvas, canvasX, colFirst, colR, t, maxima);
                return;
            }
        }
        rasterColumn(canvas, canvasX, colFirst, maxima);
    } else {
        rasterColumn(canvas, canvasX, colFirst, maxima);
    }
}

// The first and last display columns rasterPixel draws a pixel from, as
// rasterPixel works them out.
std::pair<qint64, qint64> rasterPixelColumns(
    double pixelStart, qint64 displayLeft, qint64 displayRight, double canvasZoom) {
    const PixelColumns columns = pixelColumns(pixelStart, displayLeft, canvasZoom);
    const qint64 colFirst = std::min(displayLeft + columns.first, displayRight);
    if (canvasZoom > 1.001) {
        return {colFirst, columns.into > 0.001 ? std::min(colFirst + 1, displayRight) : colFirst};
    }
    return {colFirst,
        std::max(colFirst, std::min(displayLeft + columns.last, displayRight))};
}

// The zoom a canvas's pixels are placed at: a pixel to a column within a
// thousandth, as the canvas moves on (advancePrecomputedCanvasLocked).
double canvasGridZoom(double canvasZoom) {
    return std::abs(canvasZoom - 1.0) <= 0.001 ? 1.0 : canvasZoom;
}

// The canvas pixel that column `column` starts in, of one grid of pixels
// from display column 0 for every canvas at a zoom.
double canvasGridPixel(qint64 column, double canvasZoom) {
    return std::floor(static_cast<double>(column) * canvasGridZoom(canvasZoom) + 1e-9);
}

// How many pixels a full rasterization of display columns
// [displayLeft, displayRight] fills, `scale` of them to a logical pixel, its
// first column `subpixelOffset` into its first pixel.
int rasterDrawPixels(int width, qint64 displayLeft, qint64 displayRight, double canvasZoom,
    double scale, double subpixelOffset) {
    if (width <= 0 || displayRight < displayLeft || canvasZoom <= 0.0) {
        return 0;
    }
    const qint64 sourceColumns = displayRight - displayLeft + 1;
    int drawPixels = std::min(width,
        static_cast<int>(std::ceil(
            static_cast<double>(sourceColumns) * canvasZoom + subpixelOffset - 1e-9)));
    // At max zoom-out, hop rounding can produce a few fewer columns
    // than the canvas width.  Pad to width when the display covers
    // nearly all the content — the colFirst clamping in the loop
    // repeats the last column for the extra pixels.
    if (drawPixels < width
        && displayLeft == 0
        && static_cast<double>(sourceColumns + 5) * scale >= static_cast<double>(width)) {
        drawPixels = width;
    }
    return drawPixels;
}

// The last display column a rasterization of `drawPixels` pixels shows,
// its first column `subpixelOffset` into its first pixel.
qint64 rasterDisplayRight(
    qint64 displayLeft, int drawPixels, double canvasZoom, double subpixelOffset) {
    return drawPixels > 0
        ? (displayLeft + static_cast<qint64>(std::floor(
               (static_cast<double>(drawPixels) - subpixelOffset) / canvasZoom + 1e-9)) - 1)
        : (displayLeft - 1);
}

// Where a view the user moved goes, `leftColumns` its left in columns: on
// whole canvas pixels of the grid (SpectrogramItem::gridSubpixelOffset), so
// that its canvas is on whole device pixels however it got there, from its
// first column on screen. drawX is where that column starts, at 0 or left
// of it. Held at an end of the track, at 0 or `lastLeft`, it starts at the
// whole column nearest its left, as centeredDisplayRange holds it there.
struct DetachedPlacement {
    qint64 left{0};
    double drawX{0.0};
    bool held{false};
};

DetachedPlacement detachedPlacement(double leftColumns, double canvasZoom, qint64 lastLeft) {
    const double zoom = canvasGridZoom(canvasZoom);
    if (zoom <= 0.0 || !std::isfinite(leftColumns)) {
        return {};
    }
    // Within a hair, as an anchor taken there and back reckons it.
    constexpr double kAtEnd = 1e-6;
    if (leftColumns <= kAtEnd || leftColumns >= static_cast<double>(lastLeft) - kAtEnd) {
        return {std::llround(leftColumns), 0.0, true};
    }
    const double firstPixel = std::round(leftColumns * zoom);
    DetachedPlacement placement;
    placement.left = static_cast<qint64>(std::floor(firstPixel / zoom + 1e-9));
    placement.drawX = static_cast<double>(placement.left) * zoom - firstPixel;
    if (placement.drawX > -1e-9) {
        placement.drawX = 0.0;
    }
    return placement;
}

// Device pixels for `logical` pixels at `scale`, whole ones only: a canvas
// one texel to a device pixel needs no resampling, which would shimmer as it
// scrolls at fractional scales.
int devicePixels(double logical, double scale) {
    return std::max(1, static_cast<int>(std::floor(logical * scale + 1e-6)));
}

// A line one logical pixel thick, in whole device pixels.
int deviceLineWidth(double scale) {
    return std::max(1, static_cast<int>(std::lround(scale)));
}

QFont fpsCounterFont() {
    QFont font;
    font.setPixelSize(10);
    return font;
}

QString fpsCounterText(int fps) {
    static const QString format = i18nc("@item:intext frames per second", "%1 fps");
    return format.arg(fps);
}

// The scale's text: the small text of the design, 12 px at the default
// 10 pt font (UiPalette.smallPointSize), `textScale` times that (see
// SpectrogramItem::textScale).
QFont scaleLabelFont(double textScale) {
    QFont font = QGuiApplication::font();
    const double points = font.pointSizeF() > 0.0 ? font.pointSizeF() : font.pixelSize() * 0.75;
    font.setPointSizeF(points * 0.9 * textScale);
    return font;
}

// A scale label's outline, around its text on every side.
constexpr int kScaleLabelOutline = 1;

// A scale label's shade: plotOutline at 55 % under its outline, reaching
// 2 px past it and softening over the last. Over hot data, where the 1 px
// outline alone left the numerals busy, each label gets a dark surround of
// its own; on the plot's floor it is all but the floor, so the scale stays
// outlined text there, never a plate or a ruler. Not part of the label's
// layout: it spills past its rect.
constexpr int kScaleLabelShade = 2;
constexpr int kScaleLabelShadeAlpha = 140;

// The device pixels a label's image reaches past its rect on each side:
// a scale label's shade's; none for the rest.
int overlayImageMargin(const SpectrogramOverlayImage &image, double scale) {
    return image.kind == SpectrogramOverlayImage::ScaleLabel ? devicePixels(kScaleLabelShade, scale) : 0;
}

// `ink` over its shade, which reaches `reach` device pixels past its
// opaque pixels, its last pixel soft.
QImage shadedScaleLabel(const QImage &ink, int reach) {
    const int width = ink.width();
    const int height = ink.height();
    // The offsets within reach, with how much each covers.
    struct Offset {
        int dx;
        int dy;
        double coverage;
    };
    std::vector<Offset> disk;
    for (int dy = -reach; dy <= reach; ++dy) {
        for (int dx = -reach; dx <= reach; ++dx) {
            const double coverage = std::clamp(reach + 0.5 - std::hypot(dx, dy), 0.0, 1.0);
            if (coverage > 0.0) disk.push_back({dx, dy, coverage});
        }
    }
    std::vector<double> cover(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0.0);
    for (int y = 0; y < height; ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(ink.constScanLine(y));
        for (int x = 0; x < width; ++x) {
            if (qAlpha(row[x]) < 128) continue;
            for (const Offset &offset : disk) {
                const int sx = x + offset.dx;
                const int sy = y + offset.dy;
                if (sx < 0 || sy < 0 || sx >= width || sy >= height) continue;
                double &at = cover[static_cast<std::size_t>(sy) * static_cast<std::size_t>(width)
                    + static_cast<std::size_t>(sx)];
                at = std::max(at, offset.coverage);
            }
        }
    }
    QImage shaded(ink.size(), QImage::Format_ARGB32_Premultiplied);
    shaded.setDevicePixelRatio(ink.devicePixelRatio());
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<QRgb *>(shaded.scanLine(y));
        for (int x = 0; x < width; ++x) {
            const double at = cover[static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
                + static_cast<std::size_t>(x)];
            // Black, premultiplied as it is.
            row[x] = qRgba(0, 0, 0, static_cast<int>(std::lround(at * kScaleLabelShadeAlpha)));
        }
    }
    QPainter painter(&shaded);
    painter.drawImage(QPointF(0.0, 0.0), ink);
    painter.end();
    return shaded;
}

// The logical pixels between a rest line and its scale label's outline.
constexpr double kRestLineLabelGap = 6.0;

// A frequency label's tick, in logical pixels: 4 px long, on the label's
// outer side.
constexpr double kFrequencyScaleTickLength = 4.0;

// The logical pixels from the scale's edge to a frequency label's end: its
// tick, at the edge, and 4 px between the tick and the label.
constexpr int kFrequencyScaleLabelGap = 8;

// Beside the level meter, each frequency label's mark, in logical pixels:
// a bracket on the label's outer side, a 1 px stroke across its row and a
// notch along the row from the stroke toward the label ("15 kHz -|"). The
// stroke is kFrequencyScaleMarkClearance clear of the meter's seam, and the
// label kFrequencyScaleMarkLabelGap before the notch. A tick along the row
// at the edge read with the meter's dB ticks as one ladder (H29), and
// without a mark the labels had no row of their own; a stroke across the
// row is of a shape the meter's ticks are not, and stays clear of them.
constexpr int kFrequencyScaleMarkClearance = 8;
constexpr int kFrequencyScaleMarkReach = 3;
constexpr int kFrequencyScaleMarkNotch = 3;
constexpr int kFrequencyScaleMarkLabelGap = 4;

// The logical size of a scale label of `text` at `textScale`, with its
// outline.
QSize scaleLabelSize(const QString &text, double textScale) {
    const QFontMetrics metrics(scaleLabelFont(textScale));
    return {metrics.horizontalAdvance(text) + 2 * kScaleLabelOutline,
            metrics.height() + 2 * kScaleLabelOutline};
}

// A tick of the frequency scale: its device row, from the top, and its
// label, in logical pixels.
struct FrequencyScaleTick {
    int pixelY{0};
    QString label;
    QRectF labelRect;
};

// The frequency scale's ticks in a lane `width` x `height` device pixels,
// `scale` to a logical one, whose rows show `rowBins` (frequencyRowBins):
// round numbers of kilohertz, one to a label, each label `labelGap` from
// the lane's right edge and centred on its tick, in text at `textScale`,
// at least `labelSpacing` logical pixels apart, every `interval` Hz (0: the
// round step that keeps them that far apart). Labels closer to the lane's
// top than `topClearance` logical pixels are left out, ticks and all.
QVector<FrequencyScaleTick> frequencyScaleTicks(
    const std::vector<int> &rowBins, int bins, double binHz,
    int width, int height, double scale, int topClearance, int labelGap, double textScale,
    int labelSpacing = 12, double interval = 0.0) {
    QVector<FrequencyScaleTick> ticks;
    if (width <= 0 || height <= 0 || bins <= 1 || binHz <= 0.0
        || static_cast<int>(rowBins.size()) != height) {
        return ticks;
    }
    const int logicalWidth = std::max(1, static_cast<int>(std::floor(width / scale + 1e-6)));
    const int logicalHeight = std::max(1, static_cast<int>(std::floor(height / scale + 1e-6)));
    // A label's height and 12 px: 5 kHz apart in a lane of about 125 px.
    const int minPixelSpacing = scaleLabelSize(QStringLiteral("0"), textScale).height() + labelSpacing;

    // Nyquist, or with the frequency cap, the cap.
    const double topHz = static_cast<double>(bins - 1) * binHz;

    // Round numbers of kilohertz go 1, 5, 10: a taller lane keeps 5 kHz
    // steps rather than crowding its edge with 2 kHz ones.
    static constexpr double kFreqCandidates[] = {
        50, 100, 200, 500, 1000, 5000, 10000, 20000
    };
    const double hzPerPixel = topHz / static_cast<double>(logicalHeight);
    const double freqInterval = interval > 0.0 ? interval : selectGridInterval(
        kFreqCandidates,
        static_cast<int>(std::size(kFreqCandidates)),
        hzPerPixel,
        minPixelSpacing);

    int prevPixelY = -1;
    for (double freq = freqInterval; freq < topHz; freq += freqInterval) {
        const int pixelY = frequencyRowFromTop(rowBins, bins, binHz, freq);
        if (pixelY < 0 || pixelY >= height) {
            continue;
        }
        if (prevPixelY >= 0
            && std::abs(pixelY - prevPixelY) < minPixelSpacing * scale) {
            continue;
        }
        const QString label = formatFrequencyLabel(freq);
        const QSize size = scaleLabelSize(label, textScale);
        const int labelY = static_cast<int>(std::round(pixelY / scale)) - size.height() / 2;
        if (labelY < topClearance || labelY + size.height() > logicalHeight) {
            continue;
        }
        prevPixelY = pixelY;
        ticks.push_back({pixelY, label,
            QRectF(logicalWidth - labelGap - size.width(), labelY, size.width(), size.height())});
    }
    return ticks;
}

// All `font` draws by: QFont::toString, with its OpenType features and
// variable axes, which it leaves out before Qt 6.11. In tag order, so that
// equal fonts are described alike.
QString fontDescription(const QFont &font) {
    QString description = font.toString();
    const auto appendTags = [&description](QList<QFont::Tag> tags, const auto &value) {
        std::sort(tags.begin(), tags.end(),
                  [](QFont::Tag a, QFont::Tag b) { return a.value() < b.value(); });
        description += QLatin1Char('|');
        for (const QFont::Tag tag : tags) {
            description += QStringLiteral("%1=%2,").arg(tag.toString()).arg(value(tag), 0, 'g', 17);
        }
    };
    appendTags(font.featureTags(), [&font](QFont::Tag tag) { return double(font.featureValue(tag)); });
    appendTags(font.variableAxisTags(), [&font](QFont::Tag tag) { return double(font.variableAxisValue(tag)); });
    return description;
}

// The fonts the text of the overlay images is drawn in, at `textScale`,
// described by fontDescription: a readout's plate's, and a scale label's.
// Both follow the application's font, which can change while the app runs.
struct OverlayTextFonts {
    QString readout;
    QString scaleLabel;
};

OverlayTextFonts overlayTextFonts(double textScale) {
    return {fontDescription(CrosshairReadout::font(textScale)), fontDescription(scaleLabelFont(textScale))};
}

// The name of an overlay image's texture, of all it is drawn from: a
// readout's plate, and a dashed line's colour, is in `plate`, and its text,
// and a scale label's, in `fonts` at the image's size. An image of the same text in another font,
// or at another size, is another texture (#747).
QString overlayImageKey(
    const SpectrogramOverlayImage &image, double scale, const CrosshairReadout::Colors &plate,
    const QColor &floor, const OverlayTextFonts &fonts) {
    QString colors;
    if (image.kind == SpectrogramOverlayImage::DashedColumn
        || image.kind == SpectrogramOverlayImage::DashedRow) {
        colors = QStringLiteral("%1|%2|").arg(floor.rgba(), 0, 16).arg(plate.line.rgba(), 0, 16);
    } else {
        colors = QStringLiteral("%1|%2|%3|")
            .arg(image.kind == SpectrogramOverlayImage::ReadoutPlate ? fonts.readout : fonts.scaleLabel)
            .arg(image.rect.width(), 0, 'g', 17)
            .arg(image.rect.height(), 0, 'g', 17);
    }
    if (image.kind == SpectrogramOverlayImage::ReadoutPlate) {
        colors += QStringLiteral("%1|%2|%3|")
            .arg(plate.fill.rgba(), 0, 16)
            .arg(plate.text.rgba(), 0, 16)
            .arg(plate.edge.rgba(), 0, 16);
    }
    return QStringLiteral("%1|%2|%3|%4%5")
        .arg(static_cast<int>(image.kind))
        .arg(scale, 0, 'g', 17)
        .arg(image.length)
        .arg(colors, image.text);
}

// The device pixels of an overlay image at `scale`.
QSize overlayImagePixels(const SpectrogramOverlayImage &image, double scale) {
    const int lineWidth = deviceLineWidth(scale);
    const int length = std::max(1, image.length);
    switch (image.kind) {
    case SpectrogramOverlayImage::DashedColumn:
        return {lineWidth, length};
    case SpectrogramOverlayImage::DashedRow:
        return {length, lineWidth};
    default:
        return {
            std::max(1, static_cast<int>(std::ceil(image.rect.width() * scale - 1e-6)))
                + 2 * overlayImageMargin(image, scale),
            std::max(1, static_cast<int>(std::ceil(image.rect.height() * scale - 1e-6)))
                + 2 * overlayImageMargin(image, scale)};
    }
}

// An overlay image at `scale` device pixels to a logical one; a readout's
// plate is in `plate`, and its text, and a scale label's, at `textScale`.
QImage renderOverlayImage(
    const SpectrogramOverlayImage &image, double scale, const CrosshairReadout::Colors &plate,
    const QColor &floor, double textScale) {
    const bool dashedColumn = image.kind == SpectrogramOverlayImage::DashedColumn;
    if (dashedColumn || image.kind == SpectrogramOverlayImage::DashedRow) {
        const int lineWidth = deviceLineWidth(scale);
        const int length = std::max(1, image.length);
        QImage line(overlayImagePixels(image, scale), QImage::Format_ARGB32_Premultiplied);
        line.fill(Qt::transparent);
        QPainter painter(&line);
        painter.setRenderHint(QPainter::Antialiasing, false);
        QPen dashPen(plate.line);
        dashPen.setWidth(lineWidth);
        dashPen.setCapStyle(Qt::FlatCap);
        QPen gapPen = dashPen;
        gapPen.setColor(CrosshairReadout::dashGapColor(floor, kCrosshairGapOpacity));
        CrosshairReadout::setDashes(dashPen, false, scale / lineWidth);
        CrosshairReadout::setDashes(gapPen, true, scale / lineWidth);
        // A one-pixel pen draws the pixels at its coordinates, a wider one
        // the pixels around them.
        const double offset = lineWidth > 1 ? lineWidth * 0.5 : 0.0;
        const QLineF along = dashedColumn
            ? QLineF(offset, 0.0, offset, length)
            : QLineF(0.0, offset, length, offset);
        // Each pixel is a dash's or a gap's: where antialiasing is off, one
        // both reach is the dash's.
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        for (const QPen &pen : {gapPen, dashPen}) {
            painter.setPen(pen);
            painter.drawLine(along);
        }
        return line;
    }
    if (image.kind == SpectrogramOverlayImage::ReadoutPlate) {
        QImage readout(overlayImagePixels(image, scale), QImage::Format_ARGB32_Premultiplied);
        readout.setDevicePixelRatio(scale);
        readout.fill(Qt::transparent);
        QPainter painter(&readout);
        CrosshairReadout::drawPlate(
            painter, QRect(QPoint(0, 0), image.rect.size().toSize()), image.text,
            CrosshairReadout::font(textScale), plate);
        painter.end();
        return readout;
    }
    // A scale label: its text in a 1 px outline, at device resolution, as
    // Text.Outline draws it, over its shade past its rect.
    const int margin = overlayImageMargin(image, scale);
    QImage label(overlayImagePixels(image, scale), QImage::Format_ARGB32_Premultiplied);
    label.setDevicePixelRatio(scale);
    label.fill(Qt::transparent);
    QPainter painter(&label);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    const QFont font = scaleLabelFont(textScale);
    painter.setFont(font);
    const QPointF origin(kScaleLabelOutline + margin / scale,
                         kScaleLabelOutline + margin / scale + QFontMetrics(font).ascent());
    painter.setPen(kScaleOutlineColor);
    for (int dx = -kScaleLabelOutline; dx <= kScaleLabelOutline; ++dx) {
        for (int dy = -kScaleLabelOutline; dy <= kScaleLabelOutline; ++dy) {
            if (dx != 0 || dy != 0) painter.drawText(origin + QPointF(dx, dy), image.text);
        }
    }
    painter.setPen(image.kind == SpectrogramOverlayImage::RestScaleLabel
        ? kRestScaleTextColor : kScaleTextColor);
    painter.drawText(origin, image.text);
    painter.end();
    return margin > 0 ? shadedScaleLabel(label, margin) : label;
}

// The crosshair's readout of a level: "−62 dB", "−∞ dB" for silence, or
// "— dB" for NaN, a level not known. A level under `floorDb`, the colour
// map's floor, which draws it as the floor, is "< −132 dB": a number under
// what the plot can show read as a measurement ("−145 dB", H26).
QString crosshairDecibels(double db, double floorDb = -std::numeric_limits<double>::infinity()) {
    static const QString format = i18nc("@info level in decibels; %1 is a number", "%1 dB");
    const auto number = [](long rounded) {
        return rounded < 0 ? QStringLiteral("\u2212%1").arg(-rounded) : QString::number(rounded);
    };
    if (std::isnan(db)) return format.arg(QStringLiteral("\u2014"));
    if (!std::isfinite(db)) return format.arg(QStringLiteral("\u2212\u221e"));
    if (db < floorDb) {
        static const QString under = i18nc(
            "@info level in decibels under the lowest the plot shows; %1 is a number such as \u2212132",
            "< %1 dB");
        return under.arg(number(std::lround(floorDb)));
    }
    return format.arg(number(std::lround(db)));
}

// The crosshair's readout of a frequency: "4.4 kHz", or "440 Hz".
QString crosshairFrequency(double hz) {
    if (hz >= 1000.0) return kilohertzFormat().arg(hz / 1000.0, 0, 'f', 1);
    return hertzFormat().arg(qRound(hz));
}

} // namespace

double SpectrogramItem::gridSubpixelOffset(qint64 displayLeft, double canvasZoom) {
    if (canvasZoom <= 0.0) {
        return 0.0;
    }
    const double offset = static_cast<double>(displayLeft) * canvasGridZoom(canvasZoom)
        - canvasGridPixel(displayLeft, canvasZoom);
    return offset < 1e-9 ? 0.0 : std::min(offset, 0.999999);
}

// Shared across all SpectrogramItem instances so the ring-cap floor
// survives instance tear-downs (channel-count changes destroy and
// recreate the widgets).  Matches the singleton tracker on the Rust
// side in AnalysisRuntimeState.
SpectrogramItem::CenteredDisplayRange SpectrogramItem::centeredDisplayRange(
    qint64 nowCol,
    int visibleWindowCols,
    qint64 maxColCount,
    qint64 estimateCount,
    double columnsPerSecond) {
    CenteredDisplayRange range;
    const qint64 windowCols = static_cast<qint64>(visibleWindowCols);
    const qint64 halfWindowCols = windowCols / 2;
    // Use the estimate for the range so it stays stable while the data
    // fills (no race-in, no sliding).
    const qint64 estTotalCols = std::max(maxColCount, estimateCount);
    // When the visible window covers most of the track, lock the display
    // to the full extent.  The 90% threshold accounts for decimation
    // rounding that can leave a few extra columns beyond the widget width
    // at max zoom-out.  Without the lock, centering on the playhead causes
    // the spectrogram to shift on seek and jitter during playback.
    if (estTotalCols <= 0 || windowCols * 100 / estTotalCols >= kCenteredWholeTrackPercent) {
        range.left = 0;
        range.right = estTotalCols - 1;
    } else {
        range.left = std::max<qint64>(0, nowCol - halfWindowCols);
        range.right = std::min(estTotalCols - 1, range.left + windowCols - 1);
        range.left = std::max<qint64>(0, range.right - windowCols + 1);
    }

    // The file-metadata estimate can overshoot the actual audible/decoded
    // extent by seconds (e.g. trailing silence counted by container
    // duration but trimmed during playback).  A fixed 128-column tolerance
    // fails at high zoom where 128 cols is ~0.2 s and the gap is typically
    // ~1 s. Use maxCol as the hard right edge only when the decoded tail is
    // plausibly at EOF. During rapid far seeks the decoded tail can lag far
    // behind the optimistic playhead; clamping in that state makes the
    // viewport race forward as decode catches up and can map right-edge
    // clicks backward. The EOF clamp still drives playhead detachment and
    // keeps the time axis bounded by audible content.
    range.decodedTailLooksFinal =
        centeredDecodedTailLooksFinal(maxColCount, estimateCount, columnsPerSecond);
    if (range.decodedTailLooksFinal && maxColCount - 1 < nowCol + halfWindowCols) {
        range.right = std::min(range.right, maxColCount - 1);
        range.left = std::max<qint64>(0, range.right - windowCols + 1);
    }
    return range;
}

SpectrogramItem::CenteredColumns SpectrogramItem::centeredColumnsLocked() const {
    CenteredColumns columns;
    const qint64 decoded = m_precomputedMaxColumnIndex >= 0
        ? static_cast<qint64>(m_precomputedMaxColumnIndex) + 1
        : static_cast<qint64>(0);
    if (m_precomputedEndColumn > 0) {
        // Where the decoder's views end (src/analysis/session.rs): the
        // view and the decode agree on it before the session reaches it.
        columns.endKnown = true;
        columns.end = m_precomputedEndColumn;
        columns.maxColCount = decoded >= columns.end ? decoded : 0;
    } else {
        columns.end = m_precomputedTotalColumnsEstimate;
        columns.maxColCount = decoded;
    }
    return columns;
}

SpectrogramItem::CenteredView SpectrogramItem::centeredViewLocked(
    double positionSeconds,
    int canvasWidth,
    int canvasHeight,
    double canvasZoom,
    double columnsPerSecond,
    qint64 frameNs) const {
    const double columnF = std::max(0.0, positionSeconds) * columnsPerSecond;
    const double columnPhase = std::clamp(columnF - std::floor(columnF), 0.0, 0.999);
    // Use maxColumnIndex (actual decoded extent) only as a right-edge clamp
    // at EOF: this makes the playhead detach from center at track end
    // without affecting the display during fill.
    const CenteredColumns columns = centeredColumnsLocked();
    const qint64 maxColCount = columns.maxColCount;
    const qint64 estimateCount = std::max<qint64>(columns.end, 1);
    // Around the playhead, where the user moved it, or gliding back.
    SpectrogramViewFollow::Snapshot follow = followSnapshotLocked();
    if (m_clockState.scrubbing) {
        const double span = canvasWidth / (canvasZoom * columnsPerSecond);
        follow = {};
        follow.state.mode = ViewFollow::Mode::Detached;
        follow.anchorFraction = 0.0;
        follow.anchorSeconds = m_scrubEdge.start(
            m_drawnRange.first + m_gaplessPositionOffset, span, positionSeconds,
            frameNs >= 0 ? frameNs : monotonicNs(m_now()));
    }
    const ViewFollow::Mode followMode =
        SpectrogramViewFollow::stateAt(follow, positionSeconds).mode;
    const CenteredDisplayRange range = followedDisplayRange(follow, positionSeconds,
        canvasWidth, maxColCount, estimateCount, columnsPerSecond, canvasZoom);
    CenteredView view;
    view.left = range.left;
    view.right = range.right;
    view.decodedTailLooksFinal = range.decodedTailLooksFinal;

    // Jitter prevention: only apply when zoom hasn't changed, against the
    // canvas being rasterized if there is one.
    qint64 referenceLeft = m_precomputedCanvasDisplayLeft;
    qint64 referenceRight = m_precomputedCanvasDisplayRight;
    double referenceZoom = m_precomputedCanvasZoomLevel;
    bool referenceComparable = !m_precomputedCanvasRolling
        && m_canvas.width() == canvasWidth
        && m_canvas.height() == canvasHeight;
    if (m_rasterPending) {
        referenceLeft = m_rasterTarget.displayLeft;
        referenceZoom = m_rasterTarget.effectiveZoom;
        referenceRight = rasterDisplayRight(
            referenceLeft,
            rasterDrawPixels(m_rasterTarget.width, referenceLeft,
                m_rasterTarget.displayRight, referenceZoom, m_rasterTarget.scale,
                m_rasterTarget.subpixelOffset),
            referenceZoom, m_rasterTarget.subpixelOffset);
        referenceComparable = !m_rasterTarget.rollingMode
            && m_rasterTarget.width == canvasWidth
            && m_rasterTarget.height == canvasHeight;
    }
    // A step back of a column or two is the playhead's position wobbling,
    // which the view does not follow; further back is a seek.  A view
    // ending at a known end does not follow the playhead, though: one that
    // starts left of the reference there had its end corrected, such as by
    // the session's last chunk, and moves with it however little, or the
    // columns past the new end would show blank.
    const bool isSeekJump =
        referenceRight >= referenceLeft
        && view.left < referenceLeft - 2;
    const bool isEndCorrection = columns.endKnown
        && range.right >= columns.end - 1
        && range.left < referenceLeft;
    // A view the user moved, or one gliding back, goes where it is put:
    // it does not wobble with the playhead.
    if (followMode == ViewFollow::Mode::Playhead
        && !isSeekJump
        && !isEndCorrection
        && referenceComparable
        && referenceRight >= referenceLeft
        && std::abs(canvasZoom - referenceZoom) < 0.001) {
        view.left = std::max(view.left, referenceLeft);
        view.right = std::max(view.right, referenceRight);
    }

    // A view the user moved stays still while the playhead crosses it.
    view.scrolls = !ViewFollow::stationary(followMode)
        && centeredRangeScrolls(
            view.left, view.right, maxColCount, estimateCount, view.decodedTailLooksFinal);
    if (view.scrolls) {
        view.drawX = -columnPhase * canvasZoom;
        view.canvasOffset = gridSubpixelOffset(view.left, canvasZoom);
        return view;
    }
    // One the user moved is on the whole pixels of the canvases' grid that
    // its anchor puts it on, its canvas from the first of them, so that the
    // canvas moves with it by whole device pixels and covers it to its
    // right edge. Drawn from its first column, a canvas that a pan had
    // moved by part of a pixel was drawn between device pixels. Held at an
    // end of the track, it stays still from its first column.
    if (range.placed) {
        view.drawX = range.drawX;
        view.canvasOffset = range.drawX;
        // Its last pixel can start in the column after its window's, and
        // blend it with the next.
        const qint64 end = centeredLastLeft(maxColCount, estimateCount, columnsPerSecond, 0);
        view.right = std::max(view.right, std::min(view.right + 2, end - 1));
    }
    return view;
}

SpectrogramItem::CenteredDisplayRange SpectrogramItem::followedDisplayRange(
    const SpectrogramViewFollow::Snapshot &follow,
    double positionSeconds,
    int canvasWidth,
    qint64 maxColCount,
    qint64 estimateCount,
    double columnsPerSecond,
    double canvasZoom) {
    const qint64 nowCol = static_cast<qint64>(
        std::floor(std::max(0.0, positionSeconds) * columnsPerSecond));
    const double span = static_cast<double>(canvasWidth) / canvasZoom;
    const int visibleWindowCols = static_cast<int>(std::ceil(span));
    const auto window = static_cast<double>(visibleWindowCols);
    // The column the view is centred on, as centeredDisplayRange takes it.
    qint64 centre = nowCol;
    DetachedPlacement placement;
    const ViewFollow::State state = SpectrogramViewFollow::stateAt(follow, positionSeconds);
    switch (state.mode) {
    case ViewFollow::Mode::Parked:
    case ViewFollow::Mode::Detached: {
        // Scrub release measured the fraction on the drawn pixels,
        // including a partial column. Panning uses the whole column count.
        const double anchorWidth = state.mode == ViewFollow::Mode::Parked ? span : window;
        placement = detachedPlacement(
            follow.anchorSeconds * columnsPerSecond - follow.anchorFraction * anchorWidth,
            canvasZoom,
            centeredLastLeft(maxColCount, estimateCount, columnsPerSecond, visibleWindowCols));
        centre = placement.left + static_cast<qint64>(visibleWindowCols / 2);
        break;
    }
    case ViewFollow::Mode::Gliding:
        // Whole columns from following, so that the glide ends on the view
        // that follows, with the playhead easing from where the glide began
        // to the middle.
        centre = nowCol - std::llround(
            (ViewFollow::glidePlayheadFraction(positionSeconds, state) - 0.5) * window);
        break;
    case ViewFollow::Mode::Playhead:
        break;
    }
    CenteredDisplayRange range = centeredDisplayRange(
        centre, visibleWindowCols, maxColCount, estimateCount, columnsPerSecond);
    if (ViewFollow::stationary(state.mode) && !placement.held
        && range.left == placement.left) {
        range.placed = true;
        range.drawX = placement.drawX;
    }
    return range;
}

SpectrogramViewFollow::Snapshot SpectrogramItem::followSnapshotLocked() const {
    // A rolling view follows playback.
    const SpectrogramViewFollow *follow = m_viewFollow.data();
    return follow != nullptr && m_displayMode == 1 ? follow->snapshot()
                                                   : SpectrogramViewFollow::Snapshot{};
}

ViewFollow::State SpectrogramItem::followStateLocked(double positionSeconds) const {
    return SpectrogramViewFollow::stateAt(followSnapshotLocked(), positionSeconds);
}

SpectrogramItem::RequestedView SpectrogramItem::requestedViewLocked(
    double positionSeconds) const {
    RequestedView view;
    if (m_precomputedSampleRateHz <= 0 || m_precomputedHopSize <= 0) {
        return view;
    }
    const double columnsPerSecond = static_cast<double>(m_precomputedSampleRateHz)
        / static_cast<double>(m_precomputedHopSize);
    const int width = canvasWidthLocked();
    if (m_awaitingZoomData) {
        // The view the zoom asked for, which the preview shows.
        const ZoomTargetView target =
            centeredZoomTargetLocked(width, positionSeconds, columnsPerSecond);
        if (!target.valid) {
            return view;
        }
        view.left = target.range.left;
        view.drawX = target.range.drawX;
        view.lastLeft = target.lastLeft;
        view.windowColumns = target.windowColumns;
        view.columnsPerSecond = target.columnsPerSecond;
        view.canvasZoom = target.canvasZoom;
        view.estimateCount = target.estimateCount;
    } else {
        view.canvasZoom = std::max(0.001, canvasZoomLocked());
        const CenteredView shown = centeredViewLocked(positionSeconds, width,
            canvasHeightLocked(), view.canvasZoom, columnsPerSecond);
        view.left = shown.left;
        view.drawX = shown.scrolls ? 0.0 : shown.drawX;
        view.windowColumns = static_cast<qint64>(
            std::ceil(static_cast<double>(width) / view.canvasZoom));
        view.columnsPerSecond = columnsPerSecond;
        const CenteredColumns columns = centeredColumnsLocked();
        view.estimateCount = columns.end;
        view.lastLeft = centeredLastLeft(columns.maxColCount, std::max<qint64>(columns.end, 1),
            columnsPerSecond, view.windowColumns);
    }
    view.valid = view.estimateCount > 0 && view.windowColumns > 0
        && view.columnsPerSecond > 0.0 && view.canvasZoom > 0.0;
    return view;
}

SpectrogramItem::FollowGeometry SpectrogramItem::followGeometryLocked() const {
    FollowGeometry geometry;
    const RequestedView view =
        requestedViewLocked(std::max(0.0, currentRenderPositionSecondsLocked(m_now())));
    if (!view.valid) {
        return geometry;
    }
    geometry.spanSeconds = static_cast<double>(view.windowColumns) / view.columnsPerSecond;
    // A column's playhead is drawn at its left pixel, rounded, and not at
    // all from the canvas's width on: the columns that draw it are those
    // that start short of half a pixel from there.
    const auto canvasWidth = static_cast<double>(std::max(1, canvasWidthLocked()));
    geometry.edge = {static_cast<double>(view.windowColumns),
        std::ceil((canvasWidth - 0.5) / view.canvasZoom)};
    geometry.endSeconds = static_cast<double>(view.estimateCount) / view.columnsPerSecond;
    // As centeredDisplayRange locks it.
    geometry.wholeTrack =
        view.windowColumns * 100 / view.estimateCount >= kCenteredWholeTrackPercent;
    return geometry;
}

void SpectrogramItem::reportFollowGeometry() {
    SpectrogramViewFollow *follow = m_viewFollow.data();
    if (follow == nullptr) {
        return;
    }
    FollowGeometry geometry;
    double position = 0.0;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_displayMode != 1) {
            return;
        }
        geometry = followGeometryLocked();
        position = std::max(0.0, currentRenderPositionSecondsLocked(m_now()));
    }
    if (geometry.spanSeconds > 0.0) {
        follow->setGeometry(geometry.spanSeconds, geometry.edge, geometry.endSeconds,
            geometry.wholeTrack, position);
    }
    // A glide begun or ended as playback went on.
    follow->settle(position);
}

void SpectrogramItem::followChanged() {
    // A view brought back to the playhead, as by Follow Playhead, Reset
    // Zoom, a seek, a track change or a switch to rolling, ends autoscroll.
    if (m_autoscroll.active()) {
        const SpectrogramViewFollow *follow = m_viewFollow.data();
        if (follow == nullptr || !follow->autoscrolling()) {
            m_autoscroll.stop();
        }
    }
    cancelPlaybackFrame();
    requestPlaybackFrame();
}

void SpectrogramItem::viewFollowFollowingAgain(bool sameTrack) {
    // Where it showed, told once it shows the view that follows: at once,
    // or when a jump its canvas cannot follow has the new view's canvas
    // (nextFrameRangeLocked). Only in its own track.
    m_followedAgainFrom.reset();
    if (sameTrack) {
        QMutexLocker lock(&m_stateMutex);
        // Autoscroll still shows as running: it ends after this.
        const bool autoscrolled = m_viewFollow != nullptr && m_viewFollow->autoscrollingShown();
        m_followedAgainFrom = FollowedAgainFrom{
            m_visibleStartSeconds, m_visibleEndSeconds, m_clockState.trackToken, !autoscrolled};
    }
    publishVisibleRange();
}

void SpectrogramItem::updateShowsMovedView() {
    const bool shows = m_followedAgainFrom.has_value() && m_followedAgainFrom->moved;
    if (shows != m_showsMovedView) {
        m_showsMovedView = shows;
        emit showsMovedViewChanged();
    }
}

void SpectrogramItem::setViewFollow(SpectrogramViewFollow *value) {
    if (value == nullptr) {
        value = m_ownViewFollow;
    }
    if (m_viewFollow == value) {
        return;
    }
    // The view it autoscrolled, and the one it followed again from, are
    // another's now.
    m_autoscroll.stop();
    m_followedAgainFrom.reset();
    const bool wasDetached = detached();
    disconnect(m_viewFollowChangedConnection);
    disconnect(m_viewFollowDetachedConnection);
    disconnect(m_viewFollowFollowingAgainConnection);
    disconnect(m_viewFollowDestroyedConnection);
    {
        QMutexLocker lock(&m_stateMutex);
        m_viewFollow = value;
    }
    if (value != nullptr) {
        // Queued: a lane may tell it of a change while it holds its state.
        m_viewFollowChangedConnection = connect(
            value, &SpectrogramViewFollow::changed, this, &SpectrogramItem::followChanged,
            Qt::QueuedConnection);
        m_viewFollowDetachedConnection = connect(
            value, &SpectrogramViewFollow::detachedChanged, this, [this]() {
                // Moved again before it showed the view that followed, it
                // never followed again as far as anything shown.
                if (detached()) {
                    m_followedAgainFrom.reset();
                }
                emit detachedChanged();
                updateShowsMovedView();
            });
        // Direct: before detachedChanged, as the waveform tells them.
        m_viewFollowFollowingAgainConnection = connect(
            value, &SpectrogramViewFollow::followingAgain, this,
            &SpectrogramItem::viewFollowFollowingAgain);
        if (value != m_ownViewFollow) {
            // A shared one that goes leaves the lane its own.
            m_viewFollowDestroyedConnection = connect(
                value, &QObject::destroyed, this, [this]() { setViewFollow(nullptr); });
        }
        if (m_clock != nullptr) {
            value->clockChanged(m_clock->state(), monotonicNs(m_now()));
        }
    }
    emit viewFollowChanged();
    if (wasDetached != detached()) {
        emit detachedChanged();
    }
    updateShowsMovedView();
    update();
}

void SpectrogramItem::followPlayhead() {
    if (SpectrogramViewFollow *follow = m_viewFollow.data()) {
        follow->reattach();
    }
}


void SpectrogramCanvasDamage::reset(int width) {
    m_columns.assign(static_cast<size_t>(std::max(0, width)), 0);
    m_count = 0;
    m_all = true;
}

void SpectrogramCanvasDamage::markColumn(int x) {
    if (x < 0 || x >= width()) {
        return;
    }
    unsigned char &column = m_columns[static_cast<size_t>(x)];
    m_count += column == 0 ? 1 : 0;
    column = 1;
}

bool SpectrogramCanvasDamage::anyIn(int first, int end) const {
    if (m_count == 0) {
        return false;
    }
    const auto begin = m_columns.begin() + std::clamp(first, 0, width());
    const auto stop = m_columns.begin() + std::clamp(end, 0, width());
    return std::find(begin, stop, 1) != stop;
}

void SpectrogramCanvasDamage::clear() {
    std::fill(m_columns.begin(), m_columns.end(), 0);
    m_count = 0;
    m_all = false;
}

void SpectrogramRingStorage::clear() {
    m_blocks.clear();
    m_capacity = 0;
    m_bins = 0;
}

void SpectrogramRingStorage::allocate(int capacity, int bins) {
    m_blocks.clear();
    m_bins = std::max(0, bins);
    m_capacity = m_bins > 0 ? std::max(0, capacity) : 0;
    // Null blocks: their memory comes with their first write.
    m_blocks.resize(static_cast<size_t>(
        (m_capacity + kColumnsPerBlock - 1) / kColumnsPerBlock));
}

int SpectrogramRingStorage::blockColumns(size_t block) const {
    return std::min(kColumnsPerBlock,
        m_capacity - static_cast<int>(block) * kColumnsPerBlock);
}

qint64 SpectrogramRingStorage::byteSize() const {
    return static_cast<qint64>(m_capacity) * m_bins;
}

qint64 SpectrogramRingStorage::committedBytes() const {
    qint64 bytes = 0;
    for (const QByteArray &block : m_blocks) {
        bytes += block.size();
    }
    return bytes;
}

const quint8 *SpectrogramRingStorage::column(int slot) const {
    const size_t block = static_cast<size_t>(slot / kColumnsPerBlock);
    if (slot < 0 || block >= m_blocks.size()) {
        return nullptr;
    }
    const qsizetype offset = static_cast<qsizetype>(slot % kColumnsPerBlock) * m_bins;
    if (offset + m_bins > m_blocks[block].size()) {
        return nullptr;
    }
    return reinterpret_cast<const quint8 *>(m_blocks[block].constData()) + offset;
}

quint8 *SpectrogramRingStorage::writableColumn(int slot) {
    const size_t block = static_cast<size_t>(slot / kColumnsPerBlock);
    if (slot < 0 || block >= m_blocks.size()) {
        return nullptr;
    }
    QByteArray &bytes = m_blocks[block];
    if (bytes.isNull()) {
        bytes = QByteArray(static_cast<qsizetype>(blockColumns(block)) * m_bins, '\0');
    }
    const qsizetype offset = static_cast<qsizetype>(slot % kColumnsPerBlock) * m_bins;
    if (offset + m_bins > bytes.size()) {
        return nullptr;
    }
    // data() copies the block first while a rasterization still holds it.
    return reinterpret_cast<quint8 *>(bytes.data()) + offset;
}

SpectrogramItem::SpectrogramItem(QQuickItem *parent)
    : QQuickItem(parent)
    , m_rasterMailbox(std::make_shared<SpectrogramRasterMailbox>())
    , m_reserveMailbox(std::make_shared<SpectrogramRasterMailbox>()) {
    m_rasterMailbox->owner = this;
    m_reserveMailbox->owner = this;
    // Created on the UI thread, which outlives the render threads using it.
    spectrogramRasterPool();
    setFlag(ItemHasContents, true);
    setAcceptHoverEvents(true);
    setAcceptedMouseButtons(Qt::RightButton | Qt::MiddleButton);
    setClip(true);
    // The lane's columns going clear whether it has shown its whole view;
    // the GUI thread hears it then, rather than once the queued notice of
    // publishViewFilledLocked arrives.
    connect(this, &SpectrogramItem::precomputedReadyChanged, this, &SpectrogramItem::viewFilledChanged);
    connect(this, &SpectrogramItem::precomputedReadyChanged, this, [this] {
        if (!m_precomputedReady) {
            setColumnsShown(false);
        }
    });
    // A canvas drawn other than by a rasterization has shown them too.
    connect(this, &SpectrogramItem::viewFilledChanged, this, [this] {
        if (m_precomputedReady && viewFilled()) {
            setColumnsShown(true);
        }
    });
    m_forceFpsOverlay = qEnvironmentVariableIsSet("FERROUS_UI_SHOW_FPS");
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    m_forceFpsOverlay = m_forceFpsOverlay
        || qEnvironmentVariableIsSet("FERROUS_PROFILE_UI")
        || qEnvironmentVariableIsSet("FERROUS_PROFILE");
#endif
    m_showFpsOverlay = m_forceFpsOverlay;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    m_profileEnabled = qEnvironmentVariableIsSet("FERROUS_PROFILE_UI")
        || qEnvironmentVariableIsSet("FERROUS_PROFILE");
    if (m_profileEnabled) {
        m_profileLast = std::chrono::steady_clock::now();
    }
#endif
    rebuildPalette();
    m_ownViewFollow = new SpectrogramViewFollow(this);
    setViewFollow(m_ownViewFollow);
    connect(&m_autoscroll, &ViewAutoscroll::stopped, this, &SpectrogramItem::autoscrollStopped);
    connect(this, &QQuickItem::visibleChanged, this, [this]() {
        if (!isVisible()) {
            // A hidden pane asks for no frames until it is shown again.
            cancelPlaybackFrame();
            return;
        }
        {
            QMutexLocker lock(&m_stateMutex);
            m_animationTickInitialized = false;
            m_precomputedCanvasDirty = true;
        }
        // One frame shows it as it is now; its frames then follow playback.
        requestPlaybackFrame();
    });
    connect(this, &QQuickItem::windowChanged, this, &SpectrogramItem::bindWindowFpsTracking);
    bindWindowFpsTracking(window());
    // The scales' labels, the readout's plates and the frame rate are drawn
    // in the application's font: a change of it, as Plasma's font settings
    // make while the app runs, measures and draws them again (#747).
    connect(ApplicationFontWatch::instance(), &ApplicationFontWatch::changed, this, [this]() {
        {
            QMutexLocker lock(&m_stateMutex);
            m_freqGridDirty = true;
            m_timeGridDirty = true;
            m_crosshairDirty = true;
            m_overlayDirty = true;
        }
        update();
    });
    m_zoomDebounceTimer = new QTimer(this);
    m_zoomDebounceTimer->setSingleShot(true);
    m_zoomDebounceTimer->setInterval(150);
    connect(m_zoomDebounceTimer, &QTimer::timeout, this, [this]() {
        float zoom = 1.0f;
        {
            QMutexLocker lock(&m_stateMutex);
            zoom = m_pendingBackendZoom;
            // The backend ignores a request too close to its zoom; the data
            // to wait for is then still its current zoom's.
            m_lastBackendZoom =
                ferrous_ffi_spectrogram_zoom_after_request(m_lastBackendZoom, zoom);
            if (m_awaitingZoomData) {
                // Its session's reset answers the zoom asked for.
                m_zoomRequestHops.push_back(columnHopForZoomLocked(m_lastBackendZoom));
            }
        }
        emit backendZoomRequested(zoom);
    });
}

SpectrogramItem::~SpectrogramItem() {
    // A view its lanes share, which may outlive this one, is not left held
    // by its autoscroll.
    m_autoscroll.stop();
    // ~QQuickItem takes the item out of its window, which emits
    // windowChanged and visibleChanged once this item's members are gone:
    // its handlers for them must not run then.
    disconnect(this, nullptr, this, nullptr);
    disconnect(m_animationTickConnection);
    disconnect(m_frameRangeConnection);
    disconnect(m_frameSyncedConnection);
    disconnect(m_windowVisibilityConnection);
    disconnect(m_windowPresenceConnection);
    disconnect(m_screenConnection);
    disconnect(m_refreshRateConnection);
    cancelPlaybackFrame();
    // A rasterization still running stops at its next check, and none
    // delivers to this item from now on.
    {
        QMutexLocker backdropLock(&m_reserveMailbox->mutex);
        m_reserveMailbox->owner = nullptr;
        m_reserveMailbox->latestSerial.store(0, std::memory_order_relaxed);
    }
    QMutexLocker lock(&m_rasterMailbox->mutex);
    m_rasterMailbox->owner = nullptr;
    m_rasterMailbox->latestSerial.store(0, std::memory_order_relaxed);
}

double SpectrogramItem::dbRange() const {
    return m_dbRange;
}

void SpectrogramItem::setDbRange(double value) {
    {
        QMutexLocker lock(&m_stateMutex);
        const double clamped = std::clamp(value, 50.0, 150.0);
        if (std::abs(m_dbRange - clamped) < 0.001) {
            return;
        }
        m_dbRange = clamped;
        markCanvasStaleLocked();
    }
    emit dbRangeChanged();
    update();
}

bool SpectrogramItem::logScale() const {
    return m_logScale;
}

void SpectrogramItem::setLogScale(bool value) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_logScale == value) {
            return;
        }
        m_logScale = value;
        invalidateMapping();
        markCanvasStaleLocked();
        m_freqGridDirty = true;
        m_timeGridDirty = true;
        m_crosshairDirty = true;
    }
    emit logScaleChanged();
    update();
}

bool SpectrogramItem::showFpsOverlay() const {
    return m_showFpsOverlay;
}

bool SpectrogramItem::forceFpsOverlay() const {
    return m_forceFpsOverlay;
}

QSizeF SpectrogramItem::reservedCorner() const {
    QMutexLocker lock(&m_stateMutex);
    return m_reservedCorner;
}

void SpectrogramItem::setReservedCorner(const QSizeF &value) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_reservedCorner == value) {
            return;
        }
        m_reservedCorner = value;
        m_freqGridDirty = true;
        m_crosshairDirty = true;
    }
    emit reservedCornerChanged();
    update();
}

QRectF SpectrogramItem::fpsCounterRect() const {
    QMutexLocker lock(&m_stateMutex);
    if (!m_showFpsOverlay || m_fpsValue <= 0) {
        return QRectF();
    }
    const QFontMetrics metrics(fpsCounterFont());
    return ViewCorner::fpsCounterRect(
        width(), m_reservedCorner,
        QSizeF(metrics.horizontalAdvance(fpsCounterText(m_fpsValue)), metrics.height()));
}

void SpectrogramItem::setShowFpsOverlay(bool value) {
    const bool next = value;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_showFpsOverlay == next) {
            return;
        }
        m_showFpsOverlay = next;
        // The estimate starts over; the scene node and its textures stay.
        resetFpsEstimateLocked();
    }
    emit showFpsOverlayChanged();
    update();
}

int SpectrogramItem::sampleRateHz() const {
    return m_sampleRateHz;
}

void SpectrogramItem::setSampleRateHz(int value) {
    {
        QMutexLocker lock(&m_stateMutex);
        m_playbackSampleRateHz = std::max(1000, value);
        // The columns shown keep their analysis session's rate whatever
        // playback reports meanwhile, such as a decoder's single-frame
        // fallback to another rate.
        if (m_precomputedSampleRateKnown || m_sampleRateHz == m_playbackSampleRateHz) {
            return;
        }
        m_sampleRateHz = m_playbackSampleRateHz;
        invalidateMapping();
        markCanvasStaleLocked();
        m_freqGridDirty = true;
        m_timeGridDirty = true;
        m_crosshairDirty = true;
    }
    emit sampleRateHzChanged();
    update();
}

int SpectrogramItem::maxColumns() const {
    return m_maxColumns;
}

void SpectrogramItem::setMaxColumns(int value) {
    {
        QMutexLocker lock(&m_stateMutex);
        const int clamped = std::clamp(value, 128, 8192);
        if (m_maxColumns == clamped) {
            return;
        }
        m_maxColumns = clamped;
        while (static_cast<int>(m_columns.size()) > m_maxColumns) {
            m_columns.pop_front();
        }
        markCanvasStaleLocked();
    }
    emit maxColumnsChanged();
    update();
}

double SpectrogramItem::positionSeconds() const {
    QMutexLocker lock(&m_stateMutex);
    return m_positionSeconds;
}

PlaybackClock *SpectrogramItem::clock() const {
    return m_clock;
}

void SpectrogramItem::setClock(PlaybackClock *value) {
    if (m_clock == value) {
        return;
    }
    disconnect(m_clockConnection);
    m_clock = value;
    if (m_clock) {
        m_clockConnection = connect(
            m_clock, &PlaybackClock::stateChanged, this, &SpectrogramItem::clockStateChanged);
    }
    emit clockChanged();
    clockStateChanged();
}

void SpectrogramItem::clockStateChanged() {
    const PlaybackClockState next = m_clock ? m_clock->state() : PlaybackClockState{};
    bool courseCorrection = false;
    bool defaultChanged = false;
    bool successorStarts = false;
    std::pair<double, double> drawnRange;
    {
        // A centered view waiting for a successor's start goes on waiting
        // while the clock still waits for it; anything else, such as a
        // seek, a pause or another track, comes after the successor's
        // columns.
        QMutexLocker lock(&m_stateMutex);
        if (m_centeredSuccessorStartNs == kSuccessorStartUnknown) {
            // The clock's track plays on, or the clock tells of the
            // successor, which the change below takes up.
            const bool clockTrackPlaysOn = next.trackToken == m_clockState.trackToken
                && next.epoch == m_clockState.epoch && next.advancing();
            successorStarts = !clockTrackPlaysOn && next.trackToken != m_centeredSuccessorToken;
        } else if (m_centeredSuccessorStartNs != 0) {
            qint64 startNs = 0;
            if (next.trackToken == m_centeredSuccessorToken
                && next.epoch == m_clockState.epoch
                && centeredSuccessorLeadsLocked(
                    m_previousTrackClockState, next, monotonicNs(m_now()), &startNs)) {
                m_centeredSuccessorStartNs = startNs;
            } else {
                successorStarts = true;
            }
        }
    }
    if (std::exchange(successorStarts, false)) {
        startCenteredSuccessor();
    }
    {
        QMutexLocker lock(&m_stateMutex);
        const auto now = m_now();
        const qint64 nowNs = monotonicNs(now);
        foldPlaybackTravelLocked(now);
        const bool held = positionHeldLocked(nowNs);
        const PlaybackClockState previous = m_clockState;
        if (m_displayMode == 1) drawnRange = m_drawnRange;
        const double previousPosition = currentRenderPositionSecondsLocked(now);
        if (next.trackToken != previous.trackToken) {
            discardSavedPlotsLocked();
            // Where the previous track goes on, in case its successor
            // follows it gaplessly. A zoom's restart of that successor holds
            // the playhead at its data, which does not tell where the
            // previous track ends: that track's clock does.
            const bool heldTrack = held && !m_gaplessContinuationRebased;
            m_previousTrackClockState = heldTrack ? m_positionHoldTrajectory : previous;
            m_previousTrackPositionOffset =
                heldTrack ? m_positionHoldOffset : m_gaplessPositionOffset;
        }
        if (next.scrubbing != previous.scrubbing || next.trackToken != previous.trackToken) {
            m_scrubEdge = next.scrubbing
                ? ViewFollow::ScrubEdge::begin(next.positionAt(nowNs), drawnRange.first, drawnRange.second, nowNs)
                : ViewFollow::ScrubEdge{};
        }
        m_plotPosition.clockChanged(previous, next);
        m_clockState = next;
        if (next.trackToken != previous.trackToken
            || next.durationSeconds != previous.durationSeconds) {
            // The clock's length stands in for the data's, which a rolling
            // view's gapless successor does not tell.
            defaultChanged = refreshDefaultZoomLocked(false);
        }
        qint64 successorStartNs = 0;
        const bool successorDataFirst = m_centeredSuccessorStartNs == kSuccessorStartUnknown;
        if (m_centeredSuccessorStartNs != 0 && !successorDataFirst) {
            // The previous track plays on until the successor's start.
        } else if (successorDataFirst && next.trackToken != m_centeredSuccessorToken) {
            // The clock's track plays on before the clock tells of the
            // successor whose columns wait.
        } else if (m_displayMode != 0
            && centeredSuccessorLeadsLocked(
                m_previousTrackClockState, next, nowNs, &successorStartNs)) {
            // Until a gapless successor starts, the end of the previous
            // track plays: the view shows it, with its columns, rather than
            // the successor's start waiting at the left edge (#813).
            holdPositionLocked(m_previousTrackClockState, m_previousTrackPositionOffset, now);
            m_centeredSuccessorStartNs = successorStartNs;
            m_centeredSuccessorToken = next.trackToken;
        } else if (m_displayMode != 0) {
            // Centered views are random access: a seek or a new track moves
            // them at once, even before its data arrives, and with the
            // columns that came before the clock told of it.
            m_positionJumpHoldActive = false;
            m_positionJumpHoldUntilNs = 0;
            successorStarts = successorDataFirst;
        } else if (m_gaplessContinuationPending
            && next.trackToken != 0
            && next.trackToken == m_precomputedTrackToken) {
            m_gaplessContinuationPending = false;
            continueGaplessLocked(now);
        } else {
            const double position = next.positionAt(nowNs) + m_gaplessPositionOffset;
            // The rolling history and the clock describe different tracks
            // until the worker's data for the clock's track arrives.
            const bool tracksDisagree = next.trackToken != 0
                && m_precomputedTrackToken != 0
                && next.trackToken != m_precomputedTrackToken;
            const bool sameTrackJump = next.trackToken == previous.trackToken
                && std::abs(position - previousPosition) >= kPositionJumpHoldThresholdSeconds;
            if (m_precomputedReady && m_playing && (tracksDisagree || sameTrackJump)) {
                if (!held || m_positionJumpHoldUntilNs != 0) {
                    holdPositionLocked(
                        held ? m_positionHoldTrajectory : previous,
                        held ? m_positionHoldOffset : m_gaplessPositionOffset,
                        now);
                }
            } else if (!tracksDisagree && m_positionJumpHoldUntilNs == 0) {
                m_positionJumpHoldActive = false;
            }
        }
        m_positionSeconds = currentRenderPositionSecondsLocked(now);
        // A sample that only corrects the course of playback moves nothing
        // at once: the playback frames follow it. Anything else, such as a
        // seek, a track change or a pause, shows at once.
        courseCorrection = m_precomputedReady
            && ((m_playing && next.advancing() && previous.advancing())
                || (next.scrubMoving() && previous.scrubMoving()))
            && next.trackToken == previous.trackToken
            && next.epoch == previous.epoch
            && next.durationSeconds == previous.durationSeconds
            && held == positionHeldLocked(nowNs);
    }
    if (successorStarts) {
        startCenteredSuccessor();
    }
    emit positionSecondsChanged();
    if (defaultChanged) {
        publishDefaultZoomChange();
    }
    if (courseCorrection) {
        schedulePlaybackFrame();
    } else {
        requestPlaybackFrame();
    }
    // A seek other than the plot's own, a stop or a track change brings a
    // view the user moved back to the playhead.
    if (SpectrogramViewFollow *follow = m_viewFollow.data()) {
        follow->clockChanged(next, monotonicNs(m_now()), drawnRange);
    }
}

bool SpectrogramItem::positionHeldLocked(qint64 nowNs) const {
    return m_positionJumpHoldActive
        && (m_positionJumpHoldUntilNs == 0 || nowNs < m_positionJumpHoldUntilNs);
}

void SpectrogramItem::holdPositionLocked(
    const PlaybackClockState &trajectory,
    double offset,
    std::chrono::steady_clock::time_point now) {
    foldPlaybackTravelLocked(now);
    m_positionJumpHoldActive = true;
    m_positionHoldTrajectory = trajectory;
    m_positionHoldOffset = offset;
    m_positionJumpHoldUntilNs = 0;
    m_positionJumpHoldStartedAt = now;
}

void SpectrogramItem::releasePositionHoldLocked(std::chrono::steady_clock::time_point now) {
    if (m_centeredSuccessorStartNs != 0 && m_centeredSuccessorStartNs != kSuccessorStartUnknown) {
        // The previous track's own columns, such as a zoom's restart, come
        // while it plays to its end: the successor's start ends the hold.
        return;
    }
    foldPlaybackTravelLocked(now);
    m_positionJumpHoldActive = false;
    m_positionJumpHoldUntilNs = 0;
    m_positionSeconds = currentRenderPositionSecondsLocked(now);
}

void SpectrogramItem::continueGaplessLocked(std::chrono::steady_clock::time_point now) {
    // The rolling history goes on with the successor's columns after all of
    // the previous track's, so the successor starts at the end of that
    // track. The engine stamps the successor's start with the time the
    // previous track ends, which can still be ahead; until then the
    // previous track plays on.
    foldPlaybackTravelLocked(now);
    const qint64 nowNs = monotonicNs(now);
    qint64 startNs = nowNs;
    double startPosition = m_clockState.positionAt(nowNs);
    if (m_clockState.advancing()) {
        startNs = m_clockState.anchorNs
            - static_cast<qint64>(std::llround(
                m_clockState.anchorSeconds / m_clockState.rate * 1'000'000'000.0));
        startPosition = 0.0;
    }
    // Where the previous track ends, in the times it was shown at: at its
    // length, or, not knowing it, where its clock is at the successor's
    // start.
    const double previousDuration = m_previousTrackClockState.durationSeconds;
    const double previousEnd = m_previousTrackPositionOffset
        + (previousDuration > 0.0
            ? previousDuration
            : m_previousTrackClockState.positionAt(startNs));
    if (m_gaplessContinuationRebased) {
        // A zoom's restart of the successor already counts its columns, and
        // the times from it, from its start, at the previous track's end:
        // the playhead follows the successor's clock, as its columns do.
        m_gaplessContinuationRebased = false;
        m_gaplessPositionOffset = 0.0;
        // Not knowing the previous track's length, the restart took its end
        // from where its clock was when the reset came, which had run on
        // past it by then by the reset's latency. The successor's start
        // tells where it ends: the times from it start there, and so do
        // those of a canvas of the restart's columns. The history before,
        // counted from that end, stays at its own times.
        const double correction = previousDuration > 0.0 ? 0.0 : previousEnd - startPosition;
        if (correction != 0.0) {
            m_streamOrigin += correction;
            m_previousTrackPositionOffset -= correction;
            if (m_precomputedCanvasRingGeneration == m_ringGeneration) {
                m_precomputedCanvasStreamOrigin += correction;
            }
            // A rasterization under way counts them from the guess.
            cancelPendingRasterLocked();
        }
    } else {
        m_gaplessPositionOffset = previousEnd - startPosition;
    }
    if (m_awaitingZoomData && m_zoomClockEpoch == m_previousTrackClockState.epoch) {
        // Playback goes on in the successor: a zoom asked for before it
        // still waits for its restart, which may be of the successor.
        m_zoomClockEpoch = m_clockState.epoch;
    }
    if (startNs > nowNs) {
        holdPositionLocked(m_previousTrackClockState, m_previousTrackPositionOffset, now);
        m_positionJumpHoldUntilNs = startNs;
    } else {
        m_positionJumpHoldActive = false;
        m_positionJumpHoldUntilNs = 0;
    }
}

bool SpectrogramItem::centeredSuccessorLeadsLocked(const PlaybackClockState &previous,
    const PlaybackClockState &next, qint64 nowNs, qint64 *startNs) const {
    if (m_displayMode != 1 || !m_playing || !m_precomputedReady || m_storageReleased
        || previous.trackToken == 0 || next.trackToken == 0
        || next.trackToken == previous.trackToken
        || !previous.advancing() || !next.advancing()
        // The view shows the previous track's columns, not the successor's.
        || m_precomputedTrackToken != previous.trackToken
        || !showsPlaybackFrames()) {
        return false;
    }
    // Where the successor's position is 0: its start.
    const qint64 start = next.anchorNs
        - static_cast<qint64>(std::llround(next.anchorSeconds / next.rate * 1'000'000'000.0));
    if (start <= nowNs) {
        return false;
    }
    *startNs = start;
    return true;
}

bool SpectrogramItem::keepCenteredSuccessorChunk(const PrecomputedChunk &chunk) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_centeredSuccessorStartNs == 0) {
            // The bridge can hand over a successor's first columns before
            // the playback sample that tells of it. Tokens only grow, so a
            // newer one than the clock's is of a track the clock has yet to
            // report, which shows when the clock tells when it starts.
            if (m_displayMode != 1 || !m_playing || !m_precomputedReady || m_storageReleased
                || !m_clockState.advancing() || m_clockState.trackToken == 0
                || m_precomputedTrackToken != m_clockState.trackToken
                || chunk.trackToken <= m_clockState.trackToken || !showsPlaybackFrames()) {
                return false;
            }
            m_centeredSuccessorStartNs = kSuccessorStartUnknown;
            m_centeredSuccessorToken = chunk.trackToken;
        }
        if (monotonicNs(m_now()) < m_centeredSuccessorStartNs) {
            // The previous track's own columns, with none of the
            // successor's before them, apply as they come.
            if (m_centeredSuccessorChunks.empty() && chunk.trackToken != m_centeredSuccessorToken) {
                return false;
            }
            PrecomputedChunk kept = chunk;
            // The caller's data may be a view of a buffer it reuses.
            kept.data = QByteArray(chunk.data.constData(), chunk.data.size());
            m_centeredSuccessorChunks.push_back(std::move(kept));
            return true;
        }
    }
    // The successor has started: its columns come before this chunk.
    startCenteredSuccessor();
    return false;
}

void SpectrogramItem::startCenteredSuccessor() {
    std::vector<PrecomputedChunk> chunks;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_centeredSuccessorStartNs == 0) {
            return;
        }
        chunks = std::exchange(m_centeredSuccessorChunks, {});
        dropCenteredSuccessorLocked();
    }
    // Applied as they would have been had they not waited, whatever the
    // view is in the meantime.
    for (const PrecomputedChunk &chunk : chunks) {
        applyPrecomputedChunk(chunk);
    }
    emit positionSecondsChanged();
    requestPlaybackFrame();
}

void SpectrogramItem::startCenteredSuccessorIfDue() {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_centeredSuccessorStartNs == 0
            || monotonicNs(m_now()) < m_centeredSuccessorStartNs) {
            return;
        }
    }
    startCenteredSuccessor();
}

void SpectrogramItem::dropCenteredSuccessorLocked() {
    if (m_centeredSuccessorStartNs == 0) {
        return;
    }
    const bool held = m_centeredSuccessorStartNs != kSuccessorStartUnknown;
    m_centeredSuccessorStartNs = 0;
    m_centeredSuccessorToken = 0;
    m_centeredSuccessorChunks.clear();
    // The playhead held on the previous track follows the clock.
    if (held && m_positionJumpHoldActive) {
        releasePositionHoldLocked(m_now());
    }
}

bool SpectrogramItem::isPlaying() const {
    QMutexLocker lock(&m_stateMutex);
    return m_playing;
}

void SpectrogramItem::setPlaying(bool value) {
    if (!value) {
        // Paused, the successor's columns no longer wait for its start.
        startCenteredSuccessor();
    }
    bool changed = false;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_playing == value) {
            return;
        }
        m_playing = value;
        if (!m_playing && m_positionJumpHoldActive) {
            // Playback stopped while the playhead waited for data: it stays
            // where it is, and the rolling history stays parked there until
            // the worker restarts.
            const auto now = m_now();
            const double parked = currentRenderPositionSecondsLocked(now);
            PlaybackClockState frozen;
            frozen.anchorSeconds = parked;
            frozen.anchorNs = monotonicNs(now);
            // The track of the position parked: the held one's until its
            // hold ends, the clock's after.
            frozen.trackToken = positionHeldLocked(frozen.anchorNs)
                ? m_positionHoldTrajectory.trackToken : m_clockState.trackToken;
            holdPositionLocked(frozen, 0.0, now);
            m_positionSeconds = parked;
        }
        changed = true;
    }
    if (changed) {
        if (!value) {
            cancelPlaybackFrame();
        }
        emit playingChanged();
        update();
    }
}

bool SpectrogramItem::precomputedReady() const {
    return m_precomputedReady;
}

bool SpectrogramItem::columnsShown() const {
    return m_columnsShown;
}

void SpectrogramItem::setColumnsShown(bool shown) {
    if (shown == m_columnsShown) {
        return;
    }
    m_columnsShown = shown;
    emit columnsShownChanged();
}

int SpectrogramItem::displayMode() const {
    return m_displayMode;
}

bool SpectrogramItem::reanchorRollingEpochForCurrentDataLocked(
    std::chrono::steady_clock::time_point now) {
    if (m_ringWriteSeq <= 0
        || m_ringCapacity <= 0
        || m_precomputedSampleRateHz <= 0
        || m_precomputedHopSize <= 0) {
        return false;
    }

    const double columnsPerSecond =
        static_cast<double>(m_precomputedSampleRateHz)
        / static_cast<double>(m_precomputedHopSize);
    const qint64 nowCol = static_cast<qint64>(std::floor(
        std::max(0.0, currentRenderPositionSecondsLocked(now)) * columnsPerSecond));

    qint64 bestSeq = -1;
    qint64 bestTrackCol = -1;
    qint64 bestDistance = std::numeric_limits<qint64>::max();

    for (qint64 seq = m_ringOldestSeq; seq < m_ringWriteSeq; ++seq) {
        const int slot = static_cast<int>(seq % m_ringCapacity);
        if (slot < 0 || slot >= m_ringCapacity) {
            continue;
        }
        if (m_ringSequenceId.empty()
            || m_ringColumnId.empty()
            || m_ringTrackToken.empty()
            || m_ringSequenceId[static_cast<size_t>(slot)] != seq
            || m_ringTrackToken[static_cast<size_t>(slot)] != m_precomputedTrackToken) {
            continue;
        }

        const qint64 trackCol = m_ringColumnId[static_cast<size_t>(slot)];
        if (trackCol < 0) {
            continue;
        }

        const qint64 distance = std::llabs(trackCol - nowCol);
        if (distance < bestDistance) {
            bestDistance = distance;
            bestSeq = seq;
            bestTrackCol = trackCol;
            if (distance == 0) {
                break;
            }
        }
    }

    if (bestSeq < 0 || bestTrackCol < 0) {
        return false;
    }

    m_rollingEpoch = bestSeq - bestTrackCol;
    // The backdrop's times were reckoned from the old epoch.
    invalidateBackdropLocked();
    return true;
}

void SpectrogramItem::renumberRingForRollingHistoryLocked() {
    if (!m_ringColumnBase
        || m_ringCapacity <= 0
        || m_precomputedTrackToken == 0
        || (m_ringColumnToken != 0 && m_ringColumnToken != m_precomputedTrackToken)) {
        // The ring's columns are in the order they came, or another
        // track's, or of a track a gapless successor could not be told
        // from: the columns that come from here on follow them.
        m_ringColumnBase.reset();
        return;
    }
    // The session's columns go on where their column puts them, and so do
    // those the worker sends left of its first for the rolling view's
    // history, which a ring numbered from that first column has no
    // sequences for. Numbered a capacity on, every column the ring can hold
    // has one; the columns stay in their slots.
    m_ringColumnToken = m_precomputedTrackToken;
    if (m_ringWriteSeq >= m_ringCapacity) {
        return;
    }
    const qint64 shift = m_ringCapacity;
    for (qint64 &seq : m_ringSequenceId) {
        if (seq >= 0) {
            seq += shift;
        }
    }
    for (auto &columns : m_trackColumnToSeqByToken) {
        for (auto it = columns.begin(); it != columns.end(); ++it) {
            it.value() += shift;
        }
    }
    m_ringWriteSeq += shift;
    m_ringOldestSeq += shift;
    m_rollingEpoch += shift;
    *m_ringColumnBase -= shift;
    m_precomputedLastDisplaySeq = -1;
    // What was drawn of the ring's columns is of their old numbers.
    ++m_ringGeneration;
    cancelPendingRasterLocked();
    m_timeGridDirty = true;
    m_crosshairDirty = true;
}

bool SpectrogramItem::ringColumnsAddressedForLocked(quint64 trackToken) const {
    return trackToken != 0
        && m_ringColumnBase
        && m_ringColumnToken == trackToken
        && m_ringCapacity > 0
        && m_ringColumnId.size() == static_cast<size_t>(m_ringCapacity)
        && m_ringSequenceId.size() == static_cast<size_t>(m_ringCapacity)
        && m_ringTrackToken.size() == static_cast<size_t>(m_ringCapacity);
}

bool SpectrogramItem::ringMatchesFormatLocked(int bins, int channelCount,
    int hopSize, int sampleRate, int fftSize) const {
    return bins > 0
        && bins == m_ring.bins()
        && channelCount > 0
        && channelCount == m_ringChannelCount
        && hopSize > 0
        && hopSize == m_precomputedHopSize
        && sampleRate > 0
        && sampleRate == m_precomputedSampleRateHz
        && std::max(0, fftSize) == m_precomputedFftSize;
}

int SpectrogramItem::ringCapacityForLocked(
    int sessionWidth, int sampleRate, int hopSize, int bins, int channelCount) const {
    const int screenWidth = std::max({static_cast<int>(width()), 1920, sessionWidth});
    return static_cast<int>(ferrous_ffi_spectrogram_ring_capacity(
        static_cast<std::uint32_t>(screenWidth),
        static_cast<std::uint32_t>(sampleRate),
        static_cast<std::uint32_t>(hopSize),
        static_cast<std::uint32_t>(bins),
        static_cast<std::uint32_t>(channelCount),
        static_cast<double>(static_cast<float>(m_zoomLevel)), m_displayMode == 1));
}

bool SpectrogramItem::keepRingColumnsFromLocked(
    qint64 startIndex, quint64 trackToken, qint64 room) {
    if (!ringColumnsAddressedForLocked(trackToken)) {
        return false;
    }
    // The session's columns go to the sequence of their offset from the
    // ring's first column (see m_ringColumnBase), and each sequence to its
    // slot. Numbered from a column a whole number of capacities from the
    // old first, the ring's columns keep their slots: from the last such
    // column at or before the session's first, so that every column the
    // session has room for, from its first to a capacity on, has one.
    const qint64 capacity = m_ringCapacity;
    const qint64 oldBase = *m_ringColumnBase;
    const qint64 start = std::max<qint64>(0, startIndex);
    const qint64 base = start - ((start - oldBase) % capacity + capacity) % capacity;
    const qint64 shift = oldBase - base;
    // The ring grows to the session's room as its first columns come, so
    // that a wider view's session has room for the columns of the view
    // before. Past where the track's columns end, they would be another
    // file's.
    const qint64 reach = start + std::max(capacity, room);
    const qint64 end = m_precomputedEndColumn > 0
        ? std::min(reach, static_cast<qint64>(m_precomputedEndColumn))
        : reach;
    qint64 writeSeq = 0;
    qint64 maxColumn = -1;
    for (size_t slot = 0; slot < static_cast<size_t>(capacity); ++slot) {
        qint64 &seq = m_ringSequenceId[slot];
        const qint64 column = m_ringColumnId[slot];
        // Only a column the ring still holds where its column puts it.
        if (seq >= m_ringOldestSeq && seq < m_ringWriteSeq
            && column >= start && column < end
            && m_ringTrackToken[slot] == trackToken
            && seq == column - oldBase) {
            seq += shift;
            writeSeq = std::max(writeSeq, seq + 1);
            maxColumn = std::max(maxColumn, column);
        } else {
            seq = -1;
            m_ringColumnId[slot] = -1;
            m_ringTrackToken[slot] = 0;
        }
    }
    // The columns' sequences, renumbered in place: those of the slots kept.
    QHash<qint32, qint64> columns = m_trackColumnToSeqByToken.take(trackToken);
    m_trackColumnToSeqByToken.clear();
    columns.removeIf([this, shift, capacity](std::pair<const qint32 &, qint64 &> entry) {
        const qint64 seq = entry.second + shift;
        if (seq < 0) {
            return true;
        }
        const auto slot = static_cast<size_t>(seq % capacity);
        if (m_ringSequenceId[slot] != seq || m_ringColumnId[slot] != entry.first) {
            return true;
        }
        entry.second = seq;
        return false;
    });
    if (columns.isEmpty()) {
        return false;
    }
    m_trackColumnToSeqByToken.insert(trackToken, std::move(columns));
    m_ringWriteSeq = writeSeq;
    m_ringOldestSeq = std::max<qint64>(0, writeSeq - capacity);
    m_ringColumnBase = base;
    m_ringColumnToken = trackToken;
    m_precomputedMaxColumnIndex = static_cast<qint32>(maxColumn);
    return true;
}

bool SpectrogramItem::handOverColumnsLocked(quint64 from, quint64 to) {
    FERROUS_SPECTROGRAM_LOGF(stderr, "[Qt-hand-over@%p] from=%llu to=%llu held=%llu\n",
        static_cast<const void *>(this), static_cast<unsigned long long>(from),
        static_cast<unsigned long long>(to),
        static_cast<unsigned long long>(m_precomputedTrackToken));
    // Every token from `from` to `to` is a play of the same file: the view
    // may hold the columns of any, as a play's refill that a later one
    // superseded never reached it.
    const auto handed = [from, to](quint64 token) { return token >= from && token < to; };
    if (from == 0 || !handed(m_precomputedTrackToken)) {
        // Another track's columns: the refill's reset replaces them, as a
        // track change's does.
        return false;
    }
    for (quint64 &token : m_ringTrackToken) {
        if (handed(token)) {
            token = to;
        }
    }
    // The newer play's place for a column, where two have one.
    QList<quint64> tokens;
    for (auto it = m_trackColumnToSeqByToken.cbegin(); it != m_trackColumnToSeqByToken.cend(); ++it) {
        if (handed(it.key())) {
            tokens.push_back(it.key());
        }
    }
    std::sort(tokens.begin(), tokens.end());
    QHash<qint32, qint64> columns = m_trackColumnToSeqByToken.take(to);
    for (const quint64 token : std::as_const(tokens)) {
        const QHash<qint32, qint64> taken = m_trackColumnToSeqByToken.take(token);
        for (auto it = taken.cbegin(); it != taken.cend(); ++it) {
            columns.insert(it.key(), it.value());
        }
    }
    if (!columns.isEmpty()) {
        m_trackColumnToSeqByToken.insert(to, std::move(columns));
    }
    for (quint64 *token : {&m_ringColumnToken, &m_precomputedTrackToken,
             &m_precomputedCommittedToken, &m_precomputedCanvasTrackToken, &m_shownFrame.trackToken,
             &m_backdrop.trackToken, &m_zoomTrackToken, &m_precomputedPendingResetTrackToken}) {
        if (handed(*token)) {
            *token = to;
        }
    }
    // A rasterization under way installs a canvas of the token before: the
    // canvas on screen stays until the next one, of these columns.
    cancelPendingRasterLocked();
    // A track change goes back to the track's default zoom, a replay too:
    // its data on hand is drawn at that zoom until the session at it comes.
    // So does a zoom asked for and not yet sent, whose request would
    // otherwise restart the new play at it.
    const int rate = m_precomputedSampleRateHz;
    const bool renderNotAtDefault = std::abs(m_renderZoomLevel - defaultRenderZoomLocked(rate)) > 0.001;
    if (!renderNotAtDefault
        && (m_precomputedHopSize <= 0 || m_precomputedHopSize == defaultZoomHopLocked(rate))
        && !m_awaitingZoomData && std::abs(m_zoomLevel - m_defaultZoomLevel) < 0.0001) {
        return false;
    }
    resetZoomToDefaultLocked();
    if (renderNotAtDefault) {
        // The estimate was of the zoom's columns.
        m_precomputedTotalColumnsEstimate = 0;
    }
    m_precomputedCanvasDirty = true;
    m_crosshairDirty = true;
    m_timeGridDirty = true;
    return true;
}

void SpectrogramItem::setDisplayMode(int value) {
    const int clamped = std::clamp(value, 0, 1);
    if (m_displayMode == clamped) {
        return;
    }
    // A rolling view goes on into the successor in its history.
    startCenteredSuccessor();
    bool redraw = false;
    {
        QMutexLocker lock(&m_stateMutex);
        const int previousMode = m_displayMode;
        // Only the active ring is re-anchored for the new display.
        discardSavedPlotsLocked();
        m_displayMode = clamped;
        if (previousMode == 1 && clamped == 0) {
            renumberRingForRollingHistoryLocked();
            reanchorRollingEpochForCurrentDataLocked(m_now());
        }
        if (m_precomputedReady) {
            m_precomputedLastRightCol = -1;
            markCanvasStaleLocked();
            redraw = true;
        }
    }
    // A switch between rolling and centered follows the playhead, and lets
    // go of a press that held it.
    setPanPressed(false);
    endPan();
    if (m_viewFollow != nullptr) {
        m_viewFollow->setPanning(false);
    }
    followPlayhead();
    emit displayModeChanged();
    if (redraw) {
        update();
    }
}

double SpectrogramItem::markerSeconds() const {
    QMutexLocker lock(&m_stateMutex);
    return m_markerSeconds;
}

void SpectrogramItem::setMarkerSeconds(double value) {
    if (!std::isfinite(value) || value < 0.0) value = -1.0;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_markerSeconds == value) return;
        m_markerSeconds = value;
    }
    emit markerSecondsChanged();
    update();
}

void SpectrogramItem::publishMarkerX(double x) {
    // NaN, the marker not drawn, is not equal to itself: compare by kind.
    if ((std::isnan(x) && std::isnan(m_markerXLaidOut)) || x == m_markerXLaidOut) return;
    m_markerXLaidOut = x;
    // Laid out on the render thread; the view binds on the GUI thread.
    QMetaObject::invokeMethod(this, [this, x] {
        if ((std::isnan(x) && std::isnan(m_markerX)) || x == m_markerX) return;
        m_markerX = x;
        emit markerXChanged();
    }, Qt::QueuedConnection);
}

bool SpectrogramItem::crosshairEnabled() const {
    return m_crosshairEnabled;
}

double SpectrogramItem::crosshairOpacity() const {
    return m_crosshairOpacity;
}

void SpectrogramItem::setCrosshairOpacity(double value) {
    value = std::clamp(value, 0.0, 1.0);
    if (qFuzzyCompare(m_crosshairOpacity + 1.0, value + 1.0)) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_crosshairOpacity = value;
    }
    emit crosshairOpacityChanged();
    update();
}

double SpectrogramItem::crosshairValueOpacity() const {
    return m_crosshairValueOpacity;
}

void SpectrogramItem::setCrosshairValueOpacity(double value) {
    value = std::clamp(value, 0.0, 1.0);
    if (qFuzzyCompare(m_crosshairValueOpacity + 1.0, value + 1.0)) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_crosshairValueOpacity = value;
    }
    emit crosshairValueOpacityChanged();
    update();
}

void SpectrogramItem::setCrosshairEnabled(bool value) {
    if (m_crosshairEnabled == value) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_crosshairEnabled = value;
        m_crosshairDirty = true;
    }
    emit crosshairEnabledChanged();
    update();
}

bool SpectrogramItem::showCrosshairTime() const {
    return m_showCrosshairTime;
}

void SpectrogramItem::setShowCrosshairTime(bool value) {
    if (m_showCrosshairTime == value) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_showCrosshairTime = value;
        m_crosshairDirty = true;
    }
    emit showCrosshairTimeChanged();
    update();
}

QRectF SpectrogramItem::laneHeadBounds() const {
    QMutexLocker lock(&m_stateMutex);
    return m_laneHeadBounds;
}

void SpectrogramItem::setLaneHeadBounds(const QRectF &value) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_laneHeadBounds == value) {
            return;
        }
        m_laneHeadBounds = value;
        m_crosshairDirty = true;
    }
    emit laneHeadBoundsChanged();
    update();
}

int SpectrogramItem::restLineCount() const {
    QMutexLocker lock(&m_stateMutex);
    return m_restLineCount;
}

void SpectrogramItem::setRestLineCount(int value) {
    value = std::max(0, value);
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_restLineCount == value) {
            return;
        }
        m_restLineCount = value;
    }
    emit restLineCountChanged();
    update();
}

double SpectrogramItem::restTopClearance() const {
    QMutexLocker lock(&m_stateMutex);
    return m_restTopClearance;
}

void SpectrogramItem::setRestTopClearance(double value) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_restTopClearance == value) {
            return;
        }
        m_restTopClearance = value;
    }
    emit restTopClearanceChanged();
    update();
}

bool SpectrogramItem::scaleTicksShown() const {
    QMutexLocker lock(&m_stateMutex);
    return m_scaleTicksShown;
}

void SpectrogramItem::setScaleTicksShown(bool shown) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_scaleTicksShown == shown) {
            return;
        }
        m_scaleTicksShown = shown;
        m_freqGridDirty = true;
    }
    emit scaleTicksShownChanged();
    update();
}

double SpectrogramItem::textScale() const {
    QMutexLocker lock(&m_stateMutex);
    return m_textScale;
}

void SpectrogramItem::setTextScale(double value) {
    if (!std::isfinite(value) || value <= 0.0) {
        value = 1.0;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_textScale == value) {
            return;
        }
        m_textScale = value;
        // Its text is measured again and its labels and plates laid out
        // again, on the render thread; the columns are kept.
        m_freqGridDirty = true;
        m_timeGridDirty = true;
        m_crosshairDirty = true;
    }
    emit textScaleChanged();
    update();
}

QColor SpectrogramItem::floorColor() const {
    QMutexLocker lock(&m_stateMutex);
    return m_floorColor;
}

void SpectrogramItem::setFloorColor(const QColor &value) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_floorColor == value) {
            return;
        }
        m_floorColor = value;
        // It is between the crosshair's dashes, and names their textures.
        m_crosshairDirty = true;
    }
    emit floorColorChanged();
    update();
}

QColor SpectrogramItem::restLineColor() const {
    QMutexLocker lock(&m_stateMutex);
    return m_restLineColor;
}

void SpectrogramItem::setRestLineColor(const QColor &value) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_restLineColor == value) {
            return;
        }
        m_restLineColor = value;
    }
    emit restLineColorChanged();
    update();
}

QColor SpectrogramItem::readoutPlateColor() const {
    QMutexLocker lock(&m_stateMutex);
    return m_readoutColors.fill;
}

void SpectrogramItem::setReadoutPlateColor(const QColor &value) {
    setReadoutColor(&CrosshairReadout::Colors::fill, value);
}

QColor SpectrogramItem::readoutPlateEdgeColor() const {
    QMutexLocker lock(&m_stateMutex);
    return m_readoutColors.edge;
}

void SpectrogramItem::setReadoutPlateEdgeColor(const QColor &value) {
    setReadoutColor(&CrosshairReadout::Colors::edge, value);
}

QColor SpectrogramItem::readoutTextColor() const {
    QMutexLocker lock(&m_stateMutex);
    return m_readoutColors.text;
}

void SpectrogramItem::setReadoutTextColor(const QColor &value) {
    setReadoutColor(&CrosshairReadout::Colors::text, value);
}

QColor SpectrogramItem::readoutLineColor() const {
    QMutexLocker lock(&m_stateMutex);
    return m_readoutColors.line;
}

void SpectrogramItem::setReadoutLineColor(const QColor &value) {
    setReadoutColor(&CrosshairReadout::Colors::line, value);
}

void SpectrogramItem::setReadoutColor(QColor CrosshairReadout::Colors::*member, const QColor &value) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_readoutColors.*member == value) {
            return;
        }
        m_readoutColors.*member = value;
        // An edge changes the plates' size; the colours name their textures.
        m_crosshairDirty = true;
    }
    emit readoutColorsChanged();
    update();
}

bool SpectrogramItem::gridEnabled() const {
    return m_gridEnabled;
}

void SpectrogramItem::setGridEnabled(bool value) {
    if (m_gridEnabled == value) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_gridEnabled = value;
        m_freqGridDirty = true;
        m_timeGridDirty = true;
        // The readout keeps clear of the frequency scale.
        m_crosshairDirty = true;
    }
    emit gridEnabledChanged();
    update();
}

int SpectrogramItem::analysisFftSize() const {
    return m_analysisFftSize;
}

void SpectrogramItem::setAnalysisFftSize(int value) {
    // An unknown size keeps the one before.
    if (value <= 1 || value == m_analysisFftSize) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        discardSavedPlotsLocked();
        m_analysisFftSize = value;
    }
    emit analysisFftSizeChanged();
    update();
}

bool SpectrogramItem::frequencyCap() const {
    return m_frequencyCap;
}

void SpectrogramItem::setFrequencyCap(bool value) {
    if (value == m_frequencyCap) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        discardSavedPlotsLocked();
        m_frequencyCap = value;
    }
    emit frequencyCapChanged();
    update();
}

bool SpectrogramItem::viewFilled() const {
    QMutexLocker lock(&m_stateMutex);
    return m_viewFilled;
}

void SpectrogramItem::publishViewFilledLocked(bool filled) {
    if (filled == m_viewFilled) {
        return;
    }
    m_viewFilled = filled;
    // Laid out on the render thread, or cleared with the mutex held: the
    // view's bindings read it on the GUI thread, once the mutex is free.
    QMetaObject::invokeMethod(this, [this] { emit viewFilledChanged(); }, Qt::QueuedConnection);
}

bool SpectrogramItem::canvasCurrent() const {
    QMutexLocker lock(&m_stateMutex);
    return m_canvasCurrent;
}

void SpectrogramItem::publishCanvasCurrentLocked(bool current) {
    if (current == m_canvasCurrent) {
        return;
    }
    m_canvasCurrent = current;
    // Laid out on the render thread: the view's bindings read it on the GUI
    // thread, once the mutex is free.
    QMetaObject::invokeMethod(this, [this] { emit canvasCurrentChanged(); }, Qt::QueuedConnection);
}

bool SpectrogramItem::showTimeLabels() const {
    return m_showTimeLabels;
}

void SpectrogramItem::setShowTimeLabels(bool value) {
    if (m_showTimeLabels == value) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_showTimeLabels = value;
        m_timeGridDirty = true;
        // A short lane's frequency labels keep clear of the time scale's.
        m_freqGridDirty = true;
        m_crosshairDirty = true;
    }
    emit showTimeLabelsChanged();
    update();
}

double SpectrogramItem::crosshairSharedX() const {
    return m_crosshairSharedX;
}

void SpectrogramItem::setCrosshairSharedX(double value) {
    if (qFuzzyCompare(m_crosshairSharedX + 1.0, value + 1.0)) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_crosshairSharedX = value;
        if (m_crosshairEnabled) {
            m_crosshairDirty = true;
        }
    }
    emit crosshairSharedXChanged();
    if (m_crosshairEnabled) {
        update();
    }
}

bool SpectrogramItem::channelMuted() const {
    return m_channelMuted;
}

void SpectrogramItem::setChannelMuted(bool muted) {
    if (m_channelMuted == muted) {
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_channelMuted = muted;
        markCanvasStaleLocked();
    }
    emit channelMutedChanged();
    update();
}

bool SpectrogramItem::playheadVisible() const {
    return m_playheadVisible;
}

void SpectrogramItem::setPlayheadVisible(bool value) {
    if (m_playheadVisible == value) {
        return;
    }
    // Read while the scene graph synchronizes, with the GUI thread blocked;
    // the canvas under the playhead keeps.
    m_playheadVisible = value;
    emit playheadVisibleChanged();
    update();
}

bool SpectrogramItem::groundAtRest() const {
    return m_groundAtRest;
}

void SpectrogramItem::setGroundAtRest(bool value) {
    if (m_groundAtRest == value) {
        return;
    }
    // Read while the scene graph synchronizes, with the GUI thread blocked.
    m_groundAtRest = value;
    emit groundAtRestChanged();
    update();
}

double SpectrogramItem::zoomLevel() const {
    return m_zoomLevel;
}

double SpectrogramItem::effectiveZoomLocked() const {
    return effectiveZoomForHopLocked(m_precomputedHopSize, m_renderZoomLevel);
}

double SpectrogramItem::effectiveZoomForHopLocked(int hop, double renderZoom) const {
    if (hop <= 0) {
        return renderZoom;
    }
    // renderZoom * hop / reference hop, as the decoder reckons the centered
    // window: its rounding decides how many columns a view shows.
    return ferrous_ffi_spectrogram_effective_zoom(
        static_cast<std::uint32_t>(std::max(0, m_precomputedSampleRateHz)),
        static_cast<std::uint32_t>(hop), renderZoom);
}

double SpectrogramItem::referenceHopLocked() const {
    return referenceHopSamples(m_precomputedSampleRateHz);
}

double SpectrogramItem::currentPixelsPerSecondLocked() const {
    return m_precomputedSampleRateHz > 0
        ? m_renderZoomLevel * static_cast<double>(m_precomputedSampleRateHz)
            / referenceHopLocked()
        : 0.0;
}

double SpectrogramItem::canvasZoomLocked() const {
    return canvasZoomForHopLocked(m_precomputedHopSize, m_renderZoomLevel);
}

double SpectrogramItem::canvasZoomForHopLocked(int hop, double renderZoom) const {
    return effectiveZoomForHopLocked(hop, renderZoom) * m_canvasScale;
}

int SpectrogramItem::canvasWidthLocked() const {
    return devicePixels(width(), m_canvasScale);
}

int SpectrogramItem::canvasHeightLocked() const {
    return devicePixels(height(), m_canvasScale);
}

double SpectrogramItem::windowDevicePixelRatio() const {
    const QQuickWindow *currentWindow = window();
    return currentWindow != nullptr ? currentWindow->effectiveDevicePixelRatio() : m_canvasScale;
}

void SpectrogramItem::applyCanvasScaleLocked(double scale) {
    if (!std::isfinite(scale) || scale <= 0.0 || std::abs(scale - m_canvasScale) <= 1e-9) {
        return;
    }
    // The canvas on screen stays there, scaled to the new pixels, until its
    // replacement at this scale arrives.
    m_canvasScale = scale;
    invalidateMapping();
    markCanvasStaleLocked();
    if (m_rasterPending) {
        // A rasterization at the old scale is dropped when it arrives, and
        // the next frame asks for one at this scale.
        ++m_rasterSerial;
        m_rasterMailbox->latestSerial.store(m_rasterSerial, std::memory_order_relaxed);
        m_rasterTarget.width = 0;
    }
    m_freqGridDirty = true;
    m_timeGridDirty = true;
    m_crosshairDirty = true;
    m_overlayDirty = true;
}

std::optional<double> SpectrogramItem::minimumZoomLevelLocked() const {
    const int w = static_cast<int>(width());
    if (w <= 0) {
        return std::nullopt;
    }
    // The session's column estimate includes padding that goes away at
    // EOF and is rounded anew at each hop. Use the file's length instead,
    // with a whole sample hop large enough to fit it across the view.
    if (const auto frames = trackFramesLocked(); frames > 0) {
        const double hop = std::ceil(static_cast<double>(frames) / w);
        return std::clamp(referenceHopLocked() / hop, kBackendMinZoom, 1.0);
    }
    // Streams of unknown length have only the estimate and the extent
    // already decoded, which can run past it.
    const qint64 totalCols = std::max(
        static_cast<qint64>(m_precomputedTotalColumnsEstimate),
        m_precomputedMaxColumnIndex >= 0
            ? static_cast<qint64>(m_precomputedMaxColumnIndex) + 1
            : static_cast<qint64>(0));
    if (totalCols <= 0) {
        return std::nullopt;
    }
    // Normalize the session's columns to reference-hop columns.
    const qint64 referenceCols = m_precomputedHopSize > 0
        ? totalCols * static_cast<qint64>(m_precomputedHopSize)
              / static_cast<qint64>(referenceHopLocked())
        : totalCols;
    if (referenceCols <= static_cast<qint64>(w)) {
        return 1.0;
    }
    const double trackFit =
        static_cast<double>(w) / static_cast<double>(referenceCols);
    return std::max(trackFit, kBackendMinZoom);
}

double SpectrogramItem::minimumZoomLevel() const {
    QMutexLocker lock(&m_stateMutex);
    return minimumZoomLevelLocked().value_or(1.0);
}

double SpectrogramItem::spanAtZoom(double zoom) const {
    QMutexLocker lock(&m_stateMutex);
    const int rate = m_precomputedSampleRateKnown ? m_precomputedSampleRateHz : m_sampleRateHz;
    if (rate <= 0 || width() <= 0.0) return 0.0;
    const auto hz = static_cast<std::uint32_t>(rate);
    const auto hop = ferrous_ffi_spectrogram_column_hop(hz, static_cast<float>(zoom));
    return width() * referenceHopSamples(rate)
        / (rate * ferrous_ffi_spectrogram_render_zoom(hz, hop, zoom));
}

void SpectrogramItem::centerViewOn(double seconds) {
    auto *follow = m_viewFollow.data();
    if (!follow || !std::isfinite(seconds)) return;
    double position;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_displayMode != 1) return;
        // The waveform may hand its center to a freshly created lane
        // before the decoder reports its extent. The shared view accepts
        // an anchor in seconds and checks the fit when the extent arrives.
        if (followGeometryLocked().wholeTrack) return;
        position = std::max(0.0, currentRenderPositionSecondsLocked(m_now()));
    }
    follow->detach(seconds, 0.5);
    follow->arm(position);
}

double SpectrogramItem::backendZoomForRequestLocked() const {
    // The backend keeps its zoom for a request too close to it; see
    // accepted_spectrogram_zoom in src/analysis.
    return static_cast<double>(ferrous_ffi_spectrogram_zoom_after_request(
        m_lastBackendZoom, static_cast<float>(m_zoomLevel)));
}

int SpectrogramItem::columnHopForZoomLocked(double zoom) const {
    return static_cast<int>(ferrous_ffi_spectrogram_column_hop(
        static_cast<std::uint32_t>(std::max(0, m_precomputedSampleRateHz)),
        static_cast<float>(zoom)));
}

double SpectrogramItem::renderZoomForZoomLocked(double zoom) const {
    // Data at a hop other than the reference one is drawn one column per
    // pixel; see the snap in feedPrecomputedChunk.
    return renderZoomForHopLocked(columnHopForZoomLocked(zoom), zoom);
}

double SpectrogramItem::renderZoomForHopLocked(int hop, double zoom) const {
    return ferrous_ffi_spectrogram_render_zoom(
        static_cast<std::uint32_t>(std::max(0, m_precomputedSampleRateHz)),
        static_cast<std::uint32_t>(std::max(0, hop)), zoom);
}

SpectrogramZoomPreview SpectrogramItem::zoomPreviewLocked(
    int width,
    double positionSeconds,
    double drawX,
    bool rollingMode,
    double columnsPerSecond) const {
    // In canvas pixels: width, drawX (where the canvas is drawn) and the
    // preview. The canvas may be at another scale than this frame's.
    SpectrogramZoomPreview preview;
    const double targetZoom = renderZoomForZoomLocked(backendZoomForRequestLocked());
    const double targetPixelsPerSecond = targetZoom * m_canvasScale
        * static_cast<double>(m_precomputedSampleRateHz) / referenceHopLocked();
    const double scale = targetPixelsPerSecond
        / (m_precomputedCanvasPixelsPerSecond * m_precomputedCanvasScale);
    if (!std::isfinite(scale) || scale <= 0.0 || std::abs(scale - 1.0) <= 1e-3) {
        return preview;
    }
    // The time the preview scales about: the playhead, or the anchor of a
    // view the user moved, which keeps its place in the width.
    const double pivotSeconds = zoomPreviewPivotSecondsLocked(positionSeconds, rollingMode);
    // Where it is on the canvas as drawn.
    const double canvasColumn = static_cast<double>(m_precomputedCanvasEpoch)
        + pivotSeconds * m_precomputedCanvasColumnsPerSecond;
    preview.fromX = drawX + m_precomputedCanvasSubpixelOffset
        + (canvasColumn - static_cast<double>(m_precomputedCanvasDisplayLeft))
            * m_precomputedCanvasZoomLevel;
    // Where the playhead will be once the data for the zoom arrives: the
    // view follows the playhead, at the right edge in rolling mode, in the
    // middle of a centered view unless near the track's ends.  Scaling
    // about it keeps the preview where that data will be.
    preview.toX = static_cast<double>(width);
    if (!rollingMode) {
        const ZoomTargetView target =
            centeredZoomTargetLocked(width, positionSeconds, columnsPerSecond);
        if (!target.valid) {
            return preview;
        }
        // Match the playhead drawn when the new columns arrive. A parked
        // scrub keeps its fractional column, including at a deep zoom.
        double pivotColumn = pivotSeconds * target.columnsPerSecond;
        if (followStateLocked(positionSeconds).mode != ViewFollow::Mode::Parked) {
            pivotColumn = std::floor(pivotColumn);
        }
        preview.toX = (pivotColumn - static_cast<double>(target.range.left)) * target.canvasZoom
            + target.range.drawX;
    }
    preview.scale = scale;
    preview.active = true;
    return preview;
}

double SpectrogramItem::zoomPreviewPivotSecondsLocked(
    double positionSeconds, bool rollingMode) const {
    if (rollingMode) {
        return positionSeconds;
    }
    const SpectrogramViewFollow::Snapshot follow = followSnapshotLocked();
    return ViewFollow::stationary(SpectrogramViewFollow::stateAt(follow, positionSeconds).mode)
        ? follow.anchorSeconds
        : positionSeconds;
}

SpectrogramItem::ZoomTargetView SpectrogramItem::centeredZoomTargetLocked(
    int width,
    double positionSeconds,
    double columnsPerSecond) const {
    ZoomTargetView target;
    // A new lane binds its zoom before its first metadata. There is no
    // extent to project yet. Treating the one-column lower bound below as
    // the whole track would reattach every lane on the shared view.
    if (!m_precomputedTrackFrames && m_precomputedTotalColumnsEstimate <= 0
        && m_precomputedMaxColumnIndex < 0) {
        return target;
    }
    const double backendZoom = backendZoomForRequestLocked();
    const int targetHop = columnHopForZoomLocked(backendZoom);
    if (targetHop <= 0 || columnsPerSecond <= 0.0 || m_precomputedSampleRateHz <= 0) {
        return target;
    }
    const double targetColumnsPerSecond =
        static_cast<double>(m_precomputedSampleRateHz) / static_cast<double>(targetHop);
    // The zoom the data will be drawn at, reckoned as the canvas will
    // reckon it, so that the window has the columns the canvas will.
    target.canvasZoom =
        canvasZoomForHopLocked(targetHop, renderZoomForHopLocked(targetHop, backendZoom));
    // Where the data's session ends, which its view ends at from its first
    // chunk (centeredColumnsLocked): as the decoder reckons it from the
    // file's frames at the requested zoom, when the file tells them. Its
    // columns end at a whole column of their own, which the columns so
    // far, rescaled, can miss by one, and with it the whole-track lock.
    const qint64 targetEnd = m_precomputedTrackFrames > 0 && m_precomputedFftSize > 0
        ? static_cast<qint64>(std::min<std::uint64_t>(
            ferrous_ffi_spectrogram_decoded_end_column(
                m_precomputedTrackFrames,
                static_cast<std::uint32_t>(m_precomputedFftSize),
                static_cast<float>(backendZoom),
                static_cast<std::uint32_t>(m_precomputedSampleRateHz)),
            static_cast<std::uint64_t>(std::numeric_limits<qint64>::max())))
        : 0;
    qint64 targetMaxColCount = targetEnd;
    qint64 targetEstimateCount = targetEnd;
    if (targetEnd <= 0) {
        // A length the file does not tell: the columns so far, in the
        // requested zoom's columns.
        const double toTargetColumns = targetColumnsPerSecond / columnsPerSecond;
        const qint64 maxColCount = m_precomputedMaxColumnIndex >= 0
            ? static_cast<qint64>(m_precomputedMaxColumnIndex) + 1
            : static_cast<qint64>(0);
        targetMaxColCount = static_cast<qint64>(
            std::llround(static_cast<double>(maxColCount) * toTargetColumns));
        targetEstimateCount = std::max<qint64>(1, static_cast<qint64>(
            std::llround(static_cast<double>(m_precomputedTotalColumnsEstimate)
                * toTargetColumns)));
    }
    target.playheadColumn =
        static_cast<qint64>(std::floor(positionSeconds * targetColumnsPerSecond));
    target.windowColumns = static_cast<int>(
        std::ceil(static_cast<double>(width) / target.canvasZoom));
    // Where the view is placed, as at the zoom shown: a view the user moved
    // keeps its anchor at its fraction of the width.
    target.range = followedDisplayRange(followSnapshotLocked(), positionSeconds,
        width, targetMaxColCount, targetEstimateCount, targetColumnsPerSecond,
        target.canvasZoom);
    target.estimateCount = std::max<qint64>(1, targetEstimateCount);
    target.columnsPerSecond = targetColumnsPerSecond;
    target.lastLeft = centeredLastLeft(targetMaxColCount, target.estimateCount,
        targetColumnsPerSecond, target.windowColumns);
    target.valid = true;
    return target;
}

bool SpectrogramItem::zoomPreviewWantedLocked() const {
    // Also while a zoom fill keeps an older canvas on screen.
    return (m_awaitingZoomData || m_zoomFillActive)
        && m_precomputedCanvasPixelsPerSecond > 0.0
        && m_precomputedSampleRateHz > 0;
}

void SpectrogramItem::setZoomLevel(double value) {
    QMutexLocker lock(&m_stateMutex);
    // A lane joining a zoomed-out plot receives the shared zoom before its
    // first columns. Only a known track length can raise the backend floor.
    // The wheel still stops at 1x until it knows how far out it can go.
    const double minZoom = minimumZoomLevelLocked().value_or(kBackendMinZoom);
    value = std::clamp(value, minZoom, maximumZoomLevelLocked());
    if (std::abs(m_zoomLevel - value) < 0.0001) {
        return;
    }
    m_zoomLevel = value;

    // All zoom changes go through the backend: zoom-in needs a finer hop,
    // zoom-out needs coarser decimation.  Until data for this zoom
    // arrives, the canvas on screen is shown scaled to it.
    m_pendingBackendZoom = static_cast<float>(m_zoomLevel);
    m_zoomDebounceTimer->start(); // restarts the 150ms timer
    const int hop = columnHopForZoomLocked(backendZoomForRequestLocked());
    const bool dataIsForZoom = hop > 0
        && hop == m_precomputedHopSize
        && hop == columnHopForZoomLocked(m_lastBackendZoom);
    if (dataIsForZoom) {
        // Back at the zoom of the data on screen, with no other zoom asked
        // of the backend: nothing to wait for.
        m_awaitingZoomData = false;
        m_renderZoomLevel = renderZoomForZoomLocked(backendZoomForRequestLocked());
        m_crosshairDirty = true;
        updateCanvasFillReadinessLocked();
    } else {
        if (!m_awaitingZoomData) {
            // Its data comes from a restart of this playback.
            m_zoomClockEpoch = m_clockState.epoch;
            m_zoomTrackToken = m_precomputedTrackToken;
            m_zoomRequestHops.clear();
        }
        m_awaitingZoomData = true;
    }

    lock.unlock();
    emit zoomLevelChanged();
    // A view the user moved keeps its anchor at its place in the new width,
    // and is armed for where the zoom puts the playhead in it.
    reportFollowGeometry();
    // A view autoscroll held at an end of the track may have room now,
    // whichever lane of the plot the zoom came from.
    m_autoscroll.resume();
    update();
}

bool SpectrogramItem::zoomEnabled() const {
    return m_zoomEnabled;
}

void SpectrogramItem::setZoomEnabled(bool value) {
    if (m_zoomEnabled == value) {
        return;
    }
    m_zoomEnabled = value;
    emit zoomEnabledChanged();
}

bool SpectrogramItem::stretchShortTracks() const {
    return m_stretchShortTracks;
}

void SpectrogramItem::setStretchShortTracks(bool value) {
    bool defaultChanged = false;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_stretchShortTracks == value) {
            return;
        }
        m_stretchShortTracks = value;
        defaultChanged = refreshDefaultZoomLocked(false);
    }
    emit stretchShortTracksChanged();
    if (defaultChanged) {
        publishDefaultZoomChange();
    }
}

double SpectrogramItem::defaultZoomLevel() const {
    QMutexLocker lock(&m_stateMutex);
    return m_defaultZoomLevel;
}

quint64 SpectrogramItem::trackFramesLocked() const {
    const int rate = m_precomputedSampleRateHz;
    quint64 frames = m_precomputedTrackFrames;
    if (frames == 0
        && rate > 0
        && m_clockState.trackToken != 0
        && m_clockState.trackToken == m_precomputedTrackToken
        && std::isfinite(m_clockState.durationSeconds)
        && m_clockState.durationSeconds > 0.0) {
        // The data does not tell its file's frames, as a rolling session's
        // after a gapless continuation does not: the clock's length of the
        // same track does.
        frames = static_cast<quint64>(
            std::llround(m_clockState.durationSeconds * static_cast<double>(rate)));
    }
    return frames;
}

double SpectrogramItem::fitZoomLocked() const {
    const auto frames = trackFramesLocked();
    const int rate = m_precomputedSampleRateHz;
    const double w = std::floor(width());
    if (frames == 0 || rate <= 0 || m_precomputedFftSize <= 0 || !(w > 0.0)) {
        return -1.0;
    }
    return static_cast<double>(ferrous_ffi_spectrogram_fit_zoom(
        frames,
        static_cast<std::uint32_t>(m_precomputedFftSize),
        static_cast<std::uint32_t>(rate),
        static_cast<std::uint32_t>(std::min(w, 1.0e9))));
}

bool SpectrogramItem::refreshDefaultZoomLocked(bool trackChanged) {
    double next = m_defaultZoomLevel;
    if (!m_stretchShortTracks) {
        next = 1.0;
    } else if (const double fit = fitZoomLocked(); fit > 0.0) {
        next = fit;
    } else if (trackChanged) {
        next = 1.0;
    }
    if (std::abs(next - m_defaultZoomLevel) < 1e-9) {
        return false;
    }
    m_defaultZoomLevel = next;
    return true;
}

int SpectrogramItem::defaultZoomHopLocked(int sampleRate) const {
    const int rate = sampleRate > 0 ? sampleRate : m_precomputedSampleRateHz;
    return static_cast<int>(ferrous_ffi_spectrogram_column_hop(
        static_cast<std::uint32_t>(std::max(0, rate)),
        static_cast<float>(m_defaultZoomLevel)));
}

double SpectrogramItem::defaultRenderZoomLocked(int sampleRate) const {
    if (std::abs(m_defaultZoomLevel - 1.0) < 1e-9) {
        return 1.0;
    }
    const int rate = sampleRate > 0 ? sampleRate : m_precomputedSampleRateHz;
    return ferrous_ffi_spectrogram_render_zoom(
        static_cast<std::uint32_t>(std::max(0, rate)),
        static_cast<std::uint32_t>(std::max(0, defaultZoomHopLocked(rate))),
        m_defaultZoomLevel);
}

void SpectrogramItem::resetZoomToDefaultLocked() {
    const double target = m_defaultZoomLevel;
    m_zoomLevel = target;
    m_awaitingZoomData = false;
    m_zoomFillActive = false;
    m_lastBackendZoom =
        ferrous_ffi_spectrogram_zoom_after_request(m_lastBackendZoom, static_cast<float>(target));
    // The data on hand is drawn as the default zoom's data will be, which
    // the restart the reset asks for brings.
    m_renderZoomLevel = std::abs(target - 1.0) < 1e-9
        ? 1.0
        : renderZoomForZoomLocked(backendZoomForRequestLocked());
    // Cancel any pending debounced setZoomLevel that would
    // otherwise overwrite this reset 150 ms later.  Scenario: the
    // QML zoomLevel binding pushes the SpectrogramSurface's
    // zoom into freshly-instantiated SpectrogramItems
    // (channel-count change recreated the Repeater children).  If
    // that zoom was still at the prior track's max value
    // (e.g. 16), setZoomLevel(16) on the new instance arms the
    // debounce timer with m_pendingBackendZoom = 16 — which we
    // must null out here so the timer doesn't fire after our
    // reset and restart the backend at the old zoom.
    m_pendingBackendZoom = static_cast<float>(target);
    if (m_zoomDebounceTimer) {
        m_zoomDebounceTimer->stop();
    }
}

void SpectrogramItem::publishDefaultZoomChange() {
    emit defaultZoomLevelChanged();
    emit maximumZoomLevelChanged();
    // A zoom kept from before, such as the user's through a rolling gapless
    // transition, comes within the limit when it drops: with a track's
    // length that arrives, the setting turned off, or a narrower view. The
    // view's owner clamps the zoom it keeps alike (SpectrogramSurface).
    double zoom = 1.0;
    double maximum = 1.0;
    {
        QMutexLocker lock(&m_stateMutex);
        zoom = m_zoomLevel;
        maximum = maximumZoomLevelLocked();
    }
    if (zoom > maximum + 1e-9) {
        setZoomLevel(maximum);
    }
}

double SpectrogramItem::maximumZoomLevelLocked() const {
    return std::max(kMaxWheelZoom, m_defaultZoomLevel);
}

double SpectrogramItem::maximumZoomLevel() const {
    QMutexLocker lock(&m_stateMutex);
    return maximumZoomLevelLocked();
}

bool SpectrogramItem::ringHoldsColumnsLocked(qint64 firstColumn, qint64 lastColumn) const {
    // From the right: the columns that come last are those just left of
    // the playhead.
    for (qint64 column = lastColumn; column >= firstColumn; --column) {
        if (ringSlotForDisplayIndexLocked(column, false) < 0) {
            return false;
        }
    }
    return true;
}

bool SpectrogramItem::zoomOutWaitsForViewLocked(
    const CenteredView &view, const CenteredColumns &columns, double columnsPerSecond) const {
    if (m_precomputedCanvasRolling
        || m_precomputedCanvasTrackToken != m_precomputedTrackToken
        || m_precomputedCanvasZoomLevel <= 0.0
        || m_precomputedCanvasColumnsPerSecond <= 0.0) {
        return false;
    }
    const qint64 first = std::max<qint64>(0, view.left);
    qint64 last = view.right;
    if (columns.end > 0) {
        // A length the file does not tell can overshoot its columns, which
        // end a few windows short of it.
        constexpr qint64 kTailSlack = 64;
        last = std::min(last, columns.end - (columns.endKnown ? 1 : kTailSlack));
    }
    if (last < first || ringHoldsColumnsLocked(first, last)) {
        return false;
    }
    // What stands in, in seconds from the stream origin: the canvas before
    // the zoom, and the reserve as far as it has data.
    double left = (static_cast<double>(m_precomputedCanvasDisplayLeft)
        - m_precomputedCanvasSubpixelOffset / m_precomputedCanvasZoomLevel)
            / m_precomputedCanvasColumnsPerSecond + m_precomputedCanvasStreamOrigin;
    double right = left + static_cast<double>(m_canvasFilledCols)
        / (m_precomputedCanvasZoomLevel * m_precomputedCanvasColumnsPerSecond);
    if (!m_reserve.isNull() && !m_reserve.rolling
        && m_reserve.validity == m_backdropValidity
        && m_reserve.coveredEnd > m_reserve.coveredFirst
        && m_reserve.coveredLeftSeconds() <= right && m_reserve.coveredRightSeconds() >= left) {
        left = std::min(left, m_reserve.coveredLeftSeconds());
        right = std::max(right, m_reserve.coveredRightSeconds());
    }
    // The few columns a view's ends round by.
    constexpr double kSlackColumns = 16.0;
    const double slack = kSlackColumns / columnsPerSecond;
    return left <= static_cast<double>(first) / columnsPerSecond + m_streamOrigin + slack
        && right >= static_cast<double>(last) / columnsPerSecond + m_streamOrigin - slack;
}

void SpectrogramItem::updateCanvasFillReadinessLocked() {
    if (m_zoomFillActive && m_awaitingZoomData) {
        // The data is not for the requested zoom yet.
        return;
    }
    if (m_zoomFillActive) {
        // A centered zoom-in or seek waits for the ring to cover the
        // display, and a centered zoom-out while an older picture fills it,
        // which the new columns would split.  Elsewhere the new data fills
        // in as it arrives, which beats a preview held until almost the
        // whole zoomed-out track has decoded.
        const double currentPixelsPerSecond = currentPixelsPerSecondLocked();
        const bool zoomChanged = m_precomputedCanvasPixelsPerSecond > 0.0
            && std::abs(currentPixelsPerSecond / m_precomputedCanvasPixelsPerSecond - 1.0)
                > 1e-3;
        const bool waitForCoverage = m_displayMode == 1
            && (!zoomChanged || currentPixelsPerSecond > m_precomputedCanvasPixelsPerSecond);
        if (!waitForCoverage) {
            std::optional<CenteredView> replacing;
            if (m_displayMode == 1 && zoomChanged && !m_seekFillActive && m_precomputedHopSize > 0) {
                const double cps = static_cast<double>(m_precomputedSampleRateHz)
                    / static_cast<double>(m_precomputedHopSize);
                const CenteredView view = centeredViewLocked(
                    std::max(0.0, currentRenderPositionSecondsLocked(m_now())),
                    canvasWidthLocked(), canvasHeightLocked(), std::max(0.001, canvasZoomLocked()), cps);
                if (zoomOutWaitsForViewLocked(view, centeredColumnsLocked(), cps)) {
                    return;
                }
                replacing = view;
            }
            m_zoomFillActive = false;
            m_seekFillActive = false;
            m_precomputedCanvasDirty = true;
            if (replacing && isVisible()) {
                // Now, not at the next frame, so that a wait for the whole
                // view costs no frame of its own.
                requestPrecomputedRasterLocked(canvasWidthLocked(), canvasHeightLocked(),
                    replacing->left, replacing->right, false, replacing->canvasOffset);
            }
            return;
        }
    }
    // Canvas freeze readiness: clear m_zoomFillActive when the ring
    // has enough data to cover the visible display.
    if (m_zoomFillActive) {
        // The view the canvas will show: its device columns at the canvas's
        // zoom (the shared effective zoom, then the device scale), ending
        // where the session's views end.  Reckoned in logical pixels, it
        // could be a column wider at fractional scales and wait for a
        // column left of it.
        const CenteredColumns columns = centeredColumnsLocked();
        const int trackEnd = static_cast<int>(columns.end);
        const double cps = m_precomputedHopSize > 0
            ? static_cast<double>(m_precomputedSampleRateHz)
                / static_cast<double>(m_precomputedHopSize)
            : 1.0;
        const double playheadSeconds = std::max(
            0.0, currentRenderPositionSecondsLocked(m_now()));
        const qint64 nowCol = static_cast<qint64>(std::floor(playheadSeconds * cps));
        const CenteredView view = centeredViewLocked(playheadSeconds, canvasWidthLocked(),
            canvasHeightLocked(), std::max(0.001, canvasZoomLocked()), cps);
        const qint64 displayLeftCol = view.left;
        // The column the session decodes first, which a refill waits for:
        // the playhead's, or the middle of a view the user moved.
        const qint64 focusCol =
            ViewFollow::stationary(followStateLocked(playheadSeconds).mode)
            ? (view.left + view.right) / 2
            : nowCol;

        // Two conditions must be met:
        // 1. The ring has about as many columns as the view (enough data
        //    to fill the canvas).
        // 2. The newest column in the ring covers the view's right edge,
        //    so the display won't have a black region on the right.
        const qint64 ringFill = m_ringWriteSeq - m_ringOldestSeq;
        const bool ringHasEnoughColumns =
            ringFill >= view.right - view.left + 1 - 16;
        const bool ringCoversDisplayRight =
            m_precomputedMaxColumnIndex + 1 >= view.right + 1 - 16;

        // A large absolute max column does not prove that the ring contains
        // the LEFT edge of this viewport.  In particular, a stale backend
        // target can refill thousands of columns near EOF while the stopped
        // Qt viewport is at column 0.  Releasing the freeze in that state
        // rebuilds every requested pixel from missing slots and turns the
        // widget fully black.  Require the active token to retain the
        // viewport's first source column before handing off to the new zoom.
        const bool ringCoversDisplayLeft =
            ringSlotForDisplayIndexLocked(displayLeftCol, false) >= 0;

        // Decode tail-end: the STFT window truncates the last few
        // columns so maxCol+1 stops short of the estimate by ~20–30
        // columns.  At max zoom-out in wide fullscreen views,
        // fillWidth ≈ totalEstimate and ringHasEnoughColumns would
        // require ringFill to exceed that short-by-tail value —
        // which it never does.  Without this bypass, the freeze
        // persists forever and the old canvas leaves a slice of
        // stale content at the right edge.  Once maxCol is within
        // a reasonable slack of the estimate, no more data is
        // coming; clear the freeze so the rebuild can run. A known end is
        // where the columns end: they have reached it, or not.
        const bool decodeReachedEnd = columns.endKnown
            ? m_precomputedMaxColumnIndex >= 0
                && static_cast<qint64>(m_precomputedMaxColumnIndex) + 1 >= columns.end
            : trackEnd > 0
                && m_precomputedMaxColumnIndex >= 0
                && static_cast<qint64>(m_precomputedMaxColumnIndex) + 1 + 64
                    >= static_cast<qint64>(trackEnd);

        if (m_seekFillActive) {
            // After a seek the worker decodes the playhead's columns
            // first: they end the freeze, and the columns left of them,
            // which come next, draw in as they arrive, as missing columns
            // do until then.
            if (ringSlotForDisplayIndexLocked(focusCol, false) >= 0 || decodeReachedEnd) {
                m_zoomFillActive = false;
                m_seekFillActive = false;
                m_precomputedCanvasDirty = true;
            }
            return;
        }
        // The columns left of the playhead may come after those right of
        // it: a zoom shows the view once it has all of them.
        const bool ringHoldsDisplayLeftHalf = ringCoversDisplayLeft
            && ringHoldsColumnsLocked(displayLeftCol + 1,
                std::min(focusCol, static_cast<qint64>(m_precomputedMaxColumnIndex)));
        if (ringHoldsDisplayLeftHalf
            && ((ringHasEnoughColumns && ringCoversDisplayRight)
                || decodeReachedEnd)) {
            m_zoomFillActive = false;
            // Don't invalidateCanvas() here — the canvas must stay
            // non-null so the NEXT zoom transition can activate its
            // freeze.  Just mark dirty; the rebuild replaces all
            // canvas content.
            m_precomputedCanvasDirty = true;
        }
    }

}

void SpectrogramItem::feedPrecomputedChunk(
    const QByteArray &data, int bins, int channelIndex,
    int columns, int startIndex, int totalEstimate,
    int sampleRate, int hopSize, bool complete,
    bool bufferReset, quint64 trackToken, bool clearHistoryOnReset,
    quint64 generation, int sessionWidth, int fftSize, quint64 trackFrames, int endColumn,
    bool placedByColumn, quint64 replacesToken) {
    const PrecomputedChunk chunk{data, bins, channelIndex, columns, startIndex, totalEstimate,
        sampleRate, hopSize, complete, bufferReset, trackToken, clearHistoryOnReset, generation,
        sessionWidth, fftSize, trackFrames, endColumn, placedByColumn, replacesToken};
    if (!keepCenteredSuccessorChunk(chunk)) {
        applyPrecomputedChunk(chunk);
    }
}

void SpectrogramItem::applyPrecomputedChunk(const PrecomputedChunk &chunk) {
    const QByteArray &data = chunk.data;
    const int bins = chunk.bins;
    const int channelIndex = chunk.channelIndex;
    const int columns = chunk.columns;
    const int startIndex = chunk.startIndex;
    const int totalEstimate = chunk.totalEstimate;
    const int sampleRate = chunk.sampleRate;
    const int hopSize = chunk.hopSize;
    const bool complete = chunk.complete;
    const bool bufferReset = chunk.bufferReset;
    const quint64 trackToken = chunk.trackToken;
    const bool clearHistoryOnReset = chunk.clearHistoryOnReset;
    const quint64 generation = chunk.generation;
    const int sessionWidth = chunk.sessionWidth;
    const int fftSize = chunk.fftSize;
    const quint64 trackFrames = chunk.trackFrames;
    const int endColumn = chunk.endColumn;
    const bool placedByColumn = chunk.placedByColumn;
    QMutexLocker lock(&m_stateMutex);
    if (m_storageReleased) {
        // No one sees it: it keeps no columns until it is shown again.
        return;
    }

    FERROUS_SPECTROGRAM_LOGF(stderr,
        "[Qt-feed@%p] chIdx=%d cols=%d start=%d total=%d bins=%d sr=%d hop=%d tok=%llu gen=%llu ready=%d reset=%d clear=%d await=%d complete=%d\n",
        static_cast<const void *>(this),
        channelIndex, columns, startIndex, totalEstimate, bins,
        sampleRate, hopSize, static_cast<unsigned long long>(trackToken),
        static_cast<unsigned long long>(generation),
        m_precomputedReady ? 1 : 0, bufferReset ? 1 : 0,
        clearHistoryOnReset ? 1 : 0, m_awaitingWorkerReset ? 1 : 0,
        complete ? 1 : 0);

    // Publish the rate when the session takes over. Waiting for paint
    // would leave the waveform's default span at the playback rate or
    // the previous track's rate, with no change signal for its binding.
    const auto adoptSessionRate = [this, sampleRate]() {
        if (sampleRate <= 0) return false;
        m_precomputedSampleRateHz = sampleRate;
        m_precomputedSampleRateKnown = true;
        if (m_sampleRateHz == sampleRate) return false;
        m_sampleRateHz = sampleRate;
        invalidateMapping();
        m_freqGridDirty = true;
        m_timeGridDirty = true;
        m_crosshairDirty = true;
        return true;
    };
    const ShownDataState shownBefore = shownDataStateLocked();
    const qint64 firstWrittenSeq = m_ringWriteSeq;
    const qint64 maxColumnBefore = m_precomputedMaxColumnIndex;

    const bool hasGeneration = generation != 0;
    if (hasGeneration
        && m_precomputedCommittedGeneration != 0
        && generation < m_precomputedCommittedGeneration) {
        return;
    }
    if (hasGeneration
        && m_precomputedSessionGeneration != 0
        && generation < m_precomputedSessionGeneration) {
        return;
    }
    if (chunk.replacesToken != 0 && columns <= 0 && !bufferReset) {
        // The same file plays again: the refill that follows keeps the
        // columns, as one of the view does, once they are its track's.
        if (handOverColumnsLocked(chunk.replacesToken, trackToken)) {
            // Its zoom goes back to the default, as at a track change.
            const auto defaultZoom = static_cast<float>(m_defaultZoomLevel);
            lock.unlock();
            emit zoomLevelChanged();
            emit zoomResetRequested();
            emit backendZoomRequested(defaultZoom);
            update();
        }
        return;
    }

    // Finalize chunk: carries the true decoded-column count for the
    // matching track so the centered-mode EOF clamp fires at the real
    // audio end instead of the file-metadata estimate (which may
    // overshoot by seconds, especially at high zoom).  Apply only when
    // the token matches the current track — a stale finalize for a
    // superseded track would otherwise corrupt the new-track estimate.
    // Skip all other reset / ring / canvas logic; only the estimate
    // and the end of a canvas freeze need to change.
    if (complete && columns == 0 && !bufferReset && !clearHistoryOnReset) {
        const bool currentSession =
            (m_precomputedCommittedToken == 0
                || trackToken == m_precomputedCommittedToken)
            && (!hasGeneration
                || m_precomputedSessionGeneration == 0
                || generation == m_precomputedSessionGeneration);
        if (!currentSession) {
            return;
        }
        if (totalEstimate > 0
            && m_precomputedTotalColumnsEstimate > 0
            && static_cast<int>(totalEstimate) < m_precomputedTotalColumnsEstimate) {
            m_precomputedTotalColumnsEstimate = totalEstimate;
            m_precomputedCanvasDirty = true;
        }
        // The end the session reached, which its earlier chunks reckoned
        // from the file's frames.
        if (std::max(0, endColumn) != m_precomputedEndColumn) {
            m_precomputedEndColumn = std::max(0, endColumn);
            m_precomputedCanvasDirty = true;
        }
        // The session has ended, and sent every column it decodes, the
        // left of a centered view after the right included, so whatever
        // the freeze waits for will not arrive: show what there is rather than the frozen image of another
        // position while playback goes on.  A zoom waits for its own session.
        if (m_zoomFillActive && !m_awaitingZoomData) {
            m_zoomFillActive = false;
            m_seekFillActive = false;
            m_precomputedCanvasDirty = true;
        }
        update();
        return;
    }

    // Allow buffer_reset chunks with no data (bins=0) through so the ring
    // can be cleared immediately. These are emitted by the analysis thread
    // on far seeks to prevent stale-data flashes.
    if ((totalEstimate <= 0 || bins <= 0) && !bufferReset) {
        return;
    }

    // Record the committed token on buffer_reset so we can drop stale
    // chunks from a superseded session that arrive out of order.
    if (bufferReset && trackToken != 0) {
        m_precomputedCommittedToken = trackToken;
    }
    if (bufferReset && hasGeneration) {
        m_precomputedCommittedGeneration = generation;
    }
    // Drop chunks from superseded sessions: tokens older than the most
    // recent reset are stale (from a rapid double track change).  Tokens
    // newer than committed are allowed — they come from gapless
    // transitions which advance the token without a buffer_reset.
    if (m_precomputedCommittedToken != 0
        && trackToken != 0
        && trackToken < m_precomputedCommittedToken) {
        return;
    }

    // Determine the number of channels from the packed data size.
    // For metadata-only chunks (columns==0, e.g. buffer_reset), channelCount
    // is unknown from data alone, so we allow any channelIndex through for
    // the epoch/reset handling below, and guard only the data-writing section.
    const int totalDataSize = data.size();
    const int channelCount = (columns > 0 && bins > 0)
        ? std::max(1, totalDataSize / (columns * bins))
        : 0;  // 0 = unknown, don't gate on it

    if (channelCount > 0 && (channelIndex < 0 || channelIndex >= channelCount)) {
        return;
    }

    // When m_awaitingWorkerReset is true, reject all data until the
    // worker's proper reset arrives (bufferReset with valid bins).
    // This blocks stale queued chunks from refilling the ring after
    // a synthetic clear.  Must be checked BEFORE the implicit reset
    // below, which would otherwise recreate the ring from stale data.
    // Whether the reset is a centered refill's that kept the ring.
    bool resetOfCenteredRefill = false;
    // The only other gate with a populated ring is a plot switch. Its
    // worker has restarted, but the lane already holds that representation.
    const bool resumesPlot = m_awaitingWorkerReset && !m_awaitingCenteredRefillReset
        && m_ringCapacity > 0 && bufferReset && trackToken != 0 && trackToken == m_precomputedTrackToken
        && m_precomputedFrequencyCap == m_frequencyCap
        && ringMatchesFormatLocked(bins, columns > 0 ? channelCount : 1, hopSize, sampleRate, fftSize);
    if (m_awaitingWorkerReset) {
        if (bufferReset && columns <= 0 && bins <= 0) {
            // The session ends again, as when it cannot read its file or
            // another refill comes: it is handled below, and the gate
            // stays.
        } else if (bufferReset && bins > 0) {
            FERROUS_SPECTROGRAM_LOGF(stderr,
                "[Qt-gate-open@%p] worker reset arrived, bins=%d tok=%llu\n",
                static_cast<const void *>(this), bins,
                static_cast<unsigned long long>(trackToken));
            m_awaitingWorkerReset = false;
            resetOfCenteredRefill = std::exchange(m_awaitingCenteredRefillReset, false);
            // Fall through to normal reset handling below.
        } else {
            FERROUS_SPECTROGRAM_LOGF(stderr,
                "[Qt-gate-reject@%p] stale chunk rejected, cols=%d bins=%d reset=%d\n",
                static_cast<const void *>(this), columns, bins,
                bufferReset ? 1 : 0);
            return;
        }
    }

    // Early hop change detection: activate canvas freeze BEFORE any
    // reset processing that might call invalidateCanvas().  The freeze
    // is for finer-hop zoom-in restarts, and for the zoom outs asked for,
    // which hold it only while an older picture fills the view (see
    // updateCanvasFillReadinessLocked): further out, preserving the old
    // centered image makes the view look stuck at 1.0 until almost the
    // full zoomed-out track has decoded.
    if (hopSize > 0
        && hopSize != m_precomputedHopSize
        && (m_precomputedHopSize <= 0 || hopSize < m_precomputedHopSize
            || resetRestartsForZoomLocked(trackToken, hopSize))
        && m_displayMode == 1
        && !m_canvas.isNull()) {
        m_zoomFillActive = true;
        m_seekFillActive = false;
    }
    // A restart that is not for the requested zoom yet, such as a session
    // for an earlier zoom: keep the previewed canvas on screen rather than
    // flash that data.  The freeze ends with data for the requested zoom.
    if (m_awaitingZoomData
        && columns > 0
        && hopSize > 0
        && (bufferReset || m_precomputedResetPending)
        && resetRestartsForZoomLocked(
            bufferReset || m_precomputedPendingResetTrackToken == 0
                ? trackToken
                : m_precomputedPendingResetTrackToken,
            hopSize)
        && hopSize != columnHopForZoomLocked(backendZoomForRequestLocked())
        && !m_canvas.isNull()
        && m_precomputedCanvasDisplayRight >= m_precomputedCanvasDisplayLeft) {
        m_zoomFillActive = true;
        m_seekFillActive = false;
    }

    // If this widget has no ring and receives data (not a reset), it was
    // created/recycled after the reset went to a different widget instance.
    // Apply an implicit reset so the widget can accept the arriving data.
    bool appliedImplicitReset = false;
    if (!bufferReset && columns > 0 && m_ringCapacity == 0 && !m_precomputedResetPending) {
        applyPrecomputedResetLocked(
            startIndex, bins, trackToken, generation, true, hopSize, m_displayMode == 1, 0);
        appliedImplicitReset = true;
        if (m_ringColumnBase) {
            // Where the session's columns start is unknown: the columns
            // left of these, which may come next, go where their column
            // puts them too.
            m_ringColumnBase = 0;
        }
    }

    bool appliedReset = false;
    // The first columns of the session a waiting reset starts, which came
    // under the gapless successor's token rather than the reset's: a session
    // that starts at the end of a track, as a rolling zoom's restart there
    // does, can have no whole column of it before it goes on into the next
    // file, whose rows complete its last interval (#714). Its generation
    // tells they are its columns: the reset starts them, and the token's
    // change is the gapless continuation it is (#742).
    const bool resetContinuesIntoSuccessor = m_precomputedResetPending
        && !bufferReset
        && generation != 0
        && generation == m_precomputedPendingResetGeneration
        && trackToken != 0
        && m_precomputedPendingResetTrackToken != 0
        && trackToken != m_precomputedPendingResetTrackToken;
    if (resetContinuesIntoSuccessor && columns <= 0) {
        // The successor's token alone, which the worker sends when the
        // track switches to it: the continuation waits for the columns,
        // which carry the token too, so that the reset comes first.
        return;
    }
    if (resetContinuesIntoSuccessor
        && m_awaitingZoomData
        && m_clockState.trackToken == trackToken
        && m_zoomClockEpoch == m_previousTrackClockState.epoch) {
        // The clock plays the successor already: the zoom's restart, which
        // went on into it, is of the playback the zoom was asked in, as
        // continueGaplessLocked has it, and keeps the history it previews.
        m_zoomClockEpoch = m_clockState.epoch;
    }

    // The analysis thread's reset, without a format, which ends the
    // session before the worker's own reset starts the next: on a refill
    // of the centered view, or when the session cannot read its file.
    const bool endsSession = bufferReset && columns <= 0 && bins <= 0;
    // A refill of the same track and settings keeps the ring's columns
    // until the worker's reset says which of them its session has room
    // for.
    const bool endsSessionKeepingColumns = endsSession
        && !clearHistoryOnReset
        && m_displayMode == 1
        && ringColumnsAddressedForLocked(trackToken);
    if (endsSessionKeepingColumns) {
        // Columns of the session it ends that are still on their way are
        // dropped, while those of the ring stay at the times of their own
        // until the worker's reset and the next session's columns come.
        m_awaitingWorkerReset = true;
        m_awaitingCenteredRefillReset = true;
        const bool hasCanvas = !m_canvas.isNull()
            && m_precomputedCanvasDisplayRight >= m_precomputedCanvasDisplayLeft;
        if (hasCanvas && !viewMovedLocked()) {
            // A view that follows the playhead to where the ring has no
            // columns yet keeps its picture until the playhead's arrive,
            // as after any seek (see below).
            m_seekFillActive = m_seekFillActive || !m_zoomFillActive;
            m_zoomFillActive = true;
        }
        FERROUS_SPECTROGRAM_LOGF(stderr,
            "[Qt-synthetic-keep@%p] ring kept, gate armed\n",
            static_cast<const void *>(this));
        lock.unlock();
        update();
        return;
    }
    if (endsSession) {
        // Immediate ring clear from a synthetic reset chunk (emitted by
        // the analysis thread on far seeks).  Clear the ring and block
        // all subsequent data until the worker's proper reset arrives.
        //
        // Preserve the old canvas across the seek in centered mode when
        // there's a valid image to show.  Without this, the display
        // goes fully black for ~100 ms while the decoder catches up
        // from (pos - margin) to the new playhead — very visible at
        // max zoom-in where the visible window is only a couple of
        // seconds wide.  The existing canvasFreeze machinery handles
        // the brief interval; readiness clears once the new session
        // has produced enough columns to cover the new display range.
        const bool preserveCanvasForSeek =
            !m_canvas.isNull()
            && m_displayMode == 1
            && m_precomputedCanvasDisplayRight
                >= m_precomputedCanvasDisplayLeft
            && m_precomputedTotalColumnsEstimate > 0
            && m_precomputedBinsPerColumn > 0;
        // Dropping the canvas drops the data it showed: the view awaits
        // the new session's columns from now on.
        const bool readyCleared = !preserveCanvasForSeek && m_precomputedReady;

        m_ringWriteSeq = 0;
        m_ringOldestSeq = 0;
        m_ringCapacity = 0;
        m_ring.clear();
        m_ringColumnId.clear();
        m_ringSequenceId.clear();
        m_ringTrackToken.clear();
        m_trackColumnToSeqByToken.clear();
        m_ringColumnBase.reset();
        m_renumberRingForHistory = false;
        ++m_ringGeneration;
        cancelPendingRasterLocked();
        m_precomputedMaxColumnIndex = -1;
        m_precomputedCanvasDirty = true;
        m_awaitingWorkerReset = true;
        // A centered refill's, which reached a view that cannot keep the
        // ring, as one that turned rolling: its session's columns still go
        // where their column puts them.
        m_awaitingCenteredRefillReset = !clearHistoryOnReset;

        if (preserveCanvasForSeek && viewMovedLocked()) {
            // A view the user moves, or one gliding back from there, is not
            // frozen: it goes on following the pointer or the playhead, its
            // canvas under the columns as they arrive, at the times of its
            // own (see keepCanvasAsBackdropLocked), and missing columns
            // drawn as missing.
            m_seekFillActive = false;
        } else if (preserveCanvasForSeek) {
            // Canvas, m_precomputedReady, and the stored display range
            // all stay as-is so the paint keeps rendering the old
            // image through canvasFreeze, until the playhead's columns
            // arrive, which the worker decodes first.  A zoom freeze it
            // interrupts waits for the whole view still.
            m_seekFillActive = m_seekFillActive || !m_zoomFillActive;
            m_zoomFillActive = true;
        } else {
            m_precomputedReady = false;
            publishViewFilledLocked(false);
            m_precomputedCanvasDisplayLeft = 0;
            m_precomputedCanvasDisplayRight = -1;
            invalidateCanvas();
        }
        FERROUS_SPECTROGRAM_LOGF(stderr,
            "[Qt-synthetic-clear@%p] ring wiped, gate armed, preserved=%d\n",
            static_cast<const void *>(this),
            preserveCanvasForSeek ? 1 : 0);
        lock.unlock();
        if (readyCleared) {
            emit precomputedReadyChanged();
        }
        update();
        return;
    } else if (bufferReset
        && columns <= 0
        && clearHistoryOnReset
        && bins > 0
        && startIndex == 0
        && m_displayMode == 1
        && trackToken != 0
        && m_precomputedTrackToken != 0
        && trackToken != m_precomputedTrackToken) {
        // Non-gapless track changes arrive first as metadata-only reset
        // chunks.  Deferring these like same-track seeks keeps the previous
        // track's per-pane render caches alive until the first data chunk,
        // so one stereo pane can visibly lag behind on track changes.
        const bool wasReady = m_precomputedReady;
        // The render zoom the old track's data is drawn at.
        const double renderZoomBefore = m_renderZoomLevel;

        m_zoomFillActive = false;
        applyPrecomputedResetLocked(startIndex, bins, trackToken, generation,
            clearHistoryOnReset, hopSize, m_displayMode == 1, 0);
        invalidateCanvas();
        m_precomputedResetPending = false;
        m_precomputedPendingResetStartIndex = 0;
        m_precomputedPendingResetBins = 0;
        m_precomputedPendingResetTrackToken = 0;
        m_precomputedPendingResetGeneration = 0;
        m_precomputedPendingResetClearHistory = false;
        m_precomputedPendingResetByColumn = false;
        m_precomputedReady = false;
        publishViewFilledLocked(false);
        m_precomputedBinsPerColumn = bins;
        m_precomputedFftSize = std::max(0, fftSize);
        if (totalEstimate > 0) {
            m_precomputedTotalColumnsEstimate = totalEstimate;
        }
        m_precomputedTrackFrames = trackFrames;
        m_precomputedEndColumn = std::max(0, endColumn);
        const bool rateChanged = adoptSessionRate();
        if (hopSize > 0) {
            m_precomputedHopSize = hopSize;
        }
        // The playhead follows the clock, which shows the new track.
        releasePositionHoldLocked(m_now());
        m_precomputedTrackToken = trackToken;
        m_precomputedLastRightCol = -1;
        m_precomputedLastDisplaySeq = -1;
        m_timeGridDirty = true;

        // The new track's default zoom, which the view resets to unless its
        // data is already the default's.
        const bool defaultChanged = refreshDefaultZoomLocked(true);
        const bool qtRenderNotAtDefault =
            std::abs(renderZoomBefore - defaultRenderZoomLocked(sampleRate)) > 0.001;
        const bool backendNotAtDefaultHop = hopSize > 0
            && hopSize != defaultZoomHopLocked(sampleRate);
        const bool needsZoomReset =
            qtRenderNotAtDefault || backendNotAtDefaultHop;
        const auto defaultZoom = static_cast<float>(m_defaultZoomLevel);

        if (needsZoomReset) {
            resetZoomToDefaultLocked();
            if (qtRenderNotAtDefault) {
                m_precomputedTotalColumnsEstimate = 0;
            }
            m_precomputedCanvasDirty = true;
            m_crosshairDirty = true;
            m_timeGridDirty = true;
        }

        lock.unlock();
        if (rateChanged) {
            emit sampleRateHzChanged();
        }
        if (defaultChanged) {
            publishDefaultZoomChange();
        }
        if (needsZoomReset) {
            emit zoomLevelChanged();
            emit zoomResetRequested();
            emit backendZoomRequested(defaultZoom);
        }
        if (wasReady) {
            emit precomputedReadyChanged();
        }
        update();
        return;
    } else if (bufferReset && columns <= 0) {
        // Delay the reset handoff until the first data-bearing post-seek
        // chunk arrives. Resetting on the metadata-only frame makes the
        // item repaint against an empty/new timeline before there is any
        // matching data, which shows up as a blank flash on backward seeks.
        // A reset that replaces one still waiting clears the history if
        // either does: the ring's columns are of the settings before both.
        m_precomputedPendingResetClearHistory = (clearHistoryOnReset && !resumesPlot)
            || (m_precomputedResetPending && m_precomputedPendingResetClearHistory);
        m_precomputedResetPending = true;
        m_precomputedPendingResetStartIndex = startIndex;
        m_precomputedPendingResetBins = bins;
        m_precomputedPendingResetTrackToken = trackToken;
        m_precomputedPendingResetGeneration = generation;
        // A session whose worker made the reset for a centered view, as a
        // centered refill's, places its columns by column whatever the view
        // is when the reset or its data comes: a switch to rolling mode
        // reaches this view before the worker (#625).
        m_precomputedPendingResetByColumn =
            m_displayMode == 1 || resetOfCenteredRefill || placedByColumn;
    } else if (bufferReset) {
        const int room = resumesPlot
            ? ringCapacityForLocked(sessionWidth, sampleRate, hopSize, bins, channelCount) : 0;
        applyPrecomputedResetLocked(startIndex, bins, trackToken, generation,
            clearHistoryOnReset && !resumesPlot, hopSize, m_displayMode == 1 || placedByColumn, room);
        m_precomputedResetPending = false;
        m_precomputedPendingResetStartIndex = 0;
        m_precomputedPendingResetBins = 0;
        m_precomputedPendingResetTrackToken = 0;
        m_precomputedPendingResetGeneration = 0;
        m_precomputedPendingResetClearHistory = false;
        m_precomputedPendingResetByColumn = false;
        appliedReset = true;
    } else if (m_precomputedResetPending
        && columns > 0
        && bins == m_precomputedPendingResetBins
        && (m_precomputedPendingResetTrackToken == 0
            || trackToken == 0
            || trackToken == m_precomputedPendingResetTrackToken
            || resetContinuesIntoSuccessor)
        && (m_precomputedPendingResetGeneration == 0
            || generation == 0
            || generation == m_precomputedPendingResetGeneration)) {
        FERROUS_SPECTROGRAM_LOGF(stderr,
            "[Qt-deferred-reset] pendingTok=%llu dataTok=%llu clear=%d writeSeqBefore=%lld\n",
            static_cast<unsigned long long>(m_precomputedPendingResetTrackToken),
            static_cast<unsigned long long>(trackToken),
            m_precomputedPendingResetClearHistory ? 1 : 0,
            static_cast<long long>(m_ringWriteSeq));
        applyPrecomputedResetLocked(
            m_precomputedPendingResetStartIndex,
            m_precomputedPendingResetBins,
            m_precomputedPendingResetTrackToken != 0
                ? m_precomputedPendingResetTrackToken
                : trackToken,
            m_precomputedPendingResetGeneration != 0
                ? m_precomputedPendingResetGeneration
                : generation,
            m_precomputedPendingResetClearHistory, hopSize,
            m_precomputedPendingResetByColumn,
            !m_precomputedPendingResetClearHistory
                    && ringMatchesFormatLocked(bins, channelCount, hopSize, sampleRate, fftSize)
                ? ringCapacityForLocked(sessionWidth, sampleRate, hopSize, bins, channelCount)
                : 0);
        m_precomputedResetPending = false;
        m_precomputedPendingResetStartIndex = 0;
        m_precomputedPendingResetBins = 0;
        m_precomputedPendingResetTrackToken = 0;
        m_precomputedPendingResetGeneration = 0;
        m_precomputedPendingResetClearHistory = false;
        m_precomputedPendingResetByColumn = false;
        appliedReset = true;
    }

    // A reset whose columns go on into the successor is applied first, as
    // if its own had come before theirs.
    const bool gaplessAfterReset = !appliedReset || resetContinuesIntoSuccessor;
    if (trackToken != 0
        && m_precomputedTrackToken != 0
        && trackToken != m_precomputedTrackToken
        && !bufferReset
        && gaplessAfterReset
        && !appliedImplicitReset) {
        // New track token — reset per-track max column index so it
        // reflects the new track's range, not the old one's.
        m_precomputedMaxColumnIndex = -1;

        // Gapless rolling transition: the successor's columns follow the
        // previous track's in the ring, so its position is shown with an
        // offset, in the ring's continuous coordinate space. The clock and
        // this data may report the new track in either order.
        if (m_displayMode == 0) {
            if (m_awaitingZoomData && m_zoomTrackToken == m_precomputedTrackToken) {
                m_zoomTrackToken = trackToken;
            }
            if (m_clockState.trackToken == trackToken) {
                continueGaplessLocked(m_now());
            } else {
                m_gaplessContinuationPending = true;
                m_gaplessContinuationRebased = false;
            }
        } else {
            // Centered mode: the new track uses 0-based coordinates, and
            // the playhead already follows the clock.
            releasePositionHoldLocked(m_now());
        }
        m_precomputedLastRightCol = -1;
        m_precomputedLastDisplaySeq = -1;
        m_timeGridDirty = true;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
        m_debugLastTransitionFeedAt = m_now();
        {
            const qint64 validCount = std::max<qint64>(0, m_ringWriteSeq - m_ringOldestSeq);
            FERROUS_SPECTROGRAM_LOGF(
                stderr,
                "[Qt-gapless-transition] chIdx=%d oldTok=%llu newTok=%llu startIdx=%d "
                "ringWriteSeq=%lld epoch=%lld anchor=%.3f offset=%.3f "
                "ringValid=%lld/%d totalEst=%d\n",
                channelIndex,
                static_cast<unsigned long long>(m_precomputedTrackToken),
                static_cast<unsigned long long>(trackToken),
                startIndex,
                static_cast<long long>(m_ringWriteSeq),
                static_cast<long long>(m_rollingEpoch),
                m_positionSeconds,
                m_gaplessPositionOffset,
                static_cast<long long>(validCount), m_ringCapacity,
                m_precomputedTotalColumnsEstimate);
        }
#endif
    }

    // Detect track change before updating the stored token.
    // Gapless transitions set isGaplessTrackChange; non-gapless set isTrackChange.
    const bool isGaplessTrackChange =
        trackToken != 0
        && m_precomputedTrackToken != 0
        && trackToken != m_precomputedTrackToken
        && !bufferReset && gaplessAfterReset && !appliedImplicitReset;
    // Centered same-track seeks outside the current window restart the
    // worker with the SAME track token but a non-zero start column.
    // Fresh SpectrogramItem instances can miss the prior synthetic clear,
    // so m_precomputedTrackToken may still be 0 when that first data-bearing
    // reset chunk lands. Treat only 0-based resets as real track changes;
    // otherwise a same-track seek at max zoom-out gets misclassified as a
    // fresh-track backend/hop desync and forces zoom back to 1.0.
    const bool isTrackChange = appliedReset
        && !resetContinuesIntoSuccessor
        && startIndex == 0
        && trackToken != 0
        && (m_precomputedTrackToken == 0 || trackToken != m_precomputedTrackToken);

    if (trackToken != 0 && !(bufferReset && columns <= 0)) {
        m_precomputedTrackToken = trackToken;
    }

    // The bin count and FFT size describe the ring's columns, which the
    // projection reads. A reset still waiting for its data leaves the ring
    // as it is, so they stay the ring's until the reset is applied; the
    // reset's own bin count waits with it.
    const bool resetAwaitsData = bufferReset && columns <= 0 && m_precomputedResetPending;
    if (!resetAwaitsData || m_ringCapacity == 0) {
        m_precomputedBinsPerColumn = bins;
        m_precomputedFftSize = bins > 0 ? std::max(0, fftSize) : 0;
    }
    // Accept the latest estimate for the active session.  Same-hop
    // increases are legitimate for raw-surround files: the worker can
    // start with a fallback/header estimate, then raise it once a
    // duration re-query succeeds or once decoding proves the fallback
    // too small.  Rejecting those updates leaves Qt stuck on the stale
    // shorter length, which tightens minimumZoomLevel and clamps
    // centered-mode displayRight/seek math before the actual EOF.
    //
    // Stale-session chunks are filtered above by token/reset gating, and
    // finalize chunks still take the dedicated shrink-only path.
    if (totalEstimate > 0) {
        m_precomputedTotalColumnsEstimate = totalEstimate;
    }
    m_precomputedTrackFrames = trackFrames;
    m_precomputedEndColumn = std::max(0, endColumn);

    // Only update rate/hop from chunks that carry actual column data.
    const bool rateChanged = columns > 0 && adoptSessionRate();
    if (columns > 0) {
        if (appliedReset || appliedImplicitReset) {
            m_precomputedFrequencyCap = m_frequencyCap;
        }
        if (hopSize > 0) {
            m_precomputedHopSize = hopSize;
        }
        // Apply deferred visual zoom when backend recalculation data arrives.
        // The render zoom is deferred in setZoomLevel() to avoid showing an
        // interpolated intermediate.  Instead of applying immediately, we
        // enter a "zoom fill" state: the old frame stays on screen while
        // the backend streams enough data to cover the visible window.
        // When enough columns have arrived, the render zoom is applied and
        // the canvas is rebuilt with complete data — no left-to-right fill.
        if (m_awaitingZoomData && (appliedReset || appliedImplicitReset)) {
            // Only data at the requested zoom's hop ends the wait.  Other
            // data is from before the backend restarted for it: a session
            // for an earlier zoom, or a restart for another reason (e.g. a
            // width change) while the request waited for the debounce.
            const bool dataIsForZoom =
                m_precomputedHopSize == columnHopForZoomLocked(backendZoomForRequestLocked());
            if (dataIsForZoom) {
                m_awaitingZoomData = false;
            }
            // Snap renderZoomLevel so effectiveZoom = renderZoom × hop / ref
            // equals exactly 1.0.  Without this snap, hop rounding at
            // non-power-of-2 zoom levels (e.g. zoom=3.815 → hop=268 →
            // effectiveZoom=0.998) causes the advance path to fail,
            // forcing 42ms full rebuilds every frame.  Data for another
            // zoom is drawn at its own zoom, so the preview can scale it.
            // Data for the zoom is drawn at the zoom the backend decodes
            // it at, which reckons the centered view's window with it: a
            // zoom close to its last one leaves it at that one.
            m_renderZoomLevel = renderZoomForHopLocked(
                m_precomputedHopSize, dataIsForZoom ? backendZoomForRequestLocked() : 1.0);
            m_crosshairDirty = true;
        }
        if (appliedReset && !resetContinuesIntoSuccessor) {
            // The worker's data for the new position has arrived, so the
            // playhead follows the clock again. Columns that go on into a
            // gapless successor leave the playhead to the continuation,
            // which has placed it.
            const auto now = m_now();
            releasePositionHoldLocked(now);
            if (m_displayMode == 0
                && m_playing
                && m_precomputedSampleRateHz > 0
                && m_precomputedHopSize > 0) {
                // Unless the data is for a track or position the clock does
                // not show yet: then the playhead starts from the data until
                // the clock catches up.
                const double dataStartSeconds =
                    static_cast<double>(startIndex * m_precomputedHopSize)
                    / static_cast<double>(m_precomputedSampleRateHz);
                const bool otherTrack = m_clockState.trackToken != 0
                    && trackToken != 0
                    && m_clockState.trackToken != trackToken;
                const bool otherPosition =
                    std::abs(m_clockState.positionAt(monotonicNs(now)) - dataStartSeconds)
                    >= kPositionJumpHoldThresholdSeconds;
                if (otherTrack || otherPosition) {
                    PlaybackClockState dataStart;
                    dataStart.anchorSeconds = dataStartSeconds;
                    dataStart.anchorNs = monotonicNs(now);
                    dataStart.rate = m_clockState.advancing() ? 1.0 : 0.0;
                    // The data's track, which the view shows meanwhile.
                    dataStart.trackToken = trackToken != 0 ? trackToken : m_clockState.trackToken;
                    holdPositionLocked(dataStart, 0.0, now);
                    m_positionSeconds = dataStartSeconds;
                }
            }
        }
    }

    // Dynamically size the ring buffer based on widget width and display mode.
    if (columns > 0 && bins > 0) {
        // The ring holds this view, and what the session decodes ahead,
        // for the width it decodes for, which each chunk carries: the
        // width the session started at, or a wider one it grew to while
        // it ran. After a view shrinks, as when the fullscreen viewer
        // closes, the session can still be decoding for the wider view,
        // and a reset within it (a seek) must not leave a ring narrower
        // than that. The ring grows as either does, and its next reset
        // sizes it for the session then.
        const int neededCapacity = ringCapacityForLocked(sessionWidth,
            m_precomputedSampleRateHz, m_precomputedHopSize, bins, channelCount);

        // Check if we need to (re)allocate: either more columns, or
        // columns of another bin count (an FFT size or band switch), which
        // the ring's columns cannot hold side by side.
        const bool mustRealloc =
            bins != m_ring.bins()
            || neededCapacity > m_ringCapacity;

        if (mustRealloc) {
            SpectrogramRingStorage newRing;
            newRing.allocate(neededCapacity, bins);
            std::vector<qint32> newColId(
                static_cast<size_t>(neededCapacity), -1);
            std::vector<qint64> newSeqId(
                static_cast<size_t>(neededCapacity), -1);
            std::vector<quint64> newTrackToken(
                static_cast<size_t>(neededCapacity), 0);
            QHash<quint64, QHash<qint32, qint64>> newTrackColumnToSeqByToken;

            // Copy existing valid columns by write sequence so rolling
            // history stays contiguous after growth.
            const bool binsMatch =
                m_ringCapacity > 0
                && m_ring.bins() == bins;
            if (binsMatch
                && !m_ringColumnId.empty()
                && !m_ringSequenceId.empty()
                && !m_ringTrackToken.empty()) {
                for (qint64 seq = m_ringOldestSeq; seq < m_ringWriteSeq; ++seq) {
                    const int oldSlot = static_cast<int>(seq % m_ringCapacity);
                    if (oldSlot < 0 || oldSlot >= m_ringCapacity) {
                        continue;
                    }
                    if (m_ringSequenceId[static_cast<size_t>(oldSlot)] != seq) {
                        continue;
                    }
                    const qint32 trackCol = m_ringColumnId[static_cast<size_t>(oldSlot)];
                    const quint64 token = m_ringTrackToken[static_cast<size_t>(oldSlot)];
                    if (trackCol < 0) {
                        continue;
                    }
                    const int newSlot = static_cast<int>(seq % neededCapacity);
                    const quint8 *source = m_ring.column(oldSlot);
                    quint8 *destination = newRing.writableColumn(newSlot);
                    if (source == nullptr || destination == nullptr) {
                        continue;
                    }
                    memcpy(destination, source, static_cast<size_t>(bins));
                    newColId[static_cast<size_t>(newSlot)] = trackCol;
                    newSeqId[static_cast<size_t>(newSlot)] = seq;
                    newTrackToken[static_cast<size_t>(newSlot)] = token;
                    newTrackColumnToSeqByToken[token].insert(trackCol, seq);
                }
            }
            m_ring = std::move(newRing);
            m_ringColumnId = std::move(newColId);
            m_ringSequenceId = std::move(newSeqId);
            m_ringTrackToken = std::move(newTrackToken);
            m_trackColumnToSeqByToken = std::move(newTrackColumnToSeqByToken);
            m_ringCapacity = neededCapacity;
        }
        if (m_renumberRingForHistory && m_ringCapacity > 0) {
            m_renumberRingForHistory = false;
            if (m_displayMode == 0) {
                renumberRingForRollingHistoryLocked();
            }
        }
    }

    // Write columns into the ring buffer.
    if (columns > 0 && m_ringCapacity > 0) {
        m_ringChannelCount = channelCount;
        const int stridePerColumn = channelCount * bins;
        const int channelOffset = channelIndex * bins;
        const auto *srcData =
            reinterpret_cast<const char *>(data.constData());
        const quint64 effectiveTrackToken =
            trackToken != 0 ? trackToken : m_precomputedTrackToken;
        // The history a rolling view shows, left of the session's first
        // column, can come while the view is centered: the worker goes on
        // with one it began while the view was rolling (#688). Numbered a
        // capacity on, as after a switch to rolling mode, the ring has room
        // for it too, and keeps it for the next switch.
        if (ringColumnsAddressedForLocked(effectiveTrackToken)
            && startIndex < *m_ringColumnBase) {
            renumberRingForRollingHistoryLocked();
        }
        auto activeTokenIt = m_trackColumnToSeqByToken.find(effectiveTrackToken);
        if (activeTokenIt == m_trackColumnToSeqByToken.end()) {
            activeTokenIt = m_trackColumnToSeqByToken.insert(
                effectiveTrackToken,
                QHash<qint32, qint64>{});
        }
        activeTokenIt->reserve(activeTokenIt->size() + columns);
        // A centered session's columns may arrive out of order: the
        // playhead's first, then those left of it; and after a switch to
        // rolling mode, those left of its first.
        const bool columnAddressed = m_ringColumnBase
            && (m_ringColumnToken == 0 || effectiveTrackToken == m_ringColumnToken);
        const bool columnAddressedForTrack = columnAddressed && m_ringColumnToken != 0;
        const qint64 oldestBefore = m_ringOldestSeq;

        for (int col = 0; col < columns; ++col) {
            const int srcOff = col * stridePerColumn + channelOffset;
            if (srcOff + bins > totalDataSize) {
                break;
            }
            const qint32 trackCol = static_cast<qint32>(startIndex + col);
            if (trackCol < 0) {
                continue;
            }
            qint64 seq = m_ringWriteSeq;
            if (columnAddressed && trackCol >= *m_ringColumnBase) {
                seq = static_cast<qint64>(trackCol) - *m_ringColumnBase;
                if (seq < m_ringWriteSeq - m_ringCapacity) {
                    // Further left than the ring reaches from its newest
                    // column: it would drop a column to the right of it.
                    continue;
                }
            } else if (columnAddressedForTrack
                || (m_displayMode == 0 && trackCol <= m_precomputedMaxColumnIndex)) {
                // A ring of its track's columns by their column has no place
                // for one further left than it reaches, nor has a rolling
                // ring in the order its columns came for one of its track
                // before its newest, such as the history a session sends a
                // view it took for centered: it would show as the newest.
                continue;
            }
            const int slot = static_cast<int>(seq % m_ringCapacity);
            if (!m_ringSequenceId.empty()) {
                const qint64 previousSeq = m_ringSequenceId[static_cast<size_t>(slot)];
                if (previousSeq >= m_ringOldestSeq && previousSeq < m_ringWriteSeq) {
                    const qint32 previousTrackCol = m_ringColumnId[static_cast<size_t>(slot)];
                    const quint64 previousToken = !m_ringTrackToken.empty()
                        ? m_ringTrackToken[static_cast<size_t>(slot)]
                        : 0;
                    if (previousTrackCol >= 0) {
                        auto tokenIt = m_trackColumnToSeqByToken.find(previousToken);
                        if (tokenIt != m_trackColumnToSeqByToken.end()
                            && tokenIt->value(previousTrackCol, -1) == previousSeq) {
                            tokenIt->remove(previousTrackCol);
                            if (tokenIt != activeTokenIt && tokenIt->isEmpty()) {
                                m_trackColumnToSeqByToken.erase(tokenIt);
                                // QHash::erase() can relocate buckets while
                                // repairing the probe chain, invalidating
                                // iterators to entries that were not erased.
                                activeTokenIt =
                                    m_trackColumnToSeqByToken.find(effectiveTrackToken);
                            }
                        }
                    }
                }
            }
            if (quint8 *destination = m_ring.writableColumn(slot)) {
                memcpy(destination, srcData + srcOff, static_cast<size_t>(bins));
            }
            m_ringColumnId[static_cast<size_t>(slot)] = trackCol;
            if (!m_ringSequenceId.empty()) {
                m_ringSequenceId[static_cast<size_t>(slot)] = seq;
            }
            if (!m_ringTrackToken.empty()) {
                m_ringTrackToken[static_cast<size_t>(slot)] = effectiveTrackToken;
            }
            activeTokenIt->insert(trackCol, seq);
            if (trackCol > m_precomputedMaxColumnIndex) {
                m_precomputedMaxColumnIndex = trackCol;
            }
            m_ringWriteSeq = std::max(m_ringWriteSeq, seq + 1);
        }
        const qint64 reach = std::max<qint64>(0, m_ringWriteSeq - m_ringCapacity);
        if (columnAddressed && m_displayMode == 0) {
            // A rolling view shows the ring's columns from its oldest on,
            // which run without gaps: the history left of them joins them
            // once its columns reach them.
            m_ringOldestSeq = std::max(m_ringOldestSeq, reach);
            while (m_ringOldestSeq > reach) {
                const qint64 previous = m_ringOldestSeq - 1;
                const auto slot = static_cast<size_t>(previous % m_ringCapacity);
                if (m_ringSequenceId[slot] != previous || m_ringColumnId[slot] < 0) {
                    break;
                }
                m_ringOldestSeq = previous;
            }
            if (m_ringOldestSeq < oldestBefore) {
                m_precomputedCanvasDirty = true;
            }
        } else {
            m_ringOldestSeq = reach;
        }
        FERROUS_SPECTROGRAM_LOGF(stderr,
            "[Qt-ring] tok=%llu writeSeq=%lld oldestSeq=%lld cap=%d valid=%lld maxCol=%d\n",
            static_cast<unsigned long long>(trackToken),
            static_cast<long long>(m_ringWriteSeq),
            static_cast<long long>(m_ringOldestSeq),
            m_ringCapacity,
            static_cast<long long>(m_ringWriteSeq - m_ringOldestSeq),
            static_cast<int>(m_precomputedMaxColumnIndex));
    }

    const bool wasReady = m_precomputedReady;
    m_precomputedReady =
        m_precomputedTotalColumnsEstimate > 0
        && m_precomputedBinsPerColumn > 0;

    m_precomputedLastRightCol = -1;

    // A canvas drawn at another hop or zoom, such as the frozen preview of
    // an earlier zoom, has no place for this data's columns: writing them
    // in would mix time scales.  It is rebuilt once the freeze ends.
    const double chunkColumnsPerSecond = m_precomputedHopSize > 0
        ? static_cast<double>(m_precomputedSampleRateHz)
            / static_cast<double>(m_precomputedHopSize)
        : 0.0;
    const bool canvasDrawnFromThisData =
        std::abs(m_precomputedCanvasZoomLevel - canvasZoomLocked()) < 0.001
        && (m_precomputedCanvasColumnsPerSecond <= 0.0
            || std::abs(m_precomputedCanvasColumnsPerSecond - chunkColumnsPerSecond)
                <= 1e-9 * chunkColumnsPerSecond);
    if (!isVisible() || (window() != nullptr && !window()->isVisible())) {
        m_precomputedCanvasDirty = true;
    } else if (m_displayMode == 1
        && m_precomputedCanvasDisplayRight >= m_precomputedCanvasDisplayLeft
        && !m_canvas.isNull()
        && m_precomputedBinsPerColumn > 0
        && !canvasDrawnFromThisData) {
        if (!m_zoomFillActive) {
            m_precomputedCanvasDirty = true;
        }
    } else if (m_displayMode == 1
        && m_precomputedCanvasDisplayRight >= m_precomputedCanvasDisplayLeft
        && !m_canvas.isNull()
        && m_precomputedBinsPerColumn > 0) {
        // Centered mode with existing canvas: draw new columns in-place
        // using the same column-to-pixel mapping as the rasterization.
        // This avoids full rasterizations while the growing edge fills
        // in during initial decode. A rasterization in progress draws
        // these columns in once it arrives.
        if (columns > 0) {
            drawCenteredColumnsInPlaceLocked(
                startIndex, static_cast<qint64>(startIndex) + columns - 1,
                canvasZoomLocked());
        }
    } else if (m_displayMode == 0
        && m_precomputedCanvasDisplayRight >= m_precomputedCanvasDisplayLeft) {
        // Rolling mode with existing canvas: the advance path handles
        // new data incrementally.  Avoid forcing a full rebuild on every
        // chunk, which is the primary cause of FPS drops during playback.
    } else {
        // No canvas range yet (first data after reset) — force build.
        m_precomputedCanvasDirty = true;
    }

    updateCanvasFillReadinessLocked();

    // The track's default zoom: of a new track, or of this one once its
    // length is known, or at the clock's length of the track a rolling
    // view goes on to gaplessly, whose data does not tell it. A chunk
    // without columns, such as a reset that waits for its data, does not
    // describe the ring's track yet.
    const bool rollingGapless = m_displayMode == 0 && isGaplessTrackChange;
    const bool defaultChanged = columns > 0
        && refreshDefaultZoomLocked((isTrackChange || isGaplessTrackChange) && !rollingGapless);

    // Reset zoom to the default on any track change (gapless or
    // user-initiated). Check m_renderZoomLevel (not m_zoomLevel) because in
    // multi-channel layouts the first pane's signal may have already set
    // m_zoomLevel to the default on this pane via QML, but
    // m_renderZoomLevel is still at the old value and m_awaitingZoomData
    // still needs clearing.
    //
    // Also reset when the arriving chunk's hop size is not the default
    // zoom's: this catches the case where the SpectrogramItem
    // instance is fresh (channel-count change tore down the previous
    // widgets) so m_renderZoomLevel defaults to 1.0 even though the
    // backend persisted a non-default zoom from the previous track.
    // Without this, Qt renders at effectiveZoom = 1.0 × hop / refHop
    // (= 0.0625 at hop=64), the visible window inflates to thousands of
    // cols, and the right side of the widget stays un-backed while the
    // previous canvas smears through the gap.
    const bool qtRenderNotAtDefault =
        std::abs(m_renderZoomLevel - defaultRenderZoomLocked(sampleRate)) > 0.001;
    const bool backendNotAtDefaultHop = hopSize > 0
        && hopSize != defaultZoomHopLocked(sampleRate);
    // A rolling view goes on through a gapless transition at its zoom; one
    // deeper than the new track allows comes back within its limit with the
    // new default (publishDefaultZoomChange).
    const bool preserveRollingGaplessZoom = rollingGapless;
    const bool resetForTrackTransition =
        isTrackChange || (isGaplessTrackChange && !preserveRollingGaplessZoom);
    const bool needsZoomReset =
        resetForTrackTransition
        && (qtRenderNotAtDefault || backendNotAtDefaultHop);
    const auto defaultZoom = static_cast<float>(m_defaultZoomLevel);
    if (needsZoomReset) {
        resetZoomToDefaultLocked();
        // Clear the estimate only when Qt's render zoom was actually
        // changing.  The pre-reset estimate came from a different zoom's
        // decimation and would otherwise be stale.  If we're only
        // syncing the backend (Qt already at default zoom on a fresh
        // instance), the estimate that just arrived is the correct one
        // for the new track — don't discard it.
        if (qtRenderNotAtDefault) {
            m_precomputedTotalColumnsEstimate = 0;
        }
        m_precomputedCanvasDirty = true;
        m_crosshairDirty = true;
        m_timeGridDirty = true;
    }

    const bool readyChanged = m_precomputedReady != wasReady;
    // Columns the decoder sends ahead of the playhead show only once
    // playback reaches them, in frames the last one has already asked for.
    const bool leavesLastFrame = !bufferReset
        && !appliedReset
        && !appliedImplicitReset
        && !needsZoomReset
        && !readyChanged
        && chunkLeavesLastFrameLocked(shownBefore, firstWrittenSeq, startIndex, maxColumnBefore);

    // Unlock before emitting signals — the QML handlers may call
    // setZoomLevel which re-acquires the mutex.
    lock.unlock();

    if (rateChanged) {
        emit sampleRateHzChanged();
    }
    if (defaultChanged) {
        // The view's owner follows the default unless the user zoomed: a
        // zoom to it, as the wheel's, once a track's length is known.
        publishDefaultZoomChange();
    }
    if (needsZoomReset) {
        emit zoomLevelChanged();
        emit zoomResetRequested();
        // Tell the backend to restart at the default zoom.  The QML
        // handler for zoomResetRequested sets the zoom property to the
        // default, but setZoomLevel() is then a no-op because the reset
        // above already set m_zoomLevel.  Without this explicit signal the
        // backend continues at the old zoom level.
        emit backendZoomRequested(defaultZoom);
    }
    if (readyChanged) {
        emit precomputedReadyChanged();
    }
    if (!leavesLastFrame) {
        ++m_dataFrameRequests;
        update();
    }
}

SpectrogramItem::ShownDataState SpectrogramItem::shownDataStateLocked() const {
    ShownDataState state;
    state.totalColumnsEstimate = m_precomputedTotalColumnsEstimate;
    state.endColumn = m_precomputedEndColumn;
    const double columnsPerSecond = m_precomputedHopSize > 0
        ? static_cast<double>(m_precomputedSampleRateHz) / static_cast<double>(m_precomputedHopSize)
        : 0.0;
    const CenteredColumns columns = centeredColumnsLocked();
    state.tailLooksFinal = centeredDecodedTailLooksFinal(
        columns.maxColCount, columns.end, columnsPerSecond);
    state.ready = m_precomputedReady;
    state.canvasDirty = m_precomputedCanvasDirty;
    state.trackToken = m_precomputedTrackToken;
    state.ringGeneration = m_ringGeneration;
    state.rollingEpoch = m_rollingEpoch;
    state.hopSize = m_precomputedHopSize;
    state.sampleRateHz = m_precomputedSampleRateHz;
    state.binsPerColumn = m_precomputedBinsPerColumn;
    state.fftSize = m_precomputedFftSize;
    state.zoomFillActive = m_zoomFillActive;
    state.awaitingZoomData = m_awaitingZoomData;
    state.resetPending = m_precomputedResetPending;
    return state;
}

bool SpectrogramItem::chunkLeavesLastFrameLocked(const ShownDataState &before,
    qint64 firstSeq,
    qint64 firstColumn,
    qint64 maxColumnBefore) const {
    // Only while the last frame has asked for its next one itself, and
    // only when the chunk changes nothing but columns after it.
    if (!m_playing || !m_idleView.valid || m_precomputedCanvasDirty
        || m_idleView.rolling != (m_displayMode == 0)
        || !(shownDataStateLocked() == before)) {
        return false;
    }
    if (m_idleView.rolling) {
        // The ring drops its oldest columns as it takes new ones.
        return firstSeq > m_idleView.shownRight && m_ringOldestSeq <= m_idleView.shownLeft;
    }
    // Near the end of the track, a centered view ends where the decoding
    // does: any column further moves it.
    if (before.tailLooksFinal && m_precomputedMaxColumnIndex != maxColumnBefore) {
        return false;
    }
    return firstColumn > m_idleView.shownRight;
}

QColor SpectrogramItem::prismColor(double hz, double range) const {
    const auto rgb = ferrous_ffi_spectral_prism(static_cast<float>(hz));
    const auto component = [range](quint32 value) {
        return pairIntensity(static_cast<int>(value & 255U), range);
    };
    return QColor(component(rgb), component(rgb >> 8), component(rgb >> 16));
}

void SpectrogramItem::discardSavedPlotsLocked() {
    for (auto &plot : m_savedPlots) {
        if (plot) {
            spectrogramRasterPool().start([old = std::move(plot)]() {});
        }
    }
}

void SpectrogramItem::joinChannelView(SpectrogramItem *first) {
    if (!first || first == this) return;
    {
        std::scoped_lock lock(m_stateMutex, first->m_stateMutex);
        // The channel joins the same play, even if its first reset starts
        // at column zero. Reject generations the first lane has left behind.
        m_precomputedTrackToken = first->m_precomputedTrackToken;
        m_precomputedCommittedGeneration = first->m_precomputedCommittedGeneration;
        m_lastBackendZoom = first->m_lastBackendZoom;
        // Let the zoom binding pick up a stretched default before the
        // first columns arrive. There may be no further restart at that hop.
        if (m_defaultZoomLevel == first->m_defaultZoomLevel) return;
        m_defaultZoomLevel = first->m_defaultZoomLevel;
    }
    publishDefaultZoomChange();
}

void SpectrogramItem::setSpectralPlot(quint32 tag, bool perChannel) {
    QMutexLocker lock(&m_stateMutex);
    if (m_spectralPlot == tag) {
        return;
    }
    const bool wasReady = m_precomputedReady;
    const int oldRate = m_sampleRateHz;
    const auto token = m_precomputedTrackToken;
    const auto generation = m_precomputedCommittedGeneration;
    const bool currentTrack = token != 0 && (!m_clockState.trackToken || token == m_clockState.trackToken);
    const auto slot = [](quint32 plot) -> size_t {
        return plot == 0 ? 0 : (plot & 255U) == 2 ? 1 : 2;
    };
    auto &active = static_cast<SpectrogramColumns &>(*this);
    // A restart counts columns from the playing file, not a continuous
    // gapless timeline. Never give a previous play's history to a new one.
    if (currentTrack && wasReady && m_ringCapacity > 0 && m_ringChannelCount == 1
        && !m_gaplessContinuationPending && m_gaplessPositionOffset == 0
        && m_precomputedFrequencyCap == m_frequencyCap
        && (!m_precomputedFftSize || m_precomputedFftSize == m_analysisFftSize)) {
        auto &saved = m_savedPlots[slot(m_spectralPlot)];
        saved = std::make_unique<SpectrogramColumns>(std::move(active));
    }
    clearPrecomputedLocked();
    m_spectralPlot = tag;
    m_precomputedTrackToken = token;
    m_precomputedCommittedGeneration = generation;
    auto saved = std::move(m_savedPlots[slot(tag)]);
    // The downmix cannot stand in for the first of several channels.
    if (saved && currentTrack && (tag != 0 || !perChannel)
        && saved->m_spectralPlot == tag && saved->m_precomputedTrackToken == token
        && saved->m_precomputedHopSize == columnHopForZoomLocked(backendZoomForRequestLocked())) {
        active = std::move(*saved);
        m_precomputedReady = true;
        m_sampleRateHz = m_precomputedSampleRateHz;
        m_renderZoomLevel = renderZoomForZoomLocked(backendZoomForRequestLocked());
        // The worker starts a fresh generation for this plot. Its reset
        // decides whether the restored columns can stay through the refill.
        m_awaitingWorkerReset = true;
        m_awaitingCenteredRefillReset = false;
    } else if (saved) {
        spectrogramRasterPool().start([old = std::move(saved)]() {});
    }
    invalidateMapping();
    m_freqGridDirty = true;
    m_crosshairDirty = true;
    const bool readyChanged = wasReady != m_precomputedReady;
    const bool rateChanged = oldRate != m_sampleRateHz;
    lock.unlock();
    setColumnsShown(false);
    if (readyChanged) {
        emit precomputedReadyChanged();
    }
    if (rateChanged) {
        emit sampleRateHzChanged();
    }
    update();
}

void SpectrogramItem::clearPrecomputed() {
    QMutexLocker lock(&m_stateMutex);
    const bool wasReady = m_precomputedReady;
    const int oldRate = m_sampleRateHz;
    discardSavedPlotsLocked();
    clearPrecomputedLocked();
    const bool rateChanged = oldRate != m_sampleRateHz;
    lock.unlock();
    if (wasReady) {
        emit precomputedReadyChanged();
    }
    if (rateChanged) {
        emit sampleRateHzChanged();
    }
    update();
}

void SpectrogramItem::clearPrecomputedLocked() {
    FERROUS_SPECTROGRAM_LOGF(stderr, "[Qt-clearPrecomputed] ringCap=%d ready=%d\n",
        m_ringCapacity, m_precomputedReady ? 1 : 0);
    dropCenteredSuccessorLocked();
    m_ring.clear();
    ++m_ringGeneration;
    m_ringColumnId.clear();
    m_ringSequenceId.clear();
    m_ringTrackToken.clear();
    m_trackColumnToSeqByToken.clear();
    m_ringColumnBase.reset();
    m_renumberRingForHistory = false;
    m_ringCapacity = 0;
    m_ringOldestSeq = 0;
    m_ringWriteSeq = 0;
    m_trackEpochSeq = 0;
    m_rollingEpoch = 0;
    m_precomputedMaxColumnIndex = -1;
    m_precomputedCommittedToken = 0;
    m_precomputedBinsPerColumn = 0;
    m_precomputedFftSize = 0;
    m_precomputedTrackFrames = 0;
    m_precomputedEndColumn = 0;
    // Don't zero m_precomputedTotalColumnsEstimate here — it represents
    // the track length and should persist across resets. Zeroing it
    // creates a window where the worker's doubled estimate bypasses
    // the inflation filter in feedPrecomputedChunk.
    m_precomputedResetPending = false;
    m_precomputedPendingResetStartIndex = 0;
    m_precomputedPendingResetBins = 0;
    m_precomputedPendingResetTrackToken = 0;
    m_precomputedPendingResetGeneration = 0;
    m_precomputedPendingResetClearHistory = false;
    m_precomputedPendingResetByColumn = false;
    m_precomputedSessionGeneration = 0;
    m_precomputedCommittedGeneration = 0;
    m_precomputedLastRightCol = -1;
    m_precomputedLastDisplaySeq = -1;
    m_precomputedTrackToken = 0;
    m_awaitingZoomData = false;
    m_zoomFillActive = false;
    m_seekFillActive = false;
    // The zoom data for the zoom on screen is drawn at, as the backend
    // reckons it (ferrous_ffi_spectrogram_render_zoom): at the zoom the
    // backend decodes at.
    m_renderZoomLevel = renderZoomForZoomLocked(backendZoomForRequestLocked());
    m_streamOrigin += m_gaplessPositionOffset;
    m_gaplessPositionOffset = 0.0;
    m_gaplessContinuationPending = false;
    m_gaplessContinuationRebased = false;
    m_positionJumpHoldActive = false;
    m_positionJumpHoldUntilNs = 0;
    m_timeGridDirty = true;
    // Without the session's columns, playback's rate stands in again.
    m_precomputedSampleRateKnown = false;
    const bool rateChanged = m_sampleRateHz != m_playbackSampleRateHz;
    if (rateChanged) {
        m_sampleRateHz = m_playbackSampleRateHz;
        invalidateMapping();
        m_freqGridDirty = true;
        m_crosshairDirty = true;
    }
    m_precomputedReady = false;
    publishViewFilledLocked(false);
    invalidateCanvas();
}

bool SpectrogramItem::resetRestartsForZoomLocked(quint64 trackToken, int hopSize) const {
    if (!m_awaitingZoomData
        || hopSize <= 0
        || (trackToken != 0 && m_zoomTrackToken != 0 && trackToken != m_zoomTrackToken)
        || m_clockState.epoch != m_zoomClockEpoch) {
        return false;
    }
    return hopSize == columnHopForZoomLocked(backendZoomForRequestLocked())
        || std::find(m_zoomRequestHops.begin(), m_zoomRequestHops.end(), hopSize)
            != m_zoomRequestHops.end();
}

void SpectrogramItem::applyPrecomputedResetLocked(
    int startIndex,
    int bins,
    quint64 trackToken,
    quint64 generation,
    bool clearHistoryOnReset,
    int hopSize,
    bool byColumn,
    int keptColumnsRoom) {
    // Decided before anything of the reset changes what it looks at.
    const bool restartsForZoom = resetRestartsForZoomLocked(trackToken, hopSize);
    // A zoom's restart of a gapless successor whose data has come, while
    // the clock still plays the track before it: the history goes on, and
    // so does the continuation, which the clock's new track completes.
    const bool continuesGapless = restartsForZoom
        && m_gaplessContinuationPending
        && (trackToken == 0 || trackToken == m_precomputedTrackToken);
    if (generation != 0) {
        m_precomputedSessionGeneration = generation;
        m_precomputedCommittedGeneration = std::max(m_precomputedCommittedGeneration, generation);
    }
    // Whether the times of the columns stay as they are: not when a gapless
    // track's offset starts over at the reset.
    const bool keepsTimes = m_gaplessPositionOffset == 0.0 && !continuesGapless;
    // A session that decodes the view the user moved, or one gliding back,
    // of the same track: what is drawn stands in for its columns until they
    // arrive, at the times of its own, as for a zoom.
    const bool decodesMovedView = byColumn
        && m_displayMode == 1
        && trackToken != 0
        && trackToken == m_precomputedTrackToken
        && viewMovedLocked();
    if (!restartsForZoom && !decodesMovedView) {
        // Older data stands in only for a zoom's: after a seek or a track
        // change, of other times or another track, it goes, with what is
        // being drawn of it.
        invalidateBackdropLocked();
    }
    // Only columns of the ring's own bin count can go on after its history,
    // in the order they come: a session whose columns go where their column
    // puts them starts the ring over.
    const bool preserveRollingHistory =
        !clearHistoryOnReset &&
        !byColumn
        && m_displayMode == 0
        && m_ringCapacity > 0
        && m_ring.bins() > 0
        && bins == m_ring.bins();
    if (!preserveRollingHistory && restartsForZoom) {
        // A zoom's session replaces the ring's columns, which the canvas
        // shows only part of: the reserve keeps them, around the view, and
        // the crosshair's level reads them while the preview shows them.
        reserveRingBeforeResetLocked();
        keepShownColumnsLocked();
    }
    // The canvas stays on screen until the rasterization replacing it
    // arrives when it shows rolling history that keeps its write sequences,
    // or when the zoom preview shows it while waiting for this data.
    const bool hasCanvas = !m_canvas.isNull()
        && m_precomputedCanvasDisplayRight >= m_precomputedCanvasDisplayLeft;
    const bool keepCanvas = hasCanvas
        && ((preserveRollingHistory && m_precomputedCanvasRolling) || restartsForZoom
            || decodesMovedView);
    // A reset (seek or manual track change) breaks the continuous
    // gapless coordinate space — clear the accumulated offset,
    // per-track column tracking, and canvas display range so the
    // centered-mode monotonic clamp doesn't stick at old positions. The
    // times from here on start over at the track's: the layers' times are
    // counted from the offset's sum (m_streamOrigin).
    // So are those of the track the clock has left, which a continuation
    // into its successor, after a zoom's restart of it, goes on from.
    m_streamOrigin += m_gaplessPositionOffset;
    m_previousTrackPositionOffset -= m_gaplessPositionOffset;
    m_gaplessPositionOffset = 0.0;
    m_gaplessContinuationPending = continuesGapless;
    m_gaplessContinuationRebased = continuesGapless;
    m_precomputedMaxColumnIndex = -1;
    // A refill of a centered view, for the same track and settings, makes
    // the columns the ring has: those it has room for stay until the
    // session's own replace them, so that refills in quick succession, as
    // a pan makes, do not take away what an earlier one drew.
    const bool keptColumns = !preserveRollingHistory
        && keptColumnsRoom > 0
        && byColumn
        && m_displayMode == 1
        && keepRingColumnsFromLocked(startIndex, trackToken, keptColumnsRoom);
    // Such a refill of the view the user moved, as each move of a pan back
    // makes, leaves the canvas as it is, and a rasterization of it under
    // way: what they show are the ring's columns still, which it keeps where
    // they were. Drawn again for each refill, the canvas of a view a full
    // screen wide followed a pan back only once the drag stopped (#830).
    const bool keepsCanvasColumns = keptColumns && keepCanvas && decodesMovedView && keepsTimes;
    // The canvas of the columns such a refill keeps, at the times of their
    // own, is still their picture: it stays on screen until the one drawn
    // again replaces it, as when the file playing plays again from its start
    // and its columns are handed over to the new play. Dropped, the view
    // went black for a frame, the playhead's columns there ending the
    // freeze before the refill's reset came.
    const bool keepsCanvasOfKeptColumns = keptColumns
        && keepsTimes
        && hasCanvas
        && m_precomputedCanvasTrackToken == trackToken;
    if (!m_zoomFillActive && !keepCanvas && !keepsCanvasOfKeptColumns) {
        m_precomputedCanvasDisplayLeft = 0;
        m_precomputedCanvasDisplayRight = -1;
    }
    if (!keepsCanvasColumns) {
        // A rasterization of the columns before the reset is obsolete.
        cancelPendingRasterLocked();
        if (!preserveRollingHistory) {
            ++m_ringGeneration;
        }
    }
    if (keptColumns) {
        m_trackEpochSeq = 0;
        m_rollingEpoch = 0;
        m_renumberRingForHistory = false;
    } else if (!preserveRollingHistory) {
        m_ringOldestSeq = 0;
        m_ringWriteSeq = 0;
        m_trackEpochSeq = 0;
        // Even when a rolling reset clears history (manual track
        // change or same-track zoom restart), the new ring's sequence
        // space starts at startIndex.  Re-anchor the epoch so the
        // current playback column maps to sequence 0 instead of its
        // absolute track column; otherwise updatePaintNode clamps the
        // display against a huge imaginary headroom gap and scrolling
        // appears frozen until the worker decodes thousands of cols.
        m_rollingEpoch = m_displayMode == 0
            ? -static_cast<qint64>(startIndex)
            : 0;
        m_ring.clear();
        m_ringColumnId.clear();
        m_ringSequenceId.clear();
        m_ringTrackToken.clear();
        m_trackColumnToSeqByToken.clear();
        m_ringCapacity = 0;
        // A centered session's columns from here on go where their
        // column puts them, counted from its first; in a view that became
        // rolling since its reset came, so do those of the history left of
        // them, once the ring is allocated and numbered for them.
        m_ringColumnBase = byColumn
            ? std::optional<qint64>(std::max(0, startIndex))
            : std::nullopt;
        m_ringColumnToken = trackToken;
        m_renumberRingForHistory = byColumn && m_displayMode == 0;
    } else {
        m_ringColumnBase.reset();
        m_renumberRingForHistory = false;
        // Preserve only the history that has actually been shown on screen.
        // Any speculative lookahead beyond the current playback head is stale
        // after a seek/non-gapless reset; keeping it and remapping to the
        // write head makes the spectrogram jump forward and "speed up".
        const auto now = m_now();
        const qint64 displayRight = currentRollingDisplayRightLocked(now);
        truncateRollingTailLocked(displayRight + 1);
        m_rollingEpoch = displayRight - static_cast<qint64>(startIndex);
    }
    if (continuesGapless) {
        // The session's columns, and the times from here on, are counted
        // from the successor's start, which is where the track still
        // playing ends: at its length, or, not knowing it, where the
        // restart's first column is at the playhead. That track plays on
        // before the successor's start, as the offset places it, until the
        // clock's new track completes the continuation.
        const qint64 nowNs = monotonicNs(m_now());
        const double columnsPerSecond = m_precomputedSampleRateHz > 0 && hopSize > 0
            ? static_cast<double>(m_precomputedSampleRateHz) / static_cast<double>(hopSize)
            : 0.0;
        const double previousEnd = m_clockState.durationSeconds > 0.0
            ? m_clockState.durationSeconds
            : std::max(0.0, m_clockState.positionAt(nowNs)
                - (columnsPerSecond > 0.0
                    ? static_cast<double>(std::max(0, startIndex)) / columnsPerSecond
                    : 0.0));
        m_streamOrigin += previousEnd;
        m_gaplessPositionOffset = -previousEnd;
    }
    m_precomputedLastRightCol = -1;
    m_precomputedLastDisplaySeq = -1;
    m_timeGridDirty = true;
    // During a zoom fill, preserve the old canvas so updatePaintNode
    // can keep showing it while the ring refills at the new hop.
    if (m_zoomFillActive && !m_canvas.isNull()) {
        // Keep old canvas — canvasFreeze in updatePaintNode will
        // prevent rebuild/advance until the ring covers the display.
    } else if ((keepCanvas || keepsCanvasOfKeptColumns) && !keepsCanvasColumns) {
        m_precomputedCanvasDirty = true;
    } else if (!keepCanvas) {
        invalidateCanvas();
    }
}

qint64 SpectrogramItem::currentRollingDisplayRightLocked(
    std::chrono::steady_clock::time_point now) const {
    if (m_ringWriteSeq <= 0) {
        return 0;
    }
    if (m_precomputedSampleRateHz <= 0 || m_precomputedHopSize <= 0) {
        return std::clamp(m_ringWriteSeq - 1, m_ringOldestSeq, m_ringWriteSeq - 1);
    }
    const double colsPerSecond =
        static_cast<double>(m_precomputedSampleRateHz)
        / static_cast<double>(m_precomputedHopSize);
    const double renderPositionSeconds =
        std::max(0.0, currentRenderPositionSecondsLocked(now));
    const qint64 nowCol = static_cast<qint64>(std::floor(renderPositionSeconds * colsPerSecond));
    const qint64 displaySeq = m_rollingEpoch + std::max<qint64>(nowCol, 0);
    return std::clamp(displaySeq, m_ringOldestSeq, m_ringWriteSeq - 1);
}

void SpectrogramItem::truncateRollingTailLocked(qint64 newWriteSeq) {
    if (m_ringCapacity <= 0) {
        m_ringWriteSeq = 0;
        m_ringOldestSeq = 0;
        return;
    }

    const qint64 clampedWriteSeq = std::clamp(newWriteSeq, m_ringOldestSeq, m_ringWriteSeq);
    if (clampedWriteSeq >= m_ringWriteSeq) {
        return;
    }

    for (qint64 seq = clampedWriteSeq; seq < m_ringWriteSeq; ++seq) {
        const int slot = static_cast<int>(seq % m_ringCapacity);
        if (slot < 0 || slot >= m_ringCapacity) {
            continue;
        }
        if (!m_ringSequenceId.empty()
            && m_ringSequenceId[static_cast<size_t>(slot)] == seq) {
            const qint32 trackCol = !m_ringColumnId.empty()
                ? m_ringColumnId[static_cast<size_t>(slot)]
                : -1;
            const quint64 trackToken = !m_ringTrackToken.empty()
                ? m_ringTrackToken[static_cast<size_t>(slot)]
                : 0;
            if (trackCol >= 0) {
                auto tokenIt = m_trackColumnToSeqByToken.find(trackToken);
                if (tokenIt != m_trackColumnToSeqByToken.end()
                    && tokenIt->value(trackCol, -1) == seq) {
                    tokenIt->remove(trackCol);
                    if (tokenIt->isEmpty()) {
                        m_trackColumnToSeqByToken.erase(tokenIt);
                    }
                }
            }
        }
        if (!m_ringColumnId.empty()) {
            m_ringColumnId[static_cast<size_t>(slot)] = -1;
        }
        if (!m_ringSequenceId.empty()) {
            m_ringSequenceId[static_cast<size_t>(slot)] = -1;
        }
        if (!m_ringTrackToken.empty()) {
            m_ringTrackToken[static_cast<size_t>(slot)] = 0;
        }
    }

    m_ringWriteSeq = clampedWriteSeq;
    if (m_ringOldestSeq > m_ringWriteSeq) {
        m_ringOldestSeq = m_ringWriteSeq;
    }
}

double SpectrogramItem::currentRenderPositionSecondsLocked(
    std::chrono::steady_clock::time_point now) const {
    const qint64 nowNs = monotonicNs(now);
    if (positionHeldLocked(nowNs)) {
        return std::max(0.0, m_positionHoldTrajectory.positionAt(nowNs) + m_positionHoldOffset);
    }
    return std::max(0.0, m_plotPosition.positionAt(m_clockState, nowNs) + m_gaplessPositionOffset);
}

double SpectrogramItem::playbackTravelSecondsLocked(
    std::chrono::steady_clock::time_point now) const {
    // The shown position keeps one course since m_playbackTravelAt: what it
    // has moved on along it since then, if forward, is travel. A course
    // that starts with a jump begins at m_playbackTravelAt, so the jump
    // does not count.
    if (now <= m_playbackTravelAt) {
        return m_playbackTravelSeconds;
    }
    return m_playbackTravelSeconds + std::max(0.0,
        currentRenderPositionSecondsLocked(now)
            - currentRenderPositionSecondsLocked(m_playbackTravelAt));
}

void SpectrogramItem::foldPlaybackTravelLocked(std::chrono::steady_clock::time_point now) {
    m_playbackTravelSeconds = playbackTravelSecondsLocked(now);
    m_playbackTravelAt = std::max(m_playbackTravelAt, now);
}

void SpectrogramItem::reset() {
    QMutexLocker lock(&m_stateMutex);
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    resetSmoothnessProfileLocked();
    resetSeekProfileLocked();
    m_lastIncomingRowsAtMs = 0;
#endif
    m_columns.clear();
    m_seedHistoryOnNextAppend = true;
    m_animationTickInitialized = false;

    // When precomputed mode is active, don't destroy the canvas or
    // mapping — the canvas will be rebuilt from the atlas on the next
    // frame.  Destroying it causes a visible gap/flash.
    if (!m_precomputedReady) {
        m_binsPerColumn = 0;
        invalidateMapping();
        invalidateCanvas();
    }
    update();
}

void SpectrogramItem::halt() {
    QMutexLocker lock(&m_stateMutex);
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    resetSmoothnessProfileLocked();
    resetSeekProfileLocked();
    m_lastIncomingRowsAtMs = 0;
#endif
    m_animationTickInitialized = false;
    update();
}

void SpectrogramItem::appendRows(const QVariantList &rows) {
    QMutexLocker lock(&m_stateMutex);
    if (rows.isEmpty()) {
        return;
    }

    const int w = std::max(1, static_cast<int>(std::floor(width())));
    const int h = std::max(1, static_cast<int>(std::floor(height())));
    ensureCanvas(w, h);
    if (!m_canvas.isNull() && m_canvasDirty) {
        rebuildCanvasFromColumns();
    }

    int rowsAdded = 0;
    for (const QVariant &rowVar : rows) {
        const QVariantList row = rowVar.toList();
        if (row.isEmpty()) {
            continue;
        }
        std::vector<quint8> mapped = rowToIntensity(row);
        if (mapped.empty()) {
            continue;
        }
        if (m_binsPerColumn <= 0) {
            m_binsPerColumn = static_cast<int>(mapped.size());
            // Rows are whole spectra.
            m_fftSize = 0;
            invalidateMapping();
        }
        if (static_cast<int>(mapped.size()) != m_binsPerColumn) {
            continue;
        }
        m_columns.emplace_back(std::move(mapped));
        while (static_cast<int>(m_columns.size()) > m_maxColumns) {
            m_columns.pop_front();
        }
        if (!m_canvas.isNull()) {
            drawColumnAt(m_canvasWriteX, m_columns.back());
            m_canvasWriteX = (m_canvasWriteX + 1) % m_canvas.width();
            m_canvasFilledCols = std::min(m_canvas.width(), m_canvasFilledCols + 1);
        }
        rowsAdded++;
    }

    if (rowsAdded <= 0) {
        return;
    }
    m_seedHistoryOnNextAppend = false;
    lock.unlock();
    update();
}

QSGNode *SpectrogramItem::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    const auto paintStart = std::chrono::steady_clock::now();
#endif
    std::chrono::steady_clock::time_point renderNow;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_storageReleased) {
            // Not shown, it has nothing to draw: its textures go too.
            delete oldNode;
            return nullptr;
        }
        // The frame's time, which its range was published for
        // (prepareFrame): the clock read again here could decide otherwise
        // whether a jump moves the canvas on or holds the frame before, and
        // show the plot a frame from the band (#896).
        const auto frameNow = std::exchange(m_frameNow, std::nullopt);
        renderNow = frameNow ? *frameNow : m_now();
        m_scrubEdge.frameDrawn(monotonicNs(renderNow));
    }
    auto *node = static_cast<SpectrogramSceneNode *>(oldNode);
    QQuickWindow *currentWindow = window();
    const quintptr windowId = reinterpret_cast<quintptr>(currentWindow);
    if (node != nullptr
        && (node->ownerWindowId != windowId || node->generation != m_sceneGraphGeneration)) {
        delete node;
        node = nullptr;
    }
    if (node == nullptr) {
        node = new SpectrogramSceneNode();
        node->ownerWindowId = windowId;
        node->generation = m_sceneGraphGeneration;
        node->tileWidth = kCanvasTileWidth;
        // With OpenGL, the scene graph's context is current while it
        // synchronizes, which lets the node keep textures of its own.
        node->glCapable = currentWindow != nullptr
            && currentWindow->rendererInterface()->graphicsApi() == QSGRendererInterface::OpenGL;
    }
    node->statistics = {};
    // The largest canvas texture OpenGL takes.
    if (node->glCapable && node->glMaxTextureSize == 0) {
        if (QOpenGLContext *context = currentSceneGraphContext(currentWindow)) {
            GLint maxSize = 0;
            context->functions()->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
            node->glMaxTextureSize = maxSize > 0
                ? std::max(kCanvasTileWidth, static_cast<int>(maxSize)) : kFallbackMaxTextureSize;
        }
    }
    const int maxCanvasTextureSize =
        node->glMaxTextureSize > 0 ? node->glMaxTextureSize : kFallbackMaxTextureSize;
    if (node->placeholderTexture == nullptr && currentWindow != nullptr) {
        node->placeholderTexture = currentWindow->createTextureFromImage(placeholderImage());
        if (node->placeholderTexture != nullptr) {
            node->placeholderTexture->setFiltering(QSGTexture::Nearest);
        }
    }

    const int w = std::max(1, static_cast<int>(std::floor(width())));
    const int h = std::max(1, static_cast<int>(std::floor(height())));
    node->background->setRect(0.0, 0.0, static_cast<double>(w), static_cast<double>(h));
    QColor floorColor;
    QColor restLineColor;
    {
        QMutexLocker lock(&m_stateMutex);
        floorColor = m_floorColor;
        restLineColor = m_restLineColor;
    }
    node->background->setColor(floorColor);

    // The canvas and the overlays are in device pixels, `scale` to a
    // logical one: cw x ch for the item.
    double scale = 1.0;
    int cw = w;
    int ch = h;
    // Canvas pixels to a logical pixel: the scale, or one for the canvas
    // drawn from appended rows.
    double canvasScale = 1.0;
    bool hasCanvas = false;
    QSize canvasSize;
    int drawCols = 0;
    int srcStart = 0;
    int latestX = 0;
    double scrollOffset = 0.0;
    // Whether the canvas scrolls by whole device pixels, to a view's end
    // that is on one.
    bool scrollOnPixels = false;
    // The part of a pixel the canvas has scrolled past its first column,
    // which leaves its end that much short of the view's.
    double canvasEndGap = 0.0;
    // Where the view starts, and where the canvas on screen goes as drawn.
    double drawX = 0.0;
    double canvasDrawX = 0.0;
    bool showPlayhead = false;
    QRectF playheadRect;
    SpectrogramZoomPreview preview;
    // The backdrop this frame draws, if any: `backdropPixels` of its image
    // from `backdropStart`, wrapping, the image's pixel k (from the start)
    // at backdropMap.map(k) in canvas pixels.
    bool backdropShown = false;
    QImage backdropImage;
    quint64 backdropSerial = 0;
    int backdropStart = 0;
    int backdropPixels = 0;
    SpectrogramZoomPreview backdropMap;
    // The reserve, the same way: its image is not wrapped.
    bool reserveShown = false;
    // The reserve shows instead of the canvas (a centered zoom out).
    bool canvasHidden = false;
    // Whether the frame draws no canvas of another size or zoom (see
    // canvasCurrent).
    bool canvasCurrentShown = true;
    QImage reserveImage;
    quint64 reserveSerial = 0;
    int reservePixels = 0;
    SpectrogramZoomPreview reserveMap;
    SpectrogramCanvasUpload canvasUpload;
    bool showOverlay = false;
    bool overlayChanged = false;
    QImage overlayImage;
    QSize overlaySize;
    QSizeF reservedCorner;

    SpectrogramOverlayFrame restGridFrame;
    SpectrogramOverlayFrame freqGridFrame;
    SpectrogramOverlayFrame timeGridFrame;
    // Where markerSeconds is drawn; NaN if it is not.
    double markerX = std::numeric_limits<double>::quiet_NaN();
    SpectrogramOverlayFrame crosshairFrame;
    double crosshairOpacity = 1.0;
    double crosshairValueOpacity = 1.0;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    size_t profilePendingColumns = 0;
    size_t profileColumnCount = 0;
    int profileBinsPerColumn = 0;
#endif

    {
        QMutexLocker lock(&m_stateMutex);
        // Lays the node's canvas textures out for the canvas, and takes what
        // they are to be given of it.
        const auto takeCanvasUpload = [&]() {
            const int maxTextureSize = m_canvasTextureSizeLimit > 0
                ? std::min(m_canvasTextureSizeLimit, maxCanvasTextureSize)
                : maxCanvasTextureSize;
            const bool refill = node->layOutCanvas(currentWindow, m_canvas.size(), maxTextureSize);
            m_sceneTileWidth = node->canvasInPlace ? 0 : kCanvasTileWidth;
            canvasUpload = takeCanvasUploadLocked(m_sceneTileWidth, refill);
        };
        // The window's scale changes reach the item first; this catches up
        // with a window it has not heard from.
        applyCanvasScaleLocked(windowDevicePixelRatio());
        scale = m_canvasScale;
        cw = canvasWidthLocked();
        ch = canvasHeightLocked();

        const double renderPositionSeconds = currentRenderPositionSecondsLocked(renderNow);
        m_zoomPreviewShown = false;
        m_idleView = {};
        const bool usePrecomputed = m_precomputedReady
            && m_precomputedBinsPerColumn > 0
            && m_precomputedTotalColumnsEstimate > 0;

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
        // Detect significant position jumps between paint frames — the
        // exact moment a gapless transition becomes visible to the user.
        {
            const double posDelta = renderPositionSeconds - m_debugPrevRenderPos;
            const bool tokenChanged = m_precomputedTrackToken != m_debugPrevTrackToken
                && m_debugPrevTrackToken != 0;
            if (tokenChanged || posDelta < -1.0 || posDelta > 2.0) {
                const qint64 validCount = std::max<qint64>(0, m_ringWriteSeq - m_ringOldestSeq);
                const auto msSinceTransitionFeed =
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        renderNow - m_debugLastTransitionFeedAt).count();
                FERROUS_SPECTROGRAM_LOGF(
                    stderr,
                    "[Qt-transition-frame@%p] prevPos=%.3f pos=%.3f delta=%.3f "
                    "prevTok=%llu tok=%llu ringValid=%lld/%d totalEst=%d "
                    "anchor=%.3f usePre=%d usSinceFeed=%lld\n",
                    static_cast<const void *>(this),
                    m_debugPrevRenderPos, renderPositionSeconds, posDelta,
                    static_cast<unsigned long long>(m_debugPrevTrackToken),
                    static_cast<unsigned long long>(m_precomputedTrackToken),
                    static_cast<long long>(validCount), m_ringCapacity,
                    m_precomputedTotalColumnsEstimate,
                    m_positionSeconds,
                    usePrecomputed ? 1 : 0,
                    static_cast<long long>(msSinceTransitionFeed));
            }
            m_debugPrevRenderPos = renderPositionSeconds;
            m_debugPrevTrackToken = m_precomputedTrackToken;
        }
#endif

        // Debug: log precomputed state periodically (per-instance).
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
        {
            m_debugPaintCounter++;
            if (m_debugPaintCounter % 120 == 1) {
                const qint64 validCount = std::max<qint64>(0, m_ringWriteSeq - m_ringOldestSeq);
                FERROUS_SPECTROGRAM_LOGF(
                    stderr,
                    "[Qt-paint@%p] usePre=%d ready=%d bins=%d totalEst=%d pos=%.2f sr=%d hop=%d ringValid=%lld/%d streaming=%d\n",
                    static_cast<const void *>(this),
                    usePrecomputed ? 1 : 0,
                    m_precomputedReady ? 1 : 0,
                    m_precomputedBinsPerColumn,
                    m_precomputedTotalColumnsEstimate,
                    renderPositionSeconds,
                    m_precomputedSampleRateHz,
                    m_precomputedHopSize,
                    static_cast<long long>(validCount),
                    m_ringCapacity,
                    static_cast<int>(m_columns.size()));
            }
        }
#endif

        // The overlays draw lines and small images in place, and lay
        // them out again only when what they show changes.
        const QRectF pane(0.0, 0.0, cw / scale, ch / scale);
        const auto placeOverlay = [&](const SpectrogramOverlayLayout &layout,
                                      int shift,
                                      SpectrogramOverlayFrame &frame,
                                      QRectF shown = QRectF(),
                                      double yieldX = std::numeric_limits<double>::quiet_NaN()) {
            // `shift` moves it that many device pixels left. With
            // `shown`, lines that start outside it are left out, and
            // so are images centred outside it. A dashed column within
            // CrosshairReadout::kYieldsWithin of `yieldX` is left out.
            if (shown.isNull()) shown = pane;
            for (const QRect &line : layout.lines) {
                const QRectF rect((line.x() - shift) / scale, line.y() / scale,
                    line.width() / scale, line.height() / scale);
                if (rect.intersects(pane) && rect.left() >= shown.left()
                    && rect.left() <= shown.right()) {
                    frame.lines.push_back(rect);
                    if (layout.casing > 0) {
                        const double casing = layout.casing / scale;
                        frame.casings.push_back(
                            rect.adjusted(-casing, -casing, casing, casing).intersected(pane));
                    }
                }
            }
            for (const SpectrogramOverlayImage &image : layout.images) {
                // Whole device pixels, one texel to each, a label's shade
                // reaching past its rect.
                const QSize pixels = overlayImagePixels(image, scale);
                const int margin = overlayImageMargin(image, scale);
                const QRectF rect(
                    (std::round((image.rect.x() * scale) - shift) - margin) / scale,
                    (std::round(image.rect.y() * scale) - margin) / scale,
                    pixels.width() / scale,
                    pixels.height() / scale);
                if (!rect.intersects(pane) || rect.center().x() < shown.left()
                    || rect.center().x() > shown.right()) {
                    continue;
                }
                if (image.kind == SpectrogramOverlayImage::DashedColumn
                    && std::abs(rect.left() - yieldX) <= CrosshairReadout::kYieldsWithin + 1e-9) {
                    continue;
                }
                SpectrogramPlacedOverlayImage placed{image.key, rect, QImage(), image.part};
                if (!node->overlayTextures.contains(placed.key)) {
                    placed.image = renderOverlayImage(image, scale, m_readoutColors, m_floorColor, m_textScale);
                }
                frame.images.push_back(std::move(placed));
            }
        };

        if (usePrecomputed) {
            bool needInvalidateMapping = false;
            if (m_binsPerColumn != m_precomputedBinsPerColumn) {
                m_binsPerColumn = m_precomputedBinsPerColumn;
                needInvalidateMapping = true;
            }
            if (m_fftSize != m_precomputedFftSize) {
                // The same bins can be another band: the grid and the
                // readout follow the mapping.
                m_fftSize = m_precomputedFftSize;
                needInvalidateMapping = true;
                m_freqGridDirty = true;
                m_crosshairDirty = true;
            }
            if (needInvalidateMapping) {
                invalidateMapping();
            }
            ensureMapping(ch);
            canvasScale = scale;
            const double columnsPerSecond =
                static_cast<double>(m_precomputedSampleRateHz) / static_cast<double>(m_precomputedHopSize);
            const double canvasZoom = canvasZoomLocked();
            const double clampedPositionSeconds =
                std::max(0.0, renderPositionSeconds);
            double columnF = clampedPositionSeconds * columnsPerSecond;
            const int nowCol = static_cast<int>(std::floor(columnF));
            double columnPhase = std::clamp(columnF - std::floor(columnF), 0.0, 0.999);

            qint64 displayLeft, displayRight;
            int playheadPixel;
            bool rollingMode;
            CenteredView centeredView;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
            qint64 writeHeadSeq = -1;
            qint64 unclampedDisplaySeq = 0;
            qint64 writeHeadHeadroom = 0;
            bool writeHeadClamped = false;
#endif

            // How a centered view is placed: following the playhead, where
            // the user moved it, or gliding back to the playhead.
            const SpectrogramViewFollow::Snapshot follow = followSnapshotLocked();
            const ViewFollow::Mode followMode =
                SpectrogramViewFollow::stateAt(follow, clampedPositionSeconds).mode;
            if (m_displayMode == 1) {
                rollingMode = false;
                centeredView = centeredViewLocked(
                    clampedPositionSeconds, cw, ch, canvasZoom, columnsPerSecond, monotonicNs(renderNow));
                displayLeft = centeredView.left;
                displayRight = centeredView.right;

                // At its column's left, which a view the user moved draws
                // from left of its first pixel.
                playheadPixel = static_cast<int>(std::round(
                    (static_cast<double>(nowCol - displayLeft)
                     + (m_clockState.scrubbing || followMode == ViewFollow::Mode::Parked ? columnPhase : 0.0))
                        * canvasZoom + (centeredView.scrolls ? 0.0 : centeredView.drawX)));

            } else {
                rollingMode = true;
                std::tie(displayLeft, displayRight) = rollingDisplayRangeLocked(nowCol, cw, canvasZoom);
                playheadPixel = -1;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
                const qint64 displaySeq =
                    m_rollingEpoch + static_cast<qint64>(std::max(nowCol, 0));
                writeHeadSeq = m_ringWriteSeq - 1;
                unclampedDisplaySeq = displaySeq;
                writeHeadHeadroom = writeHeadSeq - displaySeq;
                writeHeadClamped = displaySeq > writeHeadSeq;
#endif
            }

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
            if (m_profileEnabled
                && rollingMode
                && usePrecomputed
                && (writeHeadClamped || writeHeadHeadroom <= 8)
                && shouldLogProfileSpike(&m_profileLastWriteHeadClampSpike, renderNow, 0.10)) {
                const auto usSinceTransitionFeed =
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        renderNow - m_debugLastTransitionFeedAt).count();
                FERROUS_SPECTROGRAM_LOGF(
                    stderr,
                    "[Qt-write-head@%p] pos=%.3f unclamped=%lld display=%lld write=%lld "
                    "headroom=%lld tok=%llu usSinceFeed=%lld\n",
                    static_cast<const void *>(this),
                    renderPositionSeconds,
                    static_cast<long long>(unclampedDisplaySeq),
                    static_cast<long long>(displayRight),
                    static_cast<long long>(writeHeadSeq),
                    static_cast<long long>(writeHeadHeadroom),
                    static_cast<unsigned long long>(m_precomputedTrackToken),
                    static_cast<long long>(usSinceTransitionFeed));
            }
#endif

            // The decoder covers the full track minus ~2 columns at
            // EOF (STFT window effect).  Don't clamp the scroll — at
            // most 1-2 background pixels appear at the right edge for
            // a few frames, which is imperceptible.  Clamping caused a
            // visible backward-snap stutter when the playback position
            // intermittently crossed the ring write head.

            const int visibleCols = std::min(
                cw,
                static_cast<int>(std::max<qint64>(0, displayRight - displayLeft + 1)));

            // Where the view's first column starts in its canvas's first
            // pixel (CenteredView::canvasOffset); a rolling view scrolls.
            const double canvasOffset = rollingMode
                ? gridSubpixelOffset(displayLeft, canvasZoom)
                : centeredView.canvasOffset;
            // During a zoom fill, keep the old canvas visible.
            const bool canvasFreeze = canvasFrozenLocked();

            // Full rasterizations happen on a worker; until one arrives,
            // the canvas on screen stays there, aligned to this view.
            if (canvasStepLocked(cw, ch, displayLeft, displayRight, rollingMode, canvasOffset, renderNow,
                    false)
                == CanvasStep::Rasterize) {
                requestPrecomputedRasterLocked(
                    cw, ch, displayLeft, displayRight, rollingMode, canvasOffset);
            }
            if (visibleCols > 0 && !canvasFreeze) {
                m_precomputedLastRightCol = nowCol;
                m_precomputedLastDisplaySeq = rollingMode
                    ? displayRight
                    : static_cast<qint64>(nowCol);
            }

            // Where this view starts: the canvas's position when it is the
            // view's, and where a rasterization of the view will put it.
            const bool centeredScrolling = !rollingMode && centeredView.scrolls;
            const bool canvasIsView = canvasIsViewLocked(
                m_rasterPending, cw, ch, rollingMode, canvasZoom, columnsPerSecond);
            // drawX is where display column displayLeft starts, in canvas
            // pixels. A canvas scrolled by part of a pixel starts that much
            // further left.
            const double canvasSubpixelOffset =
                canvasIsView ? m_precomputedCanvasSubpixelOffset : 0.0;
            if (rollingMode) {
                const int viewPixels = canvasIsView
                    ? std::min(m_canvasFilledCols, m_canvas.width())
                    : rasterDrawPixels(
                          cw, displayLeft, displayRight, canvasZoom, scale, canvasOffset);
                drawX = static_cast<double>(cw - viewPixels)
                    - columnPhase * canvasZoom;
            } else {
                drawX = centeredView.drawX;
            }

            const bool zoomPreviewWanted = zoomPreviewWantedLocked()
                || (m_rasterPending && m_rasterHoldsZoomPreview);
            m_zoomPreviewWantedLastFrame = zoomPreviewWanted;
            bool zoomPreviewShown = false;
            if (!m_canvas.isNull() && m_canvasFilledCols > 0) {
                hasCanvas = true;
                canvasSize = m_canvas.size();
                drawCols = std::min(m_canvasFilledCols, canvasSize.width());
                srcStart = (m_canvasWriteX - drawCols + canvasSize.width()) % canvasSize.width();
                // A view that scrolls has moved part of a column past its
                // last one, and one the user moved can start left of its
                // first pixel; a centered one that stays still has not.
                scrollOffset = rollingMode || centeredScrolling ? columnPhase * canvasZoom : -drawX;
                canvasEndGap = canvasIsView || rollingMode ? m_precomputedCanvasSubpixelOffset : 0.0;
                // Where the canvas goes as drawn: at the view's start when
                // it is the view's, and else where it went last.
                canvasDrawX = drawX - canvasSubpixelOffset;
                if (!rollingMode && !centeredScrolling && canvasIsView) {
                    // A view that stays still is placed on the canvas's
                    // whole pixels (centeredViewLocked).
                    canvasDrawX = std::round(canvasDrawX);
                }
                if (rollingMode && !canvasIsView) {
                    canvasDrawX = static_cast<double>(cw - drawCols)
                        - columnPhase * canvasZoom
                        - m_precomputedCanvasSubpixelOffset;
                }
                preview = canvasPreviewLocked(zoomPreviewWanted, canvasIsView, canvasDrawX, drawCols, cw,
                    drawX, displayLeft, rollingMode, canvasZoom, columnsPerSecond, clampedPositionSeconds,
                    scale, &zoomPreviewShown);
                latestX = (m_canvasWriteX - 1 + canvasSize.width()) % canvasSize.width();
                takeCanvasUpload();
                // Or nothing replaces it: frozen through a seek's refill,
                // it is all the lane draws until the session's columns come,
                // which a failed decode never sends, and a view opened then
                // waits for no rasterization.
                canvasCurrentShown = canvasIsView || canvasFreeze;
            }

            // A view that scrolls moves by whole device pixels: the canvas
            // stays on the pixel it is on until the scroll has gone a whole
            // pixel further, and the newest column fills the rest of the
            // view to its edge. Column nowCol is then under the playhead for
            // as long as it plays, as in a view that stays still, and the
            // frames until the next step are all this one.
            const bool scrolls = rollingMode || centeredScrolling;
            // Columns from columnPhase until the scroll's next step.
            double columnsToNextPixel = std::numeric_limits<double>::infinity();
            if (scrolls && !preview.active) {
                const double unsnapped = hasCanvas ? canvasDrawX : drawX - canvasSubpixelOffset;
                const double snapped = scrolledPixel(unsnapped);
                drawX = snapped + (drawX - unsnapped);
                canvasDrawX = snapped;
                scrollOffset -= snapped - unsnapped;
                scrollOnPixels = true;
                columnsToNextPixel = (unsnapped - snapped + 1.0 - kScrollPixelEpsilon) / canvasZoom;
            }

            // A jump the canvas cannot follow, as Follow Playhead or a seek
            // makes within the columns the ring holds, leaves the canvas of
            // the view before it where it was until the new view's
            // rasterization lands (see staleCanvasAlignmentLocked). Until
            // then the frame is that view's: the playhead, the time scale,
            // the marker and the crosshair stay as it placed them, rather
            // than show the new view over its columns, and they move with
            // the columns, in one frame.
            const bool frameHeld = holdsShownFrameLocked(
                hasCanvas, canvasIsView, preview.active, rollingMode, cw, ch, canvasZoom, displayLeft);
            if (!frameHeld && !positionHeldLocked(monotonicNs(renderNow))) {
                m_plotPosition.drawn = clampedPositionSeconds - m_gaplessPositionOffset;
            }
            // Where the overlays are placed: the view's start, and where
            // its first column is drawn.
            const qint64 overlayLeft = frameHeld ? m_shownFrame.displayLeft : displayLeft;
            const double overlayDrawX = frameHeld ? m_shownFrame.drawX : drawX;

            if (zoomPreviewShown && !rollingMode) {
                // The playhead, as the preview places the time it scales
                // about.
                const double pivotSeconds =
                    zoomPreviewPivotSecondsLocked(clampedPositionSeconds, rollingMode);
                playheadPixel = static_cast<int>(std::round(preview.toX
                    + (clampedPositionSeconds - pivotSeconds) * preview.scale
                        * m_precomputedCanvasColumnsPerSecond * m_precomputedCanvasZoomLevel));
            }
            m_zoomPreviewShown = zoomPreviewShown;
            if (!zoomPreviewShown) {
                // The columns it showed are not on screen any more.
                m_shownColumns = {};
            }
            if (zoomPreviewShown) {
                // In logical pixels, where clicks are.
                m_zoomPreviewAnchorSeconds =
                    zoomPreviewPivotSecondsLocked(clampedPositionSeconds, rollingMode);
                m_zoomPreviewAnchorX = preview.toX / scale;
                m_zoomPreviewPixelsPerSecond = preview.scale
                    * m_precomputedCanvasPixelsPerSecond * m_precomputedCanvasScale / scale;
            }

            // What stands in for missing columns goes when it is not of this
            // view: of another mode, track, rows or colours.
            const auto foreign = [&](const SpectrogramBackdrop &layer) {
                return !layer.isNull()
                    && (layer.rolling != rollingMode
                        || (!rollingMode && layer.trackToken != m_precomputedTrackToken)
                        || layer.validity != m_backdropValidity
                        || layer.projection != m_canvasProjection);
            };
            if (foreign(m_backdrop) || foreign(m_reserve)) {
                invalidateBackdropLocked();
            }
            // The backdrop goes once the canvas shows the whole view; the
            // reserve stays for the next zoom.
            if (!m_backdrop.isNull()
                && canvasIsView
                && !canvasFreeze
                && !zoomPreviewWanted
                && !m_precomputedCanvasDirty
                && visibleCols > 0
                && canvasShowsWholeViewLocked(displayLeft, displayRight, rollingMode, canvasZoom, cw)) {
                m_canvasComplete = true;
                dropBackdropLocked();
            }
            // The canvas as drawn, at the times of its columns: its pixel u
            // is of column canvasLeft + u / zoom, at (column - epoch) /
            // columnsPerSecond seconds, and goes at preview.map(canvasDrawX
            // + u).
            const double shownZoom = m_precomputedCanvasZoomLevel;
            const double shownColumnsPerSecond = m_precomputedCanvasColumnsPerSecond > 0.0
                ? m_precomputedCanvasColumnsPerSecond
                : columnsPerSecond;
            // Of the canvas's rows and colours, which the layers under it
            // are drawn with.
            const bool canvasTimed = hasCanvas
                && shownZoom > 0.0
                && shownColumnsPerSecond > 0.0
                && m_canvasProjection != nullptr
                && m_canvasProjection == precomputedProjectionLocked(ch);
            const double shownCanvasLeft = canvasTimed
                ? static_cast<double>(m_precomputedCanvasDisplayLeft)
                    - m_precomputedCanvasSubpixelOffset / shownZoom
                : 0.0;
            // Canvas pixels a second on screen, and the time at canvas pixel x.
            const double shownPixelsPerSecond = shownColumnsPerSecond * shownZoom
                * (preview.active ? preview.scale : 1.0);
            const auto timeAt = [&](double x) {
                const double canvasPixel = (preview.active
                    ? preview.fromX + (x - preview.toX) / preview.scale
                    : x) - canvasDrawX;
                // Counted from the stream origin, as the layers' times are.
                return (shownCanvasLeft + canvasPixel / shownZoom
                    - static_cast<double>(m_precomputedCanvasEpoch)) / shownColumnsPerSecond
                    + m_precomputedCanvasStreamOrigin;
            };
            // Where a layer's pixel k, from its start, goes on screen.
            const auto place = [&](SpectrogramBackdrop &layer, SpectrogramZoomPreview *map) {
                if (layer.isNull() || !canvasTimed || layer.pixelsPerSecond <= 0.0) {
                    return false;
                }
                const double origin = (layer.leftSeconds - timeAt(0.0)) * shownPixelsPerSecond;
                const double slope = shownPixelsPerSecond / layer.pixelsPerSecond;
                const double right = origin + static_cast<double>(layer.pixels) * slope;
                if (!std::isfinite(origin) || !std::isfinite(right) || slope <= 0.0
                    || right <= 0.0 || origin >= static_cast<double>(cw)) {
                    return false;
                }
                map->active = true;
                map->fromX = 0.0;
                map->toX = origin;
                map->scale = slope;
                return true;
            };
            if (!m_backdrop.isNull() && canvasTimed && !place(m_backdrop, &backdropMap)) {
                // Off the view, as playback leaves it behind.
                dropBackdropLocked();
            }
            if (!m_backdrop.isNull() && backdropMap.active) {
                backdropShown = true;
                backdropImage = m_backdrop.image;
                backdropSerial = m_backdrop.serial;
                backdropStart = m_backdrop.start;
                backdropPixels = m_backdrop.pixels;
            }
            if (!m_reserve.isNull() && canvasTimed && place(m_reserve, &reserveMap)) {
                reserveShown = true;
                reserveImage = m_reserve.image;
                reserveSerial = m_reserve.serial;
                reservePixels = m_reserve.pixels;
            }
            if (reserveShown && !rollingMode) {
                // A zoom out of a centered view is one picture in each of
                // its frames: the older canvas, smaller, beside the reserve
                // was two resolutions and exposures with an edge through
                // every lane. Where the reserve has all that the older
                // layers show, and more of the view, it is shown alone. A
                // rolling view's history is not decoded again, and keeps
                // its layers for as long as it shows.
                const auto inView = [cw](double x) { return std::clamp(x, 0.0, static_cast<double>(cw)); };
                // Within a pixel of the reserve, whose ends round to one.
                const double slack = reserveMap.scale + 1.0;
                const double left = inView(reserveMap.map(m_reserve.coveredFirst));
                const double right = inView(reserveMap.map(m_reserve.coveredEnd));
                const auto replaces = [&](double from, double to) {
                    from = inView(from);
                    to = inView(to);
                    return left <= from + slack && right >= to - slack
                        && (left < from - slack || right > to + slack);
                };
                if (zoomPreviewShown && preview.scale < 1.0) {
                    double from = preview.map(canvasDrawX);
                    double to = preview.map(canvasDrawX + static_cast<double>(drawCols));
                    if (backdropShown) {
                        from = std::min(from, backdropMap.map(0.0));
                        to = std::max(to, backdropMap.map(backdropPixels));
                    }
                    canvasHidden = replaces(from, to);
                }
                if (backdropShown
                    && (canvasHidden
                        || (backdropMap.scale < 1.0 - 1e-3
                            && replaces(backdropMap.map(0.0), backdropMap.map(backdropPixels))))) {
                    backdropShown = false;
                }
            }
            if (canvasTimed && shownPixelsPerSecond > 0.0) {
                // The view's seconds, and how many seconds it shows.
                const double viewLeft = timeAt(0.0);
                const double viewRight = timeAt(static_cast<double>(cw));
                const double viewSeconds = viewRight - viewLeft;
                const double canvasLeftX = preview.map(canvasDrawX);
                const double canvasRightX = preview.map(canvasDrawX + static_cast<double>(drawCols));
                if (zoomPreviewShown
                    && preview.scale < 1.0
                    && (canvasLeftX > 0.5 || canvasRightX < static_cast<double>(cw) - 0.5)
                    && std::abs(shownPixelsPerSecond - m_reserveZoomPixelsPerSecond)
                        > 1e-6 * shownPixelsPerSecond) {
                    // A zoom out shows the canvas smaller than the view: the
                    // ring's columns around it at the zoom asked for, over
                    // half a view more on each side for the next step, at
                    // half its pixels a second.
                    m_reserveZoomPixelsPerSecond = shownPixelsPerSecond;
                    m_reserveRequestedLeft = viewLeft - viewSeconds / 2.0;
                    m_reserveRequestedRight = viewRight + viewSeconds / 2.0;
                    // One that has all of that already stands in as it is:
                    // drawn again from other columns, the zoom out's
                    // picture changed a frame after it came.
                    const qint64 end = rollingMode ? 0 : centeredColumnsLocked().end;
                    const bool has = !rollingMode && reserveShown && end > 0
                        && m_reserve.coveredEnd > m_reserve.coveredFirst
                        && m_reserve.coveredLeftSeconds() - 1.0 / m_reserve.pixelsPerSecond
                            <= std::max(m_streamOrigin, m_reserveRequestedLeft)
                        && m_reserve.coveredRightSeconds() + 1.0 / m_reserve.pixelsPerSecond
                            >= std::min(static_cast<double>(end) / columnsPerSecond + m_streamOrigin,
                                m_reserveRequestedRight);
                    if (!has) {
                        requestReserveLocked(m_reserveRequestedLeft, m_reserveRequestedRight,
                            shownPixelsPerSecond / 2.0, cw, ch, rollingMode);
                    }
                } else if (!zoomPreviewWanted
                    && canvasIsView
                    && !canvasFreeze
                    && !m_rasterPending
                    && !m_awaitingZoomData) {
                    // Ready for a zoom out: what it would show beside the
                    // canvas, a quarter of a view on each side, left of a
                    // rolling one only. Drawn again, three views at a third
                    // of the view's pixels a second, once playback has
                    // taken the view outside it: a view either side, or two
                    // views of a rolling one's history, which its zoom's
                    // session does not decode again.
                    const double margin = viewSeconds / 4.0;
                    const bool covered = m_reserveRequestedRight > m_reserveRequestedLeft
                        && viewLeft - margin >= m_reserveRequestedLeft
                        && (rollingMode
                            ? viewLeft <= m_reserveRequestedRight
                            : viewRight + margin <= m_reserveRequestedRight);
                    // And again once the ring has what the last one was
                    // short of: without it a zoom out showed the floor, or
                    // another reserve's picture, at that end.
                    const bool completes = !rollingMode && !m_reservePending
                        && static_cast<double>(m_precomputedMaxColumnIndex) / columnsPerSecond + m_streamOrigin
                            >= m_reserveShortUntilSeconds;
                    if (!covered || completes) {
                        m_reserveZoomPixelsPerSecond = 0.0;
                        m_reserveRequestedLeft = viewLeft - (rollingMode ? 2.0 : 1.0) * viewSeconds;
                        m_reserveRequestedRight = rollingMode ? viewRight : viewRight + viewSeconds;
                        requestReserveLocked(m_reserveRequestedLeft, m_reserveRequestedRight,
                            shownPixelsPerSecond / 3.0, cw, ch, rollingMode);
                    }
                }
            }

            // A view the user moved shows the playhead only while it is in it.
            const bool playheadOutside = playheadPixel < 0
                || (ViewFollow::stationary(followMode) && playheadPixel >= cw);
            if (frameHeld) {
                showPlayhead = m_shownFrame.showPlayhead;
                playheadRect = m_shownFrame.playheadRect;
            } else if (!rollingMode && !playheadOutside) {
                showPlayhead = true;
                playheadRect = QRectF(
                    static_cast<double>(std::clamp(playheadPixel, 0, cw - 1)) / scale,
                    0.0,
                    static_cast<double>(deviceLineWidth(scale)) / scale,
                    static_cast<double>(ch) / scale);
            }
            if (!rollingMode && hasCanvas && canvasIsView && !preview.active) {
                m_shownFrame = {true, m_precomputedCanvasDisplayLeft, m_precomputedCanvasTrackToken,
                    displayLeft, drawX, showPlayhead, playheadRect};
            } else if (!frameHeld) {
                m_shownFrame.valid = false;
            }
            // The part of the track it shows, which visibleStartSeconds and
            // visibleEndSeconds gave before it (nextFrameRangeLocked).
            m_drawnRange = zoomPreviewShown
                ? previewRangeLocked(
                    m_zoomPreviewAnchorSeconds, m_zoomPreviewAnchorX, m_zoomPreviewPixelsPerSecond)
                : columnsRangeLocked(rollingMode
                        ? rollingLeftColumnLocked(renderPositionSeconds, columnsPerSecond, cw, canvasZoom)
                        : static_cast<double>(overlayLeft) - overlayDrawX / canvasZoom,
                    cw, canvasZoom, columnsPerSecond);

            // With its canvas in place, a view that scrolls changes only
            // when the scroll reaches its next pixel or playback the next
            // column, and a centered view that stays still only when the
            // playhead moves to another pixel or the view starts to scroll.
            // Until then the frames would all be this one.
            const bool viewSettled = canvasIsView
                && !canvasFreeze
                && !zoomPreviewWanted
                && !preview.active
                && visibleCols > 0
                && !positionHeldLocked(monotonicNs(renderNow));
            // Gliding back, the view moves at its own speed,
            // and every frame differs from the last until it follows again.
            const bool gliding = !rollingMode && followMode == ViewFollow::Mode::Gliding;
            if (viewSettled && !gliding) {
                // Rolling, data up to the playhead's column shows, also
                // where the ring has not reached it yet.
                m_idleView.rolling = rollingMode;
                m_idleView.shownLeft = displayLeft;
                m_idleView.shownRight = rollingMode
                    ? std::max(displayRight, m_rollingEpoch + static_cast<qint64>(std::max(nowCol, 0)))
                    : displayRight;
            }
            if (gliding) {
                // Frames are due on every refresh: m_idleView stays invalid.
            } else if (viewSettled && scrolls) {
                // The phase stops short of the next column; a step after
                // that is the next column's.
                const double nextPhase = columnPhase + columnsToNextPixel;
                m_idleView.valid = true;
                m_idleView.changeSeconds = (static_cast<double>(nowCol)
                    + (nextPhase < 0.999 ? nextPhase : 1.0)) / columnsPerSecond;
            } else if (viewSettled) {
                const CenteredColumns columns = centeredColumnsLocked();
                const qint64 maxColCount = columns.maxColCount;
                const qint64 estimateCount = std::max<qint64>(columns.end, 1);
                // Past the right of a view the user moved, it is not drawn.
                const auto drawnPlayhead = [cw, followMode](int pixel) {
                    return pixel < 0 || (ViewFollow::stationary(followMode) && pixel >= cw)
                        ? -1
                        : std::clamp(pixel, 0, cw - 1);
                };
                const int shownPlayhead = drawnPlayhead(playheadPixel);
                // The playhead moves a pixel within 1 / canvasZoom columns;
                // a view zoomed out further than this many columns to a
                // pixel looks again after that many.
                constexpr qint64 kMaxIdleColumns = 4096;
                // A view the user moved also changes where the playhead
                // reaches its re-attach point, and starts to glide back.
                qint64 column = nowCol + 1;
                for (; column <= nowCol + kMaxIdleColumns; ++column) {
                    const double columnSeconds = static_cast<double>(column) / columnsPerSecond;
                    const CenteredDisplayRange next = followedDisplayRange(follow, columnSeconds,
                        cw, maxColCount, estimateCount, columnsPerSecond,
                        canvasZoom);
                    // The view keeps the canvas's range, as above.
                    if (SpectrogramViewFollow::stateAt(follow, columnSeconds).mode != followMode
                        || std::max(next.left, displayLeft) != displayLeft
                        || std::max(next.right, displayRight) != displayRight
                        || drawnPlayhead(static_cast<int>(std::round(
                               static_cast<double>(column - displayLeft) * canvasZoom
                               + (centeredView.scrolls ? 0.0 : centeredView.drawX))))
                            != shownPlayhead) {
                        break;
                    }
                }
                m_idleView.valid = true;
                m_idleView.changeSeconds = static_cast<double>(column) / columnsPerSecond;
            }

            // The lane has shown its whole view once this frame shows a
            // canvas of this view with every column of it that there is:
            // the visualization's mode switch brings it in only then.
            if (hasCanvas && canvasIsView && !canvasFreeze && !zoomPreviewShown
                && !m_rasterPending && !m_precomputedCanvasDirty
                && m_precomputedCanvasDisplayLeft == displayLeft
                && viewShownWholeLocked(displayLeft, displayRight, rollingMode, canvasZoom, cw,
                    m_rollingEpoch + static_cast<qint64>(std::max(nowCol, 0)),
                    static_cast<int>(std::ceil(static_cast<double>(cw) / canvasZoom)))) {
                publishViewFilledLocked(true);
            }

            // Frequency grid — only depends on static parameters.
            // Never laid out again during normal playback. On the rest
            // ground the rest pane shows the scale, faintly, and neither
            // the frequency nor the time scale goes over it.
            if (m_gridEnabled && m_binsPerColumn > 1 && !m_groundAtRest) {
                const bool freqStale = m_freqGridDirty
                    || !m_freqGrid.valid
                    || m_freqGrid.size != QSize(cw, ch)
                    || m_sampleRateHz != m_freqGridCachedSampleRateHz
                    || m_binsPerColumn != m_freqGridCachedBinsPerColumn;
                if (freqStale) {
                    updateFreqGridOverlayLocked(cw, ch);
                }
                placeOverlay(m_freqGrid, 0, freqGridFrame);
            }

            // Time grid — vertical lines + labels (bottom only), laid out
            // wider than the widget with right-side padding. Each frame
            // shifts it by the combined displayLeft + drawX delta, and it is
            // laid out again only when the shift exhausts the padding.
            // A zoom's preview shows the canvas scaled, and the time scale
            // with it, on the preview's mapping: left out until the zoom's
            // data came, it blinked out at every wheel notch and on Reset
            // Zoom (H21).
            if (m_gridEnabled && m_showTimeLabels && m_binsPerColumn > 1 && !m_groundAtRest) {
                const int timeGridPadding = devicePixels(400.0, scale);
                const bool onPreview = zoomPreviewShown && m_zoomPreviewPixelsPerSecond > 0.0;
                // The preview's mapping, as clicks and the crosshair read it.
                TimeGridPreviewMapping previewMapping;
                if (onPreview) {
                    previewMapping.leftSeconds = m_zoomPreviewAnchorSeconds
                        - m_zoomPreviewAnchorX / m_zoomPreviewPixelsPerSecond;
                    previewMapping.devicePixelsPerSecond = m_zoomPreviewPixelsPerSecond * scale;
                }
                // The pixel shift accounts for both displayLeft advancement
                // and drawX changes (critical in rolling mode where drawX
                // varies during the initial canvas fill phase), or, on a
                // preview, for how far its mapping has moved.
                const double rawShift = onPreview
                    ? (previewMapping.leftSeconds - m_timeGridPreviewMapping.leftSeconds)
                        * previewMapping.devicePixelsPerSecond
                    : static_cast<double>(overlayLeft - m_timeGridRenderDisplayLeft) * canvasZoom
                        - (overlayDrawX - m_timeGridRenderDrawX);
                int shift = std::isfinite(rawShift) ? static_cast<int>(std::round(rawShift)) : -1;
                const bool timeStale = m_timeGridDirty
                    || !m_timeGrid.valid
                    || m_timeGrid.size != QSize(cw + timeGridPadding, ch)
                    || shift < 0 || shift > m_timeGridPadding
                    || rollingMode != m_timeGridCachedRollingMode
                    || onPreview != m_timeGridCachedPreview
                    || (onPreview
                        && previewMapping.devicePixelsPerSecond
                            != m_timeGridPreviewMapping.devicePixelsPerSecond);
                if (timeStale) {
                    const double cps =
                        static_cast<double>(m_precomputedSampleRateHz)
                        / static_cast<double>(m_precomputedHopSize);
                    updateTimeGridOverlayLocked(cw, ch, timeGridPadding, overlayLeft, rollingMode,
                        cps, overlayDrawX, onPreview ? &previewMapping : nullptr);
                    shift = 0;
                }
                // Within 48 px of the left edge, and of the mode switch and
                // 40 px beside it on the right, the time scale shows nothing.
                const double clearRight = static_cast<double>(w) - m_reservedCorner.width() - 40.0;
                placeOverlay(m_timeGrid, shift, timeGridFrame,
                             QRectF(48.0, 0.0, std::max(0.0, clearRight - 48.0), static_cast<double>(h)));
            }

            // Where the marker's time is, for the view: a time of the track
            // like the time scale's.
            if (m_markerSeconds >= 0.0 && m_precomputedHopSize > 0) {
                const double cps = static_cast<double>(m_precomputedSampleRateHz)
                    / static_cast<double>(m_precomputedHopSize);
                const double deviceX = timeToPixelX(
                    m_markerSeconds + m_gaplessPositionOffset, overlayLeft, rollingMode,
                    m_rollingEpoch, cps, overlayDrawX, canvasZoomLocked());
                markerX = std::round(deviceX / scale);
            }

            // Crosshair overlay — laid out again on mouse move or display
            // parameter change. Shown on the hovered pane (full crosshair)
            // and on non-hovered panes when crosshairSharedX >= 0 (vertical
            // line + bottom time label). A zoom's preview keeps it: hidden
            // until the zoom's data came, it blinked out for a fifth of a
            // second at every wheel notch and on Reset Zoom (H21).
            if (m_crosshairEnabled
                && (pointerOnLocked() || m_crosshairSharedX >= 0.0)) {
                // The readout reads the data under the crosshair, which
                // the view moves on: the hovered pane's frequency and
                // level, and the lowest pane's time. In a zoom's preview,
                // where the scaled canvas shows it, which playback moves.
                bool crosshairTimeStale = false;
                if (pointerOnLocked() || m_showCrosshairTime) {
                    crosshairTimeStale =
                        overlayLeft != m_crosshairCachedDisplayLeft
                        || !qFuzzyCompare(overlayDrawX / scale + 1.0, m_crosshairCachedDrawX + 1.0)
                        || rollingMode != m_crosshairCachedRollingMode
                        || zoomPreviewShown != m_crosshairCachedPreview
                        || (zoomPreviewShown
                            && (m_zoomPreviewAnchorSeconds != m_crosshairCachedPreviewAnchorSeconds
                                || m_zoomPreviewAnchorX != m_crosshairCachedPreviewAnchorX
                                || m_zoomPreviewPixelsPerSecond
                                    != m_crosshairCachedPreviewPixelsPerSecond));
                }
                const bool crosshairStale = m_crosshairDirty
                    || !m_crosshair.valid
                    || m_crosshair.size != QSize(cw, ch)
                    || crosshairTimeStale
                    || m_binsPerColumn != m_crosshairCachedBinsPerColumn;
                if (crosshairStale) {
                    const double cps =
                        static_cast<double>(m_precomputedSampleRateHz)
                        / static_cast<double>(m_precomputedHopSize);
                    updateCrosshairOverlayLocked(cw, ch, overlayLeft, rollingMode, cps, overlayDrawX);
                }
                // The playhead is above the crosshair: where a seek on the
                // plot lands it under the pointer, the dashes over it read
                // as the hover line, and the landing didn't show. Within a
                // pixel of it the vertical line gives way; the time stays.
                placeOverlay(m_crosshair, 0, crosshairFrame, QRectF(),
                    showPlayhead && m_playheadVisible && !m_groundAtRest
                        ? playheadRect.left() : std::numeric_limits<double>::quiet_NaN());
            }
        } else if (!m_columns.empty() && m_binsPerColumn > 0) {
            // Appended rows are drawn one to a logical pixel.
            cw = w;
            ch = h;
            ensureCanvas(w, h);
            if (!m_canvas.isNull() && m_canvasDirty) {
                rebuildCanvasFromColumns();
            }
            if (!m_canvas.isNull()) {
                drawCols = std::min(m_canvasFilledCols, m_canvas.width());
                if (drawCols > 0) {
                    hasCanvas = true;
                    canvasSize = m_canvas.size();
                    srcStart = (m_canvasWriteX - drawCols + m_canvas.width()) % m_canvas.width();
                    scrollOffset = 0.0;
                    drawX = static_cast<double>(w - drawCols) - scrollOffset;
                    canvasDrawX = drawX;
                    latestX = (m_canvasWriteX - 1 + m_canvas.width()) % m_canvas.width();
                    takeCanvasUpload();
                }
            }
        }

        publishCanvasCurrentLocked(canvasCurrentShown);

        // At rest, without columns to show (before any audio, with nothing
        // playing, or waiting for a session's first columns), the lane keeps
        // its floor and, while the scale shows, shows it faintly; on the rest
        // ground too while a session from nothing waits for its first
        // columns (with the session's start the lines went and the
        // playhead came, some 33 ms over the indigo before its black).
        if (!hasCanvas && (!usePrecomputed || m_groundAtRest)) {
            updateRestGridOverlayLocked(cw, ch);
            placeOverlay(m_restGrid, 0, restGridFrame);
        }

        // A pane that shows no crosshair reads nothing, and lays the
        // crosshair out again when it shows it.
        if (crosshairFrame.images.isEmpty() && !m_crosshairLaidOutReadout.isEmpty()) {
            publishCrosshairReadoutLocked(QString());
            m_crosshairDirty = true;
        }

        crosshairOpacity = m_crosshairOpacity;
        crosshairValueOpacity = m_crosshairValueOpacity;
        showOverlay = m_showFpsOverlay && m_fpsValue > 0;
        reservedCorner = m_reservedCorner;
        if (showOverlay) {
            if (m_overlayDirty || node->overlayTexture == nullptr) {
                updateOverlayImageLocked();
                overlayImage = m_overlayImage;
                overlaySize = m_overlayImage.size();
                overlayChanged = true;
            } else {
                overlaySize = m_overlayImage.size();
            }
        }
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
        profilePendingColumns = 0;
        profileColumnCount = m_columns.size();
        profileBinsPerColumn = m_binsPerColumn;
#endif
    }

    QSGTexture *oldOverlayTexture = nullptr;
    node->uploadCanvas(currentWindow, canvasUpload);
    node->statistics.canvasInPlace = node->canvasInPlace;
    node->statistics.canvasTextureCount = static_cast<int>(node->bands.size());
    if (overlayChanged) {
        oldOverlayTexture = node->overlayTexture;
        node->overlayTexture = nullptr;
        if (!overlayImage.isNull() && currentWindow != nullptr) {
            node->overlayTexture = currentWindow->createTextureFromImage(overlayImage);
            if (node->overlayTexture != nullptr) {
                node->overlayTexture->setFiltering(QSGTexture::Nearest);
            }
        }
    }

    // The reserve and the backdrop, under the canvas: a texture is made
    // once for each image.
    const auto textureFor = [&](QSGTexture *&texture, quint64 &textureSerial, bool shown,
                                quint64 serial, const QImage &image) {
        if (shown && textureSerial == serial && texture != nullptr) {
            return;
        }
        if (texture != nullptr) {
            node->retiredTextures.push_back(texture);
            texture = nullptr;
        }
        textureSerial = 0;
        if (shown && currentWindow != nullptr) {
            texture = currentWindow->createTextureFromImage(image);
            if (texture != nullptr) {
                texture->setFiltering(QSGTexture::Nearest);
                textureSerial = serial;
            }
        }
    };
    textureFor(node->reserveTexture, node->reserveSerial, reserveShown, reserveSerial, reserveImage);
    textureFor(node->backdropTexture, node->backdropSerial, backdropShown, backdropSerial,
        backdropImage);
    // A layer's pixels [from, from + length), from imageX of its image on.
    const auto configureLayer = [&](QSGSimpleTextureNode *span, QSGTexture *texture,
                                    const QImage &image, const SpectrogramZoomPreview &map,
                                    int from, int length, int imageX) {
        if (length <= 0 || texture == nullptr) {
            node->noteTextureNode(configureTextureNode(
                span, nullptr, QRectF(), QRectF(), node->placeholderTexture));
            return;
        }
        node->noteTextureNode(configurePreviewTextureNode(
            span,
            texture,
            QRectF(static_cast<double>(from), 0.0, static_cast<double>(length),
                static_cast<double>(ch)),
            QRectF(imageX, 0, length, image.height()),
            map,
            static_cast<double>(cw),
            canvasScale,
            node->placeholderTexture));
    };
    configureLayer(node->reserve, node->reserveTexture, reserveImage, reserveMap, 0,
        reserveShown ? reservePixels : 0, 0);

    {
        const int firstLength = backdropShown
            ? std::min(backdropImage.width() - backdropStart, backdropPixels)
            : 0;
        const int secondLength = firstLength > 0 ? backdropPixels - firstLength : 0;
        configureLayer(node->backdrop[0], node->backdropTexture, backdropImage, backdropMap, 0,
            firstLength, backdropStart);
        configureLayer(node->backdrop[1], node->backdropTexture, backdropImage, backdropMap,
            firstLength, secondLength, 0);
    }

    // Each fragment is set once, to what it shows this frame, so that the
    // ones that show the same as before stay untouched. The ring wraps
    // inside one band at most, which takes two.
    node->ensureTileFragments(static_cast<int>(node->bands.size()) + 1);
    QSGTexture *canvasPlaceholder = node->canvasPlaceholder();
    int fragmentCursor = 0;
    if (hasCanvas && !canvasHidden && node->canvasSize == canvasSize) {
        auto configureSegment = [&](int canvasOffset, int length, double targetX) {
            int remainingLength = length;
            int segmentOffset = canvasOffset;
            double segmentTargetX = targetX;
            while (remainingLength > 0) {
                const int bandIndex = segmentOffset / node->canvasBandWidth;
                if (bandIndex < 0
                    || bandIndex >= node->bands.size()
                    || fragmentCursor >= node->tileFragments.size()) {
                    break;
                }
                const SpectrogramCanvasBand &band = node->bands[bandIndex];
                const int withinTile = segmentOffset - band.x;
                const int span = std::min(remainingLength, band.width - withinTile);
                // A canvas awaiting its rasterization for another height
                // is stretched to this one.
                node->noteTextureNode(configurePreviewTextureNode(
                    node->tileFragments[fragmentCursor++],
                    band.texture,
                    QRectF(
                        segmentTargetX,
                        0.0,
                        static_cast<double>(span),
                        static_cast<double>(ch)),
                    QRectF(withinTile, 0, span, canvasSize.height()),
                    preview,
                    static_cast<double>(cw),
                    canvasScale,
                    canvasPlaceholder));
                segmentOffset += span;
                segmentTargetX += static_cast<double>(span);
                remainingLength -= span;
            }
        };

        const int firstLength = std::min(canvasSize.width() - srcStart, drawCols);
        const int secondLength = drawCols - firstLength;
        configureSegment(srcStart, firstLength, canvasDrawX);
        if (secondLength > 0) {
            configureSegment(0, secondLength, canvasDrawX + static_cast<double>(firstLength));
        }

        // The newest column fills the rest of the view to its edge.
        const double latestWidth = scrollOnPixels
            ? std::max(0.0, std::round(scrollOffset + canvasEndGap))
            : scrollOffset + canvasEndGap;
        const int latestBandIndex = latestX / node->canvasBandWidth;
        if (latestWidth > 0.0
            && latestBandIndex >= 0
            && latestBandIndex < node->bands.size()) {
            const SpectrogramCanvasBand &latestBand = node->bands[latestBandIndex];
            const int latestWithinTile = latestX - latestBand.x;
            node->noteTextureNode(configurePreviewTextureNode(
                node->latest,
                latestBand.texture,
                QRectF(
                    canvasDrawX + static_cast<double>(drawCols),
                    0.0,
                    latestWidth,
                    static_cast<double>(ch)),
                QRectF(latestWithinTile, 0, 1, canvasSize.height()),
                preview,
                static_cast<double>(cw),
                canvasScale,
                canvasPlaceholder));
        } else {
            node->noteTextureNode(configureTextureNode(
                node->latest, nullptr, QRectF(), QRect(), canvasPlaceholder));
        }
    } else {
        node->noteTextureNode(configureTextureNode(
            node->latest, nullptr, QRectF(), QRect(), canvasPlaceholder));
    }
    for (int i = fragmentCursor; i < node->tileFragments.size(); ++i) {
        node->noteTextureNode(configureTextureNode(
            node->tileFragments[i], nullptr, QRectF(), QRect(), canvasPlaceholder));
    }

    if (showPlayhead && m_playheadVisible && !m_groundAtRest) {
        // The casing: a line as wide as the core on each side of it, within
        // the item.
        const double casingLeft = std::max(0.0, playheadRect.left() - playheadRect.width());
        const double casingRight = std::min(static_cast<double>(w), playheadRect.right() + playheadRect.width());
        node->playheadCasing->setRect(QRectF(casingLeft, playheadRect.top(),
                                             casingRight - casingLeft, playheadRect.height()));
        node->playheadCasing->setColor(kPlayheadCasingColor);
        node->playhead->setRect(playheadRect);
        node->playhead->setColor(kPlayheadColor);
    } else {
        node->playheadCasing->setRect(QRectF());
        node->playhead->setRect(QRectF());
    }

    // The scale and the crosshair: ticks, and small images one texel to a
    // device pixel.
    node->showOverlay(node->restGridLayer, restGridFrame, restLineColor, currentWindow);
    node->showOverlay(node->freqGridLayer, freqGridFrame, kScaleTickColor, currentWindow, kScaleOutlineColor);
    node->showOverlay(node->timeGridLayer, timeGridFrame, kScaleTickColor, currentWindow, kScaleOutlineColor);
    // The crosshair in its layers, laid out as one: its value's fades on
    // its own as well.
    // The crosshair's lines are the link to its value's plate, which fades
    // with it.
    const SpectrogramOverlayFrame crosshairValueFrame =
        crosshairFrame.takePart(SpectrogramOverlayImage::CrosshairValue, true);
    const SpectrogramOverlayFrame crosshairTimeFrame =
        crosshairFrame.takePart(SpectrogramOverlayImage::CrosshairTime);
    const auto showCrosshair = [&](SpectrogramOverlayLayer &layer,
                                   const SpectrogramOverlayFrame &frame, double opacity) {
        node->showOverlay(layer, frame, kScaleTextColor, currentWindow, kScaleOutlineColor);
        if (layer.opacity->opacity() != opacity) {
            layer.opacity->setOpacity(opacity);
        }
    };
    showCrosshair(node->crosshairLayer, crosshairFrame, crosshairOpacity);
    showCrosshair(node->crosshairValueLayer, crosshairValueFrame,
        crosshairOpacity * crosshairValueOpacity);
    showCrosshair(node->crosshairTimeLayer, crosshairTimeFrame, crosshairOpacity);
    const QVector<QSGTexture *> unusedOverlayTextures = node->takeUnusedOverlayTextures();
    if (!std::isnan(markerX) && markerX < static_cast<double>(w)) {
        const double left = std::max(0.0, markerX);
        node->pastEnd->setRect(QRectF(left, 0.0, static_cast<double>(w) - left, static_cast<double>(h)));
        node->pastEnd->setColor(floorColor);
    } else {
        node->pastEnd->setRect(QRectF());
    }
    publishMarkerX(markerX);

    if (showOverlay && node->overlayTexture != nullptr && !overlaySize.isEmpty()) {
        const QRectF target = ViewCorner::fpsCounterRect(
            static_cast<double>(w), reservedCorner, QSizeF(overlaySize) / scale);
        node->noteTextureNode(configureTextureNode(
            node->overlay,
            node->overlayTexture,
            target,
            QRect(0, 0, overlaySize.width(), overlaySize.height()),
            node->placeholderTexture));
    } else {
        node->noteTextureNode(configureTextureNode(
            node->overlay, nullptr, QRectF(), QRect(), node->placeholderTexture));
    }

    delete oldOverlayTexture;
    qDeleteAll(unusedOverlayTextures);
    qDeleteAll(node->retiredTextures);
    node->retiredTextures.clear();
    {
        QMutexLocker lock(&m_stateMutex);
        m_lastSceneStatistics = node->statistics;
    }

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    if (m_profileEnabled) {
        const auto paintEnd = std::chrono::steady_clock::now();
        const double paintMs = std::chrono::duration<double, std::milli>(paintEnd - paintStart).count();
        {
            QMutexLocker paintLock(&m_stateMutex);
            noteSmoothnessPaintLocked(paintMs);
        }
        m_profilePaints += 1;
        m_profilePaintMs += paintMs;
        if (paintMs >= 4.0 && shouldLogProfileSpike(&m_profileLastPaintSpike, paintEnd)) {
            FERROUS_SPECTROGRAM_LOGF(
                stderr,
                "[ui-spectrogram] paint_spike ms=%.3f pending=%zu cols=%zu bins=%d size=%dx%d\n",
                paintMs,
                profilePendingColumns,
                profileColumnCount,
                profileBinsPerColumn,
                w,
                h);
        }
        const double elapsed = std::chrono::duration<double>(paintEnd - m_profileLast).count();
        if (elapsed >= 1.0) {
            FERROUS_SPECTROGRAM_LOGF(
                stderr,
                "[ui-spectrogram] paints/s=%llu paint_ms/s=%.2f avg_ms=%.3f cols=%zu bins=%d\n",
                static_cast<unsigned long long>(m_profilePaints),
                m_profilePaintMs,
                m_profilePaints > 0 ? (m_profilePaintMs / static_cast<double>(m_profilePaints)) : 0.0,
                profileColumnCount,
                profileBinsPerColumn);
            m_profileLast = paintEnd;
            m_profilePaints = 0;
            m_profilePaintMs = 0.0;
        }
    }
#endif

    return node;
}

SpectrogramSceneStatistics SpectrogramItem::sceneStatistics(const QSGNode *node) {
    return node != nullptr
        ? static_cast<const SpectrogramSceneNode *>(node)->statistics
        : SpectrogramSceneStatistics{};
}

QVector<QPair<int, QSGTexture *>> SpectrogramItem::canvasTextures(const QSGNode *node) {
    QVector<QPair<int, QSGTexture *>> textures;
    if (node != nullptr) {
        for (const SpectrogramCanvasBand &band : static_cast<const SpectrogramSceneNode *>(node)->bands) {
            textures.push_back({band.x, band.texture});
        }
    }
    return textures;
}

void SpectrogramItem::releaseResources() {
    QMutexLocker lock(&m_stateMutex);
    m_sceneGraphGeneration += 1;
    markCanvasDirtyLocked();
    m_overlayDirty = true;
    m_freqGridDirty = true;
    m_timeGridDirty = true;
    m_crosshairDirty = true;
}

void SpectrogramItem::itemChange(ItemChange change, const ItemChangeData &value) {
    QQuickItem::itemChange(change, value);
    if (change == ItemVisibleHasChanged && !value.boolValue) {
        // No frame shows the previous track until a successor starts.
        startCenteredSuccessor();
        return;
    }
    if (change != ItemDevicePixelRatioHasChanged && change != ItemSceneChange) {
        return;
    }
    // Moving to a screen with another scale, or the scale changing.
    {
        QMutexLocker lock(&m_stateMutex);
        applyCanvasScaleLocked(windowDevicePixelRatio());
    }
    update();
}

void SpectrogramItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    bool defaultChanged = false;
    bool canvasWentStale = false;
    if (newGeometry.size() != oldGeometry.size()) {
        QMutexLocker lock(&m_stateMutex);
        invalidateMapping();
        markCanvasStaleLocked();
        // The canvas on screen is of the size before until a frame shows
        // its replacement: told now, on the GUI thread, before any frame
        // at the new size, so a viewer opening waits for it.
        if (m_canvasCurrent && !m_canvas.isNull() && m_canvasFilledCols > 0) {
            m_canvasCurrent = false;
            canvasWentStale = true;
        }
        m_freqGridDirty = true;
        m_timeGridDirty = true;
        m_crosshairDirty = true;
        // A short track fills the view at a zoom of the view's width.
        defaultChanged = refreshDefaultZoomLocked(false);
    }
    if (defaultChanged) {
        publishDefaultZoomChange();
    }
    if (canvasWentStale) {
        emit canvasCurrentChanged();
    }
    const int newWidth = static_cast<int>(newGeometry.width());
    const int oldWidth = static_cast<int>(oldGeometry.width());
    if (newWidth != oldWidth && newWidth > 0) {
        emit spectrogramWidthChanged(newWidth);
        // A view the user moved keeps its anchor at its place in the width.
        reportFollowGeometry();
    }
    update();
}

double SpectrogramItem::pixelToFrequencyHz(int pixelY, int viewHeight) const {
    QMutexLocker lock(&m_stateMutex);
    // Synchronize bins and FFT size from precomputed state (normally done in updatePaintNode).
    auto *self = const_cast<SpectrogramItem *>(this);
    bool needInvalidateMapping = false;
    if (m_precomputedBinsPerColumn > 0 && m_binsPerColumn != m_precomputedBinsPerColumn) {
        self->m_binsPerColumn = m_precomputedBinsPerColumn;
        needInvalidateMapping = true;
    }
    if (m_precomputedBinsPerColumn > 0 && m_fftSize != m_precomputedFftSize) {
        self->m_fftSize = m_precomputedFftSize;
        self->m_freqGridDirty = true;
        self->m_crosshairDirty = true;
        needInvalidateMapping = true;
    }
    if (needInvalidateMapping) {
        self->invalidateMapping();
    }
    if (viewHeight <= 0 || m_binsPerColumn <= 1) {
        return -1.0;
    }
    self->ensureMapping(viewHeight);
    return pixelToFrequencyHzLocked(pixelY, viewHeight);
}

void SpectrogramItem::hoverMoveEvent(QHoverEvent *event) {
    QMutexLocker lock(&m_stateMutex);
    m_hoverActive = true;
    m_hoverPosition = event->position();
    const bool shown = m_crosshairEnabled;
    if (shown) {
        m_crosshairDirty = true;
    }
    lock.unlock();
    publishPointerOn();
    // Told while the crosshair is hidden too, so that the line it shows
    // again is where the pointer is in every lane.
    emit crosshairHoverChanged(event->position().x());
    if (shown) {
        update();
    }
}

void SpectrogramItem::hoverEnterEvent(QHoverEvent *event) {
    QMutexLocker lock(&m_stateMutex);
    m_hoverActive = true;
    m_hoverPosition = event->position();
    const bool shown = m_crosshairEnabled;
    if (shown) {
        m_crosshairDirty = true;
    }
    lock.unlock();
    publishPointerOn();
    // Told while the crosshair is hidden too, so that the line it shows
    // again is where the pointer is in every lane.
    emit crosshairHoverChanged(event->position().x());
    if (shown) {
        update();
    }
}

void SpectrogramItem::hoverLeaveEvent(QHoverEvent *) {
    QMutexLocker lock(&m_stateMutex);
    m_hoverActive = false;
    const bool shown = m_crosshairEnabled;
    if (shown) {
        m_crosshairDirty = true;
    }
    lock.unlock();
    publishPointerOn();
    emit crosshairHoverChanged(-1.0);
    if (shown) {
        update();
    }
}

void SpectrogramItem::publishPointerOn() {
    bool on = false;
    {
        QMutexLocker lock(&m_stateMutex);
        on = pointerOnLocked();
    }
    if (on == m_pointerOnShown) {
        return;
    }
    m_pointerOnShown = on;
    emit pointerOnChanged();
}

void SpectrogramItem::setPointerHeld(bool held) {
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_pointerHeld == held) {
            return;
        }
        m_pointerHeld = held;
        if (m_crosshairEnabled) {
            m_crosshairDirty = true;
        }
    }
    publishPointerOn();
    if (m_crosshairEnabled) {
        update();
    }
}

double SpectrogramItem::scrubTimeAt(double x) const {
    QMutexLocker lock(&m_stateMutex);
    if (!std::isfinite(x) || x < 0 || x >= width() || m_centeredSuccessorStartNs != 0
        || !m_precomputedReady || m_precomputedTrackToken != m_clockState.trackToken
        || m_precomputedSampleRateHz <= 0 || m_precomputedHopSize <= 0) {
        return -1.0;
    }
    if (m_displayMode != 1) return -1.0;
    const auto [start, end] = m_drawnRange;
    return end > start ? start + x / width() * (end - start) : -1.0;
}

void SpectrogramItem::mousePressEvent(QMouseEvent *event) {
    // A middle click resets no zoom: Reset Zoom is Ctrl+0, View > Reset
    // Zoom and the viewer's Reset. A middle-drag pans a zoomed centered
    // view, and a middle click, as it is released, starts autoscroll; a
    // rolling one stays live. While autoscroll runs, the middle press that
    // stops it is its own (see ViewAutoscroll).
    if (event->button() == Qt::MiddleButton && m_zoomEnabled) {
        event->accept();
        setPointerHeld(true);
        m_panScenePosition = mapToScene(event->position());
        setPanPressed(m_displayMode == 1);
        endPan();
        m_panPressPosition = event->position();
        m_panStopsAutoscroll = m_autoscroll.takeStopPress(event->timestamp());
        // Held from the press, before it has moved far enough to pan:
        // nothing starts to glide back under the user's hand until it is
        // let go (#798).
        if (m_panPressed && m_viewFollow != nullptr) {
            m_viewFollow->setPanning(true);
        }
        return;
    }

    if (event->button() != Qt::RightButton || !m_crosshairEnabled
        || m_displayMode == 0) {
        event->ignore();
        return;
    }

    QMutexLocker lock(&m_stateMutex);

    const double columnsPerSecond =
        m_precomputedHopSize > 0
            ? static_cast<double>(m_precomputedSampleRateHz)
                  / static_cast<double>(m_precomputedHopSize)
            : 0.0;
    if (columnsPerSecond <= 0.0 || m_centeredSuccessorStartNs != 0) {
        // Without columns, or showing the end of the track playback has
        // left for its successor, the view has no time of the playing
        // track under the pointer.
        lock.unlock();
        event->ignore();
        return;
    }

    if (m_zoomPreviewShown && m_zoomPreviewPixelsPerSecond > 0.0) {
        // The scaled preview is on screen: seek where it shows.
        const double seconds = m_zoomPreviewAnchorSeconds
            + (event->position().x() - m_zoomPreviewAnchorX) / m_zoomPreviewPixelsPerSecond;
        lock.unlock();
        if (seconds < 0.0) {
            event->ignore();
            return;
        }
        event->accept();
        setPointerHeld(true);
        noteOwnSeek(seconds);
        emit seekRequested(seconds);
        return;
    }

    qint64 displayLeft = m_crosshairCachedDisplayLeft;
    bool rollingMode = m_crosshairCachedRollingMode;
    double drawX = m_crosshairCachedDrawX;
    if (m_displayMode == 1
        && width() > 0.0
        && m_precomputedTotalColumnsEstimate > 0) {
        // The view the paint draws, held as it holds it.
        const CenteredView view = centeredViewLocked(
            currentRenderPositionSecondsLocked(m_now()),
            canvasWidthLocked(),
            canvasHeightLocked(),
            canvasZoomLocked(),
            columnsPerSecond);
        displayLeft = view.left;
        // A canvas that scrolls is on the pixel it has reached.
        const double subpixelOffset = view.scrolls ? m_precomputedCanvasSubpixelOffset : 0.0;
        const double deviceDrawX = view.scrolls
            ? scrolledPixel(view.drawX - subpixelOffset) + subpixelOffset
            : view.drawX;
        drawX = deviceDrawX / m_canvasScale;
        rollingMode = false;
    }

    // Where the crosshair is drawn: on the device pixel under the pointer.
    const double seconds = pixelToTimeSeconds(
        static_cast<double>(crosshairDeviceColumnLocked(
            event->position().x(), std::max(1, canvasWidthLocked()))) / m_canvasScale,
        displayLeft,
        rollingMode,
        m_rollingEpoch,
        columnsPerSecond,
        drawX,
        effectiveZoomLocked());

    lock.unlock();

    if (seconds < 0.0) {
        event->ignore();
        return;
    }

    event->accept();
    setPointerHeld(true);
    noteOwnSeek(seconds);
    emit seekRequested(seconds);
}

void SpectrogramItem::noteOwnSeek(double seconds) {
    // A view the user moved stays while its own seek lands, so that they
    // hear what they look at.
    if (SpectrogramViewFollow *follow = m_viewFollow.data()) {
        follow->noteOwnSeek(seconds);
    }
}

double SpectrogramItem::viewSecondsAtLocked(double x) const {
    if (m_zoomPreviewShown && m_zoomPreviewPixelsPerSecond > 0.0) {
        // The scaled preview is on screen: the time where it shows.
        return m_zoomPreviewAnchorSeconds
            + (x - m_zoomPreviewAnchorX) / m_zoomPreviewPixelsPerSecond;
    }
    // A view the user moved stays still: its columns start at its left.
    const RequestedView view =
        requestedViewLocked(std::max(0.0, currentRenderPositionSecondsLocked(m_now())));
    if (!view.valid) {
        return -1.0;
    }
    return (static_cast<double>(view.left) + (x * m_canvasScale - view.drawX) / view.canvasZoom)
        / view.columnsPerSecond;
}

void SpectrogramItem::mouseMoveEvent(QMouseEvent *event) {
    const QPointF pointer = event->position();
    // A rolling view's middle-drag pans nothing and moves the crosshair too.
    if (event->buttons().testFlag(Qt::MiddleButton)) {
        moveDraggedCrosshair(pointer);
    }
    if (!m_panPressed) {
        event->ignore();
        return;
    }
    event->accept();
    SpectrogramViewFollow *follow = m_viewFollow.data();
    double anchorSeconds = 0.0;
    double pointerSeconds = 0.0;
    bool startsPan = false;
    {
        QMutexLocker lock(&m_stateMutex);
        if (follow == nullptr || m_displayMode != 1) {
            return;
        }
        // The view as it shows, also while a zoom's preview shows it, so
        // that the time grabbed stays under the pointer.
        const RequestedView view =
            requestedViewLocked(std::max(0.0, currentRenderPositionSecondsLocked(m_now())));
        // The whole track has nowhere to pan to.
        if (!view.valid
            || view.windowColumns * 100 / view.estimateCount >= kCenteredWholeTrackPercent) {
            return;
        }
        if (!m_panning) {
            if (std::abs(pointer.x() - m_panPressPosition.x())
                < QGuiApplication::styleHints()->startDragDistance()) {
                return;
            }
            m_panning = true;
            startsPan = true;
            // The time grabbed is the one the crosshair showed at the press:
            // where the view was drawn, which a view that follows the
            // playhead draws a fraction of a column off its whole columns
            // (taking them, the time slipped a pixel as the drag started).
            // Not from one laid out over a zoom's preview, whose time is
            // the scaled canvas's, nor while a preview shows.
            const bool fromCrosshair = m_crosshair.valid && !m_crosshairCachedRollingMode
                && !m_crosshairCachedPreview && !m_zoomPreviewShown;
            m_panOriginLeft = fromCrosshair
                ? static_cast<double>(m_crosshairCachedDisplayLeft)
                    - m_crosshairCachedDrawX / std::max(1e-9, effectiveZoomLocked())
                : static_cast<double>(view.left) - view.drawX / view.canvasZoom;
            // And at the device pixel the crosshair was drawn on, whose time
            // it showed: from the pointer's own x, which a compositor places
            // between pixels, the time slipped by up to a pixel's as the drag
            // started (1:09.95, then 1:09.96 throughout).
            m_panOriginX = fromCrosshair
                ? static_cast<double>(crosshairDeviceColumnLocked(
                      m_panPressPosition.x(), std::max(1, canvasWidthLocked()))) / m_canvasScale
                : m_panPressPosition.x();
        }
        // The time grabbed stays under the pointer: the view moves by the
        // device pixels the crosshair moves by, not by the pointer's
        // fractions of one, as the waveform's does. Held at an end of the
        // track, the pan starts again from there, so that a move back moves
        // the view at once.
        const auto devicePixelAt = [this](double x) {
            return std::floor(x * m_canvasScale + 1e-9);
        };
        const double pointerPixel = devicePixelAt(pointer.x());
        double grabbed = m_panOriginLeft + devicePixelAt(m_panOriginX) / view.canvasZoom;
        const double desired = grabbed - pointerPixel / view.canvasZoom;
        const auto maxLeft = static_cast<double>(view.lastLeft);
        const double left = std::clamp(desired, 0.0, maxLeft);
        const bool held = desired <= 0.0 || desired >= maxLeft;
        if (left != desired) {
            m_panOriginLeft = left;
            m_panOriginX = pointer.x();
            grabbed = left + pointerPixel / view.canvasZoom;
        }
        // Anchored at its middle, on the whole pixels of the canvases' grid
        // (gridSubpixelOffset) that draw the pixel grabbed, and the column
        // in it, on the crosshair's pixel. Rounded from `left`, the column
        // there was a column off it for up to half the pointer's positions,
        // 21 ms at the default zoom (#733); on whole columns, the canvas of
        // a fractional zoom was drawn between device pixels (#863). Where
        // the pixel the time is on starts in the column before, the column's
        // first pixel is held instead. A pixel to a column within a
        // thousandth is a column to a pixel.
        const double zoom = view.canvasZoom;
        const double grabbedColumn = std::floor(grabbed + 1e-9);
        double grabbedPixel = std::floor(grabbed * zoom + 1e-6);
        if (zoom > 1.0) {
            grabbedPixel = std::max(grabbedPixel, std::ceil(grabbedColumn * zoom - 1e-6));
        }
        // Held at an end of the track, it stays there.
        const double drawnLeft = held ? left
            : std::abs(zoom - 1.0) <= 0.001
            ? grabbedColumn - std::floor(pointerPixel / zoom + 1e-9)
            : (grabbedPixel - pointerPixel) / zoom;
        anchorSeconds = (drawnLeft + 0.5 * static_cast<double>(view.windowColumns))
            / view.columnsPerSecond;
        // The time grabbed, within that column: what the lanes' readout
        // shows at the pointer while the pan lasts.
        pointerSeconds = grabbed / view.columnsPerSecond;
    }
    if (startsPan) {
        // Where it glides back from is reckoned from the view's width.
        reportFollowGeometry();
        follow->setPanning(true);
        emit panningChanged();
    }
    follow->detach(anchorSeconds, 0.5, pointerSeconds);
    followChanged();
}

void SpectrogramItem::moveDraggedCrosshair(QPointF pointer) {
    bool shown = false;
    {
        QMutexLocker lock(&m_stateMutex);
        if (!pointerOnLocked() || m_hoverPosition == pointer) {
            return;
        }
        m_hoverPosition = pointer;
        shown = m_crosshairEnabled;
        if (shown) {
            m_crosshairDirty = true;
        }
    }
    // The lane that has the button gets no hover while it is held: it tells
    // the plot where the pointer is itself.
    emit crosshairHoverChanged(pointer.x());
    if (shown) {
        update();
    }
}

void SpectrogramItem::mouseReleaseEvent(QMouseEvent *event) {
    // The button pressed on the lane is let go: from here the pointer is on
    // it while it hovers it.
    if (event->buttons() == Qt::NoButton) {
        setPointerHeld(false);
    }
    if (event->button() != Qt::MiddleButton || !m_panPressed) {
        event->ignore();
        return;
    }
    event->accept();
    // A middle click that did not drag starts autoscroll, unless it stopped
    // autoscroll; a drag pans.
    const bool click = !m_panning && ViewAutoscroll::isClick(m_panPressPosition, event->position())
        && !m_panStopsAutoscroll;
    const QPointF pressed = m_panPressPosition;
    m_panScenePosition = mapToScene(event->position());
    mouseUngrabEvent();
    if (click) {
        startAutoscroll(pressed);
    }
}

qint64 SpectrogramItem::autoscrollNowNs() const {
    return monotonicNs(m_now());
}

void SpectrogramItem::startAutoscroll(QPointF position) {
    SpectrogramViewFollow *follow = m_viewFollow.data();
    if (follow == nullptr || m_autoscroll.active()) {
        return;
    }
    double anchorSeconds = 0.0;
    {
        QMutexLocker lock(&m_stateMutex);
        // A rolling view stays live.
        if (m_displayMode != 1) {
            return;
        }
        const RequestedView view =
            requestedViewLocked(std::max(0.0, currentRenderPositionSecondsLocked(m_now())));
        // The whole track has nowhere to scroll to.
        if (!view.valid
            || view.windowColumns * 100 / view.estimateCount >= kCenteredWholeTrackPercent) {
            return;
        }
        // The view stays where it is, anchored at its middle, as a drag
        // anchors it.
        anchorSeconds = (static_cast<double>(view.left) - view.drawX / view.canvasZoom
                            + 0.5 * static_cast<double>(view.windowColumns))
            / view.columnsPerSecond;
    }
    // Where it glides back from, once autoscroll stops, is reckoned from the
    // view's width.
    reportFollowGeometry();
    follow->setAutoscrolling(true);
    if (!detached()) {
        follow->detach(anchorSeconds, 0.5);
    }
    m_autoscroll.start(position);
    followChanged();
}

bool SpectrogramItem::autoscrollBy(double viewsPerSecond, double seconds) {
    SpectrogramViewFollow *follow = m_viewFollow.data();
    if (follow == nullptr || !follow->autoscrolling()) {
        return false;
    }
    double anchorSeconds = 0.0;
    double anchorFraction = 0.5;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_displayMode != 1) {
            return false;
        }
        const SpectrogramViewFollow::Snapshot anchored = followSnapshotLocked();
        if (anchored.state.mode != ViewFollow::Mode::Detached) {
            return false;
        }
        const RequestedView view =
            requestedViewLocked(std::max(0.0, currentRenderPositionSecondsLocked(m_now())));
        if (!view.valid) {
            return false;
        }
        const double spanSeconds =
            static_cast<double>(view.windowColumns) / view.columnsPerSecond;
        const double speed = std::clamp(viewsPerSecond * spanSeconds,
            -kAutoscrollMaxSecondsPerSecond, kAutoscrollMaxSecondsPerSecond);
        // From the view as it shows, held within the track, so that a view
        // held at an end moves back from there at once.
        const double lastLeft =
            static_cast<double>(view.lastLeft)
            / view.columnsPerSecond;
        const double left = std::clamp(
            anchored.anchorSeconds - anchored.anchorFraction * spanSeconds, 0.0, lastLeft);
        const double next = std::clamp(left + speed * seconds, 0.0, lastLeft);
        if (next == left) {
            return false;
        }
        // The anchor is not rounded to the view's columns, so that a slow
        // scroll, by less than a column a frame, still moves the view.
        anchorFraction = anchored.anchorFraction;
        anchorSeconds = next + anchorFraction * spanSeconds;
    }
    // The analysis is told where the view is at most every
    // SpectrogramViewFollow::kBackendAnchorIntervalMs, as for a drag.
    follow->detach(anchorSeconds, anchorFraction);
    followChanged();
    return true;
}

void SpectrogramItem::autoscrollStopped() {
    SpectrogramViewFollow *follow = m_viewFollow.data();
    if (follow == nullptr) {
        return;
    }
    double position = 0.0;
    {
        QMutexLocker lock(&m_stateMutex);
        position = std::max(0.0, currentRenderPositionSecondsLocked(m_now()));
    }
    follow->setAutoscrolling(false);
    reportFollowGeometry();
    // Armed for where the playhead is as autoscroll stops, as at the end
    // of a drag.
    follow->arm(position);
}

void SpectrogramItem::mouseUngrabEvent() {
    setPointerHeld(false);
    if (!m_panPressed) {
        return;
    }
    setPanPressed(false);
    endPan();
    SpectrogramViewFollow *follow = m_viewFollow.data();
    if (follow == nullptr) {
        return;
    }
    double position = 0.0;
    {
        QMutexLocker lock(&m_stateMutex);
        position = std::max(0.0, currentRenderPositionSecondsLocked(m_now()));
    }
    follow->setPanning(false);
    reportFollowGeometry();
    // Armed for where the playhead is as the user lets go, whether the
    // press dragged or not: see ViewFollow::Arm.
    follow->arm(position);
}

void SpectrogramItem::setPanPressed(bool pressed) {
    if (m_panPressed == pressed) {
        return;
    }
    m_panPressed = pressed;
    emit panPressedChanged();
}

void SpectrogramItem::endPan() {
    if (!m_panning) {
        return;
    }
    m_panning = false;
    emit panningChanged();
}

void SpectrogramItem::wheelEvent(QWheelEvent *event) {
    if (!m_zoomEnabled) {
        event->ignore();
        return;
    }
    // Touchpads and high-resolution wheels zoom by part of a notch.
    // Pixel-only events count kWheelPixelsPerNotch pixels per notch.
    constexpr double kWheelAngleUnitsPerNotch = 120.0;
    constexpr double kWheelPixelsPerNotch = 120.0;
    double steps = event->angleDelta().y() / kWheelAngleUnitsPerNotch;
    if (event->angleDelta().y() == 0) {
        steps = event->pixelDelta().y() / kWheelPixelsPerNotch;
    }
    if (steps == 0.0) {
        // Horizontal scrolling is for someone else.
        event->ignore();
        return;
    }
    event->accept();
    emit wheelZoomed(mapToScene(event->position()));

    constexpr double kZoomStepFactor = 1.25;
    SpectrogramViewFollow *follow = m_viewFollow.data();
    QMutexLocker lock(&m_stateMutex);
    const double minZoom = minimumZoomLevelLocked().value_or(1.0);
    const double maxZoom = maximumZoomLevelLocked();
    const double currentZoom = m_zoomLevel;
    // A changed estimate or a wider view can put the current zoom
    // below the limit. Scrolling out must never zoom in, or move the
    // anchor of a detached view when the zoom cannot change.
    if ((steps < 0 && currentZoom <= minZoom) || (steps > 0 && currentZoom >= maxZoom)) {
        return;
    }
    // A view the user moved zooms about the pointer: the time under it
    // stays there. One that follows the playhead, or glides back to it,
    // zooms about the playhead.
    double pointerSeconds = -1.0;
    const double pointerFraction = event->position().x() / std::max(1.0, width());
    const double position = std::max(0.0, currentRenderPositionSecondsLocked(m_now()));
    if (follow != nullptr && m_displayMode == 1
        && followStateLocked(position).mode == ViewFollow::Mode::Detached) {
        // Reckoned from the anchor, which the view keeps at its fraction of
        // the width to within a column, so that zooms in a row about one
        // place do not drift by those columns.
        // A view held at an end of the track is not where its anchor would
        // put it: there, the time the view shows at the pointer.
        const SpectrogramViewFollow::Snapshot anchored = followSnapshotLocked();
        const RequestedView view = requestedViewLocked(position);
        const bool atAnchor = view.valid
            && view.left == detachedPlacement(anchored.anchorSeconds * view.columnsPerSecond
                - anchored.anchorFraction * static_cast<double>(view.windowColumns),
                view.canvasZoom, view.lastLeft).left;
        pointerSeconds = atAnchor
            ? anchored.anchorSeconds + (pointerFraction - anchored.anchorFraction)
                * static_cast<double>(view.windowColumns) / view.columnsPerSecond
            : viewSecondsAtLocked(event->position().x());
    }
    lock.unlock();
    if (pointerSeconds >= 0.0) {
        follow->detach(pointerSeconds, pointerFraction);
    }
    const double newZoom = std::clamp(
        currentZoom * std::pow(kZoomStepFactor, steps),
        minZoom, maxZoom);
    emit zoomRequested(newZoom);
    if (m_panning) {
        // A drag goes on from the zoomed view.
        QMutexLocker panLock(&m_stateMutex);
        const RequestedView view =
            requestedViewLocked(std::max(0.0, currentRenderPositionSecondsLocked(m_now())));
        if (view.valid) {
            m_panOriginLeft = static_cast<double>(view.left) - view.drawX / view.canvasZoom;
            m_panOriginX = event->position().x();
        }
    }
}

double SpectrogramItem::pixelToFrequencyHzLocked(int pixelY, int viewHeight) const {
    if (viewHeight <= 0 || m_binsPerColumn <= 1
        || static_cast<int>(m_iToBin.size()) != viewHeight) {
        return -1.0;
    }
    const int row = viewHeight - 1 - pixelY;
    if (row < 0 || row >= static_cast<int>(m_iToBin.size())) {
        return -1.0;
    }
    const int bin = m_iToBin[static_cast<size_t>(row)];
    return static_cast<double>(bin) * binHzLocked();
}

double SpectrogramItem::binHzLocked() const {
    const int fftSize = m_fftSize > 0 ? m_fftSize : 2 * std::max(1, m_binsPerColumn - 1);
    return static_cast<double>(m_sampleRateHz) / static_cast<double>(fftSize);
}

double SpectrogramItem::topFrequencyHzLocked() const {
    return static_cast<double>(std::max(0, m_binsPerColumn - 1)) * binHzLocked();
}

int SpectrogramItem::frequencyToPixelYLocked(double freqHz, int viewHeight) const {
    if (viewHeight <= 0 || m_binsPerColumn <= 1
        || static_cast<int>(m_iToBin.size()) != viewHeight) {
        return -1;
    }
    return frequencyRowFromTop(m_iToBin, m_binsPerColumn, binHzLocked(), freqHz);
}

void SpectrogramItem::updateCrosshairOverlayLocked(
    int width, int height,
    qint64 displayLeft, bool rollingMode,
    double columnsPerSecond, double drawX) {
    // width, height and drawX are in device pixels.
    const double scale = m_canvasScale;
    const double logicalDrawX = drawX / scale;
    m_crosshair = SpectrogramOverlayLayout{};
    m_crosshair.size = QSize(width, height);
    m_crosshairVerticalLineRect = QRect();
    m_crosshairHorizontalLineRect = QRect();
    m_crosshairDirty = false;
    m_crosshairCachedDisplayLeft = displayLeft;
    m_crosshairCachedDrawX = logicalDrawX;
    m_crosshairCachedRollingMode = rollingMode;
    m_crosshairCachedBinsPerColumn = m_binsPerColumn;
    // While a zoom's preview shows the canvas scaled, the readout reads it
    // as it shows: the time where a click there seeks (viewSecondsAtLocked).
    const bool preview = m_zoomPreviewShown && m_zoomPreviewPixelsPerSecond > 0.0;
    m_crosshairCachedPreview = m_zoomPreviewShown;
    m_crosshairCachedPreviewAnchorSeconds = m_zoomPreviewAnchorSeconds;
    m_crosshairCachedPreviewAnchorX = m_zoomPreviewAnchorX;
    m_crosshairCachedPreviewPixelsPerSecond = m_zoomPreviewPixelsPerSecond;
    // The vertical line is at the plot's one x in every lane, the pointer's
    // own too, so that all draw it on one column in every frame: the lane
    // with the pointer drew its own, which the others' shared x was not in
    // every frame (2 px apart at a drag's start, H15). A lane on its own,
    // with none shared, draws it at its pointer.
    const bool localHover = pointerOnLocked();
    const bool hasSharedX = m_crosshairSharedX >= 0.0;
    if (!m_crosshairEnabled || (!localHover && !hasSharedX)
        || width <= 0 || height <= 0) {
        publishCrosshairReadoutLocked(QString());
        return;
    }
    // While a drag pans the view, the time it grabbed (see below).
    const double panPointerSeconds =
        rollingMode || preview ? std::numeric_limits<double>::quiet_NaN()
                               : followSnapshotLocked().panPointerSeconds;

    // The crosshair is on the device column and row under the pointer.
    const int deviceX = crosshairDeviceColumnLocked(
        hasSharedX ? m_crosshairSharedX : m_hoverPosition.x(), width);
    const int deviceY = crosshairDeviceColumnLocked(m_hoverPosition.y(), height);
    const int lineWidth = deviceLineWidth(scale);
    m_crosshair.valid = true;

    // Dashed lines: full height on all panes (spanning them visually), and
    // full width on the hovered pane.
    m_crosshairVerticalLineRect = QRect(deviceX, 0, lineWidth, height);
    m_crosshair.images.push_back({SpectrogramOverlayImage::DashedColumn, QString(), height,
        QRectF(deviceX / scale, 0.0, lineWidth / scale, height / scale), QString(),
        SpectrogramOverlayImage::Own});
    const double lineX = static_cast<double>(deviceX) / scale;
    const double lineY = static_cast<double>(deviceY) / scale;
    // The time at the line, in the columns' time, as the preview shows it.
    const double previewSeconds = preview
        ? m_zoomPreviewAnchorSeconds + (lineX - m_zoomPreviewAnchorX) / m_zoomPreviewPixelsPerSecond
        : std::numeric_limits<double>::quiet_NaN();

    // The readout, on the axes: the frequency and the level at the pointer
    // on the hovered pane's right edge, and the time on the bottom edge of
    // the lowest pane.
    QString valueText;
    if (localHover) {
        m_crosshairHorizontalLineRect = QRect(0, deviceY, width, lineWidth);
        m_crosshair.images.push_back({SpectrogramOverlayImage::DashedRow, QString(), width,
            QRectF(0.0, lineY, width / scale, lineWidth / scale), QString(),
            SpectrogramOverlayImage::CrosshairValue});
        const double freqHz = pixelToFrequencyHzLocked(deviceY, height);
        if (freqHz >= 0.0) {
            // The level of the column at the line: in a preview, the one it
            // shows at that time, of the ring the zoom's session replaced,
            // or else of the columns at hand. Read from the session's own,
            // which come from the playhead on, it said "— dB" for a frame
            // at each wheel notch and on Reset Zoom (H23).
            // While a drag pans the view, the column grabbed, which the
            // pixel under the line shows: zoomed out, of the columns it
            // shows, the first is not always that one (#863).
            double columnF = preview
                ? previewSeconds * columnsPerSecond
                    + (rollingMode ? static_cast<double>(m_rollingEpoch) : 0.0)
                : static_cast<double>(displayLeft)
                    + (lineX - logicalDrawX) / std::max(1e-9, effectiveZoomLocked());
            if (std::isfinite(panPointerSeconds)) {
                columnF = panPointerSeconds * columnsPerSecond;
            }
            const quint8 *bins = preview ? shownColumnLocked(previewSeconds + m_streamOrigin) : nullptr;
            int binCount = bins != nullptr ? m_shownColumns.ring.bins() : m_ring.bins();
            if (bins == nullptr && std::isfinite(columnF)) {
                // A hair short of a column's start, as reckoned through
                // logical pixels, is on it: that column is drawn there, and
                // a pan holds the column grabbed there (#733).
                bins = ringColumnLocked(
                    static_cast<qint64>(std::floor(columnF + 1e-9)), rollingMode);
            }
            const int row = height - 1 - deviceY;
            // Without one, the level's field stays, with a dash for its
            // number, so the readout keeps its form.
            QString level = crosshairDecibels(std::numeric_limits<double>::quiet_NaN());
            QString coordinate = crosshairFrequency(freqHz);
            if (m_spectralPlot) {
                const int index = m_iToBin[static_cast<size_t>(row)];
                coordinate = (m_spectralPlot & 255U) == 3
                    ? i18nc("@info phase difference in degrees", "%1°", 180 - index)
                    : i18nc("@info pan from left to right", "%1%", qRound((180 - index) / 1.8));
                if (bins && binCount == PairBytes && index >= 0 && index < PairRows) {
                    const auto *pixel = pairPeak(bins, mappedBinRange(m_iToBin, row, PairRows));
                    if (pixel[3]) {
                        const int peak = pixel[4] + 256 * pixel[5];
                        coordinate = i18nc("@info %1 is pan or phase, %2 the strongest frequency", "%1, %2",
                            coordinate, crosshairFrequency(peak * binHzLocked()));
                        level = crosshairDecibels((pixel[3] - 1) * 150.0 / 254.0 - 150.0,
                            -SpectrogramColorMap::clampedDbRange(m_dbRange));
                    }
                }
            } else if (bins != nullptr && row >= 0 && row < static_cast<int>(m_iToBin.size())) {
                const int bin = m_iToBin[static_cast<size_t>(row)];
                if (bin >= 0 && bin < binCount) {
                    // 1..255 spans -150..0 dBFS; 0 is silence.
                    const int value = bins[bin];
                    level = crosshairDecibels(value == 0
                        ? -std::numeric_limits<double>::infinity()
                        : (static_cast<double>(value - 1) / 254.0) * 150.0 - 150.0,
                        -SpectrogramColorMap::clampedDbRange(m_dbRange));
                }
            }
            valueText = i18nc("@info %1 is a frequency, %2 a level", "%1, %2",
                              coordinate, level);
        }
    }
    QString timeText;
    if (m_showCrosshairTime) {
        // While a drag pans the view, the time it grabbed, from the pan's
        // continuous transform: from the view's whole columns, it rolled
        // across a digit and back mid-drag (1:10.0, 1:09.9, 1:10.0).
        double continuousTime = previewSeconds;
        if (!preview) {
            continuousTime = std::isfinite(panPointerSeconds)
                ? panPointerSeconds
                : pixelToTimeSeconds(lineX, displayLeft, rollingMode, m_rollingEpoch,
                      columnsPerSecond, logicalDrawX, effectiveZoomLocked());
        }
        const double trackTime = crosshairTrackTimeLocked(continuousTime);
        if (std::isfinite(trackTime)) {
            // As finely as the view resolves it, by the waveform's rule: a
            // device pixel, or an analysis column where that is longer.
            const double devicePixelsPerSecond = preview
                ? m_zoomPreviewPixelsPerSecond * scale
                : columnsPerSecond * std::max(1e-9, effectiveZoomLocked() * scale);
            const double secondsPerColumn = std::max(
                1.0 / devicePixelsPerSecond, 1.0 / columnsPerSecond);
            timeText = CrosshairReadout::formatCrosshairTime(
                trackTime, CrosshairReadout::crosshairTimeDecimals(secondsPerColumn));
        }
    }

    const QFontMetrics metrics(CrosshairReadout::font(m_textScale));
    const auto plateFor = [&](const QString &text, int textWidth) {
        return text.isEmpty()
            ? QSize()
            : CrosshairReadout::plateSize(textWidth, metrics, m_readoutColors, m_textScale);
    };
    const int logicalWidth = std::max(1, static_cast<int>(std::floor(width / scale + 1e-6)));
    const int logicalHeight = std::max(1, static_cast<int>(std::floor(height / scale + 1e-6)));
    // The time's plate is as wide as its widest digits, so it doesn't
    // twitch as they change.
    const QSize timePlate = plateFor(timeText, CrosshairReadout::widestDigitsWidth(timeText, metrics));
    // The frequency scale, and whether a label of it is beside the time.
    CrosshairReadout::RightScale rightScale;
    if (m_gridEnabled && m_freqGrid.valid) {
        rightScale.width = m_freqScaleWidth;
        const double timeTop = logicalHeight - CrosshairReadout::kEdgeMargin
            - timePlate.height() - CrosshairReadout::kGap;
        for (const SpectrogramOverlayImage &label : m_freqGrid.images) {
            rightScale.reachesBottom = rightScale.reachesBottom || label.rect.bottom() > timeTop;
        }
    }
    // Whether a plate shows goes by the widest text it can have, so it
    // doesn't come and go as the level and time under the pointer change.
    const auto widestPlate = [&](int textWidth) {
        return CrosshairReadout::plateSize(textWidth, metrics, m_readoutColors, m_textScale).width();
    };
    const auto [valueRect, timeRect] = CrosshairReadout::plateRects(
        logicalWidth, logicalHeight,
        static_cast<int>(std::floor(lineX)), static_cast<int>(std::floor(lineY)),
        plateFor(valueText, metrics.horizontalAdvance(valueText)), timePlate, m_reservedCorner, rightScale,
        m_laneHeadBounds.isEmpty() ? QRect() : m_laneHeadBounds.toAlignedRect(),
        widestPlate(crosshairWidestValueWidthLocked()),
        timeText.isEmpty()
            ? 0 : widestPlate(CrosshairReadout::widestDigitsWidth(timeText, metrics)));
    QStringList readout;
    if (valueRect.isValid()) {
        m_crosshair.images.push_back({SpectrogramOverlayImage::ReadoutPlate, valueText, 0,
            QRectF(valueRect), QString(), SpectrogramOverlayImage::CrosshairValue});
        readout.push_back(valueText);
        // Where the plate is clamped away from the line, the link to it, in
        // the device pixels the plate's image is placed on, the scale's
        // ink cased in its outline.
        const QRect devicePlate(QPoint(static_cast<int>(std::lround(valueRect.x() * scale)),
                                       static_cast<int>(std::lround(valueRect.y() * scale))),
            QSize(static_cast<int>(std::ceil(valueRect.width() * scale - 1e-6)),
                  static_cast<int>(std::ceil(valueRect.height() * scale - 1e-6))));
        m_crosshair.lines = CrosshairReadout::plateLink(devicePlate, deviceY, lineWidth, scale);
        m_crosshair.casing = lineWidth;
    }
    if (timeRect.isValid()) {
        m_crosshair.images.push_back({SpectrogramOverlayImage::ReadoutPlate, timeText, 0,
            QRectF(timeRect), QString(), SpectrogramOverlayImage::CrosshairTime});
        readout.push_back(timeText);
    }
    publishCrosshairReadoutLocked(readout.join(QLatin1Char('\n')));
    nameOverlayImagesLocked(m_crosshair);
}

int SpectrogramItem::crosshairWidestValueWidthLocked() {
    const double topHz = m_spectralPlot ? m_sampleRateHz * 0.5 : topFrequencyHzLocked();
    const int prefix = m_spectralPlot
        ? QFontMetrics(CrosshairReadout::font(m_textScale)).horizontalAdvance(QStringLiteral("−180°, ")) : 0;
    return prefix + m_crosshairWidestValue.get(
        CrosshairReadout::font(m_textScale), topHz, [topHz](const QFontMetrics &metrics) {
            // Each form at its most digits, as the readout's formatters write
            // them: the hertz just under a kilohertz, which round up to
            // "1000 Hz", and the top of the band, which can round up in
            // kilohertz. A lower frequency has no more digits in its form.
            const double underKilohertz = std::nextafter(1000.0, 0.0);
            int widest = 0;
            for (const double hz : {std::min(topHz, underKilohertz), topHz}) {
                for (const QString &level : {crosshairDecibels(-150.0), crosshairDecibels(-151.0, -150.0),
                                             crosshairDecibels(-std::numeric_limits<double>::infinity())}) {
                    widest = std::max(widest, CrosshairReadout::widestDigitsWidth(
                        i18nc("@info %1 is a frequency, %2 a level", "%1, %2",
                              crosshairFrequency(hz), level),
                        metrics));
                }
            }
            return widest;
        });
}

void SpectrogramItem::publishCrosshairReadoutLocked(const QString &readout) {
    if (readout == m_crosshairLaidOutReadout) {
        return;
    }
    m_crosshairLaidOutReadout = readout;
    // Laid out on the render thread; the property is the GUI thread's.
    QMetaObject::invokeMethod(this, [this, readout] {
        if (m_crosshairReadout == readout) {
            return;
        }
        m_crosshairReadout = readout;
        emit crosshairReadoutChanged();
    }, Qt::QueuedConnection);
}

double SpectrogramItem::crosshairTrackTimeLocked(double continuousTime) const {
    const double trackTime = continuousTime - m_gaplessPositionOffset;
    if (trackTime >= 0.0) {
        return trackTime;
    }
    // Before a gapless boundary, the previous track's columns: it starts
    // at its own offset, before the current track's.
    if (m_previousTrackPositionOffset < m_gaplessPositionOffset
        && continuousTime >= m_previousTrackPositionOffset) {
        return continuousTime - m_previousTrackPositionOffset;
    }
    return std::numeric_limits<double>::quiet_NaN();
}

void SpectrogramItem::nameOverlayImagesLocked(SpectrogramOverlayLayout &layout) const {
    if (layout.images.isEmpty()) {
        return;
    }
    const OverlayTextFonts fonts = overlayTextFonts(m_textScale);
    for (SpectrogramOverlayImage &image : layout.images) {
        image.key = overlayImageKey(image, m_canvasScale, m_readoutColors, m_floorColor, fonts);
    }
}

int SpectrogramItem::crosshairDeviceColumnLocked(double logical, int devicePixelCount) const {
    return std::clamp(
        static_cast<int>(std::floor(logical * m_canvasScale + 1e-9)), 0, devicePixelCount - 1);
}

void SpectrogramItem::updateFreqGridOverlayLocked(int width, int height) {
    // The crosshair's readout keeps clear of the scale's labels, so it is
    // laid out again when they move.
    QVector<QRectF> previousLabels;
    for (const SpectrogramOverlayImage &label : m_freqGrid.images) {
        previousLabels.push_back(label.rect);
    }
    const auto noteLabelsMoved = qScopeGuard([this, previousLabels] {
        QVector<QRectF> labels;
        for (const SpectrogramOverlayImage &label : m_freqGrid.images) {
            labels.push_back(label.rect);
        }
        if (labels != previousLabels) {
            m_crosshairDirty = true;
        }
    });
    m_freqGrid = SpectrogramOverlayLayout{};
    m_freqGrid.size = QSize(width, height);
    m_freqGridDirty = false;
    m_freqScaleWidth = 0;
    m_freqGridCachedSampleRateHz = m_sampleRateHz;
    m_freqGridCachedBinsPerColumn = m_binsPerColumn;
    if (!m_gridEnabled || width <= 0 || height <= 0 || m_binsPerColumn <= 1) {
        return;
    }
    if (m_spectralPlot) {
        return; // The pair overlay owns the vertical scale and guides.
    }
    m_freqGrid.valid = true;

    // The frequency scale, inside the plot on its right: for each label a
    // 4 px tick on the label's outer side, flush at the plot's edge, and the
    // label kFrequencyScaleLabelGap before the edge, centred on its tick:
    // "15 kHz -|" (a tick on the label's plot side read as a minus sign,
    // "- 15 kHz"). Beside the level meter each label has its bracket
    // instead, clear of the meter's seam (see kFrequencyScaleMarkClearance).
    // Ticks on the canvas's device rows; labels laid out in logical pixels.
    const double scale = m_canvasScale;
    const int lineWidth = deviceLineWidth(scale);
    const int tickWidth = devicePixels(kFrequencyScaleTickLength, scale);
    const int markRight = std::max(0, width - devicePixels(kFrequencyScaleMarkClearance, scale));
    // The stroke's arms over and under the row, the nearest to its whole
    // height at 1x at fractional scales too (rounded down at 125 %, it was
    // 5.6 px; each arm rounded on its own at 150 %, 8 px).
    const int markReach = std::max(1, static_cast<int>(std::lround(
        ((2 * kFrequencyScaleMarkReach + 1) * scale - lineWidth) / 2.0)));
    const int labelGap = frequencyScaleLabelGapLocked();
    // Each tick cased in the labels' outline, so it reads over hot data as
    // they do (bare, it vanished into a bright broadband field, H29).
    m_freqGrid.casing = devicePixels(kScaleLabelOutline, scale);
    QVector<FrequencyScaleTick> ticks = frequencyScaleTicks(
        m_iToBin, m_binsPerColumn, binHzLocked(), width, height, scale,
        frequencyScaleTopClearanceLocked(), labelGap, m_textScale);
    // A lane too short for any label clear of the usual band at its top,
    // as each of 5.1's six in the main window (some 70 px), keeps clear of
    // only what is there, the corner's controls where they reach into it or
    // else its edge, by 2 px, and its labels need only be 4 px apart. Its top and
    // middle labels then show where they fit (with none, no lane had a
    // frequency to read). Under the corner's controls, which leave such a
    // lane only its lower half, finer round steps where its own step finds
    // none: on the log scale that half holds only the low frequencies.
    if (ticks.isEmpty()) {
        constexpr int kShortLaneLabelSpacing = 4;
        for (const double interval : {0.0, 5000.0, 1000.0, 500.0, 100.0}) {
            ticks = frequencyScaleTicks(
                m_iToBin, m_binsPerColumn, binHzLocked(), width, height, scale,
                frequencyScaleShortLaneTopClearanceLocked(), labelGap, m_textScale, kShortLaneLabelSpacing,
                interval);
            if (!ticks.isEmpty()) {
                break;
            }
        }
    }
    for (const FrequencyScaleTick &tick : std::as_const(ticks)) {
        m_freqScaleWidth = std::max(m_freqScaleWidth, labelGap + static_cast<int>(tick.labelRect.width()));
        if (m_scaleTicksShown) {
            m_freqGrid.lines.push_back(
                QRect(std::max(0, width - tickWidth), tick.pixelY, std::min(tickWidth, width), lineWidth));
        } else {
            // The stroke, centred on the row, then the notch.
            const int strokeLeft = std::max(0, markRight - lineWidth);
            const int top = std::max(0, tick.pixelY - markReach);
            const int bottom = std::min(height, tick.pixelY + lineWidth + markReach);
            m_freqGrid.lines.push_back(QRect(strokeLeft, top, markRight - strokeLeft, bottom - top));
            // From the label's end and its gap, on the nearest device pixel.
            const int notchLeft = std::clamp(
                static_cast<int>(std::lround((tick.labelRect.right() + kFrequencyScaleMarkLabelGap) * scale)),
                0, strokeLeft);
            m_freqGrid.lines.push_back(QRect(notchLeft, tick.pixelY, strokeLeft - notchLeft, lineWidth));
        }
        m_freqGrid.images.push_back(
            {SpectrogramOverlayImage::ScaleLabel, tick.label, 0, tick.labelRect, QString()});
    }
    nameOverlayImagesLocked(m_freqGrid);
}

int SpectrogramItem::frequencyScaleTopClearanceLocked() const {
    // Labels this close to the lane's top, where its label and the mode
    // switch are, are left out: 34 px, or 2 px past the controls in the
    // corner when they reach further down, as below a viewer's title strip.
    constexpr int kTopClearance = 34;
    return std::max(kTopClearance, static_cast<int>(std::ceil(m_reservedCorner.height())) + 2);
}

int SpectrogramItem::frequencyScaleShortLaneTopClearanceLocked() const {
    // 2 px from the lane's top edge, as from the corner's controls where
    // they reach into the lane, and 2 px under the time scale's labels
    // where it runs along the lane's top (5 px under its edge).
    constexpr int kEdgeClearance = 2;
    int clearance = kEdgeClearance;
    if (m_reservedCorner.height() > 0.0) {
        clearance = std::max(clearance, static_cast<int>(std::ceil(m_reservedCorner.height())) + 2);
    }
    if (m_showTimeLabels) {
        clearance = std::max(clearance, 5 + scaleLabelSize(QStringLiteral("0:00"), m_textScale).height() + 2);
    }
    return clearance;
}

int SpectrogramItem::frequencyScaleLabelGapLocked() const {
    // Beside the meter, the bracket's stroke and notch are between the
    // label and the seam.
    return m_scaleTicksShown
        ? kFrequencyScaleLabelGap
        : kFrequencyScaleMarkClearance + 1 + kFrequencyScaleMarkNotch + kFrequencyScaleMarkLabelGap;
}

void SpectrogramItem::updateRestGridOverlayLocked(int width, int height) {
    // width and height are in device pixels.
    m_restGrid = SpectrogramOverlayLayout{};
    m_restGrid.size = QSize(width, height);
    if (width <= 0 || height <= 0) {
        return;
    }
    const double scale = m_canvasScale;
    const int lineWidth = deviceLineWidth(scale);
    // Every line runs the lane's width, none cut for a plate: the plates
    // are over the lane's top band, which has none (cut beside the plates,
    // at a length of its own in each lane, and dimmer there, the first line
    // read as a broken one).
    if (!m_gridEnabled) {
        // With nothing to label, evenly spaced: a silent lane (the ticks'
        // rows left the band over the top one some 80 px to the others' 45).
        m_restGrid.valid = true;
        for (int line = 1; line <= m_restLineCount; ++line) {
            const int y = static_cast<int>(
                std::lround(static_cast<double>(height) * line / (m_restLineCount + 1)));
            m_restGrid.lines.push_back(QRect(0, y, width, lineWidth));
        }
        return;
    }
    if (m_analysisFftSize <= 1 || m_sampleRateHz <= 0) {
        return;
    }
    m_restGrid.valid = true;
    // With the scale shown, a line at each of its ticks, with its label:
    // the bins and rows a session at the analysis's settings will have at
    // the lane's rate, for the ticks the scale will then show. Each lane
    // leaves out those beside the plates in any, so the lanes are alike.
    const int bins = shownFrequencyBins(m_analysisFftSize, m_sampleRateHz, m_frequencyCap);
    const double binHz = static_cast<double>(m_sampleRateHz) / static_cast<double>(m_analysisFftSize);
    const std::vector<int> rowBins = frequencyRowBins(height, bins, binHz, m_logScale, nullptr);
    // With the scale's 2 px under them, as the corner's lane leaves.
    const int topClearance = std::max(
        frequencyScaleTopClearanceLocked(), static_cast<int>(std::ceil(m_restTopClearance)) + 2);
    for (const FrequencyScaleTick &tick : frequencyScaleTicks(
             rowBins, bins, binHz, width, height, scale, topClearance, frequencyScaleLabelGapLocked(),
             m_textScale)) {
        // Each ends 6 px before its label, whose digits it ran through, and
        // so clear of the meter's seam beside it too.
        const int end = std::max(
            0, static_cast<int>(std::floor((tick.labelRect.left() - kRestLineLabelGap) * scale + 1e-6)));
        m_restGrid.lines.push_back(QRect(0, tick.pixelY, end, lineWidth));
        m_restGrid.images.push_back(
            {SpectrogramOverlayImage::RestScaleLabel, tick.label, 0, tick.labelRect, QString()});
    }
    nameOverlayImagesLocked(m_restGrid);
}

void SpectrogramItem::updateTimeGridOverlayLocked(
    int width, int height, int padding,
    qint64 displayLeft,
    bool rollingMode, double columnsPerSecond, double drawX,
    const TimeGridPreviewMapping *preview) {
    // width, height, padding and drawX are in device pixels.
    m_timeGrid = SpectrogramOverlayLayout{};
    m_timeGrid.size = QSize(width + padding, height);
    m_timeGridDirty = false;
    m_timeGridRenderDisplayLeft = displayLeft;
    m_timeGridRenderDrawX = drawX;
    m_timeGridCachedRollingMode = rollingMode;
    m_timeGridPadding = padding;
    m_timeGridCachedPreview = preview != nullptr;
    m_timeGridPreviewMapping = preview != nullptr ? *preview : TimeGridPreviewMapping{};
    if (!m_gridEnabled || !m_showTimeLabels || width <= 0 || height <= 0
        || columnsPerSecond <= 0.0
        || (preview != nullptr
            && (!std::isfinite(preview->leftSeconds) || !(preview->devicePixelsPerSecond > 0.0)))) {
        m_timeGridPadding = 0;
        return;
    }
    m_timeGrid.valid = true;

    // The time scale, along the top edge of the first lane, where the
    // spectrogram is darkest: a 5 px tick down from the top and its label
    // under it. Each frame leaves out the ticks near the edges; see
    // timeScaleClearance().
    const double scale = m_canvasScale;
    const int lineWidth = deviceLineWidth(scale);
    const int tickHeight = devicePixels(5.0, scale);
    // Cased as the frequency scale's ticks.
    m_timeGrid.casing = devicePixels(kScaleLabelOutline, scale);
    // Laid out wider than the widget so that each frame can shift it
    // instead of laying it out again; the frame clips what it shifts out.
    const int renderWidth = width + padding;
    // At zoom 1, a label every 10 s, about 430 px apart; closer labels as
    // the view zooms in, down to tenths of a second for a short track
    // stretched to the view's width, and further ones as it zooms out.
    constexpr int minPixelSpacing = 240;

    static constexpr double kTimeCandidates[] = {
        0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600
    };
    // Spacing in logical pixels; positions in device pixels.
    const double secondsPerPixel = preview != nullptr
        ? scale / preview->devicePixelsPerSecond
        : 1.0 / (columnsPerSecond * effectiveZoomLocked());
    const double timeInterval = selectGridInterval(
        kTimeCandidates,
        static_cast<int>(std::size(kTimeCandidates)),
        secondsPerPixel,
        minPixelSpacing);

    // Compute time range for the full padded width.
    // These are in continuous (cross-track) time.
    // On a preview, by its mapping, which clicks and the crosshair read.
    const double cz = canvasZoomLocked();
    const auto timeAtPixel = [&](double pixelX) {
        return preview != nullptr
            ? preview->leftSeconds + pixelX / preview->devicePixelsPerSecond
            : pixelToTimeSeconds(
                pixelX, displayLeft, rollingMode, m_rollingEpoch, columnsPerSecond, drawX, cz);
    };
    const auto pixelAtTime = [&](double seconds) {
        return preview != nullptr
            ? (seconds - preview->leftSeconds) * preview->devicePixelsPerSecond
            : timeToPixelX(
                seconds, displayLeft, rollingMode, m_rollingEpoch, columnsPerSecond, drawX, cz);
    };
    const double timeLeft = timeAtPixel(0.0);
    const double timeRight = timeAtPixel(static_cast<double>(renderWidth - 1));

    // Convert to per-track time for grid line snapping and labels.
    // m_gaplessPositionOffset is the continuous-time value where the
    // current track starts (0 when no gapless transition has occurred).
    const double trackTimeLeft = timeLeft - m_gaplessPositionOffset;
    const double trackTimeRight = timeRight - m_gaplessPositionOffset;

    // Counted in steps, so that tenths do not drift from their labels.
    const auto firstStep = static_cast<qint64>(
        std::ceil(std::max(0.0, trackTimeLeft) / timeInterval - 1e-9));
    for (qint64 step = firstStep; static_cast<double>(step) * timeInterval <= trackTimeRight;
         ++step) {
        const double trackT = static_cast<double>(step) * timeInterval;
        // Convert per-track time back to continuous time for pixel positioning.
        const double continuousT = trackT + m_gaplessPositionOffset;
        const double pxF = pixelAtTime(continuousT);
        const int pixelX = static_cast<int>(std::round(pxF));
        if (pixelX < 0 || pixelX >= renderWidth) {
            continue;
        }
        m_timeGrid.lines.push_back(QRect(pixelX, 0, lineWidth, tickHeight));
        const QString label = formatTimeLabel(trackT, timeInterval);
        const QSize size = scaleLabelSize(label, m_textScale);
        m_timeGrid.images.push_back({SpectrogramOverlayImage::ScaleLabel, label, 0,
            QRectF(std::round(pixelX / scale) - size.width() / 2, 5.0,
                   size.width(), size.height()), QString()});
    }
    nameOverlayImagesLocked(m_timeGrid);
}

void SpectrogramItem::rebuildPalette() {
    // SpectrogramColorMap's colours. Our palette array: index 0 = brightest
    // (x=1), index N-1 = darkest (x=0).
    for (int i = 0; i < kGradientTableSize; ++i) {
        const double x = 1.0
            - static_cast<double>(i) / static_cast<double>(kGradientTableSize - 1);
        m_palette32[static_cast<size_t>(i)] = SpectrogramColorMap::colorAt(x);
    }

    // Build matching grayscale palette using luminance weights.
    for (int i = 0; i < kGradientTableSize; ++i) {
        const int r = qRed(m_palette32[static_cast<size_t>(i)]);
        const int g = qGreen(m_palette32[static_cast<size_t>(i)]);
        const int b = qBlue(m_palette32[static_cast<size_t>(i)]);
        // ITU-R BT.709 luminance.
        const int lum = std::clamp(
            static_cast<int>(0.2126 * r + 0.7152 * g + 0.0722 * b + 0.5),
            0, 255);
        m_palette32Gray[static_cast<size_t>(i)] = qRgb(lum, lum, lum);
    }
}

void SpectrogramItem::invalidateMapping() {
    m_iToBin.clear();
    m_mappingHeight = -1;
    m_lowResEnd = 0;
}

void SpectrogramItem::invalidateCanvas() {
    cancelPendingRasterLocked();
    invalidateBackdropLocked();
    m_canvasComplete = false;
    m_canvasProjection.reset();
    m_canvas = QImage();
    m_rasterTiles.clear();
    m_canvasDirty = true;
    m_canvasWriteX = 0;
    m_canvasFilledCols = 0;
    m_precomputedCanvasDisplayLeft = 0;
    m_precomputedCanvasDisplayRight = -1;
    m_precomputedCanvasViewRight = -1;
    m_precomputedCanvasRolling = false;
    m_precomputedCanvasDirty = true;
    m_precomputedCanvasSubpixelOffset = 0.0;
    m_canvasDamage.reset(0);
}

void SpectrogramItem::markCanvasStaleLocked() {
    // The canvas stays on screen until its replacement is rasterized.
    m_canvasDirty = true;
    m_precomputedCanvasDirty = true;
}

SpectrogramZoomPreview SpectrogramItem::staleCanvasAlignmentLocked(
    double canvasDrawX,
    int canvasPixels,
    double viewWidth,
    double viewDrawX,
    qint64 displayLeft,
    bool rollingMode,
    double canvasViewZoom,
    double columnsPerSecond) const {
    // In canvas pixels at this frame's scale; the canvas's own pixels may
    // be at another.
    SpectrogramZoomPreview alignment;
    const double canvasZoom = m_precomputedCanvasZoomLevel;
    // Centered columns are another track's after a track change: that
    // canvas stays as it is.
    if (canvasZoom <= 0.0
        || canvasViewZoom <= 0.0
        || m_precomputedCanvasDisplayRight < m_precomputedCanvasDisplayLeft
        || (!m_precomputedCanvasRolling
            && m_precomputedCanvasTrackToken != m_precomputedTrackToken)) {
        return alignment;
    }
    const double canvasColumnsPerSecond = m_precomputedCanvasColumnsPerSecond > 0.0
        ? m_precomputedCanvasColumnsPerSecond
        : columnsPerSecond;
    // Where the canvas's first pixel starts: before its first display
    // column, by as much as it has scrolled past it.
    const double canvasLeft = static_cast<double>(m_precomputedCanvasDisplayLeft)
        - m_precomputedCanvasSubpixelOffset / canvasZoom;
    // The canvas's first column, in this view's columns: the same ones in
    // the same mode and time scale (for rolling history, while the ring
    // keeps its write sequences), and else the column at its time.
    double viewColumn = canvasLeft;
    double scale = canvasViewZoom / canvasZoom;
    const bool sameColumns = rollingMode == m_precomputedCanvasRolling
        && std::abs(canvasColumnsPerSecond - columnsPerSecond) <= 1e-9 * columnsPerSecond
        && (!rollingMode || m_precomputedCanvasRingGeneration == m_ringGeneration);
    if (!sameColumns) {
        if (canvasColumnsPerSecond <= 0.0 || columnsPerSecond <= 0.0) {
            return alignment;
        }
        const double seconds =
            (canvasLeft - static_cast<double>(m_precomputedCanvasEpoch)) / canvasColumnsPerSecond;
        viewColumn = seconds * columnsPerSecond
            + (rollingMode ? static_cast<double>(m_rollingEpoch) : 0.0);
        scale = (canvasViewZoom * columnsPerSecond) / (canvasZoom * canvasColumnsPerSecond);
    }
    alignment.fromX = canvasDrawX;
    alignment.toX = viewDrawX + (viewColumn - static_cast<double>(displayLeft)) * canvasViewZoom;
    alignment.scale = scale;
    alignment.active = std::isfinite(scale)
        && scale > 0.0
        && std::isfinite(alignment.toX)
        && (std::abs(scale - 1.0) > 1e-9 || std::abs(alignment.toX - alignment.fromX) > 1e-6);
    if (!alignment.active) {
        return alignment;
    }
    // A jump, such as a seek, would move the canvas mostly or wholly off
    // screen and leave the view blank until its replacement arrives. It
    // stays where it is instead, as a zoom fill keeps it. A view the user
    // moves shows it at its own times, where the pointer took it: there it
    // would show columns at the wrong times.
    if (!rollingMode && viewMovedLocked()) {
        return alignment;
    }
    const auto visibleWidth = [viewWidth](double left, double right) {
        return std::max(0.0, std::min(right, viewWidth) - std::max(left, 0.0));
    };
    const double shown = visibleWidth(canvasDrawX, canvasDrawX + canvasPixels);
    const double aligned = visibleWidth(
        alignment.map(canvasDrawX), alignment.map(canvasDrawX + canvasPixels));
    if (aligned < 0.5 * std::min(shown * scale, viewWidth)) {
        alignment.active = false;
    }
    return alignment;
}

void SpectrogramItem::resizeCanvasDamageLocked() {
    const int width = m_canvas.isNull() ? 0 : m_canvas.width();
    if (m_canvasDamage.width() != width) {
        m_canvasDamage.reset(width);
    }
}

void SpectrogramItem::markCanvasColumnDirtyLocked(int x) {
    if (m_canvas.isNull() || x < 0 || x >= m_canvas.width()) {
        return;
    }
    resizeCanvasDamageLocked();
    m_canvasDamage.markColumn(x);
    // The rasterization's copy of this tile misses what is drawn now. A
    // copy of the whole canvas gets the column uploaded over it.
    if (m_rasterTileWidth > 0) {
        const int tileIndex = x / m_rasterTileWidth;
        if (tileIndex < m_rasterTiles.size()) {
            m_rasterTiles[tileIndex] = QImage();
        }
    }
}

void SpectrogramItem::markCanvasDirtyLocked() {
    resizeCanvasDamageLocked();
    m_canvasDamage.markAll();
}

SpectrogramCanvasUpload SpectrogramItem::takeCanvasUploadLocked(int tileWidth, bool all) {
    SpectrogramCanvasUpload upload;
    if (m_canvas.isNull() || m_canvas.width() <= 0) {
        return upload;
    }
    resizeCanvasDamageLocked();
    const int width = m_canvas.width();
    const int height = m_canvas.height();
    all = all || m_canvasDamage.all();
    if (tileWidth > 0) {
        const bool tileCopies = m_rasterTileWidth == tileWidth;
        for (int tileStart = 0; tileStart < width; tileStart += tileWidth) {
            const int tileEnd = std::min(width, tileStart + tileWidth);
            if (!all && !m_canvasDamage.anyIn(tileStart, tileEnd)) {
                continue;
            }
            // The rasterization's copy, if no column changed since.
            const int tileIndex = tileStart / tileWidth;
            QImage copy;
            if (tileCopies && tileIndex < m_rasterTiles.size()) {
                copy = std::exchange(m_rasterTiles[tileIndex], QImage());
            }
            if (copy.size() != QSize(tileEnd - tileStart, height)) {
                copy = m_canvas.copy(tileStart, 0, tileEnd - tileStart, height);
            }
            upload.parts.push_back({tileStart, std::move(copy)});
        }
        if (all) {
            m_rasterTiles.clear();
        }
    } else {
        const auto addChangedColumns = [&]() {
            m_canvasDamage.forEachRun([&](int first, int end) {
                upload.parts.push_back({first, m_canvas.copy(first, 0, end - first, height)});
            });
        };
        // Changes that would take more than one copy of the canvas take one.
        if (all || m_canvasDamage.columnCount() * 2 > width) {
            QImage whole;
            const bool rasterCopy = m_rasterTileWidth == 0
                && m_rasterTiles.size() == 1
                && m_rasterTiles.first().size() == m_canvas.size();
            if (rasterCopy) {
                whole = std::exchange(m_rasterTiles.first(), QImage());
            } else {
                whole = m_canvas.copy();
            }
            upload.parts.push_back({0, std::move(whole)});
            // The rasterization's copy misses the columns drawn since.
            if (rasterCopy) {
                addChangedColumns();
            }
            m_rasterTiles.clear();
        } else {
            addChangedColumns();
        }
    }
    m_canvasDamage.clear();
    return upload;
}

void SpectrogramItem::ensureMapping(int height) {
    if (height <= 0 || m_binsPerColumn <= 0) {
        return;
    }
    if (m_mappingHeight == height && static_cast<int>(m_iToBin.size()) == height) {
        return;
    }

    if (m_spectralPlot) {
        m_iToBin.resize(static_cast<size_t>(height));
        for (int i = 0; i < height; ++i) {
            m_iToBin[static_cast<size_t>(i)] = roundNonNegative(
                static_cast<double>(i) * (PairRows - 1) / std::max(1, height - 1));
        }
    } else {
        m_iToBin = frequencyRowBins(height, m_binsPerColumn, binHzLocked(), m_logScale, &m_lowResEnd);
    }
    m_mappingHeight = height;
}

void SpectrogramItem::ensureCanvas(int width, int height) {
    if (width <= 0 || height <= 0 || m_binsPerColumn <= 0) {
        return;
    }

    const int cols = std::max(1, std::min(width, m_maxColumns));
    ensureMapping(height);
    if (m_canvas.width() != cols || m_canvas.height() != height || m_canvas.format() != kCanvasFormat) {
        m_canvas = QImage(cols, height, kCanvasFormat);
        m_canvas.fill(kNoColumn);
        m_rasterTiles.clear();
        m_canvasDirty = true;
        markCanvasDirtyLocked();
    }
    if (m_canvasDirty) {
        rebuildCanvasFromColumns();
    }
}

void SpectrogramItem::rebuildCanvasFromColumns() {
    if (m_canvas.isNull()) {
        return;
    }
    m_canvas.fill(kNoColumn);
    m_rasterTiles.clear();
    m_canvasWriteX = 0;
    m_canvasFilledCols = 0;
    const int cols = m_canvas.width();
    if (m_columns.empty() || cols <= 0) {
        m_canvasDirty = false;
        markCanvasDirtyLocked();
        return;
    }
    const int available = static_cast<int>(m_columns.size());
    const int drawCols = std::min(cols, available);
    const int start = available - drawCols;
    for (int i = 0; i < drawCols; ++i) {
        drawColumnAt(m_canvasWriteX, m_columns[static_cast<size_t>(start + i)]);
        m_canvasWriteX = (m_canvasWriteX + 1) % cols;
        m_canvasFilledCols = std::min(cols, m_canvasFilledCols + 1);
    }
    m_canvasDirty = false;
    markCanvasDirtyLocked();
}

void SpectrogramItem::drawColumnAt(int x, const std::vector<quint8> &col) {
    if (m_canvas.isNull() || x < 0 || x >= m_canvas.width() || col.empty()) {
        return;
    }

    markCanvasColumnDirtyLocked(x);

    const int height = m_canvas.height();
    const int srcBins = std::max(1, m_binsPerColumn);
    const int maxBin = srcBins - 1;
    auto mappedBinAtRow = [this, height, maxBin](int row) -> int {
        const int clampedRow = std::clamp(row, 0, std::max(0, height - 1));
        if (static_cast<int>(m_iToBin.size()) == height) {
            return std::clamp(m_iToBin[static_cast<size_t>(clampedRow)], 0, maxBin);
        }
        if (height <= 1) {
            return maxBin;
        }
        const double fraction =
            static_cast<double>(clampedRow)
            / static_cast<double>(height - 1);
        return std::clamp(
            static_cast<int>(std::floor(fraction * static_cast<double>(maxBin))),
            0,
            maxBin);
    };

    for (int y = 0; y < height; ++y) {
        const int i = height - 1 - y;

        const int bin0 = mappedBinAtRow(i - 1);
        const int bin1 = mappedBinAtRow(i);
        const int bin2 = mappedBinAtRow(i + 1);

        int index0 = bin0 + static_cast<int>(std::lround(static_cast<double>(bin1 - bin0) / 2.0));
        if (index0 == bin0) {
            index0 = bin1;
        }
        int index1 = bin1 + static_cast<int>(std::lround(static_cast<double>(bin2 - bin1) / 2.0));
        if (index1 == bin2) {
            index1 = bin1;
        }
        index0 = std::clamp(index0, 0, maxBin);
        index1 = std::clamp(index1, 0, maxBin);

        double intensity = static_cast<double>(spectrogramGetValue(col, index0, index1));

        if (m_logScale && static_cast<int>(m_iToBin.size()) == height && i <= m_lowResEnd) {
            const int target = m_iToBin[static_cast<size_t>(i)];
            int j = 0;
            while (i + j < height && m_iToBin[static_cast<size_t>(i + j)] == target) {
                ++j;
            }

            const int nextI = std::min(i + j, height - 1);
            const int nextBin = std::clamp(m_iToBin[static_cast<size_t>(nextI)], 0, maxBin);
            const double v0 = intensity;
            const double v1 = static_cast<double>(col[static_cast<size_t>(nextBin)]);

            int k = 0;
            int span = j;
            while (i + k >= 0 && m_iToBin[static_cast<size_t>(i + k)] == target) {
                ++span;
                --k;
            }

            if (span > 1) {
                const double mu = (1.0 / static_cast<double>(span - 1))
                    * static_cast<double>((-k) - 1);
                intensity = linearInterpolate(v0, v1, std::clamp(mu, 0.0, 1.0));
            }
        }

        int paletteIndex = kGradientTableSize
            - static_cast<int>(std::lround((static_cast<double>(kGradientTableSize) / 255.0) * intensity));
        paletteIndex = std::clamp(paletteIndex, 0, kGradientTableSize - 1);
        const auto &palette = m_channelMuted ? m_palette32Gray : m_palette32;
        auto *line = reinterpret_cast<QRgb *>(m_canvas.scanLine(y));
        line[x] = palette[static_cast<size_t>(paletteIndex)];
    }
}

std::array<quint8, 256> SpectrogramItem::buildPrecomputedDbRemapLocked() const {
    std::array<quint8, 256> dbRemap{};
    // Rust reserves zero for silence/below-floor; 1..255 spans -150..0 dBFS.
    static constexpr double kBakedDbRange = 150.0;
    const double userDbRange = std::clamp(m_dbRange, 50.0, 150.0);
    for (int i = 1; i < 256; ++i) {
        const double db = (static_cast<double>(i - 1) / 254.0)
            * kBakedDbRange - kBakedDbRange;
        const double remapped = SpectrogramColorMap::position(db, userDbRange) * 255.0;
        dbRemap[static_cast<size_t>(i)] = static_cast<quint8>(std::clamp(
            static_cast<int>(std::lround(remapped)),
            0,
            255));
    }
    return dbRemap;
}

std::shared_ptr<const SpectrogramProjection> SpectrogramItem::precomputedProjectionLocked(
    int height) const {
    if (height < 0) {
        height = m_canvas.height();
    }
    const SpectrogramProjection::Key key{
        height, m_mappingHeight, m_binsPerColumn,
        m_precomputedBinsPerColumn, m_sampleRateHz, m_fftSize, m_logScale,
        m_dbRange, m_channelMuted, m_spectralPlot != 0};
    if (m_precomputedProjection && m_precomputedProjection->key == key) {
        return m_precomputedProjection;
    }
    static QMutex cacheMutex;
    static std::map<SpectrogramProjection::Key, std::weak_ptr<const SpectrogramProjection>> cache;
    QMutexLocker lock(&cacheMutex);
    if (const auto found = cache.find(key); found != cache.end()) {
        if (auto shared = found->second.lock()) {
            m_precomputedProjection = std::move(shared);
            return m_precomputedProjection;
        }
    }
    std::erase_if(cache, [](const auto &entry) { return entry.second.expired(); });
    auto projection = std::make_shared<SpectrogramProjection>();
    projection->key = key;
    projection->paired = m_spectralPlot != 0 && m_precomputedBinsPerColumn == PairBytes;
    projection->binRanges.reserve(static_cast<size_t>(std::max(0, height)));
    const int bins = projection->paired ? PairRows : std::max(1, m_precomputedBinsPerColumn);
    for (int y = 0; y < height; ++y) {
        projection->binRanges.push_back(mappedBinRange(m_iToBin, height - 1 - y, bins));
    }
    if (projection->paired) {
        for (size_t raw = 0; raw < projection->levels.size(); ++raw) {
            projection->levels[raw] = pairIntensity(static_cast<int>(raw), m_dbRange);
        }
    } else {
        const auto remap = buildPrecomputedDbRemapLocked();
        const auto &palette = m_channelMuted ? m_palette32Gray : m_palette32;
        const double scale = static_cast<double>(kGradientTableSize) / 255.0;
        for (size_t raw = 0; raw < projection->colors.size(); ++raw) {
            const int paletteIndex = std::clamp(kGradientTableSize
                - static_cast<int>(std::lround(scale * remap[raw])), 0, kGradientTableSize - 1);
            projection->colors[raw] = palette[static_cast<size_t>(paletteIndex)];
        }
    }
    m_precomputedProjection = projection;
    cache[key] = projection;
    return m_precomputedProjection;
}

const quint8 *SpectrogramItem::ringColumnLocked(qint64 displayIndex, bool rollingMode) const {
    const int slot = ringSlotForDisplayIndexLocked(displayIndex, rollingMode);
    return slot >= 0 ? m_ring.column(slot) : nullptr;
}

bool SpectrogramItem::ringMatchesProjectionLocked() const {
    // The projection reads bins up to m_precomputedBinsPerColumn - 1 of each
    // ring column, so a ring holding columns must hold that many bins.
    return m_precomputedBinsPerColumn > 0
        && (m_ringCapacity == 0 || m_ring.bins() == m_precomputedBinsPerColumn);
}

void SpectrogramItem::drawPrecomputedColumnAtLocked(
    int x,
    qint64 displayIndex,
    bool rollingMode,
    const SpectrogramProjection &projection) {
    if (!canvasColumnDrawable(m_canvas, x, projection) || !ringMatchesProjectionLocked()) {
        return;
    }
    markCanvasColumnDirtyLocked(x);
    const auto source = spectrogramColumns([this, rollingMode](qint64 index) {
        return ringColumnLocked(index, rollingMode);
    });
    SpectrogramRowMaxima maxima(source, projection, false);
    rasterColumn(m_canvas, x, displayIndex, maxima);
}

int SpectrogramItem::ringSlotForDisplayIndexLocked(
    qint64 displayIndex, bool rollingMode) const {
    if (m_ringCapacity <= 0 || m_ringSequenceId.empty() || m_ringColumnId.empty()) {
        return -1;
    }
    if (rollingMode) {
        const int slot = static_cast<int>(displayIndex % m_ringCapacity);
        if (displayIndex >= m_ringOldestSeq
            && displayIndex < m_ringWriteSeq
            && slot >= 0 && slot < m_ringCapacity
            && m_ringSequenceId[static_cast<size_t>(slot)] == displayIndex
            && m_ringColumnId[static_cast<size_t>(slot)] >= 0) {
            return slot;
        }
        return -1;
    }
    const auto tokenColumns =
        m_trackColumnToSeqByToken.constFind(m_precomputedTrackToken);
    const qint64 seq = tokenColumns != m_trackColumnToSeqByToken.cend()
        ? tokenColumns->value(static_cast<qint32>(displayIndex), -1)
        : -1;
    if (seq < 0) {
        return -1;
    }
    const int slot = static_cast<int>(seq % m_ringCapacity);
    if (displayIndex >= 0
        && seq >= m_ringOldestSeq && seq < m_ringWriteSeq
        && slot >= 0 && slot < m_ringCapacity
        && m_ringSequenceId[static_cast<size_t>(slot)] == seq
        && m_ringColumnId[static_cast<size_t>(slot)]
               == static_cast<qint32>(displayIndex)) {
        return slot;
    }
    return -1;
}

void SpectrogramItem::drawPrecomputedPixelsLocked(
    int firstCanvasX,
    int firstPixel,
    int endPixel,
    double subpixelOffset,
    qint64 displayLeft,
    qint64 displayRight,
    bool rollingMode,
    double canvasZoom,
    const SpectrogramProjection &projection) {
    if (!canvasColumnDrawable(m_canvas, 0, projection)
        || !ringMatchesProjectionLocked()
        || canvasZoom <= 0.0
        || displayRight < displayLeft
        || endPixel <= firstPixel) {
        return;
    }
    const int width = m_canvas.width();
    const auto source = spectrogramColumns([this, rollingMode](qint64 index) {
        return ringColumnLocked(index, rollingMode);
    });
    SpectrogramRowMaxima maxima(source, projection, canvasZoom > 1.001);
    for (int pixel = firstPixel; pixel < endPixel; ++pixel) {
        const int canvasX = ((firstCanvasX + pixel - firstPixel) % width + width) % width;
        markCanvasColumnDirtyLocked(canvasX);
        rasterPixel(m_canvas, canvasX, static_cast<double>(pixel) - subpixelOffset,
            displayLeft, displayRight, canvasZoom, maxima);
    }
}

std::shared_ptr<SpectrogramRasterJob> SpectrogramItem::makeRasterJobLocked(
    int width,
    int height,
    qint64 displayLeft,
    qint64 displayRight,
    bool rollingMode,
    double subpixelOffset,
    double canvasZoom,
    qint64 heldLeft,
    qint64 heldRight) {
    if (width <= 0 || height <= 0 || displayRight < displayLeft
        || !ringMatchesProjectionLocked()) {
        return {};
    }
    ensureMapping(height);
    auto job = std::make_shared<SpectrogramRasterJob>();
    SpectrogramRasterTarget &target = job->target;
    target.width = width;
    target.height = height;
    target.scale = m_canvasScale;
    target.displayLeft = displayLeft;
    target.displayRight = displayRight;
    target.rollingMode = rollingMode;
    target.effectiveZoom = canvasZoom > 0.0 ? canvasZoom : canvasZoomLocked();
    target.subpixelOffset = subpixelOffset;
    target.columnsPerSecond = m_precomputedHopSize > 0
        ? static_cast<double>(m_precomputedSampleRateHz)
            / static_cast<double>(m_precomputedHopSize)
        : 0.0;
    target.epoch = rollingMode ? m_rollingEpoch : 0;
    target.streamOrigin = m_streamOrigin;
    target.validity = m_backdropValidity;
    target.trackToken = m_precomputedTrackToken;
    target.ringGeneration = m_ringGeneration;
    target.capturedTravelSeconds = playbackTravelSecondsLocked(m_now());
    target.projection = precomputedProjectionLocked(height);
    // Copying the ring shares its blocks; only the slot lookup, one per
    // display column, costs anything here.
    job->ring = m_ring;
    job->tileWidth = m_sceneTileWidth;
    // From the column the first pixel starts in.
    job->firstSlotColumn = rasterPixelColumns(
        -target.subpixelOffset, displayLeft, displayRight, target.effectiveZoom).first;
    const qint64 leadingColumns = displayLeft - job->firstSlotColumn;
    const qint64 columnCount = displayRight - job->firstSlotColumn + 1;
    job->columnSlots.resize(static_cast<size_t>(columnCount));
    for (qint64 i = 0; i < columnCount; ++i) {
        const qint64 column = job->firstSlotColumn + i;
        job->columnSlots[static_cast<size_t>(i)] = column >= heldLeft && column <= heldRight
            ? ringSlotForDisplayIndexLocked(column, rollingMode)
            : -1;
    }
    const int drawPixels = rasterDrawPixels(width, displayLeft, displayRight,
        target.effectiveZoom, target.scale, target.subpixelOffset);
    const qint64 drawnColumns = std::min(columnCount - leadingColumns,
        rasterDisplayRight(displayLeft, drawPixels, target.effectiveZoom, target.subpixelOffset)
            - displayLeft + 1);
    const auto viewSlots =
        job->columnSlots.begin() + static_cast<std::ptrdiff_t>(leadingColumns);
    target.missingColumns = drawPixels < width
        || std::any_of(viewSlots,
            viewSlots + static_cast<std::ptrdiff_t>(std::max<qint64>(0, drawnColumns)),
            [](int slot) { return slot < 0; });
    return job;
}

std::shared_ptr<SpectrogramRasterResult> SpectrogramItem::rasterize(
    const SpectrogramRasterJob &job,
    const std::atomic<quint64> *latestSerial) {
    const SpectrogramRasterTarget &target = job.target;
    const auto wanted = [&job, latestSerial]() {
        return latestSerial == nullptr
            || latestSerial->load(std::memory_order_relaxed) == job.serial;
    };
    if (!wanted() || target.projection == nullptr) {
        return {};
    }
    QImage canvas(target.width, target.height, kCanvasFormat);
    if (canvas.isNull()
        || static_cast<int>(target.projection->binRanges.size()) != target.height) {
        return {};
    }
    const auto source = spectrogramColumns([&job](qint64 index) -> const quint8 * {
        const qint64 offset = index - job.firstSlotColumn;
        if (offset < 0 || offset >= static_cast<qint64>(job.columnSlots.size())) {
            return nullptr;
        }
        const int slot = job.columnSlots[static_cast<size_t>(offset)];
        return slot >= 0 ? job.ring.column(slot) : nullptr;
    });
    const int drawPixels = rasterDrawPixels(target.width, target.displayLeft,
        target.displayRight, target.effectiveZoom, target.scale, target.subpixelOffset);
    // Every pixel drawn is written; the rest has no column.
    if (drawPixels < target.width) {
        for (int y = 0; y < target.height; ++y) {
            auto *line = reinterpret_cast<QRgb *>(canvas.scanLine(y));
            std::fill(line + drawPixels, line + target.width, kNoColumn);
        }
    }
    SpectrogramRowMaxima maxima(source, *target.projection, target.effectiveZoom > 1.001);
    for (int px = 0; px < drawPixels; ++px) {
        // A newer rasterization replaced this one: stop.
        if (px % kCanvasTileWidth == 0 && !wanted()) {
            return {};
        }
        // A pixel starts that far before where it would from displayLeft.
        const double pixelStart = static_cast<double>(px) - target.subpixelOffset;
        if (job.sampleColumns > 0 && target.effectiveZoom < 1.0) {
            const qint64 first = std::min(target.displayRight, target.displayLeft
                + static_cast<qint64>(std::floor(pixelStart / target.effectiveZoom)));
            const qint64 last = std::min(target.displayRight,
                first + static_cast<qint64>(job.sampleColumns - 1) * job.sampleStride);
            rasterPeakHold(canvas, px, first, last, maxima, job.sampleStride);
        } else {
            rasterPixel(canvas, px, pixelStart, target.displayLeft,
                target.displayRight, target.effectiveZoom, maxima);
        }
    }
    if (!job.underlay.isNull()
        && job.underlayPixelsPerSecond > 0.0
        && target.columnsPerSecond > 0.0
        && target.effectiveZoom > 0.0) {
        // Under the pixels without a column, at its seconds.
        const double pixelsPerSecond = target.effectiveZoom * target.columnsPerSecond;
        const double leftSeconds = (static_cast<double>(target.displayLeft - target.epoch)
            - target.subpixelOffset / target.effectiveZoom) / target.columnsPerSecond;
        QPainter painter(&canvas);
        painter.setCompositionMode(QPainter::CompositionMode_DestinationOver);
        painter.drawImage(
            QRectF((job.underlayLeftSeconds - leftSeconds) * pixelsPerSecond, 0.0,
                static_cast<double>(job.underlayPixels) * pixelsPerSecond
                    / job.underlayPixelsPerSecond,
                static_cast<double>(canvas.height())),
            job.underlay,
            QRectF(0.0, 0.0, static_cast<double>(job.underlayPixels),
                static_cast<double>(job.underlay.height())));
    }
    auto result = std::make_shared<SpectrogramRasterResult>();
    if (job.sampleColumns > 0) {
        // A pixel has data in all of its rows or in none.
        const auto *row = reinterpret_cast<const QRgb *>(canvas.constScanLine(0));
        for (int first = 0; first < target.width; ++first) {
            int end = first;
            while (end < target.width && qAlpha(row[end]) > 0) {
                ++end;
            }
            if (end - first > result->coveredEnd - result->coveredFirst) {
                result->coveredFirst = first;
                result->coveredEnd = end;
            }
            first = end;
        }
    }
    result->serial = job.serial;
    result->target = target;
    result->drawPixels = drawPixels;
    result->firstSlotColumn = job.firstSlotColumn;
    result->columnSlots = job.columnSlots;
    result->tileWidth = job.tileWidth;
    if (!job.makeTiles) {
        // No copies.
    } else if (job.tileWidth > 0) {
        const int tileCount = (target.width + job.tileWidth - 1) / job.tileWidth;
        result->tiles.reserve(tileCount);
        for (int tile = 0; tile < tileCount; ++tile) {
            const int tileStart = tile * job.tileWidth;
            result->tiles.push_back(canvas.copy(
                tileStart, 0, std::min(job.tileWidth, target.width - tileStart), target.height));
        }
    } else {
        result->tiles.push_back(canvas.copy());
    }
    result->canvas = std::move(canvas);
    return result;
}

void SpectrogramItem::requestPrecomputedRasterLocked(
    int width,
    int height,
    qint64 displayLeft,
    qint64 displayRight,
    bool rollingMode,
    double subpixelOffset) {
    std::shared_ptr<SpectrogramRasterJob> job = makeRasterJobLocked(
        width, height, displayLeft, displayRight, rollingMode, subpixelOffset);
    if (!job) {
        return;
    }
    // A canvas shown through the zoom preview stays so until this result
    // replaces it, which beats showing it as it is for a few frames.
    m_rasterHoldsZoomPreview = m_zoomPreviewWantedLastFrame
        || (m_rasterPending && m_rasterHoldsZoomPreview);
    job->serial = ++m_rasterSerial;
    // Any older rasterization stops at its next check.
    m_rasterMailbox->latestSerial.store(job->serial, std::memory_order_relaxed);
    m_rasterPending = true;
    m_rasterTarget = job->target;
    m_precomputedCanvasDirty = false;
    spectrogramRasterPool().start([job, mailbox = m_rasterMailbox]() {
        std::shared_ptr<SpectrogramRasterResult> result =
            rasterize(*job, &mailbox->latestSerial);
        if (!result) {
            return;
        }
        QMutexLocker lock(&mailbox->mutex);
        SpectrogramItem *owner = mailbox->owner;
        if (owner == nullptr
            || mailbox->latestSerial.load(std::memory_order_relaxed) != result->serial) {
            return;
        }
        // Holding the mutex keeps the owner alive while this posts; its
        // destruction discards the event if it comes first.
        QMetaObject::invokeMethod(
            owner, [owner, result]() { owner->installRasterResult(result); },
            Qt::QueuedConnection);
    });
}

bool SpectrogramItem::pendingRasterOutdatedLocked(
    int width,
    int height,
    qint64 displayLeft,
    qint64 displayRight,
    bool rollingMode) const {
    const SpectrogramRasterTarget &target = m_rasterTarget;
    const double canvasZoom = canvasZoomLocked();
    const double columnsPerSecond = m_precomputedHopSize > 0
        ? static_cast<double>(m_precomputedSampleRateHz)
            / static_cast<double>(m_precomputedHopSize)
        : 0.0;
    if (target.width != width
        || target.height != height
        || std::abs(target.scale - m_canvasScale) > 1e-9
        || target.rollingMode != rollingMode
        || std::abs(target.effectiveZoom - canvasZoom) > 0.001
        || std::abs(target.columnsPerSecond - columnsPerSecond)
            > 1e-9 * std::max(1.0, columnsPerSecond)
        || (rollingMode && target.epoch != m_rollingEpoch)
        || (!rollingMode && target.trackToken != m_precomputedTrackToken)
        || target.ringGeneration != m_ringGeneration
        || target.projection != precomputedProjectionLocked(height)) {
        return true;
    }
    // Columns arriving while it rasterizes are drawn in once it arrives, as
    // the view moves on, or back for a centered view (see
    // retreatPrecomputedCanvasLocked): only a canvas width away, either way,
    // needs another one. A pan back moves the view left of it in every
    // frame, and with another for each move, none arrived while the drag
    // went on at a full screen's width (#830). A rolling view behind it
    // needs another one too.
    if (displayLeft < target.displayLeft && !rollingMode) {
        return static_cast<double>(target.displayLeft - displayLeft) * canvasZoom
            >= static_cast<double>(width);
    }
    const qint64 targetRight = rasterDisplayRight(
        target.displayLeft,
        rasterDrawPixels(width, target.displayLeft, target.displayRight, target.effectiveZoom,
            target.scale, target.subpixelOffset),
        target.effectiveZoom, target.subpixelOffset);
    return displayLeft < target.displayLeft
        || displayRight < targetRight
        || static_cast<double>(displayLeft - target.displayLeft) * canvasZoom
            >= static_cast<double>(width);
}

void SpectrogramItem::keepCanvasAsBackdropLocked(const SpectrogramRasterTarget &replacement) {
    // A canvas that lacked columns itself leaves the backdrop under it.
    if (!m_backdrop.isNull() && !m_canvasComplete) {
        return;
    }
    const int width = m_canvas.width();
    const int filled = std::min(m_canvasFilledCols, width);
    const double zoom = m_precomputedCanvasZoomLevel;
    const double columnsPerSecond = m_precomputedCanvasColumnsPerSecond;
    // Only a canvas of the replacement's kind, with its rows and colours,
    // and for a centered one of its track, stands in for its columns.
    if (m_canvas.isNull()
        || filled <= 0
        || zoom <= 0.0
        || columnsPerSecond <= 0.0
        || m_precomputedCanvasDisplayRight < m_precomputedCanvasDisplayLeft
        || m_precomputedCanvasRolling != replacement.rollingMode
        || m_canvasProjection == nullptr
        || m_canvasProjection != replacement.projection
        || m_precomputedCanvasValidity != m_backdropValidity
        || (!m_precomputedCanvasRolling
            && m_precomputedCanvasTrackToken != replacement.trackToken)) {
        return;
    }
    dropBackdropLocked();
    m_backdrop.image = m_canvas;
    m_backdrop.start = (m_canvasWriteX - filled + width) % width;
    m_backdrop.pixels = filled;
    // The canvas's first pixel, as staleCanvasAlignmentLocked reckons it.
    const double left = static_cast<double>(m_precomputedCanvasDisplayLeft)
        - m_precomputedCanvasSubpixelOffset / zoom;
    m_backdrop.leftSeconds =
        (left - static_cast<double>(m_precomputedCanvasEpoch)) / columnsPerSecond
        + m_precomputedCanvasStreamOrigin;
    m_backdrop.pixelsPerSecond = zoom * columnsPerSecond;
    m_backdrop.rolling = m_precomputedCanvasRolling;
    m_backdrop.trackToken = m_precomputedCanvasTrackToken;
    m_backdrop.validity = m_backdropValidity;
    m_backdrop.projection = m_canvasProjection;
    m_backdrop.serial = ++m_backdropSerial;
}

void SpectrogramItem::dropBackdropLocked() {
    if (!m_backdrop.isNull()) {
        // A canvas's image: freeing it takes a millisecond, which a worker
        // spends.
        spectrogramRasterPool().start([image = std::move(m_backdrop.image)]() {});
    }
    m_backdrop = {};
}

void SpectrogramItem::dropReserveLocked() {
    if (!m_reserve.isNull()) {
        spectrogramRasterPool().start([image = std::move(m_reserve.image)]() {});
    }
    m_reserve = {};
}

void SpectrogramItem::invalidateBackdropLocked() {
    dropBackdropLocked();
    dropReserveLocked();
    m_shownColumns = {};
    ++m_backdropValidity;
    ++m_reserveSerial;
    m_reservePending = false;
    m_reserveMailbox->latestSerial.store(m_reserveSerial, std::memory_order_relaxed);
    m_reserveZoomPixelsPerSecond = 0.0;
    m_reserveRequestedLeft = 0.0;
    m_reserveRequestedRight = -1.0;
    m_reserveShortUntilSeconds = std::numeric_limits<double>::infinity();
}

void SpectrogramItem::requestReserveLocked(double seconds, double endSeconds,
    double pixelsPerSecond, int width, int height, bool rollingMode) {
    const double columnsPerSecond = m_precomputedHopSize > 0 && m_precomputedSampleRateHz > 0
        ? static_cast<double>(m_precomputedSampleRateHz) / static_cast<double>(m_precomputedHopSize)
        : 0.0;
    if (columnsPerSecond <= 0.0 || pixelsPerSecond <= 0.0 || width <= 0 || endSeconds <= seconds) {
        return;
    }
    // Before what it keeps of the last reserve's.
    const double requestedEndSeconds = endSeconds;
    const qint64 epoch = rollingMode ? m_rollingEpoch : 0;
    // The ring's columns over the seconds, but only those it can hold: no
    // more than its capacity, which a centered ring's columns span twice
    // at most.
    const qint64 ringLeft = rollingMode
        ? m_ringOldestSeq
        : std::max<qint64>(0, static_cast<qint64>(m_precomputedMaxColumnIndex)
            - 2 * static_cast<qint64>(m_ringCapacity));
    const qint64 ringRight = rollingMode
        ? m_ringWriteSeq - 1
        : static_cast<qint64>(m_precomputedMaxColumnIndex);
    qint64 heldLeft = ringLeft;
    qint64 heldRight = ringRight;
    // The reserve it replaces stays under it, with the columns the ring
    // no longer has, or does not have yet: the ring of a zoom's session
    // fills in after it starts.
    const std::shared_ptr<const SpectrogramProjection> projection =
        precomputedProjectionLocked(height);
    const bool keepsReserve = !m_reserve.isNull()
        && m_reserve.rolling == rollingMode
        && m_reserve.projection == projection
        && (rollingMode || m_reserve.trackToken == m_precomputedTrackToken)
        && m_reserve.validity == m_backdropValidity;
    // The seconds asked for, and the reserve's, are counted from the stream
    // origin; the ring's columns from the times since the last reset.
    const double origin = m_streamOrigin;
    if (keepsReserve) {
        heldLeft = std::min(heldLeft, static_cast<qint64>(
            std::floor((m_reserve.leftSeconds - origin) * columnsPerSecond)) + epoch);
        heldRight = std::max(heldRight, static_cast<qint64>(
            std::ceil((m_reserve.rightSeconds() - origin) * columnsPerSecond)) + epoch);
        // And its seconds, as far on either side as two views at zoom 1, a
        // reset and a step out from it, or as asked for if more: the
        // reserve does not shrink as a zoom in asks for less, nor grow
        // without end as playback goes on.
        const double referencePixelsPerSecond = m_canvasScale
            * static_cast<double>(std::max(0, m_precomputedSampleRateHz)) / referenceHopLocked();
        const double reach = std::max(endSeconds - seconds, referencePixelsPerSecond > 0.0
            ? 2.0 * static_cast<double>(width) / referencePixelsPerSecond
            : 0.0);
        seconds = std::max(std::min(seconds, m_reserve.leftSeconds), seconds - reach);
        endSeconds = std::min(std::max(endSeconds, m_reserve.rightSeconds()), endSeconds + reach);
    }
    const qint64 displayLeft = std::max(heldLeft,
        static_cast<qint64>(std::floor((seconds - origin) * columnsPerSecond)) + epoch);
    const qint64 displayRight = std::min(heldRight,
        static_cast<qint64>(std::ceil((endSeconds - origin) * columnsPerSecond)) + epoch);
    if (displayRight < displayLeft) {
        return;
    }
    // At most `width` pixels for the columns, and no more than the plot's
    // logical pixels: the reserve stands in only for moments, at the edges
    // of a zoom out, and is drawn scaled to the device's pixels, which at a
    // device pixel ratio of 2 would take four times the memory.
    const double columns = static_cast<double>(displayRight - displayLeft + 1);
    const int pixelLimit = std::max(1, std::min(width,
        static_cast<int>(std::ceil(this->width() - 1e-6))));
    const double canvasZoom = std::min(pixelsPerSecond / columnsPerSecond,
        static_cast<double>(pixelLimit) / columns);
    const int drawWidth = std::max(1, static_cast<int>(std::ceil(columns * canvasZoom)));
    // Only the ring's columns are looked up: the reserve under them has
    // the rest.
    std::shared_ptr<SpectrogramRasterJob> job = makeRasterJobLocked(drawWidth, height,
        displayLeft, displayRight, rollingMode, 0.0, canvasZoom, ringLeft, ringRight);
    if (!job) {
        return;
    }
    job->makeTiles = false;
    // A column of zoom 1 peak-holds the windows in its time, an eighth of
    // a window apart (column_hops in src/analysis/column_hop.rs). Holding
    // every column of its pixel, the reserve was lighter than both the
    // view before a zoom out and the one after, beside the one and before
    // the other.
    const double hop = m_precomputedHopSize;
    const double referenceHop = referenceHopLocked();
    const int fftSize = m_precomputedFftSize > 0
        ? m_precomputedFftSize
        : (m_precomputedBinsPerColumn - 1) * 2;
    const double windowStep = std::max(64.0, fftSize / 8.0);
    job->sampleColumns = 1;
    if (hop < referenceHop && windowStep < referenceHop) {
        job->sampleStride = std::max(1, static_cast<int>(std::lround(windowStep / hop)));
        job->sampleColumns = std::clamp(
            static_cast<int>(std::lround(referenceHop / hop / job->sampleStride)), 1, 64);
    }
    m_reserveShortUntilSeconds = std::numeric_limits<double>::infinity();
    if (!rollingMode) {
        const qint64 end = centeredColumnsLocked().end;
        const auto asked = static_cast<qint64>(std::ceil((requestedEndSeconds - origin) * columnsPerSecond));
        const qint64 wanted = end > 0 ? std::min(end - 1, asked) : asked;
        if (wanted > ringRight) {
            m_reserveShortUntilSeconds = static_cast<double>(wanted) / columnsPerSecond + origin;
        }
    }
    if (keepsReserve) {
        job->underlay = m_reserve.image;
        job->underlayPixels = m_reserve.pixels;
        job->underlayLeftSeconds = m_reserve.leftSeconds - origin;
        job->underlayPixelsPerSecond = m_reserve.pixelsPerSecond;
    }
    job->serial = ++m_reserveSerial;
    m_reservePending = true;
    m_reserveMailbox->latestSerial.store(job->serial, std::memory_order_relaxed);
    spectrogramRasterPool().start(
        [job, mailbox = m_reserveMailbox, validity = m_backdropValidity]() {
            std::shared_ptr<SpectrogramRasterResult> result =
                rasterize(*job, &mailbox->latestSerial);
            if (!result) {
                return;
            }
            QMutexLocker lock(&mailbox->mutex);
            SpectrogramItem *owner = mailbox->owner;
            if (owner == nullptr
                || mailbox->latestSerial.load(std::memory_order_relaxed) != result->serial) {
                return;
            }
            // As for the canvas's rasterizations (requestPrecomputedRasterLocked).
            QMetaObject::invokeMethod(
                owner,
                [owner, result, validity]() {
                    {
                        QMutexLocker stateLock(&owner->m_stateMutex);
                        if (validity != owner->m_backdropValidity) {
                            return;
                        }
                    }
                    owner->installReserve(result);
                },
                Qt::QueuedConnection);
        });
}

void SpectrogramItem::reserveRingBeforeResetLocked() {
    const double zoom = m_precomputedCanvasZoomLevel;
    const double columnsPerSecond = m_precomputedCanvasColumnsPerSecond;
    if (m_canvas.isNull()
        || zoom <= 0.0
        || columnsPerSecond <= 0.0
        || m_canvasProjection == nullptr
        || m_precomputedCanvasDisplayRight < m_precomputedCanvasDisplayLeft) {
        return;
    }
    // The canvas's view, which ends where its columns do, in seconds.
    const double viewSeconds =
        static_cast<double>(canvasWidthLocked()) / (zoom * columnsPerSecond);
    const double right = (static_cast<double>(
        std::max(m_precomputedCanvasDisplayRight, m_precomputedCanvasViewRight) + 1)
        - static_cast<double>(m_precomputedCanvasEpoch)) / columnsPerSecond
        + m_precomputedCanvasStreamOrigin;
    const double left = right - viewSeconds;
    double from = left - viewSeconds;
    double to = m_precomputedCanvasRolling ? right : right + viewSeconds;
    if (m_reserveRequestedRight > m_reserveRequestedLeft) {
        // And what was asked of it last, which this one supersedes.
        from = std::min(from, m_reserveRequestedLeft);
        to = std::max(to, m_reserveRequestedRight);
    }
    m_reserveRequestedLeft = from;
    m_reserveRequestedRight = to;
    requestReserveLocked(from, to, zoom * columnsPerSecond, canvasWidthLocked(),
        m_canvas.height(), m_precomputedCanvasRolling);
}

void SpectrogramItem::keepShownColumnsLocked() {
    if (m_precomputedCanvasRingGeneration != m_ringGeneration) {
        // A canvas of an earlier ring, which a zoom before this one
        // replaced: it keeps the columns it was drawn from.
        if (m_shownColumns.ringGeneration != m_precomputedCanvasRingGeneration) {
            m_shownColumns = {};
        }
        return;
    }
    m_shownColumns = {};
    const double zoom = m_precomputedCanvasZoomLevel;
    const double columnsPerSecond = m_precomputedCanvasColumnsPerSecond;
    if (m_canvas.isNull() || zoom <= 0.0 || columnsPerSecond <= 0.0
        || m_precomputedCanvasDisplayRight < m_precomputedCanvasDisplayLeft) {
        return;
    }
    // The canvas's columns, and a view's more on either side, which a zoom
    // out shows beside it (reserveRingBeforeResetLocked). Copying the ring
    // shares its blocks; only the slot lookup costs anything here.
    const auto view = static_cast<qint64>(std::ceil(static_cast<double>(canvasWidthLocked()) / zoom));
    const qint64 left = m_precomputedCanvasDisplayLeft - view;
    const qint64 right = std::max(m_precomputedCanvasDisplayRight, m_precomputedCanvasViewRight) + view;
    const bool rolling = m_precomputedCanvasRolling;
    m_shownColumns.ring = m_ring;
    m_shownColumns.columnSlots.resize(static_cast<size_t>(right - left + 1));
    for (qint64 column = left; column <= right; ++column) {
        m_shownColumns.columnSlots[static_cast<size_t>(column - left)] =
            ringSlotForDisplayIndexLocked(column, rolling);
    }
    m_shownColumns.left = left;
    m_shownColumns.columnsPerSecond = columnsPerSecond;
    m_shownColumns.epoch = m_precomputedCanvasEpoch;
    m_shownColumns.streamOrigin = m_precomputedCanvasStreamOrigin;
    m_shownColumns.ringGeneration = m_ringGeneration;
}

const quint8 *SpectrogramItem::shownColumnLocked(double seconds) const {
    const ShownColumns &shown = m_shownColumns;
    // Its bins are the rows' only while they are as many as the view's.
    if (shown.columnSlots.empty() || shown.columnsPerSecond <= 0.0 || !std::isfinite(seconds)
        || shown.ring.bins() != m_precomputedBinsPerColumn) {
        return nullptr;
    }
    const double column = std::floor((seconds - shown.streamOrigin) * shown.columnsPerSecond)
        + static_cast<double>(shown.epoch - shown.left);
    if (column < 0.0 || column >= static_cast<double>(shown.columnSlots.size())) {
        return nullptr;
    }
    const int slot = shown.columnSlots[static_cast<size_t>(column)];
    return slot >= 0 ? shown.ring.column(slot) : nullptr;
}

void SpectrogramItem::installReserve(const std::shared_ptr<SpectrogramRasterResult> &result) {
    {
        QMutexLocker lock(&m_stateMutex);
        const SpectrogramRasterTarget &target = result->target;
        if (result->serial != m_reserveSerial) {
            return;
        }
        m_reservePending = false;
        if (result->canvas.isNull()
            || target.columnsPerSecond <= 0.0
            || target.effectiveZoom <= 0.0
            || target.rollingMode != (m_displayMode == 0)
            || (!target.rollingMode && target.trackToken != m_precomputedTrackToken)) {
            return;
        }
        dropReserveLocked();
        m_reserve.image = result->canvas;
        m_reserve.start = 0;
        // With what it kept of the reserve before it, past its columns.
        m_reserve.pixels = result->canvas.width();
        m_reserve.coveredFirst = result->coveredFirst;
        m_reserve.coveredEnd = result->coveredEnd;
        m_reserve.leftSeconds = static_cast<double>(target.displayLeft - target.epoch)
            / target.columnsPerSecond + target.streamOrigin;
        m_reserve.pixelsPerSecond = target.effectiveZoom * target.columnsPerSecond;
        m_reserve.rolling = target.rollingMode;
        m_reserve.trackToken = target.trackToken;
        m_reserve.validity = m_backdropValidity;
        m_reserve.projection = target.projection;
        m_reserve.serial = ++m_backdropSerial;
        // Shown now beside a zoom's preview, or in a canvas's missing
        // columns; else the next zoom shows it.
        if (!m_zoomPreviewShown && m_canvasComplete) {
            return;
        }
    }
    update();
}

bool SpectrogramItem::canvasShowsWholeViewLocked(
    qint64 displayLeft, qint64 displayRight, bool rollingMode, double canvasZoom, int cw) const {
    if (displayRight < displayLeft) {
        return false;
    }
    if (rollingMode) {
        // The ring's columns run without gaps from its oldest: a view lacks
        // columns only where it reaches left of them.
        return displayLeft > m_ringOldestSeq
            || static_cast<double>(displayRight - displayLeft + 1) * canvasZoom
                >= static_cast<double>(cw) - 1.0;
    }
    // Centered, up to where the session's columns end.
    const CenteredColumns columns = centeredColumnsLocked();
    const qint64 first = std::max<qint64>(0, displayLeft);
    const qint64 last = columns.end > 0 ? std::min(displayRight, columns.end - 1) : displayRight;
    return first > last || ringHoldsColumnsLocked(first, last);
}

bool SpectrogramItem::viewShownWholeLocked(
    qint64 displayLeft, qint64 displayRight, bool rollingMode, double canvasZoom, int cw,
    qint64 displaySeq, int visibleWindowCols) const {
    if (displayRight < displayLeft) {
        return false;
    }
    if (!rollingMode) {
        return canvasShowsWholeViewLocked(displayLeft, displayRight, false, canvasZoom, cw);
    }
    // Rolling, the ring's columns run without gaps from its oldest to its
    // newest, and the view shows them up to the playhead. A few columns
    // short of either end are what a session's history reckoned in
    // seconds, or the decoder's last columns of a file, leave out.
    constexpr qint64 kSlackColumns = 4;
    const bool reachesPlayhead = displayRight + kSlackColumns >= displaySeq;
    // As far left as the view goes, or to the track's first column, which
    // is at the epoch.
    const bool reachesLeft =
        displayRight - displayLeft + 1 + kSlackColumns >= static_cast<qint64>(visibleWindowCols)
        || displayLeft <= m_rollingEpoch;
    return reachesPlayhead && reachesLeft;
}

void SpectrogramItem::cancelPendingRasterLocked() {
    if (!m_rasterPending) {
        return;
    }
    m_rasterPending = false;
    m_rasterHoldsZoomPreview = false;
    ++m_rasterSerial;
    m_rasterMailbox->latestSerial.store(m_rasterSerial, std::memory_order_relaxed);
    m_precomputedCanvasDirty = true;
}

void SpectrogramItem::installRasterResult(
    const std::shared_ptr<SpectrogramRasterResult> &result) {
    bool showsColumns = false;
    bool becameCurrent = false;
    {
        QMutexLocker lock(&m_stateMutex);
        // Only the newest rasterization may replace the canvas.
        if (!m_rasterPending || result->serial != m_rasterSerial) {
            return;
        }
        m_rasterPending = false;
        m_rasterHoldsZoomPreview = false;
        if (result->target.ringGeneration != m_ringGeneration) {
            m_precomputedCanvasDirty = true;
        } else {
            showsColumns = installRasterResultLocked(*result) && m_canvasFilledCols > 0;
            // No frame draws the canvas it replaced from here on, so a
            // viewer waiting for the view's canvas may reveal it with the
            // frame that first draws it: told as that frame lays it out, it
            // reached the viewer a frame later, its fade a frame after that.
            if (showsColumns && !m_canvasCurrent && nextFrameShowsCanvasAsViewLocked()) {
                m_canvasCurrent = true;
                becameCurrent = true;
            }
        }
    }
    if (becameCurrent) {
        emit canvasCurrentChanged();
    }
    update();
    // The frame this update brings shows them.
    if (showsColumns && m_precomputedReady) {
        setColumnsShown(true);
    }
}

bool SpectrogramItem::installRasterResultLocked(const SpectrogramRasterResult &result) {
    const SpectrogramRasterTarget &target = result.target;
    if (result.canvas.isNull() || target.width <= 0) {
        return false;
    }
    if (target.missingColumns) {
        keepCanvasAsBackdropLocked(target);
    }
    m_canvasComplete = !target.missingColumns;
    m_canvasProjection = target.projection;
    // Freeing the canvas it replaces takes a millisecond: a worker does it.
    QImage replacedCanvas = std::exchange(m_canvas, result.canvas);
    QVector<QImage> replacedTiles = std::exchange(m_rasterTiles, result.tiles);
    m_rasterTileWidth = result.tileWidth;
    if (!replacedCanvas.isNull() || !replacedTiles.isEmpty()) {
        spectrogramRasterPool().start(
            [replacedCanvas = std::move(replacedCanvas),
             replacedTiles = std::move(replacedTiles)]() {});
    }
    // The copies are of all of it.
    m_canvasDamage.reset(m_canvas.width());
    m_canvasWriteX = result.drawPixels % target.width;
    m_canvasFilledCols = result.drawPixels;
    m_precomputedCanvasDisplayLeft = target.displayLeft;
    m_precomputedCanvasDisplayRight = rasterDisplayRight(
        target.displayLeft, result.drawPixels, target.effectiveZoom, target.subpixelOffset);
    m_precomputedCanvasViewRight = target.displayRight;
    m_precomputedCanvasRolling = target.rollingMode;
    m_precomputedCanvasZoomLevel = target.effectiveZoom;
    m_precomputedCanvasScale = target.scale;
    m_precomputedCanvasSubpixelOffset = target.subpixelOffset;
    m_precomputedCanvasColumnsPerSecond = target.columnsPerSecond;
    m_precomputedCanvasEpoch = target.epoch;
    m_precomputedCanvasStreamOrigin = target.streamOrigin;
    m_precomputedCanvasValidity = target.validity;
    m_precomputedCanvasTrackToken = target.trackToken;
    m_precomputedCanvasRingGeneration = target.ringGeneration;
    m_precomputedCanvasDrawnTravelSeconds = target.capturedTravelSeconds;
    m_precomputedCanvasPixelsPerSecond =
        target.effectiveZoom / target.scale * target.columnsPerSecond;
    if (!target.rollingMode) {
        // Draw in the centered columns that arrived during the rasterization.
        qint64 runStart = -1;
        for (size_t i = 0; i <= result.columnSlots.size(); ++i) {
            const qint64 column = result.firstSlotColumn + static_cast<qint64>(i);
            const bool arrived = i < result.columnSlots.size()
                && result.columnSlots[i] < 0
                && ringSlotForDisplayIndexLocked(column, false) >= 0;
            if (arrived && runStart < 0) {
                runStart = column;
            } else if (!arrived && runStart >= 0) {
                drawCenteredColumnsInPlaceLocked(runStart, column - 1, target.effectiveZoom);
                runStart = -1;
            }
        }
    }
    return true;
}

void SpectrogramItem::drawCenteredColumnsInPlaceLocked(
    qint64 firstColumn, qint64 lastColumn, double canvasZoom) {
    const qint64 dispL = m_precomputedCanvasDisplayLeft;
    const qint64 dispR = m_precomputedCanvasDisplayRight;
    const qint64 viewRight = std::max(dispR, m_precomputedCanvasViewRight);
    const double subpixelOffset = m_precomputedCanvasSubpixelOffset;
    // A canvas from rolling mode, or one awaiting its rasterization for
    // another height, has no place for them; its first pixel can show the
    // column before its first.
    if (m_canvas.isNull()
        || m_canvasFilledCols <= 0
        || m_precomputedCanvasRolling
        || dispR < dispL
        || canvasZoom <= 0.0
        || m_canvas.height() != m_mappingHeight
        || firstColumn > viewRight
        || lastColumn < rasterPixelColumns(-subpixelOffset, dispL, viewRight, canvasZoom).first) {
        return;
    }
    const auto projectionOwner = precomputedProjectionLocked();
    const auto &projection = *projectionOwner;
    const int canvasWidth = m_canvas.width();
    const int drawCols = std::min(m_canvasFilledCols, canvasWidth);
    const int canvasStart =
        (m_canvasWriteX - drawCols + canvasWidth) % canvasWidth;
    // The pixels that show these columns, or blend them with a neighbour,
    // drawn as a rasterization of the canvas would. Once centered playback
    // starts scrolling, pixel 0 no longer lives at canvas x=0: they go
    // through the circular canvas offset. Writing late right-edge data to
    // the pixel's own x leaves the visible circular slot permanently black.
    int firstPixel = std::max(0, static_cast<int>(std::floor(
        static_cast<double>(firstColumn - 1 - dispL) * canvasZoom + subpixelOffset)) - 1);
    while (firstPixel < drawCols
        && rasterPixelColumns(static_cast<double>(firstPixel) - subpixelOffset,
               dispL, viewRight, canvasZoom).second < firstColumn) {
        ++firstPixel;
    }
    int endPixel = firstPixel;
    while (endPixel < drawCols
        && rasterPixelColumns(static_cast<double>(endPixel) - subpixelOffset,
               dispL, viewRight, canvasZoom).first <= lastColumn) {
        ++endPixel;
    }
    drawPrecomputedPixelsLocked(
        (canvasStart + firstPixel) % canvasWidth, firstPixel, endPixel, subpixelOffset,
        dispL, viewRight, false, canvasZoom, projection);
}

int SpectrogramItem::maxSyncAppendPixelsLocked(
    int canvasWidth, double canvasZoom, std::chrono::steady_clock::time_point now) const {
    // The render sync moves the canvas on as far as playback has travelled
    // since it was drawn, with half again for uneven frames, and at least
    // 128 canvas pixels (about a millisecond at 719 rows and 4097 bins, and
    // less at device pixels, whose columns share their bins). That is
    // 6000 columns a second at 384 kHz and 16x zoom: 200 pixels a frame at
    // 30 fps, and more after a slow frame or a slow rasterization, whose
    // columns are caught up here. Time paused, or before a seek, is no
    // travel: a jump beyond that, such as a seek, goes to a worker like a
    // full rebuild, and so does a whole canvas.
    constexpr int kMinSyncAppendPixels = 128;
    constexpr double kPlaybackSlack = 1.5;
    double playbackPixels = 0.0;
    if (m_precomputedHopSize > 0) {
        const double travelSeconds = std::max(
            0.0, playbackTravelSecondsLocked(now) - m_precomputedCanvasDrawnTravelSeconds);
        const double columnsPerSecond = static_cast<double>(m_precomputedSampleRateHz)
            / static_cast<double>(m_precomputedHopSize);
        playbackPixels = travelSeconds * columnsPerSecond * canvasZoom * kPlaybackSlack;
    }
    const double budget = std::max(static_cast<double>(kMinSyncAppendPixels), std::ceil(playbackPixels));
    return static_cast<int>(std::min(static_cast<double>(canvasWidth - 1), budget));
}

bool SpectrogramItem::advancePrecomputedCanvasLocked(
    qint64 displayLeft,
    qint64 displayRight,
    bool rollingMode,
    std::chrono::steady_clock::time_point now,
    double subpixelOffset,
    bool onlyCheck) {
    // Every check comes before the canvas changes: with onlyCheck, it
    // returns there.
    const double canvasZoom = canvasZoomLocked();
    if (m_canvas.isNull()
        || m_canvas.width() <= 0
        || displayRight < displayLeft
        || rollingMode != m_precomputedCanvasRolling
        || m_precomputedCanvasDisplayRight < m_precomputedCanvasDisplayLeft) {
        return false;
    }

    // A pan back moves a centered view left of its canvas, or by a pixel
    // within its first column.
    if (displayLeft < m_precomputedCanvasDisplayLeft
        || (displayLeft == m_precomputedCanvasDisplayLeft
            && subpixelOffset > m_precomputedCanvasSubpixelOffset + 1e-6)) {
        return !rollingMode
            && retreatPrecomputedCanvasLocked(
                displayLeft, displayRight, now, subpixelOffset, onlyCheck);
    }
    if (displayRight < m_precomputedCanvasDisplayRight) {
        return false;
    }

    const int width = m_canvas.width();
    const double oldCanvasZoom = m_precomputedCanvasZoomLevel;
    if (std::abs(canvasZoom - oldCanvasZoom) > 0.001) {
        return false;
    }

    const int nextVisibleCols = std::min(
        width,
        static_cast<int>(std::max<qint64>(0, displayRight - displayLeft + 1)));
    if (nextVisibleCols <= 0) {
        if (onlyCheck) {
            return true;
        }
        m_canvasFilledCols = 0;
        m_precomputedCanvasDisplayLeft = displayLeft;
        m_precomputedCanvasDisplayRight = displayLeft - 1;
        m_precomputedCanvasViewRight = displayRight;
        m_precomputedCanvasDirty = false;
        m_precomputedCanvasSubpixelOffset = 0.0;
        m_precomputedCanvasDrawnTravelSeconds = playbackTravelSecondsLocked(now);
        return true;
    }

    if (std::abs(canvasZoom - 1.0) <= 0.001) {
        // A pixel to a column: pixel i of the view is column displayLeft + i,
        // up to the canvas's width. A view the user moved reaches past it,
        // for a last pixel that blends the next column at other zooms
        // (centeredViewLocked); appending those columns too moved the canvas
        // on by more than the view, and showed each column that much further
        // left than the view put it, more with every frame of a pan (#905).
        const qint64 lastColumn = displayLeft + static_cast<qint64>(nextVisibleCols) - 1;
        const qint64 appendStart =
            std::max(m_precomputedCanvasDisplayRight + 1, displayLeft);
        const qint64 appendCount =
            std::max<qint64>(0, lastColumn - appendStart + 1);
        if (appendCount > maxSyncAppendPixelsLocked(width, canvasZoom, now)) {
            return false;
        }
        if (onlyCheck) {
            return true;
        }

        if (appendCount > 0) {
            const auto projectionOwner = precomputedProjectionLocked();
            drawPrecomputedPixelsLocked(
                m_canvasWriteX,
                static_cast<int>(appendStart - displayLeft),
                nextVisibleCols,
                0.0, displayLeft, displayRight, rollingMode, 1.0, *projectionOwner);
            m_canvasWriteX = static_cast<int>((m_canvasWriteX + appendCount) % width);
        }

        m_canvasFilledCols = nextVisibleCols;
        m_precomputedCanvasDisplayLeft = displayLeft;
        m_precomputedCanvasDisplayRight =
            displayLeft + static_cast<qint64>(nextVisibleCols) - 1;
        m_precomputedCanvasViewRight = displayRight;
        m_precomputedCanvasDirty = false;
        m_precomputedCanvasSubpixelOffset = 0.0;
        m_precomputedCanvasDrawnTravelSeconds = playbackTravelSecondsLocked(now);
        return true;
    }

    // Any other number of pixels to a column, such as a column's two device
    // pixels at a scale of 2: the canvas scrolls by whole pixels, its first
    // column `subpixelOffset` into its first pixel, as in a rasterization of
    // the view (gridSubpixelOffset). The new pixels are drawn so, which
    // makes the canvas that rasterization.
    const auto fallBack = [&]() {
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
        if (m_profileEnabled && !onlyCheck) {
            noteSmoothnessAdvanceFallbackLocked(canvasZoom);
        }
#endif
        return false;
    };
    const int oldFilledPixels = std::clamp(m_canvasFilledCols, 0, width);
    const double nextSubpixelOffset = subpixelOffset;
    // Whole pixels, or a rasterization: a canvas of a view that stayed
    // still, moved by part of a pixel, or one of a zoom a hair from this one.
    const double shift = (static_cast<double>(displayLeft) * canvasZoom - nextSubpixelOffset)
        - (static_cast<double>(m_precomputedCanvasDisplayLeft) * canvasZoom
            - m_precomputedCanvasSubpixelOffset);
    if (std::abs(shift - std::round(shift)) > 1e-6 || shift >= static_cast<double>(width)) {
        return fallBack();
    }
    const int shiftPixels = std::max(0, static_cast<int>(std::round(shift)));

    const int newFilledPixels = std::min(
        width,
        static_cast<int>(std::ceil(
            static_cast<double>(displayRight - displayLeft + 1) * canvasZoom
            + nextSubpixelOffset - 1e-9)));
    const int preservedPixels = std::max(0, oldFilledPixels - shiftPixels);
    if (newFilledPixels < preservedPixels) {
        return fallBack();
    }
    // Pixels at the old right end were drawn without the columns after it:
    // draw them again with those.
    const qint64 oldViewRight = std::max(
        m_precomputedCanvasDisplayRight, m_precomputedCanvasViewRight);
    int firstPixel = preservedPixels;
    if (displayRight > oldViewRight) {
        while (firstPixel > 0
            && rasterPixelColumns(
                   static_cast<double>(firstPixel - 1) - nextSubpixelOffset,
                   displayLeft, std::numeric_limits<qint64>::max(), canvasZoom).second
                > oldViewRight) {
            --firstPixel;
        }
    }
    if (newFilledPixels - firstPixel > maxSyncAppendPixelsLocked(width, canvasZoom, now)) {
        return fallBack();
    }
    if (onlyCheck) {
        return true;
    }

    if (newFilledPixels > firstPixel) {
        const auto projectionOwner = precomputedProjectionLocked();
        const int firstCanvasX =
            ((m_canvasWriteX - (preservedPixels - firstPixel)) % width + width) % width;
        drawPrecomputedPixelsLocked(
            firstCanvasX, firstPixel, newFilledPixels, nextSubpixelOffset,
            displayLeft, displayRight, rollingMode, canvasZoom, *projectionOwner);
        m_canvasWriteX = (firstCanvasX + newFilledPixels - firstPixel) % width;
    }

    m_canvasFilledCols = newFilledPixels;
    m_precomputedCanvasDisplayLeft = displayLeft;
    m_precomputedCanvasDisplayRight =
        newFilledPixels > 0
            ? (displayLeft + static_cast<qint64>(std::floor(
                   (static_cast<double>(newFilledPixels) - nextSubpixelOffset) / canvasZoom
                   + 1e-9)) - 1)
            : (displayLeft - 1);
    m_precomputedCanvasViewRight = displayRight;
    m_precomputedCanvasDirty = false;
    m_precomputedCanvasSubpixelOffset = nextSubpixelOffset;
    m_precomputedCanvasDrawnTravelSeconds = playbackTravelSecondsLocked(now);
    return true;
}

bool SpectrogramItem::retreatPrecomputedCanvasLocked(
    qint64 displayLeft,
    qint64 displayRight,
    std::chrono::steady_clock::time_point now,
    double subpixelOffset,
    bool onlyCheck) {
    // The canvas of a pan back moves back as one of a pan on moves on
    // (advancePrecomputedCanvasLocked): its pixels move right by whole
    // pixels, keeping the part of a pixel it has scrolled past, and only
    // those it uncovers are drawn. Rasterizing the whole canvas for each
    // move instead, a pan back that moved the view again before that
    // finished, as it does in every frame at a full screen's width, drew
    // nothing it uncovered until the drag stopped (#830).
    if (std::abs(canvasZoomLocked() - m_precomputedCanvasZoomLevel) > 0.001) {
        return false;
    }
    // A pixel to a column within a thousandth, as the canvas moves on, so
    // that a pan that turns back puts the pixels where they were.
    const double canvasZoom =
        std::abs(canvasZoomLocked() - 1.0) <= 0.001 ? 1.0 : canvasZoomLocked();
    const int width = m_canvas.width();
    const int oldFilledPixels = std::clamp(m_canvasFilledCols, 0, width);
    // A pixel to a column within a thousandth starts its columns on its
    // pixels, as there.
    const double nextSubpixelOffset = canvasZoom == 1.0 ? 0.0 : subpixelOffset;
    // How far the canvas's pixels move right, by whole pixels as there.
    const double movePixels =
        (static_cast<double>(m_precomputedCanvasDisplayLeft) * canvasZoom
            - m_precomputedCanvasSubpixelOffset)
        - (static_cast<double>(displayLeft) * canvasZoom - nextSubpixelOffset);
    if (std::abs(movePixels - std::round(movePixels)) > 1e-6
        || movePixels >= static_cast<double>(width)) {
        return false;
    }
    const int shiftPixels = static_cast<int>(std::round(movePixels));
    const int newFilledPixels = std::min(
        width,
        static_cast<int>(std::ceil(
            static_cast<double>(displayRight - displayLeft + 1) * canvasZoom
            + nextSubpixelOffset - 1e-9)));
    // Old pixel p is new pixel p + shiftPixels. The new pixel just right of
    // those uncovered was the canvas's first, drawn with no columns left of
    // it in its view: it is drawn again with them.
    const int keptFirst = std::min(newFilledPixels, shiftPixels + 1);
    const int keptEnd = std::clamp(oldFilledPixels + shiftPixels, keptFirst, newFilledPixels);
    // Pixels at the new right end, drawn before from columns past the
    // view's new right edge, are drawn again without them, as a
    // rasterization of this view draws them.
    int rightFirst = keptEnd;
    while (rightFirst > keptFirst
        && rasterPixelColumns(static_cast<double>(rightFirst - 1) - nextSubpixelOffset,
               displayLeft, std::numeric_limits<qint64>::max(), canvasZoom).second
            > displayRight) {
        --rightFirst;
    }
    if (keptFirst + (newFilledPixels - rightFirst) > maxSyncAppendPixelsLocked(width, canvasZoom, now)) {
        return false;
    }
    if (onlyCheck) {
        return true;
    }

    const int oldCanvasStart = ((m_canvasWriteX - oldFilledPixels) % width + width) % width;
    const int canvasStart = ((oldCanvasStart - shiftPixels) % width + width) % width;
    const auto projectionOwner = precomputedProjectionLocked();
    if (keptFirst > 0) {
        drawPrecomputedPixelsLocked(canvasStart, 0, keptFirst, nextSubpixelOffset,
            displayLeft, displayRight, false, canvasZoom, *projectionOwner);
    }
    if (newFilledPixels > rightFirst) {
        drawPrecomputedPixelsLocked((canvasStart + rightFirst) % width, rightFirst, newFilledPixels,
            nextSubpixelOffset, displayLeft, displayRight, false, canvasZoom, *projectionOwner);
    }
    // The columns it uncovered that the ring lacks yet are drawn as they
    // come (drawCenteredColumnsInPlaceLocked); until then the canvas lacks
    // them, as a rasterization of the view would.
    for (qint64 column = displayLeft; column < m_precomputedCanvasDisplayLeft; ++column) {
        if (ringSlotForDisplayIndexLocked(column, false) < 0) {
            m_canvasComplete = false;
            break;
        }
    }

    m_canvasWriteX = (canvasStart + newFilledPixels) % width;
    m_canvasFilledCols = newFilledPixels;
    m_precomputedCanvasDisplayLeft = displayLeft;
    m_precomputedCanvasDisplayRight =
        newFilledPixels > 0
            ? (displayLeft + static_cast<qint64>(std::floor(
                   (static_cast<double>(newFilledPixels) - nextSubpixelOffset) / canvasZoom
                   + 1e-9)) - 1)
            : (displayLeft - 1);
    m_precomputedCanvasViewRight = displayRight;
    m_precomputedCanvasDirty = false;
    m_precomputedCanvasSubpixelOffset = nextSubpixelOffset;
    m_precomputedCanvasDrawnTravelSeconds = playbackTravelSecondsLocked(now);
    return true;
}

double SpectrogramItem::targetRowsPerSecondLocked() const {
    if (m_sampleRateHz > 0) {
        const double stableRate =
            static_cast<double>(m_sampleRateHz) / referenceHopSamples(m_sampleRateHz);
        return std::clamp(stableRate, 1.0, 400.0);
    }
    return 0.0;
}

void SpectrogramItem::updateOverlayImageLocked() {
    if (!m_showFpsOverlay || m_fpsValue <= 0) {
        m_overlayImage = QImage();
        m_overlayDirty = false;
        return;
    }

    const QFont font = fpsCounterFont();
    const QString text = fpsCounterText(m_fpsValue);
    const QFontMetrics metrics(font);
    const int imageWidth = std::max(1, metrics.horizontalAdvance(text));
    const int imageHeight = std::max(1, metrics.height());

    m_overlayImage = QImage(
        devicePixels(imageWidth, m_canvasScale), devicePixels(imageHeight, m_canvasScale),
        QImage::Format_ARGB32_Premultiplied);
    m_overlayImage.setDevicePixelRatio(m_canvasScale);
    m_overlayImage.fill(Qt::transparent);

    QPainter painter(&m_overlayImage);
    painter.setFont(font);
    painter.setPen(kOverlayColor);
    painter.drawText(QPointF(0.0, static_cast<double>(metrics.ascent())), text);
    painter.end();

    m_overlayDirty = false;
}

std::vector<quint8> SpectrogramItem::rowToIntensity(const QVariantList &row) const {
    std::vector<quint8> out;
    out.reserve(static_cast<size_t>(row.size()));

    const double dbRange = std::clamp(m_dbRange, 50.0, 150.0);
    const double dbScale = 10.0 / std::log(10.0);
    // BH4 peak power normalisation: 20·log₁₀(N·a₀/2).
    const int fftSize = (m_binsPerColumn > 1) ? (m_binsPerColumn - 1) * 2 : 2048;
    const double peakDb = 20.0
        * std::log10(std::max(1.0,
            static_cast<double>(fftSize) * 0.35875 / 2.0));

    for (const QVariant &value : row) {
        const double v = value.toDouble();
        int idx = 0;
        if (v >= 0.0 && v <= 255.0 && std::floor(v) == v) {
            idx = static_cast<int>(v);
        } else {
            const double db = v > 0.0 ? (dbScale * std::log(v)) : -200.0;
            const double xdb = std::clamp(db + dbRange - peakDb, 0.0, dbRange);
            idx = static_cast<int>(std::lround((xdb / dbRange) * 255.0));
        }
        out.push_back(static_cast<quint8>(std::clamp(idx, 0, 255)));
    }

    return out;
}

void SpectrogramItem::bindWindowFpsTracking(QQuickWindow *window) {
    if (m_animationTickConnection) {
        disconnect(m_animationTickConnection);
        m_animationTickConnection = QMetaObject::Connection{};
    }
    if (m_windowVisibilityConnection) {
        disconnect(m_windowVisibilityConnection);
        m_windowVisibilityConnection = QMetaObject::Connection{};
    }
    disconnect(m_frameRangeConnection);
    m_frameRangeConnection = QMetaObject::Connection{};
    disconnect(m_frameSyncedConnection);
    m_frameSyncedConnection = QMetaObject::Connection{};
    disconnect(m_windowPresenceConnection);
    m_windowPresenceConnection = QMetaObject::Connection{};
    disconnect(m_screenConnection);
    m_screenConnection = QMetaObject::Connection{};
    m_windowPresence = WindowPresence::of(window);
    // The new window draws a frame of its own, which schedules the next
    // one with the new window's panes.
    cancelPlaybackFrame();
    m_frameScheduler = nullptr;
    // A frame asked for in the old window does not start in the new one.
    m_frameRequestedWithRefreshNs = -1;
    updateRefreshRate();
    if (window != nullptr) {
        m_screenConnection = connect(
            window, &QWindow::screenChanged, this, &SpectrogramItem::updateRefreshRate);
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_sceneGraphGeneration += 1;
        m_frameNow.reset();
        markCanvasDirtyLocked();
        resetFpsEstimateLocked();
        m_animationTickInitialized = false;
    }

    if (window == nullptr) {
        update();
        return;
    }
    m_animationTickConnection = connect(
        window,
        &QQuickWindow::frameSwapped,
        this,
        &SpectrogramItem::handleWindowAfterAnimating,
        Qt::QueuedConnection);
    // On the GUI thread, after what changed since the last frame and before
    // the render thread synchronizes this one: the range the frame will
    // show, which whatever shows it, such as the seek bar's band, then
    // shows in the same frame.
    m_frameRangeConnection = connect(window, &QQuickWindow::afterAnimating, this, [this]() {
        if (isVisible()) {
            prepareFrame();
        }
    });
    // On the render thread, while the GUI thread waits: the frame's time is
    // the frame's only, and a paint without it, such as a grab's, reads the
    // clock.
    m_frameSyncedConnection = connect(window, &QQuickWindow::afterSynchronizing, this, [this]() {
        QMutexLocker lock(&m_stateMutex);
        m_frameNow.reset();
    }, Qt::DirectConnection);
    // When the item is reparented into a window that is currently hidden
    // (e.g. the fullscreen viewer window before it is made visible),
    // frameSwapped is never emitted for the hidden window, so the
    // self-sustaining render loop is never started. Connect to
    // visibleChanged so we can re-kick the loop the moment the window
    // is shown.
    m_windowVisibilityConnection = connect(
        window,
        &QWindow::visibleChanged,
        this,
        [this](bool visible) {
            if (!visible) {
                return;
            }
            {
                QMutexLocker lock(&m_stateMutex);
                markCanvasDirtyLocked();
                m_overlayDirty = true;
                m_animationTickInitialized = false;
            }
            update();
        },
        Qt::QueuedConnection);
    m_windowPresenceConnection = connect(
        m_windowPresence, &WindowPresence::shownChanged,
        this, &SpectrogramItem::windowPresenceChanged);
    update();
}

bool SpectrogramItem::showsPlaybackFrames() const {
    return isVisible() && (window() == nullptr || (m_windowPresence && m_windowPresence->shown()));
}

void SpectrogramItem::windowPresenceChanged() {
    if (!showsPlaybackFrames()) {
        // Nothing would see them: no frames until the window is back, and
        // nothing to show the previous track for until a successor starts.
        startCenteredSuccessor();
        cancelPlaybackFrame();
        return;
    }
    {
        QMutexLocker lock(&m_stateMutex);
        m_animationTickInitialized = false;
    }
    // Its view is the one it shows now rather than the one it last showed.
    publishVisibleRange();
    // One frame shows playback as it is now; the frames that follow it
    // ask for their own.
    requestPlaybackFrame();
}

void SpectrogramItem::releaseStorage() {
    bool wasReady = false;
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_storageReleased) {
            return;
        }
        wasReady = m_precomputedReady;
        releaseStorageLocked();
    }
    if (wasReady) {
        emit precomputedReadyChanged();
    }
    // A window that still draws, as it does while the waveform view
    // replaces the spectrogram, drops the pane's textures with its node.
    update();
}

void SpectrogramItem::retainStorage() {
    {
        QMutexLocker lock(&m_stateMutex);
        if (!m_storageReleased) {
            return;
        }
        // It still waits for a session's reset.
        m_storageReleased = false;
    }
    update();
}

bool SpectrogramItem::storageReleased() const {
    QMutexLocker lock(&m_stateMutex);
    return m_storageReleased;
}

void SpectrogramItem::releaseStorageLocked() {
    discardSavedPlotsLocked();
    m_storageReleased = true;
    dropCenteredSuccessorLocked();
    // Freeing a ring of a few thousand blocks, and a canvas, takes a few
    // milliseconds: a worker does it.
    struct Released {
        SpectrogramRingStorage ring;
        std::vector<qint32> columnIds;
        std::vector<qint64> sequenceIds;
        std::vector<quint64> trackTokens;
        QHash<quint64, QHash<qint32, qint64>> columnSequences;
        std::deque<std::vector<quint8>> rows;
        QImage canvas;
        QVector<QImage> tiles;
    };
    auto released = std::make_shared<Released>();
    released->ring = std::exchange(m_ring, {});
    released->columnIds = std::exchange(m_ringColumnId, {});
    released->sequenceIds = std::exchange(m_ringSequenceId, {});
    released->trackTokens = std::exchange(m_ringTrackToken, {});
    released->columnSequences = std::exchange(m_trackColumnToSeqByToken, {});
    released->rows = std::exchange(m_columns, {});
    released->canvas = std::exchange(m_canvas, {});
    released->tiles = std::exchange(m_rasterTiles, {});
    spectrogramRasterPool().start([released = std::move(released)]() {});
    invalidateBackdropLocked();

    // As after a reset that clears the history: a rasterization of the old
    // columns, still running, installs nothing.
    ++m_ringGeneration;
    m_ringCapacity = 0;
    m_ringWriteSeq = 0;
    m_ringOldestSeq = 0;
    m_trackEpochSeq = 0;
    m_rollingEpoch = 0;
    m_ringColumnBase.reset();
    m_renumberRingForHistory = false;
    m_ringColumnToken = 0;
    m_precomputedMaxColumnIndex = -1;
    m_precomputedResetPending = false;
    m_precomputedPendingResetStartIndex = 0;
    m_precomputedPendingResetBins = 0;
    m_precomputedPendingResetTrackToken = 0;
    m_precomputedPendingResetGeneration = 0;
    m_precomputedPendingResetClearHistory = false;
    m_precomputedPendingResetByColumn = false;
    m_precomputedLastRightCol = -1;
    m_precomputedLastDisplaySeq = -1;
    m_zoomFillActive = false;
    m_seekFillActive = false;
    m_precomputedReady = false;
    publishViewFilledLocked(false);
    m_idleView = {};
    invalidateCanvas();
    // Once shown, the columns come from a fresh session, which starts with
    // a reset: columns that arrive before it are from an older one.
    m_awaitingWorkerReset = true;
    m_awaitingCenteredRefillReset = false;
}

std::pair<qint64, qint64> SpectrogramItem::rollingDisplayRangeLocked(
    int nowColumn, int canvasWidth, double canvasZoom) const {
    // Up to the playhead's column, or the newest the ring has, a canvas
    // wide, from the oldest it keeps.
    const int visibleWindowCols = static_cast<int>(
        std::ceil(static_cast<double>(canvasWidth) / canvasZoom));
    const qint64 displaySeq = m_rollingEpoch + static_cast<qint64>(std::max(nowColumn, 0));
    const qint64 right = std::min(displaySeq, m_ringWriteSeq - 1);
    const qint64 left = std::max(m_ringOldestSeq, right - static_cast<qint64>(visibleWindowCols) + 1);
    return {left, right};
}

double SpectrogramItem::rollingLeftColumnLocked(
    double positionSeconds, double columnsPerSecond, int canvasWidth, double canvasZoom) const {
    // The view ends at the playhead, or at the newest column the ring has
    // when the playhead is past it (rollingDisplayRangeLocked), as after a
    // seek ahead whose columns have not come.
    const double column = positionSeconds * columnsPerSecond;
    const qint64 displaySeq =
        m_rollingEpoch + std::max<qint64>(static_cast<qint64>(std::floor(column)), 0);
    const qint64 pastNewest = std::max<qint64>(0, displaySeq - (m_ringWriteSeq - 1));
    return column - static_cast<double>(pastNewest) - static_cast<double>(canvasWidth) / canvasZoom;
}

bool SpectrogramItem::canvasFrozenLocked() const {
    // m_zoomFillActive is independent of m_awaitingZoomData.
    return m_zoomFillActive && !m_canvas.isNull()
        && m_precomputedCanvasDisplayRight >= m_precomputedCanvasDisplayLeft;
}

SpectrogramItem::CanvasStep SpectrogramItem::canvasStepLocked(
    int width,
    int height,
    qint64 displayLeft,
    qint64 displayRight,
    bool rollingMode,
    double canvasOffset,
    std::chrono::steady_clock::time_point now,
    bool onlyCheck) {
    const int visibleCols = std::min(
        width, static_cast<int>(std::max<qint64>(0, displayRight - displayLeft + 1)));
    if (visibleCols <= 0 || canvasFrozenLocked()) {
        return CanvasStep::None;
    }
    if (m_rasterPending) {
        // One whose pixels are not this view's moved by whole pixels is
        // rasterized again once it arrives (advancePrecomputedCanvasLocked).
        return pendingRasterOutdatedLocked(width, height, displayLeft, displayRight, rollingMode)
            ? CanvasStep::Rasterize
            : CanvasStep::None;
    }
    const double canvasZoom = canvasZoomLocked();
    const bool hasCanvasRange =
        m_precomputedCanvasDisplayRight >= m_precomputedCanvasDisplayLeft;
    const bool needsFullRebuild = m_canvas.isNull()
        || m_canvas.width() != width
        || m_canvas.height() != height
        || rollingMode != m_precomputedCanvasRolling
        || !hasCanvasRange
        // A centered view moved back, as a pan back moves it, moves its
        // canvas back with it (see retreatPrecomputedCanvasLocked).
        || (displayLeft < m_precomputedCanvasDisplayLeft && rollingMode)
        || (displayRight < m_precomputedCanvasDisplayRight
            && (rollingMode || displayLeft >= m_precomputedCanvasDisplayLeft))
        || std::abs(canvasZoom - m_precomputedCanvasZoomLevel) > 0.001;
    if (needsFullRebuild || m_precomputedCanvasDirty) {
        return CanvasStep::Rasterize;
    }
    const bool rangeChanged = displayLeft != m_precomputedCanvasDisplayLeft
        // A view the user moved by a pixel within its first column.
        || std::abs(canvasOffset - m_precomputedCanvasSubpixelOffset) > 1e-6
        // The view's right, not the canvas's last whole column: at a
        // fractional zoom they differ, and each frame of a view that stayed
        // where it was moved its canvas.
        || displayRight != m_precomputedCanvasViewRight;
    if (!rangeChanged) {
        return CanvasStep::None;
    }
    // A move within a pixel too, which at a zoom of several columns to a
    // pixel keeps the canvas's pixels: kept for the view before, the canvas
    // was drawn up to a pixel off its grid.
    return advancePrecomputedCanvasLocked(
               displayLeft, displayRight, rollingMode, now, canvasOffset, onlyCheck)
        ? CanvasStep::Advance
        : CanvasStep::Rasterize;
}

bool SpectrogramItem::canvasIsViewLocked(bool rasterPending, int width, int height,
    bool rollingMode, double canvasZoom, double columnsPerSecond) const {
    return !rasterPending
        && !m_canvas.isNull()
        && m_canvas.width() == width
        && m_canvas.height() == height
        && rollingMode == m_precomputedCanvasRolling
        && std::abs(canvasZoom - m_precomputedCanvasZoomLevel) <= 0.001
        && (m_precomputedCanvasColumnsPerSecond <= 0.0
            || std::abs(m_precomputedCanvasColumnsPerSecond - columnsPerSecond)
                <= 1e-9 * columnsPerSecond);
}

bool SpectrogramItem::nextFrameShowsCanvasAsViewLocked() {
    const int width = canvasWidthLocked();
    const int height = canvasHeightLocked();
    if (!m_precomputedReady || m_precomputedBinsPerColumn <= 0
        || m_precomputedTotalColumnsEstimate <= 0 || m_precomputedSampleRateHz <= 0
        || m_precomputedHopSize <= 0 || m_canvasFilledCols <= 0 || width <= 0 || height <= 0) {
        return false;
    }
    const double columnsPerSecond = static_cast<double>(m_precomputedSampleRateHz)
        / static_cast<double>(m_precomputedHopSize);
    const double canvasZoom = canvasZoomLocked();
    const bool rollingMode = m_displayMode != 1;
    if (!canvasIsViewLocked(m_rasterPending, width, height, rollingMode, canvasZoom, columnsPerSecond)) {
        return false;
    }
    // The view as updatePaintNode reckons it, which rasterizes again for a
    // canvas made stale since this one was asked for (the item resized away
    // and back, say) or for a view that moved back.
    const auto now = m_now();
    const double positionSeconds = std::max(0.0, currentRenderPositionSecondsLocked(now));
    qint64 displayLeft = 0;
    qint64 displayRight = 0;
    double canvasOffset = 0.0;
    if (rollingMode) {
        const int nowColumn = static_cast<int>(std::floor(positionSeconds * columnsPerSecond));
        std::tie(displayLeft, displayRight) = rollingDisplayRangeLocked(nowColumn, width, canvasZoom);
        canvasOffset = gridSubpixelOffset(displayLeft, canvasZoom);
    } else {
        const CenteredView view =
            centeredViewLocked(positionSeconds, width, height, canvasZoom, columnsPerSecond);
        displayLeft = view.left;
        displayRight = view.right;
        canvasOffset = view.canvasOffset;
    }
    return canvasStepLocked(width, height, displayLeft, displayRight, rollingMode, canvasOffset, now, true)
        != CanvasStep::Rasterize;
}

SpectrogramZoomPreview SpectrogramItem::canvasPreviewLocked(bool zoomPreviewWanted,
    bool canvasIsView, double canvasDrawX, int drawCols, int width, double drawX,
    qint64 displayLeft, bool rollingMode, double canvasZoom, double columnsPerSecond,
    double positionSeconds, double scale, bool *zoomPreviewShown) const {
    SpectrogramZoomPreview preview;
    *zoomPreviewShown = false;
    if (zoomPreviewWanted) {
        preview = zoomPreviewLocked(width, positionSeconds, canvasDrawX, rollingMode, columnsPerSecond);
        *zoomPreviewShown = preview.active;
    } else if (!canvasIsView) {
        preview = staleCanvasAlignmentLocked(canvasDrawX, drawCols, static_cast<double>(width), drawX,
            displayLeft, rollingMode, canvasZoom, columnsPerSecond);
    }
    if (!preview.active && std::abs(m_precomputedCanvasScale - scale) > 1e-9) {
        // A canvas not aligned to this view, such as across a jump or for
        // another track's columns, stays where it is, but at this frame's
        // scale: about its right end in rolling mode, where it ends, and
        // else its left end.
        preview.active = true;
        preview.scale = scale / m_precomputedCanvasScale;
        preview.fromX = rollingMode ? canvasDrawX + static_cast<double>(drawCols) : canvasDrawX;
        preview.toX = preview.fromX;
    }
    return preview;
}

bool SpectrogramItem::holdsShownFrameLocked(bool hasCanvas, bool canvasIsView, bool previewActive,
    bool rollingMode, int width, int height, double canvasZoom, qint64 displayLeft) const {
    return !rollingMode && hasCanvas && !canvasIsView && !previewActive
        && m_canvas.width() == width && m_canvas.height() == height
        && std::abs(canvasZoom - m_precomputedCanvasZoomLevel) <= 0.001
        && m_shownFrame.valid
        && m_shownFrame.canvasLeft == m_precomputedCanvasDisplayLeft
        && m_shownFrame.trackToken == m_precomputedCanvasTrackToken
        && m_precomputedCanvasTrackToken == m_precomputedTrackToken
        && m_shownFrame.displayLeft != displayLeft;
}

std::pair<double, double> SpectrogramItem::columnsRangeLocked(
    double leftColumn, int canvasWidth, double canvasZoom, double columnsPerSecond) const {
    // In the time of the columns, which runs on across a gapless transition.
    const double columns = static_cast<double>(canvasWidth) / canvasZoom;
    const double start = leftColumn / columnsPerSecond - m_gaplessPositionOffset;
    return {start, start + columns / columnsPerSecond};
}

std::pair<double, double> SpectrogramItem::previewRangeLocked(
    double anchorSeconds, double anchorX, double pixelsPerSecond) const {
    const double start = anchorSeconds - anchorX / pixelsPerSecond - m_gaplessPositionOffset;
    return {start, start + width() / pixelsPerSecond};
}

std::pair<double, double> SpectrogramItem::nextFrameRangeLocked(
    std::chrono::steady_clock::time_point now, bool *holdsFrame) {
    if (holdsFrame != nullptr) {
        *holdsFrame = false;
    }
    const double unknown = std::numeric_limits<double>::quiet_NaN();
    const int canvasWidth = canvasWidthLocked();
    const int canvasHeight = canvasHeightLocked();
    const double canvasZoom = canvasZoomLocked();
    if (m_precomputedSampleRateHz <= 0 || m_precomputedHopSize <= 0
        || m_precomputedTotalColumnsEstimate <= 0 || canvasWidth <= 0 || canvasZoom <= 0.0) {
        return {unknown, unknown};
    }
    // A view that still plays another track than the clock's, until the
    // clock's track's columns come or its gapless start, shows none of the
    // clock's track. A token of 0 is unknown.
    if (positionHeldLocked(monotonicNs(now))
        && m_positionHoldTrajectory.trackToken != 0 && m_clockState.trackToken != 0
        && m_positionHoldTrajectory.trackToken != m_clockState.trackToken) {
        return {unknown, unknown};
    }
    // The frame's view, and what it does to the canvas, as updatePaintNode
    // reckons them, through the same functions.
    const double columnsPerSecond = static_cast<double>(m_precomputedSampleRateHz)
        / static_cast<double>(m_precomputedHopSize);
    const double scale = m_canvasScale;
    const double position = currentRenderPositionSecondsLocked(now);
    const double clampedPosition = std::max(0.0, position);
    const double columnF = clampedPosition * columnsPerSecond;
    const double columnPhase = std::clamp(columnF - std::floor(columnF), 0.0, 0.999);
    const bool rollingMode = m_displayMode != 1;
    CenteredView centeredView;
    qint64 displayLeft = 0;
    qint64 displayRight = -1;
    double canvasOffset = 0.0;
    if (rollingMode) {
        std::tie(displayLeft, displayRight) = rollingDisplayRangeLocked(
            static_cast<int>(std::floor(columnF)), canvasWidth, canvasZoom);
        canvasOffset = gridSubpixelOffset(displayLeft, canvasZoom);
    } else {
        centeredView = centeredViewLocked(
            clampedPosition, canvasWidth, canvasHeight, canvasZoom, columnsPerSecond, monotonicNs(now));
        displayLeft = centeredView.left;
        displayRight = centeredView.right;
        canvasOffset = centeredView.canvasOffset;
    }
    const CanvasStep step = canvasStepLocked(
        canvasWidth, canvasHeight, displayLeft, displayRight, rollingMode, canvasOffset, now, true);
    // As requestPrecomputedRasterLocked leaves them.
    const bool rasterPending = m_rasterPending || step == CanvasStep::Rasterize;
    const bool rasterHoldsZoomPreview = step == CanvasStep::Rasterize
        ? m_zoomPreviewWantedLastFrame || (m_rasterPending && m_rasterHoldsZoomPreview)
        : m_rasterHoldsZoomPreview;
    const bool zoomPreviewWanted =
        zoomPreviewWantedLocked() || (rasterPending && rasterHoldsZoomPreview);
    const bool canvasIsView = canvasIsViewLocked(
        rasterPending, canvasWidth, canvasHeight, rollingMode, canvasZoom, columnsPerSecond);
    // Moved on in place, the canvas is the view's, and what the frame shows
    // is not where it was: the zoom's preview, which scales it about a
    // time the canvas does not place, or the view.
    const bool hasCanvas =
        step == CanvasStep::Advance || (!m_canvas.isNull() && m_canvasFilledCols > 0);
    bool zoomPreviewShown = false;
    SpectrogramZoomPreview preview;
    if (hasCanvas) {
        // Where the view and the canvas go as updatePaintNode places them,
        // where the canvas is not the view's: a centered view's canvas then
        // goes where the view starts, and a rolling one's ends at the view's
        // end. Where a canvas that is the view's goes changes no range.
        const int drawCols = std::min(m_canvasFilledCols, std::max(0, m_canvas.width()));
        const double drawX = rollingMode
            ? static_cast<double>(canvasWidth
                  - (canvasIsView ? drawCols
                                  : rasterDrawPixels(canvasWidth, displayLeft, displayRight,
                                        canvasZoom, scale, canvasOffset)))
                - columnPhase * canvasZoom
            : centeredView.drawX;
        const double canvasDrawX = rollingMode
            ? static_cast<double>(canvasWidth - drawCols) - columnPhase * canvasZoom
                - m_precomputedCanvasSubpixelOffset
            : drawX;
        preview = canvasPreviewLocked(zoomPreviewWanted, canvasIsView, canvasDrawX, drawCols,
            canvasWidth, drawX, displayLeft, rollingMode, canvasZoom, columnsPerSecond, clampedPosition,
            scale, &zoomPreviewShown);
    }
    if (zoomPreviewShown) {
        // As updatePaintNode keeps it for clicks, in logical pixels.
        return previewRangeLocked(zoomPreviewPivotSecondsLocked(clampedPosition, rollingMode),
            preview.toX / scale,
            preview.scale * m_precomputedCanvasPixelsPerSecond * m_precomputedCanvasScale / scale);
    }
    if (holdsShownFrameLocked(hasCanvas, canvasIsView, preview.active, rollingMode, canvasWidth,
            canvasHeight, canvasZoom, displayLeft)) {
        // The frame before it, until the new view's canvas lands.
        if (holdsFrame != nullptr) {
            *holdsFrame = true;
        }
        return columnsRangeLocked(
            static_cast<double>(m_shownFrame.displayLeft) - m_shownFrame.drawX / canvasZoom,
            canvasWidth, canvasZoom, columnsPerSecond);
    }
    return columnsRangeLocked(rollingMode
            ? rollingLeftColumnLocked(position, columnsPerSecond, canvasWidth, canvasZoom)
            : static_cast<double>(centeredView.left) - centeredView.drawX / canvasZoom,
        canvasWidth, canvasZoom, columnsPerSecond);
}

void SpectrogramItem::prepareFrame() {
    // Read once, for the band and for the paint.
    const auto now = m_now();
    qint64 refreshNs = 0;
    {
        QMutexLocker lock(&m_stateMutex);
        m_frameNow = now;
        refreshNs = PlaybackFrameScheduler::refreshIntervalNs(m_refreshRateHz);
    }
    // A frame asked for right after a swap starts with the next refresh's
    // frame callback, within a refresh or so: its start is on the window's
    // refresh grid, which wakes the frames due later (see
    // PlaybackFrameScheduler).
    const qint64 frameNs = monotonicNs(now);
    const qint64 requestedNs = std::exchange(m_frameRequestedWithRefreshNs, -1);
    if (refreshNs > 0) {
        frameScheduler()->frameStarted(frameNs, refreshNs,
            requestedNs >= 0 && frameNs - requestedNs <= 2 * refreshNs);
    }
    publishVisibleRange(now);
}

void SpectrogramItem::publishVisibleRange(std::chrono::steady_clock::time_point now) {
    // After the range, and followedAgain, that it shows the view that follows.
    const auto tellShown = qScopeGuard([this]() { updateShowsMovedView(); });
    std::pair<double, double> range;
    bool holdsFrame = false;
    {
        QMutexLocker lock(&m_stateMutex);
        range = nextFrameRangeLocked(now, &holdsFrame);
        // Another track since, the view moved for it, not back to the
        // playhead.
        if (m_followedAgainFrom && m_followedAgainFrom->trackToken != m_clockState.trackToken) {
            m_followedAgainFrom.reset();
        }
    }
    const auto same = [](double a, double b) {
        return a == b || (std::isnan(a) && std::isnan(b));
    };
    if (same(range.first, m_visibleStartSeconds) && same(range.second, m_visibleEndSeconds)) {
        // A view that followed again where it already was moved nothing.
        if (!holdsFrame) {
            m_followedAgainFrom.reset();
        }
        return;
    }
    m_visibleStartSeconds = range.first;
    m_visibleEndSeconds = range.second;
    emit visibleRangeChanged();
    if (const auto from = std::exchange(m_followedAgainFrom, std::nullopt)) {
        emit followedAgain(from->startSeconds, from->endSeconds);
    }
}

void SpectrogramItem::handleWindowAfterAnimating() {
    if (!isVisible()) return;
    // A successor the view waited for starts in the frame of its start.
    startCenteredSuccessorIfDue();
    // The view's range is published before each frame (prepareFrame), not
    // here too: at a swap it would move the seek bar's band to a view no
    // frame draws, and tell its bindings a second time in the frame.
    const auto now = m_now();
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
#endif

    QMutexLocker lock(&m_stateMutex);
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    double elapsed = 0.0;
    if (m_animationTickInitialized) {
        elapsed = std::chrono::duration<double>(now - m_lastAnimationTick).count();
    }
#endif
    m_lastAnimationTick = now;
    m_animationTickInitialized = true;
    if (m_positionJumpHoldActive) {
        // A hold for the start of a gapless successor ends then; one for
        // data that does not arrive gives up after a timeout.
        // A stopped or paused playhead may wait for as long as it stays.
        // A centered successor's start ends its own (see above).
        const bool expired = m_positionJumpHoldUntilNs != 0
            ? monotonicNs(now) >= m_positionJumpHoldUntilNs
            : m_centeredSuccessorStartNs == 0
                && m_clockState.advancing()
                && std::chrono::duration<double>(now - m_positionJumpHoldStartedAt).count()
                    >= kPositionJumpHoldTimeoutSeconds;
        if (expired) {
            releasePositionHoldLocked(now);
        }
    }

    const int prev = m_fpsValue;
    bool changed = false;
    if (m_showFpsOverlay) {
        updateFpsEstimateLocked();
        changed = m_fpsValue != prev;
    }
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    maybeStartSmoothnessProfileLocked(nowMs);
    maybeStartSeekProfileLocked(nowMs);
#endif
    const bool precomputedActive = m_precomputedReady;
    const bool playing = m_playing || scrubAnimatingLocked();
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    noteSmoothnessProfileFrameLocked(nowMs, elapsed, false, false);
    noteSeekProfileFrameLocked(nowMs, elapsed, false, false);
    if (m_profileEnabled
        && elapsed >= 0.025
        && shouldLogProfileSpike(&m_profileLastFrameGapSpike, now)) {
        FERROUS_SPECTROGRAM_LOGF(
            stderr,
            "[ui-spectrogram] frame_gap ms=%.3f fps=%d\n",
            elapsed * 1000.0,
            m_fpsValue);
    }
#endif
    lock.unlock();
    // A view the user moved may have begun to glide back, or ended its
    // glide, and its width or the track's length may have changed.
    reportFollowGeometry();
    // Only sustain the render loop while playing, and only with frames
    // that differ. When stopped or paused the display is static and
    // re-renders are triggered on demand by data feeds
    // (feedPrecomputedChunk) or property changes.
    if (changed) {
        update();
    } else if (precomputedActive && playing) {
        schedulePlaybackFrame(true);
    }
}

qint64 SpectrogramItem::playbackFrameDelayNsLocked(qint64 nowNs) const {
    // A scrub crosses the held view in either direction. The idle view's
    // change time only predicts the next forward column.
    if (scrubAnimatingLocked()) return 0;
    if (!m_idleView.valid || positionHeldLocked(nowNs)) {
        return 0;
    }
    // Paused, or playback ends first: until the clock changes course.
    const std::optional<qint64> changesAt =
        m_clockState.reachesAt(m_idleView.changeSeconds - m_gaplessPositionOffset);
    if (!changesAt) {
        return -1;
    }
    return *changesAt > nowNs ? *changesAt - nowNs : 0;
}

void SpectrogramItem::schedulePlaybackFrame(bool swapped) {
    if (!showsPlaybackFrames()) {
        // Showing it asks for its frame.
        cancelPlaybackFrame();
        return;
    }
    qint64 delayNs = 0;
    qint64 nowNs = 0;
    qint64 refreshNs = 0;
    bool keepRefreshes = false;
    {
        QMutexLocker lock(&m_stateMutex);
        if (!m_precomputedReady || (!m_playing && !scrubAnimatingLocked())) {
            lock.unlock();
            cancelPlaybackFrame();
            return;
        }
        nowNs = monotonicNs(m_now());
        delayNs = playbackFrameDelayNsLocked(nowNs);
        refreshNs = PlaybackFrameScheduler::refreshIntervalNs(m_refreshRateHz);
        keepRefreshes = PlaybackFrameScheduler::movesWithMostRefreshes(
            currentPixelsPerSecondLocked() * m_canvasScale, refreshNs);
    }
    // Right after a swap, the window's next frame starts with the frame
    // callback of the next refresh, with a request made now in time for it.
    const qint64 frames = swapped && delayNs > 0
        ? frameScheduler()->framesUntilShown(nowNs + delayNs, nowNs, refreshNs, keepRefreshes)
        : 0;
    if (delayNs == 0 || frames == 1) {
        cancelPlaybackFrame();
        requestPlaybackFrame();
        if (swapped) {
            m_frameRequestedWithRefreshNs = nowNs;
        }
    } else if ((frames == 2 && keepRefreshes)
        || (frames > 1 && window() != nullptr
            && !frameScheduler()->gridKnown(nowNs, refreshNs))) {
        // The window's frame after the next, while the pane moves on with
        // most refreshes: the next frame keeps the window's frames going,
        // and its swap asks for it. A frame due later is woken on the
        // window's refresh grid, which the next frame shows, starting with
        // a callback.
        cancelPlaybackFrame();
        requestWindowFrame();
        m_frameRequestedWithRefreshNs = nowNs;
    } else if (delayNs < 0) {
        // Nothing moves until the clock changes course, which reschedules.
        cancelPlaybackFrame();
    } else {
        frameScheduler()->schedule(this, nowNs + delayNs, nowNs, refreshNs);
    }
}

double SpectrogramItem::screenRefreshRate(const QScreen &screen) {
    return screen.refreshRate();
}

void SpectrogramItem::updateRefreshRate() {
    QQuickWindow *view = window();
    QScreen *screen = view != nullptr ? view->screen() : nullptr;
    disconnect(m_refreshRateConnection);
    m_refreshRateConnection = {};
    if (screen != nullptr) {
        m_refreshRateConnection = connect(
            screen, &QScreen::refreshRateChanged, this, &SpectrogramItem::updateRefreshRate);
    }
    const double rate = screen != nullptr ? m_screenRefreshRate(*screen) : 0.0;
    // Another screen's refreshes, or another rate, keep to another grid.
    if (view != nullptr) {
        frameScheduler()->forgetGrid();
    }
    QMutexLocker lock(&m_stateMutex);
    m_refreshRateHz = rate;
}

void SpectrogramItem::requestWindowFrame() {
    ++m_windowFrameRequests;
    if (QQuickWindow *view = window()) {
        view->update();
    }
}

void SpectrogramItem::requestPlaybackFrame() {
    if (!showsPlaybackFrames()) {
        // A pane no one sees keeps its state up to date without frames;
        // showing it asks for one.
        cancelPlaybackFrame();
        return;
    }
    ++m_playbackFrameRequests;
    update();
}

void SpectrogramItem::cancelPlaybackFrame() {
    if (m_frameScheduler != nullptr) {
        m_frameScheduler->cancel(this);
    }
}

PlaybackFrameScheduler *SpectrogramItem::frameScheduler() {
    if (m_frameScheduler == nullptr) {
        QObject *owner = window();
        m_frameScheduler = PlaybackFrameScheduler::of(owner != nullptr ? owner : this);
    }
    return m_frameScheduler;
}

#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
void SpectrogramItem::resetSmoothnessProfileLocked() {
    m_smoothnessProfile = SmoothnessProfileState{};
}

void SpectrogramItem::maybeStartSmoothnessProfileLocked(qint64 nowMs) {
    if (!m_profileEnabled) {
        return;
    }

    const bool streamActive =
        (m_lastIncomingRowsAtMs > 0 && (nowMs - m_lastIncomingRowsAtMs) <= kSmoothnessIdleMs);

    if (m_smoothnessProfile.active) {
        if ((nowMs - m_smoothnessProfile.startedAtMs) >= kSmoothnessWindowMs) {
            finalizeSmoothnessProfileLocked(nowMs, "rolling");
        } else if (!streamActive && (nowMs - m_smoothnessProfile.lastFrameAtMs) >= kSmoothnessIdleMs) {
            finalizeSmoothnessProfileLocked(nowMs, "idle");
        }
    }

    if (!m_smoothnessProfile.active && streamActive) {
        resetSmoothnessProfileLocked();
        m_smoothnessProfile.active = true;
        m_smoothnessProfile.startedAtMs = nowMs;
        m_smoothnessProfile.lastFrameAtMs = nowMs;
    }
}

void SpectrogramItem::noteSmoothnessProfileFrameLocked(
    qint64 nowMs,
    double elapsedSeconds,
    bool pending,
    bool advanced) {
    if (!m_smoothnessProfile.active) {
        return;
    }

    m_smoothnessProfile.framesObserved += 1;
    m_smoothnessProfile.lastFrameAtMs = nowMs;
    if (pending) {
        m_smoothnessProfile.pendingFrames += 1;
    } else {
        m_smoothnessProfile.inStallCluster = false;
    }

    const int canvasWidth = m_canvas.width() > 0 ? m_canvas.width()
        : std::max(1, static_cast<int>(std::floor(width())));
    const double headUnits = static_cast<double>(m_canvasWriteX);
    double unwrappedHeadUnits = headUnits;
    if (m_smoothnessProfile.lastHeadValid && canvasWidth > 1) {
        if ((m_smoothnessProfile.lastHeadUnits - unwrappedHeadUnits)
            > (static_cast<double>(canvasWidth) * 0.5)) {
            unwrappedHeadUnits += static_cast<double>(canvasWidth);
        }
        const double delta = unwrappedHeadUnits - m_smoothnessProfile.lastHeadUnits;
        if (pending) {
            if (delta > 0.05) {
                m_smoothnessProfile.sawForwardMotion = true;
                m_smoothnessProfile.inStallCluster = false;
            } else if (m_smoothnessProfile.sawForwardMotion) {
                m_smoothnessProfile.stallFrames += 1;
                if (!m_smoothnessProfile.inStallCluster) {
                    m_smoothnessProfile.stallClusters += 1;
                    m_smoothnessProfile.inStallCluster = true;
                }
            }
        }
        if (delta < -0.05) {
            m_smoothnessProfile.regressionCount += 1;
        }
    }
    m_smoothnessProfile.lastHeadUnits = unwrappedHeadUnits;
    m_smoothnessProfile.lastHeadValid = true;

    const double elapsedMs = elapsedSeconds * 1000.0;
    if (elapsedMs >= 25.0) {
        m_smoothnessProfile.gapFrames += 1;
        m_smoothnessProfile.maxGapMs = std::max(m_smoothnessProfile.maxGapMs, elapsedMs);
        if (pending) {
            m_smoothnessProfile.pendingGapFrames += 1;
        }
    }
    if (elapsedMs >= 40.0) {
        m_smoothnessProfile.severeGapFrames += 1;
    }

    if (!m_smoothnessProfile.incidentReported
        && smoothnessLooksIncident(
            m_smoothnessProfile.gapFrames,
            m_smoothnessProfile.severeGapFrames,
            m_smoothnessProfile.stallClusters,
            m_smoothnessProfile.regressionCount,
            m_smoothnessProfile.paintSpikeCount)) {
        const double rowsPerSecond = targetRowsPerSecondLocked();
        m_smoothnessProfile.incidentDetected = true;
        m_smoothnessProfile.incidentReported = true;
        FERROUS_SPECTROGRAM_LOGF(
            stderr,
            "[ui-spectrogram] smoothness_hitch_detected sample_rate_hz=%d rows_per_second=%.3f frames=%d pending_frames=%d gap_frames=%d severe_gap_frames=%d pending_gap_frames=%d stall_clusters=%d regressions=%d pending_max=%d drain_passes=%d drained=%d advance_fallback_frames=%d advance_fallback_non_unity=%d advance_fallback_max_zoom_delta=%.6f paint_spikes=%d max_gap_ms=%.3f advanced=%d\n",
            m_sampleRateHz,
            rowsPerSecond,
            m_smoothnessProfile.framesObserved,
            m_smoothnessProfile.pendingFrames,
            m_smoothnessProfile.gapFrames,
            m_smoothnessProfile.severeGapFrames,
            m_smoothnessProfile.pendingGapFrames,
            m_smoothnessProfile.stallClusters,
            m_smoothnessProfile.regressionCount,
            m_smoothnessProfile.maxPendingRows,
            m_smoothnessProfile.drainPasses,
            m_smoothnessProfile.drainedColumns,
            m_smoothnessProfile.advanceFallbackFrames,
            m_smoothnessProfile.nonUnityAdvanceFallbackFrames,
            m_smoothnessProfile.maxAdvanceFallbackZoomDelta,
            m_smoothnessProfile.paintSpikeCount,
            m_smoothnessProfile.maxGapMs,
            advanced ? 1 : 0);
    }
}

void SpectrogramItem::noteSmoothnessAdvanceFallbackLocked(double effectiveZoom) {
    if (!m_smoothnessProfile.active) {
        return;
    }

    m_smoothnessProfile.advanceFallbackFrames += 1;
    const double zoomDelta = std::abs(effectiveZoom - 1.0);
    if (zoomDelta > 0.001) {
        m_smoothnessProfile.nonUnityAdvanceFallbackFrames += 1;
        m_smoothnessProfile.maxAdvanceFallbackZoomDelta =
            std::max(m_smoothnessProfile.maxAdvanceFallbackZoomDelta, zoomDelta);
    }

    if (m_profileEnabled
        && zoomDelta > 0.001
        && shouldLogProfileSpike(
            &m_profileLastAdvanceFallbackSpike,
            std::chrono::steady_clock::now(),
            0.10)) {
        FERROUS_SPECTROGRAM_LOGF(
            stderr,
            "[ui-spectrogram] advance_fallback effective_zoom=%.6f delta=%.6f frames=%d non_unity=%d\n",
            effectiveZoom,
            zoomDelta,
            m_smoothnessProfile.advanceFallbackFrames,
            m_smoothnessProfile.nonUnityAdvanceFallbackFrames);
    }
}

void SpectrogramItem::noteSmoothnessPaintLocked(double paintMs) {
    if (!m_smoothnessProfile.active) {
        return;
    }
    m_smoothnessProfile.paintSamples += 1;
    m_smoothnessProfile.paintMsTotal += paintMs;
    m_smoothnessProfile.maxPaintMs = std::max(m_smoothnessProfile.maxPaintMs, paintMs);
    if (paintMs >= 4.0) {
        m_smoothnessProfile.paintSpikeCount += 1;
    }
}

void SpectrogramItem::finalizeSmoothnessProfileLocked(qint64 nowMs, const char *reason) {
    if (!m_smoothnessProfile.active) {
        return;
    }
    const double rowsPerSecond = targetRowsPerSecondLocked();

    m_smoothnessProfile.incidentDetected = m_smoothnessProfile.incidentDetected
        || smoothnessLooksIncident(
            m_smoothnessProfile.gapFrames,
            m_smoothnessProfile.severeGapFrames,
            m_smoothnessProfile.stallClusters,
            m_smoothnessProfile.regressionCount,
            m_smoothnessProfile.paintSpikeCount);

    QVariantMap summary;
    summary.insert(QStringLiteral("active"), false);
    summary.insert(QStringLiteral("startedAtMs"), m_smoothnessProfile.startedAtMs);
    summary.insert(QStringLiteral("finishedAtMs"), nowMs);
    summary.insert(QStringLiteral("reason"), QString::fromUtf8(reason));
    summary.insert(QStringLiteral("sampleRateHz"), m_sampleRateHz);
    summary.insert(QStringLiteral("rowsPerSecond"), rowsPerSecond);
    summary.insert(QStringLiteral("framesObserved"), m_smoothnessProfile.framesObserved);
    summary.insert(QStringLiteral("pendingFrames"), m_smoothnessProfile.pendingFrames);
    summary.insert(QStringLiteral("stallFrames"), m_smoothnessProfile.stallFrames);
    summary.insert(QStringLiteral("stallClusters"), m_smoothnessProfile.stallClusters);
    summary.insert(QStringLiteral("gapFrames"), m_smoothnessProfile.gapFrames);
    summary.insert(QStringLiteral("severeGapFrames"), m_smoothnessProfile.severeGapFrames);
    summary.insert(QStringLiteral("pendingGapFrames"), m_smoothnessProfile.pendingGapFrames);
    summary.insert(QStringLiteral("maxGapMs"), m_smoothnessProfile.maxGapMs);
    summary.insert(QStringLiteral("regressionCount"), m_smoothnessProfile.regressionCount);
    summary.insert(QStringLiteral("drainPasses"), m_smoothnessProfile.drainPasses);
    summary.insert(QStringLiteral("drainedColumns"), m_smoothnessProfile.drainedColumns);
    summary.insert(QStringLiteral("maxPendingRows"), m_smoothnessProfile.maxPendingRows);
    summary.insert(
        QStringLiteral("advanceFallbackFrames"),
        m_smoothnessProfile.advanceFallbackFrames);
    summary.insert(
        QStringLiteral("nonUnityAdvanceFallbackFrames"),
        m_smoothnessProfile.nonUnityAdvanceFallbackFrames);
    summary.insert(
        QStringLiteral("maxAdvanceFallbackZoomDelta"),
        m_smoothnessProfile.maxAdvanceFallbackZoomDelta);
    summary.insert(QStringLiteral("paintSpikeCount"), m_smoothnessProfile.paintSpikeCount);
    summary.insert(QStringLiteral("maxPaintMs"), m_smoothnessProfile.maxPaintMs);
    summary.insert(
        QStringLiteral("avgPaintMs"),
        m_smoothnessProfile.paintSamples > 0
            ? (m_smoothnessProfile.paintMsTotal / static_cast<double>(m_smoothnessProfile.paintSamples))
            : 0.0);
    summary.insert(QStringLiteral("incidentDetected"), m_smoothnessProfile.incidentDetected);
    m_smoothnessProfile.lastSummary = summary;

    FERROUS_SPECTROGRAM_LOGF(
        stderr,
        "[ui-spectrogram] smoothness_window reason=%s sample_rate_hz=%d rows_per_second=%.3f frames=%d pending_frames=%d gap_frames=%d severe_gap_frames=%d pending_gap_frames=%d stall_clusters=%d regressions=%d drain_passes=%d drained=%d pending_max=%d advance_fallback_frames=%d advance_fallback_non_unity=%d advance_fallback_max_zoom_delta=%.6f paint_spikes=%d max_gap_ms=%.3f max_paint_ms=%.3f avg_paint_ms=%.3f incident=%d\n",
        reason,
        m_sampleRateHz,
        rowsPerSecond,
        m_smoothnessProfile.framesObserved,
        m_smoothnessProfile.pendingFrames,
        m_smoothnessProfile.gapFrames,
        m_smoothnessProfile.severeGapFrames,
        m_smoothnessProfile.pendingGapFrames,
        m_smoothnessProfile.stallClusters,
        m_smoothnessProfile.regressionCount,
        m_smoothnessProfile.drainPasses,
        m_smoothnessProfile.drainedColumns,
        m_smoothnessProfile.maxPendingRows,
        m_smoothnessProfile.advanceFallbackFrames,
        m_smoothnessProfile.nonUnityAdvanceFallbackFrames,
        m_smoothnessProfile.maxAdvanceFallbackZoomDelta,
        m_smoothnessProfile.paintSpikeCount,
        m_smoothnessProfile.maxGapMs,
        m_smoothnessProfile.maxPaintMs,
        m_smoothnessProfile.paintSamples > 0
            ? (m_smoothnessProfile.paintMsTotal / static_cast<double>(m_smoothnessProfile.paintSamples))
            : 0.0,
        m_smoothnessProfile.incidentDetected ? 1 : 0);

    const QVariantMap lastSummary = m_smoothnessProfile.lastSummary;
    resetSmoothnessProfileLocked();
    m_smoothnessProfile.lastSummary = lastSummary;
}

QVariantMap SpectrogramItem::debugSmoothnessProfileStateLocked() const {
    if (m_smoothnessProfile.active) {
        QVariantMap state;
        state.insert(QStringLiteral("active"), true);
        state.insert(QStringLiteral("startedAtMs"), m_smoothnessProfile.startedAtMs);
        state.insert(QStringLiteral("sampleRateHz"), m_sampleRateHz);
        state.insert(QStringLiteral("rowsPerSecond"), targetRowsPerSecondLocked());
        state.insert(QStringLiteral("framesObserved"), m_smoothnessProfile.framesObserved);
        state.insert(QStringLiteral("pendingFrames"), m_smoothnessProfile.pendingFrames);
        state.insert(QStringLiteral("stallFrames"), m_smoothnessProfile.stallFrames);
        state.insert(QStringLiteral("stallClusters"), m_smoothnessProfile.stallClusters);
        state.insert(QStringLiteral("gapFrames"), m_smoothnessProfile.gapFrames);
        state.insert(QStringLiteral("severeGapFrames"), m_smoothnessProfile.severeGapFrames);
        state.insert(QStringLiteral("pendingGapFrames"), m_smoothnessProfile.pendingGapFrames);
        state.insert(QStringLiteral("maxGapMs"), m_smoothnessProfile.maxGapMs);
        state.insert(QStringLiteral("regressionCount"), m_smoothnessProfile.regressionCount);
        state.insert(QStringLiteral("drainPasses"), m_smoothnessProfile.drainPasses);
        state.insert(QStringLiteral("drainedColumns"), m_smoothnessProfile.drainedColumns);
        state.insert(QStringLiteral("maxPendingRows"), m_smoothnessProfile.maxPendingRows);
        state.insert(
            QStringLiteral("advanceFallbackFrames"),
            m_smoothnessProfile.advanceFallbackFrames);
        state.insert(
            QStringLiteral("nonUnityAdvanceFallbackFrames"),
            m_smoothnessProfile.nonUnityAdvanceFallbackFrames);
        state.insert(
            QStringLiteral("maxAdvanceFallbackZoomDelta"),
            m_smoothnessProfile.maxAdvanceFallbackZoomDelta);
        state.insert(QStringLiteral("paintSpikeCount"), m_smoothnessProfile.paintSpikeCount);
        state.insert(QStringLiteral("maxPaintMs"), m_smoothnessProfile.maxPaintMs);
        state.insert(
            QStringLiteral("avgPaintMs"),
            m_smoothnessProfile.paintSamples > 0
                ? (m_smoothnessProfile.paintMsTotal / static_cast<double>(m_smoothnessProfile.paintSamples))
                : 0.0);
        state.insert(QStringLiteral("incidentDetected"), m_smoothnessProfile.incidentDetected);
        return state;
    }
    return m_smoothnessProfile.lastSummary;
}

void SpectrogramItem::resetSeekProfileLocked() {
    m_seekProfile = SeekProfileState{};
}

void SpectrogramItem::maybeStartSeekProfileLocked(qint64 nowMs) {
    if (!m_profileEnabled) {
        return;
    }

    if (m_seekProfile.active && !SpectrogramSeekTrace::isActive(nowMs)) {
        finalizeSeekProfileLocked(nowMs, "expired");
    }

    const quint64 generation = SpectrogramSeekTrace::currentGeneration();
    const quint64 lastLoggedSummary =
        g_lastLoggedSeekProfileSummaryGeneration.load(std::memory_order_relaxed);
    if (generation == 0
        || generation == m_seekProfile.generation
        || generation == m_lastFinalizedSeekProfileGeneration
        || generation <= lastLoggedSummary
        || !SpectrogramSeekTrace::isActive(nowMs)) {
        return;
    }

    if (m_seekProfile.active) {
        finalizeSeekProfileLocked(nowMs, "superseded");
    }

    resetSeekProfileLocked();
    m_seekProfile.active = true;
    m_seekProfile.generation = generation;
    m_seekProfile.startedAtMs = SpectrogramSeekTrace::startedAtMs();
    m_seekProfile.targetSeconds = SpectrogramSeekTrace::targetSeconds();
}

void SpectrogramItem::noteSeekProfileFrameLocked(
    qint64 nowMs,
    double elapsedSeconds,
    bool pending,
    bool advanced) {
    if (!m_seekProfile.active) {
        return;
    }

    m_seekProfile.framesObserved += 1;
    m_seekProfile.lastFrameAtMs = nowMs;
    if (pending) {
        m_seekProfile.pendingFrames += 1;
    } else {
        m_seekProfile.inStallCluster = false;
    }

    const int canvasWidth = m_canvas.width() > 0 ? m_canvas.width() : std::max(1, static_cast<int>(std::floor(width())));
    const double headUnits = static_cast<double>(m_canvasWriteX);
    double unwrappedHeadUnits = headUnits;
    if (m_seekProfile.lastHeadValid && canvasWidth > 1) {
        if ((m_seekProfile.lastHeadUnits - unwrappedHeadUnits) > (static_cast<double>(canvasWidth) * 0.5)) {
            unwrappedHeadUnits += static_cast<double>(canvasWidth);
        }
        const double delta = unwrappedHeadUnits - m_seekProfile.lastHeadUnits;
        if (pending) {
            if (delta > 0.05) {
                m_seekProfile.sawForwardMotion = true;
                m_seekProfile.inStallCluster = false;
            } else if (m_seekProfile.sawForwardMotion) {
                m_seekProfile.stallFrames += 1;
                if (!m_seekProfile.inStallCluster) {
                    m_seekProfile.stallClusters += 1;
                    m_seekProfile.inStallCluster = true;
                }
            }
        }
        if (delta < -0.05) {
            m_seekProfile.regressionCount += 1;
        }
    }
    m_seekProfile.lastHeadUnits = unwrappedHeadUnits;
    m_seekProfile.lastHeadValid = true;

    const double elapsedMs = elapsedSeconds * 1000.0;
    if (pending && elapsedMs >= 25.0) {
        m_seekProfile.gapFrames += 1;
        m_seekProfile.maxGapMs = std::max(m_seekProfile.maxGapMs, elapsedMs);
    }

    if (!m_seekProfile.incidentReported
        && seekTraceLooksIncident(
            m_seekProfile.gapFrames,
            m_seekProfile.stallClusters,
            m_seekProfile.regressionCount)) {
        const double rowsPerSecond = targetRowsPerSecondLocked();
        m_seekProfile.incidentDetected = true;
        m_seekProfile.incidentReported = true;
        if (claimMonotonicGeneration(
                &g_lastLoggedSeekProfileIncidentGeneration,
                m_seekProfile.generation)) {
            FERROUS_SPECTROGRAM_LOGF(
                stderr,
                "[ui-spectrogram] seek_hitch_detected gen=%llu target_s=%.3f sample_rate_hz=%d rows_per_second=%.3f gap_frames=%d stall_clusters=%d regressions=%d pending_max=%d drain_passes=%d drained=%d advanced=%d\n",
                static_cast<unsigned long long>(m_seekProfile.generation),
                m_seekProfile.targetSeconds,
                m_sampleRateHz,
                rowsPerSecond,
                m_seekProfile.gapFrames,
                m_seekProfile.stallClusters,
                m_seekProfile.regressionCount,
                m_seekProfile.maxPendingRows,
                m_seekProfile.drainPasses,
                m_seekProfile.drainedColumns,
                advanced ? 1 : 0);
        }
    }

    const qint64 seekAgeMs = nowMs - m_seekProfile.startedAtMs;
    if (seekAgeMs >= kSeekTraceWindowMs || (!pending && seekAgeMs >= 150 && m_seekProfile.framesObserved >= 4)) {
        finalizeSeekProfileLocked(nowMs, pending ? "expired" : "settled");
    }
}

void SpectrogramItem::finalizeSeekProfileLocked(qint64 nowMs, const char *reason) {
    if (!m_seekProfile.active) {
        return;
    }
    const double rowsPerSecond = targetRowsPerSecondLocked();

    m_seekProfile.incidentDetected = m_seekProfile.incidentDetected
        || seekTraceLooksIncident(
            m_seekProfile.gapFrames,
            m_seekProfile.stallClusters,
            m_seekProfile.regressionCount);

    QVariantMap summary;
    summary.insert(QStringLiteral("active"), false);
    summary.insert(QStringLiteral("generation"), QVariant::fromValue(m_seekProfile.generation));
    summary.insert(QStringLiteral("targetSeconds"), m_seekProfile.targetSeconds);
    summary.insert(QStringLiteral("startedAtMs"), m_seekProfile.startedAtMs);
    summary.insert(QStringLiteral("finishedAtMs"), nowMs);
    summary.insert(QStringLiteral("reason"), QString::fromUtf8(reason));
    summary.insert(QStringLiteral("sampleRateHz"), m_sampleRateHz);
    summary.insert(QStringLiteral("rowsPerSecond"), rowsPerSecond);
    summary.insert(QStringLiteral("framesObserved"), m_seekProfile.framesObserved);
    summary.insert(QStringLiteral("pendingFrames"), m_seekProfile.pendingFrames);
    summary.insert(QStringLiteral("stallFrames"), m_seekProfile.stallFrames);
    summary.insert(QStringLiteral("stallClusters"), m_seekProfile.stallClusters);
    summary.insert(QStringLiteral("gapFrames"), m_seekProfile.gapFrames);
    summary.insert(QStringLiteral("maxGapMs"), m_seekProfile.maxGapMs);
    summary.insert(QStringLiteral("regressionCount"), m_seekProfile.regressionCount);
    summary.insert(QStringLiteral("drainPasses"), m_seekProfile.drainPasses);
    summary.insert(QStringLiteral("drainedColumns"), m_seekProfile.drainedColumns);
    summary.insert(QStringLiteral("maxPendingRows"), m_seekProfile.maxPendingRows);
    summary.insert(QStringLiteral("incidentDetected"), m_seekProfile.incidentDetected);
    m_seekProfile.lastSummary = summary;

    if (claimMonotonicGeneration(
            &g_lastLoggedSeekProfileSummaryGeneration,
            m_seekProfile.generation)) {
        FERROUS_SPECTROGRAM_LOGF(
            stderr,
            "[ui-spectrogram] seek_hitch_window gen=%llu target_s=%.3f reason=%s sample_rate_hz=%d rows_per_second=%.3f frames=%d pending_frames=%d gap_frames=%d stall_clusters=%d regressions=%d drain_passes=%d drained=%d pending_max=%d incident=%d\n",
            static_cast<unsigned long long>(m_seekProfile.generation),
            m_seekProfile.targetSeconds,
            reason,
            m_sampleRateHz,
            rowsPerSecond,
            m_seekProfile.framesObserved,
            m_seekProfile.pendingFrames,
            m_seekProfile.gapFrames,
            m_seekProfile.stallClusters,
            m_seekProfile.regressionCount,
            m_seekProfile.drainPasses,
            m_seekProfile.drainedColumns,
            m_seekProfile.maxPendingRows,
            m_seekProfile.incidentDetected ? 1 : 0);
    }

    const QVariantMap lastSummary = m_seekProfile.lastSummary;
    m_lastFinalizedSeekProfileGeneration = m_seekProfile.generation;
    resetSeekProfileLocked();
    m_seekProfile.lastSummary = lastSummary;
}

QVariantMap SpectrogramItem::debugSeekProfileStateLocked() const {
    if (m_seekProfile.active) {
        QVariantMap state;
        state.insert(QStringLiteral("active"), true);
        state.insert(QStringLiteral("generation"), QVariant::fromValue(m_seekProfile.generation));
        state.insert(QStringLiteral("targetSeconds"), m_seekProfile.targetSeconds);
        state.insert(QStringLiteral("startedAtMs"), m_seekProfile.startedAtMs);
        state.insert(QStringLiteral("sampleRateHz"), m_sampleRateHz);
        state.insert(QStringLiteral("rowsPerSecond"), targetRowsPerSecondLocked());
        state.insert(QStringLiteral("framesObserved"), m_seekProfile.framesObserved);
        state.insert(QStringLiteral("pendingFrames"), m_seekProfile.pendingFrames);
        state.insert(QStringLiteral("stallFrames"), m_seekProfile.stallFrames);
        state.insert(QStringLiteral("stallClusters"), m_seekProfile.stallClusters);
        state.insert(QStringLiteral("gapFrames"), m_seekProfile.gapFrames);
        state.insert(QStringLiteral("maxGapMs"), m_seekProfile.maxGapMs);
        state.insert(QStringLiteral("regressionCount"), m_seekProfile.regressionCount);
        state.insert(QStringLiteral("drainPasses"), m_seekProfile.drainPasses);
        state.insert(QStringLiteral("drainedColumns"), m_seekProfile.drainedColumns);
        state.insert(QStringLiteral("maxPendingRows"), m_seekProfile.maxPendingRows);
        state.insert(QStringLiteral("incidentDetected"), m_seekProfile.incidentDetected);
        return state;
    }
    return m_seekProfile.lastSummary;
}
#endif

void SpectrogramItem::resetFpsEstimateLocked() {
    m_overlayDirty = true;
    m_fpsInitialized = false;
    m_fpsValue = 0;
    m_fpsAccumFrames = 0;
    m_fpsAccumSeconds = 0.0;
}

void SpectrogramItem::updateFpsEstimateLocked() {
    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    if (!m_fpsInitialized) {
        m_fpsInitialized = true;
        m_lastFrameTime = now;
        m_fpsValue = 0;
        m_fpsAccumFrames = 0;
        m_fpsAccumSeconds = 0.0;
        m_overlayDirty = true;
        return;
    }

    const double elapsed = std::chrono::duration<double>(now - m_lastFrameTime).count();
    m_lastFrameTime = now;
    if (elapsed <= 0.0) {
        return;
    }

    m_fpsAccumFrames += 1;
    m_fpsAccumSeconds += elapsed;
    if (m_fpsAccumSeconds < 0.20) {
        return;
    }

    const double fps = static_cast<double>(m_fpsAccumFrames) / m_fpsAccumSeconds;
    const int nextFps = std::clamp(static_cast<int>(std::lround(fps)), 0, 999);
    if (nextFps != m_fpsValue) {
        m_fpsValue = nextFps;
        m_overlayDirty = true;
    }
    m_fpsAccumFrames = 0;
    m_fpsAccumSeconds = 0.0;
}
