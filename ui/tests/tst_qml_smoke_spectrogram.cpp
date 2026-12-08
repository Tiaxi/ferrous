// SPDX-License-Identifier: GPL-3.0-or-later

#include "QmlSmokeTest.h"
#include "TestColor.h"

#include <QElapsedTimer>
#include <QtMath>
#include <QSGOpacityNode>

// The spectrogram's controls and overlays, its crosshair and readout,
// and click-to-seek.
class SpectrogramSmokeTest : public QmlSmokeTest {
    Q_OBJECT

public:
    using QmlSmokeTest::QmlSmokeTest;

private slots:
    void spectrogramWholeScreenControlsIgnoreDuplicateHoverPoints();
    void spectrogramFullscreenIdleHidesOverlaysButKeepsChannelMarkers();
    void spectrogramHoverChannelButtonsRemainClickable();
    void spectrogramSoloButtonsShowEverySoloedChannel();
    void spectrogramBackgroundsAreThePlotFloor();
    void emptyPaneIsTheModesFloor_data();
    void emptyPaneIsTheModesFloor();
    void testMutedChannelRendersGrayscale();
    void colourMapIsSoxsRampFromBlack();
    void spectrogramForceFpsOverlayDoesNotOverrideQmlBinding();
    void spectrogramFpsOverlayToggleKeepsSceneNode();
    void timeAfterTheCutIsTheFloor();
    void spectrogramOverlaysKeepClearOfTheReservedCorner();
    void crosshairReadoutKeepsItsGapFromTheCornerPlates();
    void crosshairValueClampedOffItsLineIsLinkedToIt();
    void spectrogramCrosshairAndGridPropertiesAndHoverTracking();
    void spectrogramPixelToFrequency();
    void spectrogramOverlayBenchmark();
    void spectrogramCrosshairOverlayGeneratesOnHover();
    void spectrogramLevelReadoutStopsAtTheMapsFloor();
    void spectrogramCrosshairReadsOverBrightData();
    void spectrogramCrosshairYieldsToThePlayhead();
    void spectrogramCrosshairOverlayMovesOnlyItsTimeLabel();
    void spectrogramCrosshairReadoutClampsInsideTheLane_data();
    void spectrogramCrosshairReadoutClampsInsideTheLane();
    void spectrogramCrosshairReadoutFitsShortLanes_data();
    void spectrogramCrosshairReadoutFitsShortLanes();
    void crosshairReadoutPlatesFollowThePointerSmoothly_data();
    void crosshairReadoutPlatesFollowThePointerSmoothly();
    void spectrogramCrosshairTimeKeepsClearOfTheLaneHead();
    void shortLanesHaveCompactHeadsAndAReadoutClearOfTheSwitch();
    void paneMessagesKeepOffTheLaneSeams_data();
    void paneMessagesKeepOffTheLaneSeams();
    void waveformEndsEarlyNoticeIsCentredPastTheCut_data();
    void waveformEndsEarlyNoticeIsCentredPastTheCut();
    void laneHeadIsOnePlate_data();
    void laneHeadIsOnePlate();
    void mixedLaneIsNamed();
    void laneHeadRevealsAsOneShape();
    void laneHeadPlatesThinWhileThePlayheadCrossesThem();
    void laneLabelLettersStayClearOfThePlayhead_data();
    void laneLabelLettersStayClearOfThePlayhead();
    void laneButtonsRestQuieterThanTheLabel_data();
    void laneButtonsRestQuieterThanTheLabel();
    void laneHeadsAreOneSizeInAPane_data();
    void laneHeadsAreOneSizeInAPane();
    void crosshairReadoutLeavesAPlateOutInNarrowPlots_data();
    void crosshairReadoutLeavesAPlateOutInNarrowPlots();
    void spectrogramCrosshairReadoutStaysReadableInNarrowLanes_data();
    void spectrogramCrosshairReadoutStaysReadableInNarrowLanes();
    void spectrogramCrosshairReadoutKeepsItsPlatesAsTheLevelChanges();
    void crosshairReadoutWidestWidthsFollowTheFont();
    void spectrogramOverlayImagesFollowTheApplicationFont();
    void crosshairReadoutTextIsTheSmallTextOfTheDesign();
    void crosshairReadoutAndScaleFollowTheTextScale();
    void spectrogramSurfaceFollowsTheStretchedDefaultZoom();
    void spectrogramCrosshairWidestValueCoversRoundedHertz();
    void spectrogramCrosshairReadoutReadsEachView_data();
    void spectrogramCrosshairReadoutReadsEachView();
    void spectrogramCrosshairLevelIsOfTheColumnDrawnUnderTheLine();
    void spectrogramCrosshairReadoutAcrossAGaplessBoundary();
    void spectrogramCrosshairTimeShowsOnTheLowestLane();
    void spectrogramCrosshairReadoutPlatesTakeThePlotColors();
    void spectrogramCrosshairReadoutShowsAfterEveryClick();
    void spectrogramScaleTicksAreOnTheLabelsOuterSide_data();
    void spectrogramScaleTicksAreOnTheLabelsOuterSide();
    void spectrogramScaleFollowsTheMeterInThePane();
    void spectrogramScaleTickIsDrawnOnTheLabelsOuterSide_data();
    void spectrogramScaleTickIsDrawnOnTheLabelsOuterSide();
    void spectrogramScaleReadsOverHotData();
    void spectrogramShortLanesKeepTheirFrequencyLabels();
    void spectrogramGridOverlayGeneratesWhenEnabled();
    void spectrogramAtRestDrawsItsScaleFaintly_data();
    void spectrogramAtRestDrawsItsScaleFaintly();
    void spectrogramAtRestFollowsTheScaleSetting();
    void spectrogramAtRestHasWholeRegularLines_data();
    void spectrogramAtRestHasWholeRegularLines();
    void spectrogramAtRestDrawsLabelsOnlyWithTheScale();
    void spectrogramRestGridShowsOnlyWhileTheLaneIsEmpty();
    void spectrogramOnTheRestGroundKeepsItsRestLinesAndNoPlayhead();
    void spectrogramRollingViewFillsUpToThePlayhead();
    void spectrogramTimeScaleOfAStretchedShortTrackShowsTenths();
    void spectrogramOverlayDisabledProducesNullImage();
    void spectrogramOverlayDirtiedByGeometryChange();
    void spectrogramOverlayDirtiedByLogScaleChange();
    void spectrogramOverlayStalenessDetectsBinChange();
    void spectrogramOverlayRebuildsViaUpdatePaintNodeOnStaleInput();
    void spectrogramOverlayStalenessDetectsDisplayRangeChange();
    void spectrogramClickToSeekEmitsSignalWhenCrosshairEnabled();
    void spectrogramClickToSeekUsesCurrentPositionWhenCrosshairCacheIsStale();
    void spectrogramClickToSeekIgnoresLaggingDecodedTailInCenteredMode();
    void spectrogramClickToSeekMatchesTheHeldView_data();
    void spectrogramClickToSeekMatchesTheHeldView();
    void spectrogramClickToSeekSuppressedWhenCrosshairDisabled();
    void spectrogramLeftClickDoesNotSeek();
    void spectrogramClickToSeekDisabledInRollingMode();
    void spectrogramClickToSeekMatchesCrosshairAtDevicePixels();
    void spectrogramOverlaysDrawNoPaneSizedImages();
    void spectrogramCrosshairFadesAsAWhole();
    void spectrogramCrosshairValueFadesOnItsOwn();
};

namespace {

// A plot layer alone, over a bridge of its own with a track playing.
const QByteArray kPlotLayerHarness = QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "components" as Components
import "viewers" as Viewers

Item {
    id: harness
    width: 640
    height: 431

    QtObject {
        id: testBridge
        objectName: "testBridge"
        property bool showLevelMeter: false
        property string currentTrackPath: "/fixture/track.flac"
        property string playbackState: "Playing"
        property int currentTrackChannels: 2
        property bool connected: false
        property bool waveformEndsEarly: false
        property real waveformCoverageSeconds: 0
        property real durationSeconds: 0
        property var mutedChannels: []
        property var soloedChannels: []
        property int channelButtonsVisibility: 1
        function toggleChannelMute(channel) {}
        function soloChannel(channel) {}
    }

    // A plot's view, for the layer's playheadPlot.
    QtObject {
        objectName: "testPlot"
        property int displayMode: 1
        property real visibleStartSeconds: 0
        property real visibleEndSeconds: 10
    }

    // The plot's floor and its playhead as the plot draws them, under the
    // layer, for a test that grabs them: hidden otherwise.
    Rectangle {
        objectName: "testFloor"
        anchors.fill: parent
        visible: false
        color: "#000000"
    }
    Rectangle {
        objectName: "testPlayhead"
        visible: false
        width: 1
        height: parent.height
        color: "#e7e7e7"
    }

    Viewers.PlotLayer {
        width: 640
        height: 431
        uiBridge: testBridge
        uiPalette: Components.UiPalette { windowRoot: harness }
    }
}
)QML");

// The labels of `lanes` lanes, as the channel layouts name them.
QStringList plotLaneLabels(int lanes) {
    const QStringList positions{QStringLiteral("L"), QStringLiteral("R"), QStringLiteral("C"),
                                QStringLiteral("LFE"), QStringLiteral("RL"), QStringLiteral("RR"),
                                QStringLiteral("SL"), QStringLiteral("SR")};
    return positions.mid(0, lanes);
}

// Waits for `done` with animation time passing 100 ms between looks, so
// that fades end at once, and real time for timers, which Qt runs on it
// while only they run.
template <typename Done>
bool settlesTo(SteppedAnimationDriver &animations, Done done) {
    return QTest::qWaitFor([&]() {
        (void)animations.step(100);
        return done();
    }, 5000);
}

} // namespace

