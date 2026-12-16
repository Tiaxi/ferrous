// SPDX-License-Identifier: GPL-3.0-or-later

#include "QmlSmokeTest.h"

#include <Kirigami/Platform/Units>
#include <QShortcut>

#include <gst/gst.h>

// The centered spectrogram's view following the playhead, as the waveform's
// does (tst_qml_smoke_waveform_follow.cpp): a middle-drag detaches it, as
// autoscroll after a middle click does, the
// wheel zooms about the pointer while detached, the playhead reaching 85 %
// of a detached view glides it back, and seeks, track changes, a mode
// switch and Follow Playhead bring it back at once. The lanes of a plot
// share the view, and the analysis decodes it where it is.
class SpectrogramFollowSmokeTest : public QmlSmokeTest {
    Q_OBJECT

public:
    using QmlSmokeTest::QmlSmokeTest;

private slots:
    void middleDragDetachesAndPans();
    void middleDragPansEveryLaneOfThePlot();
    void lanesOfASurfaceShareTheirView();
    void middleDragInRollingModeOrOfTheWholeTrackDoesNothing();
    void wheelZoomsAboutThePointerWhileDetached();
    void wheelZoomsAboutThePlayheadWhileFollowing();
    void zoomAfterScrubKeepsThePlayheadAndRefillsTheView_data();
    void zoomAfterScrubKeepsThePlayheadAndRefillsTheView();
    void wheelZoomsAboutThePointerAtAnEndOfTheTrack();
    void farPanShowsTheOldCanvasAtItsOwnTimes();
    void detachedViewGlidesBackFromItsReattachPoint();
    void playheadPastTheReattachPointGlidesBackAtTheEdge();
    void playheadPastTheViewLeavesIt();
    void noGlideStartsWhileAMiddlePressHoldsTheView_data();
    void noGlideStartsWhileAMiddlePressHoldsTheView();
    void pausedViewNeverGlidesBack();
    void pauseSamplePastTheEdgeStartsNoGlide();
    void rollingViewIsNotHeldOrArmed();
    void dragHeldThroughATrackChangeStillHoldsTheView();
    void viewArmedForTheEdgeFollowsANewTrack_data();
    void viewArmedForTheEdgeFollowsANewTrack();
    void ownSeekKeepsTheViewAndOthersBringItBack_data();
    void ownSeekKeepsTheViewAndOthersBringItBack();
    void followPlayheadReattachesAtOnce_data();
    void followPlayheadReattachesAtOnce();
    void followPlayheadMovesThePlayheadWithTheColumns();
    void followPlayheadAtTheHoldThresholdKeepsTheBandWithThePlot();
    void movedViewKeepsWhatItShowsWhileItsColumnsCome();
    void staleChunksAfterFastPansAreDiscarded();
    void secondRefillKeepsTheColumnsTheFirstDrew();
    void replayOfTheSameFileKeepsItsColumns();
    void panBackDrawsTheColumnsItUncoversWhileHeld();
    void panOnDrawsTheColumnsItUncoversWhileHeld();
    void panOnWhilePlayingDrawsEachColumnOnceUnderItsTime_data();
    void panOnWhilePlayingDrawsEachColumnOnceUnderItsTime();
    void panBackOfAFullScreenViewFollowsItInEveryFrame();
    void panBackLeavesTheRasterizationUnderWayToFinish();
    void refillForAWiderViewKeepsTheColumnsOfTheViewBefore();
    void gstreamerMovedViewIsDecodedAndSeeksBringItBack();
    void autoscrollMovesByThePointersDistance();
    void autoscrollMovesEveryLaneOfThePlot();
    void autoscrollInRollingModeOrOfTheWholeTrackDoesNothing();
    void autoscrollArmsTheReattachPointWhenItStops_data();
    void autoscrollArmsTheReattachPointWhenItStops();
    void autoscrollStopsAsTheViewComesBack_data();
    void autoscrollStopsAsTheViewComesBack();
    void autoscrollInAWindow();
    void panShowsAClosedHand();
    void panFadesTheCrosshairsValue_data();
    void panFadesTheCrosshairsValue();
    void crosshairStaysWholeThroughAMiddleDrag_data();
    void crosshairStaysWholeThroughAMiddleDrag();
    void crosshairTimeHoldsThroughAPan();
    void crosshairIsOneColumnInEveryFrame_data();
    void crosshairIsOneColumnInEveryFrame();
    void panStartsFromTheTimeTheCrosshairShowed();
    void panHoldsTheTimeShownAtASubpixelPress();
    void panHoldsTheGrabbedColumnAtFractionalPositions_data();
    void panHoldsTheGrabbedColumnAtFractionalPositions();
    void panDrawsEachColumnWhereARasterizationOfTheViewDoes_data();
    void panDrawsEachColumnWhereARasterizationOfTheViewDoes();
    void panReadsTheLevelOfTheColumnGrabbed_data();
    void panReadsTheLevelOfTheColumnGrabbed();
    void panHeldAtAnEndOfTheTrackStaysThere_data();
    void panHeldAtAnEndOfTheTrackStaysThere();
};

namespace {

// A pane 400 px wide of a 120 s track at 48 kHz, its columns 1024 samples
// apart and a pixel each: 46.875 columns a second, so the view shows 400
// columns, 8.53 s. Every column of the track is decoded.
constexpr double kWidth = 400.0;
constexpr int kWindow = 400;
constexpr int kRate = 48'000;
constexpr int kHop = 1'024;
constexpr double kColumnsPerSecond = static_cast<double>(kRate) / kHop;
constexpr int kColumns = 5'625;
constexpr int kBins = 16;

qint64 columnAt(double seconds) {
    return static_cast<qint64>(std::floor(seconds * kColumnsPerSecond));
}

double positionOf(SpectrogramItem &item) {
    QMutexLocker lock(&item.m_stateMutex);
    return std::max(0.0, item.currentRenderPositionSecondsLocked(item.m_now()));
}

SpectrogramItem::CenteredView viewOf(SpectrogramItem &item) {
    QMutexLocker lock(&item.m_stateMutex);
    return item.centeredViewLocked(
        std::max(0.0, item.currentRenderPositionSecondsLocked(item.m_now())),
        item.canvasWidthLocked(), item.canvasHeightLocked(), item.canvasZoomLocked(),
        kColumnsPerSecond);
}

// Where a view that follows the playhead starts.
qint64 followingLeftOf(SpectrogramItem &item) {
    return std::clamp<qint64>(
        columnAt(positionOf(item)) - kWindow / 2, 0, kColumns - kWindow);
}

ViewFollow::Mode modeOf(SpectrogramItem &item) {
    QMutexLocker lock(&item.m_stateMutex);
    return item.followStateLocked(
        std::max(0.0, item.currentRenderPositionSecondsLocked(item.m_now()))).mode;
}

// Where the playhead is in the view's width, from 0 to 1.
double playheadFraction(SpectrogramItem &item) {
    return static_cast<double>(columnAt(positionOf(item)) - viewOf(item).left) / kWindow;
}

void sendMouse(SpectrogramItem &item, QEvent::Type type, double x,
               Qt::MouseButton button, Qt::MouseButtons buttons) {
    QMouseEvent event(type, QPointF(x, 40.0), QPointF(x, 40.0), button, buttons, Qt::NoModifier);
    if (type == QEvent::MouseButtonPress) {
        item.mousePressEvent(&event);
    } else if (type == QEvent::MouseMove) {
        item.mouseMoveEvent(&event);
    } else {
        item.mouseReleaseEvent(&event);
    }
}

// A middle-drag from `fromX` to `toX`, in steps, as the pointer moves.
void middleDrag(SpectrogramItem &item, double fromX, double toX) {
    sendMouse(item, QEvent::MouseButtonPress, fromX, Qt::MiddleButton, Qt::MiddleButton);
    for (int step = 1; step <= 4; ++step) {
        sendMouse(item, QEvent::MouseMove, fromX + (toX - fromX) * step / 4.0,
                  Qt::NoButton, Qt::MiddleButton);
    }
    sendMouse(item, QEvent::MouseButtonRelease, toX, Qt::MiddleButton, Qt::NoButton);
}

// A middle click at `x`, which starts autoscroll, or stops it.
void middleClick(SpectrogramItem &item, double x) {
    middleDrag(item, x, x);
}

// The pointer at `x` of the item, as autoscroll follows it in the window.
void pointerAt(SpectrogramItem &item, double x) {
    item.m_autoscroll.pointerMoved(item.mapToScene(QPointF(x, 40.0)));
}

void frame(SpectrogramItem &item);

// `seconds` of the window's frames, 60 a second, as autoscroll moves the
// view with them.
void autoscrollFor(SpectrogramItem &item, TestTime &time, double seconds) {
    for (int step = 0; step < std::lround(seconds * 60.0); ++step) {
        time.advance(1.0 / 60.0);
        item.m_autoscroll.frameShown();
        frame(item);
    }
    // What the lanes are told of the view, queued.
    QCoreApplication::processEvents();
}

void wheelAt(SpectrogramItem &item, double x, int delta) {
    QWheelEvent wheel(QPointF(x, 40.0), QPointF(x, 40.0), QPoint(), QPoint(0, delta),
        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    item.wheelEvent(&wheel);
}

// A right-click at `x`, which seeks there; returns the time it asked for.
double rightClickAt(SpectrogramItem &item, double x) {
    QSignalSpy seeks(&item, &SpectrogramItem::seekRequested);
    sendMouse(item, QEvent::MouseButtonPress, x, Qt::RightButton, Qt::RightButton);
    return seeks.isEmpty() ? std::numeric_limits<double>::quiet_NaN()
                           : seeks.first().first().toDouble();
}

// The engine's sample of a seek that has landed at `seconds`, as
// BridgeClient takes it.
void engineLands(SpectrogramItem &item, double seconds) {
    PlaybackClock &clock = testClock(item);
    PlaybackSample sample;
    sample.positionSeconds = seconds;
    sample.sampledAtNs = clock.nowNs();
    sample.advancing = item.isPlaying();
    sample.trackToken = clock.state().trackToken;
    clock.applySample(sample, true);
}

// A frame of the window, which publishes the view it shows, after which
// the item looks at its view again.
void frame(SpectrogramItem &item) {
    windowFrame(item);
}

// The track's columns, all of them, for track `token` of a session of
// `generation`.
void feedTrack(SpectrogramItem &item, quint64 token = 1, quint64 generation = 1) {
    item.feedPrecomputedChunk(QByteArray(kBins * kColumns, '\x50'), kBins, 0, kColumns, 0,
        kColumns, kRate, kHop, true, true, token, true, generation, 0, 2'048,
        quint64(120) * kRate, kColumns);
}

// A restart of the session for track 1, of `generation`, from column
// `start`, as the analysis sends it: the analysis thread's reset, then the
// worker's, which waits for the session's first columns. A refill of the
// centered view keeps the track's columns (src/analysis/mod.rs,
// refill_centered_spectrogram); a restart for other settings clears them.
void restartSession(SpectrogramItem &item, qint64 start, quint64 generation, bool clearsHistory) {
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, clearsHistory,
        generation);
    item.feedPrecomputedChunk(QByteArray(), kBins, 0, 0, static_cast<int>(start), kColumns, kRate,
        kHop, false, true, 1, clearsHistory, generation, 0, 2'048, quint64(120) * kRate, kColumns);
}

// `count` columns of track 1 from column `start`, of a session of
// `generation`, each `value` throughout.
void sessionColumns(SpectrogramItem &item, qint64 start, qint64 count, quint64 generation,
                    char value) {
    item.feedPrecomputedChunk(QByteArray(kBins * static_cast<int>(count), value), kBins, 0,
        static_cast<int>(count), static_cast<int>(start), kColumns, kRate, kHop, false, false, 1,
        false, generation, 0, 2'048, quint64(120) * kRate, kColumns);
}

// Empty when the ring holds the columns from `left` to `right` as the
// session that sent `value` drew them; else what it holds instead.
QString ringUnlike(SpectrogramItem &item, qint64 left, qint64 right, char value) {
    QMutexLocker lock(&item.m_stateMutex);
    for (qint64 column = left; column <= right; ++column) {
        const quint8 *data = item.ringColumnLocked(column, false);
        if (data == nullptr || data[0] != static_cast<quint8>(value)) {
            return QStringLiteral("column %1 of %2..%3 is %4").arg(column).arg(left).arg(right)
                .arg(data == nullptr ? QStringLiteral("missing")
                                     : QStringLiteral("another session's"));
        }
    }
    return QString();
}

// The item, centered and kWidth wide, plays the track from `position`, on
// the test's time.
void prepare(SpectrogramItem &item, TestTime &time, double position, bool playing = true) {
    time.drive(item);
    item.setWidth(kWidth);
    item.setHeight(100.0);
    item.setDisplayMode(1);
    item.setZoomEnabled(true);
    item.setCrosshairEnabled(true);
    feedTrack(item);
    setTestPosition(item, position, 1);
    item.setPlaying(playing);
    setTestPosition(item, position, 1);
    frame(item);
}

// The view's zoom requests reach it, as SpectrogramSurface passes them on.
void takeZoomRequests(SpectrogramItem &item) {
    QObject::connect(&item, &SpectrogramItem::zoomRequested, &item,
        [&item](double zoom) { item.setZoomLevel(zoom); });
}

// `seconds` of a stereo 48 kHz sawtooth, as a 16-bit WAV file at `path`.
bool writeWav(const QString &path, double seconds) {
    const auto frames = static_cast<quint32>(seconds * 48'000);
    QByteArray wav("RIFF", 4);
    appendLe<quint32>(wav, 36 + frames * 4);
    wav.append("WAVEfmt ", 8);
    appendLe<quint32>(wav, 16);
    appendLe<quint16>(wav, 1);
    appendLe<quint16>(wav, 2);
    appendLe<quint32>(wav, 48'000);
    appendLe<quint32>(wav, 48'000 * 4);
    appendLe<quint16>(wav, 4);
    appendLe<quint16>(wav, 16);
    wav.append("data", 4);
    appendLe<quint32>(wav, frames * 4);
    for (quint32 frame = 0; frame < frames; ++frame) {
        const qint16 sample = static_cast<qint16>((frame % 48) * 512);
        appendLe<qint16>(wav, sample);
        appendLe<qint16>(wav, -sample);
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(wav) == wav.size();
}

} // namespace

// A middle-drag pans a zoomed centered view, which then stays where it was
// put while playback goes on; the column grabbed stays under the pointer.
void SpectrogramFollowSmokeTest::middleDragDetachesAndPans() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    QSignalSpy detachedChanges(&item, &SpectrogramItem::detachedChanged);
    const qint64 following = viewOf(item).left;
    QCOMPARE(following, columnAt(60.0) - kWindow / 2);
    QVERIFY(viewOf(item).scrolls);

    // A click, or a move short of a drag, pans nothing: it starts
    // autoscroll, which holds the view where it is until the pointer moves.
    for (const double to : {200.0, 201.0}) {
        middleDrag(item, 200.0, to);
        QVERIFY(item.m_autoscroll.active());
        QVERIFY(item.detached());
        QCOMPARE(viewOf(item).left, following);
        item.followPlayhead();
        QCoreApplication::processEvents();
        QVERIFY(!item.m_autoscroll.active());
    }
    QVERIFY(!item.detached());
    QCOMPARE(viewOf(item).left, following);
    QCOMPARE(detachedChanges.count(), 4);
    detachedChanges.clear();

    // 200 px to the left: the view moves on by 200 columns, and stays. A
    // drag starts no autoscroll.
    middleDrag(item, 300.0, 100.0);
    QVERIFY(item.detached());
    QVERIFY(!item.m_autoscroll.active());
    QCOMPARE(detachedChanges.count(), 1);
    QCOMPARE(viewOf(item).left, following + 200);
    QVERIFY(!viewOf(item).scrolls);
    time.advance(1.0);
    frame(item);
    QVERIFY(item.detached());
    QCOMPARE(viewOf(item).left, following + 200);
    // The seek bar's band marks the view where it was put.
    QVERIFY(std::abs(item.visibleStartSeconds()
                     - static_cast<double>(following + 200) / kColumnsPerSecond) < 1e-9);
    QVERIFY(std::abs(item.visibleEndSeconds()
                     - static_cast<double>(following + 200 + kWindow) / kColumnsPerSecond) < 1e-9);
    // Back by 300 px.
    middleDrag(item, 100.0, 400.0);
    QCOMPARE(viewOf(item).left, following - 100);
    QCOMPARE(detachedChanges.count(), 1);

    // Held at the start of the track, a move back moves the view at once.
    SpectrogramItem early;
    TestTime earlyTime;
    prepare(early, earlyTime, 6.0);
    sendMouse(early, QEvent::MouseButtonPress, 100.0, Qt::MiddleButton, Qt::MiddleButton);
    sendMouse(early, QEvent::MouseMove, 300.0, Qt::NoButton, Qt::MiddleButton);
    QCOMPARE(viewOf(early).left, qint64(0));
    sendMouse(early, QEvent::MouseMove, 290.0, Qt::NoButton, Qt::MiddleButton);
    QCOMPARE(viewOf(early).left, qint64(10));
    sendMouse(early, QEvent::MouseButtonRelease, 290.0, Qt::MiddleButton, Qt::NoButton);
    // And at its end.
    SpectrogramItem late;
    TestTime lateTime;
    prepare(late, lateTime, 118.0, false);
    QCOMPARE(viewOf(late).left, qint64(kColumns - kWindow));
    sendMouse(late, QEvent::MouseButtonPress, 300.0, Qt::MiddleButton, Qt::MiddleButton);
    sendMouse(late, QEvent::MouseMove, 100.0, Qt::NoButton, Qt::MiddleButton);
    QCOMPARE(viewOf(late).left, qint64(kColumns - kWindow));
    sendMouse(late, QEvent::MouseMove, 110.0, Qt::NoButton, Qt::MiddleButton);
    QCOMPARE(viewOf(late).left, qint64(kColumns - kWindow - 10));
    sendMouse(late, QEvent::MouseButtonRelease, 110.0, Qt::MiddleButton, Qt::NoButton);
    QVERIFY(late.detached());
}

// The lanes of a plot, a channel each, show one view: a drag on one moves
// all of them, and Follow Playhead on any brings all of them back.
void SpectrogramFollowSmokeTest::middleDragPansEveryLaneOfThePlot() {
    SpectrogramViewFollow follow;
    SpectrogramItem left;
    SpectrogramItem right;
    TestTime time;
    left.setViewFollow(&follow);
    right.setViewFollow(&follow);
    prepare(left, time, 60.0);
    prepare(right, time, 60.0);
    middleDrag(right, 300.0, 100.0);
    QVERIFY(left.detached() && right.detached());
    QCOMPARE(viewOf(left).left, viewOf(right).left);
    QCOMPARE(viewOf(left).left, columnAt(60.0) - kWindow / 2 + 200);
    // A seek from elsewhere, which each lane hears, is taken once.
    testClock(left).holdAt(20.0);
    testClock(right).holdAt(20.0);
    QVERIFY(!left.detached() && !right.detached());
    middleDrag(left, 100.0, 300.0);
    QVERIFY(right.detached());
    left.followPlayhead();
    QVERIFY(!left.detached() && !right.detached());
    QCOMPARE(viewOf(right).left, followingLeftOf(right));
    // A lane given no view of the plot's has one of its own.
    right.setViewFollow(nullptr);
    QVERIFY(right.viewFollow() != nullptr && right.viewFollow() != &follow);
}

// The lanes SpectrogramSurface makes, a channel each, share one view, which
// the surface tells detached of; Reset Zoom brings it back to the playhead.
void SpectrogramFollowSmokeTest::lanesOfASurfaceShareTheirView() {
    qmlRegisterType<SpectrogramItem>("FerrousUi", 1, 0, "SpectrogramItem");
    qmlRegisterType<SpectrogramViewFollow>("FerrousUi", 1, 0, "SpectrogramViewFollow");
    QQmlApplicationEngine engine;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QString errorText;
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Window 2.15
import "components" as Components
import "viewers" as Viewers

Window {
    id: paletteRoot
    width: 600
    height: 240
    visible: true

    QtObject {
        id: bridge
        property string playbackState: "Paused"
        property int spectrogramViewMode: 1
        property int spectrogramDisplayMode: 1
        property real dbRange: 90
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property bool showFps: false
        property int sampleRateHz: 48000
        property bool showSpectrogramCrosshair: true
        property bool showSpectrogramScale: false
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property int channelButtonsVisibility: 1
        property var mutedChannels: []
        property var soloedChannels: []
        property bool showLevelMeter: false
        property string currentTrackPath: "/fixture/track.flac"
        property bool waveformEndsEarly: false
        property real waveformCoverageSeconds: 0
        property var currentTrackChannelLabels: []
        property bool connected: true
        property real durationSeconds: 0
        property int currentTrackChannels: 2
        signal precomputedSpectrogramChannelsReady(int channelCount, bool bufferReset)
        signal playbackChanged()
        function isChannelSilent(channelIndex) { return false }
        function setSpectrogramZoomLevel(level) {}
        function registerSpectrogramItem(item, channelIndex) {}
        function unregisterSpectrogramItem(item) {}
        function setSpectrogramWidgetWidth(width) {}
        function toggleChannelMute(channelIndex) {}
        function soloChannel(channelIndex) {}
    }

    Components.UiPalette { id: palette; windowRoot: paletteRoot }

    Viewers.SpectrogramSurface {
        objectName: "followSpectrogramSurface"
        anchors.fill: parent
        uiBridge: bridge
        uiPalette: palette
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *surface = qobject_cast<QQuickItem *>(
        root->findChild<QObject *>(QStringLiteral("followSpectrogramSurface")));
    QVERIFY(surface != nullptr);
    QList<SpectrogramItem *> lanes;
    QTRY_VERIFY([&]() {
        lanes.clear();
        collectQuickItems(surface, &lanes);
        return lanes.size() == 2;
    }());
    SpectrogramViewFollow *shared = lanes[0]->viewFollow();
    QVERIFY(shared != nullptr);
    QCOMPARE(lanes[1]->viewFollow(), shared);
    QVERIFY(!surface->property("detached").toBool());
    shared->detach(30.0, 0.5);
    QVERIFY(lanes[0]->detached() && lanes[1]->detached());
    QVERIFY(surface->property("detached").toBool());
    QVERIFY(QMetaObject::invokeMethod(surface, "followPlayhead"));
    QVERIFY(!surface->property("detached").toBool());
    shared->detach(30.0, 0.5);
    QVERIFY(QMetaObject::invokeMethod(surface, "resetZoom"));
    QVERIFY(!surface->property("detached").toBool() && !lanes[1]->detached());
}

// A rolling view stays live, and a view of the whole track has nowhere to
// pan to.
void SpectrogramFollowSmokeTest::middleDragInRollingModeOrOfTheWholeTrackDoesNothing() {
    SpectrogramItem rolling;
    TestTime time;
    prepare(rolling, time, 60.0);
    rolling.setDisplayMode(0);
    middleDrag(rolling, 300.0, 100.0);
    QVERIFY(!rolling.detached());

    // 5,200 of the 5,625 columns: the whole track shows.
    SpectrogramItem whole;
    TestTime wholeTime;
    prepare(whole, wholeTime, 60.0);
    whole.setWidth(5'200.0);
    QCOMPARE(viewOf(whole).left, qint64(0));
    middleDrag(whole, 3'000.0, 1'000.0);
    QVERIFY(!whole.detached());
    QCOMPARE(viewOf(whole).left, qint64(0));
}

// Detached, the wheel zooms about the pointer: the time under it stays
// there, in the view the zoom asks for, and the view stays detached.
void SpectrogramFollowSmokeTest::wheelZoomsAboutThePointerWhileDetached() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    takeZoomRequests(item);
    middleDrag(item, 300.0, 100.0);
    QVERIFY(item.detached());
    const double pointer = 100.0;
    double before = 0.0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        before = item.viewSecondsAtLocked(pointer);
    }
    QVERIFY(std::abs(before - (static_cast<double>(viewOf(item).left) + pointer)
                / kColumnsPerSecond) < 1e-9);
    for (const int delta : {240, -120, 360}) {
        wheelAt(item, pointer, delta);
        QVERIFY(item.detached());
        const SpectrogramViewFollow::Snapshot follow = item.viewFollow()->snapshot();
        QVERIFY(std::abs(follow.anchorSeconds - before) < 1e-9);
        QCOMPARE(follow.anchorFraction, pointer / kWidth);
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_awaitingZoomData);
        // The view the zoom asks for has the time at the pointer, to within
        // a column of its own.
        const auto target = item.centeredZoomTargetLocked(
            item.canvasWidthLocked(), 60.0, kColumnsPerSecond);
        QVERIFY(target.valid);
        const double at = (static_cast<double>(target.range.left)
                              + pointer * item.m_canvasScale / target.canvasZoom)
            / target.columnsPerSecond;
        QVERIFY2(std::abs(at - before) <= 1.0 / target.columnsPerSecond,
            qPrintable(QStringLiteral("%1 for %2").arg(at).arg(before)));
        // The preview scales about it.
        QCOMPARE(item.zoomPreviewPivotSecondsLocked(60.0, false), before);
        // The time under the pointer as it shows stays.
        QVERIFY(std::abs(item.viewSecondsAtLocked(pointer) - before)
            <= 1.0 / target.columnsPerSecond);
    }
}

void SpectrogramFollowSmokeTest::zoomAfterScrubKeepsThePlayheadAndRefillsTheView_data() {
    QTest::addColumn<double>("fraction");
    QTest::addColumn<int>("steps");
    QTest::newRow("left") << 0.2 << 15;
    QTest::newRow("right") << 0.8 << 15;
    QTest::newRow("wide view, playhead near right edge") << 0.94 << 1;
}

void SpectrogramFollowSmokeTest::zoomAfterScrubKeepsThePlayheadAndRefillsTheView() {
    QFETCH(double, fraction);
    QFETCH(int, steps);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0, false);
    takeZoomRequests(item);
    QSignalSpy anchors(item.viewFollow(), &SpectrogramViewFollow::backendAnchorChanged);
    std::unique_ptr<QSGNode> node(paintSettled(item, nullptr));
    const auto [start, end] = item.m_drawnRange;
    QVERIFY(end > start);
    const double position = start + fraction * (end - start);
    PlaybackSample sample{position, time.nowNs, false, 120.0, 1, true};
    testClock(item).applySample(sample, true);
    node.reset(paintSettled(item, node.release()));
    sample.scrubbing = false;
    testClock(item).applySample(sample, false);
    node.reset(paintSettled(item, node.release()));
    QCOMPARE(modeOf(item), ViewFollow::Mode::Parked);
    QCOMPARE(item.m_drawnRange.first, start);
    // Several wheel steps before any new columns arrive. A parked
    // playhead keeps its place even with the pointer somewhere else.
    for (int step = 0; step < steps; ++step) wheelAt(item, 180.0, 120);
    node.reset(item.updatePaintNode(node.release(), nullptr));
    QVERIFY(item.m_zoomPreviewShown);
    const auto playheadX = [&]() {
        const auto [left, right] = item.m_drawnRange;
        return kWidth * (position - left) / (right - left);
    };
    const double previewX = playheadX();
    QVERIFY(sendPendingBackendZoom(item));
    const int hop = item.columnHopForZoomLocked(item.backendZoomForRequestLocked());
    QVERIFY(hop > 0 && hop < kHop);
    // A zoom restarts near the requested passage, with two seconds of
    // warmup. No columns for the old view's far left will be sent.
    const double rate = static_cast<double>(kRate) / hop;
    const double center = position + (0.5 - fraction) * kWidth / rate;
    QTRY_VERIFY(!anchors.isEmpty() && std::abs(anchors.last().at(1).toDouble() - center) <= 1.0 / rate);
    const int first = static_cast<int>(center * rate) - kWindow / 2 - 2 * kRate / hop;
    const int count = kWindow + 2 * kRate / hop + 16;
    item.feedPrecomputedChunk(QByteArray(kBins * count, '\x70'), kBins, 0, count, first,
        120 * kRate / hop, kRate, hop, false, true, 1, true, 2, 0, 0, 0, 0, true);
    node.reset(paintSettled(item, node.release()));
    QVERIFY2(!item.m_zoomPreviewShown, qPrintable(QStringLiteral("preview still shown at x=%1").arg(previewX)));
    QVERIFY(!item.m_zoomFillActive);
    QVERIFY(std::abs(previewX - fraction * kWidth) <= 1.0);
    QCOMPARE(playheadX(), previewX);
    QVERIFY(std::abs((item.m_drawnRange.second - item.m_drawnRange.first) * rate - kWidth) <= 1.0);

    // Keep decoding the parked view until playback reaches its 85% point.
    // Starting another scrub releases the temporary anchor immediately.
    sample.scrubbing = fraction > 0.5;
    sample.advancing = !sample.scrubbing;
    testClock(item).applySample(sample, false);
    if (sample.advancing) {
        QCOMPARE(modeOf(item), ViewFollow::Mode::Parked);
        QVERIFY(std::isfinite(anchors.last().at(1).toDouble()));
        time.advance((0.85 - fraction) * kWidth / rate + 1.0 / rate);
        item.reportFollowGeometry();
        QCOMPARE(modeOf(item), ViewFollow::Mode::Gliding);
    }
    QVERIFY(std::isnan(anchors.last().at(1).toDouble()));
}

// Following, the wheel zooms about the playhead, and the view goes on
// following it.
void SpectrogramFollowSmokeTest::wheelZoomsAboutThePlayheadWhileFollowing() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    takeZoomRequests(item);
    QSignalSpy detachedChanges(&item, &SpectrogramItem::detachedChanged);
    wheelAt(item, 50.0, 240);
    QVERIFY(!item.detached());
    QCOMPARE(detachedChanges.count(), 0);
    QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
    QMutexLocker lock(&item.m_stateMutex);
    QVERIFY(item.m_zoomLevel > 1.0);
    const double position = item.currentRenderPositionSecondsLocked(item.m_now());
    QCOMPARE(item.zoomPreviewPivotSecondsLocked(position, false), position);
    const auto target = item.centeredZoomTargetLocked(
        item.canvasWidthLocked(), position, kColumnsPerSecond);
    QVERIFY(target.valid);
    QCOMPARE(target.range.left, target.playheadColumn - target.windowColumns / 2);
}

// A detached view held at an end of the track is not where its anchor would
// put it: the wheel zooms about the time the view shows at the pointer.
void SpectrogramFollowSmokeTest::wheelZoomsAboutThePointerAtAnEndOfTheTrack() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 100.0, false);
    takeZoomRequests(item);
    // To the end of the track, and past it, where the view is held.
    middleDrag(item, 400.0, -1'000.0);
    QVERIFY(item.detached());
    QCOMPARE(viewOf(item).left, qint64(kColumns - kWindow));
    const double pointer = 300.0;
    for (const int delta : {-240, 240, 240}) {
        double shown = 0.0;
        double columnSeconds = 0.0;
        {
            QMutexLocker lock(&item.m_stateMutex);
            shown = item.viewSecondsAtLocked(pointer);
            columnSeconds =
                1.0 / item.requestedViewLocked(item.currentRenderPositionSecondsLocked(item.m_now()))
                          .columnsPerSecond;
        }
        wheelAt(item, pointer, delta);
        QVERIFY(item.detached());
        const SpectrogramViewFollow::Snapshot follow = item.viewFollow()->snapshot();
        QVERIFY2(std::abs(follow.anchorSeconds - shown) <= columnSeconds,
            qPrintable(QStringLiteral("%1 for %2").arg(follow.anchorSeconds).arg(shown)));
        QCOMPARE(follow.anchorFraction, pointer / kWidth);
    }
}

// A pan by more than half the view, whose canvas the next rasterization
// replaces, shows the canvas it has at its own times meanwhile, mostly off
// the view, rather than at the times of the view it moved to.
void SpectrogramFollowSmokeTest::farPanShowsTheOldCanvasAtItsOwnTimes() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);
    const qint64 canvasLeft = viewOf(item).left;
    middleDrag(item, 350.0, 50.0);
    const qint64 left = viewOf(item).left;
    QCOMPARE(left, canvasLeft + 300);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, canvasLeft);
        const SpectrogramZoomPreview alignment = item.staleCanvasAlignmentLocked(
            0.0, kWindow, kWidth, 0.0, left, false, item.canvasZoomLocked(), kColumnsPerSecond);
        QVERIFY(alignment.active);
        QCOMPARE(alignment.map(0.0), -300.0);
    }
    // Following, a jump keeps the canvas where it is until it is replaced.
    item.followPlayhead();
    {
        QMutexLocker lock(&item.m_stateMutex);
        const SpectrogramZoomPreview alignment = item.staleCanvasAlignmentLocked(
            0.0, kWindow, kWidth, 0.0, left, false, item.canvasZoomLocked(), kColumnsPerSecond);
        QVERIFY(!alignment.active);
    }
    delete node;
}

