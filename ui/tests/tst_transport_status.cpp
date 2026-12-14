// SPDX-License-Identifier: GPL-3.0-or-later

// The transport and the status bar of #373: the flat transport buttons and
// the one Play/Pause button, the seek waveform's colours, contrast and
// states as drawn, the time readout, the volume slider's hover and focus,
// and the status bar's playback, repeat, format, scan, Last.fm and issue
// states.

#include <QAccessible>
#include <QApplication>
#include <QColor>
#include <QElapsedTimer>
#include <QFile>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QLocale>
#include <QMutex>
#include <QMutexLocker>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <Kirigami/Platform/Units>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

#include "InputModality.h"
#include "Localization.h"
#include "StandardKeys.h"
#include "TestColor.h"
#include "TestItems.h"
#include "TestMainWindow.h"
#include "TestMessages.h"
#include "TestMotion.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"
#include "WaveformItem.h"

namespace {

// The colours of a Breeze scheme that UiPalette reads, from Breeze's
// .colors files.
struct Scheme {
    QString window;
    QString view;
    QString text;
    QString inactiveText;
    QString highlight;
    QString negative;
    QString button;
    // The Header colour set's background, which the transport takes, as
    // Kirigami's platform theme gives it.
    QString header;
};

const Scheme kBreezeDark{QStringLiteral("#202326"), QStringLiteral("#141618"), QStringLiteral("#fcfcfc"),
                         QStringLiteral("#a1a9b1"), QStringLiteral("#3daee9"), QStringLiteral("#da4453"),
                         QStringLiteral("#292c30"), QStringLiteral("#292c30")};
// A dark scheme with a darker accent, whose waveform needs more than 50%
// to keep 3:1.
const Scheme kPurpleDark{QStringLiteral("#2a2e32"), QStringLiteral("#1b1e20"), QStringLiteral("#eff0f1"),
                         QStringLiteral("#a1a9b1"), QStringLiteral("#9b59b6"), QStringLiteral("#da4453"),
                         QStringLiteral("#31363b"), QStringLiteral("#31363b")};
const Scheme kBreezeLight{QStringLiteral("#eff0f1"), QStringLiteral("#ffffff"), QStringLiteral("#232629"),
                          QStringLiteral("#707d8a"), QStringLiteral("#3daee9"), QStringLiteral("#da4453"),
                          QStringLiteral("#fcfcfc"), QStringLiteral("#dee0e2")};

const Scheme &breeze(bool dark) {
    return dark ? kBreezeDark : kBreezeLight;
}

// A window in `scheme` with the transport and the status bar over a fake
// bridge and an error controller.
QByteArray harnessQml(const Scheme &scheme, int width) {
    return QStringLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import "components" as Components
import "controllers" as Controllers
import "panes" as Panes

ApplicationWindow {
    id: window
    width: %8
    height: 300
    visible: true
    palette.window: "%1"
    palette.base: "%2"
    palette.text: "%3"
    palette.windowText: "%3"
    palette.button: "%7"
    palette.buttonText: "%3"
    property alias bridge: bridge
    property alias tokens: tokens
    property alias errors: errors
    property alias startButton: startButton
    property alias statusBar: statusBar
    // How often Space reached the Play/Pause shortcut.
    property int playPauseCount: 0
    property real positionSeconds: 77
    property string positionText: "01:17"
    property var seeks: []
    // Whether a seek holds the position at its target as it is sent, as
    // the app's playback clock does (BridgeClient::seek).
    property bool seeksHold: false
    // A mute as the playback controller's: the volume put aside, and 0.
    property bool muted: false
    property real mutedVolume: 1.0
    // A zoomed plot's view, for the seek bar's band.
    readonly property QtObject viewPlot: QtObject {
        property real visibleStartSeconds: NaN
        property real visibleEndSeconds: NaN
    }

    QtObject {
        id: bridge
        property bool connected: true
        property string backendFailure: ""
        property real durationSeconds: 229
        property string durationText: "03:49"
        property string playbackState: "Playing"
        property real volume: 0.8
        property var waveformPeaksPacked: ""
        property real waveformCoverageSeconds: 0
        property bool waveformComplete: false
        property bool waveformEndsEarly: false
        property string currentTrackPath: ""
        property int queueLength: 0
        property string playingQueueLengthText: ""
        property int repeatMode: 0
        property bool shuffleEnabled: false
        property bool stopAfterCurrent: false
        property string currentTrackFormatLabel: "FLAC"
        property string currentTrackChannelLayoutText: "Stereo"
        property bool moggLayoutAvailable: false
        property bool automaticMoggLayout: false
        function setAutomaticMoggLayout(automatic) { automaticMoggLayout = automatic }
        property var audioTracks: []
        property int audioTrack: 0
        function selectAudioTrack(number) { audioTrack = number }
        property int currentTrackBitDepth: 16
        property int currentTrackSampleRateHz: 44100
        property int currentTrackCurrentBitrateKbps: 557
        property bool libraryScanInProgress: false
        property int libraryScanProcessed: 0
        property int libraryScanDiscovered: 0
        property int libraryScanTotal: -1
        property var libraryRootEntries: []
        property bool lastFmShowScrobbleProgress: true
        property bool lastFmScrobblingEnabled: true
        property int lastFmAuthState: 2
        property bool lastFmScrobblingPaused: false
        property int lastFmScrobbleState: 0
        property int lastFmScrobbleIneligibility: 0
        property int lastFmScrobbleListenedMs: 0
        property int lastFmScrobbleThresholdMs: 0
        property string lastFmScrobbleMessage: ""
        property int lastFmPendingScrobbleCount: 0
        property bool showReplayGainInStatusBar: true
        property int replayGainSource: 0
        property real replayGainSourceDb: 0
        property real replayGainAppliedPreampDb: 0
        property real replayGainAppliedDb: 0
        property bool replayGainPeakLimited: false
        property int replayGainAuto: 0
        property int replayGainMode: 0
        function setLastFmScrobblingPaused(paused) { lastFmScrobblingPaused = paused }
        signal trackIdentityChanged()
    }

    Action { id: previousAction; text: "P&revious"; icon.name: "media-skip-backward"; shortcut: "Ctrl+Left" }
    Action { id: playAction; text: "Play"; icon.name: "media-playback-start" }
    Action { id: pauseAction; text: "Pause"; icon.name: "media-playback-pause" }
    // Space plays and pauses, as in the main window: a focused control
    // that takes Space must keep it from this shortcut.
    Action {
        id: playPauseAction
        text: "&Pause"
        shortcut: "Space"
        onTriggered: window.playPauseCount += 1
    }
    Action { id: stopAction; text: "&Stop"; icon.name: "media-playback-stop"; shortcut: "Ctrl+Shift+Space" }
    Action { id: nextAction; text: "&Next"; icon.name: "media-skip-forward"; shortcut: "Ctrl+Right" }
    Action { id: muteAction; text: "&Mute"; shortcut: "Ctrl+Shift+M" }

    Controllers.ErrorController {
        id: errors
    }

    Item {
        anchors.fill: parent
        Kirigami.Theme.inherit: false
        Kirigami.Theme.backgroundColor: "%1"
        Kirigami.Theme.textColor: "%3"
        Kirigami.Theme.disabledTextColor: "%4"
        Kirigami.Theme.highlightColor: "%5"
        Kirigami.Theme.negativeTextColor: "%6"

        Components.UiPalette {
            id: tokens
            windowRoot: window
        }

        Column {
            anchors.fill: parent

            Button {
                id: startButton
                text: "Start"
            }

            Panes.TransportBar {
                objectName: "transportBar"
                width: parent.width
                // The Header colour set's background, as the platform
                // theme gives it to the transport's colour set.
                Kirigami.Theme.backgroundColor: "%9"
                uiBridge: bridge
                uiPalette: tokens
                previousAction: previousAction
                playAction: playAction
                pauseAction: pauseAction
                stopAction: stopAction
                nextAction: nextAction
                playPauseAction: playPauseAction
                muteAction: muteAction
                volumeMuted: window.muted
                mutedVolume: window.mutedVolume
                keyboardSeekStepSeconds: 5
                displayedPositionSeconds: window.positionSeconds
                positionText: window.positionText
                viewPlot: window.viewPlot
                toggleMutedVolume: function() {
                    if (window.muted) {
                        window.muted = false
                        bridge.volume = window.mutedVolume
                    } else {
                        window.mutedVolume = bridge.volume
                        window.muted = true
                        bridge.volume = 0
                    }
                }
                setAppVolume: function(value) {
                    if (value > 0) {
                        window.muted = false
                    }
                    bridge.volume = value
                }
                normalizedVolumeValue: function(value) { return value }
                seekCommitted: function(value) {
                    window.seeks = window.seeks.concat([value])
                    if (window.seeksHold) {
                        window.positionSeconds = value
                    }
                }
            }

            Panes.StatusBar {
                id: statusBar
                objectName: "statusBar"
                width: parent.width
                uiBridge: bridge
                uiPalette: tokens
                themeIsDark: tokens.themeIsDark
                errorController: errors
            }
        }
    }
}
)QML")
        .arg(scheme.window, scheme.view, scheme.text, scheme.inactiveText, scheme.highlight, scheme.negative,
             scheme.button)
        .arg(width)
        .arg(scheme.header)
        .toUtf8();
}

QString formatErrors(const QList<QQmlError> &errors) {
    QStringList lines;
    for (const QQmlError &error : errors) {
        lines << error.toString();
    }
    return lines.join(QLatin1Char('\n'));
}

// The harness window, shown and active, with the focus on its start button.
struct Harness {
    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QQuickWindow *window = nullptr;
    QObject *bridge = nullptr;
    QObject *tokens = nullptr;
    QObject *errors = nullptr;

    // Why load() failed.
    QString error;

    bool load(const Scheme &scheme = kBreezeDark, int width = 1600) {
        QQmlComponent component(&engine);
        component.setData(harnessQml(scheme, width),
                          QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/TransportStatusHarness.qml")));
        root.reset(component.create());
        if (!root) {
            error = formatErrors(component.errors());
            return false;
        }
        window = qobject_cast<QQuickWindow *>(root.get());
        bridge = root->property("bridge").value<QObject *>();
        tokens = root->property("tokens").value<QObject *>();
        errors = root->property("errors").value<QObject *>();
        if (window == nullptr || bridge == nullptr || tokens == nullptr || errors == nullptr
            || !QTest::qWaitForWindowExposed(window)) {
            error = QStringLiteral("the harness did not show");
            return false;
        }
        window->requestActivate();
        if (!QTest::qWaitForWindowActive(window)) {
            error = QStringLiteral("the harness did not become active");
            return false;
        }
        auto *start = root->property("startButton").value<QQuickItem *>();
        start->forceActiveFocus(Qt::TabFocusReason);
        return start->hasActiveFocus();
    }

    // An issue for the status bar, of `category` and `severity`, as the
    // error controller is told one; it logs each as a warning, which the
    // test drops.
    bool reportIssue(int category, int severity, const QString &message,
                     const QString &subject = QString()) const {
        const bool reported = QMetaObject::invokeMethod(errors, "report", Q_ARG(QVariant, category),
                                                        Q_ARG(QVariant, severity), Q_ARG(QVariant, subject),
                                                        Q_ARG(QVariant, message), Q_ARG(QVariant, QString()),
                                                        Q_ARG(QVariant, false));
        takeCapturedMessages();
        return reported;
    }

    QQuickItem *item(const QString &name) const {
        return root->findChild<QQuickItem *>(name);
    }

    QColor token(const char *name) const {
        return tokens->property(name).value<QColor>();
    }

    // The seek playhead's amber, a mark's: on dark the map's, on light 3:1
    // on the transport's chrome.
    QColor playhead() const {
        return item(QStringLiteral("transportBar"))->property("seekPlayheadColor").value<QColor>();
    }

    // The transport's chrome: its Header colour set's background.
    QColor transportChrome() const {
        return item(QStringLiteral("transportBar"))->property("chromeColor").value<QColor>();
    }
};

// The engine's Kirigami.Units, whose durations Plasma's animation speed
// sets: with animations off, short is 0 and long is clamped to 1 ms.
Kirigami::Platform::Units *unitsOf(QQuickItem *item) {
    return qobject_cast<Kirigami::Platform::Units *>(
        evaluateOn(item, QStringLiteral("Kirigami.Units")).value<QObject *>());
}

// Rows of Breeze Dark and Breeze Light, in a column "dark".
void addThemeRows() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// Tooltips with no delay, for a test of when one shows rather than how
// soon: the delay is Kirigami's.
void showToolTipsAtOnce(QQuickItem *item) {
    unitsOf(item)->setToolTipDelay(0);
}

// The status bar's tooltip of `item`, a plain-text tooltip of its own.
QObject *statusToolTip(QQuickItem *item) {
    const QList<QObject *> children = item->findChildren<QObject *>(Qt::FindDirectChildrenOnly);
    for (QObject *child : children) {
        if (child->objectName().endsWith(QStringLiteral("ToolTip")) && child->property("message").isValid()) {
            return child;
        }
    }
    return nullptr;
}

QString toolTipText(QQuickItem *item) {
    QObject *tip = statusToolTip(item);
    return tip != nullptr ? tip->property("message").toString()
                          : evaluateOn(item, QStringLiteral("ToolTip.text")).toString();
}

bool toolTipShown(QQuickItem *item) {
    QObject *tip = statusToolTip(item);
    return tip != nullptr ? tip->property("visible").toBool()
                          : evaluateOn(item, QStringLiteral("ToolTip.visible")).toBool();
}

// The tooltip of a transport button or Mute, and its text.
QObject *buttonToolTip(QQuickItem *button) {
    return button->findChild<QObject *>(QStringLiteral("transportButtonToolTip"));
}

// The action a band tooltip names and, after it, its shortcut: "Next"
// and "Ctrl+Right" as "Next | Ctrl+Right".
QString buttonToolTipText(QQuickItem *button) {
    QObject *tip = buttonToolTip(button);
    if (tip == nullptr) {
        return {};
    }
    const QString shortcut = tip->property("shortcut").toString();
    return tip->property("message").toString() + (shortcut.isEmpty() ? QString() : QStringLiteral(" | ") + shortcut);
}

QString accessibleText(QQuickItem *item, QAccessible::Text text) {
    QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(item);
    return accessible != nullptr ? accessible->text(text) : QString();
}

QColor withAlpha(const QColor &color, double alpha) {
    QColor result = color;
    result.setAlphaF(static_cast<float>(alpha));
    return result;
}

QColor pixelAt(const QImage &image, const QPointF &scenePoint, qreal scale) {
    return image.pixelColor(static_cast<int>(std::floor(scenePoint.x() * scale)),
                            static_cast<int>(std::floor(scenePoint.y() * scale)));
}

// Full-scale peaks: the waveform fills its ±12 px everywhere.
QByteArray fullScalePeaks() {
    return QByteArray(800, static_cast<char>(255));
}

// The window drawn, with the scale of its image to the scene: the grab
// polishes and draws the window as it is now.
QImage grabbed(QQuickWindow *window, qreal *scale) {
    const QImage image = window->grabWindow();
    *scale = window->width() > 0 && !image.isNull() ? static_cast<qreal>(image.width()) / window->width() : 1.0;
    return image;
}

// The scene x of the playhead's line at `fraction` of the way along the
// seek bar: its left edge moves over the bar's whole device pixels less
// the line's two.
qreal playheadLeftAt(QQuickItem *seek, double fraction) {
    const QRectF bar = sceneRect(seek);
    return bar.left() + std::round(fraction * (std::floor(bar.width() + 1e-6) - 2.0));
}

// What the harness's seek bar sent, in order.
QVariantList seeksOf(const Harness &harness) {
    return harness.root->property("seeks").value<QJSValue>().toVariant().toList();
}

// Steps `animations` a frame at a time until `done`, for up to 2 s of
// animation time: for checks of where a fade or a tint ends, which then
// waits for no real time. Whether it came to `done`.
template <typename Done>
bool stepUntil(SteppedAnimationDriver &animations, Done done) {
    for (int elapsed = 0; !done(); elapsed += 16) {
        if (elapsed >= 2000) {
            return false;
        }
        (void)animations.step(16);
    }
    return true;
}

// The glyph a transport button draws.
QQuickItem *glyphOf(QQuickItem *button) {
    QList<QQuickItem *> pending{button};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeFirst();
        if (item == nullptr) {
            continue;
        }
        if (item->objectName() == QStringLiteral("transportButtonGlyph")) {
            return item;
        }
        pending.append(item->childItems());
    }
    return nullptr;
}

} // namespace

class TransportStatusTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void muteButtonIsClearOfTheVolumeGroove_data();
    void muteButtonIsClearOfTheVolumeGroove();
    void previousGlyphStartsOnTheContentEdge_data();
    void previousGlyphStartsOnTheContentEdge();
    void playPauseIsOneButtonThatShowsTheState();
    void transportToolTipsNameTheShortcut_data();
    void transportToolTipsNameTheShortcut();
    void transportButtonsAreOffWhereTheyCannotAct();
    void transportToolTipsOpenUnderTheBand();
    void seekWaveformMeetsItsContrastAsDrawn_data();
    void seekWaveformMeetsItsContrastAsDrawn();
    void seekViewBandMarksTheViewBehindTheWaveform_data();
    void seekViewBandMarksTheViewBehindTheWaveform();
    void seekViewBandStaysFindableAtDeepZoom();
    void seekViewBandIsDecorationOnly();
    void seekHoverDrawsALineAndANativeToolTip();
    void seekReleaseHandsTheTimeBoxToTheHover_data();
    void seekReleaseHandsTheTimeBoxToTheHover();
    void seekReleaseOffTheBarHidesTheTimeBox();
    void seekHoverLineReadsOverThePlayedPart_data();
    void seekHoverLineReadsOverThePlayedPart();
    void seekHoverLineStaysWithTheBoxAfterASeek_data();
    void seekHoverLineStaysWithTheBoxAfterASeek();
    void transportButtonsDrawTheAppsFocusRing_data();
    void transportButtonsDrawTheAppsFocusRing();
    void seekWithoutATrackIsALineAndNoTime();
    void seekStoppedWithATrackKeepsItsLengthAndWaveform_data();
    void seekStoppedWithATrackKeepsItsLengthAndWaveform();
    void seekStoppedShowsNoOtherTracksWaveform();
    void seekShowsNoOtherTracksWaveformInAnyState_data();
    void seekShowsNoOtherTracksWaveformInAnyState();
    void transportStaysTheTrackThroughATrackChange();
    void seekMarksWhereTheFileEnds_data();
    void seekMarksWhereTheFileEnds();
    void issuesButtonNamesTheEndsEarlyIssue_data();
    void issuesButtonNamesTheEndsEarlyIssue();
    void seekPlayheadMovesAcrossAShortTrack_data();
    void seekPlayheadMovesAcrossAShortTrack();
    void seekPlayheadWaitsAtTheStartWithoutALength_data();
    void seekPlayheadWaitsAtTheStartWithoutALength();
    void seekPlayheadThroughAZeroLengthFileThatFails();
    void timeReadoutShowsPositionAndLength();
    void timeReadoutFollowsTheSeekGesture();
    void volumeMuteKeepsTheThumb_data();
    void volumeMuteKeepsTheThumb();
    void volumeToolTipFollowsTheDrag();
    void volumeToolTipShowsAtOnceOnAPress();
    void statusBarPlaybackStateKeepsItsRoom_data();
    void statusBarPlaybackStateKeepsItsRoom();
    void statusBarShowsRepeatAndShuffleInWords();
    void statusBarSelectsVideoAudioAndMoggLayout();
    void statusBarFormatShowsWhatFitsWhole();
    void statusBarShowsTheReplayGainAfterTheFormatAndInItsTooltip();
    void statusBarFormatGivesItsReplayGainToTheKeyboard();
    void statusBarFormatIsATabStopOnlyWhereFocusShowsMore();
    void statusBarFormatKeepsItsPlace_data();
    void statusBarFormatKeepsItsPlace();
    void statusBarReplayGainKeepsItsPlaceAsTheBitrateChanges_data();
    void statusBarReplayGainKeepsItsPlaceAsTheBitrateChanges();
    void statusBarShowsTheScanWithItsBar();
    void statusBarFitsATagLoadBesideEveryGroup_data();
    void statusBarFitsATagLoadBesideEveryGroup();
    void statusBarScanBarReadsAsAShare_data();
    void statusBarScanBarReadsAsAShare();
    void statusBarScanBarFillsOnlyOnceTheRescanEnds();
    void statusBarScanWithoutATotalIsStill();
    void statusBarScanKeepsItsPlaceWhileItCounts_data();
    void statusBarScanKeepsItsPlaceWhileItCounts();
    void lastFmSlotShowsEachState();
    void lastFmSlotCountsTheTimeLeftFromTheListenedTime();
    void lastFmSlotHidesWithTheTrackSectionsWhileTheEngineIsDown();
    void lastFmSlotToolTipShowsOnKeyboardFocus();
    void lastFmKeyboardMenuOpensAboveTheBar_data();
    void lastFmKeyboardMenuOpensAboveTheBar();
    void lastFmListeningNeverFillsTheBar();
    void statusBarNamesAStoppedEngineInPlainWords();
    void statusBarEngineErrorShowsItsToolTipOverItsGlyphAndFromTheKeyboard();
    void issuesButtonShowsNewSeenAndOpen_data();
    void issuesButtonShowsNewSeenAndOpen();
    void issuesGlyphTakesTheMostSevereNewIssue_data();
    void issuesGlyphTakesTheMostSevereNewIssue();
    void transportAndStatusBarGrowWithALargeFont();
};

void TransportStatusTest::initTestCase() {
    startCapturingMessages();
    QVERIFY2(!QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                     QStringLiteral("icons/breeze/index.theme"))
                  .isEmpty(),
             "The Breeze icon theme is missing: install breeze-icon-theme (docs/INSTALL.md)");
}

void TransportStatusTest::cleanup() {
    const QStringList list = takeCapturedMessages();
    QVERIFY2(list.isEmpty(), qPrintable(list.join(QLatin1Char('\n'))));
}

void TransportStatusTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

void TransportStatusTest::playPauseIsOneButtonThatShowsTheState() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *button = harness.item(QStringLiteral("transportButton_playPause"));
    QQuickItem *play = harness.item(QStringLiteral("transportPlayPauseGlyph_play"));
    QQuickItem *pause = harness.item(QStringLiteral("transportPlayPauseGlyph_pause"));
    QVERIFY(button && play && pause);
    const auto actionText = [button]() {
        auto *action = button->property("action").value<QObject *>();
        return action != nullptr ? action->property("text").toString() : QString();
    };
    SteppedAnimationDriver animations;
    const auto shows = [&](QQuickItem *glyph, QQuickItem *other) {
        return stepUntil(animations, [&] { return glyph->opacity() == 1.0 && !other->isVisible(); });
    };

    // Playing: Pause.
    QCOMPARE(actionText(), QStringLiteral("Pause"));
    QCOMPARE(accessibleText(button, QAccessible::Name), QStringLiteral("Pause"));
    QVERIFY(shows(pause, play));

    // Paused and stopped: Play. The glyphs cross-fade.
    for (const QString &state : {QStringLiteral("Paused"), QStringLiteral("Stopped")}) {
        harness.bridge->setProperty("playbackState", state);
        QCOMPARE(actionText(), QStringLiteral("Play"));
        QCOMPARE(accessibleText(button, QAccessible::Name), QStringLiteral("Play"));
        QVERIFY(shows(play, pause));
    }
    harness.bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QCOMPARE(actionText(), QStringLiteral("Pause"));
    QVERIFY(shows(pause, play));

    // A click triggers what it shows.
    auto *pauseAction = button->property("action").value<QObject *>();
    QSignalSpy paused(pauseAction, SIGNAL(triggered(QObject*)));
    QTest::mouseClick(harness.window, Qt::LeftButton, Qt::NoModifier, sceneCentre(button));
    QTRY_COMPARE(paused.count(), 1);
}

void TransportStatusTest::transportToolTipsNameTheShortcut_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// The band's tooltips name the action and, after it, its shortcut, in the
// tooltip's secondary text, 12 px on, with no middle dot between: in the
// action's colour, behind " · ", the shortcut competed with the action's
// name.
void TransportStatusTest::transportToolTipsNameTheShortcut() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QQuickItem *next = harness.item(QStringLiteral("transportButton_next"));
    QQuickItem *stop = harness.item(QStringLiteral("transportButton_stop"));
    QQuickItem *playPause = harness.item(QStringLiteral("transportButton_playPause"));
    QVERIFY(next && stop && playPause);
    QQuickItem *mute = harness.item(QStringLiteral("muteButton"));
    QVERIFY(mute != nullptr);
    QCOMPARE(buttonToolTipText(next), QStringLiteral("Next | Ctrl+Right"));
    QCOMPARE(buttonToolTipText(stop), QStringLiteral("Stop | Ctrl+Shift+Space"));
    // Play and Pause have no shortcut of their own: Space toggles them
    // (Previous named its shortcut and Pause none).
    QCOMPARE(buttonToolTipText(playPause), QStringLiteral("Pause | Space"));
    harness.bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_COMPARE(buttonToolTipText(playPause), QStringLiteral("Play | Space"));
    harness.bridge->setProperty("playbackState", QStringLiteral("Playing"));
    // Mute names its shortcut as the others do (it said "Mute" alone).
    QCOMPARE(buttonToolTipText(mute), QStringLiteral("Mute | Ctrl+Shift+M"));
    QVERIFY(QMetaObject::invokeMethod(mute, "clicked"));
    QTRY_COMPARE(buttonToolTipText(mute), QStringLiteral("Unmute | Ctrl+Shift+M"));
    // Keyboard focus shows it, as hover does.
    showToolTipsAtOnce(next);
    next->forceActiveFocus(Qt::TabFocusReason);
    QObject *tip = buttonToolTip(next);
    QTRY_VERIFY(tip->property("opened").toBool());

    // As shown: the action in the tooltip's text, the shortcut after it on
    // the same line, 12 px on, in a quieter colour still 4.5:1 on the
    // tooltip, and no dot anywhere.
    auto *content = tip->property("contentItem").value<QQuickItem *>();
    auto *box = tip->property("background").value<QQuickItem *>();
    QVERIFY(content != nullptr && box != nullptr);
    QQuickItem *action = content->findChild<QQuickItem *>(QStringLiteral("bandToolTipAction"));
    QQuickItem *shortcut = content->findChild<QQuickItem *>(QStringLiteral("bandToolTipShortcut"));
    QVERIFY(action != nullptr && shortcut != nullptr);
    QVERIFY(shortcut->isVisible());
    QCOMPARE(action->property("text").toString(), QStringLiteral("Next"));
    QCOMPARE(shortcut->property("text").toString(), QStringLiteral("Ctrl+Right"));
    const QRectF actionRect = sceneRect(action);
    const QRectF shortcutRect = sceneRect(shortcut);
    QCOMPARE(shortcutRect.left() - actionRect.right(), 12.0);
    QCOMPARE(shortcutRect.top(), actionRect.top());
    QVERIFY(sceneRect(box).contains(shortcutRect));
    const QColor fill = box->property("color").value<QColor>();
    const QColor actionInk = action->property("color").value<QColor>();
    const QColor shortcutInk = shortcut->property("color").value<QColor>();
    const QString inks = QStringLiteral("action %1, shortcut %2, on %3")
                             .arg(actionInk.name(), shortcutInk.name(), fill.name());
    QVERIFY2(contrastRatio(shortcutInk, fill) >= 4.5, qPrintable(inks));
    QVERIFY2(contrastRatio(actionInk, fill) >= contrastRatio(shortcutInk, fill) + 1.5, qPrintable(inks));
    QTRY_COMPARE(tip->property("opacity").toReal(), 1.0);
    qreal scale = 1.0;
    const QImage drawn = grabbed(harness.window, &scale);
    QVERIFY(!drawn.isNull());
    for (QQuickItem *text : {action, shortcut}) {
        QVERIFY(!text->property("text").toString().contains(QChar(0x00b7)));
    }
    // Drawn: the shortcut's ink is the quieter one, as set.
    const auto inkiest = [&](const QRectF &area) {
        double best = 0;
        for (qreal y = std::floor(area.top()) + 0.5; y < area.bottom(); ++y) {
            for (qreal x = std::floor(area.left()) + 0.5; x < area.right(); ++x) {
                best = std::max(best, contrastRatio(pixelAt(drawn, QPointF(x, y), scale), fill));
            }
        }
        return best;
    };
    QVERIFY2(inkiest(actionRect) > inkiest(shortcutRect) + 1.0,
             qPrintable(inks + QStringLiteral(": drawn %1 and %2").arg(inkiest(actionRect)).arg(inkiest(shortcutRect))));

    // A tooltip without a shortcut is the action alone.
    tip->setProperty("shortcut", QString());
    QVERIFY(!shortcut->isVisible());
    QTRY_COMPARE(content->implicitWidth(), action->implicitWidth());
}

// A button that cannot act shows Breeze's disabled state, as the Playback
// menu's item of its action does: its glyph dimmed once, by Kirigami's
// disabled icon, from the text colour (tinted the disabled text colour too,
// it was dimmed twice and all but vanished), no hover, no click, no Tab
// stop; its action stays on for the shortcuts. It
// keeps that through a change of its action (Play to Pause) or of the
// action's own state, which the button copies.
void TransportStatusTest::transportButtonsAreOffWhereTheyCannotAct() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QQuickItem *stop = harness.item(QStringLiteral("transportButton_stop"));
    QQuickItem *playPause = harness.item(QStringLiteral("transportButton_playPause"));
    QVERIFY(transport && stop && playPause);
    QObject *stopAction = qvariant_cast<QObject *>(stop->property("action"));
    QVERIFY(stopAction != nullptr);
    QQuickItem *glyph = glyphOf(stop);
    QVERIFY(glyph != nullptr);
    QVERIFY(stop->isEnabled());
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("text")));

    transport->setProperty("stopCanAct", false);
    QVERIFY(!stop->isEnabled());
    QVERIFY(stopAction->property("enabled").toBool());
    // Off with its button, so Kirigami draws it disabled, in the text
    // colour: dimmed once.
    const QColor disabled = evaluateOn(stop, QStringLiteral("Kirigami.Theme.disabledTextColor")).value<QColor>();
    QVERIFY(!sameColor(disabled, harness.token("text")));
    QVERIFY(!glyph->isEnabled());
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("text")));
    // No hover tint and no click.
    QSignalSpy triggered(stopAction, SIGNAL(triggered(QObject *)));
    QTest::mouseMove(harness.window, sceneCentre(stop));
    QTest::mouseClick(harness.window, Qt::LeftButton, Qt::NoModifier, sceneCentre(stop));
    QCoreApplication::processEvents();
    QCOMPARE(triggered.count(), 0);
    QQuickItem *hover = nullptr;
    for (QQuickItem *child : stop->findChildren<QQuickItem *>()) {
        hover = child->objectName() == QStringLiteral("transportButtonHover") ? child : hover;
    }
    QVERIFY(hover != nullptr);
    QVERIFY(!hover->isVisible());
    // The action's own state comes back: the button stays off.
    QVERIFY(stopAction->setProperty("enabled", false));
    QVERIFY(stopAction->setProperty("enabled", true));
    QVERIFY(!stop->isEnabled());
    // Back on: it acts.
    transport->setProperty("stopCanAct", true);
    QVERIFY(stop->isEnabled());
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("text")));
    QTest::mouseClick(harness.window, Qt::LeftButton, Qt::NoModifier, sceneCentre(stop));
    QTRY_COMPARE(triggered.count(), 1);
    // Off with its action, as before.
    QVERIFY(stopAction->setProperty("enabled", false));
    QVERIFY(!stop->isEnabled());
    QVERIFY(stopAction->setProperty("enabled", true));
    QVERIFY(stop->isEnabled());

    // Play/Pause stays off as its action changes from Pause to Play, both
    // its glyphs dimmed once.
    transport->setProperty("playPauseCanAct", false);
    QVERIFY(!playPause->isEnabled());
    for (const QString &name : {QStringLiteral("transportPlayPauseGlyph_play"),
                                QStringLiteral("transportPlayPauseGlyph_pause")}) {
        QQuickItem *playPauseGlyph = harness.item(name);
        QVERIFY2(playPauseGlyph != nullptr, qPrintable(name));
        QVERIFY2(!playPauseGlyph->isEnabled(), qPrintable(name));
        QVERIFY2(sameColor(playPauseGlyph->property("color").value<QColor>(), harness.token("text")), qPrintable(name));
    }
    harness.bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QTRY_COMPARE(buttonToolTipText(playPause), QStringLiteral("Play | Space"));
    QVERIFY(!playPause->isEnabled());
    transport->setProperty("playPauseCanAct", true);
    QVERIFY(playPause->isEnabled());
}