void SpectrogramSmokeTest::spectrogramWholeScreenControlsIgnoreDuplicateHoverPoints() {
    QQmlApplicationEngine engine;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QString errorText;
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Window 2.15
import "components" as Components
import "viewers" as Viewers

ApplicationWindow {
    id: windowRoot
    width: 640
    height: 480
    visible: true

    Viewers.SpectrogramViewerShell {
        objectName: "spectrogramViewerShell"
        anchors.fill: parent
        windowRoot: windowRoot
        uiPalette: Components.UiPalette { windowRoot: windowRoot }
        viewerOpen: true
        useWholeScreenViewerMode: true
        titleText: "Ferrous"
        closeViewer: function() {}
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    QObject *autoHide = root->findChild<QObject *>(
        QStringLiteral("spectrogramFullscreenControlsAutoHide"));
    QObject *shell = root->findChild<QObject *>(QStringLiteral("spectrogramViewerShell"));
    QObject *fullscreenCloseButton = root->findChild<QObject *>(
        QStringLiteral("spectrogramFullscreenCloseButton"));
    QVERIFY(autoHide != nullptr);
    QVERIFY(shell != nullptr);
    QVERIFY(fullscreenCloseButton != nullptr);
    QCOMPARE(autoHide->property("hideDelay").toInt(), 5000);
    QVERIFY(autoHide->property("active").toBool());
    QVERIFY(fullscreenCloseButton->property("visible").toBool());

    auto *hideTimer = autoHide->property("hideTimer").value<QObject *>();
    QVERIFY(hideTimer != nullptr);
    // The pointer where the test reports it, below the title strip, whose
    // hover reports where the pointer is as its controls come and go.
    auto *fullscreen = qobject_cast<QQuickWindow *>(
        root->findChild<QObject *>(QStringLiteral("spectrogramFullscreenWindow")));
    QVERIFY(fullscreen != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(fullscreen));
    QTest::mouseMove(fullscreen, QPoint(100, 80));
    autoHide->setProperty("hideDelay", 40);
    const auto reportPointerPosition = [autoHide](double x, double y) {
        return QMetaObject::invokeMethod(
            autoHide,
            "pointerMoved",
            Q_ARG(QVariant, QVariant::fromValue(x)),
            Q_ARG(QVariant, QVariant::fromValue(y)));
    };
    QVERIFY(reportPointerPosition(100.0, 80.0));
    QTRY_VERIFY(!fullscreenCloseButton->property("visible").toBool());

    // Hover ownership can change when a control disappears, producing a
    // duplicate point notification without physical cursor movement. It must
    // not wake the controls or restart the timer.
    QVERIFY(reportPointerPosition(100.0, 80.0));
    QVERIFY(!fullscreenCloseButton->property("visible").toBool());
    QVERIFY(!hideTimer->property("running").toBool());

    // A move shows them, and hides them again after the delay.
    QVERIFY(reportPointerPosition(101.0, 80.0));
    QVERIFY(fullscreenCloseButton->property("visible").toBool());
    QVERIFY(hideTimer->property("running").toBool());
    QCOMPARE(hideTimer->property("interval").toInt(), 40);
    QTRY_VERIFY(!fullscreenCloseButton->property("visible").toBool());

    shell->setProperty("viewerOpen", false);
    QVERIFY(!autoHide->property("active").toBool());
    QVERIFY(autoHide->property("controlsVisible").toBool());
}

void SpectrogramSmokeTest::spectrogramFullscreenIdleHidesOverlaysButKeepsChannelMarkers() {
    qmlRegisterType<SpectrogramItem>("FerrousUi", 1, 0, "SpectrogramItem");
    qmlRegisterType<SpectrogramViewFollow>("FerrousUi", 1, 0, "SpectrogramViewFollow");

    QQmlApplicationEngine engine;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QString errorText;
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "components" as Components
import "viewers" as Viewers

Item {
    id: paletteRoot
    width: 640
    height: 320

    QtObject {
        id: bridge
        property string playbackState: "Stopped"
        property int spectrogramViewMode: 1
        property int spectrogramDisplayMode: 0
        property real dbRange: 90
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property bool showFps: false
        property int sampleRateHz: 48000
        property bool showSpectrogramCrosshair: true
        property bool showSpectrogramScale: true
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property int channelButtonsVisibility: 2
        property var mutedChannels: []
        property bool showLevelMeter: false
        // A track: before any audio the lanes at rest have no Mute and Solo.
        property string currentTrackPath: "/fixture/track.flac"
        property bool waveformEndsEarly: false
        property real waveformCoverageSeconds: 0
        property bool connected: true
        property real durationSeconds: 0
        property int currentTrackChannels: 0
        property var soloedChannels: []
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
        id: surface
        objectName: "spectrogramSurface"
        anchors.fill: parent
        plotWidth: layer.plotWidth
        uiBridge: bridge
        uiPalette: palette
    }

    // The labels and buttons are on the plot layer, as in the window.
    Viewers.PlotLayer {
        id: layer
        objectName: "plotLayer"
        anchors.fill: parent
        uiBridge: bridge
        uiPalette: palette
        controlsVisible: surface.interactiveOverlaysVisible
        laneCount: surface.laneCount
        laneLabels: surface.laneLabels
        hoveredLane: surface.hoveredLane
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    QObject *surface = root->findChild<QObject *>(QStringLiteral("spectrogramSurface"));
    QVERIFY(surface != nullptr);
    for (const int count : {1, 2, 3, 4, 5, 6, 7, 8, 10}) {
        QVariant descriptors;
        QVERIFY(QMetaObject::invokeMethod(surface, "descriptorsForChannelCount",
            Q_RETURN_ARG(QVariant, descriptors), Q_ARG(QVariant, count)));
        const QVariantList channels = descriptors.value<QJSValue>().toVariant().toList();
        QCOMPARE(channels.size(), count);
        for (int i = 0; i < count; ++i) {
            const QString expected = count == 1 ? QStringLiteral("M")
                : count == 2 ? (i == 0 ? QStringLiteral("L") : QStringLiteral("R"))
                : QString::number(i + 1);
            QCOMPARE(channels[i].toMap().value(QStringLiteral("label")).toString(), expected);
            QVERIFY(channels[i].toMap().value(QStringLiteral("showLabel")).toBool());
        }
    }
    const QVariantMap descriptor{
        {QStringLiteral("label"), QStringLiteral("L")},
        {QStringLiteral("showLabel"), true},
        {QStringLiteral("muted"), false},
        {QStringLiteral("channelIndex"), 0},
    };
    surface->setProperty("channelDescriptors", QVariantList{descriptor});

    QQuickItem *surfaceItem = qobject_cast<QQuickItem *>(surface);
    QVERIFY(surfaceItem != nullptr);
    QTRY_VERIFY(findQuickItemByObjectName(
                    surfaceItem, QStringLiteral("spectrogramPaneItem"))
                != nullptr);
    auto *spectrogramItem = qobject_cast<SpectrogramItem *>(findQuickItemByObjectName(
        surfaceItem, QStringLiteral("spectrogramPaneItem")));
    auto *layer = qobject_cast<QQuickItem *>(root->findChild<QObject *>(QStringLiteral("plotLayer")));
    QVERIFY(layer != nullptr);
    QTRY_VERIFY(findQuickItemByObjectName(layer, QStringLiteral("plotLaneButtons")) != nullptr);
    QQuickItem *channelMarker = findQuickItemByObjectName(layer, QStringLiteral("plotLaneLabel"));
    QQuickItem *muteButton = findQuickItemByObjectName(layer, QStringLiteral("plotLaneButtons"));
    QQuickItem *soloButton = findQuickItemByObjectName(layer, QStringLiteral("visualizationModeSwitch"));
    QQuickItem *pointerArea = findQuickItemByObjectName(
        surfaceItem, QStringLiteral("spectrogramSurfacePointerArea"));
    QVERIFY(spectrogramItem != nullptr);
    QVERIFY(channelMarker != nullptr);
    QVERIFY(muteButton != nullptr);
    QVERIFY(soloButton != nullptr);
    QVERIFY(pointerArea != nullptr);
    QTRY_VERIFY(channelMarker->property("visible").toBool());
    QTRY_VERIFY(muteButton->property("visible").toBool());
    QTRY_VERIFY(soloButton->property("visible").toBool());
    QTRY_VERIFY(spectrogramItem->crosshairEnabled());
    QCOMPARE(surface->property("pointerCursorShape").toInt(), static_cast<int>(Qt::ArrowCursor));
    QCOMPARE(pointerArea->property("cursorShape").toInt(), static_cast<int>(Qt::ArrowCursor));

    surface->setProperty("interactiveOverlaysVisible", false);
    QTRY_VERIFY(!muteButton->property("visible").toBool());
    QTRY_VERIFY(!soloButton->property("visible").toBool());
    QTRY_VERIFY(!spectrogramItem->crosshairEnabled());
    QVERIFY(channelMarker->property("visible").toBool());
    QCOMPARE(surface->property("pointerCursorShape").toInt(), static_cast<int>(Qt::BlankCursor));
    QCOMPARE(pointerArea->property("cursorShape").toInt(), static_cast<int>(Qt::BlankCursor));

    surface->setProperty("interactiveOverlaysVisible", true);
    QTRY_VERIFY(muteButton->property("visible").toBool());
    QTRY_VERIFY(soloButton->property("visible").toBool());
    QTRY_VERIFY(spectrogramItem->crosshairEnabled());
    QVERIFY(channelMarker->property("visible").toBool());
    QCOMPARE(surface->property("pointerCursorShape").toInt(), static_cast<int>(Qt::ArrowCursor));
    QCOMPARE(pointerArea->property("cursorShape").toInt(), static_cast<int>(Qt::ArrowCursor));
}

void SpectrogramSmokeTest::spectrogramHoverChannelButtonsRemainClickable() {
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
    width: 640
    height: 320
    visible: true

    QtObject {
        id: bridge
        objectName: "channelButtonBridge"
        property string playbackState: "Stopped"
        property int spectrogramViewMode: 1
        property int spectrogramDisplayMode: 0
        property real dbRange: 90
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property bool showFps: false
        property int sampleRateHz: 48000
        property bool showSpectrogramCrosshair: true
        property bool showSpectrogramScale: true
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property int channelButtonsVisibility: 1
        property var soloedChannels: []
        property int muteCalls: 0
        property bool showLevelMeter: false
        // A track: before any audio the lanes at rest have no Mute and Solo.
        property string currentTrackPath: "/fixture/track.flac"
        property bool waveformEndsEarly: false
        property real waveformCoverageSeconds: 0
        property bool connected: true
        property real durationSeconds: 0
        property int currentTrackChannels: 0
        property var mutedChannels: []
        property int soloCalls: 0
        signal precomputedSpectrogramChannelsReady(int channelCount, bool bufferReset)
        signal playbackChanged()
        function isChannelSilent(channelIndex) { return false }
        function setSpectrogramZoomLevel(level) {}
        function registerSpectrogramItem(item, channelIndex) {}
        function unregisterSpectrogramItem(item) {}
        function setSpectrogramWidgetWidth(width) {}
        function toggleChannelMute(channelIndex) { ++muteCalls }
        function soloChannel(channelIndex) { ++soloCalls }
    }

    Components.UiPalette { id: palette; windowRoot: paletteRoot }

    Viewers.SpectrogramSurface {
        id: surface
        objectName: "clickableSpectrogramSurface"
        anchors.fill: parent
        plotWidth: layer.plotWidth
        uiBridge: bridge
        uiPalette: palette
    }

    Viewers.PlotLayer {
        id: layer
        objectName: "plotLayer"
        anchors.fill: parent
        uiBridge: bridge
        uiPalette: palette
        laneCount: surface.laneCount
        laneLabels: surface.laneLabels
        hoveredLane: surface.hoveredLane
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));

    auto *window = qobject_cast<QQuickWindow *>(root.data());
    QVERIFY(window != nullptr);
    auto *surface = qobject_cast<QQuickItem *>(root->findChild<QObject *>(
        QStringLiteral("clickableSpectrogramSurface")));
    QObject *bridge = root->findChild<QObject *>(QStringLiteral("channelButtonBridge"));
    QVERIFY(surface != nullptr);
    QVERIFY(bridge != nullptr);
    surface->setProperty("channelDescriptors", QVariantList{QVariantMap{
        {QStringLiteral("label"), QStringLiteral("L")},
        {QStringLiteral("showLabel"), true},
        {QStringLiteral("muted"), false},
        {QStringLiteral("channelIndex"), 0},
    }});

    QQuickItem *layer = qobject_cast<QQuickItem *>(root->findChild<QObject *>(QStringLiteral("plotLayer")));
    QVERIFY(layer != nullptr);
    QQuickItem *buttons = nullptr;
    QQuickItem *muteButton = nullptr;
    QQuickItem *soloButton = nullptr;
    QTRY_VERIFY([&]() {
        buttons = findQuickItemByObjectName(layer, QStringLiteral("plotLaneButtons"));
        muteButton = findQuickItemByObjectName(layer, QStringLiteral("plotLaneMuteButton"));
        soloButton = findQuickItemByObjectName(layer, QStringLiteral("plotLaneSoloButton"));
        // The buttons are 8 px right of the lane's label.
        return buttons != nullptr && muteButton != nullptr && soloButton != nullptr
            && muteButton->mapToScene(QPointF(0, 0)).x() > 20.0;
    }());
    // Hidden, the buttons stay in the scene, for the keyboard.
    QVERIFY(buttons->isVisible());
    QCOMPARE(buttons->opacity(), 0.0);
    // Their fades in animation time, each to its end.
    SteppedAnimationDriver animations;
    const auto buttonsAt = [&](double opacity) {
        return settlesTo(animations, [&]() { return buttons->opacity() == opacity; });
    };

    // Hover the pane to reveal the controls, then move onto each control.
    // The plate's own hover keeps it shown until the click is released.
    QTest::mouseMove(window, QPoint(320, 160));
    QVERIFY(buttonsAt(1.0));
    const QPoint muteCenter = muteButton->mapToScene(QPointF(
        muteButton->width() * 0.5, muteButton->height() * 0.5)).toPoint();
    QTest::mouseMove(window, muteCenter);
    QTRY_VERIFY(muteButton->property("hovered").toBool());
    QCOMPARE(buttons->opacity(), 1.0);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, muteCenter);
    QTRY_COMPARE(bridge->property("muteCalls").toInt(), 1);

    const QPoint soloCenter = soloButton->mapToScene(QPointF(
        soloButton->width() * 0.5, soloButton->height() * 0.5)).toPoint();
    QTest::mouseMove(window, soloCenter);
    QTRY_VERIFY(soloButton->property("hovered").toBool());
    QCOMPARE(buttons->opacity(), 1.0);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, soloCenter);
    QTRY_COMPARE(bridge->property("soloCalls").toInt(), 1);

    // Off the pane they hide again; keyboard focus on either shows them,
    // and they stay while it is inside.
    QTest::mouseMove(window, QPoint(320, 310));
    QTest::mouseMove(window, QPoint(-10, -10));
    QVERIFY(buttonsAt(0.0));
    muteButton->forceActiveFocus(Qt::TabFocusReason);
    QVERIFY(buttonsAt(1.0));
    QTest::keyClick(window, Qt::Key_Tab);
    QTRY_VERIFY(soloButton->hasActiveFocus());
    QCOMPARE(buttons->opacity(), 1.0);
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_COMPARE(bridge->property("soloCalls").toInt(), 2);
    soloButton->setFocus(false);
    layer->forceActiveFocus();
    QVERIFY(buttonsAt(0.0));

    // A muted or soloed lane keeps its buttons shown with the pointer away,
    // compact too, so the checked one stays in sight to undo it (they
    // faded out as the pointer left).
    QQuickItem *head = buttons->parentItem();
    QVERIFY(head != nullptr && head->property("buttonsRevealed").isValid());
    for (const bool compact : {false, true}) {
        head->setProperty("compact", compact);
        bridge->setProperty("mutedChannels", QVariantList{true});
        QVERIFY(buttonsAt(1.0));
        QVERIFY(muteButton->property("checked").toBool());
        (void)animations.step(250);
        QCOMPARE(buttons->opacity(), 1.0);
        bridge->setProperty("mutedChannels", QVariantList{});
        QVERIFY(buttonsAt(0.0));
        bridge->setProperty("soloedChannels", QVariantList{true});
        QVERIFY(buttonsAt(1.0));
        QVERIFY(soloButton->property("checked").toBool());
        bridge->setProperty("soloedChannels", QVariantList{});
        QVERIFY(buttonsAt(0.0));
    }
}

// The pane, each lane and the viewer are the spectrogram's floor colour,
// the same in both themes, rather than blacks of their own: the indigo
// rest ground while no track is loaded, the black floor once one is.
void SpectrogramSmokeTest::spectrogramBackgroundsAreThePlotFloor() {
    QQmlApplicationEngine engine;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QString errorText;
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import "components" as Components
import "panes" as Panes
import "viewers" as Viewers

ApplicationWindow {
    id: window
    width: 640
    height: 480
    visible: true
    palette.window: "#eff0f1"
    palette.base: "#ffffff"

    Components.UiPalette {
        id: tokens
        objectName: "tokens"
        windowRoot: window
    }

    QtObject {
        id: bridge
        objectName: "floorBridge"
        property string playbackState: "Stopped"
        property string currentTrackPath: ""
        property var mutedChannels: []
        property int spectrogramViewMode: 1
        property int spectrogramDisplayMode: 0
        property real dbRange: 90
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property bool showFps: false
        property int sampleRateHz: 48000
        property bool showSpectrogramCrosshair: true
        property bool showSpectrogramScale: true
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property int channelButtonsVisibility: 2
        property var soloedChannels: []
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

    // As Main.qml's visualizationSurface: the lanes' ground state, which
    // the pane and the viewer follow.
    Item {
        id: visualization
        readonly property bool groundAtRest: floorSurface.groundAtRest
    }

    Panes.SpectrogramPane {
        objectName: "floorPane"
        width: 320
        height: 200
        openViewer: function() {}
        uiPalette: tokens
        visualization: visualization

        Viewers.SpectrogramSurface {
            id: floorSurface
            objectName: "floorSurface"
            anchors.fill: parent
            uiBridge: bridge
            uiPalette: tokens
        }
    }

    Viewers.SpectrogramViewerShell {
        objectName: "floorShell"
        anchors.fill: parent
        windowRoot: window
        uiPalette: tokens
        uiBridge: bridge
        visualization: visualization
        viewerOpen: false
        useWholeScreenViewerMode: false
        titleText: "Ferrous"
        closeViewer: function() {}
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->findChild<QObject *>(QStringLiteral("tokens"));
    QObject *bridge = root->findChild<QObject *>(QStringLiteral("floorBridge"));
    auto *pane = root->findChild<QQuickItem *>(QStringLiteral("floorPane"));
    auto *surface = root->findChild<QQuickItem *>(QStringLiteral("floorSurface"));
    QVERIFY(tokens != nullptr && bridge != nullptr && pane != nullptr && surface != nullptr);
    // The plot's floor is the palette's plotFloor, black, where the plot
    // has no column to draw. Silence within a track is the colour map's
    // lowest entry, the same floor, for the colour and the greyscale
    // (muted) map alike; a canvas pixel without a column is transparent,
    // for the floor to show.
    QObject *plot = tokens->property("spectrogramPlot").value<QObject *>();
    QVERIFY(plot != nullptr);
    const QColor floor = plot->property("plotBg").value<QColor>();
    QCOMPARE(floor, QColor(QStringLiteral("#000000")));
    QCOMPARE(tokens->property("plotFloor").value<QColor>(), floor);
    QCOMPARE(QColor(SpectrogramColorMap::kFloor), floor);
    QCOMPARE(QColor(SpectrogramColorMap::colorAt(0.0)), floor);
    QCOMPARE(plot->property("plotOutline").value<QColor>(), QColor(Qt::black));
    const QRgb silentGrey = qRgb(0, 0, 0);
    for (const bool muted : {false, true}) {
        SpectrogramItem item;
        // On its own, the item's floor is the plot's too.
        QCOMPARE(item.floorColor(), floor);
        QCOMPARE(QColor(item.m_palette32.back()), floor);
        QCOMPARE(item.m_palette32Gray.back(), silentGrey);
        item.setWidth(200);
        item.setHeight(100);
        item.setDisplayMode(1);
        item.setPlaying(false);
        item.setChannelMuted(muted);
        constexpr int bins = 8;
        item.feedPrecomputedChunk(
            QByteArray(bins * 100, '\0'), bins, 0, 100,
            0, 400, 48000, 1024, false, true, 1, false, 1);
        QSGNode *node = paintSettled(item, nullptr);
        // Silence is the floor (its grey when muted); the canvas past the
        // columns is transparent.
        QCOMPARE(item.m_canvas.pixel(50, 50), muted ? silentGrey : floor.rgb());
        QCOMPARE(item.m_canvas.pixel(170, 50), kSpectrogramNoColumn);
        delete node;
    }

    QVariantList descriptors;
    for (int channel = 0; channel < 2; ++channel) {
        descriptors.push_back(QVariantMap{
            {QStringLiteral("label"), QString::number(channel)},
            {QStringLiteral("showLabel"), true},
            {QStringLiteral("muted"), false},
            {QStringLiteral("channelIndex"), channel},
        });
    }
    surface->setProperty("channelDescriptors", descriptors);
    // The lanes are a Repeater's delegates: items under the surface, not
    // its QObject children.
    const std::function<void(QQuickItem *, QList<QQuickItem *> *)> collectLanes =
        [&collectLanes](QQuickItem *item, QList<QQuickItem *> *found) {
            if (item->objectName() == QStringLiteral("spectrogramLaneFloor")) {
                found->push_back(item);
            }
            for (QQuickItem *child : item->childItems()) {
                collectLanes(child, found);
            }
        };
    QList<QQuickItem *> lanes;
    QTRY_VERIFY((lanes.clear(), collectLanes(surface, &lanes), lanes.size() == 2));
    QObject *popupFloor = root->findChild<QObject *>(QStringLiteral("spectrogramPopupFloor"));
    QVERIFY(popupFloor != nullptr);
    auto *window = qobject_cast<QQuickWindow *>(root.data());
    QVERIFY(window != nullptr && QTest::qWaitForWindowExposed(window));

    // While no track is loaded, the indigo rest ground with its own lines;
    // a track loaded from rest keeps it until its first columns come; then
    // the black floor and the black floor's lines, everywhere at once; with
    // the track gone, indigo again.
    const QColor rest = tokens->property("plotRestFloor").value<QColor>();
    QCOMPARE(rest, QColor(QStringLiteral("#14062e")));
    const auto expectGround = [&](bool loaded) {
        const QColor ground = loaded ? floor : rest;
        const QColor line = tokens->property(loaded ? "plotFloorLine" : "plotRestLine").value<QColor>();
        QCOMPARE(pane->property("color").value<QColor>(), ground);
        for (QQuickItem *lane : std::as_const(lanes)) {
            QCOMPARE(lane->property("color").value<QColor>(), ground);
        }
        // Each lane's item draws the ground itself, where it has no
        // column, and its rest lines tuned to it.
        for (QQuickItem *item : itemsNamed(surface, QStringLiteral("spectrogramPaneItem"))) {
            QCOMPARE(qobject_cast<SpectrogramItem *>(item)->floorColor(), ground);
            QCOMPARE(qobject_cast<SpectrogramItem *>(item)->restLineColor(), line);
        }
        QCOMPARE(popupFloor->property("color").value<QColor>(), ground);

        // As drawn: full bleed, with no border; the empty plot, the item's
        // own canvas included, is the ground.
        QTest::qWait(100);
        const QImage image = window->grabWindow();
        const double scale = double(image.width()) / window->width();
        const auto drawn = [&](double x, double y) {
            return image.pixelColor(int(x * scale), int(y * scale));
        };
        QCOMPARE(drawn(0.5, 50), ground);
        QCOMPARE(drawn(319.5, 50), ground);
        QCOMPARE(drawn(160, 0.5), ground);
        QCOMPARE(drawn(160, 50), ground);
        QCOMPARE(drawn(160, 150), ground);
        if (!loaded) {
            // The seam at rest, in the plot's deep violet.
            QCOMPARE(drawn(160, 100.5).rgb(), tokens->property("plotRestLaneSeam").value<QColor>().rgb());
        }
    };
    expectGround(false);
    bridge->setProperty("currentTrackPath", QStringLiteral("/fixture/a.flac"));
    expectGround(false);
    QVERIFY(surface->property("awaitingData").toBool());
    // The track's first columns: black, in the frame they are first drawn.
    // In the ring, not yet rasterized, still the rest ground, rather than a
    // black pane with none on it.
    // Each lane rasterizes on its own: the second one's columns, drawn
    // first, end the rest ground as well.
    const QList<QQuickItem *> plots = itemsNamed(surface, QStringLiteral("spectrogramPaneItem"));
    QCOMPARE(plots.size(), 2);
    const auto feedLane = [&](qsizetype i) {
        constexpr int bins = 8;
        qobject_cast<SpectrogramItem *>(plots.at(i))->feedPrecomputedChunk(
            QByteArray(2 * bins * 100, '\0'), bins, int(i), 100, 0, 400, 48000, 1024, false, true, 1, false, 1);
    };
    auto *secondPlot = qobject_cast<SpectrogramItem *>(plots.at(1));
    feedLane(1);
    QVERIFY(secondPlot->precomputedReady());
    QVERIFY(!secondPlot->columnsShown());
    QVERIFY(surface->property("groundAtRest").toBool());
    QCOMPARE(pane->property("color").value<QColor>(), rest);
    QTRY_VERIFY(secondPlot->columnsShown());
    QVERIFY(!surface->property("groundAtRest").toBool());
    feedLane(0);
    QVERIFY(!surface->property("awaitingData").toBool());
    QTRY_VERIFY(qobject_cast<SpectrogramItem *>(plots.first())->columnsShown());
    expectGround(true);
    bridge->setProperty("currentTrackPath", QString());
    expectGround(false);
}

void SpectrogramSmokeTest::emptyPaneIsTheModesFloor_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("visualizationMode");
    QTest::newRow("dark spectrogram") << true << 0;
    QTest::newRow("dark waveform") << true << 1;
    QTest::newRow("light spectrogram") << false << 0;
    QTest::newRow("light waveform") << false << 1;
}

// The pane's floor is the mode's, in both themes: the spectrogram's is the
// indigo rest ground while the visualization's ground is at rest and the
// plot's floor, black, after; the waveform's the view colour either way.
void SpectrogramSmokeTest::emptyPaneIsTheModesFloor() {
    QFETCH(bool, dark);
    QFETCH(int, visualizationMode);
    QQmlApplicationEngine engine;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QString errorText;
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import "components" as Components
import "panes" as Panes

ApplicationWindow {
    id: window
    property bool darkScheme: false

    width: 320
    height: 200
    visible: true
    palette.window: darkScheme ? "#202326" : "#eff0f1"
    palette.base: darkScheme ? "#141618" : "#ffffff"

    Components.UiPalette {
        id: tokens
        objectName: "tokens"
        windowRoot: window
    }

    // The visualization's ground state (SpectrogramSurface's groundAtRest,
    // as Main.qml's visualizationSurface gives it).
    Item {
        id: visualization
        objectName: "emptyPaneVisualization"
        property bool groundAtRest: true
    }

    Panes.SpectrogramPane {
        objectName: "emptyPane"
        anchors.fill: parent
        openViewer: function() {}
        uiPalette: tokens
        visualization: visualization
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.data());
    QVERIFY(window != nullptr);
    window->setProperty("darkScheme", dark);
    QObject *tokens = root->findChild<QObject *>(QStringLiteral("tokens"));
    auto *pane = root->findChild<QQuickItem *>(QStringLiteral("emptyPane"));
    QVERIFY(tokens != nullptr && pane != nullptr);
    QTRY_COMPARE(tokens->property("themeIsDark").toBool(), dark);
    pane->setProperty("visualizationMode", visualizationMode);

    // The plot's floor: black, in both themes, which is also the colour
    // map's lowest entry, silence; the rest ground the app icon's indigo,
    // in both themes too.
    QObject *visualization = root->findChild<QObject *>(QStringLiteral("emptyPaneVisualization"));
    QVERIFY(visualization != nullptr);
    const QColor mapFloor = tokens->property("plotFloor").value<QColor>();
    const QColor restFloor = tokens->property("plotRestFloor").value<QColor>();
    const QColor view = tokens->property("view").value<QColor>();
    QCOMPARE(QColor(QStringLiteral("#000000")), mapFloor);
    QCOMPARE(QColor(QStringLiteral("#14062e")), restFloor);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    for (const bool loaded : {false, true}) {
        visualization->setProperty("groundAtRest", !loaded);
        pane->setProperty("visualizationMode", visualizationMode);
        const QColor spectrogramFloor = loaded ? mapFloor : restFloor;
        const QColor wanted = visualizationMode == 1 ? view : spectrogramFloor;
        QCOMPARE(pane->property("color").value<QColor>(), wanted);
        // As drawn.
        QTRY_COMPARE(window->grabWindow().pixelColor(160, 100), wanted);

        // The other mode: its floor.
        pane->setProperty("visualizationMode", 1 - visualizationMode);
        const QColor other = visualizationMode == 1 ? spectrogramFloor : view;
        QCOMPARE(pane->property("color").value<QColor>(), other);
        QTRY_COMPARE(window->grabWindow().pixelColor(160, 100), other);
    }
}

void SpectrogramSmokeTest::spectrogramSoloButtonsShowEverySoloedChannel() {
    QQmlApplicationEngine engine;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QString errorText;
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "components" as Components
import "viewers" as Viewers

Item {
    id: paletteRoot
    width: 640
    height: 320

    QtObject {
        id: bridge
        objectName: "soloBridge"
        property string playbackState: "Stopped"
        property var mutedChannels: []
        property int spectrogramViewMode: 1
        property int spectrogramDisplayMode: 0
        property real dbRange: 90
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property bool showFps: false
        property int sampleRateHz: 48000
        property bool showSpectrogramCrosshair: true
        property bool showSpectrogramScale: true
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property int channelButtonsVisibility: 2
        property var soloedChannels: []
        property bool showLevelMeter: false
        property string currentTrackPath: ""
        property bool waveformEndsEarly: false
        property real waveformCoverageSeconds: 0
        property bool connected: true
        property real durationSeconds: 0
        property int currentTrackChannels: 0
        signal precomputedSpectrogramChannelsReady(int channelCount, bool bufferReset)
        signal playbackChanged()
        onMutedChannelsChanged: playbackChanged()
        onSoloedChannelsChanged: playbackChanged()
        function isChannelSilent(channelIndex) {
            const soloing = soloedChannels.indexOf(true) >= 0
            return mutedChannels[channelIndex] === true
                || (soloing && soloedChannels[channelIndex] !== true)
        }
        function setSpectrogramZoomLevel(level) {}
        function registerSpectrogramItem(item, channelIndex) {}
        function unregisterSpectrogramItem(item) {}
        function setSpectrogramWidgetWidth(width) {}
        function toggleChannelMute(channelIndex) {}
        function soloChannel(channelIndex) {}
    }

    Components.UiPalette { id: palette; windowRoot: paletteRoot }

    Viewers.SpectrogramSurface {
        id: surface
        objectName: "soloSpectrogramSurface"
        anchors.fill: parent
        uiBridge: bridge
        uiPalette: palette
    }

    Viewers.PlotLayer {
        objectName: "soloPlotLayer"
        anchors.fill: parent
        uiBridge: bridge
        uiPalette: palette
        laneCount: surface.laneCount
        laneLabels: surface.laneLabels
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *surface = qobject_cast<QQuickItem *>(root->findChild<QObject *>(
        QStringLiteral("soloSpectrogramSurface")));
    QObject *bridge = root->findChild<QObject *>(QStringLiteral("soloBridge"));
    auto *layer = qobject_cast<QQuickItem *>(root->findChild<QObject *>(
        QStringLiteral("soloPlotLayer")));
    QVERIFY(surface != nullptr);
    QVERIFY(layer != nullptr);
    QVERIFY(bridge != nullptr);
    QVariantList descriptors;
    for (int channel = 0; channel < 3; ++channel) {
        descriptors.push_back(QVariantMap{
            {QStringLiteral("label"), QString::number(channel)},
            {QStringLiteral("showLabel"), true},
            {QStringLiteral("muted"), false},
            {QStringLiteral("channelIndex"), channel},
        });
    }
    surface->setProperty("channelDescriptors", descriptors);
    bridge->setProperty("soloedChannels", QVariantList{true, false, true});

    // Whether each channel's button shows it active, in pane order.
    const std::function<void(QQuickItem *, const QString &, QList<bool> *)> collect =
        [&collect](QQuickItem *item, const QString &button, QList<bool> *shown) {
            if (item->objectName() == button) {
                shown->push_back(item->property("checked").toBool());
            }
            for (QQuickItem *child : item->childItems()) {
                collect(child, button, shown);
            }
        };
    const auto soloShown = [&]() {
        QList<bool> shown;
        collect(layer, QStringLiteral("plotLaneSoloButton"), &shown);
        return shown;
    };
    const auto muteShown = [&]() {
        QList<bool> shown;
        collect(layer, QStringLiteral("plotLaneMuteButton"), &shown);
        return shown;
    };
    // Whether each pane is greyed out, in pane order.
    const std::function<void(QQuickItem *, QList<bool> *)> collectGrey =
        [&collectGrey](QQuickItem *item, QList<bool> *grey) {
            if (item->objectName() == QStringLiteral("spectrogramPaneItem")) {
                grey->push_back(item->property("channelMuted").toBool());
            }
            for (QQuickItem *child : item->childItems()) {
                collectGrey(child, grey);
            }
        };
    const auto greyShown = [&]() {
        QList<bool> grey;
        collectGrey(surface, &grey);
        return grey;
    };
    QTRY_COMPARE(soloShown(), (QList<bool>{true, false, true}));
    bridge->setProperty("soloedChannels", QVariantList{false, false, true});
    QTRY_COMPARE(soloShown(), (QList<bool>{false, false, true}));
    bridge->setProperty("soloedChannels", QVariantList{});
    QTRY_COMPARE(soloShown(), (QList<bool>{false, false, false}));

    // A channel can show both, and a solo lights no mute button.
    bridge->setProperty("soloedChannels", QVariantList{true, false, false});
    bridge->setProperty("mutedChannels", QVariantList{true, false, false});
    QTRY_COMPARE(soloShown(), (QList<bool>{true, false, false}));
    QTRY_COMPARE(muteShown(), (QList<bool>{true, false, false}));
    QTRY_COMPARE(greyShown(), (QList<bool>{true, true, true}));

    // A change of the solos alone greys out the panes they leave out.
    bridge->setProperty("mutedChannels", QVariantList{});
    QTRY_COMPARE(greyShown(), (QList<bool>{false, true, true}));
    bridge->setProperty("soloedChannels", QVariantList{false, true, false});
    QTRY_COMPARE(greyShown(), (QList<bool>{true, false, true}));
    bridge->setProperty("soloedChannels", QVariantList{});
    QTRY_COMPARE(greyShown(), (QList<bool>{false, false, false}));
}

void SpectrogramSmokeTest::spectrogramForceFpsOverlayDoesNotOverrideQmlBinding() {
    // forceFpsOverlay is a CONSTANT property set at construction time from
    // the FERROUS_PROFILE_UI env var.  The setter for showFpsOverlay must
    // NOT OR in the force flag — QML's index===0 gate must be respected.
    SpectrogramItem item;
    QCOMPARE(item.forceFpsOverlay(), false); // no env var in test

    // Explicitly setting showFpsOverlay to false must stay false,
    // not be overridden by the force flag.
    item.setShowFpsOverlay(true);
    QCOMPARE(item.showFpsOverlay(), true);
    item.setShowFpsOverlay(false);
    QCOMPARE(item.showFpsOverlay(), false);
}

// The time after where a file is cut off (markerSeconds), which the
// analysis fills with silence to the length the file claims, is the item's
// floor: one floor for everything that is not the track. Silence within the
// track stays the colour map's lowest colour, data. The plot's floor is
// that colour too, so the test gives the item another floor, to tell the
// two apart.
void SpectrogramSmokeTest::timeAfterTheCutIsTheFloor() {
    QQuickWindow window;
    window.resize(200, 100);
    window.setColor(Qt::white);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    const QColor floor(QStringLiteral("#2a5a3a"));
    const QColor silence(SpectrogramColorMap::colorAt(0.0));
    QVERIFY(floor != silence);
    item.setFloorColor(floor);
    item.setWidth(200);
    item.setHeight(100);
    item.setDisplayMode(1);
    item.setPlaying(false);
    constexpr int bins = 8;
    // Silence, all of it: 150 columns of 1024 frames at 48 kHz.
    item.feedPrecomputedChunk(QByteArray(bins * 150, '\0'), bins, 0, 150, 0, 150, 48000, 1024, true, true, 1,
                              false, 1);
    const auto drawn = [&](double x) {
        const QImage image = window.grabWindow();
        const double scale = double(image.width()) / window.width();
        return image.pixelColor(int(x * scale), int(50 * scale));
    };
    // No cut: silence is the map's floor wherever the track has it.
    QTRY_COMPARE(drawn(100.5), silence);
    QVERIFY(std::isnan(item.markerX()));

    // Cut off at its 80th column: past it the floor, before it silence.
    item.setMarkerSeconds(80 * 1024 / 48000.0);
    QTRY_VERIFY(!std::isnan(item.markerX()));
    const double cut = item.markerX();
    QVERIFY2(cut > 20 && cut < 180, qPrintable(QString::number(cut)));
    QTRY_COMPARE(drawn(cut + 2.5), floor);
    QCOMPARE(drawn(199.5), floor);
    QCOMPARE(drawn(cut - 3.5), silence);

    // The cut gone: silence again.
    item.setMarkerSeconds(-1);
    QTRY_COMPARE(drawn(cut + 2.5), silence);
}

void SpectrogramSmokeTest::spectrogramFpsOverlayToggleKeepsSceneNode() {
    QQuickWindow window;
    window.resize(400, 100);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    prepareWholeTrackPlayback(item, 50.0);
    item.setPlaying(false);
    QSGNode *node = paintSettled(item, nullptr);
    QVERIFY(SpectrogramItem::sceneStatistics(node).canvasTextureBytes > 0);
    for (const bool shown : {true, false}) {
        item.setShowFpsOverlay(shown);
        {
            QMutexLocker lock(&item.m_stateMutex);
            item.m_fpsValue = 60;
            item.m_overlayDirty = true;
        }
        // The overlay comes and goes; the canvas's textures stay.
        QSGNode *next = item.updatePaintNode(node, nullptr);
        QCOMPARE(next, node);
        QCOMPARE(SpectrogramItem::sceneStatistics(node).canvasTextures, 0);
        QCOMPARE(SpectrogramItem::sceneStatistics(node).canvasUploads, 0);
        auto *overlay = static_cast<QSGSimpleTextureNode *>(node->lastChild());
        QCOMPARE(!overlay->rect().isEmpty(), shown);
    }
    delete node;
}

// The crosshair's value keeps a group's gap from the plates in the corner
// (in the first lane of 5.1, it butted against the mode switch). It keeps
// to its axis, the right edge, and goes down it, below them: moved left of
// them, ~80 px in, it read as a plate of their row. Only a lane too short
// for it below them has it left of them.
void SpectrogramSmokeTest::crosshairReadoutKeepsItsGapFromTheCornerPlates() {
    QCOMPARE(ViewCorner::kLabelGap, 6);
    // A lane 400 px wide and 120 tall; the corner's plates 60 px wide and
    // 33 tall, with their edges.
    const int width = 400;
    const QSizeF corner(60, 33);
    const int cornerLeft = width - 60;
    const QSize plate(90, 20);
    // The readout's plate keeps a group's gap from them: 6 px read as one
    // more plate in their row.
    constexpr int gap = CrosshairReadout::kCornerGap;
    QVERIFY(gap >= 2 * ViewCorner::kLabelGap);
    for (const int pointerY : {5, 20, 40, 48, 49, 58, 59, 60, 70}) {
        const auto [value, time] = CrosshairReadout::plateRects(width, 120, 200, pointerY, plate, QSize(), corner);
        QVERIFY(!value.isNull());
        QVERIFY(time.isNull());
        const QByteArray where = QByteArray::number(pointerY);
        // On the axis, and below the plates by a label's gap.
        QVERIFY2(value.left() + value.width() == width - CrosshairReadout::kEdgeMargin, where.constData());
        QVERIFY2(value.top() >= 33 + ViewCorner::kLabelGap, where.constData());
        // Centred on the line where that is clear of them.
        if (pointerY - plate.height() / 2 >= 33 + ViewCorner::kLabelGap) {
            QCOMPARE(value.top(), pointerY - plate.height() / 2);
        }
    }
    // A lane of 5.1 in the main window, ~70 px: room below them.
    const auto [short51, none51] = CrosshairReadout::plateRects(width, 70, 200, 5, plate, QSize(), corner);
    QVERIFY(none51.isNull());
    QCOMPARE(short51.left() + short51.width(), width - CrosshairReadout::kEdgeMargin);
    QCOMPARE(short51.top(), 33 + ViewCorner::kLabelGap);
    // A lane too short for the plate below them: left of them, by the gap.
    for (const int pointerY : {5, 20, 40}) {
        const auto [value, time] = CrosshairReadout::plateRects(width, 55, 200, pointerY, plate, QSize(), corner);
        QVERIFY(!value.isNull());
        QVERIFY(time.isNull());
        QCOMPARE(value.left() + value.width() + gap, cornerLeft);
    }
    // On the edge as before where the corner has no plates.
    const auto [bare, none] = CrosshairReadout::plateRects(width, 120, 200, 5, plate, QSize(), QSizeF());
    QVERIFY(none.isNull());
    QCOMPARE(bare.left() + bare.width(), width - CrosshairReadout::kEdgeMargin);
    // A label already clear of the plates by 6 px stays where it is.
    QCOMPARE(ViewCorner::labelXClearOfCorner(cornerLeft - 6 - 50, 0, 50, 20, width, corner), cornerLeft - 56);
    QCOMPARE(ViewCorner::labelXClearOfCorner(cornerLeft - 5 - 50, 0, 50, 20, width, corner), cornerLeft - 56);
    QCOMPARE(ViewCorner::labelXClearOfCorner(cornerLeft - 50, 39, 50, 20, width, corner), cornerLeft - 50);
    QCOMPARE(ViewCorner::labelXClearOfCorner(cornerLeft - 50, 38, 50, 20, width, corner), cornerLeft - 56);
}

// A value's plate clamped away from its line, below the corner's plates,
// is linked to it: a 4 px tick at the line's end, a run down the axis 2 px
// right of the plate, and a stub into the plate's right edge, at its
// middle (in 5.1's top lane the plate sat ~18 px under the line it read,
// with nothing between them). A plate on its line has no link.
void SpectrogramSmokeTest::crosshairValueClampedOffItsLineIsLinkedToIt() {
    const int width = 400;
    const QSizeF corner(60, 33);
    const QSize plate(90, 20);
    const auto [value, time] = CrosshairReadout::plateRects(width, 70, 200, 5, plate, QSize(), corner);
    QVERIFY(time.isNull());
    QCOMPARE(value, QRect(width - CrosshairReadout::kEdgeMargin - 90, 39, 90, 20));
    const QList<QRect> link = CrosshairReadout::plateLink(value, 5);
    QCOMPARE(link.size(), 3);
    const int axisX = value.right() + 1 + CrosshairReadout::kLinkGap;
    QCOMPARE(axisX, width - 2);
    const int middle = value.top() + 9;
    // The tick, ending on the run; the run from the line to the plate's
    // middle; the stub from the plate's edge to the run.
    QCOMPARE(link.at(0), QRect(axisX - 3, 5, 4, 1));
    QCOMPARE(link.at(1), QRect(axisX, 5, 1, middle - 5 + 1));
    QCOMPARE(link.at(2), QRect(value.right() + 1, middle, CrosshairReadout::kLinkGap, 1));
    // Cased 1 px around, inside the plot.
    for (const QRect &line : link) {
        QVERIFY(line.right() + 1 <= width - 1);
    }
    // Up to a plate below the line, as near the lane's foot.
    const QList<QRect> up = CrosshairReadout::plateLink(QRect(306, 20, 90, 20), 60);
    QCOMPARE(up.size(), 3);
    QCOMPARE(up.at(1), QRect(398, 29, 1, 60 - 29 + 1));
    // None where the plate is on its line, also where clamped there.
    const auto [centred, none] = CrosshairReadout::plateRects(width, 70, 200, 50, plate, QSize(), corner);
    QVERIFY(none.isNull());
    QCOMPARE(centred.top(), 40);
    QVERIFY(CrosshairReadout::plateLink(centred, 50).isEmpty());
    QVERIFY(CrosshairReadout::plateLink(value, value.top()).isEmpty());
    QVERIFY(CrosshairReadout::plateLink(value, value.bottom()).isEmpty());
    QVERIFY(!CrosshairReadout::plateLink(value, value.top() - 1).isEmpty());
    QVERIFY(!CrosshairReadout::plateLink(value, value.bottom() + 1).isEmpty());
    // At twice the pixels: two device pixels to each logical one.
    const QRect device(value.topLeft() * 2, value.size() * 2);
    const QList<QRect> doubled = CrosshairReadout::plateLink(device, 10, 2, 2.0);
    QCOMPARE(doubled.at(0), QRect(device.right() + 1 + 4 + 2 - 8, 10, 8, 2));
    QCOMPARE(doubled.at(2), QRect(device.right() + 1, device.top() + 19, 4, 2));

    // The plot lays the link out with its crosshair, under the corner's
    // plates, and none with the plate on its line.
    QQuickWindow window;
    window.resize(400, 100);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    prepareWholeTrackPlayback(item, 50.0);
    item.setPlaying(false);
    item.setCrosshairEnabled(true);
    item.setReservedCorner(corner);
    QSGNode *node = paintSettled(item, nullptr);
    const int itemWidth = static_cast<int>(item.width());
    const int itemHeight = static_cast<int>(item.height());
    const auto layOut = [&](double pointerY) {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(itemHeight);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(20.0, pointerY);
        item.updateCrosshairOverlayLocked(itemWidth, itemHeight, 0, false, 46.875, 0.0);
        QRect plateRect;
        for (const SpectrogramOverlayImage &image : item.m_crosshair.images) {
            if (image.part == SpectrogramOverlayImage::CrosshairValue
                && image.kind == SpectrogramOverlayImage::ReadoutPlate) {
                plateRect = image.rect.toRect();
            }
        }
        return std::pair{plateRect, item.m_crosshair.lines};
    };
    const auto [clamped, clampedLink] = layOut(5.0);
    QVERIFY(clamped.top() >= 33 + ViewCorner::kLabelGap);
    QCOMPARE(clampedLink, CrosshairReadout::plateLink(clamped, 5));
    QCOMPARE(item.m_crosshair.casing, 1);
    // On its line, between the corner's plates and the time's.
    const auto [onLine, noLink] = layOut(45.0);
    QVERIFY(onLine.top() <= 45 && onLine.bottom() >= 45);
    QVERIFY(noLink.isEmpty());
    delete node;
}

void SpectrogramSmokeTest::spectrogramOverlaysKeepClearOfTheReservedCorner() {
    QQuickWindow window;
    window.resize(400, 100);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    prepareWholeTrackPlayback(item, 50.0);
    item.setPlaying(false);
    item.setGridEnabled(true);
    item.setCrosshairEnabled(true);
    item.setShowFpsOverlay(true);
    QSGNode *node = paintSettled(item, nullptr);
    const int width = static_cast<int>(item.width());
    const int height = static_cast<int>(item.height());
    const QSizeF reserved(120.0, 40.0);
    const QRect corner(width - 120, 0, 120, 40);
    const auto layOut = [&](double pointerY) {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(height);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(20.0, pointerY);
        item.updateFreqGridOverlayLocked(width, height);
        item.updateCrosshairOverlayLocked(width, height, 0, false, 46.875, 0.0);
    };

    // The frequency labels keep 34 px clear of the lane's top, where the
    // mode switch and the lane's label are, wherever the corner is; they
    // end 8 px from the edge, each beside its 4 px tick.
    for (const QSizeF cornerSize : {QSizeF(), reserved}) {
        item.setReservedCorner(cornerSize);
        layOut(5.0);
        QVERIFY(!item.m_freqGrid.images.isEmpty());
        QCOMPARE(item.m_freqGrid.images.size(), item.m_freqGrid.lines.size());
        for (const SpectrogramOverlayImage &image : item.m_freqGrid.images) {
            QVERIFY2(image.rect.top() >= 34.0, qPrintable(image.text));
            QCOMPARE(image.rect.right(), width - 8.0);
            QVERIFY(image.text.endsWith(QStringLiteral("Hz")));
        }
        for (const QRect &line : item.m_freqGrid.lines) {
            QCOMPARE(line.width(), 4);
            QCOMPARE(line.right(), width - 1);
        }
    }

    // The counter ends beside the corner, wherever its text starts.
    double counterRight = -1.0;
    for (const int fps : {9, 60, 999}) {
        {
            QMutexLocker lock(&item.m_stateMutex);
            item.m_fpsValue = fps;
            item.m_overlayDirty = true;
        }
        const QRectF counter = item.fpsCounterRect();
        QVERIFY(!counter.isEmpty());
        QVERIFY(!counter.intersects(QRectF(corner)));
        QVERIFY(counterRight < 0.0 || qFuzzyCompare(counter.right(), counterRight));
        counterRight = counter.right();
        QCOMPARE(item.updatePaintNode(node, nullptr), node);
        auto *overlay = static_cast<QSGSimpleTextureNode *>(node->lastChild());
        QVERIFY(qAbs(overlay->rect().right() - counter.right()) < 1.0);
        QVERIFY(!overlay->rect().intersects(QRectF(corner)));
    }
    delete node;
}

void SpectrogramSmokeTest::spectrogramCrosshairAndGridPropertiesAndHoverTracking() {
    // Verify crosshairEnabled/gridEnabled properties default to false,
    // emit change signals, and that hover events update internal state.
    SpectrogramItem item;
    item.setWidth(320);
    item.setHeight(180);

    // Default state: both overlays disabled, no hover.
    QCOMPARE(item.crosshairEnabled(), false);
    QCOMPARE(item.gridEnabled(), false);
    QCOMPARE(item.m_hoverActive, false);

    // Enable crosshair — signal fires, dirty flag set.
    QSignalSpy crosshairSpy(&item, &SpectrogramItem::crosshairEnabledChanged);
    item.setCrosshairEnabled(true);
    QCOMPARE(item.crosshairEnabled(), true);
    QCOMPARE(crosshairSpy.count(), 1);
    QCOMPARE(item.m_crosshairDirty, true);

    // No-op when setting same value.
    item.setCrosshairEnabled(true);
    QCOMPARE(crosshairSpy.count(), 1);

    // Enable grid.
    QSignalSpy gridSpy(&item, &SpectrogramItem::gridEnabledChanged);
    item.setGridEnabled(true);
    QCOMPARE(item.gridEnabled(), true);
    QCOMPARE(gridSpy.count(), 1);
    QVERIFY(item.m_freqGridDirty || item.m_timeGridDirty);

    // Simulate hover enter — m_hoverActive should become true.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_crosshairDirty = false;
    }
    QHoverEvent enterEvent(QEvent::HoverEnter, QPointF(100.0, 50.0), QPointF(100.0, 50.0), QPointF());
    item.hoverEnterEvent(&enterEvent);
    QCOMPARE(item.m_hoverActive, true);
    QVERIFY(std::abs(item.m_hoverPosition.x() - 100.0) < 0.01);
    QVERIFY(std::abs(item.m_hoverPosition.y() - 50.0) < 0.01);
    QCOMPARE(item.m_crosshairDirty, true); // crosshair enabled → dirty

    // Simulate hover move.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_crosshairDirty = false;
    }
    QHoverEvent moveEvent(QEvent::HoverMove, QPointF(150.0, 75.0), QPointF(150.0, 75.0), QPointF(100.0, 50.0));
    item.hoverMoveEvent(&moveEvent);
    QCOMPARE(item.m_hoverActive, true);
    QVERIFY(std::abs(item.m_hoverPosition.x() - 150.0) < 0.01);
    QVERIFY(std::abs(item.m_hoverPosition.y() - 75.0) < 0.01);
    QCOMPARE(item.m_crosshairDirty, true);

    // Simulate hover leave — m_hoverActive becomes false.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_crosshairDirty = false;
    }
    QHoverEvent leaveEvent(QEvent::HoverLeave, QPointF(), QPointF(), QPointF(150.0, 75.0));
    item.hoverLeaveEvent(&leaveEvent);
    QCOMPARE(item.m_hoverActive, false);
    QCOMPARE(item.m_crosshairDirty, true);

    // When crosshair is disabled, hover events do NOT mark dirty.
    item.setCrosshairEnabled(false);
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_crosshairDirty = false;
    }
    QHoverEvent enterEvent2(QEvent::HoverEnter, QPointF(50.0, 30.0), QPointF(50.0, 30.0), QPointF());
    item.hoverEnterEvent(&enterEvent2);
    QCOMPARE(item.m_hoverActive, true); // position still tracked
    QCOMPARE(item.m_crosshairDirty, false); // but NOT dirty
}

void SpectrogramSmokeTest::spectrogramPixelToFrequency() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    // Feed data to set binsPerColumn = 4097 (FFT size 8192).
    const int bins = 4097;
    QByteArray data(bins, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 1, 0, 100, 48000, 1024, false, true, 1, false);

    // In linear mode, bottom pixel maps to 0 Hz (DC),
    // top pixel maps to Nyquist (24000 Hz).
    // pixelY=0 -> top -> ~24000 Hz
    // pixelY=99 -> bottom -> 0 Hz
    QVERIFY(item.pixelToFrequencyHz(0, 100) > 20000.0);
    QVERIFY(item.pixelToFrequencyHz(99, 100) < 500.0);

    // Mid-height should be roughly half Nyquist in linear mode.
    const double midFreq = item.pixelToFrequencyHz(50, 100);
    QVERIFY(midFreq > 10000.0 && midFreq < 14000.0);
}

void SpectrogramSmokeTest::spectrogramOverlayBenchmark() {
    if (qEnvironmentVariableIntValue("FERROUS_BENCHMARK_SPECTROGRAM") != 1) {
        QSKIP("Set FERROUS_BENCHMARK_SPECTROGRAM=1 to measure overlay refreshes");
    }
    // The render sync's part of the grid and crosshair overlays of a
    // 3440 x 719 pane with both grids and their labels, in a window at
    // FERROUS_BENCHMARK_SPECTROGRAM_SCALE (default 1).
    const double scale = qEnvironmentVariableIsSet("FERROUS_BENCHMARK_SPECTROGRAM_SCALE")
        ? qEnvironmentVariable("FERROUS_BENCHMARK_SPECTROGRAM_SCALE").toDouble()
        : 1.0;
    QQuickWindow window;
    window.resize(240, 160);
    if (scale != 1.0) {
        QScreen *screen = hiDpiTestScreen(scale);
        if (screen == nullptr) {
            QSKIP("Needs the offscreen platform's HiDPI test screen at that scale");
        }
        QVERIFY(moveWindowToScreen(window, screen));
    }
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window, 5000));
    QCOMPARE(window.effectiveDevicePixelRatio(), scale);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    item.setWidth(3440);
    item.setHeight(719);
    item.setDisplayMode(1);
    item.setPlaying(false);
    item.setGridEnabled(true);
    item.setShowTimeLabels(true);
    item.setCrosshairEnabled(true);
    constexpr int bins = 1025;
    constexpr int columns = 20'000;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x50'), bins, 0, columns,
        0, columns, 48000, 1024, true, true, 1, false, 1);
    setTestPosition(item, 100.0);
    QHoverEvent hover(QEvent::HoverEnter, QPointF(500.0, 300.0), QPointF(500.0, 300.0), QPointF());
    item.hoverEnterEvent(&hover);
    QSGNode *node = paintSettled(item, nullptr);
    constexpr int iterations = 12;
    QElapsedTimer elapsed;
    const auto frame = [&]() {
        elapsed.restart();
        node = item.updatePaintNode(node, nullptr);
        return static_cast<double>(elapsed.nsecsElapsed()) / 1e6;
    };
    const auto report = [](const char *name, const std::vector<double> &ms) {
        const double total = std::accumulate(ms.begin(), ms.end(), 0.0);
        qInfo("overlay %s mean_ms=%.3f worst_ms=%.3f", name, total / static_cast<double>(ms.size()),
            *std::max_element(ms.begin(), ms.end()));
    };
    std::vector<double> idle, timeGrid, grids, crosshair, resize;
    for (int i = 0; i < iterations; ++i) {
        idle.push_back(frame());
    }
    for (int i = 0; i < iterations; ++i) {
        {
            QMutexLocker lock(&item.m_stateMutex);
            item.m_timeGridDirty = true;
        }
        timeGrid.push_back(frame());
    }
    for (int i = 0; i < iterations; ++i) {
        {
            QMutexLocker lock(&item.m_stateMutex);
            item.m_timeGridDirty = true;
            item.m_freqGridDirty = true;
        }
        grids.push_back(frame());
    }
    for (int i = 0; i < iterations; ++i) {
        const QPointF to(600.0 + 7.0 * i, 280.0 + 3.0 * i);
        QHoverEvent move(QEvent::HoverMove, to, to, QPointF());
        item.hoverMoveEvent(&move);
        crosshair.push_back(frame());
    }
    for (int i = 0; i < iterations; ++i) {
        item.setHeight(i % 2 == 0 ? 718 : 719);
        resize.push_back(frame());
        QVERIFY(QTest::qWaitFor([&item]() { return !spectrogramRasterPending(item); }, 5000));
    }
    qInfo("overlay scale=%g", scale);
    report("idle_frame", idle);
    report("time_grid_refresh", timeGrid);
    report("both_grids_refresh", grids);
    report("crosshair_move", crosshair);
    report("resize_frame", resize);
    delete node;
}

void SpectrogramSmokeTest::spectrogramCrosshairOverlayGeneratesOnHover() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    item.setCrosshairEnabled(true);

    const int bins = 4097;
    QByteArray data(bins * 100, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024,
                               false, true, 1, false);

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(50.0, 40.0);
        item.m_crosshairDirty = true;
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(100);
        const double cps = 48000.0 / 1024.0;
        item.updateCrosshairOverlayLocked(200, 100, 0, false, cps, 0.0);
    }

    QVERIFY(item.m_crosshair.valid);
    QCOMPARE(item.m_crosshair.size, QSize(200, 100));

    // Its dashed lines through the pointer, and the readout's plates.
    QVector<SpectrogramOverlayImage::Kind> kinds;
    for (const SpectrogramOverlayImage &image : item.m_crosshair.images) {
        kinds.push_back(image.kind);
    }
    QCOMPARE(kinds, (QVector<SpectrogramOverlayImage::Kind>{
        SpectrogramOverlayImage::DashedColumn,
        SpectrogramOverlayImage::DashedRow,
        SpectrogramOverlayImage::ReadoutPlate,
        SpectrogramOverlayImage::ReadoutPlate}));
    QCOMPARE(item.m_crosshair.images[0].rect, QRectF(50.0, 0.0, 1.0, 100.0));
    QCOMPARE(item.m_crosshair.images[1].rect, QRectF(0.0, 40.0, 200.0, 1.0));
    // The frequency and the level at the pointer, then the time in the
    // track: 128 of 255 is -75 dBFS, and column 50 is at 1.07 s.
    const QStringList lines = item.m_crosshairLaidOutReadout.split(QLatin1Char('\n'));
    QCOMPARE(lines.size(), 2);
    QVERIFY2(lines[0].contains(QStringLiteral("kHz, \u221275 dB")), qPrintable(lines[0]));
    QCOMPARE(lines[1], QStringLiteral("0:01.1"));
    // The GUI thread shows it once the event loop runs.
    QTRY_COMPARE(item.crosshairReadout(), item.m_crosshairLaidOutReadout);
    // Off the pane, there is none.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = false;
        item.updateCrosshairOverlayLocked(200, 100, 0, false, 48000.0 / 1024.0, 0.0);
    }
    QTRY_VERIFY(item.crosshairReadout().isEmpty());
}

// The crosshair's level never reads under the colour map's floor, which
// draws every quieter level alike: there it is "< −132 dB" at the default
// range, not a number such as "−145 dB" over near-silence (H26). Silence
// stays "−∞ dB"; a wider range reads further down.
void SpectrogramSmokeTest::spectrogramLevelReadoutStopsAtTheMapsFloor() {
    const auto readoutOver = [](quint8 value, double dbRange) {
        SpectrogramItem item;
        item.setSampleRateHz(48000);
        item.setCrosshairEnabled(true);
        item.setDbRange(dbRange);
        const int bins = 4097;
        const QByteArray data(bins * 100, static_cast<char>(value));
        item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024, false, true, 1, false);
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(50.0, 40.0);
        item.m_crosshairDirty = true;
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(100);
        item.updateCrosshairOverlayLocked(200, 100, 0, false, 48000.0 / 1024.0, 0.0);
        return item.m_crosshairLaidOutReadout.split(QLatin1Char('\n')).value(0);
    };
    // 5 of 255 is about -147.6 dBFS; 128 is -75.
    QVERIFY2(readoutOver(5, 132.0).endsWith(QStringLiteral(", < −132 dB")), qPrintable(readoutOver(5, 132.0)));
    QVERIFY2(readoutOver(5, 150.0).endsWith(QStringLiteral(", −148 dB")), qPrintable(readoutOver(5, 150.0)));
    QVERIFY2(readoutOver(128, 132.0).endsWith(QStringLiteral(", −75 dB")), qPrintable(readoutOver(128, 132.0)));
    QVERIFY2(readoutOver(0, 132.0).endsWith(QStringLiteral(", −∞ dB")), qPrintable(readoutOver(0, 132.0)));
}

void SpectrogramSmokeTest::spectrogramCrosshairReadsOverBrightData() {
    // The dashed white lines vanished on a bright harmonic, and at 35 %
    // they were lost in mid-bright texture (2.3:1). The dashes are white at
    // 62 % (at 55 % the time line faded over the brighter parts of both
    // lanes) and what is between them the plot's floor at 80 %, so one or the
    // other carries the line over any data, and the lines are no thicker.
    const QColor floor(0x0a, 0x03, 0x18);
    // Over data of `level` throughout, and with the crosshair at (20, 50):
    // the data, and what shows with the crosshair.
    const auto showCrosshair = [&floor](QQuickWindow &window, char level) {
        window.setColor(floor);
        window.resize(200, 100);
        window.show();
        if (!QTest::qWaitForWindowExposed(&window, 5000)) {
            return std::pair<QColor, QImage>();
        }
        auto &item = *new SpectrogramItem(window.contentItem());
        item.setWidth(200);
        item.setHeight(100);
        item.setDisplayMode(1);
        item.setPlaying(false);
        item.setFloorColor(floor);
        item.setCrosshairEnabled(true);
        item.setAcceptHoverEvents(false);
        constexpr int bins = 64;
        item.feedPrecomputedChunk(QByteArray(bins * 200, level), bins, 0, 200, 0, 200, 48000,
            1024, true, true, 1, false);
        setTestPosition(item, 4.0, 1);
        const auto grab = [&]() {
            item.update();
            return window.grabWindow().convertToFormat(QImage::Format_RGB32);
        };
        QImage shown;
        if (!QTest::qWaitFor([&]() {
                return (shown = grab()).pixelColor(20, 50) != floor
                    && !spectrogramRasterPending(item);
            }, 5000)) {
            return std::pair<QColor, QImage>();
        }
        const QColor data = shown.pixelColor(20, 50);
        {
            QMutexLocker lock(&item.m_stateMutex);
            item.m_hoverActive = true;
            item.m_hoverPosition = QPointF(20.0, 50.0);
            item.m_crosshairDirty = true;
        }
        return std::pair<QColor, QImage>(data, grab());
    };
    // Its dashes and its gaps, each over the data: 4 on and 3 off, over 28
    // pixels.
    const auto dashesAndGaps = [&floor](const QColor &data, const QImage &shown) {
        const auto over = [&data](const QColor &top, double alpha) {
            return QColor::fromRgbF(
                static_cast<float>(alpha * top.redF() + (1.0 - alpha) * data.redF()),
                static_cast<float>(alpha * top.greenF() + (1.0 - alpha) * data.greenF()),
                static_cast<float>(alpha * top.blueF() + (1.0 - alpha) * data.blueF()));
        };
        const QColor dash = over(Qt::white, 158.0 / 255.0);
        const QColor gap = over(floor, 0.8);
        int dashes = 0;
        int gaps = 0;
        for (int i = 4; i < 32; ++i) {
            const QColor at = shown.pixelColor(20, i);
            dashes += channelDistance(at, dash) <= 2 ? 1 : 0;
            gaps += channelDistance(at, gap) <= 2 ? 1 : 0;
        }
        return dashes >= 12 && gaps >= 8
            ? QString()
            : QStringLiteral("%1 dashes of %2, %3 gaps of %4, as %5 and %6 over %7")
                  .arg(dashes).arg(dash.name(), QString::number(gaps), gap.name(),
                      shown.pixelColor(20, 4).name(), shown.pixelColor(20, 8).name(), data.name());
    };

    QQuickWindow window;
    if (window.rendererInterface()->graphicsApi() == QSGRendererInterface::Null) {
        QSKIP("The null renderer draws no pixels");
    }
    const auto [data, shown] = showCrosshair(window, '\xff');
    QVERIFY(!shown.isNull());
    QVERIFY2(contrastRatio(data, floor) > 8.0, qPrintable(data.name()));
    for (const bool column : {true, false}) {
        double best = 1.0;
        for (int i = 4; i < 16; ++i) {
            const QPoint at = column ? QPoint(20, i) : QPoint(i, 50);
            best = std::max(best, contrastRatio(shown.pixelColor(at), data));
            QCOMPARE(shown.pixelColor(at + (column ? QPoint(-2, 0) : QPoint(0, -2))), data);
        }
        QVERIFY2(best >= 3.0, qPrintable(QStringLiteral("%1:1 over the data").arg(best)));
    }
    QCOMPARE(dashesAndGaps(data, shown), QString());

    // Over mid-bright texture, where white at 55 % and at 62 % differ.
    QQuickWindow midWindow;
    const auto [midData, midShown] = showCrosshair(midWindow, '\x90');
    QVERIFY(!midShown.isNull());
    QCOMPARE(dashesAndGaps(midData, midShown), QString());
}

