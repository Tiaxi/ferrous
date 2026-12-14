// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <memory>
#include <functional>

#include "CrosshairReadout.h"

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QLine>
#include <QMutex>
#include <QPainterPath>
#include <QPointF>
#include <QPointer>
#include <QPolygonF>
#include <QQuickItem>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "PlaybackClock.h"
#include "PlaybackFrameScheduler.h"
#include "ViewAutoscroll.h"
#include "ViewFollow.h"
#include "WaveformReaderLease.h"
#include "WaveformSceneGraph.h"
#include "WindowPresence.h"

class QHoverEvent;
class QThreadPool;
class QMouseEvent;
class QPainter;
class QQuickWindow;
class QScreen;
class QWheelEvent;

class WaveformEditorItem : public QQuickItem, public PlaybackFrameScheduler::Client {
    Q_OBJECT
    Q_PROPERTY(quint32 audioTrack READ audioTrack WRITE setAudioTrack NOTIFY audioTrackChanged)
    Q_PROPERTY(QString sourcePath READ sourcePath WRITE setSourcePath NOTIFY sourcePathChanged)
    Q_PROPERTY(QByteArray overviewData READ overviewData WRITE setOverviewData NOTIFY overviewDataChanged)
    Q_PROPERTY(double overviewCoverageSeconds READ overviewCoverageSeconds WRITE setOverviewCoverageSeconds NOTIFY overviewCoverageChanged)
    Q_PROPERTY(bool overviewComplete READ overviewComplete WRITE setOverviewComplete NOTIFY overviewCoverageChanged)
    // Where playback is; the view follows its position, unless detached.
    Q_PROPERTY(PlaybackClock *clock READ clock WRITE setClock NOTIFY clockChanged)
    Q_PROPERTY(double positionSeconds READ positionSeconds NOTIFY positionSecondsChanged)
    Q_PROPERTY(double durationSeconds READ durationSeconds WRITE setDurationSeconds NOTIFY durationSecondsChanged)
    Q_PROPERTY(double zoomLevel READ zoomLevel WRITE setZoomLevel NOTIFY zoomLevelChanged)
    Q_PROPERTY(bool playing READ playing WRITE setPlaying NOTIFY playingChanged)
    Q_PROPERTY(bool zoomEnabled READ zoomEnabled WRITE setZoomEnabled NOTIFY zoomEnabledChanged)
    Q_PROPERTY(bool gridEnabled READ gridEnabled WRITE setGridEnabled NOTIFY gridEnabledChanged)
    Q_PROPERTY(bool crosshairEnabled READ crosshairEnabled WRITE setCrosshairEnabled NOTIFY crosshairEnabledChanged)
    // How much the crosshair, its lines and its readout, shows, from 0 to 1:
    // a viewer's controls fade it out and in with them.
    Q_PROPERTY(double crosshairOpacity READ crosshairOpacity WRITE setCrosshairOpacity NOTIFY crosshairOpacityChanged)
    // How much of that its horizontal line and the level's plate at it show,
    // from 0 to 1: a pan fades them out, as the levels under the still
    // pointer churn through it, and keeps the time's line and plate, which
    // hold what the drag holds (#766). They keep their places at any value.
    Q_PROPERTY(double crosshairValueOpacity READ crosshairValueOpacity WRITE setCrosshairValueOpacity NOTIFY crosshairValueOpacityChanged)
    Q_PROPERTY(bool showFpsOverlay READ showFpsOverlay WRITE setShowFpsOverlay NOTIFY showFpsOverlayChanged)
    // What the controls over the top right corner take of it; see ViewCorner.
    Q_PROPERTY(QSizeF reservedCorner READ reservedCorner WRITE setReservedCorner NOTIFY reservedCornerChanged)
    // What the lowest lane's label and buttons take of it, from its top
    // left; the crosshair's time keeps clear of them. Empty without any.
    Q_PROPERTY(QRectF laneHeadBounds READ laneHeadBounds WRITE setLaneHeadBounds NOTIFY laneHeadBoundsChanged)
    Q_PROPERTY(int viewMode READ viewMode WRITE setViewMode NOTIFY viewModeChanged)
    // Whether each channel, 0 to 63, is muted: a 64-bit mask would lose its
    // low bits as a QML number.
    Q_PROPERTY(QList<bool> mutedChannels READ mutedChannels WRITE setMutedChannels NOTIFY mutedChannelsChanged)
    Q_PROPERTY(QList<bool> soloedChannels READ soloedChannels WRITE setSoloedChannels NOTIFY soloedChannelsChanged)
    Q_PROPERTY(int channelCountHint READ channelCountHint WRITE setChannelCountHint NOTIFY channelCountHintChanged)
    Q_PROPERTY(int channelCount READ channelCount NOTIFY channelCountChanged)
    Q_PROPERTY(int sampleRateHz READ sampleRateHz NOTIFY sampleRateHzChanged)
    Q_PROPERTY(bool samplePointsVisible READ samplePointsVisible NOTIFY samplePointsVisibleChanged)
    // The plot's colours (UiPalette's waveformPlot): its floor, the waveform,
    // a muted channel's, each lane's centre line, the seams between lanes and
    // the playhead's core and casing. The defaults are for tests that draw
    // the item on its own; the view sets them all.
    // A time of the track to follow, such as where its file is cut off, or
    // -1; markerX is where the view draws it, NaN while it does not.
    Q_PROPERTY(double markerSeconds READ markerSeconds WRITE setMarkerSeconds NOTIFY markerSecondsChanged)
    Q_PROPERTY(double markerX READ markerX NOTIFY markerXChanged)
    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor waveformColor READ waveformColor WRITE setWaveformColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor mutedWaveformColor READ mutedWaveformColor WRITE setMutedWaveformColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor centerLineColor READ centerLineColor WRITE setCenterLineColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor laneSeamColor READ laneSeamColor WRITE setLaneSeamColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor playheadColor READ playheadColor WRITE setPlayheadColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor playheadCasingColor READ playheadCasingColor WRITE setPlayheadCasingColor NOTIFY colorsChanged)
    // The crosshair's readout plates, in the plot's colours (UiPalette's
    // PlotColors), as the spectrogram's, and its dashed lines in the plot's
    // guide colour, not translucent grey plates and a dotted line of their
    // own.
    Q_PROPERTY(QColor readoutPlateColor READ readoutPlateColor WRITE setReadoutPlateColor NOTIFY readoutColorsChanged)
    Q_PROPERTY(QColor readoutPlateEdgeColor READ readoutPlateEdgeColor WRITE setReadoutPlateEdgeColor NOTIFY readoutColorsChanged)
    Q_PROPERTY(QColor readoutTextColor READ readoutTextColor WRITE setReadoutTextColor NOTIFY readoutColorsChanged)
    Q_PROPERTY(QColor readoutLineColor READ readoutLineColor WRITE setReadoutLineColor NOTIFY readoutColorsChanged)
    // How much larger than the window's the readout's text is: in a viewer
    // over the whole screen, its strip's type scale
    // (UiPalette.fullscreenTextScale), as its lane heads'; 1 elsewhere.
    Q_PROPERTY(double textScale READ textScale WRITE setTextScale NOTIFY textScaleChanged)
    // Whether the playhead is drawn: the plot going out under another as
    // the visualization mode switches draws none, so only one shows.
    Q_PROPERTY(bool playheadVisible READ playheadVisible WRITE setPlayheadVisible NOTIFY playheadVisibleChanged)
    // Whether the item has its source's picture: a frame of it has drawn
    // the waveform, from the overview or the detail, or has drawn without
    // it while no detail is on its way, as for a file that cannot be read.
    // False from a change of source, and from when the item stops being
    // shown, until then: what shows the item over
    // something else, such as the visualization's mode switch over the
    // spectrogram, waits for it rather than show the bare floor (otherwise
    // the per-channel view, which the overview has no lanes for, was empty
    // for 80 to 170 ms, until its detail was decoded). A frame of the
    // overview where it is not to the detail's scale, as in the mixed view
    // of a source of more than one channel, is not the picture while the
    // detail is on its way (see overviewProvisionalLocked), nor is detail
    // that covers only part of the view. Hidden, the item keeps the detail
    // it has: shown again, it has the picture at once when that detail
    // covers the view at its resolution, as its next frame draws.
    Q_PROPERTY(bool pictureReady READ pictureReady NOTIFY pictureReadyChanged)
    // Whether a zoomed view stays where a middle-drag panned it, or where
    // autoscroll moves it, rather than following the playhead. It glides
    // back once the playhead, moving through it, reaches the point it was
    // armed with as the user let go of it (see ViewFollow::Arm), and follows
    // at once on followPlayhead(), a seek other than the plot's own, a track
    // change or a reset of the zoom. A view gliding back to the playhead is
    // not.
    Q_PROPERTY(bool detached READ detached NOTIFY detachedChanged)
    // Whether autoscroll runs: told before detached as it starts, and after
    // it as following again ends it (see publishDetached).
    Q_PROPERTY(bool autoscrolling READ autoscrolling NOTIFY autoscrollingChanged)
    // Whether a middle-drag pans the view: from the drag distance to the
    // release. The surface shows a closed hand meanwhile.
    Q_PROPERTY(bool panning READ panning NOTIFY panningChanged)
    // Whether a middle press holds the view, which leads to a pan or to
    // autoscroll: from the press to its release. The lanes' heads open on
    // no hover meanwhile.
    Q_PROPERTY(bool panPressed READ panPressed NOTIFY panPressedChanged)
    // Where, in the scene, that press was, and once it is released, where
    // it was let go: the pointer's last place the plot knows, as hover goes
    // to no one while the button is held.
    Q_PROPERTY(QPointF panScenePosition READ panScenePosition NOTIFY panPressedChanged)
    // Whether the pointer is on the plot: over it, out to its last pixel
    // column, or holding a button it pressed on it, through a pan and out
    // past its edges until the release. The crosshair shows while it is;
    // the plot layer's corner row takes it for the pointer on the pane, so
    // that the two show and hide together.
    Q_PROPERTY(bool pointerOn READ pointerOn NOTIFY pointerOnChanged)
    // The part of the track the view shows, in seconds, from its left edge
    // to its right: following the playhead, where a middle-drag panned it
    // or gliding back, at the zoom it shows. Taken at each frame of the
    // window and as the item is shown; NaN while the track's length is
    // unknown. The seek bar marks it while the view is zoomed.
    Q_PROPERTY(double visibleStartSeconds READ visibleStartSeconds NOTIFY visibleRangeChanged)
    Q_PROPERTY(double visibleEndSeconds READ visibleEndSeconds NOTIFY visibleRangeChanged)