// The playhead reaching 85 % of a detached view glides it back, over 2 s
// of playback worked out from the playhead's position, to the middle,
// where the view follows it again. The playhead stays in the view on every
// frame; frames are due on every refresh only while it glides.
void SpectrogramFollowSmokeTest::detachedViewGlidesBackFromItsReattachPoint() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);
    // Back by 100 columns: the playhead is at 75 % of the view.
    middleDrag(item, 100.0, 200.0);
    QVERIFY(item.detached());
    const qint64 put = viewOf(item).left;
    QCOMPARE(put, columnAt(60.0) - kWindow / 2 - 100);
    QVERIFY(std::abs(playheadFraction(item) - 0.75) < 0.01);
    const double reattach = (static_cast<double>(put) + 0.85 * kWindow) / kColumnsPerSecond;
    QVERIFY(std::abs(item.viewFollow()->snapshot().reattachSeconds - reattach) < 1e-9);

    // Held still, the next frame is due when the playhead reaches its next
    // pixel, or the re-attach point.
    node = paintSettled(item, node);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_idleView.valid);
        QVERIFY(item.m_idleView.changeSeconds <= reattach + 1.0 / kColumnsPerSecond);
    }

    bool glided = false;
    bool sawFrameDueEveryRefresh = false;
    double previousLeft = static_cast<double>(put);
    for (int step = 0; step < 240 * 5 && !(glided && modeOf(item) == ViewFollow::Mode::Playhead);
         ++step) {
        time.advance(1.0 / 240.0);
        frame(item);
        const double position = positionOf(item);
        const SpectrogramItem::CenteredView view = viewOf(item);
        const double fraction = playheadFraction(item);
        QVERIFY2(fraction >= 0.0 && fraction < 1.0,
            qPrintable(QStringLiteral("%1 at %2 s").arg(fraction).arg(position)));
        // The view never goes back.
        QVERIFY(static_cast<double>(view.left) >= previousLeft);
        previousLeft = static_cast<double>(view.left);
        if (position < reattach) {
            QCOMPARE(view.left, put);
            QVERIFY(item.detached());
        } else if (position < reattach + ViewFollow::kReattachGlideSeconds) {
            glided = true;
            QCOMPARE(modeOf(item), ViewFollow::Mode::Gliding);
            // Gliding is not detached: nothing to follow.
            QVERIFY(!item.detached());
            if (!sawFrameDueEveryRefresh) {
                node = item.updatePaintNode(node, nullptr);
                QMutexLocker lock(&item.m_stateMutex);
                sawFrameDueEveryRefresh = !item.m_idleView.valid;
            }
        }
    }
    QVERIFY(glided);
    QVERIFY(sawFrameDueEveryRefresh);
    QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
    QCOMPARE(item.viewFollow()->snapshot().state.mode, ViewFollow::Mode::Playhead);
    QCOMPARE(viewOf(item).left, followingLeftOf(item));
    QVERIFY(std::abs(playheadFraction(item) - 0.5) <= 1.0 / kWindow);
    // Following again, frames wait for the scroll's next step.
    node = paintSettled(item, node);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_idleView.valid);
    }
    delete node;
}

// A playhead past 85 % of the view but still in it when the drag ends
// leaves the view where it was put until the playhead reaches its right
// edge; the view then glides back, from the playhead on its last column to
// the middle, so that the playhead never leaves the view (#798).
void SpectrogramFollowSmokeTest::playheadPastTheReattachPointGlidesBackAtTheEdge() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    // Back by 160 columns: the playhead is at 90 % of the view.
    middleDrag(item, 0.0, 160.0);
    QVERIFY(item.detached());
    const qint64 put = viewOf(item).left;
    QVERIFY(std::abs(playheadFraction(item) - 0.9) < 0.01);
    // Where the playhead would leave the view, held on its last column.
    const double edge = static_cast<double>(put + kWindow) / kColumnsPerSecond;
    const SpectrogramViewFollow::Snapshot armed = item.viewFollow()->snapshot();
    QVERIFY(std::abs(armed.reattachSeconds - edge) < 1e-9);
    QCOMPARE(armed.reattachFraction, static_cast<double>(kWindow - 1) / kWindow);

    bool glided = false;
    double previousLeft = static_cast<double>(put);
    for (int step = 0; step < 240 * 6 && !(glided && modeOf(item) == ViewFollow::Mode::Playhead);
         ++step) {
        time.advance(1.0 / 240.0);
        frame(item);
        const double position = positionOf(item);
        const SpectrogramItem::CenteredView view = viewOf(item);
        // In every frame, the playhead is on a column of the view.
        const double fraction = playheadFraction(item);
        QVERIFY2(fraction >= 0.0 && fraction < 1.0,
            qPrintable(QStringLiteral("%1 at %2 s").arg(fraction).arg(position)));
        QVERIFY(static_cast<double>(view.left) >= previousLeft);
        previousLeft = static_cast<double>(view.left);
        if (position < edge) {
            QCOMPARE(view.left, put);
            QVERIFY(item.detached());
        } else if (position < edge + ViewFollow::kReattachGlideSeconds) {
            glided = true;
            QCOMPARE(modeOf(item), ViewFollow::Mode::Gliding);
            QVERIFY(!item.detached());
        }
    }
    QVERIFY(glided);
    QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
    QCOMPARE(viewOf(item).left, followingLeftOf(item));
    QVERIFY(std::abs(playheadFraction(item) - 0.5) <= 1.0 / kWindow);
}

// A playhead past the right edge when the drag ends leaves the view where
// it was put; the plot's own seek to the left of the re-attach point lets
// it glide back again.
void SpectrogramFollowSmokeTest::playheadPastTheViewLeavesIt() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    middleDrag(item, 0.0, 300.0);
    QVERIFY(item.detached());
    const qint64 put = viewOf(item).left;
    QVERIFY(playheadFraction(item) >= 1.0);
    QVERIFY(std::isinf(item.viewFollow()->snapshot().reattachSeconds));
    for (int step = 0; step < 5 * 60; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
    }
    QVERIFY(item.detached());
    QCOMPARE(viewOf(item).left, put);
    // The playhead past the view is not drawn at its edge.
    QVERIFY(playheadFraction(item) >= 1.0);

    // A right-click seek near the view's start: it plays through the view
    // and glides back.
    PlaybackClock &clock = testClock(item);
    const double target = rightClickAt(item, 40.0);
    QVERIFY(std::abs(target - (static_cast<double>(put) + 40.0) / kColumnsPerSecond)
        < 1.0 / kColumnsPerSecond);
    clock.holdAt(target);
    engineLands(item, target);
    frame(item);
    QVERIFY(item.detached());
    QCOMPARE(viewOf(item).left, put);
    QCOMPARE(item.viewFollow()->snapshot().reattachFraction, ViewFollow::kReattachViewFraction);
    QVERIFY(std::isfinite(item.viewFollow()->snapshot().reattachSeconds));
    for (int step = 0; step < 10 * 60 && modeOf(item) != ViewFollow::Mode::Playhead; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
    }
    QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
    QVERIFY(!item.detached());
}

void SpectrogramFollowSmokeTest::noGlideStartsWhileAMiddlePressHoldsTheView_data() {
    QTest::addColumn<bool>("dragging");
    QTest::addColumn<double>("releasedAt");
    QTest::addRow("drag let go short of the edge") << true << 0.92;
    QTest::addRow("drag let go past the view") << true << 1.2;
    // A press on a view moved before, not yet dragged as far as a pan.
    QTest::addRow("press let go short of the edge") << false << 0.92;
    QTest::addRow("press let go past the view") << false << 1.2;
}

// While a middle press holds the view, dragging it or before it has moved
// far enough to pan, no glide back starts, however far the playhead goes:
// the view never moves under the user's hand (#798). Let go, the view is
// armed for where the playhead is then: short of the edge, it glides back
// as the playhead reaches it; past the view, it stays where it is.
void SpectrogramFollowSmokeTest::noGlideStartsWhileAMiddlePressHoldsTheView() {
    QFETCH(bool, dragging);
    QFETCH(double, releasedAt);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    if (dragging) {
        sendMouse(item, QEvent::MouseButtonPress, 300.0, Qt::MiddleButton, Qt::MiddleButton);
        for (const double x : {250.0, 200.0}) {
            sendMouse(item, QEvent::MouseMove, x, Qt::NoButton, Qt::MiddleButton);
        }
        QVERIFY(item.panning());
    } else {
        // Let go with the playhead at a quarter, the view glides back at
        // 85 %; pressed again, it does not.
        middleDrag(item, 300.0, 200.0);
        QVERIFY(std::isfinite(item.viewFollow()->snapshot().reattachSeconds));
        sendMouse(item, QEvent::MouseButtonPress, 200.0, Qt::MiddleButton, Qt::MiddleButton);
        QVERIFY(!item.panning());
    }
    QVERIFY(item.detached());
    QVERIFY(std::abs(playheadFraction(item) - 0.25) < 0.01);
    const qint64 held = viewOf(item).left;
    bool passedTheReattachPoint = false;
    while (playheadFraction(item) < releasedAt) {
        time.advance(1.0 / 120.0);
        frame(item);
        QCOMPARE(viewOf(item).left, held);
        QCOMPARE(modeOf(item), ViewFollow::Mode::Detached);
        passedTheReattachPoint = passedTheReattachPoint || playheadFraction(item) > 0.86;
    }
    QVERIFY(passedTheReattachPoint);
    if (!dragging) {
        // Dragged on, and back to where it was pressed: a pan that leaves
        // the view where it was held.
        sendMouse(item, QEvent::MouseMove, 240.0, Qt::NoButton, Qt::MiddleButton);
        QVERIFY(item.panning());
        sendMouse(item, QEvent::MouseMove, 200.0, Qt::NoButton, Qt::MiddleButton);
        QCOMPARE(viewOf(item).left, held);
    }
    sendMouse(item, QEvent::MouseButtonRelease, 200.0, Qt::MiddleButton, Qt::NoButton);
    QVERIFY(!item.panning() && item.detached());
    const bool inView = releasedAt < 1.0;
    QCOMPARE(std::isfinite(item.viewFollow()->snapshot().reattachSeconds), inView);
    bool glided = false;
    for (int step = 0; step < 120 * 5; ++step) {
        time.advance(1.0 / 120.0);
        frame(item);
        if (modeOf(item) == ViewFollow::Mode::Detached) {
            QCOMPARE(viewOf(item).left, held);
        } else {
            glided = true;
        }
        if (inView) {
            QVERIFY2(playheadFraction(item) >= 0.0 && playheadFraction(item) < 1.0,
                qPrintable(QString::number(playheadFraction(item))));
        }
    }
    QCOMPARE(glided, inView);
    QCOMPARE(item.detached(), !inView);
}

// Paused, a view the user moved never glides back, wherever its playhead
// is, also after the plot's own seek to its last column; once playback goes
// on, it glides back as the playhead reaches the edge.
void SpectrogramFollowSmokeTest::pausedViewNeverGlidesBack() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0, false);
    middleDrag(item, 0.0, 160.0);
    QVERIFY(item.detached());
    const qint64 put = viewOf(item).left;
    // Paused, nothing is due to glide back.
    QVERIFY(std::isinf(item.viewFollow()->snapshot().reattachSeconds));
    // On the last column of the view.
    PlaybackClock &clock = testClock(item);
    const double target = rightClickAt(item, kWidth - 0.5);
    QCOMPARE(columnAt(target), put + kWindow - 1);
    clock.holdAt(target);
    engineLands(item, target);
    frame(item);
    QVERIFY(item.detached());
    QVERIFY(std::isinf(item.viewFollow()->snapshot().reattachSeconds));
    for (int step = 0; step < 60 * 5; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
        QCOMPARE(viewOf(item).left, put);
        QCOMPARE(modeOf(item), ViewFollow::Mode::Detached);
    }

    // Playback goes on from there, without a seek.
    item.setPlaying(true);
    setTestPosition(item, target);
    QCOMPARE(item.viewFollow()->snapshot().reattachFraction,
             static_cast<double>(kWindow - 1) / kWindow);
    bool glided = false;
    for (int step = 0; step < 120 * 3; ++step) {
        time.advance(1.0 / 120.0);
        frame(item);
        QVERIFY2(playheadFraction(item) >= 0.0 && playheadFraction(item) < 1.0,
            qPrintable(QString::number(playheadFraction(item))));
        glided = glided || modeOf(item) == ViewFollow::Mode::Gliding;
    }
    QVERIFY(glided);
    QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
}

// A pause whose sample puts the playhead past the edge it was about to
// reach starts no glide: the view stays where it was put until playback
// goes on, then glides back.
void SpectrogramFollowSmokeTest::pauseSamplePastTheEdgeStartsNoGlide() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    middleDrag(item, 0.0, 160.0);
    QVERIFY(item.detached());
    const qint64 put = viewOf(item).left;
    const double edge = static_cast<double>(put + kWindow) / kColumnsPerSecond;
    while (positionOf(item) < edge - 0.05) {
        time.advance(1.0 / 240.0);
        frame(item);
    }
    QCOMPARE(modeOf(item), ViewFollow::Mode::Detached);
    // The engine's last sample, a tenth on: no seek.
    const double paused = positionOf(item) + 0.1;
    item.setPlaying(false);
    PlaybackClock &clock = testClock(item);
    const quint64 epoch = clock.state().epoch;
    PlaybackSample sample;
    sample.positionSeconds = paused;
    sample.sampledAtNs = clock.nowNs();
    sample.trackToken = clock.state().trackToken;
    clock.applySample(sample, false);
    QCOMPARE(clock.state().epoch, epoch);
    QVERIFY(positionOf(item) > edge);
    for (int step = 0; step < 60 * 3; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
        QCOMPARE(modeOf(item), ViewFollow::Mode::Detached);
        QCOMPARE(viewOf(item).left, put);
    }
    QVERIFY(item.detached());

    item.setPlaying(true);
    setTestPosition(item, paused);
    time.advance(1.0 / 240.0);
    frame(item);
    QCOMPARE(modeOf(item), ViewFollow::Mode::Gliding);
    QVERIFY(playheadFraction(item) >= 0.0 && playheadFraction(item) < 1.0);
}