// A seek on the plot lands the playhead under the pointer, where the
// crosshair's dashes were drawn over it: the landing read as the hover line.
// Within 2 px of the playhead the crosshair's vertical line gives way to
// it, and its time stays on the axis: within 1 px, a landing a pixel off
// still showed the dashes beside the playhead as a doubled line (H16).
void SpectrogramSmokeTest::spectrogramCrosshairYieldsToThePlayhead() {
    QQuickWindow window;
    if (window.rendererInterface()->graphicsApi() == QSGRendererInterface::Null) {
        QSKIP("The null renderer draws no pixels");
    }
    const QColor floor(0x0a, 0x03, 0x18);
    window.setColor(floor);
    window.resize(200, 100);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window, 5000));
    auto &item = *new SpectrogramItem(window.contentItem());
    item.setWidth(200);
    item.setHeight(100);
    item.setDisplayMode(1);
    item.setPlaying(false);
    item.setFloorColor(floor);
    item.setCrosshairEnabled(true);
    item.setAcceptHoverEvents(false);
    constexpr int bins = 64;
    item.feedPrecomputedChunk(QByteArray(bins * 400, '\x40'), bins, 0, 400, 0, 400, 48000, 1024,
        true, true, 1, false);
    setTestPosition(item, 4.0, 1);
    const auto grab = [&]() {
        item.update();
        return window.grabWindow().convertToFormat(QImage::Format_RGB32);
    };
    const QColor playhead(0xe8, 0xe8, 0xe8);
    // The playhead's column.
    int playheadX = -1;
    QImage bare;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&]() {
            bare = grab();
            if (spectrogramRasterPending(item)) return false;
            for (int x = 0; x < bare.width(); ++x) {
                if (channelDistance(bare.pixelColor(x, 20), playhead) <= 3) {
                    playheadX = x;
                    return true;
                }
            }
            return false;
        }(), 5000);
    const auto hoverAt = [&](double x) {
        {
            QMutexLocker lock(&item.m_stateMutex);
            item.m_hoverActive = true;
            item.m_hoverPosition = QPointF(x + 0.5, 60.0);
            item.m_crosshairDirty = true;
        }
        return grab();
    };
    const auto hasTime = [&item]() {
        QMutexLocker lock(&item.m_stateMutex);
        for (const SpectrogramOverlayImage &image : std::as_const(item.m_crosshair.images)) {
            if (image.kind == SpectrogramOverlayImage::ReadoutPlate && image.text.contains(u':')) {
                return true;
            }
        }
        return false;
    };
    for (const int dx : {-2, -1, 0, 1, 2}) {
        const QImage shown = hoverAt(playheadX + dx);
        // Above the horizontal line and its plate: the playhead and its
        // casing, as without the crosshair.
        for (int x = playheadX - 3; x <= playheadX + 3; ++x) {
            for (int y = 2; y < 40; ++y) {
                QVERIFY2(shown.pixel(x, y) == bare.pixel(x, y),
                    qPrintable(QStringLiteral("hover at %1: %2,%3 is %4, not %5").arg(playheadX + dx)
                        .arg(x).arg(y).arg(shown.pixelColor(x, y).name(), bare.pixelColor(x, y).name())));
            }
        }
        QVERIFY(hasTime());
    }
    // Three pixels off, the line is the crosshair's.
    const QImage beside = hoverAt(playheadX + 3);
    int dashed = 0;
    for (int y = 2; y < 40; ++y) {
        dashed += beside.pixel(playheadX + 3, y) != bare.pixel(playheadX + 3, y) ? 1 : 0;
    }
    QVERIFY(dashed > 10);
}

void SpectrogramSmokeTest::spectrogramCrosshairOverlayMovesOnlyItsTimeLabel() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    item.setCrosshairEnabled(true);
    item.setShowTimeLabels(true);

    const int bins = 4097;
    QByteArray data(bins * 100, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024,
                               false, true, 1, false);

    const double cps = 48000.0 / 1024.0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(50.0, 40.0);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(100);
        item.updateCrosshairOverlayLocked(200, 100, 0, true, cps, 0.0);
        QVERIFY(item.m_crosshair.valid);
        const SpectrogramOverlayLayout first = item.m_crosshair;
        const QString readout = item.m_crosshairLaidOutReadout;
        // The view moving on changes the readout's time, and nothing else.
        item.updateCrosshairOverlayLocked(200, 100, 0, true, cps, 25.0);
        QVERIFY(item.m_crosshair.valid);
        QVERIFY(item.m_crosshairLaidOutReadout != readout);
        QCOMPARE(item.m_crosshairLaidOutReadout.section(QLatin1Char('\n'), 0, 0),
                 readout.section(QLatin1Char('\n'), 0, 0));
        QCOMPARE(item.m_crosshair.images.size(), first.images.size());
        QCOMPARE(item.m_crosshair.images[0].rect, first.images[0].rect);
        QCOMPARE(item.m_crosshair.images[1].rect, first.images[1].rect);
        // No image is as large as the pane: lines are a pixel thick.
        for (const SpectrogramOverlayImage &image : item.m_crosshair.images) {
            QVERIFY(image.rect.width() <= 1.0 || image.rect.height() <= 1.0
                || image.rect.width() * image.rect.height() < 200.0 * 100.0 / 8.0);
        }
    }
}

namespace {

// The readout's plates in a crosshair's layout: the value's, then the time's.
QVector<SpectrogramOverlayImage> readoutPlatesOf(const SpectrogramOverlayLayout &layout) {
    QVector<SpectrogramOverlayImage> plates;
    for (const SpectrogramOverlayImage &image : layout.images) {
        if (image.kind == SpectrogramOverlayImage::ReadoutPlate) {
            plates.push_back(image);
        }
    }
    return plates;
}

// 400 columns of a 48 kHz track, -75 dBFS throughout.
void feedReadoutFixture(SpectrogramItem &item) {
    item.setSampleRateHz(48'000);
    item.setCrosshairEnabled(true);
    constexpr int bins = 4'097;
    constexpr int columns = 400;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x80'), bins, 0, columns, 0, 1'000,
                              48'000, 1'024, false, true, 1, false);
}

constexpr double kReadoutColumnsPerSecond = 48'000.0 / 1'024.0;

// Lays the crosshair out on a lane `lane` logical pixels in size at `scale`
// device pixels to a logical one, as a frame does: the frequency scale
// first. With `hovered`, the pointer is at `pointer`; otherwise the hovered
// lane's crosshair is at `sharedX`. `drawX` is in logical pixels.
void layOutReadout(SpectrogramItem &item, const QSize &lane, double scale, const QPointF &pointer,
                   bool rolling = false, double drawX = 0.0, bool hovered = true,
                   double sharedX = -1.0) {
    QMutexLocker lock(&item.m_stateMutex);
    item.m_canvasScale = scale;
    item.m_hoverActive = hovered;
    item.m_hoverPosition = pointer;
    item.m_crosshairSharedX = sharedX;
    item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
    const int width = static_cast<int>(std::lround(lane.width() * scale));
    const int height = static_cast<int>(std::lround(lane.height() * scale));
    item.ensureMapping(height);
    if (item.m_gridEnabled) {
        item.updateFreqGridOverlayLocked(width, height);
    }
    item.updateCrosshairOverlayLocked(
        width, height, 0, rolling, kReadoutColumnsPerSecond, drawX * scale);
}

// "1:46.0", as the readout shows a time under an hour.
QString readoutTime(double seconds, int decimals = 1) {
    const qint64 unit = decimals == 1 ? 10 : (decimals == 2 ? 100 : 1'000);
    const qint64 ticks = std::llround(seconds * static_cast<double>(unit));
    return QStringLiteral("%1:%2.%3")
        .arg(ticks / unit / 60)
        .arg((ticks / unit) % 60, 2, 10, QLatin1Char('0'))
        .arg(ticks % unit, decimals, 10, QLatin1Char('0'));
}

} // namespace

void SpectrogramSmokeTest::spectrogramCrosshairReadoutClampsInsideTheLane_data() {
    QTest::addColumn<double>("scale");
    QTest::addColumn<bool>("scaleShown");
    for (const double scale : {1.0, 2.0}) {
        for (const bool scaleShown : {false, true}) {
            QTest::addRow("%gx%s", scale, scaleShown ? ", frequency scale" : "")
                << scale << scaleShown;
        }
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutClampsInsideTheLane() {
    QFETCH(double, scale);
    QFETCH(bool, scaleShown);
    SpectrogramItem item;
    feedReadoutFixture(item);
    item.setGridEnabled(scaleShown);
    const QSize lane(300, 120);
    const QRectF laneRect(QPointF(0.0, 0.0), QSizeF(lane));
    const struct {
        const char *where;
        QPointF pointer;
    } cases[] = {
        {"mid-plot", {150.0, 60.0}},
        {"at the right edge", {299.5, 60.0}},
        {"at the bottom edge", {150.0, 119.5}},
        {"in the bottom right corner", {299.5, 119.5}},
        {"in the top left corner", {0.0, 0.0}},
    };
    for (const auto &pointer : cases) {
        layOutReadout(item, lane, scale, pointer.pointer);
        const QVector<SpectrogramOverlayImage> plates = readoutPlatesOf(item.m_crosshair);
        QVERIFY2(plates.size() == 2, pointer.where);
        const QRectF value = plates[0].rect;
        const QRectF time = plates[1].rect;
        const QByteArray where = QByteArray(pointer.where) + ": value "
            + QTest::toString(value) + ", time " + QTest::toString(time);
        // The frequency and level, then the time in the track.
        QVERIFY2(plates[0].text.contains(QStringLiteral("kHz, −75 dB"))
                     || plates[0].text.contains(QStringLiteral("Hz, −75 dB")),
                 qPrintable(plates[0].text));
        QCOMPARE(item.m_crosshairLaidOutReadout,
                 plates[0].text + QLatin1Char('\n') + plates[1].text);

        // Inside the lane, apart, and clear of the frequency scale.
        QVERIFY2(laneRect.contains(value) && laneRect.contains(time), where.constData());
        QVERIFY2(!value.intersects(time), where.constData());
        if (scaleShown) {
            QVERIFY(!item.m_freqGrid.images.isEmpty());
            for (const SpectrogramOverlayImage &label : item.m_freqGrid.images) {
                QVERIFY2(!label.rect.intersects(value) && !label.rect.intersects(time),
                         (where + ", scale label " + QTest::toString(label.rect)).constData());
            }
        } else {
            QCOMPARE(value.right(), double(lane.width() - CrosshairReadout::kEdgeMargin));
        }
        // On the axes: the time on the bottom edge, and where the lane
        // leaves room, each centred on its line. Only a scale label beside
        // the time keeps it from the right edge.
        QCOMPARE(time.bottom(), double(lane.height() - CrosshairReadout::kEdgeMargin));
        if (qstrcmp(pointer.where, "at the right edge") == 0) {
            bool labelBeside = false;
            for (const SpectrogramOverlayImage &label : item.m_freqGrid.images) {
                labelBeside = labelBeside || label.rect.bottom() > time.top() - 4.0;
            }
            if (!scaleShown || !labelBeside) {
                QCOMPARE(time.right(), static_cast<double>(lane.width() - CrosshairReadout::kEdgeMargin));
            }
        }
        if (qstrcmp(pointer.where, "mid-plot") == 0) {
            QVERIFY2(std::abs(value.center().y() - 60.0) <= 1.0, where.constData());
            QVERIFY2(std::abs(time.center().x() - 150.0) <= 1.0, where.constData());
        }
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutFitsShortLanes_data() {
    QTest::addColumn<int>("laneHeight");
    QTest::addColumn<double>("scale");
    QTest::addColumn<bool>("scaleShown");
    // Eight lanes of the pane at its 220 px minimum are 27 px; six are 36.
    for (const int laneHeight : {27, 31, 36}) {
        for (const double scale : {1.0, 1.5, 2.0}) {
            for (const bool scaleShown : {false, true}) {
                QTest::addRow("%d px, %gx%s", laneHeight, scale,
                              scaleShown ? ", frequency scale" : "")
                    << laneHeight << scale << scaleShown;
            }
        }
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutFitsShortLanes() {
    QFETCH(int, laneHeight);
    QFETCH(double, scale);
    QFETCH(bool, scaleShown);
    SpectrogramItem item;
    feedReadoutFixture(item);
    item.setGridEnabled(scaleShown);
    // The lowest lane's label and its Mute and Solo buttons, as PlotLayer
    // reports them.
    const QRectF laneHead(4.0, 3.0, 82.0, 26.0);
    item.setLaneHeadBounds(laneHead);
    const QSize lane(600, laneHeight);
    const QRectF laneRect(QPointF(0.0, 0.0), QSizeF(lane));
    const double bottom = laneHeight - 0.5;
    const double middle = laneHeight * 0.5;
    const struct {
        const char *where;
        QPointF pointer;
    } cases[] = {
        {"in the bottom right corner", {599.5, bottom}},
        {"at the right edge", {599.5, middle}},
        {"in the top right corner", {599.5, 0.0}},
        {"near the right edge", {560.0, bottom}},
        {"at the bottom edge", {300.0, bottom}},
        {"in the bottom left corner", {0.0, bottom}},
    };
    for (const auto &pointer : cases) {
        layOutReadout(item, lane, scale, pointer.pointer);
        const QVector<SpectrogramOverlayImage> plates = readoutPlatesOf(item.m_crosshair);
        QVERIFY2(plates.size() == 2, pointer.where);
        const QRectF value = plates[0].rect;
        const QRectF time = plates[1].rect;
        const QByteArray where = QByteArray(pointer.where) + ": value "
            + QTest::toString(value) + ", time " + QTest::toString(time);
        // Both readable: inside the lane, apart, and clear of its head.
        QVERIFY2(laneRect.contains(value) && laneRect.contains(time), where.constData());
        QVERIFY2(!value.intersects(time), where.constData());
        QVERIFY2(!time.intersects(laneHead) && !value.intersects(laneHead), where.constData());
        QCOMPARE(time.bottom(), double(laneHeight - CrosshairReadout::kEdgeMargin));
        for (const SpectrogramOverlayImage &label : item.m_freqGrid.images) {
            QVERIFY2(!label.rect.intersects(value) && !label.rect.intersects(time),
                     (where + ", scale label " + QTest::toString(label.rect)).constData());
        }
    }
}

void SpectrogramSmokeTest::crosshairReadoutPlatesFollowThePointerSmoothly_data() {
    QTest::addColumn<int>("height");
    QTest::addColumn<bool>("scaleShown");
    for (const int height : {27, 36, 120, 220}) {
        for (const bool scaleShown : {false, true}) {
            QTest::addRow("%d px%s", height, scaleShown ? ", frequency scale" : "")
                << height << scaleShown;
        }
    }
}

void SpectrogramSmokeTest::crosshairReadoutPlatesFollowThePointerSmoothly() {
    // Each plate follows its own line: a pointer moving a pixel moves a
    // plate a pixel at most, and the plates never meet, in short lanes too.
    QFETCH(int, height);
    QFETCH(bool, scaleShown);
    constexpr int width = 600;
    const QSize value(66, 22);
    const QSize time(36, 22);
    const QRect laneHead(4, 3, 82, 26);
    CrosshairReadout::RightScale scale;
    if (scaleShown) {
        scale.width = 48;
        scale.reachesBottom = true;
    }
    const QRect lane(0, 0, width, height);
    const QRect scaleColumn(width - scale.width, 0, scale.width, height);
    QRect lastValue;
    QRect lastTime;
    const auto check = [&](int x, int y, bool steppingX) {
        const auto [valueRect, timeRect] = CrosshairReadout::plateRects(
            width, height, x, y, value, time, QSizeF(), scale, laneHead);
        const QByteArray where = QByteArray("pointer at ") + QByteArray::number(x) + ", "
            + QByteArray::number(y) + ": value " + QTest::toString(QRectF(valueRect))
            + ", time " + QTest::toString(QRectF(timeRect));
        if (!(lane.contains(valueRect) && lane.contains(timeRect))
            || valueRect.intersects(timeRect) || timeRect.intersects(laneHead)
            || (scaleShown && (valueRect.intersects(scaleColumn)
                               || timeRect.intersects(scaleColumn)))) {
            QTest::qFail(where.constData(), __FILE__, __LINE__);
            return false;
        }
        if (!lastValue.isNull()) {
            const int valueMove = std::abs(valueRect.left() - lastValue.left())
                + std::abs(valueRect.top() - lastValue.top());
            const int timeMove = std::abs(timeRect.left() - lastTime.left())
                + std::abs(timeRect.top() - lastTime.top());
            // Along x only the time moves; along y only the value.
            if (valueMove > (steppingX ? 0 : 1) || timeMove > (steppingX ? 1 : 0)) {
                QTest::qFail(("jumps at " + where).constData(), __FILE__, __LINE__);
                return false;
            }
        }
        lastValue = valueRect;
        lastTime = timeRect;
        return true;
    };
    for (const int y : {height - 1, height / 2, 0}) {
        lastValue = QRect();
        for (int x = 0; x < width; ++x) {
            if (!check(x, y, true)) return;
        }
        for (int x = width - 1; x >= 0; --x) {
            if (!check(x, y, true)) return;
        }
    }
    for (const int x : {width - 1, width - 40, width / 2, 0}) {
        lastValue = QRect();
        for (int y = 0; y < height; ++y) {
            if (!check(x, y, false)) return;
        }
    }
}

void SpectrogramSmokeTest::paneMessagesKeepOffTheLaneSeams_data() {
    QTest::addColumn<int>("lanes");
    QTest::addColumn<int>("height");
    QTest::addColumn<bool>("plate");
    QTest::newRow("one lane") << 1 << 431 << false;
    QTest::newRow("stereo") << 2 << 431 << false;
    QTest::newRow("5.1") << 6 << 431 << false;
    QTest::newRow("7.1, lanes shorter than the message") << 8 << 205 << true;
}

// The pane's messages, Analysing… and a file that ends early, are in a lane:
// centred on the plot, stereo's seam, and every even count's, ran between
// the warning and its link (H26). Where the lane is shorter than the
// message, it is on an opaque plate that the seams go under.
void SpectrogramSmokeTest::paneMessagesKeepOffTheLaneSeams() {
    QFETCH(int, lanes);
    QFETCH(int, height);
    QFETCH(bool, plate);
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    QQuickWindow window;
    window.resize(640, height);
    auto *harness = qobject_cast<QQuickItem *>(root.data());
    QVERIFY(harness != nullptr);
    harness->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *layer = harness->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QObject *bridge = harness->findChild<QObject *>(QStringLiteral("testBridge"));
    QVERIFY(layer != nullptr && bridge != nullptr);
    layer->setHeight(height);
    QVERIFY(layer->setProperty("laneCount", lanes));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(lanes)));
    const auto rectIn = [layer](QQuickItem *item) {
        return item->mapRectToItem(layer, QRectF(0, 0, item->width(), item->height()));
    };
    // Whether `rect` is within one lane, clear of every seam's row.
    const auto inALane = [&](const QRectF &rect) {
        for (int lane = 0; lane < lanes; ++lane) {
            const double top = lane > 0 ? std::round(lane * double(height) / lanes) + 1 : 0.0;
            const double bottom = lane + 1 < lanes ? std::round((lane + 1) * double(height) / lanes) : height;
            if (rect.top() >= top && rect.bottom() <= bottom) {
                return true;
            }
        }
        return false;
    };
    // In its lane, or, where it is not, on its plate.
    const auto check = [&](const char *name, const char *plateName, bool plated) {
        QQuickItem *message = itemsNamed(layer, QString::fromLatin1(name)).value(0);
        QQuickItem *backing = itemsNamed(layer, QString::fromLatin1(plateName)).value(0);
        QVERIFY(message != nullptr && backing != nullptr);
        QTRY_VERIFY(message->isVisible());
        const QRectF rect = rectIn(message);
        QVERIFY(rect.top() >= 0 && rect.bottom() <= height);
        QCOMPARE(rect.top(), std::round(rect.top()));
        QCOMPARE(backing->isVisible(), plated || !inALane(rect));
        if (backing->isVisible()) {
            const QRectF behind = rectIn(backing);
            QVERIFY(behind.contains(rect));
            QCOMPARE(backing->property("color").value<QColor>().alpha(), 255);
        } else {
            QVERIFY2(inALane(rect), qPrintable(QStringLiteral("%1 at %2 to %3")
                                                  .arg(QString::fromLatin1(name))
                                                  .arg(rect.top())
                                                  .arg(rect.bottom())));
            QVERIFY(!backing->isVisible());
        }
    };

    QVERIFY(layer->setProperty("analysing", true));
    // One line fits each of these lanes.
    check("plotAnalysingText", "plotAnalysingPlate", false);

    QVERIFY(bridge->setProperty("waveformCoverageSeconds", 32.7));
    QVERIFY(bridge->setProperty("waveformEndsEarly", true));
    QVERIFY(layer->setProperty("markerX", 200.0));
    check("plotEndsEarlyColumn", "plotEndsEarlyPlate", plate);
    // Across the part after the cut.
    QQuickItem *column = itemsNamed(layer, QStringLiteral("plotEndsEarlyColumn")).value(0);
    const QRectF rect = rectIn(column);
    QVERIFY(std::abs((rect.left() + rect.right()) / 2 - (201 + layer->width()) / 2) <= 1.0);
}

void SpectrogramSmokeTest::waveformEndsEarlyNoticeIsCentredPastTheCut_data() {
    QTest::addColumn<int>("lanes");
    QTest::addColumn<int>("height");
    QTest::newRow("one lane") << 1 << 431;
    QTest::newRow("stereo") << 2 << 431;
    QTest::newRow("5.1") << 6 << 431;
    QTest::newRow("7.1, lanes shorter than the message") << 8 << 205;
}

// The waveform draws nothing past a cut, seams neither, so a file that ends
// early has its notice centred on the whole height of the bare part after
// the cut, with no plate: in the messages' lane it floated in the upper
// quarter of a stereo pane over nothing (H29). The spectrogram, whose seams
// run on past the cut, keeps it in the lane.
void SpectrogramSmokeTest::waveformEndsEarlyNoticeIsCentredPastTheCut() {
    QFETCH(int, lanes);
    QFETCH(int, height);
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    QQuickWindow window;
    window.resize(640, height);
    auto *harness = qobject_cast<QQuickItem *>(root.data());
    QVERIFY(harness != nullptr);
    harness->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *layer = harness->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QObject *bridge = harness->findChild<QObject *>(QStringLiteral("testBridge"));
    QVERIFY(layer != nullptr && bridge != nullptr);
    layer->setHeight(height);
    QVERIFY(layer->setProperty("laneCount", lanes));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(lanes)));
    QVERIFY(layer->setProperty("visualizationMode", 1));
    QVERIFY(bridge->setProperty("waveformCoverageSeconds", 32.7));
    QVERIFY(bridge->setProperty("waveformEndsEarly", true));
    QVERIFY(layer->setProperty("markerX", 200.0));
    QQuickItem *column = itemsNamed(layer, QStringLiteral("plotEndsEarlyColumn")).value(0);
    QQuickItem *plate = itemsNamed(layer, QStringLiteral("plotEndsEarlyPlate")).value(0);
    QVERIFY(column != nullptr && plate != nullptr);
    QTRY_VERIFY(column->isVisible());
    const auto rectIn = [layer](QQuickItem *item) {
        return item->mapRectToItem(layer, QRectF(0, 0, item->width(), item->height()));
    };

    // Centred on the plot's height and across the part after the cut, on
    // whole pixels, with nothing behind it.
    QRectF rect = rectIn(column);
    QCOMPARE(rect.top(), std::round(rect.top()));
    QVERIFY2(std::abs(rect.center().y() - height / 2.0) <= 0.5,
             qPrintable(QStringLiteral("%1 to %2 in %3").arg(rect.top()).arg(rect.bottom()).arg(height)));
    QVERIFY(std::abs(rect.center().x() - (201 + layer->width()) / 2) <= 1.0);
    QVERIFY(!plate->isVisible());

    // On the spectrogram, back in the messages' lane.
    QVERIFY(layer->setProperty("visualizationMode", 0));
    QVariant laneY;
    QVERIFY(QMetaObject::invokeMethod(layer, "messageY", Q_RETURN_ARG(QVariant, laneY),
                                      Q_ARG(QVariant, column->height())));
    rect = rectIn(column);
    QCOMPARE(rect.top(), laneY.toReal());
    QCOMPARE(plate->isVisible(), lanes == 8);
}

void SpectrogramSmokeTest::laneHeadIsOnePlate_data() {
    QTest::addColumn<int>("lanes");
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("height");
    QTest::newRow("stereo") << 2 << 10.0 << 431;
    QTest::newRow("5.1") << 6 << 10.0 << 431;
    QTest::newRow("7.1") << 8 << 10.0 << 431;
    QTest::newRow("5.1, tall lanes") << 6 << 10.0 << 960;
    QTest::newRow("stereo, 24 pt") << 2 << 24.0 << 900;
    QTest::newRow("5.1, 24 pt") << 6 << 24.0 << 431;
    QTest::newRow("7.1, 24 pt, lanes shorter than the plate") << 8 << 24.0 << 205;
}

// A track of more than one channel shown as one lane, its channels mixed,
// names that lane "Mixed" (unnamed, its one trace read as one channel's or
// a mono file's): on the lane heads' plate, in their place, with no Mute
// or Solo, which are a channel's, also with the pointer on the lane. A mono
// track's one lane and the lanes per channel keep their own labels.
void SpectrogramSmokeTest::mixedLaneIsNamed() {
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    QQuickWindow window;
    window.resize(640, 431);
    auto *harness = qobject_cast<QQuickItem *>(root.data());
    QVERIFY(harness != nullptr);
    harness->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *layer = harness->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QObject *bridge = harness->findChild<QObject *>(QStringLiteral("testBridge"));
    QVERIFY(layer != nullptr && bridge != nullptr);
    const auto rectIn = [layer](QQuickItem *item) {
        return item->mapRectToItem(layer, QRectF(0, 0, item->width(), item->height()));
    };
    const auto part = [](QQuickItem *head, const char *name) {
        return itemsNamed(head, QString::fromLatin1(name)).value(0);
    };
    const auto shownHeads = [layer]() { return visibleItemsNamed(layer, QStringLiteral("plotLaneHead")); };

    // A mono track's one lane, named by its channel: where a lane's label is.
    QVERIFY(bridge->setProperty("currentTrackChannels", 1));
    QVERIFY(layer->setProperty("laneCount", 1));
    QVERIFY(layer->setProperty("laneLabels", QStringList{QStringLiteral("M")}));
    QTRY_COMPARE(shownHeads().size(), 1);
    QVERIFY(!window.grabWindow().isNull());
    const QRectF monoChip = rectIn(part(shownHeads().first(), "plotLaneLabel"));
    QCOMPARE(part(shownHeads().first(), "plotLaneLabel")->property("text").toString(), QStringLiteral("M"));

    // Mixed, a mono track's lane has no name.
    QVERIFY(layer->setProperty("laneLabels", QStringList{QString()}));
    QTRY_VERIFY(shownHeads().isEmpty());
    QVERIFY(!layer->property("mixedLane").toBool());

    // Mixed, a stereo or a 5.1 track's lane is "Mixed", at the lane heads'
    // inset, with no buttons.
    for (const int channels : {2, 6}) {
        QVERIFY(bridge->setProperty("currentTrackChannels", channels));
        QTRY_COMPARE(shownHeads().size(), 1);
        QQuickItem *head = shownHeads().first();
        QVERIFY(layer->property("mixedLane").toBool());
        QQuickItem *chip = part(head, "plotLaneLabel");
        QCOMPARE(chip->property("text").toString(), QStringLiteral("Mixed"));
        QVERIFY(!window.grabWindow().isNull());
        QCOMPARE(rectIn(chip).topLeft(), monoChip.topLeft());
        QCOMPARE(rectIn(chip).height(), monoChip.height());
        QVERIFY(rectIn(chip).width() > monoChip.width());
        QVERIFY(!part(head, "plotLaneButtons")->isVisible());
        QVERIFY(itemsNamed(head, QStringLiteral("plotLaneMuteButton")).value(0) == nullptr
                || !itemsNamed(head, QStringLiteral("plotLaneMuteButton")).first()->isVisible());
        QVERIFY(layer->setProperty("hoveredLane", 0));
        QVERIFY(!window.grabWindow().isNull());
        QVERIFY(!part(head, "plotLaneButtons")->isVisible());
        QVERIFY(layer->setProperty("hoveredLane", -1));
    }

    // Per channel, each lane keeps its channel's label.
    QVERIFY(layer->setProperty("laneCount", 2));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(2)));
    QTRY_COMPARE(shownHeads().size(), 2);
    QVERIFY(!layer->property("mixedLane").toBool());
    QCOMPARE(part(shownHeads().at(0), "plotLaneLabel")->property("text").toString(), QStringLiteral("L"));
    QCOMPARE(part(shownHeads().at(1), "plotLaneLabel")->property("text").toString(), QStringLiteral("R"));
}

// A lane's head is one plate: the label's cell, a divider, then Mute and
// Solo, of one height (a label's chip 20 px tall beside a plate of buttons
// 32 px tall read as two stickers), the cell as wide in every lane, for the
// widest label, so that M and S are at one x in them all. At rest the
// label's chip has the cell's place and keeps it as the plate shows; at
// 24 pt it is no taller than it is wide. The buttons are no smaller than
// the compact ones were, 20 px with the default font.
void SpectrogramSmokeTest::laneHeadIsOnePlate() {
    QFETCH(int, lanes);
    QFETCH(qreal, pointSize);
    QFETCH(int, height);
    const ScopedApplicationFont font(pointSize);
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    QQuickWindow window;
    window.resize(640, height);
    auto *harness = qobject_cast<QQuickItem *>(root.data());
    QVERIFY(harness != nullptr);
    harness->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *layer = harness->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QVERIFY(layer != nullptr);
    layer->setHeight(height);
    QVERIFY(layer->setProperty("laneCount", lanes));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(lanes)));
    const QList<QQuickItem *> heads = itemsNamed(layer, QStringLiteral("plotLaneHead"));
    QCOMPARE(heads.size(), lanes);
    const auto rectIn = [layer](QQuickItem *item) {
        return item->mapRectToItem(layer, QRectF(0, 0, item->width(), item->height()));
    };
    const auto part = [](QQuickItem *head, const char *name) {
        return itemsNamed(head, QString::fromLatin1(name)).value(0);
    };
    // At rest, then each lane's plate shown: nothing of the label moves.
    QList<QRectF> chips;
    QList<QRectF> letters;
    QVERIFY(QTest::qWaitFor([&]() { return part(heads.first(), "plotLaneButtons")->opacity() == 0.0; }));
    // A frame lays the plates' rows out.
    QVERIFY(!window.grabWindow().isNull());
    for (QQuickItem *head : heads) {
        QQuickItem *chip = part(head, "plotLaneLabel");
        QVERIFY(chip != nullptr && chip->isVisible() && chip->opacity() == 1.0);
        // At rest the head's backing is the chip's shape, in its place.
        QVERIFY(chip->property("bare").toBool());
        QCOMPARE(rectIn(part(head, "plotLaneBackingFill")), rectIn(chip));
        chips.push_back(rectIn(chip));
        letters.push_back(rectIn(part(head, "plotPlateLabel")));
    }
    for (int lane = 0; lane < lanes; ++lane) {
        QCOMPARE(chips.at(lane).left(), chips.first().left());
        QCOMPARE(chips.at(lane).width(), chips.first().width());
        QVERIFY2(chips.at(lane).width() >= chips.at(lane).height(),
                 qPrintable(QStringLiteral("a chip %1 by %2").arg(chips.at(lane).width()).arg(chips.at(lane).height())));
        // Clear of the lane under it.
        if (lane + 1 < lanes) {
            QVERIFY2(chips.at(lane).bottom() <= chips.at(lane + 1).top(),
                     qPrintable(QStringLiteral("lane %1's chip to %2").arg(lane).arg(chips.at(lane).bottom())));
        }
        QVERIFY(chips.at(lane).top() >= 0.0 && chips.at(lane).bottom() <= height);
        // In its lane's corner, as far from the top as from the side
        // (centred in the plate's height, it sat 6 px lower than in, H26).
        const qreal laneTop = lane > 0 ? std::round(lane * double(height) / lanes) + 1 : 0.0;
        const qreal laneHeight = (lane + 1 < lanes ? std::round((lane + 1) * double(height) / lanes) : height) - laneTop;
        if (laneHeight >= heads.at(lane)->height() + 5) {
            QCOMPARE(chips.at(lane).top() - laneTop, chips.at(lane).left());
        }
    }
    QObject *bridge = harness->findChild<QObject *>(QStringLiteral("testBridge"));
    QVERIFY(bridge != nullptr);
    QVERIFY(bridge->setProperty("channelButtonsVisibility", 2));
    const qreal lane = std::floor((height - (lanes - 1)) / double(lanes));
    qreal muteLeft = -1;
    for (int index = 0; index < lanes; ++index) {
        QQuickItem *head = heads.at(index);
        QQuickItem *plate = part(head, "plotLaneButtons");
        QTRY_COMPARE(plate->opacity(), 1.0);
        QVERIFY(!window.grabWindow().isNull());
        QQuickItem *chip = part(head, "plotLaneLabel");
        const QRectF plateRect = rectIn(plate);
        const QRectF mute = rectIn(part(head, "plotLaneMuteButton"));
        const QRectF solo = rectIn(part(head, "plotLaneSoloButton"));
        const QRectF divider = rectIn(part(plate, "plotPlateDivider"));
        // One plate: the label's cell in it, the head's backing grown to
        // it, and the buttons after the divider.
        QCOMPARE(rectIn(chip), chips.at(index));
        QCOMPARE(rectIn(part(head, "plotPlateLabel")), letters.at(index));
        QCOMPARE(rectIn(part(head, "plotLaneBackingFill")), plateRect);
        // The chip as far from the plate's left as from its top where the
        // plate is in the lane, and as far again from the divider.
        const qreal room = chips.at(index).left() - plateRect.left();
        QVERIFY(room >= 0.0);
        if (lane >= plateRect.height() + 5) {
            QCOMPARE(room, chips.at(index).top() - plateRect.top());
        }
        QCOMPARE(divider.width(), 1.0);
        QCOMPARE(divider.left(), chips.at(index).right() + room);
        QVERIFY(mute.left() > divider.right() && solo.left() > mute.right() && solo.right() < plateRect.right());
        QVERIFY(plateRect.contains(mute) && plateRect.contains(solo));
        QCOMPARE(mute.center().y(), plateRect.center().y());
        QCOMPARE(solo.center().y(), plateRect.center().y());
        QCOMPARE(divider.center().y(), plateRect.center().y());
        if (lane >= plateRect.height() + 5) {
            QVERIFY2(std::abs(chips.at(index).center().y() - plateRect.center().y()) <= 0.5,
                     qPrintable(QStringLiteral("chip centre %1, plate centre %2")
                                    .arg(chips.at(index).center().y()).arg(plateRect.center().y())));
        }
        QVERIFY(plateRect.top() >= 0.0 && plateRect.bottom() <= std::max<qreal>(height, plateRect.height()));
        QVERIFY2(mute.height() >= 20.0, qPrintable(QString::number(mute.height())));
        QCOMPARE(plateRect.height(), mute.height() + 8);
        muteLeft = index == 0 ? mute.left() : muteLeft;
        QCOMPARE(mute.left(), muteLeft);
    }
}