// The tooltips of the buttons, Mute and the volume open under the band, as
// a KDE toolbar's do, over the content and clear of the band's seam, on one
// line for all of them, and in the window, at its left and right ends too
// (in the lane over the row, the menu bar's row, they hid the menu's
// titles while they showed). They cover none of their controls. The seek
// bar's time box alone opens over the row, clear of the bar's focus ring.
// A button held down shows none.
void TransportStatusTest::transportToolTipsOpenUnderTheBand() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QVERIFY(transport != nullptr);
    showToolTipsAtOnce(transport);
    const QRectF band = sceneRect(transport);
    const qreal windowWidth = harness.window->width();
    const auto ringOf = [](QQuickItem *button) -> QQuickItem * {
        for (QQuickItem *child : button->findChildren<QQuickItem *>()) {
            if (child->objectName() == QStringLiteral("transportButtonFocusRing")) {
                return child;
            }
        }
        return nullptr;
    };
    struct UnderBand {
        QQuickItem *control;
        QQuickItem *ring;
        QObject *tip;
    };
    QList<UnderBand> controls;
    for (const QString &name : {QStringLiteral("transportButton_previous"), QStringLiteral("transportButton_playPause"),
                                QStringLiteral("transportButton_stop"), QStringLiteral("transportButton_next"),
                                QStringLiteral("muteButton")}) {
        QQuickItem *button = harness.item(name);
        QVERIFY2(button != nullptr, qPrintable(name));
        controls.append({button, ringOf(button), buttonToolTip(button)});
    }
    QQuickItem *volume = harness.item(QStringLiteral("volumeSlider"));
    QVERIFY(volume != nullptr);
    controls.append({volume, harness.item(QStringLiteral("volumeFocusRing")),
                     harness.root->findChild<QObject *>(QStringLiteral("volumeToolTip"))});
    std::optional<qreal> tipTop;
    for (const UnderBand &under : controls) {
        const QString name = under.control->objectName();
        QVERIFY2(under.ring && under.tip, qPrintable(name));
        under.control->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY2(under.ring->isVisible(), qPrintable(name));
        QTRY_VERIFY2(under.tip->property("opened").toBool(), qPrintable(name));
        auto *box = under.tip->property("background").value<QQuickItem *>();
        QVERIFY(box != nullptr);
        const QRectF boxRect = sceneRect(box);
        const QString where = name + QLatin1Char(' ') + describeRect(boxRect) + QStringLiteral(", the band ")
            + describeRect(band);
        // Under the band and its 1 px seam, 6 px clear of it.
        QVERIFY2(std::abs(boxRect.top() - (band.bottom() + 1 + 6)) <= 0.5, qPrintable(where));
        if (!tipTop) {
            tipTop = boxRect.top();
        }
        QVERIFY2(std::abs(boxRect.top() - *tipTop) <= 0.5, qPrintable(where));
        QVERIFY2(!boxRect.intersects(sceneRect(under.control)) && !boxRect.intersects(sceneRect(under.ring)),
                 qPrintable(where));
        QVERIFY2(boxRect.left() >= 0 && boxRect.right() <= windowWidth, qPrintable(where));
        // Centred on its control, where the window leaves room for that.
        const qreal centre = sceneRect(under.control).center().x();
        if (centre - boxRect.width() / 2 >= 6 && centre + boxRect.width() / 2 <= windowWidth - 6) {
            QVERIFY2(std::abs(boxRect.center().x() - centre) <= 1.0, qPrintable(where));
        }
        harness.root->property("startButton").value<QQuickItem *>()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY2(!under.tip->property("visible").toBool(), qPrintable(name));
    }

    // Held down, a button shows no tooltip; let go, it does again.
    QQuickItem *next = harness.item(QStringLiteral("transportButton_next"));
    QObject *tip = buttonToolTip(next);
    // Hover as on the desktop, which the offscreen platform's hints leave off.
    next->setProperty("hoverEnabled", true);
    QTest::mouseMove(harness.window, sceneCentre(next));
    QTRY_VERIFY(tip->property("opened").toBool());
    QTest::mousePress(harness.window, Qt::LeftButton, Qt::NoModifier, sceneCentre(next));
    QVERIFY(next->property("down").toBool());
    QVERIFY(!tip->property("opened").toBool());
    QTRY_VERIFY(!tip->property("visible").toBool());
    QTest::mouseRelease(harness.window, Qt::LeftButton, Qt::NoModifier, sceneCentre(next));
    QTRY_VERIFY(tip->property("opened").toBool());
    QTest::mouseMove(harness.window, QPointF(band.center().x(), band.bottom() + 120).toPoint());
    QTRY_VERIFY(!next->property("hovered").toBool());

    // With the style's delay, the tooltips pass along the row: with one
    // shown, the next button's opens at once as the pointer goes on to it,
    // and the seek bar's time box too. Off the transport, the last one
    // goes, and the next one waits the delay again.
    unitsOf(transport)->setToolTipDelay(200);
    QTRY_VERIFY(!transport->property("popupsWarm").toBool());
    QList<QQuickItem *> row;
    for (const QString &name : {QStringLiteral("transportButton_previous"), QStringLiteral("transportButton_playPause"),
                                QStringLiteral("transportButton_stop")}) {
        QQuickItem *button = harness.item(name);
        QVERIFY2(button != nullptr, qPrintable(name));
        button->setProperty("hoverEnabled", true);
        row.append(button);
    }
    QTest::mouseMove(harness.window, sceneCentre(row.at(0)));
    QVERIFY(!buttonToolTip(row.at(0))->property("visible").toBool());
    QTRY_VERIFY(buttonToolTip(row.at(0))->property("opened").toBool());
    QTest::mouseMove(harness.window, sceneCentre(row.at(1)));
    QVERIFY(buttonToolTip(row.at(1))->property("visible").toBool());
    QVERIFY(!buttonToolTip(row.at(0))->property("opened").toBool());
    QObject *passedSeekTip = harness.root->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QQuickItem *passedSeek = harness.item(QStringLiteral("seekSlider"));
    QVERIFY(passedSeekTip && passedSeek);
    QTest::mouseMove(harness.window,
                     QPointF(sceneRect(passedSeek).left() + 2, sceneRect(passedSeek).center().y()).toPoint());
    QVERIFY(passedSeekTip->property("visible").toBool());
    QTest::mouseMove(harness.window, QPointF(band.center().x(), band.bottom() + 120).toPoint());
    QTRY_VERIFY(!transport->property("popupsWarm").toBool());
    QTest::mouseMove(harness.window, sceneCentre(row.at(2)));
    QVERIFY(!buttonToolTip(row.at(2))->property("visible").toBool());
    QTRY_VERIFY(buttonToolTip(row.at(2))->property("opened").toBool());
    QTest::mouseMove(harness.window, QPointF(band.center().x(), band.bottom() + 120).toPoint());
    QTRY_VERIFY(!transport->property("popupsWarm").toBool());
    showToolTipsAtOnce(transport);

    // The seek bar's box, at the playhead while a key is held, over the
    // row, clear of the bar's ring.
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *seekRing = harness.item(QStringLiteral("seekFocusRing"));
    QObject *seekTip = harness.root->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QVERIFY(seek && seekRing && seekTip);
    seek->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(seekRing->isVisible());
    QTest::keyPress(harness.window, Qt::Key_Right);
    QTRY_VERIFY(seekTip->property("opened").toBool());
    auto *seekBox = seekTip->property("background").value<QQuickItem *>();
    QVERIFY(seekBox != nullptr);
    const QRectF seekBoxRect = sceneRect(seekBox);
    QVERIFY2(seekBoxRect.bottom() <= sceneRect(seekRing).top() - 3 + 0.5,
             qPrintable(describeRect(seekBoxRect) + QStringLiteral(" over ") + describeRect(sceneRect(seekRing))));
    QVERIFY(seekBoxRect.top() >= band.top());
    QTest::keyRelease(harness.window, Qt::Key_Right);
}

void TransportStatusTest::seekWaveformMeetsItsContrastAsDrawn_data() {
    QTest::addColumn<int>("scheme");
    QTest::addColumn<double>("opacity");
    QTest::addColumn<double>("measured");
    // On the Header colours (the tones before were 2.99:1 and 2.72:1 on
    // them).
    QTest::newRow("breeze dark") << 0 << 0.57 << 3.7;
    QTest::newRow("breeze light") << 1 << 0.71 << 3.7;
    // Not measured by the design: the opacity rises to keep 3.7:1.
    QTest::newRow("dark, purple accent") << 2 << 0.0 << 0.0;
}

// The played part is `wave` mixed 12% toward the chrome (dark) or 30%
// toward the text (light); the unplayed part is it at 50% or 62%, raised
// to be 3.7:1 on the chrome, so its quiet passages stay traceable (at 3.2:1
// they read as a thin rule in dark). The chrome is the
// transport's Header colour. The playhead is a 2 px amber line across the
// 28 px bar, past the ±12 px waveform, with a casing on each side that
// stands apart from the played part. Measured in the drawn window.
void TransportStatusTest::seekWaveformMeetsItsContrastAsDrawn() {
    QFETCH(int, scheme);
    QFETCH(double, opacity);
    QFETCH(double, measured);
    const Scheme &colors = scheme == 0 ? kBreezeDark : (scheme == 1 ? kBreezeLight : kPurpleDark);
    const bool dark = scheme != 1;
    Harness harness;
    QVERIFY2(harness.load(colors), qPrintable(harness.error));
    harness.bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    harness.bridge->setProperty("waveformComplete", true);
    harness.bridge->setProperty("waveformCoverageSeconds", 229.0);
    harness.root->setProperty("positionSeconds", 229.0 / 2);
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *line = harness.item(QStringLiteral("seekPlayheadLine"));
    QQuickItem *casing = harness.item(QStringLiteral("seekPlayhead"));
    QQuickItem *unplayed = harness.item(QStringLiteral("seekUnplayed"));
    QQuickItem *emptyLine = harness.item(QStringLiteral("seekEmptyLine"));
    QVERIFY(transport && waveform && line && casing && unplayed && emptyLine);
    QTRY_VERIFY(!emptyLine->isVisible());
    QVERIFY(unplayed->isVisible() && line->isVisible());

    const QColor chrome = harness.transportChrome();
    const QColor wave = harness.token("wave");
    const QColor text = harness.token("text");
    // The transport's chrome is the scheme's Header colour, not the
    // window's.
    QVERIFY(sameColor(chrome, QColor(colors.header)));
    const QColor expectedPlayed = dark ? mixed(wave, chrome, 0.12) : mixed(wave, text, 0.3);
    QVERIFY2(channelDistance(transport->property("seekPlayedColor").value<QColor>(), expectedPlayed) <= 1,
             qPrintable(transport->property("seekPlayedColor").value<QColor>().name()));
    const qreal unplayedOpacity = transport->property("seekUnplayedOpacity").toReal();
    if (opacity > 0) {
        QVERIFY2(std::abs(unplayedOpacity - opacity) < 0.001, qPrintable(QString::number(unplayedOpacity)));
    } else {
        QVERIFY2(unplayedOpacity > 0.5 && unplayedOpacity < 0.75, qPrintable(QString::number(unplayedOpacity)));
    }
    // The playhead's amber: on dark the map's, which the playing rows have
    // too; on light a mark's, 3:1 on the chrome and the view's band, and
    // brighter than the rows' text amber (that read as a brown tick).
    const QColor playheadColor = line->property("color").value<QColor>();
    QVERIFY(sameColor(playheadColor, harness.playhead()));
    if (dark) {
        QVERIFY(sameColor(playheadColor, harness.token("now")));
    } else {
        const QColor band = transport->property("seekViewBandColor").value<QColor>();
        for (const QColor &under : {chrome, band}) {
            QVERIFY2(contrastRatio(playheadColor, under) >= 3.0,
                     qPrintable(describeContrast(QStringLiteral("light playhead"), playheadColor, under)));
        }
        // No darker than that needs.
        QVERIFY2(std::min(contrastRatio(playheadColor, chrome), contrastRatio(playheadColor, band)) < 3.2,
                 qPrintable(describeContrast(QStringLiteral("light playhead"), playheadColor, chrome)));
        QVERIFY2(playheadColor.lightnessF() > harness.token("now").lightnessF(),
                 qPrintable(playheadColor.name() + QStringLiteral(" vs ") + harness.token("now").name()));
        QVERIFY2(std::abs(playheadColor.hslHueF() * 360 - 39) < 3, qPrintable(playheadColor.name()));
    }
    QVERIFY(sameColor(casing->property("color").value<QColor>(),
                      dark ? QColor::fromRgbF(0, 0, 0, 0.6f) : QColor::fromRgbF(1, 1, 1, 0.85f)));
    QCOMPARE(line->height(), 28.0);
    QCOMPARE(line->width(), 2.0);

    qreal scale = 1;
    const QImage image = grabbed(harness.window, &scale);
    QVERIFY(!image.isNull());
    const QRectF wave_ = sceneRect(waveform);
    const qreal middle = wave_.center().y();
    const QColor drawnChrome = pixelAt(image, QPointF(wave_.left() + 10, wave_.top() - 3), scale);
    const QColor drawnPlayed = pixelAt(image, QPointF(wave_.left() + wave_.width() * 0.25, middle), scale);
    const QColor drawnUnplayed = pixelAt(image, QPointF(wave_.left() + wave_.width() * 0.75, middle), scale);
    const QRectF lineRect = sceneRect(line);
    const QColor drawnLine = pixelAt(image, QPointF(lineRect.left() + 0.5, middle), scale);
    const QColor drawnCasingLeft = pixelAt(image, QPointF(lineRect.left() - 0.5, middle), scale);
    const QColor drawnCasingRight = pixelAt(image, QPointF(lineRect.right() + 0.5, middle), scale);

    QVERIFY2(channelDistance(drawnChrome, chrome) <= 1, qPrintable(drawnChrome.name()));
    QVERIFY2(channelDistance(drawnPlayed, expectedPlayed) <= 2,
             qPrintable(drawnPlayed.name() + QStringLiteral(" vs ") + expectedPlayed.name()));
    const QColor expectedUnplayed = mixed(chrome, expectedPlayed, unplayedOpacity);
    QVERIFY2(channelDistance(drawnUnplayed, expectedUnplayed) <= 2,
             qPrintable(drawnUnplayed.name() + QStringLiteral(" vs ") + expectedUnplayed.name()));
    QVERIFY2(channelDistance(drawnLine, harness.playhead()) <= 1, qPrintable(drawnLine.name()));
    // Full-scale peaks reach the waveform's top and bottom rows, played
    // and unplayed, and the bar is the chrome just outside them.
    for (const qreal y : {wave_.top() + 0.5, wave_.bottom() - 0.5}) {
        const QColor playedEdge = pixelAt(image, QPointF(wave_.left() + wave_.width() * 0.25, y), scale);
        const QColor unplayedEdge = pixelAt(image, QPointF(wave_.left() + wave_.width() * 0.75, y), scale);
        QVERIFY2(channelDistance(playedEdge, expectedPlayed) <= 2, qPrintable(playedEdge.name()));
        QVERIFY2(channelDistance(unplayedEdge, mixed(chrome, expectedPlayed, unplayedOpacity)) <= 2,
                 qPrintable(unplayedEdge.name()));
    }
    for (const qreal y : {wave_.top() - 0.5, wave_.bottom() + 0.5}) {
        const QColor outside = pixelAt(image, QPointF(wave_.left() + wave_.width() * 0.25, y), scale);
        QVERIFY2(channelDistance(outside, chrome) <= 1, qPrintable(outside.name()));
    }

    // The unplayed part is about 3.7:1 on the chrome (it was 3.2:1), and
    // the played part more, a clear step apart, so the two tones stay two.
    const double unplayedContrast = contrastRatio(drawnUnplayed, drawnChrome);
    QVERIFY2(unplayedContrast >= 3.65, qPrintable(describeContrast(QStringLiteral("unplayed"), drawnUnplayed, drawnChrome)));
    QVERIFY2(measured <= 0 || contrastRatio(drawnPlayed, drawnUnplayed) >= 1.95,
             qPrintable(describeContrast(QStringLiteral("played on unplayed"), drawnPlayed, drawnUnplayed)));
    QVERIFY2(measured <= 0 || std::abs(unplayedContrast - measured) < 0.1,
             qPrintable(describeContrast(QStringLiteral("unplayed"), drawnUnplayed, drawnChrome)));
    QVERIFY2(contrastRatio(drawnPlayed, drawnChrome) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("played"), drawnPlayed, drawnChrome)));
    // The casing separates the line from the played part by luminance.
    for (const QColor &casingColor : {drawnCasingLeft, drawnCasingRight}) {
        QVERIFY2(channelDistance(casingColor, drawnOver(casing->property("color").value<QColor>(), expectedPlayed)) <= 2
                     || channelDistance(casingColor,
                                        drawnOver(casing->property("color").value<QColor>(), expectedUnplayed)) <= 2,
                 qPrintable(casingColor.name()));
        QVERIFY2(contrastRatio(casingColor, drawnLine) >= 3.0,
                 qPrintable(describeContrast(QStringLiteral("line on its casing"), drawnLine, casingColor)));
    }
    QVERIFY2(contrastRatio(drawnCasingLeft, drawnPlayed) >= 3.0,
             qPrintable(describeContrast(QStringLiteral("casing on the played part"), drawnCasingLeft, drawnPlayed)));
    QVERIFY2(contrastRatio(drawnLine, drawnChrome) >= 3.0,
             qPrintable(describeContrast(QStringLiteral("playhead"), drawnLine, drawnChrome)));
}

void TransportStatusTest::seekViewBandMarksTheViewBehindTheWaveform_data() {
    addThemeRows();
}

// While the visualization is zoomed, a band behind the seek bar's
// waveform marks the part of the track its view shows: in the view colour,
// on the light theme 45 % of the way to the chrome (a raised white slot,
// louder than the dark band, H16, H17), across the bar's height, on whole
// device pixels. The unplayed part is at the unplayed opacity on the band
// as on the chrome, and the played part under the band's colour at 8 %,
// so the band's edge shows in the waveform's ink on either side of the
// playhead: under the bright played part alone, the band read as starting
// at the playhead (H14). At 15 % the dark band left the part in view the
// dimmest of the bar (H17). On the light theme's pale band it is 6 %: more
// paled the played part to a tone of its own (H15, H17). Either way the
// edge still shows through the waveform.
void TransportStatusTest::seekViewBandMarksTheViewBehindTheWaveform() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    // Half-scale peaks: the bars reach ±6 px of the waveform's ±12.
    harness.bridge->setProperty("waveformPeaksPacked", QByteArray(800, static_cast<char>(128)));
    harness.bridge->setProperty("waveformComplete", true);
    harness.bridge->setProperty("waveformCoverageSeconds", 229.0);
    harness.root->setProperty("positionSeconds", 100.0);
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *band = harness.item(QStringLiteral("seekViewBand"));
    QQuickItem *bandUnplayed = harness.item(QStringLiteral("seekViewBandUnplayed"));
    QQuickItem *bandPlayed = harness.item(QStringLiteral("seekViewBandPlayed"));
    QQuickItem *line = harness.item(QStringLiteral("seekPlayheadLine"));
    QObject *viewPlot = harness.root->property("viewPlot").value<QObject *>();
    QVERIFY(viewPlot && transport && seek && waveform && band && bandUnplayed && bandPlayed && line);
    QVERIFY(!band->isVisible());
    QVERIFY(!bandUnplayed->isVisible());
    QVERIFY(!bandPlayed->isVisible());

    // A view from 80 s to 120 s of the 229 s track.
    viewPlot->setProperty("visibleStartSeconds", 80.0);
    viewPlot->setProperty("visibleEndSeconds", 120.0);
    QVERIFY(band->isVisible());
    const qreal ratio = harness.window->effectiveDevicePixelRatio();
    const QRectF bar = sceneRect(seek);
    const double barPixels = std::floor(bar.width() * ratio + 1e-6);
    const auto barX = [&](double seconds) {
        return bar.left() + std::round(seconds / 229.0 * barPixels) / ratio;
    };
    const QRectF bandRect = sceneRect(band);
    QCOMPARE(bandRect.left(), barX(80.0));
    QCOMPARE(bandRect.right(), barX(120.0));
    QCOMPARE(bandRect.top(), bar.top());
    QCOMPARE(bandRect.height(), bar.height());
    // Behind the waveform.
    QVERIFY(band->z() <= waveform->z());
    QVERIFY(band->parentItem() == waveform->parentItem());
    QVERIFY(band->parentItem()->childItems().indexOf(band)
            < band->parentItem()->childItems().indexOf(waveform));

    const QColor chrome = harness.transportChrome();
    QVERIFY(sameColor(harness.token("view"), QColor(breeze(dark).view)));
    // The band: the view colour on the dark theme, and on the light one 45 %
    // of the way from it to the chrome, about #f0f1f2 on Breeze's #dee0e2,
    // 1.17:1 (whiter, it read louder there than the dark band, H16, H17).
    const QColor view = transport->property("seekViewBandColor").value<QColor>();
    QVERIFY2(channelDistance(view, dark ? QColor(breeze(dark).view) : QColor(0xf0, 0xf1, 0xf2)) <= 1,
             qPrintable(view.name()));
    const QColor played = transport->property("seekPlayedColor").value<QColor>();
    const qreal unplayedOpacity = transport->property("seekUnplayedOpacity").toReal();
    qreal scale = 1;
    const QImage image = grabbed(harness.window, &scale);
    QVERIFY(!image.isNull());
    const QRectF wave = sceneRect(waveform);
    const qreal middle = wave.center().y();
    const QRectF lineRect = sceneRect(line);
    QVERIFY(lineRect.left() > bandRect.left() + 10 && lineRect.right() < bandRect.right() - 10);
    const qreal playedX = (bandRect.left() + lineRect.left()) / 2;
    const qreal unplayedX = (lineRect.right() + bandRect.right()) / 2;
    // The band, where no bars are: at the bar's edges and above the bars,
    // on either side of the playhead.
    for (const qreal x : {playedX, unplayedX}) {
        for (const qreal y : {bar.top() + 0.5, wave.top() + 0.5, wave.top() + 4.5, bar.bottom() - 0.5}) {
            const QColor drawn = pixelAt(image, QPointF(x, y), scale);
            QVERIFY2(channelDistance(drawn, view) <= 1,
                     qPrintable(QStringLiteral("%1 at %2,%3").arg(drawn.name()).arg(x).arg(y)));
        }
    }
    // The bars on it: the unplayed part as on the chrome but on the band,
    // the played part under the band's colour at 8 %, 6 % in light.
    const QColor drawnPlayed = pixelAt(image, QPointF(playedX, middle), scale);
    const QColor drawnUnplayed = pixelAt(image, QPointF(unplayedX, middle), scale);
    const QColor expectedPlayed = mixed(played, view, dark ? 0.08 : 0.06);
    QVERIFY2(channelDistance(drawnPlayed, expectedPlayed) <= 2,
             qPrintable(drawnPlayed.name() + QStringLiteral(" vs ") + expectedPlayed.name()));
    // Played and outside the band, the bars keep their colour.
    QVERIFY(bandRect.left() > bar.left() + 20);
    const QColor playedOutside = pixelAt(image, QPointF(bandRect.left() - 10, middle), scale);
    QVERIFY2(channelDistance(playedOutside, played) <= 2, qPrintable(playedOutside.name()));
    // The played part's cover runs from the band's left edge to the
    // playhead's line, under the playhead.
    QCOMPARE(sceneRect(bandPlayed).left(), bandRect.left());
    QQuickItem *unplayedPart = harness.item(QStringLiteral("seekUnplayed"));
    QVERIFY(unplayedPart != nullptr);
    QCOMPARE(sceneRect(bandPlayed).right(), sceneRect(unplayedPart).left());
    QCOMPARE(sceneRect(bandPlayed).top(), wave.top());
    QCOMPARE(sceneRect(bandPlayed).height(), wave.height());
    const QColor expectedUnplayed = mixed(view, played, unplayedOpacity);
    QVERIFY2(channelDistance(drawnUnplayed, expectedUnplayed) <= 2,
             qPrintable(drawnUnplayed.name() + QStringLiteral(" vs ") + expectedUnplayed.name()));
    // Outside the band, the bar is as without it.
    for (const qreal x : {bandRect.left() - 3, bandRect.right() + 3}) {
        const QColor outside = pixelAt(image, QPointF(x, wave.top() + 0.5), scale);
        QVERIFY2(channelDistance(outside, chrome) <= 1, qPrintable(outside.name()));
    }
    const QColor unplayedOutside = pixelAt(image, QPointF(bandRect.right() + 20, middle), scale);
    QVERIFY2(channelDistance(unplayedOutside, mixed(chrome, played, unplayedOpacity)) <= 2,
             qPrintable(unplayedOutside.name()));
    // The playhead is drawn over it as ever.
    QVERIFY2(channelDistance(pixelAt(image, QPointF(lineRect.left() + 0.5, wave.top() + 0.5), scale),
                             harness.playhead()) <= 1,
             "playhead");

    // Faint: a quiet step from the chrome, well under the waveform's, and
    // the waveform keeps at least its contrast on the chrome.
    const double bandContrast = contrastRatio(view, chrome);
    QVERIFY2(dark ? bandContrast >= 1.2 && bandContrast <= 1.6 : bandContrast >= 1.1 && bandContrast <= 1.18,
             qPrintable(describeContrast(QStringLiteral("band"), view, chrome)));
    const QColor unplayedOnChrome = mixed(chrome, played, unplayedOpacity);
    QVERIFY2(contrastRatio(drawnUnplayed, view) >= contrastRatio(unplayedOnChrome, chrome),
             qPrintable(describeContrast(QStringLiteral("unplayed on the band"), drawnUnplayed, view)));
    QVERIFY2(contrastRatio(drawnPlayed, view) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("played on the band"), drawnPlayed, view)));
    // The band's edges still show through the waveform, played and
    // unplayed: a step of the waveform's ink across them, never none, and
    // a step, not a tone of its own (H17).
    const double playedStep = contrastRatio(drawnPlayed, playedOutside);
    const double unplayedStep = contrastRatio(drawnUnplayed, unplayedOutside);
    for (const double step : {playedStep, unplayedStep}) {
        QVERIFY2(step >= 1.05 && step <= 1.25,
                 qPrintable(QStringLiteral("edge steps: played %1, unplayed %2").arg(playedStep).arg(unplayedStep)));
    }

    // A view all before the playhead: the cover is the band's, edge to
    // edge, with nothing unplayed on it.
    viewPlot->setProperty("visibleStartSeconds", 40.0);
    viewPlot->setProperty("visibleEndSeconds", 60.0);
    QVERIFY(bandPlayed->isVisible());
    QVERIFY(!bandUnplayed->isVisible());
    QCOMPARE(sceneRect(bandPlayed).left(), sceneRect(band).left());
    QCOMPARE(sceneRect(bandPlayed).right(), sceneRect(band).right());
    // And all after it: none.
    viewPlot->setProperty("visibleStartSeconds", 140.0);
    viewPlot->setProperty("visibleEndSeconds", 160.0);
    QVERIFY(!bandPlayed->isVisible());
    QVERIFY(bandUnplayed->isVisible());

    // A view past the track's end stops at the bar's end.
    viewPlot->setProperty("visibleStartSeconds", 200.0);
    viewPlot->setProperty("visibleEndSeconds", 260.0);
    QCOMPARE(sceneRect(band).right(), bar.left() + barPixels / ratio);

    // None without a range, a length or a track.
    viewPlot->setProperty("visibleStartSeconds", std::numeric_limits<double>::quiet_NaN());
    QVERIFY(!band->isVisible());
    viewPlot->setProperty("visibleStartSeconds", 80.0);
    viewPlot->setProperty("visibleEndSeconds", 120.0);
    QVERIFY(band->isVisible());
    harness.bridge->setProperty("durationSeconds", std::numeric_limits<double>::quiet_NaN());
    QVERIFY(!band->isVisible());
    QVERIFY(!bandUnplayed->isVisible());
    QVERIFY(!bandPlayed->isVisible());
    harness.bridge->setProperty("durationSeconds", 0.0);
    QVERIFY(!band->isVisible());
    harness.bridge->setProperty("durationSeconds", 229.0);
    QVERIFY(band->isVisible());
    harness.bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QVERIFY(!band->isVisible());
}

// However deep the zoom, the band is 6 px wide or more: centred on the
// view's range, on whole device pixels, and within the bar at either end.
// The unplayed part's cover has the same edges.
void TransportStatusTest::seekViewBandStaysFindableAtDeepZoom() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    harness.bridge->setProperty("waveformPeaksPacked", QByteArray(800, static_cast<char>(128)));
    harness.bridge->setProperty("waveformComplete", true);
    harness.bridge->setProperty("waveformCoverageSeconds", 229.0);
    harness.root->setProperty("positionSeconds", 0.0);
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *band = harness.item(QStringLiteral("seekViewBand"));
    QQuickItem *bandUnplayed = harness.item(QStringLiteral("seekViewBandUnplayed"));
    QObject *viewPlot = harness.root->property("viewPlot").value<QObject *>();
    QVERIFY(viewPlot && transport && seek && band && bandUnplayed);
    const qreal ratio = harness.window->effectiveDevicePixelRatio();
    const QRectF bar = sceneRect(seek);
    const double barPixels = std::floor(bar.width() * ratio + 1e-6);
    const double least = std::round(6.0 * ratio);
    const auto showView = [&](double start, double end) {
        viewPlot->setProperty("visibleStartSeconds", start);
        viewPlot->setProperty("visibleEndSeconds", end);
    };
    // The band's left edge and width, in device pixels from the bar's left.
    const auto drawn = [&]() {
        const QRectF rect = sceneRect(band);
        return QPointF((rect.left() - bar.left()) * ratio, rect.width() * ratio);
    };

    // Within the bar, centred on the range to within half a device pixel.
    for (const double start : {20.0, 50.0, 50.07, 50.13, 100.0, 180.0}) {
        for (const double span : {0.001, 0.2, 0.7}) {
            showView(start, start + span);
            QVERIFY(band->isVisible());
            const QPointF shown = drawn();
            QCOMPARE(shown.y(), least);
            QVERIFY(std::abs(shown.x() - std::round(shown.x())) < 1e-6);
            const double centre = (start + span / 2) / 229.0 * barPixels;
            QVERIFY2(std::abs(shown.x() + least / 2 - centre) <= 0.5 + 1e-6,
                     qPrintable(QStringLiteral("%1 at %2, not about %3").arg(least).arg(shown.x()).arg(centre)));
        }
    }
    // Whole at either end, also for a view partly past it.
    showView(0.0, 0.05);
    QCOMPARE(drawn(), QPointF(0.0, least));
    showView(-1.0, 0.05);
    QCOMPARE(drawn(), QPointF(0.0, least));
    showView(228.95, 229.0);
    QCOMPARE(drawn(), QPointF(barPixels - least, least));
    showView(228.99, 229.5);
    QCOMPARE(drawn(), QPointF(barPixels - least, least));
    // The unplayed part's cover is the band's, to both of its edges.
    QCOMPARE(sceneRect(bandUnplayed).right(), sceneRect(band).right());
    QCOMPARE(sceneRect(bandUnplayed).left(), sceneRect(band).left());

    // One that is wide enough keeps its own edges.
    showView(50.0, 60.0);
    QCOMPARE(drawn().x(), std::round(50.0 / 229.0 * barPixels));
    QCOMPARE(drawn().x() + drawn().y(), std::round(60.0 / 229.0 * barPixels));
}

// The band is decoration: it changes neither the seek bar's value nor what
// assistive technology reads of it, and is no item of its own there.
void TransportStatusTest::seekViewBandIsDecorationOnly() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *band = harness.item(QStringLiteral("seekViewBand"));
    QObject *viewPlot = harness.root->property("viewPlot").value<QObject *>();
    QVERIFY(viewPlot && transport && seek && band);
    QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(seek);
    QVERIFY(accessible != nullptr && accessible->valueInterface() != nullptr);
    const auto state = [&]() {
        return QVariantList{seek->property("value"), seek->property("from"), seek->property("to"),
                            accessible->valueInterface()->currentValue(),
                            accessible->text(QAccessible::Name), accessible->text(QAccessible::Description),
                            accessible->text(QAccessible::Value), accessible->childCount()};
    };
    const QVariantList before = state();
    viewPlot->setProperty("visibleStartSeconds", 60.0);
    viewPlot->setProperty("visibleEndSeconds", 90.0);
    QVERIFY(band->isVisible());
    QCOMPARE(state(), before);
    QVERIFY(harness.root->property("seeks").value<QJSValue>().toVariant().toList().isEmpty());
    // Neither part of the band is an accessible object.
    for (const char *name : {"seekViewBand", "seekViewBandUnplayed", "seekViewBandPlayed"}) {
        QAccessibleInterface *part = QAccessible::queryAccessibleInterface(harness.item(QString::fromLatin1(name)));
        QVERIFY2(part == nullptr || part->role() == QAccessible::NoRole || part->state().invisible,
                 name);
    }
}