// A rolling view follows playback: a middle press there neither holds nor
// moves the view, and a centered view armed for its edge, switched to
// rolling and back, follows the playhead with nothing left of that arm.
void SpectrogramFollowSmokeTest::rollingViewIsNotHeldOrArmed() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    middleDrag(item, 0.0, 160.0);
    QVERIFY(item.detached());
    QVERIFY(std::isfinite(item.viewFollow()->snapshot().reattachSeconds));
    // Switched with the button still down on the centered view.
    sendMouse(item, QEvent::MouseButtonPress, 200.0, Qt::MiddleButton, Qt::MiddleButton);
    item.setDisplayMode(0);
    QVERIFY(!item.detached());
    QCOMPARE(item.viewFollow()->snapshot().state.mode, ViewFollow::Mode::Playhead);
    sendMouse(item, QEvent::MouseButtonRelease, 200.0, Qt::MiddleButton, Qt::NoButton);
    sendMouse(item, QEvent::MouseButtonPress, 300.0, Qt::MiddleButton, Qt::MiddleButton);
    for (int step = 0; step < 60; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
        QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
    }
    sendMouse(item, QEvent::MouseMove, 100.0, Qt::NoButton, Qt::MiddleButton);
    sendMouse(item, QEvent::MouseButtonRelease, 100.0, Qt::MiddleButton, Qt::NoButton);
    QVERIFY(!item.detached());
    QCOMPARE(item.viewFollow()->snapshot().state.mode, ViewFollow::Mode::Playhead);

    item.setDisplayMode(1);
    frame(item);
    QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
    QVERIFY(std::isinf(item.viewFollow()->snapshot().reattachSeconds));
    for (int step = 0; step < 60 * 3; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
        QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
        QCOMPARE(viewOf(item).left, followingLeftOf(item));
    }
    // Nothing holds the view from before: a drag let go short of the edge
    // glides back there.
    middleDrag(item, 0.0, 160.0);
    QVERIFY(item.detached());
    QCOMPARE(item.viewFollow()->snapshot().reattachFraction,
             static_cast<double>(kWindow - 1) / kWindow);
}

// A gapless successor brings a view still dragged back to the playhead,
// and the drag's next move detaches it again: the press still holds it, so
// that a zoom meanwhile, which arms a view let go of, arms nothing, and no
// glide starts until the user lets go (#798).
void SpectrogramFollowSmokeTest::dragHeldThroughATrackChangeStillHoldsTheView() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    takeZoomRequests(item);
    sendMouse(item, QEvent::MouseButtonPress, 300.0, Qt::MiddleButton, Qt::MiddleButton);
    for (const double x : {250.0, 200.0}) {
        sendMouse(item, QEvent::MouseMove, x, Qt::NoButton, Qt::MiddleButton);
    }
    QVERIFY(item.panning() && item.detached());
    PlaybackClock &clock = testClock(item);
    PlaybackSample next;
    next.positionSeconds = 20.0;
    next.sampledAtNs = clock.nowNs();
    next.advancing = true;
    next.trackToken = clock.state().trackToken + 1;
    clock.applySample(next, false);
    feedTrack(item, next.trackToken, 2);
    frame(item);
    QVERIFY(!item.detached());
    QVERIFY(item.panning());
    // Dragged on.
    sendMouse(item, QEvent::MouseMove, 150.0, Qt::NoButton, Qt::MiddleButton);
    QVERIFY(item.detached());
    wheelAt(item, 150.0, 120);
    frame(item);
    QVERIFY(item.detached());
    QVERIFY(std::isinf(item.viewFollow()->snapshot().reattachSeconds));
    // Held while the playhead plays on.
    const qint64 held = viewOf(item).left;
    for (int step = 0; step < 60 * 10; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
        QCOMPARE(modeOf(item), ViewFollow::Mode::Detached);
        QCOMPARE(viewOf(item).left, held);
    }
    // Let go, it is armed: the drag went on from where it had put the view
    // in the track before, ahead of the new track's playhead.
    QVERIFY(positionOf(item) < static_cast<double>(held) / kColumnsPerSecond);
    sendMouse(item, QEvent::MouseButtonRelease, 150.0, Qt::MiddleButton, Qt::NoButton);
    QVERIFY(!item.panning() && item.detached());
    QVERIFY(std::isfinite(item.viewFollow()->snapshot().reattachSeconds));
}

void SpectrogramFollowSmokeTest::viewArmedForTheEdgeFollowsANewTrack_data() {
    QTest::addColumn<bool>("gliding");
    QTest::addRow("armed, gapless successor or Repeat-One") << false;
    QTest::addRow("gliding, gapless successor or Repeat-One") << true;
}

// A view armed to glide back at its edge, or gliding back from there,
// follows the next track's playhead at once, gapless or Repeat-One, which
// only the track token tells apart, and nothing of that glide is left to
// start or go on in the new track.
void SpectrogramFollowSmokeTest::viewArmedForTheEdgeFollowsANewTrack() {
    QFETCH(bool, gliding);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    middleDrag(item, 0.0, 160.0);
    QVERIFY(item.detached());
    const qint64 put = viewOf(item).left;
    QVERIFY(std::isfinite(item.viewFollow()->snapshot().reattachSeconds));
    if (gliding) {
        for (int step = 0; step < 120 * 3 && modeOf(item) != ViewFollow::Mode::Gliding; ++step) {
            time.advance(1.0 / 120.0);
            frame(item);
        }
        QCOMPARE(modeOf(item), ViewFollow::Mode::Gliding);
        time.advance(0.5);
        frame(item);
        QCOMPARE(modeOf(item), ViewFollow::Mode::Gliding);
    }
    // The next track starts where the view's edge was in the one before,
    // without a seek.
    PlaybackClock &clock = testClock(item);
    PlaybackSample next;
    next.positionSeconds = static_cast<double>(put + kWindow) / kColumnsPerSecond;
    next.sampledAtNs = clock.nowNs();
    next.advancing = true;
    next.trackToken = clock.state().trackToken + 1;
    clock.applySample(next, false);
    feedTrack(item, next.trackToken, 2);
    frame(item);
    QVERIFY(!item.detached());
    QCOMPARE(item.viewFollow()->snapshot().state.mode, ViewFollow::Mode::Playhead);
    QVERIFY(std::isinf(item.viewFollow()->snapshot().reattachSeconds));
    for (int step = 0; step < 60 * 3; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
        QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
        QCOMPARE(viewOf(item).left, followingLeftOf(item));
    }
}

void SpectrogramFollowSmokeTest::ownSeekKeepsTheViewAndOthersBringItBack_data() {
    QTest::addColumn<QString>("event");
    QTest::addColumn<bool>("keeps");
    QTest::addRow("own seek") << QStringLiteral("own seek") << true;
    QTest::addRow("own seek, paused") << QStringLiteral("own seek, paused") << true;
    QTest::addRow("seek bar") << QStringLiteral("seek bar") << false;
    QTest::addRow("later seek back to the own seek's time")
        << QStringLiteral("later seek back") << false;
    QTest::addRow("stop") << QStringLiteral("stop") << false;
    QTest::addRow("gapless successor") << QStringLiteral("gapless successor") << false;
    QTest::addRow("repeat one") << QStringLiteral("repeat one") << false;
    QTest::addRow("switch to rolling") << QStringLiteral("switch to rolling") << false;
}

// A right-click seek in a detached view keeps it, as it lands and as the
// engine confirms it; any other seek, a stop, a track change, including a
// gapless successor and Repeat-One, and a switch to rolling bring the view
// back to the playhead.
void SpectrogramFollowSmokeTest::ownSeekKeepsTheViewAndOthersBringItBack() {
    QFETCH(QString, event);
    QFETCH(bool, keeps);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0, !event.endsWith(QStringLiteral("paused")));
    // Behind the playhead, so that nothing glides back.
    middleDrag(item, 0.0, kWidth);
    QVERIFY(item.detached());
    const qint64 put = viewOf(item).left;
    PlaybackClock &clock = testClock(item);
    const quint64 token = clock.state().trackToken;
    if (event.startsWith(QStringLiteral("own seek"))) {
        const double target = rightClickAt(item, 100.0);
        clock.holdAt(target);
        QVERIFY(item.detached());
        engineLands(item, target + 0.04);
    } else if (event == QStringLiteral("seek bar")) {
        clock.holdAt(10.0);
        engineLands(item, 10.03);
    } else if (event == QStringLiteral("later seek back")) {
        const double target = rightClickAt(item, 100.0);
        clock.holdAt(target);
        engineLands(item, target);
        time.advance(1.0);
        frame(item);
        QVERIFY(item.detached());
        // Shift+Left, 5 s after, lands where the right-click did.
        clock.holdAt(target);
    } else if (event == QStringLiteral("stop")) {
        item.setPlaying(false);
        PlaybackSample stopped;
        stopped.trackToken = token;
        clock.applySample(stopped, true);
    } else if (event == QStringLiteral("gapless successor")
               || event == QStringLiteral("repeat one")) {
        // A gapless successor and Repeat-One start without a seek; only the
        // track token tells them apart from playback going on.
        PlaybackSample next;
        next.positionSeconds = 0.0;
        next.sampledAtNs = clock.nowNs();
        next.advancing = true;
        next.trackToken = token + 1;
        clock.applySample(next, false);
    } else {
        item.setDisplayMode(0);
        item.setDisplayMode(1);
    }
    frame(item);
    QCOMPARE(item.detached(), keeps);
    if (keeps) {
        QCOMPARE(viewOf(item).left, put);
    } else {
        QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
        QCOMPARE(viewOf(item).left, followingLeftOf(item));
    }
}

void SpectrogramFollowSmokeTest::followPlayheadReattachesAtOnce_data() {
    QTest::addColumn<bool>("playing");
    QTest::addRow("playing") << true;
    QTest::addRow("paused") << false;
}

// Follow Playhead brings a detached view back to the playhead at once,
// playing or paused; following, it does nothing.
void SpectrogramFollowSmokeTest::followPlayheadReattachesAtOnce() {
    QFETCH(bool, playing);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0, playing);
    QSignalSpy detachedChanges(&item, &SpectrogramItem::detachedChanged);
    const qint64 following = viewOf(item).left;
    item.followPlayhead();
    QCOMPARE(detachedChanges.count(), 0);
    QCOMPARE(viewOf(item).left, following);

    middleDrag(item, 0.0, 300.0);
    QVERIFY(item.detached());
    QVERIFY(viewOf(item).left != following);
    item.followPlayhead();
    QVERIFY(!item.detached());
    QCOMPARE(detachedChanges.count(), 2);
    QCOMPARE(viewOf(item).left, followingLeftOf(item));
    QVERIFY(std::abs(playheadFraction(item) - 0.5) <= 1.0 / kWindow);
}

// Follow Playhead on a view moved away from the playhead jumps further
// than the canvas can be moved: the canvas of the view before stays on
// screen until the rasterization of the new view lands. The playhead, the
// time scale and the crosshair's readout showed the new view at once, over
// the old view's columns, for a frame or two (#753); they stay as that view
// placed them, and all of them move with the columns, in one frame.
void SpectrogramFollowSmokeTest::followPlayheadMovesThePlayheadWithTheColumns() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    item.setGridEnabled(true);
    item.setShowTimeLabels(true);
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);
    // Moved back by most of a view: the playhead, right of it, is not in
    // it, and the time scale shows 0:50 in it, and 1:00 in the view that
    // follows the playhead.
    middleDrag(item, 0.0, 390.0);
    QVERIFY(item.detached());
    QCoreApplication::processEvents();
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(200.0, 40.0);
        item.m_crosshairDirty = true;
    }
    node = paintSettled(item, node);
    QVERIFY(!spectrogramRasterPending(item));
    const qint64 movedLeft = viewOf(item).left;
    const auto canvasLeft = [&item]() {
        QMutexLocker lock(&item.m_stateMutex);
        return item.m_precomputedCanvasDisplayLeft;
    };
    QCOMPARE(canvasLeft(), movedLeft);
    QVERIFY(columnAt(positionOf(item)) > movedLeft + kWindow);

    // What a frame shows besides the columns.
    struct Shown {
        QRectF playhead;
        QVector<QRectF> timeScale;
        QString readout;
    };
    const auto shown = [&item, &node]() {
        Shown frame;
        frame.playhead = static_cast<QSGSimpleRectNode *>(node->childAtIndex(kPlayheadChild))->rect();
        // The time scale, two layers above the playhead.
        frame.timeScale = overlayOnScreen(node, kPlayheadChild + 2).lines;
        // The crosshair's readouts, as laid out for the frame.
        QMutexLocker lock(&item.m_stateMutex);
        for (const SpectrogramOverlayImage &image : std::as_const(item.m_crosshair.images)) {
            if (image.kind == SpectrogramOverlayImage::ReadoutPlate) {
                frame.readout += image.text + u'|';
            }
        }
        return frame;
    };
    const Shown moved = shown();
    QVERIFY(moved.playhead.isEmpty());
    QVERIFY(!moved.timeScale.isEmpty());
    QVERIFY(!moved.readout.isEmpty());

    item.followPlayhead();
    // The view's change, queued to the lane.
    QCoreApplication::processEvents();
    const qint64 following = followingLeftOf(item);
    QCOMPARE(viewOf(item).left, following);
    // The frame that asks for the new view's canvas shows the old one.
    node = item.updatePaintNode(node, nullptr);
    QVERIFY(spectrogramRasterPending(item));
    QCOMPARE(canvasLeft(), movedLeft);
    const Shown held = shown();
    QVERIFY2(held.playhead.isEmpty(),
        qPrintable(QStringLiteral("the playhead at %1 over the moved view's columns")
            .arg(held.playhead.left())));
    QCOMPARE(held.readout, moved.readout);
    QCOMPARE(held.timeScale, moved.timeScale);

    // The frame that shows the new view's canvas shows all of it.
    QVERIFY(QTest::qWaitFor([&item]() { return !spectrogramRasterPending(item); }, 5000));
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.markCanvasDirtyLocked();
    }
    node = item.updatePaintNode(node, nullptr);
    QVERIFY(!spectrogramRasterPending(item));
    QCOMPARE(canvasLeft(), following);
    const Shown followed = shown();
    QCOMPARE(followed.playhead.left(), static_cast<double>(columnAt(positionOf(item)) - following));
    QVERIFY(followed.readout != moved.readout);
    QVERIFY(followed.timeScale != moved.timeScale);

    // A seek within the columns the ring holds is such a jump too: the
    // playhead stays where it was, rather than blink out, until all of the
    // view moves.
    setTestPosition(item, 87.0, 1);
    QCoreApplication::processEvents();
    const qint64 sought = followingLeftOf(item);
    QCOMPARE(viewOf(item).left, sought);
    node = item.updatePaintNode(node, nullptr);
    QVERIFY(spectrogramRasterPending(item));
    QCOMPARE(canvasLeft(), following);
    const Shown seeking = shown();
    QCOMPARE(seeking.playhead, followed.playhead);
    QCOMPARE(seeking.readout, followed.readout);
    QCOMPARE(seeking.timeScale, followed.timeScale);
    QVERIFY(QTest::qWaitFor([&item]() { return !spectrogramRasterPending(item); }, 5000));
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.markCanvasDirtyLocked();
    }
    node = item.updatePaintNode(node, nullptr);
    QCOMPARE(canvasLeft(), sought);
    const Shown landed = shown();
    QCOMPARE(landed.playhead.left(), static_cast<double>(columnAt(positionOf(item)) - sought));
    QVERIFY(landed.readout != followed.readout);
    QVERIFY(landed.timeScale != followed.timeScale);
    delete node;
}

// Follow Playhead from a view moved back by about half a view, while it
// plays: until the new view's rasterization lands, the canvas before shows
// aligned to the new view while at least half of it stays on screen, and
// else the frame before is held. Which, depends on where the playhead is in
// the frame. The seek bar's band, published on the GUI thread before the
// frame, and the frame's paint each read the clock for it: a frame whose
// playhead crossed a column between the two reads showed the band at the
// new view and the plot at the view before (#896). The paint draws the
// frame at the time its range was published for.
void SpectrogramFollowSmokeTest::followPlayheadAtTheHoldThresholdKeepsTheBandWithThePlot() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);
    // Back by 120 columns, of the 400 the view shows.
    middleDrag(item, 100.0, 220.0);
    QVERIFY(item.detached());
    QCoreApplication::processEvents();
    node = paintSettled(item, node);
    QVERIFY(!spectrogramRasterPending(item));
    const auto moved = std::make_pair(item.visibleStartSeconds(), item.visibleEndSeconds());

    item.followPlayhead();
    QCoreApplication::processEvents();
    QVERIFY(!item.detached());
    // Whether a frame `seconds` from now holds the frame before: not at
    // once, and once the playhead has gone on by as many columns again.
    const auto holdsIn = [&item](double seconds) {
        QMutexLocker lock(&item.m_stateMutex);
        bool holds = false;
        item.nextFrameRangeLocked(
            item.m_now() + std::chrono::nanoseconds(std::llround(seconds * 1e9)), &holds);
        return holds;
    };
    QVERIFY(!holdsIn(0.0));
    QVERIFY(holdsIn(2.0));
    double before = 0.0;
    double after = 2.0;
    while (after - before > 1e-5) {
        const double middle = (before + after) / 2.0;
        (holdsIn(middle) ? after : before) = middle;
    }

    // Frames of the window, as it draws them: the frame's range is
    // published before its sync (afterAnimating), and the paint comes a
    // moment later. The first frame begins just before the playhead
    // crosses the column, and is synchronized just after it; the frames
    // after it go on until the new view's canvas has landed.
    time.advance(before);
    // Within the pixel the plot's scroll waits on (scrolledPixel), a column
    // at this zoom.
    const double pixel = 1.0 / kColumnsPerSecond + 1e-9;
    for (int frame = 0; frame < 6; ++frame) {
        Q_EMIT window.afterAnimating();
        time.advance(frame == 0 ? after - before : 0.002);
        node = item.updatePaintNode(node, nullptr);
        Q_EMIT window.afterSynchronizing();
        std::pair<double, double> drawn;
        {
            QMutexLocker lock(&item.m_stateMutex);
            drawn = item.m_drawnRange;
        }
        const std::pair<double, double> band{item.visibleStartSeconds(), item.visibleEndSeconds()};
        QVERIFY2(std::abs(band.first - drawn.first) <= pixel
                && std::abs(band.second - drawn.second) <= pixel,
            qPrintable(QStringLiteral("frame %1: the band shows %2-%3 s, the plot %4-%5 s")
                .arg(frame).arg(band.first, 0, 'f', 4).arg(band.second, 0, 'f', 4)
                .arg(drawn.first, 0, 'f', 4).arg(drawn.second, 0, 'f', 4)));
        if (frame == 0) {
            // The frame it was asked for shows the view that follows the
            // playhead, over the canvas before, whose rasterization lands
            // for a later frame.
            QVERIFY(std::abs(band.first - moved.first) > 1.0);
            QVERIFY(spectrogramRasterPending(item));
            QVERIFY(QTest::qWaitFor([&item]() { return !spectrogramRasterPending(item); }, 5000));
        }
        time.advance(1.0 / 60.0 - 0.002);
    }

    // A frame that did not paint the item keeps its time from a paint
    // after it, such as a grab's, which draws at its own.
    Q_EMIT window.afterAnimating();
    Q_EMIT window.afterSynchronizing();
    time.advance(1.0);
    node = item.updatePaintNode(node, nullptr);
    {
        QMutexLocker lock(&item.m_stateMutex);
        const auto now = item.nextFrameRangeLocked(item.m_now());
        QVERIFY2(std::abs(item.m_drawnRange.first - now.first) <= pixel,
            qPrintable(QStringLiteral("drawn from %1 s at a time that shows %2 s")
                .arg(item.m_drawnRange.first).arg(now.first)));
    }
    delete node;
}

// While the analysis decodes a view the user moved, the canvas stays under
// the columns as they come, at the times of its own, and is not frozen: no
// flash of the floor, and what it showed of the view stays until its
// columns arrive. A view that follows the playhead goes on as after a seek.
void SpectrogramFollowSmokeTest::movedViewKeepsWhatItShowsWhileItsColumnsCome() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);
    QVERIFY(!item.m_canvas.isNull());
    // Moved by half a view.
    middleDrag(item, 300.0, 100.0);
    node = paintSettled(item, node);
    const qint64 left = viewOf(item).left;

    // The analysis restarts its session around the view: the ring is
    // cleared at once, and the session's reset waits for its first columns.
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, true, 0);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(!item.m_canvas.isNull());
        QVERIFY(item.m_precomputedReady);
        QVERIFY(!item.m_zoomFillActive);
        QVERIFY(!item.m_seekFillActive);
    }
    const int start = static_cast<int>(left) - 94;
    item.feedPrecomputedChunk(QByteArray(), kBins, 0, 0, start, kColumns, kRate, kHop, false,
        true, 1, true, 2, 0, 2'048, quint64(120) * kRate, kColumns);
    // The view's middle column comes first.
    const int middle = static_cast<int>(left) + kWindow / 2;
    item.feedPrecomputedChunk(QByteArray(kBins, '\x70'), kBins, 0, 1, middle, kColumns, kRate,
        kHop, false, false, 1, false, 2, 0, 2'048, quint64(120) * kRate, kColumns);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(!item.m_canvas.isNull());
        QVERIFY(item.ringSlotForDisplayIndexLocked(middle, false) >= 0);
        QVERIFY(item.ringSlotForDisplayIndexLocked(middle - 1, false) < 0);
    }
    // Drawn again with the column it has, the view keeps the canvas it
    // showed under the columns still to come.
    node = paintSettled(item, node);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(!item.m_backdrop.isNull());
        QCOMPARE(item.m_backdrop.trackToken, quint64(1));
        QVERIFY(item.m_precomputedCanvasDisplayLeft == left);
    }
    QVERIFY(item.detached());
    QCOMPARE(viewOf(item).left, left);

    // Following, a seek's refill leaves the old picture frozen until the
    // playhead's column arrives, as before.
    item.followPlayhead();
    feedTrack(item, 1, 3);
    node = paintSettled(item, node);
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, true, 0);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_zoomFillActive);
        QVERIFY(item.m_seekFillActive);
    }
    delete node;
}

