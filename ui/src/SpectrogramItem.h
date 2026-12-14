// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "SpectrogramColorMap.h"

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QMetaObject>
#include <QMutex>
#include <QPointer>
#include <QQuickItem>
#include <limits>
#include <QRectF>
#include <QSizeF>
#include <QTimer>
#include <QVector>
#include <QVariantList>

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "CrosshairReadout.h"
#include "PlaybackClock.h"
#include "PlaybackFrameScheduler.h"
#include "SpectrogramViewFollow.h"
#include "ViewAutoscroll.h"
#include "WindowPresence.h"

class QQuickWindow;
class QScreen;
class QSGNode;
class QSGTexture;
class QWheelEvent;
struct SpectrogramProjection;
struct SpectrogramRasterMailbox;

// Maps canvas x positions to where a zoom preview shows them: scaled by
// `scale` about `fromX`, which lands at `toX`.
struct SpectrogramZoomPreview {
    bool active{false};
    double scale{1.0};
    double fromX{0.0};
    double toX{0.0};

    double map(double x) const {
        return active ? toX + (x - fromX) * scale : x;
    }
};

// Ring columns in fixed-size, implicitly shared blocks. A rasterization
// keeps copies of the blocks it reads, so writing a column copies only its
// block, and only while a rasterization still holds that block.
//
// A block takes memory when one of its columns is first written, so making
// room for a ring costs nothing however large it is. Columns of a block
// never written read as missing.
class SpectrogramRingStorage {
public:
    static constexpr int kColumnsPerBlock = 64;

    void clear();
    // Room for `capacity` columns of `bins` bytes.
    void allocate(int capacity, int bins);
    int bins() const { return m_bins; }
    int capacity() const { return m_capacity; }
    // The bytes of the whole capacity.
    qint64 byteSize() const;
    // The bytes of the blocks written so far.
    qint64 committedBytes() const;
    // Null for a column of a block not written yet.
    const quint8 *column(int slot) const;
    // Zero-fills the column's block when it is the block's first write.
    quint8 *writableColumn(int slot);

private:
    int blockColumns(size_t block) const;

    // Null until written.
    std::vector<QByteArray> m_blocks;
    int m_capacity{0};
    int m_bins{0};
};

// Which columns of a canvas have changed since the scene graph last took
// them, or that all of it has.
class SpectrogramCanvasDamage {
public:
    // A canvas `width` columns wide, all of it changed.
    void reset(int width);
    int width() const { return static_cast<int>(m_columns.size()); }
    void markColumn(int x);
    void markAll() { m_all = true; }
    bool all() const { return m_all; }
    int columnCount() const { return m_count; }
    bool anyIn(int first, int end) const;
    // Calls `visit(first, end)` for each run of changed columns, in order.
    template <typename Visit>
    void forEachRun(Visit &&visit) const {
        const int columns = width();
        for (int x = 0; x < columns;) {
            if (m_columns[static_cast<size_t>(x)] == 0) {
                ++x;
                continue;
            }
            const int first = x;
            while (x < columns && m_columns[static_cast<size_t>(x)] != 0) {
                ++x;
            }
            visit(first, x);
        }
    }
    // Nothing has changed.
    void clear();

private:
    std::vector<unsigned char> m_columns;
    int m_count{0};
    bool m_all{true};
};

// Canvas pixels for the scene graph to upload, in order: images of the
// canvas columns from x on.
struct SpectrogramCanvasUpload {
    struct Part {
        int x{0};
        QImage image;
    };
    QVector<Part> parts;
};

// What a rasterization draws: the canvas's size in device pixels and the
// display columns it shows, and what they are drawn from.
struct SpectrogramRasterTarget {
    int width{0};
    int height{0};
    // Device pixels per logical pixel.
    double scale{1.0};
    qint64 displayLeft{0};
    qint64 displayRight{-1};
    bool rollingMode{false};
    // Canvas pixels per display column: the zoom's logical pixels, times
    // the scale.
    double effectiveZoom{1.0};
    // How far into its first pixel display column displayLeft starts, or
    // where less than 0, how far left of it: a canvas that moves by part of
    // a pixel has its pixels on one grid from column 0
    // (SpectrogramItem::CenteredView::canvasOffset).
    double subpixelOffset{0.0};
    double columnsPerSecond{0.0};
    qint64 epoch{0};
    quint64 trackToken{0};
    quint64 ringGeneration{0};
    // How far playback had travelled when the inputs were taken, which
    // the canvas then shows.
    double capturedTravelSeconds{0.0};
    std::shared_ptr<const SpectrogramProjection> projection;
    // Pixels of the view it leaves without a column: columns not decoded
    // yet, or a view wider than the columns.
    bool missingColumns{false};
    // The stream origin and the layers' validity when it was asked for.
    double streamOrigin{0.0};
    quint64 validity{0};
};

// Older data drawn under the canvas, whose missing columns are transparent,
// at the times its own columns are of, so that it stands in for columns
// still to come rather than the background: the canvas that a canvas with
// columns missing replaced, as the view before a zoom was (the backdrop),
// and the ring's columns around the view (the reserve), which a zoom out
// shows beside the canvas before the zoom's data arrives.
struct SpectrogramBackdrop {
    QImage image;
    // The pixels drawn: `pixels` of them from `start`, wrapping.
    int start{0};
    int pixels{0};
    // The time pixel `start` starts at, as playback reckons it (see
    // staleCanvasAlignmentLocked) plus the stream origin then (see
    // m_streamOrigin), and the image's pixels a second.
    double leftSeconds{0.0};
    double pixelsPerSecond{0.0};
    bool rolling{false};
    // A centered layer's track, which another track's view has nothing
    // of. A rolling layer goes on with the history across a gapless or
    // Repeat-One continuation, and a reset that is not a zoom's restart,
    // which breaks the history, drops it.
    quint64 trackToken{0};
    // The validity it was made with (m_backdropValidity).
    quint64 validity{0};
    // What its rows and colours are of: another projection's are not this
    // view's.
    std::shared_ptr<const SpectrogramProjection> projection;
    // Which it is, for the scene node's texture of it.
    quint64 serial{0};
    // The reserve's pixels [coveredFirst, coveredEnd) have data, without a
    // gap: it can be the view's whole picture over those.
    int coveredFirst{0};
    int coveredEnd{0};

    bool isNull() const { return image.isNull(); }
    double coveredLeftSeconds() const { return leftSeconds + coveredFirst / pixelsPerSecond; }
    double coveredRightSeconds() const { return leftSeconds + coveredEnd / pixelsPerSecond; }
    double rightSeconds() const {
        return pixelsPerSecond > 0.0 ? leftSeconds + pixels / pixelsPerSecond : leftSeconds;
    }
};

// A canvas to draw on a worker, with what it reads: copies of the ring's
// blocks, and where in them each display column is.
struct SpectrogramRasterJob {
    quint64 serial{0};
    SpectrogramRasterTarget target;
    SpectrogramRingStorage ring;
    // The slot of display column firstSlotColumn + i, or -1 without it:
    // from the column the first pixel starts in, which is left of
    // target.displayLeft when that column starts into the pixel.
    qint64 firstSlotColumn{0};
    std::vector<int> columnSlots;
    // The columns of each copy of the canvas to make for upload: the scene
    // graph's texture tiles, or 0 for one copy of all of it.
    int tileWidth{0};
    // Whether to make those copies: a reserve is uploaded whole.
    bool makeTiles{true};
    // A reserve's pixel holds the loudest of this many columns,
    // sampleStride apart, as a column of zoom 1 does of its time, rather
    // than of all that fall on it: the more a pixel holds, the brighter
    // the noise in it. 0 for a canvas's pixel.
    int sampleColumns{0};
    int sampleStride{1};
    // Older data drawn under the pixels that have no column: the image of
    // the reserve it replaces, the `underlayPixels` of it from its left,
    // and their seconds (see SpectrogramBackdrop).
    QImage underlay;
    int underlayPixels{0};
    double underlayLeftSeconds{0.0};
    double underlayPixelsPerSecond{0.0};
};

// A small image an overlay places on the pane: a label, or a crosshair's
// dotted line. The scene node keeps its texture while the overlay shows it.
struct SpectrogramOverlayImage {
    // A scale label: outlined text on the plot. The crosshair's dashed lines,
    // and its readout's plates (see CrosshairReadout). A scale label of the
    // lane at rest, before it has columns, in the secondary text colour.
    enum Kind { ScaleLabel, DashedColumn, DashedRow, ReadoutPlate, RestScaleLabel };
    Kind kind{ScaleLabel};
    // The layer of the crosshair's it goes in, each faded on its own: its
    // value's, which a pan fades out (the horizontal line and the plate of
    // the frequency and level at it), and its time's plate, over both, as
    // the plates are over the lines; the vertical line's, and every other
    // overlay's own, otherwise.
    enum Part { Own, CrosshairValue, CrosshairTime };
    // A label's text, or a dotted line's length in device pixels.
    QString text;
    int length{0};
    // Where it goes, in logical pixels: one texel to a device pixel.
    QRectF rect;
    // The name of its texture, at the scale it was laid out for.
    QString key;
    Part part{Own};
};

// What an overlay draws: solid lines, in device pixels, and small images.
// Nothing as large as the pane is drawn, so laying one out costs little at
// any device pixel ratio.
struct SpectrogramOverlayLayout {
    bool valid{false};
    // The device pixels it was laid out for.
    QSize size;
    QVector<QRect> lines;
    // The device pixels of plotOutline cased around each line, under it,
    // as round a scale label's text; 0 for none.
    int casing{0};
    QVector<SpectrogramOverlayImage> images;
};

struct SpectrogramRasterResult {
    quint64 serial{0};
    SpectrogramRasterTarget target;
    QImage canvas;
    // Copies of the canvas, ready to upload: of its tiles, tileWidth
    // columns each, or one of all of it for a tileWidth of 0.
    QVector<QImage> tiles;
    int tileWidth{0};
    int drawPixels{0};
    // The job's slots, which tell the columns it had to draw without.
    qint64 firstSlotColumn{0};
    std::vector<int> columnSlots;
    // Of a reserve: its longest run of pixels that have data.
    int coveredFirst{0};
    int coveredEnd{0};
};

// What a spectrogram's scene node did in its last frame: the canvas
// textures it made, the uploads into canvas textures it kept, the canvas
// pixels' bytes it passed on for both, and how many of its texture nodes it
// changed. For tests and benchmarks.
struct SpectrogramSceneStatistics {
    // Whether its canvas textures are kept and updated in place, and how
    // many it has.
    bool canvasInPlace{false};
    int canvasTextureCount{0};
    int canvasTextures{0};
    int canvasUploads{0};
    qint64 canvasTextureBytes{0};
    int textureNodeChanges{0};
    // The grids' and the crosshair's label and line textures made.
    int overlayTextures{0};
    qint64 overlayTextureBytes{0};
};