void TransportStatusTest::seekHoverDrawsALineAndANativeToolTip() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *hoverLine = harness.item(QStringLiteral("seekHoverLine"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QVERIFY(seek && hoverLine && tip);
    QVERIFY(tip->inherits("QQuickToolTip"));
    QVERIFY(!hoverLine->isVisible());
    QVERIFY(!tip->property("visible").toBool());

    // Over the bar, at 62% of its width. The time waits a moment, so a
    // pointer crossing the bar shows none, and its line comes with it.
    const QRectF bar = sceneRect(seek);
    const QPointF at(bar.left() + std::round(bar.width() * 0.62), bar.center().y());
    QElapsedTimer waited;
    QTest::mouseMove(harness.window, at.toPoint());
    waited.start();
    QVERIFY(tip->property("shown").toBool());
    QVERIFY(!tip->property("visible").toBool());
    QVERIFY(!hoverLine->isVisible());
    QTRY_VERIFY(tip->property("visible").toBool());
    QVERIFY2(waited.elapsed() >= 70, qPrintable(QString::number(waited.elapsed())));
    QTRY_VERIFY(hoverLine->isVisible());
    QCOMPARE(sceneRect(hoverLine).left(), std::floor(at.x()));
    QCOMPARE(hoverLine->width(), 1.0);
    QCOMPARE(hoverLine->height(), 28.0);
    QVERIFY(sameColor(hoverLine->property("color").value<QColor>(), withAlpha(harness.token("text"), 0.7)));
    const double seconds = seek->property("hoverSecond").toInt();
    const QString expected = QStringLiteral("%1:%2")
                                 .arg(static_cast<int>(seconds) / 60)
                                 .arg(static_cast<int>(seconds) % 60, 2, 10, QLatin1Char('0'));
    QCOMPARE(tip->property("text").toString(), expected);
    QVERIFY2(!expected.startsWith(QLatin1Char('0')), qPrintable(expected));
    // In the transport's lane above the bar, clear of the bar's focus ring,
    // centred on the line: it covers none of the waveform it reads,
    // and nothing under the bar such as the queue's header.
    auto *tipBox = tip->property("background").value<QQuickItem *>();
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QVERIFY(tipBox != nullptr && waveform != nullptr && transport != nullptr);
    const QRectF band = sceneRect(transport);
    QTRY_VERIFY(tip->property("opened").toBool());
    const qreal laneBottom = band.top() + transport->property("laneBottom").toReal();
    QVERIFY(laneBottom <= bar.top() - seek->property("focusRingOutset").toReal() - 3);
    const auto expectAbove = [&](const QRectF &tipRect) {
        QVERIFY2(std::abs(tipRect.bottom() - laneBottom) <= 0.5, qPrintable(describeRect(tipRect)));
        QVERIFY2(tipRect.top() >= band.top(), qPrintable(describeRect(tipRect)));
        QVERIFY2(!tipRect.intersects(sceneRect(waveform)), qPrintable(describeRect(tipRect)));
        QVERIFY2(!tipRect.intersects(bar), qPrintable(describeRect(tipRect)));
    };
    QRectF tipRect = sceneRect(tipBox);
    expectAbove(tipRect);
    QVERIFY2(std::abs(tipRect.center().x() - at.x()) <= 1.0, qPrintable(describeRect(tipRect)));
    QVERIFY(tipRect.left() < at.x() && tipRect.right() > at.x());

    // Beside the playhead, still centred on the line, now that it covers
    // neither the playhead nor the waveform: nothing to dodge.
    QQuickItem *playhead = harness.item(QStringLiteral("seekPlayhead"));
    QVERIFY(playhead != nullptr);
    const QRectF head = sceneRect(playhead);
    const QPointF nearHead(std::round(head.right() + 4), bar.center().y());
    QTest::mouseMove(harness.window, nearHead.toPoint());
    QTRY_COMPARE(sceneRect(hoverLine).left(), std::floor(nearHead.x()));
    tipRect = sceneRect(tipBox);
    expectAbove(tipRect);
    QVERIFY2(std::abs(tipRect.center().x() - nearHead.x()) <= 1.0, qPrintable(describeRect(tipRect)));
    QVERIFY(!tipRect.intersects(head));

    // At either end of the bar, still centred on its line, past the bar's
    // end: the lane is the menu bar's whole row, and only the window's
    // sides, 4 px in, stop the box (kept within the bar, it stood up to half
    // its width off its line there, 19 px at 24 pt).
    QCOMPARE(tip->property("leftMargin").toReal(), 4.0);
    QCOMPARE(tip->property("rightMargin").toReal(), 4.0);
    const QPointF atStart(bar.left() + 3, bar.center().y());
    QTest::mouseMove(harness.window, atStart.toPoint());
    QTRY_COMPARE(sceneRect(hoverLine).left(), atStart.x());
    tipRect = sceneRect(tipBox);
    expectAbove(tipRect);
    QVERIFY2(std::abs(tipRect.center().x() - atStart.x()) <= 1.0, qPrintable(describeRect(tipRect)));
    QVERIFY2(tipRect.left() < bar.left() && tipRect.left() >= 4, qPrintable(describeRect(tipRect)));
    const QPointF atEnd(bar.right() - 2, bar.center().y());
    QTest::mouseMove(harness.window, atEnd.toPoint());
    QTRY_COMPARE(sceneRect(hoverLine).left(), atEnd.x());
    tipRect = sceneRect(tipBox);
    expectAbove(tipRect);
    QVERIFY2(std::abs(tipRect.center().x() - atEnd.x()) <= 1.0, qPrintable(describeRect(tipRect)));
    QVERIFY2(tipRect.right() > bar.right() && tipRect.right() <= harness.window->width() - 4,
             qPrintable(describeRect(tipRect)));
    // Nothing else moves it: a little way in from the start, it is centred
    // on its line again (a menu bar's titles kept it right of them, up to
    // 350 px from its line).
    const QPointF nearStart(bar.left() + tipRect.width() / 2 + 20, bar.center().y());
    QTest::mouseMove(harness.window, nearStart.toPoint());
    QTRY_COMPARE(sceneRect(hoverLine).left(), std::floor(nearStart.x()));
    tipRect = sceneRect(tipBox);
    expectAbove(tipRect);
    QVERIFY2(std::abs(tipRect.center().x() - nearStart.x()) <= 1.0, qPrintable(describeRect(tipRect)));

    // Away from the bar, both go.
    QTest::mouseMove(harness.window, QPoint(static_cast<int>(at.x()), static_cast<int>(bar.bottom() + 60)));
    QTRY_VERIFY(!hoverLine->isVisible());
    QTRY_VERIFY(!tip->property("visible").toBool());
    QTRY_VERIFY(!tipBox->isVisible());

    // A press on the bar shows the playhead's time at once, with no wait
    // and no hover line, centred on the playhead above the bar.
    QTest::mousePress(harness.window, Qt::LeftButton, Qt::NoModifier, at.toPoint());
    QVERIFY(seek->property("adjusting").toBool());
    QVERIFY(tip->property("visible").toBool());
    QTRY_VERIFY(tip->property("opened").toBool());
    QVERIFY(!hoverLine->isVisible());
    QQuickItem *playheadLine = harness.item(QStringLiteral("seekPlayheadLine"));
    QVERIFY(playheadLine != nullptr);
    tipRect = sceneRect(tipBox);
    expectAbove(tipRect);
    QVERIFY2(std::abs(tipRect.center().x() - sceneRect(playheadLine).center().x()) <= 1.0,
             qPrintable(describeRect(tipRect)));
    QTest::mouseRelease(harness.window, Qt::LeftButton, Qt::NoModifier, at.toPoint());
}

void TransportStatusTest::seekReleaseHandsTheTimeBoxToTheHover_data() {
    QTest::addColumn<bool>("hoveredFirst");
    QTest::addColumn<bool>("frameBeforeRelease");
    QTest::newRow("hovered, then dragged") << true << true;
    QTest::newRow("pressed as it arrived") << false << true;
    QTest::newRow("released within a frame") << true << false;
}

// A drag's release over the bar hands the time box to the hover as one box:
// it is never hidden between them, stays whole in every frame drawn, and is
// at the released point with its time from the release on (it went out for a
// frame and faded in again at each release).
void TransportStatusTest::seekReleaseHandsTheTimeBoxToTheHover() {
    QFETCH(bool, hoveredFirst);
    QFETCH(bool, frameBeforeRelease);
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QVERIFY(seek && tip);
    auto *tipBox = tip->property("background").value<QQuickItem *>();
    QVERIFY(tipBox != nullptr);
    const QRectF bar = sceneRect(seek);
    const int y = qRound(bar.center().y());
    const auto at = [&bar, y](double fraction) { return QPoint(qRound(bar.left() + fraction * bar.width()), y); };
    if (hoveredFirst) {
        QTest::mouseMove(harness.window, at(0.3));
    }
    QTest::mousePress(harness.window, Qt::LeftButton, Qt::NoModifier, at(0.3));
    QTest::mouseMove(harness.window, at(0.38));
    QTest::mouseMove(harness.window, at(0.46));
    QTRY_VERIFY(tip->property("opened").toBool() && tip->property("opacity").toReal() >= 1.0);
    if (frameBeforeRelease) {
        QVERIFY(!harness.window->grabWindow().isNull());
    }

    QSignalSpy shownChanges(tip, SIGNAL(shownChanged()));
    QSignalSpy visibleChanges(tip, SIGNAL(visibleChanged()));
    qreal faintest = 1.0;
    const FrameSampler sampler(harness.window, [&]() {
        faintest = std::min(faintest, tip->property("visible").toBool() ? tip->property("opacity").toReal() : 0.0);
    });
    QTest::mouseRelease(harness.window, Qt::LeftButton, Qt::NoModifier, at(0.46));
    QCOMPARE(seeksOf(harness).size(), 1);
    QCOMPARE(shownChanges.count(), 0);
    QCOMPARE(visibleChanges.count(), 0);
    QCOMPARE(tip->property("opacity").toReal(), 1.0);
    // At the released point at once, with its time, before any frame.
    QVERIFY2(std::abs(sceneRect(tipBox).center().x() - at(0.46).x()) <= 2.0,
             qPrintable(describeRect(sceneRect(tipBox))));
    const int second = int(std::floor(seeksOf(harness).first().toDouble()));
    QCOMPARE(tip->property("text").toString(),
             QStringLiteral("%1:%2").arg(second / 60).arg(second % 60, 2, 10, QLatin1Char('0')));
    // Through the frames after it, in which the hover catches up.
    for (int frame = 0; frame < 4; ++frame) {
        QVERIFY(!harness.window->grabWindow().isNull());
        QTest::qWait(20);
    }
    QCOMPARE(shownChanges.count(), 0);
    QCOMPARE(visibleChanges.count(), 0);
    QCOMPARE(faintest, 1.0);
    QVERIFY(std::abs(sceneRect(tipBox).center().x() - at(0.46).x()) <= 2.0);
    // The hover's from there: it follows the pointer, and leaves with it.
    QTest::mouseMove(harness.window, at(0.6));
    QTRY_VERIFY(std::abs(sceneRect(tipBox).center().x() - at(0.6).x()) <= 2.0);
    QCOMPARE(shownChanges.count(), 0);
    QTest::mouseMove(harness.window, QPoint(at(0.6).x(), qRound(bar.bottom() + 60)));
    QTRY_VERIFY(!tip->property("visible").toBool());
}

// A drag released off the bar shows no hover's time: the box leaves where
// the drag had it, rather than from the point the hover last had.
void TransportStatusTest::seekReleaseOffTheBarHidesTheTimeBox() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QVERIFY(seek && tip);
    auto *tipBox = tip->property("background").value<QQuickItem *>();
    QVERIFY(tipBox != nullptr);
    const QRectF bar = sceneRect(seek);
    const QPoint start(qRound(bar.left() + 0.3 * bar.width()), qRound(bar.center().y()));
    const QPoint end(qRound(bar.left() + 0.5 * bar.width()), qRound(bar.bottom() + 60));
    QTest::mouseMove(harness.window, start);
    QTest::mousePress(harness.window, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(harness.window, QPoint(end.x() - 20, start.y()));
    QTest::mouseMove(harness.window, end);
    QTRY_VERIFY(tip->property("opened").toBool());
    const qreal draggedTo = sceneRect(tipBox).center().x();
    QTest::mouseRelease(harness.window, Qt::LeftButton, Qt::NoModifier, end);
    QVERIFY(!tip->property("shown").toBool());
    QVERIFY(std::abs(sceneRect(tipBox).center().x() - draggedTo) <= 1.0);
    QTRY_VERIFY(!tip->property("visible").toBool());
}

void TransportStatusTest::seekHoverLineReadsOverThePlayedPart_data() {
    addThemeRows();
}

// The hover's 1 px line reads over the played part as over the unplayed
// one: within the waveform's height a 1 px line of the chrome cases it on
// each side, as the playhead's casing does, so it stands at least 3:1 off
// what is beside it (over the bright played part alone it was some 1.4:1).
// Above and below the waveform it is the line alone, and it stays 1 px.
void TransportStatusTest::seekHoverLineReadsOverThePlayedPart() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    harness.bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    harness.bridge->setProperty("waveformComplete", true);
    harness.bridge->setProperty("waveformCoverageSeconds", 229.0);
    harness.root->setProperty("positionSeconds", 229.0 * 0.75);
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *hoverLine = harness.item(QStringLiteral("seekHoverLine"));
    QQuickItem *casing = harness.item(QStringLiteral("seekHoverLineCasing"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QVERIFY(seek && waveform && hoverLine && casing && tip);
    QTRY_VERIFY(waveform->isVisible());
    QVERIFY(!casing->isVisible());

    // Over the played part, a third of the way along, from elsewhere: a
    // move to where the pointer last was is no move.
    const QRectF bar = sceneRect(seek);
    QTest::mouseMove(harness.window, QPoint(10, harness.window->height() - 10));
    QTest::mouseMove(harness.window, QPoint(qRound(bar.left() + bar.width() / 3), qRound(bar.center().y())));
    QTRY_VERIFY(hoverLine->isVisible() && casing->isVisible());
    QTRY_VERIFY(tip->property("opened").toBool());
    QTRY_COMPARE(casing->opacity(), hoverLine->opacity());
    const QRectF line = sceneRect(hoverLine);
    const QRectF cased = sceneRect(casing);
    const QRectF wave = sceneRect(waveform);
    QCOMPARE(hoverLine->width(), 1.0);
    QCOMPARE(cased.left(), line.left() - 1);
    QCOMPARE(cased.right(), line.right() + 1);
    QCOMPARE(cased.top(), wave.top());
    QCOMPARE(cased.bottom(), wave.bottom());
    QVERIFY(sameColor(casing->property("color").value<QColor>(), harness.transportChrome()));
    const QList<QQuickItem *> layers = hoverLine->parentItem()->childItems();
    QVERIFY(layers.indexOf(casing) < layers.indexOf(hoverLine));

    // As drawn, in the middle of the full-scale waveform: the line, its
    // casing, and the played part beyond it.
    qreal scale = 1;
    const QImage image = grabbed(harness.window, &scale);
    QVERIFY(!image.isNull());
    const qreal y = wave.center().y();
    const QColor drawnLine = pixelAt(image, QPointF(line.left() + 0.5, y), scale);
    const QColor drawnCasing = pixelAt(image, QPointF(line.left() - 0.5, y), scale);
    const QColor drawnPlayed = pixelAt(image, QPointF(line.left() - 4.5, y), scale);
    const QString colours = drawnLine.name() + QLatin1Char(' ') + drawnCasing.name() + QLatin1Char(' ') + drawnPlayed.name();
    QVERIFY2(channelDistance(drawnPlayed, harness.item(QStringLiteral("transportBar"))
                                              ->property("seekPlayedColor").value<QColor>())
                 <= 2,
             qPrintable(colours));
    QVERIFY2(contrastRatio(drawnLine, drawnCasing) >= 3.0, qPrintable(colours));
    QVERIFY2(contrastRatio(drawnCasing, drawnPlayed) >= 3.0, qPrintable(colours));
}

void TransportStatusTest::seekHoverLineStaysWithTheBoxAfterASeek_data() {
    QTest::addColumn<bool>("dragged");
    QTest::newRow("click") << false;
    QTest::newRow("drag") << true;
}

// A click or a drag released on the bar hands the time box to the hover at
// the pointer, and its line comes with it: as playback takes the playhead on
// from under the resting pointer, the line shows at the pointer under the
// box once 6 px clear of the playhead's line opens (it waited for the
// pointer to move, and the box stood beside the moving playhead with no
// line), and not before (2 to 4 px beside the playhead, the two drew as one
// doubled line under the box). The box never goes out.
void TransportStatusTest::seekHoverLineStaysWithTheBoxAfterASeek() {
    QFETCH(bool, dragged);
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *hoverLine = harness.item(QStringLiteral("seekHoverLine"));
    QQuickItem *playhead = harness.item(QStringLiteral("seekPlayhead"));
    QQuickItem *line = harness.item(QStringLiteral("seekPlayheadLine"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QVERIFY(seek && hoverLine && playhead && line && tip);
    auto *tipBox = tip->property("background").value<QQuickItem *>();
    QVERIFY(tipBox != nullptr);
    const QRectF bar = sceneRect(seek);
    const QPoint from(qRound(bar.left() + 0.3 * bar.width()), qRound(bar.center().y()));
    const QPoint to = dragged ? from + QPoint(qRound(0.16 * bar.width()), 0) : from;
    // The playhead stays at the landing as the gesture ends, as in the app,
    // rather than go back to where playback last was until it reports.
    harness.root->setProperty("seeksHold", true);

    QTest::mouseMove(harness.window, from);
    QTest::mousePress(harness.window, Qt::LeftButton, Qt::NoModifier, from);
    if (dragged) {
        QTest::mouseMove(harness.window, (from + to) / 2);
        QTest::mouseMove(harness.window, to);
    }
    QTRY_VERIFY(tip->property("opened").toBool());
    QTest::mouseRelease(harness.window, Qt::LeftButton, Qt::NoModifier, to);
    QCOMPARE(seeksOf(harness).size(), 1);
    const double landed = seeksOf(harness).first().toDouble();

    // In every frame the box shows the hover's time, its line is drawn at
    // the pointer, unless the playhead is there to mark it. Once clear of
    // the playhead it comes in, from the frame after, over the band's short
    // duration, and never dims.
    QString disagreed;
    bool boxHidden = false;
    bool wasClear = false;
    qreal lastOpacity = 0;
    const auto lineIsTheBoxs = [&]() {
        if (!tip->property("visible").toBool()) {
            boxHidden = true;
            return;
        }
        const QRectF head = sceneRect(line);
        const qreal clear = 6.0;
        const bool nearHead = to.x() + 1 > head.left() - clear && to.x() < head.right() + clear;
        const qreal shown = hoverLine->isVisible() ? hoverLine->opacity() : 0.0;
        if (!nearHead && wasClear && (shown == 0.0 || shown < lastOpacity) && disagreed.isEmpty()) {
            disagreed = QStringLiteral("a line at %1 after %2 under the box %3, the playhead %4")
                            .arg(shown).arg(lastOpacity)
                            .arg(describeRect(sceneRect(tipBox)), describeRect(head));
        }
        wasClear = !nearHead;
        lastOpacity = shown;
        if (nearHead && hoverLine->isVisible() && disagreed.isEmpty()) {
            disagreed = QStringLiteral("a line at %1 beside the playhead %2")
                            .arg(describeRect(sceneRect(hoverLine)), describeRect(head));
        }
    };
    const FrameSampler sampler(harness.window, lineIsTheBoxs);
    // Playback takes the playhead on from under the pointer, which rests.
    for (int second = 0; second <= 8; ++second) {
        harness.root->setProperty("positionSeconds", landed + second);
        QVERIFY(!harness.window->grabWindow().isNull());
        QTest::qWait(20);
        lineIsTheBoxs();
    }
    QVERIFY2(disagreed.isEmpty(), qPrintable(disagreed));
    QVERIFY(!boxHidden);
    // Clear of the playhead by now: the line at the pointer, under the box,
    // which names the pointer's time.
    QVERIFY(hoverLine->isVisible());
    QVERIFY(std::abs(sceneRect(hoverLine).left() - to.x()) <= 1.0);
    QVERIFY(std::abs(sceneRect(tipBox).center().x() - to.x()) <= 2.0);
    QVERIFY(sceneRect(playhead).left() > to.x() + 2);
    const int second = seek->property("hoverSecond").toInt();
    QCOMPARE(tip->property("text").toString(),
             QStringLiteral("%1:%2").arg(second / 60).arg(second % 60, 2, 10, QLatin1Char('0')));

    // A move takes both along.
    QTest::mouseMove(harness.window, to - QPoint(12, 0));
    QTRY_VERIFY(std::abs(sceneRect(hoverLine).left() - (to.x() - 12)) <= 1.0);
    QVERIFY(hoverLine->isVisible());
    QTRY_VERIFY(std::abs(sceneRect(tipBox).center().x() - (to.x() - 12)) <= 2.0);
}

void TransportStatusTest::transportButtonsDrawTheAppsFocusRing_data() {
    addThemeRows();
}

// The transport's buttons draw their own background: the hover tint, and
// for keyboard focus the seek bar's and the volume's 2 px ring, 3 px out,
// which meets 3:1 on the chrome in both themes. The style's frame, 2.18:1
// on the light chrome, is not drawn: the background is the app's.
void TransportStatusTest::transportButtonsDrawTheAppsFocusRing() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    const QColor chrome = harness.transportChrome();
    SteppedAnimationDriver animations;
    for (const QString &name : {QStringLiteral("transportButton_previous"), QStringLiteral("transportButton_playPause"),
                                QStringLiteral("transportButton_stop"), QStringLiteral("transportButton_next"),
                                QStringLiteral("muteButton")}) {
        QQuickItem *button = harness.item(name);
        QVERIFY2(button != nullptr, qPrintable(name));
        auto *background = button->property("background").value<QQuickItem *>();
        QVERIFY2(background != nullptr, qPrintable(name));
        const QList<QQuickItem *> rings = background->findChildren<QQuickItem *>(
            QStringLiteral("transportButtonFocusRing"));
        const QList<QQuickItem *> hovers = background->findChildren<QQuickItem *>(
            QStringLiteral("transportButtonHover"));
        // The app's background, with nothing else in it: no style frame.
        QCOMPARE(rings.size(), 1);
        QCOMPARE(hovers.size(), 1);
        QCOMPARE(background->childItems().size(), 2);
        QQuickItem *ring = rings.first();
        QQuickItem *hover = hovers.first();
        QVERIFY2(!ring->isVisible(), qPrintable(name));

        // Hover: the tint, and no ring. The buttons follow the platform's
        // hover effects, which the offscreen platform turns off.
        button->setProperty("hoverEnabled", true);
        QTest::mouseMove(harness.window, sceneCentre(button));
        QVERIFY2(stepUntil(animations, [&] { return hover->isVisible() && hover->opacity() == 1.0; }), qPrintable(name));
        QVERIFY(sameColor(hover->property("color").value<QColor>(),
                          harness.item(QStringLiteral("transportBar"))->property("hoverTint").value<QColor>()));
        QVERIFY(!ring->isVisible());
        QTest::mouseMove(harness.window, QPoint(10, harness.window->height() - 10));
        QVERIFY2(stepUntil(animations, [&] { return !hover->isVisible(); }), qPrintable(name));

        // Keyboard focus: one 2 px ring, 3 px out from the button.
        button->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY2(ring->isVisible(), qPrintable(name));
        QCOMPARE(evaluateOn(ring, QStringLiteral("border.width")).toInt(), 2);
        QCOMPARE(sceneRect(ring), sceneRect(button).adjusted(-3, -3, 3, 3));
        const QColor ringColor = evaluateOn(ring, QStringLiteral("border.color")).value<QColor>();
        QVERIFY(sameColor(ringColor, harness.token("focusRing")));
        QVERIFY2(contrastRatio(ringColor, chrome) >= 3.0,
                 qPrintable(describeContrast(name, ringColor, chrome)));
        harness.item(QStringLiteral("seekSlider"))->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY2(!ring->isVisible(), qPrintable(name));
    }
    // The mute glyph, which the style's background drew before, is drawn,
    // at Next's size.
    QQuickItem *muteGlyph = harness.item(QStringLiteral("muteButtonGlyph"));
    QVERIFY(muteGlyph != nullptr && muteGlyph->isVisible());
    QVERIFY(sameColor(muteGlyph->property("color").value<QColor>(), harness.token("text")));
    QCOMPARE(muteGlyph->width(), glyphOf(harness.item(QStringLiteral("transportButton_next")))->width());
}

void TransportStatusTest::seekWithoutATrackIsALineAndNoTime() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    harness.bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QQuickItem *emptyLine = harness.item(QStringLiteral("seekEmptyLine"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *time = harness.item(QStringLiteral("transportTime"));
    QQuickItem *position = harness.item(QStringLiteral("transportTimePosition"));
    QVERIFY(emptyLine && seek && time && position);
    QTRY_VERIFY(emptyLine->isVisible());
    QCOMPARE(emptyLine->height(), 1.0);
    QCOMPARE(emptyLine->width(), seek->width());
    QCOMPARE(sceneRect(emptyLine).top(), std::round(sceneRect(seek).center().y() - 0.5));
    QVERIFY(sameColor(emptyLine->property("color").value<QColor>(),
                      withAlpha(harness.token("text"),
                                harness.item(QStringLiteral("transportBar"))->property("themeIsDark").toBool()
                                    ? 0.18 : 0.25)));
    for (const char *name : {"seekPlayhead", "seekUnplayed", "seekWaveform"}) {
        QVERIFY2(!harness.item(QString::fromLatin1(name))->isVisible(), name);
    }
    QCOMPARE(time->property("text").toString(), QStringLiteral("–:–– / –:––"));
    QVERIFY(sameColor(position->property("color").value<QColor>(), harness.token("textSecondary")));
    QVERIFY(!seek->isEnabled());
}

void TransportStatusTest::seekStoppedWithATrackKeepsItsLengthAndWaveform_data() {
    addThemeRows();
}

// Stopped with a track loaded is not the empty transport (it was drawn as
// one): the track's length stays, in the secondary colour, and its waveform
// in the unplayed tone, with no playhead and no amber. It does not seek, as
// before.
void TransportStatusTest::seekStoppedWithATrackKeepsItsLengthAndWaveform() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QObject *bridge = harness.bridge;
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/track.flac"));
    bridge->setProperty("queueLength", 1);
    bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    bridge->setProperty("waveformCoverageSeconds", 229.0);
    bridge->setProperty("waveformComplete", true);
    QQuickItem *time = harness.item(QStringLiteral("transportTime"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QVERIFY(time && seek && waveform && transport);
    QTRY_VERIFY(waveform->isVisible());
    const QRectF timeRect = sceneRect(time);

    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QCOMPARE(time->property("text").toString(), QStringLiteral("–:–– / 3:49"));
    for (const char *part : {"transportTimePosition", "transportTimeLength"}) {
        QVERIFY(sameColor(harness.item(QString::fromLatin1(part))->property("color").value<QColor>(),
                          harness.token("textSecondary")));
    }
    QCOMPARE(sceneRect(time), timeRect);
    QVERIFY(waveform->isVisible());
    QVERIFY(!harness.item(QStringLiteral("seekPlayhead"))->isVisible());
    QVERIFY(!harness.item(QStringLiteral("seekEmptyLine"))->isVisible());
    QVERIFY(!seek->isEnabled());

    // As drawn: the unplayed tone from the bar's first pixel to its last,
    // and nowhere the amber.
    const QColor chrome = harness.transportChrome();
    const QColor unplayed = mixed(chrome, transport->property("seekPlayedColor").value<QColor>(),
                                  transport->property("seekUnplayedOpacity").toDouble());
    const QRectF bar = sceneRect(seek);
    qreal scale = 1;
    const auto allUnplayed = [&]() {
        const QImage image = grabbed(harness.window, &scale);
        for (qreal x = bar.left() + 0.5; x < std::floor(bar.right()); x += 1.0) {
            const QColor pixel = pixelAt(image, QPointF(x, std::floor(bar.center().y()) + 0.5), scale);
            if (channelDistance(pixel, unplayed) > 3) {
                return false;
            }
        }
        return true;
    };
    QTRY_VERIFY(allUnplayed());

    // Stopped with no length of its own yet, as after a start: the queue's
    // length for it, and dashes when that has none either.
    bridge->setProperty("durationSeconds", 0.0);
    bridge->setProperty("durationText", QStringLiteral("00:00"));
    bridge->setProperty("playingQueueLengthText", QStringLiteral("4:05"));
    QCOMPARE(time->property("text").toString(), QStringLiteral("–:–– / 4:05"));
    bridge->setProperty("playingQueueLengthText", QString());
    QCOMPARE(time->property("text").toString(), QStringLiteral("–:–– / –:––"));

    // No track, or an empty queue: the hairline and dashes.
    bridge->setProperty("durationSeconds", 229.0);
    bridge->setProperty("durationText", QStringLiteral("03:49"));
    bridge->setProperty("playingQueueLengthText", QStringLiteral("3:49"));
    for (const bool noPath : {false, true}) {
        bridge->setProperty("queueLength", noPath ? 1 : 0);
        bridge->setProperty("currentTrackPath", noPath ? QString() : QStringLiteral("/music/track.flac"));
        QCOMPARE(time->property("text").toString(), QStringLiteral("–:–– / –:––"));
        QVERIFY(!waveform->isVisible());
        QVERIFY(harness.item(QStringLiteral("seekEmptyLine"))->isVisible());
        QVERIFY(!harness.item(QStringLiteral("seekUnplayed"))->isVisible());
    }
}

// A track made current while stopped has no waveform held: the bridge keeps
// the peaks of the track before until the new one's come, with no coverage.
void TransportStatusTest::seekStoppedShowsNoOtherTracksWaveform() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QObject *bridge = harness.bridge;
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/first.flac"));
    bridge->setProperty("queueLength", 2);
    bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    bridge->setProperty("waveformCoverageSeconds", 137.0);
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *emptyLine = harness.item(QStringLiteral("seekEmptyLine"));
    QVERIFY(waveform && emptyLine);
    // What was decoded of a track stopped early is held.
    QVERIFY(waveform->isVisible());
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/second.flac"));
    bridge->setProperty("waveformCoverageSeconds", 0.0);
    bridge->setProperty("durationSeconds", 0.0);
    QVERIFY(!waveform->isVisible());
    QVERIFY(emptyLine->isVisible());
}

void TransportStatusTest::seekShowsNoOtherTracksWaveformInAnyState_data() {
    QTest::addColumn<QString>("state");
    QTest::newRow("playing") << QStringLiteral("Playing");
    QTest::newRow("paused") << QStringLiteral("Paused");
}

// Playing or paused as well as stopped, the bar keeps the empty line until
// the new track's peaks come and can be placed: the bridge holds the peaks of
// the track before with no coverage until then, and a track's first peaks
// have no place before its length comes (the waveform item would spread them
// over the whole bar).
void TransportStatusTest::seekShowsNoOtherTracksWaveformInAnyState() {
    QFETCH(QString, state);
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QObject *bridge = harness.bridge;
    bridge->setProperty("playbackState", state);
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/first.flac"));
    bridge->setProperty("queueLength", 2);
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *emptyLine = harness.item(QStringLiteral("seekEmptyLine"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QVERIFY(waveform && emptyLine && seek);

    // Peaks with no coverage yet, as on the first Play: not this track's.
    bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    QVERIFY(!waveform->isVisible());
    QVERIFY(emptyLine->isVisible());
    // As drawn: the bar's line alone, nothing above or below the middle.
    const QColor chrome = harness.transportChrome();
    const QRectF bar = sceneRect(seek);
    qreal scale = 1;
    QQuickItem *playhead = harness.item(QStringLiteral("seekPlayhead"));
    QVERIFY(playhead);
    const auto lineAlone = [&]() {
        const QImage image = grabbed(harness.window, &scale);
        // Clear of the playhead.
        const QRectF head = sceneRect(playhead).adjusted(-2, 0, 2, 0);
        for (qreal x = std::floor(bar.left()) + 0.5; x < std::floor(bar.right()); x += 4.0) {
            if (playhead->isVisible() && x >= head.left() && x <= head.right()) {
                continue;
            }
            for (const qreal dy : {-6.0, -3.0, 3.0, 6.0}) {
                const QColor pixel = pixelAt(image, QPointF(x, std::floor(bar.center().y()) + 0.5 + dy), scale);
                if (channelDistance(pixel, chrome) > 3) {
                    return false;
                }
            }
        }
        return true;
    };
    QTRY_VERIFY(lineAlone());

    // The track's first coverage before its length: nowhere to place it
    // (the item would stretch it over the whole bar).
    bridge->setProperty("durationSeconds", 0.0);
    bridge->setProperty("waveformCoverageSeconds", 2.0);
    QVERIFY(!waveform->isVisible());
    QVERIFY(emptyLine->isVisible());
    QTRY_VERIFY(lineAlone());

    // With the length: its waveform, as far as it goes.
    bridge->setProperty("durationSeconds", 229.0);
    bridge->setProperty("waveformCoverageSeconds", 30.0);
    QVERIFY(waveform->isVisible());
    QVERIFY(!emptyLine->isVisible());

    // The next track: its peaks are not here yet, and the held ones go.
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/second.flac"));
    bridge->setProperty("waveformCoverageSeconds", 0.0);
    QVERIFY(!waveform->isVisible());
    QVERIFY(emptyLine->isVisible());
    QTRY_VERIFY(lineAlone());

    // A waveform read whole from the cache has no coverage of its own, and
    // spans the track whatever its length.
    bridge->setProperty("durationSeconds", 0.0);
    bridge->setProperty("waveformComplete", true);
    QVERIFY(waveform->isVisible());
    QVERIFY(!emptyLine->isVisible());
}

// Gapless and Repeat One never stop, so they never take the stopped look:
// the playhead and the position stay, also for the moment without a length
// and peaks.
void TransportStatusTest::transportStaysTheTrackThroughATrackChange() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QObject *bridge = harness.bridge;
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/first.flac"));
    bridge->setProperty("queueLength", 2);
    QQuickItem *time = harness.item(QStringLiteral("transportTime"));
    QQuickItem *playhead = harness.item(QStringLiteral("seekPlayhead"));
    QVERIFY(time && playhead);
    // The next track, then the same again as Repeat One plays it.
    for (int change = 0; change < 2; ++change) {
        bridge->setProperty("currentTrackPath", QStringLiteral("/music/second.flac"));
        bridge->setProperty("durationSeconds", 0.0);
        bridge->setProperty("waveformCoverageSeconds", 0.0);
        bridge->setProperty("playingQueueLengthText", QStringLiteral("4:05"));
        harness.root->setProperty("positionText", QStringLiteral("00:00"));
        QVERIFY(playhead->isVisible());
        QCOMPARE(time->property("text").toString(), QStringLiteral("0:00 / –:––"));
        QVERIFY(sameColor(harness.item(QStringLiteral("transportTimePosition"))->property("color").value<QColor>(),
                          harness.token("text")));
        bridge->setProperty("durationSeconds", 245.0);
        bridge->setProperty("durationText", QStringLiteral("04:05"));
        QCOMPARE(time->property("text").toString(), QStringLiteral("0:00 / 4:05"));
    }
}

void TransportStatusTest::seekMarksWhereTheFileEnds_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("breeze dark") << true << 10.0;
    QTest::newRow("breeze light") << false << 10.0;
    QTest::newRow("breeze dark, 24 pt") << true << 24.0;
}

// A file known to end early has the status bar's warning sign on its
// waveform at the cut, under the playhead, and the seek bar's description
// says where it ends (the waveform only stopped, with nothing to tell why).
void TransportStatusTest::seekMarksWhereTheFileEnds() {
    QFETCH(bool, dark);
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QObject *bridge = harness.bridge;
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *mark = harness.item(QStringLiteral("seekEndsEarlyMark"));
    QVERIFY(seek && mark);
    bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    bridge->setProperty("waveformCoverageSeconds", 137.0);
    // A waveform still being analysed is no cut.
    QVERIFY(!mark->isVisible());
    bridge->setProperty("waveformEndsEarly", true);
    QTRY_VERIFY(mark->isVisible());
    const QRectF bar = sceneRect(seek);
    const QRectF markRect = sceneRect(mark);
    QVERIFY2(std::abs(markRect.center().x() - (bar.left() + 137.0 / 229.0 * std::floor(bar.width()))) <= 1.0,
             qPrintable(describeRect(markRect)));
    QVERIFY2(within(markRect, bar), qPrintable(describeRect(markRect)));
    QCOMPARE(markRect.width(), std::round(16.0 * pointSize / 10.0));
    // The gap is the waveform's height, with no slivers of it by the sign.
    const QRectF wave = sceneRect(harness.item(QStringLiteral("seekWaveform")));
    QCOMPARE(markRect.top(), wave.top());
    QCOMPARE(markRect.height(), wave.height());
    QCOMPARE(markRect.topLeft(), QPointF(std::round(markRect.left()), std::round(markRect.top())));
    QQuickItem *glyph = harness.item(QStringLiteral("seekEndsEarlyGlyph"));
    QVERIFY(glyph != nullptr);
    QVERIFY(glyph->property("source").toString().endsWith(QStringLiteral("status-warning.svg")));
    // In the text colour, as the status bar's warning that names it.
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("text")));
    QVERIFY2(contrastRatio(harness.token("text"), harness.transportChrome()) >= 4.5, "the mark on the chrome");
    // Centred on the cut.
    QVERIFY2(std::abs(sceneRect(glyph).center().x() - markRect.center().x()) <= 0.5,
             qPrintable(describeRect(sceneRect(glyph))));
    // Under the playhead, over the waveform and its unplayed cover.
    QQuickItem *playhead = harness.item(QStringLiteral("seekPlayhead"));
    const QList<QQuickItem *> layers = playhead->parentItem()->childItems();
    QVERIFY(layers.indexOf(harness.item(QStringLiteral("seekUnplayed"))) < layers.indexOf(mark));
    QVERIFY(layers.indexOf(mark) < layers.indexOf(playhead));
    QCOMPARE(accessibleText(seek, QAccessible::Description), QStringLiteral("1:17 of 3:49. The file ends at 2:17."));

    // At the bar's very end it stays on the bar.
    bridge->setProperty("waveformCoverageSeconds", 228.9);
    QVERIFY(within(sceneRect(mark), bar));
    // Paused keeps it. The next track's, without a cut, has neither.
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QVERIFY(mark->isVisible());
    bridge->setProperty("waveformEndsEarly", false);
    QVERIFY(!mark->isVisible());
    QTRY_COMPARE(accessibleText(seek, QAccessible::Description), QStringLiteral("1:17 of 3:49"));
    // Without a length or peaks the cut has no place on the bar.
    bridge->setProperty("waveformEndsEarly", true);
    bridge->setProperty("durationSeconds", 0.0);
    QVERIFY(!mark->isVisible());
    bridge->setProperty("durationSeconds", 229.0);
    bridge->setProperty("waveformPeaksPacked", QByteArray());
    QVERIFY(!mark->isVisible());
}

// Both themes for the drawn baseline's contrast, and a large font, whose
// thresholds for the words differ.
void TransportStatusTest::issuesButtonNamesTheEndsEarlyIssue_data() {
    seekMarksWhereTheFileEnds_data();
}

// Where the playing file's early end is the only new issue, the issues
// button says so, and when, "File ends at 2:17" in the transport's clock
// format, rather than "1 new issue", which gave no reason to open it, or
// "File ends early", which left the time to the seek bar's mark far from
// it; with less room, "File ends early", the time in its tooltip, and
// accessibility hears the time either way. The count stays in its
// accessible description. Another new issue, one seen,
// one about another file, or a bar without room for the words (they never
// cost the format a part) bring the count back. Past the cut, the seek bar
// draws the empty line of a bar without a waveform, as strong as there,
// so the missing part reads as missing time.
void TransportStatusTest::issuesButtonNamesTheEndsEarlyIssue() {
    QFETCH(bool, dark);
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QObject *bridge = harness.bridge;
    QQuickItem *button = harness.item(QStringLiteral("statusBarErrorsButton"));
    QQuickItem *label = harness.item(QStringLiteral("statusBarErrorsLabel"));
    QQuickItem *glyph = harness.item(QStringLiteral("statusBarErrorsGlyph"));
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QQuickItem *mark = harness.item(QStringLiteral("seekEndsEarlyMark"));
    QQuickItem *baseline = harness.item(QStringLiteral("seekEndsEarlyBaseline"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QVERIFY(button && label && glyph && format && mark && baseline && seek);
    const QString path = QStringLiteral("/music/cut.flac");
    bridge->setProperty("currentTrackPath", path);
    bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    bridge->setProperty("waveformCoverageSeconds", 137.0);
    bridge->setProperty("waveformEndsEarly", true);
    QVERIFY(!baseline->isVisible() || mark->isVisible());
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("cut.flac ends early."), path));
    const QString named = QStringLiteral("File ends at 2:17");
    const QString namedShort = QStringLiteral("File ends early");
    QTRY_COMPARE(label->property("text").toString(), named);
    // One severity: the warning's triangle, as the mark's.
    QVERIFY(glyph->isVisible());
    QVERIFY(glyph->property("source").toString().endsWith(QStringLiteral("status-warning.svg")));
    const QString accessibleName = QStringLiteral("File ends at 2:17: show recent issues");
    QCOMPARE(accessibleText(button, QAccessible::Name), accessibleName);
    QObject *toolTip = harness.root->findChild<QObject *>(QStringLiteral("statusBarErrorsToolTip"));
    QVERIFY(toolTip != nullptr);
    QCOMPARE(toolTip->property("message").toString(), QStringLiteral("Show Recent Issues"));
    const QString description = accessibleText(button, QAccessible::Description);
    QVERIFY2(description.startsWith(QStringLiteral("1 new issue. ")), qPrintable(description));
    QVERIFY2(description.contains(QStringLiteral("cut.flac ends early.")), qPrintable(description));
    // The format whole beside it.
    QCOMPARE(format->property("text").toString(), QStringLiteral("FLAC · 16-bit / 44.1 kHz · Stereo · 557 kbps"));

    // The baseline: from just after the mark to the bar's end, on the
    // waveform's middle row, over the unplayed cover and under the mark.
    QVERIFY(baseline->isVisible());
    const QRectF bar = sceneRect(seek);
    const QRectF markRect = sceneRect(mark);
    const QRectF line = sceneRect(baseline);
    QCOMPARE(line.left(), markRect.right());
    QCOMPARE(line.right(), sceneRect(baseline->parentItem()).right());
    QVERIFY(line.right() <= bar.right());
    QCOMPARE(line.height(), 1.0);
    const QRectF wave = sceneRect(harness.item(QStringLiteral("seekWaveform")));
    // Over the waveform's own line past its end, whose row it is.
    QCOMPARE(line.top(), wave.top() + std::floor(wave.height() / 2));
    const QList<QQuickItem *> layers = baseline->parentItem()->childItems();
    QVERIFY(layers.indexOf(harness.item(QStringLiteral("seekUnplayed"))) < layers.indexOf(baseline));
    QVERIFY(layers.indexOf(baseline) < layers.indexOf(mark));
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    const QColor lineColor = transport->property("seekEmptyLineColor").value<QColor>();
    QVERIFY(sameColor(baseline->property("color").value<QColor>(), lineColor));
    {
        // As drawn: at least as strong as the empty bar's line on the
        // chrome, and faint, under the mark's 3:1.
        qreal scale = 1;
        const QImage image = grabbed(harness.window, &scale);
        const QColor drawn = image.pixelColor(int((line.left() + line.right()) / 2 * scale),
                                              int((line.top() + 0.5) * scale));
        const QColor chrome = harness.transportChrome();
        const double emptyLine = contrastRatio(drawnOver(lineColor, chrome), chrome);
        const double ratio = contrastRatio(drawn, chrome);
        QVERIFY2(ratio >= emptyLine - 0.02 && ratio < 3.0,
                 qPrintable(QStringLiteral("baseline %1, %2:1; the empty line %3:1")
                                .arg(drawn.name()).arg(ratio).arg(emptyLine)));
    }

    // The bar narrower: the name with its time, then without it, only
    // where it fits beside the whole format, the count elsewhere, never a
    // format part fewer for the name.
    bool counted = false;
    bool namedSeen = false;
    bool namedShortSeen = false;
    for (int width = 1600; width >= 300; width -= 4) {
        harness.window->setWidth(width);
        QTRY_COMPARE(harness.item(QStringLiteral("statusBar"))->width(), qreal(width));
        // Laid out as drawn.
        static_cast<void>(harness.window->grabWindow());
        const QString text = label->property("text").toString();
        const int shown = format->property("shownCount").toInt();
        const QString where = QStringLiteral("%1 px: \"%2\", %3 parts").arg(width).arg(text).arg(shown);
        if (text == named) {
            QVERIFY2(!namedShortSeen && !counted, qPrintable(where));
            namedSeen = true;
            QVERIFY2(shown == 4, qPrintable(where));
        } else if (text == namedShort) {
            QVERIFY2(!counted, qPrintable(where));
            namedShortSeen = true;
            QVERIFY2(shown == 4, qPrintable(where));
            // The time where the bar leaves it out: in the tooltip, and as
            // accessibility hears it.
            QCOMPARE(toolTip->property("message").toString(), QStringLiteral("File ends at 2:17\nShow Recent Issues"));
            QCOMPARE(accessibleText(button, QAccessible::Name), accessibleName);
        } else {
            QVERIFY2(text == QStringLiteral("1 new issue"), qPrintable(where));
            QCOMPARE(toolTip->property("message").toString(), QStringLiteral("Show Recent Issues"));
            counted = true;
        }
    }
    QVERIFY(counted);
    QVERIFY(namedSeen);
    QVERIFY(namedShortSeen);
    harness.window->setWidth(1600);
    QTRY_COMPARE(label->property("text").toString(), named);

    // About another file, or a second new issue: the count.
    QVERIFY(QMetaObject::invokeMethod(harness.errors, "clear"));
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("other.flac ends early."), QStringLiteral("/music/other.flac")));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("1 new issue"));
    QVERIFY(QMetaObject::invokeMethod(harness.errors, "clear"));
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("cut.flac ends early."), path));
    QTRY_COMPARE(label->property("text").toString(), named);
    QVERIFY(harness.reportIssue(2, 0, QStringLiteral("A folder couldn't be read.")));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("2 new issues"));
    // Seen: the count, without "new".
    QVERIFY(QMetaObject::invokeMethod(harness.errors, "markSeen"));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("2 issues"));
    // The next track, without a cut: the count, and no baseline.
    QVERIFY(QMetaObject::invokeMethod(harness.errors, "clear"));
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("cut.flac ends early."), path));
    QTRY_COMPARE(label->property("text").toString(), named);
    bridge->setProperty("waveformEndsEarly", false);
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("1 new issue"));
    QVERIFY(!baseline->isVisible());
}