// The label's chip and the plate of Mute and Solo are one shape, the
// head's backing, at every frame of the plate's reveal and of its going:
// with a fill and an edge each, the chip cross-fading into the plate, its
// middle frames showed the chip's box nested in the plate's.
void SpectrogramSmokeTest::laneHeadRevealsAsOneShape() {
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    QQuickWindow window;
    window.resize(640, 431);
    auto *harness = qobject_cast<QQuickItem *>(root.data());
    QVERIFY(harness != nullptr);
    harness->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *layer = harness->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QObject *bridge = harness->findChild<QObject *>(QStringLiteral("testBridge"));
    QVERIFY(layer != nullptr && bridge != nullptr);
    QVERIFY(layer->setProperty("laneCount", 2));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(2)));
    QQuickItem *head = itemsNamed(layer, QStringLiteral("plotLaneHead")).value(0);
    QVERIFY(head != nullptr);
    QQuickItem *chip = itemsNamed(head, QStringLiteral("plotLaneLabel")).value(0);
    QQuickItem *plate = itemsNamed(head, QStringLiteral("plotLaneButtons")).value(0);
    QQuickItem *backing = itemsNamed(head, QStringLiteral("plotLaneBackingFill")).value(0);
    QVERIFY(chip != nullptr && plate != nullptr && backing != nullptr);
    QVERIFY(!window.grabWindow().isNull());
    const auto rectIn = [head](QQuickItem *item) {
        return item->mapRectToItem(head, QRectF(0, 0, item->width(), item->height()));
    };
    const QRectF chipRect = rectIn(chip);
    const QRectF plateRect = rectIn(plate);
    QVERIFY(plateRect.contains(chipRect) && plateRect != chipRect);
    // Every fill or edge drawn in the head that shows: the backing's alone.
    const auto shapesShown = [&]() {
        int shown = 0;
        for (const QString &name : {QStringLiteral("plotPlateFill"), QStringLiteral("plotPlateEdge"),
                                    QStringLiteral("plotLaneBackingFill")}) {
            for (QQuickItem *item : itemsNamed(head, name)) {
                shown += item->isVisible() && item->opacity() > 0.0 ? 1 : 0;
            }
        }
        return shown;
    };
    QCOMPARE(rectIn(backing), chipRect);
    QCOMPARE(shapesShown(), 1);
    // Each frame, the one shape between the chip's and the plate's, as far
    // from the chip as the plate has come (the head's plateProgress), not
    // either of them while the plate fades.
    const auto towardsPlate = [&](qreal progress) {
        const auto mix = [progress](qreal chip, qreal plate) { return chip + (plate - chip) * progress; };
        return QRectF(QPointF(mix(chipRect.left(), plateRect.left()), mix(chipRect.top(), plateRect.top())),
                      QPointF(mix(chipRect.right(), plateRect.right()), mix(chipRect.bottom(), plateRect.bottom())));
    };
    const auto near = [](const QRectF &a, const QRectF &b) {
        return std::abs(a.left() - b.left()) <= 0.5 && std::abs(a.top() - b.top()) <= 0.5
            && std::abs(a.right() - b.right()) <= 0.5 && std::abs(a.bottom() - b.bottom()) <= 0.5;
    };
    const auto followTo = [&](qreal level) {
        int frames = 0;
        QElapsedTimer started;
        started.start();
        while (plate->opacity() != level && started.elapsed() < 5'000) {
            QTest::qWait(4);
            QVERIFY(!window.grabWindow().isNull());
            const QRectF shape = rectIn(backing);
            QCOMPARE(shapesShown(), 1);
            const qreal progress = head->property("plateProgress").toReal();
            QVERIFY2(shape.contains(chipRect) && plateRect.contains(shape) && near(shape, towardsPlate(progress)),
                     qPrintable(QStringLiteral("%1,%2 %3x%4 at %5").arg(shape.x()).arg(shape.y())
                                    .arg(shape.width()).arg(shape.height()).arg(progress)));
            frames += plate->opacity() > 0.0 && plate->opacity() < 1.0 ? 1 : 0;
        }
        QCOMPARE(plate->opacity(), level);
        // The change is animated, so some frames are of its middle.
        QVERIFY2(frames > 0, "no frame of the change");
    };
    QVERIFY(bridge->setProperty("channelButtonsVisibility", 2));
    followTo(1.0);
    QCOMPARE(rectIn(backing), plateRect);
    QVERIFY(bridge->setProperty("channelButtonsVisibility", 1));
    followTo(0.0);
    QCOMPARE(rectIn(backing), chipRect);
    QCOMPARE(shapesShown(), 1);
}

// The playhead in the centred view starts a track at the plot's left edge
// and threaded through every lane's plate, eight in 7.1, for about a
// second. Each head's plate fill and edge thin to 75 % while the playhead
// crosses what of it shows, the label's chip or the whole plate, within
// 6 px; a head with a checked Mute or Solo, or under the pointer, keeps its
// fill whole. The label never dims: the whole head at 35 % dropped every
// lane's letter to 2.76:1 at each track's start.
void SpectrogramSmokeTest::laneHeadPlatesThinWhileThePlayheadCrossesThem() {
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    QQuickWindow window;
    window.resize(640, 431);
    auto *harness = qobject_cast<QQuickItem *>(root.data());
    QVERIFY(harness != nullptr);
    harness->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *layer = harness->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QObject *bridge = harness->findChild<QObject *>(QStringLiteral("testBridge"));
    QObject *plot = harness->findChild<QObject *>(QStringLiteral("testPlot"));
    QVERIFY(layer != nullptr && bridge != nullptr && plot != nullptr);
    constexpr int lanes = 8;
    QVERIFY(layer->setProperty("laneCount", lanes));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(lanes)));
    const QList<QQuickItem *> heads = itemsNamed(layer, QStringLiteral("plotLaneHead"));
    QCOMPARE(heads.size(), lanes);
    const auto rectIn = [layer](QQuickItem *item) {
        return item->mapRectToItem(layer, QRectF(0, 0, item->width(), item->height()));
    };
    // An item's opacity as drawn: its own times its parents' up to the layer.
    const auto drawnOpacity = [layer](QQuickItem *item) {
        qreal level = 1.0;
        for (QQuickItem *at = item; at != nullptr && at != layer; at = at->parentItem()) {
            level *= at->opacity();
        }
        return level;
    };
    // What shows of each head's backing, its chip or its plate, and of its
    // letter.
    const auto fills = [&]() {
        QList<qreal> levels;
        for (QQuickItem *head : heads) {
            levels.push_back(drawnOpacity(itemsNamed(head, QStringLiteral("plotLaneBackingFill")).value(0)));
        }
        return levels;
    };
    const auto lettersWhole = [&]() {
        for (QQuickItem *head : heads) {
            QQuickItem *letter = itemsNamed(head, QStringLiteral("plotPlateLabel")).value(0);
            if (letter == nullptr || drawnOpacity(letter) != 1.0) {
                return false;
            }
        }
        return true;
    };
    const QList<qreal> whole(lanes, 1.0);
    // No playhead on the plot: whole.
    QVERIFY(std::isnan(layer->property("playheadX").toReal()));
    QCOMPARE(fills(), whole);
    QVERIFY(lettersWhole());
    // The playhead over the label's chips, 10 s across the plot.
    QVERIFY(layer->setProperty("playheadPlot", QVariant::fromValue(plot)));
    const QRectF chip = rectIn(itemsNamed(heads.first(), QStringLiteral("plotLaneLabel")).value(0));
    const qreal plotWidth = layer->property("plotWidth").toReal();
    const auto playheadAt = [&](qreal x) {
        QVERIFY(layer->setProperty("playheadSeconds", x / plotWidth * 10.0));
        QCOMPARE(layer->property("playheadX").toReal(), x);
    };
    playheadAt(chip.center().x());
    const QList<qreal> thinned(lanes, 0.75);
    QTRY_COMPARE(fills(), thinned);
    // The letters stay whole, at every frame of the change too.
    QVERIFY(lettersWhole());
    for (QQuickItem *head : heads) {
        QCOMPARE(head->opacity(), 1.0);
    }
    playheadAt(chip.right() + 8);
    QVERIFY(lettersWhole());
    QTRY_COMPARE(fills(), whole);
    // Within 6 px of the chip, and past that.
    playheadAt(chip.right() + 6);
    QTRY_COMPARE(fills(), thinned);
    playheadAt(chip.right() + 8);
    QTRY_COMPARE(fills(), whole);
    // A checked Mute keeps its head's fill whole, its plate shown.
    playheadAt(chip.center().x());
    QTRY_COMPARE(fills(), thinned);
    QVERIFY(bridge->setProperty("mutedChannels", QVariantList{false, false, true}));
    QTRY_COMPARE(fills().at(2), 1.0);
    QCOMPARE(fills().at(1), 0.75);
    QVERIFY(lettersWhole());
    QVERIFY(bridge->setProperty("mutedChannels", QVariantList{}));
    QTRY_COMPARE(fills(), thinned);
    // Where the plates show, past the chip and over the buttons: the
    // plates thin, and their M and S do not.
    QQuickItem *plate = itemsNamed(heads.first(), QStringLiteral("plotLaneButtons")).value(0);
    QVERIFY(plate != nullptr);
    QQuickItem *plateFill = itemsNamed(heads.first(), QStringLiteral("plotLaneBackingFill")).value(0);
    QVERIFY(plateFill != nullptr);
    const qreal overButtons = rectIn(plate).right() - 4;
    QVERIFY(overButtons > chip.right() + 8);
    playheadAt(overButtons);
    QTRY_COMPARE(fills(), whole);
    QVERIFY(bridge->setProperty("channelButtonsVisibility", 2));
    QTRY_COMPARE(plate->opacity(), 1.0);
    QTRY_COMPARE(plateFill->opacity(), 0.75);
    QQuickItem *mute = itemsNamed(heads.first(), QStringLiteral("plotLaneMuteButton")).value(0);
    QVERIFY(mute != nullptr);
    QCOMPARE(drawnOpacity(mute), 1.0);
    // Past the plot's half, where the centred view holds it: whole.
    playheadAt(plotWidth / 2);
    QTRY_COMPARE(plateFill->opacity(), 1.0);
    // A view away from the position, or the rolling spectrogram, draws no
    // playhead: none thins the plates.
    playheadAt(chip.center().x());
    QTRY_COMPARE(plateFill->opacity(), 0.75);
    QVERIFY(plot->setProperty("visibleStartSeconds", 1.0));
    QVERIFY(std::isnan(layer->property("playheadX").toReal()));
    QTRY_COMPARE(plateFill->opacity(), 1.0);
    QVERIFY(plot->setProperty("visibleStartSeconds", 0.0));
    QTRY_COMPARE(plateFill->opacity(), 0.75);
    QVERIFY(plot->setProperty("displayMode", 0));
    QVERIFY(std::isnan(layer->property("playheadX").toReal()));
    QTRY_COMPARE(plateFill->opacity(), 1.0);
    QVERIFY(lettersWhole());
}

void SpectrogramSmokeTest::laneLabelLettersStayClearOfThePlayhead_data() {
    QTest::addColumn<int>("mode");
    QTest::addColumn<int>("lanes");
    QTest::newRow("spectrogram, stereo") << 0 << 2;
    QTest::newRow("spectrogram, 7.1") << 0 << 8;
    QTest::newRow("waveform, stereo") << 1 << 2;
}

// Through a lane head's thinned plate the playhead's line ran through the
// channel's letter and joined its strokes, at each track's start in the
// centred view. While the playhead crosses the letters, or comes within
// the head's margin of them, they stand on an opaque backing of the plate's
// colour, 2 px around their box and inside the chip: as drawn, no pixel of
// the playhead shows inside it, at any x across it, and the playhead still
// shows through the chip over and under it. The letter never dims, and the
// backing goes once the playhead has passed.
void SpectrogramSmokeTest::laneLabelLettersStayClearOfThePlayhead() {
    QFETCH(int, mode);
    QFETCH(int, lanes);
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    QQuickWindow window;
    window.resize(640, 431);
    auto *harness = qobject_cast<QQuickItem *>(root.data());
    QVERIFY(harness != nullptr);
    harness->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *layer = harness->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QObject *plot = harness->findChild<QObject *>(QStringLiteral("testPlot"));
    auto *floor = harness->findChild<QQuickItem *>(QStringLiteral("testFloor"));
    auto *playhead = harness->findChild<QQuickItem *>(QStringLiteral("testPlayhead"));
    QVERIFY(layer != nullptr && plot != nullptr && floor != nullptr && playhead != nullptr);
    QVERIFY(layer->setProperty("visualizationMode", mode));
    QVERIFY(layer->setProperty("laneCount", lanes));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(lanes)));
    QVERIFY(layer->setProperty("playheadPlot", QVariant::fromValue(plot)));
    QObject *colors = qvariant_cast<QObject *>(layer->property("plotColors"));
    QVERIFY(colors != nullptr);
    // The plot's floor under the layer, and its playhead in the plot's text
    // colour, which is light on the spectrogram and dark on a light view.
    QVERIFY(floor->setProperty("color", colors->property("plotBg")));
    QVERIFY(playhead->setProperty("color", colors->property("plotText")));
    floor->setVisible(true);
    const QList<QQuickItem *> heads = itemsNamed(layer, QStringLiteral("plotLaneHead"));
    QCOMPARE(heads.size(), lanes);
    const auto rectIn = [layer](QQuickItem *item, const QRectF &rect) {
        return item->mapRectToItem(layer, rect);
    };
    const qreal plotWidth = layer->property("plotWidth").toReal();
    const auto playheadAt = [&](qreal x) {
        QVERIFY(layer->setProperty("playheadSeconds", x / plotWidth * 10.0));
        QCOMPARE(layer->property("playheadX").toReal(), x);
        playhead->setX(x);
    };
    const qreal margin = heads.first()->property("crossingMargin").toReal();
    QVERIFY(margin >= 2.0);

    for (QQuickItem *head : heads) {
        QQuickItem *label = itemsNamed(head, QStringLiteral("plotLaneLabel")).value(0);
        QVERIFY(label != nullptr);
        QQuickItem *backing = itemsNamed(label, QStringLiteral("plotPlateGlyphBacking")).value(0);
        QQuickItem *letter = itemsNamed(label, QStringLiteral("plotPlateLabel")).value(0);
        QVERIFY(backing != nullptr && letter != nullptr);
        const auto chipRect = [&]() { return rectIn(label, QRectF(0, 0, label->width(), label->height())); };
        const auto boxRect = [&]() { return rectIn(label, label->property("glyphBackingRect").toRectF()); };
        const QString name = label->property("text").toString();
        // Around the letters, on whole pixels, inside the chip, once the
        // chip has laid its letters out.
        const auto boxProblem = [&]() -> QString {
            const QRectF chip = chipRect();
            const QRectF box = boxRect();
            const QRectF text = rectIn(letter, QRectF(0, 0, letter->width(), letter->height()));
            // (The text's own box is a little wider than its letters.)
            if (chip.contains(box) && box.left() <= text.left() - 1.0 && box.right() >= text.right() + 1.0
                && box == QRectF(box.toAlignedRect()) && box.height() >= 8 && box.height() < chip.height()) {
                return {};
            }
            return QStringLiteral("%1: %2,%3 %4x%5 in a chip %6,%7 %8x%9, letters %10 to %11")
                .arg(name).arg(box.x()).arg(box.y()).arg(box.width()).arg(box.height())
                .arg(chip.x()).arg(chip.y()).arg(chip.width()).arg(chip.height())
                .arg(text.left()).arg(text.right());
        };
        QTRY_VERIFY2(boxProblem().isEmpty(), qPrintable(boxProblem()));
        const QRectF chip = chipRect();
        const QRectF box = boxRect();

        // Away from the letters: no backing.
        playheadAt(std::floor(box.right() + margin + 2));
        QVERIFY2(!backing->isVisible(), qPrintable(name));
        playheadAt(std::floor(plotWidth / 2));
        QVERIFY(!backing->isVisible());

        // At every column from the margin before the box to the margin
        // after it: the backing shows, in the frame the playhead is there,
        // and inside it the grab is the same with the playhead drawn and
        // without it.
        const QRect inside = box.toAlignedRect();
        int through = 0;
        for (int x = static_cast<int>(std::ceil(box.left() - margin)); x <= static_cast<int>(std::floor(box.right() + margin)); ++x) {
            playheadAt(x);
            QVERIFY2(backing->isVisible(), qPrintable(QStringLiteral("%1 at %2").arg(name).arg(x)));
            QCOMPARE(backing->mapRectToItem(layer, QRectF(0, 0, backing->width(), backing->height())), box);
            QCOMPARE(letter->opacity(), 1.0);
            playhead->setVisible(false);
            const QImage bare = window.grabWindow();
            playhead->setVisible(true);
            const QImage drawn = window.grabWindow();
            playhead->setVisible(false);
            QVERIFY(!bare.isNull() && bare.size() == drawn.size());
            for (int y = inside.top(); y <= inside.bottom(); ++y) {
                for (int column = inside.left(); column <= inside.right(); ++column) {
                    QVERIFY2(bare.pixel(column, y) == drawn.pixel(column, y),
                             qPrintable(QStringLiteral("%1: the playhead at %2 shows at %3,%4 in the letters' backing")
                                            .arg(name).arg(x).arg(column).arg(y)));
                }
            }
            // Through the chip over and under the backing, where it is in
            // the chip's columns, and on the plot above the chip.
            if (x >= inside.left() && x <= inside.right()) {
                const int over = static_cast<int>(std::floor(chip.top())) + 1;
                const int under = static_cast<int>(std::ceil(chip.bottom())) - 2;
                QVERIFY(over < inside.top() && under > inside.bottom());
                QVERIFY2(bare.pixel(x, over) != drawn.pixel(x, over) && bare.pixel(x, under) != drawn.pixel(x, under),
                         qPrintable(QStringLiteral("%1: the playhead at %2 does not show through the chip").arg(name).arg(x)));
                ++through;
            }
        }
        QVERIFY2(through >= 8, qPrintable(QString::number(through)));
        playheadAt(std::floor(plotWidth / 2));
        QVERIFY(!backing->isVisible());
    }
}

void SpectrogramSmokeTest::laneButtonsRestQuieterThanTheLabel_data() {
    QTest::addColumn<int>("mode");
    QTest::newRow("spectrogram") << 0;
    QTest::newRow("waveform") << 1;
}

// On a lane's plate the channel's letter and the M and S stood in one ink,
// three letters of a row ("L M S"). Off, Mute and Solo are in the plot's
// secondary text colour, still 4.5:1 on the plate, and the label in the
// text colour; under the pointer a button's letter comes to the text
// colour, and checked it is the checked glyph on its fill, as before.
void SpectrogramSmokeTest::laneButtonsRestQuieterThanTheLabel() {
    QFETCH(int, mode);
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    QQuickWindow window;
    window.resize(640, 431);
    auto *harness = qobject_cast<QQuickItem *>(root.data());
    QVERIFY(harness != nullptr);
    harness->setParentItem(window.contentItem());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *layer = harness->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QVERIFY(layer != nullptr);
    QVERIFY(layer->setProperty("visualizationMode", mode));
    QVERIFY(layer->setProperty("laneCount", 2));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(2)));
    QObject *colors = qvariant_cast<QObject *>(layer->property("plotColors"));
    QVERIFY(colors != nullptr);
    // As 8-bit ARGB: the same colour read from a binding and from a token
    // differs in QColor's own representation.
    const auto colorOf = [](QObject *object, const char *name) {
        return QColor::fromRgba(object->property(name).value<QColor>().rgba());
    };
    const QColor text = colorOf(colors, "plotText");
    const QColor quiet = colorOf(colors, "plotTextSecondary");
    QVERIFY(text != quiet);
    const QList<QQuickItem *> heads = itemsNamed(layer, QStringLiteral("plotLaneHead"));
    QCOMPARE(heads.size(), 2);
    QQuickItem *head = heads.first();
    QQuickItem *mute = itemsNamed(head, QStringLiteral("plotLaneMuteButton")).value(0);
    QQuickItem *solo = itemsNamed(head, QStringLiteral("plotLaneSoloButton")).value(0);
    QQuickItem *label = itemsNamed(head, QStringLiteral("plotLaneLabel")).value(0);
    QVERIFY(mute != nullptr && solo != nullptr && label != nullptr);
    QQuickItem *labelText = itemsNamed(label, QStringLiteral("plotPlateLabel")).value(0);
    QQuickItem *muteLetter = itemsNamed(mute, QStringLiteral("plotToolButtonGlyph")).value(0);
    QQuickItem *soloLetter = itemsNamed(solo, QStringLiteral("plotToolButtonGlyph")).value(0);
    QVERIFY(labelText != nullptr && muteLetter != nullptr && soloLetter != nullptr);

    // At rest: the label whole, the buttons a step under it, both whole
    // items (no opacity over the letter, which the plate's fade has).
    QCOMPARE(colorOf(labelText, "color"), text);
    for (QQuickItem *letter : {muteLetter, soloLetter}) {
        QCOMPARE(colorOf(letter, "color"), quiet);
        QCOMPARE(letter->opacity(), 1.0);
    }
    // Still text on the plate: 4.5:1 on it, drawn over the plot's floor.
    const QColor floor = colorOf(colors, "plotBg");
    const QColor plate = drawnOver(colorOf(colors, "plotPlate"),
                                                 QColor(floor.red(), floor.green(), floor.blue()));
    const QColor quietDrawn = drawnOver(quiet, plate);
    const qreal quietStep = contrastRatio(quietDrawn, plate);
    const qreal textStep = contrastRatio(drawnOver(text, plate), plate);
    QVERIFY2(quietStep >= 4.5 && quietStep < textStep,
             qPrintable(QStringLiteral("quiet %1:1, text %2:1").arg(quietStep).arg(textStep)));

    // Under the pointer the button's letter is the text's; the other's
    // stays quiet.
    SteppedAnimationDriver animations;
    QVERIFY(layer->setProperty("hoveredLane", 0));
    QTest::mouseMove(&window, QPoint(2, window.height() - 2));
    QTest::mouseMove(&window, mute->mapToScene(QPointF(mute->width() / 2, mute->height() / 2)).toPoint());
    QTRY_VERIFY(mute->property("hovered").toBool());
    (void)animations.step(1000);
    QCOMPARE(colorOf(muteLetter, "color"), text);
    QCOMPARE(colorOf(soloLetter, "color"), quiet);
    QTest::mouseMove(&window, QPoint(2, window.height() - 2));
    QTRY_VERIFY(!mute->property("hovered").toBool());
    (void)animations.step(1000);
    QCOMPARE(colorOf(muteLetter, "color"), quiet);

    // Checked: the checked glyph on its fill, whatever the pointer does.
    QVERIFY(head->setProperty("muted", true));
    QTRY_COMPARE(colorOf(muteLetter, "color"), colorOf(colors, "checkedGlyph"));
    QCOMPARE(colorOf(soloLetter, "color"), quiet);
    QVERIFY(head->setProperty("muted", false));
    QTRY_COMPARE(colorOf(muteLetter, "color"), quiet);

    // The mode switch's buttons are segments, with their own steps.
    for (QQuickItem *button : itemsNamed(layer, QStringLiteral("visualizationModeButton0"))) {
        QVERIFY(!button->property("quietAtRest").toBool());
    }
}

void SpectrogramSmokeTest::laneHeadsAreOneSizeInAPane_data() {
    QTest::addColumn<int>("lanes");
    QTest::newRow("stereo") << 2;
    QTest::newRow("5.1") << 6;
    QTest::newRow("7.1") << 8;
}

// A pane's lane heads are one size, at each height either side of where they
// turn compact: the lanes' heights differ by a pixel with their rounding,
// and lane by lane 5.1 at 431 px had a full head in L's 72 px lane over
// five compact ones in lanes of 71.
void SpectrogramSmokeTest::laneHeadsAreOneSizeInAPane() {
    QFETCH(int, lanes);
    QQmlApplicationEngine engine;
    QString error;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, kPlotLayerHarness, baseUrl, &error));
    QVERIFY2(root != nullptr, qPrintable(error));
    auto *layer = root->findChild<QQuickItem *>(QStringLiteral("plotLayer"));
    QVERIFY(layer != nullptr);
    QVERIFY(layer->setProperty("laneCount", lanes));
    QVERIFY(layer->setProperty("laneLabels", plotLaneLabels(lanes)));
    const int threshold = qRound(layer->property("compactLaneHeight").toReal());
    QVERIFY(threshold > 0);
    int compactPanes = 0;
    int fullPanes = 0;
    // Every height of the pane around where its lanes reach the threshold.
    for (int height = lanes * (threshold - 2); height <= lanes * (threshold + 3); ++height) {
        layer->setHeight(height);
        QList<QQuickItem *> heads = itemsNamed(layer, QStringLiteral("plotLaneHead"));
        QCOMPARE(heads.size(), lanes);
        qreal shortest = height;
        for (int lane = 0; lane < lanes; ++lane) {
            // PlotLanes' lanes, a 1 px seam between them.
            const int top = lane > 0 ? qRound(double(lane) * height / lanes) + 1 : 0;
            const int bottom = lane + 1 < lanes ? qRound(double(lane + 1) * height / lanes) : height;
            shortest = std::min<qreal>(shortest, bottom - top);
        }
        const bool compact = shortest < threshold;
        for (QQuickItem *head : heads) {
            QVERIFY2(head->property("compact").toBool() == compact,
                     qPrintable(QStringLiteral("lane %1 of %2 in %3 px: compact %4")
                                    .arg(head->property("channelIndex").toInt()).arg(lanes).arg(height)
                                    .arg(head->property("compact").toBool())));
            QCOMPARE(head->height(), heads.first()->height());
        }
        ++(compact ? compactPanes : fullPanes);
    }
    QVERIFY(compactPanes > 0 && fullPanes > 0);
}

void SpectrogramSmokeTest::crosshairReadoutLeavesAPlateOutInNarrowPlots_data() {
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("height");
    QTest::addColumn<int>("valueWidth");
    QTest::addColumn<bool>("scaleShown");
    for (int width = 120; width <= 240; width += 10) {
        for (const int height : {27, 31, 36}) {
            for (const int valueWidth : {66, 100}) {
                for (const bool scaleShown : {false, true}) {
                    QTest::addRow("%dx%d, value %d px%s", width, height, valueWidth,
                                  scaleShown ? ", frequency scale" : "")
                        << width << height << valueWidth << scaleShown;
                }
            }
        }
    }
}