// The columns and their coordinates move together when the lane changes
// plots. The playback clock, view, session gates and raster jobs stay with
// the item. Only the active ring is written to.
struct SpectrogramColumns {
    quint32 m_spectralPlot{0};
    // Ring-buffer spectrogram storage.
    SpectrogramRingStorage m_ring;    // capacity columns of bins_per_column bytes
    std::vector<qint32> m_ringColumnId; // per write-order slot: track column index, or -1
    std::vector<qint64> m_ringSequenceId; // per slot: write sequence stored there, or -1
    std::vector<quint64> m_ringTrackToken; // per slot: track token stored there, or 0
    QHash<quint64, QHash<qint32, qint64>> m_trackColumnToSeqByToken;
    // A centered session's columns go to the write sequence of their
    // offset from m_ringColumnBase, its first column, so that a session
    // that sends the playhead's columns before those left of them, as the
    // worker does after a seek, has each where it belongs, and the ring
    // drops the columns furthest left first. After a switch to rolling
    // mode the session's columns go on so, and those the worker then sends
    // left of its first, the history a rolling view shows, go before them
    // (renumberRingForRollingHistoryLocked), as they do when they come to
    // a view that became centered again. Unset when the ring is written
    // in order of arrival; the track of those columns, or 0 for any.
    std::optional<qint64> m_ringColumnBase;
    quint64 m_ringColumnToken{0};
    // The channels of the chunks the ring's columns came in: a channel of
    // another layout, as of the downmix, is other columns.
    int m_ringChannelCount{0};
    // A column-addressed ring of a rolling view that is not allocated yet:
    // renumberRingForRollingHistoryLocked numbers it once it is.
    bool m_renumberRingForHistory{false};
    int m_ringCapacity{0};            // number of column slots
    qint64 m_ringWriteSeq{0};         // next write-order sequence number
    qint64 m_ringOldestSeq{0};        // oldest write-order sequence still retained
    qint64 m_trackEpochSeq{0};        // legacy reset bookkeeping
    qint64 m_rollingEpoch{0};         // maps track columns to rolling write-order history
    qint32 m_precomputedMaxColumnIndex{-1}; // highest column for current token
    int m_precomputedBinsPerColumn{0};
    // The FFT size of the analysis columns (0 if unknown).
    int m_precomputedFftSize{0};
    // A pair's stride is independent of the band the worker analysed.
    bool m_precomputedFrequencyCap{false};
    int m_precomputedTotalColumnsEstimate{0};
    // The frames of the file the session's columns are of (0 if unknown):
    // where a session at another zoom ends (decodedEndColumnForZoomLocked).
    quint64 m_precomputedTrackFrames{0};
    // The column after the session's last, as the decoder reckons it (0 if
    // unknown): where the centered view ends, in place of the column
    // estimate, which runs past it by an allowance that sizes buffers.
    int m_precomputedEndColumn{0};
    int m_precomputedSampleRateHz{44100};
    // Whether an analysis chunk has set m_precomputedSampleRateHz.
    bool m_precomputedSampleRateKnown{false};
    int m_precomputedHopSize{1024};
    quint64 m_precomputedTrackToken{0};
};

class SpectrogramItem : public QQuickItem, public PlaybackFrameScheduler::Client, private SpectrogramColumns {
    Q_OBJECT
    Q_PROPERTY(double dbRange READ dbRange WRITE setDbRange NOTIFY dbRangeChanged)
    Q_PROPERTY(bool logScale READ logScale WRITE setLogScale NOTIFY logScaleChanged)
    Q_PROPERTY(bool showFpsOverlay READ showFpsOverlay WRITE setShowFpsOverlay NOTIFY showFpsOverlayChanged)
    Q_PROPERTY(bool forceFpsOverlay READ forceFpsOverlay CONSTANT)
    // What the controls over the top right corner take of it; see ViewCorner.
    Q_PROPERTY(QSizeF reservedCorner READ reservedCorner WRITE setReservedCorner NOTIFY reservedCornerChanged)
    Q_PROPERTY(int sampleRateHz READ sampleRateHz WRITE setSampleRateHz NOTIFY sampleRateHzChanged)
    Q_PROPERTY(int maxColumns READ maxColumns WRITE setMaxColumns NOTIFY maxColumnsChanged)
    // Where playback is; the playhead follows its position.
    Q_PROPERTY(PlaybackClock *clock READ clock WRITE setClock NOTIFY clockChanged)
    Q_PROPERTY(double positionSeconds READ positionSeconds NOTIFY positionSecondsChanged)
    Q_PROPERTY(bool playing READ isPlaying WRITE setPlaying NOTIFY playingChanged)
    Q_PROPERTY(bool precomputedReady READ precomputedReady NOTIFY precomputedReadyChanged)
    // Whether the lane's canvas holds its columns: true as the first
    // rasterization with columns is installed, on the GUI thread, so what
    // the view puts around the lane changes in the frame they first show;
    // false again with precomputedReady. precomputedReady comes a few
    // frames sooner, with the columns in the ring but none drawn yet.
    Q_PROPERTY(bool columnsShown READ columnsShown NOTIFY columnsShownChanged)
    Q_PROPERTY(int displayMode READ displayMode WRITE setDisplayMode NOTIFY displayModeChanged)
    Q_PROPERTY(bool crosshairEnabled READ crosshairEnabled WRITE setCrosshairEnabled NOTIFY crosshairEnabledChanged)
    // How much the crosshair, its lines and its readout, shows, from 0 to 1:
    // a viewer's controls fade it out and in with them.
    Q_PROPERTY(double crosshairOpacity READ crosshairOpacity WRITE setCrosshairOpacity NOTIFY crosshairOpacityChanged)
    // How much of that its horizontal line and the plate of the frequency
    // and level at it show, from 0 to 1: a pan fades them out, as the
    // levels under the still pointer churn through it, and keeps the
    // vertical line and the time's plate, which hold what the drag holds
    // (#766). They keep their places, and the readout its text, at any
    // value.
    Q_PROPERTY(double crosshairValueOpacity READ crosshairValueOpacity WRITE setCrosshairValueOpacity NOTIFY crosshairValueOpacityChanged)
    // What the crosshair's plates on this pane read, a line each: the
    // frequency and level at the pointer ("4.4 kHz, −62 dB") on the hovered
    // pane, then the time ("1:46.0") on the pane that shows it. Empty while
    // it shows none.
    Q_PROPERTY(QString crosshairReadout READ crosshairReadout NOTIFY crosshairReadoutChanged)
    // Whether the crosshair's time shows on this pane's bottom edge: on the
    // lowest of a plot's lanes.
    Q_PROPERTY(bool showCrosshairTime READ showCrosshairTime WRITE setShowCrosshairTime NOTIFY showCrosshairTimeChanged)
    // What this lane's label and buttons take of it, from its top left; the
    // crosshair's time keeps clear of them. Empty without any.
    Q_PROPERTY(QRectF laneHeadBounds READ laneHeadBounds WRITE setLaneHeadBounds NOTIFY laneHeadBoundsChanged)
    // The lane at rest, the same for every lane of the pane: how many lines
    // it has, evenly spaced, while the scale is hidden, and how far down
    // from its top the plates over the pane reach, which the scale's lines
    // and labels at rest keep under.
    Q_PROPERTY(int restLineCount READ restLineCount WRITE setRestLineCount NOTIFY restLineCountChanged)
    Q_PROPERTY(double restTopClearance READ restTopClearance WRITE setRestTopClearance NOTIFY restTopClearanceChanged)
    // Whether each frequency label has its tick, at the plot's right edge:
    // not beside a column there with marks of its own, as the level meter's
    // reference ticks, whose ladder the kHz ticks joined. Without it each
    // label has a bracket of its own on its row, clear of that column.
    Q_PROPERTY(bool scaleTicksShown READ scaleTicksShown WRITE setScaleTicksShown NOTIFY scaleTicksShownChanged)
    // How much larger than the window's its text is, the crosshair's readout
    // and the scale's labels: in a viewer over the whole screen, its strip's
    // type scale (UiPalette.fullscreenTextScale), as its lane heads'; 1
    // elsewhere. A change lays out its overlays again, not its columns.
    Q_PROPERTY(double textScale READ textScale WRITE setTextScale NOTIFY textScaleChanged)
    // The readout's plates, in the plot's colours (UiPalette's PlotColors).
    // The floor, where the item has no column to draw: before any audio,
    // while a track is analysed, and the part of a rolling view not yet
    // filled. The plot's floor (UiPalette's plotFloor), as silence is
    // drawn (the colour map's lowest colour), on its own too.
    Q_PROPERTY(QColor floorColor READ floorColor WRITE setFloorColor NOTIFY floorColorChanged)
    // The lines across the lane while it has no column to draw, the rest
    // lines (see updateRestGridOverlayLocked), drawn over the floor: tuned
    // to it, as UiPalette's plotRestLine on the pane's ground while no
    // track is loaded and plotFloorLine on the black floor of a track not
    // yet drawn.
    Q_PROPERTY(QColor restLineColor READ restLineColor WRITE setRestLineColor NOTIFY restLineColorChanged)
    Q_PROPERTY(QColor readoutPlateColor READ readoutPlateColor WRITE setReadoutPlateColor NOTIFY readoutColorsChanged)
    Q_PROPERTY(QColor readoutPlateEdgeColor READ readoutPlateEdgeColor WRITE setReadoutPlateEdgeColor NOTIFY readoutColorsChanged)
    Q_PROPERTY(QColor readoutTextColor READ readoutTextColor WRITE setReadoutTextColor NOTIFY readoutColorsChanged)
    // The crosshair's dashed lines: the plot's guide colour.
    Q_PROPERTY(QColor readoutLineColor READ readoutLineColor WRITE setReadoutLineColor NOTIFY readoutColorsChanged)
    // Where the track's file is cut off, or -1; markerX is where the view
    // draws it, NaN while it does not. Past it the view is its floor, as
    // the time after a track's end is.
    Q_PROPERTY(double markerSeconds READ markerSeconds WRITE setMarkerSeconds NOTIFY markerSecondsChanged)
    Q_PROPERTY(double markerX READ markerX NOTIFY markerXChanged)
    Q_PROPERTY(bool gridEnabled READ gridEnabled WRITE setGridEnabled NOTIFY gridEnabledChanged)
    // The analysis's FFT size and whether it caps the band (Preferences):
    // a lane at rest, without columns, draws its scale's lines where a
    // session of them will put the scale.
    Q_PROPERTY(int analysisFftSize READ analysisFftSize WRITE setAnalysisFftSize NOTIFY analysisFftSizeChanged)
    Q_PROPERTY(bool frequencyCap READ frequencyCap WRITE setFrequencyCap NOTIFY frequencyCapChanged)
    // Whether the lane has shown its whole view since its columns came:
    // every column of the view that the session has, up to the playhead
    // in rolling mode and up to the view's end or the track's in centered
    // mode. False again until a new session's columns fill it.
    Q_PROPERTY(bool viewFilled READ viewFilled NOTIFY viewFilledChanged)
    // Whether the frames from now on draw no canvas of another size or
    // zoom: false from a resize until the canvas rasterized for the new one
    // replaces the one before (until then that stays on screen, stretched
    // to nothing, where it was). A viewer that opens reveals the lane only
    // then, so its first frame is never the pane's canvas.
    Q_PROPERTY(bool canvasCurrent READ canvasCurrent NOTIFY canvasCurrentChanged)
    Q_PROPERTY(bool showTimeLabels READ showTimeLabels WRITE setShowTimeLabels NOTIFY showTimeLabelsChanged)
    // Where the crosshair's line is, in logical x, for every lane of a plot
    // alike, the pointer's own too; -1 for none, where a lane on its own
    // draws it at its pointer. A plot sets it from crosshairHoverChanged,
    // which tells the pointer's x on the lane, or -1 as it leaves it, also
    // while the crosshair is hidden.
    Q_PROPERTY(double crosshairSharedX READ crosshairSharedX WRITE setCrosshairSharedX NOTIFY crosshairSharedXChanged)
    Q_PROPERTY(bool channelMuted READ channelMuted WRITE setChannelMuted NOTIFY channelMutedChanged)
    // Whether the playhead is drawn: the plot going out under another as
    // the visualization mode switches draws none, so only one shows.
    Q_PROPERTY(bool playheadVisible READ playheadVisible WRITE setPlayheadVisible NOTIFY playheadVisibleChanged)
    // Whether the pane's ground is still at rest, its indigo, as a track
    // loads from nothing until its first columns show (SpectrogramSurface's
    // groundAtRest): the lane keeps its rest lines and draws no playhead,
    // so the rest pane stays whole until the frame the floor turns black.
    Q_PROPERTY(bool groundAtRest READ groundAtRest WRITE setGroundAtRest NOTIFY groundAtRestChanged)
    Q_PROPERTY(double zoomLevel READ zoomLevel WRITE setZoomLevel NOTIFY zoomLevelChanged)
    Q_PROPERTY(bool zoomEnabled READ zoomEnabled WRITE setZoomEnabled NOTIFY zoomEnabledChanged)
    // Whether the default zoom stretches a track shorter than the view to
    // its width.
    Q_PROPERTY(bool stretchShortTracks READ stretchShortTracks WRITE setStretchShortTracks NOTIFY stretchShortTracksChanged)
    // The zoom of the initial view of a track and of Reset Zoom: 1, or with
    // stretchShortTracks the zoom at which a track shorter than the view
    // fills its width. A track change moves the view to it (unless a rolling
    // view goes on gaplessly); the view's owner follows it otherwise.
    Q_PROPERTY(double defaultZoomLevel READ defaultZoomLevel NOTIFY defaultZoomLevelChanged)
    // The deepest zoom: 16, or the default zoom where that is deeper. A zoom
    // deeper than it comes back to it when it drops.
    Q_PROPERTY(double maximumZoomLevel READ maximumZoomLevel NOTIFY maximumZoomLevelChanged)
    // The part of the track the view shows, in seconds of the track, from
    // its left edge to its right: in centered mode the view about the
    // playhead, in rolling mode the history up to it. Taken at each frame
    // of the window and as the item is shown; NaN until the item has the
    // track's columns to place the view by. The seek bar marks it while the
    // view is zoomed.
    Q_PROPERTY(double visibleStartSeconds READ visibleStartSeconds NOTIFY visibleRangeChanged)
    Q_PROPERTY(double visibleEndSeconds READ visibleEndSeconds NOTIFY visibleRangeChanged)
    // Where a centered view is, shared with the other lanes of its plot: one
    // of its own until given one. A middle-drag on a zoomed centered view
    // pans it, and a middle click autoscrolls it, which detaches it from the
    // playhead; see SpectrogramViewFollow and ViewAutoscroll.
    Q_PROPERTY(SpectrogramViewFollow *viewFollow READ viewFollow WRITE setViewFollow NOTIFY viewFollowChanged)
    // Whether the centered view stays where a middle-drag or autoscroll
    // moved it rather than following the playhead; see
    // SpectrogramViewFollow::detached.
    Q_PROPERTY(bool detached READ detached NOTIFY detachedChanged)
    // Whether the view follows the playhead again but still shows where the
    // user moved it: a centered view's jump keeps the frame before until the
    // new view's canvas lands (followedAgain tells it then). The view is not
    // detached meanwhile. Not for a view autoscroll moved.
    Q_PROPERTY(bool showsMovedView READ showsMovedView NOTIFY showsMovedViewChanged)
    // Whether a middle-drag on this lane pans the view: from the drag
    // distance to the release. The surface shows a closed hand meanwhile.
    Q_PROPERTY(bool panning READ panning NOTIFY panningChanged)
    // Whether a middle press on this lane holds a centered view, which leads
    // to a pan or to autoscroll: from the press to its release. The lanes'
    // heads open on no hover meanwhile.
    Q_PROPERTY(bool panPressed READ panPressed NOTIFY panPressedChanged)
    // Where, in the scene, that press was, and once it is released, where
    // it was let go: the pointer's last place the plot knows, as hover goes
    // to no one while the button is held.
    Q_PROPERTY(QPointF panScenePosition READ panScenePosition NOTIFY panPressedChanged)
    // Whether the pointer is on this lane: over it, out to its last pixel
    // column, or holding a button it pressed on it, through a pan and out
    // past its edges until the release. Its crosshair shows while it is;
    // the plot layer's corner row takes it for the pointer on the pane, so
    // that the two show and hide together.
    Q_PROPERTY(bool pointerOn READ pointerOn NOTIFY pointerOnChanged)

public:
    explicit SpectrogramItem(QQuickItem *parent = nullptr);
    ~SpectrogramItem() override;