// A drag moves the view on faster than the analysis decodes it: a session
// started for a view passed since is superseded, and its columns, arriving
// late, never land in the view where the drag ended.
void SpectrogramFollowSmokeTest::staleChunksAfterFastPansAreDiscarded() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    middleDrag(item, 300.0, 100.0);
    // A session for the view at 80 s, then one for the view at 90 s.
    restartSession(item, columnAt(80.0) - 200, 2, false);
    restartSession(item, columnAt(90.0) - 200, 3, false);
    // The newer one's columns, then the older one's, late.
    sessionColumns(item, columnAt(90.0) - 200, 400, 3, '\x30');
    sessionColumns(item, columnAt(80.0) - 200, 400, 2, '\x60');
    // Its own, after them, at the same place as the newer one's.
    sessionColumns(item, columnAt(90.0) - 200, 10, 2, '\x60');
    QCOMPARE(ringUnlike(item, columnAt(90.0) - 200, columnAt(90.0) + 199, '\x30'), QString());
    QMutexLocker lock(&item.m_stateMutex);
    QVERIFY(item.ringColumnLocked(columnAt(80.0), false) == nullptr);
}

// A middle-drag back in time, its button still held: the session the
// analysis restarts around the view sends the columns the pan uncovered
// first, from the view's left edge on (src/analysis/session.rs,
// moved_view_backfill), and the view draws them as they come, next to the
// columns it showed, while the drag goes on, rather than the floor until
// the button is released (#830).
void SpectrogramFollowSmokeTest::panBackDrawsTheColumnsItUncoversWhileHeld() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);

    // Moved on, and decoded there by a session from 94 columns left of the
    // view: the ring has nothing left of that.
    middleDrag(item, 350.0, 50.0);
    const SpectrogramItem::CenteredView first = viewOf(item);
    const qint64 firstStart = first.left - 94;
    restartSession(item, firstStart, 2, false);
    sessionColumns(item, firstStart, first.right + 200 - firstStart, 2, '\x70');
    node = paintSettled(item, node);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_canvasComplete);
        QVERIFY(item.ringColumnLocked(firstStart - 1, false) == nullptr);
    }

    // Dragged back by half a view, and held there.
    sendMouse(item, QEvent::MouseButtonPress, 100.0, Qt::MiddleButton, Qt::MiddleButton);
    for (int step = 1; step <= 4; ++step) {
        sendMouse(item, QEvent::MouseMove, 100.0 + 50.0 * step, Qt::NoButton, Qt::MiddleButton);
    }
    QVERIFY(item.panning());
    const SpectrogramItem::CenteredView second = viewOf(item);
    QCOMPARE(second.left, first.left - 200);
    QVERIFY(second.left < firstStart);
    // Until the uncovered columns come, the view lacks them.
    node = paintSettled(item, node);
    QRgb missing = 0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(!item.m_canvasComplete);
        missing = canvasInViewOrder(item).pixel(0, 50);
    }

    // The analysis restarts the session around the view, which sends the
    // columns from its start up to those the view showed first.
    const qint64 secondStart = second.left - 94;
    restartSession(item, secondStart, 3, false);
    sessionColumns(item, secondStart, firstStart - secondStart, 3, '\x30');
    node = paintSettled(item, node);
    QVERIFY(item.panning());
    QCOMPARE(viewOf(item).left, second.left);
    QCOMPARE(ringUnlike(item, second.left, firstStart - 1, '\x30'), QString());
    QCOMPARE(ringUnlike(item, firstStart, second.right, '\x70'), QString());
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, second.left);
        QVERIFY(item.m_canvasComplete);
    }
    // Drawn, as the columns the view showed are: the canvas's columns of
    // the session's own value differ from those of the session before, and
    // none is the floor.
    {
        QMutexLocker lock(&item.m_stateMutex);
        const QImage shown = canvasInViewOrder(item);
        QCOMPARE(shown.width(), kWindow);
        const int uncovered = static_cast<int>(firstStart - second.left);
        const QRgb drawn = shown.pixel(0, 50);
        const QRgb before = shown.pixel(uncovered, 50);
        QVERIFY(drawn != before);
        QVERIFY(drawn != missing);
        for (int x = 0; x < uncovered; ++x) {
            QCOMPARE(shown.pixel(x, 50), drawn);
        }
        for (int x = uncovered; x < kWindow; ++x) {
            QCOMPARE(shown.pixel(x, 50), before);
        }
    }
    sendMouse(item, QEvent::MouseButtonRelease, 300.0, Qt::MiddleButton, Qt::NoButton);
    QVERIFY(!item.panning());
    QCOMPARE(viewOf(item).left, second.left);
    delete node;
}

// The mirror of panBackDrawsTheColumnsItUncoversWhileHeld: a middle-drag on,
// later in time, uncovers the right of the view. The session the analysis
// restarts around the view starts left of it, in the columns the ring
// holds, and sends those the ring lacks first, from where the ring's columns end
// (src/analysis/session.rs, moved_view_backfill), out of order: the view
// draws them as they come, next to the columns it showed, which it keeps
// until the session sends its left again (#830).
void SpectrogramFollowSmokeTest::panOnDrawsTheColumnsItUncoversWhileHeld() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);

    // Moved on, and decoded there by a session from 94 columns left of the
    // view up to its right edge, after a reset that cleared the ring: the
    // ring has nothing right of that.
    middleDrag(item, 350.0, 50.0);
    const SpectrogramItem::CenteredView first = viewOf(item);
    const qint64 firstStart = first.left - 94;
    const qint64 firstEnd = first.right + 1;
    restartSession(item, firstStart, 2, true);
    sessionColumns(item, firstStart, firstEnd - firstStart, 2, '\x70');
    node = paintSettled(item, node);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_canvasComplete);
        QVERIFY(item.ringColumnLocked(firstEnd, false) == nullptr);
    }

    // Dragged on by half a view, and held there.
    sendMouse(item, QEvent::MouseButtonPress, 300.0, Qt::MiddleButton, Qt::MiddleButton);
    for (int step = 1; step <= 4; ++step) {
        sendMouse(item, QEvent::MouseMove, 300.0 - 50.0 * step, Qt::NoButton, Qt::MiddleButton);
    }
    QVERIFY(item.panning());
    const SpectrogramItem::CenteredView second = viewOf(item);
    QCOMPARE(second.left, first.left + 200);
    QVERIFY(second.right >= firstEnd);
    // Until the uncovered columns come, the view lacks them.
    node = paintSettled(item, node);
    QRgb missing = 0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(!item.m_canvasComplete);
        missing = canvasInViewOrder(item).pixel(kWindow - 1, 50);
    }

    // The analysis restarts the session around the view, from inside the
    // columns the ring holds, which sends those the view lacks first.
    const qint64 secondStart = second.left - 94;
    QVERIFY(secondStart > firstStart);
    restartSession(item, secondStart, 3, false);
    sessionColumns(item, firstEnd, second.right + 1 - firstEnd, 3, '\x30');
    node = paintSettled(item, node);
    QVERIFY(item.panning());
    QCOMPARE(viewOf(item).left, second.left);
    QCOMPARE(ringUnlike(item, secondStart, firstEnd - 1, '\x70'), QString());
    QCOMPARE(ringUnlike(item, firstEnd, second.right, '\x30'), QString());
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, second.left);
        QVERIFY(item.m_canvasComplete);
    }
    // Drawn, as the columns the view showed are: the canvas's columns of
    // the session's own value differ from those of the session before, and
    // none is the floor.
    {
        QMutexLocker lock(&item.m_stateMutex);
        const QImage shown = canvasInViewOrder(item);
        QCOMPARE(shown.width(), kWindow);
        const int held = static_cast<int>(firstEnd - second.left);
        const QRgb before = shown.pixel(0, 50);
        const QRgb drawn = shown.pixel(kWindow - 1, 50);
        QVERIFY(drawn != before);
        QVERIFY(drawn != missing);
        for (int x = 0; x < held; ++x) {
            QCOMPARE(shown.pixel(x, 50), before);
        }
        for (int x = held; x < kWindow; ++x) {
            QCOMPARE(shown.pixel(x, 50), drawn);
        }
    }
    sendMouse(item, QEvent::MouseButtonRelease, 100.0, Qt::MiddleButton, Qt::NoButton);
    QVERIFY(!item.panning());
    QCOMPARE(viewOf(item).left, second.left);
    delete node;
}

void SpectrogramFollowSmokeTest::panOnWhilePlayingDrawsEachColumnOnceUnderItsTime_data() {
    QTest::addColumn<bool>("autoscroll");
    QTest::addRow("dragged") << false;
    QTest::addRow("autoscrolled") << true;
}

// A view moved on, later in the track, while it plays, a frame at a time:
// at a pixel to a column, its canvas moved on by the columns it uncovered,
// and two more, which a view the user moved takes past its window to blend
// its last pixel. Each frame showed its columns two pixels further left
// than the view put them, and the columns it drew on the right twice: the
// playhead ran on through them, several times faster than playback, and
// the columns right of it looked coarse (#905). Every pixel shows the
// column a rasterization of the view shows there, and the playhead is on
// the clock's column.
void SpectrogramFollowSmokeTest::panOnWhilePlayingDrawsEachColumnOnceUnderItsTime() {
    QFETCH(bool, autoscroll);
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    time.drive(item);
    item.setWidth(kWidth);
    item.setHeight(100.0);
    item.setDisplayMode(1);
    item.setZoomEnabled(true);
    // Every column unlike the next.
    QByteArray data(kBins * kColumns, '\0');
    for (int column = 0; column < kColumns; ++column) {
        for (int bin = 0; bin < kBins; ++bin) {
            data[column * kBins + bin] = static_cast<char>(1 + (column * 37 + bin * 11) % 250);
        }
    }
    item.feedPrecomputedChunk(data, kBins, 0, kColumns, 0, kColumns, kRate, kHop, true, true, 1,
        true, 1, 0, 2'048, quint64(120) * kRate, kColumns);
    setTestPosition(item, 60.0, 1);
    item.setPlaying(true);
    setTestPosition(item, 60.0, 1);
    frame(item);
    QSGNode *node = paintSettled(item, nullptr);
    const auto guard = qScopeGuard([&node]() { delete node; });
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.canvasZoomLocked(), 1.0);
    }

    // What a frame shows wrong, if anything: a pixel of the canvas that is
    // not the column a rasterization of the view draws there, or the
    // playhead off the column playing.
    const auto wrong = [&item, &node](int step) -> QString {
        const SpectrogramItem::CenteredView view = viewOf(item);
        const qint64 playing = columnAt(positionOf(item));
        QMutexLocker lock(&item.m_stateMutex);
        if (item.m_rasterPending || item.m_precomputedCanvasDisplayLeft != view.left) {
            return QStringLiteral("step %1: the canvas did not move with the view").arg(step);
        }
        const auto job = item.makeRasterJobLocked(item.m_canvas.width(), item.m_canvas.height(),
            view.left, view.right, false, view.canvasOffset);
        const auto rasterized = job ? SpectrogramItem::rasterize(*job) : nullptr;
        if (!rasterized) {
            return QStringLiteral("step %1: no rasterization").arg(step);
        }
        const QImage shown = canvasInViewOrder(item);
        const int y = shown.height() / 2;
        for (int x = 0; x < shown.width(); ++x) {
            if (shown.pixel(x, y) != rasterized->canvas.pixel(x, y)) {
                return QStringLiteral("step %1: pixel %2 of the view from column %3 shows %4, "
                                      "a rasterization %5")
                    .arg(step).arg(x).arg(view.left).arg(shown.pixel(x, y), 0, 16)
                    .arg(rasterized->canvas.pixel(x, y), 0, 16);
            }
        }
        const QRectF playhead =
            static_cast<QSGSimpleRectNode *>(node->childAtIndex(kPlayheadChild))->rect();
        // At its column's left, which a view the user moved draws from left
        // of its first pixel, and one that scrolls at its pixel.
        const double at = std::round(
            static_cast<double>(playing - view.left) + (view.scrolls ? 0.0 : view.drawX));
        if (at >= 0.0 && at < kWidth && playhead.left() != at) {
            return QStringLiteral("step %1: the playhead at %2, column %3 playing at %4")
                .arg(step).arg(playhead.left()).arg(playing).arg(at);
        }
        return QString();
    };

    const qint64 following = viewOf(item).left;
    double x = 300.0;
    if (autoscroll) {
        middleClick(item, 200.0);
        QVERIFY(item.m_autoscroll.active());
        // A view a second on, half way to the plot's edge: the playhead
        // leaves it in about half a second.
        pointerAt(item, 200.0 + ViewAutoscroll::kDeadZonePixels
            + (kWidth / 2.0 - ViewAutoscroll::kDeadZonePixels) / 2.0);
    } else {
        sendMouse(item, QEvent::MouseButtonPress, x, Qt::MiddleButton, Qt::MiddleButton);
    }
    // A second and a half of frames, 60 a second, playing on.
    for (int step = 0; step < 90; ++step) {
        time.advance(1.0 / 60.0);
        if (autoscroll) {
            item.m_autoscroll.frameShown();
        } else {
            x -= 3.0;
            sendMouse(item, QEvent::MouseMove, x, Qt::NoButton, Qt::MiddleButton);
        }
        QCoreApplication::processEvents();
        frame(item);
        // The frame itself: its canvas moves on with the view, with no
        // rasterization to wait for.
        node = item.updatePaintNode(node, nullptr);
        QCOMPARE(wrong(step), QString());
    }
    QVERIFY(item.detached());
    // Moved on by more than half a view.
    QVERIFY(viewOf(item).left > following + kWindow / 2);
    if (autoscroll) {
        item.m_autoscroll.stop();
    } else {
        sendMouse(item, QEvent::MouseButtonRelease, x, Qt::MiddleButton, Qt::NoButton);
    }
}

// Two refills in quick succession, as two quick pans make: the columns the
// first session drew, which the second session's window covers, stay shown
// until the second session's columns replace them, rather than going
// missing until it decodes them again. A restart that clears the history
// still clears them, also when the refill comes before its data, and so
// does a refill in a rolling view; a view that follows the playhead still
// holds its picture until the playhead's columns come.
// The file playing played again from its start, as a double-click on its
// row plays it: the analysis hands the columns over to the new play's
// token and refills the view keeping them (src/analysis/mod.rs,
// replayed_track_token), and they stay on screen until the session's
// replace them. The new play's chunks can come before the clock tells of
// it. A fresh session's reset cleared them: the view went black for two
// frames and drew the track again from the left. Kept, they lost their
// canvas to the refill's reset, for a frame.
void SpectrogramFollowSmokeTest::replayOfTheSameFileKeepsItsColumns() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    prepare(item, time, 2.0);
    QSGNode *node = paintSettled(item, nullptr);
    const SpectrogramItem::CenteredView before = viewOf(item);
    QCOMPARE(before.left, qint64{0});
    QCOMPARE(ringUnlike(item, before.left, before.right, '\x50'), QString());
    const QImage drawn = canvasInViewOrder(item);
    QVERIFY(!drawn.isNull());
    QSignalSpy readyChanges(&item, &SpectrogramItem::precomputedReadyChanged);
    // Nothing is cleared at any step: the ring holds the view's columns,
    // and the canvas of them stays as it was drawn.
    const auto keepsTheView = [&](const char *step) {
        QMutexLocker lock(&item.m_stateMutex);
        if (!item.m_precomputedReady || item.m_canvas.isNull()
            || item.m_precomputedCanvasDisplayRight < item.m_precomputedCanvasDisplayLeft) {
            return QStringLiteral("%1: the view was cleared").arg(QLatin1String(step));
        }
        return QString();
    };

    // The hand-over to the play's token 2, then the reset of the refill
    // that keeps the columns, of the session of generation 2.
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, false, 2, false, 2, 0, 0,
        0, 0, false, 1);
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 2, false, 2);
    QCOMPARE(keepsTheView("data before the clock"), QString());
    time.advance(0.016);
    setTestPosition(item, 0.0, 2);
    node = paintSettled(item, node);
    QCOMPARE(keepsTheView("the clock's new play"), QString());
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_precomputedTrackToken, quint64{2});
        QCOMPARE(item.m_precomputedCanvasTrackToken, quint64{2});
    }
    QCOMPARE(ringUnlike(item, before.left, before.right, '\x50'), QString());
    QCOMPARE(canvasInViewOrder(item), drawn);

    // The worker's reset, from the track's start, and its first columns,
    // which replace those of the play before; the rest stay.
    item.feedPrecomputedChunk(QByteArray(), kBins, 0, 0, 0, kColumns, kRate, kHop, false, true, 2,
        false, 2, 0, 2'048, quint64(120) * kRate, kColumns, true);
    QCOMPARE(keepsTheView("the worker's reset"), QString());
    item.feedPrecomputedChunk(QByteArray(kBins * 8, '\x30'), kBins, 0, 8, 0, kColumns, kRate, kHop,
        false, false, 2, false, 2, 0, 2'048, quint64(120) * kRate, kColumns);
    // The reset they apply keeps the canvas, which the playhead's columns
    // had ended the freeze of: dropped, the next frame was black.
    QCOMPARE(keepsTheView("the reset the columns apply"), QString());
    QCOMPARE(ringUnlike(item, 0, 7, '\x30'), QString());
    QCOMPARE(ringUnlike(item, 8, before.right, '\x50'), QString());
    node = paintSettled(item, node);
    QCOMPARE(keepsTheView("the session's columns"), QString());
    QCOMPARE(readyChanges.count(), 0);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_canvasComplete);
    }

    // Columns of the play before that were still on their way are stale.
    item.feedPrecomputedChunk(QByteArray(kBins * 8, '\x10'), kBins, 0, 8, 8, kColumns, kRate, kHop,
        false, false, 1, false, 1, 0, 2'048, quint64(120) * kRate, kColumns);
    QCOMPARE(ringUnlike(item, 8, 15, '\x50'), QString());
    delete node;
}

void SpectrogramFollowSmokeTest::secondRefillKeepsTheColumnsTheFirstDrew() {
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    TestTime time;
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);

    // A pan far past the session's window: a session around the view,
    // whose columns all arrive, the view's middle first.
    middleDrag(item, 350.0, 50.0);
    const SpectrogramItem::CenteredView first = viewOf(item);
    const qint64 firstStart = first.left - 94;
    restartSession(item, firstStart, 2, false);
    const qint64 middle = (first.left + first.right) / 2;
    sessionColumns(item, middle, first.right + 200 - middle, 2, '\x70');
    sessionColumns(item, firstStart, middle - firstStart, 2, '\x70');
    node = paintSettled(item, node);
    QCOMPARE(ringUnlike(item, first.left, first.right, '\x70'), QString());

    // A quick pan back by an eighth of the view, which the analysis
    // refills too, before its session has drawn anything.
    middleDrag(item, 100.0, 150.0);
    const SpectrogramItem::CenteredView second = viewOf(item);
    QCOMPARE(second.left, first.left - 50);
    QVERIFY(second.left >= firstStart);
    const qint64 secondStart = second.left - 94;
    restartSession(item, secondStart, 3, false);
    QCOMPARE(ringUnlike(item, second.left, second.right, '\x70'), QString());

    // Its first columns, the view's middle, replace the first session's
    // there; the rest of the view stays as the first session drew it.
    const qint64 secondMiddle = (second.left + second.right) / 2;
    sessionColumns(item, secondMiddle, 8, 3, '\x30');
    QCOMPARE(ringUnlike(item, secondMiddle, secondMiddle + 7, '\x30'), QString());
    QCOMPARE(ringUnlike(item, second.left, secondMiddle - 1, '\x70'), QString());
    QCOMPARE(ringUnlike(item, secondMiddle + 8, second.right, '\x70'), QString());
    node = paintSettled(item, node);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_canvasComplete);
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, second.left);
        // Only what the session has room for: none left of its first.
        QVERIFY(item.ringColumnLocked(secondStart - 1, false) == nullptr);
    }
    // The session goes on and replaces the rest.
    sessionColumns(item, secondMiddle + 8, second.right - secondMiddle - 7, 3, '\x30');
    sessionColumns(item, secondStart, secondMiddle - secondStart, 3, '\x30');
    QCOMPARE(ringUnlike(item, second.left, second.right, '\x30'), QString());

    // A restart for other settings, as a switch from the channels to their
    // downmix makes, clears the history with the worker's reset; a refill
    // before its data comes does not bring the columns before back.
    item.feedPrecomputedChunk(QByteArray(), kBins, 0, 0, static_cast<int>(secondStart),
        kColumns, kRate, kHop, false, true, 1, true, 4, 0, 2'048, quint64(120) * kRate,
        kColumns);
    restartSession(item, secondStart, 5, false);
    sessionColumns(item, secondMiddle, 8, 5, '\x20');
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.ringColumnLocked(secondMiddle - 1, false) == nullptr);
        QVERIFY(item.ringColumnLocked(secondMiddle + 8, false) == nullptr);
    }
    QCOMPARE(ringUnlike(item, secondMiddle, secondMiddle + 7, '\x20'), QString());

    // A refill from left of the column the ring is numbered from numbers it
    // from a capacity before: the columns stay in their slots, and the
    // session's own land in theirs.
    qint64 capacity = 0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_ringColumnBase.value_or(-1), secondStart);
        capacity = item.m_ringCapacity;
        QVERIFY(secondMiddle + 8 - (secondStart - 10) < capacity);
    }
    restartSession(item, secondStart - 10, 6, false);
    sessionColumns(item, secondStart - 10, 10, 6, '\x40');
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_ringColumnBase.value_or(-1), secondStart - capacity);
    }
    QCOMPARE(ringUnlike(item, secondStart - 10, secondStart - 1, '\x40'), QString());
    QCOMPARE(ringUnlike(item, secondMiddle, secondMiddle + 7, '\x20'), QString());

    // A switch from the downmix to the channels, whose restart a refill
    // superseded before its reset came: the refill's columns, of another
    // layout, replace the ring's rather than join them.
    QCOMPARE(ringUnlike(item, secondStart - 10, secondStart - 1, '\x40'), QString());
    restartSession(item, secondStart - 10, 7, false);
    item.feedPrecomputedChunk(QByteArray(kBins * 2 * 8, '\x60'), kBins, 0, 8,
        static_cast<int>(secondMiddle), kColumns, kRate, kHop, false, false, 1, false, 7, 0,
        2'048, quint64(120) * kRate, kColumns);
    QCOMPARE(ringUnlike(item, secondMiddle, secondMiddle + 7, '\x60'), QString());
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.ringColumnLocked(secondStart - 10, false) == nullptr);
    }

    // A refill whose session cannot read its file ends with a reset that
    // clears the ring the refill kept.
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, false, 8);
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, true, 8);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_ringCapacity, 0);
    }

    // A view that follows the playhead, sought to where the ring has no
    // columns, holds its picture after the refill until the playhead's
    // columns come, as after any seek.
    item.followPlayhead();
    restartSession(item, columnAt(60.0) - 300, 9, true);
    sessionColumns(item, columnAt(60.0) - 300, 600, 9, '\x50');
    node = paintSettled(item, node);
    setTestPosition(item, 100.0, 1);
    restartSession(item, columnAt(100.0) - 200, 10, false);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_zoomFillActive);
        QVERIFY(item.m_seekFillActive);
    }
    sessionColumns(item, columnAt(100.0), 8, 10, '\x30');
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(!item.m_zoomFillActive);
        QVERIFY(!item.m_seekFillActive);
    }

    // A view that turns rolling between a refill's resets places the
    // refill's columns where their column puts them, as the worker made
    // them for the centered view.
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, false, 11);
    item.setDisplayMode(0);
    item.feedPrecomputedChunk(QByteArray(), kBins, 0, 0, static_cast<int>(columnAt(100.0) - 200),
        kColumns, kRate, kHop, false, true, 1, false, 11, 0, 2'048, quint64(120) * kRate,
        kColumns);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_precomputedResetPending);
        QVERIFY(item.m_precomputedPendingResetByColumn);
    }
    // So too when the view is rolling already as the refill comes, also
    // after a reset that cleared the ring while it waited for its session.
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, true, 12);
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, false, 12);
    item.feedPrecomputedChunk(QByteArray(), kBins, 0, 0, static_cast<int>(columnAt(100.0) - 200),
        kColumns, kRate, kHop, false, true, 1, false, 12, 0, 2'048, quint64(120) * kRate,
        kColumns);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_precomputedResetPending);
        QVERIFY(item.m_precomputedPendingResetByColumn);
    }

    // A rolling view takes its columns in the order they come: a refill
    // that reaches it there clears them.
    feedTrack(item, 1, 13);
    restartSession(item, columnAt(80.0) - 200, 14, false);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_ringCapacity, 0);
    }
    delete node;
}