public:
    explicit WaveformEditorItem(QQuickItem *parent = nullptr);
    ~WaveformEditorItem() override;

    QString sourcePath() const;
    bool pictureReady() const;
    quint32 audioTrack() const { return m_audioTrack; }
    void setAudioTrack(quint32 value);
    void setSourcePath(const QString &value);
    QByteArray overviewData() const;
    void setOverviewData(const QByteArray &value);
    double overviewCoverageSeconds() const;
    void setOverviewCoverageSeconds(double value);
    bool overviewComplete() const;
    void setOverviewComplete(bool value);
    PlaybackClock *clock() const;
    void setClock(PlaybackClock *value);
    double positionSeconds() const;
    double durationSeconds() const;
    void setDurationSeconds(double value);
    double zoomLevel() const;
    void setZoomLevel(double value);
    bool playing() const;
    void setPlaying(bool value);
    bool zoomEnabled() const;
    void setZoomEnabled(bool value);
    bool gridEnabled() const;
    void setGridEnabled(bool value);
    bool crosshairEnabled() const;
    void setCrosshairEnabled(bool value);
    double crosshairOpacity() const;
    void setCrosshairOpacity(double value);
    double crosshairValueOpacity() const;
    void setCrosshairValueOpacity(double value);
    bool showFpsOverlay() const;
    void setShowFpsOverlay(bool value);
    QSizeF reservedCorner() const;
    void setReservedCorner(const QSizeF &value);
    QRectF laneHeadBounds() const;
    void setLaneHeadBounds(const QRectF &value);
    // Where the FPS counter shows, in this item; empty while it does not.
    QRectF fpsCounterRect() const;
    int viewMode() const;
    void setViewMode(int value);
    qulonglong mutedChannelsMask() const;
    void setMutedChannelsMask(qulonglong value);
    QList<bool> mutedChannels() const;
    void setMutedChannels(const QList<bool> &value);
    // Whether the channel is drawn as one that is not heard.
    bool channelDrawnMuted(int channel) const;
    qulonglong soloedChannelsMask() const;
    void setSoloedChannelsMask(qulonglong value);
    QList<bool> soloedChannels() const;
    void setSoloedChannels(const QList<bool> &value);
    int channelCountHint() const;
    void setChannelCountHint(int value);
    int channelCount() const;
    int sampleRateHz() const;
    bool samplePointsVisible() const;
    double markerSeconds() const;
    void setMarkerSeconds(double value);
    double markerX() const { return m_markerX; }
    QColor backgroundColor() const;
    void setBackgroundColor(const QColor &value);
    QColor waveformColor() const;
    void setWaveformColor(const QColor &value);
    QColor mutedWaveformColor() const;
    void setMutedWaveformColor(const QColor &value);
    QColor centerLineColor() const;
    void setCenterLineColor(const QColor &value);
    QColor laneSeamColor() const;
    void setLaneSeamColor(const QColor &value);
    QColor playheadColor() const;
    void setPlayheadColor(const QColor &value);
    QColor playheadCasingColor() const;
    void setPlayheadCasingColor(const QColor &value);
    QColor readoutPlateColor() const;
    void setReadoutPlateColor(const QColor &value);
    QColor readoutPlateEdgeColor() const;
    void setReadoutPlateEdgeColor(const QColor &value);
    QColor readoutTextColor() const;
    void setReadoutTextColor(const QColor &value);
    QColor readoutLineColor() const;
    void setReadoutLineColor(const QColor &value);
    double textScale() const;
    void setTextScale(double value);
    bool playheadVisible() const;
    void setPlayheadVisible(bool value);

    bool detached() const { return m_detached; }
    bool autoscrolling() const { return m_autoscrollingShown; }
    bool panning() const { return m_panning; }
    bool panPressed() const { return m_panPressed; }
    QPointF panScenePosition() const { return m_panScenePosition; }
    bool pointerOn() const { return m_pointerOnShown; }
    double visibleStartSeconds() const { return m_visibleStartSeconds; }
    double visibleEndSeconds() const { return m_visibleEndSeconds; }

    Q_INVOKABLE void resetZoom();
    // The view follows the playhead again, at once.
    Q_INVOKABLE void followPlayhead();
    Q_INVOKABLE void centerViewOn(double seconds);
    Q_INVOKABLE double scrubTimeAt(double x) const;
    Q_INVOKABLE double maximumZoomLevel() const;
    Q_INVOKABLE void setHoverPosition(double x, double y, bool active);

    // Shared drawing reference used by the scene graph adapter and raster tests.
    void paint(QPainter *painter);