void SpectrogramSmokeTest::crosshairReadoutLeavesAPlateOutInNarrowPlots() {
    // A lane too narrow for the lane head, the value and the time side by
    // side leaves a plate out rather than overlap them: the value, where the
    // time fits right of the head, and the time too where it doesn't. Which
    // plates show doesn't depend on the pointer, and those that show follow
    // it smoothly.
    QFETCH(int, width);
    QFETCH(int, height);
    QFETCH(int, valueWidth);
    QFETCH(bool, scaleShown);
    const QSize value(valueWidth, 22);
    const QSize time(40, 22);
    // The lowest lane's label and buttons at x = 4 to 86, down the lane.
    const QRect laneHead(4, 3, 83, 26);
    CrosshairReadout::RightScale scale;
    if (scaleShown) {
        scale.width = 48;
        scale.reachesBottom = true;
    }
    const QRect lane(0, 0, width, height);
    const QRect scaleColumn(width - scale.width, 0, scale.width, height);
    // Right of the head, and left of the scale or the plot's right edge.
    const int timeRoom = (scaleShown ? width - scale.width - CrosshairReadout::kGap
                                     : width - CrosshairReadout::kEdgeMargin)
        - (laneHead.right() + 1 + CrosshairReadout::kGap);
    const bool timeFits = timeRoom >= time.width();
    const int valueRight = scaleShown ? width - scale.width - CrosshairReadout::kGap
                                      : width - CrosshairReadout::kEdgeMargin;
    const bool bothFit = valueRight - value.width() - CrosshairReadout::kGap
            - (laneHead.right() + 1 + CrosshairReadout::kGap)
        >= time.width();

    bool started = false;
    bool hasValue = false;
    bool hasTime = false;
    QRect lastValue;
    QRect lastTime;
    const auto check = [&](int x, int y, bool steppingX) {
        const auto [valueRect, timeRect] = CrosshairReadout::plateRects(
            width, height, x, y, value, time, QSizeF(), scale, laneHead);
        const QByteArray where = QByteArray("pointer at ") + QByteArray::number(x) + ", "
            + QByteArray::number(y) + ": value " + QTest::toString(QRectF(valueRect))
            + ", time " + QTest::toString(QRectF(timeRect));
        const auto clear = [&](const QRect &plate) {
            return !plate.isValid()
                || (lane.contains(plate) && !plate.intersects(laneHead)
                    && !(scaleShown && plate.intersects(scaleColumn)));
        };
        if (!clear(valueRect) || !clear(timeRect)
            || (valueRect.isValid() && valueRect.intersects(timeRect))) {
            QTest::qFail(where.constData(), __FILE__, __LINE__);
            return false;
        }
        // The same plates wherever the pointer is: the time where it fits,
        // and the value beside it where both do.
        if (!started) {
            started = true;
            hasValue = valueRect.isValid();
            hasTime = timeRect.isValid();
            if (hasTime != timeFits || (timeFits && hasValue != bothFit)) {
                QTest::qFail(("plates shown at " + where).constData(), __FILE__, __LINE__);
                return false;
            }
        } else if (valueRect.isValid() != hasValue || timeRect.isValid() != hasTime) {
            QTest::qFail(("a plate comes or goes at " + where).constData(), __FILE__, __LINE__);
            return false;
        }
        if (!lastValue.isNull() || !lastTime.isNull()) {
            const int valueMove = std::abs(valueRect.left() - lastValue.left())
                + std::abs(valueRect.top() - lastValue.top());
            const int timeMove = std::abs(timeRect.left() - lastTime.left())
                + std::abs(timeRect.top() - lastTime.top());
            if (valueMove > (steppingX ? 0 : 1) || timeMove > (steppingX ? 1 : 0)) {
                QTest::qFail(("jumps at " + where).constData(), __FILE__, __LINE__);
                return false;
            }
        }
        lastValue = valueRect;
        lastTime = timeRect;
        return true;
    };
    for (const int y : {height - 1, height / 2, 0}) {
        lastValue = lastTime = QRect();
        for (int x = 0; x < width; ++x) {
            if (!check(x, y, true)) return;
        }
        for (int x = width - 1; x >= 0; --x) {
            if (!check(x, y, true)) return;
        }
    }
    for (const int x : {width - 1, width - 40, width / 2, 0}) {
        lastValue = lastTime = QRect();
        for (int y = 0; y < height; ++y) {
            if (!check(x, y, false)) return;
        }
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutStaysReadableInNarrowLanes_data() {
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("laneHeight");
    QTest::addColumn<double>("scale");
    QTest::addColumn<bool>("scaleShown");
    for (const int width : {160, 200, 240}) {
        for (const int laneHeight : {27, 36}) {
            for (const double scale : {1.0, 2.0}) {
                for (const bool scaleShown : {false, true}) {
                    QTest::addRow("%dx%d, %gx%s", width, laneHeight, scale,
                                  scaleShown ? ", frequency scale" : "")
                        << width << laneHeight << scale << scaleShown;
                }
            }
        }
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutStaysReadableInNarrowLanes() {
    // The lowest lane of a narrow pane, as a small windowed viewer of a 5.1
    // or 7.1 track has it: the plates never meet each other, the lane head
    // or the scale, and never leave the lane, as the pointer moves along the
    // bottom edge and through the middle a pixel at a time.
    QFETCH(int, width);
    QFETCH(int, laneHeight);
    QFETCH(double, scale);
    QFETCH(bool, scaleShown);
    SpectrogramItem item;
    feedReadoutFixture(item);
    item.setGridEnabled(scaleShown);
    const QRectF laneHead(4.0, 3.0, 82.0, 26.0);
    item.setLaneHeadBounds(laneHead);
    const QSize lane(width, laneHeight);
    const QRectF laneRect(QPointF(0.0, 0.0), QSizeF(lane));
    for (const double y : {laneHeight - 0.5, laneHeight * 0.5}) {
        bool started = false;
        bool hasValue = false;
        bool hasTime = false;
        QRectF lastValue;
        QRectF lastTime;
        for (int step = 0; step < width; ++step) {
            const double x = step + 0.5;
            layOutReadout(item, lane, scale, QPointF(x, y));
            QRectF value;
            QRectF time;
            QStringList texts;
            for (const SpectrogramOverlayImage &plate : readoutPlatesOf(item.m_crosshair)) {
                // The time is the plate with minutes and seconds.
                (plate.text.contains(QLatin1Char(':')) ? time : value) = plate.rect;
                texts.push_back(plate.text);
            }
            const QByteArray where = QByteArray("pointer at ") + QByteArray::number(x) + ", "
                + QByteArray::number(y) + ": value " + QTest::toString(value) + ", time "
                + QTest::toString(time);
            QCOMPARE(item.m_crosshairLaidOutReadout, texts.join(QLatin1Char('\n')));
            for (const QRectF &plate : {value, time}) {
                if (plate.isNull()) continue;
                QVERIFY2(laneRect.contains(plate), where.constData());
                QVERIFY2(!plate.intersects(laneHead), where.constData());
                for (const SpectrogramOverlayImage &label : item.m_freqGrid.images) {
                    QVERIFY2(!label.rect.intersects(plate),
                             (where + ", scale label " + QTest::toString(label.rect)).constData());
                }
            }
            QVERIFY2(value.isNull() || time.isNull() || !value.intersects(time),
                     where.constData());
            // Without the scale, 200 px leave the time room right of the head.
            if (width >= 200 && !scaleShown) {
                QVERIFY2(!time.isNull(), where.constData());
            }
            // No plate comes or goes, the value stays, and the time moves a
            // pixel at most.
            if (!started) {
                started = true;
                hasValue = !value.isNull();
                hasTime = !time.isNull();
            } else {
                QVERIFY2(value.isNull() != hasValue && time.isNull() != hasTime,
                         where.constData());
                QVERIFY2(value == lastValue, where.constData());
                QVERIFY2(std::abs(time.left() - lastTime.left()) <= 1.0, where.constData());
            }
            lastValue = value;
            lastTime = time;
        }
    }

    // The example of #494: a 200 px lane 27 px tall, its head at x = 4 to 86,
    // a value plate 100 px wide and a time plate 40: the value is left out.
    const auto [value, time] = CrosshairReadout::plateRects(
        200, 27, 199, 26, QSize(100, 22), QSize(40, 22), QSizeF(),
        CrosshairReadout::RightScale(), QRect(4, 3, 83, 24));
    QVERIFY(value.isNull());
    QCOMPARE(time, QRect(156, 1, 40, 22));
    // At 120 px neither fits right of the head: both are left out.
    const auto [narrowValue, narrowTime] = CrosshairReadout::plateRects(
        120, 27, 60, 26, QSize(100, 22), QSize(40, 22), QSizeF(),
        CrosshairReadout::RightScale(), QRect(4, 3, 83, 24));
    QVERIFY(narrowValue.isNull() && narrowTime.isNull());
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutKeepsItsPlatesAsTheLevelChanges() {
    // Across audio whose level changes from column to column, the readout
    // shows the same plates wherever the pointer is: whether the value fits
    // beside the time goes by the widest frequency and level, not by the
    // text under the pointer. Narrow lanes around the width where the value
    // stops fitting, as in a small windowed viewer of a 7.1 track.
    SpectrogramItem item;
    item.setSampleRateHz(48'000);
    item.setCrosshairEnabled(true);
    constexpr int bins = 4'097;
    constexpr int columns = 400;
    // Silence, −150, −75 and −3 dB in turn: 1..255 span −150..0 dB.
    constexpr unsigned char levels[] = {0, 1, 128, 250};
    QByteArray data(bins * columns, '\0');
    for (int column = 0; column < columns; ++column) {
        std::fill_n(data.data() + column * bins, bins,
                    static_cast<char>(levels[column % std::size(levels)]));
    }
    item.feedPrecomputedChunk(data, bins, 0, columns, 0, 1'000, 48'000, 1'024, false, true, 1,
                              false);
    const QRectF laneHead(4.0, 3.0, 82.0, 26.0);
    item.setLaneHeadBounds(laneHead);
    constexpr int laneHeight = 27;
    bool valueShown = false;
    bool valueLeftOut = false;
    for (const double scale : {1.0, 2.0}) {
        for (int width = 196; width <= 264; width += 4) {
            const QSize lane(width, laneHeight);
            const QRectF laneRect(QPointF(0.0, 0.0), QSizeF(lane));
            bool started = false;
            bool hasValue = false;
            bool hasTime = false;
            QSet<QString> values;
            for (int step = 0; step < width; ++step) {
                const QPointF pointer(step + 0.5, laneHeight * 0.5);
                layOutReadout(item, lane, scale, pointer);
                QRectF value;
                QRectF time;
                for (const SpectrogramOverlayImage &plate : readoutPlatesOf(item.m_crosshair)) {
                    if (plate.text.contains(QLatin1Char(':'))) {
                        time = plate.rect;
                    } else {
                        value = plate.rect;
                        values.insert(plate.text);
                    }
                }
                const QByteArray where = QByteArray::number(width) + " px at "
                    + QByteArray::number(scale) + "x, pointer at "
                    + QByteArray::number(pointer.x()) + ": value " + QTest::toString(value)
                    + ", time " + QTest::toString(time) + ", readout "
                    + item.m_crosshairLaidOutReadout.toUtf8();
                for (const QRectF &plate : {value, time}) {
                    if (plate.isNull()) continue;
                    QVERIFY2(laneRect.contains(plate) && !plate.intersects(laneHead),
                             where.constData());
                }
                QVERIFY2(value.isNull() || time.isNull() || !value.intersects(time),
                         where.constData());
                if (!started) {
                    started = true;
                    hasValue = !value.isNull();
                    hasTime = !time.isNull();
                } else {
                    QVERIFY2(value.isNull() != hasValue && time.isNull() != hasTime,
                             ("a plate comes or goes at " + where).constData());
                }
            }
            QVERIFY2(hasTime, QByteArray::number(width).constData());
            if (hasValue) {
                // The level under the pointer changed as it moved.
                QVERIFY2(values.size() >= 3, QByteArray::number(width).constData());
                valueShown = true;
            } else {
                valueLeftOut = true;
            }
        }
    }
    // The widths reach both sides of where the value stops fitting.
    QVERIFY(valueShown && valueLeftOut);
}

void SpectrogramSmokeTest::crosshairReadoutTextIsTheSmallTextOfTheDesign() {
    // The readout's text is the design's small text, as the lane labels':
    // 12 px at the default 10 pt font, never under 11 px, and larger with
    // a larger font; its plates are a lane label's, padded and as tall at
    // either size, and as far in from the edge (they had 3 px around the
    // text and were 2 px from the edge).
    const QFont applicationFont = QGuiApplication::font();
    const auto restoreFont = qScopeGuard([&] { QGuiApplication::setFont(applicationFont); });
    const auto readoutAt = [](qreal points) {
        QFont font = QGuiApplication::font();
        font.setPointSizeF(points);
        QGuiApplication::setFont(font);
        return CrosshairReadout::font();
    };
    const CrosshairReadout::Colors colors{Qt::black, Qt::white, Qt::transparent};
    const CrosshairReadout::Colors edged{Qt::black, Qt::white, QColor(255, 255, 255, 36)};
    const QString time = QStringLiteral("1:23.4");
    // The plate for the time, checked against a lane label's in the font.
    const auto plateAsTheLabels = [&](const QFont &readout, QSize &plate) {
        QQmlEngine engine;
        QString errorText;
        const QUrl base = QUrl::fromLocalFile(
            QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
        QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import "components" as Components

ApplicationWindow {
    id: window
    font: Qt.application.font
    property real labelHeight: label.labelHeight
    property real labelPadding: tokens.scaledSize(6)

    Components.UiPalette { id: tokens; windowRoot: window }
    Components.PlotPlate {
        id: label
        uiPalette: tokens
        plotColors: tokens.spectrogramPlot
        text: "L"
    }
}
)QML"), base, &errorText));
        QVERIFY2(root != nullptr, qPrintable(errorText));
        const QFontMetrics metrics(readout);
        const int textWidth = metrics.horizontalAdvance(time);
        plate = CrosshairReadout::plateSize(textWidth, metrics, colors);
        const int padding = qRound(root->property("labelPadding").toReal());
        QCOMPARE(plate.width(), textWidth + 2 * padding);
        QVERIFY2(std::abs(plate.height() - root->property("labelHeight").toReal()) <= 1.0,
                 qPrintable(QStringLiteral("%1 tall, a label %2")
                                .arg(plate.height()).arg(root->property("labelHeight").toReal())));
        // The fill 5 px from the plot's edges, as the plates' (plateInset).
        const QSize withEdge = CrosshairReadout::plateSize(textWidth, metrics, edged);
        const auto [value, below] = CrosshairReadout::plateRects(1200, 300, 600, 150, withEdge, withEdge);
        QCOMPARE(1200 - (value.right() + 1) + 1, 5);
        QCOMPARE(300 - (below.bottom() + 1) + 1, 5);
        // On their axes: centred on their lines.
        QCOMPARE(value.top(), 150 - withEdge.height() / 2);
        QCOMPARE(below.left(), 600 - withEdge.width() / 2);
    };
    const QFont atDefault = readoutAt(10.0);
    QCOMPARE(atDefault.pixelSize(), 12);
    QCOMPARE(atDefault.family(), QGuiApplication::font().family());
    QSize defaultPlate;
    plateAsTheLabels(atDefault, defaultPlate);
    if (QTest::currentTestFailed()) {
        return;
    }
    QCOMPARE(defaultPlate.height(), 20);
    const QFont atLarge = readoutAt(24.0);
    QCOMPARE(atLarge.pixelSize(), 29);
    QSize largePlate;
    plateAsTheLabels(atLarge, largePlate);
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY(largePlate.width() > defaultPlate.width() && largePlate.height() > defaultPlate.height());
    // A larger plate still goes in the plot's bottom-right corner, inside it.
    const auto [value, timeRect] =
        CrosshairReadout::plateRects(400, 200, 399, 199, largePlate, largePlate);
    for (const QRect &plate : {value, timeRect}) {
        QVERIFY(plate.isValid());
        QVERIFY(QRect(0, 0, 400, 200).contains(plate));
    }
}

void SpectrogramSmokeTest::crosshairReadoutAndScaleFollowTheTextScale() {
    // In a viewer over the whole screen the plot's text is on its strip's
    // type scale, 1.2 times the window's, as its lane heads' are: the
    // readout's text 14 px for 12, its padding and plate a lane label's at
    // that scale, and the scale's labels with them (they were the window's
    // 12 px under the strip's 16 px). A change lays the overlays out again,
    // not the columns.
    const QFont applicationFont = QGuiApplication::font();
    const auto restoreFont = qScopeGuard([&] { QGuiApplication::setFont(applicationFont); });
    const auto setPoints = [](qreal points) {
        QFont font = QGuiApplication::font();
        font.setPointSizeF(points);
        QGuiApplication::setFont(font);
    };
    const CrosshairReadout::Colors colors{Qt::black, Qt::white, Qt::transparent};
    // A lane label's height at `textScale` (PlotPlate.labelHeight).
    const auto labelHeightAt = [](qreal textScale, qreal &height) {
        QQmlEngine engine;
        QString errorText;
        const QUrl base = QUrl::fromLocalFile(
            QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
        QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import "components" as Components

ApplicationWindow {
    id: window
    font: Qt.application.font
    property alias textScale: label.textScale
    property real labelHeight: label.labelHeight

    Components.UiPalette { id: tokens; windowRoot: window }
    Components.PlotPlate {
        id: label
        uiPalette: tokens
        plotColors: tokens.spectrogramPlot
        text: "L"
    }
}
)QML"), base, &errorText));
        QVERIFY2(root != nullptr, qPrintable(errorText));
        QVERIFY(root->setProperty("textScale", textScale));
        height = root->property("labelHeight").toReal();
    };
    const QString time = QStringLiteral("1:23.4");
    for (const qreal points : {10.0, 16.0, 24.0}) {
        setPoints(points);
        const QByteArray where = QByteArray::number(points) + " pt";
        const QFont window = CrosshairReadout::font();
        const QFont screen = CrosshairReadout::font(1.2);
        QCOMPARE(screen.pixelSize(), static_cast<int>(std::lround(points * 0.9 * 1.2 * 96.0 / 72.0)));
        QVERIFY2(screen.pixelSize() > window.pixelSize(), where.constData());
        if (points == 10.0) {
            QCOMPARE(window.pixelSize(), 12);
            QCOMPARE(screen.pixelSize(), 14);
            QCOMPARE(CrosshairReadout::padding(), 6);
            QCOMPARE(CrosshairReadout::padding(1.2), 7);
        }
        QVERIFY2(CrosshairReadout::padding(1.2) > CrosshairReadout::padding(), where.constData());
        // As tall as a lane label at the scale, which only past the 20 px
        // the smallest has grows with it; at a larger font, where its line
        // is taller than a label's capitals and their room, its line.
        const QFontMetrics metrics(screen);
        const QSize plate = CrosshairReadout::plateSize(
            metrics.horizontalAdvance(time), metrics, colors, 1.2);
        QCOMPARE(plate.width(), metrics.horizontalAdvance(time) + 2 * CrosshairReadout::padding(1.2));
        QCOMPARE(plate.height(), CrosshairReadout::plateHeight(metrics.height(), 1.2));
        qreal labelHeight = 0.0;
        labelHeightAt(1.2, labelHeight);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY2(std::abs(plate.height() - std::max<qreal>(labelHeight, metrics.height())) <= 1.0,
                 qPrintable(QStringLiteral("%1 pt: %2 tall, a label %3, the line %4")
                                .arg(points).arg(plate.height()).arg(labelHeight).arg(metrics.height())));
        if (points == 10.0) {
            QCOMPARE(qreal(plate.height()), labelHeight);
        }
        const QFontMetrics windowMetrics(window);
        const int windowHeight = CrosshairReadout::plateHeight(windowMetrics.height());
        if (points == 10.0) {
            QCOMPARE(windowHeight, 20);
            QVERIFY(plate.height() >= windowHeight);
        } else {
            QVERIFY2(plate.height() > windowHeight, where.constData());
        }
    }
    QGuiApplication::setFont(applicationFont);

    SpectrogramItem item;
    feedReadoutFixture(item);
    item.setGridEnabled(true);
    // The first lane's, which has the time scale.
    item.setShowTimeLabels(true);
    QCOMPARE(item.textScale(), 1.0);
    QSignalSpy changed(&item, &SpectrogramItem::textScaleChanged);
    const QSize lane(400, 160);
    struct Layout {
        QVector<SpectrogramOverlayImage> frequencies;
        QVector<SpectrogramOverlayImage> times;
        QVector<SpectrogramOverlayImage> plates;
    };
    const auto layOut = [&item, &lane]() {
        layOutReadout(item, lane, 1.0, QPointF(200.0, 80.0));
        QMutexLocker lock(&item.m_stateMutex);
        // Wide enough for a label 240 px from the next.
        item.updateTimeGridOverlayLocked(2'000, lane.height(), 0, 0, false,
                                         kReadoutColumnsPerSecond, 0.0);
        Layout layout;
        layout.frequencies = item.m_freqGrid.images;
        layout.times = item.m_timeGrid.images;
        for (const SpectrogramOverlayImage &image : item.m_crosshair.images) {
            if (image.kind == SpectrogramOverlayImage::ReadoutPlate) {
                layout.plates.push_back(image);
            }
        }
        return layout;
    };
    const Layout atWindow = layOut();
    QVERIFY(!atWindow.frequencies.isEmpty());
    QVERIFY(!atWindow.times.isEmpty());
    QCOMPARE(atWindow.plates.size(), 2);

    // The change lays out the scale and the readout again, and keeps the
    // canvas the columns are drawn in.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_canvasDirty = false;
        item.m_precomputedCanvasDirty = false;
        item.m_freqGridDirty = false;
        item.m_timeGridDirty = false;
        item.m_crosshairDirty = false;
    }
    item.setTextScale(1.2);
    QCOMPARE(changed.count(), 1);
    QCOMPARE(item.textScale(), 1.2);
    item.setTextScale(1.2);
    QCOMPARE(changed.count(), 1);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_freqGridDirty);
        QVERIFY(item.m_timeGridDirty);
        QVERIFY(item.m_crosshairDirty);
        QVERIFY(!item.m_canvasDirty);
        QVERIFY(!item.m_precomputedCanvasDirty);
    }
    const Layout atScreen = layOut();
    QCOMPARE(atScreen.plates.size(), 2);

    // The scale's labels in its text at 1.2 times the window's.
    QFont scaleFont = QGuiApplication::font();
    const qreal points = scaleFont.pointSizeF() > 0.0 ? scaleFont.pointSizeF() : scaleFont.pixelSize() * 0.75;
    scaleFont.setPointSizeF(points * 0.9 * 1.2);
    const QFontMetrics scaleMetrics(scaleFont);
    const auto checkLabels = [&](const QVector<SpectrogramOverlayImage> &labels,
                                 const QVector<SpectrogramOverlayImage> &windowLabels) {
        QVERIFY(!labels.isEmpty());
        for (const SpectrogramOverlayImage &label : labels) {
            QCOMPARE(label.rect.height(), static_cast<qreal>(scaleMetrics.height() + 2));
            QCOMPARE(label.rect.width(), static_cast<qreal>(scaleMetrics.horizontalAdvance(label.text) + 2));
            QVERIFY2(label.rect.height() > windowLabels.first().rect.height(), qPrintable(label.text));
            // Its texture is not the window's.
            for (const SpectrogramOverlayImage &windowLabel : windowLabels) {
                QVERIFY(label.key != windowLabel.key);
            }
        }
    };
    checkLabels(atScreen.frequencies, atWindow.frequencies);
    checkLabels(atScreen.times, atWindow.times);
    // The readout's plates in its text at the scale.
    const QFontMetrics readoutMetrics(CrosshairReadout::font(1.2));
    for (int index = 0; index < 2; ++index) {
        const SpectrogramOverlayImage &plate = atScreen.plates[index];
        QCOMPARE(plate.text, atWindow.plates[index].text);
        QCOMPARE(plate.rect.size().toSize(),
                 CrosshairReadout::plateSize(readoutMetrics.horizontalAdvance(plate.text), readoutMetrics,
                                             item.m_readoutColors, 1.2));
        QVERIFY(plate.rect.width() > atWindow.plates[index].rect.width());
        QVERIFY(plate.key != atWindow.plates[index].key);
    }
    // Back at the window's, the window's again.
    item.setTextScale(1.0);
    const Layout again = layOut();
    QCOMPARE(again.frequencies.first().rect, atWindow.frequencies.first().rect);
    QCOMPARE(again.times.first().rect, atWindow.times.first().rect);
    QCOMPARE(again.plates.first().rect, atWindow.plates.first().rect);
    QCOMPARE(again.plates.first().key, atWindow.plates.first().key);
}

void SpectrogramSmokeTest::crosshairReadoutWidestWidthsFollowTheFont() {
    // The readout's font takes its family and style from the application's,
    // which can change while the app runs: the widest frequency and level
    // the spectrogram and the waveform measured are measured again in it.
    const QFont applicationFont = QGuiApplication::font();
    const auto restoreFont = qScopeGuard([&] { QGuiApplication::setFont(applicationFont); });
    SpectrogramItem spectrogram;
    feedReadoutFixture(spectrogram);
    WaveformEditorItem waveform;
    const auto widest = [](SpectrogramItem &spectrogram, WaveformEditorItem &waveform) {
        QMutexLocker spectrogramLock(&spectrogram.m_stateMutex);
        QMutexLocker waveformLock(&waveform.m_stateMutex);
        return std::pair(spectrogram.crosshairWidestValueWidthLocked(),
                         waveform.crosshairWidestLevelWidthLocked());
    };
    const auto before = widest(spectrogram, waveform);
    QVERIFY(before.first > 0 && before.second > 0);
    QCOMPARE(widest(spectrogram, waveform), before);

    // Another family, its letters 2 px further apart.
    QFont font(QFontDatabase::systemFont(QFontDatabase::FixedFont).family());
    font.setLetterSpacing(QFont::AbsoluteSpacing, 2.0);
    QGuiApplication::setFont(font);
    QCOMPARE(CrosshairReadout::font().letterSpacing(), 2.0);
    const auto after = widest(spectrogram, waveform);
    QVERIFY2(after.first > before.first && after.second > before.second,
             qPrintable(QStringLiteral("before %1, %2; after %3, %4")
                            .arg(before.first).arg(before.second)
                            .arg(after.first).arg(after.second)));
    // As items that never measured in the old font measure them.
    SpectrogramItem freshSpectrogram;
    feedReadoutFixture(freshSpectrogram);
    WaveformEditorItem freshWaveform;
    QCOMPARE(after, widest(freshSpectrogram, freshWaveform));

    // And back.
    QGuiApplication::setFont(applicationFont);
    QCOMPARE(widest(spectrogram, waveform), before);
}

void SpectrogramSmokeTest::spectrogramOverlayImagesFollowTheApplicationFont() {
    // The scale's labels and the readout's plates are drawn in the
    // application's font, which can change while the app runs (#747). A
    // change lays them out again and draws each in the new font, even where
    // its text stays: a label or plate kept the texture of its text in the
    // old font, at the old font's size, on a rect laid out for the new one.
    const QFont applicationFont = QGuiApplication::font();
    const auto restoreFont = qScopeGuard([&] { QGuiApplication::setFont(applicationFont); });
    QQuickWindow window;
    window.resize(400, 300);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    item.setWidth(400);
    item.setHeight(300);
    item.setDisplayMode(1);
    item.setPlaying(false);
    item.setGridEnabled(true);
    item.setShowTimeLabels(true);
    item.setCrosshairEnabled(true);
    constexpr int bins = 64;
    constexpr int columns = 2'000;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x50'), bins, 0, columns,
        0, columns, 48000, 1024, true, true, 1, false, 1);
    setTestPosition(item, 10.0);
    QHoverEvent hover(QEvent::HoverEnter, QPointF(200.0, 150.0), QPointF(200.0, 150.0), QPointF());
    item.hoverEnterEvent(&hover);
    QSGNode *node = paintSettled(item, nullptr);
    const auto deleteNode = qScopeGuard([&node] { delete node; });
    const double scale = window.effectiveDevicePixelRatio();

    // The images of text under the frequency scale's, the time scale's and
    // the crosshair's layers (children 5 to 9): the crosshair's lines are
    // images a logical pixel or two thick.
    struct Shown {
        QVector<QPair<QRectF, QSize>> labels;
        QVector<QPair<QRectF, QSize>> plates;
    };
    const auto shown = [&node, scale]() {
        Shown text;
        for (int layer = 5; layer <= kCrosshairTimeChild; ++layer) {
            for (const auto &image : overlayOnScreen(node, layer).images) {
                if (std::min(image.second.width(), image.second.height()) > 2.0 * scale) {
                    (layer >= kCrosshairChild ? text.plates : text.labels).push_back(image);
                }
            }
        }
        return text;
    };
    // Each drawn at its rect's size, one texel to a device pixel.
    const auto checkDrawnAtTheirSize = [scale](const Shown &text, const char *where) {
        for (const auto &images : {text.labels, text.plates}) {
            for (const auto &[rect, texture] : images) {
                const QSize pixels(qRound(rect.width() * scale), qRound(rect.height() * scale));
                QVERIFY2(texture == pixels,
                         qPrintable(QStringLiteral("%1: a %2 x %3 texture on a %4 x %5 rect")
                                        .arg(QLatin1String(where))
                                        .arg(texture.width()).arg(texture.height())
                                        .arg(pixels.width()).arg(pixels.height())));
            }
        }
    };
    // What the readout's plates read, as the frame laid them out.
    const auto laidOutReadout = [&item]() {
        QMutexLocker lock(&item.m_stateMutex);
        return item.m_crosshairLaidOutReadout;
    };
    const QString readout = laidOutReadout();
    QVERIFY(!readout.isEmpty());
    const Shown before = shown();
    QVERIFY(!before.labels.isEmpty());
    QCOMPARE(before.plates.size(), 2);
    checkDrawnAtTheirSize(before, "before");
    if (QTest::currentTestFailed()) {
        return;
    }

    // A larger font: every label and plate larger, the readout's text the
    // same.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_freqGridDirty = false;
        item.m_timeGridDirty = false;
        item.m_crosshairDirty = false;
    }
    QFont larger = applicationFont;
    const qreal points = applicationFont.pointSizeF() > 0.0
        ? applicationFont.pointSizeF() : applicationFont.pixelSize() * 0.75;
    larger.setPointSizeF(points * 1.5);
    QGuiApplication::setFont(larger);
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_freqGridDirty);
        QVERIFY(item.m_timeGridDirty);
        QVERIFY(item.m_crosshairDirty);
    }
    node = item.updatePaintNode(node, nullptr);
    QCOMPARE(laidOutReadout(), readout);
    const Shown atLarger = shown();
    QCOMPARE(atLarger.plates.size(), 2);
    QVERIFY(!atLarger.labels.isEmpty());
    checkDrawnAtTheirSize(atLarger, "larger font");
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY(atLarger.labels.first().first.height() > before.labels.first().first.height());
    for (int index = 0; index < 2; ++index) {
        QVERIFY(atLarger.plates[index].first.width() > before.plates[index].first.width());
    }

    // A font that differs only in a feature, the slashed zero, which keeps
    // every glyph's advance: each label and plate keeps its text and its
    // rect, and is drawn again in the new font all the same.
    QFont slashedZero = larger;
    slashedZero.setFeature(QFont::Tag("zero"), 1);
    QVERIFY(slashedZero != larger);
    QGuiApplication::setFont(slashedZero);
    node = item.updatePaintNode(node, nullptr);
    QCOMPARE(laidOutReadout(), readout);
    const Shown inFeature = shown();
    checkDrawnAtTheirSize(inFeature, "another feature");
    if (QTest::currentTestFailed()) {
        return;
    }
    QCOMPARE(inFeature.labels.size(), atLarger.labels.size());
    QCOMPARE(inFeature.plates.size(), atLarger.plates.size());
    for (qsizetype index = 0; index < atLarger.labels.size(); ++index) {
        QCOMPARE(inFeature.labels[index].first, atLarger.labels[index].first);
    }
    for (qsizetype index = 0; index < atLarger.plates.size(); ++index) {
        QCOMPARE(inFeature.plates[index].first, atLarger.plates[index].first);
    }
    const SpectrogramSceneStatistics statistics = SpectrogramItem::sceneStatistics(node);
    QCOMPARE(statistics.overlayTextures, inFeature.labels.size() + inFeature.plates.size());

    // And back, as at first.
    QGuiApplication::setFont(applicationFont);
    node = item.updatePaintNode(node, nullptr);
    const Shown again = shown();
    checkDrawnAtTheirSize(again, "back");
    QCOMPARE(again.plates.size(), before.plates.size());
    QCOMPARE(again.labels.size(), before.labels.size());
    for (qsizetype index = 0; index < before.labels.size(); ++index) {
        QCOMPARE(again.labels[index].first.size(), before.labels[index].first.size());
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairWidestValueCoversRoundedHertz() {
    // At 11,025 Hz with 8,192-point FFTs, the bin at 999.948 Hz reads
    // "1000 Hz": a frequency of more digits than "999 Hz", which the widest
    // value the readout measures covers, with the lowest level, as every
    // other frequency of the band.
    SpectrogramItem item;
    item.setSampleRateHz(11'025);
    item.setCrosshairEnabled(true);
    constexpr int bins = 4'097;
    constexpr int columns = 50;
    // −150 dB throughout: the level of the most digits.
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x01'), bins, 0, columns, 0, 1'000,
                              11'025, 1'024, false, true, 1, false);
    const QFontMetrics metrics(CrosshairReadout::font());
    // A row for each bin.
    const QSize lane(300, bins);
    int widest = 0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        QCOMPARE(item.binHzLocked(), 11'025.0 / 8'192.0);
        widest = item.crosshairWidestValueWidthLocked();
    }
    bool sawThousandHertz = false;
    for (int row = 0; row < bins; ++row) {
        layOutReadout(item, lane, 1.0, QPointF(20.5, row + 0.5));
        for (const SpectrogramOverlayImage &plate : readoutPlatesOf(item.m_crosshair)) {
            if (plate.text.contains(QLatin1Char(':'))) continue;
            sawThousandHertz = sawThousandHertz
                || plate.text.startsWith(QStringLiteral("1000 Hz, "));
            QVERIFY2(CrosshairReadout::widestDigitsWidth(plate.text, metrics) <= widest,
                     qPrintable(plate.text + QStringLiteral(" is wider than %1").arg(widest)));
        }
    }
    QVERIFY(sawThousandHertz);
}