// #541: a clip of a second or less has a length, so the playhead is drawn
// and moves across the waveform, its length shows and the bar seeks.
void TransportStatusTest::seekPlayheadMovesAcrossAShortTrack_data() {
    QTest::addColumn<double>("duration");
    QTest::addColumn<QString>("durationText");
    QTest::addColumn<QString>("lengthShown");
    QTest::newRow("one second") << 1.0 << QStringLiteral("00:01") << QStringLiteral("0:01");
    QTest::newRow("under a second") << 0.4 << QStringLiteral("00:00") << QStringLiteral("0:00");
}

void TransportStatusTest::seekPlayheadMovesAcrossAShortTrack() {
    QFETCH(double, duration);
    QFETCH(QString, durationText);
    QFETCH(QString, lengthShown);
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    harness.root->setProperty("positionSeconds", 0.0);
    harness.root->setProperty("positionText", QStringLiteral("00:00"));
    harness.bridge->setProperty("durationSeconds", duration);
    harness.bridge->setProperty("durationText", durationText);
    harness.bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    harness.bridge->setProperty("waveformCoverageSeconds", duration);
    harness.bridge->setProperty("waveformComplete", true);
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *casing = harness.item(QStringLiteral("seekPlayhead"));
    QQuickItem *line = harness.item(QStringLiteral("seekPlayheadLine"));
    QQuickItem *unplayed = harness.item(QStringLiteral("seekUnplayed"));
    QQuickItem *length = harness.item(QStringLiteral("transportTimeLength"));
    QVERIFY(seek && waveform && casing && line && unplayed && length);
    QVERIFY(seek->isEnabled());
    QCOMPARE(length->property("text").toString(), QStringLiteral(" / ") + lengthShown);

    qreal previousLeft = -1;
    for (const double fraction : {0.0, 0.25, 0.5, 0.75, 1.0}) {
        const QByteArray at = QByteArray::number(fraction);
        harness.root->setProperty("positionSeconds", duration * fraction);
        QVERIFY2(casing->isVisible() && line->isVisible() && unplayed->isVisible(), at.constData());
        QCOMPARE(line->width(), 2.0);
        QCOMPARE(line->height(), 28.0);
        const QRectF lineRect = sceneRect(line);
        const QRectF waveRect = sceneRect(waveform);
        QVERIFY2(qFuzzyCompare(lineRect.left() + 1, playheadLeftAt(seek, fraction) + 1),
                 qPrintable(QStringLiteral("%1 at %2").arg(lineRect.left()).arg(fraction)));
        QVERIFY2(lineRect.left() > previousLeft, at.constData());
        QVERIFY2(lineRect.left() >= waveRect.left() && lineRect.right() <= waveRect.right(), at.constData());
        // The unplayed part starts at the line.
        QCOMPARE(sceneRect(unplayed).left(), lineRect.left());
        previousLeft = lineRect.left();
    }
    // At the end, the line is at the bar's end, cut by nothing.
    QCOMPARE(sceneRect(line).right(), sceneRect(seek).left() + std::floor(sceneRect(seek).width() + 1e-6));

    // Drawn halfway, in the playhead's amber over the waveform.
    harness.root->setProperty("positionSeconds", duration / 2);
    qreal scale = 1.0;
    const QImage image = grabbed(harness.window, &scale);
    QVERIFY(!image.isNull());
    const QRectF lineRect = sceneRect(line);
    const QColor drawn = pixelAt(image, QPointF(lineRect.left() + 0.5, sceneRect(waveform).center().y()), scale);
    QVERIFY2(channelDistance(drawn, harness.playhead()) <= 1, qPrintable(drawn.name()));

    // The keys seek within the short track.
    seek->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyClick(harness.window, Qt::Key_Right);
    const QVariantList seeks = seeksOf(harness);
    QCOMPARE(seeks.size(), 1);
    QCOMPARE(seeks.first().toDouble(), duration);
}

// #541: until the length is known, or when what the engine reports is no
// length, the playhead stays drawn at the start with the whole waveform
// unplayed, the bar does not seek, and the length shows as unknown. When
// the length comes, the playhead moves to the position.
void TransportStatusTest::seekPlayheadWaitsAtTheStartWithoutALength_data() {
    QTest::addColumn<double>("duration");
    QTest::newRow("not yet known") << 0.0;
    QTest::newRow("not a number") << std::numeric_limits<double>::quiet_NaN();
    QTest::newRow("infinite") << std::numeric_limits<double>::infinity();
}

void TransportStatusTest::seekPlayheadWaitsAtTheStartWithoutALength() {
    QFETCH(double, duration);
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    harness.bridge->setProperty("durationSeconds", duration);
    harness.bridge->setProperty("durationText", QStringLiteral("00:00"));
    harness.bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    harness.bridge->setProperty("waveformCoverageSeconds", 0.6);
    harness.bridge->setProperty("waveformComplete", false);
    harness.root->setProperty("positionSeconds", 1.0);
    harness.root->setProperty("positionText", QStringLiteral("00:01"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *casing = harness.item(QStringLiteral("seekPlayhead"));
    QQuickItem *line = harness.item(QStringLiteral("seekPlayheadLine"));
    QQuickItem *unplayed = harness.item(QStringLiteral("seekUnplayed"));
    QQuickItem *time = harness.item(QStringLiteral("transportTime"));
    QVERIFY(seek && waveform && casing && line && unplayed && time);

    QVERIFY(casing->isVisible() && line->isVisible());
    QCOMPARE(line->width(), 2.0);
    QCOMPARE(line->height(), 28.0);
    QCOMPARE(sceneRect(line).left(), sceneRect(seek).left());
    QVERIFY(unplayed->isVisible());
    QCOMPARE(sceneRect(unplayed).left(), sceneRect(waveform).left());
    QCOMPARE(sceneRect(unplayed).right(), sceneRect(waveform).right());
    QVERIFY(!seek->isEnabled());
    QCOMPARE(seek->property("value").toDouble(), 0.0);
    QCOMPARE(time->property("text").toString(), QStringLiteral("0:01 / –:––"));
    qreal scale = 1.0;
    const QImage image = grabbed(harness.window, &scale);
    QVERIFY(!image.isNull());
    const QColor drawn = pixelAt(image, QPointF(sceneRect(line).left() + 0.5, sceneRect(waveform).center().y()), scale);
    QVERIFY2(channelDistance(drawn, harness.playhead()) <= 1, qPrintable(drawn.name()));

    // The length comes: a 2 s track, 1 s in.
    harness.bridge->setProperty("durationSeconds", 2.0);
    harness.bridge->setProperty("durationText", QStringLiteral("00:02"));
    QVERIFY(seek->isEnabled());
    QCOMPARE(sceneRect(line).left(), playheadLeftAt(seek, 0.5));
    QCOMPARE(sceneRect(unplayed).left(), sceneRect(line).left());
    QCOMPARE(time->property("text").toString(), QStringLiteral("0:01 / 0:02"));
}

// #541: a zero-length file plays with no length and no waveform, so the
// playhead waits at the start over the empty line; when it fails, playback
// stops and the bar is empty; the next track's playhead is drawn again.
void TransportStatusTest::seekPlayheadThroughAZeroLengthFileThatFails() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    harness.bridge->setProperty("durationSeconds", 0.0);
    harness.bridge->setProperty("durationText", QStringLiteral("00:00"));
    harness.root->setProperty("positionSeconds", 0.0);
    harness.root->setProperty("positionText", QStringLiteral("00:00"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *emptyLine = harness.item(QStringLiteral("seekEmptyLine"));
    QQuickItem *casing = harness.item(QStringLiteral("seekPlayhead"));
    QQuickItem *line = harness.item(QStringLiteral("seekPlayheadLine"));
    QQuickItem *time = harness.item(QStringLiteral("transportTime"));
    QVERIFY(seek && emptyLine && casing && line && time);
    QVERIFY(emptyLine->isVisible());
    QVERIFY(casing->isVisible() && line->isVisible());
    QCOMPARE(sceneRect(line).left(), sceneRect(seek).left());
    QVERIFY(!seek->isEnabled());
    QCOMPARE(time->property("text").toString(), QStringLiteral("0:00 / –:––"));

    // It fails: playback stops.
    harness.bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    for (const char *name : {"seekPlayhead", "seekUnplayed", "seekWaveform"}) {
        QVERIFY2(!harness.item(QString::fromLatin1(name))->isVisible(), name);
    }
    QVERIFY(emptyLine->isVisible());
    QCOMPARE(time->property("text").toString(), QStringLiteral("–:–– / –:––"));

    // The next track, a second long, half played.
    harness.bridge->setProperty("durationSeconds", 1.0);
    harness.bridge->setProperty("durationText", QStringLiteral("00:01"));
    harness.root->setProperty("positionSeconds", 0.5);
    harness.bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QVERIFY(casing->isVisible() && line->isVisible());
    QCOMPARE(sceneRect(line).left(), playheadLeftAt(seek, 0.5));
    QVERIFY(seek->isEnabled());
}

void TransportStatusTest::timeReadoutShowsPositionAndLength() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *time = harness.item(QStringLiteral("transportTime"));
    QQuickItem *position = harness.item(QStringLiteral("transportTimePosition"));
    QQuickItem *length = harness.item(QStringLiteral("transportTimeLength"));
    QVERIFY(time && position && length);
    QCOMPARE(time->property("text").toString(), QStringLiteral("1:17 / 3:49"));
    QVERIFY(sameColor(position->property("color").value<QColor>(), harness.token("text")));
    QVERIFY(sameColor(length->property("color").value<QColor>(), harness.token("textSecondary")));
    // Tabular figures, so the time does not shift as it counts.
    const QFont font = position->property("font").value<QFont>();
    QVERIFY(font.featureTags().contains(QFont::Tag("tnum")));
    // The clock's text changes once a second.
    harness.root->setProperty("positionText", QStringLiteral("01:18"));
    QCOMPARE(time->property("text").toString(), QStringLiteral("1:18 / 3:49"));
    // Hours: the readout grows to fit, and keeps the hours' leading digits.
    harness.root->setProperty("positionText", QStringLiteral("1:02:03"));
    harness.bridge->setProperty("durationText", QStringLiteral("1:20:00"));
    harness.bridge->setProperty("durationSeconds", 4800.0);
    QCOMPARE(time->property("text").toString(), QStringLiteral("1:02:03 / 1:20:00"));
    QTRY_VERIFY(time->width() >= time->childItems().first()->implicitWidth());
}

// While a drag or held keys move the playhead, the readout shows the
// gesture's second, as the playhead and its time box do (it kept playback's,
// 0:09 beside a box and a playhead at 1:43); at the release playback's
// takes over at once, with no frame of the gesture's left.
void TransportStatusTest::timeReadoutFollowsTheSeekGesture() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *position = harness.item(QStringLiteral("transportTimePosition"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("seekTimeBox"));
    QVERIFY(seek && position && tip);
    QCOMPARE(position->property("text").toString(), QStringLiteral("1:17"));
    const auto clock = [](double seconds) {
        const int second = int(std::floor(seconds));
        return QStringLiteral("%1:%2").arg(second / 60).arg(second % 60, 2, 10, QLatin1Char('0'));
    };

    // A drag: the readout is the box's time, in the text colour, at every
    // move.
    const QRectF bar = sceneRect(seek);
    const int y = qRound(bar.center().y());
    const auto at = [&bar, y](double fraction) { return QPoint(qRound(bar.left() + fraction * bar.width()), y); };
    QTest::mouseMove(harness.window, at(0.1));
    QTest::mousePress(harness.window, Qt::LeftButton, Qt::NoModifier, at(0.1));
    for (const double fraction : {0.2, 0.35, 0.46}) {
        QTest::mouseMove(harness.window, at(fraction));
        const double gesture = seek->property("gestureValue").toDouble();
        QVERIFY(std::isfinite(gesture));
        QCOMPARE(position->property("text").toString(), clock(gesture));
        QTRY_COMPARE(tip->property("text").toString(), clock(gesture));
    }
    QVERIFY(position->property("text").toString() != QStringLiteral("1:17"));
    QVERIFY(sameColor(position->property("color").value<QColor>(), harness.token("text")));
    // The release seeks, and playback's position is the readout's at once.
    QTest::mouseRelease(harness.window, Qt::LeftButton, Qt::NoModifier, at(0.46));
    QCOMPARE(seeksOf(harness).size(), 1);
    QCOMPARE(position->property("text").toString(), QStringLiteral("1:17"));

    // Held keys: each step's time while held, playback's at the release.
    seek->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyPress(harness.window, Qt::Key_Right);
    QVERIFY(seek->property("adjusting").toBool());
    QCOMPARE(position->property("text").toString(), QStringLiteral("1:22"));
    QTest::keyPress(harness.window, Qt::Key_Right, Qt::NoModifier);
    QCOMPARE(position->property("text").toString(), QStringLiteral("1:27"));
    QTest::keyRelease(harness.window, Qt::Key_Right);
    QVERIFY(!seek->property("adjusting").toBool());
    QCOMPARE(seeksOf(harness).size(), 2);
    QCOMPARE(seeksOf(harness).last().toDouble(), 87.0);
    harness.root->setProperty("positionText", QStringLiteral("01:27"));
    QCOMPARE(position->property("text").toString(), QStringLiteral("1:27"));
}

void TransportStatusTest::muteButtonIsClearOfTheVolumeGroove_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The mute button's hover fill and its focus ring are clear of the volume's
// groove, also of the thumb's ring at no volume (the fill butted against the
// groove, which was drawn through the ring).
void TransportStatusTest::muteButtonIsClearOfTheVolumeGroove() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *mute = harness.item(QStringLiteral("muteButton"));
    QQuickItem *volume = harness.item(QStringLiteral("volumeSlider"));
    QQuickItem *groove = harness.item(QStringLiteral("volumeGroove"));
    QQuickItem *thumb = harness.item(QStringLiteral("volumeThumb"));
    QVERIFY(mute && volume && groove && thumb);
    QQuickItem *ring = itemNamed(mute, QStringLiteral("transportButtonFocusRing"));
    QQuickItem *fill = itemNamed(mute, QStringLiteral("transportButtonHover"));
    QVERIFY(ring && fill);
    mute->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(ring->isVisible());
    QVERIFY2(sceneRect(groove).left() - sceneRect(ring).right() >= 3.0,
             qPrintable(describeRect(sceneRect(ring)) + QLatin1Char(' ') + describeRect(sceneRect(groove))));
    QVERIFY(sceneRect(groove).left() - sceneRect(fill).right() >= 6.0);
    harness.bridge->setProperty("volume", 0.0);
    volume->forceActiveFocus(Qt::TabFocusReason);
    QQuickItem *thumbRing = harness.item(QStringLiteral("volumeFocusRing"));
    QTRY_VERIFY(thumbRing->isVisible());
    QVERIFY(sceneRect(thumbRing).left() >= sceneRect(fill).right());
}

void TransportStatusTest::previousGlyphStartsOnTheContentEdge_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<bool>("dark");
    // The glyph's place and the ring's follow the font alone; the themes
    // take turns.
    QTest::newRow("10 pt, dark") << 10.0 << true;
    QTest::newRow("14 pt, light") << 14.0 << false;
    QTest::newRow("24 pt, dark") << 24.0 << true;
}

// Previous's glyph starts on the 12 px content edge, where the library's
// rows and the status bar's text do, as the transport's right end is
// measured to the volume's groove (its ink was at 20 px, with the button's
// clear space added to the inset). Its hover tint and focus ring stay inside
// the window, the ring 1 px clear of its edge at every font: at a large font,
// whose clear space would put the ring on or past the window's edge, the
// glyph starts a pixel or more further in.
void TransportStatusTest::previousGlyphStartsOnTheContentEdge() {
    QFETCH(qreal, pointSize);
    QFETCH(bool, dark);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QCOMPARE(harness.tokens->property("basePointSize").toReal(), pointSize);
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QQuickItem *button = harness.item(QStringLiteral("transportButton_previous"));
    QVERIFY(transport && button);
    QCOMPARE(sceneRect(transport).left(), 0.0);
    QQuickItem *glyph = glyphOf(button);
    QVERIFY(glyph != nullptr);
    const qreal clearSpace = transport->property("smallGlyphInset").toReal();
    // 12 px, unless the ring, 3 px outside the button, would come closer
    // than 1 px to the window's edge, as it is at 10 pt (at 24 pt it touched
    // the edge).
    const qreal expectedLeft = std::max(12.0, 3.0 + 1.0 + clearSpace);
    QCOMPARE(sceneRect(glyph).left(), expectedLeft);
    if (pointSize == 10.0) {
        QCOMPARE(expectedLeft, 12.0);
    }

    // As drawn, along the glyph's middle row: the first column at least
    // half as far from the chrome as the glyph's strongest, so that how a
    // mask is coloured offscreen, or a disabled glyph's colour, doesn't
    // count. The glyph's bar is at its left.
    const QColor chrome = harness.transportChrome();
    const auto inkColumn = [&]() {
        qreal scale = 1;
        const QImage image = grabbed(harness.window, &scale);
        const int middle = int(sceneRect(glyph).center().y());
        QList<int> distances;
        for (int x = 0; x < int(sceneRect(glyph).right()) + 2; ++x) {
            distances.append(channelDistance(pixelAt(image, QPointF(x + 0.5, middle + 0.5), scale), chrome));
        }
        const int strongest = *std::max_element(distances.cbegin(), distances.cend());
        for (int x = 0; strongest >= 16 && x < distances.size(); ++x) {
            if (distances[x] * 2 >= strongest) {
                return x;
            }
        }
        return -1;
    };
    int ink = -1;
    QTRY_VERIFY((ink = inkColumn()) >= 0);
    QCOMPARE(qreal(ink), expectedLeft);

    // Hovered and focused, the tint and the ring inside the window.
    auto *background = button->property("background").value<QQuickItem *>();
    QVERIFY(background != nullptr);
    QQuickItem *hover = background->findChildren<QQuickItem *>(QStringLiteral("transportButtonHover")).value(0);
    QQuickItem *ring = background->findChildren<QQuickItem *>(QStringLiteral("transportButtonFocusRing")).value(0);
    QVERIFY(hover && ring);
    button->setProperty("hoverEnabled", true);
    SteppedAnimationDriver animations;
    // From elsewhere, so that the move is one, after the last row's.
    QTest::mouseMove(harness.window, QPoint(harness.window->width() / 2, harness.window->height() - 10));
    QTest::mouseMove(harness.window, sceneCentre(button));
    QVERIFY(stepUntil(animations, [&] { return hover->isVisible() && hover->opacity() == 1.0; }));
    QVERIFY2(sceneRect(hover).left() >= 0.0, qPrintable(describeRect(sceneRect(hover))));
    button->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(ring->isVisible());
    QVERIFY2(sceneRect(ring).left() >= 1.0 && sceneRect(ring).top() >= sceneRect(transport).top(),
             qPrintable(describeRect(sceneRect(ring))));
    // The ring's left side drawn, in full, at the window's edge or in it.
    qreal scale = 1;
    const QImage image = grabbed(harness.window, &scale);
    const QColor ringColor = harness.token("focusRing");
    const QPointF ringLeft(sceneRect(ring).left() + 1.0, sceneRect(ring).center().y());
    QVERIFY2(channelDistance(pixelAt(image, ringLeft, scale), ringColor) <= 8,
             qPrintable(pixelAt(image, ringLeft, scale).name()));
}

void TransportStatusTest::volumeMuteKeepsTheThumb_data() {
    addThemeRows();
}