    double dbRange() const;
    void setDbRange(double value);

    bool logScale() const;
    void setLogScale(bool value);

    bool showFpsOverlay() const;
    void setShowFpsOverlay(bool value);
    bool forceFpsOverlay() const;
    QSizeF reservedCorner() const;
    void setReservedCorner(const QSizeF &value);
    // Where the FPS counter shows, in this item; empty while it does not.
    QRectF fpsCounterRect() const;

    int sampleRateHz() const;
    void setSampleRateHz(int value);

    int maxColumns() const;
    void setMaxColumns(int value);

    PlaybackClock *clock() const;
    void setClock(PlaybackClock *value);
    double positionSeconds() const;

    bool isPlaying() const;
    void setPlaying(bool value);

    bool precomputedReady() const;
    bool columnsShown() const;

    int displayMode() const;
    void setDisplayMode(int value);

    bool crosshairEnabled() const;
    QString crosshairReadout() const { return m_crosshairReadout; }
    bool showCrosshairTime() const;
    void setShowCrosshairTime(bool value);
    QRectF laneHeadBounds() const;
    void setLaneHeadBounds(const QRectF &value);
    int restLineCount() const;
    void setRestLineCount(int value);
    double restTopClearance() const;
    void setRestTopClearance(double value);
    bool scaleTicksShown() const;
    void setScaleTicksShown(bool shown);
    double textScale() const;
    void setTextScale(double value);
    QColor floorColor() const;
    void setFloorColor(const QColor &value);
    QColor restLineColor() const;
    void setRestLineColor(const QColor &value);
    QColor readoutPlateColor() const;
    void setReadoutPlateColor(const QColor &value);
    QColor readoutPlateEdgeColor() const;
    void setReadoutPlateEdgeColor(const QColor &value);
    QColor readoutTextColor() const;
    void setReadoutTextColor(const QColor &value);
    QColor readoutLineColor() const;
    void setReadoutLineColor(const QColor &value);
    double markerSeconds() const;
    void setMarkerSeconds(double value);
    double markerX() const { return m_markerX; }
    void setCrosshairEnabled(bool value);
    double crosshairOpacity() const;
    void setCrosshairOpacity(double value);
    double crosshairValueOpacity() const;
    void setCrosshairValueOpacity(double value);

    bool gridEnabled() const;
    void setGridEnabled(bool value);

    int analysisFftSize() const;
    void setAnalysisFftSize(int value);
    bool frequencyCap() const;
    void setFrequencyCap(bool value);
    bool viewFilled() const;
    bool canvasCurrent() const;

    bool showTimeLabels() const;
    void setShowTimeLabels(bool value);

    double crosshairSharedX() const;
    void setCrosshairSharedX(double value);

    bool channelMuted() const;
    void setChannelMuted(bool muted);
    bool playheadVisible() const;
    void setPlayheadVisible(bool value);
    bool groundAtRest() const;
    void setGroundAtRest(bool value);

    double zoomLevel() const;
    void setZoomLevel(double value);

    bool zoomEnabled() const;
    void setZoomEnabled(bool value);

    bool stretchShortTracks() const;
    void setStretchShortTracks(bool value);
    double defaultZoomLevel() const;

    SpectrogramViewFollow *viewFollow() const { return m_viewFollow; }
    void setViewFollow(SpectrogramViewFollow *value);
    bool panning() const { return m_panning; }
    bool panPressed() const { return m_panPressed; }
    QPointF panScenePosition() const { return m_panScenePosition; }
    bool pointerOn() const { return m_pointerOnShown; }
    bool detached() const { return m_viewFollow != nullptr && m_viewFollow->detached(); }
    bool showsMovedView() const { return m_showsMovedView; }
    // The view follows the playhead again, at once.
    Q_INVOKABLE void followPlayhead();

    double pixelToFrequencyHz(int pixelY, int viewHeight) const;

    // `sessionWidth` is the width the chunk's session decodes for (0 if
    // unknown); the ring holds at least what that width needs. `fftSize` is
    // the FFT size of the columns' spectra (0 if unknown, for bins of the
    // whole spectrum up to Nyquist): a session with the frequency cap on
    // sends fewer bins than `fftSize / 2 + 1`, each still
    // `sampleRate / fftSize` Hz wide. `trackFrames` are the frames of the
    // file the session's columns are of (0 if unknown), at `sampleRate`:
    // with `fftSize`, where a session at another zoom ends. `endColumn` is
    // the column after the session's last, which the decoder's centered
    // views end at (0 if unknown): the centered view ends there too.
    // `placedByColumn`, on a reset, says the session's columns go where
    // their column puts them, as the worker's view was centered when it
    // made the reset, whatever this view's mode is when it arrives.
    // `replacesToken`, on a chunk with no columns that resets nothing, hands
    // the columns held of the tokens from it to `trackToken` over to
    // `trackToken`: the same file plays again, and the session that follows
    // decodes the same columns.
    Q_INVOKABLE void feedPrecomputedChunk(
        const QByteArray &data, int bins, int channelIndex,
        int columns, int startIndex, int totalEstimate,
        int sampleRate, int hopSize, bool complete,
        bool bufferReset, quint64 trackToken = 0,
        bool clearHistoryOnReset = false,
        quint64 generation = 0,
        int sessionWidth = 0,
        int fftSize = 0,
        quint64 trackFrames = 0,
        int endColumn = 0,
        bool placedByColumn = false,
        quint64 replacesToken = 0);
    static constexpr int PairRows = 361;
    static constexpr int PairBytes = PairRows * 6;
    Q_INVOKABLE void joinChannelView(SpectrogramItem *first);
    void setSpectralPlot(quint32 tag, bool perChannel = false);
    Q_INVOKABLE QColor prismColor(double hz, double range) const;
    Q_INVOKABLE void clearPrecomputed();

    Q_INVOKABLE void reset();
    Q_INVOKABLE void halt();
    Q_INVOKABLE void appendRows(const QVariantList &rows);

    Q_INVOKABLE double minimumZoomLevel() const;
    // The full width in seconds, including the unplayed part of a rolling
    // view. Use the requested hop even while the previous canvas shows.
    Q_INVOKABLE double spanAtZoom(double zoom) const;
    Q_INVOKABLE void centerViewOn(double seconds);
    Q_INVOKABLE double scrubTimeAt(double x) const;
    // The deepest zoom the wheel goes to: 16, or the default zoom where that
    // is deeper.
    double maximumZoomLevel() const;
    double visibleStartSeconds() const { return m_visibleStartSeconds; }
    double visibleEndSeconds() const { return m_visibleEndSeconds; }

    // Frees the ring and the canvas, which nothing uses while analysis is
    // off because no pane is shown, and takes no columns until retained:
    // showing a view starts a fresh analysis session, which clears them
    // anyway. BridgeClient, which turns analysis off and on, calls these.
    void releaseStorage();
    // Takes columns again from the next session's reset on; nothing older
    // may reach it (see BridgeClient::staleSpectrogramFrame).
    void retainStorage();
    bool storageReleased() const;

    static SpectrogramSceneStatistics sceneStatistics(const QSGNode *node);
    // The canvas textures of a scene node, with the canvas column each
    // starts at. For tests.
    static QVector<QPair<int, QSGTexture *>> canvasTextures(const QSGNode *node);

signals:
    void dbRangeChanged();
    void logScaleChanged();
    void showFpsOverlayChanged();
    void reservedCornerChanged();
    void sampleRateHzChanged();
    void maxColumnsChanged();
    void clockChanged();
    void positionSecondsChanged();
    void playingChanged();
    void precomputedReadyChanged();
    void columnsShownChanged();
    void displayModeChanged();
    void crosshairEnabledChanged();
    void crosshairOpacityChanged();
    void crosshairValueOpacityChanged();
    void crosshairReadoutChanged();
    void showCrosshairTimeChanged();
    void laneHeadBoundsChanged();
    void restLineCountChanged();
    void restTopClearanceChanged();
    void scaleTicksShownChanged();
    void textScaleChanged();
    void readoutColorsChanged();
    void floorColorChanged();
    void restLineColorChanged();
    void markerSecondsChanged();
    void markerXChanged();
    void gridEnabledChanged();
    void analysisFftSizeChanged();
    void frequencyCapChanged();
    void viewFilledChanged();
    void canvasCurrentChanged();
    void showTimeLabelsChanged();
    void crosshairSharedXChanged();
    void crosshairHoverChanged(double x);
    void channelMutedChanged();
    void playheadVisibleChanged();
    void groundAtRestChanged();
    void seekRequested(double seconds);
    void zoomLevelChanged();
    void zoomEnabledChanged();
    void stretchShortTracksChanged();
    void defaultZoomLevelChanged();
    void maximumZoomLevelChanged();
    void visibleRangeChanged();
    void zoomRequested(double newZoomLevel);
    void zoomResetRequested();
    void backendZoomRequested(float zoomLevel);
    void spectrogramWidthChanged(int width);
    void viewFollowChanged();
    // The view the user moved follows the playhead again in the same track
    // (see SpectrogramViewFollow::followingAgain), where it showed
    // `fromStartSeconds` to `fromEndSeconds`: told after visibleRangeChanged
    // tells where it is now, before the frame that shows it. That is before
    // detachedChanged, in the order WaveformEditorItem tells them, unless a
    // jump keeps the frame before until the new view's canvas lands; not at
    // all if the view moved again before then, or never moved.
    void followedAgain(double fromStartSeconds, double fromEndSeconds);
    void detachedChanged();
    void showsMovedViewChanged();
    void panningChanged();
    void panPressedChanged();
    // A wheel zoomed the plot at `scenePosition`: the pointer acted there,
    // as when it moves, though it rests where it is.
    void wheelZoomed(QPointF scenePosition);
    void pointerOnChanged();

protected:
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData &value) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void hoverEnterEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseUngrabEvent() override;
    void wheelEvent(QWheelEvent *event) override;
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *data) override;
    void releaseResources() override;