void SpectrogramSmokeTest::spectrogramCrosshairTimeKeepsClearOfTheLaneHead() {
    // Six lanes in the pane at its 220 px minimum, with their real heads.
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
        property bool showSpectrogramScale: true
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property int channelButtonsVisibility: 1
        property var mutedChannels: []
        property var soloedChannels: []
        property bool showLevelMeter: false
        // A track: before any audio the lanes at rest have no Mute and Solo.
        property string currentTrackPath: "/fixture/track.flac"
        property bool waveformEndsEarly: false
        property real waveformCoverageSeconds: 0
        property var currentTrackChannelLabels: []
        property bool connected: true
        property real durationSeconds: 0
        property int currentTrackChannels: 6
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

    // Above a strip of the window the pointer leaves the plot for.
    Viewers.SpectrogramSurface {
        id: surface
        objectName: "headSpectrogramSurface"
        width: parent.width
        height: 220
        plotWidth: layer.plotWidth
        laneHeadBounds: layer.lowestLaneHeadBounds
        uiBridge: bridge
        uiPalette: palette
    }

    Viewers.PlotLayer {
        id: layer
        objectName: "headPlotLayer"
        width: parent.width
        height: 220
        uiBridge: bridge
        uiPalette: palette
        laneCount: surface.laneCount
        laneLabels: surface.laneLabels
        hoveredLane: surface.hoveredLane
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.data());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *surface = qobject_cast<QQuickItem *>(
        root->findChild<QObject *>(QStringLiteral("headSpectrogramSurface")));
    auto *layer = qobject_cast<QQuickItem *>(
        root->findChild<QObject *>(QStringLiteral("headPlotLayer")));
    QVERIFY(surface != nullptr && layer != nullptr);
    QVariantList descriptors;
    const QStringList labels{QStringLiteral("L"), QStringLiteral("R"), QStringLiteral("C"),
                             QStringLiteral("LFE"), QStringLiteral("RL"), QStringLiteral("RR")};
    for (int i = 0; i < labels.size(); ++i) {
        descriptors.push_back(QVariantMap{
            {QStringLiteral("label"), labels[i]},
            {QStringLiteral("showLabel"), true},
            {QStringLiteral("muted"), false},
            {QStringLiteral("channelIndex"), i},
        });
    }
    surface->setProperty("channelDescriptors", descriptors);

    // The lowest lane and its head.
    SpectrogramItem *pane = nullptr;
    QTRY_VERIFY([&]() {
        QList<SpectrogramItem *> panes;
        collectQuickItems(surface, &panes);
        pane = nullptr;
        for (SpectrogramItem *candidate : panes) {
            if (candidate->showCrosshairTime()) pane = candidate;
        }
        return panes.size() == 6 && pane != nullptr;
    }());
    QVERIFY(pane->height() < 37.0);
    QQuickItem *head = nullptr;
    QTRY_VERIFY([&]() {
        head = nullptr;
        QList<QQuickItem *> items;
        collectQuickItems(layer, &items);
        for (QQuickItem *candidate : items) {
            if (candidate->objectName() == QStringLiteral("plotLaneHead") && candidate->isVisible()
                && (head == nullptr || candidate->y() > head->y())) {
                head = candidate;
            }
        }
        // The sixth lane's, at the pane's bottom.
        return head != nullptr && head->y() > 180.0;
    }());
    // The head's plates in the lane, buttons included while hidden.
    const QPointF laneOrigin = pane->mapToScene(QPointF(0.0, 0.0));
    QRectF headPlates;
    QList<QQuickItem *> headItems;
    collectQuickItems(head, &headItems);
    for (QQuickItem *plate : headItems) {
        if (plate->objectName() == QStringLiteral("plotLaneLabel")
            || plate->objectName() == QStringLiteral("plotLaneButtons")) {
            headPlates |= plate->mapRectToScene(QRectF(0.0, 0.0, plate->width(), plate->height()))
                .translated(-laneOrigin);
        }
    }
    QVERIFY(headPlates.width() > 40.0);
    QTRY_VERIFY(pane->laneHeadBounds().contains(headPlates));

    constexpr int bins = 4'097;
    constexpr int columns = 2'000;
    pane->feedPrecomputedChunk(QByteArray(bins * columns, '\x80'), bins, 0, columns, 0, columns,
                               48'000, 1'024, true, true, 1, false);
    QTRY_VERIFY(pane->precomputedReady());
    const auto platesAt = [&](const QPoint &at) {
        QTest::mouseMove(window, at);
        QVector<SpectrogramOverlayImage> plates;
        const bool laidOut = QTest::qWaitFor([&]() {
            QMutexLocker lock(&pane->m_stateMutex);
            plates = readoutPlatesOf(pane->m_crosshair);
            return plates.size() == 2 && !pane->m_crosshairDirty
                && std::abs(pane->m_hoverPosition.x() - (at.x() - laneOrigin.x())) < 0.01;
        }, 5'000);
        return laidOut ? plates : QVector<SpectrogramOverlayImage>();
    };
    const int bottom = static_cast<int>(laneOrigin.y() + pane->height()) - 1;
    for (const QPoint at : {QPoint(2, bottom), QPoint(30, bottom), QPoint(70, bottom),
                            QPoint(300, bottom), QPoint(597, bottom)}) {
        const QVector<SpectrogramOverlayImage> plates = platesAt(at);
        QCOMPARE(plates.size(), 2);
        const QByteArray where = QTest::toString(at) + QByteArray(": value ")
            + QTest::toString(plates[0].rect) + ", time " + QTest::toString(plates[1].rect)
            + ", head " + QTest::toString(headPlates);
        QVERIFY2(!plates[1].rect.intersects(headPlates), where.constData());
        QVERIFY2(!plates[0].rect.intersects(plates[1].rect), where.constData());
        QVERIFY2(QRectF(0.0, 0.0, pane->width(), pane->height()).contains(plates[1].rect),
                 where.constData());
    }
}

// 5.1 in the main window at 1600 x 1000, six short lanes: each
// lane's head is compact, a 16 px label with 11 px text and smaller Mute
// and Solo buttons, which show only on the pointer; taller lanes keep the
// full heads. The crosshair's readout in the top lane keeps a group's gap
// from the mode switch, wherever the pointer is.
void SpectrogramSmokeTest::shortLanesHaveCompactHeadsAndAReadoutClearOfTheSwitch() {
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindowShown(engine, libraryModel);
    QVERIFY(window != nullptr);
    window->resize(1600, 1000);
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    auto *layer = qobject_cast<QQuickItem *>(window->findChild<QObject *>(QStringLiteral("plotLayer")));
    auto *surface = qobject_cast<QQuickItem *>(window->findChild<QObject *>(QStringLiteral("mainSpectrogramSurface")));
    QVERIFY(bridge != nullptr && layer != nullptr && surface != nullptr);
    QObject *palette = qvariant_cast<QObject *>(layer->property("uiPalette"));
    QVERIFY(palette != nullptr);
    bridge->setProperty("showSpectrogramCrosshair", true);
    bridge->setProperty("channelButtonsVisibility", 1);
    // A lane per channel, each with its label.
    bridge->setProperty("spectrogramViewMode", 1);
    setPlayingTrack(bridge);

    const auto showChannels = [&](int channels, const QStringList &labels) {
        bridge->setProperty("currentTrackChannels", channels);
        QVERIFY(QMetaObject::invokeMethod(bridge, "precomputedSpectrogramChannelsReady",
                                          Q_ARG(int, channels), Q_ARG(bool, true)));
        bridge->setProperty("currentTrackChannelLabels", labels);
        QTRY_COMPARE(layer->property("laneCount").toInt(), channels);
        QTRY_COMPARE(visibleItemsNamed(layer, QStringLiteral("plotLaneHead")).size(), channels);
    };
    struct Head {
        QQuickItem *head;
        QQuickItem *label;
        QQuickItem *text;
        QQuickItem *buttons;
        QQuickItem *mute;
    };
    const auto heads = [&]() {
        QList<Head> found;
        for (QQuickItem *head : visibleItemsNamed(layer, QStringLiteral("plotLaneHead"))) {
            found.push_back({head, firstVisibleItemNamed(head, QStringLiteral("plotLaneLabel")),
                             firstVisibleItemNamed(head, QStringLiteral("plotPlateLabel")),
                             itemsNamed(head, QStringLiteral("plotLaneButtons")).value(0),
                             itemsNamed(head, QStringLiteral("plotLaneMuteButton")).value(0)});
        }
        return found;
    };
    const double compactPoints = palette->property("compactPointSize").toReal();
    const double smallPoints = palette->property("smallPointSize").toReal();
    QVERIFY(compactPoints > 0 && compactPoints < smallPoints);

    // Stereo: two tall lanes, full heads.
    showChannels(2, {QStringLiteral("L"), QStringLiteral("R")});
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY(layer->property("compactLaneHeight").toReal() >= 64.0);
    QTRY_VERIFY(layer->property("height").toReal() / 2 > layer->property("compactLaneHeight").toReal());
    double fullLabelHeight = 0;
    for (const Head &head : heads()) {
        QVERIFY(head.label && head.text && head.buttons && head.mute);
        QVERIFY(!head.head->property("compact").toBool());
        QCOMPARE(head.text->property("font").value<QFont>().pointSizeF(), smallPoints);
        QVERIFY(head.label->height() >= 20.0);
        QCOMPARE(head.mute->height(), palette->property("toolButtonSize").toReal());
        fullLabelHeight = head.label->height();
    }

    // 5.1: six short lanes, compact heads.
    const QStringList positions{QStringLiteral("L"), QStringLiteral("R"), QStringLiteral("C"),
                                QStringLiteral("LFE"), QStringLiteral("RL"), QStringLiteral("RR")};
    showChannels(6, positions);
    if (QTest::currentTestFailed()) {
        return;
    }
    const double laneHeight = layer->height() / 6;
    QVERIFY2(laneHeight < layer->property("compactLaneHeight").toReal(), qPrintable(QString::number(laneHeight)));
    QTRY_VERIFY(heads().value(0).head->property("compact").toBool());
    for (const Head &head : heads()) {
        QVERIFY(head.label && head.text && head.buttons && head.mute);
        QVERIFY(head.head->property("compact").toBool());
        QCOMPARE(head.text->property("font").value<QFont>().pointSizeF(), compactPoints);
        QVERIFY2(head.label->height() >= 16.0 && head.label->height() < fullLabelHeight,
                 qPrintable(QString::number(head.label->height())));
        // The buttons keep their targets, 20 px with the default font.
        QVERIFY2(head.mute->height() >= 20.0 && head.mute->height() < palette->property("toolButtonSize").toReal() + 0.5,
                 qPrintable(QString::number(head.mute->height())));
        // Mute and Solo hidden until the pointer is on the lane.
        QVERIFY(!head.buttons->property("revealed").toBool());
        // Their plate centred on the label, inside the lane.
        const QRectF labelRect = head.label->mapRectToItem(layer, QRectF(0, 0, head.label->width(), head.label->height()));
        const QRectF plateRect = head.buttons->mapRectToItem(layer, QRectF(0, 0, head.buttons->width(), head.buttons->height()));
        QVERIFY2(std::abs(labelRect.center().y() - plateRect.center().y()) <= 0.5,
                 qPrintable(QStringLiteral("label centre %1, plate centre %2")
                                .arg(labelRect.center().y()).arg(plateRect.center().y())));
        const int lane = static_cast<int>(std::floor((labelRect.top() + 1.0) / laneHeight));
        QVERIFY2(plateRect.top() >= lane * laneHeight + 4.0 && plateRect.bottom() <= (lane + 1) * laneHeight,
                 qPrintable(QStringLiteral("plate %1 to %2 in lane %3").arg(plateRect.top()).arg(plateRect.bottom()).arg(lane)));
    }
    // Back to stereo: the full heads again.
    showChannels(2, {QStringLiteral("L"), QStringLiteral("R")});
    if (QTest::currentTestFailed()) {
        return;
    }
    QTRY_VERIFY(!heads().value(0).head->property("compact").toBool());
    QCOMPARE(heads().value(0).label->height(), fullLabelHeight);
    showChannels(6, positions);
    if (QTest::currentTestFailed()) {
        return;
    }
    QTRY_VERIFY(heads().value(0).head->property("compact").toBool());

    // The lanes and their panes, top to bottom.
    QList<SpectrogramItem *> panes;
    QTRY_VERIFY([&]() {
        panes.clear();
        collectQuickItems(surface, &panes);
        return panes.size() == 6;
    }());
    std::sort(panes.begin(), panes.end(), [](SpectrogramItem *a, SpectrogramItem *b) {
        return a->mapToScene(QPointF()).y() < b->mapToScene(QPointF()).y();
    });
    // Each head's plates inside its lane, buttons included while hidden.
    const QList<Head> found = heads();
    for (int lane = 0; lane < 6; ++lane) {
        const QRectF laneRect = panes[lane]->mapRectToScene(
            QRectF(0, 0, panes[lane]->width(), panes[lane]->height()));
        for (const Head &head : found) {
            const QRectF label = head.label->mapRectToScene(QRectF(0, 0, head.label->width(), head.label->height()));
            if (!laneRect.contains(label.center())) {
                continue;
            }
            const QRectF buttons = head.buttons->mapRectToScene(
                QRectF(-1, -1, head.buttons->width() + 2, head.buttons->height() + 2));
            QVERIFY2(laneRect.contains(label) && laneRect.contains(buttons),
                     qPrintable(QStringLiteral("lane %1: %2 in %3").arg(lane).arg(buttons.top()).arg(laneRect.top())));
        }
    }
    // The pointer on the third lane reveals its buttons, and only its.
    const QPointF onThird = panes[2]->mapToScene(QPointF(panes[2]->width() / 2, panes[2]->height() / 2));
    QTest::mouseMove(window, onThird.toPoint());
    QTRY_COMPARE(layer->property("hoveredLane").toInt(), 2);
    for (const Head &head : heads()) {
        const double labelY = head.label->mapToScene(QPointF()).y();
        const bool onIt = labelY >= panes[2]->mapToScene(QPointF()).y()
            && labelY < panes[3]->mapToScene(QPointF()).y();
        QTRY_COMPARE(head.buttons->property("revealed").toBool(), onIt);
    }

    // The readout in the top lane, as the pointer sweeps its right end.
    SpectrogramItem *top = panes.first();
    constexpr int bins = 4'097;
    constexpr int columns = 2'000;
    top->feedPrecomputedChunk(QByteArray(bins * columns, '\x80'), bins, 0, columns, 0, columns,
                              48'000, 1'024, true, true, 1, false);
    QTRY_VERIFY(top->precomputedReady());
    QQuickItem *modeSwitch = firstVisibleItemNamed(layer, QStringLiteral("visualizationModeSwitch"));
    QVERIFY(modeSwitch != nullptr);
    // With its plate's 1 px edge.
    const QRectF switchRect = modeSwitch->mapRectToScene(
        QRectF(-1, -1, modeSwitch->width() + 2, modeSwitch->height() + 2));
    const QPointF origin = top->mapToScene(QPointF());
    int checked = 0;
    // The value's plate, the one in this lane, keeps to the right edge and
    // follows the pointer's height alone: a few columns of the sweep.
    for (double x = top->width() - 2; x > top->width() - 400; x -= 131) {
        for (double y = 1; y < top->height() - 1; y += 4) {
            const QPointF at = origin + QPointF(x, y);
            // Not on the switch, which takes the pointer from the plot.
            if (switchRect.adjusted(-2, -2, 2, 2).contains(at)) {
                continue;
            }
            QTest::mouseMove(window, at.toPoint());
            SpectrogramOverlayImage value;
            const bool laidOut = QTest::qWaitFor([&]() {
                QMutexLocker lock(&top->m_stateMutex);
                const QVector<SpectrogramOverlayImage> plates = readoutPlatesOf(top->m_crosshair);
                value = plates.value(0);
                return plates.size() == 1 && !top->m_crosshairDirty
                    && std::abs(top->m_hoverPosition.x() - x) < 1.0 && std::abs(top->m_hoverPosition.y() - y) < 1.0;
            }, 5'000);
            QVERIFY2(laidOut, qPrintable(QStringLiteral("%1, %2").arg(x).arg(y)));
            const QRectF plate = value.rect.translated(origin);
            const auto edges = [](const QRectF &rect) {
                return QStringLiteral("%1,%2 to %3,%4").arg(rect.left()).arg(rect.top())
                    .arg(rect.right()).arg(rect.bottom());
            };
            const QByteArray where = QStringLiteral("at %1,%2: plate %3, switch %4")
                .arg(at.x()).arg(at.y()).arg(edges(plate), edges(switchRect)).toUtf8();
            QVERIFY2(!plate.intersects(switchRect), where.constData());
            // On its axis, a label's gap below the switch, where the lane
            // has room for it there, as 5.1's has: never left of it.
            QVERIFY2(plate.top() >= switchRect.bottom() + ViewCorner::kLabelGap - 1, where.constData());
            QVERIFY2(std::abs(plate.right() - (origin.x() + top->width() - CrosshairReadout::kEdgeMargin)) <= 1.0,
                     where.constData());
            ++checked;
        }
    }
    QVERIFY(checked > 20);
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutReadsEachView_data() {
    QTest::addColumn<bool>("rolling");
    QTest::addColumn<double>("zoom");
    QTest::addColumn<double>("scale");
    for (const bool rolling : {true, false}) {
        for (const double zoom : {1.0, 4.0}) {
            for (const double scale : {1.0, 2.0}) {
                QTest::addRow("%s, %gx zoom, %gx", rolling ? "rolling" : "centred", zoom, scale)
                    << rolling << zoom << scale;
            }
        }
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutReadsEachView() {
    QFETCH(bool, rolling);
    QFETCH(double, zoom);
    QFETCH(double, scale);
    SpectrogramItem item;
    feedReadoutFixture(item);
    item.setGridEnabled(true);
    double effectiveZoom = 1.0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_renderZoomLevel = zoom;
        effectiveZoom = item.effectiveZoomLocked();
    }
    QVERIFY(std::abs(effectiveZoom - zoom) < 0.01);
    const QSize lane(400, 150);
    constexpr double drawX = 20.0;
    for (const QPointF pointer : {QPointF(120.0, 60.0), QPointF(399.5, 149.5)}) {
        layOutReadout(item, lane, scale, pointer, rolling, drawX);
        const QVector<SpectrogramOverlayImage> plates = readoutPlatesOf(item.m_crosshair);
        QCOMPARE(plates.size(), 2);
        // The time of the column under the vertical line, as finely as the
        // view resolves it, by the waveform's rule: never finer than its
        // columns, 21 ms, so tenths at any zoom (zoomed, it read
        // hundredths, where the waveform at the same zoom read tenths).
        const double lineX = std::floor(pointer.x() * scale) / scale;
        const double seconds = (lineX - drawX) / effectiveZoom / kReadoutColumnsPerSecond;
        QCOMPARE(plates[1].text, readoutTime(seconds, 1));
        for (const SpectrogramOverlayImage &plate : plates) {
            QVERIFY(QRectF(QPointF(0.0, 0.0), QSizeF(lane)).contains(plate.rect));
            // Laid out in whole logical pixels: whole device pixels at any
            // scale.
            QCOMPARE(plate.rect, QRectF(plate.rect.toRect()));
        }
    }
}

// The level the readout shows is that of the column drawn on the line's
// device pixel, also on a pixel where a column starts: at 1.6x zoom and a
// scale of 1.25 a column is two device pixels, and reckoned through logical
// pixels the start of column 3 at device pixel 6 came out a hair short of
// it, so the readout showed column 2's level there, and a pan that holds
// the grabbed column on that pixel read the column before it (#733).
void SpectrogramSmokeTest::spectrogramCrosshairLevelIsOfTheColumnDrawnUnderTheLine() {
    SpectrogramItem item;
    item.setSampleRateHz(48'000);
    item.setCrosshairEnabled(true);
    constexpr int bins = 4'097;
    constexpr int columns = 400;
    // −75, −32 and −3 dB in turn: 1..255 span −150..0 dB.
    constexpr unsigned char levels[] = {128, 200, 250};
    const QString shown[] = {
        QStringLiteral("\u221275 dB"), QStringLiteral("\u221232 dB"), QStringLiteral("\u22123 dB")};
    QByteArray data(bins * columns, '\0');
    for (int column = 0; column < columns; ++column) {
        std::fill_n(data.data() + column * bins, bins,
                    static_cast<char>(levels[column % std::size(levels)]));
    }
    item.feedPrecomputedChunk(data, bins, 0, columns, 0, 1'000, 48'000, 1'024, false, true, 1,
                              false);
    constexpr double scale = 1.25;
    double canvasZoom = 0.0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_renderZoomLevel = 1.6;
        item.m_canvasScale = scale;
        canvasZoom = item.canvasZoomLocked();
    }
    QVERIFY(std::abs(canvasZoom - 2.0) < 1e-12);
    const QSize lane(200, 120);
    for (int pixel = 0; pixel < 250; ++pixel) {
        layOutReadout(item, lane, scale, QPointF((pixel + 0.5) / scale, 60.0));
        const QVector<SpectrogramOverlayImage> plates = readoutPlatesOf(item.m_crosshair);
        QVERIFY(!plates.isEmpty());
        // As the canvas draws it: the column the pixel starts in.
        const auto column = static_cast<int>(std::floor(pixel * (1.0 / canvasZoom)));
        QVERIFY2(plates[0].text.endsWith(shown[column % 3]),
                 qPrintable(QStringLiteral("pixel %1, column %2: %3")
                                .arg(pixel).arg(column).arg(plates[0].text)));
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutAcrossAGaplessBoundary() {
    SpectrogramItem item;
    feedReadoutFixture(item);
    const QSize lane(300, 120);
    // The current track starts 1 s into the view's timeline, after the
    // previous one, which starts at 0.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_gaplessPositionOffset = 1.0;
        item.m_previousTrackPositionOffset = 0.0;
    }
    // After the boundary, the current track's time: column 80 is at 1.71 s.
    layOutReadout(item, lane, 1.0, QPointF(80.0, 60.0), true);
    QVector<SpectrogramOverlayImage> plates = readoutPlatesOf(item.m_crosshair);
    QCOMPARE(plates.size(), 2);
    QCOMPARE(plates[1].text, QStringLiteral("0:00.7"));
    // Before it, the previous track's: column 23 is at 0.49 s.
    layOutReadout(item, lane, 1.0, QPointF(23.0, 60.0), true);
    plates = readoutPlatesOf(item.m_crosshair);
    QCOMPARE(plates.size(), 2);
    QVERIFY2(plates[0].text.contains(QStringLiteral("−75 dB")), qPrintable(plates[0].text));
    QCOMPARE(plates[1].text, QStringLiteral("0:00.5"));

    // Until the successor continues the view, where the previous track
    // starts is not known: before the boundary, the frequency and level
    // show without a time, rather than no readout.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_previousTrackPositionOffset = 1.0;
    }
    layOutReadout(item, lane, 1.0, QPointF(23.0, 60.0), true);
    plates = readoutPlatesOf(item.m_crosshair);
    QCOMPARE(plates.size(), 1);
    QVERIFY2(plates[0].text.contains(QStringLiteral("−75 dB")), qPrintable(plates[0].text));
    QCOMPARE(item.m_crosshairLaidOutReadout, plates[0].text);
}

void SpectrogramSmokeTest::spectrogramCrosshairTimeShowsOnTheLowestLane() {
    SpectrogramItem item;
    feedReadoutFixture(item);
    const QSize lane(300, 120);
    QSignalSpy showChanged(&item, &SpectrogramItem::showCrosshairTimeChanged);
    item.setShowCrosshairTime(false);
    QCOMPARE(showChanged.count(), 1);
    QVERIFY(item.m_crosshairDirty);
    // A lane above the lowest: the frequency and level only.
    layOutReadout(item, lane, 1.0, QPointF(150.0, 60.0));
    QVector<SpectrogramOverlayImage> plates = readoutPlatesOf(item.m_crosshair);
    QCOMPARE(plates.size(), 1);
    QVERIFY(plates[0].text.contains(QStringLiteral("dB")));

    // The lowest lane, while another is hovered: the time only, on the
    // vertical line the other lane shares.
    item.setShowCrosshairTime(true);
    layOutReadout(item, lane, 1.0, QPointF(), false, 0.0, false, 150.0);
    plates = readoutPlatesOf(item.m_crosshair);
    QCOMPARE(plates.size(), 1);
    QCOMPARE(plates[0].text, readoutTime(150.0 / kReadoutColumnsPerSecond));
    QVERIFY(std::abs(plates[0].rect.center().x() - 150.0) <= 1.0);
    QCOMPARE(plates[0].rect.bottom(), double(lane.height() - CrosshairReadout::kEdgeMargin));
    QCOMPARE(item.m_crosshairLaidOutReadout, plates[0].text);
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutPlatesTakeThePlotColors() {
    SpectrogramItem item;
    feedReadoutFixture(item);
    const QSize lane(300, 120);
    QSignalSpy colorsChanged(&item, &SpectrogramItem::readoutColorsChanged);
    layOutReadout(item, lane, 1.0, QPointF(150.0, 60.0));
    const QString keyBefore = readoutPlatesOf(item.m_crosshair).constFirst().key;
    const QSizeF sizeBefore = readoutPlatesOf(item.m_crosshair).constFirst().rect.size();

    // A plate's colours name its texture; an edge takes a pixel around it.
    item.setReadoutPlateColor(QColor(30, 30, 30, 200));
    item.setReadoutTextColor(QColor(Qt::white));
    item.setReadoutPlateEdgeColor(QColor(Qt::transparent));
    QCOMPARE(colorsChanged.count(), 3);
    QCOMPARE(item.readoutPlateColor(), QColor(30, 30, 30, 200));
    QVERIFY(item.m_crosshairDirty);
    layOutReadout(item, lane, 1.0, QPointF(150.0, 60.0));
    const SpectrogramOverlayImage plate = readoutPlatesOf(item.m_crosshair).constFirst();
    QVERIFY(plate.key != keyBefore);
    QCOMPARE(plate.rect.size(), sizeBefore - QSizeF(2.0, 2.0));

    // Drawn in those colours, at device resolution.
    CrosshairReadout::Colors colors;
    {
        QMutexLocker lock(&item.m_stateMutex);
        colors = item.m_readoutColors;
    }
    for (const double scale : {1.0, 2.0}) {
        QImage image((plate.rect.size() * scale).toSize(), QImage::Format_ARGB32);
        image.setDevicePixelRatio(scale);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        CrosshairReadout::drawPlate(painter, QRect(QPoint(0, 0), plate.rect.size().toSize()),
                                    plate.text, CrosshairReadout::font(), colors);
        painter.end();
        // The fill at its left edge, between its rounded corners.
        const QColor fill = image.pixelColor(QPoint(0, image.height() / 2));
        QCOMPARE(fill.alpha(), 200);
        QVERIFY2(std::abs(fill.red() - 30) <= 1, qPrintable(fill.name()));
        bool hasText = false;
        for (int x = 0; x < image.width() && !hasText; ++x) {
            hasText = image.pixelColor(x, image.height() / 2).lightness() > 128;
        }
        QVERIFY(hasText);
    }
}

void SpectrogramSmokeTest::spectrogramCrosshairReadoutShowsAfterEveryClick() {
    // The readout is drawn on the plot with the crosshair. A tooltip that a
    // click closed did not show again until its pane was made anew.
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
    width: 640
    height: 320
    visible: true

    QtObject {
        id: bridge
        objectName: "readoutBridge"
        property string playbackState: "Paused"
        property int spectrogramViewMode: 0
        // Centred: a right click seeks where the crosshair is.
        property int spectrogramDisplayMode: 1
        property real dbRange: 90
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property bool showFps: false
        property int sampleRateHz: 48000
        property bool showSpectrogramCrosshair: true
        property bool showSpectrogramScale: true
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property int channelButtonsVisibility: 1
        property var soloedChannels: []
        property bool showLevelMeter: false
        property string currentTrackPath: ""
        property var currentTrackChannelLabels: []
        property int seeks: 0
        signal precomputedSpectrogramChannelsReady(int channelCount, bool bufferReset)
        signal playbackChanged()
        function isChannelSilent(channelIndex) { return false }
        function setSpectrogramZoomLevel(level) {}
        function registerSpectrogramItem(item, channelIndex) {}
        function unregisterSpectrogramItem(item) {}
        function setSpectrogramWidgetWidth(width) {}
    }

    Components.UiPalette { id: palette; objectName: "readoutPalette"; windowRoot: paletteRoot }

    // Above a strip of the window the pointer leaves the plot for.
    Viewers.SpectrogramSurface {
        objectName: "readoutSpectrogramSurface"
        width: parent.width
        height: 280
        uiBridge: bridge
        uiPalette: palette
        seekCommitted: function(seconds) { ++bridge.seeks }
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.data());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    auto *surface = qobject_cast<QQuickItem *>(
        root->findChild<QObject *>(QStringLiteral("readoutSpectrogramSurface")));
    QObject *bridge = root->findChild<QObject *>(QStringLiteral("readoutBridge"));
    QVERIFY(surface != nullptr);
    QVERIFY(bridge != nullptr);
    SpectrogramItem *pane = nullptr;
    QTRY_VERIFY((pane = qobject_cast<SpectrogramItem *>(findQuickItemByObjectName(
                     surface, QStringLiteral("spectrogramPaneItem")))) != nullptr);
    QVERIFY(findQuickItemByObjectName(surface, QStringLiteral("spectrogramCrosshairToolTip"))
            == nullptr);
    // The plot's plates, from UiPalette's spectrogramPlot. The axis
    // readouts' are its plate, opaque: a bright trace under the 88 % plate
    // showed through the digits. The lanes' and the zoom's plates stay as
    // they are.
    QCOMPARE(pane->readoutPlateColor().rgba(), qRgba(20, 20, 20, 255));
    {
        QObject *palette = root->findChild<QObject *>(QStringLiteral("readoutPalette"));
        QVERIFY(palette != nullptr);
        const QObject *plot = palette->property("spectrogramPlot").value<QObject *>();
        QVERIFY(plot != nullptr);
        QCOMPARE(plot->property("plotPlate").value<QColor>().rgba(), qRgba(20, 20, 20, 224));
    }
    QCOMPARE(pane->readoutPlateEdgeColor().rgba(), qRgba(255, 255, 255, 36));
    QCOMPARE(pane->readoutTextColor().rgba(), qRgba(0xec, 0xec, 0xec, 255));
    QVERIFY(pane->showCrosshairTime());

    constexpr int bins = 4'097;
    constexpr int columns = 2'000;
    pane->feedPrecomputedChunk(QByteArray(bins * columns, '\x80'), bins, 0, columns, 0, columns,
                               48'000, 1'024, true, true, 1, false);
    QTRY_VERIFY(pane->precomputedReady());

    // Both plates show, in the frame the crosshair does.
    const auto platesShown = [&]() {
        QMutexLocker lock(&pane->m_stateMutex);
        return readoutPlatesOf(pane->m_crosshair).size() == 2
            && pane->m_crosshairLaidOutReadout.count(QLatin1Char('\n')) == 1;
    };
    const auto hoverShowsReadout = [&](const QPoint &at) {
        const QString before = pane->crosshairReadout();
        QTest::mouseMove(window, at);
        return QTest::qWaitFor([&]() {
            return platesShown() && !pane->crosshairReadout().isEmpty()
                && pane->crosshairReadout() != before;
        }, 5'000);
    };

    QVERIFY(hoverShowsReadout(QPoint(200, 160)));
    // A right click seeks; the readout shows on, and again on the next move.
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, QPoint(200, 160));
    QTRY_COMPARE(bridge->property("seeks").toInt(), 1);
    QVERIFY(platesShown());
    QVERIFY(hoverShowsReadout(QPoint(420, 100)));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(420, 100));
    QVERIFY(hoverShowsReadout(QPoint(300, 200)));
    QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, QPoint(300, 200));
    QTRY_COMPARE(bridge->property("seeks").toInt(), 2);
    // Into the bottom right corner.
    QVERIFY(hoverShowsReadout(QPoint(639, 279)));

    // Off the plot, none.
    QTest::mouseMove(window, QPoint(320, 300));
    QTRY_VERIFY(pane->crosshairReadout().isEmpty());
}

void SpectrogramSmokeTest::spectrogramScaleTicksAreOnTheLabelsOuterSide_data() {
    QTest::addColumn<double>("scale");
    QTest::addColumn<bool>("ticks");
    for (const double scale : {1.0, 1.25, 1.5, 2.0}) {
        QTest::addRow("%gx", scale) << scale << true;
        QTest::addRow("%gx, beside the meter", scale) << scale << false;
    }
}

// The frequency scale: each label's 4 px tick on its row, on the label's
// outer side, flush at the plot's right edge, and the label 8 px from the
// edge ("15 kHz -|"; a tick on the label's plot side read as a minus sign,
// "- 15 kHz"). Beside the level meter no tick runs along a row at the edge
// (ticks that met the meter's seam ran into its column and read as its
// marks, H27; 3 to 16 px clear they still read with its marks as one
// ladder, H29), but each label has a bracket of its own on its row: a 1 px
// stroke across the row, 7 px tall, 8 px clear of the seam, and a 3 px
// notch along the row toward the label, 4 px past the label's end (without
// any mark, a label had no row, and the meter's dB ticks nearby read as its
// marks). Nothing of a bracket comes within 6 px of the seam, its casing
// included. The crosshair's readout keeps left of the labels and their
// marks; at rest, each line ends 6 px before its label.
void SpectrogramSmokeTest::spectrogramScaleTicksAreOnTheLabelsOuterSide() {
    QFETCH(double, scale);
    QFETCH(bool, ticks);
    SpectrogramItem item;
    item.setSampleRateHz(48'000);
    item.setAnalysisFftSize(4'096);
    item.setGridEnabled(true);
    item.setScaleTicksShown(ticks);
    QCOMPARE(item.scaleTicksShown(), ticks);
    const int width = qRound(600 * scale);
    const int height = qRound(240 * scale);
    constexpr int bins = 2'049;
    item.feedPrecomputedChunk(QByteArray(bins * 10, '\x80'), bins, 0, 10, 0, 100, 48'000, 1'024,
                              false, true, 1, false, 0, 0, 4'096);
    SpectrogramOverlayLayout scaleShown;
    SpectrogramOverlayLayout rest;
    int scaleWidth = 0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_canvasScale = scale;
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.m_fftSize = item.m_precomputedFftSize;
        item.m_sampleRateHz = item.m_precomputedSampleRateHz;
        item.invalidateMapping();
        item.ensureMapping(height);
        item.updateFreqGridOverlayLocked(width, height);
        item.updateRestGridOverlayLocked(width, height);
        scaleShown = item.m_freqGrid;
        rest = item.m_restGrid;
        scaleWidth = item.m_freqScaleWidth;
    }
    QVERIFY(scaleShown.images.size() >= 2);
    QCOMPARE(scaleShown.lines.size(), ticks ? scaleShown.images.size() : 2 * scaleShown.images.size());
    // Each tick cased in the labels' 1 px outline; the lines at rest not.
    QCOMPARE(scaleShown.casing, int(std::floor(scale + 1e-6)));
    QCOMPARE(rest.casing, 0);
    // The label's end: 8 px from the edge past its tick, or 16 px from the
    // seam past its bracket.
    const double labelEnd = ticks ? 592.0 : 600.0 - 16.0;
    double widest = 0.0;
    for (qsizetype index = 0; index < scaleShown.images.size(); ++index) {
        const QRectF label = scaleShown.images.at(index).rect;
        QCOMPARE(label.right(), labelEnd);
        widest = std::max(widest, label.width());
        if (!ticks) {
            const QRect stroke = scaleShown.lines.at(2 * index);
            const QRect notch = scaleShown.lines.at(2 * index + 1);
            // The stroke across the notch's row, as far above it as below,
            // 7 px tall to the nearest device pixels that allow that.
            QCOMPARE(stroke.width(), qRound(scale));
            QCOMPARE(stroke.x() + stroke.width(), width - qRound(8 * scale));
            QVERIFY2(std::abs(stroke.height() - 7 * scale) <= 0.5,
                     qPrintable(QStringLiteral("stroke %1 px").arg(stroke.height())));
            QCOMPARE(notch.top() - stroke.top(), stroke.bottom() - notch.bottom());
            // The notch along the label's row, from the stroke toward the
            // label, 4 px clear of its end.
            QCOMPARE(notch.height(), qRound(scale));
            QVERIFY(std::abs(notch.width() - 3 * scale) <= 1.0);
            QCOMPARE(notch.x() + notch.width(), stroke.x());
            QCOMPARE(notch.x(), qRound((label.right() + 4) * scale));
            QVERIFY(notch.y() >= qRound(label.top() * scale) && notch.y() < qRound(label.bottom() * scale));
            // Clear of the seam, casing and all.
            for (const QRect &line : {stroke, notch}) {
                QVERIFY(line.right() + scaleShown.casing < width - qRound(6 * scale));
            }
            continue;
        }
        const QRect tick = scaleShown.lines.at(index);
        QCOMPARE(tick.width(), qRound(4 * scale));
        QCOMPARE(tick.x() + tick.width(), width);
        // On the label's row, and past its end.
        QVERIFY(tick.y() >= qRound(label.top() * scale) && tick.y() < qRound(label.bottom() * scale));
        QCOMPARE(tick.x(), qRound((label.right() + 4) * scale));
    }
    // The crosshair's readout keeps clear of the labels and their marks.
    QCOMPARE(double(scaleWidth), 600.0 - labelEnd + widest);
    QVERIFY(!rest.images.isEmpty());
    QCOMPARE(rest.lines.size(), rest.images.size());
    for (qsizetype index = 0; index < rest.images.size(); ++index) {
        // At rest, where they will be.
        const QRectF label = rest.images.at(index).rect;
        QCOMPARE(label.right(), labelEnd);
        QCOMPARE(rest.lines.at(index).x() + rest.lines.at(index).width(),
                 int(std::floor((label.left() - 6) * scale + 1e-6)));
    }
}

void SpectrogramSmokeTest::spectrogramScaleTickIsDrawnOnTheLabelsOuterSide_data() {
    QTest::addColumn<bool>("ticks");
    QTest::newRow("at the edge") << true;
    QTest::newRow("beside the meter") << false;
}

// As drawn: each kHz label's 4 px tick in the scale's ink at 60 %, on the
// label's row, from 4 px past its end to the plot's edge, the plot's floor
// between, and nothing before the label, where a tick read as a minus sign.
// Beside the meter, each label's bracket in the same ink instead: the notch
// 4 px past its end, the stroke across its row, and the floor from there to
// the seam, 8 px, its casing's black first.
void SpectrogramSmokeTest::spectrogramScaleTickIsDrawnOnTheLabelsOuterSide() {
    QFETCH(bool, ticks);
    QQuickWindow window;
    window.resize(400, 200);
    auto *item = new SpectrogramItem(window.contentItem());
    item->setSize(QSizeF(400, 200));
    item->setSampleRateHz(48'000);
    item->setDisplayMode(1);
    item->setGridEnabled(true);
    item->setScaleTicksShown(ticks);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    // Columns of silence, the floor, under the scale.
    constexpr int bins = 4'097;
    constexpr int columns = 1'000;
    item->feedPrecomputedChunk(QByteArray(bins * columns, '\0'), bins, 0, columns, 0, columns, 48'000,
                               1'024, false, true, 1, false);
    QTRY_VERIFY(item->viewFilled());
    // No ink: silence, or the labels' black shade over it.
    const QColor silence(SpectrogramColorMap::kFloor);
    const auto unlit = [&silence](const QColor &drawn) {
        return drawn.red() <= silence.red() && drawn.green() <= silence.green() && drawn.blue() <= silence.blue();
    };
    SpectrogramOverlayLayout scaleShown;
    QTRY_VERIFY((scaleShown = [item]() {
        QMutexLocker lock(&item->m_stateMutex);
        return item->m_freqGrid;
    }()).images.size() >= 2);
    QCOMPARE(scaleShown.lines.size(), ticks ? scaleShown.images.size() : 2 * scaleShown.images.size());
    const auto grab = [&window]() { return window.grabWindow().convertToFormat(QImage::Format_RGB32); };
    // plotTick, the scale's ink at 60 %, over its 1 px casing of black.
    const QColor tickColor(142, 142, 142);
    // The first label drawn: ink across its middle row.
    const QRectF firstLabel = scaleShown.images.constFirst().rect;
    const auto labelDrawn = [&]() {
        const QImage drawn = grab();
        for (int x = qRound(firstLabel.left()); x < qRound(firstLabel.right()); ++x) {
            if (!unlit(drawn.pixelColor(x, qRound(firstLabel.center().y())))) {
                return true;
            }
        }
        return false;
    };
    QTRY_VERIFY(labelDrawn());
    const QRect firstTick = scaleShown.lines.constFirst();
    QTRY_VERIFY(std::abs(grab().pixelColor(firstTick.x(), firstTick.y()).red() - 142) <= 1);
    const QImage image = grab();
    QCOMPARE(image.width(), 400);
    const auto near = [](const QColor &drawn, const QColor &expected) {
        return std::abs(drawn.red() - expected.red()) <= 1 && std::abs(drawn.green() - expected.green()) <= 1
            && std::abs(drawn.blue() - expected.blue()) <= 1;
    };
    for (qsizetype index = 0; index < scaleShown.images.size(); ++index) {
        const QRectF label = scaleShown.images.at(index).rect;
        QCOMPARE(label.right(), ticks ? 392.0 : 384.0);
        const int row = scaleShown.lines.at(ticks ? index : 2 * index + 1).y();
        const auto at = [&](int x) {
            return qPrintable(QStringLiteral("x %1, row %2: %3").arg(x).arg(row).arg(image.pixelColor(x, row).name()));
        };
        // The tick, at the edge, or beside the meter the notch and the
        // stroke, x 388 to 392.
        const int tickStart = ticks ? 400 - 4 : 388;
        const int tickEnd = ticks ? 400 : 392;
        for (int x = tickStart; x < tickEnd; ++x) {
            QVERIFY2(near(image.pixelColor(x, row), tickColor), at(x));
        }
        for (int x = qRound(label.right()); x < tickStart; ++x) {
            QVERIFY2(unlit(image.pixelColor(x, row)), at(x));
        }
        if (!ticks) {
            // The stroke, 3 px over and under the row, then its casing
            // and the floor to the seam, unlit.
            for (int y = row - 3; y <= row + 3; ++y) {
                QVERIFY2(near(image.pixelColor(391, y), tickColor),
                         qPrintable(QStringLiteral("stroke, y %1: %2").arg(y).arg(image.pixelColor(391, y).name())));
            }
            for (int y = row - 4; y <= row + 4; ++y) {
                for (int x = 392; x < 400; ++x) {
                    QVERIFY2(unlit(image.pixelColor(x, y)), at(x));
                }
            }
        }
        for (int x = qRound(label.left()) - 10; x < qRound(label.left()); ++x) {
            QVERIFY2(unlit(image.pixelColor(x, row)), at(x));
        }
    }
}

// Over hot data, where the bare ticks vanished into a bright broadband
// field and the outlined numerals read as busy (H29), each tick is cased
// in the labels' outline, 1 px of black round its 60 % core, and each
// label has a shade of its own, black at 55 % reaching 2 px past its
// outline and soft over the last. Both stay local: 4 px from a label and
// between labels the data shows as it is, so the scale is no ruler band.
void SpectrogramSmokeTest::spectrogramScaleReadsOverHotData() {
    QQuickWindow window;
    window.resize(400, 200);
    auto *item = new SpectrogramItem(window.contentItem());
    item->setSize(QSizeF(400, 200));
    item->setSampleRateHz(48'000);
    item->setDisplayMode(1);
    item->setGridEnabled(true);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    // One hot level everywhere: the colour map's orange.
    constexpr int bins = 4'097;
    constexpr int columns = 1'000;
    item->feedPrecomputedChunk(QByteArray(bins * columns, '\xd0'), bins, 0, columns, 0, columns, 48'000,
                               1'024, false, true, 1, false);
    QTRY_VERIFY(item->viewFilled());
    SpectrogramOverlayLayout scaleShown;
    QTRY_VERIFY((scaleShown = [item]() {
        QMutexLocker lock(&item->m_stateMutex);
        return item->m_freqGrid;
    }()).images.size() >= 2);
    const auto grab = [&window]() { return window.grabWindow().convertToFormat(QImage::Format_RGB32); };
    const QRect firstTick = scaleShown.lines.constFirst();
    QTRY_VERIFY(std::abs(grab().pixelColor(firstTick.x(), firstTick.y()).red() - 142) <= 1);
    const QImage image = grab();
    // The data, away from the scale.
    const QColor data = image.pixelColor(100, 100);
    QVERIFY2(data.lightnessF() > 0.4, qPrintable(data.name()));
    const auto near = [](const QColor &drawn, const QColor &expected) {
        return std::abs(drawn.red() - expected.red()) <= 1 && std::abs(drawn.green() - expected.green()) <= 1
            && std::abs(drawn.blue() - expected.blue()) <= 1;
    };
    const auto describe = [&image](int x, int y) {
        return qPrintable(QStringLiteral("x %1, y %2: %3").arg(x).arg(y).arg(image.pixelColor(x, y).name()));
    };
    for (qsizetype index = 0; index < scaleShown.images.size(); ++index) {
        const QRect tick = scaleShown.lines.at(index);
        const int row = tick.y();
        // The core, in plotTick over the casing.
        for (int x = tick.left(); x <= tick.right(); ++x) {
            QVERIFY2(near(image.pixelColor(x, row), QColor(142, 142, 142)), describe(x, row));
            QVERIFY2(image.pixelColor(x, row - 1) == QColor(Qt::black), describe(x, row - 1));
            QVERIFY2(image.pixelColor(x, row + 1) == QColor(Qt::black), describe(x, row + 1));
        }
        QVERIFY2(image.pixelColor(tick.left() - 1, row) == QColor(Qt::black), describe(tick.left() - 1, row));
        // The tick runs to the plot's edge, where nothing is beside it.
        QCOMPARE(tick.right(), image.width() - 1);
        QVERIFY2(near(image.pixelColor(tick.left(), row - 2), data), describe(tick.left(), row - 2));

        // The label's shade: round its outlined text, between its digits
        // and letters, darkening the data. Without it about half of the
        // label's rect showed the data as it is; with it under a third.
        const QRect label = scaleShown.images.at(index).rect.toAlignedRect();
        int plain = 0;
        for (int y = label.top(); y <= label.bottom(); ++y) {
            for (int x = label.left(); x <= label.right(); ++x) {
                plain += near(image.pixelColor(x, y), data) ? 1 : 0;
            }
        }
        QVERIFY2(plain * 10 < label.width() * label.height() * 3,
                 qPrintable(QStringLiteral("%1 of %2").arg(plain).arg(label.width() * label.height())));
        // 4 px out, the data as it is.
        const int middle = label.center().y();
        for (const QPoint &clear : {QPoint(label.left() - 4, middle), QPoint(label.center().x(), label.top() - 4),
                                    QPoint(label.center().x(), label.bottom() + 4)}) {
            QVERIFY2(near(image.pixelColor(clear), data), describe(clear.x(), clear.y()));
        }
    }
    // Between two labels, the data as it is: no band along the scale.
    QRectF upper = scaleShown.images.at(0).rect;
    QRectF lower = scaleShown.images.at(1).rect;
    if (upper.top() > lower.top()) std::swap(upper, lower);
    const int between = qRound((upper.bottom() + lower.top()) / 2);
    for (int x = qRound(upper.left()); x < 400 - 8; ++x) {
        QVERIFY2(near(image.pixelColor(x, between), data), describe(x, between));
    }
}

// Beside the level meter, the pane's lanes end at the meter's seam, and the
// frequency scale's labels have no ticks there, so the meter's reference
// ticks are the one ladder at the edge, but each its bracket, clear of the
// seam; without the meter, the lanes end at the window's edge and the
// labels' ticks flush at it.
void SpectrogramSmokeTest::spectrogramScaleFollowsTheMeterInThePane() {
    LibraryTreeModel libraryModel;
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadMainWindowShown(engine, libraryModel);
    QVERIFY(window != nullptr);
    QObject *bridge = qvariant_cast<QObject *>(window->property("uiBridge"));
    auto *surface = window->findChild<QQuickItem *>(QStringLiteral("mainSpectrogramSurface"));
    QVERIFY(bridge != nullptr && surface != nullptr);
    const auto sceneRect = [](QQuickItem *item) {
        return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
    };
    for (const bool meter : {false, true, false}) {
        QVERIFY(bridge->setProperty("showLevelMeter", meter));
        QQuickItem *levelMeter = nullptr;
        for (QQuickItem *item : itemsNamed(window->contentItem(), QStringLiteral("levelMeter"))) {
            if (item->isVisible() && item->width() > 0) {
                levelMeter = item;
            }
        }
        QCOMPARE(levelMeter != nullptr, meter);
        const double edge = meter ? sceneRect(levelMeter).left() : sceneRect(surface).right();
        const QList<QQuickItem *> panes = itemsNamed(surface, QStringLiteral("spectrogramPaneItem"));
        QVERIFY(!panes.isEmpty());
        for (QQuickItem *pane : panes) {
            QTRY_COMPARE(sceneRect(pane).right(), edge);
            QTRY_COMPARE(pane->property("scaleTicksShown").toBool(), !meter);
        }
    }
}

void SpectrogramSmokeTest::spectrogramAtRestDrawsItsScaleFaintly_data() {
    QTest::addColumn<double>("scale");
    QTest::addColumn<bool>("logScale");
    QTest::addColumn<int>("rate");
    QTest::addColumn<bool>("capped");
    for (const double scale : {1.0, 2.0}) {
        for (const bool logScale : {false, true}) {
            QTest::addRow("%gx%s", scale, logScale ? ", log" : "") << scale << logScale << 44'100 << false;
        }
    }
    // A capped 96 kHz session sends the bins up to 24 kHz only.
    QTest::newRow("96 kHz, capped") << 1.0 << false << 96'000 << true;
}

// The lane at rest: before it has columns, a 1 px line across
// it at each tick of the frequency scale, where a session at the analysis's
// settings and the lane's rate puts the scale, and the scale's labels where
// it puts them, in the secondary text colour.
void SpectrogramSmokeTest::spectrogramAtRestDrawsItsScaleFaintly() {
    QFETCH(double, scale);
    QFETCH(bool, logScale);
    QFETCH(int, rate);
    QFETCH(bool, capped);
    constexpr int fftSize = 4'096;
    SpectrogramItem item;
    item.setSampleRateHz(rate);
    item.setAnalysisFftSize(fftSize);
    item.setFrequencyCap(capped);
    item.setLogScale(logScale);
    item.setGridEnabled(true);
    const QSize lane(600, 240);
    const int width = static_cast<int>(std::lround(lane.width() * scale));
    const int height = static_cast<int>(std::lround(lane.height() * scale));
    SpectrogramOverlayLayout rest;
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_canvasScale = scale;
        item.updateRestGridOverlayLocked(width, height);
        rest = item.m_restGrid;
    }
    QVERIFY(rest.valid);
    QVERIFY(!rest.lines.isEmpty());
    QCOMPARE(rest.images.size(), rest.lines.size());
    for (qsizetype index = 0; index < rest.lines.size(); ++index) {
        // Across the lane, up to 6 px before its label, whose digits a line
        // to the edge ran through.
        const QRect line = rest.lines.at(index);
        QCOMPARE(line.x(), 0);
        QCOMPARE(line.width(), qRound((rest.images.at(index).rect.left() - 6) * scale));
    }
    for (const SpectrogramOverlayImage &label : std::as_const(rest.images)) {
        QCOMPARE(label.kind, SpectrogramOverlayImage::RestScaleLabel);
    }

    // The scale a session at those settings shows.
    const int bins = capped ? fftSize / 4 + 1 : fftSize / 2 + 1;
    constexpr int columns = 10;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x80'), bins, 0, columns, 0, 100, rate, 1'024,
                              false, true, 1, false, 0, 0, fftSize);
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.m_fftSize = item.m_precomputedFftSize;
        item.m_sampleRateHz = item.m_precomputedSampleRateHz;
        item.invalidateMapping();
        item.ensureMapping(height);
        item.updateFreqGridOverlayLocked(width, height);
    }
    const SpectrogramOverlayLayout &scaleShown = item.m_freqGrid;
    QCOMPARE(rest.lines.size(), scaleShown.lines.size());
    for (qsizetype i = 0; i < rest.lines.size(); ++i) {
        // On the tick's rows, as thick.
        QCOMPARE(rest.lines.at(i).y(), scaleShown.lines.at(i).y());
        QCOMPARE(rest.lines.at(i).height(), scaleShown.lines.at(i).height());
        QCOMPARE(rest.images.at(i).text, scaleShown.images.at(i).text);
        QCOMPARE(rest.images.at(i).rect, scaleShown.images.at(i).rect);
    }
}

void SpectrogramSmokeTest::spectrogramAtRestHasWholeRegularLines_data() {
    QTest::addColumn<double>("scale");
    QTest::newRow("1x") << 1.0;
    QTest::newRow("2x") << 2.0;
}

// The lane at rest reads as silence: with the scale hidden, the lines it is
// given, evenly spaced, each the lane's whole width, none cut for a plate in
// the corner (cut beside the plates, at a length of its own per lane, the
// first line read as a broken one). With the scale shown, its ticks' lines,
// each to 6 px before its label, under the band the pane's plates take in
// any lane.
void SpectrogramSmokeTest::spectrogramAtRestHasWholeRegularLines() {
    QFETCH(double, scale);
    SpectrogramItem item;
    item.setSampleRateHz(48'000);
    item.setGridEnabled(false);
    const int width = qRound(600 * scale);
    const int height = qRound(240 * scale);
    const auto layOut = [&]() {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_canvasScale = scale;
        item.updateRestGridOverlayLocked(width, height);
        return item.m_restGrid;
    };
    // A plate in the corner that reaches over the first line.
    item.setReservedCorner(QSizeF(70, 64));
    for (const int count : {3, 2, 1, 0}) {
        item.setRestLineCount(count);
        const SpectrogramOverlayLayout lines = layOut();
        QVERIFY(lines.valid);
        QVERIFY(lines.images.isEmpty());
        QCOMPARE(lines.lines.size(), count);
        for (int index = 0; index < count; ++index) {
            const QRect line = lines.lines.at(index);
            QCOMPARE(line.x(), 0);
            QCOMPARE(line.width(), width);
            QCOMPARE(line.y(), qRound(double(height) * (index + 1) / (count + 1)));
        }
    }

    item.setReservedCorner(QSizeF());
    item.setGridEnabled(true);
    const SpectrogramOverlayLayout plain = layOut();
    QVERIFY(plain.lines.size() >= 2);
    // A lane beside the corner's plate and one that only hears of it have
    // the same lines.
    item.setReservedCorner(QSizeF(70, 100));
    item.setRestTopClearance(100.0);
    const SpectrogramOverlayLayout besideCorner = layOut();
    item.setReservedCorner(QSizeF());
    const SpectrogramOverlayLayout clear = layOut();
    QVERIFY(!clear.lines.isEmpty() && clear.lines.size() < plain.lines.size());
    QCOMPARE(clear.images.size(), clear.lines.size());
    QCOMPARE(clear.lines, besideCorner.lines);
    QVERIFY(clear.images.last().rect.top() >= 102.0);
    for (qsizetype index = 0; index < clear.lines.size(); ++index) {
        const QRect line = clear.lines.at(index);
        QCOMPARE(line.x(), 0);
        // To 6 px before its label.
        QCOMPARE(line.width(), qRound((clear.images.at(index).rect.left() - 6) * scale));
        QVERIFY(plain.lines.contains(line));
        QVERIFY(clear.images.at(index).rect.top() >= 100.0);
    }
}

// With the scale hidden (Preferences), the lane at rest keeps its lines,
// without the labels: an instrument at rest rather than a hole, evenly
// spaced (at the ticks, the band over the top line was some 80 px to the
// others' 45).
void SpectrogramSmokeTest::spectrogramAtRestFollowsTheScaleSetting() {
    SpectrogramItem item;
    item.setSampleRateHz(48'000);
    const auto layOut = [&item]() {
        QMutexLocker lock(&item.m_stateMutex);
        item.updateRestGridOverlayLocked(600, 240);
        return item.m_restGrid;
    };
    item.setGridEnabled(true);
    const SpectrogramOverlayLayout shown = layOut();
    QVERIFY(!shown.images.isEmpty());
    QSignalSpy updates(&item, &SpectrogramItem::gridEnabledChanged);
    item.setGridEnabled(false);
    QCOMPARE(updates.count(), 1);
    const SpectrogramOverlayLayout hidden = layOut();
    QVERIFY(hidden.valid);
    QVERIFY(hidden.images.isEmpty());
    QList<int> rows;
    for (const QRect &line : std::as_const(hidden.lines)) {
        rows.push_back(line.y());
    }
    QCOMPARE(rows, (QList<int>{60, 120, 180}));
}

// As drawn: the lane at rest has its lines in white 11% on the floor with
// the scale hidden or shown, and the scale's labels only while it shows
// (not black all the way down without the scale).
void SpectrogramSmokeTest::spectrogramAtRestDrawsLabelsOnlyWithTheScale() {
    QQuickWindow window;
    window.resize(400, 200);
    auto *item = new SpectrogramItem(window.contentItem());
    item->setSize(QSizeF(400, 200));
    item->setSampleRateHz(48'000);
    item->setDisplayMode(1);
    item->setGridEnabled(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    SpectrogramOverlayLayout rest;
    QTRY_VERIFY(!(rest = [item]() {
        QMutexLocker lock(&item->m_stateMutex);
        return item->m_restGrid;
    }()).lines.isEmpty());
    QVERIFY(rest.images.isEmpty());
    const auto grab = [&window]() { return window.grabWindow().convertToFormat(QImage::Format_RGB32); };
    // The item's own floor, the plot's.
    const QColor floor(SpectrogramColorMap::kFloor);
    // The rest lines, white 11 % over the floor.
    const QColor line(28, 28, 28);
    // The rows of the column at x that are not the floor, and the
    // brightest pixel of them.
    const auto litRows = [&floor](const QImage &image, int x) {
        int lit = 0;
        for (int y = 0; y < image.height(); ++y) {
            if (image.pixelColor(x, y) != floor) ++lit;
        }
        return lit;
    };
    const auto brightest = [](const QImage &image) {
        int value = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                value = std::max(value, image.pixelColor(x, y).red());
            }
        }
        return value;
    };
    QTRY_COMPARE(grab().pixelColor(100, rest.lines.constFirst().y()), line);
    const QImage linesOnly = grab();
    QCOMPARE(linesOnly.height(), 200);
    QCOMPARE(litRows(linesOnly, 100), rest.lines.size());
    // No labels: nothing brighter than the lines.
    QCOMPARE(brightest(linesOnly), line.red());

    // The scale shown: its ticks' lines, and its labels.
    item->setGridEnabled(true);
    QTRY_VERIFY(brightest(grab()) > 100);
    const int tickRow = [item]() {
        QMutexLocker lock(&item->m_stateMutex);
        return item->m_restGrid.lines.value(0).y();
    }();
    QCOMPARE(grab().pixelColor(100, tickRow), line);

    // Hidden again, the lines alone again.
    item->setGridEnabled(false);
    QTRY_COMPARE(brightest(grab()), line.red());
    QCOMPARE(litRows(grab(), 100), rest.lines.size());
}

// A session from nothing that has started but drawn no columns yet, its
// pane's ground still the indigo of rest (groundAtRest): the lane keeps its
// rest lines and draws no playhead until the frame its columns turn the
// floor black (with the session's start the lines went and the white
// playhead came over the indigo, some 33 ms before the black).
void SpectrogramSmokeTest::spectrogramOnTheRestGroundKeepsItsRestLinesAndNoPlayhead() {
    QQuickWindow window;
    window.resize(400, 200);
    auto *item = new SpectrogramItem(window.contentItem());
    item->setSize(QSizeF(400, 200));
    item->setSampleRateHz(48'000);
    item->setDisplayMode(1);
    item->setGridEnabled(false);
    item->setGroundAtRest(true);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    SpectrogramOverlayLayout rest;
    QTRY_VERIFY(!(rest = [item]() {
        QMutexLocker lock(&item->m_stateMutex);
        return item->m_restGrid;
    }()).lines.isEmpty());
    const int row = rest.lines.constFirst().y();
    const auto grab = [&window]() { return window.grabWindow().convertToFormat(QImage::Format_RGB32); };
    const QColor floor(SpectrogramColorMap::kFloor);
    const QColor line(28, 28, 28);
    // The brightest pixel drawn: the playhead's white, or the rest lines'.
    const auto brightest = [](const QImage &image) {
        int value = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                value = std::max(value, image.pixelColor(x, y).red());
            }
        }
        return value;
    };
    QTRY_COMPARE(grab().pixelColor(100, row), line);

    // The session starts: ready, with no columns yet.
    item->feedPrecomputedChunk(QByteArray(), 4'097, 0, 0, 0, 1'000, 48'000, 1'024, false, true, 1, false);
    QTRY_VERIFY(item->precomputedReady());
    QVERIFY(!item->columnsShown());
    for (int frame = 0; frame < 3; ++frame) {
        item->update();
        QVERIFY(QTest::qWaitFor([&]() { return true; }, 20));
        const QImage image = grab();
        QCOMPARE(image.pixelColor(100, row), line);
        QCOMPARE(image.pixelColor(100, row + 3), floor);
        QCOMPARE(brightest(image), line.red());
    }

    // Off the rest ground, as columns come: the session's own, no rest
    // lines, and its playhead.
    item->setGroundAtRest(false);
    QTRY_COMPARE(grab().pixelColor(100, row), floor);
    QTRY_VERIFY(brightest(grab()) > 200);

    // With the scale shown, the rest pane is its lines and their labels,
    // and the session's own frequency and time scales stay off it until its
    // columns come (they went over the rest pane's labels, doubling them).
    QQuickWindow scaled;
    scaled.resize(400, 200);
    auto *withScale = new SpectrogramItem(scaled.contentItem());
    withScale->setSize(QSizeF(400, 200));
    // At the rate a session's empty first chunk leaves the lane at, so that
    // the rest pane's scale stays where it was.
    withScale->setSampleRateHz(44'100);
    withScale->setDisplayMode(1);
    withScale->setGridEnabled(true);
    withScale->setGroundAtRest(true);
    scaled.show();
    QVERIFY(QTest::qWaitForWindowExposed(&scaled));
    QTRY_VERIFY([withScale]() {
        QMutexLocker lock(&withScale->m_stateMutex);
        return withScale->m_restGrid.valid && !withScale->m_restGrid.images.isEmpty();
    }());
    const auto grabScaled = [&scaled]() {
        return scaled.grabWindow().convertToFormat(QImage::Format_RGB32);
    };
    const QImage restPane = grabScaled();
    withScale->feedPrecomputedChunk(
        QByteArray(), 4'097, 0, 0, 0, 1'000, 44'100, 1'024, false, true, 1, false);
    QTRY_VERIFY(withScale->precomputedReady());
    QVERIFY(!withScale->columnsShown());
    for (int frame = 0; frame < 3; ++frame) {
        withScale->update();
        QVERIFY(QTest::qWaitFor([&]() { return true; }, 20));
        QCOMPARE(grabScaled(), restPane);
    }
    withScale->setGroundAtRest(false);
    QTRY_VERIFY(grabScaled() != restPane);
}

// As drawn: in white 11% on the floor, with labels in plotTextSecondary,
// only while the lane has no columns to show.
void SpectrogramSmokeTest::spectrogramRestGridShowsOnlyWhileTheLaneIsEmpty() {
    QQuickWindow window;
    window.resize(400, 200);
    auto *item = new SpectrogramItem(window.contentItem());
    item->setSize(QSizeF(400, 200));
    item->setSampleRateHz(48'000);
    item->setDisplayMode(1);
    item->setGridEnabled(true);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    SpectrogramOverlayLayout rest;
    QTRY_VERIFY((rest = [item]() {
        QMutexLocker lock(&item->m_stateMutex);
        return item->m_restGrid;
    }()).valid);
    QVERIFY(!rest.lines.isEmpty() && !rest.images.isEmpty());
    const auto grab = [&window]() { return window.grabWindow().convertToFormat(QImage::Format_RGB32); };
    const QImage atRest = grab();
    QCOMPARE(atRest.width(), 400);
    // The item's own floor, the plot's, which silence is drawn in too.
    const QColor floor(SpectrogramColorMap::kFloor);
    // The rest lines, white 11 % over the floor.
    const QColor line(28, 28, 28);
    QCOMPARE(rest.lines.size(), rest.images.size());
    for (qsizetype index = 0; index < rest.lines.size(); ++index) {
        const QRect rule = rest.lines.at(index);
        QCOMPARE(atRest.pixelColor(100, rule.y()), line);
        QCOMPARE(atRest.pixelColor(100, rule.y() - 3), floor);
        QCOMPARE(atRest.pixelColor(100, rule.y() + 3), floor);
        // It stops 6 px before its label: the floor there (it ran to the
        // edge, through the digits).
        const int labelLeft = qRound(rest.images.at(index).rect.left());
        QCOMPARE(atRest.pixelColor(labelLeft - 7, rule.y()), line);
        for (int x = labelLeft - 6; x < labelLeft; ++x) {
            QCOMPARE(atRest.pixelColor(x, rule.y()), floor);
        }
    }
    // The labels: plotText at 72% on the floor, not plotText.
    for (const SpectrogramOverlayImage &label : std::as_const(rest.images)) {
        int brightest = 0;
        const QRect area = label.rect.toAlignedRect();
        for (int y = area.top(); y <= area.bottom(); ++y) {
            for (int x = area.left(); x <= area.right(); ++x) {
                brightest = std::max(brightest, atRest.pixelColor(x, y).red());
            }
        }
        QVERIFY2(brightest >= 160 && brightest <= 175, qPrintable(QString::number(brightest)));
    }

    // Columns of silence, the floor: the lines go with the first of them.
    constexpr int bins = 4'097;
    constexpr int columns = 1'000;
    item->feedPrecomputedChunk(QByteArray(bins * columns, '\0'), bins, 0, columns, 0, columns, 48'000,
                               1'024, false, true, 1, false);
    QTRY_VERIFY(item->viewFilled());
    QTRY_COMPARE(grab().pixelColor(100, rest.lines.constFirst().y()), floor);
    // Its columns gone, the lane is at rest again.
    item->clearPrecomputed();
    QTRY_COMPARE(grab().pixelColor(100, rest.lines.constFirst().y()), line);
    QVERIFY(!item->viewFilled());
}

// Rolling, the view shows the columns up to the playhead: it is filled once
// the ring reaches the playhead and either the view's left edge or the
// track's first column, give or take the few columns that a history
// reckoned in seconds, or the end of a file, leaves out.
void SpectrogramSmokeTest::spectrogramRollingViewFillsUpToThePlayhead() {
    SpectrogramItem item;
    QMutexLocker lock(&item.m_stateMutex);
    constexpr int cw = 1'000;
    constexpr int view = 1'000;
    const auto filled = [&item](qint64 left, qint64 right, qint64 playhead) {
        return item.viewShownWholeLocked(left, right, true, 1.0, cw, playhead, view);
    };
    // A session from the track's start (its first column at the epoch),
    // a second in.
    item.m_rollingEpoch = 0;
    item.m_ringOldestSeq = 0;
    QVERIFY(filled(0, 47, 47));
    // The ring short of the playhead, as its columns still come.
    QVERIFY(!filled(0, 30, 47));
    QVERIFY(filled(0, 44, 47));
    // A session from mid-track, as when the spectrogram shows again: its
    // history fills the view, or not yet.
    item.m_rollingEpoch = -5'000;
    QVERIFY(filled(0, 999, 999));
    QVERIFY(filled(3, 999, 999));
    QVERIFY(!filled(0, 499, 499));
    QVERIFY(!filled(0, 999, 1'200));
}

// A lane too short for any frequency label clear of the usual 34 px band
// at its top, as each of 5.1's six lanes in the main window (some 70 px),
// showed none at all. It keeps clear of only what is at its top: the
// corner's controls where they reach into it, the time scale along the
// first lane's top, or else 2 px of its edge; its top and middle labels
// then show, apart and inside it. A lane with a label in the usual band's
// room keeps the usual band.
void SpectrogramSmokeTest::spectrogramShortLanesKeepTheirFrequencyLabels() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    item.setGridEnabled(true);
    const int bins = 4097;
    item.feedPrecomputedChunk(QByteArray(bins * 100, '\x80'), bins, 0, 100, 0, 1000, 48000, 1024,
                              false, true, 1, false);
    const auto labelsAt = [&item](int height) {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(height);
        item.updateFreqGridOverlayLocked(400, height);
        QList<QRectF> rects;
        for (const SpectrogramOverlayImage &image : item.m_freqGrid.images) {
            rects.push_back(image.rect);
        }
        std::sort(rects.begin(), rects.end(), [](const QRectF &a, const QRectF &b) { return a.top() < b.top(); });
        return rects;
    };
    const auto apartAndInside = [](const QList<QRectF> &rects, int height, double top) {
        for (qsizetype i = 0; i < rects.size(); ++i) {
            if (rects.at(i).top() < top || rects.at(i).bottom() > height) {
                return false;
            }
            if (i > 0 && rects.at(i).top() < rects.at(i - 1).bottom()) {
                return false;
            }
        }
        return true;
    };
    for (const int height : {56, 64, 70, 71, 80}) {
        // Nothing at its top: a label, and at 70 or 71 px (5.1's at
        // 1600 x 1000) two, the top one near its edge.
        item.setReservedCorner(QSizeF());
        const QList<QRectF> bare = labelsAt(height);
        QVERIFY2(bare.size() >= (height == 70 || height == 71 ? 2 : 1),
                 qPrintable(QStringLiteral("%1 px: %2 labels").arg(height).arg(bare.size())));
        QVERIFY2(apartAndInside(bare, height, 2.0), qPrintable(QString::number(height)));
        QVERIFY2(bare.size() < 2 || bare.first().top() < 34.0, qPrintable(QString::number(height)));
        // The corner's controls reaching into it: clear of them by 2 px.
        item.setReservedCorner(QSizeF(60, 20));
        QVERIFY(apartAndInside(labelsAt(height), height, 22.0));
        QVERIFY(!labelsAt(height).isEmpty());
        // The main window's mode switch, in the first lane, as tall as half
        // the 5.1 lane: a label under it still.
        if (height >= 70) {
            item.setReservedCorner(QSizeF(70, 38));
            // On either scale: on the log one that half holds only the low
            // frequencies.
            for (const bool log : {false, true}) {
                item.setLogScale(log);
                const QList<QRectF> cornered = labelsAt(height);
                const QString what = QStringLiteral("%1 px%2").arg(height).arg(log ? QStringLiteral(", log") : QString());
                QVERIFY2(!cornered.isEmpty(), qPrintable(what));
                QVERIFY2(apartAndInside(cornered, height, 40.0), qPrintable(what));
            }
            item.setLogScale(false);
        }
        item.setReservedCorner(QSizeF());
        // The first lane, with the time scale along its top: under its
        // labels, from when the scale shows.
        labelsAt(height);
        item.setShowTimeLabels(true);
        QVERIFY(item.m_freqGridDirty);
        const QList<QRectF> timed = labelsAt(height);
        QVERIFY2(!timed.isEmpty() && apartAndInside(timed, height, 5.0 + 16.0),
                 qPrintable(QString::number(height)));
        item.setShowTimeLabels(false);
    }
    // A taller lane, which has a label below the usual band: the band.
    for (const int height : {120, 200}) {
        const QList<QRectF> rects = labelsAt(height);
        QVERIFY(!rects.isEmpty());
        QVERIFY2(rects.first().top() >= 34.0, qPrintable(QString::number(height)));
    }
}

void SpectrogramSmokeTest::spectrogramGridOverlayGeneratesWhenEnabled() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    item.setGridEnabled(true);

    const int bins = 4097;
    QByteArray data(bins * 100, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024,
                               false, true, 1, false);

    {
        QMutexLocker lock(&item.m_stateMutex);
        // Sync bins from precomputed state (normally done in updatePaintNode).
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(100);
        const double cps = 48000.0 / 1024.0;
        item.updateFreqGridOverlayLocked(200, 100);
        item.updateTimeGridOverlayLocked(200, 100, 0, 0, false, cps, 0.0);
    }

    QVERIFY(item.m_freqGrid.valid);
    QCOMPARE(item.m_freqGrid.size, QSize(200, 100));
    // A tick at the edge for each label, not a line across the plot.
    QVERIFY(!item.m_freqGrid.lines.isEmpty());
    QCOMPARE(item.m_freqGrid.images.size(), item.m_freqGrid.lines.size());
    for (const QRect &line : item.m_freqGrid.lines) {
        QCOMPARE(line.width(), 4);
        QCOMPARE(line.height(), 1);
    }
    for (const SpectrogramOverlayImage &image : item.m_freqGrid.images) {
        QCOMPARE(image.kind, SpectrogramOverlayImage::ScaleLabel);
    }
    // No label within 34 px of the top, where the lane's label and the mode
    // switch are; nor, with the corner's controls further down, as below a
    // viewer's title strip, within 2 px of their bottom.
    const auto topLabel = [&item](int height) {
        QMutexLocker lock(&item.m_stateMutex);
        item.ensureMapping(height);
        item.updateFreqGridOverlayLocked(200, height);
        double top = height;
        for (const SpectrogramOverlayImage &image : item.m_freqGrid.images) {
            top = std::min(top, image.rect.top());
        }
        return top;
    };
    bool cornerMattered = false;
    for (int height = 120; height <= 800; height += 20) {
        item.setReservedCorner(QSizeF());
        const double bare = topLabel(height);
        QVERIFY2(bare >= 34.0, qPrintable(QString::number(height)));
        item.setReservedCorner(QSizeF(60, 32));
        QCOMPARE(topLabel(height), bare);
        item.setReservedCorner(QSizeF(60, 65));
        QVERIFY(item.m_freqGridDirty);
        const double belowStrip = topLabel(height);
        QVERIFY2(belowStrip >= 67.0, qPrintable(QStringLiteral("%1: %2").arg(height).arg(belowStrip)));
        cornerMattered = cornerMattered || bare < 67.0;
    }
    // Some lane had a label where the lower corner is.
    QVERIFY(cornerMattered);
    item.setReservedCorner(QSizeF());
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.ensureMapping(100);
        item.updateFreqGridOverlayLocked(200, 100);
    }
    // The time scale is the first lane's, along its top.
    QVERIFY(!item.m_timeGrid.valid);
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_showTimeLabels = true;
        item.updateTimeGridOverlayLocked(2000, 100, 0, 0, false, 48000.0 / 1024.0, 0.0);
    }
    QVERIFY(item.m_timeGrid.valid);
    QVERIFY(!item.m_timeGrid.lines.isEmpty());
    QCOMPARE(item.m_timeGrid.images.size(), item.m_timeGrid.lines.size());
    // A 5 px tick down from the top and its label under it, every 10 s at
    // zoom 1: 469 px at 46.9 columns a second.
    for (const QRect &line : item.m_timeGrid.lines) {
        QCOMPARE(line.top(), 0);
        QCOMPARE(line.height(), 5);
    }
    QCOMPARE(item.m_timeGrid.images[0].text, QStringLiteral("0:00"));
    QCOMPARE(item.m_timeGrid.images[1].text, QStringLiteral("0:10"));
    QCOMPARE(item.m_timeGrid.images[1].rect.top(), 5.0);
}

void SpectrogramSmokeTest::spectrogramTimeScaleOfAStretchedShortTrackShowsTenths() {
    // A second stretched to 1000 px, 44 samples a column at 48 kHz: a label
    // every half second, with its tenths, rather than one at 0:00.
    SpectrogramItem item;
    item.setWidth(1000);
    item.setHeight(100);
    item.setSampleRateHz(48000);
    item.setGridEnabled(true);
    const double fit = ferrous_ffi_spectrogram_fit_zoom(48'000, 8192, 48'000, 1000);
    QCOMPARE(ferrous_ffi_spectrogram_column_hop(48'000, static_cast<float>(fit)), 44u);
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_showTimeLabels = true;
        item.m_precomputedSampleRateHz = 48000;
        item.m_precomputedHopSize = 44;
        item.m_renderZoomLevel = 1024.0 / 44.0;
        item.updateTimeGridOverlayLocked(1000, 100, 0, 0, false, 48000.0 / 44.0, 0.0);
    }
    QVERIFY(item.m_timeGrid.valid);
    QStringList labels;
    for (const auto &image : item.m_timeGrid.images) {
        labels.push_back(image.text);
    }
    QCOMPARE(labels, (QStringList{QStringLiteral("0:00.0"), QStringLiteral("0:00.5")}));
    // Half a second is 545 px in.
    QCOMPARE(item.m_timeGrid.lines.size(), 2);
    QCOMPARE(item.m_timeGrid.lines[1].left(), 545);

    // Zoomed in 16 times, as the wheel goes, labels are half a second apart
    // too; at zoom 1, ten seconds as before.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_precomputedHopSize = 64;
        item.m_renderZoomLevel = 16.0;
        item.updateTimeGridOverlayLocked(1000, 100, 0, 0, false, 48000.0 / 64.0, 0.0);
    }
    QCOMPARE(item.m_timeGrid.images[1].text, QStringLiteral("0:00.5"));
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_precomputedHopSize = 1024;
        item.m_renderZoomLevel = 1.0;
        item.updateTimeGridOverlayLocked(1000, 100, 0, 0, false, 48000.0 / 1024.0, 0.0);
    }
    QCOMPARE(item.m_timeGrid.images[0].text, QStringLiteral("0:00"));
    QCOMPARE(item.m_timeGrid.images[1].text, QStringLiteral("0:10"));
}

void SpectrogramSmokeTest::spectrogramOverlayDisabledProducesNullImage() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    // Both overlays default to disabled.

    const int bins = 4097;
    QByteArray data(bins * 100, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024,
                               false, true, 1, false);

    // Crosshair disabled + hover active: null image.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(50.0, 40.0);
        item.ensureMapping(100);
        const double cps = 48000.0 / 1024.0;
        item.updateCrosshairOverlayLocked(200, 100, 0, false, cps, 0.0);
    }
    QVERIFY(!item.m_crosshair.valid);

    // Grid disabled: nothing to draw.
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.ensureMapping(100);
        const double cps = 48000.0 / 1024.0;
        item.updateFreqGridOverlayLocked(200, 100);
        item.updateTimeGridOverlayLocked(200, 100, 0, 0, false, cps, 0.0);
    }
    QVERIFY(!item.m_freqGrid.valid);
    QVERIFY(!item.m_timeGrid.valid);
}

void SpectrogramSmokeTest::spectrogramOverlayDirtiedByGeometryChange() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    item.setCrosshairEnabled(true);
    item.setGridEnabled(true);

    const int bins = 4097;
    QByteArray data(bins * 100, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024,
                               false, true, 1, false);

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(50.0, 40.0);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(100);
        const double cps = 48000.0 / 1024.0;
        // In a frame's order: the crosshair keeps clear of the scale.
        item.updateFreqGridOverlayLocked(200, 100);
        item.updateTimeGridOverlayLocked(200, 100, 0, 0, false, cps, 0.0);
        item.updateCrosshairOverlayLocked(200, 100, 0, false, cps, 0.0);
    }
    QVERIFY(!item.m_crosshairDirty);
    QVERIFY(!item.m_freqGridDirty);
    QVERIFY(!item.m_timeGridDirty);

    item.geometryChange(QRectF(0, 0, 300, 150), QRectF(0, 0, 200, 100));

    QVERIFY(item.m_crosshairDirty);
    QVERIFY(item.m_freqGridDirty || item.m_timeGridDirty);
}

void SpectrogramSmokeTest::spectrogramOverlayDirtiedByLogScaleChange() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    item.setCrosshairEnabled(true);
    item.setGridEnabled(true);

    const int bins = 4097;
    QByteArray data(bins * 100, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024,
                               false, true, 1, false);

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(50.0, 40.0);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(100);
        const double cps = 48000.0 / 1024.0;
        // In a frame's order: the crosshair keeps clear of the scale.
        item.updateFreqGridOverlayLocked(200, 100);
        item.updateTimeGridOverlayLocked(200, 100, 0, 0, false, cps, 0.0);
        item.updateCrosshairOverlayLocked(200, 100, 0, false, cps, 0.0);
    }
    QVERIFY(!item.m_crosshairDirty);
    QVERIFY(!item.m_freqGridDirty);
    QVERIFY(!item.m_timeGridDirty);

    item.setLogScale(true);

    QVERIFY(item.m_crosshairDirty);
    QVERIFY(item.m_freqGridDirty || item.m_timeGridDirty);
}