// A mute leaves the thumb at the volume it put aside (it threw the thumb
// to 0), dims the filled groove to the unfilled colour, and empties the
// thumb at rest over the same fade: its inside goes to the chrome within
// its 2 px edge in the played colour, so it still reads as a handle to move
// (dimmed solid with the groove, it read as a slider that was off). It
// shows the muted glyph; the tooltip says so. A hover still shows the
// thumb in its active colour. Unmuting brings both back.
void TransportStatusTest::volumeMuteKeepsTheThumb() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QQuickItem *mute = harness.item(QStringLiteral("muteButton"));
    QQuickItem *muteGlyph = harness.item(QStringLiteral("muteButtonGlyph"));
    QQuickItem *volume = harness.item(QStringLiteral("volumeSlider"));
    QQuickItem *groove = harness.item(QStringLiteral("volumeGroove"));
    QQuickItem *fill = harness.item(QStringLiteral("volumeGrooveFill"));
    QQuickItem *thumb = harness.item(QStringLiteral("volumeThumb"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("volumeToolTip"));
    QVERIFY(transport && mute && muteGlyph && volume && groove && fill && thumb && tip);
    const QColor played = transport->property("seekPlayedColor").value<QColor>();
    const QColor chrome = transport->property("chromeColor").value<QColor>();
    QCOMPARE(volume->property("value").toDouble(), 80.0);
    const qreal thumbX = thumb->x();
    const qreal fillWidth = fill->width();
    QVERIFY(muteGlyph->property("source").toString().endsWith(QStringLiteral("/volume.svg")));

    const QColor unfilled = groove->property("color").value<QColor>();
    const auto colorOf = [](QQuickItem *item) { return item->property("color").value<QColor>(); };
    const auto edgeOf = [](QQuickItem *item) {
        return item->property("border").value<QObject *>()->property("color").value<QColor>();
    };
    const auto edgeWidthOf = [](QQuickItem *item) {
        return item->property("border").value<QObject *>()->property("width").toReal();
    };
    // A solid thumb in the played colour, its edge in the same colour.
    QVERIFY(sameColor(colorOf(thumb), played));
    QVERIFY(sameColor(edgeOf(thumb), played));
    QCOMPARE(edgeWidthOf(thumb), 2.0);
    QVERIFY(sameColor(colorOf(fill), played));
    SteppedAnimationDriver animations;
    // The fill dims and the thumb's inside changes over one fade, the
    // short duration, the thumb's edge staying in the played colour.
    const auto fadeTogether = [&](const QColor &fillTo, const QColor &thumbTo) {
        bool between = false;
        QString edge;
        int frames = 0;
        bool fillDone = false;
        bool thumbDone = false;
        int fillFrames = 0;
        int thumbFrames = 0;
        const bool ended = stepUntil(animations, [&] {
            if (edge.isEmpty() && !sameColor(edgeOf(thumb), played)) {
                edge = QStringLiteral("edge %1 at frame %2").arg(edgeOf(thumb).name()).arg(frames);
            }
            ++frames;
            between = between || (!sameColor(colorOf(fill), played) && !sameColor(colorOf(fill), unfilled));
            fillDone = fillDone || sameColor(colorOf(fill), fillTo);
            thumbDone = thumbDone || sameColor(colorOf(thumb), thumbTo);
            fillFrames += fillDone ? 0 : 1;
            thumbFrames += thumbDone ? 0 : 1;
            return fillDone && thumbDone;
        });
        QVERIFY2(edge.isEmpty(), qPrintable(edge));
        QVERIFY(ended);
        QVERIFY2(between, "no fade");
        QVERIFY2(std::abs(fillFrames - thumbFrames) <= 1,
                 qPrintable(QStringLiteral("the fill took %1 frames, the thumb %2").arg(fillFrames).arg(thumbFrames)));
    };

    // Away from the slider, so the thumb is at rest.
    QTest::mouseClick(harness.window, Qt::LeftButton, Qt::NoModifier, sceneCentre(mute));
    QTRY_VERIFY(harness.root->property("muted").toBool());
    QCOMPARE(harness.bridge->property("volume").toDouble(), 0.0);
    QVERIFY(muteGlyph->property("source").toString().endsWith(QStringLiteral("/volume-muted.svg")));
    // The thumb and the fill stay; the fill dims, the thumb empties.
    QCOMPARE(volume->property("value").toDouble(), 80.0);
    QCOMPARE(thumb->x(), thumbX);
    QCOMPARE(fill->width(), fillWidth);
    fadeTogether(unfilled, chrome);
    QVERIFY(sameColor(edgeOf(thumb), played));
    QCOMPARE(edgeWidthOf(thumb), 2.0);
    // The edge reads on the chrome, as a handle: 3:1 at least.
    QVERIFY2(contrastRatio(played, chrome) >= 3.0,
             qPrintable(QStringLiteral("%1 on %2").arg(played.name(), chrome.name())));
    QCOMPARE(tip->property("text").toString(), QStringLiteral("Volume 80%, muted"));
    QCOMPARE(accessibleText(volume, QAccessible::Description), QStringLiteral("80%"));

    // A hover shows the thumb in its active colour while muted too, solid,
    // and the fill stays dim.
    QTest::mouseMove(harness.window, sceneCentre(thumb));
    const QColor active = transport->property("volumeThumbActiveColor").value<QColor>();
    QVERIFY(stepUntil(animations, [&] {
        return sameColor(colorOf(thumb), active) && sameColor(edgeOf(thumb), active);
    }));
    QVERIFY(sameColor(colorOf(fill), unfilled));
    QTest::mouseMove(harness.window, sceneCentre(mute));
    QVERIFY(stepUntil(animations, [&] {
        return sameColor(colorOf(thumb), chrome) && sameColor(edgeOf(thumb), played);
    }));

    QTest::mouseClick(harness.window, Qt::LeftButton, Qt::NoModifier, sceneCentre(mute));
    QTRY_VERIFY(!harness.root->property("muted").toBool());
    QCOMPARE(harness.bridge->property("volume").toDouble(), 0.8);
    QCOMPARE(thumb->x(), thumbX);
    fadeTogether(played, played);
    QCOMPARE(tip->property("text").toString(), QStringLiteral("Volume 80%"));
}

// The volume's tooltip shows the value it is dragged to, even when the drag
// starts before the hover's delay has shown it ("Volume 100%" with the thumb
// at 40%: the shared tooltip kept the text it had when the delay began).
void TransportStatusTest::volumeToolTipFollowsTheDrag() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *volume = harness.item(QStringLiteral("volumeSlider"));
    QQuickItem *thumb = harness.item(QStringLiteral("volumeThumb"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("volumeToolTip"));
    QVERIFY(volume && thumb && tip);
    Kirigami::Platform::Units *units = unitsOf(volume);
    QVERIFY(units != nullptr);
    // A delay long enough that the drag starts and ends within it.
    units->setToolTipDelay(400);
    harness.bridge->setProperty("volume", 1.0);
    QTRY_COMPARE(volume->property("value").toDouble(), 100.0);

    // Onto the thumb, which starts the hover's delay; then a drag to 40%.
    const QRectF rect = sceneRect(volume);
    const QPoint start = sceneCentre(thumb);
    QTest::mouseMove(harness.window, start);
    QTRY_VERIFY(volume->property("hovered").toBool());
    QTest::mousePress(harness.window, Qt::LeftButton, Qt::NoModifier, start);
    const qreal travel = rect.width() - thumb->width();
    const QPoint end(static_cast<int>(std::round(rect.left() + thumb->width() / 2 + 0.4 * travel)),
                     start.y());
    for (int step = 1; step <= 8; ++step) {
        QTest::mouseMove(harness.window, start + (end - start) * step / 8);
    }
    QTRY_VERIFY(std::abs(volume->property("value").toDouble() - 40.0) < 2.0);
    QTRY_VERIFY(tip->property("opened").toBool());
    const QString expected = QStringLiteral("Volume %1%").arg(std::lround(volume->property("value").toDouble()));
    QCOMPARE(tip->property("text").toString(), expected);
    // As drawn: the tooltip's label.
    auto *label = tip->property("contentItem").value<QQuickItem *>();
    QVERIFY(label != nullptr);
    const QList<QObject *> texts = label->findChildren<QObject *>();
    bool drawn = label->property("text").toString() == expected;
    for (QObject *text : texts) {
        drawn = drawn || text->property("text").toString() == expected;
    }
    QVERIFY2(drawn, qPrintable(expected));
    QTest::mouseRelease(harness.window, Qt::LeftButton, Qt::NoModifier, end);
}

// A press on the volume shows its tooltip at once, also while a hover's
// delay is still waiting (it waited the delay out, so a quick drag showed
// no volume).
void TransportStatusTest::volumeToolTipShowsAtOnceOnAPress() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *volume = harness.item(QStringLiteral("volumeSlider"));
    QQuickItem *thumb = harness.item(QStringLiteral("volumeThumb"));
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("volumeToolTip"));
    QVERIFY(volume && thumb && tip);
    Kirigami::Platform::Units *units = unitsOf(volume);
    QVERIFY(units != nullptr);
    // A delay that the press comes well within.
    units->setToolTipDelay(5000);
    const QPoint at = sceneCentre(thumb);
    QTest::mouseMove(harness.window, at);
    QTRY_VERIFY(volume->property("hovered").toBool());
    QTest::qWait(30);
    QVERIFY(!tip->property("opened").toBool());
    QTest::mousePress(harness.window, Qt::LeftButton, Qt::NoModifier, at);
    QVERIFY(volume->property("pressed").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(tip->property("opened").toBool(), 2000);
    QCOMPARE(tip->property("text").toString(),
             QStringLiteral("Volume %1%").arg(std::lround(volume->property("value").toDouble())));
    QTest::mouseRelease(harness.window, Qt::LeftButton, Qt::NoModifier, at);
    // Let go and still over the slider, it stays, as a hover's.
    QVERIFY(tip->property("visible").toBool());
    // Off the slider, it goes.
    QTest::mouseMove(harness.window, QPoint(at.x(), at.y() + 80));
    QTRY_VERIFY(!tip->property("visible").toBool());
}

// The playback state's slot keeps the room of its widest state, at every
// font, so the groups after it stand still between no track, Stopped,
// Playing and Paused (each word's own width moved them by a few pixels, and
// "Nothing playing" by a word's width as a track loaded).
void TransportStatusTest::statusBarPlaybackStateKeepsItsRoom_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("width");
    QTest::newRow("10 pt, 1600 px") << 10.0 << 1600;
    QTest::newRow("10 pt, 1000 px") << 10.0 << 1000;
    QTest::newRow("24 pt, 1600 px") << 24.0 << 1600;
    QTest::newRow("24 pt, 1000 px") << 24.0 << 1000;
}

void TransportStatusTest::statusBarPlaybackStateKeepsItsRoom() {
    QFETCH(qreal, pointSize);
    QFETCH(int, width);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(kBreezeDark, width), qPrintable(harness.error));
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QQuickItem *state = harness.item(QStringLiteral("statusBarPlaybackState"));
    QQuickItem *label = harness.item(QStringLiteral("statusBarPlaybackStateLabel"));
    QQuickItem *modes = harness.item(QStringLiteral("statusBarRepeatShuffle"));
    QVERIFY(status && state && label && modes);
    QObject *bridge = harness.bridge;
    bridge->setProperty("repeatMode", 2);
    bridge->setProperty("shuffleEnabled", true);
    qreal scale = 1;
    const auto laidOut = [&]() { grabbed(harness.window, &scale); };
    // Stopped with a track: no format, so the modes follow the state.
    bridge->setProperty("queueLength", 1);
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/track.flac"));
    bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    laidOut();
    QTRY_VERIFY(modes->isVisible());
    const qreal statusHeight = status->height();
    const qreal stateRight = sceneRect(state).right();
    const qreal modesLeft = sceneRect(modes).left();
    // The widest of the words is within the slot.
    const QFontMetricsF metrics(label->property("font").value<QFont>());
    for (const QString &word : {QStringLiteral("Playing"), QStringLiteral("Paused"), QStringLiteral("Stopped")}) {
        QVERIFY2(sceneRect(label).left() + metrics.horizontalAdvance(word) <= stateRight + 0.5, qPrintable(word));
    }
    // No track: the slot empty, the modes where they were.
    bridge->setProperty("queueLength", 0);
    bridge->setProperty("currentTrackPath", QString());
    laidOut();
    QTRY_VERIFY(!label->isVisible());
    QCOMPARE(sceneRect(state).right(), stateRight);
    QCOMPARE(sceneRect(modes).left(), modesLeft);
    QCOMPARE(status->height(), statusHeight);
    // Playing and Paused: the format after the state, at one place.
    bridge->setProperty("queueLength", 1);
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/track.flac"));
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    laidOut();
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QTRY_VERIFY(format != nullptr && format->isVisible());
    const qreal formatLeft = sceneRect(format).left();
    QCOMPARE(sceneRect(state).right(), stateRight);
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    laidOut();
    QCOMPARE(label->property("text").toString(), QStringLiteral("Paused"));
    QCOMPARE(sceneRect(state).right(), stateRight);
    QCOMPARE(sceneRect(format).left(), formatLeft);
    QCOMPARE(status->height(), statusHeight);
}

void TransportStatusTest::statusBarShowsRepeatAndShuffleInWords() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *group = harness.item(QStringLiteral("statusBarRepeatShuffle"));
    QQuickItem *repeat = harness.item(QStringLiteral("statusBarRepeatLabel"));
    QQuickItem *shuffle = harness.item(QStringLiteral("statusBarShuffle"));
    QQuickItem *shuffleGlyph = harness.item(QStringLiteral("statusBarShuffleGlyph"));
    QQuickItem *shuffleLabel = harness.item(QStringLiteral("statusBarShuffleLabel"));
    QQuickItem *repeatGlyph = nullptr;
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QQuickItem *state = harness.item(QStringLiteral("statusBarPlaybackState"));
    QVERIFY(group && repeat && shuffle && shuffleGlyph && shuffleLabel && state && format);
    // Off: nothing.
    QVERIFY(!group->isVisible());
    harness.bridge->setProperty("repeatMode", 1);
    QTRY_VERIFY(repeat->isVisible());
    QCOMPARE(repeat->property("text").toString(), QStringLiteral("Repeat One Track"));
    QVERIFY(!shuffle->isVisible());
    // 16 px after the format, or after the playback state without one.
    QTRY_COMPARE(sceneRect(group).left(), sceneRect(format).right() + 16.0);
    harness.bridge->setProperty("playbackState", QStringLiteral("Stopped"));
    QTRY_COMPARE(sceneRect(group).left(), sceneRect(state).right() + 16.0);
    harness.bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QTRY_COMPARE(sceneRect(group).left(), sceneRect(format).right() + 16.0);
    harness.bridge->setProperty("repeatMode", 2);
    QCOMPARE(repeat->property("text").toString(), QStringLiteral("Repeat Whole Queue"));
    // Shuffle as repeat is (it was a glyph alone, named only in its
    // tooltip): its glyph and the words of its menu item, "Shuffle", in the
    // secondary colour, 16 px after repeat.
    harness.bridge->setProperty("shuffleEnabled", true);
    QTRY_VERIFY(shuffle->isVisible() && shuffleLabel->isVisible() && shuffleGlyph->isVisible());
    QCOMPARE(shuffleLabel->property("text").toString(), QStringLiteral("Shuffle"));
    QCOMPARE(accessibleText(shuffleLabel, QAccessible::Name), QStringLiteral("Shuffle"));
    QCOMPARE(shuffleGlyph->property("source").toString(), QStringLiteral("media-playlist-shuffle"));
    QVERIFY(sameColor(shuffleLabel->property("color").value<QColor>(),
                      repeat->property("color").value<QColor>()));
    QVERIFY(sameColor(shuffleLabel->property("color").value<QColor>(), harness.token("textSecondary")));
    QTRY_COMPARE(sceneRect(shuffle).left(), sceneRect(repeat).right() + 16.0);
    // The glyph and its words as repeat's: the same size, 6 px apart.
    for (QQuickItem *child : repeat->parentItem()->childItems()) {
        if (child != repeat && child->property("source").isValid()) {
            repeatGlyph = child;
        }
    }
    QVERIFY(repeatGlyph != nullptr);
    QCOMPARE(shuffleGlyph->size(), repeatGlyph->size());
    QCOMPARE(sceneRect(shuffleLabel).left() - sceneRect(shuffleGlyph).right(),
             sceneRect(repeat).left() - sceneRect(repeatGlyph).right());
    QCOMPARE(sceneRect(shuffleLabel).left() - sceneRect(shuffleGlyph).right(), 6.0);
    harness.bridge->setProperty("repeatMode", 0);
    QTRY_VERIFY(!repeat->isVisible());
    QVERIFY(group->isVisible() && shuffle->isVisible());
    QTRY_COMPARE(sceneRect(group).left(), sceneRect(format).right() + 16.0);
    QTRY_COMPARE(sceneRect(shuffle).left(), sceneRect(group).left());
}

// The gain ReplayGain applies to the track, after its format in the
// format's style, and how it was chosen in the format's tooltip; only there
// when the status bar is not to show it, and nowhere while ReplayGain is off.
void TransportStatusTest::statusBarShowsTheReplayGainAfterTheFormatAndInItsTooltip() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QVERIFY(format != nullptr);
    QObject *tip = statusToolTip(format);
    QVERIFY(tip != nullptr);
    const QString trackFormat = QStringLiteral("FLAC · 16-bit / 44.1 kHz · Stereo · 557 kbps");
    QObject *bridge = harness.bridge;
    // Off: nothing in the bar, and no tooltip.
    QCOMPARE(format->property("text").toString(), trackFormat);
    QCOMPARE(tip->property("message").toString(), QString());
    showToolTipsAtOnce(format);
    QTest::mouseMove(harness.window, sceneCentre(format));
    QTest::qWait(50);
    QVERIFY(!tip->property("visible").toBool());

    struct Case {
        int mode;
        int source;
        double gain;
        double preamp;
        double applied;
        bool limited;
        const char *status;
        const char *toolTip;
    };
    // A file without the gain tag the mode takes says so, as one without
    // the album gain does: its gain's line names only the setting, as a
    // gain, "Fallback gain" (it said "Files without gain tags" over "The
    // file has no gain tags", and the file may have an album gain where
    // the track gain was chosen).
    const QList<Case> cases{
        {1, 1, -6.4, 0.0, -6.4, false, "ReplayGain −6.4 dB", "Track gain: −6.4 dB"},
        {2, 2, -6.44, 0.04, -6.4, false, "ReplayGain −6.4 dB", "Album gain: −6.4 dB"},
        {2, 3, -6.4, 1.5, -4.9, false, "ReplayGain −4.9 dB",
         "Applied gain: −4.9 dB\nTrack gain: −6.4 dB\nThe file has no album gain\nPreamp: +1.5 dB"},
        {2, 4, 0.0, 0.0, 0.0, false, "ReplayGain 0.0 dB", "Fallback gain: 0.0 dB\nThe file has no gain tags"},
        {1, 4, 0.0, 0.0, 0.0, false, "ReplayGain 0.0 dB", "Fallback gain: 0.0 dB\nThe file has no track gain"},
        {2, 4, -12.5, -12.5, -25.0, false, "ReplayGain −25.0 dB",
         "Applied gain: −25.0 dB\nFallback gain: −12.5 dB\nThe file has no gain tags\nPreamp: −12.5 dB"},
        {1, 1, 5.0, 0.0, 0.3, true, "ReplayGain +0.3 dB",
         "Applied gain: +0.3 dB\nTrack gain: +5.0 dB\nLowered so the peak doesn’t clip"},
        {1, 1, 6.0, 3.0, 6.02, true, "ReplayGain +6.0 dB",
         "Applied gain: +6.0 dB\nTrack gain: +6.0 dB\nPreamp: +3.0 dB\nLowered so the peak doesn’t clip"},
    };
    // Each of its facts on a line of its own in the style's tooltip width,
    // which broke "…shuffle picked the / track" and the preamp onto lines
    // of their own.
    const auto checkLinesFit = [&] {
        QQuickItem *content = tip->property("contentItem").value<QQuickItem *>();
        QQuickItem *label = content != nullptr ? content->findChild<QQuickItem *>() : nullptr;
        if (label == nullptr || !label->property("lineCount").isValid()) {
            return false;
        }
        const QString message = tip->property("message").toString();
        if (label->property("text").toString() != message) {
            qWarning().noquote() << "the tooltip's label shows" << label->property("text").toString();
            return false;
        }
        const int lines = int(message.count(QLatin1Char('\n'))) + 1;
        if (label->property("lineCount").toInt() != lines) {
            qWarning().noquote() << message << "takes" << label->property("lineCount").toInt() << "lines";
            return false;
        }
        return true;
    };
    for (const Case &c : cases) {
        QVERIFY(bridge->setProperty("replayGainMode", c.mode));
        QVERIFY(bridge->setProperty("replayGainSource", c.source));
        QVERIFY(bridge->setProperty("replayGainSourceDb", c.gain));
        QVERIFY(bridge->setProperty("replayGainAppliedPreampDb", c.preamp));
        QVERIFY(bridge->setProperty("replayGainAppliedDb", c.applied));
        QVERIFY(bridge->setProperty("replayGainPeakLimited", c.limited));
        const QString status = QString::fromUtf8(c.status);
        QTRY_COMPARE(format->property("text").toString(), trackFormat + QStringLiteral(" · ") + status);
        // The bar's number again only as what the track plays at, set apart
        // from the tag's where the preamp or the peak changed it (the
        // tooltip said "ReplayGain −6.4 dB" again over "Track gain −6.4 dB").
        QCOMPARE(tip->property("message").toString(), QString::fromUtf8(c.toolTip));
        QVERIFY(checkLinesFit());
    }
    QTest::mouseMove(harness.window, sceneCentre(format) + QPoint(1, 0));
    QTRY_VERIFY(tip->property("visible").toBool());
    // Over the gain it explains, where the bar shows it (over the whole
    // format it stood left of the gain, over the sample rate), and over
    // the format where it doesn't.
    const auto tipCentre = [&] {
        return format->mapToScene(QPointF(tip->property("x").toReal() + tip->property("width").toReal() / 2, 0)).x();
    };
    // The delegates are the format row's items, not its children.
    const std::function<QQuickItem *(QQuickItem *, const QString &)> shownLabelUnder =
        [&](QQuickItem *item, const QString &text) -> QQuickItem * {
        for (QQuickItem *child : item->childItems()) {
            if (child->isVisible() && child->property("text").toString() == text) {
                return child;
            }
            if (QQuickItem *found = shownLabelUnder(child, text)) {
                return found;
            }
        }
        return nullptr;
    };
    const auto shownLabel = [&](const QString &text) { return shownLabelUnder(format, text); };
    QQuickItem *gainLabel = shownLabel(QStringLiteral("ReplayGain +6.0 dB"));
    QVERIFY(gainLabel != nullptr);
    QVERIFY2(std::abs(tipCentre() - sceneCentre(gainLabel).x()) <= 2,
             qPrintable(QStringLiteral("%1 for %2").arg(tipCentre()).arg(sceneCentre(gainLabel).x())));
    // Also where the bitrate has fewer digits than the room it keeps for
    // the track.
    for (const int kbps : {1411, 557}) {
        QVERIFY(bridge->setProperty("currentTrackCurrentBitrateKbps", kbps));
        QTRY_VERIFY((gainLabel = shownLabel(QStringLiteral("ReplayGain +6.0 dB"))) != nullptr);
        QTRY_VERIFY2(std::abs(tipCentre() - sceneCentre(gainLabel).x()) <= 2,
                     qPrintable(QStringLiteral("%1 for %2 at %3 kbps")
                                    .arg(tipCentre()).arg(sceneCentre(gainLabel).x()).arg(kbps)));
    }

    // Auto names the gain it chose under the gain's line, and why, also
    // where the album gain it chose falls back to the track gain, in plain
    // words, the two alike (it said "album gain, its default", then "Auto
    // chose album gain" with no reason, then "Auto chose album gain, no
    // shuffle pick" against "…track gain for a shuffled track"), each in a
    // line of the tooltip.
    struct AutoCase {
        int source;
        int choice;
        const char *toolTip;
    };
    const QList<AutoCase> autoCases{
        {1, 1, "Track gain: −6.4 dB\nAuto: track gain, as shuffle picked it"},
        {2, 2, "Album gain: −6.4 dB\nAuto: album gain, as shuffle didn’t pick it"},
        {3, 2, "Track gain: −6.4 dB\nAuto: album gain, as shuffle didn’t pick it\n"
               "The file has no album gain"},
        {4, 2, "Fallback gain: −6.4 dB\nAuto: album gain, as shuffle didn’t pick it\n"
               "The file has no gain tags"},
        {4, 1, "Fallback gain: −6.4 dB\nAuto: track gain, as shuffle picked it\n"
               "The file has no track gain"},
    };
    QVERIFY(bridge->setProperty("replayGainMode", 3));
    QVERIFY(bridge->setProperty("replayGainSourceDb", -6.4));
    QVERIFY(bridge->setProperty("replayGainAppliedPreampDb", 0.0));
    QVERIFY(bridge->setProperty("replayGainAppliedDb", -6.4));
    QVERIFY(bridge->setProperty("replayGainPeakLimited", false));
    for (const AutoCase &c : autoCases) {
        QVERIFY(bridge->setProperty("replayGainSource", c.source));
        QVERIFY(bridge->setProperty("replayGainAuto", c.choice));
        QTRY_COMPARE(tip->property("message").toString(), QString::fromUtf8(c.toolTip));
        // The status text is the same as in the other modes.
        QCOMPARE(format->property("text").toString(), trackFormat + QStringLiteral(" · ReplayGain −6.4 dB"));
        QVERIFY(checkLinesFit());
    }
    // Then the peak's limit, under the gain it applies.
    QVERIFY(bridge->setProperty("replayGainPeakLimited", true));
    QTRY_COMPARE(tip->property("message").toString(),
        QStringLiteral("Applied gain: −6.4 dB\nFallback gain: −6.4 dB\n"
                       "Auto: track gain, as shuffle picked it\nThe file has no track gain\n"
                       "Lowered so the peak doesn’t clip"));
    QVERIFY(checkLinesFit());
    QVERIFY(bridge->setProperty("replayGainAuto", 0));
    QVERIFY(bridge->setProperty("replayGainSource", 1));
    QVERIFY(bridge->setProperty("replayGainSourceDb", 6.0));
    QVERIFY(bridge->setProperty("replayGainAppliedPreampDb", 3.0));
    QVERIFY(bridge->setProperty("replayGainAppliedDb", 6.02));
    QTRY_COMPARE(tip->property("message").toString(),
        QStringLiteral("Applied gain: +6.0 dB\nTrack gain: +6.0 dB\nPreamp: +3.0 dB\nLowered so the peak doesn’t clip"));

    // Only in the tooltip: the bar shows the format alone, and the tooltip
    // the tag's gain once, where the track plays at it (it said
    // "Applied gain: +6.0 dB" over "Track gain: +6.0 dB").
    QVERIFY(bridge->setProperty("replayGainAppliedPreampDb", 0.0));
    QVERIFY(bridge->setProperty("replayGainAppliedDb", 6.0));
    QVERIFY(bridge->setProperty("replayGainPeakLimited", false));
    QTRY_COMPARE(tip->property("message").toString(), QStringLiteral("Track gain: +6.0 dB"));
    QVERIFY(bridge->setProperty("showReplayGainInStatusBar", false));
    QTRY_COMPARE(format->property("text").toString(), trackFormat);
    QTRY_COMPARE(tip->property("message").toString(), QStringLiteral("Track gain: +6.0 dB"));
    QTRY_VERIFY(tip->property("visible").toBool());
    QTRY_VERIFY2(std::abs(tipCentre() - sceneRect(format).center().x()) <= 1,
                 qPrintable(QStringLiteral("%1 for %2").arg(tipCentre()).arg(sceneRect(format).center().x())));

    // Where the bar has no room for it, the same.
    QVERIFY(bridge->setProperty("showReplayGainInStatusBar", true));
    QTRY_COMPARE(tip->property("message").toString(), QStringLiteral("Track gain: +6.0 dB"));
    const int wide = harness.window->width();
    for (int width = wide; width >= 400 && format->property("text").toString() != trackFormat; width -= 8) {
        harness.window->setWidth(width);
        QCoreApplication::processEvents();
    }
    QTRY_COMPARE(format->property("text").toString(), trackFormat);
    QTRY_COMPARE(tip->property("message").toString(), QStringLiteral("Track gain: +6.0 dB"));
    // The applied gain where the preamp makes it other than the tag's.
    QVERIFY(bridge->setProperty("replayGainAppliedPreampDb", 1.0));
    QVERIFY(bridge->setProperty("replayGainAppliedDb", 7.0));
    QTRY_COMPARE(tip->property("message").toString(),
                 QStringLiteral("Applied gain: +7.0 dB\nTrack gain: +6.0 dB\nPreamp: +1.0 dB"));
    QVERIFY(bridge->setProperty("replayGainAppliedPreampDb", 0.0));
    QVERIFY(bridge->setProperty("replayGainAppliedDb", 6.0));
    harness.window->setWidth(wide);
    QTRY_COMPARE(format->property("text").toString(), trackFormat + QStringLiteral(" · ReplayGain +6.0 dB"));

    // Stopped, or off again: nothing anywhere.
    QVERIFY(bridge->setProperty("playbackState", QStringLiteral("Stopped")));
    QTRY_COMPARE(format->property("text").toString(), QString());
    QCOMPARE(tip->property("message").toString(), QString());
    QVERIFY(bridge->setProperty("playbackState", QStringLiteral("Playing")));
    QVERIFY(bridge->setProperty("replayGainSource", 0));
    QTRY_COMPARE(format->property("text").toString(), trackFormat);
    QCOMPARE(tip->property("message").toString(), QString());
    QTRY_VERIFY(!tip->property("visible").toBool());
}