signals:
    void audioTrackChanged();
    void sourcePathChanged();
    void overviewDataChanged();
    void overviewCoverageChanged();
    void clockChanged();
    void positionSecondsChanged();
    void durationSecondsChanged();
    void zoomLevelChanged();
    void playingChanged();
    void zoomEnabledChanged();
    void gridEnabledChanged();
    void crosshairEnabledChanged();
    void crosshairOpacityChanged();
    void crosshairValueOpacityChanged();
    void showFpsOverlayChanged();
    void reservedCornerChanged();
    void laneHeadBoundsChanged();
    void viewModeChanged();
    void mutedChannelsChanged();
    void soloedChannelsChanged();
    void channelCountHintChanged();
    void channelCountChanged();
    void sampleRateHzChanged();
    void samplePointsVisibleChanged();
    void colorsChanged();
    void readoutColorsChanged();
    void textScaleChanged();
    void playheadVisibleChanged();
    void pictureReadyChanged();
    void markerSecondsChanged();
    void markerXChanged();
    // The view the user moved follows the playhead again in the same track,
    // where it showed `fromStartSeconds` to `fromEndSeconds`: by Follow
    // Playhead or a seek other than its own, not by a track change, a
    // gapless successor or Repeat-One, nor as playback reaches it. Told
    // after visibleRangeChanged tells where it is now, before
    // detachedChanged, in the order SpectrogramItem tells them.
    void followedAgain(double fromStartSeconds, double fromEndSeconds);
    void detachedChanged();
    void autoscrollingChanged();
    void panningChanged();
    void panPressedChanged();
    // A wheel zoomed the plot at `scenePosition`: the pointer acted there,
    // as when it moves, though it rests where it is.
    void wheelZoomed(QPointF scenePosition);
    void pointerOnChanged();
    void visibleRangeChanged();
    void seekRequested(double seconds);

protected:
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *data) override;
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

private:
    void clockStateChanged();
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    struct ProfileState {
        bool enabled{false};
        bool frameInitialized{false};
        std::chrono::steady_clock::time_point lastSummary{};
        std::chrono::steady_clock::time_point lastFrame{};
        std::chrono::steady_clock::time_point lastFrameGapSpike{};
        std::chrono::steady_clock::time_point lastPaintSpike{};
        quint64 paints{0};
        quint64 directPaints{0};
        quint64 cachedPaints{0};
        quint64 cacheRebuilds{0};
        quint64 stagedCacheStarts{0};
        quint64 stagedCacheSwaps{0};
        quint64 detailRequests{0};
        quint64 detailHandoffs{0};
        double paintMs{0.0};
        double maximumPaintMs{0.0};
        double cacheRebuildMs{0.0};
        double maximumCacheRebuildMs{0.0};
        double lastCacheRebuildMs{0.0};
        double stagedCacheMs{0.0};
        double maximumStagedCacheMs{0.0};
        double lastStagedCacheMs{0.0};
        int lastStagedCacheColumns{0};
        double maximumFrameGapMs{0.0};
        double decodeMs{0.0};
        double maximumDecodeMs{0.0};
        quint64 tileRenders{0};
        double tileRenderMs{0.0};
        double maximumTileRenderMs{0.0};
    };