void SpectrogramSmokeTest::spectrogramOverlayStalenessDetectsBinChange() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    item.setCrosshairEnabled(true);
    item.setGridEnabled(true);

    const int bins = 4097;
    QByteArray data(bins * 100, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024,
                               false, true, 1, false);

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(50.0, 40.0);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(100);
        const double cps = 48000.0 / 1024.0;
        item.updateCrosshairOverlayLocked(200, 100, 0, false, cps, 0.0);
        item.updateFreqGridOverlayLocked(200, 100);
        item.updateTimeGridOverlayLocked(200, 100, 0, 0, false, cps, 0.0);
    }

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_binsPerColumn = 2049;
    }

    QVERIFY(item.m_binsPerColumn != item.m_crosshairCachedBinsPerColumn);
    QVERIFY(item.m_binsPerColumn != item.m_freqGridCachedBinsPerColumn);
}

void SpectrogramSmokeTest::spectrogramOverlayRebuildsViaUpdatePaintNodeOnStaleInput() {
    SpectrogramItem item;
    // Wide enough for the time scale's ticks, 10 s apart.
    item.setWidth(1200);
    item.setHeight(100);
    item.setSampleRateHz(48000);
    item.setDisplayMode(1); // Centered
    item.setCrosshairEnabled(true);
    item.setGridEnabled(true);
    // The crosshair's time label follows the view.
    item.setShowTimeLabels(true);

    const int bins = 4097;
    const int columns = 3000;
    QByteArray data(bins * columns, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, columns, 0, columns, 48000, 1024,
                               false, true, 1, false);

    setTestPosition(item, 20.0);
    item.setPlaying(false);

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(100.0, 50.0);
    }

    QSGNode *node = paintSettled(item, nullptr);
    QVERIFY(node != nullptr);

    qint64 firstCrosshairDisplayLeft;
    const QVector<QRectF> firstTimeGridLines = overlayOnScreen(node, 6).lines;
    QVERIFY(!firstTimeGridLines.isEmpty());
    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_crosshair.valid);
        QVERIFY(item.m_freqGrid.valid);
        QVERIFY(!item.m_crosshairDirty);
        QVERIFY(!item.m_freqGridDirty);
        QVERIFY(!item.m_timeGridDirty);
        firstCrosshairDisplayLeft = item.m_crosshairCachedDisplayLeft;
    }

    setTestPosition(item, 30.0);

    QSGNode *node2 = paintSettled(item, node);
    QVERIFY(node2 != nullptr);

    {
        QMutexLocker lock(&item.m_stateMutex);
        QVERIFY(item.m_crosshair.valid);
        QVERIFY(item.m_freqGrid.valid);
        QVERIFY(item.m_crosshairCachedDisplayLeft != firstCrosshairDisplayLeft);
    }
    // The time grid follows the view.
    QVERIFY(overlayOnScreen(node2, 6).lines != firstTimeGridLines);

    delete node2;
}

void SpectrogramSmokeTest::spectrogramOverlayStalenessDetectsDisplayRangeChange() {
    SpectrogramItem item;
    item.setSampleRateHz(48000);
    item.setGridEnabled(true);
    item.setCrosshairEnabled(true);

    const int bins = 4097;
    QByteArray data(bins * 100, '\x80');
    item.feedPrecomputedChunk(data, bins, 0, 100, 0, 1000, 48000, 1024,
                               false, true, 1, false);

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_hoverActive = true;
        item.m_hoverPosition = QPointF(50.0, 40.0);
        item.m_binsPerColumn = item.m_precomputedBinsPerColumn;
        item.ensureMapping(100);
        const double cps = 48000.0 / 1024.0;
        item.updateCrosshairOverlayLocked(200, 100, 0, false, cps, 0.0);
        item.updateFreqGridOverlayLocked(200, 100);
        item.updateTimeGridOverlayLocked(200, 100, 0, 0, false, cps, 0.0);
    }

    QCOMPARE(item.m_crosshairCachedDisplayLeft, static_cast<qint64>(0));
    QCOMPARE(item.m_timeGridRenderDisplayLeft, static_cast<qint64>(0));
}

namespace {

// SoX's default spectrogram palette (spectrogram.c, perm=0), computed here
// on its own, from black.
QRgb soxPaletteColour(double x) {
    x = std::clamp(x, 0.0, 1.0);
    constexpr double kQuarterTurn = std::numbers::pi / 2.0;
    const double red = x < 0.13 ? 0.0 : (x < 0.73 ? std::sin((x - 0.13) / 0.60 * kQuarterTurn) : 1.0);
    const double green = x < 0.60 ? 0.0 : (x < 0.91 ? std::sin((x - 0.60) / 0.31 * kQuarterTurn) : 1.0);
    const double blue = x < 0.60 ? 0.5 * std::sin(x / 0.60 * std::numbers::pi) : (x < 0.78 ? 0.0 : (x - 0.78) / 0.22);
    const auto channel = [](double value) { return std::clamp(static_cast<int>(0.5 + 255.0 * value), 0, 255); };
    return qRgb(channel(red), channel(green), channel(blue));
}

// The distance between two sRGB colours in OKLab, where 0.02 is about the
// least difference the eye tells apart.
double oklabDistance(QRgb a, QRgb b) {
    const auto lab = [](QRgb colour) {
        const auto toLinear = [](int c) {
            const double v = c / 255.0;
            return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        };
        const double r = toLinear(qRed(colour));
        const double g = toLinear(qGreen(colour));
        const double bl = toLinear(qBlue(colour));
        const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * bl);
        const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * bl);
        const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * bl);
        return std::array<double, 3>{0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
                                     1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
                                     0.0259040371 * l + 0.7827717662 * m - 0.8086757433 * s};
    };
    const auto x = lab(a);
    const auto y = lab(b);
    return std::hypot(x[0] - y[0], x[1] - y[1], x[2] - y[2]);
}

} // namespace