private:
    static constexpr int kGradientTableSize = 2048;
    // The columns of a canvas texture tile for the software renderer, whose
    // textures cannot be updated in place: each is made again when one of
    // its columns changes.
    static constexpr int kCanvasTileWidth = 64;

    // The track columns that centered mode shows: the playhead in the
    // middle, unless that would show past either end of the track, or the
    // whole track when it nearly fits. The decoder models this view
    // (src/analysis/centered_view.rs); both are tested against
    // src/analysis/fixtures/centered-view.txt.
    struct CenteredDisplayRange {
        qint64 left{0};
        qint64 right{-1};
        bool decodedTailLooksFinal{false};
        // A view the user moved, on the whole pixels of the canvases' grid
        // its anchor puts it on rather than held at an end of the track,
        // and where its column `left` starts, 0 or left of it.
        bool placed{false};
        double drawX{0.0};
    };
    static CenteredDisplayRange centeredDisplayRange(
        qint64 nowCol,
        int visibleWindowCols,
        qint64 maxColCount,
        qint64 estimateCount,
        double columnsPerSecond);
    // The view a centered frame shows with the playhead at `positionSeconds`:
    // centeredDisplayRange, held at the canvas's range while that is about
    // the same, so that the view does not jitter. The paint draws it, and a
    // click seeks to where it shows.
    struct CenteredView {
        qint64 left{0};
        qint64 right{-1};
        bool decodedTailLooksFinal{false};
        // Whether it scrolls under the playhead, by part of a column.
        bool scrolls{false};
        // Where display column `left` starts, in canvas pixels.
        double drawX{0.0};
        // How far into its canvas's first pixel column `left` starts, on
        // the canvases' grid (gridSubpixelOffset) in a view that moves by
        // part of a pixel, so that its canvas moves with it by whole pixels:
        // in one that scrolls, from the pixel the column starts in, and in
        // one the user moved, from its first pixel on screen, which it
        // starts left of (drawX, 0 or less). 0 in one that stays still from
        // its first column, as at an end of the track.
        double canvasOffset{0.0};
    };
    // The track's columns as a centered view reckons them: the session's
    // end once it is known, where the decoder's views end too, and else
    // the column estimate (`end`, 0 if neither is known). Until the
    // columns decoded reach a known end, they say nothing of where the
    // track ends, and maxColCount is 0: the view's end-of-decode clamp is
    // for the estimate's overshoot.
    struct CenteredColumns {
        qint64 maxColCount{0};
        qint64 end{0};
        bool endKnown{false};
    };
    CenteredColumns centeredColumnsLocked() const;
    // centeredDisplayRange of a view placed as `follow` places it with the
    // playhead at `positionSeconds`: around the playhead, where the user
    // moved it, or gliding back from there; see SpectrogramViewFollow. A
    // view the user moved is on whole pixels of `canvasZoom`.
    static CenteredDisplayRange followedDisplayRange(
        const SpectrogramViewFollow::Snapshot &follow,
        double positionSeconds,
        int canvasWidth,
        qint64 maxColCount,
        qint64 estimateCount,
        double columnsPerSecond,
        double canvasZoom);
    SpectrogramViewFollow::Snapshot followSnapshotLocked() const;
    // How a centered view is placed with the playhead at positionSeconds;
    // a rolling one follows the playhead.
    ViewFollow::State followStateLocked(double positionSeconds) const;
    // Whether the centered view does not follow the playhead now: the user
    // moved it, or it glides back from there.
    bool viewMovedLocked() const {
        return followSnapshotLocked().state.mode != ViewFollow::Mode::Playhead;
    }
    // The view the zoom asked for shows this many seconds of the track, of
    // `endSeconds`, or the whole track; 0 seconds while unknown. Its edge is
    // the last of its columns the playhead is drawn on.
    struct FollowGeometry {
        double spanSeconds{0.0};
        ViewFollow::Edge edge;
        double endSeconds{0.0};
        bool wholeTrack{false};
    };
    FollowGeometry followGeometryLocked() const;
    // The centered view the zoom asked for, as it shows: the zoom's preview
    // while its data has not come, with the playhead at `positionSeconds`:
    // its left column, its columns, their rate and canvas pixels each, and
    // the track's columns. Not valid without columns.
    struct RequestedView {
        bool valid{false};
        qint64 left{0};
        qint64 windowColumns{0};
        double columnsPerSecond{0.0};
        double canvasZoom{1.0};
        qint64 estimateCount{0};
        // Where column `left` starts, in canvas pixels: left of 0 in a view
        // the user moved (CenteredView::drawX), or else 0.
        double drawX{0.0};
        // The furthest left it goes, as the view is held at the track's
        // end: its estimate, or the decoded end once that looks final.
        qint64 lastLeft{0};
    };
    RequestedView requestedViewLocked(double positionSeconds) const;
    // Tells the view's follow of the view's width, the track's length and
    // where the playhead is, which may begin or end a glide back.
    void reportFollowGeometry();
    // A lane, or the follow, moved the view: a frame for it.
    void followChanged();
    // The shared view follows the playhead again: where it is now, first.
    void viewFollowFollowingAgain(bool sameTrack);
    // showsMovedView from m_followedAgainFrom, told as it changes.
    void updateShowsMovedView();
    // The plot asked to seek to `seconds`; see SpectrogramViewFollow.
    void noteOwnSeek(double seconds);
    // The fastest autoscroll moves the view, in seconds of the track a
    // second, whatever its width: the analysis decodes the view where it
    // goes, with the columns still to come drawn as missing meanwhile. It
    // throttles none of ViewAutoscroll::kEdgeViewsPerSecond at the default
    // zoom for a view up to 50 s wide, a plot of about 2,150 px, and the
    // centered decode of a 44.1 kHz stereo FLAC or MP3 file kept every
    // column of a view scrolling at this pace on a desktop CPU, and lagged
    // only from about 250 s a second on.
    static constexpr double kAutoscrollMaxSecondsPerSecond = 200.0;
    // Autoscroll, the plot's second way to move a centered view, beside the
    // middle-drag: a middle click that did not drag, at `position`, starts
    // it on a centered view that does not show the whole track, which it
    // detaches where it is. A rolling view stays live.
    void setPanPressed(bool pressed);
    void startAutoscroll(QPointF position);
    // Moves the detached view by `viewsPerSecond` of its width a second for
    // `seconds`, up to kAutoscrollMaxSecondsPerSecond and held within the
    // track: whether it moved.
    bool autoscrollBy(double viewsPerSecond, double seconds);
    // Autoscroll stopped: the view arms its re-attach point, as at the end
    // of a drag.
    void autoscrollStopped();
    qint64 autoscrollNowNs() const;
    // The time a centered view shows at logical x, or -1 without columns.
    double viewSecondsAtLocked(double x) const;
    CenteredView centeredViewLocked(
        double positionSeconds,
        int canvasWidth,
        int canvasHeight,
        double canvasZoom,
        double columnsPerSecond,
        qint64 frameNs = -1) const;

    void rebuildPalette();
    void invalidateMapping();
    void ensureMapping(int height);
    void invalidateCanvas();
    void ensureCanvas(int width, int height);
    bool reanchorRollingEpochForCurrentDataLocked(
        std::chrono::steady_clock::time_point now);
    void renumberRingForRollingHistoryLocked();
    void updateCanvasFillReadinessLocked();
    // Whether a centered zoom out's older picture stands in for the whole
    // of `view`, as far as the track goes, and has to stay: until the ring
    // holds all of the view, which then replaces it in one frame.
    bool zoomOutWaitsForViewLocked(const CenteredView &view, const CenteredColumns &columns,
        double columnsPerSecond) const;
    // Whether the ring holds every column of the current track from
    // firstColumn to lastColumn.
    bool ringHoldsColumnsLocked(qint64 firstColumn, qint64 lastColumn) const;
    // keptColumnsRoom: when the session's columns are the ring's (see
    // ringMatchesFormatLocked), the capacity the ring takes for them; the
    // ring of a centered view keeps those the session has room for
    // (keepRingColumnsFromLocked). 0 keeps none.
    void applyPrecomputedResetLocked(
        int startIndex,
        int bins,
        quint64 trackToken,
        quint64 generation,
        bool clearHistoryOnReset,
        int hopSize,
        bool byColumn,
        int keptColumnsRoom);
    // The ring's capacity for the columns of a session decoding for
    // sessionWidth: the view, and what the session decodes ahead.
    int ringCapacityForLocked(
        int sessionWidth, int sampleRate, int hopSize, int bins, int channelCount) const;
    // Whether the ring's columns are a centered session's of trackToken,
    // each where its column puts it.
    bool ringColumnsAddressedForLocked(quint64 trackToken) const;
    // Whether columns from a new session can share the ring's time
    // grid, channel layout and frequency mapping.
    bool ringMatchesFormatLocked(int bins, int channelCount,
        int hopSize, int sampleRate, int fftSize) const;
    // Keeps the ring's columns of trackToken that a session from column
    // startIndex has room for, `room` columns, or the ring's capacity if
    // more, numbered for it, and drops the rest; each stays in its slot.
    // Returns whether any is kept.
    bool keepRingColumnsFromLocked(qint64 startIndex, quint64 trackToken, qint64 room);
    // Whether a session reset of trackToken, hopSize frames a column, is
    // the backend's restart for the zoom being waited for: at the hop of
    // the zoom asked for or of one sent to the backend since, of the track
    // the zoom was asked of or the one it goes on in gaplessly, with the
    // clock's playback unbroken since (its epoch). Only then is what the
    // view showed before it of the times the reset's columns are.
    bool resetRestartsForZoomLocked(quint64 trackToken, int hopSize) const;
    qint64 currentRollingDisplayRightLocked(std::chrono::steady_clock::time_point now) const;
    void truncateRollingTailLocked(qint64 newWriteSeq);
    double currentRenderPositionSecondsLocked(std::chrono::steady_clock::time_point now) const;
    // The track seconds the shown position has moved on continuously up to
    // `now`: a pause adds nothing, and nor does a jump, such as a seek.
    double playbackTravelSecondsLocked(std::chrono::steady_clock::time_point now) const;
    // Counts the travel up to `now`; done before the shown position changes
    // course, so that the new course does not count the time before it.
    void foldPlaybackTravelLocked(std::chrono::steady_clock::time_point now);
    bool positionHeldLocked(qint64 nowNs) const;
    void clockStateChanged();
    void holdPositionLocked(
        const PlaybackClockState &trajectory,
        double offset,
        std::chrono::steady_clock::time_point now);
    void releasePositionHoldLocked(std::chrono::steady_clock::time_point now);
    void continueGaplessLocked(std::chrono::steady_clock::time_point now);
    // A chunk of feedPrecomputedChunk, kept with its own copy of the data.
    struct PrecomputedChunk {
        QByteArray data;
        int bins{0};
        int channelIndex{0};
        int columns{0};
        int startIndex{0};
        int totalEstimate{0};
        int sampleRate{0};
        int hopSize{0};
        bool complete{false};
        bool bufferReset{false};
        quint64 trackToken{0};
        bool clearHistoryOnReset{false};
        quint64 generation{0};
        int sessionWidth{0};
        int fftSize{0};
        quint64 trackFrames{0};
        int endColumn{0};
        bool placedByColumn{false};
        quint64 replacesToken{0};
    };
    // What feedPrecomputedChunk does with a chunk that does not wait for a
    // centered successor's start.
    void applyPrecomputedChunk(const PrecomputedChunk &chunk);
    // The columns of the tokens from `from` to `to`, and what is drawn of
    // them, are `to`'s from now on (feedPrecomputedChunk's replacesToken),
    // while they are this view's track's; otherwise nothing changes. True
    // where that also reset the zoom to the default, whose signals the
    // caller emits once it unlocks.
    bool handOverColumnsLocked(quint64 from, quint64 to);
    // Whether a centered view that changes from the clock's `previous`
    // track to `next` goes on showing the previous track until `next`
    // starts, at `startNs`: a gapless successor, or a Repeat-One replay,
    // that the engine reports while the previous track still plays.
    bool centeredSuccessorLeadsLocked(const PlaybackClockState &previous,
        const PlaybackClockState &next, qint64 nowNs, qint64 *startNs) const;
    // Keeps `chunk` for the successor until its start, if the view waits
    // for it; applies the columns kept for it first if it has started.
    // Returns whether the chunk was kept.
    bool keepCenteredSuccessorChunk(const PrecomputedChunk &chunk);
    // The successor starts in the view now: the playhead follows the clock,
    // and the successor's columns kept until now are applied, in the order
    // they came.
    void startCenteredSuccessor();
    // As startCenteredSuccessor, once its start has come.
    void startCenteredSuccessorIfDue();
    // Forgets the successor's columns kept, as a clear of the columns would
    // have removed them.
    void dropCenteredSuccessorLocked();
    // How far into its first pixel column displayLeft starts on the one
    // grid of pixels from display column 0 that a canvas at canvasZoom has
    // when it moves by part of a pixel: such a canvas moves by whole
    // pixels, and one rasterized for its view has its pixels there too.
    // From the view's first column, a rasterization drew every column of a
    // fractional zoom up to a device pixel off the canvas it replaced
    // (#863).
    static double gridSubpixelOffset(qint64 displayLeft, double canvasZoom);
    // At canvasZoom pixels a column, or else the canvas's zoom, of the
    // ring's columns from heldLeft to heldRight; any others are missing.
    // Column displayLeft starts `subpixelOffset` into the first pixel.
    std::shared_ptr<SpectrogramRasterJob> makeRasterJobLocked(
        int width,
        int height,
        qint64 displayLeft,
        qint64 displayRight,
        bool rollingMode,
        double subpixelOffset,
        double canvasZoom = 0.0,
        qint64 heldLeft = std::numeric_limits<qint64>::min(),
        qint64 heldRight = std::numeric_limits<qint64>::max());
    static std::shared_ptr<SpectrogramRasterResult> rasterize(
        const SpectrogramRasterJob &job,
        const std::atomic<quint64> *latestSerial = nullptr);
    void requestPrecomputedRasterLocked(
        int width,
        int height,
        qint64 displayLeft,
        qint64 displayRight,
        bool rollingMode,
        double subpixelOffset);
    bool pendingRasterOutdatedLocked(
        int width,
        int height,
        qint64 displayLeft,
        qint64 displayRight,
        bool rollingMode) const;
    void cancelPendingRasterLocked();
    // Keeps the canvas, which one with columns missing replaces, as the
    // backdrop, unless it has columns missing too and there is one.
    void keepCanvasAsBackdropLocked(const SpectrogramRasterTarget &replacement);
    void dropBackdropLocked();
    void dropReserveLocked();
    // Drops both, and the reserve being drawn: their times are not the
    // view's any more.
    void invalidateBackdropLocked();
    // Keeps the ring's columns the canvas was drawn from, as a zoom's
    // session replaces them, for the crosshair's level while the zoom's
    // preview shows that canvas (m_shownColumns).
    void keepShownColumnsLocked();
    // The kept column at `seconds`, counted as the stream origin's are, or
    // null without one.
    const quint8 *shownColumnLocked(double seconds) const;
    // Draws the ring's columns from `seconds` to `endSeconds`, at most
    // `pixelsPerSecond` canvas pixels a second and `width` wide, on a
    // worker, for the reserve.
    void requestReserveLocked(double seconds, double endSeconds, double pixelsPerSecond,
        int width, int height, bool rollingMode);
    // Before a zoom's session clears the ring: its columns around the
    // canvas's view, for the reserve.
    void reserveRingBeforeResetLocked();
    void installReserve(const std::shared_ptr<SpectrogramRasterResult> &result);
    // Whether the canvas, as it is, shows every column of the view from
    // displayLeft to displayRight, canvasZoom pixels a column, cw wide.
    bool canvasShowsWholeViewLocked(
        qint64 displayLeft, qint64 displayRight, bool rollingMode, double canvasZoom, int cw) const;
    void installRasterResult(const std::shared_ptr<SpectrogramRasterResult> &result);
    bool installRasterResultLocked(const SpectrogramRasterResult &result);
    void drawCenteredColumnsInPlaceLocked(
        qint64 firstColumn, qint64 lastColumn, double effectiveZoom);
    const quint8 *ringColumnLocked(qint64 displayIndex, bool rollingMode) const;
    void markCanvasStaleLocked();
    SpectrogramZoomPreview staleCanvasAlignmentLocked(
        double canvasDrawX,
        int canvasPixels,
        double viewWidth,
        double viewDrawX,
        qint64 displayLeft,
        bool rollingMode,
        double canvasViewZoom,
        double columnsPerSecond) const;
    int maxSyncAppendPixelsLocked(
        int canvasWidth, double canvasZoom, std::chrono::steady_clock::time_point now) const;
    // What a frame does to the canvas, in updatePaintNode, and what
    // nextFrameRangeLocked foresees of it: nothing, move it on in place
    // (advancePrecomputedCanvasLocked), or ask for its rasterization.
    enum class CanvasStep { None, Advance, Rasterize };
    // With `onlyCheck`, it only asks whether the canvas would move on;
    // without, it moves it on.
    CanvasStep canvasStepLocked(int width, int height, qint64 displayLeft, qint64 displayRight,
        bool rollingMode, double canvasOffset, std::chrono::steady_clock::time_point now,
        bool onlyCheck);
    // A rolling view's display columns, up to the playhead's `nowColumn`.
    std::pair<qint64, qint64> rollingDisplayRangeLocked(
        int nowColumn, int canvasWidth, double canvasZoom) const;
    // The track's column a rolling view at `positionSeconds` starts at.
    double rollingLeftColumnLocked(
        double positionSeconds, double columnsPerSecond, int canvasWidth, double canvasZoom) const;
    // Whether a zoom fill keeps the canvas on screen as it is.
    bool canvasFrozenLocked() const;
    // Whether the canvas is the view's, with a rasterization pending or not.
    bool canvasIsViewLocked(bool rasterPending, int width, int height, bool rollingMode,
        double canvasZoom, double columnsPerSecond) const;
    // Whether the next frame draws the canvas as the view's and asks for no
    // other: canvasIsViewLocked, and no rasterization from canvasStepLocked,
    // for the view as the frame reckons it.
    bool nextFrameShowsCanvasAsViewLocked();
    // How a frame shows its canvas, drawn at `canvasDrawX`: as the zoom's
    // preview (`zoomPreviewShown`), aligned to a view it is not of, or at
    // the frame's scale; not active if as it is.
    SpectrogramZoomPreview canvasPreviewLocked(bool zoomPreviewWanted, bool canvasIsView,
        double canvasDrawX, int drawCols, int width, double drawX, qint64 displayLeft,
        bool rollingMode, double canvasZoom, double columnsPerSecond, double positionSeconds,
        double scale, bool *zoomPreviewShown) const;
    // Whether a centered frame keeps the one before it (m_shownFrame): a
    // jump its canvas cannot follow, until the new view's canvas lands.
    bool holdsShownFrameLocked(bool hasCanvas, bool canvasIsView, bool previewActive,
        bool rollingMode, int width, int height, double canvasZoom, qint64 displayLeft) const;
    // The canvas moved on to a view, its column displayLeft
    // `subpixelOffset` into its first pixel, where that keeps its pixels
    // on whole pixels: the pixels it uncovers drawn, the rest kept. With
    // `onlyCheck`, only whether it would be, the canvas left as it is.
    bool advancePrecomputedCanvasLocked(
        qint64 displayLeft,
        qint64 displayRight,
        bool rollingMode,
        std::chrono::steady_clock::time_point now,
        double subpixelOffset,
        bool onlyCheck = false);
    // A centered canvas moved back to a view that starts left of it, as a
    // pan back moves it: the pixels it uncovers drawn, the rest kept.
    bool retreatPrecomputedCanvasLocked(
        qint64 displayLeft,
        qint64 displayRight,
        std::chrono::steady_clock::time_point now,
        double subpixelOffset,
        bool onlyCheck = false);
    void drawPrecomputedColumnAtLocked(
        int x,
        qint64 displayIndex,
        bool rollingMode,
        const SpectrogramProjection &projection);
    // Canvas pixels firstPixel to endPixel - 1 of the view from display
    // column displayLeft, into canvas columns from firstCanvasX on, wrapping.
    // The canvas has scrolled subpixelOffset pixels past that column.
    void drawPrecomputedPixelsLocked(
        int firstCanvasX,
        int firstPixel,
        int endPixel,
        double subpixelOffset,
        qint64 displayLeft,
        qint64 displayRight,
        bool rollingMode,
        double canvasZoom,
        const SpectrogramProjection &projection);
    int ringSlotForDisplayIndexLocked(
        qint64 displayIndex,
        bool rollingMode) const;
    std::array<quint8, 256> buildPrecomputedDbRemapLocked() const;
    // For `height` rows, or the canvas's height by default.
    std::shared_ptr<const SpectrogramProjection> precomputedProjectionLocked(int height = -1) const;
    mutable std::shared_ptr<const SpectrogramProjection> m_precomputedProjection;
    void rebuildCanvasFromColumns();
    void drawColumnAt(int x, const std::vector<quint8> &col);
    void resizeCanvasDamageLocked();
    void markCanvasColumnDirtyLocked(int x);
    void markCanvasDirtyLocked();
    // What of the canvas the scene node is to upload: the columns changed
    // since the last frame took them, or all of it. With a tileWidth, the
    // whole tiles of that many columns they are in; with 0, those columns.
    SpectrogramCanvasUpload takeCanvasUploadLocked(int tileWidth, bool all);
    void updateOverlayImageLocked();
    void updateCrosshairOverlayLocked(
        int width, int height,
        qint64 displayLeft, bool rollingMode,
        double columnsPerSecond, double drawX);
    // Hands the readout laid out to the GUI thread, if it changed.
    void publishCrosshairReadoutLocked(const QString &readout);
    // The width of the widest frequency and level the readout shows, in its
    // font for the top frequency of the band (see CrosshairReadout::plateRects).
    int crosshairWidestValueWidthLocked();
    // A middle-drag moved the pointer to `pointer`: the crosshair follows it
    // in every lane, as in a hover.
    void moveDraggedCrosshair(QPointF pointer);
    // Ends the pan, if one is under way, and tells panning.
    void endPan();
    // The time in its own track of `continuousTime` on the view's
    // timeline, or NaN where it is in no track the view knows.
    double crosshairTrackTimeLocked(double continuousTime) const;
    void setReadoutColor(QColor CrosshairReadout::Colors::*member, const QColor &value);
    // The device column (or row) of `logical`, clamped to the overlay.
    int crosshairDeviceColumnLocked(double logical, int devicePixelCount) const;
    // Names the layout's images' textures, at the canvas scale.
    void nameOverlayImagesLocked(SpectrogramOverlayLayout &layout) const;
    void updateFreqGridOverlayLocked(int width, int height);
    // How far below the lane's top the frequency scale's labels start, in
    // logical pixels.
    int frequencyScaleTopClearanceLocked() const;
    int frequencyScaleShortLaneTopClearanceLocked() const;
    // The logical pixels from the plot's right edge to a frequency label's
    // end: its tick's 4 px and the gap, or as far without the tick.
    int frequencyScaleLabelGapLocked() const;
    // The lane at rest, without columns: faint lines across it, evenly
    // spaced, or with the scale shown at each of its ticks, where a session
    // at the analysis's settings and the lane's rate will put them, and
    // its labels there too.
    void updateRestGridOverlayLocked(int width, int height);
    // Whether the frame shows every column of the view that there is.
    bool viewShownWholeLocked(qint64 displayLeft, qint64 displayRight, bool rollingMode,
        double canvasZoom, int cw, qint64 displaySeq, int visibleWindowCols) const;
    // Sets whether the lane has shown its whole view since its columns
    // came, from either thread, and tells the GUI thread when it changes.
    void publishViewFilledLocked(bool filled);
    void publishCanvasCurrentLocked(bool current);
    void setColumnsShown(bool shown);
    // A zoom's preview's time mapping, which the time scale is laid out on
    // while the preview shows: the continuous time at device pixel 0 of the
    // layout, and its device pixels a second.
    struct TimeGridPreviewMapping {
        double leftSeconds{0.0};
        double devicePixelsPerSecond{0.0};
    };
    // Lays the time scale out on the view's columns, or on `preview`.
    void updateTimeGridOverlayLocked(
        int width, int height, int padding,
        qint64 displayLeft,
        bool rollingMode, double columnsPerSecond, double drawX,
        const TimeGridPreviewMapping *preview = nullptr);
    double effectiveZoomLocked() const;
    // The same for data `hop` samples apart drawn at `renderZoom`
    // (ferrous_ffi_spectrogram_effective_zoom); `renderZoom` until a hop
    // is known.
    double effectiveZoomForHopLocked(int hop, double renderZoom) const;
    // The session's column hop at zoom 1, in samples: what zoom levels
    // are relative to, for the rate of the session's data.
    double referenceHopLocked() const;
    // Logical pixels a second of audio is wide at the render zoom; 0 until
    // a rate is known.
    double currentPixelsPerSecondLocked() const;
    // Canvas pixels per display column.
    double canvasZoomLocked() const;
    // The same for data `hop` samples apart drawn at `renderZoom`: the
    // effective zoom, then the canvas's scale. In the other order its
    // rounding can differ, and with it the columns a view shows.
    double canvasZoomForHopLocked(int hop, double renderZoom) const;
    int canvasWidthLocked() const;
    int canvasHeightLocked() const;
    // The window's device pixel ratio, or the current one without a window.
    double windowDevicePixelRatio() const;
    void applyCanvasScaleLocked(double scale);
    std::optional<double> minimumZoomLevelLocked() const;
    double maximumZoomLevelLocked() const;
    quint64 trackFramesLocked() const;
    // The zoom at which the track's columns fill the view
    // (ferrous_ffi_spectrogram_fit_zoom), of the frames its data tells or
    // else the clock's duration of the same track; below 0 while its length,
    // rate, FFT size or the width is unknown.
    double fitZoomLocked() const;
    // Brings the default zoom up to date; true if it changed. While the
    // track's length is unknown, it stays, unless the data is of a new track
    // (`trackChanged`), whose default is 1 until its length is known.
    bool refreshDefaultZoomLocked(bool trackChanged);
    // The column hop of the default zoom's data, and the zoom it is drawn
    // at, for audio at `sampleRate` (the data's rate if 0): the reference
    // hop and 1 at zoom 1.
    int defaultZoomHopLocked(int sampleRate) const;
    double defaultRenderZoomLocked(int sampleRate) const;
    // A track change's reset of the zoom to the default: until the data at
    // its hop arrives, the data on hand is drawn as if it were.
    void resetZoomToDefaultLocked();
    // Tells of a new default zoom, and brings a zoom deeper than the new
    // limit back within it. Without the state locked.
    void publishDefaultZoomChange();
    double backendZoomForRequestLocked() const;
    int columnHopForZoomLocked(double zoom) const;
    double renderZoomForZoomLocked(double zoom) const;
    // The zoom data hop samples apart is drawn at when zoom was asked for
    // (ferrous_ffi_spectrogram_render_zoom).
    double renderZoomForHopLocked(int hop, double zoom) const;
    bool zoomPreviewWantedLocked() const;
    // The centered view that the data for the requested zoom will show, as
    // the zoom preview places it before that data arrives, in canvas pixels
    // `width` wide (for a file that does not tell its length, once its
    // session has decoded the end):
    // canvas pixels per column, the window's columns, the range shown and
    // the column the playhead is in. Not valid until the requested zoom's
    // hop and the columns a second are known.
    struct ZoomTargetView {
        bool valid{false};
        double canvasZoom{0.0};
        int windowColumns{0};
        CenteredDisplayRange range;
        qint64 playheadColumn{0};
        // The columns of the track, and a second, at the requested zoom.
        qint64 estimateCount{0};
        double columnsPerSecond{0.0};
        // As RequestedView::lastLeft.
        qint64 lastLeft{0};
    };
    // The time a zoom preview scales the canvas about: the playhead, or the
    // anchor of a view the user moved.
    double zoomPreviewPivotSecondsLocked(double positionSeconds, bool rollingMode) const;
    ZoomTargetView centeredZoomTargetLocked(
        int width,
        double positionSeconds,
        double columnsPerSecond) const;
    SpectrogramZoomPreview zoomPreviewLocked(
        int width,
        double positionSeconds,
        double drawX,
        bool rollingMode,
        double columnsPerSecond) const;
    double pixelToFrequencyHzLocked(int pixelY, int viewHeight) const;
    int frequencyToPixelYLocked(double freqHz, int viewHeight) const;
    // The width of a bin, in Hz, of the columns the mapping is for.
    double binHzLocked() const;
    // The frequency of the top bin those columns hold: Nyquist, or with the
    // frequency cap, the cap.
    double topFrequencyHzLocked() const;
    // Whether the ring's columns have the bin count the projection reads:
    // the rasterizers draw ring columns only then.
    bool ringMatchesProjectionLocked() const;
    std::vector<quint8> rowToIntensity(const QVariantList &row) const;
    void bindWindowFpsTracking(QQuickWindow *window);
    void handleWindowAfterAnimating();
    // Asks for the next frame of playback, now or once it would differ
    // from the last one. `swapped` as a frame of the window has just been
    // swapped: then a frame due by the window's next one is asked for now
    // (see PlaybackFrameScheduler::framesUntilShown).
    void schedulePlaybackFrame(bool swapped = false);
    // Takes the refresh rate of the window's screen, as the window moves
    // to another screen or the screen's rate changes.
    void updateRefreshRate();
    void requestPlaybackFrame() override;
    // Asks the window for its next frame, without drawing the pane again.
    void requestWindowFrame();
    void cancelPlaybackFrame();
    // Whether anyone would see a frame of playback: the item is visible,
    // and its window, if it has one, is on screen (see WindowPresence).
    // Playback frames are only asked for then.
    bool showsPlaybackFrames() const;
    // Its window came on screen or left it.
    void windowPresenceChanged();
    // The part of the track a frame at `now` shows, as visibleStartSeconds
    // and visibleEndSeconds give it: where updatePaintNode, through the
    // same functions, would place it, before the frame draws it. The zoom's
    // preview while it shows, the frame before while a jump holds it until
    // its canvas lands, centeredViewLocked in centered mode, and the
    // playhead at the right edge in rolling mode; `holdsFrame` tells
    // whether it is the frame before. It only asks whether the canvas would
    // move on in place, and changes nothing.
    std::pair<double, double> nextFrameRangeLocked(
        std::chrono::steady_clock::time_point now, bool *holdsFrame = nullptr);
    // The part of the track from `leftColumn`, the track's column the view
    // starts at, a canvas wide; and the zoom preview's, which places
    // `anchorSeconds` at `anchorX` logical pixels, at `pixelsPerSecond`.
    std::pair<double, double> columnsRangeLocked(
        double leftColumn, int canvasWidth, double canvasZoom, double columnsPerSecond) const;
    std::pair<double, double> previewRangeLocked(
        double anchorSeconds, double anchorX, double pixelsPerSecond) const;
    // Follows visibleStartSeconds and visibleEndSeconds on the GUI thread,
    // before each frame of the window and as the view follows again, for a
    // frame at `now`.
    void publishVisibleRange(std::chrono::steady_clock::time_point now);
    void publishVisibleRange() { publishVisibleRange(m_now()); }
    // On the GUI thread, before each frame of the window is synchronized:
    // reads the frame's time once (m_frameNow), and publishes the range the
    // frame shows at that time, which its paint then draws.
    void prepareFrame();
    void releaseStorageLocked();
    // What a data chunk could change of a frame besides its columns.
    struct ShownDataState {
        int totalColumnsEstimate{0};
        int endColumn{0};
        bool tailLooksFinal{false};
        bool ready{false};
        bool canvasDirty{false};
        quint64 trackToken{0};
        quint64 ringGeneration{0};
        qint64 rollingEpoch{0};
        int hopSize{0};
        int sampleRateHz{0};
        int binsPerColumn{0};
        int fftSize{0};
        bool zoomFillActive{false};
        bool awaitingZoomData{false};
        bool resetPending{false};
        bool operator==(const ShownDataState &) const = default;
    };
    ShownDataState shownDataStateLocked() const;
    // Whether columns written from ring sequence firstSeq, track columns
    // from firstColumn, leave the last frame as it is, so that it need not
    // be drawn again before its own next change. maxColumnBefore is the
    // last decoded column before them.
    bool chunkLeavesLastFrameLocked(const ShownDataState &before,
        qint64 firstSeq,
        qint64 firstColumn,
        qint64 maxColumnBefore) const;
    // The window's scheduler, or the item's own outside a window.
    PlaybackFrameScheduler *frameScheduler();
    // How long until the last frame would change, in nanoseconds from
    // nowNs: zero for now, or -1 for not while the clock keeps its course.
    qint64 playbackFrameDelayNsLocked(qint64 nowNs) const;
    void updateFpsEstimateLocked();
    void resetFpsEstimateLocked();
    double targetRowsPerSecondLocked() const;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    void resetSeekProfileLocked();
    void maybeStartSeekProfileLocked(qint64 nowMs);
    void noteSeekProfileFrameLocked(qint64 nowMs, double elapsedSeconds, bool pending, bool advanced);
    void finalizeSeekProfileLocked(qint64 nowMs, const char *reason);
    QVariantMap debugSeekProfileStateLocked() const;
    void resetSmoothnessProfileLocked();
    void maybeStartSmoothnessProfileLocked(qint64 nowMs);
    void noteSmoothnessProfileFrameLocked(qint64 nowMs, double elapsedSeconds, bool pending, bool advanced);
    void noteSmoothnessAdvanceFallbackLocked(double effectiveZoom);
    void noteSmoothnessPaintLocked(double paintMs);
    void finalizeSmoothnessProfileLocked(qint64 nowMs, const char *reason);
    QVariantMap debugSmoothnessProfileStateLocked() const;