// The format group takes keyboard focus while a track plays, in the
// status bar's 2 px focus ring 6 px outside it, and shows the ReplayGain's
// tooltip then as under the pointer, and it gives the format and the gain
// with the tooltip's words to accessibility, whether the bar shows the
// gain, shows it only in the tooltip or has no room for it (only the
// pointer could open the tooltip, so from the keyboard the gain shown only
// there could not be read at all). Stopped, it leaves the focus chain.
void TransportStatusTest::statusBarFormatGivesItsReplayGainToTheKeyboard() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QQuickItem *row = harness.item(QStringLiteral("statusBarFormatRow"));
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QVERIFY(format && row && status);
    QObject *tip = statusToolTip(format);
    QVERIFY(tip != nullptr);
    showToolTipsAtOnce(format);
    // The pointer away from the bar: the tooltip is the keyboard's.
    QTest::mouseMove(harness.window, QPoint(harness.window->width() / 2, 10));
    const QString trackFormat = QStringLiteral("FLAC · 16-bit / 44.1 kHz · Stereo · 557 kbps");
    const QString withGain = trackFormat + QStringLiteral(" · ReplayGain −6.4 dB");
    const QString explanation = QStringLiteral("Track gain: −6.4 dB");
    QObject *bridge = harness.bridge;
    QVERIFY(bridge->setProperty("replayGainMode", 1));
    QVERIFY(bridge->setProperty("replayGainSource", 1));
    QVERIFY(bridge->setProperty("replayGainSourceDb", -6.4));
    QVERIFY(bridge->setProperty("replayGainAppliedDb", -6.4));
    QTRY_COMPARE(format->property("text").toString(), withGain);
    QVERIFY(!tip->property("visible").toBool());
    // The explanation, under the whole format where the bar leaves parts out.
    const auto toolTip = [tip, format, &explanation, &trackFormat] {
        const QString wanted = format->property("text").toString().startsWith(trackFormat)
            ? explanation
            : trackFormat + QLatin1Char('\n') + explanation;
        return tip->property("visible").toBool() && tip->property("message").toString() == wanted;
    };

    // Tab reaches it, and its ring is around the format, inside the bar.
    QVERIFY(format->isVisible());
    QVERIFY(format->activeFocusOnTab());
    QQuickItem *background = harness.item(QStringLiteral("statusBarFormatBackground"));
    QVERIFY(background != nullptr);
    QCOMPARE(evaluateOn(background, QStringLiteral("border.width")).toInt(), 0);
    QQuickItem *before = format->nextItemInFocusChain(false);
    QVERIFY(before != nullptr && before != format);
    before->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(before->hasActiveFocus());
    QTest::keyClick(harness.window, Qt::Key_Tab);
    QTRY_VERIFY(format->hasActiveFocus());
    QTRY_VERIFY(format->property("visualFocus").toBool());
    QTRY_VERIFY(toolTip());
    QCOMPARE(evaluateOn(background, QStringLiteral("border.width")).toInt(), 2);
    QVERIFY(sameColor(evaluateOn(background, QStringLiteral("border.color")).value<QColor>(),
                      harness.token("focusRing")));
    const QRectF ring = sceneRect(background);
    const QRectF words = sceneRect(row);
    const QRectF bar = sceneRect(status).adjusted(0, 1, 0, 0);
    QCOMPARE(words.left() - ring.left(), 6.0);
    QVERIFY2(ring.right() - words.right() >= 6.0, qPrintable(describeRect(ring) + QLatin1Char(' ') + describeRect(words)));
    QVERIFY2(words.top() - ring.top() >= 2.0 && ring.bottom() - words.bottom() >= 2.0,
             qPrintable(describeRect(ring) + QLatin1Char(' ') + describeRect(words)));
    QVERIFY2(within(ring, bar), qPrintable(describeRect(ring) + QLatin1Char(' ') + describeRect(bar)));
    QCOMPARE(ring.height(), bar.height() - 2);
    QCOMPARE(accessibleText(format, QAccessible::Name), withGain);
    QCOMPARE(accessibleText(format, QAccessible::Description), explanation);
    // Only the group speaks for the parts.
    for (QQuickItem *item : row->findChildren<QQuickItem *>()) {
        if (item->property("text").isValid() && item->isVisible()) {
            QVERIFY2(evaluateOn(item, QStringLiteral("Accessible.ignored")).toBool(),
                     qPrintable(item->property("text").toString()));
        }
    }

    // Only in the tooltip: the bar shows the format alone, and the
    // keyboard still reads the gain, in the tooltip and to accessibility.
    QVERIFY(bridge->setProperty("showReplayGainInStatusBar", false));
    QTRY_COMPARE(format->property("text").toString(), trackFormat);
    QVERIFY(format->hasActiveFocus());
    QTRY_VERIFY(toolTip());
    QCOMPARE(accessibleText(format, QAccessible::Name), withGain);
    QCOMPARE(accessibleText(format, QAccessible::Description), explanation);

    // With no room for the gain, nor for most of the format, nor for any
    // of it, the same, under the whole format.
    QVERIFY(bridge->setProperty("showReplayGainInStatusBar", true));
    QTRY_COMPARE(format->property("text").toString(), withGain);
    const auto shrinkUntil = [&](const QString &shown) {
        for (int width = harness.window->width();
             width >= 96 && format->property("text").toString() != shown; width -= 8) {
            harness.window->setWidth(width);
            if (!QTest::qWaitFor([&] { return status->width() == qreal(width); })) {
                return false;
            }
            QCoreApplication::processEvents();
        }
        return format->property("text").toString() == shown;
    };
    for (const QString &shown : {QStringLiteral("FLAC"), QString()}) {
        QVERIFY2(shrinkUntil(shown), qPrintable(format->property("text").toString()));
        QVERIFY(format->isVisible());
        QVERIFY(format->hasActiveFocus());
        QTRY_VERIFY(toolTip());
        QCOMPARE(accessibleText(format, QAccessible::Name), withGain);
        QCOMPARE(accessibleText(format, QAccessible::Description), explanation);
    }

    // Tab on closes it, and Backtab back opens it again.
    QTest::keyClick(harness.window, Qt::Key_Tab);
    QTRY_VERIFY(!format->hasActiveFocus());
    QTRY_VERIFY(!tip->property("visible").toBool());
    QTest::keyClick(harness.window, Qt::Key_Backtab);
    QTRY_VERIFY(format->hasActiveFocus());
    QTRY_VERIFY(toolTip());

    // With the engine down the group hides, and so does the tooltip,
    // though the bridge keeps the gain and the group its focus.
    QVERIFY(bridge->setProperty("connected", false));
    QTRY_VERIFY(!format->isVisible());
    QTRY_VERIFY(!tip->property("visible").toBool());
    QVERIFY(bridge->setProperty("connected", true));
    QTRY_VERIFY(format->isVisible());
    QTRY_VERIFY(toolTip());

    // Without ReplayGain the format alone, in the tooltip while the bar has
    // no room for it.
    QVERIFY(bridge->setProperty("replayGainSource", 0));
    QTRY_COMPARE(tip->property("message").toString(), trackFormat);
    QVERIFY(tip->property("visible").toBool());
    QCOMPARE(accessibleText(format, QAccessible::Name), trackFormat);
    QCOMPARE(accessibleText(format, QAccessible::Description), QString());

    // Stopped, there is nothing to read: it leaves the focus chain, which
    // goes past it from the stop before it.
    QVERIFY(bridge->setProperty("playbackState", QStringLiteral("Stopped")));
    QTRY_VERIFY(!format->isVisible());
    QTRY_VERIFY(!tip->property("visible").toBool());
    QVERIFY(before->nextItemInFocusChain(true) != format);
}

// The format alone and whole is plain text, which Tab passes by: it was a
// stop that drew a ring and showed nothing more. It is one where keyboard
// focus shows what the bar doesn't, the ReplayGain's tooltip (#923) or the
// parts left out for width, which it gives to accessibility.
void TransportStatusTest::statusBarFormatIsATabStopOnlyWhereFocusShowsMore() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QVERIFY(format && status);
    QObject *tip = statusToolTip(format);
    QVERIFY(tip != nullptr);
    showToolTipsAtOnce(format);
    QTest::mouseMove(harness.window, QPoint(harness.window->width() / 2, 10));
    QObject *bridge = harness.bridge;
    const QString trackFormat = QStringLiteral("FLAC · 16-bit / 44.1 kHz · Stereo · 557 kbps");
    QTRY_COMPARE(format->property("text").toString(), trackFormat);
    QVERIFY(format->isVisible());
    // The stop before it in the chain, and Tab from there.
    QQuickItem *before = format->nextItemInFocusChain(false);
    QVERIFY(before != nullptr && before != format);
    const auto tabFromBefore = [&]() {
        before->forceActiveFocus(Qt::TabFocusReason);
        if (!QTest::qWaitFor([&] { return before->hasActiveFocus(); })) {
            return false;
        }
        QTest::keyClick(harness.window, Qt::Key_Tab);
        QTest::qWait(20);
        return format->hasActiveFocus();
    };

    // The whole format, without ReplayGain: no stop.
    QVERIFY(!format->activeFocusOnTab());
    QVERIFY(!tabFromBefore());
    QCOMPARE(accessibleText(format, QAccessible::Name), trackFormat);

    // With ReplayGain's tooltip: a stop that shows it (#923).
    QVERIFY(bridge->setProperty("replayGainMode", 1));
    QVERIFY(bridge->setProperty("replayGainSource", 1));
    QVERIFY(bridge->setProperty("replayGainSourceDb", -6.4));
    QVERIFY(bridge->setProperty("replayGainAppliedDb", -6.4));
    QTRY_VERIFY(format->activeFocusOnTab());
    QVERIFY(tabFromBefore());
    QTRY_VERIFY(tip->property("visible").toBool());
    QCOMPARE(tip->property("message").toString(), QStringLiteral("Track gain: −6.4 dB"));
    // Without it, the stop stays while it has focus, and goes once Tab
    // moves on.
    QVERIFY(bridge->setProperty("replayGainSource", 0));
    QTRY_VERIFY(!tip->property("visible").toBool());
    QVERIFY(format->hasActiveFocus() && format->activeFocusOnTab());
    QTest::keyClick(harness.window, Qt::Key_Tab);
    QTRY_VERIFY(!format->hasActiveFocus());
    QTRY_VERIFY(!format->activeFocusOnTab());
    QVERIFY(!tabFromBefore());

    // Narrower, with parts left out: a stop, which shows them all in the
    // tooltip and gives them to accessibility; wide again, none.
    const int wide = harness.window->width();
    for (int width = wide; width >= 200 && format->property("text").toString() == trackFormat; width -= 8) {
        harness.window->setWidth(width);
        QVERIFY(QTest::qWaitFor([&] { return status->width() == qreal(width); }));
        QCoreApplication::processEvents();
    }
    QVERIFY(format->property("text").toString() != trackFormat);
    QTRY_VERIFY(format->activeFocusOnTab());
    QVERIFY(tabFromBefore());
    QTRY_VERIFY(tip->property("visible").toBool());
    QCOMPARE(tip->property("message").toString(), trackFormat);
    QCOMPARE(accessibleText(format, QAccessible::Name), trackFormat);
    QTest::keyClick(harness.window, Qt::Key_Tab);
    QTRY_VERIFY(!format->hasActiveFocus());
    QTRY_VERIFY(!tip->property("visible").toBool());
    harness.window->setWidth(wide);
    QTRY_COMPARE(format->property("text").toString(), trackFormat);
    QTRY_VERIFY(!format->activeFocusOnTab());
}

// The format group shows what fits whole, not what the window's width
// allows (at 1000 px it showed "FLAC" alone, with most of the bar empty).
// With the room, all of it; with less, it drops parts from the end, each
// only once it no longer fits, and never cuts one.
void TransportStatusTest::statusBarSelectsVideoAudioAndMoggLayout() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    auto *format = harness.item(QStringLiteral("statusBarFormat"));
    auto *menu = harness.root->findChild<QObject *>(QStringLiteral("statusAudioTrackMenu"));
    QVERIFY(format && menu);
    const QVariantMap main{{QStringLiteral("language"), QStringLiteral("English")},
                           {QStringLiteral("preferred"), false}};
    const QVariantMap other{{QStringLiteral("language"), QStringLiteral("Finnish")},
                            {QStringLiteral("title"), QStringLiteral("Commentary")},
                            {QStringLiteral("preferred"), true}};
    QVERIFY(harness.bridge->setProperty("audioTracks", QVariantList{other}));
    QTRY_VERIFY(format->property("text").toString().contains(QStringLiteral("Finnish")));
    QCOMPARE(menu->property("count").toInt(), 0);
    QVERIFY(harness.bridge->setProperty("audioTracks", QVariantList{main, other}));
    QTRY_COMPARE(menu->property("count").toInt(), 3);
    QTest::mouseClick(harness.window, Qt::RightButton, Qt::NoModifier, sceneCentre(format));
    QTRY_VERIFY(menu->property("visible").toBool());
    QVERIFY(evaluateOn(format, QStringLiteral("trackMenu.itemAt(2).checked")).toBool());
    evaluateOn(format, QStringLiteral("trackMenu.itemAt(1).triggered()"));
    QTRY_COMPARE(harness.bridge->property("audioTrack").toInt(), 1);
    QTRY_VERIFY(format->property("text").toString().contains(QStringLiteral("English")));
    QVERIFY(QMetaObject::invokeMethod(menu, "close"));
    QTRY_VERIFY(!menu->property("visible").toBool());
    format->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(format->hasActiveFocus());
    QTest::keyClick(harness.window, Qt::Key_F10, Qt::ShiftModifier);
    QTRY_VERIFY(menu->property("visible").toBool());
    QVERIFY(harness.bridge->setProperty("audioTracks", QVariantList{}));
    QTRY_VERIFY(!menu->property("visible").toBool());
    QVERIFY(!format->property("text").toString().contains(QStringLiteral("English")));

    QVERIFY(harness.bridge->setProperty("moggLayoutAvailable", true));
    QTRY_COMPARE(menu->property("count").toInt(), 3);
    QTest::mouseClick(harness.window, Qt::RightButton, Qt::NoModifier, sceneCentre(format));
    QTRY_VERIFY(menu->property("visible").toBool());
    QVERIFY(evaluateOn(format, QStringLiteral("trackMenu.itemAt(1).checked")).toBool());
    evaluateOn(format, QStringLiteral("trackMenu.itemAt(2).triggered()"));
    QTRY_VERIFY(harness.bridge->property("automaticMoggLayout").toBool());
    QVERIFY(evaluateOn(format, QStringLiteral("trackMenu.itemAt(2).checked")).toBool());
    QVERIFY(harness.bridge->setProperty("moggLayoutAvailable", false));
    QTRY_COMPARE(menu->property("count").toInt(), 0);
    QTRY_VERIFY(!menu->property("visible").toBool());
}

void TransportStatusTest::statusBarFormatShowsWhatFitsWhole() {
    Harness harness;
    QVERIFY2(harness.load(kBreezeDark, 1000), qPrintable(harness.error));
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QQuickItem *row = harness.item(QStringLiteral("statusBarFormatRow"));
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QQuickItem *stateLabel = harness.item(QStringLiteral("statusBarPlaybackStateLabel"));
    QVERIFY(format && row && status && stateLabel);
    const QStringList parts{QStringLiteral("FLAC"), QStringLiteral("16-bit / 44.1 kHz"), QStringLiteral("Stereo"),
                            QStringLiteral("557 kbps")};
    const QString separator = QStringLiteral(" · ");
    QTRY_COMPARE(format->property("text").toString(), parts.join(separator));
    QTRY_VERIFY(row->implicitWidth() > 0 && row->implicitWidth() <= format->width());

    // The width of each part as a label of the status bar draws it, and of
    // the separator between two: the headers' middle dot between two
    // spaces, as wide as that text and no wider (a dot with 6 px either side
    // of it stood wider than the headers').
    const QFontMetricsF metrics(stateLabel->property("font").value<QFont>());
    const qreal dot = metrics.horizontalAdvance(separator);
    QList<QQuickItem *> separators;
    const std::function<void(QQuickItem *)> collect = [&](QQuickItem *item) {
        if (item->objectName() == QStringLiteral("statusBarFormatSeparator") && item->isVisible()) {
            separators.push_back(item);
        }
        for (QQuickItem *child : item->childItems()) {
            collect(child);
        }
    };
    collect(row);
    QCOMPARE(separators.size(), parts.size() - 1);
    for (QQuickItem *item : std::as_const(separators)) {
        QCOMPARE(item->property("text").toString(), separator);
        QCOMPARE(item->property("leftPadding").toReal(), 0.0);
        QCOMPARE(item->property("rightPadding").toReal(), 0.0);
        QVERIFY2(std::abs(item->width() - dot) <= 1.0,
                 qPrintable(QStringLiteral("%1 px for %2").arg(item->width()).arg(dot)));
        QVERIFY(sameColor(item->property("color").value<QColor>(), harness.token("textTertiary")));
    }
    qreal partsWidth = 0;
    for (const QString &part : parts) {
        partsWidth += metrics.horizontalAdvance(part);
    }
    QVERIFY2(std::abs(row->implicitWidth() - (partsWidth + (parts.size() - 1) * dot)) <= parts.size(),
             qPrintable(QStringLiteral("%1 px for %2").arg(row->implicitWidth()).arg(partsWidth + 3 * dot)));
    qsizetype previous = parts.size();
    QSet<qsizetype> seen;
    for (int width = 1000; width >= 96; width -= 8) {
        harness.window->setWidth(width);
        QTRY_COMPARE(status->width(), qreal(width));
        QCoreApplication::processEvents();
        const QString text = format->property("text").toString();
        const qsizetype shown = text.isEmpty() ? 0 : text.split(separator).size();
        // Whole parts, from the first.
        QCOMPARE(text, parts.mid(0, shown).join(separator));
        QVERIFY2(shown <= previous, qPrintable(QStringLiteral("%1 at %2 px").arg(text).arg(width)));
        // Within the room, and dropping the next part only because it
        // wouldn't fit.
        QVERIFY2(row->implicitWidth() <= format->width() + 0.5,
                 qPrintable(QStringLiteral("%1 px in %2 at %3").arg(row->implicitWidth()).arg(format->width()).arg(width)));
        if (shown < parts.size()) {
            const qreal next = metrics.horizontalAdvance(parts[shown]) + (shown > 0 ? dot : 0);
            QVERIFY2(row->implicitWidth() + next > format->width() - 1.0,
                     qPrintable(QStringLiteral("\"%1\" dropped with %2 px free at %3")
                                    .arg(parts[shown])
                                    .arg(format->width() - row->implicitWidth())
                                    .arg(width)));
        }
        seen.insert(shown);
        previous = shown;
    }
    // On the way down, each count from all four to none.
    QCOMPARE(seen, (QSet<qsizetype>{0, 1, 2, 3, 4}));
    // And back: all of it once there is room again.
    harness.window->setWidth(1000);
    QTRY_COMPARE(format->property("text").toString(), parts.join(separator));
}

void TransportStatusTest::statusBarFormatKeepsItsPlace_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The format keeps one x as Repeat and Shuffle toggle, after the playback
// state, and the modes follow it at an x a changing bitrate moves only
// when it has more digits than it has had in the track, and never back
// while the track plays (the format jumped some 210 px with the modes).
// Where there is too little room, the format gives its parts up and the
// modes stay whole.
void TransportStatusTest::statusBarFormatKeepsItsPlace() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(kBreezeDark, 2400), qPrintable(harness.error));
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QQuickItem *row = harness.item(QStringLiteral("statusBarFormatRow"));
    QQuickItem *modes = harness.item(QStringLiteral("statusBarRepeatShuffle"));
    QQuickItem *state = harness.item(QStringLiteral("statusBarPlaybackState"));
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QVERIFY(format && row && modes && state && status);
    QObject *bridge = harness.bridge;
    qreal scale = 1;
    const auto laidOut = [&]() { grabbed(harness.window, &scale); };
    laidOut();
    // The groups' gap, which grows with the font.
    const qreal groupGap = std::round(16.0 * std::max(1.0, pointSize / 10.0));
    const qreal formatLeft = sceneRect(row).left();
    QCOMPARE(formatLeft, sceneRect(state).right() + groupGap);
    for (const auto &[repeat, shuffle] :
         {std::pair{1, false}, std::pair{2, true}, std::pair{0, true}, std::pair{1, true}, std::pair{0, false}}) {
        bridge->setProperty("repeatMode", repeat);
        bridge->setProperty("shuffleEnabled", shuffle);
        laidOut();
        QCOMPARE(sceneRect(row).left(), formatLeft);
        if (modes->isVisible()) {
            QVERIFY2(sceneRect(modes).left() >= sceneRect(row).right() + groupGap - 0.5,
                     qPrintable(describeRect(sceneRect(modes))));
        }
    }
    bridge->setProperty("repeatMode", 2);
    laidOut();
    const qreal modesLeft = sceneRect(modes).left();
    // It follows the format, and is not at the bar's other end.
    QVERIFY(modesLeft - sceneRect(row).right() < groupGap + 2 * pointSize * 2);
    for (const int kbps : {64, 320, 999}) {
        bridge->setProperty("currentTrackCurrentBitrateKbps", kbps);
        laidOut();
        QCOMPARE(sceneRect(modes).left(), modesLeft);
        QCOMPARE(sceneRect(row).left(), formatLeft);
    }
    // Four digits: the modes step once, by about a figure's width, and
    // hold there for the rest of the track, back under 1,000 too.
    bridge->setProperty("currentTrackCurrentBitrateKbps", 1411);
    laidOut();
    const qreal fourDigitModesLeft = sceneRect(modes).left();
    QVERIFY2(fourDigitModesLeft > modesLeft && fourDigitModesLeft - modesLeft < 1.5 * pointSize,
             qPrintable(QStringLiteral("%1 to %2").arg(modesLeft).arg(fourDigitModesLeft)));
    for (const int kbps : {9216, 987, 64, 1000}) {
        bridge->setProperty("currentTrackCurrentBitrateKbps", kbps);
        laidOut();
        QCOMPARE(sceneRect(modes).left(), fourDigitModesLeft);
        QCOMPARE(sceneRect(row).left(), formatLeft);
    }
    // A new track starts from its own bitrate's digits.
    bridge->setProperty("currentTrackCurrentBitrateKbps", 557);
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/next.flac"));
    laidOut();
    QCOMPARE(sceneRect(modes).left(), modesLeft);
    bridge->setProperty("currentTrackCurrentBitrateKbps", 1000);

    // With less room than both take, the modes stay whole and in the bar.
    const int narrow = int(std::ceil(sceneRect(state).right() + groupGap + modes->width() + 40));
    harness.window->setWidth(narrow);
    QTRY_COMPARE(status->width(), qreal(narrow));
    laidOut();
    QVERIFY2(sceneRect(modes).right() <= sceneRect(status).right() + 0.5, qPrintable(describeRect(sceneRect(modes))));
    QVERIFY(row->implicitWidth() <= format->width() + 0.5);
    QVERIFY(format->property("text").toString() != QStringLiteral("FLAC · 16-bit / 44.1 kHz · Stereo · 1000 kbps"));

    // Where only some of the format fits, the modes follow what is shown,
    // with no hole where the parts that were dropped would be.
    QSet<qsizetype> shown;
    for (int width = 2400; width >= narrow; width -= 23) {
        harness.window->setWidth(width);
        QTRY_COMPARE(status->width(), qreal(width));
        laidOut();
        QVERIFY2(sceneRect(modes).right() <= sceneRect(status).right() + 0.5, qPrintable(QString::number(width)));
        const QString text = format->property("text").toString();
        if (text.isEmpty() || text.contains(QStringLiteral("kbps"))) {
            continue;
        }
        shown.insert(text.size());
        QVERIFY2(sceneRect(modes).left() - sceneRect(row).right() >= groupGap - 4
                     && sceneRect(modes).left() - sceneRect(row).right() <= groupGap + 4,
                 qPrintable(QStringLiteral("%1 px after \"%2\" at %3")
                                .arg(sceneRect(modes).left() - sceneRect(row).right()).arg(text).arg(width)));
    }
    QVERIFY(!shown.isEmpty());

    // With room for the modes alone, they take the format's place, with no
    // gap kept for it to push the bar's right end out of the window.
    const int tight = int(std::ceil(formatLeft + modes->width())) + 8;
    harness.window->setWidth(tight);
    QTRY_COMPARE(status->width(), qreal(tight));
    laidOut();
    QCOMPARE(format->property("text").toString(), QString());
    QCOMPARE(sceneRect(modes).left(), formatLeft);
    auto *content = status->property("contentItem").value<QQuickItem *>();
    QVERIFY(content != nullptr);
    QVERIFY2(content->implicitWidth() > 0 && sceneRect(modes).right() <= sceneRect(content).right() + 0.5,
             qPrintable(describeRect(sceneRect(modes))));
    QVERIFY2(modes->parentItem()->width() >= modes->width()
                 && modes->parentItem()->width() < modes->width() + 16,
             qPrintable(QString::number(modes->parentItem()->width())));
}

void TransportStatusTest::statusBarReplayGainKeepsItsPlaceAsTheBitrateChanges_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The ReplayGain after the bitrate keeps its x as the bitrate changes,
// as the modes after the group do: it steps once with them where the
// bitrate first has four digits, and holds there for the rest of the
// track, under 1,000 kbps too (only the group kept the bitrate's room, so
// the gain drawn after the bitrate moved a figure left and right as a
// lossless track's bitrate crossed 1,000 kbps). Its tooltip stays over it,
// and the bar and accessibility read the bitrate as it is.
void TransportStatusTest::statusBarReplayGainKeepsItsPlaceAsTheBitrateChanges() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(kBreezeDark, 2400), qPrintable(harness.error));
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QQuickItem *row = harness.item(QStringLiteral("statusBarFormatRow"));
    QQuickItem *modes = harness.item(QStringLiteral("statusBarRepeatShuffle"));
    QVERIFY(format && row && modes);
    QObject *tip = statusToolTip(format);
    QVERIFY(tip != nullptr);
    QObject *bridge = harness.bridge;
    QVERIFY(bridge->setProperty("repeatMode", 2));
    QVERIFY(bridge->setProperty("replayGainMode", 1));
    QVERIFY(bridge->setProperty("replayGainSource", 1));
    QVERIFY(bridge->setProperty("replayGainSourceDb", -4.8));
    QVERIFY(bridge->setProperty("replayGainAppliedDb", -4.8));
    const QString gain = QStringLiteral("ReplayGain −4.8 dB");
    const auto shownText = [&](int kbps) {
        return QStringLiteral("FLAC · 16-bit / 44.1 kHz · Stereo · %1 kbps · ").arg(QLocale().toString(kbps)) + gain;
    };
    // The delegates are the format row's items, not its children.
    const std::function<QQuickItem *(QQuickItem *)> gainLabelUnder = [&](QQuickItem *item) -> QQuickItem * {
        for (QQuickItem *child : item->childItems()) {
            if (child->isVisible() && child->property("text").toString() == gain) {
                return child;
            }
            if (QQuickItem *found = gainLabelUnder(child)) {
                return found;
            }
        }
        return nullptr;
    };
    qreal scale = 1;
    struct Place {
        qreal gainLeft;
        qreal tipX;
        qreal modesLeft;
    };
    const auto placeAt = [&](int kbps, Place *place) {
        if (!bridge->setProperty("currentTrackCurrentBitrateKbps", kbps)) {
            return false;
        }
        grabbed(harness.window, &scale);
        QQuickItem *label = gainLabelUnder(row);
        if (label == nullptr || format->property("text").toString() != shownText(kbps)
            || accessibleText(format, QAccessible::Name) != shownText(kbps)) {
            qWarning().noquote() << kbps << "kbps shows" << format->property("text").toString();
            return false;
        }
        place->gainLeft = sceneRect(label).left();
        place->tipX = tip->property("x").toReal();
        place->modesLeft = sceneRect(modes).left();
        // The tooltip over the gain.
        const qreal tipCentre =
            format->mapToScene(QPointF(place->tipX + tip->property("width").toReal() / 2, 0)).x();
        if (std::abs(tipCentre - sceneRect(label).center().x()) > 2) {
            qWarning().noquote() << kbps << "kbps: the tooltip at" << tipCentre << "for"
                                 << sceneRect(label).center().x();
            return false;
        }
        return true;
    };

    QVERIFY(bridge->setProperty("currentTrackPath", QStringLiteral("/music/lossless.flac")));
    QTRY_VERIFY(gainLabelUnder(row) != nullptr);
    // The tooltip shown, as it is laid out then.
    showToolTipsAtOnce(format);
    QTest::mouseMove(harness.window, sceneCentre(format));
    QTRY_VERIFY(tip->property("visible").toBool());
    Place three{};
    QVERIFY(placeAt(980, &three));
    // Four digits: the gain steps once, as the modes do, by about a figure.
    Place four{};
    QVERIFY(placeAt(1020, &four));
    QVERIFY2(four.gainLeft > three.gainLeft && four.gainLeft - three.gainLeft < 1.5 * pointSize,
             qPrintable(QStringLiteral("%1 to %2").arg(three.gainLeft).arg(four.gainLeft)));
    QVERIFY2(std::abs((four.gainLeft - three.gainLeft) - (four.modesLeft - three.modesLeft)) <= 1,
             qPrintable(QStringLiteral("the gain by %1, the modes by %2")
                            .arg(four.gainLeft - three.gainLeft).arg(four.modesLeft - three.modesLeft)));
    // Then it holds for the rest of the track.
    for (const int kbps : {980, 1020, 987, 64, 1411, 999}) {
        Place place{};
        QVERIFY(placeAt(kbps, &place));
        QCOMPARE(place.gainLeft, four.gainLeft);
        QCOMPARE(place.tipX, four.tipX);
        QCOMPARE(place.modesLeft, four.modesLeft);
    }
    // A new track starts from its own bitrate's digits.
    QVERIFY(bridge->setProperty("currentTrackPath", QStringLiteral("/music/next.flac")));
    Place next{};
    QVERIFY(placeAt(980, &next));
    QCOMPARE(next.gainLeft, three.gainLeft);
    QCOMPARE(next.tipX, three.tipX);
}

void TransportStatusTest::statusBarScanBarReadsAsAShare_data() {
    addThemeRows();
}

// The scan bar's trough reads as the whole the scan is a share of, and its
// fill against it, as drawn: the status bar's progress trough and fill, the
// Last.fm bar's. The trough is framed: a 1 px frame at least 3:1 on the
// status bar, and the view inside it (a solid trough midway between the
// status bar and the fill was 2.7:1 / 2.5:1 to each, and washed out in a
// light theme). The fill is the secondary text, the words' ink beside it,
// never louder than they are (lightened to 3.1:1 on its trough, the
// Last.fm bar outshone its glyph), inset in the frame, at least 4.5:1 on
// the view inside it. The frame stays well under the fill. The percent
// stays beside it.
void TransportStatusTest::statusBarScanBarReadsAsAShare() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QQuickItem *bar = harness.item(QStringLiteral("statusBarScanBar"));
    QQuickItem *fill = harness.item(QStringLiteral("statusBarScanBarFill"));
    QQuickItem *count = harness.item(QStringLiteral("statusBarScanCount"));
    QQuickItem *slot = harness.item(QStringLiteral("scrobbleIndicator"));
    QVERIFY(bar && fill && count && slot);
    harness.bridge->setProperty("libraryScanProcessed", 31);
    harness.bridge->setProperty("libraryScanTotal", 100);
    harness.bridge->setProperty("libraryScanInProgress", true);
    QTRY_VERIFY(bar->isVisible() && fill->isVisible());
    QCOMPARE(count->property("text").toString(), QStringLiteral("31%"));
    QVERIFY(count->isVisible());
    const QColor chrome = harness.token("chrome");
    const QColor trough = bar->property("color").value<QColor>();
    const QColor frame = evaluateOn(bar, QStringLiteral("border.color")).value<QColor>();
    const QColor done = fill->property("color").value<QColor>();
    QCOMPARE(trough.alphaF(), 1.0F);
    QCOMPARE(frame.alphaF(), 1.0F);
    QCOMPARE(evaluateOn(bar, QStringLiteral("border.width")).toInt(), 1);
    QVERIFY(sameColor(trough, harness.token("statusBarTrough")));
    QVERIFY(sameColor(trough, harness.token("view")));
    QVERIFY(sameColor(trough, slot->property("troughColor").value<QColor>()));
    QVERIFY(sameColor(frame, harness.token("statusBarTroughFrame")));
    QVERIFY(sameColor(frame, slot->property("troughFrameColor").value<QColor>()));
    QVERIFY(sameColor(done, harness.token("statusBarFill")));
    QVERIFY(sameColor(done, harness.token("textSecondary")));
    QVERIFY2(contrastRatio(frame, chrome) >= 3.0, qPrintable(describeContrast(QStringLiteral("frame"), frame, chrome)));
    QVERIFY2(contrastRatio(done, trough) >= 4.5, qPrintable(describeContrast(QStringLiteral("fill"), done, trough)));
    QVERIFY2(contrastRatio(done, chrome) > contrastRatio(frame, chrome) + 2,
             qPrintable(describeContrast(QStringLiteral("fill"), done, chrome)
                        + describeContrast(QStringLiteral(", frame"), frame, chrome)));

    // As drawn: the frame along the top, the fill on the left inside it,
    // then the view, along the bar's middle row.
    qreal scale = 1;
    const QImage image = grabbed(harness.window, &scale);
    const QRectF rect = sceneRect(bar);
    const qreal middle = rect.center().y();
    QCOMPARE(fill->position(), QPointF(1, 1));
    const QPointF top(rect.center().x(), rect.top() + 0.5);
    QVERIFY2(channelDistance(pixelAt(image, top, scale), frame) <= 2, qPrintable(pixelAt(image, top, scale).name()));
    const QPointF inFill(rect.left() + 1 + fill->width() / 2, middle);
    QVERIFY2(channelDistance(pixelAt(image, inFill, scale), done) <= 2, qPrintable(pixelAt(image, inFill, scale).name()));
    const QPointF rest(rect.left() + (1 + fill->width() + rect.width()) / 2, middle);
    QVERIFY2(channelDistance(pixelAt(image, rest, scale), trough) <= 2, qPrintable(pixelAt(image, rest, scale).name()));
    const QPointF bottom(rect.center().x(), rect.bottom() - 0.5);
    QVERIFY2(channelDistance(pixelAt(image, bottom, scale), frame) <= 2,
             qPrintable(pixelAt(image, bottom, scale).name()));
}