// The colour map is SoX's, as Adobe Audition's spectral display, entry for
// entry, from black silence to white. The quietest levels climb out of the
// black into a clear blue: in each view's range, a level 10 dB over its
// bottom is well apart from silence. A map that started at the pane's
// indigo instead (#762) left them about a fifth as far from silence, all
// but lost in it.
void SpectrogramSmokeTest::colourMapIsSoxsRampFromBlack() {
    SpectrogramItem item;
    constexpr int size = SpectrogramItem::kGradientTableSize;
    const auto xOf = [](int index) { return 1.0 - static_cast<double>(index) / static_cast<double>(size - 1); };
    const auto hex = [](QRgb colour) { return QColor(colour).name(); };
    QCOMPARE(hex(item.m_palette32.back()), QStringLiteral("#000000"));
    QCOMPARE(item.m_palette32.back(), SpectrogramColorMap::kFloor);
    QCOMPARE(hex(item.m_palette32.front()), QStringLiteral("#ffffff"));
    for (int index = 0; index < size; ++index) {
        const double x = xOf(index);
        QVERIFY2(item.m_palette32[static_cast<size_t>(index)] == soxPaletteColour(x),
                 qPrintable(QStringLiteral("x %1: %2, SoX's %3")
                                .arg(x)
                                .arg(hex(item.m_palette32[static_cast<size_t>(index)]), hex(soxPaletteColour(x)))));
    }

    // A remapped level of 0 to 255 picks its entry as SpectrogramItem does.
    const auto entryOf = [&](int level) {
        const int index = std::clamp(size - static_cast<int>(std::lround(size / 255.0 * level)), 0, size - 1);
        return item.m_palette32[static_cast<size_t>(index)];
    };
    for (const double dbRange : {50.0, 77.5, 120.0, 150.0}) {
        item.setDbRange(dbRange);
        std::array<quint8, 256> remap{};
        {
            QMutexLocker lock(&item.m_stateMutex);
            remap = item.buildPrecomputedDbRemapLocked();
        }
        // The analysis's byte for a level: 1..255 over -150..0 dBFS.
        const auto levelOf = [&](double db) {
            return remap[static_cast<size_t>(
                std::clamp(1 + static_cast<int>(std::lround((db + 150.0) / 150.0 * 254.0)), 1, 255))];
        };
        const QRgb silence = entryOf(levelOf(-150.0));
        QCOMPARE(hex(silence), QStringLiteral("#000000"));
        const QRgb quiet = entryOf(levelOf(-dbRange + 10.0));
        const double distance = oklabDistance(quiet, silence);
        QVERIFY2(distance >= 0.045,
                 qPrintable(QStringLiteral("range %1 dB: 10 dB over its bottom is %2, %3 from silence")
                                .arg(dbRange)
                                .arg(hex(quiet))
                                .arg(distance)));
    }
}

void SpectrogramSmokeTest::testMutedChannelRendersGrayscale()
{
    SpectrogramItem item;
    item.setWidth(320);
    item.setHeight(180);

    // Palette is built in the constructor.  Verify that the color palette
    // has colored entries and the gray palette has grayscale entries at
    // the same index (a mid-intensity entry, not the near-black tail).
    constexpr int midIndex = SpectrogramItem::kGradientTableSize / 4;
    const QRgb colorEntry = item.m_palette32[midIndex];
    const QRgb grayEntry = item.m_palette32Gray[midIndex];

    // Color palette entry should have differing R/G/B channels.
    const int cr = qRed(colorEntry), cg = qGreen(colorEntry), cb = qBlue(colorEntry);
    QVERIFY2(!(cr == cg && cg == cb),
             qPrintable(QStringLiteral("Color palette entry at %1 should not be grayscale: R=%2 G=%3 B=%4")
                            .arg(midIndex).arg(cr).arg(cg).arg(cb)));

    // Gray palette entry should have equal R/G/B channels.
    const int gr = qRed(grayEntry), gg = qGreen(grayEntry), gb = qBlue(grayEntry);
    QVERIFY2(gr == gg && gg == gb,
             qPrintable(QStringLiteral("Gray palette entry at %1 should be grayscale: R=%2 G=%3 B=%4")
                            .arg(midIndex).arg(gr).arg(gg).arg(gb)));

    // channelMuted property defaults to false and round-trips.
    QCOMPARE(item.channelMuted(), false);
    item.setChannelMuted(true);
    QCOMPARE(item.channelMuted(), true);
    // Setting the same value again should not re-emit.
    QSignalSpy spy(&item, &SpectrogramItem::channelMutedChanged);
    item.setChannelMuted(true);
    QCOMPARE(spy.count(), 0);
    item.setChannelMuted(false);
    QCOMPARE(spy.count(), 1);
}

void SpectrogramSmokeTest::spectrogramClickToSeekEmitsSignalWhenCrosshairEnabled() {
    SpectrogramItem item;
    item.setWidth(320);
    item.setHeight(180);

    constexpr int binsPerColumn = 8;
    constexpr int sampleRate = 48000;
    constexpr int hopSize = 1024;
    constexpr int totalEstimate = 512;

    // Feed enough data so the ring buffer is populated.
    QByteArray chunk(totalEstimate * binsPerColumn, '\0');
    for (int i = 0; i < chunk.size(); ++i) {
        chunk[i] = static_cast<char>(i & 0xFF);
    }
    item.feedPrecomputedChunk(
        chunk, binsPerColumn, 0, totalEstimate, 0, totalEstimate,
        sampleRate, hopSize, true, true, 42);

    // Set centered mode, position at 5 seconds, crosshair enabled.
    item.setDisplayMode(1);
    setTestPosition(item, 5.0);
    item.setCrosshairEnabled(true);

    // Prime the crosshair cache by simulating a hover so cached
    // displayLeft/drawX/rollingMode are initialized.
    QHoverEvent hoverEnter(
        QEvent::HoverEnter, QPointF(100.0, 90.0),
        QPointF(100.0, 90.0), QPointF());
    item.hoverEnterEvent(&hoverEnter);

    QSignalSpy seekSpy(&item, &SpectrogramItem::seekRequested);

    // Right-click at pixel X=100.
    QMouseEvent pressEvent(
        QEvent::MouseButtonPress, QPointF(100.0, 90.0),
        QPointF(100.0, 90.0), Qt::RightButton, Qt::RightButton,
        Qt::NoModifier);
    item.mousePressEvent(&pressEvent);

    QCOMPARE(seekSpy.count(), 1);
    const double seekSeconds = seekSpy.at(0).at(0).toDouble();
    // The exact value depends on display layout, but it must be
    // non-negative (valid time).
    QVERIFY(seekSeconds > 0.0);
    QVERIFY(seekSeconds < 5.0);  // Left of center → earlier than playhead
}

void SpectrogramSmokeTest::spectrogramClickToSeekUsesCurrentPositionWhenCrosshairCacheIsStale() {
    SpectrogramItem item;
    item.setWidth(320);
    item.setHeight(180);

    constexpr int binsPerColumn = 8;
    constexpr int totalEstimate = 20'000;
    constexpr int sampleRate = 48'000;
    constexpr int hopSize = 1'024;
    QByteArray chunk(8'000 * binsPerColumn, '\0');
    item.feedPrecomputedChunk(
        chunk,
        binsPerColumn,
        0,
        8'000,
        0,
        totalEstimate,
        sampleRate,
        hopSize,
        false,
        true,
        42);

    item.setDisplayMode(1);
    item.setCrosshairEnabled(true);
    setTestPosition(item, 10.0);

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_crosshairCachedDisplayLeft = 0;
        item.m_crosshairCachedDrawX = 0.0;
        item.m_crosshairCachedRollingMode = false;
    }

    setTestPosition(item, 100.0);

    QSignalSpy seekSpy(&item, &SpectrogramItem::seekRequested);
    QMouseEvent pressEvent(
        QEvent::MouseButtonPress,
        QPointF(300.0, 90.0),
        QPointF(300.0, 90.0),
        Qt::RightButton,
        Qt::RightButton,
        Qt::NoModifier);
    item.mousePressEvent(&pressEvent);

    QCOMPARE(seekSpy.count(), 1);
    const double seekSeconds = seekSpy.at(0).at(0).toDouble();
    QVERIFY2(
        seekSeconds > 100.0,
        qPrintable(QStringLiteral("stale cache produced backward seek target %1")
            .arg(seekSeconds, 0, 'f', 3)));
}

void SpectrogramSmokeTest::spectrogramClickToSeekIgnoresLaggingDecodedTailInCenteredMode() {
    SpectrogramItem item;
    item.setWidth(320);
    item.setHeight(180);

    constexpr int binsPerColumn = 8;
    constexpr int decodedColumns = 4'000;
    constexpr int totalEstimate = 20'000;
    constexpr int sampleRate = 48'000;
    constexpr int hopSize = 1'024;
    QByteArray chunk(decodedColumns * binsPerColumn, '\0');
    item.feedPrecomputedChunk(
        chunk,
        binsPerColumn,
        0,
        decodedColumns,
        0,
        totalEstimate,
        sampleRate,
        hopSize,
        false,
        true,
        42);

    item.setDisplayMode(1);
    item.setCrosshairEnabled(true);
    setTestPosition(item, 103.0);

    QSignalSpy seekSpy(&item, &SpectrogramItem::seekRequested);
    QMouseEvent pressEvent(
        QEvent::MouseButtonPress,
        QPointF(300.0, 90.0),
        QPointF(300.0, 90.0),
        Qt::RightButton,
        Qt::RightButton,
        Qt::NoModifier);
    item.mousePressEvent(&pressEvent);

    QCOMPARE(seekSpy.count(), 1);
    const double seekSeconds = seekSpy.at(0).at(0).toDouble();
    QVERIFY2(
        seekSeconds > 103.0,
        qPrintable(QStringLiteral("lagging decoded tail produced backward seek target %1")
            .arg(seekSeconds, 0, 'f', 3)));
}

void SpectrogramSmokeTest::spectrogramClickToSeekMatchesTheHeldView_data() {
    QTest::addColumn<double>("scale");
    QTest::addColumn<bool>("steppedBack");
    for (const double scale : {1.0, 2.0}) {
        QTest::addRow("%gx", scale) << scale << false;
        QTest::addRow("%gx, a column back", scale) << scale << true;
    }
}

void SpectrogramSmokeTest::spectrogramClickToSeekMatchesTheHeldView() {
    QFETCH(double, scale);
    QFETCH(bool, steppedBack);
    QQuickWindow window;
    if (scale == 1.0) {
        window.resize(240, 160);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window, 5000));
    } else if (!showOnScreen(window, scale)) {
        QSKIP("Needs the offscreen platform's HiDPI test screens");
    }
    QCOMPARE(window.effectiveDevicePixelRatio(), scale);
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    // The pointer is the test's, not the window's.
    item.setAcceptHoverEvents(false);
    item.setWidth(200);
    item.setHeight(100);
    item.setDisplayMode(1);
    item.setPlaying(false);
    item.setCrosshairEnabled(true);
    item.setShowTimeLabels(true);
    constexpr int bins = 8;
    constexpr int columns = 2000;
    constexpr double columnsPerSecond = 48000.0 / 1024.0;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x60'), bins, 0, columns,
        0, columns, 48000, 1024, true, true, 1, false, 1);
    // Between columns, so that the centered view scrolls by part of one.
    setTestPosition(item, 10.31);
    const QPointF pointer(73.75, 30.0);
    QHoverEvent hover(QEvent::HoverEnter, pointer, pointer, QPointF());
    item.hoverEnterEvent(&hover);
    QSGNode *node = paintSettled(item, nullptr);
    if (steppedBack) {
        // The clock steps back a column, as a correction of its course
        // can: the view stays at its canvas's columns rather than jitter
        // back and forth.
        qint64 canvasLeft = 0;
        {
            QMutexLocker lock(&item.m_stateMutex);
            canvasLeft = item.m_precomputedCanvasDisplayLeft;
        }
        setTestPosition(item, 10.31 - 1.0 / columnsPerSecond);
        node = paintSettled(item, node);
        QMutexLocker lock(&item.m_stateMutex);
        const SpectrogramItem::CenteredDisplayRange unheld = SpectrogramItem::centeredDisplayRange(
            static_cast<qint64>(std::floor((10.31 - 1.0 / columnsPerSecond) * columnsPerSecond)),
            200, columns, columns, columnsPerSecond);
        QCOMPARE(unheld.left, canvasLeft - 1);
        QCOMPARE(item.m_crosshairCachedDisplayLeft, canvasLeft);
    }

    // The time the crosshair's tooltip shows, on its second line.
    QString shown;
    {
        QMutexLocker lock(&item.m_stateMutex);
        static const QRegularExpression timeLabel(QStringLiteral("^(\\d+):(\\d\\d\\.\\d)$"));
        const QString time = item.m_crosshairLaidOutReadout.section(QLatin1Char('\n'), 1, 1);
        if (timeLabel.match(time).hasMatch()) {
            shown = time;
        }
    }
    QVERIFY(!shown.isEmpty());
    const QStringList parts = shown.split(QLatin1Char(':'));
    const double shownSeconds = parts.at(0).toDouble() * 60.0 + parts.at(1).toDouble();

    QSignalSpy seekSpy(&item, &SpectrogramItem::seekRequested);
    QMouseEvent press(QEvent::MouseButtonPress, pointer, pointer,
        Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    item.mousePressEvent(&press);
    QCOMPARE(seekSpy.count(), 1);
    const double seconds = seekSpy.at(0).at(0).toDouble();
    // To the tenth of a second the tooltip shows.
    QVERIFY2(std::abs(seconds - shownSeconds) <= 0.05 + 1e-9,
        qPrintable(QStringLiteral("seeks to %1 s, shows %2").arg(seconds, 0, 'f', 4).arg(shown)));
    delete node;
}

void SpectrogramSmokeTest::spectrogramClickToSeekSuppressedWhenCrosshairDisabled() {
    SpectrogramItem item;
    item.setWidth(320);
    item.setHeight(180);

    constexpr int binsPerColumn = 8;
    constexpr int totalEstimate = 512;
    QByteArray chunk(totalEstimate * binsPerColumn, '\0');
    item.feedPrecomputedChunk(
        chunk, binsPerColumn, 0, totalEstimate, 0, totalEstimate,
        48000, 1024, true, true, 42);

    item.setDisplayMode(1);
    setTestPosition(item, 5.0);
    item.setCrosshairEnabled(false);  // Crosshair OFF

    QSignalSpy seekSpy(&item, &SpectrogramItem::seekRequested);

    QMouseEvent pressEvent(
        QEvent::MouseButtonPress, QPointF(100.0, 90.0),
        QPointF(100.0, 90.0), Qt::RightButton, Qt::RightButton,
        Qt::NoModifier);
    item.mousePressEvent(&pressEvent);

    QCOMPARE(seekSpy.count(), 0);
}

void SpectrogramSmokeTest::spectrogramLeftClickDoesNotSeek() {
    SpectrogramItem item;
    item.setWidth(320);
    item.setHeight(180);

    constexpr int binsPerColumn = 8;
    constexpr int totalEstimate = 512;
    QByteArray chunk(totalEstimate * binsPerColumn, '\0');
    item.feedPrecomputedChunk(
        chunk, binsPerColumn, 0, totalEstimate, 0, totalEstimate,
        48000, 1024, true, true, 42);

    item.setDisplayMode(1);
    setTestPosition(item, 5.0);
    item.setCrosshairEnabled(true);  // Crosshair ON

    QSignalSpy seekSpy(&item, &SpectrogramItem::seekRequested);

    // Left-click should NOT seek.
    QMouseEvent pressEvent(
        QEvent::MouseButtonPress, QPointF(100.0, 90.0),
        QPointF(100.0, 90.0), Qt::LeftButton, Qt::LeftButton,
        Qt::NoModifier);
    item.mousePressEvent(&pressEvent);

    QCOMPARE(seekSpy.count(), 0);
}

void SpectrogramSmokeTest::spectrogramClickToSeekDisabledInRollingMode() {
    SpectrogramItem item;
    item.setWidth(320);
    item.setHeight(180);

    constexpr int binsPerColumn = 8;
    constexpr int sampleRate = 48000;
    constexpr int hopSize = 1024;
    constexpr int totalEstimate = 512;

    QByteArray chunk(200 * binsPerColumn, '\0');
    for (int i = 0; i < chunk.size(); ++i) {
        chunk[i] = static_cast<char>(i & 0xFF);
    }
    item.feedPrecomputedChunk(
        chunk, binsPerColumn, 0, 200, 0, totalEstimate,
        sampleRate, hopSize, false, true, 42);

    // Rolling mode (default displayMode=0), crosshair enabled.
    // Seek is disabled in rolling mode because the write-order ring
    // buffer history does not realign to the new position.
    item.setDisplayMode(0);
    setTestPosition(item, 3.0);
    item.setCrosshairEnabled(true);

    QSignalSpy seekSpy(&item, &SpectrogramItem::seekRequested);

    QMouseEvent pressEvent(
        QEvent::MouseButtonPress, QPointF(50.0, 90.0),
        QPointF(50.0, 90.0), Qt::RightButton, Qt::RightButton,
        Qt::NoModifier);
    item.mousePressEvent(&pressEvent);

    QCOMPARE(seekSpy.count(), 0);
}

void SpectrogramSmokeTest::spectrogramOverlaysDrawNoPaneSizedImages() {
    // The grids and the crosshair of a 3440 x 719 pane at a scale of 2,
    // refreshed as playback, the pointer and a resize refresh them. No
    // overlay image may approach the pane's 6880 x 1438 device pixels, which
    // would take tens of milliseconds of the render sync to draw and upload.
    QQuickWindow window;
    if (!showOnScreen(window, 2.0)) {
        QSKIP("Needs the offscreen platform's HiDPI test screens");
    }
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    item.setWidth(3440);
    item.setHeight(719);
    item.setDisplayMode(1);
    item.setPlaying(false);
    item.setGridEnabled(true);
    item.setShowTimeLabels(true);
    item.setCrosshairEnabled(true);
    constexpr int bins = 64;
    constexpr int columns = 20'000;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x50'), bins, 0, columns,
        0, columns, 48000, 1024, true, true, 1, false, 1);
    setTestPosition(item, 100.0);
    QHoverEvent hover(QEvent::HoverEnter, QPointF(500.0, 300.0), QPointF(500.0, 300.0), QPointF());
    item.hoverEnterEvent(&hover);
    QSGNode *node = paintSettled(item, nullptr);

    const auto largestOverlayTexture = [&node]() {
        // Every texture under the grid and crosshair layers, which are
        // children 5 to 9, the layer nodes included.
        QSize largest;
        std::function<void(QSGNode *)> visit = [&](QSGNode *visited) {
            if (const auto *texture = dynamic_cast<QSGSimpleTextureNode *>(visited);
                texture != nullptr && !texture->rect().isEmpty() && texture->texture() != nullptr) {
                const QSize size = texture->texture()->textureSize();
                // A crosshair line is a pixel or two thick, however long.
                if (std::min(size.width(), size.height()) > 2
                    && size.width() * size.height() > largest.width() * largest.height()) {
                    largest = size;
                }
            }
            for (int i = 0; i < visited->childCount(); ++i) {
                visit(visited->childAtIndex(i));
            }
        };
        for (int layer = 5; layer <= kCrosshairTimeChild; ++layer) {
            visit(node->childAtIndex(layer));
        }
        return largest;
    };
    const auto checkFrame = [&](const char *what) {
        const QSize largest = largestOverlayTexture();
        QVERIFY2(largest.width() <= 400 && largest.height() <= 100,
                 qPrintable(QStringLiteral("%1: a %2 x %3 overlay image")
                     .arg(QLatin1String(what)).arg(largest.width()).arg(largest.height())));
    };
    QVERIFY(!overlayOnScreen(node, 5).lines.isEmpty());
    QVERIFY(!overlayOnScreen(node, 6).images.isEmpty());
    QVERIFY(!crosshairOnScreen(node).images.isEmpty());
    checkFrame("first frame");

    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_timeGridDirty = true;
    }
    node = item.updatePaintNode(node, nullptr);
    checkFrame("time grid refresh");
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_timeGridDirty = true;
        item.m_freqGridDirty = true;
    }
    node = item.updatePaintNode(node, nullptr);
    checkFrame("both grids' refresh");
    const QPointF to(900.0, 200.0);
    QHoverEvent move(QEvent::HoverMove, to, to, QPointF());
    item.hoverMoveEvent(&move);
    node = item.updatePaintNode(node, nullptr);
    checkFrame("crosshair move");
    item.setHeight(700);
    node = paintSettled(item, node);
    checkFrame("resize");
    delete node;
}

namespace {

// The crosshair's layers in the scene: its vertical line, its value's
// line and plate, and its time's plate.
std::array<QSGOpacityNode *, 3> crosshairLayers(QSGNode *node) {
    return {dynamic_cast<QSGOpacityNode *>(node->childAtIndex(kCrosshairChild)),
            dynamic_cast<QSGOpacityNode *>(node->childAtIndex(kCrosshairValueChild)),
            dynamic_cast<QSGOpacityNode *>(node->childAtIndex(kCrosshairTimeChild))};
}

} // namespace

// The crosshair, its lines and its readout's plates, fades as one, at the
// opacity a viewer's controls give it as they fade (it went at once while
// they faded); the scene keeps its layers where they were.
void SpectrogramSmokeTest::spectrogramCrosshairFadesAsAWhole() {
    QQuickWindow window;
    if (!showOnScreen(window, 2.0)) {
        QSKIP("Needs the offscreen platform's HiDPI test screens");
    }
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    item.setWidth(400);
    item.setHeight(200);
    item.setDisplayMode(1);
    item.setPlaying(false);
    item.setCrosshairEnabled(true);
    constexpr int bins = 64;
    constexpr int columns = 2'000;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x50'), bins, 0, columns,
        0, columns, 48000, 1024, true, true, 1, false, 1);
    setTestPosition(item, 10.0);
    QHoverEvent hover(QEvent::HoverEnter, QPointF(200.0, 100.0), QPointF(200.0, 100.0), QPointF());
    item.hoverEnterEvent(&hover);
    QCOMPARE(item.crosshairOpacity(), 1.0);
    QSGNode *node = paintSettled(item, nullptr);
    // The crosshair's layers, children 7 to 9, over the scale's.
    const std::array<QSGOpacityNode *, 3> layers = crosshairLayers(node);
    for (QSGOpacityNode *layer : layers) {
        QVERIFY(layer != nullptr);
        QCOMPARE(layer->opacity(), 1.0);
    }
    const OverlayOnScreen shown = crosshairOnScreen(node);
    QVERIFY(!shown.images.isEmpty());

    QSignalSpy changes(&item, &SpectrogramItem::crosshairOpacityChanged);
    for (const double opacity : {0.5, 0.0, 1.0}) {
        item.setCrosshairOpacity(opacity);
        QCOMPARE(item.crosshairOpacity(), opacity);
        node = item.updatePaintNode(node, nullptr);
        QCOMPARE(crosshairLayers(node), layers);
        for (QSGOpacityNode *layer : layers) {
            QCOMPARE(layer->opacity(), opacity);
        }
        // Its lines and plates stay laid out while it fades.
        QCOMPARE(crosshairOnScreen(node).images, shown.images);
    }
    QCOMPARE(changes.count(), 3);
    // Out of range, it keeps to 0 to 1.
    item.setCrosshairOpacity(2.0);
    QCOMPARE(item.crosshairOpacity(), 1.0);
    QCOMPARE(changes.count(), 3);
    delete node;
}

// The crosshair's horizontal line and the plate of the frequency and level
// at it fade on their own, as a pan fades them (#766), at their part of
// the crosshair's opacity: its vertical line and the time's plate stay as
// they are, and every plate, the readout's text too, keeps its place.
void SpectrogramSmokeTest::spectrogramCrosshairValueFadesOnItsOwn() {
    QQuickWindow window;
    if (!showOnScreen(window, 2.0)) {
        QSKIP("Needs the offscreen platform's HiDPI test screens");
    }
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    item.setWidth(400);
    item.setHeight(200);
    item.setDisplayMode(1);
    item.setPlaying(false);
    item.setCrosshairEnabled(true);
    constexpr int bins = 64;
    constexpr int columns = 2'000;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x50'), bins, 0, columns,
        0, columns, 48000, 1024, true, true, 1, false, 1);
    setTestPosition(item, 10.0);
    // Left of the playhead in the middle, which the vertical line gives
    // way to.
    QHoverEvent hover(QEvent::HoverEnter, QPointF(150.0, 100.0), QPointF(150.0, 100.0), QPointF());
    item.hoverEnterEvent(&hover);
    QCOMPARE(item.crosshairValueOpacity(), 1.0);
    QSGNode *node = paintSettled(item, nullptr);
    const auto deleteNode = qScopeGuard([&node] { delete node; });
    const std::array<QSGOpacityNode *, 3> layers = crosshairLayers(node);
    for (QSGOpacityNode *layer : layers) {
        QVERIFY(layer != nullptr);
    }
    // The vertical line in the first; the horizontal one and the value's
    // plate in the second; the time's plate in the third.
    const OverlayOnScreen line = overlayOnScreen(node, kCrosshairChild);
    const OverlayOnScreen value = overlayOnScreen(node, kCrosshairValueChild);
    const OverlayOnScreen time = overlayOnScreen(node, kCrosshairTimeChild);
    const double scale = window.effectiveDevicePixelRatio();
    QCOMPARE(line.images.size(), 1);
    QVERIFY(line.images[0].first.width() <= 2.0 / scale + 1e-9);
    QCOMPARE(value.images.size(), 2);
    QVERIFY(value.images[0].first.height() <= 2.0 / scale + 1e-9);
    QVERIFY(value.images[1].first.right() > 300.0);
    QCOMPARE(time.images.size(), 1);
    QVERIFY(time.images[0].first.bottom() > 170.0);
    const QString readout = item.crosshairReadout();
    QCOMPARE(readout.split(QLatin1Char('\n')).size(), 2);

    QSignalSpy changes(&item, &SpectrogramItem::crosshairValueOpacityChanged);
    for (const double crosshair : {1.0, 0.5}) {
        item.setCrosshairOpacity(crosshair);
        for (const double opacity : {0.5, 0.0, 1.0}) {
            item.setCrosshairValueOpacity(opacity);
            QCOMPARE(item.crosshairValueOpacity(), opacity);
            node = item.updatePaintNode(node, nullptr);
            QCOMPARE(crosshairLayers(node), layers);
            QCOMPARE(layers[0]->opacity(), crosshair);
            QCOMPARE(layers[1]->opacity(), crosshair * opacity);
            QCOMPARE(layers[2]->opacity(), crosshair);
            QCOMPARE(overlayOnScreen(node, kCrosshairChild).images, line.images);
            QCOMPARE(overlayOnScreen(node, kCrosshairValueChild).images, value.images);
            QCOMPARE(overlayOnScreen(node, kCrosshairTimeChild).images, time.images);
            QCOMPARE(item.crosshairReadout(), readout);
        }
    }
    QCOMPARE(changes.count(), 6);
    // Out of range, it keeps to 0 to 1.
    item.setCrosshairValueOpacity(-1.0);
    QCOMPARE(item.crosshairValueOpacity(), 0.0);
}

void SpectrogramSmokeTest::spectrogramClickToSeekMatchesCrosshairAtDevicePixels() {
    QQuickWindow window;
    if (!showOnScreen(window, 2.0)) {
        QSKIP("Needs the offscreen platform's HiDPI test screens");
    }
    SpectrogramItem &item = *new SpectrogramItem(window.contentItem());
    item.setWidth(200);
    item.setHeight(100);
    item.setDisplayMode(1);
    item.setPlaying(false);
    item.setCrosshairEnabled(true);
    item.setShowTimeLabels(true);
    constexpr int bins = 8;
    constexpr int columns = 2000;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x60'), bins, 0, columns,
        0, columns, 48000, 1024, true, true, 1, false, 1);
    // Three quarters into column 483, so that the centered view has
    // scrolled by part of a column, and a whole device pixel of it.
    setTestPosition(item, 10.32);
    const QPointF pointer(73.75, 30.0);
    QHoverEvent hover(QEvent::HoverEnter, pointer, pointer, QPointF());
    item.hoverEnterEvent(&hover);
    QSGNode *node = paintSettled(item, nullptr);

    qint64 displayLeft = 0;
    double drawX = 0.0;
    {
        QMutexLocker lock(&item.m_stateMutex);
        displayLeft = item.m_crosshairCachedDisplayLeft;
        drawX = item.m_crosshairCachedDrawX;
        QVERIFY(displayLeft > 0);
        QVERIFY(drawX < 0.0);
        // Drawn on device column 147, the one under the pointer.
        QCOMPARE(item.m_crosshairVerticalLineRect.left(), 147);
    }

    QSignalSpy seekSpy(&item, &SpectrogramItem::seekRequested);
    QMouseEvent press(QEvent::MouseButtonPress, pointer, pointer,
        Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    item.mousePressEvent(&press);
    QCOMPARE(seekSpy.count(), 1);
    const double seconds = seekSpy.at(0).at(0).toDouble();

    // It seeks to the time the crosshair's label shows, which is where the
    // canvas draws device column 147.
    const double columnsPerSecond = 48000.0 / 1024.0;
    QCOMPARE(seconds, (static_cast<double>(displayLeft) + (147 / 2.0 - drawX)) / columnsPerSecond);
    const double column = static_cast<double>(displayLeft) + (147.0 - drawX * 2.0) / 2.0;
    QVERIFY(std::abs(seconds * columnsPerSecond - column) < 1e-9);
    delete node;
}

void SpectrogramSmokeTest::spectrogramSurfaceFollowsTheStretchedDefaultZoom() {
    qmlRegisterType<SpectrogramItem>("FerrousUi", 1, 0, "SpectrogramItem");
    qmlRegisterType<SpectrogramViewFollow>("FerrousUi", 1, 0, "SpectrogramViewFollow");

    QQmlApplicationEngine engine;
    const QUrl baseUrl = QUrl::fromLocalFile(
        QStringLiteral(FERROUS_UI_SOURCE_DIR) + QStringLiteral("/qml/QmlSmokeHarness.qml"));
    QString errorText;
    QScopedPointer<QObject> root(createQmlObjectFromSource(engine, QByteArrayLiteral(R"QML(
import QtQuick 2.15
import "components" as Components
import "viewers" as Viewers

Item {
    id: paletteRoot
    width: 1000
    height: 200
    property alias bridge: bridge

    QtObject {
        id: bridge
        property string playbackState: "Playing"
        property int spectrogramViewMode: 0
        property int spectrogramDisplayMode: 1
        property real dbRange: 90
        property bool logScale: false
        property bool spectrogramFrequencyCap: false
        property bool showFps: false
        property int sampleRateHz: 48000
        property bool showSpectrogramCrosshair: false
        property bool showSpectrogramScale: true
        property bool spectrogramZoomEnabled: true
        property bool stretchShortTracks: true
        property int channelButtonsVisibility: 1
        property var mutedChannels: []
        property var soloedChannels: []
        property real lastZoomRequest: 0
        property int zoomRequests: 0
        signal precomputedSpectrogramChannelsReady(int channelCount, bool bufferReset)
        signal playbackChanged()
        function isChannelSilent(channelIndex) { return false }
        function setSpectrogramZoomLevel(level) { lastZoomRequest = level; ++zoomRequests }
        function registerSpectrogramItem(item, channelIndex) {}
        function unregisterSpectrogramItem(item) {}
        function setSpectrogramWidgetWidth(width) {}
    }

    Components.UiPalette { id: palette; windowRoot: paletteRoot }

    Viewers.SpectrogramSurface {
        id: surface
        objectName: "spectrogramSurface"
        anchors.fill: parent
        uiBridge: bridge
        uiPalette: palette
    }
}
)QML"), baseUrl, &errorText));
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *bridge = qvariant_cast<QObject *>(root->property("bridge"));
    auto *surface = qobject_cast<QQuickItem *>(root->findChild<QObject *>(QStringLiteral("spectrogramSurface")));
    QVERIFY(bridge != nullptr && surface != nullptr);
    SpectrogramItem *item = nullptr;
    QTRY_VERIFY((item = qobject_cast<SpectrogramItem *>(findQuickItemByObjectName(
                     surface, QStringLiteral("spectrogramPaneItem")))) != nullptr);
    QCOMPARE(item->width(), 1000.0);
    const auto zoom = [surface]() { return surface->property("zoomLevel").toDouble(); };
    QCOMPARE(zoom(), 1.0);
    QCOMPARE(surface->property("defaultZoomLevel").toDouble(), 1.0);

    // A second at 48 kHz, which the backend starts at zoom 1 and does not
    // know the length of yet.
    constexpr int bins = 4;
    constexpr quint64 frames = 48'000;
    const int end = static_cast<int>(ferrous_ffi_spectrogram_decoded_end_column(frames, 8192, 1.0f, 48'000));
    item->feedPrecomputedChunk(QByteArray(), bins, 0, 0, 0, end, 48'000, 1024, false, true, 5, true,
                               0, 0, 8192, 0, 0);
    item->feedPrecomputedChunk(QByteArray(16 * bins, '\x40'), bins, 0, 16, 0, end, 48'000, 1024,
                               false, false, 5, false, 0, 0, 8192, 0, 0);
    QCOMPARE(zoom(), 1.0);
    const int requestsBefore = bridge->property("zoomRequests").toInt();

    // Its length arrives: the view follows the stretched default, as a
    // zoom of the wheel does, and the backend restarts for it.
    item->feedPrecomputedChunk(QByteArray(16 * bins, '\x40'), bins, 0, 16, 16, end, 48'000, 1024,
                               false, false, 5, false, 0, 0, 8192, frames, end);
    const double fit = ferrous_ffi_spectrogram_fit_zoom(frames, 8192, 48'000, 1000);
    QVERIFY(fit > 16.0);
    QCOMPARE(surface->property("defaultZoomLevel").toDouble(), fit);
    QCOMPARE(zoom(), fit);
    QCOMPARE(item->zoomLevel(), fit);
    QTRY_VERIFY(bridge->property("zoomRequests").toInt() > requestsBefore);
    QCOMPARE(static_cast<float>(bridge->property("lastZoomRequest").toDouble()), static_cast<float>(fit));

    // The wheel zooms out from it, and back in no further than it.
    const auto wheel = [item](int angle) {
        QWheelEvent event(QPointF(500, 100), QPointF(500, 100), QPoint(), QPoint(0, angle),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        item->wheelEvent(&event);
    };
    wheel(-120);
    QVERIFY(qAbs(zoom() - fit / 1.25) < 1e-9);
    for (int i = 0; i < 3; ++i) {
        wheel(120);
    }
    QCOMPARE(zoom(), fit);

    // A zoom the user chose stays when the default moves.
    QVERIFY(surface->setProperty("_widgetZoomLevel", 3.0));
    QCOMPARE(item->zoomLevel(), 3.0);
    bridge->setProperty("stretchShortTracks", false);
    QCOMPARE(surface->property("defaultZoomLevel").toDouble(), 1.0);
    QCOMPARE(zoom(), 3.0);
    bridge->setProperty("stretchShortTracks", true);
    QCOMPARE(zoom(), 3.0);

    // Reset Zoom returns to the stretched default, which follows the
    // setting and the plot's width from then on.
    QVERIFY(QMetaObject::invokeMethod(surface, "resetZoom"));
    QCOMPARE(zoom(), fit);
    QCOMPARE(item->zoomLevel(), fit);
    bridge->setProperty("stretchShortTracks", false);
    QCOMPARE(zoom(), 1.0);
    QCOMPARE(item->zoomLevel(), 1.0);
    bridge->setProperty("stretchShortTracks", true);
    QCOMPARE(zoom(), fit);
    root->setProperty("width", 1500);
    QTRY_COMPARE(item->width(), 1500.0);
    const double wider = ferrous_ffi_spectrogram_fit_zoom(frames, 8192, 48'000, 1500);
    QVERIFY(wider > fit);
    QCOMPARE(zoom(), wider);
    QCOMPARE(item->zoomLevel(), wider);

    // A zoom the user chose deeper than 16x keeps to the limit once it
    // drops, in the surface and the item alike; one within it stays.
    QVERIFY(surface->setProperty("_widgetZoomLevel", wider));
    bridge->setProperty("stretchShortTracks", false);
    QCOMPARE(surface->property("maximumZoomLevel").toDouble(), 16.0);
    QCOMPARE(zoom(), 16.0);
    QCOMPARE(item->zoomLevel(), 16.0);
    QCOMPARE(surface->property("_widgetZoomLevel").toDouble(), 16.0);
    bridge->setProperty("stretchShortTracks", true);
    QCOMPARE(zoom(), 16.0);
    QCOMPARE(item->zoomLevel(), 16.0);
    QVERIFY(surface->setProperty("_widgetZoomLevel", 8.0));
    bridge->setProperty("stretchShortTracks", false);
    QCOMPARE(zoom(), 8.0);
    QCOMPARE(item->zoomLevel(), 8.0);
}

std::unique_ptr<QmlSmokeTest> makeSpectrogramSmokeTest(const QString &userDirectoriesParent) {
    return std::make_unique<SpectrogramSmokeTest>(userDirectoriesParent);
}

#include "tst_qml_smoke_spectrogram.moc"