#endif

    double m_dbRange{132.0};
    bool m_logScale{false};
    // The rate the frequency mapping, grid and crosshair use: the analysis
    // session's once it is known, else playback's.
    int m_sampleRateHz{48000};
    // Playback's latest rate, from the sampleRateHz property. A decoder can
    // fall back to another rate for single frames; the session's columns
    // keep theirs, so this only stands in until a session rate is known.
    int m_playbackSampleRateHz{48000};
    int m_maxColumns{640};
    int m_binsPerColumn{0};
    // The FFT size of the columns the mapping is for, or 0 when their bins
    // are the whole spectrum of a (m_binsPerColumn - 1) × 2 point FFT.
    int m_fftSize{0};

    std::array<QRgb, kGradientTableSize> m_palette32{};
    std::array<QRgb, kGradientTableSize> m_palette32Gray{};
    bool m_channelMuted{false};
    bool m_playheadVisible{true};
    bool m_groundAtRest{false};
    std::vector<int> m_iToBin;
    int m_mappingHeight{-1};
    int m_lowResEnd{0};

    // The canvas and the overlays are in device pixels: this many to a
    // logical pixel. The time axis stays in logical pixels, so a display
    // column at a zoom is this many times as many canvas pixels.
    double m_canvasScale{1.0};
    QImage m_canvas;
    bool m_canvasDirty{true};
    QImage m_overlayImage;
    bool m_overlayDirty{true};
    int m_canvasWriteX{0};
    int m_canvasFilledCols{0};
    std::deque<std::vector<quint8>> m_columns;
    SpectrogramCanvasDamage m_canvasDamage;
    // Copies a rasterization made of the canvas it delivered, for the render
    // thread to upload instead of copying the canvas itself: of tiles
    // m_rasterTileWidth columns wide, a tile drawn into since then being
    // copied again; or, for a width of 0, one copy of all of it, which the
    // columns drawn into since then are uploaded over.
    QVector<QImage> m_rasterTiles;
    int m_rasterTileWidth{0};
    // The columns of the scene graph's canvas texture tiles, for the copies
    // rasterizations make: 0 when it updates one texture in place.
    int m_sceneTileWidth{0};
    // The largest canvas texture to make, below OpenGL's limit; for tests,
    // 0 for that limit.
    int m_canvasTextureSizeLimit{0};
    // What the scene node drawn last did, for tests of windows that draw it.
    SpectrogramSceneStatistics m_lastSceneStatistics;
    // The rasterization that will replace the canvas: its target, and its
    // serial, which only its result carries. The canvas stays on screen,
    // aligned to the view, until the result arrives.
    std::shared_ptr<SpectrogramRasterMailbox> m_rasterMailbox;
    quint64 m_rasterSerial{0};
    bool m_rasterPending{false};
    SpectrogramRasterTarget m_rasterTarget;
    // The canvas being replaced was on screen through the zoom preview,
    // which goes on until its replacement arrives.
    bool m_rasterHoldsZoomPreview{false};
    bool m_zoomPreviewWantedLastFrame{false};
    // What the canvas's projection is: a backdrop of it stands in only for
    // a canvas of the same.
    std::shared_ptr<const SpectrogramProjection> m_canvasProjection;
    // Whether the canvas showed every column of its view when it was last
    // known; a canvas with columns missing does not replace the backdrop.
    bool m_canvasComplete{false};
    // The backdrop and the reserve (SpectrogramBackdrop), null without
    // one, and what tells their images apart.
    SpectrogramBackdrop m_backdrop;
    SpectrogramBackdrop m_reserve;
    quint64 m_backdropSerial{0};
    // The columns a zoom's preview shows, from the ring its session
    // replaced: copies of its blocks, the slot of each display column from
    // `left` (-1 without one), how those columns are timed, and the ring
    // they are of. Empty but while a preview shows them.
    struct ShownColumns {
        SpectrogramRingStorage ring;
        std::vector<int> columnSlots;
        qint64 left{0};
        double columnsPerSecond{0.0};
        qint64 epoch{0};
        double streamOrigin{0.0};
        quint64 ringGeneration{0};
    };
    ShownColumns m_shownColumns;
    // The reserve being drawn: its serial, whether it is under way, the
    // canvas pixels a second of the zoom it was last drawn for (0 for
    // none), and the seconds last asked of it. And the validity of what is
    // drawn, which changes when its times stop being the view's.
    std::shared_ptr<SpectrogramRasterMailbox> m_reserveMailbox;
    quint64 m_reserveSerial{0};
    bool m_reservePending{false};
    double m_reserveZoomPixelsPerSecond{0.0};
    double m_reserveRequestedLeft{0.0};
    double m_reserveRequestedRight{-1.0};
    // A centered reserve was asked for seconds the ring had no columns of
    // yet, up to this one: drawn again once it has, or infinity for none.
    double m_reserveShortUntilSeconds{std::numeric_limits<double>::infinity()};
    quint64 m_backdropValidity{0};
    // What the zoom being waited for was asked of: the clock's epoch and
    // the data's track then, carried over a gapless or Repeat-One
    // continuation, and the column hops of the zooms sent to the backend
    // since.
    quint64 m_zoomClockEpoch{0};
    quint64 m_zoomTrackToken{0};
    std::vector<int> m_zoomRequestHops;
    // A rolling view's times start over at each session reset, when the
    // offset of a gapless continuation (m_gaplessPositionOffset) goes:
    // the sum of those offsets, which the layers' times are counted from,
    // and the canvas's when it was rasterized.
    double m_streamOrigin{0.0};
    double m_precomputedCanvasStreamOrigin{0.0};
    quint64 m_precomputedCanvasValidity{0};
    // Changes whenever the ring's columns are cleared or renumbered, which
    // makes a rasterization of them obsolete.
    quint64 m_ringGeneration{0};
    bool m_seedHistoryOnNextAppend{true};
    bool m_animationTickInitialized{false};
    std::chrono::steady_clock::time_point m_lastAnimationTick{};
    bool m_forceFpsOverlay{false};
    bool m_showFpsOverlay{false};
    QSizeF m_reservedCorner;
    bool m_fpsInitialized{false};
    int m_fpsValue{0};
    int m_fpsAccumFrames{0};
    double m_fpsAccumSeconds{0.0};
    std::chrono::steady_clock::time_point m_lastFrameTime{};
    bool m_profileEnabled{false};
    std::chrono::steady_clock::time_point m_profileLast{};
    std::chrono::steady_clock::time_point m_profileLastAppendSpike{};
    std::chrono::steady_clock::time_point m_profileLastFrameGapSpike{};
    std::chrono::steady_clock::time_point m_profileLastPaintSpike{};
    std::chrono::steady_clock::time_point m_profileLastWriteHeadClampSpike{};
    std::chrono::steady_clock::time_point m_profileLastAdvanceFallbackSpike{};
    quint64 m_profilePaints{0};
    double m_profilePaintMs{0.0};
    quint64 m_sceneGraphGeneration{0};
    QMetaObject::Connection m_animationTickConnection;
    QMetaObject::Connection m_frameRangeConnection;
    QMetaObject::Connection m_frameSyncedConnection;
    QMetaObject::Connection m_windowVisibilityConnection;
    QPointer<WindowPresence> m_windowPresence;
    QMetaObject::Connection m_windowPresenceConnection;

    // Its ring and canvas are released while analysis is off, and it takes
    // no columns then.
    bool m_storageReleased{false};

    // One ring for each inactive single-lane plot, never one per pair.
    std::array<std::unique_ptr<SpectrogramColumns>, 3> m_savedPlots;
    void discardSavedPlotsLocked();
    void clearPrecomputedLocked();
    bool m_awaitingWorkerReset{false};    // block data until worker's proper reset
    // The worker's reset awaited is a refill's of a centered view, which
    // kept the ring: its session places its columns by column.
    bool m_awaitingCenteredRefillReset{false};
    quint64 m_precomputedCommittedToken{0}; // token from the most recent buffer_reset
    quint64 m_precomputedSessionGeneration{0};
    quint64 m_precomputedCommittedGeneration{0};
    bool m_precomputedReady{false};
    bool m_columnsShown{false};  // GUI thread; see the columnsShown property
    // The playhead's position when the clock or the data last changed it.
    double m_positionSeconds{0.0};
    QPointer<PlaybackClock> m_clock;
    // Now on the clock playback is stamped with; tests set their own.
    std::function<std::chrono::steady_clock::time_point()> m_now{
        &std::chrono::steady_clock::now};
    // The time of the frame the window is about to synchronize, as
    // prepareFrame read it and published the frame's range for: its paint
    // draws the frame at that time, so that what it decides from the clock,
    // such as whether a jump holds the frame before, is what the range
    // shows. Until the frame's sync ends; without it, as for a paint
    // outside a window's frame, the paint reads the clock itself.
    std::optional<std::chrono::steady_clock::time_point> m_frameNow;
    QMetaObject::Connection m_clockConnection;
    // A copy of the clock's state, which the render thread evaluates.
    PlaybackClockState m_clockState;
    PlotPlaybackPosition m_plotPosition;
    ViewFollow::ScrubEdge m_scrubEdge;
    bool scrubAnimatingLocked() const { return m_clockState.scrubMoving() || m_scrubEdge.active(); }
    // The playback travel up to m_playbackTravelAt; the shown position's
    // course since then adds the rest.
    double m_playbackTravelSeconds{0.0};
    std::chrono::steady_clock::time_point m_playbackTravelAt{};
    bool m_playing{false};
    // Rolling history is in write order, so after a jump the playhead
    // goes on along m_positionHoldTrajectory (plus its offset) until the
    // worker's data for the new position arrives, or, with a deadline in
    // m_positionJumpHoldUntilNs, until then.
    bool m_positionJumpHoldActive{false};
    PlaybackClockState m_positionHoldTrajectory;
    double m_positionHoldOffset{0.0};
    qint64 m_positionJumpHoldUntilNs{0};
    std::chrono::steady_clock::time_point m_positionJumpHoldStartedAt{};
    // Where the previous track was, for a gapless continuation: the clock's
    // state before it changed tracks, and the offset it was shown with.
    PlaybackClockState m_previousTrackClockState;
    double m_previousTrackPositionOffset{0.0};
    // A centered view shows the previous track until the start of the
    // successor the clock has gone on to, in the times of m_now() (#813):
    // the engine reports a gapless successor when its stream starts, while
    // the output still plays the end of the previous track. The playhead
    // follows the previous track, held with no deadline, and the
    // successor's columns, of the token m_centeredSuccessorToken, wait in
    // m_centeredSuccessorChunks, with any that come after them. 0 when the
    // view waits for none, and kSuccessorStartUnknown while the successor's
    // columns have come before the clock tells of it: the playhead follows
    // the clock's track until it does.
    static constexpr qint64 kSuccessorStartUnknown = std::numeric_limits<qint64>::max();
    qint64 m_centeredSuccessorStartNs{0};
    quint64 m_centeredSuccessorToken{0};
    std::vector<PrecomputedChunk> m_centeredSuccessorChunks;
    // Data for a gapless successor arrived before the clock changed tracks.
    bool m_gaplessContinuationPending{false};
    // A zoom's restart of the successor came while it was pending: its
    // columns and the times from them start at the previous track's end
    // already, and m_gaplessPositionOffset places that track before them.
    bool m_gaplessContinuationRebased{false};
    bool m_precomputedResetPending{false};
    int m_precomputedPendingResetStartIndex{0};
    int m_precomputedPendingResetBins{0};
    quint64 m_precomputedPendingResetTrackToken{0};
    quint64 m_precomputedPendingResetGeneration{0};
    bool m_precomputedPendingResetClearHistory{false};
    // Whether the session of the reset waiting for its data has its
    // columns go where their column puts them: whether the view was
    // centered when the reset came, as the worker's view was when it made
    // it, whatever the view is when the data comes.
    bool m_precomputedPendingResetByColumn{false};
    qint64 m_precomputedLastDisplaySeq{-1};
    int m_precomputedLastRightCol{-1};
    qint64 m_precomputedCanvasDisplayLeft{0};
    qint64 m_precomputedCanvasDisplayRight{-1};
    bool m_precomputedCanvasRolling{false};
    bool m_precomputedCanvasDirty{true};
    // How far into its first pixel the canvas's first display column
    // starts, or where less than 0, how far left of it: its pixel x starts
    // at x minus this.
    double m_precomputedCanvasSubpixelOffset{0.0};
    // The display range's right end the canvas was drawn for, which its
    // last pixels may not reach.
    qint64 m_precomputedCanvasViewRight{-1};
    // The scale the canvas was drawn at.
    double m_precomputedCanvasScale{1.0};
    int m_displayMode{0}; // 0=Rolling, 1=Centered
    double m_zoomLevel{1.0};
    double m_renderZoomLevel{1.0};
    bool m_zoomEnabled{false};
    bool m_stretchShortTracks{true};
    double m_defaultZoomLevel{1.0};
    // Canvas freeze during zoom transition.  Independent of
    // m_awaitingZoomData (which controls the zoom snap).  Set when a
    // session restart changes the hop; cleared when the ring covers
    // the display.  updatePaintNode skips canvas updates while active.
    bool m_zoomFillActive{false};
    // The freeze is over a seek, not a zoom: it ends once the ring holds
    // the playhead's column, and the rest of the view fills in as it comes.
    bool m_seekFillActive{false};
    // The canvas's pixels per display column.
    double m_precomputedCanvasZoomLevel{1.0};
    // Restarting the backend for every wheel step would decode the same
    // window again and again, so zoom requests reach it after a pause.
    QTimer *m_zoomDebounceTimer{nullptr};
    float m_pendingBackendZoom{1.0f};
    // The zoom the backend is at after the requests sent to it, which
    // leave it alone when too close to its zoom.
    float m_lastBackendZoom{1.0f};
    // The data on screen is not for m_zoomLevel yet. Until it is, the
    // canvas is shown scaled to m_zoomLevel.
    bool m_awaitingZoomData{false};
    // Where the canvas content is in time: its columns per second, the
    // rolling epoch it was drawn with, and its logical pixels per second.
    double m_precomputedCanvasColumnsPerSecond{0.0};
    qint64 m_precomputedCanvasEpoch{0};
    double m_precomputedCanvasPixelsPerSecond{0.0};
    // The track of a centered canvas's columns, and the ring numbering of
    // a rolling one's.
    quint64 m_precomputedCanvasTrackToken{0};
    quint64 m_precomputedCanvasRingGeneration{0};
    // The playback travel when the canvas's columns were last brought up
    // to the view.
    double m_precomputedCanvasDrawnTravelSeconds{0.0};
    // The scaled canvas drawn last, so that clicks seek where it shows:
    // the track time at anchor X, and pixels per second.
    bool m_zoomPreviewShown{false};
    // The last frame stays as it is until the playhead reaches
    // changeSeconds, if valid: when a centered view that does not scroll
    // moves its playhead to the next pixel or starts to scroll, and when a
    // view that scrolls reaches its next pixel or column.
    // Columns arriving after the last ones it shows, shownRight (a ring
    // sequence when rolling, a track column when centered), do not change
    // it either.
    struct IdleView {
        bool valid{false};
        double changeSeconds{0.0};
        bool rolling{false};
        qint64 shownLeft{0};
        qint64 shownRight{-1};
    };
    IdleView m_idleView;
    // A centered frame that showed its canvas as its view's: the canvas's
    // first column, and where the view placed the playhead, the time scale,
    // the marker and the crosshair. A jump the canvas cannot follow keeps
    // them there until the new view's canvas lands (see updatePaintNode).
    struct ShownFrame {
        bool valid{false};
        qint64 canvasLeft{0};
        quint64 trackToken{0};
        qint64 displayLeft{0};
        double drawX{0.0};
        bool showPlayhead{false};
        QRectF playheadRect;
    };
    ShownFrame m_shownFrame;
    // Wakes playback frames until then; see schedulePlaybackFrame.
    QPointer<PlaybackFrameScheduler> m_frameScheduler;
    // How many playback frames the item has asked for, for tests.
    quint64 m_playbackFrameRequests{0};
    // How many frames of the window the item has asked for without
    // drawing the pane, for tests.
    quint64 m_windowFrameRequests{0};
    // When a frame was last asked for right after a swap, which then
    // starts with the next refresh; -1 once it has started.
    qint64 m_frameRequestedWithRefreshNs{-1};
    // The refresh rate of the window's screen; 0 if unknown.
    double m_refreshRateHz{0.0};
    // A screen's refresh rate; tests set their own.
    std::function<double(const QScreen &)> m_screenRefreshRate{screenRefreshRate};
    static double screenRefreshRate(const QScreen &screen);
    QMetaObject::Connection m_screenConnection;
    QMetaObject::Connection m_refreshRateConnection;
    // How many frames steady data chunks have asked for, for tests.
    quint64 m_dataFrameRequests{0};
    double m_zoomPreviewAnchorSeconds{0.0};
    double m_zoomPreviewAnchorX{0.0};
    double m_zoomPreviewPixelsPerSecond{0.0};
    // The view publishVisibleRange last published, on the GUI thread.
    double m_visibleStartSeconds{std::numeric_limits<double>::quiet_NaN()};
    double m_visibleEndSeconds{std::numeric_limits<double>::quiet_NaN()};
    // Where a view that follows again showed, until it shows the view that
    // follows (followedAgain), in the clock's track then.
    struct FollowedAgainFrom {
        double startSeconds{0.0};
        double endSeconds{0.0};
        quint64 trackToken{0};
        // Whether the view stayed where the user moved it, rather than
        // autoscroll moving it, which says nothing of its own (showsMovedView).
        bool moved{false};
    };
    std::optional<FollowedAgainFrom> m_followedAgainFrom;
    bool m_showsMovedView{false};
    // The part of the track the last frame showed. The scrub gesture starts here.
    std::pair<double, double> m_drawnRange{std::numeric_limits<double>::quiet_NaN(),
        std::numeric_limits<double>::quiet_NaN()};

    // Where the centered view is: m_ownViewFollow, or one shared with the
    // plot's other lanes.
    SpectrogramViewFollow *m_ownViewFollow{nullptr};
    QPointer<SpectrogramViewFollow> m_viewFollow;
    QMetaObject::Connection m_viewFollowChangedConnection;
    QMetaObject::Connection m_viewFollowDetachedConnection;
    QMetaObject::Connection m_viewFollowFollowingAgainConnection;
    QMetaObject::Connection m_viewFollowDestroyedConnection;
    // A middle-drag: whether the button is down, whether it has moved far
    // enough to pan, where it was pressed, and where the pan last started
    // from, as the view's left column and the pointer's x.
    bool m_panPressed{false};
    QPointF m_panScenePosition;
    bool m_panning{false};
    QPointF m_panPressPosition;
    // Whether the press stopped autoscroll, so that its release starts
    // none.
    bool m_panStopsAutoscroll{false};
    double m_panOriginLeft{0.0};
    double m_panOriginX{0.0};
    // Autoscroll after a middle click; see startAutoscroll. Whether it
    // moves the view is the follow's (SpectrogramViewFollow::autoscrolling),
    // which the plot's lanes share; it runs on the lane clicked.
    ViewAutoscroll m_autoscroll{
        this,
        [this](double viewsPerSecond, double seconds) {
            return autoscrollBy(viewsPerSecond, seconds);
        },
        [this]() { return autoscrollNowNs(); }};

    // Crosshair overlay state.
    bool m_crosshairEnabled{false};
    double m_crosshairOpacity{1.0};
    double m_crosshairValueOpacity{1.0};
    bool m_hoverActive{false};
    // Whether a button pressed on the lane is held: the item has the
    // pointer's grab, and no hover, until the release.
    bool m_pointerHeld{false};
    QPointF m_hoverPosition;
    bool pointerOnLocked() const { return m_hoverActive || m_pointerHeld; }
    // pointerOn as last told, on the GUI thread; publishPointerOn tells a
    // change.
    bool m_pointerOnShown{false};
    void publishPointerOn();
    void setPointerHeld(bool held);
    double m_crosshairSharedX{-1.0};
    // Its dotted lines are images; their rects below are in device pixels,
    // its labels' in logical ones.
    SpectrogramOverlayLayout m_crosshair;
    bool m_crosshairDirty{true};
    qint64 m_crosshairCachedDisplayLeft{0};
    double m_crosshairCachedDrawX{0.0};
    bool m_crosshairCachedRollingMode{false};
    int m_crosshairCachedBinsPerColumn{0};
    // The zoom preview's time mapping the crosshair was laid out for, while
    // it read the scaled canvas (see m_zoomPreviewAnchorSeconds).
    bool m_crosshairCachedPreview{false};
    double m_crosshairCachedPreviewAnchorSeconds{0.0};
    double m_crosshairCachedPreviewAnchorX{0.0};
    double m_crosshairCachedPreviewPixelsPerSecond{0.0};
    QRect m_crosshairVerticalLineRect;
    QRect m_crosshairHorizontalLineRect;
    bool m_showCrosshairTime{true};
    QRectF m_laneHeadBounds;
    int m_restLineCount{3};
    double m_restTopClearance{0.0};
    bool m_scaleTicksShown{true};
    // textScale, under the state mutex.
    double m_textScale{1.0};
    // UiPalette's spectrogramPlot plates, until QML sets them.
    // floorColor, under the state mutex.
    QColor m_floorColor{SpectrogramColorMap::kFloor};
    // restLineColor, under the state mutex: until QML sets it, white 11 %
    // over the floor (plotFloorLine on black).
    QColor m_restLineColor{255, 255, 255, 28};
    CrosshairReadout::Colors m_readoutColors{
        QColor(20, 20, 20, 224), QColor(0xec, 0xec, 0xec), QColor(255, 255, 255, 36)};
    // The readout laid out with the crosshair, and the one the GUI thread
    // has (crosshairReadout).
    QString m_crosshairLaidOutReadout;
    QString m_crosshairReadout;
    // crosshairWidestValueWidthLocked's, for the font and top frequency.
    CrosshairReadout::WidestWidth m_crosshairWidestValue;
    double m_markerSeconds{-1.0};
    // The marker's x as the render thread laid it out, and as the GUI
    // thread shows it.
    double m_markerXLaidOut{std::numeric_limits<double>::quiet_NaN()};
    double m_markerX{std::numeric_limits<double>::quiet_NaN()};
    void publishMarkerX(double x);

    // Grid overlay state — split into static frequency grid and dynamic time grid.
    bool m_gridEnabled{false};
    // How far from the right edge the frequency scale's labels reach, in
    // logical pixels; 0 without any.
    int m_freqScaleWidth{0};
    bool m_showTimeLabels{false};

    // Frequency grid: horizontal lines + labels. Only depends on
    // height/sampleRate/binsPerColumn/logScale. Never laid out again during
    // playback.
    SpectrogramOverlayLayout m_freqGrid;
    bool m_freqGridDirty{true};
    // The lane at rest (updateRestGridOverlayLocked), and the analysis's
    // settings it is laid out for: the app's default FFT size until told.
    SpectrogramOverlayLayout m_restGrid;
    int m_analysisFftSize{8192};
    bool m_frequencyCap{false};
    // Whether the lane has shown its whole view since its columns came:
    // set as the render thread lays a frame out, cleared with the columns.
    bool m_viewFilled{false};
    // See canvasCurrent: cleared on the GUI thread as the item resizes, set
    // there as the canvas of the view replaces the one before, and as the
    // render thread lays a frame out.
    bool m_canvasCurrent{true};
    int m_freqGridCachedSampleRateHz{0};
    int m_freqGridCachedBinsPerColumn{0};

    // Time grid: vertical lines + labels (bottom pane only). Laid out
    // wider than the widget, with right-side padding, from where the view
    // was then; each frame shifts it by how far the view has moved since,
    // and it is laid out again once the shift exhausts the padding.
    SpectrogramOverlayLayout m_timeGrid;
    bool m_timeGridDirty{true};
    qint64 m_timeGridRenderDisplayLeft{0};
    double m_timeGridRenderDrawX{0.0};
    bool m_timeGridCachedRollingMode{false};
    int m_timeGridPadding{0};
    // Whether it was laid out on a zoom's preview, and that mapping.
    bool m_timeGridCachedPreview{false};
    TimeGridPreviewMapping m_timeGridPreviewMapping;

    // Rolling mode shows a gapless successor after the tracks before it:
    // its position plus this offset.
    double m_gaplessPositionOffset{0.0};
    int m_debugPaintCounter{0};

    mutable QMutex m_stateMutex;
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    double m_debugPrevRenderPos{0.0};
    quint64 m_debugPrevTrackToken{0};
    std::chrono::steady_clock::time_point m_debugLastTransitionFeedAt{};

    struct SmoothnessProfileState {
        bool active{false};
        bool incidentDetected{false};
        bool incidentReported{false};
        bool sawForwardMotion{false};
        bool inStallCluster{false};
        qint64 startedAtMs{0};
        qint64 lastFrameAtMs{0};
        double lastHeadUnits{0.0};
        bool lastHeadValid{false};
        int framesObserved{0};
        int pendingFrames{0};
        int stallFrames{0};
        int stallClusters{0};
        int gapFrames{0};
        int severeGapFrames{0};
        int pendingGapFrames{0};
        double maxGapMs{0.0};
        int regressionCount{0};
        int drainPasses{0};
        int drainedColumns{0};
        int maxPendingRows{0};
        int advanceFallbackFrames{0};
        int nonUnityAdvanceFallbackFrames{0};
        double maxAdvanceFallbackZoomDelta{0.0};
        int paintSpikeCount{0};
        double maxPaintMs{0.0};
        double paintMsTotal{0.0};
        int paintSamples{0};
        QVariantMap lastSummary;
    };

    struct SeekProfileState {
        bool active{false};
        bool incidentDetected{false};
        bool incidentReported{false};
        bool sawForwardMotion{false};
        bool inStallCluster{false};
        quint64 generation{0};
        qint64 startedAtMs{0};
        qint64 lastFrameAtMs{0};
        double targetSeconds{0.0};
        double lastHeadUnits{0.0};
        bool lastHeadValid{false};
        int framesObserved{0};
        int pendingFrames{0};
        int stallFrames{0};
        int stallClusters{0};
        int gapFrames{0};
        double maxGapMs{0.0};
        int regressionCount{0};
        int drainPasses{0};
        int drainedColumns{0};
        int maxPendingRows{0};
        QVariantMap lastSummary;
    };

    qint64 m_lastIncomingRowsAtMs{0};
    quint64 m_lastFinalizedSeekProfileGeneration{0};
    SmoothnessProfileState m_smoothnessProfile;
    SeekProfileState m_seekProfile;
#endif
};