void TransportStatusTest::statusBarFitsATagLoadBesideEveryGroup_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// Edit Tags' pending load, "Loading tags…", fits in a narrow window's
// status bar beside every other group it can have at once: the playback
// state, Repeat Whole Queue and Shuffle, a scan with its percent and the
// Last.fm slot. Each group stays whole, inside the bar, clear of the next.
// Where the bar cannot hold the load and the scan, at 24 pt, the scan
// steps aside while the load lasts (the two ran past the bar's end), and
// is back as it ends. A screen reader hears the load start, and the
// tooltip's words.
void TransportStatusTest::statusBarFitsATagLoadBesideEveryGroup() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(kBreezeDark, 1000), qPrintable(harness.error));
    QQuickItem *statusBar = harness.item(QStringLiteral("statusBar"));
    QQuickItem *tagLoad = harness.item(QStringLiteral("statusBarTagLoad"));
    QQuickItem *scan = harness.item(QStringLiteral("statusBarScan"));
    QVERIFY(statusBar && tagLoad && scan);
    harness.bridge->setProperty("repeatMode", 2);
    harness.bridge->setProperty("shuffleEnabled", true);
    harness.bridge->setProperty("stopAfterCurrent", true);
    QQuickItem *stopAfter = harness.item(QStringLiteral("statusBarStopAfterCurrent"));
    QVERIFY(stopAfter && stopAfter->isVisible());
    QCOMPARE(accessibleText(stopAfter, QAccessible::Name), QStringLiteral("Cancel Stop After Current Track"));
    harness.bridge->setProperty("libraryScanProcessed", 31);
    harness.bridge->setProperty("libraryScanTotal", 100);
    harness.bridge->setProperty("libraryScanInProgress", true);
    QTRY_VERIFY(scan->isVisible());
    // The announcements made while the load is pending.
    static QStringList announced;
    announced.clear();
    QAccessible::setActive(true);
    const QAccessible::UpdateHandler previous = QAccessible::installUpdateHandler([](QAccessibleEvent *event) {
        if (event->type() == QAccessible::Announcement) {
            announced.push_back(static_cast<QAccessibleAnnouncementEvent *>(event)->message());
        }
    });
    const auto restore = qScopeGuard([previous] {
        QAccessible::installUpdateHandler(previous);
        QAccessible::setActive(false);
    });
    statusBar->setProperty("tagLoadPending", true);
    QTRY_VERIFY(tagLoad->isVisible());
    QCOMPARE(announced, QStringList{QStringLiteral("Loading tags…")});
    QCOMPARE(accessibleText(tagLoad, QAccessible::Description),
             QStringLiteral("Edit Tags opens once the tags have loaded"));
    // The status bar laid out as drawn: a grab polishes it.
    qreal scale = 1;
    (void)grabbed(harness.window, &scale);
    QTRY_COMPARE(scan->isVisible(), pointSize < 24);
    (void)grabbed(harness.window, &scale);
    auto *row = qvariant_cast<QQuickItem *>(statusBar->property("contentItem"));
    QVERIFY(row != nullptr);
    QList<QQuickItem *> groups;
    for (QQuickItem *child : row->childItems()) {
        if (child->isVisible() && child->width() > 0) {
            groups.push_back(child);
        }
    }
    std::sort(groups.begin(), groups.end(),
              [](QQuickItem *a, QQuickItem *b) { return sceneRect(a).left() < sceneRect(b).left(); });
    qreal right = sceneRect(statusBar).left();
    for (QQuickItem *group : std::as_const(groups)) {
        const QRectF at = sceneRect(group);
        // A group draws what it holds: as wide as that, the Row's own
        // width, or the label's text.
        const qreal drawn = std::max(at.width(), group->implicitWidth());
        const QString what = group->objectName() + describeRect(at);
        QVERIFY2(at.left() >= right - 0.5, qPrintable(what));
        QVERIFY2(at.left() + drawn <= sceneRect(statusBar).right() + 0.5, qPrintable(what));
        right = at.left() + drawn;
    }
    QQuickItem *modes = harness.item(QStringLiteral("statusBarRepeatShuffle"));
    QVERIFY(modes);
    QVERIFY(!modes->isVisible() || sceneRect(stopAfter).left() >= sceneRect(modes).right());
    QVERIFY(sceneRect(stopAfter).right() <= sceneRect(tagLoad).left());
    QVERIFY(!tagLoad->property("truncated").toBool());
    QVERIFY(scan->width() >= scan->implicitWidth() - 0.5);
    statusBar->setProperty("tagLoadPending", false);
    QVERIFY(!tagLoad->isVisible());
    QVERIFY(scan->isVisible());
    harness.bridge->setProperty("stopAfterCurrent", false);
    QTRY_VERIFY(modes->isVisible() && !stopAfter->isVisible());
}

void TransportStatusTest::statusBarShowsTheScanWithItsBar() {
    for (const int width : {1600, 1000}) {
        Harness harness;
        QVERIFY2(harness.load(kBreezeDark, width), qPrintable(harness.error));
        QQuickItem *scan = harness.item(QStringLiteral("statusBarScan"));
        QQuickItem *label = harness.item(QStringLiteral("statusBarScanLabel"));
        QQuickItem *count = harness.item(QStringLiteral("statusBarScanCount"));
        QQuickItem *bar = harness.item(QStringLiteral("statusBarScanBar"));
        QQuickItem *fill = harness.item(QStringLiteral("statusBarScanBarFill"));
        QVERIFY(scan && label && count && bar && fill);
        QVERIFY(!scan->isVisible());
        harness.bridge->setProperty("libraryRootEntries",
                                    QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("Music")},
                                                             {QStringLiteral("path"), QStringLiteral("/fixture/music")}}});
        harness.bridge->setProperty("libraryScanProcessed", 412);
        harness.bridge->setProperty("libraryScanDiscovered", 413);
        harness.bridge->setProperty("libraryScanTotal", 1204);
        harness.bridge->setProperty("libraryScanInProgress", true);
        QTRY_VERIFY(scan->isVisible());
        // Words that say what the progress is, and its percent of the files
        // to scan, not of those found so far (the bar alone read as a twin
        // of the Last.fm slot's); the files in the tooltip.
        QCOMPARE(count->property("text").toString(), QStringLiteral("34%"));
        QCOMPARE(accessibleText(scan, QAccessible::Name), QStringLiteral("Scanning “Music”: 412 of 1,204 files"));
        if (width == 1000) {
            QCOMPARE(label->property("text").toString(), QStringLiteral("Scanning…"));
            QVERIFY(!bar->isVisible());
            continue;
        }
        QCOMPARE(label->property("text").toString(), QStringLiteral("Scanning “Music”…"));
        QVERIFY(bar->isVisible());
        QCOMPARE(bar->size(), QSizeF(72, 6));
        QCOMPARE(fill->position(), QPointF(1, 1));
        QCOMPARE(fill->height(), 4.0);
        // The bar after the words, and the percent after the bar.
        QTRY_VERIFY2(sceneRect(label).right() <= sceneRect(bar).left(),
                     qPrintable(describeRect(sceneRect(label)) + QStringLiteral(" / ") + describeRect(sceneRect(bar))));
        QVERIFY2(sceneRect(bar).right() <= sceneRect(count).left(),
                 qPrintable(describeRect(sceneRect(bar)) + QStringLiteral(" / ") + describeRect(sceneRect(count))));
        // The bar moves with the batches, by whole pixels.
        // Of the 70 px inside its frame.
        QCOMPARE(fill->width(), std::floor(70.0 * 412 / 1204));
        harness.bridge->setProperty("libraryScanProcessed", 602);
        QCOMPARE(fill->width(), 35.0);
        QCOMPARE(count->property("text").toString(), QStringLiteral("50%"));
        // Two folders: no name.
        harness.bridge->setProperty(
            "libraryRootEntries",
            QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("Music")}},
                         QVariantMap{{QStringLiteral("name"), QStringLiteral("More")}}});
        QCOMPARE(label->property("text").toString(), QStringLiteral("Scanning library…"));
        harness.bridge->setProperty("libraryScanInProgress", false);
        QTRY_VERIFY(!scan->isVisible());
    }
}

// A rescan, whose files are processed as soon as they are found: the bar
// runs from empty to full against the files to scan, and is full only once
// they all are.
void TransportStatusTest::statusBarScanBarFillsOnlyOnceTheRescanEnds() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *count = harness.item(QStringLiteral("statusBarScanCount"));
    QQuickItem *bar = harness.item(QStringLiteral("statusBarScanBar"));
    QQuickItem *fill = harness.item(QStringLiteral("statusBarScanBarFill"));
    QVERIFY(count && bar && fill);
    harness.bridge->setProperty("libraryScanTotal", 1000);
    harness.bridge->setProperty("libraryScanProcessed", 0);
    harness.bridge->setProperty("libraryScanDiscovered", 0);
    harness.bridge->setProperty("libraryScanInProgress", true);
    QTRY_VERIFY(fill->isVisible());
    QCOMPARE(fill->width(), 0.0);
    QCOMPARE(count->property("text").toString(), QStringLiteral("0%"));
    // The inside of its 1 px frame.
    const qreal full = bar->width() - 2;
    QVERIFY(full > 0);

    double previous = 0.0;
    for (int processed = 1; processed < 1000; ++processed) {
        harness.bridge->setProperty("libraryScanProcessed", processed);
        harness.bridge->setProperty("libraryScanDiscovered", processed);
        const double width = fill->width();
        QVERIFY2(width >= previous, qPrintable(QString::number(processed)));
        QVERIFY2(width < full, qPrintable(QStringLiteral("full at %1 of 1000").arg(processed)));
        QVERIFY2(count->property("text").toString() != QStringLiteral("100%"),
                 qPrintable(QStringLiteral("100% at %1 of 1000").arg(processed)));
        previous = width;
    }
    QCOMPARE(count->property("text").toString(), QStringLiteral("99%"));
    QCOMPARE(fill->width(), full - 1);
    harness.bridge->setProperty("libraryScanProcessed", 1000);
    QCOMPARE(fill->width(), full);
    QCOMPARE(count->property("text").toString(), QStringLiteral("100%"));
}

// The scan's words and its bar keep their places while it counts: the
// percent keeps the room of "99%", in tabular figures, so the status bar's
// groups do not move as it goes from 0% to 9% to 10% to 99%, at 10 and at
// 24 pt, wide and narrow. At 100%, the scan's last step, the percent's
// room grows by the third digit, once (with the room of "100%" throughout,
// a running percent left a digit's hole before the next group).
void TransportStatusTest::statusBarScanKeepsItsPlaceWhileItCounts_data() {
    QTest::addColumn<int>("width");
    QTest::addColumn<int>("pointSize");
    QTest::newRow("1600, 10 pt") << 1600 << 10;
    QTest::newRow("1000, 10 pt") << 1000 << 10;
    QTest::newRow("1600, 24 pt") << 1600 << 24;
    QTest::newRow("1000, 24 pt") << 1000 << 24;
}

void TransportStatusTest::statusBarScanKeepsItsPlaceWhileItCounts() {
    QFETCH(int, width);
    QFETCH(int, pointSize);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(kBreezeDark, width), qPrintable(harness.error));
    QCOMPARE(harness.tokens->property("basePointSize").toReal(), qreal(pointSize));
    QQuickItem *scan = harness.item(QStringLiteral("statusBarScan"));
    QQuickItem *label = harness.item(QStringLiteral("statusBarScanLabel"));
    QQuickItem *count = harness.item(QStringLiteral("statusBarScanCount"));
    QVERIFY(scan && label && count);
    harness.bridge->setProperty("libraryRootEntries",
                                QVariantList{QVariantMap{{QStringLiteral("name"), QStringLiteral("Music")}}});
    harness.bridge->setProperty("libraryScanTotal", 1000);
    harness.bridge->setProperty("libraryScanProcessed", 0);
    harness.bridge->setProperty("libraryScanInProgress", true);
    QTRY_VERIFY(scan->isVisible());
    QTRY_VERIFY(scan->width() > 0);
    const QRectF scanRect = sceneRect(scan);
    const QRectF labelRect = sceneRect(label);
    const QRectF countRect = sceneRect(count);
    // The percent is in tabular figures.
    QVERIFY(count->property("font").value<QFont>().featureValue(QFont::Tag("tnum")) == 1);
    for (const int processed : {5, 90, 100, 555, 999}) {
        harness.bridge->setProperty("libraryScanProcessed", processed);
        QTRY_COMPARE(count->property("text").toString(), QStringLiteral("%1%").arg(processed / 10));
        // The percent is whole, never cut.
        QVERIFY2(count->property("implicitWidth").toReal() <= count->width() + 0.01,
                 qPrintable(QString::number(count->property("implicitWidth").toReal())));
        QCOMPARE(sceneRect(scan), scanRect);
        QCOMPARE(sceneRect(label), labelRect);
        QCOMPARE(sceneRect(count), countRect);
    }
    // 100%: one step, by the third digit, the percent whole.
    const qreal twoDigits = count->width();
    harness.bridge->setProperty("libraryScanProcessed", 1000);
    QTRY_COMPARE(count->property("text").toString(), QStringLiteral("100%"));
    QVERIFY(count->property("implicitWidth").toReal() <= count->width() + 0.01);
    const qreal step = count->width() - twoDigits;
    QVERIFY2(step > 0 && step < twoDigits / 2, qPrintable(QString::number(step)));
    QCOMPARE(label->width(), labelRect.width());
}

// The first scan of a folder cannot tell its total: the files scanned so
// far, and no bar until the scan can tell, for there is nothing to fill it
// against. Nothing in the scan moves on its own (#373: no indeterminate
// animation), with the desktop's animations on or off: Plasma's "off"
// leaves Kirigami's longDuration at 1 ms, which a guard on it would not
// stop.
void TransportStatusTest::statusBarScanWithoutATotalIsStill() {
    for (const int longDuration : {200, 1}) {
        Harness harness;
        QVERIFY2(harness.load(), qPrintable(harness.error));
        QQuickItem *scan = harness.item(QStringLiteral("statusBarScan"));
        QQuickItem *count = harness.item(QStringLiteral("statusBarScanCount"));
        QQuickItem *bar = harness.item(QStringLiteral("statusBarScanBar"));
        QQuickItem *fill = harness.item(QStringLiteral("statusBarScanBarFill"));
        QVERIFY(scan && count && bar && fill);
        Kirigami::Platform::Units *units = unitsOf(scan);
        QVERIFY(units != nullptr);
        units->setLongDuration(longDuration);
        units->setShortDuration(longDuration == 1 ? 0 : 100);
        harness.bridge->setProperty("libraryScanTotal", -1);
        harness.bridge->setProperty("libraryScanProcessed", 0);
        harness.bridge->setProperty("libraryScanDiscovered", 0);
        harness.bridge->setProperty("libraryScanInProgress", true);
        QTRY_VERIFY(scan->isVisible());
        QVERIFY(!bar->isVisible());
        QVERIFY(!count->isVisible());

        harness.bridge->setProperty("libraryScanProcessed", 1);
        harness.bridge->setProperty("libraryScanDiscovered", 1);
        QCOMPARE(count->property("text").toString(), QStringLiteral("1 file"));
        harness.bridge->setProperty("libraryScanProcessed", 1204);
        harness.bridge->setProperty("libraryScanDiscovered", 1500);
        QCOMPARE(count->property("text").toString(), QStringLiteral("1,204 files"));
        QVERIFY(!bar->isVisible());

        // No animation in the scan, and over some frames nothing in it
        // moves.
        QList<QQuickItem *> parts{scan};
        for (qsizetype index = 0; index < parts.size(); ++index) {
            parts.append(parts.at(index)->childItems());
        }
        for (QObject *object : scan->findChildren<QObject *>()) {
            QVERIFY2(!object->inherits("QQuickAbstractAnimation"), object->metaObject()->className());
        }
        const auto geometry = [&parts]() {
            QList<QRectF> rects;
            for (QQuickItem *part : parts) {
                rects.push_back(sceneRect(part));
            }
            return rects;
        };
        // Once the window has drawn the row laid out for the count.
        QVERIFY(QTest::qWaitForWindowExposed(harness.window));
        int frames = 0;
        FrameSampler counting(harness.window, [&frames]() { ++frames; });
        harness.window->update();
        QTRY_VERIFY(frames > 0);
        const QList<QRectF> before = geometry();
        QTest::qWait(300);
        counting.stop();
        QCOMPARE(geometry(), before);

        // The walk has ended: the files it found are the total, and the bar
        // fills against it.
        harness.bridge->setProperty("libraryScanTotal", 1500);
        QVERIFY(bar->isVisible());
        QVERIFY(fill->isVisible());
        QCOMPARE(count->property("text").toString(), QStringLiteral("80%"));
        // Of the inside of its 1 px frame.
        QCOMPARE(fill->width(), std::floor((bar->width() - 2) * 1204 / 1500));
    }
}

void TransportStatusTest::lastFmSlotShowsEachState() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *slot = harness.item(QStringLiteral("scrobbleIndicator"));
    QQuickItem *box = harness.item(QStringLiteral("scrobbleIndicatorBox"));
    QQuickItem *bar = harness.item(QStringLiteral("scrobbleIndicatorBar"));
    QQuickItem *trough = harness.item(QStringLiteral("scrobbleIndicatorTrough"));
    QQuickItem *glyph = harness.item(QStringLiteral("scrobbleIndicatorGlyph"));
    QQuickItem *label = harness.item(QStringLiteral("scrobbleIndicatorLabel"));
    QVERIFY(slot && box && bar && trough && glyph && label);
    QObject *bridge = harness.bridge;
    QVERIFY(!slot->isVisible());
    const auto progress = [slot]() { return slot->property("barProgress").toDouble(); };

    // Listening: the glyph in the secondary colour, and beside it the bar
    // in the status bar's progress fill, the glyph's ink, the listening done
    // of its trough, which is opaque and apart from the status bar (the text
    // at 20% was 1.9:1); the time left in the tooltip.
    bridge->setProperty("lastFmScrobbleThresholdMs", 115000);
    bridge->setProperty("lastFmScrobbleListenedMs", 77000);
    bridge->setProperty("lastFmScrobbleState", 1);
    QTRY_VERIFY(slot->isVisible());
    QVERIFY(!label->isVisible());
    // A 16 px glyph (10 px inside a ring was a smudge at 1x), and a 28 by
    // 6 px trough 6 px before it, centred on its ink (16 px under the ink,
    // it read as the glyph's underline), which the bar fills from the left
    // inside its 1 px frame by whole pixels.
    QCOMPARE(box->size(), QSizeF(16, 16));
    QCOMPARE(glyph->size(), QSizeF(16, 16));
    QCOMPARE(glyph->position(), QPointF(0, 0));
    QVERIFY(trough->isVisible());
    QCOMPARE(trough->size(), QSizeF(28, 6));
    QTRY_COMPARE(sceneRect(box).left() - sceneRect(trough).right(), 6.0);
    // The ink's rows 3 to 12, the trough's 5 to 10 and the bar's 6 to 9.
    QCOMPARE(sceneRect(trough).top() - sceneRect(box).top(), 5.0);
    const QColor troughColor = trough->property("color").value<QColor>();
    const QColor frameColor = evaluateOn(trough, QStringLiteral("border.color")).value<QColor>();
    QCOMPARE(troughColor.alphaF(), 1.0F);
    QCOMPARE(evaluateOn(trough, QStringLiteral("border.width")).toInt(), 1);
    QVERIFY2(contrastRatio(frameColor, harness.token("chrome")) >= 3.0,
             qPrintable(describeContrast(QStringLiteral("frame"), frameColor, harness.token("chrome"))));
    QVERIFY(bar->isVisible());
    QCOMPARE(bar->position(), QPointF(1, 1));
    QCOMPARE(bar->height(), 4.0);
    QCOMPARE(bar->opacity(), 1.0);
    QCOMPARE(slot->property("barWidth").toInt(), 26);
    QCOMPARE(progress(), std::floor(77.0 / 115.0 * 26) / 26);
    QCOMPARE(bar->width(), std::floor(77.0 / 115.0 * 26));
    QVERIFY(glyph->property("source").toString().endsWith(QStringLiteral("/lastfm.svg")));
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("textSecondary")));
    // The bar in the glyph's own ink, never louder than it.
    QVERIFY(sameColor(bar->property("color").value<QColor>(), harness.token("statusBarFill")));
    QVERIFY(sameColor(bar->property("color").value<QColor>(), glyph->property("color").value<QColor>()));
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: 0:38 to scrobble"));
    QCOMPARE(accessibleText(slot, QAccessible::Name), QStringLiteral("Last.fm: 0:38 to scrobble"));
    QCOMPARE(accessibleText(slot, QAccessible::Description), QStringLiteral("Press to pause scrobbling."));
    // Until the track's length is known, there is no scrobble point: the
    // trough and the 3 px mark that listening always has.
    bridge->setProperty("lastFmScrobbleThresholdMs", 0);
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: listening"));
    QCOMPARE(progress(), 0.0);
    QVERIFY(trough->isVisible());
    QVERIFY(bar->isVisible());
    QCOMPARE(bar->width(), 3.0);
    bridge->setProperty("lastFmScrobbleThresholdMs", 115000);

    // Once playback has stopped after a play that ended before its
    // scrobble point: the glyph, quieter, without words, the stop square
    // before it and no trough, and the tooltip says it was not scrobbled
    // and how far the play got, on two lines.
    bridge->setProperty("lastFmScrobbleState", 6);
    bridge->setProperty("lastFmScrobbleIneligibility", 3);
    QTRY_COMPARE(slot->property("look").toString(), QStringLiteral("notScrobbled"));
    QVERIFY(slot->isVisible());
    QVERIFY(!label->isVisible());
    QVERIFY(!trough->isVisible() && !bar->isVisible());
    QQuickItem *stopMark = harness.item(QStringLiteral("scrobbleIndicatorStopMark"));
    QVERIFY(stopMark && stopMark->isVisible());
    QVERIFY(glyph->property("source").toString().endsWith(QStringLiteral("/lastfm.svg")));
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("textTertiary")));
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: not scrobbled\nPlayed 1:17 of the 1:55 needed."));
    QCOMPARE(accessibleText(slot, QAccessible::Name),
             QStringLiteral("Last.fm: not scrobbled. Played 1:17 of the 1:55 needed."));
    // Other plays that can't be scrobbled, and skipped ones: empty.
    for (const int reason : {1, 2}) {
        bridge->setProperty("lastFmScrobbleIneligibility", reason);
        QTRY_VERIFY2(!slot->isVisible(), qPrintable(QString::number(reason)));
    }
    bridge->setProperty("lastFmScrobbleIneligibility", 0);
    for (const int state : {7, 0}) {
        bridge->setProperty("lastFmScrobbleState", state);
        QTRY_VERIFY2(!slot->isVisible(), qPrintable(QString::number(state)));
    }

    // Being sent and scrobbled differ by shape: while it is sent, the bar
    // fills its trough; once accepted, neither, and the glyph in the
    // secondary colour. The glyph is the same in both, at full strength.
    bridge->setProperty("lastFmScrobbleState", 2);
    QTRY_VERIFY(slot->isVisible());
    QVERIFY(bar->isVisible());
    QCOMPARE(progress(), 1.0);
    QCOMPARE(bar->width(), 26.0);
    QCOMPARE(bar->height(), 4.0);
    QCOMPARE(bar->opacity(), 1.0);
    QVERIFY(sameColor(bar->property("color").value<QColor>(), harness.token("statusBarFill")));
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("textSecondary")));
    QCOMPARE(glyph->opacity(), 1.0);
    QVERIFY(!label->isVisible());
    bridge->setProperty("lastFmScrobbleState", 3);
    QTRY_VERIFY(!bar->isVisible() && !trough->isVisible());
    QVERIFY(slot->isVisible());
    QCOMPARE(progress(), 0.0);
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("textSecondary")));
    QCOMPARE(glyph->opacity(), 1.0);
    QVERIFY(!label->isVisible());
    // The glyph keeps its place.
    QCOMPARE(box->size(), QSizeF(16, 16));
    QCOMPARE(glyph->position(), QPointF(0, 0));
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: scrobbled"));
    bridge->setProperty("lastFmScrobbleState", 2);
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: sending the scrobble"));
    // Held until the track ends, it says it is queued, not sent, with the
    // bar full as the listening is done.
    bridge->setProperty("lastFmScrobbleState", 8);
    QTRY_VERIFY(bar->isVisible());
    QCOMPARE(progress(), 1.0);
    QVERIFY(!label->isVisible());
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: scrobble queued until the track ends or changes"));
    QCOMPARE(accessibleText(slot, QAccessible::Name),
             QStringLiteral("Last.fm: scrobble queued until the track ends or changes"));
    bridge->setProperty("lastFmScrobbleState", 2);

    // Queued: the words, with why they wait, and the Last.fm glyph in the
    // secondary colour, where it is, without the bar (a generic offline
    // glyph in its place lost what was waiting).
    bridge->setProperty("lastFmScrobbleState", 5);
    bridge->setProperty("lastFmPendingScrobbleCount", 3);
    QTRY_VERIFY(slot->isVisible());
    QCOMPARE(label->property("text").toString(), QStringLiteral("3 scrobbles waiting (offline)"));
    QVERIFY(label->isVisible());
    QVERIFY(!bar->isVisible() && !trough->isVisible());
    QVERIFY(glyph->property("source").toString().endsWith(QStringLiteral("/lastfm.svg")));
    QCOMPARE(glyph->size(), QSizeF(16, 16));
    QCOMPARE(glyph->position(), QPointF(0, 0));
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("textSecondary")));
    QVERIFY(toolTipText(slot).startsWith(QStringLiteral("Last.fm can't be reached.")));
    bridge->setProperty("lastFmPendingScrobbleCount", 1);
    QCOMPARE(label->property("text").toString(), QStringLiteral("1 scrobble waiting (offline)"));

    // Failed: the status bar's one treatment of an error: the words in the
    // text colour and the 16 px glyph in the negative colour, the slot's
    // only colour, at least 3:1 on the chrome; no bar.
    bridge->setProperty("lastFmPendingScrobbleCount", 0);
    bridge->setProperty("lastFmScrobbleState", 4);
    bridge->setProperty("lastFmScrobbleMessage", QStringLiteral("Invalid session key"));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("Scrobble failed"));
    QVERIFY(glyph->property("source").toString().endsWith(QStringLiteral("/lastfm.svg")));
    QCOMPARE(glyph->size(), QSizeF(16, 16));
    QVERIFY(!bar->isVisible() && !trough->isVisible());
    QCOMPARE(progress(), 0.0);
    const QColor negative = harness.token("negative");
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), negative));
    QVERIFY(sameColor(label->property("color").value<QColor>(), harness.token("text")));
    QCOMPARE(label->property("font").value<QFont>().weight(), QFont::Normal);
    QVERIFY2(contrastRatio(negative, harness.token("chrome")) >= 3.0,
             qPrintable(describeContrast(QStringLiteral("failed glyph"), negative, harness.token("chrome"))));
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm didn't accept the scrobble.\n"
                                               "Last.fm replied: Invalid session key\n"
                                               "Right-click for Last.fm Settings to check your account."));

    // Paused by the user: the glyph struck through, quieter, without the
    // bar, in the same place; a click resumes.
    bridge->setProperty("lastFmScrobbleState", 1);
    bridge->setProperty("lastFmScrobblingPaused", true);
    QTRY_COMPARE(toolTipText(slot), QStringLiteral("Last.fm: scrobbling is paused"));
    QVERIFY(glyph->property("source").toString().endsWith(QStringLiteral("/lastfm-paused.svg")));
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), harness.token("textTertiary")));
    QVERIFY(!bar->isVisible());
    QCOMPARE(box->size(), QSizeF(16, 16));
    QCOMPARE(glyph->position(), QPointF(0, 0));
    QTest::mouseClick(harness.window, Qt::LeftButton, Qt::NoModifier, sceneCentre(glyph));
    QTRY_VERIFY(!bridge->property("lastFmScrobblingPaused").toBool());

    // Signed out or turned off: empty.
    bridge->setProperty("lastFmAuthState", 0);
    QTRY_VERIFY(!slot->isVisible());
}

// The Last.fm slot follows the status bar's other track sections: while
// the playback engine has stopped, or before it runs, it is hidden, in any
// of its states, the scrobbler being in the engine (paused or with
// scrobbles waiting, it stayed beside the engine's error, stale, and a
// click or its menu could not reach the scrobbler). It comes back as it
// was once the engine runs.
void TransportStatusTest::lastFmSlotHidesWithTheTrackSectionsWhileTheEngineIsDown() {
    struct Down {
        const char *name;
        const char *property;
        QVariant down;
        QVariant up;
    };
    const QList<Down> downs{
        {"stopped", "backendFailure", QStringLiteral("stopped for testing"), QString()},
        {"not running", "connected", false, true},
    };
    struct State {
        const char *name;
        bool paused;
        int pending;
        int state;
    };
    const QList<State> states{
        {"listening", false, 0, 1}, {"paused", true, 0, 1}, {"waiting", false, 3, 5}, {"failed", false, 0, 4}};
    for (const Down &down : downs) {
        for (const State &state : states) {
            const QString row = QStringLiteral("%1, %2").arg(QLatin1String(down.name), QLatin1String(state.name));
            Harness harness;
            QVERIFY2(harness.load(), qPrintable(harness.error));
            QQuickItem *slot = harness.item(QStringLiteral("scrobbleIndicator"));
            QQuickItem *playback = harness.item(QStringLiteral("statusBarPlaybackState"));
            QVERIFY(slot && playback);
            QObject *bridge = harness.bridge;
            bridge->setProperty("lastFmScrobbleThresholdMs", 120000);
            bridge->setProperty("lastFmScrobbleListenedMs", 30000);
            bridge->setProperty("lastFmScrobblingPaused", state.paused);
            bridge->setProperty("lastFmPendingScrobbleCount", state.pending);
            bridge->setProperty("lastFmScrobbleState", state.state);
            QTRY_VERIFY2(slot->isVisible() && playback->isVisible(), qPrintable(row));
            const QString look = slot->property("look").toString();
            bridge->setProperty(down.property, down.down);
            QTRY_VERIFY2(!playback->isVisible(), qPrintable(row));
            QVERIFY2(!slot->isVisible(), qPrintable(row));
            QCOMPARE(slot->property("look").toString(), QStringLiteral("hidden"));
            if (qstrcmp(down.property, "connected") == 0) {
                bridge->setProperty(down.property, down.up);
                QTRY_VERIFY2(slot->isVisible() && playback->isVisible(), qPrintable(row));
                QCOMPARE(slot->property("look").toString(), look);
            }
        }
    }
}

void TransportStatusTest::lastFmSlotCountsTheTimeLeftFromTheListenedTime() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *slot = harness.item(QStringLiteral("scrobbleIndicator"));
    QVERIFY(slot != nullptr);
    QObject *bridge = harness.bridge;
    harness.root->setProperty("positionSeconds", 30.0);
    bridge->setProperty("lastFmScrobbleThresholdMs", 115000);
    bridge->setProperty("lastFmScrobbleListenedMs", 30000);
    bridge->setProperty("lastFmScrobbleState", 1);
    QTRY_COMPARE(toolTipText(slot), QStringLiteral("Last.fm: 1:25 to scrobble"));
    const double atThirty = slot->property("barProgress").toDouble();
    QVERIFY(atThirty > 0.0);

    // Seeks forward and back, and a pause and a resume: the position and
    // the playback state move, the count doesn't.
    for (const double position : {90.0, 10.0}) {
        harness.root->setProperty("positionSeconds", position);
        QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: 1:25 to scrobble"));
        QCOMPARE(slot->property("barProgress").toDouble(), atThirty);
    }
    bridge->setProperty("playbackState", QStringLiteral("Paused"));
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: 1:25 to scrobble"));
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: 1:25 to scrobble"));
    QCOMPARE(slot->property("barProgress").toDouble(), atThirty);

    // Snapshots within a second of listening change nothing.
    QSignalSpy progressMoved(slot, SIGNAL(barProgressChanged()));
    QSignalSpy textChanged(slot, SIGNAL(stateTextChanged()));
    for (int listened = 30040; listened < 31000; listened += 40) {
        bridge->setProperty("lastFmScrobbleListenedMs", listened);
    }
    QCOMPARE(progressMoved.count(), 0);
    QCOMPARE(textChanged.count(), 0);
    bridge->setProperty("lastFmScrobbleListenedMs", 31000);
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: 1:24 to scrobble"));
    // The bar moves by whole device pixels of its trough: with the
    // second, if it crosses one.
    const double barPixels = std::round(slot->property("barWidth").toDouble()
                                        * std::max(1.0, harness.window->devicePixelRatio()));
    const bool crossesAPixel = std::floor(31.0 / 115.0 * barPixels) != std::floor(30.0 / 115.0 * barPixels);
    QCOMPARE(progressMoved.count(), crossesAPixel ? 1 : 0);
    QCOMPARE(textChanged.count(), 1);

    // A new play (a new track, a replay, Repeat One) counts from zero.
    bridge->setProperty("lastFmScrobbleListenedMs", 0);
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: 1:55 to scrobble"));
    QCOMPARE(slot->property("barProgress").toDouble(), 0.0);
    // One with another scrobble point.
    bridge->setProperty("lastFmScrobbleThresholdMs", 240000);
    QCOMPARE(toolTipText(slot), QStringLiteral("Last.fm: 4:00 to scrobble"));
}

// Only a decided scrobble fills the bar: listening stops a mark short of
// its end, however close the scrobble point (a second short looked the same
// as being sent). The bar fills with the decision, as before (#540).
void TransportStatusTest::lastFmListeningNeverFillsTheBar() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *slot = harness.item(QStringLiteral("scrobbleIndicator"));
    QQuickItem *bar = harness.item(QStringLiteral("scrobbleIndicatorBar"));
    QQuickItem *trough = harness.item(QStringLiteral("scrobbleIndicatorTrough"));
    QVERIFY(slot && bar && trough);
    const int mark = slot->property("minimumBarLength").toInt();
    harness.bridge->setProperty("lastFmScrobbleThresholdMs", 120000);
    harness.bridge->setProperty("lastFmScrobbleState", 1);
    // The inside of the trough's frame.
    const qreal inside = trough->width() - 2 * slot->property("troughFrame").toInt();
    QCOMPARE(inside, slot->property("barWidth").toReal());
    for (const int listened : {114000, 119000, 119999, 120000, 130000}) {
        harness.bridge->setProperty("lastFmScrobbleListenedMs", listened);
        QVERIFY2(bar->width() <= inside - mark, qPrintable(QString::number(bar->width())));
    }
    harness.bridge->setProperty("lastFmScrobbleState", 2);
    QCOMPARE(bar->width(), inside);
}