// A middle-drag back in time over a view a full screen wide, its button
// held, while the analysis restarts the session around the view, keeping
// the ring's columns, as the drag goes on (src/analysis/mod.rs,
// refill_centered_spectrogram): in every frame the canvas moves back with
// the view, the columns it uncovers drawn in that frame, with no
// rasterization to wait for, and the session's columns are drawn as they
// come. The canvas was rasterized whole for each move and each restart,
// each superseding the last, and one a full screen wide took longer than
// the moves came: the view drew nothing it uncovered until the drag
// stopped (#830).
void SpectrogramFollowSmokeTest::panBackOfAFullScreenViewFollowsItInEveryFrame() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    constexpr int kFullScreen = 3'440;
    item.setWidth(kFullScreen);
    frame(item);
    QSGNode *node = paintSettled(item, nullptr);
    const SpectrogramItem::CenteredView first = viewOf(item);
    QCOMPARE(first.right - first.left + 1, static_cast<qint64>(kFullScreen));
    QRgb held = 0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_canvasComplete);
        held = canvasInViewOrder(item).pixel(0, 50);
    }

    // 20 px a frame, back by 900 columns, past the left of the session
    // each restart starts.
    constexpr int kFrames = 45;
    sendMouse(item, QEvent::MouseButtonPress, 1'000.0, Qt::MiddleButton, Qt::MiddleButton);
    quint64 generation = 1;
    QRgb resent = 0;
    for (int step = 1; step <= kFrames; ++step) {
        sendMouse(item, QEvent::MouseMove, 1'000.0 + 20.0 * step, Qt::NoButton,
                  Qt::MiddleButton);
        const SpectrogramItem::CenteredView view = viewOf(item);
        QCOMPARE(view.left, first.left - 20 * step);
        const bool restarts = step % 3 == 0;
        if (restarts) {
            // Its first columns, those the move uncovered and on, of a
            // value of their own.
            const qint64 start = view.left - 94;
            restartSession(item, start, ++generation, false);
            sessionColumns(item, start, 150, generation, '\x30');
        }
        frame(item);
        node = item.updatePaintNode(node, nullptr);
        QVERIFY(item.panning());
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY2(!item.m_rasterPending, qPrintable(QStringLiteral("frame %1").arg(step)));
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, view.left);
        const QImage shown = canvasInViewOrder(item);
        QCOMPARE(shown.width(), kFullScreen);
        // Drawn as the ring holds them: the track's columns, or those the
        // session sent again.
        const QRgb uncovered = shown.pixel(0, 50);
        if (restarts) {
            QVERIFY(uncovered != held);
            QVERIFY(resent == 0 || uncovered == resent);
            resent = uncovered;
        } else if (resent == 0) {
            QCOMPARE(uncovered, held);
        }
        QCOMPARE(shown.pixel(kFullScreen - 1, 50), held);
    }
    sendMouse(item, QEvent::MouseButtonRelease, 1'000.0 + 20.0 * kFrames, Qt::MiddleButton,
              Qt::NoButton);
    QVERIFY(!item.panning());

    // As a rasterization of the view draws it.
    QImage scrolled;
    {
        QMutexLocker lock(&item.m_stateMutex);
        scrolled = canvasInViewOrder(item);
        item.m_precomputedCanvasDirty = true;
    }
    node = paintSettled(item, node);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, first.left - 20 * kFrames);
        QVERIFY(canvasInViewOrder(item) == scrolled);
    }
    delete node;
}

// A rasterization under way when a pan back moves the view left of it is
// not given up for another of the view: it arrives, and the canvas moves
// back from it to the view. Superseded in every frame of the pan, as it
// was, none arrived while the drag went on (#830).
void SpectrogramFollowSmokeTest::panBackLeavesTheRasterizationUnderWayToFinish() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    QSGNode *node = paintSettled(item, nullptr);
    const SpectrogramItem::CenteredView first = viewOf(item);
    quint64 serial = 0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_precomputedCanvasDirty = true;
    }
    node = item.updatePaintNode(node, nullptr);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_rasterPending);
        serial = item.m_rasterSerial;
        QCOMPARE(item.m_rasterTarget.displayLeft, first.left);
    }

    sendMouse(item, QEvent::MouseButtonPress, 100.0, Qt::MiddleButton, Qt::MiddleButton);
    for (int step = 1; step <= 4; ++step) {
        sendMouse(item, QEvent::MouseMove, 100.0 + 20.0 * step, Qt::NoButton, Qt::MiddleButton);
        frame(item);
        node = item.updatePaintNode(node, nullptr);
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_rasterPending);
        QCOMPARE(item.m_rasterSerial, serial);
    }
    QCOMPARE(viewOf(item).left, first.left - 80);
    // Nor for a restart of the session around the view that keeps the
    // ring's columns, which sends those the pan uncovered again.
    const qint64 start = first.left - 80 - 94;
    restartSession(item, start, 2, false);
    sessionColumns(item, start, 150, 2, '\x30');
    frame(item);
    node = item.updatePaintNode(node, nullptr);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_rasterPending);
        QCOMPARE(item.m_rasterSerial, serial);
    }

    // It arrives, and the next frame has the canvas at the view.
    QVERIFY(QTest::qWaitFor([&item]() { return !spectrogramRasterPending(item); }, 5000));
    {
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, first.left);
    }
    frame(item);
    node = item.updatePaintNode(node, nullptr);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(!item.m_rasterPending);
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, first.left - 80);
        // The restart's columns, there and in what it rasterized, as a
        // rasterization of the view draws them.
        const QImage shown = canvasInViewOrder(item);
        QVERIFY(shown.pixel(0, 50) != shown.pixel(100, 50));
        item.m_precomputedCanvasDirty = true;
        lock.unlock();
        node = paintSettled(item, node);
        lock.relock();
        QCOMPARE(item.m_precomputedCanvasDisplayLeft, first.left - 80);
        QVERIFY(canvasInViewOrder(item) == shown);
    }
    sendMouse(item, QEvent::MouseButtonRelease, 180.0, Qt::MiddleButton, Qt::NoButton);
    delete node;
}