#endif

    // How the view is placed: following the playhead, where the user
    // panned it, or gliding back to the playhead from there; see
    // ViewFollow, which the spectrogram shares.
    using Follow = ViewFollow::Mode;
    using FollowState = ViewFollow::State;
    static constexpr double kReattachViewFraction = ViewFollow::kReattachViewFraction;
    static constexpr double kReattachGlideSeconds = ViewFollow::kReattachGlideSeconds;
    static constexpr double kOwnSeekToleranceSeconds = ViewFollow::kOwnSeekToleranceSeconds;

    struct DetailWindow {
        // Which window this is: a new one, from a decode or cleared, has
        // another; a copy has its own's.
        quint64 generation{nextDetailGeneration()};
        int sampleRateHz{0};
        int channelCount{0};
        double startSeconds{0.0};
        double endSeconds{0.0};
        quint32 framesPerPoint{0};
        int pointCount{0};
        std::vector<float> extrema;
        std::vector<float> downmixExtrema;
    };

    // A detail window as a worker decoded and parsed it.
    struct DecodedWindow {
        DetailWindow window;
        bool parsed{false};
        qsizetype bytes{0};
    };

    struct CacheGrid {
        double startSeconds{0.0};
        double endSeconds{0.0};
        double secondsPerPixel{0.0};
        int width{0};
    };

    // A playback tile, in strips of rows that each become a texture of
    // their own: see WaveformSceneGraph::kTextureSize.
    struct PlaybackTile {
        std::vector<QImage> strips;
    };

    // Below this logical spacing, samples are joined by straight segments
    // rather than curves, and their markers are squares in whole device
    // pixels, a quad each with no antialiased edges, rather than
    // antialiased squares of 30 vertices. Up to here a marker, at most 3 px
    // and its 1.2-px pen, is as wide as the interval between two samples:
    // the curve between them shows only where it is steep, and there it is
    // close to its chord. Further apart, its bends show.
    static constexpr double kStraightSamplePixelsPerSample = 4.2;
    // Samples drawn directly are drawn in chunks of this many device
    // columns along the track, each built once and moved with the view
    // (see sampleChunksLocked): a tenth of a 3440-pixel view at 2x, small
    // enough that the parts of chunks a frame shows past the view's edges
    // cost little where every frame shows new ones, and large enough that
    // the context each chunk draws its segments' joins from does too.
    static constexpr int kSampleChunkColumns = 512;
    // Frames drawn in chunks clipped to the view (see sampleChunksLocked)
    // stay so until a frame moves on by less than this part of the view's
    // width since the last; they start once one moves on by the whole
    // width. A view that moves on by about its width a frame, the timer
    // waking a little early or late, would otherwise switch from frame to
    // frame, and build every chunk again each time.
    static constexpr double kSampleChunkWholeViewFraction = 0.8;
    // While playing, a view that scrolls faster than this, in logical
    // pixels a second, is drawn at most about kFastScrollFramesPerSecond
    // times a second rather than on every refresh: the eye follows motion
    // that fast no better at a higher rate, and it is a moving texture
    // rather than detail to read. It stays capped until it scrolls slower
    // than kFastScrollUncapPixelsPerSecond, so that a zoom near the
    // threshold does not switch back and forth.
    static constexpr double kFastScrollCapPixelsPerSecond = 4000.0;
    static constexpr double kFastScrollUncapPixelsPerSecond = 3200.0;
    static constexpr double kFastScrollFramesPerSecond = 120.0;
    // The refreshes from one capped frame to the next on a display of
    // `refreshRateHz`: a whole number, so that the frames are evenly
    // spaced, nearest kFastScrollFramesPerSecond. Every 3rd at 360 Hz,
    // every 2nd at 240 Hz, every one at 144 Hz and below.
    static int fastScrollRefreshDivisor(double refreshRateHz);
    // The samples a chunk owns: their markers and the segments from them
    // to the next, by frame of the track.
    struct SampleOwnership {
        qint64 firstFrame{0};
        qint64 endFrame{0};
    };

    // How lanes are drawn: the channels mixed in one, or one each, and
    // which channels are not heard.
    struct LaneStyle {
        int viewMode{0};
        qulonglong mutedMask{0};
        qulonglong soloedMask{0};
        // Logical spacing below which samples are joined by straight
        // segments and their markers are whole device pixels.
        double straightSamplePixelsPerSample{kStraightSamplePixelsPerSample};
        QColor background{5, 9, 7};
        QColor waveform{54, 225, 161};
        QColor mutedWaveform{74, 104, 92};
        bool muted(int channel) const;
        QColor waveformOf(int channel) const { return muted(channel) ? mutedWaveform : waveform; }
    };
    struct Colors {
        QColor background{5, 9, 7};
        QColor waveform{54, 225, 161};
        QColor mutedWaveform{74, 104, 92};
        QColor centerLine{108, 42, 45};
        QColor laneSeam{79, 94, 86};
        QColor playhead{190, 190, 200, 150};
        QColor playheadCasing{8, 18, 14, 235};
    };
    void setColor(QColor Colors::*member, const QColor &value);
    void setReadoutColor(QColor CrosshairReadout::Colors::*member, const QColor &value);
    // The readout's plates: the spectrogram's plot colours until set.
    CrosshairReadout::Colors m_readoutColors{
        QColor(20, 20, 20, 224), QColor(0xec, 0xec, 0xec), QColor(255, 255, 255, 36)};
    // textScale, under the state mutex.
    double m_textScale{1.0};

    // What the workers that make playback tiles share with the item: they
    // hand a tile over only while the item lives, and only for the tiles
    // of its current generation.
    struct PlaybackTileWorkers {
        QMutex mutex;
        WaveformEditorItem *item{nullptr};
        std::atomic<quint64> generation{0};
        // The tiles still wanted, as the last paint left them.
        std::atomic<qint64> firstWanted{0};
        std::atomic<qint64> lastWanted{-1};
        std::atomic_bool updateQueued{false};
    };

    // The part of a playback tile on the canvas, and where it goes.
    struct PlaybackTilePaint {
        QImage image;
        QRectF target;
        QRectF source;
    };

    static QByteArray decodeWindow(
        const QString &path, quint32 audioTrack, double startSeconds, double endSeconds, int maxPoints, const std::shared_ptr<std::atomic_bool> &cancelled);
    static bool parseWindow(const QByteArray &bytes, DetailWindow *window);
    void scheduleDetailRequest(bool immediate = false);
    void requestDetailWindow();
    // Asks for the detail the view misses; false when none is on its way
    // after it, as without a source or a duration.
    bool startDetailRequest();
    // Whether the overview has a waveform for `channels` lanes.
    bool overviewDrawableLocked(int channels) const;
    // Whether the overview, drawn, is not to the scale of the picture the
    // detail gives: in the mixed view of a source of more than one
    // channel, the overview is the peak of every channel and the detail
    // their average, the downmix, far lower for channels that differ, as a
    // 5.1 track's (a switch to the waveform showed a near solid envelope
    // for some 300 ms, then the downmix).
    bool overviewProvisionalLocked() const;
    // Follows pictureReady, on the GUI thread: after a frame is painted,
    // and when a detail request ends without one.
    void updatePictureReady();
    void clearDetailLocked();
    void clearPendingRequestLocked();
    // The playback position and the view at a time on the clock. A frame
    // reads the clock once, so that its view and playhead agree.
    double displayedPositionSecondsLocked(qint64 nowNs) const;
    double displayedPositionSecondsLocked() const;
    bool detailOrPendingRequestCoversLocked(double startSeconds, double endSeconds) const;
    bool detailCoversRangeLocked(double startSeconds, double endSeconds) const;
    bool detailResolutionCoversLocked(double startSeconds, double endSeconds) const;
    bool detailResolutionCoversPixelSpanLocked(
        double startSeconds, double endSeconds, int pixelWidth) const;
    // The seconds a view at a zoom spans.
    double visibleSpanForZoomLocked(double zoomLevel) const;
    std::pair<double, double> visibleRangeForZoomLocked(
        double zoomLevel, qint64 nowNs) const;
    std::pair<double, double> visibleRangeForZoomLocked(double zoomLevel) const;
    // The device columns of the view, which may end in a fraction of one.
    double deviceColumnsLocked() const;
    // Where a view of `span` seconds that follows the playhead at
    // `position` starts, before it is kept within the track: on the
    // column of the track's grid that keeps the playhead on the view's
    // middle column. It moves a whole device column at a time, when the
    // playhead reaches its next column, so that the frames between are
    // the same.
    double followingStartLocked(double span, double position) const;
    // How the view at `zoomLevel` is placed with the playhead at
    // `position`. A detached view whose playhead has reached its re-attach
    // point glides, though the state still says detached until
    // settleFollowLocked.
    FollowState followStateLocked(double zoomLevel, double position) const;
    // Where a detached view of `span` seconds starts, before it is kept
    // within the track: on the track's grid of device columns, with
    // m_anchorSeconds at m_anchorFraction of its width.
    double detachedStartLocked(double span) const;
    // Where a detached view of `span` seconds starts, kept within the
    // track.
    double detachedClampedStartLocked(double span) const;
    // A detached view's edge: its device columns, all of which draw the
    // playhead, to the view's end.
    ViewFollow::Edge edgeLocked() const;
    // Where the playhead starts the glide back in a detached view of
    // `span` seconds so armed.
    ViewFollow::Reattach reattachForLocked(ViewFollow::Arm arm, double span) const;
    // Where the playhead starts the glide back: the point of the view a
    // zoom out still shows while it is handed over and, for the
    // `requestedView`, of the view at the zoom asked for, whichever comes
    // first of those armed; infinity for none.
    ViewFollow::Reattach reattachPointLocked(bool requestedView) const;
    // Where a view of `span` seconds gliding back in `state` starts, with
    // the playhead at `position`: the playhead eases from where the glide
    // began to the middle column, so it never leaves the view, however
    // deep the zoom.
    double glidingStartLocked(double span, double position, const FollowState &state) const;
    // The view's speed over playback's: 0 held still, 1 following, more
    // while it glides back.
    double viewSpeedLocked(double span, double position) const;
    // Takes a glide begun or ended at nowNs into the state.
    // At the zoom shown, or at `zoomLevel`, as a zoom out is handed over.
    void settleFollowLocked(qint64 nowNs);
    void settleFollowLocked(qint64 nowNs, double zoomLevel);
    // Whether the view is detached, as detached tells; publishDetached
    // settles it first.
    bool detachedLocked(qint64 nowNs) const;
    // The view stays where it shows now at the presented zoom, anchored at
    // `fraction` of its width.
    void detachAtLocked(qint64 nowNs, double fraction);
    // How a detached view glides back, from where the playhead is in it
    // now: see ViewFollow::Arm. Not while a middle press holds it, or
    // autoscroll moves it.
    void armReattachLocked(qint64 nowNs);
    // The view follows the playhead again.
    void reattachLocked();
    // A middle press that held the view leads to nothing: it follows the
    // playhead again, or, moved by the user before, is armed again.
    void releasePressHold();
    // Autoscroll, the plot's second way to move its view, beside the
    // middle-drag: a middle click that did not drag, at `position`, starts
    // it on a zoomed view, which it detaches where it is.
    void setPanPressed(bool pressed);
    void startAutoscroll(QPointF position);
    // Moves the detached view by `viewsPerSecond` of its width a second for
    // `seconds`, held within the track: whether it moved.
    bool autoscrollBy(double viewsPerSecond, double seconds);
    // Autoscroll stopped: the view arms its re-attach point, as at the end
    // of a drag.
    void autoscrollStopped();
    // Follows detached, and the visible range with it, on the GUI thread,
    // after the state has changed; `sameTrack` for a view brought back to
    // the playhead in its track, which followedAgain tells.
    void publishDetached(bool sameTrack = false);
    // Follows detached as time has moved the playhead, without the range:
    // between playback frames, whose next publishes the range it draws
    // (prepareFrame).
    void publishFollow();
    // The follow settled at now, for publishDetached and publishFollow:
    // whether the view is detached, and autoscrolling.
    std::pair<bool, bool> settleFollow();
    // Tells detached and autoscrolling, as settleFollow gave them.
    void tellFollow(bool detached, bool autoscrolling);
    // Follows visibleStartSeconds and visibleEndSeconds on the GUI thread
    // as the view is moved: the range the next frame shows, as
    // nextFrameRangeLocked foresees it.
    void publishVisibleRange();
    // On the GUI thread, before each frame of the window is synchronized:
    // decides what the frame's paint does with a zoom out deferred to its
    // detail (m_frameDeferredZoomStep), asks for that paint when it shows
    // the zoom, and publishes the range the frame shows.
    void prepareFrame();
    void publishVisibleRange(double start, double end);
    // What a paint does with a zoom out that waits for a staged cache of
    // its detail: nothing yet, commit the cache it completes, or leave the
    // zoom to playback, which draws it as it moves the view.
    enum class DeferredZoomStep { Wait, Commit, HandToPlayback };
    // The step a paint at `nowNs` takes, from the staged cache as it is.
    DeferredZoomStep deferredZoomStepLocked(qint64 nowNs) const;
    // The part of the track a frame at `nowNs` shows, as visibleStartSeconds
    // and visibleEndSeconds give it, before the frame draws it: the zoom a
    // zoom out deferred to its staged cache from the frame whose paint
    // commits it (`step`), and else the view's.
    std::pair<double, double> nextFrameRangeLocked(qint64 nowNs, DeferredZoomStep step) const;
    // Whether the staged cache covers the view it is drawn for: the zoom's
    // where it commits a deferred zoom out.
    bool stagedCacheCoversLocked(qint64 nowNs) const;
    // Asks for what a view that moved by the user's hand needs: its detail,
    // a cache for it and a frame.
    void viewMoved(bool sameTrack = false);
    std::pair<double, double> visibleRangeLocked(qint64 nowNs) const;
    std::pair<double, double> visibleRangeLocked() const;
    std::pair<double, double> detailRequestVisibleRangeLocked() const;
    std::pair<double, double> requestRangeLocked(
        double visibleStart, double visibleEnd) const;
    double requiredVisibleDetailPointsLocked(double visibleSpan) const;
    // A request's margin on each side of the view.
    double detailRequestMarginLocked(double visibleSpan) const;
    // The margins of a request behind the view and ahead of it: equal, or
    // mostly ahead while playing.
    std::pair<double, double> detailRequestMarginsLocked(double visibleSpan) const;
    int detailRequestPointCountLocked(double requestStart, double requestEnd) const;
    // Device pixels to a logical pixel, and the caches' size in them.
    double renderScaleLocked() const;
    int renderPixelWidthLocked() const;
    int renderPixelHeightLocked() const;
    CacheGrid cacheGridForRangeLocked(
        double visibleStart, double visibleEnd,
        double sourceStart, double sourceEnd) const;
    double maximumZoomLevelLocked() const;
    bool clampZoomToMaximumLocked();
    double sampleSpacingPixelsLocked(
        int pixelWidth, double visibleStart, double visibleEnd) const;
    double sampleSpacingPixelsLocked() const;
    bool sampleCurveRequestedForPixelSpanLocked(
        int pixelWidth, double visibleStart, double visibleEnd) const;
    bool sampleCurveVisibleLocked() const;
    bool samplePointsVisibleLocked() const;
    bool renderDetailDirectlyLocked(double visibleStart, double visibleEnd) const;
    bool detailResultRequiresImmediateCacheRefreshLocked(
        bool firstDetail, bool channelsChanged, bool zoomChanged,
        bool replaceOverviewFallback, quint32 previousFramesPerPoint,
        bool detailReady) const;
    double detailPointTimeLocked(int point) const;
    std::pair<int, int> detailPointRangeLocked(
        double visibleStart, double visibleEnd) const;
    void updateFpsEstimateLocked();
    void bindWindowFrameLoop(QQuickWindow *window);
    void handleWindowFrameSwapped();
    // How long until a frame of playback would differ from the last, in
    // nanoseconds from nowNs: zero for now, or -1 for not while the clock
    // keeps its course.
    qint64 playbackFrameDelayNsLocked(qint64 nowNs) const;
    // Where playback makes a frame of this view, with the playhead at
    // `position`, out of date: the playhead's next device column, where
    // the view moves on or the playhead does, or where the playhead
    // leaves the view. Infinity if it never does.
    double frameChangeSecondsLocked(
        double visibleStart, double visibleEnd, double position, int width) const;
    // Asks for the next frame of playback, now or once it would differ,
    // delayNs from nowNs; see playbackFrameDelayNsLocked. `swapped` as a
    // frame of the window has just been swapped: then a frame due by the
    // window's next one is asked for now (see
    // PlaybackFrameScheduler::framesUntilShown).
    void schedulePlaybackFrame(qint64 delayNs, qint64 nowNs, bool swapped = false);
    // The logical pixels a second a view `width` wide at the presented
    // zoom scrolls by while playing: its pixels a sample times the
    // track's sample rate.
    // A detached view scrolls by none, and one gliding back faster.
    double scrollPixelsPerSecondLocked(int width, double position) const;
    // Whether playback frames of a view `width` wide, with the playhead at
    // `position`, are capped, from whether they were; see
    // kFastScrollCapPixelsPerSecond.
    bool fastScrollCappedLocked(int width, double position) const;
    // The time from one capped frame to the next, or 0 while frames are
    // not capped: paused, slower, or on a display at 144 Hz or below.
    qint64 cappedFrameIntervalNsLocked() const;
    // How long from nowNs until the next capped frame may be drawn: 0 for
    // now, also while frames are not capped or a zoom is handed over.
    qint64 cappedFrameDelayNsLocked(qint64 nowNs) const;
    // Asks for a frame that shows what has come, such as a playback tile
    // or detail for where playback is: now, or with the next capped frame,
    // which would draw the view again anyway.
    void requestArrivalFrame();
    // Takes the refresh rate of the window's screen, as the window moves
    // to another screen or the screen's rate changes.
    void updateRefreshRate();
    // Whether a frame drawn in chunks, the view starting on `column` (see
    // sampleChunkColumnLocked), clips them to the view; see
    // kSampleChunkWholeViewFraction.
    bool clipSampleChunksLocked(double column) const;
    void requestPlaybackFrame() override;
    // Asks the window for its next frame, without drawing the view again.
    void requestWindowFrame();
    void cancelPlaybackFrame();
    // Whether anyone would see the view: the item is visible, and its
    // window, if it has one, is on screen (see WindowPresence). Playback
    // frames and detail are only asked for then.
    bool shownOnScreen() const;
    // The item or its window came on screen or left it.
    void shownChanged();
    // Tells the detail service which file the view reads: its source while
    // it is shown or fetches its standby detail, none otherwise.
    void updateReaderLease();
    // Hidden in a window on screen, the item fetches the detail of its
    // picture once, on the worker path, when its overview cannot be that
    // picture: so that the mode switch to it has its picture at the click
    // (otherwise the first switch of a track to the per-channel view held
    // the spectrogram some 200 ms for that decode, later ones a frame). It
    // does so once the track's overview has begun to come. It never follows
    // playback while hidden, and draws nothing until shown.
    void updateStandbyFetch();
    bool standbyFetchWantedLocked() const;
    // The window's scheduler, or the item's own outside a window.
    PlaybackFrameScheduler *frameScheduler();
    bool cacheCoversRangeLocked(double start, double end) const;
    void invalidateCacheLocked();
    void clearStagedCacheLocked();
    void beginStagedCacheLocked();
    void beginStagedCacheForRangeLocked(
        double visibleStart, double visibleEnd, bool commitsDeferredZoom);
    bool advanceStagedCacheLocked(qint64 nowNs);
    bool advanceStagedCacheLocked();
    // Whether, at nowNs, playback would draw the zoom that a zoom out
    // waits to show from the detail there is, in playback tiles or
    // samples, which follow the view as it moves, so that no raster need
    // be drawn for it first.
    bool deferredZoomDrawnByPlaybackLocked(qint64 nowNs) const;
    // Whether the cache, which may not cover the view, is to be drawn
    // again for it now. While playback moves the view on and the view has
    // no detail, only once another detail window has come; see
    // m_cacheDetailArrivals.
    bool cacheRedrawDueLocked(double visibleStart, double visibleEnd) const;
    void queueGuiContinuationFromPaint(
        bool notifySamplePointsChanged, bool requestRepaint, bool pictureChanged = false,
        bool detachedChanged = false);
    void rebuildCacheLocked(
        int width, int height, double visibleStart, double visibleEnd);
    void rebuildCacheLocked(int width, int height);
    bool playbackTilesEligibleLocked(
        double visibleStart, double visibleEnd) const;
    void clearPlaybackTilesLocked();
    void preparePlaybackTilesLocked(
        double visibleStart, double visibleEnd, int height);
    // Makes the tiles the view lacks, up to tileBudget: on the workers, or
    // at once with m_playbackTilesInline. Returns how many it started.
    int renderMissingPlaybackTilesLocked(
        double visibleStart, double visibleEnd, int height, int tileBudget);
    // How many tiles ahead of the view playback reaches soon.
    int playbackTilesAheadLocked(double visibleStart, double visibleEnd) const;
    // The workers that make playback tiles, which all items share.
    static QThreadPool *playbackTileThreadPool();
    static PlaybackTile renderPlaybackTile(
        const DetailWindow &detail, const LaneStyle &style, int height, double tileStart,
        double tileEnd, int channels, int firstX, int lastX, double pixelScale);
    // A worker's tile of `generation`; one with no strips only ends its
    // request.
    // renderMs is how long the worker took, for the profile logs.
    void deliverPlaybackTile(
        quint64 generation, qint64 index, PlaybackTile tile, double renderMs = 0.0);
    // The view's parts, in the canvas's x, that no playback tile covers.
    std::vector<std::pair<int, int>> playbackTileGapsLocked(
        double visibleStart, double visibleEnd, int canvasWidth) const;
    int playbackTileRenderBudgetLocked(
        double visibleStart, double visibleEnd) const;
    bool playbackTilesCoverLocked(
        double visibleStart, double visibleEnd) const;
    std::vector<PlaybackTilePaint> playbackTilePaintsLocked(
        double visibleStart, double visibleEnd, int canvasWidth, int canvasHeight) const;
    void drawGridLocked(QPainter &painter, int width, int height,
                        double visibleStart, double visibleEnd, int channels) const;
    static void drawChannelSeparators(
        QPainter &painter, int width, int height, int channels, const QColor &color);
    // The row of the seam above lane `channel` (from 1) of `channels`, in a
    // plot `height` tall.
    static int laneSeamY(int height, int channels, int channel);
    static void drawContrastingLine(
        QPainter &painter, const QLineF &line,
        const QColor &foreground, const QColor &contrast);
    static QPainterPath buildSamplePath(const QPolygonF &samples);
    // The lowest lane's label and buttons, in a plot `height` tall of
    // `lanes` lanes.
    QRect lowestLaneHeadLocked(int height, int lanes) const;
    static std::pair<QRect, QRect> crosshairLabelRects(
        int width, int height, int x, int y,
        int valueTextWidth, int timeTextWidth, int textHeight,
        const QSizeF &reservedCorner = QSizeF(), const QRect &laneHead = QRect(),
        int widestValueTextWidth = 0, int widestTimeTextWidth = 0,
        const CrosshairReadout::Colors &colors = CrosshairReadout::Colors(), double textScale = 1.0,
        int topLaneBottom = 0);
    // These draw in the painter's pixels, pixelScale to a logical pixel
    // and deviceScale device pixels to one of the painter's.
    void drawOverviewLocked(QPainter &painter, int width, int height,
                            double visibleStart, double visibleEnd, int channels,
                            double pixelScale = 1.0) const;
    void drawDetailLocked(QPainter &painter, int width, int height,
                          double visibleStart, double visibleEnd, int channels,
                          double pixelScale = 1.0, double deviceScale = 1.0) const;
    void drawDetailSliceLocked(QPainter &painter, int width, int height,
                               double visibleStart, double visibleEnd, int channels,
                               int firstX, int lastX, double pixelScale = 1.0,
                               double deviceScale = 1.0) const;
    // With `ownership`, it draws the markers of those samples and the
    // segments from them, as the whole view would, whatever firstX and
    // lastX are; see WaveformSceneGraph::strokeOnlySegments.
    static void drawDetailSlice(
        QPainter &painter, const DetailWindow &detail, const LaneStyle &style,
        int width, int height, double visibleStart, double visibleEnd, int channels,
        int firstX, int lastX, double pixelScale, double deviceScale = 1.0,
        const SampleOwnership *ownership = nullptr);
    // The chunks a frame drawn directly shows its samples in, the view
    // starting at visibleStart, with `channels` lanes; see
    // kSampleChunkColumns. With `clipToView`, each is built for the
    // samples the view shows of it alone: for a frame that moved on by the
    // view's width or more since the last, whose chunks no later frame
    // shows, so that it builds no more than the view.
    std::optional<WaveformSceneGraph::Chunks> sampleChunksLocked(
        double visibleStart, int width, int height, int channels, bool clipToView = false) const;
    // The device column of the track's grid the view starts on (see
    // sampleChunksLocked), or NaN.
    double sampleChunkColumnLocked(double visibleStart) const;
    static quint64 nextDetailGeneration();
    // A sample's marker: a square of `size` centred on `point`, snapped to
    // whole device pixels.
    static QRectF sampleDot(QPointF point, double size, double deviceScale);
    // The lowest and highest value of each column between firstX and
    // lastX, joined to the next point's: a coarse, cheap stand-in for the
    // waveform where its playback tiles are still being made.
    static void drawDetailEnvelope(
        QPainter &painter, const DetailWindow &detail, const LaneStyle &style,
        int width, int height, double visibleStart, double visibleEnd, int channels,
        int firstX, int lastX);
    static double sampleSpacingPixels(
        const DetailWindow &detail, int pixelWidth, double visibleStart, double visibleEnd);
    static double detailPointTime(const DetailWindow &detail, int point);
    static std::pair<int, int> detailPointRange(
        const DetailWindow &detail, double visibleStart, double visibleEnd);
    // The detail's points between two times, for a worker.
    std::shared_ptr<const DetailWindow> detailSnapshotLocked(
        double startSeconds, double endSeconds) const;
    LaneStyle laneStyleLocked() const;
    // With the playhead drawn at `playheadX`, the crosshair's vertical line
    // gives way to it within 2 px of it (see CrosshairReadout::kYieldsWithin).
    // Its horizontal line and the level's plate are drawn at
    // crosshairValueOpacity of the painter's opacity, the rest at it. As
    // either fades out, what it shows holds as the last frame drew it.
    void drawCrosshair(QPainter &painter, int width, int height,
                       double visibleStart, double visibleEnd,
                       double playheadX = std::numeric_limits<double>::quiet_NaN());
    // The width of the widest level the readout shows, in its font (see
    // CrosshairReadout::plateRects).
    int crosshairWidestLevelWidthLocked();
    static void drawFpsOverlay(
        QPainter &painter, int width, int fpsValue, const QSizeF &reservedCorner);
    int displayedChannelCountLocked() const;
    bool channelIsMutedLocked(int channel) const;

    mutable QMutex m_stateMutex;
    void resetSource();
    quint32 m_audioTrack{0};
    QString m_sourcePath;
    QByteArray m_overviewData;
    double m_overviewCoverageSeconds{0.0};
    bool m_overviewComplete{false};
    QPointer<PlaybackClock> m_clock;
    // Now on the clock playback is stamped with; tests set their own.
    std::function<qint64()> m_nowNs{monotonicNowNs};
    QMetaObject::Connection m_clockConnection;
    // A copy of the clock's state, which the render thread evaluates.
    PlaybackClockState m_clockState;
    PlotPlaybackPosition m_plotPosition;
    ViewFollow::ScrubEdge m_scrubEdge;
    bool scrubAnimatingLocked() const { return m_clockState.scrubMoving() || m_scrubEdge.active(); }
    double m_durationSeconds{0.0};
    double m_zoomLevel{1.0};
    double m_presentedZoomLevel{1.0};
    // How the view is placed; see Follow.
    Follow m_follow{Follow::Playhead};
    // Detached: the time that stays at m_anchorFraction of the view's
    // width, at any zoom, so that a zoom about the pointer keeps the time
    // under it, also while a zoom out is handed over.
    double m_anchorSeconds{0.0};
    double m_anchorFraction{0.5};
    // Detached: where the playhead was in the view when the user last
    // placed it, and so which point glides it back (see ViewFollow::Arm).
    ViewFollow::Arm m_reattachArm{ViewFollow::Arm::None};
    // The same for the view a zoom out still shows while it is handed over.
    ViewFollow::Arm m_shownReattachArm{ViewFollow::Arm::None};
    // Gliding: where the playhead was as the glide began, in the track and
    // in the view's width.
    double m_glideFrom{0.0};
    double m_glideFromFraction{kReattachViewFraction};
    // The time the plot last asked to seek to while detached, or NaN; see
    // kOwnSeekToleranceSeconds. Once a jump has landed there, a later jump
    // is the same seek only from there, as the engine confirms it: a seek
    // that lands there again from elsewhere, such as Shift+Left five
    // seconds on, is another.
    double m_ownSeekSeconds{std::numeric_limits<double>::quiet_NaN()};
    bool m_ownSeekLanded{false};
    // A middle-drag: whether the button is down, whether it has moved far
    // enough to pan, where it was pressed, and where the pan last
    // started from, as the view's unrounded start and the pointer's x.
    bool m_panPressed{false};
    QPointF m_panScenePosition;
    bool m_panning{false};
    QPointF m_panPressPosition;
    // Whether the press stopped autoscroll, so that its release starts
    // none.
    bool m_panStopsAutoscroll{false};
    // Whether a middle press holds a view that followed the playhead where
    // it was, for the pan or the autoscroll it leads to: the time under the
    // pointer stays from the press, not only from the drag distance (it
    // moved on by a tenth meanwhile, H20). Detached in all but name, as
    // nothing moved it yet: the plot says it is moved once a pan or
    // autoscroll moves it, so that a click to autoscroll says nothing
    // (#655). Under the state mutex.
    bool m_pressHolds{false};
    double m_panOriginStart{0.0};
    double m_panOriginX{0.0};
    // Whether autoscroll moves the view (see m_autoscroll): nothing glides
    // back until it stops. A view brought back to the playhead ends it.
    bool m_autoscrolling{false};
    // detached, on the GUI thread, and as frames compare it.
    bool m_detached{false};
    // The autoscrolling last told, on the GUI thread.
    bool m_autoscrollingShown{false};
    std::atomic_bool m_detachedShown{false};
    std::atomic_bool m_detachedCheckPending{false};
    bool m_zoomOutHandoffPending{false};
    bool m_playing{false};
    bool m_zoomEnabled{true};
    bool m_gridEnabled{false};
    bool m_crosshairEnabled{false};
    double m_crosshairOpacity{1.0};
    double m_crosshairValueOpacity{1.0};
    // The crosshair as the last frame drew it: where its lines were and
    // what its plates said. Fading out, the crosshair holds it, the whole
    // of it, or the level's part as that alone fades: its time counted on
    // under autoscroll as it faded. None once a frame draws no crosshair.
    struct DrawnCrosshair {
        double lineX{0.0};
        int y{0};
        QString time;
        QString level;
        bool valid{false};
        // Whether its vertical line gave way to the playhead.
        bool lineYielded{false};
    };
    DrawnCrosshair m_drawnCrosshair;
    // Whether crosshairOpacity, or crosshairValueOpacity, last went down:
    // it is fading out, and shows what it held.
    bool m_crosshairHeld{false};
    bool m_crosshairValueHeld{false};
    bool m_showFpsOverlay{false};
    QSizeF m_reservedCorner;
    QRectF m_laneHeadBounds;
    // crosshairWidestLevelWidthLocked's, for the readout's font.
    CrosshairReadout::WidestWidth m_crosshairWidestLevel;
    int m_viewMode{0};
    qulonglong m_mutedChannelsMask{0};
    qulonglong m_soloedChannelsMask{0};
    Colors m_colors;
    double m_markerSeconds{-1.0};
    bool m_playheadVisible{true};
    double m_markerXLaidOut{std::numeric_limits<double>::quiet_NaN()};
    double m_markerX{std::numeric_limits<double>::quiet_NaN()};
    void publishMarkerX(double x);
    int m_channelCountHint{1};
    int m_channelCount{0};
    int m_sampleRateHz{0};
    bool m_hoverActive{false};
    // Whether a button pressed on the plot is held: the item has the
    // pointer's grab, and no hover, until the release.
    bool m_pointerHeld{false};
    QPointF m_hoverPosition;
    bool pointerOnLocked() const { return m_hoverActive || m_pointerHeld; }
    // pointerOn as last told, on the GUI thread; publishPointerOn tells a
    // change.
    bool m_pointerOnShown{false};
    void publishPointerOn();
    void setPointerHeld(bool held);
    DetailWindow m_detail;
    // Changes when the detail may hold other data for the same frames,
    // such as another file's: a sample chunk built from one window holds
    // for the next only while it is the same.
    quint64 m_detailSourceEpoch{0};
    // The column the last frame drawn in chunks started on; NaN after one
    // that was not.
    double m_lastSampleChunkColumn{std::numeric_limits<double>::quiet_NaN()};
    // Whether the last frame drawn in chunks clipped them to its view.
    bool m_sampleChunksClipped{false};
    // Whether the last frame drawn found playback frames capped; see
    // kFastScrollCapPixelsPerSecond.
    bool m_fastScrollCapped{false};
    // The refresh rate of the window's screen; 0 if unknown.
    double m_refreshRateHz{0.0};
    // When the next capped frame is due. Frames keep to a grid of the
    // cap's interval from the first, so that a timer that wakes a little
    // late delays only its own frame, not the ones after it; 0 while
    // frames are not capped.
    qint64 m_nextCappedFrameNs{0};
    bool m_zoomFallbackToOverview{false};
    // The cache, the staged cache and the playback tiles are in device
    // pixels.
    QImage m_cache;
    bool m_cacheDirty{true};
    // Whether the cache holds a waveform, rather than the bare floor, and
    // whether it stands in for the view's detail: the overview at a scale
    // that is not the picture's (overviewProvisionalLocked), or detail of
    // another zoom or of part of the view.
    bool m_cacheShowsWaveform{false};
    bool m_cacheWaveformProvisional{false};
    // Whether a frame has been painted for the source, and whether one of
    // them drew its waveform (see pictureReady).
    bool m_framePainted{false};
    bool m_waveformPainted{false};
    // pictureReady; the GUI thread's.
    bool m_pictureReady{false};
    // Whether the hidden item fetches its standby detail (see
    // updateStandbyFetch); the GUI thread's. A source whose standby detail
    // could not be read is not fetched again while hidden: shown, the item
    // asks for its detail as ever.
    bool m_standbyFetch{false};
    bool m_standbyFetchFailed{false};
    int m_cachedViewportWidth{0};
    int m_cachedViewportHeight{0};
    double m_cacheStartSeconds{0.0};
    double m_cacheEndSeconds{0.0};
    double m_cacheSecondsPerPixel{0.0};
    quint32 m_cacheFramesPerPoint{0};
    int m_cacheDisplayedChannels{0};
    // The detail windows that have come, or failed to, and how many had
    // when the cache was drawn. While the view has no detail, playback
    // that leaves the cache has it drawn again only once another has
    // come: with nothing new to draw it from, it would be drawn, and
    // uploaded, again for every frame at a deep zoom. The part of the view
    // it still covers shows until then.
    quint64 m_detailArrivals{0};
    quint64 m_cacheDetailArrivals{0};
    // The columns of the staged cache a paint draws.
    static constexpr int kStagedCacheColumnsPerPaint = 128;
    QImage m_stagedCache;
    double m_stagedCacheStartSeconds{0.0};
    double m_stagedCacheEndSeconds{0.0};
    double m_stagedCacheSecondsPerPixel{0.0};
    quint32 m_stagedCacheFramesPerPoint{0};
    int m_stagedCacheDisplayedChannels{0};
    int m_stagedCacheNextX{0};
    // The viewport the staged cache is for, in device pixels.
    int m_stagedCacheViewportWidth{0};
    int m_stagedCacheViewportHeight{0};
    bool m_stagedCacheCommitsDeferredZoom{false};
    // The step the next paint takes with a deferred zoom out, as the GUI
    // thread decided it before the frame (prepareFrame) and published the
    // frame's range from it, so that the band and the plot show the zoom
    // in the same frame. Without it, as outside a window, or once the
    // staged cache it was decided for has gone, the paint decides itself.
    std::optional<DeferredZoomStep> m_frameDeferredZoomStep;
    // The time the GUI thread started the frame at and published its range
    // for (prepareFrame), which its paint draws playback at; none outside a
    // frame of the window.
    std::optional<qint64> m_frameNs;
    std::map<qint64, PlaybackTile> m_playbackTiles;
    double m_playbackTileSecondsPerPixel{0.0};
    int m_playbackTileHeight{0};
    quint32 m_playbackTileFramesPerPoint{0};
    int m_playbackTileDisplayedChannels{0};
    // Changes whenever the tiles are dropped, so that the tiles of workers
    // still making them for the old ones are not taken.
    quint64 m_playbackTileGeneration{0};
    // The tiles workers are making.
    std::set<qint64> m_playbackTilesPending;
    std::shared_ptr<PlaybackTileWorkers> m_playbackTileWorkers{
        std::make_shared<PlaybackTileWorkers>()};
    // Tests make tiles at once, on the calling thread.
    bool m_playbackTilesInline{false};
    // Tests set 0 to draw samples at any spacing as the curves and
    // antialiased markers drawn from kStraightSamplePixelsPerSample.
    double m_straightSamplePixelsPerSample{kStraightSamplePixelsPerSample};
    void invalidateDetailRequestLocked();
    std::shared_ptr<std::atomic_bool> m_decodeCancelled;
    bool m_decodeActive{false};
    std::function<QByteArray(const QString &, quint32, double, double, int,
                            const std::shared_ptr<std::atomic_bool> &)> m_decodeWindow{decodeWindow};
    quint64 m_requestGeneration{0};
    bool m_requestInFlight{false};
    double m_requestedStartSeconds{0.0};
    double m_requestedEndSeconds{0.0};
    int m_requestedMaxPoints{0};
    int m_requestedRenderWidth{0};
    bool m_fpsInitialized{false};
    int m_fpsValue{0};
    int m_fpsAccumFrames{0};
    double m_fpsAccumSeconds{0.0};
    std::chrono::steady_clock::time_point m_lastFrameTime;
    QMetaObject::Connection m_frameSwappedConnection;
    QMetaObject::Connection m_frameRangeConnection;
    QMetaObject::Connection m_frameSyncedConnection;
    QMetaObject::Connection m_windowVisibilityConnection;
    QPointer<WindowPresence> m_windowPresence;
    QMetaObject::Connection m_windowPresenceConnection;
    QMetaObject::Connection m_screenConnection;
    QMetaObject::Connection m_refreshRateConnection;
    // A screen's refresh rate; tests set their own.
    std::function<double(const QScreen &)> m_screenRefreshRate{screenRefreshRate};
    static double screenRefreshRate(const QScreen &screen);
    QTimer m_requestTimer;
    WaveformReaderLease m_readerLease{WaveformReaderLease::Kind::View};
    // Wakes the next playback frame, with the other views of the window.
    QPointer<PlaybackFrameScheduler> m_frameScheduler;
    // How many playback frames the item has asked for, for tests.
    quint64 m_playbackFrameRequests{0};
    // How many frames of the window the item has asked for without
    // drawing the view, for tests.
    quint64 m_windowFrameRequests{0};
    // When a frame was last asked for right after a swap, which then
    // starts with the next refresh; -1 once it has started.
    qint64 m_frameRequestedWithRefreshNs{-1};
    // frameChangeSecondsLocked of the frame painted last; NaN, due at
    // once, until the first and while playback tiles are still drawn.
    double m_paintedFrameChangeSeconds{std::numeric_limits<double>::quiet_NaN()};
    // The view publishVisibleRange last published, on the GUI thread.
    double m_visibleStartSeconds{std::numeric_limits<double>::quiet_NaN()};
    double m_visibleEndSeconds{std::numeric_limits<double>::quiet_NaN()};
    // The part of the track the last frame showed. The scrub gesture starts here.
    std::pair<double, double> m_drawnRange{std::numeric_limits<double>::quiet_NaN(),
        std::numeric_limits<double>::quiet_NaN()};
    std::atomic_bool m_guiContinuationQueued{false};
    std::atomic_bool m_guiRepaintPending{false};
    std::atomic_bool m_samplePointsNotificationPending{false};
    std::atomic_bool m_pictureCheckPending{false};
#if defined(FERROUS_ENABLE_PROFILE_LOGS) && FERROUS_ENABLE_PROFILE_LOGS
    ProfileState m_profile;
#endif
    // Autoscroll after a middle click; see startAutoscroll.
    ViewAutoscroll m_autoscroll{
        this,
        [this](double viewsPerSecond, double seconds) {
            return autoscrollBy(viewsPerSecond, seconds);
        },
        [this]() { return m_nowNs(); }};
};