// "Bridge disconnected" was the developer's word for it: the status bar
// says the playback engine isn't running, and its tooltip what to do. It is
// an error, in the status bar's one treatment of them (a stopped engine was
// red semibold words, one not running plain words with no glyph): the words
// in the text colour, at the status bar's weight, after a 16 px error
// glyph (a ring with a cross, not the warning's triangle) in the negative
// colour.
void TransportStatusTest::statusBarNamesAStoppedEngineInPlainWords() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *label = harness.item(QStringLiteral("statusBarDisconnectedLabel"));
    QQuickItem *state = harness.item(QStringLiteral("statusBarPlaybackState"));
    QQuickItem *glyph = harness.item(QStringLiteral("statusBarEngineErrorGlyph"));
    QQuickItem *stateLabel = harness.item(QStringLiteral("statusBarPlaybackStateLabel"));
    QQuickItem *engineError = harness.item(QStringLiteral("statusBarEngineError"));
    QObject *toolTip = harness.root->findChild<QObject *>(QStringLiteral("statusBarEngineErrorToolTip"));
    QVERIFY(label && state && glyph && stateLabel && engineError && toolTip);
    QVERIFY(!toolTip->property("visible").toBool());
    QVERIFY(!label->isVisible());
    QVERIFY(!glyph->isVisible());
    const qreal stateLeft = sceneRect(state).left();
    harness.bridge->setProperty("connected", false);
    QTRY_VERIFY(label->isVisible());
    QVERIFY(!state->isVisible());
    const auto treatedAsAnError = [&](QQuickItem *words) {
        return glyph->isVisible() && glyph->size() == QSizeF(16, 16)
            && glyph->property("source").toString().endsWith(QStringLiteral("status-error.svg"))
            && sameColor(glyph->property("color").value<QColor>(), harness.token("negative"))
            && sameColor(words->property("color").value<QColor>(), harness.token("text"))
            && words->property("font").value<QFont>().weight() == QFont::Normal
            && words->property("font").value<QFont>() == stateLabel->property("font").value<QFont>()
            // The glyph where the playback state's glyph was, the words 6 px after it.
            && sceneRect(glyph).left() == stateLeft
            && sceneRect(words).left() - sceneRect(glyph).right() == 6.0
            && std::abs(sceneRect(glyph).center().y() - sceneRect(words).center().y()) <= 0.5;
    };
    QTRY_VERIFY(treatedAsAnError(label));
    QCOMPARE(label->property("text").toString(), QStringLiteral("Playback engine not running"));
    const QString tip = QStringLiteral(
        "Ferrous can't play music until its playback engine runs. Restart Ferrous to try again.");
    QCOMPARE(engineError->property("toolTipText").toString(), tip);
    QCOMPARE(accessibleText(engineError, QAccessible::Name), QStringLiteral("Playback engine not running"));
    QCOMPARE(accessibleText(engineError, QAccessible::Description), tip);
    showToolTipsAtOnce(label);
    QTest::mouseMove(harness.window, sceneCentre(label));
    QTRY_VERIFY(toolTip->property("visible").toBool());
    QCOMPARE(toolTip->property("text").toString(), tip);
    // A failure the backend reported says so instead, in the same words
    // (it said "Backend stopped").
    QQuickItem *stopped = harness.item(QStringLiteral("statusBarBackendStoppedLabel"));
    QVERIFY(stopped != nullptr);
    QVERIFY(!stopped->isVisible());
    harness.bridge->setProperty("backendFailure", QStringLiteral("stopped for testing"));
    QTRY_VERIFY(!label->isVisible());
    QTRY_VERIFY(stopped->isVisible());
    QCOMPARE(stopped->property("text").toString(), QStringLiteral("Playback engine stopped"));
    QTRY_VERIFY(treatedAsAnError(stopped));
    // Its tooltip says why, in the backend's words.
    QCOMPARE(engineError->property("toolTipText").toString(), QStringLiteral("stopped for testing"));
    QCOMPARE(accessibleText(engineError, QAccessible::Name), QStringLiteral("Playback engine stopped"));
    QCOMPARE(accessibleText(engineError, QAccessible::Description), QStringLiteral("stopped for testing"));
    QTest::mouseMove(harness.window, sceneCentre(stopped));
    QTRY_COMPARE(toolTip->property("text").toString(), QStringLiteral("stopped for testing"));
    QTRY_VERIFY(toolTip->property("visible").toBool());
    QVERIFY2(contrastRatio(harness.token("negative"), harness.token("chrome")) >= 3.0,
             qPrintable(describeContrast(QStringLiteral("glyph"), harness.token("negative"), harness.token("chrome"))));
}

// The stopped engine's glyph and words are one: the pointer over the
// glyph shows the tooltip with the reason, as over the words (it showed
// none over the glyph), and the error takes keyboard focus, in the status
// bar's 2 px focus ring around both, 6 px outside them, and shows the
// tooltip then too (from the keyboard it could not be read at all).
void TransportStatusTest::statusBarEngineErrorShowsItsToolTipOverItsGlyphAndFromTheKeyboard() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *engineError = harness.item(QStringLiteral("statusBarEngineError"));
    QQuickItem *glyph = harness.item(QStringLiteral("statusBarEngineErrorGlyph"));
    QQuickItem *words = harness.item(QStringLiteral("statusBarBackendStoppedLabel"));
    QQuickItem *background = harness.item(QStringLiteral("statusBarEngineErrorBackground"));
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QVERIFY(engineError && glyph && words && background && status);
    const QString reason = QStringLiteral("The playback engine stopped (exit code 101).");
    harness.bridge->setProperty("backendFailure", reason);
    QTRY_VERIFY(engineError->isVisible() && words->isVisible());
    showToolTipsAtOnce(engineError);
    QObject *tip = harness.root->findChild<QObject *>(QStringLiteral("statusBarEngineErrorToolTip"));
    QVERIFY(tip != nullptr);
    const auto toolTip = [tip, &reason]() {
        return tip->property("visible").toBool() && tip->property("text").toString() == reason;
    };

    // The pointer over the glyph.
    QTest::mouseMove(harness.window, sceneCentre(glyph));
    QTRY_VERIFY(toolTip());
    QTest::mouseMove(harness.window, QPoint(harness.window->width() / 2, 10));
    QTRY_VERIFY(!tip->property("visible").toBool());

    // From the keyboard: Tab reaches it, and its ring is around the glyph
    // and the words, inside the status bar.
    QVERIFY(engineError->activeFocusOnTab());
    QCOMPARE(evaluateOn(background, QStringLiteral("border.width")).toInt(), 0);
    engineError->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(engineError->property("visualFocus").toBool());
    QTRY_VERIFY(toolTip());
    QCOMPARE(evaluateOn(background, QStringLiteral("border.width")).toInt(), 2);
    QVERIFY(sameColor(evaluateOn(background, QStringLiteral("border.color")).value<QColor>(), harness.token("focusRing")));
    const QRectF ring = sceneRect(background);
    const QRectF inside = sceneRect(glyph).united(sceneRect(words));
    QCOMPARE(inside.left() - ring.left(), 6.0);
    QVERIFY2(ring.right() - inside.right() >= 6.0, qPrintable(describeRect(ring) + QLatin1Char(' ') + describeRect(inside)));
    QVERIFY2(inside.top() - ring.top() >= 2.0 && ring.bottom() - inside.bottom() >= 2.0,
             qPrintable(describeRect(ring) + QLatin1Char(' ') + describeRect(inside)));
    QVERIFY(within(ring, sceneRect(status).adjusted(0, 1, 0, 0)));
    QCOMPARE(ring.height(), sceneRect(harness.item(QStringLiteral("statusBarErrorsBackground"))).height());
    QCOMPARE(accessibleText(engineError, QAccessible::Description), reason);
}

void TransportStatusTest::lastFmSlotToolTipShowsOnKeyboardFocus() {
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QQuickItem *slot = harness.item(QStringLiteral("scrobbleIndicator"));
    QQuickItem *background = harness.item(QStringLiteral("scrobbleIndicatorBackground"));
    QVERIFY(slot && background);
    harness.bridge->setProperty("lastFmScrobbleThresholdMs", 115000);
    harness.bridge->setProperty("lastFmScrobbleState", 1);
    QTRY_VERIFY(slot->isVisible());
    QVERIFY(slot->activeFocusOnTab());
    QVERIFY(!toolTipShown(slot));
    showToolTipsAtOnce(slot);
    slot->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(toolTipShown(slot));
    QCOMPARE(evaluateOn(background, QStringLiteral("border.width")).toInt(), 2);
    QVERIFY(sameColor(evaluateOn(background, QStringLiteral("border.color")).value<QColor>(),
                      harness.token("focusRing")));
    // Space pauses scrobbling, not playback.
    QTest::keyClick(harness.window, Qt::Key_Space);
    QTRY_VERIFY(harness.bridge->property("lastFmScrobblingPaused").toBool());
    QCOMPARE(harness.root->property("playPauseCount").toInt(), 0);
}

void TransportStatusTest::lastFmKeyboardMenuOpensAboveTheBar_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<int>("key");
    QTest::newRow("Shift+F10") << 10.0 << int(Qt::Key_F10);
    QTest::newRow("Menu") << 10.0 << int(Qt::Key_Menu);
    QTest::newRow("Shift+F10, 24 pt") << 24.0 << int(Qt::Key_F10);
}

// The Last.fm menu opened from the keyboard is in the window, above the
// status bar and on the indicator's right edge (it opened under the bar,
// out of the window), 6 px over the bar as its tooltips are (at 4 px its
// shadow met the bar's seam). The pointer's stays a window of its own at
// the pointer.
void TransportStatusTest::lastFmKeyboardMenuOpensAboveTheBar() {
    QFETCH(qreal, pointSize);
    QFETCH(int, key);
    const ScopedApplicationFont font(pointSize);
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    // The status bar at the window's bottom, as in the app, with room over it.
    harness.window->setHeight(700);
    QTRY_COMPARE(harness.window->contentItem()->height(), 700.0);
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QQuickItem *slot = harness.item(QStringLiteral("scrobbleIndicator"));
    QObject *menu = harness.root->findChild<QObject *>(QStringLiteral("scrobbleIndicatorMenu"));
    QVERIFY(status && slot && menu);
    status->setParentItem(harness.window->contentItem());
    status->setPosition(QPointF(0, 700 - status->height()));
    harness.bridge->setProperty("lastFmScrobbleThresholdMs", 120000);
    harness.bridge->setProperty("lastFmScrobbleState", 1);
    QTRY_VERIFY(slot->isVisible());
    const auto openFromKeys = [&]() {
        slot->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(harness.window, Qt::Key(key),
                        key == Qt::Key_F10 ? Qt::ShiftModifier : Qt::NoModifier);
    };
    auto *panel = menu->property("background").value<QQuickItem *>();
    QVERIFY(panel != nullptr);
    for (int opening = 0; opening < 2; ++opening) {
        openFromKeys();
        QTRY_VERIFY(menu->property("opened").toBool());
        QCOMPARE(panel->window(), harness.window);
        QRectF at;
        QTRY_VERIFY2((at = sceneRect(panel), std::abs(at.right() - sceneRect(slot).right()) <= 1.0),
                     qPrintable(describeRect(at)));
        QVERIFY2(std::abs(sceneRect(status).top() - at.bottom() - 6) <= 0.5,
                 qPrintable(describeRect(at) + QStringLiteral(" over the bar at %1").arg(sceneRect(status).top())));
        QCOMPARE(slot->property("toolTipClearance").toInt(), 6);
        QVERIFY2(at.top() >= 0 && at.left() >= 0 && at.right() <= harness.window->width(),
                 qPrintable(describeRect(at)));
        // The keys work in it, and Escape closes it.
        QTest::keyClick(harness.window, Qt::Key_Down);
        QTRY_VERIFY(menu->property("currentIndex").toInt() >= 0);
        QTest::keyClick(harness.window, Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool());
    }
    // The pointer's, after that: a window of its own, at the pointer.
    const QPoint pressed = sceneCentre(slot);
    QTest::mouseClick(harness.window, Qt::RightButton, Qt::NoModifier, pressed);
    QTRY_VERIFY(menu->property("opened").toBool());
    QCOMPARE(menu->property("popupType").toInt(), 1); // Popup.Window
    auto *anchor = menu->property("pointAnchor").value<QQuickItem *>();
    QVERIFY(anchor != nullptr);
    QCOMPARE(menu->property("parent").value<QQuickItem *>(), anchor);
    QVERIFY(std::abs(anchor->mapToScene(QPointF()).x() - pressed.x()) <= 1.0
            && std::abs(anchor->mapToScene(QPointF()).y() - pressed.y()) <= 1.0);
    QVERIFY(QMetaObject::invokeMethod(menu, "close"));
    QTRY_VERIFY(!menu->property("visible").toBool());
}

void TransportStatusTest::issuesButtonShowsNewSeenAndOpen_data() {
    addThemeRows();
}

void TransportStatusTest::issuesButtonShowsNewSeenAndOpen() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QQuickItem *button = harness.item(QStringLiteral("statusBarErrorsButton"));
    QQuickItem *glyph = harness.item(QStringLiteral("statusBarErrorsGlyph"));
    QQuickItem *label = harness.item(QStringLiteral("statusBarErrorsLabel"));
    QQuickItem *background = harness.item(QStringLiteral("statusBarErrorsBackground"));
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QVERIFY(button && glyph && label && background && status);
    const QColor chrome = harness.token("chrome");
    QVERIFY(!button->isVisible());

    // One old issue, seen; then two new ones.
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("old")));
    QVERIFY(QMetaObject::invokeMethod(harness.errors, "markSeen"));
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("first")));
    QVERIFY(harness.reportIssue(2, 1, QStringLiteral("second")));
    QTRY_VERIFY(button->isVisible());
    QCOMPARE(label->property("text").toString(), QStringLiteral("2 new issues"));
    // The status bar's one treatment of an error: a 16 px glyph in the
    // negative colour and the words in the text colour. One of the new
    // issues is an error: its ring with a cross.
    QCOMPARE(glyph->size(), QSizeF(16, 16));
    QVERIFY(glyph->property("source").toString().endsWith(QStringLiteral("status-error.svg")));
    QCOMPARE(button->height(), 22.0);
    const QColor negative = harness.token("negative");
    QVERIFY(sameColor(glyph->property("color").value<QColor>(), negative));
    QVERIFY(sameColor(label->property("color").value<QColor>(), harness.token("text")));
    QVERIFY2(contrastRatio(negative, chrome) >= 3.0, qPrintable(describeContrast(QStringLiteral("new glyph"), negative, chrome)));
    // 6 px from the status bar's end.
    QTRY_COMPARE(sceneRect(status).right() - sceneRect(button).right(), 6.0);

    // Keyboard focus shows the tooltip, as hover does.
    showToolTipsAtOnce(button);
    button->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(toolTipShown(button));
    QCOMPARE(toolTipText(button), QStringLiteral("Show Recent Issues"));
    QCOMPARE(evaluateOn(background, QStringLiteral("border.width")).toInt(), 2);

    // Open: the same on a text-10% tint, on which the text keeps 4.5:1.
    // Space presses the focused button; it does not play or pause (#587).
    QSignalSpy requested(harness.errors, SIGNAL(historyRequested()));
    QTest::keyClick(harness.window, Qt::Key_Space);
    QTRY_COMPARE(requested.count(), 1);
    QCOMPARE(harness.root->property("playPauseCount").toInt(), 0);
    harness.root->property("statusBar").value<QObject *>()->setProperty("issuesOpen", true);
    SteppedAnimationDriver animations;
    QVERIFY(stepUntil(animations, [&] {
        return sameColor(background->property("color").value<QColor>(), withAlpha(harness.token("text"), 0.10));
    }));
    QCOMPARE(label->property("text").toString(), QStringLiteral("2 new issues"));
    const QColor onTint = drawnOver(withAlpha(harness.token("text"), 0.10), chrome);
    QVERIFY2(contrastRatio(harness.token("text"), onTint) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("issues on the tint"), harness.token("text"), onTint)));
    QVERIFY2(contrastRatio(negative, onTint) >= 3.0,
             qPrintable(describeContrast(QStringLiteral("glyph on the tint"), negative, onTint)));

    // Seen: "3 issues" in the secondary colour, without a glyph (a grey
    // ring with a cross beside the count read as "dismiss") but with the
    // chevron after it, in the same plate, 6 px
    // outside them: an inset on the left, after the group gap, and padding
    // on the right.
    QVERIFY(QMetaObject::invokeMethod(harness.errors, "markSeen"));
    harness.root->property("statusBar").value<QObject *>()->setProperty("issuesOpen", false);
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("3 issues"));
    QVERIFY(!glyph->isVisible());
    QVERIFY(label->isVisible());
    QVERIFY(sameColor(label->property("color").value<QColor>(), harness.token("textSecondary")));
    QTRY_COMPARE(sceneRect(label).left() - sceneRect(background).left(), 6.0);
    QCOMPARE(sceneRect(label).left(), sceneRect(button).left());
    QQuickItem *chevron = harness.item(QStringLiteral("statusBarErrorsChevron"));
    QVERIFY(chevron != nullptr && chevron->isVisible());
    QVERIFY(std::abs(button->width() - (label->width() + 6.0 + chevron->width() + 6.0)) <= 1.0);
    QVERIFY(std::abs(background->width() - (label->width() + 6.0 + chevron->width() + 12.0)) <= 1.0);
    QCOMPARE(button->height(), 22.0);
    QTRY_COMPARE(sceneRect(status).right() - sceneRect(button).right(), 6.0);
    QVERIFY2(contrastRatio(harness.token("textSecondary"), chrome) >= 4.5,
             qPrintable(describeContrast(QStringLiteral("seen issues"), harness.token("textSecondary"), chrome)));

    // A repeat is new again.
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("old")));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("1 new issue"));
}

void TransportStatusTest::issuesGlyphTakesTheMostSevereNewIssue_data() {
    addThemeRows();
}

// Severity is one system: the issues button's glyph is the shape of the
// most severe new issue, an error's ring with a cross or a warning's
// triangle, and red only while a new one is an error. New warnings alone
// have the triangle in the text colour, as the words "new" beside it,
// never amber or red (every new issue was a red triangle, so a scan's
// notice looked like a stopped engine). Once seen, there is no glyph. One
// issue has one severity wherever it shows: a file that ends early is a
// playback warning, and the seek bar's mark at the cut is the status bar's
// triangle in the same neutral colour (it was red, an error's colour, and
// then grey, a passive mark); a new error elsewhere turns the status bar
// red but leaves the mark its own issue's warning.
void TransportStatusTest::issuesGlyphTakesTheMostSevereNewIssue() {
    QFETCH(bool, dark);
    Harness harness;
    QVERIFY2(harness.load(breeze(dark)), qPrintable(harness.error));
    QQuickItem *button = harness.item(QStringLiteral("statusBarErrorsButton"));
    QQuickItem *glyph = harness.item(QStringLiteral("statusBarErrorsGlyph"));
    QQuickItem *label = harness.item(QStringLiteral("statusBarErrorsLabel"));
    QQuickItem *mark = harness.item(QStringLiteral("seekEndsEarlyMark"));
    QQuickItem *markGlyph = harness.item(QStringLiteral("seekEndsEarlyGlyph"));
    QVERIFY(button && glyph && label && mark && markGlyph);
    harness.bridge->setProperty("waveformPeaksPacked", fullScalePeaks());
    harness.bridge->setProperty("waveformCoverageSeconds", 137.0);
    harness.bridge->setProperty("waveformEndsEarly", true);
    const QColor chrome = harness.token("chrome");
    const auto shows = [&](const QString &file, const char *glyphToken, const char *labelToken) {
        return glyph->property("source").toString().endsWith(file)
            && sameColor(glyph->property("color").value<QColor>(), harness.token(glyphToken))
            && sameColor(label->property("color").value<QColor>(), harness.token(labelToken));
    };
    const QString error = QStringLiteral("status-error.svg");
    const QString warning = QStringLiteral("status-warning.svg");

    // Two new warnings: the triangle, not red, the words "new" in the text colour.
    QVERIFY(harness.reportIssue(2, 0, QStringLiteral("notice")));
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("ends early")));
    QTRY_VERIFY(button->isVisible());
    QCOMPARE(label->property("text").toString(), QStringLiteral("2 new issues"));
    QCOMPARE(harness.errors->property("unseenErrorCount").toInt(), 0);
    QVERIFY(shows(warning, "text", "text"));
    QVERIFY2(contrastRatio(harness.token("text"), chrome) >= 3.0,
             qPrintable(describeContrast(QStringLiteral("warning glyph"), harness.token("text"), chrome)));
    // The file that ends early: the seek bar's mark is the same warning,
    // 3:1 on the transport's chrome it stands in.
    QTRY_VERIFY(mark->isVisible());
    const QString markSource = markGlyph->property("source").toString();
    const QColor markColor = markGlyph->property("color").value<QColor>();
    QCOMPARE(markSource, glyph->property("source").toString());
    QVERIFY2(sameColor(markColor, harness.token("text")), qPrintable(markColor.name()));
    QVERIFY(sameColor(mark->property("color").value<QColor>(), harness.transportChrome()));
    QVERIFY2(contrastRatio(markColor, harness.transportChrome()) >= 3.0,
             qPrintable(describeContrast(QStringLiteral("ends-early mark"), markColor, harness.transportChrome())));

    // An error among them: its ring with a cross, red; the mark is still
    // its own issue's warning.
    QVERIFY(harness.reportIssue(1, 1, QStringLiteral("unreadable")));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("3 new issues"));
    QCOMPARE(harness.errors->property("unseenErrorCount").toInt(), 1);
    QVERIFY(shows(error, "negative", "text"));
    QCOMPARE(markGlyph->property("source").toString(), markSource);
    QVERIFY(sameColor(markGlyph->property("color").value<QColor>(), markColor));

    // Seen: no glyph, the count alone and quiet, although an error is
    // among them: a glyph means new issues.
    QVERIFY(QMetaObject::invokeMethod(harness.errors, "markSeen"));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("3 issues"));
    QCOMPARE(harness.errors->property("unseenErrorCount").toInt(), 0);
    QVERIFY(!glyph->isVisible());
    QVERIFY(sameColor(label->property("color").value<QColor>(), harness.token("textSecondary")));

    // A warning that repeats is new again, and the newest issues are
    // warnings alone: the triangle, not red, although an error is seen.
    QVERIFY(harness.reportIssue(2, 0, QStringLiteral("notice")));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("1 new issue"));
    QVERIFY(glyph->isVisible());
    QVERIFY(shows(warning, "text", "text"));

    // The error repeats: red again.
    QVERIFY(harness.reportIssue(1, 1, QStringLiteral("unreadable")));
    QTRY_COMPARE(label->property("text").toString(), QStringLiteral("2 new issues"));
    QVERIFY(shows(error, "negative", "text"));
}
// At 24 pt, nothing in the transport or the status bar clips or overlaps:
// the glyphs and buttons grow with the font, the band with them, and the
// status bar is as tall as its text and the room above and below it, which
// grows with the font too: a fixed 8 px left the descenders of a 24 pt line
// 2 or 3 px from the window's bottom edge.
void TransportStatusTest::transportAndStatusBarGrowWithALargeFont() {
    const ScopedApplicationFont font(24);
    Harness harness;
    QVERIFY2(harness.load(), qPrintable(harness.error));
    QCOMPARE(harness.tokens->property("basePointSize").toReal(), 24.0);

    // What is drawn at a size at the default 10 pt font, grown with the
    // font, on whole pixels.
    const auto grown = [](qreal size) { return std::round(size * 24.0 / 10.0); };

    // The transport: the glyphs grown from the default font's, each inside
    // its button, the buttons side by side inside the band.
    QQuickItem *transport = harness.item(QStringLiteral("transportBar"));
    QVERIFY(transport != nullptr);
    const QRectF band = sceneRect(transport);
    const QStringList names{QStringLiteral("previous"), QStringLiteral("playPause"), QStringLiteral("stop"),
                            QStringLiteral("next")};
    const QList<int> glyphs{int(grown(16)), int(grown(20)), int(grown(16)), int(grown(16))};
    qreal previousRight = band.left();
    qreal buttonSize = 0;
    for (int i = 0; i < names.size(); ++i) {
        QQuickItem *button = harness.item(QStringLiteral("transportButton_") + names[i]);
        QVERIFY2(button != nullptr, qPrintable(names[i]));
        QCOMPARE(button->property("glyphSize").toInt(), glyphs[i]);
        const QRectF rect = sceneRect(button);
        buttonSize = rect.height();
        QVERIFY2(rect.width() >= glyphs[i] && rect.height() >= glyphs[i], qPrintable(names[i]));
        QVERIFY2(within(rect, band), qPrintable(names[i] + QLatin1Char(' ') + describeRect(rect)));
        QVERIFY2(rect.left() >= previousRight, qPrintable(names[i]));
        previousRight = rect.right();
    }
    // The row is the buttons' and 8 px above and below them, 76 px, and
    // holds the seek bar's focus ring as clear of the seam as the buttons'
    // rings, 5 px (with a 5 px ring and 5 px under it, it was 82 px; 3 px
    // clear, it came nearer the menu titles than the buttons' rings did).
    // Without a menu bar's row to
    // borrow, the band grows by the lane alone, with no room under the row.
    QCOMPARE(buttonSize, 60.0);
    QCOMPARE(transport->property("rowHeight").toReal(), 76.0);
    QCOMPARE(band.height(), 76.0 + transport->property("laneGrowth").toReal());
    QQuickItem *seekBar = harness.item(QStringLiteral("seekSlider"));
    QVERIFY(seekBar != nullptr);
    QCOMPARE(band.bottom() - (sceneRect(seekBar).bottom() + seekBar->property("focusRingOutset").toReal()), 5.0);
    for (const QString &name : {QStringLiteral("seekSlider"), QStringLiteral("transportTimePosition"),
                                QStringLiteral("transportTimeLength"), QStringLiteral("muteButton"),
                                QStringLiteral("volumeSlider")}) {
        QQuickItem *item = harness.item(name);
        QVERIFY2(item != nullptr, qPrintable(name));
        QVERIFY2(within(sceneRect(item), band), qPrintable(name + QLatin1Char(' ') + describeRect(sceneRect(item))));
    }
    // The seek waveform and the volume's thumb and groove grow as the glyphs
    // do (they stayed 24 and 12 px beside 48 px glyphs), the waveform up to
    // 6 px less than the buttons, which leaves its ring their clearance,
    // the seek bar 2 px past the waveform on either side, and both inside
    // the band.
    QQuickItem *waveform = harness.item(QStringLiteral("seekWaveform"));
    QQuickItem *seek = harness.item(QStringLiteral("seekSlider"));
    QQuickItem *thumb = harness.item(QStringLiteral("volumeThumb"));
    QQuickItem *groove = harness.item(QStringLiteral("volumeGroove"));
    QVERIFY(waveform && seek && thumb && groove);
    QCOMPARE(waveform->height(), std::min(grown(24), buttonSize - 6));
    QCOMPARE(waveform->height(), 54.0);
    QCOMPARE(seek->height(), waveform->height() + 4);
    QCOMPARE(sceneRect(waveform).center().y(), sceneRect(seek).center().y());
    QCOMPARE(thumb->size(), QSizeF(grown(12), grown(12)));
    QCOMPARE(groove->height(), grown(3));
    QVERIFY(std::abs(sceneRect(thumb).center().y() - sceneRect(groove).center().y()) <= 0.5);
    for (QQuickItem *item : {waveform, thumb}) {
        QVERIFY2(within(sceneRect(item), band), qPrintable(item->objectName() + QLatin1Char(' ') + describeRect(sceneRect(item))));
    }
    QVERIFY(sceneRect(harness.item(QStringLiteral("seekSlider"))).left() >= previousRight);
    QVERIFY(sceneRect(harness.item(QStringLiteral("muteButton"))).left()
            >= sceneRect(harness.item(QStringLiteral("transportTime"))).right());

    // The status bar: its text and glyphs within the bar under the seam,
    // and centred in it.
    harness.bridge->setProperty("lastFmScrobbleThresholdMs", 115000);
    harness.bridge->setProperty("lastFmScrobbleState", 5);
    harness.bridge->setProperty("lastFmPendingScrobbleCount", 3);
    QVERIFY(harness.reportIssue(1, 0, QStringLiteral("first")));
    QQuickItem *status = harness.item(QStringLiteral("statusBar"));
    QQuickItem *label = harness.item(QStringLiteral("statusBarPlaybackStateLabel"));
    QQuickItem *slot = harness.item(QStringLiteral("scrobbleIndicator"));
    QQuickItem *issues = harness.item(QStringLiteral("statusBarErrorsButton"));
    QVERIFY(status && label && slot && issues);
    QTRY_VERIFY(slot->isVisible() && issues->isVisible());
    // Once the bar has laid out the slot and the issues it shows again.
    QTRY_VERIFY(std::abs(sceneRect(slot).center().y() - sceneRect(status).adjusted(0, 1, 0, 0).center().y()) <= 1.0
                && sceneRect(slot).right() < sceneRect(issues).left());
    const QRectF statusRect = sceneRect(status);
    const QRectF bar = statusRect.adjusted(0, 1, 0, 0);
    QVERIFY2(bar.height() >= label->height() + 7,
             qPrintable(QStringLiteral("%1 for a %2 px line").arg(bar.height()).arg(label->height())));
    const qreal padding = grown(4);
    const QRectF line = sceneRect(label);
    QVERIFY2(line.top() - bar.top() >= padding - 1.0 && bar.bottom() - line.bottom() >= padding - 1.0,
             qPrintable(describeRect(line) + QStringLiteral(" in ") + describeRect(bar)));
    for (const QString &name : {QStringLiteral("statusBarPlaybackGlyph"), QStringLiteral("statusBarPlaybackStateLabel"),
                                QStringLiteral("scrobbleIndicator"), QStringLiteral("scrobbleIndicatorLabel"),
                                QStringLiteral("scrobbleIndicatorBox"), QStringLiteral("statusBarErrorsButton"),
                                QStringLiteral("statusBarErrorsLabel")}) {
        QQuickItem *item = harness.item(name);
        QVERIFY2(item != nullptr && item->isVisible(), qPrintable(name));
        const QRectF rect = sceneRect(item);
        QVERIFY2(within(rect, bar), qPrintable(name + QLatin1Char(' ') + describeRect(rect)));
        QVERIFY2(std::abs(rect.center().y() - bar.center().y()) <= 1.0, qPrintable(name + QLatin1Char(' ') + describeRect(rect) + QLatin1Char(' ') + describeRect(bar)));
    }
    // The glyphs grow with the font as the transport's do: the state's
    // 11 px and the issues' 16 px.
    QCOMPARE(harness.item(QStringLiteral("statusBarPlaybackGlyph"))->size(), QSizeF(grown(11), grown(11)));
    QCOMPARE(harness.item(QStringLiteral("statusBarErrorsGlyph"))->size(), QSizeF(grown(16), grown(16)));
    // The format group's words, each whole and within the bar.
    QQuickItem *format = harness.item(QStringLiteral("statusBarFormat"));
    QVERIFY(format != nullptr);
    QCOMPARE(format->property("text").toString(), QStringLiteral("FLAC · 16-bit / 44.1 kHz · Stereo · 557 kbps"));
    QVERIFY(within(sceneRect(format), bar));
    // The Last.fm label's words inside the slot's background.
    QVERIFY(within(sceneRect(harness.item(QStringLiteral("scrobbleIndicatorLabel"))), sceneRect(slot)));
    QVERIFY(within(sceneRect(harness.item(QStringLiteral("statusBarErrorsLabel"))), sceneRect(issues)));
}




int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    disableGpuShaderCaches();
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("KDE_KIRIGAMI_TABLET_MODE", "0");
    // Accessible interfaces exist while assistive technology is active.
    qputenv("QT_LINUX_ACCESSIBILITY_ALWAYS_ON", "1");
    // The basic render loop, whatever the environment asks for: the threaded
    // one installs an animation driver of its own for the GUI thread, and Qt
    // then takes no SteppedAnimationDriver.
    qputenv("QSG_RENDER_LOOP", "basic");
    // The app's controls style and Breeze icons, whatever the desktop the
    // tests run in; TestSessionIsolation.h.
    isolateFromDesktopSessionWithAppLook();
    // Settings, data and caches of the test's own: no developer's icon
    // theme, colours or caches reach the tests.
    QTemporaryDir fixtures;
    if (!fixtures.isValid()) {
        return 1;
    }
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("config"))));
    qputenv("XDG_CONFIG_DIRS", QFile::encodeName(fixtures.filePath(QStringLiteral("config-dirs"))));
    qputenv("XDG_DATA_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("data"))));
    qputenv("XDG_CACHE_HOME", QFile::encodeName(fixtures.filePath(QStringLiteral("cache"))));
    // English digit grouping for the counts: "1,204".
    qputenv("LANGUAGE", "en_US");
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    QAccessible::setActive(true);
    FerrousLocalization::registerQmlTypes();
    qmlRegisterType<WaveformItem>("FerrousUi", 1, 0, "WaveformItem");
    InputModality::registerQmlTypes();
    StandardKeys::registerQmlTypes();
    TransportStatusTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_transport_status.moc"