// A refill for a view that has grown, before any column of the session
// before it grew the ring: the new session, decoding for the wider view,
// starts further left, and the ring has room for it and for the columns
// of the view before, which stay.
void SpectrogramFollowSmokeTest::refillForAWiderViewKeepsTheColumnsOfTheViewBefore() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    // A longer track, of which a session decoded 6,000 columns, as many as
    // a ring for the narrow view holds.
    constexpr int kLong = 20'000;
    const auto chunk = [&item](qint64 start, int count, quint64 generation, bool reset,
                               int sessionWidth, char value) {
        item.feedPrecomputedChunk(QByteArray(kBins * count, value), kBins, 0, count,
            static_cast<int>(start), kLong, kRate, kHop, false, reset, 1, reset, generation,
            sessionWidth, 2'048, quint64(kLong) * kHop, kLong);
    };
    chunk(10'000, 0, 2, true, 0, '\x00');
    chunk(10'000, 6'000, 2, false, 0, '\x70');
    int narrowCapacity = 0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        narrowCapacity = item.m_ringCapacity;
    }
    QVERIFY(narrowCapacity >= 6'000);
    QVERIFY(9'000 + narrowCapacity < 16'000);
    QCOMPARE(ringUnlike(item, 10'000, 15'999, '\x70'), QString());

    // The refill for a view 6,000 pixels wide.
    item.feedPrecomputedChunk(QByteArray(), 0, 0, 0, 0, 0, 0, 0, false, true, 1, false, 3);
    item.feedPrecomputedChunk(QByteArray(), kBins, 0, 0, 9'000, kLong, kRate, kHop, false,
        true, 1, false, 3, 6'000, 2'048, quint64(kLong) * kHop, kLong);
    item.feedPrecomputedChunk(QByteArray(kBins * 8, '\x30'), kBins, 0, 8, 12'000, kLong, kRate,
        kHop, false, false, 1, false, 3, 6'000, 2'048, quint64(kLong) * kHop, kLong);
    QCOMPARE(ringUnlike(item, 12'000, 12'007, '\x30'), QString());
    QCOMPARE(ringUnlike(item, 10'000, 11'999, '\x70'), QString());
    QCOMPARE(ringUnlike(item, 12'008, 15'999, '\x70'), QString());
    // The session's columns from its first on have room too.
    item.feedPrecomputedChunk(QByteArray(kBins * 8, '\x30'), kBins, 0, 8, 9'000, kLong, kRate,
        kHop, false, false, 1, false, 3, 6'000, 2'048, quint64(kLong) * kHop, kLong);
    QCOMPARE(ringUnlike(item, 9'000, 9'007, '\x30'), QString());
}

// With the real bridge and the GStreamer backend, playing in real time
// into a fake audio sink: a middle-drag to a part of the track the session
// has not decoded has the analysis decode that view, the plot's own seek
// keeps it as the engine confirms it, and a seek from elsewhere, a gapless
// successor and Repeat-One bring it back.
void SpectrogramFollowSmokeTest::gstreamerMovedViewIsDecodedAndSeeksBringItBack() {
    QVERIFY(gst_init_check(nullptr, nullptr, nullptr));
    GstElementFactory *fakeAudioSink = gst_element_factory_find("fakeaudiosink");
    QVERIFY2(fakeAudioSink != nullptr, "fakeaudiosink, from the GStreamer bad plugins, is missing");
    gst_object_unref(fakeAudioSink);
    const QByteArray sink = qgetenv("FERROUS_GST_OUTPUT_SINK");
    qputenv("FERROUS_GST_OUTPUT_SINK", "fakeaudiosink");
    const auto restoreSink = qScopeGuard([&sink]() { qputenv("FERROUS_GST_OUTPUT_SINK", sink); });
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = QFileInfo(dir.path()).canonicalFilePath();
    const QString first = base + QStringLiteral("/first.wav");
    const QString second = base + QStringLiteral("/second.wav");
    constexpr double kTrackSeconds = 40.0;
    QVERIFY(writeWav(first, kTrackSeconds));
    QVERIFY(writeWav(second, kTrackSeconds));

    // A pane 400 px wide, shown, whose columns the analysis sends.
    QQuickWindow window;
    window.resize(400, 100);
    presentWithoutDrawing(window);
    auto *item = new SpectrogramItem(window.contentItem());
    item->setWidth(kWidth);
    item->setHeight(100.0);
    item->setDisplayMode(1);
    item->setZoomEnabled(true);
    item->setCrosshairEnabled(true);
    item->setPlaying(true);
    BridgeClient bridge;
    bridge.setRepeatMode(0);
    bridge.clearQueue();
    bridge.setSpectrogramDisplayMode(1);
    bridge.setSpectrogramWidgetWidth(400);
    bridge.registerSpectrogramItem(item, 0);
    item->setClock(bridge.playbackClock());
    QObject::connect(item, &SpectrogramItem::seekRequested, &bridge, &BridgeClient::seek);
    QObject::connect(item, &SpectrogramItem::backendZoomRequested, &bridge,
        &BridgeClient::setSpectrogramZoomLevel);
    const auto finish = qScopeGuard([&bridge, item]() {
        bridge.setRepeatMode(0);
        bridge.stop();
        bridge.clearQueue();
        bridge.unregisterSpectrogramItem(item);
    });
    bridge.replaceWithPaths({first, second});
    const bool started = QTest::qWaitFor([&]() {
        return bridge.playbackState() == QStringLiteral("Playing")
            && bridge.currentTrackPath() == first
            && bridge.playbackClock()->currentPositionSeconds() > 0.2;
    }, 10000);
    QVERIFY2(started, qPrintable(QStringLiteral("%1 %2").arg(bridge.playbackState(), bridge.currentTrackPath())));
    const auto columnsPerSecond = [item]() {
        QMutexLocker lock(&item->m_stateMutex);
        return item->m_precomputedHopSize > 0
            ? static_cast<double>(item->m_precomputedSampleRateHz) / item->m_precomputedHopSize
            : 0.0;
    };
    const auto view = [item, &columnsPerSecond]() {
        const double rate = columnsPerSecond();
        QMutexLocker lock(&item->m_stateMutex);
        return item->centeredViewLocked(
            std::max(0.0, item->currentRenderPositionSecondsLocked(item->m_now())),
            item->canvasWidthLocked(), item->canvasHeightLocked(), item->canvasZoomLocked(),
            rate);
    };
    const auto holds = [item](const SpectrogramItem::CenteredView &shown) {
        QMutexLocker lock(&item->m_stateMutex);
        return shown.right > shown.left && item->ringHoldsColumnsLocked(shown.left, shown.right);
    };
    const auto engineDone = [&bridge]() { return bridge.playbackClock()->advancing(); };
    // A frame now and then, as the window shows them.
    QTimer frames;
    QObject::connect(&frames, &QTimer::timeout, item, [item]() { windowFrame(*item); });
    frames.start(16);

    // Zoomed in 8 times, 375 columns a second: the session decodes about
    // 20 s ahead of the playhead, and a view 35 s on is not among them for
    // another 15 s of playback.
    QTRY_VERIFY_WITH_TIMEOUT(columnsPerSecond() > 40.0, 10000);
    item->setZoomLevel(8.0);
    QTRY_VERIFY_WITH_TIMEOUT(columnsPerSecond() > 300.0 && holds(view()), 10000);
    const double moveColumns = 35.0 * columnsPerSecond();
    middleDrag(*item, kWidth, kWidth - moveColumns);
    QVERIFY(item->detached());
    const auto put = view();
    const double playhead = bridge.playbackClock()->currentPositionSeconds();
    QVERIFY(static_cast<double>(put.left) / columnsPerSecond() > playhead + 30.0);
    // The analysis decodes the view where it was put, long before
    // playback's lookahead would reach it.
    QTRY_VERIFY_WITH_TIMEOUT(holds(put), 5000);
    QCOMPARE(view().left, put.left);

    // A quick pan back, to a view that starts before the session's first
    // column, restarts the session around it. The columns the session
    // before drew of that view stay until the new session's replace them.
    const auto sessionState = [item]() {
        QMutexLocker lock(&item->m_stateMutex);
        return std::pair(item->m_ringColumnBase.value_or(-1), item->m_precomputedSessionGeneration);
    };
    const auto [firstColumn, firstGeneration] = sessionState();
    QVERIFY(firstColumn > 0 && firstColumn <= put.left);
    SpectrogramItem::CenteredView drawn = put;
    drawn.left = firstColumn;
    QTRY_VERIFY_WITH_TIMEOUT(holds(drawn), 5000);
    const qint64 back = put.left - (firstColumn - kWindow / 4);
    middleDrag(*item, 0.0, static_cast<double>(back));
    const auto backView = view();
    QCOMPARE(backView.left, firstColumn - kWindow / 4);
    SpectrogramItem::CenteredView kept = backView;
    kept.left = firstColumn;
    QString lost;
    QTimer watch;
    QObject::connect(&watch, &QTimer::timeout, item, [&]() {
        if (lost.isEmpty() && !holds(kept)) {
            lost = QStringLiteral("columns %1..%2 went missing, generation %3")
                .arg(kept.left).arg(kept.right).arg(sessionState().second);
        }
    });
    watch.start(0);
    QTRY_VERIFY_WITH_TIMEOUT(sessionState().second > firstGeneration && holds(backView), 5000);
    watch.stop();
    QVERIFY2(lost.isEmpty(), qPrintable(lost));
    QCOMPARE(view().left, backView.left);

    // The plot's own seek, into the view, keeps it while the engine seeks
    // and confirms it.
    const double target = rightClickAt(*item, 0.1 * kWidth);
    QVERIFY(target > 25.0);
    QTRY_VERIFY_WITH_TIMEOUT(engineDone(), 10000);
    QVERIFY(item->detached());
    QCOMPARE(view().left, backView.left);

    // A seek from elsewhere, as the seek bar's, brings it back, and the
    // analysis decodes the playhead's view again.
    bridge.seek(2.0);
    QTRY_VERIFY_WITH_TIMEOUT(!item->detached(), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(engineDone() && holds(view()), 10000);

    // A gapless successor, at the default zoom: a view moved back, whose
    // playhead has passed it, follows the next track.
    item->setZoomLevel(1.0);
    QTRY_VERIFY_WITH_TIMEOUT(columnsPerSecond() > 40.0 && columnsPerSecond() < 50.0, 10000);
    bridge.seek(kTrackSeconds - 2.0);
    QTRY_VERIFY_WITH_TIMEOUT(engineDone(), 10000);
    middleDrag(*item, 0.0, kWidth);
    QVERIFY(item->detached());
    QTRY_VERIFY_WITH_TIMEOUT(bridge.currentTrackPath() == second, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!item->detached(), 10000);

    // Repeat-One: the same file again.
    bridge.setRepeatMode(1);
    bridge.seek(kTrackSeconds - 2.0);
    QTRY_VERIFY_WITH_TIMEOUT(engineDone() && view().left > 0, 10000);
    middleDrag(*item, 0.0, kWidth);
    QVERIFY(item->detached());
    const quint64 token = bridge.playbackClock()->state().trackToken;
    QTRY_VERIFY_WITH_TIMEOUT(bridge.playbackClock()->state().trackToken != token, 10000);
    QCOMPARE(bridge.currentTrackPath(), second);
    QTRY_VERIFY_WITH_TIMEOUT(!item->detached(), 10000);

    // Autoscroll, zoomed in 8 times, a view of about a second scrolling
    // four views a second towards the end: the analysis decodes the view where it
    // goes, and has it once it stops. A seek from elsewhere stops it.
    bridge.setRepeatMode(0);
    bridge.seek(5.0);
    item->setZoomLevel(8.0);
    QTRY_VERIFY_WITH_TIMEOUT(engineDone() && columnsPerSecond() > 300.0 && holds(view()), 10000);
    QObject::connect(&frames, &QTimer::timeout, item,
        [item]() { item->m_autoscroll.frameShown(); });
    middleClick(*item, 200.0);
    QVERIFY(item->m_autoscroll.active() && item->detached());
    const qint64 clicked = view().left;
    pointerAt(*item, kWidth);
    QTRY_VERIFY_WITH_TIMEOUT(view().left > clicked + 4 * kWindow, 10000);
    item->m_autoscroll.stop();
    QVERIFY(item->detached());
    QTRY_VERIFY_WITH_TIMEOUT(holds(view()), 5000);
    middleClick(*item, 200.0);
    QVERIFY(item->m_autoscroll.active());
    bridge.seek(2.0);
    QTRY_VERIFY_WITH_TIMEOUT(!item->m_autoscroll.active() && !item->detached(), 10000);

    // A track change stops it: Repeat-One, the same file again.
    bridge.setRepeatMode(1);
    bridge.seek(kTrackSeconds - 2.0);
    QTRY_VERIFY_WITH_TIMEOUT(engineDone() && view().left > 0, 10000);
    middleClick(*item, 200.0);
    QVERIFY(item->m_autoscroll.active());
    const quint64 repeatToken = bridge.playbackClock()->state().trackToken;
    QTRY_VERIFY_WITH_TIMEOUT(bridge.playbackClock()->state().trackToken != repeatToken, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!item->m_autoscroll.active() && !item->detached(), 10000);
    frames.stop();
}

// Autoscroll after a middle click moves the centered view by the pointer's
// distance from the click, as the waveform's does: none within the dead
// zone, a view a second half way to the plot's edge, four at the edge, up
// to eight, and at most kAutoscrollMaxSecondsPerSecond of the track, so
// that the analysis keeps up. It asks for frames only while the view
// moves.
void SpectrogramFollowSmokeTest::autoscrollMovesByThePointersDistance() {
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0, false);
    const qint64 following = viewOf(item).left;
    middleClick(item, 200.0);
    QVERIFY(item.m_autoscroll.active());
    QVERIFY(item.detached());
    QVERIFY(item.viewFollow()->autoscrolling());
    QCOMPARE(viewOf(item).left, following);
    QVERIFY(!viewOf(item).scrolls);

    // Within the dead zone the view holds still and asks for no frames.
    for (const double x : {200.0, 211.0, 189.0}) {
        pointerAt(item, x);
        autoscrollFor(item, time, 0.5);
        QCOMPARE(viewOf(item).left, following);
        QCOMPARE(item.m_autoscroll.m_lastFrameNs, qint64(0));
    }

    // A view a second half way to the plot's edge, four at its edge, eight,
    // at most, past it.
    const double reach = kWidth / 2.0 - ViewAutoscroll::kDeadZonePixels;
    struct Case { double x; double viewsPerSecond; };
    for (const Case &c : {Case{200.0 + 12.0 + reach / 2.0, 1.0}, Case{400.0, 4.0},
                          Case{0.0, -4.0}, Case{200.0 - 12.0 - reach / 2.0, -1.0},
                          Case{2000.0, 8.0}, Case{-2000.0, -8.0}}) {
        pointerAt(item, c.x);
        QVERIFY(std::abs(item.m_autoscroll.currentViewsPerSecond() - c.viewsPerSecond) < 1e-9);
        const qint64 before = viewOf(item).left;
        autoscrollFor(item, time, 0.25);
        const qint64 moved = viewOf(item).left - before;
        QVERIFY2(std::abs(static_cast<double>(moved) - c.viewsPerSecond * kWindow * 0.25) <= 1.0,
                 qPrintable(QStringLiteral("%1 px: moved %2").arg(c.x).arg(moved)));
        QVERIFY(item.detached());
    }

    // Held at the end of the track, it asks for no more frames; a move back
    // moves the view from there at once.
    pointerAt(item, 2000.0);
    autoscrollFor(item, time, 70.0 / 8.53 / 4.0);
    QCOMPARE(viewOf(item).left, qint64(kColumns - kWindow));
    QCOMPARE(item.m_autoscroll.m_lastFrameNs, qint64(0));
    pointerAt(item, 0.0);
    autoscrollFor(item, time, 0.25);
    QVERIFY(std::abs(viewOf(item).left - (kColumns - kWindow - kWindow)) <= 1);

    // The wheel zooms about the pointer meanwhile, and autoscroll goes on.
    takeZoomRequests(item);
    wheelAt(item, 300.0, 120);
    QVERIFY(item.m_autoscroll.active() && item.detached());
    QCOMPARE(item.viewFollow()->snapshot().anchorFraction, 300.0 / kWidth);
    const double anchor = item.viewFollow()->snapshot().anchorSeconds;
    autoscrollFor(item, time, 0.5);
    QVERIFY(item.viewFollow()->snapshot().anchorSeconds < anchor);

    // Held at the end of the track, a zoom about the pointer near the
    // plot's right edge makes room to scroll on: it goes on at once.
    pointerAt(item, 390.0);
    autoscrollFor(item, time, 10.0);
    QCOMPARE(item.m_autoscroll.m_lastFrameNs, qint64(0));
    wheelAt(item, 390.0, 120);
    QVERIFY(item.m_autoscroll.m_lastFrameNs != 0);
    const double zoomedAnchor = item.viewFollow()->snapshot().anchorSeconds;
    autoscrollFor(item, time, 0.1);
    QVERIFY(item.viewFollow()->snapshot().anchorSeconds > zoomedAnchor);

    // Four views a second of a view 42.7 s wide, at the plot's edge, are
    // within the cap of seconds of the track a second; eight, past the
    // plot, are not, and scroll at that cap.
    QCOMPARE(SpectrogramItem::kAutoscrollMaxSecondsPerSecond, 200.0);
    SpectrogramItem wide;
    TestTime wideTime;
    prepare(wide, wideTime, 30.0, false);
    wide.setWidth(2'000.0);
    frame(wide);
    middleClick(wide, 1'000.0);
    QVERIFY(wide.m_autoscroll.active());
    struct WideCase { double x; double columnsPerSecond; };
    for (const WideCase &c : {WideCase{2'000.0, 4.0 * 2'000.0},
             WideCase{10'000.0, SpectrogramItem::kAutoscrollMaxSecondsPerSecond * kColumnsPerSecond},
             WideCase{0.0, -4.0 * 2'000.0}}) {
        pointerAt(wide, c.x);
        const qint64 wideBefore = viewOf(wide).left;
        autoscrollFor(wide, wideTime, 0.1);
        const double wideMoved = static_cast<double>(viewOf(wide).left - wideBefore);
        QVERIFY2(std::abs(wideMoved - c.columnsPerSecond * 0.1) <= 1.0,
                 qPrintable(QStringLiteral("%1 px: moved %2").arg(c.x).arg(wideMoved)));
    }

    // The press that stopped it, become a drag, pans; the next click, even
    // one of the same timestamp, starts autoscroll again.
    wide.m_autoscroll.stop();
    wide.m_autoscroll.m_stopPressTimestamp = 0;
    middleDrag(wide, 1'000.0, 900.0);
    QVERIFY(!wide.m_autoscroll.active());
    middleClick(wide, 1'000.0);
    QVERIFY(wide.m_autoscroll.active());
}

// The lanes of a plot share their view: autoscroll on one moves all of
// them, and a middle click on another, which the window gives to the
// autoscroll, stops it.
void SpectrogramFollowSmokeTest::autoscrollMovesEveryLaneOfThePlot() {
    SpectrogramViewFollow follow;
    SpectrogramItem left;
    SpectrogramItem right;
    TestTime time;
    left.setViewFollow(&follow);
    right.setViewFollow(&follow);
    prepare(left, time, 60.0, false);
    prepare(right, time, 60.0, false);
    const qint64 following = viewOf(left).left;
    middleClick(right, 200.0);
    QVERIFY(left.detached() && right.detached());
    // A view a second, half way to the plot's edge.
    pointerAt(right, 200.0 + ViewAutoscroll::kDeadZonePixels
        + (kWidth / 2.0 - ViewAutoscroll::kDeadZonePixels) / 2.0);
    autoscrollFor(right, time, 0.5);
    QVERIFY(std::abs(viewOf(left).left - (following + kWindow / 2)) <= 1);
    QCOMPARE(viewOf(left).left, viewOf(right).left);
    // Follow Playhead on the other lane stops it.
    left.followPlayhead();
    QCoreApplication::processEvents();
    QVERIFY(!right.m_autoscroll.active());
    QVERIFY(!left.detached() && !right.detached());

    // The wheel on the other lane zooms both, as the surface passes it on:
    // a view held at the end of the track goes on at once.
    takeZoomRequests(left);
    QObject::connect(&left, &SpectrogramItem::zoomRequested, &right,
        [&right](double zoom) { right.setZoomLevel(zoom); });
    middleClick(right, 200.0);
    pointerAt(right, 390.0);
    autoscrollFor(right, time, 20.0);
    QCOMPARE(viewOf(right).left, qint64(kColumns - kWindow));
    QCOMPARE(right.m_autoscroll.m_lastFrameNs, qint64(0));
    wheelAt(left, 390.0, 120);
    QVERIFY(right.m_autoscroll.m_lastFrameNs != 0);
    const double zoomedAnchor = follow.snapshot().anchorSeconds;
    autoscrollFor(right, time, 0.1);
    QVERIFY(follow.snapshot().anchorSeconds > zoomedAnchor);
    right.m_autoscroll.stop();

    // A lane that goes while it autoscrolls, as when the channels change,
    // leaves the view to the others, as at the end of a drag.
    auto *gone = new SpectrogramItem;
    gone->setViewFollow(&follow);
    prepare(*gone, time, 60.0, false);
    middleClick(*gone, 200.0);
    QVERIFY(follow.autoscrolling());
    delete gone;
    QVERIFY(!follow.autoscrolling());
    QVERIFY(left.detached());
}

// A rolling view stays live, and a view of the whole track has nowhere to
// scroll to: a middle click there does nothing.
void SpectrogramFollowSmokeTest::autoscrollInRollingModeOrOfTheWholeTrackDoesNothing() {
    SpectrogramItem rolling;
    TestTime time;
    prepare(rolling, time, 60.0);
    rolling.setDisplayMode(0);
    middleClick(rolling, 200.0);
    QVERIFY(!rolling.m_autoscroll.active());
    QVERIFY(!rolling.detached());
    QVERIFY(!rolling.viewFollow()->autoscrolling());

    SpectrogramItem whole;
    TestTime wholeTime;
    prepare(whole, wholeTime, 60.0);
    whole.setWidth(5'200.0);
    middleClick(whole, 3'000.0);
    QVERIFY(!whole.m_autoscroll.active());
    QVERIFY(!whole.detached());
    QCOMPARE(viewOf(whole).left, qint64(0));
}

void SpectrogramFollowSmokeTest::autoscrollArmsTheReattachPointWhenItStops_data() {
    QTest::addColumn<double>("pointer");
    QTest::addColumn<bool>("glidesBack");
    QTest::addRow("playhead left of the re-attach point") << 400.0 << true;
    QTest::addRow("playhead past the view") << 0.0 << false;
}

// While autoscroll runs, nothing glides back; when it stops, the view arms
// its re-attach point as at the end of a drag.
void SpectrogramFollowSmokeTest::autoscrollArmsTheReattachPointWhenItStops() {
    QFETCH(double, pointer);
    QFETCH(bool, glidesBack);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    middleClick(item, 200.0);
    const qint64 held = viewOf(item).left;
    // Held in the dead zone while the playhead plays through the view and
    // past it: no glide.
    autoscrollFor(item, time, 9.0);
    QVERIFY(playheadFraction(item) > 1.0);
    QCOMPARE(viewOf(item).left, held);
    QCOMPARE(modeOf(item), ViewFollow::Mode::Detached);
    QVERIFY(std::isinf(item.viewFollow()->snapshot().reattachSeconds));

    // A view's span on or back from there: four views a second at the
    // plot's edge.
    pointerAt(item, pointer);
    autoscrollFor(item, time, 0.25);
    item.m_autoscroll.stop();
    QVERIFY(!item.viewFollow()->autoscrolling());
    QCOMPARE(std::isfinite(item.viewFollow()->snapshot().reattachSeconds), glidesBack);
    bool glided = false;
    for (int step = 0; step < 60 * 20; ++step) {
        time.advance(1.0 / 60.0);
        frame(item);
        glided = glided || modeOf(item) != ViewFollow::Mode::Detached;
    }
    QCOMPARE(glided, glidesBack);
    QCOMPARE(item.detached(), !glidesBack);
}

void SpectrogramFollowSmokeTest::autoscrollStopsAsTheViewComesBack_data() {
    QTest::addColumn<QString>("event");
    QTest::addColumn<bool>("keeps");
    QTest::addRow("own seek") << QStringLiteral("own seek") << true;
    QTest::addRow("follow playhead") << QStringLiteral("follow playhead") << false;
    QTest::addRow("seek bar") << QStringLiteral("seek bar") << false;
    QTest::addRow("stop") << QStringLiteral("stop") << false;
    QTest::addRow("gapless successor") << QStringLiteral("gapless successor") << false;
    QTest::addRow("repeat one") << QStringLiteral("repeat one") << false;
    QTest::addRow("switch to rolling") << QStringLiteral("switch to rolling") << false;
    QTest::addRow("zoom out to the whole track") << QStringLiteral("zoom out") << false;
    QTest::addRow("hidden") << QStringLiteral("hidden") << false;
}

// Follow Playhead (and Reset Zoom, which calls it), a seek other than the
// plot's own, a stop, a track change, including a gapless successor and
// Repeat-One, and a switch to rolling stop autoscroll and bring the view
// back to the playhead; the plot's own seek keeps both. Hiding the plot, as
// a switch to the waveform does, stops it too.
void SpectrogramFollowSmokeTest::autoscrollStopsAsTheViewComesBack() {
    QFETCH(QString, event);
    QFETCH(bool, keeps);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    takeZoomRequests(item);
    QSignalSpy stops(&item.m_autoscroll, &ViewAutoscroll::stopped);
    middleClick(item, 200.0);
    pointerAt(item, 100.0);
    autoscrollFor(item, time, 0.5);
    QVERIFY(item.m_autoscroll.active() && item.detached());
    const qint64 scrolled = viewOf(item).left;
    PlaybackClock &clock = testClock(item);
    const quint64 token = clock.state().trackToken;
    if (event == QStringLiteral("own seek")) {
        const double target = rightClickAt(item, 300.0);
        clock.holdAt(target);
        engineLands(item, target + 0.04);
    } else if (event == QStringLiteral("follow playhead")) {
        item.followPlayhead();
    } else if (event == QStringLiteral("seek bar")) {
        clock.holdAt(10.0);
        engineLands(item, 10.03);
    } else if (event == QStringLiteral("stop")) {
        item.setPlaying(false);
        PlaybackSample stopped;
        stopped.trackToken = token;
        clock.applySample(stopped, true);
    } else if (event == QStringLiteral("gapless successor")
               || event == QStringLiteral("repeat one")) {
        PlaybackSample next;
        next.positionSeconds = 0.0;
        next.sampledAtNs = clock.nowNs();
        next.advancing = true;
        next.trackToken = token + 1;
        clock.applySample(next, false);
    } else if (event == QStringLiteral("switch to rolling")) {
        item.setDisplayMode(0);
        item.setDisplayMode(1);
    } else if (event == QStringLiteral("zoom out")) {
        item.setWidth(5'200.0);
    } else {
        item.setVisible(false);
    }
    frame(item);
    QCoreApplication::processEvents();
    QCOMPARE(item.m_autoscroll.active(), keeps);
    QCOMPARE(stops.count(), keeps ? 0 : 1);
    QCOMPARE(item.viewFollow()->autoscrolling(), keeps);
    if (keeps) {
        QVERIFY(item.detached());
        QCOMPARE(viewOf(item).left, scrolled);
        autoscrollFor(item, time, 0.5);
        QVERIFY(viewOf(item).left < scrolled);
    } else if (event == QStringLiteral("hidden")) {
        // Stopped as at the end of a drag: where it was.
        QCOMPARE(viewOf(item).left, scrolled);
    } else {
        QVERIFY(!item.detached());
        QCOMPARE(modeOf(item), ViewFollow::Mode::Playhead);
        if (event != QStringLiteral("zoom out")) {
            QCOMPARE(viewOf(item).left, followingLeftOf(item));
        }
    }
}

// In a window: a middle click on a centered view starts autoscroll, and the
// pointer moves the view with the window's frames, with a horizontal
// resize cursor; Escape stops it before the window's own Escape takes the
// key, and another middle click stops it. A rolling view ignores the click.
void SpectrogramFollowSmokeTest::autoscrollInAWindow() {
    QQuickWindow window;
    window.resize(600, 200);
    auto *item = new SpectrogramItem(window.contentItem());
    item->setX(100.0);
    item->setY(20.0);
    item->setWidth(kWidth);
    item->setHeight(100.0);
    item->setDisplayMode(1);
    item->setZoomEnabled(true);
    feedTrack(*item);
    setTestPosition(*item, 60.0, 1);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.requestActivate();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QShortcut escape(QKeySequence(Qt::Key_Escape), &window);
    QSignalSpy escapes(&escape, &QShortcut::activated);
    const QPoint click(300, 70);
    const qint64 following = viewOf(*item).left;

    QTest::mouseClick(&window, Qt::MiddleButton, Qt::NoModifier, click);
    QVERIFY(item->m_autoscroll.active());
    QVERIFY(item->detached());
    QVERIFY(QGuiApplication::overrideCursor() != nullptr);
    QCOMPARE(QGuiApplication::overrideCursor()->shape(), Qt::SizeHorCursor);
    QTest::mouseMove(&window, QPoint(380, 70));
    QTRY_VERIFY_WITH_TIMEOUT(viewOf(*item).left > following + 50, 5000);

    // Out of the window, whose Leave tells no position, it goes on at the
    // speed it had where the pointer was last seen, with the frames alone
    // and no more events, by whichever edge it left: here the top.
    QTest::mouseMove(&window, QPoint(380, 0));
    const double leaving = item->m_autoscroll.currentViewsPerSecond();
    QVERIFY(leaving > 0.0);
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(&window, &leave);
    QCOMPARE(item->m_autoscroll.currentViewsPerSecond(), leaving);
    const qint64 outside = viewOf(*item).left;
    QTRY_VERIFY_WITH_TIMEOUT(viewOf(*item).left > outside + 20, 5000);
    QCOMPARE(item->m_autoscroll.currentViewsPerSecond(), leaving);
    // Back in on the other side of the click, it scrolls that way at once.
    QEnterEvent enter(QPointF(20, 70), QPointF(20, 70), window.mapToGlobal(QPointF(20, 70)));
    QCoreApplication::sendEvent(&window, &enter);
    QVERIFY(item->m_autoscroll.currentViewsPerSecond() < 0.0);
    const qint64 back = viewOf(*item).left;
    QTRY_VERIFY_WITH_TIMEOUT(viewOf(*item).left < back - 20, 5000);
    QTest::mouseMove(&window, QPoint(380, 70));
    QCoreApplication::sendEvent(&window, &leave);

    // Escape stops it, and only it, with the pointer outside too.
    QTest::keyClick(&window, Qt::Key_Escape);
    QVERIFY(!item->m_autoscroll.active());
    QCOMPARE(escapes.count(), 0);
    QVERIFY(QGuiApplication::overrideCursor() == nullptr);
    QVERIFY(item->detached());
    const qint64 stopped = viewOf(*item).left;
    QTest::qWait(100);
    QCOMPARE(viewOf(*item).left, stopped);

    QTest::mouseClick(&window, Qt::MiddleButton, Qt::NoModifier, click);
    QVERIFY(item->m_autoscroll.active());
    QTest::mouseClick(&window, Qt::MiddleButton, Qt::NoModifier, QPoint(560, 70));
    QVERIFY(!item->m_autoscroll.active());
    QTest::qWait(100);
    QCOMPARE(viewOf(*item).left, stopped);

    // One on the plot stops it too, without starting it again, and a drag
    // from it pans as a drag does.
    QTest::mouseClick(&window, Qt::MiddleButton, Qt::NoModifier, click);
    QVERIFY(item->m_autoscroll.active());
    QTest::mouseClick(&window, Qt::MiddleButton, Qt::NoModifier, QPoint(320, 70));
    QVERIFY(!item->m_autoscroll.active());
    QCOMPARE(viewOf(*item).left, stopped);
    QTest::mouseClick(&window, Qt::MiddleButton, Qt::NoModifier, click);
    QVERIFY(item->m_autoscroll.active());
    QTest::mousePress(&window, Qt::MiddleButton, Qt::NoModifier, QPoint(300, 70));
    QVERIFY(!item->m_autoscroll.active());
    QTest::mouseMove(&window, QPoint(250, 70));
    QTest::mouseMove(&window, QPoint(200, 70));
    QTest::mouseRelease(&window, Qt::MiddleButton, Qt::NoModifier, QPoint(200, 70));
    QVERIFY(!item->m_autoscroll.active());
    QCOMPARE(viewOf(*item).left, stopped + 100);

    // Rolling, the click does nothing.
    item->setDisplayMode(0);
    QTest::mouseClick(&window, Qt::MiddleButton, Qt::NoModifier, click);
    QVERIFY(!item->m_autoscroll.active());
    QVERIFY(!item->detached());
    QVERIFY(QGuiApplication::overrideCursor() == nullptr);
}

namespace {

// A spectrogram surface in a window 600 px wide, of a track that is decoded.
const char kSurfaceInAWindow[] = R"QML(
import QtQuick 2.15
import QtQuick.Window 2.15
import "components" as Components
import "viewers" as Viewers

Window {
    id: paletteRoot
    width: 600
    height: 240
    visible: true

    QtObject {
        id: bridge
        objectName: "surfaceBridge"
        property string playbackState: "Paused"
        property int spectrogramViewMode: 1
        property int spectrogramDisplayMode: 1
        property real dbRange: 90
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property bool showFps: false
        property int sampleRateHz: 48000
        property bool showSpectrogramCrosshair: true
        property bool showSpectrogramScale: false
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property string currentTrackPath: "/fixture/track.flac"
        property var currentTrackChannelLabels: []
        signal precomputedSpectrogramChannelsReady(int channelCount, bool bufferReset)
        signal playbackChanged()
        function isChannelSilent(channelIndex) { return false }
        function setSpectrogramZoomLevel(level) {}
        function registerSpectrogramItem(item, channelIndex) {}
        function unregisterSpectrogramItem(item) {}
        function setSpectrogramWidgetWidth(width) {}
    }

    Components.UiPalette { id: palette; windowRoot: paletteRoot }

    Viewers.SpectrogramSurface {
        objectName: "surfaceInAWindow"
        anchors.fill: parent
        uiBridge: bridge
        uiPalette: palette
    }
}
)QML";

struct SurfaceInAWindow {
    QQmlApplicationEngine engine;
    std::unique_ptr<QObject> root;
    QQuickWindow *window = nullptr;
    QQuickItem *surface = nullptr;
    // From the top.
    QList<SpectrogramItem *> lanes;

    QString load(int channels, int displayMode) {
        QString error;
        root.reset(createQmlObjectFromSource(engine, QByteArray(kSurfaceInAWindow),
            QUrl::fromLocalFile(
                QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml")),
            &error));
        window = qobject_cast<QQuickWindow *>(root.get());
        if (window == nullptr) return QStringLiteral("no window: ") + error;
        surface = window->findChild<QQuickItem *>(QStringLiteral("surfaceInAWindow"));
        QObject *bridge = window->findChild<QObject *>(QStringLiteral("surfaceBridge"));
        if (surface == nullptr || bridge == nullptr) return QStringLiteral("no surface");
        bridge->setProperty("spectrogramDisplayMode", displayMode);
        if (!QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady",
                                       Q_ARG(int, channels), Q_ARG(bool, true))) {
            return QStringLiteral("could not supply spectrogram channels");
        }
        const bool made = QTest::qWaitFor([&]() {
            lanes.clear();
            collectQuickItems(surface, &lanes);
            return lanes.size() == channels;
        });
        if (!made || !QTest::qWaitForWindowExposed(window)) return QStringLiteral("no lanes");
        std::sort(lanes.begin(), lanes.end(), [](SpectrogramItem *a, SpectrogramItem *b) {
            return a->mapToScene(QPointF()).y() < b->mapToScene(QPointF()).y();
        });
        for (SpectrogramItem *lane : std::as_const(lanes)) {
            feedTrack(*lane);
            setTestPosition(*lane, 60.0, 1);
        }
        return QString();
    }
};

// Empty when each lane has laid its crosshair's line out at `x`, and the
// lowest its time there too; else what the first that has not shows.
QString crosshairNotAt(const SurfaceInAWindow &plot, int x) {
    const double scale = plot.window->effectiveDevicePixelRatio();
    const int column = static_cast<int>(std::floor(x * scale + 1e-9));
    for (int index = 0; index < plot.lanes.size(); ++index) {
        SpectrogramItem &lane = *plot.lanes[index];
        QMutexLocker lock(&lane.m_stateMutex);
        const QRect line = lane.m_crosshairVerticalLineRect;
        if (line.isEmpty() || line.x() != column) {
            return QStringLiteral("lane %1's line is at %2, not %3")
                .arg(index).arg(line.x()).arg(column);
        }
        if (!lane.showCrosshairTime()) continue;
        bool timed = false;
        for (const SpectrogramOverlayImage &image : std::as_const(lane.m_crosshair.images)) {
            timed = timed || (image.kind == SpectrogramOverlayImage::ReadoutPlate
                && std::abs(image.rect.center().x() - x) <= 2.0);
        }
        if (!timed) return QStringLiteral("no time at %1").arg(x);
    }
    return QString();
}

} // namespace

void SpectrogramFollowSmokeTest::crosshairStaysWholeThroughAMiddleDrag_data() {
    QTest::addColumn<int>("channels");
    QTest::addColumn<int>("displayMode");
    QTest::addColumn<int>("fromLane");
    QTest::newRow("stereo, centered") << 2 << 1 << 0;
    QTest::newRow("stereo, centered, from the lowest") << 2 << 1 << 1;
    QTest::newRow("stereo, rolling") << 2 << 0 << 0;
    QTest::newRow("5.1, centered") << 6 << 1 << 0;
    QTest::newRow("5.1, centered, from a middle lane") << 6 << 1 << 2;
    QTest::newRow("5.1, rolling") << 6 << 0 << 0;
}

// Through a middle-drag every lane's line, and the time on the lowest, is at
// the pointer on each of its moves: short of the drag distance, panning, in
// rolling mode, which does not pan, in another lane than it began in, and
// over a gapless or Repeat-One change of the track.
void SpectrogramFollowSmokeTest::crosshairStaysWholeThroughAMiddleDrag() {
    QFETCH(int, channels);
    QFETCH(int, displayMode);
    QFETCH(int, fromLane);
    SurfaceInAWindow plot;
    const QString error = plot.load(channels, displayMode);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QQuickWindow *window = plot.window;
    const auto middleOf = [&](int lane) {
        SpectrogramItem *item = plot.lanes[lane];
        return static_cast<int>(item->mapToScene(QPointF(0.0, item->height() / 2)).y());
    };
    const int y = middleOf(fromLane);
    QTest::mouseMove(window, QPoint(400, y));
    QTRY_COMPARE(crosshairNotAt(plot, 400), QString());

    QTest::mousePress(window, Qt::MiddleButton, Qt::NoModifier, QPoint(400, y));
    for (const int x : {397, 380, 331, 281, 232}) {
        QTest::mouseMove(window, QPoint(x, y));
        // Paused, so only the crosshair's own frame lays it out.
        QTRY_COMPARE(crosshairNotAt(plot, x), QString());
    }
    QCOMPARE(plot.surface->property("detached").toBool(), displayMode == 1);

    // Into another lane, still dragging.
    const int other = fromLane == 0 ? channels - 1 : 0;
    QTest::mouseMove(window, QPoint(200, middleOf(other)));
    QTRY_COMPARE(crosshairNotAt(plot, 200), QString());

    // The next track, gapless or the same again, with the button held; a
    // chunk of the last one's session that comes late changes nothing.
    for (const quint64 token : {quint64(2), quint64(3)}) {
        for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
            feedTrack(*lane, token, token);
            setTestPosition(*lane, 0.5, token);
            lane->feedPrecomputedChunk(QByteArray(kBins * 8, '\x30'), kBins, 0, 8, 0, kColumns,
                kRate, kHop, false, false, token - 1, false, token - 1);
        }
        const int x = token == 2 ? 170 : 140;
        QTest::mouseMove(window, QPoint(x, y));
        QTRY_COMPARE(crosshairNotAt(plot, x), QString());
    }

    QTest::mouseRelease(window, Qt::MiddleButton, Qt::NoModifier, QPoint(140, y));
    QTRY_COMPARE(crosshairNotAt(plot, 140), QString());
    QTest::mouseMove(window, QPoint(260, y));
    QTRY_COMPARE(crosshairNotAt(plot, 260), QString());
}

void SpectrogramFollowSmokeTest::crosshairIsOneColumnInEveryFrame_data() {
    QTest::addColumn<int>("channels");
    QTest::newRow("stereo") << 2;
    QTest::newRow("5.1") << 6;
}

// Every frame that shows the crosshair shows its line on one device column
// in every lane, the pointer's own lane too: as the pointer comes onto the
// plot, as a middle-drag starts on it and goes on into another lane, and as
// the pointer goes from lane to lane, whose leave the lane it left may get
// after the one it went on got its enter. The lanes' lines were up to 2 px
// apart at a drag's start (H15): the pointer's lane drew its own pointer,
// the others the one the plot shared.
void SpectrogramFollowSmokeTest::crosshairIsOneColumnInEveryFrame() {
    QFETCH(int, channels);
    SurfaceInAWindow plot;
    const QString error = plot.load(channels, 1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QQuickWindow *window = plot.window;
    // Each frame's columns, lane by lane (-1 for none), as it is drawn.
    QList<QList<int>> frames;
    const QMetaObject::Connection recording = QObject::connect(window, &QQuickWindow::afterSynchronizing, window,
        [&plot, &frames]() {
            // A lane lays its line out only while it shows one.
            QList<int> columns;
            for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
                QMutexLocker lock(&lane->m_stateMutex);
                const QRect line = lane->m_crosshairVerticalLineRect;
                const bool shown = lane->m_crosshairEnabled
                    && (lane->pointerOnLocked() || lane->m_crosshairSharedX >= 0.0);
                columns.append(shown && !line.isEmpty() ? line.x() : -1);
            }
            frames.append(columns);
        }, Qt::DirectConnection);
    const auto send = [&](QEvent::Type type, QPointF scene, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, scene, scene, window->mapToGlobal(scene), button, buttons, Qt::NoModifier);
        QGuiApplication::sendEvent(window, &event);
    };
    // Where the pointer is.
    QPointF at;
    // What a frame drawn now shows: in every lane a line on one column, the
    // pointer's, or in none.
    QString steps;
    const auto frame = [&](const QString &step) -> QString {
        frames.clear();
        window->grabWindow();
        steps += step + QLatin1Char(' ');
        if (frames.isEmpty()) return QStringLiteral("after %1: no frame").arg(steps);
        const int pointerColumn = static_cast<int>(std::floor(at.x() * window->effectiveDevicePixelRatio() + 1e-9));
        for (const QList<int> &columns : std::as_const(frames)) {
            if (columns.count(columns.first()) != columns.size()
                || (columns.first() >= 0 && columns.first() != pointerColumn)) {
                QString text;
                for (const int c : columns) text += QString::number(c) + QLatin1Char(' ');
                return QStringLiteral("after %1: the lanes' lines at %2(-1 for none)").arg(steps, text);
            }
        }
        return QString();
    };
    const auto middleOf = [&](int lane) {
        SpectrogramItem *item = plot.lanes[lane];
        return item->mapToScene(QPointF(0.0, item->height() / 2)).y();
    };
    // The last frame drew the line, wherever the pointer is on the plot.
    const auto allShow = [&]() { return !frames.isEmpty() && frames.last().first() >= 0; };
    const QPointF outside(-20.0, middleOf(0));
    at = outside;
    send(QEvent::MouseMove, outside, Qt::NoButton, Qt::NoButton);
    QCOMPARE(frame(QStringLiteral("outside")), QString());

    // Onto the top lane, off whole pixels, then pressed there, held still.
    const double y = middleOf(0) + 0.4;
    at = QPointF(420.6, y);
    send(QEvent::MouseMove, at, Qt::NoButton, Qt::NoButton);
    QCOMPARE(frame(QStringLiteral("on")), QString());
    QVERIFY(allShow());
    at.rx() -= 1.3;
    send(QEvent::MouseMove, at, Qt::NoButton, Qt::NoButton);
    QCOMPARE(frame(QStringLiteral("moved")), QString());
    // The crosshair hidden, as with the viewer's controls, while the
    // pointer moves on, and shown again there.
    plot.surface->setProperty("interactiveOverlaysVisible", false);
    at.rx() += 6.2;
    send(QEvent::MouseMove, at, Qt::NoButton, Qt::NoButton);
    QCOMPARE(frame(QStringLiteral("hidden")), QString());
    QVERIFY(!allShow());
    plot.surface->setProperty("interactiveOverlaysVisible", true);
    QCOMPARE(frame(QStringLiteral("shown again")), QString());
    QVERIFY(allShow());
    send(QEvent::MouseButtonPress, at, Qt::MiddleButton, Qt::MiddleButton);
    QCOMPARE(frame(QStringLiteral("pressed")), QString());
    QCOMPARE(frame(QStringLiteral("held")), QString());
    // The drag, as the plot pans, then down into the lowest lane.
    for (int step = 0; step < 10; ++step) {
        at.rx() -= step == 0 ? 0.7 : 17.35;
        send(QEvent::MouseMove, at, Qt::NoButton, Qt::MiddleButton);
        QCOMPARE(frame(QStringLiteral("drag %1").arg(step)), QString());
        QVERIFY(allShow());
    }
    QVERIFY(plot.surface->property("detached").toBool());
    for (const double down : {middleOf(0) + 30.2, middleOf(channels - 1) + 0.3}) {
        at = QPointF(at.x() - 3.6, down);
        send(QEvent::MouseMove, at, Qt::NoButton, Qt::MiddleButton);
        QCOMPARE(frame(QStringLiteral("down")), QString());
        QVERIFY(allShow());
    }
    send(QEvent::MouseButtonRelease, at, Qt::MiddleButton, Qt::NoButton);
    QCOMPARE(frame(QStringLiteral("released")), QString());
    QVERIFY(allShow());

    // From lane to lane, over a seam and straight across it, each way.
    for (int pass = 0; pass < 2; ++pass) {
        for (int lane = channels - 1; lane >= 0; --lane) {
            at = QPointF(at.x() + 5.3, middleOf(lane) + (pass == 0 ? 0.2 : 0.7));
            send(QEvent::MouseMove, at, Qt::NoButton, Qt::NoButton);
            QCOMPARE(frame(QStringLiteral("to lane %1").arg(lane)), QString());
            QVERIFY(allShow());
            // Up to the lane's top row, then on.
            SpectrogramItem *item = plot.lanes[lane];
            at = QPointF(at.x() + 1.1, item->mapToScene(QPointF(0.0, 0.0)).y() + 0.1);
            send(QEvent::MouseMove, at, Qt::NoButton, Qt::NoButton);
            QCOMPARE(frame(QStringLiteral("lane %1's top").arg(lane)), QString());
            QVERIFY(allShow());
        }
    }
    send(QEvent::MouseMove, outside, Qt::NoButton, Qt::NoButton);
    QCOMPARE(frame(QStringLiteral("off")), QString());
    QObject::disconnect(recording);
}

// Through a pan the time at the pointer is the time it grabbed: the view
// is placed on whole columns, and read from them, the lowest lane's time
// rolled across a digit and back mid-drag (1:10.0, 1:09.9, 1:10.0).
void SpectrogramFollowSmokeTest::crosshairTimeHoldsThroughAPan() {
    SurfaceInAWindow plot;
    const QString error = plot.load(2, 1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    // Zoomed: a column is 2.5 px, and 21 ms, so the time shows to tenths.
    for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
        QMutexLocker lock(&lane->m_stateMutex);
        lane->m_renderZoomLevel = 2.5;
        lane->m_crosshairDirty = true;
    }
    QQuickWindow *window = plot.window;
    SpectrogramItem *top = plot.lanes.first();
    SpectrogramItem *lowest = plot.lanes.last();
    const int y = static_cast<int>(top->mapToScene(QPointF(0.0, top->height() / 2)).y());
    const auto timeShown = [lowest]() {
        QMutexLocker lock(&lowest->m_stateMutex);
        for (const SpectrogramOverlayImage &image : std::as_const(lowest->m_crosshair.images)) {
            if (image.kind == SpectrogramOverlayImage::ReadoutPlate && image.text.contains(u':')) {
                return image.text;
            }
        }
        return QString();
    };
    QTest::mouseMove(window, QPoint(400, y));
    QTRY_COMPARE(crosshairNotAt(plot, 400), QString());

    QTest::mousePress(window, Qt::MiddleButton, Qt::NoModifier, QPoint(400, y));
    QTest::mouseMove(window, QPoint(390, y));
    QTRY_COMPARE(crosshairNotAt(plot, 390), QString());
    const QString grabbed = timeShown();
    QVERIFY2(grabbed.size() == 6, qPrintable(grabbed));
    // A pixel at a time, a column every 2.5 of them.
    for (int x = 389; x >= 360; --x) {
        QTest::mouseMove(window, QPoint(x, y));
        QTRY_COMPARE(crosshairNotAt(plot, x), QString());
        QCOMPARE(timeShown(), grabbed);
    }
    QVERIFY(plot.surface->property("detached").toBool());
    QTest::mouseRelease(window, Qt::MiddleButton, Qt::NoModifier, QPoint(360, y));
}

// The pan holds the time the crosshair showed as it was pressed. A view
// that follows the playhead is drawn a fraction of a column off its whole
// columns, and the pan started from them: the time slipped a pixel as the
// drag started (1:00.85, then 1:00.84 throughout).
void SpectrogramFollowSmokeTest::panStartsFromTheTimeTheCrosshairShowed() {
    SurfaceInAWindow plot;
    const QString error = plot.load(2, 1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
        QMutexLocker lock(&lane->m_stateMutex);
        lane->m_renderZoomLevel = 2.5;
        lane->m_crosshairDirty = true;
    }
    QQuickWindow *window = plot.window;
    SpectrogramItem *top = plot.lanes.first();
    SpectrogramItem *lowest = plot.lanes.last();
    const int y = static_cast<int>(top->mapToScene(QPointF(0.0, top->height() / 2)).y());
    const auto timeShown = [lowest]() {
        QMutexLocker lock(&lowest->m_stateMutex);
        for (const SpectrogramOverlayImage &image : std::as_const(lowest->m_crosshair.images)) {
            if (image.kind == SpectrogramOverlayImage::ReadoutPlate && image.text.contains(u':')) {
                return image.text;
            }
        }
        return QString();
    };
    QTest::mouseMove(window, QPoint(400, y));
    QTRY_COMPARE(crosshairNotAt(plot, 400), QString());
    const QString pressed = timeShown();
    QVERIFY2(pressed.size() == 6, qPrintable(pressed));
    {
        // The view as drawn is off its whole columns, as in the app.
        QMutexLocker lock(&top->m_stateMutex);
        QVERIFY(top->m_crosshairCachedDrawX != 0.0);
    }

    QTest::mousePress(window, Qt::MiddleButton, Qt::NoModifier, QPoint(400, y));
    for (const int x : {390, 380, 365}) {
        QTest::mouseMove(window, QPoint(x, y));
        QTRY_COMPARE(crosshairNotAt(plot, x), QString());
        QCOMPARE(timeShown(), pressed);
    }
    QTest::mouseRelease(window, Qt::MiddleButton, Qt::NoModifier, QPoint(365, y));
}

// The pan holds the time the crosshair showed at a press between device
// pixels, as a compositor places the pointer: the crosshair reads the time
// at the device pixel it is drawn on, and the pan took the pointer's own x,
// up to a pixel on, so the last digit moved as the drag started (1:09.95,
// then 1:09.96 throughout).
void SpectrogramFollowSmokeTest::panHoldsTheTimeShownAtASubpixelPress() {
    SurfaceInAWindow plot;
    const QString error = plot.load(2, 1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    // Zoomed: a column is 2.5 px, and 21 ms, so the time shows to tenths.
    for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
        QMutexLocker lock(&lane->m_stateMutex);
        lane->m_renderZoomLevel = 2.5;
        lane->m_crosshairDirty = true;
    }
    QQuickWindow *window = plot.window;
    SpectrogramItem *top = plot.lanes.first();
    SpectrogramItem *lowest = plot.lanes.last();
    const double y = std::floor(top->mapToScene(QPointF(0.0, top->height() / 2)).y()) + 0.5;
    const auto timeShown = [lowest]() {
        QMutexLocker lock(&lowest->m_stateMutex);
        for (const SpectrogramOverlayImage &image : std::as_const(lowest->m_crosshair.images)) {
            if (image.kind == SpectrogramOverlayImage::ReadoutPlate && image.text.contains(u':')) {
                return image.text;
            }
        }
        return QString();
    };
    const auto lineAt = [&plot](double x) {
        const int column = static_cast<int>(
            std::floor(x * plot.window->effectiveDevicePixelRatio() + 1e-9));
        for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
            QMutexLocker lock(&lane->m_stateMutex);
            if (lane->m_crosshairVerticalLineRect.x() != column) return false;
        }
        return true;
    };
    // The pointer between pixels, as KWin places it (in 1/256 px).
    const auto send = [window, y](QEvent::Type type, double x, Qt::MouseButton button,
                                  Qt::MouseButtons buttons) {
        const QPointF at(x, y);
        QMouseEvent event(type, at, at, window->mapToGlobal(at), button, buttons, Qt::NoModifier,
                          QPointingDevice::primaryPointingDevice());
        QCoreApplication::sendEvent(window, &event);
    };
    // The pixels on each side of a step in the time shown, so that a press
    // just short of the second pixel shows the first's time.
    int stepAt = -1;
    QString before;
    for (int x = 330; x <= 420 && stepAt < 0; ++x) {
        send(QEvent::MouseMove, x, Qt::NoButton, Qt::NoButton);
        QTRY_VERIFY(lineAt(x));
        QTRY_VERIFY(!timeShown().isEmpty());
        const QString shown = timeShown();
        if (!before.isEmpty() && shown != before) stepAt = x;
        before = shown;
    }
    QVERIFY2(stepAt > 0, "no step in the time shown");
    const double pressX = stepAt - 1.0 / 256.0;
    send(QEvent::MouseMove, pressX, Qt::NoButton, Qt::NoButton);
    QTRY_VERIFY(lineAt(pressX));
    QTRY_COMPARE(timeShown().size(), 6);
    const QString pressed = timeShown();

    send(QEvent::MouseButtonPress, pressX, Qt::MiddleButton, Qt::MiddleButton);
    // Steps of a pixel and a fraction, the time held at each.
    for (double x = pressX - 12.3; x > pressX - 60.0; x -= 1.7) {
        send(QEvent::MouseMove, x, Qt::NoButton, Qt::MiddleButton);
        QTRY_VERIFY(lineAt(x));
        QTRY_VERIFY(plot.surface->property("detached").toBool());
        QCOMPARE(timeShown(), pressed);
    }
    send(QEvent::MouseButtonRelease, pressX - 60.0, Qt::MiddleButton, Qt::NoButton);
}

void SpectrogramFollowSmokeTest::panHoldsTheGrabbedColumnAtFractionalPositions_data() {
    QTest::addColumn<double>("zoom");
    QTest::addColumn<double>("scale");
    QTest::addRow("default zoom") << 1.0 << 1.0;
    QTest::addRow("zoomed in") << 2.5 << 1.0;
    QTest::addRow("zoomed out") << 0.4 << 1.0;
    QTest::addRow("default zoom at a scale of 1.25") << 1.0 << 1.25;
    QTest::addRow("zoomed in at a scale of 1.25") << 2.5 << 1.25;
}

// Through a pan at the pointer's fractions of a device pixel, as fractional
// display scaling places it, the column grabbed stays under the crosshair's device
// pixel, and the time shown at the pointer is the time grabbed. The view
// was anchored on the pointer's own x, rounded to whole columns otherwise
// than the crosshair's pixel: the column under the line wobbled a column
// off the one grabbed, 21 ms at the default zoom (#733).
void SpectrogramFollowSmokeTest::panHoldsTheGrabbedColumnAtFractionalPositions() {
    QFETCH(double, zoom);
    QFETCH(double, scale);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    double canvasZoom = 0.0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.applyCanvasScaleLocked(scale);
        item.m_renderZoomLevel = zoom;
        canvasZoom = item.canvasZoomLocked();
    }
    const double columnsPerPixel = 1.0 / canvasZoom;
    frame(item);
    const qint64 pressedLeft = viewOf(item).left;
    const double pressX = 200.4;
    sendMouse(item, QEvent::MouseButtonPress, pressX, Qt::MiddleButton, Qt::MiddleButton);
    double grabbed = std::numeric_limits<double>::quiet_NaN();
    const auto holds = [&](double x) {
        sendMouse(item, QEvent::MouseMove, x, Qt::NoButton, Qt::MiddleButton);
        frame(item);
        const double shown = item.viewFollow()->snapshot().panPointerSeconds;
        if (!std::isfinite(shown)) {
            return QStringLiteral("no time shown at %1").arg(x);
        }
        if (!std::isfinite(grabbed)) {
            grabbed = shown;
        }
        if (std::abs(shown - grabbed) > 1e-9) {
            return QStringLiteral("%1 s shown at %2, %3 s grabbed").arg(shown).arg(x).arg(grabbed);
        }
        // A view the user moved is drawn on whole device pixels of its
        // canvas, whose pixels start where those of one from the track's
        // first column would (#863); the line is on the pixel under the
        // pointer.
        const SpectrogramItem::CenteredView view = viewOf(item);
        const double gridZoom = std::abs(canvasZoom - 1.0) <= 0.001 ? 1.0 : canvasZoom;
        const double first = static_cast<double>(view.left) * gridZoom;
        const double canvasX = view.drawX - (first - std::floor(first + 1e-9));
        if (view.drawX > 0.0 || view.drawX <= -canvasZoom
            || std::abs(canvasX - std::round(canvasX)) > 1e-6) {
            return QStringLiteral("column %1 drawn at %2 px, its canvas at %3 px")
                .arg(view.left).arg(view.drawX).arg(canvasX);
        }
        int line = 0;
        {
            QMutexLocker lock(&item.m_stateMutex);
            line = item.crosshairDeviceColumnLocked(x, item.canvasWidthLocked());
        }
        // The column the line's pixel starts in, and zoomed out, the others
        // that it shows too, of which the crosshair reads the one grabbed.
        const double from = (line - view.drawX) * columnsPerPixel;
        const qint64 under = view.left + static_cast<qint64>(std::floor(from + 1e-9));
        const qint64 last = columnsPerPixel > 1.0
            ? view.left + static_cast<qint64>(std::ceil(from + columnsPerPixel - 1.0 - 1e-9))
            : under;
        const qint64 held = static_cast<qint64>(std::floor(grabbed * kColumnsPerSecond + 1e-6));
        if (held < under || held > last) {
            return QStringLiteral("columns %1 to %2 under the line at %3, %4 grabbed")
                .arg(under).arg(last).arg(x).arg(held);
        }
        return QString();
    };
    // Back and on, in steps of a fraction of a pixel.
    for (double x = pressX - 11.3; x > pressX - 150.0; x -= 0.37) {
        QCOMPARE(holds(x), QString());
    }
    QVERIFY(viewOf(item).left > pressedLeft);
    for (double x = pressX - 150.0; x < pressX + 150.0; x += 0.29) {
        QCOMPARE(holds(x), QString());
    }
    QVERIFY(viewOf(item).left < pressedLeft);
    QVERIFY(item.detached());
    sendMouse(item, QEvent::MouseButtonRelease, pressX + 150.0, Qt::MiddleButton, Qt::NoButton);
}

void SpectrogramFollowSmokeTest::panDrawsEachColumnWhereARasterizationOfTheViewDoes_data() {
    QTest::addColumn<double>("zoom");
    QTest::addColumn<double>("scale");
    // Two device pixels to a column, as a whole number always drew right.
    QTest::addRow("1.6x at a scale of 1.25") << 1.6 << 1.25;
    QTest::addRow("1.3x") << 1.3 << 1.0;
    // A pixel to a column, whose canvas moves on by whole columns.
    QTest::addRow("1x") << 1.0 << 1.0;
    QTest::addRow("2.5x at a scale of 1.25") << 2.5 << 1.25;
    QTest::addRow("1x at a scale of 1.25") << 1.0 << 1.25;
    QTest::addRow("1x at a scale of 1.5") << 1.0 << 1.5;
    QTest::addRow("1.7x at a scale of 1.5") << 1.7 << 1.5;
    QTest::addRow("0.7x at a scale of 1.25") << 0.7 << 1.25;
    // Pixels that start a hair from a column's start, reckoned from one
    // view's first column or another's.
    QTest::addRow("0.8x") << 0.8 << 1.0;
    QTest::addRow("0.4x") << 0.4 << 1.0;
    // Pixels halfway between two columns, which a hair either way blended
    // otherwise.
    QTest::addRow("1.28x at a scale of 1.25") << 1.28 << 1.25;
}

// Through a pan at a zoom of part of a device pixel to a column, the canvas
// that moves with it shows on every device pixel what a rasterization of
// the view shows there, on whole device pixels, and its columns move by
// whole device pixels, unchanged, to the view's right edge. A canvas moved
// by part of a pixel was
// drawn that part of a pixel off its device pixels, and a rasterization
// drew from the view's first column: nearly every device pixel showed
// another column, or another blend of two, than either did (#863).
void SpectrogramFollowSmokeTest::panDrawsEachColumnWhereARasterizationOfTheViewDoes() {
    QFETCH(double, zoom);
    QFETCH(double, scale);
    QQuickWindow window;
    if (window.rendererInterface()->graphicsApi() == QSGRendererInterface::Null) {
        QSKIP("The null renderer draws no pixels");
    }
    if (scale != 1.0) {
        if (!showOnScreen(window, scale)) {
            QSKIP("Needs the offscreen platform's HiDPI test screen at that scale");
        }
    } else {
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window, 5000));
    }
    window.resize(420, 160);
    TestTime time;
    // The item that pans, and one rasterized anew for each of its views.
    SpectrogramItem &panned = *new SpectrogramItem(window.contentItem());
    SpectrogramItem &fresh = *new SpectrogramItem(window.contentItem());
    // Every column unlike the next.
    QByteArray data(kBins * kColumns, '\0');
    for (int column = 0; column < kColumns; ++column) {
        for (int bin = 0; bin < kBins; ++bin) {
            data[column * kBins + bin] = static_cast<char>(1 + (column * 37 + bin * 11) % 250);
        }
    }
    for (SpectrogramItem *item : {&panned, &fresh}) {
        time.drive(*item);
        item->setWidth(kWidth);
        item->setHeight(100.0);
        item->setDisplayMode(1);
        item->setZoomEnabled(true);
        item->feedPrecomputedChunk(data, kBins, 0, kColumns, 0, kColumns, kRate, kHop, true, true,
            1, true, 1, 0, 2'048, quint64(120) * kRate, kColumns);
        setTestPosition(*item, 60.0, 1);
        QMutexLocker lock(&item->m_stateMutex);
        item->m_renderZoomLevel = zoom;
    }
    QSGNode *pannedNode = paintSettled(panned, nullptr);
    QSGNode *freshNode = paintSettled(fresh, nullptr);
    const auto guard = qScopeGuard([&]() {
        delete pannedNode;
        delete freshNode;
    });
    int devicePixels = 0;
    double canvasZoom = 0.0;
    {
        QMutexLocker lock(&panned.m_stateMutex);
        QCOMPARE(panned.m_canvasScale, scale);
        devicePixels = panned.canvasWidthLocked();
        canvasZoom = panned.canvasZoomLocked();
    }
    // What each device pixel shows of the canvas, at its middle as the
    // window samples it; empty if a span of it is not on whole pixels.
    const auto shown = [devicePixels, scale](SpectrogramItem &item, QSGNode *node) {
        QHash<QSGTexture *, int> bandX;
        for (const auto &[x, texture] : SpectrogramItem::canvasTextures(node)) {
            bandX.insert(texture, x);
        }
        // The canvas's spans, and the newest column's past its end.
        QVector<const QSGSimpleTextureNode *> spans;
        QSGNode *tiles = node->childAtIndex(1);
        for (int i = 0; i < tiles->childCount(); ++i) {
            spans.push_back(static_cast<const QSGSimpleTextureNode *>(tiles->childAtIndex(i)));
        }
        spans.push_back(static_cast<const QSGSimpleTextureNode *>(node->childAtIndex(2)));
        for (const QSGSimpleTextureNode *span : std::as_const(spans)) {
            const double left = span->rect().left() * scale;
            if (!span->rect().isEmpty() && std::abs(left - std::round(left)) > 1e-6) {
                return QVector<QRgb>();
            }
        }
        QMutexLocker lock(&item.m_stateMutex);
        QVector<QRgb> colors(devicePixels, 0);
        for (int px = 0; px < devicePixels; ++px) {
            const double at = (px + 0.5) / scale;
            for (int i = 0; i < spans.size() && colors[px] == 0; ++i) {
                const QSGSimpleTextureNode *span = spans[i];
                const QRectF rect = span->rect();
                if (!bandX.contains(span->texture()) || rect.isEmpty()
                    || at < rect.left() || at >= rect.right()) {
                    continue;
                }
                const QRectF source = span->sourceRect();
                const int sx = bandX.value(span->texture()) + static_cast<int>(std::floor(
                    source.left() + (at - rect.left()) * source.width() / rect.width()));
                if (sx >= 0 && sx < item.m_canvas.width()) {
                    colors[px] = item.m_canvas.pixel(sx, item.m_canvas.height() / 2);
                }
            }
        }
        return colors;
    };
    // The pixel of the view's first device pixel, of the canvases' grid
    // from the track's first column.
    const auto firstPixel = [&panned, canvasZoom]() {
        const SpectrogramItem::CenteredView view = viewOf(panned);
        return std::llround(static_cast<double>(view.left) * canvasZoom - view.drawX);
    };
    QVector<QRgb> before;
    qint64 beforePixel = 0;
    sendMouse(panned, QEvent::MouseButtonPress, 200.0, Qt::MiddleButton, Qt::MiddleButton);
    const auto step = [&](double x) {
        sendMouse(panned, QEvent::MouseMove, x, Qt::NoButton, Qt::MiddleButton);
        frame(panned);
        pannedNode = panned.updatePaintNode(pannedNode, nullptr);
        if (spectrogramRasterPending(panned)) {
            return QStringLiteral("at %1 the canvas did not move with the view").arg(x);
        }
        const SpectrogramViewFollow::Snapshot snapshot = panned.viewFollow()->snapshot();
        fresh.viewFollow()->detach(snapshot.anchorSeconds, snapshot.anchorFraction,
            snapshot.panPointerSeconds);
        fresh.followChanged();
        frame(fresh);
        {
            QMutexLocker lock(&fresh.m_stateMutex);
            fresh.m_precomputedCanvasDirty = true;
        }
        freshNode = paintSettled(fresh, freshNode);
        if (viewOf(fresh).left != viewOf(panned).left
            || viewOf(fresh).drawX != viewOf(panned).drawX) {
            return QStringLiteral("at %1 the views differ").arg(x);
        }
        const QVector<QRgb> moved = shown(panned, pannedNode);
        const QVector<QRgb> rasterized = shown(fresh, freshNode);
        if (moved.isEmpty() || rasterized.isEmpty()) {
            return QStringLiteral("at %1 a canvas is between device pixels").arg(x);
        }
        for (int px = 0; px < devicePixels; ++px) {
            if (moved[px] != rasterized[px]) {
                return QStringLiteral("at %1 device pixel %2 shows %3, a rasterization %4")
                    .arg(x).arg(px).arg(moved[px], 0, 16).arg(rasterized[px], 0, 16);
            }
        }
        // Every column moved by the same whole device pixels.
        const qint64 pixel = firstPixel();
        const auto by = static_cast<int>(pixel - beforePixel);
        for (int px = 0; px < devicePixels && !before.isEmpty(); ++px) {
            const int was = px + by;
            if (was >= 0 && was < devicePixels && moved[px] != before[was]) {
                return QStringLiteral("at %1 device pixel %2 shows %3, %4 before it moved by %5")
                    .arg(x).arg(px).arg(moved[px], 0, 16).arg(before[was], 0, 16).arg(by);
            }
        }
        before = moved;
        beforePixel = pixel;
        return QString();
    };
    // Back and on, by fractions of a pixel.
    for (double x = 190.0; x > 60.0; x -= 3.3) {
        QCOMPARE(step(x), QString());
    }
    for (double x = 60.0; x < 340.0; x += 2.7) {
        QCOMPARE(step(x), QString());
    }
    QVERIFY(panned.detached());
    sendMouse(panned, QEvent::MouseButtonRelease, 340.0, Qt::MiddleButton, Qt::NoButton);
}

void SpectrogramFollowSmokeTest::panReadsTheLevelOfTheColumnGrabbed_data() {
    QTest::addColumn<double>("zoom");
    QTest::addColumn<double>("scale");
    QTest::addRow("zoomed out") << 0.4 << 1.0;
    QTest::addRow("zoomed out at a scale of 1.25") << 0.4 << 1.25;
    QTest::addRow("zoomed in at a scale of 1.25") << 2.5 << 1.25;
}

// Through a pan, the crosshair reads the level of the column grabbed, which
// the pixel under it shows. Zoomed out, a pixel shows several columns, and
// on the pixels a pan moves the canvas by, the column grabbed is not
// always the first of them, which the crosshair read otherwise (#863).
void SpectrogramFollowSmokeTest::panReadsTheLevelOfTheColumnGrabbed() {
    QFETCH(double, zoom);
    QFETCH(double, scale);
    SpectrogramItem item;
    TestTime time;
    time.drive(item);
    item.setWidth(kWidth);
    item.setHeight(100.0);
    item.setDisplayMode(1);
    item.setZoomEnabled(true);
    item.setCrosshairEnabled(true);
    // -75, -32 and -3 dB in turn: 1..255 span -150..0 dB.
    constexpr unsigned char levels[] = {128, 200, 250};
    const QString shown[] = {
        QStringLiteral("−75 dB"), QStringLiteral("−32 dB"), QStringLiteral("−3 dB")};
    QByteArray data(kBins * kColumns, '\0');
    for (int column = 0; column < kColumns; ++column) {
        std::fill_n(data.data() + column * kBins, kBins,
                    static_cast<char>(levels[column % std::size(levels)]));
    }
    item.feedPrecomputedChunk(data, kBins, 0, kColumns, 0, kColumns, kRate, kHop, true, true, 1,
        true, 1, 0, 2'048, quint64(120) * kRate, kColumns);
    setTestPosition(item, 60.0, 1);
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.applyCanvasScaleLocked(scale);
        item.m_renderZoomLevel = zoom;
        item.m_binsPerColumn = kBins;
    }
    frame(item);
    const double pressX = 200.4;
    sendMouse(item, QEvent::MouseButtonPress, pressX, Qt::MiddleButton, Qt::MiddleButton);
    double grabbed = std::numeric_limits<double>::quiet_NaN();
    const auto reads = [&](double x) {
        sendMouse(item, QEvent::MouseMove, x, Qt::NoButton, Qt::MiddleButton);
        frame(item);
        const double pointerSeconds = item.viewFollow()->snapshot().panPointerSeconds;
        if (!std::isfinite(grabbed)) {
            grabbed = pointerSeconds;
        }
        const SpectrogramItem::CenteredView view = viewOf(item);
        QString readout;
        {
            QMutexLocker lock(&item.m_stateMutex);
            item.m_hoverActive = true;
            item.m_hoverPosition = QPointF(x, 40.0);
            const int width = item.canvasWidthLocked();
            const int height = item.canvasHeightLocked();
            item.ensureMapping(height);
            item.updateCrosshairOverlayLocked(
                width, height, view.left, false, kColumnsPerSecond, view.drawX);
            for (const SpectrogramOverlayImage &image : std::as_const(item.m_crosshair.images)) {
                if (image.kind == SpectrogramOverlayImage::ReadoutPlate) {
                    readout = image.text;
                    break;
                }
            }
        }
        const auto held = static_cast<int>(std::floor(grabbed * kColumnsPerSecond + 1e-6));
        if (!readout.endsWith(shown[held % 3])) {
            return QStringLiteral("%1 at %2, column %3 grabbed").arg(readout).arg(x).arg(held);
        }
        return QString();
    };
    for (double x = pressX - 11.3; x > pressX - 150.0; x -= 0.37) {
        QCOMPARE(reads(x), QString());
    }
    for (double x = pressX - 150.0; x < pressX + 150.0; x += 0.29) {
        QCOMPARE(reads(x), QString());
    }
    QVERIFY(item.detached());
    sendMouse(item, QEvent::MouseButtonRelease, pressX + 150.0, Qt::MiddleButton, Qt::NoButton);
}

void SpectrogramFollowSmokeTest::panHeldAtAnEndOfTheTrackStaysThere_data() {
    QTest::addColumn<bool>("end");
    // The track's length estimated past its decoded end, which the view
    // ends at, before the session's end is known.
    QTest::addColumn<int>("estimatedPast");
    QTest::addRow("start") << false << 0;
    QTest::addRow("end") << true << 0;
    QTest::addRow("decoded end short of the estimate") << true << 50;
}

// A pan held at an end of the track at a fractional zoom stays there, from
// the end's whole column, as the pointer moves on past it: on the pixels of
// the canvases' grid, it moved by a column back and forth with the pointer,
// and left the track's last column out (#863).
void SpectrogramFollowSmokeTest::panHeldAtAnEndOfTheTrackStaysThere() {
    QFETCH(bool, end);
    QFETCH(int, estimatedPast);
    SpectrogramItem item;
    TestTime time;
    prepare(item, time, 60.0);
    if (estimatedPast > 0) {
        item.feedPrecomputedChunk(QByteArray(kBins * kColumns, '\x50'), kBins, 0, kColumns, 0,
            kColumns + estimatedPast, kRate, kHop, true, true, 1, true, 2, 0, 2'048,
            quint64(120) * kRate);
        setTestPosition(item, 60.0, 1);
        QMutexLocker lock(&item.m_stateMutex);
        QCOMPARE(item.centeredColumnsLocked().end, kColumns + estimatedPast);
    }
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.applyCanvasScaleLocked(1.25);
        item.m_renderZoomLevel = 2.5;
    }
    frame(item);
    const SpectrogramItem::CenteredView first = viewOf(item);
    const qint64 window = first.right - first.left + 1;
    // Further than the track either way.
    const double far = end ? -20'000.0 : 20'000.0;
    sendMouse(item, QEvent::MouseButtonPress, 200.0, Qt::MiddleButton, Qt::MiddleButton);
    sendMouse(item, QEvent::MouseMove, 200.0 + far, Qt::NoButton, Qt::MiddleButton);
    for (double x = 200.0 + far; std::abs(x - 200.0 - far) < 20.0; x += end ? -0.37 : 0.37) {
        sendMouse(item, QEvent::MouseMove, x, Qt::NoButton, Qt::MiddleButton);
        frame(item);
        const SpectrogramItem::CenteredView view = viewOf(item);
        QCOMPARE(view.left, end ? kColumns - window : 0);
        QCOMPARE(view.right, end ? kColumns - 1 : window - 1);
        QCOMPARE(view.drawX, 0.0);
        QCOMPARE(view.canvasOffset, 0.0);
    }
    QVERIFY(item.detached());
    sendMouse(item, QEvent::MouseButtonRelease, 200.0 + far, Qt::MiddleButton, Qt::NoButton);
    if (end) {
        // Anchored within a column past where the view ends: held there,
        // and not a pixel left of it, at the decoded end too.
        item.viewFollow()->detach(
            (static_cast<double>(kColumns - window) + 0.4 + 0.5 * static_cast<double>(window))
                / kColumnsPerSecond,
            0.5);
        frame(item);
        const SpectrogramItem::CenteredView view = viewOf(item);
        QCOMPARE(view.left, kColumns - window);
        QCOMPARE(view.drawX, 0.0);
    }
}

// A closed hand from the pan's drag distance to its release, over any lane,
// as the album art viewer's pan has; none in rolling mode, which does not
// pan. The viewer's hidden pointer stays hidden, and autoscroll's cursor
// stays its own.
void SpectrogramFollowSmokeTest::panShowsAClosedHand() {
    SurfaceInAWindow plot;
    const QString error = plot.load(2, 1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QQuickWindow *window = plot.window;
    const auto moveTo = [window](QPoint at) { QTest::mouseMove(window, at); };
    const QPoint start(400, 60);
    moveTo(start);
    QTRY_COMPARE(window->cursor().shape(), Qt::ArrowCursor);

    QTest::mousePress(window, Qt::MiddleButton, Qt::NoModifier, start);
    moveTo(QPoint(397, 60));
    QCOMPARE(window->cursor().shape(), Qt::ArrowCursor);
    moveTo(QPoint(340, 60));
    QCOMPARE(window->cursor().shape(), Qt::ClosedHandCursor);
    moveTo(QPoint(300, 180));
    QCOMPARE(window->cursor().shape(), Qt::ClosedHandCursor);
    // A track change leaves the pan held.
    for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
        setTestPosition(*lane, 0.5, 2);
    }
    QCOMPARE(window->cursor().shape(), Qt::ClosedHandCursor);
    QVERIFY(QGuiApplication::overrideCursor() == nullptr);

    // Hidden with the viewer's controls, it stays so.
    plot.surface->setProperty("interactiveOverlaysVisible", false);
    // Qt takes a handler's cursor with the pointer's next event.
    moveTo(QPoint(290, 180));
    QCOMPARE(window->cursor().shape(), Qt::BlankCursor);
    plot.surface->setProperty("interactiveOverlaysVisible", true);
    moveTo(QPoint(289, 180));
    QCOMPARE(window->cursor().shape(), Qt::ClosedHandCursor);
    QTest::mouseRelease(window, Qt::MiddleButton, Qt::NoModifier, QPoint(290, 180));
    // At once, with the pointer still.
    QCOMPARE(window->cursor().shape(), Qt::ArrowCursor);

    // A switch to rolling ends the pan with the button held, and a rolling
    // view has none to show.
    for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
        feedTrack(*lane, 2, 2);
        setTestPosition(*lane, 60.0, 2);
    }
    moveTo(start);
    QTest::mousePress(window, Qt::MiddleButton, Qt::NoModifier, start);
    moveTo(QPoint(340, 60));
    QCOMPARE(window->cursor().shape(), Qt::ClosedHandCursor);
    QObject *bridge = window->findChild<QObject *>(QStringLiteral("surfaceBridge"));
    QVERIFY(bridge != nullptr);
    bridge->setProperty("spectrogramDisplayMode", 0);
    moveTo(QPoint(338, 60));
    QCOMPARE(window->cursor().shape(), Qt::ArrowCursor);
    QTest::mouseRelease(window, Qt::MiddleButton, Qt::NoModifier, QPoint(340, 60));
    QTest::mousePress(window, Qt::MiddleButton, Qt::NoModifier, QPoint(340, 60));
    moveTo(QPoint(280, 60));
    QCOMPARE(window->cursor().shape(), Qt::ArrowCursor);
    QTest::mouseRelease(window, Qt::MiddleButton, Qt::NoModifier, QPoint(280, 60));
}

void SpectrogramFollowSmokeTest::panFadesTheCrosshairsValue_data() {
    QTest::addColumn<bool>("animated");
    QTest::newRow("animated") << true;
    QTest::newRow("animations off") << false;
}

// While a middle-drag pans the view, on any lane, every lane's crosshair
// fades its horizontal line and the frequency and level at it, which churn
// under the still pointer, over shortDuration, OutCubic, as the crosshair
// does, and brings them back at the release; at once with animations off.
// The vertical line and the time stay, and the value stays laid out under
// its fade. A press held short of the drag distance, and a rolling view's
// drag, which pans nothing, keep it (#766).
void SpectrogramFollowSmokeTest::panFadesTheCrosshairsValue() {
    QFETCH(bool, animated);
    SurfaceInAWindow plot;
    const QString error = plot.load(2, 1);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QQuickWindow *window = plot.window;
    // Animations off as Plasma turns them off: Kirigami's shortDuration,
    // which QML cannot write, at 0. Read where the surface imports it.
    auto *units = qobject_cast<Kirigami::Platform::Units *>(
        evaluateOn(plot.lanes.first(), QStringLiteral("Kirigami.Units")).value<QObject *>());
    QVERIFY(units != nullptr);
    const int shortDuration = units->shortDuration();
    QVERIFY(shortDuration > 0);
    const auto restoreUnits = qScopeGuard([units, shortDuration]() {
        units->setShortDuration(shortDuration);
    });
    if (!animated) {
        units->setShortDuration(0);
    }
    SteppedAnimationDriver animations;
    // Every lane's value at `opacity`, its crosshair whole, and the
    // hovered lane's value laid out; empty where so, else what is not.
    const auto valueNotAt = [&plot](double opacity) -> QString {
        for (int index = 0; index < plot.lanes.size(); ++index) {
            SpectrogramItem &lane = *plot.lanes[index];
            if (lane.crosshairValueOpacity() != opacity || lane.crosshairOpacity() != 1.0) {
                return QStringLiteral("lane %1's value at %2 of %3")
                    .arg(index).arg(lane.crosshairValueOpacity()).arg(lane.crosshairOpacity());
            }
            QMutexLocker lock(&lane.m_stateMutex);
            if (!lane.pointerOnLocked()) continue;
            qsizetype values = 0;
            for (const SpectrogramOverlayImage &image : std::as_const(lane.m_crosshair.images)) {
                values += image.part == SpectrogramOverlayImage::CrosshairValue ? 1 : 0;
            }
            if (values != 2) {
                return QStringLiteral("lane %1 lays %2 of its value out").arg(index).arg(values);
            }
        }
        return QString();
    };
    // Through a fade of shortDuration: on its way part way through, front
    // loaded as OutCubic is, and at its end by the end of it. With
    // animations off, at once.
    const auto fadesTo = [&](double target) {
        if (animated) {
            (void)animations.step(shortDuration / 2);
            for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
                const double midway = lane->crosshairValueOpacity();
                QVERIFY2(std::abs(midway - target) > 0.0 && std::abs(midway - target) < 0.5,
                         qPrintable(QStringLiteral("%1 midway to %2").arg(midway).arg(target)));
            }
            (void)animations.step(shortDuration);
        }
        QCOMPARE(valueNotAt(target), QString());
    };
    const QPoint start(400, 60);
    QTest::mouseMove(window, start);
    QTRY_COMPARE(crosshairNotAt(plot, 400), QString());
    QCOMPARE(valueNotAt(1.0), QString());

    QTest::mousePress(window, Qt::MiddleButton, Qt::NoModifier, start);
    QTest::mouseMove(window, QPoint(397, 60));
    QVERIFY(!plot.surface->property("panning").toBool());
    (void)animations.step(2 * shortDuration);
    QCOMPARE(valueNotAt(1.0), QString());
    QTest::mouseMove(window, QPoint(340, 60));
    QVERIFY(plot.surface->property("panning").toBool());
    fadesTo(0.0);
    // Over the other lane, the drag pans on, the value out on both, and the
    // line and time stay at the pointer.
    QTest::mouseMove(window, QPoint(300, 180));
    (void)animations.step(2 * shortDuration);
    QCOMPARE(valueNotAt(0.0), QString());
    QTRY_COMPARE(crosshairNotAt(plot, 300), QString());

    QTest::mouseRelease(window, Qt::MiddleButton, Qt::NoModifier, QPoint(300, 180));
    QVERIFY(!plot.surface->property("panning").toBool());
    fadesTo(1.0);

    // A rolling view's drag pans nothing.
    QObject *bridge = window->findChild<QObject *>(QStringLiteral("surfaceBridge"));
    QVERIFY(bridge != nullptr);
    for (SpectrogramItem *lane : std::as_const(plot.lanes)) {
        feedTrack(*lane, 2, 2);
        setTestPosition(*lane, 60.0, 2);
    }
    bridge->setProperty("spectrogramDisplayMode", 0);
    QTest::mouseMove(window, start);
    QTest::mousePress(window, Qt::MiddleButton, Qt::NoModifier, start);
    QTest::mouseMove(window, QPoint(280, 60));
    QVERIFY(!plot.surface->property("panning").toBool());
    (void)animations.step(2 * shortDuration);
    QCOMPARE(valueNotAt(1.0), QString());
    QTest::mouseRelease(window, Qt::MiddleButton, Qt::NoModifier, QPoint(280, 60));
}

std::unique_ptr<QmlSmokeTest> makeSpectrogramFollowSmokeTest(const QString &userDirectoriesParent) {
    return std::make_unique<SpectrogramFollowSmokeTest>(userDirectoriesParent);
}

#include "tst_qml_smoke_spectrogram_follow.moc"
