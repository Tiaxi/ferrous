// SPDX-License-Identifier: GPL-3.0-or-later

// The design tokens of UiPalette and the shared components that the main
// window, the visualization and the dialogs are built from (#373): the row
// background, the region header, the plot plate and the plot tool button.

#include <QAccessible>
#include <QApplication>
#include <QColor>
#include <QImage>
#include <QMutex>
#include <QMutexLocker>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QStandardPaths>
#include <QQuickWindow>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>

#include "TestColor.h"
#include "TestMainWindow.h"
#include "TestMessages.h"
#include "TestMotion.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"

namespace {

// The colours of a Breeze scheme that UiPalette reads, from Breeze's
// .colors files: the window and view backgrounds, the text, the inactive
// text, the selection and the negative text.
struct Scheme {
    QString window;
    QString view;
    QString text;
    QString inactiveText;
    QString highlight;
    QString negative;
};

const Scheme kBreezeDark{QStringLiteral("#202326"), QStringLiteral("#141618"), QStringLiteral("#fcfcfc"),
                         QStringLiteral("#a1a9b1"), QStringLiteral("#3daee9"), QStringLiteral("#da4453")};
const Scheme kBreezeLight{QStringLiteral("#eff0f1"), QStringLiteral("#ffffff"), QStringLiteral("#232629"),
                          QStringLiteral("#707d8a"), QStringLiteral("#3daee9"), QStringLiteral("#da4453")};

// A window in `scheme`, with a UiPalette `tokens` and `items` in a themed
// item that fills it.
QByteArray themedWindowQml(const Scheme &scheme, const QString &items) {
    return QStringLiteral(R"QML(
import QtQuick 2.15
import QtQuick.Controls 2.15
import org.kde.kirigami 2.20 as Kirigami
import "components" as Components

ApplicationWindow {
    id: window
    width: 480
    height: 320
    visible: true
    palette.window: "%1"
    palette.base: "%2"
    palette.text: "%3"
    palette.windowText: "%3"
    property alias tokens: tokens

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

        %7
    }
}
)QML")
        .arg(scheme.window, scheme.view, scheme.text, scheme.inactiveText, scheme.highlight, scheme.negative,
             items)
        .toUtf8();
}

QString formatErrors(const QList<QQmlError> &errors) {
    QStringList lines;
    for (const QQmlError &error : errors) {
        lines << error.toString();
    }
    return lines.join(QLatin1Char('\n'));
}

std::unique_ptr<QObject> createWindow(QQmlEngine &engine, const QByteArray &qml, QString *errorText) {
    QQmlComponent component(&engine);
    component.setData(qml, QUrl::fromLocalFile(QStringLiteral(FERROUS_UI_SOURCE_DIR "/qml/FoundationsHarness.qml")));
    std::unique_ptr<QObject> object(component.create());
    if (!object) {
        *errorText = formatErrors(component.errors());
    }
    return object;
}

QColor colorOf(const QObject *object, const char *name) {
    return object->property(name).value<QColor>();
}

QColor fromHex(const QString &hex) {
    return QColor::fromString(hex);
}

// An opaque colour in CIELAB, under D65.
std::array<double, 3> labOf(const QColor &color) {
    const auto linear = [](double channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    const double r = linear(color.redF());
    const double g = linear(color.greenF());
    const double b = linear(color.blueF());
    const double x = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047;
    const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    const double z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883;
    const auto f = [](double t) {
        return t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0;
    };
    return std::array<double, 3>{116.0 * f(y) - 16.0, 500.0 * (f(x) - f(y)), 200.0 * (f(y) - f(z))};
}

// The CIE76 distance of two opaque colours in CIELAB.
double labDistance(const QColor &a, const QColor &b) {
    const std::array<double, 3> la = labOf(a);
    const std::array<double, 3> lb = labOf(b);
    return std::hypot(la[0] - lb[0], la[1] - lb[1], la[2] - lb[2]);
}

// The CIELAB chroma of an opaque colour: 0 for a neutral grey.
double labChroma(const QColor &color) {
    const std::array<double, 3> lab = labOf(color);
    return std::hypot(lab[1], lab[2]);
}

QQuickItem *itemNamed(QObject *root, const QString &name) {
    return root->findChild<QQuickItem *>(name);
}

// The named child of `item`'s subtree.
QQuickItem *childNamed(QQuickItem *item, const QString &name) {
    return item->findChild<QQuickItem *>(name);
}

// The plot tool button tests' icon, found by name as the app's Breeze icons
// are, and drawn like them: an SVG whose shape takes the text colour of
// the colour scheme, which KDE's icon loader replaces with the colour asked
// for. It is a 10 px square in the middle of 16 px, in hicolor, which every
// icon theme falls back to, under a data directory of the test's own; the
// middle of the square is the glyph colour whatever the icon theme.
bool installIconFixture(const QString &dataDirectory) {
    const QDir icons(dataDirectory);
    if (!icons.mkpath(QStringLiteral("icons/hicolor/16x16/actions"))) {
        return false;
    }
    QFile icon(icons.filePath(QStringLiteral("icons/hicolor/16x16/actions/ferrous-fixture-square.svg")));
    if (!icon.open(QIODevice::WriteOnly)) {
        return false;
    }
    icon.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\" viewBox=\"0 0 16 16\">\n"
               "<style type=\"text/css\" id=\"current-color-scheme\">"
               ".ColorScheme-Text { color: #232629; }</style>\n"
               "<rect x=\"3\" y=\"3\" width=\"10\" height=\"10\" class=\"ColorScheme-Text\""
               " style=\"fill:currentColor\"/>\n"
               "</svg>\n");
    icon.close();
    const QByteArray dataDirs = qgetenv("XDG_DATA_DIRS");
    qputenv("XDG_DATA_DIRS", QFile::encodeName(dataDirectory) + ':'
                                 + (dataDirs.isEmpty() ? QByteArray("/usr/local/share:/usr/share") : dataDirs));
    return true;
}

// The device pixels per logical pixel of a window grab. A grab under a
// scale factor (QT_SCALE_FACTOR) is larger than the window but can report a
// device pixel ratio of 1, so the scale comes from the sizes.
qreal grabScale(const QImage &image, const QQuickWindow *window) {
    return window->width() > 0 ? static_cast<qreal>(image.width()) / window->width() : 1.0;
}

QColor pixelAt(const QImage &image, const QPointF &point) {
    return image.pixelColor(static_cast<int>(std::floor(point.x())), static_cast<int>(std::floor(point.y())));
}

} // namespace

class UiFoundationsTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();
    void drawsOffscreenUnlessAPlatformIsChosen();
    void tokensFollowTheBreezeColours_data();
    void tokensFollowTheBreezeColours();
    void tokensMeetTheirContrast_data();
    void tokensMeetTheirContrast();
    void plotColorsFollowThePlot_data();
    void viewerWaveformIsDarkInEitherTheme();
    void plotColorsFollowThePlot();
    void plotGuideReadsOnTheFloor_data();
    void plotGuideReadsOnTheFloor();
    void listRowHoverStandsOutAndApart_data();
    void listRowHoverStandsOutAndApart();
    void selectionOutweighsRowHover_data();
    void selectionOutweighsRowHover();
    void rowStatesStepApartInWeight_data();
    void rowStatesStepApartInWeight();
    void hoverAndPressedTintsOnAnotherBackground_data();
    void hoverAndPressedTintsOnAnotherBackground();
    void selectedQueueRowAnswersHover_data();
    void selectedQueueRowAnswersHover();
    void pressedQueueRowIntensifiesItsSelection_data();
    void pressedQueueRowIntensifiesItsSelection();
    void selectedRowsKeepABoundary_data();
    void selectedRowsKeepABoundary();
    void unreadableMarkReadsOnEveryRowBackground_data();
    void unreadableMarkReadsOnEveryRowBackground();
    void playNextPlaceReadsBesideTheRowNumber_data();
    void playNextPlaceReadsBesideTheRowNumber();
    void rowBackgroundShowsEachState_data();
    void rowBackgroundShowsEachState();
    void rowBackgroundKeepsTheFocusedRowsTintFlush();
    void regionHeaderLaysOutNameTotalsAndHairline();
    void regionHeaderGivesUpTheTotalsBeforeTheName_data();
    void regionHeaderGivesUpTheTotalsBeforeTheName();
    void compactRegionHeaderShowsItsCompactTotals();
    void plotPlateLabelHasAnEdgeOutside();
    void plotPlateLabelHoldsItsLine_data();
    void plotPlateLabelHoldsItsLine();
    void smallControlsScaleWithALargeFont_data();
    void smallControlsScaleWithALargeFont();
    void plotSegmentHoverIsAnOutlineNotTheChosenFill_data();
    void plotSegmentHoverIsAnOutlineNotTheChosenFill();
    void viewerToolButtonHoverReadsOnThePlot_data();
    void viewerToolButtonHoverReadsOnThePlot();
    void viewerToolButtonShowsAKeyPressAtOnce_data();
    void viewerToolButtonShowsAKeyPressAtOnce();
    void waveformLaneSeamReadsOnWhite_data();
    void waveformLaneSeamReadsOnWhite();
    void modeSwitchWaveformGlyphFillsWholePixels_data();
    void modeSwitchWaveformGlyphFillsWholePixels();
    void modeSwitchSpectrogramGlyphFillsWholePixels_data();
    void modeSwitchSpectrogramGlyphFillsWholePixels();
    void modeSwitchLargeGlyphsLeaveRoomAround_data();
    void modeSwitchLargeGlyphsLeaveRoomAround();
    void viewerToolButtonCheckedToggleAnswersHover_data();
    void viewerToolButtonCheckedToggleAnswersHover();
    void viewerToolButtonCheckedIsAFillAStepPastHover_data();
    void viewerToolButtonCheckedIsAFillAStepPastHover();
    void viewerToolButtonShowsPressAndFocusOnACheckedToggle_data();
    void viewerToolButtonShowsPressAndFocusOnACheckedToggle();
    void plotToolButtonDrawsCheckedAndFocusApart_data();
    void plotToolButtonDrawsCheckedAndFocusApart();
    void plotToolButtonIsAnAccessibleCheckableButton();
    void activeSelectionIsUnmistakableInDark_data();
    void activeSelectionIsUnmistakableInDark();
    void selectedRowTextsNeverReadUnderTheirFigures_data();
    void selectedRowTextsNeverReadUnderTheirFigures();
};

void UiFoundationsTest::initTestCase() {
    startCapturingMessages();
    QVERIFY2(!QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                     QStringLiteral("icons/breeze/index.theme"))
                  .isEmpty(),
             "The Breeze icon theme is missing: install breeze-icon-theme (docs/INSTALL.md)");
}

void UiFoundationsTest::cleanup() {
    const QStringList list = takeCapturedMessages();
    QVERIFY2(list.isEmpty(), qPrintable(list.join(QLatin1Char('\n'))));
}

void UiFoundationsTest::drawsOffscreenUnlessAPlatformIsChosen() {
    verifyOffscreenPlatformByDefault();
}

void UiFoundationsTest::tokensFollowTheBreezeColours_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// The tokens are mixed from the theme, and Breeze produces the colours of
// the design within rounding.
void UiFoundationsTest::tokensFollowTheBreezeColours() {
    QFETCH(bool, dark);
    const Scheme &scheme = dark ? kBreezeDark : kBreezeLight;
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(scheme, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);
    QCOMPARE(tokens->property("themeIsDark").toBool(), dark);

    struct Expected {
        const char *token;
        QString darkHex;
        QString lightHex;
    };
    const QList<Expected> expected{
        {"chrome", QStringLiteral("#202326"), QStringLiteral("#eff0f1")},
        {"view", QStringLiteral("#141618"), QStringLiteral("#ffffff")},
        {"text", QStringLiteral("#fcfcfc"), QStringLiteral("#232629")},
        {"textSecondary", QStringLiteral("#aeb7bd"), QStringLiteral("#4f5a63")},
        // Lightened or darkened from the mix to be 4.6:1 on a hovered row.
        {"textTertiary", QStringLiteral("#91989f"), QStringLiteral("#59626d")},
        // Light: darkened from #5a5c5e to be 4.5:1 on a selected queue row
        // under the pointer.
        {"textColumn", QStringLiteral("#c5c5c6"), QStringLiteral("#535557")},
        // The theme's placeholder colour, darkened on light to be 4.6:1 on
        // the view, which Breeze Light's 4.2:1 was not.
        {"placeholderText", QStringLiteral("#a1a9b1"), QStringLiteral("#697582")},
        {"seam", QStringLiteral("#383b40"), QStringLiteral("#d6d9dc")},
        {"hairline", QStringLiteral("#26292c"), QStringLiteral("#ebedef")},
        {"chromeLine", QStringLiteral("#383b40"), QStringLiteral("#c9cdd1")},
        // Light: 43 %, 1.47:1 on the view, a step past the inactive
        // selection, which is a step past a hovered row.
        {"selection", QStringLiteral("#21475b"), QStringLiteral("#acdcf6")},
        {"focusRing", QStringLiteral("#6cc5f2"), QStringLiteral("#1a74a8")},
        {"link", QStringLiteral("#3daee9"), QStringLiteral("#1b73a1")},
        {"negative", QStringLiteral("#ed5a6a"), QStringLiteral("#c4293b")},
        {"wave", QStringLiteral("#b9e1f5"), QStringLiteral("#2c566c")},
        // Light: the map's amber made 4.5:1 on the view and a hovered row;
        // the selection takes nowSelected (darkened for it too, every
        // playing row on white read brown, #7c4600).
        {"now", QStringLiteral("#f2b035"), QStringLiteral("#905200")},
        // Light: darkened to be 4.5:1 on the selection, and on a selected
        // row under the pointer.
        {"nowSelected", QStringLiteral("#f4b94d"), QStringLiteral("#7c4600")},
    };
    for (const Expected &entry : expected) {
        const QColor actual = colorOf(tokens, entry.token);
        const QColor wanted = fromHex(dark ? entry.darkHex : entry.lightHex);
        QVERIFY2(actual.alphaF() == 1.0f, entry.token);
        QVERIFY2(channelDistance(actual, wanted) <= 2,
                 qPrintable(QStringLiteral("%1 is %2, not %3")
                                .arg(QLatin1String(entry.token), actual.name(), wanted.name())));
    }

    // The tokens given as a mix rather than as a colour.
    const QColor text = fromHex(scheme.text);
    const QColor view = fromHex(scheme.view);
    const QColor accent = fromHex(scheme.highlight);
    const QColor hover = colorOf(tokens, "hover");
    QCOMPARE(channelDistance(hover, text), 0);
    // The hover tint: the least of the text, in whole percent, that is
    // 1.3:1 on the view.
    QVERIFY2(std::abs(hover.alphaF() - (dark ? 0.10 : 0.14)) < 0.002, qPrintable(QString::number(hover.alphaF())));
    QVERIFY(contrastRatio(drawnOver(hover, view), view) >= 1.3);
    QColor lighterHover = hover;
    lighterHover.setAlphaF(hover.alphaF() - 0.01f);
    QVERIFY(contrastRatio(drawnOver(lighterHover, view), view) < 1.3);
    QVERIFY(sameColor(colorOf(tokens, "hoveredRow"), drawnOver(colorOf(tokens, "rowHover"), view)));
    // The inactive selection: the view mixed with the accent, at 60 % of
    // that mix's saturation and the same luminance.
    {
        const QColor mix = mixed(view, accent, dark ? 0.25 : 0.33);
        const QColor inactive = colorOf(tokens, "selectionInactive");
        QVERIFY2(std::abs(relativeLuminance(inactive) - relativeLuminance(mix)) <= 0.002,
                 qPrintable(inactive.name() + QStringLiteral(" vs ") + mix.name()));
        QVERIFY2(std::abs(inactive.hslSaturationF() - 0.6 * mix.hslSaturationF()) <= 0.02,
                 qPrintable(QStringLiteral("%1 %2 vs %3 %4").arg(inactive.name()).arg(inactive.hslSaturationF())
                                .arg(mix.name()).arg(mix.hslSaturationF())));
        QVERIFY(std::abs(inactive.hslHueF() - mix.hslHueF()) <= 0.01);
        QVERIFY2(channelDistance(inactive, QColor(dark ? QStringLiteral("#293b45") : QStringLiteral("#cde2ed"))) <= 2,
                 qPrintable(inactive.name()));
    }
    const QColor dim = colorOf(tokens, "dim");
    QCOMPARE(channelDistance(dim, QColor(Qt::black)), 0);
    QVERIFY(std::abs(dim.alphaF() - (dark ? 0.65 : 0.25)) < 0.002);

    // Tertiary text steps up to the selected row's own on a selected row.
    QVariant stepped;
    QVERIFY(QMetaObject::invokeMethod(tokens, "textTertiaryOn", Q_RETURN_ARG(QVariant, stepped),
                                      Q_ARG(QVariant, QVariant(true)), Q_ARG(QVariant, QVariant(false))));
    QCOMPARE(stepped.value<QColor>(), colorOf(tokens, "textTertiarySelected"));
    QVariant plain;
    QVERIFY(QMetaObject::invokeMethod(tokens, "textTertiaryOn", Q_RETURN_ARG(QVariant, plain),
                                      Q_ARG(QVariant, QVariant(false)), Q_ARG(QVariant, QVariant(false))));
    QCOMPARE(plain.value<QColor>(), colorOf(tokens, "textTertiary"));

    // The old names keep their colours until their users move.
    QVERIFY2(sameColor(colorOf(tokens, "uiTextColor"), text), qPrintable(colorOf(tokens, "uiTextColor").name(QColor::HexArgb) + QStringLiteral(" vs ") + text.name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(tokens, "uiSurfaceRaisedColor"), view), qPrintable(colorOf(tokens, "uiSurfaceRaisedColor").name(QColor::HexArgb) + QStringLiteral(" vs ") + view.name(QColor::HexArgb)));
}

void UiFoundationsTest::tokensMeetTheirContrast_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<double>("secondaryRatio");
    QTest::addColumn<bool>("secondaryOnChrome");
    QTest::addColumn<double>("tertiaryRatio");
    // The ratios the design lists, on the backgrounds it measured them on.
    QTest::newRow("breeze dark") << true << 7.75 << true << 6.2;
    QTest::newRow("breeze light") << false << 7.1 << false << 6.2;
}

// Text is at least 4.5:1 and graphics 3:1 wherever the design puts them.
void UiFoundationsTest::tokensMeetTheirContrast() {
    QFETCH(bool, dark);
    QFETCH(double, secondaryRatio);
    QFETCH(bool, secondaryOnChrome);
    QFETCH(double, tertiaryRatio);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);

    const QColor view = colorOf(tokens, "view");
    const QColor chrome = colorOf(tokens, "chrome");
    const QColor selection = colorOf(tokens, "selection");
    const QColor selectionInactive = colorOf(tokens, "selectionInactive");
    const QColor hovered = drawnOver(colorOf(tokens, "hover"), view);
    const QColor secondary = colorOf(tokens, "textSecondary");
    const QColor tertiary = colorOf(tokens, "textTertiary");

    // The ratios the design lists.
    const QColor secondaryBackground = secondaryOnChrome ? chrome : view;
    QVERIFY2(std::abs(contrastRatio(secondary, secondaryBackground) - secondaryRatio) <= 0.15,
             qPrintable(describeContrast(QStringLiteral("secondary"), secondary, secondaryBackground)));
    QVERIFY2(std::abs(contrastRatio(tertiary, view) - tertiaryRatio) <= 0.15,
             qPrintable(describeContrast(QStringLiteral("tertiary"), tertiary, view)));

    struct Pair {
        QString what;
        QColor foreground;
        QColor background;
        double minimum;
    };
    const QList<Pair> pairs{
        {QStringLiteral("text on view"), colorOf(tokens, "text"), view, 4.5},
        {QStringLiteral("text on chrome"), colorOf(tokens, "text"), chrome, 4.5},
        {QStringLiteral("secondary on view"), secondary, view, 4.5},
        {QStringLiteral("secondary on chrome"), secondary, chrome, 4.5},
        {QStringLiteral("secondary on a hovered row"), secondary, hovered, 4.5},
        {QStringLiteral("secondary on the selection"), secondary, selection, 4.5},
        {QStringLiteral("secondary on the inactive selection"), secondary, selectionInactive, 4.5},
        {QStringLiteral("tertiary on chrome"), tertiary, chrome, 4.5},
        // A margin over 4.5:1 on the view and a hovered row, so rendering
        // cannot tip the row numbers under it.
        {QStringLiteral("tertiary on view"), tertiary, view, 4.6},
        {QStringLiteral("tertiary on a hovered row"), tertiary, hovered, 4.6},
        {QStringLiteral("column text on view"), colorOf(tokens, "textColumn"), view, 4.5},
        // A field's placeholder carries what saving does ("Multiple
        // values"), so it reads as text, with the margin tertiary has.
        {QStringLiteral("placeholder on view"), colorOf(tokens, "placeholderText"), view, 4.6},
        {QStringLiteral("column text on the selection"), colorOf(tokens, "textColumn"), selection, 4.5},
        {QStringLiteral("text on the selection"), colorOf(tokens, "text"), selection, 4.5},
        {QStringLiteral("playing title on view"), colorOf(tokens, "now"), view, 4.5},
        {QStringLiteral("playing title on a hovered row"), colorOf(tokens, "now"), hovered, 4.5},
        {QStringLiteral("playing title on the selection"), colorOf(tokens, "nowSelected"), selection, 4.5},
        {QStringLiteral("playing title on the inactive selection"), colorOf(tokens, "nowSelected"),
         selectionInactive, 4.5},
        {QStringLiteral("link on view"), colorOf(tokens, "link"), view, 4.5},
        // The dialogs' links: About, About KDE and Recent Issues.
        {QStringLiteral("link on chrome"), colorOf(tokens, "link"), chrome, 4.5},
        {QStringLiteral("negative on view"), colorOf(tokens, "negative"), view, 4.5},
        {QStringLiteral("negative on chrome"), colorOf(tokens, "negative"), chrome, 4.5},
        {QStringLiteral("focus ring on the selection"), colorOf(tokens, "focusRing"), selection, 3.0},
        {QStringLiteral("focus ring on view"), colorOf(tokens, "focusRing"), view, 3.0},
    };
    for (const Pair &pair : pairs) {
        QVERIFY2(contrastRatio(pair.foreground, pair.background) >= pair.minimum,
                 qPrintable(describeContrast(pair.what, pair.foreground, pair.background)));
    }

    // The paused amber name of a collapsed tree row that holds the playing
    // track is at least 70% and 4.5:1 on every background a row can have,
    // hovered too, as the queue's amber title is: `now` on an unselected
    // row, `nowSelected` on a selected one.
    struct PausedName {
        const char *token;
        const char *opacity;
        QList<QColor> backgrounds;
    };
    const PausedName pausedNames[] = {
        {"now", "nowPausedOpacity", {view, hovered, drawnOver(colorOf(tokens, "hover"), view)}},
        {"nowSelected",
         "nowSelectedPausedOpacity",
         {selection, selectionInactive, colorOf(tokens, "selectionHovered"),
          colorOf(tokens, "selectionInactiveHovered")}},
    };
    for (const auto &[token, opacityName, backgrounds] : pausedNames) {
        const double pausedOpacity = tokens->property(opacityName).toDouble();
        QVERIFY2(pausedOpacity >= 0.7 && pausedOpacity <= 1.0,
                 qPrintable(QStringLiteral("%1 %2").arg(QLatin1String(opacityName)).arg(pausedOpacity)));
        for (const QColor &background : backgrounds) {
            QColor name = colorOf(tokens, token);
            name.setAlphaF(static_cast<float>(pausedOpacity));
            const QColor drawn = drawnOver(name, background);
            QVERIFY2(contrastRatio(drawn, background) >= 4.5,
                     qPrintable(describeContrast(QStringLiteral("the tree's paused %1 name").arg(QLatin1String(token)),
                                                 drawn, background)));
        }
    }

    // A hovered row stands out from the view at 1.3:1, yet is nearer to it
    // than a selected row is, in lightness and hue together.
    QVERIFY2(contrastRatio(hovered, view) >= 1.3, qPrintable(describeContrast(QStringLiteral("hover tint"), hovered, view)));
    QVERIFY2(labDistance(hovered, view) < 0.9 * labDistance(selection, view),
             qPrintable(QStringLiteral("hover %1 is %2 from the view, selection %3 is %4")
                            .arg(hovered.name())
                            .arg(labDistance(hovered, view))
                            .arg(selection.name())
                            .arg(labDistance(selection, view))));
}

// The viewers' waveform is a media surface, dark in both themes, as the
// spectrogram and album art viewers are: in a light theme the waveform
// viewer was some 72 % white over the whole screen, and switching it to the
// spectrogram flipped the screen from white to black. In a dark theme it is
// the pane's own set; in a light one Breeze Dark's, every colour of it as a
// dark theme draws it (the two kept equal here, so neither drifts). The
// main pane's waveform still follows the theme.
void UiFoundationsTest::viewerWaveformIsDarkInEitherTheme() {
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> darkRoot = createWindow(engine, themedWindowQml(kBreezeDark, QString()), &errorText);
    QVERIFY2(darkRoot != nullptr, qPrintable(errorText));
    const std::unique_ptr<QObject> lightRoot =
        createWindow(engine, themedWindowQml(kBreezeLight, QString()), &errorText);
    QVERIFY2(lightRoot != nullptr, qPrintable(errorText));
    QObject *dark = darkRoot->property("tokens").value<QObject *>();
    QObject *light = lightRoot->property("tokens").value<QObject *>();
    QVERIFY(dark != nullptr && light != nullptr);
    QVERIFY(dark->property("themeIsDark").toBool() && !light->property("themeIsDark").toBool());
    const auto set = [](QObject *tokens, const char *name) { return tokens->property(name).value<QObject *>(); };
    const auto plotColorsFor = [](QObject *tokens, int mode, bool inViewer) {
        QVariant chosen;
        const bool called =
            QMetaObject::invokeMethod(tokens, inViewer ? "viewerPlotColors" : "plotColors",
                                      Q_RETURN_ARG(QVariant, chosen), Q_ARG(QVariant, mode));
        return called ? chosen.value<QObject *>() : nullptr;
    };
    const auto floorFor = [](QObject *tokens, int mode, bool inViewer) {
        QVariant floor;
        const bool called =
            QMetaObject::invokeMethod(tokens, inViewer ? "viewerFloor" : "visualizationFloor",
                                      Q_RETURN_ARG(QVariant, floor), Q_ARG(QVariant, mode), Q_ARG(QVariant, true));
        return called ? floor.value<QColor>() : QColor();
    };
    // Every colour of two plot sets, the same within rounding.
    const auto sameSet = [](QObject *a, QObject *b) -> QString {
        const QMetaObject *meta = a->metaObject();
        int compared = 0;
        for (int i = meta->propertyOffset(); i < meta->propertyCount(); ++i) {
            const QMetaProperty property = meta->property(i);
            if (property.metaType() != QMetaType::fromType<QColor>()) {
                continue;
            }
            ++compared;
            const QColor first = property.read(a).value<QColor>();
            const QColor second = b->property(property.name()).value<QColor>();
            if (channelDistance(first, second) > 1 || std::abs(first.alpha() - second.alpha()) > 1) {
                return QStringLiteral("%1: %2 vs %3").arg(QString::fromLatin1(property.name()),
                                                          first.name(QColor::HexArgb), second.name(QColor::HexArgb));
            }
        }
        return compared >= 24 ? QString() : QStringLiteral("only %1 colours").arg(compared);
    };

    // A dark theme: the viewers' waveform is the pane's, and Breeze Dark's
    // fixed set is the same.
    QObject *darkPane = set(dark, "waveformPlot");
    QCOMPARE(set(dark, "viewerWaveformPlot"), darkPane);
    QCOMPARE(plotColorsFor(dark, 1, true), darkPane);
    QString unlike = sameSet(set(dark, "darkWaveformPlot"), darkPane);
    QVERIFY2(unlike.isEmpty(), qPrintable(unlike));
    for (const char *pair : {"paneWave", "waveformRestLine", "waveformRestSeam"}) {
        const QByteArray viewerName = "viewer" + QByteArray(pair).left(1).toUpper() + QByteArray(pair).mid(1);
        QCOMPARE(dark->property(viewerName.constData()).value<QColor>(), dark->property(pair).value<QColor>());
    }

    // A light theme: the pane's waveform is light, the viewers' the dark
    // theme's, every colour of it, its wave and its rest lines too.
    QObject *lightPane = set(light, "waveformPlot");
    QObject *lightViewer = set(light, "viewerWaveformPlot");
    QVERIFY(lightViewer != nullptr && lightViewer != lightPane);
    QCOMPARE(lightPane->property("plotBg").value<QColor>(), QColor(QStringLiteral("#ffffff")));
    QCOMPARE(plotColorsFor(light, 1, false), lightPane);
    QCOMPARE(plotColorsFor(light, 1, true), lightViewer);
    QCOMPARE(plotColorsFor(light, 0, true), set(light, "spectrogramPlot"));
    unlike = sameSet(lightViewer, darkPane);
    QVERIFY2(unlike.isEmpty(), qPrintable(unlike));
    QCOMPARE(floorFor(light, 1, true), QColor(QStringLiteral("#141618")));
    QCOMPARE(floorFor(light, 1, false), QColor(QStringLiteral("#ffffff")));
    for (const char *pair : {"paneWave", "waveformRestLine", "waveformRestSeam"}) {
        const QByteArray viewerName = "viewer" + QByteArray(pair).left(1).toUpper() + QByteArray(pair).mid(1);
        const QColor viewerColor = light->property(viewerName.constData()).value<QColor>();
        const QColor darkColor = dark->property(pair).value<QColor>();
        QVERIFY2(channelDistance(viewerColor, darkColor) <= 1,
                 qPrintable(QStringLiteral("%1: %2 vs %3").arg(QString::fromLatin1(viewerName), viewerColor.name(),
                                                               darkColor.name())));
    }
}

void UiFoundationsTest::plotGuideReadsOnTheFloor_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// The crosshair's dashed lines, which tie its readouts on the axes to the
// point under the pointer, are at least 3:1 on every floor they cross, as
// drawn in whole 8-bit channels: on white, the text at 45 % was #9c9d9e,
// 2.7:1, and the line faded out across a blank lane. They stay quieter
// than the readout's text, translucent, so that over the data they take
// its tone, and where they already read they are as they were: the text at
// 45 % on a dark waveform, white at 62 % on the spectrogram.
void UiFoundationsTest::plotGuideReadsOnTheFloor() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);
    const auto whole = [](const QColor &color) {
        return QColor(color.red(), color.green(), color.blue());
    };
    struct Plot {
        const char *name;
        QList<QColor> floors;
    };
    const QList<Plot> plots{
        {"spectrogramPlot", {colorOf(tokens, "plotFloor"), colorOf(tokens, "plotRestFloor")}},
        {"waveformPlot", {}},
        {"viewerWaveformPlot", {}},
        {"darkWaveformPlot", {}},
    };
    for (const Plot &plot : plots) {
        QObject *set = tokens->property(plot.name).value<QObject *>();
        QVERIFY(set != nullptr);
        const QColor guide = colorOf(set, "plotGuide");
        const QColor text = colorOf(set, "plotText");
        QVERIFY2(guide.alpha() < 255, plot.name);
        QList<QColor> floors = plot.floors;
        floors.append(colorOf(set, "plotBg"));
        for (const QColor &floor : floors) {
            const QColor drawn = whole(drawnOver(guide, floor));
            const QString seen = QStringLiteral("%1: %2 on %3, %4:1")
                                     .arg(QLatin1String(plot.name), drawn.name(), floor.name())
                                     .arg(contrastRatio(drawn, floor), 0, 'f', 2);
            QVERIFY2(contrastRatio(drawn, floor) >= 3.0, qPrintable(seen));
            QVERIFY2(contrastRatio(drawn, floor) < contrastRatio(drawnOver(text, floor), floor), qPrintable(seen));
        }
        const bool spectrogram = qstrcmp(plot.name, "spectrogramPlot") == 0;
        const QColor floor = colorOf(set, "plotBg");
        if (spectrogram) {
            QVERIFY(sameColor(guide, QColor(255, 255, 255, 158)));
        } else if (contrastRatio(drawnOver(QColor::fromRgbF(text.redF(), text.greenF(), text.blueF(), 0.45f), floor),
                                 floor) >= 3.1) {
            QVERIFY2(std::abs(guide.alphaF() - 0.45) < 0.003, plot.name);
        } else {
            // Raised no further than it needs: a percent less is under.
            const QColor less = QColor::fromRgbF(text.redF(), text.greenF(), text.blueF(), guide.alphaF() - 0.01f);
            QVERIFY2(contrastRatio(drawnOver(less, floor), floor) < 3.1, plot.name);
            QVERIFY2(sameColor(QColor(guide.red(), guide.green(), guide.blue()), whole(text)), plot.name);
        }
    }
    // In a light theme the pane's waveform, on white, is the one raised.
    if (!dark) {
        const QColor guide = colorOf(tokens->property("waveformPlot").value<QObject *>(), "plotGuide");
        QVERIFY2(guide.alphaF() > 0.46, qPrintable(guide.name(QColor::HexArgb)));
    }
}

void UiFoundationsTest::plotColorsFollowThePlot_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// The spectrogram's plot set is the same in both themes; the waveform's is
// the view's. Everything on a plot stands out from it.
void UiFoundationsTest::plotColorsFollowThePlot() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);
    QObject *spectrogram = tokens->property("spectrogramPlot").value<QObject *>();
    QObject *waveform = tokens->property("waveformPlot").value<QObject *>();
    QVERIFY(spectrogram != nullptr && waveform != nullptr);

    QVariant chosen;
    QVERIFY(QMetaObject::invokeMethod(tokens, "plotColors", Q_RETURN_ARG(QVariant, chosen), Q_ARG(QVariant, 0)));
    QCOMPARE(chosen.value<QObject *>(), spectrogram);
    QVERIFY(QMetaObject::invokeMethod(tokens, "plotColors", Q_RETURN_ARG(QVariant, chosen), Q_ARG(QVariant, 1)));
    QCOMPARE(chosen.value<QObject *>(), waveform);

    // The spectrogram's fixed set.
    QVERIFY2(sameColor(colorOf(spectrogram, "plotBg"), fromHex(QStringLiteral("#000000"))), qPrintable(colorOf(spectrogram, "plotBg").name(QColor::HexArgb) + QStringLiteral(" vs ") + fromHex(QStringLiteral("#000000")).name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(spectrogram, "plotOutline"), fromHex(QStringLiteral("#000000"))), qPrintable(colorOf(spectrogram, "plotOutline").name(QColor::HexArgb) + QStringLiteral(" vs ") + fromHex(QStringLiteral("#000000")).name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(spectrogram, "plotLaneSeam"), fromHex(QStringLiteral("#382d50"))), qPrintable(colorOf(spectrogram, "plotLaneSeam").name(QColor::HexArgb) + QStringLiteral(" vs #382d50")));
    QVERIFY2(sameColor(colorOf(spectrogram, "plotText"), fromHex(QStringLiteral("#ececec"))), qPrintable(colorOf(spectrogram, "plotText").name(QColor::HexArgb) + QStringLiteral(" vs ") + fromHex(QStringLiteral("#ececec")).name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(spectrogram, "plotLink"), fromHex(QStringLiteral("#7cc8f0"))), qPrintable(colorOf(spectrogram, "plotLink").name(QColor::HexArgb) + QStringLiteral(" vs ") + fromHex(QStringLiteral("#7cc8f0")).name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(spectrogram, "meterTrough"), fromHex(QStringLiteral("#30244a"))), qPrintable(colorOf(spectrogram, "meterTrough").name(QColor::HexArgb) + QStringLiteral(" vs ") + fromHex(QStringLiteral("#2b1f43")).name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(spectrogram, "meterFill"), fromHex(QStringLiteral("#c149a0"))), qPrintable(colorOf(spectrogram, "meterFill").name(QColor::HexArgb) + QStringLiteral(" vs #c149a0")));
    // The peak: a pale tint of the rungs' magenta (see the meter's checks
    // in plotColorsFollowThePlot).
    QVERIFY2(sameColor(colorOf(spectrogram, "meterPeak"), fromHex(QStringLiteral("#e6b4d8"))), qPrintable(colorOf(spectrogram, "meterPeak").name(QColor::HexArgb) + QStringLiteral(" vs #e6b4d8")));
    // A checked button: the accent, its glyph the floor; focus: the dark
    // theme's focus ring.
    QVERIFY(sameColor(colorOf(spectrogram, "checkedFill"), colorOf(tokens, "accent")));
    QVERIFY(sameColor(colorOf(spectrogram, "checkedGlyph"), fromHex(QStringLiteral("#000000"))));
    QVERIFY(channelDistance(colorOf(spectrogram, "plotFocusRing"), fromHex(QStringLiteral("#6cc5f2"))) <= 2);
    QVERIFY(std::abs(colorOf(spectrogram, "plotPlate").alphaF() - 0.88) < 0.002);
    // The plate is a neutral dark lifted from the floor.
    QCOMPARE(channelDistance(colorOf(spectrogram, "plotPlate"), fromHex(QStringLiteral("#141414"))), 0);
    QVERIFY(std::abs(colorOf(spectrogram, "plotPlateEdge").alphaF() - 0.14) < 0.002);
    QVERIFY(std::abs(colorOf(spectrogram, "plotTextSecondary").alphaF() - 0.72) < 0.002);
    QVERIFY(std::abs(colorOf(spectrogram, "plotTick").alphaF() - 0.6) < 0.002);
    QVERIFY(std::abs(colorOf(spectrogram, "meterClipOff").alphaF() - 0.2) < 0.002);
    QVERIFY(sameColor(colorOf(spectrogram, "meterSeam"), fromHex(QStringLiteral("#0a0318"))));
    // On the plot's floor, what is drawn is neutral, not tinted, except the
    // level meter and the seam between lanes, which are in the plot's
    // violet.
    for (const char *token : {"plotPlate", "plotStrip", "plotText", "plotTextSecondary", "plotTick"}) {
        const QColor color = colorOf(spectrogram, token);
        QVERIFY2(color.red() == color.green() && color.green() == color.blue(),
                 qPrintable(QLatin1String(token) + QStringLiteral(" ") + color.name(QColor::HexArgb)));
    }
    // The lane seam and the meter's track stand out from the floor, and the
    // meter's gaps from its track. Its fill is quieter than the plot's text.
    // The seam reads on the black floor, between lanes of silence (at
    // 1.18:1 it did not), some 1.66:1; it is of the plot's violet family,
    // the meter's track's hue (a neutral #2e2e2e was the one grey line in
    // the plot).
    {
        const QColor seam = colorOf(spectrogram, "plotLaneSeam");
        const double seamContrast = contrastRatio(seam, colorOf(spectrogram, "plotBg"));
        QVERIFY2(seamContrast >= 1.55 && seamContrast <= 1.75, qPrintable(QString::number(seamContrast)));
        const int hueApart = std::abs(seam.hslHue() - colorOf(spectrogram, "meterTrough").hslHue());
        QVERIFY2(std::min(hueApart, 360 - hueApart) <= 15, qPrintable(seam.name()));
        QVERIFY2(seam.blue() > seam.green() + 20 && seam.red() > seam.green(), qPrintable(seam.name()));
    }
    // At rest, no track loaded (the lines as drawn in
    // TransportInputSmokeTest::paneAtRestIsAStereoInstrument): the ground
    // is the app icon's indigo, the no-cover stand-in's; the seam between
    // lanes is a cut, the plot's deep violet, all but that ground, the
    // meter's seam, in the plot's hue rather than the playing seam's grey,
    // under a lit edge well apart from the rest lines.
    {
        const QColor floor = colorOf(tokens, "plotRestFloor");
        QVERIFY(sameColor(floor, fromHex(QStringLiteral("#14062e"))));
        QVERIFY(sameColor(floor, colorOf(tokens, "coverStandIn")));
        const QColor restSeam = colorOf(tokens, "plotRestLaneSeam");
        QCOMPARE(restSeam.alphaF(), 1.0f);
        QVERIFY(sameColor(restSeam, fromHex(QStringLiteral("#0a0318"))));
        QVERIFY(sameColor(restSeam, colorOf(spectrogram, "meterSeam")));
        QVERIFY2(contrastRatio(restSeam, floor) <= 1.1, qPrintable(restSeam.name()));
        QVERIFY2(restSeam.blue() > restSeam.green() + 10 && restSeam.red() > restSeam.green(), qPrintable(restSeam.name()));
        // Its lit top edge, in the plot's violet, outranks the rest lines
        // (white 13 % over the ground, 1.38:1), so the cut reads as the
        // lanes' boundary rather than one more line.
        const QColor edge = colorOf(tokens, "plotRestLaneSeamEdge");
        QCOMPARE(edge.alphaF(), 1.0f);
        const double edgeContrast = contrastRatio(edge, floor);
        QVERIFY2(edgeContrast >= 2.5 && edgeContrast <= 3.1, qPrintable(QString::number(edgeContrast)));
        const QColor restLine = colorOf(tokens, "plotRestLine");
        const double lineContrast = contrastRatio(restLine, floor);
        QVERIFY2(lineContrast >= 1.3 && lineContrast <= 1.45, qPrintable(restLine.name()));
        QVERIFY2(contrastRatio(edge, restLine) >= 1.8, qPrintable(restLine.name()));
        // The meter at rest: on the same ground, its marks a step over the
        // lines.
        QVERIFY(sameColor(colorOf(spectrogram, "meterRestTrough"), floor));
        QVERIFY(contrastRatio(colorOf(spectrogram, "meterRestTick"), floor) > lineContrast);
        QVERIFY2(edge.blue() > edge.green() + 20 && edge.red() > edge.green(), qPrintable(edge.name()));
    }
    QVERIFY(contrastRatio(colorOf(spectrogram, "meterTrough"), colorOf(spectrogram, "plotBg")) >= 1.3);
    QVERIFY(contrastRatio(colorOf(spectrogram, "meterTrough"), colorOf(spectrogram, "meterSeam")) >= 1.3);
    QVERIFY(contrastRatio(colorOf(spectrogram, "meterFill"), colorOf(spectrogram, "plotBg"))
            < contrastRatio(colorOf(spectrogram, "plotText"), colorOf(spectrogram, "plotBg")));
    // The meter's rungs, the app icon's harmonic magenta, read on their
    // trough, at 3:1 (the colour map's #c20055 was 2.32:1), and are not the
    // clip lamp's red: some 30 degrees of hue apart.
    {
        const double rungs = contrastRatio(colorOf(spectrogram, "meterFill"), colorOf(spectrogram, "meterTrough"));
        QVERIFY2(rungs >= 3.0, qPrintable(QString::number(rungs)));
        const QColor clip = colorOf(tokens, "negative");
        const int hueApart = std::abs(colorOf(spectrogram, "meterFill").hslHue() - clip.hslHue());
        QVERIFY2(std::min(hueApart, 360 - hueApart) >= 30,
                 qPrintable(QStringLiteral("%1 against the clip lamp's %2")
                                .arg(colorOf(spectrogram, "meterFill").name(), clip.name())));
    }
    // A viewer's title strip is opaque (the playhead showed through it): the
    // plate on black, neutral as the plate is, and the view on the waveform.
    QCOMPARE(colorOf(spectrogram, "plotStrip").alphaF(), 1.0f);
    QVERIFY(channelDistance(colorOf(spectrogram, "plotStrip"),
                            drawnOver(colorOf(spectrogram, "plotPlate"), QColor(Qt::black)))
            <= 1);
    // The album art viewer's set is the spectrogram's on a black floor
    // (a cover stays on black whatever the plot's floor).
    QObject *media = tokens->property("mediaPlot").value<QObject *>();
    QVERIFY(media != nullptr && media != spectrogram);
    QVERIFY(sameColor(colorOf(media, "plotBg"), fromHex(QStringLiteral("#000000"))));
    for (const char *token : {"plotPlate", "plotPlateEdge", "plotStrip", "plotText", "plotTextSecondary",
                              "plotLink", "plotFocusRing", "checkedFill", "checkedGlyph"}) {
        QVERIFY2(sameColor(colorOf(media, token), colorOf(spectrogram, token)), token);
    }

    // The waveform's set is the view's.
    const QColor view = colorOf(tokens, "view");
    QVERIFY2(sameColor(colorOf(waveform, "plotBg"), view), qPrintable(colorOf(waveform, "plotBg").name(QColor::HexArgb) + QStringLiteral(" vs ") + view.name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(waveform, "plotOutline"), view), qPrintable(colorOf(waveform, "plotOutline").name(QColor::HexArgb) + QStringLiteral(" vs ") + view.name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(waveform, "plotText"), colorOf(tokens, "text")), qPrintable(colorOf(waveform, "plotText").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(tokens, "text").name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(waveform, "plotTextSecondary"), colorOf(tokens, "textSecondary")), qPrintable(colorOf(waveform, "plotTextSecondary").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(tokens, "textSecondary").name(QColor::HexArgb)));
    // The plates' edge: in a light theme the chrome line, 1.5:1 or more on
    // the white plot, where the plates are white too and their edge is all
    // that outlines them (the seam, 1.42:1, left them ghostly); in a dark
    // one the seam.
    {
        const char *edgeToken = dark ? "seam" : "chromeLine";
        QVERIFY2(sameColor(colorOf(waveform, "plotPlateEdge"), colorOf(tokens, edgeToken)),
                 qPrintable(colorOf(waveform, "plotPlateEdge").name(QColor::HexArgb) + QStringLiteral(" vs ")
                            + colorOf(tokens, edgeToken).name(QColor::HexArgb)));
        if (!dark) {
            QVERIFY2(contrastRatio(colorOf(waveform, "plotPlateEdge"), view) >= 1.5,
                     qPrintable(describeContrast(QStringLiteral("the plates' edge"),
                                                 colorOf(waveform, "plotPlateEdge"), view)));
        }
    }
    QVERIFY2(sameColor(colorOf(waveform, "plotLink"), colorOf(tokens, "link")), qPrintable(colorOf(waveform, "plotLink").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(tokens, "link").name(QColor::HexArgb)));
    QVERIFY(std::abs(colorOf(waveform, "plotPlate").alphaF() - 0.94) < 0.002);
    QVERIFY(sameColor(colorOf(waveform, "plotStrip"), view));
    QVERIFY(sameColor(colorOf(waveform, "meterSeam"), view));
    // The waveform's meter in the waveform's colour: 35 % toward the view,
    // or by 5 % steps less, the most that is 4.2:1 on the trough in a dark
    // theme (at 3:1 the live level took a second look beside the peak and
    // the marks), 4.4:1 in a light one, where at 3:1 the lit ladder averaged
    // 1.8:1 against the unlit one and read as a hatch continuing the queue's
    // scrollbar (H27); quieter than the waveform itself; the trough
    // a step off the view that frames the bar, #2b2d2f in dark and #e8e9ea
    // in light (the text at 6 %, 1.2:1, did not show); the marks the text
    // over the trough at 4:1, as are the spectrogram's in white (at 30 %
    // and 40 % they were 1.8:1 and 2.4:1, lost beside the rungs, H26). No
    // unlit rungs: above the level is the trough.
    {
        const QColor wave = colorOf(tokens, "paneWave");
        QVERIFY(sameColor(colorOf(waveform, "meterTrough"),
                          fromHex(dark ? QStringLiteral("#2b2d2f") : QStringLiteral("#e8e9ea"))));
        const double rungRatio = dark ? 4.2 : 4.4;
        double amount = 0.35;
        while (amount > 0.01
               && contrastRatio(mixed(wave, view, amount), colorOf(waveform, "meterTrough")) < rungRatio) {
            amount -= 0.05;
        }
        QVERIFY2(amount >= 0.1, qPrintable(QString::number(amount)));
        QVERIFY2(channelDistance(colorOf(waveform, "meterFill"), mixed(wave, view, amount)) <= 1,
                 qPrintable(colorOf(waveform, "meterFill").name()));
        // Its rungs 3:1 on their trough, as drawn on the view.
        const QColor trough = drawnOver(colorOf(waveform, "meterTrough"), view);
        for (QObject *plot : {waveform, spectrogram, media}) {
            const QColor plotTrough = drawnOver(colorOf(plot, "meterTrough"), colorOf(plot, "plotBg"));
            const QColor tick = colorOf(plot, "meterTick");
            QCOMPARE(tick.alphaF(), 1.0f);
            const double marks = contrastRatio(tick, plotTrough);
            QVERIFY2(marks >= 4.0 && marks < 4.4, qPrintable(describeContrast(QStringLiteral("marks"), tick, plotTrough)));
            // The lit rungs read on the trough they are on, at 3:1 or more.
            QVERIFY2(contrastRatio(colorOf(plot, "meterFill"), plotTrough) >= 3.0,
                     qPrintable(describeContrast(QStringLiteral("rungs"), colorOf(plot, "meterFill"), plotTrough)));
            // The 1 px of the meter's column beside the plot's seam is the
            // plot's floor, in every mode and theme: no line of its own. A
            // keyline 3:1 on the trough, some 5:1 on the floor, stood beside
            // the seam as a double-ruled wire, louder than any seam of the
            // window; in a light theme the waveform's had none already.
            // The trough's step off the floor sets the column apart.
            const QColor keyline = colorOf(plot, "meterKeyline");
            QCOMPARE(keyline.alphaF(), 1.0f);
            QVERIFY2(sameColor(keyline, colorOf(plot, "plotBg")), qPrintable(keyline.name()));
            QVERIFY2(contrastRatio(plotTrough, keyline) >= 1.15,
                     qPrintable(describeContrast(QStringLiteral("trough on the floor"), plotTrough, keyline)));
            // The peak tick: the bar's own mark, in the rungs' hue at 8:1 on
            // the trough, twice the reference ticks' contrast, so the two
            // no longer read as one set of small marks (in near white, or the
            // text colour, the peak beside the -6 dB tick read as one more).
            const QColor peak = colorOf(plot, "meterPeak");
            QCOMPARE(peak.alphaF(), 1.0f);
            const double peakRatio = contrastRatio(peak, plotTrough);
            QVERIFY2(peakRatio >= 8.0 && peakRatio < 8.6 && peakRatio >= 1.9 * marks,
                     qPrintable(describeContrast(QStringLiteral("peak"), peak, plotTrough)));
            const QColor rungs = colorOf(plot, "meterFill");
            const int hueDistance = std::abs(peak.hslHue() - rungs.hslHue());
            QVERIFY2(std::min(hueDistance, 360 - hueDistance) <= 12 && peak.hslSaturation() > tick.hslSaturation(),
                     qPrintable(peak.name() + QStringLiteral(" vs the rungs' ") + rungs.name()
                                + QStringLiteral(" and the ticks' ") + tick.name()));
        }
        QVERIFY(sameColor(colorOf(media, "meterKeyline"), colorOf(spectrogram, "meterKeyline")));
        QVERIFY2(contrastRatio(colorOf(waveform, "meterFill"), trough) >= rungRatio,
                 qPrintable(describeContrast(QStringLiteral("rungs on the trough"), colorOf(waveform, "meterFill"), trough)));
        // Never louder than the waveform it measures.
        QVERIFY2(contrastRatio(colorOf(waveform, "meterFill"), trough) < contrastRatio(wave, trough),
                 qPrintable(colorOf(waveform, "meterFill").name() + QStringLiteral(" vs ") + wave.name()));
        // The pane's waveform: the seek bar's in light; in dark a quieter
        // tone of the same blue, #70a9c7, some 7:1 on the view rather than
        // the seek bar's 13:1 (#87bad4, 8.6:1, was still the dark window's
        // brightest mass, over the cover).
        if (dark) {
            QVERIFY2(channelDistance(wave, fromHex(QStringLiteral("#70a9c7"))) <= 3, qPrintable(wave.name()));
            QVERIFY(!sameColor(wave, colorOf(tokens, "wave")));
            const double onView = contrastRatio(wave, view);
            QVERIFY2(onView >= 6.8 && onView <= 7.4, qPrintable(QString::number(onView)));
            QVERIFY(std::abs(wave.hslHue() - colorOf(tokens, "accent").hslHue()) <= 2);
            QVERIFY(onView < contrastRatio(colorOf(tokens, "wave"), view));
        } else {
            QVERIFY(sameColor(wave, colorOf(tokens, "wave")));
        }
        // Never played, the seam between the waveform's lanes is 1 px at
        // 2:1 on the view, outranking the rest lines' 1.3:1, in either
        // theme (H26).
        {
            const QColor restSeam = colorOf(tokens, "waveformRestSeam");
            const double seamRatio = contrastRatio(restSeam, view);
            const double lineRatio = contrastRatio(colorOf(tokens, "waveformRestLine"), view);
            QVERIFY2(seamRatio >= 1.95 && seamRatio <= 2.2 && seamRatio >= 1.4 * lineRatio,
                     qPrintable(QStringLiteral("seam %1:1, rest lines %2:1").arg(seamRatio).arg(lineRatio)));
        }
        // The trough reads against the view it frames.
        QVERIFY2(contrastRatio(colorOf(waveform, "meterTrough"), view) >= 1.15,
                 qPrintable(QString::number(contrastRatio(colorOf(waveform, "meterTrough"), view))));
        // No seam across the meter's top, in any set: under the queue's
        // seam, the waveform's made it 2 px thick over the meter's column.
        for (const QObject *colors : {waveform, spectrogram, media}) {
            QVERIFY(colors->metaObject()->indexOfProperty("meterTopSeam") < 0);
        }
        // The unlit clip lamp reads on the trough it is drawn over: about
        // 1.7:1 in a light theme (at 1.4:1 it all but vanished).
        {
            const QColor lampTrough = drawnOver(colorOf(waveform, "meterTrough"), view);
            const double lamp = contrastRatio(drawnOver(colorOf(waveform, "meterClipOff"), lampTrough), lampTrough);
            QVERIFY2(dark || (lamp >= 1.65 && lamp <= 1.8), qPrintable(QString::number(lamp)));
            QVERIFY2(lamp >= 1.3, qPrintable(QString::number(lamp)));
        }
    }
    // A checked button: the accent in dark, the focus ring's darker blue in
    // light; its glyph the view in dark, white in light.
    QVERIFY(channelDistance(colorOf(waveform, "checkedFill"),
                            fromHex(dark ? QStringLiteral("#3daee9") : QStringLiteral("#1a74a8")))
            <= 2);
    QVERIFY(sameColor(colorOf(waveform, "checkedGlyph"), dark ? view : QColor(Qt::white)));
    QVERIFY(sameColor(colorOf(waveform, "plotFocusRing"), colorOf(tokens, "focusRing")));
    // A chosen choice on a plate, as the mode switch's segment and a
    // viewer's info toggle: the plot's text at 18 % or more inside a 1 px
    // edge that is 3:1 or more on the plate, over the floor, and on an 18 %
    // fill: the dark theme's tertiary text on the spectrogram's dark plot in
    // both themes, and the theme's on the waveform's. The mode switch's
    // fuller fill, 3:1 on its plate, carries the choice itself, with a
    // quiet highlight of its own (PlotToolButton's segmentEdgeColor).
    QVERIFY(sameColor(colorOf(spectrogram, "segmentEdge"), fromHex(QStringLiteral("#8f959a"))));
    QVERIFY(sameColor(colorOf(media, "segmentEdge"), fromHex(QStringLiteral("#8f959a"))));
    QVERIFY(sameColor(colorOf(waveform, "segmentEdge"), colorOf(tokens, "textTertiary")));
    for (QObject *plot : {spectrogram, waveform, media}) {
        const QColor plate = drawnOver(colorOf(plot, "plotPlate"), colorOf(plot, "plotBg"));
        QColor text = colorOf(plot, "plotText");
        text.setAlphaF(0.18);
        const QColor fill = drawnOver(text, plate);
        const QColor edge = colorOf(plot, "segmentEdge");
        QVERIFY2(contrastRatio(edge, plate) >= 3.0, qPrintable(describeContrast(QStringLiteral("edge on plate"), edge, plate)));
        QVERIFY2(contrastRatio(edge, fill) >= 3.0, qPrintable(describeContrast(QStringLiteral("edge on fill"), edge, fill)));
        QVERIFY2(contrastRatio(edge, colorOf(plot, "plotBg")) >= 3.0,
                 qPrintable(describeContrast(QStringLiteral("edge on the plot"), edge, colorOf(plot, "plotBg"))));
        QVERIFY(!plot->property("checkedTint").isValid());
    }
    // A viewer's title strip is a plate over the plot: on the spectrogram,
    // its secondary text reads over the colour map's brightest white too.
    {
        const QColor stripOverWhite = drawnOver(colorOf(spectrogram, "plotPlate"), QColor(Qt::white));
        const QColor secondary = drawnOver(colorOf(spectrogram, "plotTextSecondary"), stripOverWhite);
        QVERIFY2(contrastRatio(secondary, stripOverWhite) >= 4.5,
                 qPrintable(describeContrast(QStringLiteral("strip text over white"), secondary, stripOverWhite)));
    }

    for (QObject *plot : {spectrogram, waveform}) {
        const QString name = plot == spectrogram ? QStringLiteral("spectrogram") : QStringLiteral("waveform");
        const QColor floor = colorOf(plot, "plotBg");
        const QColor plate = drawnOver(colorOf(plot, "plotPlate"), floor);
        const QColor trough = drawnOver(colorOf(plot, "meterTrough"), floor);
        const QColor checked = colorOf(plot, "checkedFill");
        QCOMPARE(checked.alphaF(), 1.0f);
        QCOMPARE(colorOf(plot, "plotFocusRing").alphaF(), 1.0f);
        const QList<std::tuple<QString, QColor, QColor, double>> pairs{
            {QStringLiteral("text on the plot"), colorOf(plot, "plotText"), floor, 4.5},
            {QStringLiteral("text on a plate"), colorOf(plot, "plotText"), plate, 4.5},
            {QStringLiteral("secondary text on the plot"), drawnOver(colorOf(plot, "plotTextSecondary"), floor),
             floor, 4.5},
            {QStringLiteral("secondary text on a plate"), drawnOver(colorOf(plot, "plotTextSecondary"), plate),
             plate, 4.5},
            {QStringLiteral("a link on the plot"), colorOf(plot, "plotLink"), floor, 4.5},
            {QStringLiteral("the checked fill on a plate"), checked, plate, 3.0},
            {QStringLiteral("the checked glyph or letter on the fill"), colorOf(plot, "checkedGlyph"), checked, 4.5},
            {QStringLiteral("the focus ring on a plate"), colorOf(plot, "plotFocusRing"), plate, 3.0},
            {QStringLiteral("the meter's fill"), colorOf(plot, "meterFill"), trough, 3.0},
            {QStringLiteral("the meter's peak"), drawnOver(colorOf(plot, "meterPeak"), floor), trough, 3.0},
        };
        for (const auto &[what, foreground, background, minimum] : pairs) {
            QVERIFY2(contrastRatio(foreground, background) >= minimum,
                     qPrintable(describeContrast(name + QStringLiteral(", ") + what, foreground, background)));
        }
    }
}

namespace {

const QString kRowItems = QStringLiteral(R"QML(
        Rectangle {
            anchors.fill: parent
            color: tokens.view
        }

        Item {
            objectName: "row"
            x: 20
            y: 40
            width: 300
            height: tokens.rowHeight

            Components.RowBackground {
                objectName: "rowBackground"
                uiPalette: tokens
            }
        }
)QML");

} // namespace

void UiFoundationsTest::listRowHoverStandsOutAndApart_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// The library's and the queue's hover tint is about 1.35:1 on a dark view
// (at 1.3:1 a hovered row was faint across a wide list) and 1.21:1 on a
// light one: the least of the text in whole percent that reaches it, 11% /
// 10% in Breeze, the bottom step of the rows' ladder (at 13% / 14% it was
// the inactive selection's weight, 1.06:1 / 1.02:1 from it). It stays apart from
// the selection and the inactive selection, and every text a row has, the
// playing row's amber title among them, stays readable on it; tertiary text
// steps up to 4.6:1 there, and only there, where it falls short.
void UiFoundationsTest::listRowHoverStandsOutAndApart() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);

    const QColor view = colorOf(tokens, "view");
    const QColor text = colorOf(tokens, "text");
    const QColor rowHover = colorOf(tokens, "rowHover");
    QCOMPARE(channelDistance(rowHover, text), 0);
    QVERIFY2(std::abs(rowHover.alphaF() - (dark ? 0.11 : 0.10)) < 0.002, qPrintable(QString::number(rowHover.alphaF())));
    const QColor hovered = colorOf(tokens, "hoveredRow");
    QVERIFY(sameColor(hovered, drawnOver(rowHover, view)));
    const double target = dark ? 1.35 : 1.21;
    QVERIFY2(contrastRatio(hovered, view) >= target && contrastRatio(hovered, view) < target + 0.06,
             qPrintable(describeContrast(QStringLiteral("row hover"), hovered, view)));
    QColor lighter = rowHover;
    lighter.setAlphaF(rowHover.alphaF() - 0.01f);
    QVERIFY(contrastRatio(drawnOver(lighter, view), view) < target);
    // A step past a button's hover tint on dark, where a wide row at a
    // button's 1.3:1 was faint; on light, where a wide grey band reads
    // sooner, never under 1.2:1.
    if (dark) {
        QVERIFY(rowHover.alphaF() > colorOf(tokens, "hover").alphaF());
    } else {
        QVERIFY(contrastRatio(hovered, view) >= 1.2);
    }

    // Apart from the selection, active or not: neutral where they are blue.
    // The inactive one is a quieter blue, nearer the grey, yet further from
    // the view and a clear step apart.
    for (const char *selection : {"selection", "selectionInactive"}) {
        const QColor selected = colorOf(tokens, selection);
        const double apart = qstrcmp(selection, "selection") == 0 ? 10.0 : 7.5;
        QVERIFY2(labDistance(hovered, selected) >= apart,
                 qPrintable(QStringLiteral("hover %1 is %2 from %3 %4")
                                .arg(hovered.name())
                                .arg(labDistance(hovered, selected))
                                .arg(QLatin1String(selection), selected.name())));
    }

    // A row's texts on it; its tertiary figures with the margin that
    // subpixel antialiasing takes from small figures.
    const QColor tertiaryHovered = colorOf(tokens, "textTertiaryHovered");
    const double figureContrast = tokens->property("rowFigureContrast").toDouble();
    QCOMPARE(figureContrast, 5.4);
    const QList<std::pair<const char *, double>> texts{{"text", 4.5},
                                                       {"textColumn", 4.5},
                                                       {"textSecondary", 4.5},
                                                       {"now", 4.5},
                                                       {"textTertiaryHovered", figureContrast}};
    for (const auto &[token, minimum] : texts) {
        QVERIFY2(contrastRatio(colorOf(tokens, token), hovered) >= minimum,
                 qPrintable(describeContrast(QLatin1String(token), colorOf(tokens, token), hovered)));
    }
    // And on a dialog's hovered list row, the buttons' tint, which is the
    // stronger on light (its figures fell to 5.02:1 there).
    const QColor dialogHovered = drawnOver(colorOf(tokens, "hover"), view);
    QVERIFY2(contrastRatio(tertiaryHovered, dialogHovered) >= figureContrast,
             qPrintable(describeContrast(QStringLiteral("tertiary on a dialog's hover"), tertiaryHovered, dialogHovered)));
    // The tertiary colour keeps its step below the secondary elsewhere:
    // only a hovered row's is stronger, where the plain one falls short of
    // the margin on it, as in both Breeze themes; it stays under the text.
    QCOMPARE(sameColor(tertiaryHovered, colorOf(tokens, "textTertiary")),
             contrastRatio(colorOf(tokens, "textTertiary"), hovered) >= figureContrast);
    QVERIFY(!sameColor(tertiaryHovered, colorOf(tokens, "textTertiary")));
    QVERIFY(contrastRatio(tertiaryHovered, hovered) < contrastRatio(text, hovered) - 4);
    QVERIFY2(std::abs(contrastRatio(colorOf(tokens, "textTertiary"), view) - 6.2) <= 0.15,
             qPrintable(describeContrast(QStringLiteral("tertiary"), colorOf(tokens, "textTertiary"), view)));
    const auto tertiaryOn = [tokens](bool selected, bool rowHovered) {
        QVariant color;
        QMetaObject::invokeMethod(tokens, "textTertiaryOn", Q_RETURN_ARG(QVariant, color),
                                  Q_ARG(QVariant, QVariant(selected)), Q_ARG(QVariant, QVariant(rowHovered)));
        return color.value<QColor>();
    };
    QVERIFY(sameColor(tertiaryOn(false, false), colorOf(tokens, "textTertiary")));
    QVERIFY(sameColor(tertiaryOn(false, true), tertiaryHovered));
    QVERIFY(sameColor(tertiaryOn(true, true), colorOf(tokens, "textTertiarySelected")));
}

void UiFoundationsTest::selectionOutweighsRowHover_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// A selected row of the library or the queue reads as more selected than
// the row under the pointer, in both themes: further from the view, in
// contrast and in CIELAB, and blue where the hover is neutral (light's
// 1.44:1 hover outweighed its 1.2:1 selection). The selection of a list
// without focus sits between them in contrast: hover < inactive < active
// (the dark inactive one, 1.40:1, and the light, 1.27:1, were under the
// hover). Every text a selected row draws stays 4.5:1 on it, active or not.
void UiFoundationsTest::selectionOutweighsRowHover() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);

    const QColor view = colorOf(tokens, "view");
    const QColor hovered = colorOf(tokens, "hoveredRow");
    const QColor selection = colorOf(tokens, "selection");
    const QColor selectionInactive = colorOf(tokens, "selectionInactive");

    // Weight: the selection is the stronger step off the view.
    QVERIFY2(contrastRatio(selection, view) >= contrastRatio(hovered, view) + 0.05,
             qPrintable(describeContrast(QStringLiteral("selection"), selection, view)
                        + QStringLiteral(" vs ") + describeContrast(QStringLiteral("hover"), hovered, view)));
    for (const QColor &selected : {selection, selectionInactive}) {
        QVERIFY2(labDistance(selected, view) >= 1.15 * labDistance(hovered, view),
                 qPrintable(QStringLiteral("%1 is %2 from the view, hover %3 is %4")
                                .arg(selected.name())
                                .arg(labDistance(selected, view))
                                .arg(hovered.name())
                                .arg(labDistance(hovered, view))));
        // Hue: blue, where the hover is a neutral grey; the inactive one
        // a quieter blue.
        QVERIFY2(labChroma(selected) >= (selected == selection ? 10.0 : 7.0) && labChroma(hovered) < 3.0,
                 qPrintable(QStringLiteral("chroma: %1 %2, hover %3 %4")
                                .arg(selected.name())
                                .arg(labChroma(selected))
                                .arg(hovered.name())
                                .arg(labChroma(hovered))));
    }
    QVERIFY(labDistance(selection, view) > labDistance(selectionInactive, view));
    // The inactive selection reads apart from the active one, not as a
    // second active selection: a visible difference in colour (at the
    // accent's full saturation it was 1.5 ΔE on dark).
    QVERIFY2(labDistance(selection, selectionInactive) >= 5.0,
             qPrintable(QStringLiteral("%1 vs %2: %3").arg(selection.name(), selectionInactive.name())
                            .arg(labDistance(selection, selectionInactive))));
    QVERIFY(labChroma(selectionInactive) < labChroma(selection));
    // In contrast on the view: hover < inactive < active, each a visible
    // step.
    QVERIFY2(contrastRatio(selectionInactive, view) >= contrastRatio(hovered, view) + 0.02
                 && contrastRatio(selection, view) >= contrastRatio(selectionInactive, view) + 0.02,
             qPrintable(describeContrast(QStringLiteral("hover"), hovered, view) + QStringLiteral(", ")
                        + describeContrast(QStringLiteral("inactive"), selectionInactive, view) + QStringLiteral(", ")
                        + describeContrast(QStringLiteral("active"), selection, view)));

    // The texts of a selected row: the title, the secondary and column
    // text, the playing amber, and the selected row's number, which is
    // tertiary stepped up.
    QVariant number;
    QVERIFY(QMetaObject::invokeMethod(tokens, "textTertiaryOn", Q_RETURN_ARG(QVariant, number),
                                      Q_ARG(QVariant, QVariant(true)), Q_ARG(QVariant, QVariant(true))));
    const QList<std::pair<QString, QColor>> texts{
        {QStringLiteral("text"), colorOf(tokens, "text")},
        {QStringLiteral("secondary"), colorOf(tokens, "textSecondary")},
        {QStringLiteral("column"), colorOf(tokens, "textColumn")},
        {QStringLiteral("now"), colorOf(tokens, "nowSelected")},
        {QStringLiteral("selected number"), number.value<QColor>()},
    };
    for (const QColor &selected : {selection, selectionInactive}) {
        for (const auto &[what, color] : texts) {
            QVERIFY2(contrastRatio(color, selected) >= 4.5, qPrintable(describeContrast(what, color, selected)));
        }
        // The number with the margin that small figures lose to subpixel
        // antialiasing, and under the text.
        const double figureContrast = tokens->property("rowFigureContrast").toDouble();
        QVERIFY2(contrastRatio(number.value<QColor>(), selected) >= figureContrast,
                 qPrintable(describeContrast(QStringLiteral("selected number"), number.value<QColor>(), selected)));
        // A step under the text, by their own contrast: on dark's stronger
        // selection both are nearer it, and the number, 5.4:1 on the hovered
        // selection 1.25:1 past it, is nearer still (1.42 times under it).
        QVERIFY2(contrastRatio(colorOf(tokens, "text"), selected) >= 1.4 * contrastRatio(number.value<QColor>(), selected),
                 qPrintable(describeContrast(QStringLiteral("text"), colorOf(tokens, "text"), selected) + QStringLiteral(", ")
                            + describeContrast(QStringLiteral("number"), number.value<QColor>(), selected)));
    }
}

void UiFoundationsTest::rowStatesStepApartInWeight_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// A row's states climb one ladder by luminance, not by hue alone: hover <
// inactive selection < selection < the selection under the pointer, each
// step at least 0.12 in contrast on the view and some 1.1:1 apart (the
// hover and the inactive selection were 1.06:1 apart on dark and 1.02:1 on
// light, one band to someone who tells the blue from the grey poorly, and a
// selected row's hover was a barely seen 1.12:1). The inactive selection
// answers the pointer by as much. Every text a selected row draws keeps its
// floor on each state: the title 7:1, the secondary text and the playing
// amber 4.5:1.
void UiFoundationsTest::rowStatesStepApartInWeight() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);

    const QColor view = colorOf(tokens, "view");
    const QList<std::pair<const char *, const char *>> steps{{"hoveredRow", "selectionInactive"},
                                                             {"selectionInactive", "selection"},
                                                             {"selection", "selectionHovered"},
                                                             {"selectionInactive", "selectionInactiveHovered"}};
    for (const auto &[lower, upper] : steps) {
        const QColor below = colorOf(tokens, lower);
        const QColor above = colorOf(tokens, upper);
        const double step = contrastRatio(above, view) - contrastRatio(below, view);
        QVERIFY2(step >= 0.12 && contrastRatio(above, below) >= 1.09,
                 qPrintable(describeContrast(QLatin1String(upper), above, view) + QStringLiteral(" over ")
                            + describeContrast(QLatin1String(lower), below, view)
                            + QStringLiteral(": %1:1 apart").arg(contrastRatio(above, below))));
    }
    // On dark, another list's selection under the pointer stays under the
    // focused list's selection in weight.
    if (dark) {
        QVERIFY(contrastRatio(colorOf(tokens, "selectionInactiveHovered"), view)
                < contrastRatio(colorOf(tokens, "selection"), view));
    }

    const QList<std::pair<const char *, double>> floors{
        {"text", 7.0}, {"textSecondarySelected", 4.5}, {"textColumn", 4.5}, {"nowSelected", 4.5}};
    for (const char *under : {"selection", "selectionInactive", "selectionHovered", "selectionInactiveHovered",
                              "selectionPressed"}) {
        for (const auto &[token, minimum] : floors) {
            QVERIFY2(contrastRatio(colorOf(tokens, token), colorOf(tokens, under)) >= minimum,
                     qPrintable(describeContrast(QLatin1String(token) + QStringLiteral(" on ") + QLatin1String(under),
                                                 colorOf(tokens, token), colorOf(tokens, under))));
        }
    }
    // A selected row under the pointer reads at a glance: 1.25:1 past the
    // selection where the focus ring allows it (at 1.15:1 a single dark row
    // was easy to miss); on light the ring stops it, one more percent of the
    // text puts the ring under 3:1. The amber no longer holds it back: the
    // selected playing row's is made readable on it, and the map's amber
    // stays on the playhead and every other row.
    const QColor selection = colorOf(tokens, "selection");
    const QColor selectionHovered = colorOf(tokens, "selectionHovered");
    if (dark) {
        QVERIFY2(contrastRatio(selectionHovered, selection) >= 1.25,
                 qPrintable(describeContrast(QStringLiteral("hovered over the selection"), selectionHovered, selection)));
        QVERIFY(sameColor(colorOf(tokens, "now"), fromHex(QStringLiteral("#f2b035"))));
    } else {
        const double share = tokens->property("_selectionHoverShare").toDouble();
        const QColor more = mixed(selection, colorOf(tokens, "text"), share + 0.01);
        QVERIFY(contrastRatio(colorOf(tokens, "focusRing"), more) < 3.0);
        // The amber of a playing row on white stays the map's amber made
        // readable there; only a selected one is darker.
        QVERIFY(channelDistance(colorOf(tokens, "now"), fromHex(QStringLiteral("#905200"))) <= 2);
        QVERIFY(contrastRatio(colorOf(tokens, "nowSelected"), selectionHovered) >= 4.5);
    }
}

void UiFoundationsTest::hoverAndPressedTintsOnAnotherBackground_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<QString>("background");
    QTest::addColumn<int>("hoverPercent");
    QTest::addColumn<int>("pressedPercent");
    // Breeze's Header colours, the transport's.
    QTest::newRow("breeze dark header") << true << QStringLiteral("#292c30") << 9 << 16;
    QTest::newRow("breeze light header") << false << QStringLiteral("#dee0e2") << 15 << 26;
}

// The hover and pressed tints on another background than the view are as
// strong on it as `hover` and `pressed` are on the view: 1.3:1 and 1.65:1.
void UiFoundationsTest::hoverAndPressedTintsOnAnotherBackground() {
    QFETCH(bool, dark);
    QFETCH(QString, background);
    QFETCH(int, hoverPercent);
    QFETCH(int, pressedPercent);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);
    const QColor under = fromHex(background);
    const auto tint = [tokens, &under](const char *function) {
        QVariant color;
        QMetaObject::invokeMethod(tokens, function, Q_RETURN_ARG(QVariant, color), Q_ARG(QVariant, QVariant(under)));
        return color.value<QColor>();
    };
    const QColor hover = tint("hoverOn");
    const QColor pressed = tint("pressedOn");
    QCOMPARE(channelDistance(hover, colorOf(tokens, "text")), 0);
    QCOMPARE(std::lround(hover.alphaF() * 100), long(hoverPercent));
    QCOMPARE(std::lround(pressed.alphaF() * 100), long(pressedPercent));
    QVERIFY(contrastRatio(drawnOver(hover, under), under) >= 1.3);
    QVERIFY(contrastRatio(drawnOver(pressed, under), under) >= 1.65);
}

void UiFoundationsTest::selectedQueueRowAnswersHover_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// A selected queue row under the pointer steps its selection tint toward
// the text colour, with the hover tint's own fade, active or not; the
// library's does not (hover changed nothing on a selected row). The step is
// the least text, in whole percent, that is 1.25:1 on the selection, as far
// as the text's 7:1 and the focus ring's 3:1 allow (8 % / 7 % in Breeze; the
// inactive selection's 5 % / 7 %, under the active selection on dark); the
// row's other texts and its mark are made readable on it. It is visible yet
// under the hover's from the view, and every text a selected row draws, the
// column text and the playing amber made readable on it, stays 4.5:1 on it.
void UiFoundationsTest::selectedQueueRowAnswersHover() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, kRowItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QQuickItem *background = itemNamed(root.get(), QStringLiteral("rowBackground"));
    QVERIFY(tokens != nullptr && background != nullptr);
    QQuickItem *hoverTint = childNamed(background, QStringLiteral("rowBackgroundHover"));
    QQuickItem *tintRect = childNamed(background, QStringLiteral("rowBackgroundTint"));
    QVERIFY(hoverTint != nullptr && tintRect != nullptr);

    const QColor view = colorOf(tokens, "view");
    const QColor text = colorOf(tokens, "text");
    const QColor hovered = colorOf(tokens, "hoveredRow");
    const QList<std::pair<const char *, const char *>> selections{{"selection", "selectionHovered"},
                                                                  {"selectionInactive", "selectionInactiveHovered"}};
    QVariant number;
    QVERIFY(QMetaObject::invokeMethod(tokens, "textTertiaryOn", Q_RETURN_ARG(QVariant, number),
                                      Q_ARG(QVariant, QVariant(true)), Q_ARG(QVariant, QVariant(true))));
    const QList<std::pair<QString, QColor>> texts{
        {QStringLiteral("text"), text},
        {QStringLiteral("secondary"), colorOf(tokens, "textSecondarySelected")},
        {QStringLiteral("column"), colorOf(tokens, "textColumn")},
        {QStringLiteral("now"), colorOf(tokens, "nowSelected")},
        {QStringLiteral("selected number"), number.value<QColor>()},
    };
    // The active selection steps further on dark than the inactive one,
    // which stays under the active selection's weight.
    const double activeShare = tokens->property("_selectionHoverShare").toDouble();
    const double inactiveShare = tokens->property("_selectionInactiveHoverShare").toDouble();
    QVERIFY2(std::abs(activeShare - (dark ? 0.08 : 0.07)) < 1e-9, qPrintable(QString::number(activeShare)));
    QVERIFY2(std::abs(inactiveShare - (dark ? 0.05 : 0.07)) < 1e-9, qPrintable(QString::number(inactiveShare)));
    for (const auto &[selectionToken, hoveredToken] : selections) {
        const QColor selected = colorOf(tokens, selectionToken);
        const QColor selectedHovered = colorOf(tokens, hoveredToken);
        const double share = selected == colorOf(tokens, "selection") ? activeShare : inactiveShare;
        QVERIFY2(channelDistance(selectedHovered, mixed(selected, text, share)) <= 1,
                 qPrintable(QLatin1String(hoveredToken) + QStringLiteral(" is ") + selectedHovered.name()));
        // A visible step, toward the text, yet less than the hover's.
        QVERIFY2(labDistance(selectedHovered, selected) >= 2.0
                     && labDistance(selectedHovered, selected) < labDistance(hovered, view),
                 qPrintable(QStringLiteral("%1 is %2 from %3; the hover %4 from the view")
                                .arg(selectedHovered.name())
                                .arg(labDistance(selectedHovered, selected))
                                .arg(selected.name())
                                .arg(labDistance(hovered, view))));
        QVERIFY(contrastRatio(selectedHovered, text) < contrastRatio(selected, text));
        for (const auto &[what, color] : texts) {
            QVERIFY2(contrastRatio(color, selectedHovered) >= 4.5, qPrintable(describeContrast(what, color, selectedHovered)));
        }
        const double figureContrast = tokens->property("rowFigureContrast").toDouble();
        for (const QColor &under : {selected, selectedHovered}) {
            QVERIFY2(contrastRatio(number.value<QColor>(), under) >= figureContrast,
                     qPrintable(describeContrast(QStringLiteral("selected number"), number.value<QColor>(), under)));
        }
    }

    // The hover's fade in animation time, to its end.
    SteppedAnimationDriver animations;
    const auto settle = [&animations] { (void)animations.step(1000); };

    // The library's rows: a selected row keeps its tint under the pointer.
    background->setProperty("selected", true);
    background->setProperty("hovered", true);
    settle();
    QCOMPARE(hoverTint->opacity(), 1.0);
    QVERIFY(sameColor(colorOf(tintRect, "color"), colorOf(tokens, "selection")));

    // The queue's: it steps to the hovered selection with the hover's fade,
    // and back.
    background->setProperty("hovered", false);
    settle();
    QCOMPARE(hoverTint->opacity(), 0.0);
    background->setProperty("selectedHover", true);
    QVERIFY(sameColor(colorOf(tintRect, "color"), colorOf(tokens, "selection")));
    background->setProperty("hovered", true);
    settle();
    QCOMPARE(hoverTint->opacity(), 1.0);
    QCOMPARE(background->property("selectionHoverLevel").toReal(), 1.0);
    QVERIFY(sameColor(colorOf(tintRect, "color"), colorOf(tokens, "selectionHovered")));
    background->setProperty("active", false);
    QVERIFY(sameColor(colorOf(tintRect, "color"), colorOf(tokens, "selectionInactiveHovered")));
    background->setProperty("hovered", false);
    settle();
    QCOMPARE(hoverTint->opacity(), 0.0);
    QVERIFY(sameColor(colorOf(tintRect, "color"), colorOf(tokens, "selectionInactive")));
    // Selection still changes at once, hovered or not.
    background->setProperty("active", true);
    background->setProperty("hovered", true);
    settle();
    QCOMPARE(hoverTint->opacity(), 1.0);
    background->setProperty("selected", false);
    QCOMPARE(colorOf(tintRect, "color").alphaF(), 0.0f);
    background->setProperty("selected", true);
    QVERIFY(sameColor(colorOf(tintRect, "color"), colorOf(tokens, "selectionHovered")));
}

void UiFoundationsTest::pressedQueueRowIntensifiesItsSelection_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// A selected queue row held down by the pointer has its own colour, the
// hovered selection it is pressed from at a higher saturation and the same
// luminance (it was the hovered selection's, so a press gave no feedback of
// its own): a visible step from the selection and from the hovered one,
// bluer than both, and so every text and mark a selected row draws keeps its
// contrast on it. It comes and goes at once, not with the hover's fade.
void UiFoundationsTest::pressedQueueRowIntensifiesItsSelection() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, kRowItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QQuickItem *background = itemNamed(root.get(), QStringLiteral("rowBackground"));
    QVERIFY(tokens != nullptr && background != nullptr);
    QQuickItem *tintRect = childNamed(background, QStringLiteral("rowBackgroundTint"));
    QVERIFY(tintRect != nullptr);

    const QColor selection = colorOf(tokens, "selection");
    const QColor hovered = colorOf(tokens, "selectionHovered");
    const QColor pressed = colorOf(tokens, "selectionPressed");
    QVERIFY2(labDistance(pressed, selection) >= 5.0 && labDistance(pressed, hovered) >= 5.0,
             qPrintable(QStringLiteral("%1 is %2 from the selection, %3 from the hovered one")
                            .arg(pressed.name())
                            .arg(labDistance(pressed, selection))
                            .arg(labDistance(pressed, hovered))));
    QVERIFY(labChroma(pressed) >= labChroma(hovered) + 4.0);
    QVERIFY(labChroma(pressed) >= labChroma(selection) + 4.0);
    QVERIFY2(std::abs(relativeLuminance(pressed) - relativeLuminance(hovered)) < 0.002,
             qPrintable(pressed.name() + QStringLiteral(" vs ") + hovered.name()));
    // A step past the hovered selection, not the loudest fill of the list:
    // in both themes some 6 ΔE from it and no more than 6 in chroma over the
    // selection (Breeze Light's #84d3fc was 12 ΔE from it, and 11 in chroma
    // over the selection).
    QVERIFY2(labDistance(pressed, hovered) <= 8.0 && labChroma(pressed) <= labChroma(selection) + 6.0,
             qPrintable(QStringLiteral("%1 is %2 from %3; chroma %4, the selection's %5")
                            .arg(pressed.name())
                            .arg(labDistance(pressed, hovered))
                            .arg(hovered.name())
                            .arg(labChroma(pressed))
                            .arg(labChroma(selection))));

    QVariant number;
    QVERIFY(QMetaObject::invokeMethod(tokens, "textTertiaryOn", Q_RETURN_ARG(QVariant, number),
                                      Q_ARG(QVariant, QVariant(true)), Q_ARG(QVariant, QVariant(true))));
    const QList<std::pair<QString, QColor>> texts{
        {QStringLiteral("text"), colorOf(tokens, "text")},
        {QStringLiteral("secondary"), colorOf(tokens, "textSecondarySelected")},
        {QStringLiteral("column"), colorOf(tokens, "textColumn")},
        {QStringLiteral("now"), colorOf(tokens, "nowSelected")},
        {QStringLiteral("selected number"), number.value<QColor>()},
    };
    for (const auto &[what, color] : texts) {
        QVERIFY2(contrastRatio(color, pressed) >= 4.5, qPrintable(describeContrast(what, color, pressed)));
    }
    QVERIFY2(contrastRatio(number.value<QColor>(), pressed) >= tokens->property("rowFigureContrast").toDouble(),
             qPrintable(describeContrast(QStringLiteral("selected number"), number.value<QColor>(), pressed)));
    const QColor mark = colorOf(tokens, "negativeSelected");
    QVERIFY2(contrastRatio(mark, pressed) >= 3.0, qPrintable(describeContrast(QStringLiteral("mark"), mark, pressed)));

    // The queue's row: hovered, selected, then held down and let go.
    SteppedAnimationDriver animations;
    background->setProperty("selectedHover", true);
    background->setProperty("selected", true);
    background->setProperty("hovered", true);
    (void)animations.step(1000);
    QVERIFY(sameColor(colorOf(tintRect, "color"), hovered));
    background->setProperty("pressed", true);
    QVERIFY(sameColor(colorOf(tintRect, "color"), pressed));
    background->setProperty("pressed", false);
    QVERIFY(sameColor(colorOf(tintRect, "color"), hovered));
    // An unselected row held down keeps the hover alone.
    background->setProperty("selected", false);
    background->setProperty("pressed", true);
    QCOMPARE(colorOf(tintRect, "color").alphaF(), 0.0f);
}

void UiFoundationsTest::selectedRowsKeepABoundary_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// A selected row under another selected row can have a 1 px rule across its
// top, so two selected rows read as two where a wrapped title leaves no gap
// of text between them. The rule is the row's tint mixed halfway toward
// the view: it reads on every selection tint, active, inactive and under
// the pointer, and stays quieter on the view than the tint is, in both
// themes. It is inset 8 px at each end, and only a selected row draws it:
// on the current row the ring is the boundary.
void UiFoundationsTest::selectedRowsKeepABoundary() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, kRowItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QQuickItem *background = itemNamed(root.get(), QStringLiteral("rowBackground"));
    QVERIFY(tokens != nullptr && background != nullptr);
    QQuickItem *rule = childNamed(background, QStringLiteral("rowBackgroundSelectionRule"));
    QQuickItem *tintRect = childNamed(background, QStringLiteral("rowBackgroundTint"));
    QVERIFY(rule != nullptr && tintRect != nullptr);
    // At rest, a row has none, nor does an unselected row that asks for it.
    QVERIFY(!rule->isVisible());
    background->setProperty("selectionRule", true);
    QVERIFY(!rule->isVisible());
    background->setProperty("selected", true);
    QVERIFY(rule->isVisible());
    QCOMPARE(rule->y(), 0.0);
    QCOMPARE(rule->height(), 1.0);
    QCOMPARE(rule->x(), 8.0);
    QCOMPARE(rule->x() + rule->width(), background->width() - 8.0);
    QVERIFY(rule->z() >= tintRect->z());

    const QColor view = colorOf(tokens, "view");
    SteppedAnimationDriver animations;
    for (const bool active : {true, false}) {
        for (const bool hovered : {false, true}) {
            background->setProperty("active", active);
            background->setProperty("selectedHover", hovered);
            background->setProperty("hovered", hovered);
            (void)animations.step(1000);
            const QString state = QStringLiteral("%1%2").arg(active ? QStringLiteral("active") : QStringLiteral("inactive"),
                                                            hovered ? QStringLiteral(", hovered") : QString());
            const QColor tint = colorOf(tintRect, "color");
            const QColor line = colorOf(rule, "color");
            QCOMPARE(line.alphaF(), 1.0f);
            QVERIFY2(channelDistance(line, mixed(tint, view, 0.5)) <= 1, qPrintable(state + QStringLiteral(": ") + hex(line)));
            QVERIFY2(contrastRatio(line, tint) >= 1.15,
                     qPrintable(describeContrast(state + QStringLiteral(", the rule on its tint"), line, tint)));
            QVERIFY2(contrastRatio(line, view) < contrastRatio(tint, view),
                     qPrintable(describeContrast(state + QStringLiteral(", the rule on the view"), line, view)));
        }
    }
    // The current row's ring is its boundary.
    background->setProperty("focused", true);
    QVERIFY(!rule->isVisible());
    background->setProperty("focused", false);
    background->setProperty("selectionRule", false);
    QVERIFY(!rule->isVisible());
}

void UiFoundationsTest::unreadableMarkReadsOnEveryRowBackground_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// An unreadable row's warning sign, in the negative colour as the status
// bar's, reads at 3:1 or more, a graphic's minimum, on every background a
// row of the library or the queue can have.
void UiFoundationsTest::unreadableMarkReadsOnEveryRowBackground() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);
    const QColor negative = colorOf(tokens, "negative");
    const QColor negativeSelected = colorOf(tokens, "negativeSelected");
    for (const char *background :
         {"view", "hoveredRow", "selection", "selectionInactive", "selectionHovered", "selectionInactiveHovered"}) {
        const QColor under = colorOf(tokens, background);
        const QColor mark = QByteArray(background).startsWith("selection") ? negativeSelected : negative;
        QVERIFY2(contrastRatio(mark, under) >= 3.0,
                 qPrintable(describeContrast(QLatin1String(background), mark, under)));
    }
}

void UiFoundationsTest::playNextPlaceReadsBesideTheRowNumber_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<QString>("plain");
    QTest::addColumn<QString>("hovered");
    QTest::addColumn<QString>("selected");
    QTest::addColumn<QString>("selectedHovered");
    QTest::newRow("breeze dark") << true << QStringLiteral("#3daee9") << QStringLiteral("#46b2ea")
                                 << QStringLiteral("#7dc9f0") << QStringLiteral("#b0def6");
    QTest::newRow("breeze light") << false << QStringLiteral("#126e9f") << QStringLiteral("#0f5b83")
                                  << QStringLiteral("#0e557a") << QStringLiteral("#0c4b6c");
}

// A queue row's place to play next is a figure as small as the row's
// number beside it, in the accent: on every state of the row it is the
// figures' rowFigureContrast, which subpixel antialiasing cannot take
// under 4.5:1 (at 4.5:1 the light hovered row drew its "1" at 3.86:1). At
// rest and on a selected row it keeps the accent's saturation, so it reads
// blue beside the grey number: held to the number's contrast there, the
// light place took the number's luminance, and a dark selected row's
// turned near white (#b0def6 beside #d1d6d3) on the row just marked. Under
// the pointer it steps up as the number does and is never the weaker of
// the two, on any selection tint the hover fades through. It keeps the
// accent's hue throughout.
void UiFoundationsTest::playNextPlaceReadsBesideTheRowNumber() {
    QFETCH(bool, dark);
    QFETCH(QString, plain);
    QFETCH(QString, hovered);
    QFETCH(QString, selected);
    QFETCH(QString, selectedHovered);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);

    const auto on = [tokens](const char *function, bool isSelected, bool isHovered) {
        QVariant color;
        QMetaObject::invokeMethod(tokens, function, Q_RETURN_ARG(QVariant, color),
                                  Q_ARG(QVariant, QVariant(isSelected)), Q_ARG(QVariant, QVariant(isHovered)));
        return color.value<QColor>();
    };
    const QColor view = colorOf(tokens, "view");
    const QColor hoveredRow = colorOf(tokens, "hoveredRow");
    const QColor dialogHovered = drawnOver(colorOf(tokens, "hover"), view);
    struct State {
        QString name;
        bool selected;
        bool hovered;
        QColor background;
    };
    QList<State> states{{QStringLiteral("plain"), false, false, view},
                        {QStringLiteral("hovered"), false, true, hoveredRow},
                        {QStringLiteral("hovered in a dialog"), false, true, dialogHovered}};
    // A selected row at rest, focused or not; under the pointer, on every
    // tint its hover fades between, and held down.
    for (const char *selection : {"selection", "selectionInactive"}) {
        states.append({QLatin1String(selection), true, false, colorOf(tokens, selection)});
    }
    for (const char *selection : {"selection", "selectionInactive", "selectionHovered", "selectionInactiveHovered",
                                  "selectionPressed"}) {
        states.append({QLatin1String(selection) + QStringLiteral(" hovered"), true, true, colorOf(tokens, selection)});
    }
    const double figureContrast = tokens->property("rowFigureContrast").toDouble();
    const QColor accent = colorOf(tokens, "accent");
    for (const State &state : states) {
        const QColor place = on("playNextOn", state.selected, state.hovered);
        const QColor number = on("textTertiaryOn", state.selected, state.hovered);
        const double placeContrast = contrastRatio(place, state.background);
        const double numberContrast = contrastRatio(number, state.background);
        const QString described = state.name + QStringLiteral(": ")
            + describeContrast(QStringLiteral("place"), place, state.background) + QStringLiteral(", ")
            + describeContrast(QStringLiteral("number"), number, state.background);
        QVERIFY2(placeContrast >= figureContrast, qPrintable(described));
        if (state.hovered) {
            QVERIFY2(placeContrast >= numberContrast, qPrintable(described));
        } else {
            // The accent's saturation, moved in lightness only.
            QVERIFY2(std::abs(place.hslSaturationF() - accent.hslSaturationF()) <= 0.02,
                     qPrintable(state.name + QStringLiteral(": ") + place.name() + QStringLiteral(" from ")
                                + accent.name()));
        }
        // The accent's hue.
        QVERIFY2(std::abs(place.hslHueF() - accent.hslHueF()) <= 0.02,
                 qPrintable(state.name + QStringLiteral(": ") + place.name() + QStringLiteral(" from ") + accent.name()));
    }
    // The tokens as Breeze draws them.
    QCOMPARE(colorOf(tokens, "playNext").name(), plain);
    QCOMPARE(colorOf(tokens, "playNextHovered").name(), hovered);
    QCOMPARE(colorOf(tokens, "playNextSelected").name(), selected);
    QCOMPARE(colorOf(tokens, "playNextSelectedHovered").name(), selectedHovered);
    // On dark, the view keeps the accent itself.
    if (dark) {
        QVERIFY(sameColor(colorOf(tokens, "playNext"), accent));
    }
    // A selected row's place reads blue, not as a second near-white or
    // near-navy number: it keeps the accent's saturation, which the number
    // beside it has little of.
    const QColor selectedNumber = on("textTertiaryOn", true, false);
    QVERIFY2(colorOf(tokens, "playNextSelected").hslSaturationF() - selectedNumber.hslSaturationF() >= 0.5,
             qPrintable(colorOf(tokens, "playNextSelected").name() + QStringLiteral(" beside ")
                        + selectedNumber.name()));
}

void UiFoundationsTest::rowBackgroundShowsEachState_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// Each state of a row in turn: its hover, its tint and its focus ring.
void UiFoundationsTest::rowBackgroundShowsEachState() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, kRowItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QQuickItem *row = itemNamed(root.get(), QStringLiteral("row"));
    QQuickItem *background = itemNamed(root.get(), QStringLiteral("rowBackground"));
    QVERIFY(tokens != nullptr && row != nullptr && background != nullptr);
    QQuickItem *hoverTint = childNamed(background, QStringLiteral("rowBackgroundHover"));
    QQuickItem *tintRect = childNamed(background, QStringLiteral("rowBackgroundTint"));
    QVERIFY(hoverTint != nullptr && tintRect != nullptr);
    QObject *border = tintRect->property("border").value<QObject *>();
    QVERIFY(border != nullptr);

    // The row's tints run to its right edge, under an overlay scrollbar; a
    // list whose scrollbar takes a lane leaves it free.
    QCOMPARE(background->x(), 0.0);
    QCOMPARE(background->width(), row->width());
    QCOMPARE(background->height(), row->height());
    background->setProperty("scrollbarLane", 8);
    QCOMPARE(background->width(), row->width() - 8.0);
    background->setProperty("scrollbarLane", 0);

    struct State {
        const char *name;
        bool hovered;
        bool selected;
        bool active;
        bool focused;
        // The tint's token, or none.
        const char *tint;
    };
    const QList<State> states{
        {"rest", false, false, true, false, nullptr},
        {"hovered", true, false, true, false, nullptr},
        {"selected", false, true, true, false, "selection"},
        {"selected without focus", false, true, false, false, "selectionInactive"},
        {"selected and focused", true, true, true, true, "selection"},
        {"focused, not selected", false, false, true, true, nullptr},
    };
    // The hover's fade in animation time, to its end.
    SteppedAnimationDriver animations;
    for (const State &state : states) {
        const QByteArray name(state.name);
        background->setProperty("hovered", state.hovered);
        background->setProperty("selected", state.selected);
        background->setProperty("active", state.active);
        background->setProperty("focused", state.focused);
        (void)animations.step(1000);

        QVERIFY2(hoverTint->opacity() == (state.hovered ? 1.0 : 0.0), name.constData());
        QVERIFY2(hoverTint->isVisible() == state.hovered, name.constData());
        QVERIFY2(sameColor(colorOf(hoverTint, "color"), colorOf(tokens, "hover")),
                 qPrintable(colorOf(hoverTint, "color").name(QColor::HexArgb) + QStringLiteral(" vs ")
                            + colorOf(tokens, "hover").name(QColor::HexArgb)));
        QVERIFY2(tintRect->isVisible() == (state.selected || state.focused), name.constData());
        if (state.tint == nullptr) {
            QVERIFY2(colorOf(tintRect, "color").alphaF() == 0.0f, name.constData());
        } else {
            QVERIFY2(sameColor(colorOf(tintRect, "color"), colorOf(tokens, state.tint)), name.constData());
        }
        QVERIFY2(border->property("width").toReal() == (state.focused ? 1.0 : 0.0), name.constData());
        QVERIFY2(channelDistance(colorOf(border, "color"), colorOf(tokens, "focusRing")) == 0, name.constData());
        // The ring and the tint are one rectangle: the row's, or, with the
        // ring, 1 px in from its sides, apart from a pane's divider or the
        // window's edge there; with a scrollbar's lane, which keeps it
        // clear, on the right only up to the lane.
        const qreal inset = state.focused ? 1.0 : 0.0;
        QVERIFY2(tintRect->x() == inset && tintRect->y() == 0.0
                     && tintRect->width() == background->width() - 2 * inset
                     && tintRect->height() == background->height(),
                 name.constData());
        if (state.focused) {
            background->setProperty("scrollbarLane", 8);
            QVERIFY2(tintRect->x() == 1.0 && tintRect->width() == background->width() - 1.0, name.constData());
            background->setProperty("scrollbarLane", 0);
        }
    }
}

// The focused, selected row draws its 1 px ring 1 px in from the row's
// sides, over its tint, which stays flush with the row's sides as on the
// selected rows beside it (inset with the ring, the current row of a run of
// selected rows stepped its tint 1 px in), and nothing beyond the row.
void UiFoundationsTest::rowBackgroundKeepsTheFocusedRowsTintFlush() {
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeDark, kRowItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QQuickItem *row = itemNamed(root.get(), QStringLiteral("row"));
    QQuickItem *background = itemNamed(root.get(), QStringLiteral("rowBackground"));
    QVERIFY(tokens != nullptr && row != nullptr && background != nullptr);
    background->setProperty("selected", true);
    background->setProperty("focused", true);

    const QImage image = window->grabWindow();
    QVERIFY(!image.isNull());
    const qreal scale = grabScale(image, window);
    const QPointF topLeft = background->mapToScene(QPointF(0, 0)) * scale;
    const qreal width = background->width() * scale;
    const qreal height = background->height() * scale;
    const qreal middle = topLeft.y() + height / 2;
    const QColor ring = colorOf(tokens, "focusRing");
    const QColor selection = colorOf(tokens, "selection");
    const QColor view = colorOf(tokens, "view");
    const auto expectPixel = [&](const QPointF &point, const QColor &wanted, const char *what) {
        const QColor actual = pixelAt(image, point);
        QVERIFY2(channelDistance(actual, wanted) <= 2,
                 qPrintable(QStringLiteral("%1 at %2,%3 is %4, not %5")
                                .arg(QLatin1String(what))
                                .arg(point.x())
                                .arg(point.y())
                                .arg(actual.name(), wanted.name())));
    };
    expectPixel(QPointF(topLeft.x() + 0.5 * scale, middle), selection, "the tint at the row's left edge");
    expectPixel(QPointF(topLeft.x() + 1.5 * scale, middle), ring, "the ring's left edge");
    expectPixel(QPointF(topLeft.x() + width - 1.5 * scale, middle), ring, "the ring's right edge");
    expectPixel(QPointF(topLeft.x() + width - 0.5 * scale, middle), selection, "the tint at the row's right edge");
    expectPixel(QPointF(topLeft.x() + width / 2, topLeft.y() + 0.5), ring, "the ring's top edge");
    expectPixel(QPointF(topLeft.x() + 2.5 * scale, middle), selection, "the tint inside the ring");
    expectPixel(QPointF(topLeft.x() + width + 4 * scale, middle), view, "beyond the row");
}

void UiFoundationsTest::regionHeaderLaysOutNameTotalsAndHairline() {
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeLight, QStringLiteral(R"QML(
        Components.RegionHeader {
            objectName: "header"
            width: 400
            uiPalette: tokens
            title: "Library"
            totals: "12 artists · 28 albums · 176 tracks"

            Label {
                objectName: "trailingLabel"
                text: "Length"
            }
        }
)QML")),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QQuickItem *header = itemNamed(root.get(), QStringLiteral("header"));
    QVERIFY(tokens != nullptr && header != nullptr);
    QQuickItem *title = childNamed(header, QStringLiteral("regionHeaderTitle"));
    QQuickItem *totals = childNamed(header, QStringLiteral("regionHeaderTotals"));
    QQuickItem *hairline = childNamed(header, QStringLiteral("regionHeaderHairline"));
    QQuickItem *trailing = childNamed(header, QStringLiteral("trailingLabel"));
    QVERIFY(title != nullptr && totals != nullptr && hairline != nullptr && trailing != nullptr);

    // A row tall, with a hairline under it.
    QCOMPARE(header->height(), tokens->property("rowHeight").toReal());
    QCOMPARE(hairline->height(), 1.0);
    QCOMPARE(hairline->width(), header->width());
    QCOMPARE(hairline->y(), header->height() - 1.0);
    QVERIFY2(sameColor(colorOf(hairline, "color"), colorOf(tokens, "hairline")), qPrintable(colorOf(hairline, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(tokens, "hairline").name(QColor::HexArgb)));

    // The name, small and semibold in the text colour, 12 px in; then 8 px;
    // then the totals, small and tabular in the tertiary colour.
    const QPointF titleOrigin = title->mapToItem(header, QPointF(0, 0));
    const QPointF totalsOrigin = totals->mapToItem(header, QPointF(0, 0));
    QCOMPARE(titleOrigin.x(), 12.0);
    // The layout puts items on whole pixels.
    QVERIFY(std::abs(totalsOrigin.x() - (titleOrigin.x() + title->width() + 8.0)) <= 1.0);
    // The whole name, on whole pixels: never a fraction short, which
    // would elide it.
    QCOMPARE(title->width(), std::ceil(title->implicitWidth()));
    QVERIFY(!title->property("truncated").toBool());
    const QFont titleFont = title->property("font").value<QFont>();
    const QFont totalsFont = totals->property("font").value<QFont>();
    const qreal smallPointSize = tokens->property("smallPointSize").toReal();
    QCOMPARE(titleFont.pointSizeF(), smallPointSize);
    QCOMPARE(titleFont.weight(), QFont::DemiBold);
    QCOMPARE(totalsFont.pointSizeF(), smallPointSize);
    QCOMPARE(totalsFont.weight(), QFont::Normal);
    QVERIFY(totalsFont.featureTags().contains(QFont::Tag("tnum")));
    QCOMPARE(totalsFont.featureValue(QFont::Tag("tnum")), 1u);
    QVERIFY2(sameColor(colorOf(title, "color"), colorOf(tokens, "text")), qPrintable(colorOf(title, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(tokens, "text").name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(totals, "color"), colorOf(tokens, "textTertiary")), qPrintable(colorOf(totals, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(tokens, "textTertiary").name(QColor::HexArgb)));
    // Both centred in the row above the hairline.
    QVERIFY(std::abs(titleOrigin.y() + title->height() / 2 - (header->height() - 1.0) / 2) <= 0.5);

    // Items declared inside it go at its right end.
    const QPointF trailingOrigin = trailing->mapToItem(header, QPointF(0, 0));
    QCOMPARE(trailingOrigin.x() + trailing->width(), header->width());

    QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(header);
    QVERIFY(accessible != nullptr);
    QCOMPARE(accessible->role(), QAccessible::Heading);
    QCOMPARE(accessible->text(QAccessible::Name), QStringLiteral("Library, 12 artists · 28 albums · 176 tracks"));

    // Without totals, only the name.
    header->setProperty("totals", QString());
    QVERIFY(!totals->isVisible());
    QCOMPARE(accessible->text(QAccessible::Name), QStringLiteral("Library"));

    // Narrow, the totals drop whole totals rather than run into the right
    // end or end in a part of one; the header still names them all.
    header->setProperty("totals", QStringLiteral("12 artists · 28 albums · 176 tracks"));
    header->setWidth(180);
    QTRY_VERIFY(totals->property("text").toString() != QStringLiteral("12 artists · 28 albums · 176 tracks"));
    QVERIFY(totals->isVisible());
    QVERIFY2(QStringList({QStringLiteral("12 artists"), QStringLiteral("12 artists · 28 albums")})
                 .contains(totals->property("text").toString()),
             qPrintable(totals->property("text").toString()));
    QVERIFY(!totals->property("truncated").toBool());
    QVERIFY(totals->mapToItem(header, QPointF(totals->width(), 0)).x() <= trailing->mapToItem(header, QPointF(0, 0)).x());
    QCOMPARE(accessible->text(QAccessible::Name), QStringLiteral("Library, 12 artists · 28 albums · 176 tracks"));
}

// A compact header shows its compact totals however much room it has, so
// a region whose whole totals fit some widths and not others reads the same
// in every window (the queue's at a large font); its accessible name keeps
// the whole totals. Not compact, the same header shows them whole.
void UiFoundationsTest::compactRegionHeaderShowsItsCompactTotals() {
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeDark, QStringLiteral(R"QML(
        Components.RegionHeader {
            objectName: "header"
            width: 900
            uiPalette: tokens
            title: "Queue"
            totals: "50 tracks · 1:05:52"
            compactTotals: "50 tracks"
            compact: true
        }
)QML")),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *header = itemNamed(root.get(), QStringLiteral("header"));
    QVERIFY(header != nullptr);
    QQuickItem *totals = childNamed(header, QStringLiteral("regionHeaderTotals"));
    QVERIFY(totals != nullptr);
    QTRY_COMPARE(totals->property("text").toString(), QStringLiteral("50 tracks"));
    QVERIFY(totals->isVisible());
    QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(header);
    QVERIFY(accessible != nullptr);
    QCOMPARE(accessible->text(QAccessible::Name), QStringLiteral("Queue, 50 tracks · 1:05:52"));

    header->setProperty("compact", false);
    QTRY_COMPARE(totals->property("text").toString(), QStringLiteral("50 tracks · 1:05:52"));
    QVERIFY(!totals->property("truncated").toBool());
}

void UiFoundationsTest::regionHeaderGivesUpTheTotalsBeforeTheName_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("default font") << 0.0;
    QTest::newRow("24 pt") << 24.0;
}

// However narrow the header, its name stays whole while there is room for
// it: the totals drop whole totals first, down to their first total, and
// then go. They never run into the name or the items at the right end.
void UiFoundationsTest::regionHeaderGivesUpTheTotalsBeforeTheName() {
    QFETCH(qreal, pointSize);
    const ScopedApplicationFont font(pointSize);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeDark, QStringLiteral(R"QML(
        Components.RegionHeader {
            objectName: "header"
            width: 900
            uiPalette: tokens
            title: "Library"
            totals: "13 artists · 29 albums · 180 tracks"

            Label {
                objectName: "trailingLabel"
                text: "Length"
            }
        }
)QML")),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *header = itemNamed(root.get(), QStringLiteral("header"));
    QVERIFY(header != nullptr);
    QQuickItem *title = childNamed(header, QStringLiteral("regionHeaderTitle"));
    QQuickItem *totals = childNamed(header, QStringLiteral("regionHeaderTotals"));
    QQuickItem *trailing = childNamed(header, QStringLiteral("trailingLabel"));
    QVERIFY(title != nullptr && totals != nullptr && trailing != nullptr);
    // Between the name and the totals, a gap that grows with the font: 8 px
    // at the default font, 16 px at 24 pt (a fixed 8 px ran them together
    // beside 30 px type).
    const qreal gap = header->property("totalsGap").toReal();
    const qreal rowHeight = root->property("tokens").value<QObject *>()->property("rowHeight").toReal();
    QCOMPARE(gap, std::round(8 * std::min(2.0, rowHeight / 26)));
    if (pointSize >= 24.0) {
        QCOMPARE(gap, 16.0);
    }
    const qreal titleWidth = std::ceil(title->implicitWidth());
    const qreal leftInset = header->property("leftInset").toReal();
    const qreal fixed = leftInset + titleWidth + header->property("rightInset").toReal() + trailing->implicitWidth();
    const QFont totalsFont = totals->property("font").value<QFont>();
    const qreal firstTotal = QFontMetricsF(totalsFont).horizontalAdvance(QStringLiteral("13 artists"));

    const QString allTotals = QStringLiteral("13 artists · 29 albums · 180 tracks");
    const QStringList wholeTotals{QStringLiteral("13 artists"), QStringLiteral("13 artists · 29 albums"), allTotals};
    bool sawShortened = false;
    bool sawDropped = false;
    for (qreal width = std::ceil(fixed + gap + totals->implicitWidth() + 40); width >= fixed; width -= 3) {
        header->setWidth(width);
        const QByteArray at = QByteArray("width ") + QByteArray::number(width);
        // Laid out again; the items declared inside stay at the right end.
        QTRY_COMPARE(trailing->mapToItem(header, QPointF(trailing->width(), 0)).x(), width);
        // Shown while there is room for the first total, give or take the
        // rounding of a pixel.
        const qreal room = width - fixed - gap;
        if (room >= firstTotal + 1) {
            QTRY_VERIFY2(totals->isVisible(), at.constData());
        } else if (room < firstTotal - 1) {
            QTRY_VERIFY2(!totals->isVisible(), at.constData());
        }
        // The whole name, from the inset.
        QTRY_COMPARE(title->width(), titleWidth);
        QVERIFY2(!title->property("truncated").toBool(), at.constData());
        QCOMPARE(title->mapToItem(header, QPointF(0, 0)).x(), leftInset);
        const qreal trailingLeft = trailing->mapToItem(header, QPointF(0, 0)).x();
        if (totals->isVisible()) {
            const qreal totalsLeft = totals->mapToItem(header, QPointF(0, 0)).x();
            QVERIFY2(totalsLeft >= leftInset + titleWidth + gap - 1, at.constData());
            QVERIFY2(totalsLeft + totals->width() <= trailingLeft + 0.5, at.constData());
            // At least its first total shows, and only whole totals: never
            // a part of one, as "29 a…".
            QVERIFY2(totals->width() >= std::floor(firstTotal) - 1, at.constData());
            const QString shown = totals->property("text").toString();
            QVERIFY2(wholeTotals.contains(shown), qPrintable(QString::fromLatin1(at) + QStringLiteral(": ") + shown));
            QVERIFY2(!totals->property("truncated").toBool(), qPrintable(QString::fromLatin1(at) + QStringLiteral(": ") + shown));
            sawShortened = sawShortened || shown != allTotals;
        } else {
            sawDropped = true;
        }
    }
    QVERIFY(sawShortened);
    QVERIFY(sawDropped);
}

namespace {

const QString kPlotItems = QStringLiteral(R"QML(
        Rectangle {
            id: plot
            objectName: "plot"
            property var plotColors: tokens.plotColors(plotMode)
            property int plotMode: 0
            x: 16
            y: 16
            width: 300
            height: 120
            color: plotColors.plotBg

            Components.PlotPlate {
                objectName: "lanePlate"
                x: 5
                y: 5
                plotColors: plot.plotColors
                uiPalette: tokens
                text: "L"
            }

            Components.PlotPlate {
                objectName: "switchPlate"
                x: 200
                y: 40
                plotColors: plot.plotColors
                uiPalette: tokens

                Components.PlotToolButton {
                    objectName: "firstButton"
                    plotColors: plot.plotColors
                    uiPalette: tokens
                    text: "Spectrogram"
                    icon.name: "ferrous-fixture-square"
                    checkable: true
                    checked: true
                }

                Components.PlotToolButton {
                    objectName: "secondButton"
                    plotColors: plot.plotColors
                    uiPalette: tokens
                    text: "Mute L"
                    glyphText: "M"
                    checkable: true
                }
            }
        }
)QML");

} // namespace

void UiFoundationsTest::plotPlateLabelHasAnEdgeOutside() {
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeDark, kPlotItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *plot = itemNamed(root.get(), QStringLiteral("plot"));
    QQuickItem *label = itemNamed(root.get(), QStringLiteral("lanePlate"));
    QQuickItem *switchPlate = itemNamed(root.get(), QStringLiteral("switchPlate"));
    QVERIFY(plot != nullptr && label != nullptr && switchPlate != nullptr);
    QObject *plotColors = plot->property("plotColors").value<QObject *>();
    QVERIFY(plotColors != nullptr);

    // A lane label: at least 20 px square, 6 px either side of its text,
    // with a 3 px radius, its text small, semibold, in the plot's text colour.
    QCOMPARE(label->height(), 20.0);
    QQuickItem *text = childNamed(label, QStringLiteral("plotPlateLabel"));
    QVERIFY(text != nullptr);
    QCOMPARE(label->width(), std::max(20.0, text->width() + 12.0));
    QVERIFY2(sameColor(colorOf(text, "color"), colorOf(plotColors, "plotText")), qPrintable(colorOf(text, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(plotColors, "plotText").name(QColor::HexArgb)));
    QCOMPARE(text->property("font").value<QFont>().weight(), QFont::DemiBold);
    QQuickItem *fill = childNamed(label, QStringLiteral("plotPlateFill"));
    QQuickItem *edge = childNamed(label, QStringLiteral("plotPlateEdge"));
    QVERIFY(fill != nullptr && edge != nullptr);
    QVERIFY2(sameColor(colorOf(fill, "color"), colorOf(plotColors, "plotPlate")), qPrintable(colorOf(fill, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(plotColors, "plotPlate").name(QColor::HexArgb)));
    QCOMPARE(fill->property("radius").toReal(), 3.0);
    // The edge is 1 px outside the plate.
    QCOMPARE(edge->x(), -1.0);
    QCOMPARE(edge->y(), -1.0);
    QCOMPARE(edge->width(), label->width() + 2.0);
    QCOMPARE(edge->height(), label->height() + 2.0);
    QObject *edgeBorder = edge->property("border").value<QObject *>();
    QCOMPARE(edgeBorder->property("width").toReal(), 1.0);
    QVERIFY2(sameColor(colorOf(edgeBorder, "color"), colorOf(plotColors, "plotPlateEdge")), qPrintable(colorOf(edgeBorder, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(plotColors, "plotPlateEdge").name(QColor::HexArgb)));
    QCOMPARE(colorOf(edge, "color").alphaF(), 0.0f);

    // A plate of two 24 px buttons: 2 px around them and between them.
    QCOMPARE(switchPlate->width(), 2.0 + 24.0 + 2.0 + 24.0 + 2.0);
    QCOMPARE(switchPlate->height(), 28.0);
    QQuickItem *first = itemNamed(root.get(), QStringLiteral("firstButton"));
    QQuickItem *second = itemNamed(root.get(), QStringLiteral("secondButton"));
    QVERIFY(first != nullptr && second != nullptr);
    QCOMPARE(first->mapToItem(switchPlate, QPointF(0, 0)), QPointF(2, 2));
    QCOMPARE(second->mapToItem(switchPlate, QPointF(0, 0)), QPointF(28, 2));
    QCOMPARE(childNamed(switchPlate, QStringLiteral("plotPlateFill"))->property("radius").toReal(), 4.0);

    // The plate takes the plot's colours: the waveform's in waveform mode.
    QObject *tokens = root->property("tokens").value<QObject *>();
    plot->setProperty("plotMode", 1);
    QObject *waveform = tokens->property("waveformPlot").value<QObject *>();
    QVERIFY2(sameColor(colorOf(fill, "color"), colorOf(waveform, "plotPlate")), qPrintable(colorOf(fill, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(waveform, "plotPlate").name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(edgeBorder, "color"), colorOf(waveform, "plotPlateEdge")), qPrintable(colorOf(edgeBorder, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(waveform, "plotPlateEdge").name(QColor::HexArgb)));
    QVERIFY2(sameColor(colorOf(text, "color"), colorOf(waveform, "plotText")), qPrintable(colorOf(text, "color").name(QColor::HexArgb) + QStringLiteral(" vs ") + colorOf(waveform, "plotText").name(QColor::HexArgb)));
}

void UiFoundationsTest::plotPlateLabelHoldsItsLine_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::addColumn<qreal>("textScale");
    QTest::addColumn<bool>("compact");
    for (const qreal points : {10.0, 16.0, 24.0}) {
        for (const qreal scale : {1.0, 1.2}) {
            for (const bool compact : {false, true}) {
                QTest::addRow("%g pt, %g, %s", points, scale, compact ? "compact" : "label")
                    << points << scale << compact;
            }
        }
    }
}

// A lane label's box holds its text's line: as tall as its capitals and the
// room around them, and never shorter than the line (over the whole screen
// at 24 pt, the "L" and "R" were 3 px taller than their 45 px box). The
// window's labels keep their height, 20 px and 16 px compact at 10 pt.
void UiFoundationsTest::plotPlateLabelHoldsItsLine() {
    QFETCH(qreal, pointSize);
    QFETCH(qreal, textScale);
    QFETCH(bool, compact);
    const ScopedApplicationFont font(pointSize);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeDark, QStringLiteral(R"QML(
        Components.PlotPlate {
            objectName: "label"
            x: 16
            y: 16
            plotColors: tokens.spectrogramPlot
            uiPalette: tokens
            text: "L"
            compact: %1
            textScale: %2
        }
)QML").arg(compact ? QStringLiteral("true") : QStringLiteral("false")).arg(textScale)),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *label = itemNamed(root.get(), QStringLiteral("label"));
    QVERIFY(label != nullptr);
    QQuickItem *text = childNamed(label, QStringLiteral("plotPlateLabel"));
    QVERIFY(text != nullptr);
    const QFont textFont = text->property("font").value<QFont>();
    const QFontMetricsF metrics(textFont);
    const QString at = QStringLiteral("%1 pt at %2: the box %3 px, its line %4 px")
                           .arg(pointSize).arg(textScale).arg(text->height()).arg(text->implicitHeight());
    // The line as the font gives it, whole; the text item's own rounds its
    // ascent and its descent up apart, up to a pixel more.
    QVERIFY2(std::ceil(metrics.height()) <= text->height(), qPrintable(at));
    QVERIFY2(text->implicitHeight() <= text->height() + 1.0, qPrintable(at));
    QCOMPARE(label->height(), text->height());
    // Otherwise the capitals' room, as before.
    const qreal fontScale = qMax(1.0, pointSize / 10.0);
    const qreal capitals = qMax(compact ? 16.0 : 20.0,
                                std::ceil(metrics.tightBoundingRect(QStringLiteral("E")).height())
                                    + 2 * std::round((compact ? 3 : 4) * fontScale));
    QCOMPARE(label->height(), qMax(capitals, std::ceil(metrics.height())));
    if (pointSize == 10.0 && textScale == 1.0) {
        QCOMPARE(label->height(), compact ? 16.0 : 20.0);
    }
}

void UiFoundationsTest::smallControlsScaleWithALargeFont_data() {
    QTest::addColumn<qreal>("pointSize");
    QTest::newRow("10 pt") << 10.0;
    QTest::newRow("24 pt") << 24.0;
}

// The plot's and the viewers' small tool buttons and their glyphs are 24
// and 16 px at the default 10 pt font, and grow with a larger one as the
// transport's do: the glyph by the font's share of 10 pt, the button 4 px
// more around it. A lane label's plate holds its text's line, 20 px tall
// at the default font, with 6 px either side of the text.
void UiFoundationsTest::smallControlsScaleWithALargeFont() {
    QFETCH(qreal, pointSize);
    const int iconSize = qRound(16 * pointSize / 10);
    const int buttonSize = iconSize + 8;
    const ScopedApplicationFont font(pointSize);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeDark, kPlotItems + QStringLiteral(R"QML(
        Components.ViewerToolButton {
            objectName: "viewerButton"
            x: 16
            y: 160
            uiPalette: tokens
            text: "Close"
            icon.name: "ferrous-fixture-square"
        }
)QML")),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *plotButton = itemNamed(root.get(), QStringLiteral("firstButton"));
    QQuickItem *letterButton = itemNamed(root.get(), QStringLiteral("secondButton"));
    QQuickItem *viewerButton = itemNamed(root.get(), QStringLiteral("viewerButton"));
    QQuickItem *label = itemNamed(root.get(), QStringLiteral("lanePlate"));
    QVERIFY(plotButton && letterButton && viewerButton && label);
    QQuickItem *plotIcon = childNamed(plotButton, QStringLiteral("plotToolButtonIcon"));
    QQuickItem *viewerIcon = childNamed(viewerButton, QStringLiteral("viewerToolButtonIcon"));
    QQuickItem *text = childNamed(label, QStringLiteral("plotPlateLabel"));
    QVERIFY(plotIcon && viewerIcon && text);

    for (QQuickItem *button : {plotButton, letterButton, viewerButton}) {
        QCOMPARE(button->size(), QSizeF(buttonSize, buttonSize));
    }
    for (QQuickItem *icon : {plotIcon, viewerIcon}) {
        QCOMPARE(icon->size(), QSizeF(iconSize, iconSize));
    }
    // The M of Mute stays inside its button.
    QQuickItem *letter = childNamed(letterButton, QStringLiteral("plotToolButtonGlyph"));
    QVERIFY(letter != nullptr);
    QVERIFY(letter->implicitHeight() <= buttonSize);

    // The plates' letters, the lane's and the M, drawn as curves with grey
    // antialiasing at any font size, DemiBold (the platform's subpixel
    // antialiasing fringed them in colour).
    for (QQuickItem *item : {text, letter}) {
        QCOMPARE(item->property("renderType").toInt(), 2 /* Text.CurveRendering */);
        QCOMPARE(item->property("font").value<QFont>().weight(), QFont::DemiBold);
    }

    // The plot's text, the lane label's and the M, at least 11 px at the
    // default font and growing with a larger one, as the rest of the
    // design's small text.
    for (QQuickItem *item : {text, letter}) {
        const int pixels = QFontInfo(item->property("font").value<QFont>()).pixelSize();
        QVERIFY2(pixels >= std::max(11.0, 11.0 * pointSize / 10.0), qPrintable(QString::number(pixels)));
    }

    // The lane label's plate: its text whole inside it, 6 px either side,
    // to the next whole pixel.
    QCOMPARE(label->width(), std::max(20.0, std::ceil(text->width() + 12.0)));
    QVERIFY2(text->implicitHeight() <= label->height(),
             qPrintable(QStringLiteral("%1 > %2").arg(text->implicitHeight()).arg(label->height())));
    if (pointSize == 10.0) {
        QCOMPARE(label->height(), 20.0);
    } else {
        // A larger font's is its capitals and the room around them, in
        // step with the font, not the text's line and more: a letter's
        // chip is no tombstone.
        const qreal capitals = QFontMetricsF(text->property("font").value<QFont>()).capHeight();
        QVERIFY2(label->height() >= capitals + 12 && label->height() <= text->implicitHeight() + 4,
                 qPrintable(QStringLiteral("%1 for capitals of %2 on a line of %3")
                                .arg(label->height()).arg(capitals).arg(text->implicitHeight())));
    }
}

void UiFoundationsTest::plotSegmentHoverIsAnOutlineNotTheChosenFill_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("plotMode");
    QTest::newRow("spectrogram, dark") << true << 0;
    QTest::newRow("spectrogram, light") << false << 0;
    QTest::newRow("waveform, dark") << true << 1;
    QTest::newRow("waveform, light") << false << 1;
}

// A segment of a plate's choices, as the visualization's mode switch,
// under the pointer while another is the chosen one: a different shape
// from the chosen one's solid fill, a 1 px outline on the button's own
// bounds and corners, as the fill is, with its glyph at 85 %, the two fading in together, whole only while pressed. A
// wash of the text colour gave the hovered one the chosen one's filled
// silhouette, so for the whole hover both read as chosen (2.03:1 apart on
// the spectrogram, H28), and fainter ones told the target only by the
// glyph's brightening. As drawn, in both themes and on both plots: the
// outline the text colour 4.5:1 on the plate, dark or light (at 3.15:1 on
// the dark plates, the chosen fill's step, it read as a faint edge beside
// the light one's), with the plate inside it, where the chosen one is
// its fill. The chosen fill is 3:1 on a dark plate with room to spare (3:1
// as reckoned came to 2.98:1 over the spectrogram, where the translucent
// plate is a step lighter), so the choice reads by its fill rather than
// its edge alone; on the light plate it is the other way round, the dark
// text at 7:1 with its glyph in the plate's colour (a 2.6:1 mid-grey under
// a dark glyph read as a muddy box). Inset 2 px with a 2 px radius, the
// outline read as a smaller box than the chosen fill beside it, 1 px from
// the glyph (H29); on the bounds, it is 3 px clear of a 16 px glyph.
void UiFoundationsTest::plotSegmentHoverIsAnOutlineNotTheChosenFill() {
    QFETCH(bool, dark);
    QFETCH(int, plotMode);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, kPlotItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *plot = itemNamed(root.get(), QStringLiteral("plot"));
    QVERIFY(plot != nullptr);
    plot->setProperty("plotMode", plotMode);
    QObject *plotColors = plot->property("plotColors").value<QObject *>();
    QVERIFY(plotColors != nullptr);
    QQuickItem *chosen = itemNamed(root.get(), QStringLiteral("firstButton"));
    QQuickItem *other = itemNamed(root.get(), QStringLiteral("secondButton"));
    QVERIFY(chosen != nullptr && other != nullptr);
    for (QQuickItem *button : {chosen, other}) {
        QVERIFY(button->setProperty("segment", true));
    }
    QVERIFY(chosen->property("checked").toBool());
    QVERIFY(!other->property("checked").toBool());
    QQuickItem *wash = childNamed(other, QStringLiteral("plotToolButtonHover"));
    QQuickItem *outline = childNamed(other, QStringLiteral("plotToolButtonHoverEdge"));
    QQuickItem *chosenOutline = childNamed(chosen, QStringLiteral("plotToolButtonHoverEdge"));
    QQuickItem *fill = childNamed(chosen, QStringLiteral("plotToolButtonChecked"));
    QQuickItem *letter = childNamed(other, QStringLiteral("plotToolButtonGlyph"));
    QVERIFY(wash != nullptr && outline != nullptr && chosenOutline != nullptr && fill != nullptr
            && letter != nullptr);
    QVERIFY(!outline->isVisible());

    // The pointer over the other one, in animation time: from off the
    // plate, as QTest leaves a move to where it already is out. Part way,
    // the outline and the glyph's brightening go together.
    SteppedAnimationDriver animations;
    QTest::mouseMove(window, QPoint(2, 2));
    QTest::mouseMove(window, other->mapToScene(QPointF(12, 12)).toPoint());
    QTRY_VERIFY(other->property("hovered").toBool());
    (void)animations.step(32);
    const qreal partWay = outline->opacity();
    QVERIFY2(partWay > 0.05 && partWay < 0.95, qPrintable(QString::number(partWay)));
    QVERIFY2(std::abs(letter->opacity() - (0.72 + 0.13 * partWay)) < 0.005,
             qPrintable(QStringLiteral("glyph %1 with the outline at %2").arg(letter->opacity()).arg(partWay)));
    (void)animations.step(1000);
    QCOMPARE(outline->opacity(), 1.0);
    QVERIFY(outline->isVisible());
    QVERIFY2(std::abs(letter->opacity() - 0.85) < 0.005, qPrintable(QString::number(letter->opacity())));
    // No wash, and the chosen one has no outline: only its fill.
    QVERIFY(!wash->isVisible());
    QVERIFY(!chosenOutline->isVisible());
    // 1 px, on the button's bounds and with the chosen fill's radius, so
    // the two differ by fill alone, not by size.
    QCOMPARE(outline->mapRectToItem(other, QRectF(0, 0, outline->width(), outline->height())),
             QRectF(0, 0, other->width(), other->height()));
    QCOMPARE(QQmlProperty(outline, QStringLiteral("border.width")).read().toReal(), 1.0);
    QCOMPARE(outline->property("radius").toReal(), fill->property("radius").toReal());
    QCOMPARE(fill->mapRectToItem(chosen, QRectF(0, 0, fill->width(), fill->height())),
             QRectF(0, 0, chosen->width(), chosen->height()));
    // The plate between the outline and a 16 px icon: 3 px on each side.
    {
        QQuickItem *icon = childNamed(other, QStringLiteral("plotToolButtonIcon"));
        QVERIFY(icon != nullptr);
        const QRectF iconRect = icon->mapRectToItem(other, QRectF(0, 0, icon->width(), icon->height()));
        QCOMPARE(iconRect.width(), 16.0);
        QCOMPARE(iconRect.left() - 1, 3.0);
        QCOMPARE(other->height() - 1 - iconRect.bottom(), 3.0);
    }
    QCOMPARE(colorOf(outline, "color").alphaF(), 0.0f);

    const QColor text = colorOf(plotColors, "plotText");
    const QColor plateFill = colorOf(fill, "color");
    const bool lightPlate = chosen->property("lightPlate").toBool();
    QCOMPARE(lightPlate, !dark && plotMode == 1);
    // The chosen fill some 35 to 40 % on the dark plates; on the light one
    // the dark text some 77 %, 7:1 on the plate.
    QCOMPARE(plateFill.rgb(), text.rgb());
    QVERIFY2(lightPlate ? plateFill.alphaF() >= 0.7 && plateFill.alphaF() <= 0.85
                        : plateFill.alphaF() >= 0.3 && plateFill.alphaF() <= 0.55,
             qPrintable(QString::number(plateFill.alphaF())));
    {
        QQuickItem *chosenGlyph = childNamed(chosen, QStringLiteral("plotToolButtonIcon"));
        QVERIFY(chosenGlyph != nullptr);
        const QColor plateColor = drawnOver(colorOf(plotColors, "plotPlate"), colorOf(plotColors, "plotBg"));
        const QColor glyphColor = colorOf(chosenGlyph, "color");
        QVERIFY2(channelDistance(glyphColor, lightPlate ? plateColor : text) <= 1, qPrintable(glyphColor.name()));
        QCOMPARE(chosenGlyph->opacity(), 1.0);
    }
    QVERIFY2(std::abs(plateFill.alphaF() - chosen->property("segmentFillOpacity").toReal()) < 0.005,
             qPrintable(QString::number(plateFill.alphaF())));

    // As drawn: the plate around the buttons, the chosen one's fill, and
    // the hovered one's outline round the plate, clear of their glyphs.
    const QImage image = window->grabWindow();
    QVERIFY(!image.isNull());
    const qreal scale = grabScale(image, window);
    const auto at = [&](QQuickItem *item, QPointF point) {
        return pixelAt(image, item->mapToScene(point) * scale);
    };
    const QColor plate = drawnOver(colorOf(plotColors, "plotPlate"), colorOf(plotColors, "plotBg"));
    const QColor drawnChosen = at(chosen, QPointF(4.5, 4.5));
    // The line on the button's first pixel, the plate the next one in and
    // the first one out, between the two buttons.
    const QColor drawnLine = at(other, QPointF(0.5, other->height() / 2));
    const QColor drawnTop = at(other, QPointF(other->width() / 2, 0.5));
    const QColor drawnInside = at(other, QPointF(1.5, other->height() / 2));
    const QColor drawnCorner = at(other, QPointF(4.5, 4.5));
    const QColor drawnOutside = at(other, QPointF(-0.5, other->height() / 2));
    QVERIFY2(channelDistance(drawnChosen, drawnOver(plateFill, plate)) <= 3,
             qPrintable(describeContrast(QStringLiteral("the chosen plate"), drawnChosen, plate)));
    for (const QColor &drawn : {drawnLine, drawnTop}) {
        QVERIFY2(channelDistance(drawn, colorOf(other, "segmentHoverEdgeColor")) <= 3,
                 qPrintable(QStringLiteral("outline %1, meant %2")
                                .arg(drawn.name(), colorOf(other, "segmentHoverEdgeColor").name())));
    }
    // The plate inside and outside the outline: a line, not a fill.
    for (const QColor &drawn : {drawnInside, drawnCorner, drawnOutside}) {
        QVERIFY2(channelDistance(drawn, plate) <= 3,
                 qPrintable(QStringLiteral("inside %1 and %2, outside %3, plate %4")
                                .arg(drawnInside.name(), drawnCorner.name(), drawnOutside.name(), plate.name())));
    }
    // The outline toward the text colour: 4.5:1 on the plate in both
    // themes, under the light chosen fill's 7:1.
    const qreal lineStep = contrastRatio(drawnLine, plate);
    const qreal chosenStep = contrastRatio(drawnChosen, plate);
    QVERIFY2(lineStep >= 4.4 && lineStep <= 4.9,
             qPrintable(describeContrast(QStringLiteral("the hover outline"), drawnLine, plate)));
    QVERIFY2((relativeLuminance(drawnLine) > relativeLuminance(plate)) == !lightPlate,
             qPrintable(drawnLine.name()));
    // The chosen fill reads on its own: on a dark plate 3:1 on the plate
    // with the room the spectrogram's lighter plate takes, 3.1:1 here; on
    // a light one 7:1, as does its glyph in the plate's colour on it.
    QCOMPARE(relativeLuminance(plate) > 0.5, lightPlate);
    QVERIFY2(chosenStep >= (lightPlate ? 6.9 : 3.1),
             qPrintable(describeContrast(QStringLiteral("the chosen plate on the plate"), drawnChosen, plate)));
    // Neutral, both: nothing of the accent's blue in them.
    for (const QColor &drawn : {drawnChosen, drawnLine}) {
        QVERIFY2(std::abs(drawn.blue() - drawn.red()) <= 12 && std::abs(drawn.green() - drawn.red()) <= 12,
                 qPrintable(drawn.name()));
    }
    // The chosen one's edge, as drawn: on a dark plate a quiet highlight,
    // a step lighter than its fill, some 1.25:1 on it, and no more than
    // 4.5:1 on the plate (an edge 3:1 on the fill as well came to a
    // near-white 10:1 wire box); a light plate's fill is its own edge.
    const QColor edge = at(chosen, QPointF(chosen->width() / 2, 0.5));
    const QString edgeText =
        QStringLiteral("edge %1 on plate %2 and fill %3").arg(edge.name(), plate.name(), drawnChosen.name());
    if (lightPlate) {
        QVERIFY2(channelDistance(edge, drawnChosen) <= 3, qPrintable(edgeText));
    } else {
        const double onFill = contrastRatio(edge, drawnChosen);
        QVERIFY2(relativeLuminance(edge) > relativeLuminance(drawnChosen) && onFill >= 1.2 && onFill <= 1.35,
                 qPrintable(edgeText));
        QVERIFY2(contrastRatio(edge, plate) <= 4.5, qPrintable(edgeText));
        QVERIFY2(std::abs(edge.blue() - edge.red()) <= 12 && std::abs(edge.green() - edge.red()) <= 12,
                 qPrintable(edgeText));
    }

    // Pressed, its glyph is whole; chosen, its outline gives way to the
    // fill at once.
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, other->mapToScene(QPointF(12, 12)).toPoint());
    QTRY_VERIFY(other->property("down").toBool());
    QCOMPARE(letter->opacity(), 1.0);
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, other->mapToScene(QPointF(12, 12)).toPoint());
    QTRY_VERIFY(other->property("checked").toBool());
    QVERIFY(!outline->isVisible());
}

void UiFoundationsTest::viewerToolButtonHoverReadsOnThePlot_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("plotMode");
    QTest::newRow("spectrogram, dark") << true << 0;
    QTest::newRow("spectrogram, light") << false << 0;
    QTest::newRow("waveform, dark") << true << 1;
    QTest::newRow("waveform, light") << false << 1;
}

// A viewer's tool button on a plot's title strip, as the album art
// viewer's info and close buttons: the pointer over it washes it in the
// plot's text colour, 14 % on a dark plot and 12 % on a light one, which
// read on the strip as drawn, some 1.4:1 and 1.25:1, as a plate's hovered
// segment (at 6.5 %, 1.15:1 on a 24 px target, it hardly showed). Held
// down, it sinks in: a fill of its own, a step back from the hover's toward
// the strip (on a dark plot darker than the hover, never toward the brighter
// checked fill), inside a 1 px edge, with its glyph whole, crisp and 1 px
// lower, on the press's first frame, and gone with the release. (The
// hover's wash under a glyph shrunk to 88 % at 85 % ink blurred its 1 px
// strokes, and a pointer press barely showed.)
void UiFoundationsTest::viewerToolButtonHoverReadsOnThePlot() {
    QFETCH(bool, dark);
    QFETCH(int, plotMode);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight,
                                                                               kPlotItems + QStringLiteral(R"QML(
        Rectangle {
            objectName: "strip"
            x: 16
            y: 150
            width: 120
            height: 40
            color: plot.plotColors.plotStrip

            Components.ViewerToolButton {
                objectName: "viewerButton"
                x: 8
                y: 8
                uiPalette: tokens
                plotColors: plot.plotColors
                text: "Close"
                icon.name: "ferrous-fixture-square"
            }
        }
)QML")),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *plot = itemNamed(root.get(), QStringLiteral("plot"));
    QQuickItem *strip = itemNamed(root.get(), QStringLiteral("strip"));
    QQuickItem *button = itemNamed(root.get(), QStringLiteral("viewerButton"));
    QVERIFY(plot != nullptr && strip != nullptr && button != nullptr);
    plot->setProperty("plotMode", plotMode);
    QObject *plotColors = plot->property("plotColors").value<QObject *>();
    QVERIFY(plotColors != nullptr);
    QQuickItem *hover = childNamed(button, QStringLiteral("viewerToolButtonHover"));
    QVERIFY(hover != nullptr);
    const QColor text = colorOf(plotColors, "plotText");
    const QColor surface = colorOf(strip, "color");
    const bool darkPlot = relativeLuminance(colorOf(plotColors, "plotBg")) < 0.2;

    // At rest, nothing.
    QVERIFY(!hover->isVisible());

    // The wash's fade in animation time, to its end.
    SteppedAnimationDriver animations;
    const auto settle = [&animations] { (void)animations.step(1000); };
    QTest::mouseMove(window, QPoint(2, 2));
    const QPoint inside = button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint();
    QTest::mouseMove(window, inside);
    QTRY_VERIFY(button->property("hovered").toBool());
    settle();
    QCOMPARE(hover->opacity(), 1.0);
    const QColor wash = colorOf(hover, "color");
    QCOMPARE(wash.rgb(), text.rgb());
    QVERIFY2(std::abs(wash.alphaF() - (darkPlot ? 0.14 : 0.12)) < 0.005, qPrintable(QString::number(wash.alphaF())));

    // As drawn, clear of the glyph.
    QImage image = window->grabWindow();
    QVERIFY(!image.isNull());
    const qreal scale = grabScale(image, window);
    const QColor drawnHover = pixelAt(image, button->mapToScene(QPointF(2.5, 2.5)) * scale);
    QVERIFY2(channelDistance(drawnHover, drawnOver(wash, surface)) <= 3,
             qPrintable(describeContrast(QStringLiteral("the hover wash"), drawnHover, surface)));
    const qreal hoverStep = contrastRatio(drawnHover, surface);
    QVERIFY2(hoverStep >= (darkPlot ? 1.35 : 1.25),
             qPrintable(describeContrast(QStringLiteral("the hover wash"), drawnHover, surface)));

    // Pressed: a fill of its own, a step back from the hover's, inside a
    // 1 px edge, and the glyph whole and 1 px lower, on the press's first
    // frame.
    QQuickItem *pressedFill = childNamed(button, QStringLiteral("viewerToolButtonPressed"));
    QQuickItem *pressedEdge = childNamed(button, QStringLiteral("viewerToolButtonPressedEdge"));
    QQuickItem *glyph = childNamed(button, QStringLiteral("viewerToolButtonIcon"));
    QVERIFY(pressedFill != nullptr && pressedEdge != nullptr && glyph != nullptr);
    auto *content = qvariant_cast<QQuickItem *>(button->property("contentItem"));
    QVERIFY(content != nullptr && content->isAncestorOf(glyph));
    QVERIFY(!pressedFill->isVisible() && !pressedEdge->isVisible());
    const QRectF glyphAtRestBox = glyph->mapRectToScene(QRectF(0, 0, glyph->width(), glyph->height()));
    const auto glyphIsWhole = [&](qreal drop) {
        const QRectF box = glyph->mapRectToScene(QRectF(0, 0, glyph->width(), glyph->height()));
        return content->opacity() == 1.0 && glyph->scale() == 1.0 && glyph->opacity() == 1.0
            && box.size() == glyphAtRestBox.size() && box.left() == glyphAtRestBox.left()
            && box.top() == glyphAtRestBox.top() + drop && box.top() == std::round(box.top());
    };
    QVERIFY(glyphIsWhole(0));
    // The glyph's middle and the edge's middle on the button's left side, as
    // drawn.
    const auto drawnGlyph = [&](const QImage &drawn) {
        return pixelAt(drawn, glyph->mapToScene(QPointF(glyph->width() / 2, glyph->height() / 2))
                                  * grabScale(drawn, window));
    };
    const QPointF onEdge(0.5, button->height() / 2);
    const QColor glyphAtRest = drawnGlyph(image);
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, inside);
    QTRY_VERIFY(button->property("down").toBool());
    QVERIFY(pressedFill->isVisible() && pressedEdge->isVisible());
    QVERIFY(!hover->isVisible());
    const QColor pressedWash = colorOf(pressedFill, "color");
    QCOMPARE(pressedWash.rgb(), text.rgb());
    QVERIFY2(std::abs(pressedWash.alphaF() - (darkPlot ? 0.08 : 0.05)) < 0.005,
             qPrintable(QString::number(pressedWash.alphaF())));
    QVERIFY2(glyphIsWhole(1), qPrintable(QStringLiteral("the glyph at %1,%2 %3 px, scale %4, opacity %5")
                                             .arg(glyph->mapToScene(QPointF()).x())
                                             .arg(glyph->mapToScene(QPointF()).y())
                                             .arg(glyph->width())
                                             .arg(glyph->scale())
                                             .arg(content->opacity())));
    image = window->grabWindow();
    const QColor drawnPressed = pixelAt(image, button->mapToScene(QPointF(2.5, 2.5)) * scale);
    const QColor drawnEdge = pixelAt(image, button->mapToScene(onEdge) * scale);
    QVERIFY2(channelDistance(drawnPressed, drawnOver(pressedWash, surface)) <= 3,
             qPrintable(describeContrast(QStringLiteral("the pressed fill"), drawnPressed, surface)));
    // A step back from the hover toward the strip, yet off the strip: on a
    // dark plot darker than the hover.
    QVERIFY2(contrastRatio(drawnPressed, drawnHover) >= 1.1 && contrastRatio(drawnPressed, surface) >= 1.05
                 && contrastRatio(drawnPressed, surface) < hoverStep,
             qPrintable(QStringLiteral("rest %1, hover %2, pressed %3")
                            .arg(surface.name(), drawnHover.name(), drawnPressed.name())));
    if (darkPlot) {
        QVERIFY(relativeLuminance(drawnPressed) < relativeLuminance(drawnHover));
    }
    // Its edge, a step off the fill and off the hover.
    QVERIFY2(contrastRatio(drawnEdge, drawnPressed) >= 1.3 && contrastRatio(drawnEdge, drawnHover) >= 1.1,
             qPrintable(QStringLiteral("the edge %1 on the fill %2, the hover %3")
                            .arg(drawnEdge.name(), drawnPressed.name(), drawnHover.name())));
    // Whole: the glyph's ink as at rest.
    QVERIFY2(channelDistance(drawnGlyph(image), glyphAtRest) <= 3,
             qPrintable(QStringLiteral("the glyph %1 at rest, %2 pressed")
                            .arg(glyphAtRest.name(), drawnGlyph(image).name())));

    // Let go, at once: the hover's wash again, the glyph back in place, on
    // the release's first frame.
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, inside);
    QVERIFY(!button->property("down").toBool());
    QVERIFY(!pressedFill->isVisible() && !pressedEdge->isVisible());
    QVERIFY(glyphIsWhole(0));
    image = window->grabWindow();
    QVERIFY2(channelDistance(pixelAt(image, button->mapToScene(QPointF(2.5, 2.5)) * scale), drawnHover) <= 3,
             qPrintable(pixelAt(image, button->mapToScene(QPointF(2.5, 2.5)) * scale).name()));

    // A click that turns a toggle on: its glyph whole and in place on the
    // checked fill. Image Details is checked by a binding its click sets, a
    // button Qt does not toggle.
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, inside);
    QTRY_VERIFY(button->property("down").toBool());
    QVERIFY(glyphIsWhole(1));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, inside);
    QVERIFY(button->setProperty("checked", true));
    QVERIFY(glyphIsWhole(0));
    QVERIFY(!pressedEdge->isVisible());
    QVERIFY(button->setProperty("checked", false));
    settle();
    // A checkable one, which Qt toggles.
    QVERIFY(button->setProperty("checkable", true));
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, inside);
    QTRY_VERIFY(button->property("down").toBool());
    QVERIFY(glyphIsWhole(1) && pressedEdge->isVisible());
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, inside);
    QVERIFY(button->property("checked").toBool());
    QVERIFY(glyphIsWhole(0));
    QVERIFY(!pressedEdge->isVisible());
}

void UiFoundationsTest::viewerToolButtonShowsAKeyPressAtOnce_data() {
    QTest::addColumn<bool>("onPlot");
    QTest::newRow("on a plot") << true;
    QTest::newRow("on the window") << false;
}

// Space on a focused viewer button that the pointer is not over draws the
// pressed fill whole on the press's first frame, as a pointer press does;
// only the hover fades (#601). The release takes it away at once too.
void UiFoundationsTest::viewerToolButtonShowsAKeyPressAtOnce() {
    QFETCH(bool, onPlot);
    const QString strip = QStringLiteral(R"QML(
        Rectangle {
            objectName: "strip"
            x: 16
            y: 150
            width: 120
            height: 40
            color: %1

            Components.ViewerToolButton {
                objectName: "viewerButton"
                x: 8
                y: 8
                uiPalette: tokens
                plotColors: %2
                text: "Close"
                icon.name: "ferrous-fixture-square"
            }
        }
)QML")
                              .arg(onPlot ? QStringLiteral("plot.plotColors.plotStrip") : QStringLiteral("tokens.chrome"),
                                   onPlot ? QStringLiteral("plot.plotColors") : QStringLiteral("null"));
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(kBreezeDark, kPlotItems + strip), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *stripItem = itemNamed(root.get(), QStringLiteral("strip"));
    QQuickItem *button = itemNamed(root.get(), QStringLiteral("viewerButton"));
    QVERIFY(stripItem != nullptr && button != nullptr);
    const QColor surface = colorOf(stripItem, "color");
    const QColor pressed = colorOf(button, "pressedColor");
    QVERIFY(pressed.alpha() > 0);

    // Focused from the keyboard, with the pointer elsewhere.
    QTest::mouseMove(window, QPoint(2, 2));
    button->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(button->property("visualFocus").toBool());
    QVERIFY(!button->property("hovered").toBool());

    // Its tooltip shows for the keyboard's focus.
    QObject *toolTipPopup = button->findChild<QObject *>(QStringLiteral("viewerToolButtonToolTip"));
    QVERIFY(toolTipPopup != nullptr);
    QTRY_VERIFY(toolTipPopup->property("opened").toBool());

    // Animation time stands still: what shows is the press's first frame.
    SteppedAnimationDriver animations;
    // Inside the 2 px focus ring, clear of the glyph.
    const auto drawnFill = [&] {
        const QImage image = window->grabWindow();
        return pixelAt(image, button->mapToScene(QPointF(3.5, 3.5)) * grabScale(image, window));
    };
    const qreal glyphRestY = childNamed(button, QStringLiteral("viewerToolButtonIcon"))->y();
    QTest::keyPress(window, Qt::Key_Space);
    QVERIFY(button->property("down").toBool());
    const QColor drawnPressed = drawnFill();
    QVERIFY2(channelDistance(drawnPressed, drawnOver(pressed, surface)) <= 3,
             qPrintable(QStringLiteral("the first frame of the press is %1, not %2")
                            .arg(drawnPressed.name(), drawnOver(pressed, surface).name())));
    // On a plot, sunk in on the same frame, as under the pointer: its own
    // fill inside its edge, and the glyph whole, 1 px lower.
    auto *content = qvariant_cast<QQuickItem *>(button->property("contentItem"));
    QQuickItem *glyph = childNamed(button, QStringLiteral("viewerToolButtonIcon"));
    QQuickItem *pressedEdge = childNamed(button, QStringLiteral("viewerToolButtonPressedEdge"));
    QVERIFY(content != nullptr && glyph != nullptr && pressedEdge != nullptr);
    QCOMPARE(content->opacity(), 1.0);
    QCOMPARE(glyph->scale(), 1.0);
    QCOMPARE(pressedEdge->isVisible(), onPlot);
    QCOMPARE(glyph->y(), glyphRestY + (onPlot ? 1 : 0));
    if (onPlot) {
        QVERIFY(pressed != colorOf(button, "hoverColor"));
    }
    // Held, its tooltip steps aside: it covered what the press was about to
    // change.
    QVERIFY(!toolTipPopup->property("opened").toBool());
    (void)animations.step(1000);
    QVERIFY(!toolTipPopup->property("visible").toBool());

    QTest::keyRelease(window, Qt::Key_Space);
    QVERIFY(!button->property("down").toBool());
    QCOMPARE(glyph->y(), glyphRestY);
    QVERIFY(!pressedEdge->isVisible());
    const QColor drawnReleased = drawnFill();
    QVERIFY2(channelDistance(drawnReleased, surface) <= 3,
             qPrintable(QStringLiteral("the first frame after the release is %1, not %2")
                            .arg(drawnReleased.name(), surface.name())));
}

void UiFoundationsTest::waveformLaneSeamReadsOnWhite_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// The line between the waveform's lanes, one token for the main pane and
// the viewers, 1.5:1 on the view in either theme, a step stronger than the
// hairline, which all but vanished between the channels (1.17:1 on white,
// 1.24:1 on Breeze Dark's view): in Breeze Light #cdd2d6, in Breeze Dark the
// text over the view, #343638. No viewer's seam of its own.
void UiFoundationsTest::waveformLaneSeamReadsOnWhite() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);
    QObject *waveform = tokens->property("waveformPlot").value<QObject *>();
    QVERIFY(waveform != nullptr);
    QVERIFY(tokens->metaObject()->indexOfProperty("viewerWaveformLaneSeam") < 0);
    const QColor seam = colorOf(waveform, "plotLaneSeam");
    const QColor hairline = colorOf(tokens, "hairline");
    QVERIFY2(sameColor(seam, fromHex(dark ? QStringLiteral("#343638") : QStringLiteral("#cdd2d6"))),
             qPrintable(seam.name()));
    QCOMPARE(seam.alphaF(), 1.0f);
    const double onView = contrastRatio(seam, colorOf(waveform, "plotBg"));
    QVERIFY2(onView >= 1.45 && onView <= 1.6 && onView > contrastRatio(hairline, colorOf(waveform, "plotBg")),
             qPrintable(describeContrast(QStringLiteral("the lane seam"), seam, colorOf(waveform, "plotBg"))));
}

void UiFoundationsTest::modeSwitchWaveformGlyphFillsWholePixels_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// The mode switch's Waveform glyph, chosen, as drawn: its five 2 px strokes
// cover whole columns, so the glyph's colour is 4.5:1 or more on the chosen
// segment's fill, with a clear column of fill between them. At 1.5 px on
// the same centres each column was three quarters covered, and the dark
// theme's chosen glyph #d6d6d7 on #636466, 4.08:1. Measured from the
// window's grab, at whatever scale the test runs (again at 2x in CTest).
void UiFoundationsTest::modeSwitchWaveformGlyphFillsWholePixels() {
    QFETCH(bool, dark);
    const QString items = QStringLiteral(R"QML(
        Rectangle {
            id: plot
            property var plotColors: tokens.waveformPlot
            x: 16
            y: 16
            width: 300
            height: 120
            color: plotColors.plotBg

            Components.PlotPlate {
                x: 200
                y: 40
                plotColors: plot.plotColors
                uiPalette: tokens

                Components.PlotToolButton {
                    plotColors: plot.plotColors
                    uiPalette: tokens
                    segment: true
                    text: "Spectrogram"
                    icon.source: Qt.resolvedUrl("assets/spectrogram-symbolic.svg")
                }

                Components.PlotToolButton {
                    objectName: "waveformSegment"
                    plotColors: plot.plotColors
                    uiPalette: tokens
                    segment: true
                    checked: true
                    text: "Waveform"
                    icon.source: Qt.resolvedUrl("assets/waveform-symbolic.svg")
                }
            }
        }
)QML");
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, items), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *button = itemNamed(root.get(), QStringLiteral("waveformSegment"));
    QVERIFY(button != nullptr);
    QVERIFY(button->property("checked").toBool());
    QQuickItem *icon = childNamed(button, QStringLiteral("plotToolButtonIcon"));
    QVERIFY(icon != nullptr);
    QTRY_VERIFY(icon->property("valid").toBool());
    QCOMPARE(icon->size(), QSizeF(16, 16));
    QCOMPARE(icon->property("opacity").toReal(), 1.0);
    const QColor glyph = colorOf(button, "glyphColor");
    const QColor fill = drawnOver(colorOf(button, "checkedColor"), colorOf(button, "plateColor"));

    const QImage image = window->grabWindow();
    QVERIFY(!image.isNull());
    const qreal scale = grabScale(image, window);
    // The glyph's square on whole pixels.
    const QPointF origin = icon->mapToScene(QPointF(0, 0));
    QCOMPARE(origin, QPointF(std::round(origin.x()), std::round(origin.y())));
    // Every device pixel of the glyph's column `x`, row `y`.
    const auto pixels = [&](int x, int y) {
        QList<QColor> found;
        for (int dy = 0; dy < int(scale); ++dy) {
            for (int dx = 0; dx < int(scale); ++dx) {
                found.push_back(image.pixelColor(int((origin.x() + x) * scale) + dx,
                                                 int((origin.y() + y) * scale) + dy));
            }
        }
        return found;
    };
    // The mask's ink: offscreen, Kirigami draws a file's mask in its own
    // black rather than in `color`, as the app on the desktop does not (the
    // harness's shot of the dark switch, #d6d6d7 for #fcfcfc over #636466,
    // is the old glyph's three quarters cover, tinted). So each pixel's
    // cover, from the ink drawn, and the glyph's colour at that cover over
    // the fill, as the app draws it.
    const QColor middle = pixels(7, 8).first();
    const QColor ink = channelDistance(middle, glyph) < channelDistance(middle, QColor(Qt::black))
        ? glyph : QColor(Qt::black);
    // The channel that tells the ink from the fill the most.
    const auto channels = [](const QColor &color) {
        return std::array<int, 3>{color.red(), color.green(), color.blue()};
    };
    int widest = 0;
    for (int channel = 1; channel < 3; ++channel) {
        if (std::abs(channels(ink)[channel] - channels(fill)[channel])
            > std::abs(channels(ink)[widest] - channels(fill)[widest])) {
            widest = channel;
        }
    }
    QVERIFY(std::abs(channels(ink)[widest] - channels(fill)[widest]) >= 32);
    const auto coverOf = [&](const QColor &drawn) {
        return double(channels(drawn)[widest] - channels(fill)[widest])
            / double(channels(ink)[widest] - channels(fill)[widest]);
    };
    const auto tinted = [&](double cover) {
        QColor color = glyph;
        color.setAlphaF(float(std::clamp(cover, 0.0, 1.0)));
        return drawnOver(color, fill);
    };
    // Each stroke's two columns, over its height less a row for each cap:
    // whole, so the glyph's colour, 4.5:1 or more on the fill.
    struct Stroke {
        int left;
        int top;
        int bottom;
    };
    for (const Stroke &stroke : {Stroke{1, 6, 10}, Stroke{4, 3, 13}, Stroke{7, 1, 15}, Stroke{10, 3, 13},
                                 Stroke{13, 6, 10}}) {
        for (int x = stroke.left; x < stroke.left + 2; ++x) {
            for (int y = stroke.top + 1; y < stroke.bottom - 1; ++y) {
                for (const QColor &drawn : pixels(x, y)) {
                    const double cover = coverOf(drawn);
                    const QString at = QStringLiteral("column %1, row %2: %3 of %4")
                                           .arg(x)
                                           .arg(y)
                                           .arg(cover, 0, 'f', 2)
                                           .arg(tinted(cover).name());
                    QVERIFY2(cover >= 0.97, qPrintable(at));
                    QVERIFY2(contrastRatio(tinted(cover), fill) >= 4.5,
                             qPrintable(describeContrast(at, tinted(cover), fill)));
                }
            }
        }
    }
    // Between the strokes, and beside them, a whole column of the fill.
    for (int x : {0, 3, 6, 9, 12, 15}) {
        for (int y = 0; y < 16; ++y) {
            for (const QColor &drawn : pixels(x, y)) {
                QVERIFY2(channelDistance(drawn, fill) <= 3,
                         qPrintable(QStringLiteral("column %1, row %2: %3, not %4")
                                        .arg(x)
                                        .arg(y)
                                        .arg(drawn.name(), fill.name())));
            }
        }
    }
}

void UiFoundationsTest::modeSwitchSpectrogramGlyphFillsWholePixels_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("plotMode");
    QTest::addColumn<bool>("chosen");
    QTest::newRow("spectrogram, chosen") << true << 0 << true;
    QTest::newRow("waveform dark, chosen") << true << 1 << true;
    QTest::newRow("waveform light, chosen") << false << 1 << true;
    QTest::newRow("waveform light, not chosen") << false << 1 << false;
}

// The mode switch's Spectrogram glyph, as drawn: two 2 px traces that step
// up at the waveform glyph's columns' edges over a band of four 2 px cells,
// 2 px apart and 2 px under the traces (five cells 1 px apart, 1 px under
// them, read as a hatch at 16 px), every edge on a whole pixel. Each of its
// pixels is whole and nothing else is touched, so the chosen glyph is its
// colour, 4.5:1 or more on the fill, crisp at 1x and 2x (drawn smooth, it
// was the app's mark and its 1.5 px trace a dimmer grey on the fill). Chosen on each plate,
// and not chosen on the light one; on a dark plate the mask's black ink,
// as offscreen draws it, does not tell from the plate. Measured from the
// window's grab, at whatever scale the test runs (again at 2x in CTest).
void UiFoundationsTest::modeSwitchSpectrogramGlyphFillsWholePixels() {
    QFETCH(bool, dark);
    QFETCH(int, plotMode);
    QFETCH(bool, chosen);
    const QString items = QStringLiteral(R"QML(
        Rectangle {
            id: plot
            property var plotColors: tokens.plotColors(%1)
            x: 16
            y: 16
            width: 300
            height: 120
            color: plotColors.plotBg

            Components.PlotPlate {
                x: 200
                y: 40
                plotColors: plot.plotColors
                uiPalette: tokens

                Components.PlotToolButton {
                    objectName: "spectrogramSegment"
                    plotColors: plot.plotColors
                    uiPalette: tokens
                    segment: true
                    checked: %2
                    text: "Spectrogram"
                    icon.source: Qt.resolvedUrl("assets/spectrogram-symbolic.svg")
                }

                Components.PlotToolButton {
                    plotColors: plot.plotColors
                    uiPalette: tokens
                    segment: true
                    checked: !%2
                    text: "Waveform"
                    icon.source: Qt.resolvedUrl("assets/waveform-symbolic.svg")
                }
            }
        }
)QML").arg(plotMode).arg(chosen ? QStringLiteral("true") : QStringLiteral("false"));
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, items), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *button = itemNamed(root.get(), QStringLiteral("spectrogramSegment"));
    QVERIFY(button != nullptr);
    QCOMPARE(button->property("checked").toBool(), chosen);
    QCOMPARE(button->property("lightPlate").toBool(), !dark && plotMode == 1);
    QQuickItem *icon = childNamed(button, QStringLiteral("plotToolButtonIcon"));
    QVERIFY(icon != nullptr);
    QTRY_VERIFY(icon->property("valid").toBool());
    QCOMPARE(icon->size(), QSizeF(16, 16));
    const QColor glyph = colorOf(button, "glyphColor");
    const QColor plate = colorOf(button, "plateColor");
    const QColor under = chosen ? drawnOver(colorOf(button, "checkedColor"), plate) : plate;
    const qreal glyphOpacity = icon->property("opacity").toReal();
    QCOMPARE(glyphOpacity, chosen ? 1.0 : button->property("segmentRestOpacity").toReal());

    // The glyph's pixels, from its source's shape: the band's four cells
    // and the two traces, each a row of 2 px runs stepping at x 4, 7, 10
    // and 13; the ink from row 1 to row 14.
    std::array<std::array<bool, 16>, 16> inked{};
    const auto run = [&inked](int left, int right, int top) {
        for (int x = left; x < right; ++x) {
            inked[top][x] = true;
            inked[top + 1][x] = true;
        }
    };
    for (int left : {1, 5, 9, 13}) {
        run(left, left + 2, 13);
    }
    const std::array<int, 6> edges{1, 4, 7, 10, 13, 15};
    for (int slice = 0; slice < 5; ++slice) {
        run(edges[slice], edges[slice + 1], std::array<int, 5>{9, 9, 8, 8, 7}[slice]);
        run(edges[slice], edges[slice + 1], std::array<int, 5>{5, 4, 3, 2, 1}[slice]);
    }
    // The fundamental and the band 2 px apart everywhere.
    for (int x = 1; x < 15; ++x) {
        QVERIFY(!inked[11][x] && !inked[12][x]);
    }

    const QImage image = window->grabWindow();
    QVERIFY(!image.isNull());
    const qreal scale = grabScale(image, window);
    // The glyph's square on whole pixels.
    const QPointF origin = icon->mapToScene(QPointF(0, 0));
    QCOMPARE(origin, QPointF(std::round(origin.x()), std::round(origin.y())));
    const auto pixels = [&](int x, int y) {
        QList<QColor> found;
        for (int dy = 0; dy < int(scale); ++dy) {
            for (int dx = 0; dx < int(scale); ++dx) {
                found.push_back(image.pixelColor(int((origin.x() + x) * scale) + dx,
                                                 int((origin.y() + y) * scale) + dy));
            }
        }
        return found;
    };
    // The mask's ink: offscreen, Kirigami draws a file's mask in its own
    // black rather than in `color` (see the Waveform glyph's test), so each
    // pixel's cover from the ink drawn, and the glyph at that cover and its
    // opacity over what is under it, as the app draws it.
    const QColor sample = pixels(7, 13).first();
    const QColor ink = channelDistance(sample, glyph) < channelDistance(sample, QColor(Qt::black))
        ? glyph : QColor(Qt::black);
    const auto channels = [](const QColor &color) {
        return std::array<int, 3>{color.red(), color.green(), color.blue()};
    };
    int widest = 0;
    for (int channel = 1; channel < 3; ++channel) {
        if (std::abs(channels(ink)[channel] - channels(under)[channel])
            > std::abs(channels(ink)[widest] - channels(under)[widest])) {
            widest = channel;
        }
    }
    QVERIFY(std::abs(channels(ink)[widest] - channels(under)[widest]) >= 32);
    // The icon's opacity applies to the ink as drawn.
    const auto coverOf = [&](const QColor &drawn) {
        return double(channels(drawn)[widest] - channels(under)[widest])
            / (double(channels(ink)[widest] - channels(under)[widest]) * glyphOpacity);
    };
    const auto tinted = [&](double cover) {
        QColor color = glyph;
        color.setAlphaF(float(std::clamp(cover * glyphOpacity, 0.0, 1.0)));
        return drawnOver(color, under);
    };
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            for (const QColor &drawn : pixels(x, y)) {
                const double cover = coverOf(drawn);
                const QString at = QStringLiteral("column %1, row %2: %3 of %4")
                                       .arg(x)
                                       .arg(y)
                                       .arg(cover, 0, 'f', 2)
                                       .arg(tinted(cover).name());
                if (inked[y][x]) {
                    QVERIFY2(cover >= 0.97, qPrintable(at));
                    if (chosen) {
                        QVERIFY2(contrastRatio(tinted(cover), under) >= 4.5,
                                 qPrintable(describeContrast(at, tinted(cover), under)));
                    }
                } else {
                    QVERIFY2(channelDistance(drawn, under) <= 3, qPrintable(at));
                }
            }
        }
    }
}

void UiFoundationsTest::modeSwitchLargeGlyphsLeaveRoomAround_data() {
    QTest::addColumn<QString>("asset");
    QTest::addColumn<QString>("small");
    QTest::newRow("spectrogram") << QStringLiteral("spectrogram-large-symbolic.svg")
                                 << QStringLiteral("spectrogram-symbolic.svg");
    QTest::newRow("waveform") << QStringLiteral("waveform-large-symbolic.svg")
                              << QStringLiteral("waveform-symbolic.svg");
}

// The mode switch's glyphs for 22 px and larger, as a viewer's title strip
// draws them: the 16 px glyph whole, 3 px in from each edge of the 22 px
// square, so the ink is 14 px of the slot, as Breeze's glyphs leave room in
// theirs (the 16 px drawing scaled to 22 px was 18 px of ink beside Close's
// 10 px, and off the pixel grid). Every pixel is the 16 px glyph's,
// moved: whole where that one is, untouched where it is not, but for the
// antialiasing of the waveform's round caps. Measured from
// the window's grab, at whatever scale the test runs (again at 2x in CTest).
void UiFoundationsTest::modeSwitchLargeGlyphsLeaveRoomAround() {
    QFETCH(QString, asset);
    QFETCH(QString, small);
    const QString items = QStringLiteral(R"QML(
        Rectangle {
            x: 16
            y: 16
            width: 80
            height: 40
            color: "#808080"

            Kirigami.Icon {
                objectName: "largeGlyph"
                x: 8
                y: 8
                width: 22
                height: 22
                source: Qt.resolvedUrl("assets/%1")
                color: "white"
                isMask: true
            }

            Kirigami.Icon {
                objectName: "smallGlyph"
                x: 48
                y: 11
                width: 16
                height: 16
                source: Qt.resolvedUrl("assets/%2")
                color: "white"
                isMask: true
            }
        }
)QML").arg(asset, small);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeDark, items), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *large = itemNamed(root.get(), QStringLiteral("largeGlyph"));
    QQuickItem *smallGlyph = itemNamed(root.get(), QStringLiteral("smallGlyph"));
    QVERIFY(large != nullptr && smallGlyph != nullptr);
    QTRY_VERIFY(large->property("valid").toBool() && smallGlyph->property("valid").toBool());
    const QImage image = window->grabWindow();
    QVERIFY(!image.isNull());
    const qreal scale = grabScale(image, window);
    // How much of a device pixel is inked: offscreen, Kirigami draws a
    // file's mask in black rather than in its colour (see the Waveform
    // glyph's test), so by the distance from the grey floor, either way.
    const auto cover = [&](QQuickItem *glyph, int x, int y, int dx, int dy) {
        const QPointF origin = glyph->mapToScene(QPointF(0, 0));
        const QColor drawn = image.pixelColor(int((origin.x() + x) * scale) + dx, int((origin.y() + y) * scale) + dy);
        return std::min(1.0, std::abs(drawn.redF() - 128.0 / 255.0) / (127.0 / 255.0));
    };
    int left = 22;
    int right = -1;
    int top = 22;
    int bottom = -1;
    for (int y = 0; y < 22; ++y) {
        for (int x = 0; x < 22; ++x) {
            const bool inSmall = x >= 3 && x < 19 && y >= 3 && y < 19;
            for (int dy = 0; dy < int(scale); ++dy) {
                for (int dx = 0; dx < int(scale); ++dx) {
                    const double here = cover(large, x, y, dx, dy);
                    const double there = inSmall ? cover(smallGlyph, x - 3, y - 3, dx, dy) : 0.0;
                    const QString at = QStringLiteral("column %1, row %2: %3 for %4")
                                           .arg(x).arg(y).arg(here, 0, 'f', 2).arg(there, 0, 'f', 2);
                    // The waveform's round caps are antialiased, a few
                    // percent apart from one rasterization to the other.
                    QVERIFY2(std::abs(here - there) <= 0.06, qPrintable(at));
                    if (here > 0.5) {
                        left = std::min(left, x);
                        right = std::max(right, x);
                        top = std::min(top, y);
                        bottom = std::max(bottom, y);
                    }
                }
            }
        }
    }
    // 14 px of ink, centred across, as the 16 px glyph's 1 to 15.
    QCOMPARE(left, 4);
    QCOMPARE(right, 17);
    QVERIFY2(top >= 4 && bottom <= 18 && bottom - top + 1 >= 13,
             qPrintable(QStringLiteral("rows %1 to %2").arg(top).arg(bottom)));
}

namespace {

// The chosen segment's fill on a dark plate, as PlotSegment.fillColor has
// it, which a checked toggle on a dark plot takes too: the least whole
// percent of the plot's text colour, from 24 %, whose tint is 3.15:1 on
// the plate.
qreal darkSegmentFillOpacity(const QColor &text, const QColor &plate) {
    for (int percent = 24; percent < 100; ++percent) {
        QColor tint = text;
        tint.setAlphaF(float(percent) / 100.0F);
        if (contrastRatio(drawnOver(tint, plate), plate) >= 3.15) {
            return percent / 100.0;
        }
    }
    return 1.0;
}

} // namespace

void UiFoundationsTest::viewerToolButtonCheckedToggleAnswersHover_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("plotMode");
    QTest::newRow("spectrogram, dark") << true << 0;
    QTest::newRow("waveform, light") << false << 1;
}

// A checked toggle on a plot, such as the album art viewer's Image Details,
// which a click turns off, answers the pointer, fading over shortDuration,
// and back as the pointer leaves (at one fill it gave no sign that a click
// would change it): on a dark plot its fill, the chosen segment's, goes 2 %
// further, which keeps its glyph 4.5:1 on it, and its edge brightens to a
// hovered segment's outline; on a light one its fill goes from 32 % to 38 %
// of the plot's text colour. The chosen one of a choice, which a click
// leaves chosen, stays at its rest.
void UiFoundationsTest::viewerToolButtonCheckedToggleAnswersHover() {
    QFETCH(bool, dark);
    QFETCH(int, plotMode);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight,
                                                                               kPlotItems + QStringLiteral(R"QML(
        Rectangle {
            objectName: "strip"
            x: 16
            y: 150
            width: 120
            height: 40
            color: plot.plotColors.plotStrip

            Components.ViewerToolButton {
                objectName: "toggle"
                x: 8
                y: 8
                uiPalette: tokens
                plotColors: plot.plotColors
                checked: true
                text: "Image Details"
                icon.name: "ferrous-fixture-square"
            }

            Components.ViewerToolButton {
                objectName: "segment"
                x: 60
                y: 8
                uiPalette: tokens
                plotColors: plot.plotColors
                checkable: true
                autoExclusive: true
                checked: true
                text: "Spectrogram"
                icon.name: "ferrous-fixture-square"
            }
        }
)QML")),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *plot = itemNamed(root.get(), QStringLiteral("plot"));
    QQuickItem *toggle = itemNamed(root.get(), QStringLiteral("toggle"));
    QQuickItem *segment = itemNamed(root.get(), QStringLiteral("segment"));
    QVERIFY(plot != nullptr && toggle != nullptr && segment != nullptr);
    plot->setProperty("plotMode", plotMode);
    QObject *plotColors = plot->property("plotColors").value<QObject *>();
    QVERIFY(plotColors != nullptr);
    const QColor text = colorOf(plotColors, "plotText");
    QQuickItem *toggleFill = childNamed(toggle, QStringLiteral("viewerToolButtonChecked"));
    QQuickItem *segmentFill = childNamed(segment, QStringLiteral("viewerToolButtonChecked"));
    QVERIFY(toggleFill != nullptr && segmentFill != nullptr);
    QVERIFY(toggleFill->isVisible() && segmentFill->isVisible());
    const auto alphaOf = [](QQuickItem *fill) { return colorOf(fill, "color").alphaF(); };
    const bool darkPlot = relativeLuminance(colorOf(plotColors, "plotBg")) < 0.2;
    const QColor surface = colorOf(itemNamed(root.get(), QStringLiteral("strip")), "color");
    const qreal rest = darkPlot ? darkSegmentFillOpacity(text, surface) : 0.32;
    const qreal step = darkPlot ? 0.02 : 0.06;
    const qreal hover = rest + step;
    QCOMPARE(colorOf(toggleFill, "color").rgb(), text.rgb());
    QVERIFY2(std::abs(alphaOf(toggleFill) - rest) < 0.005, qPrintable(QString::number(alphaOf(toggleFill))));
    QQuickItem *toggleEdge = childNamed(toggle, QStringLiteral("viewerToolButtonCheckedEdge"));
    QVERIFY(toggleEdge != nullptr);
    QCOMPARE(toggleEdge->isVisible(), darkPlot);
    const QColor restEdge = colorOf(toggle, "checkedEdgeColor");

    SteppedAnimationDriver animations;
    QTest::mouseMove(window, QPoint(2, 2));
    QTest::mouseMove(window, toggle->mapToScene(QPointF(toggle->width() / 2, toggle->height() / 2)).toPoint());
    QTRY_VERIFY(toggle->property("hovered").toBool());
    // It fades: a moment in, between the two.
    (void)animations.step(20);
    const qreal along = (alphaOf(toggleFill) - rest) / step;
    QVERIFY2(along > 0.1 && along < 0.9, qPrintable(QString::number(along)));
    (void)animations.step(1000);
    QCOMPARE(colorOf(toggleFill, "color").rgb(), text.rgb());
    QVERIFY2(std::abs(alphaOf(toggleFill) - hover) < 0.005, qPrintable(QString::number(alphaOf(toggleFill))));
    if (darkPlot) {
        // Its glyph stays 4.5:1 on the hovered fill, and its edge is a
        // hovered segment's outline, 4.5:1 on the plate.
        const QColor hoveredFill = drawnOver(colorOf(toggleFill, "color"), surface);
        QVERIFY2(contrastRatio(text, hoveredFill) >= 4.5,
                 qPrintable(describeContrast(QStringLiteral("the glyph"), text, hoveredFill)));
        const QColor hoveredEdge = colorOf(toggle, "checkedEdgeColor");
        QVERIFY2(contrastRatio(hoveredEdge, surface) >= 4.4,
                 qPrintable(describeContrast(QStringLiteral("the hovered edge"), hoveredEdge, surface)));
        QVERIFY2(contrastRatio(hoveredEdge, hoveredFill) > contrastRatio(restEdge, hoveredFill) + 0.1,
                 qPrintable(hoveredEdge.name() + QStringLiteral(" from ") + restEdge.name()));
    }
    // The hover wash stays aside: the checked fill alone shows.
    QQuickItem *toggleHover = childNamed(toggle, QStringLiteral("viewerToolButtonHover"));
    QVERIFY(toggleHover != nullptr);
    QVERIFY(!toggleHover->isVisible());

    // The chosen segment stays as it is.
    QTest::mouseMove(window, segment->mapToScene(QPointF(segment->width() / 2, segment->height() / 2)).toPoint());
    QTRY_VERIFY(segment->property("hovered").toBool());
    (void)animations.step(1000);
    QVERIFY2(std::abs(alphaOf(segmentFill) - rest) < 0.005, qPrintable(QString::number(alphaOf(segmentFill))));
    // And the toggle the pointer left is back at its rest.
    QVERIFY(!toggle->property("hovered").toBool());
    QVERIFY2(std::abs(alphaOf(toggleFill) - rest) < 0.005, qPrintable(QString::number(alphaOf(toggleFill))));
    QCOMPARE(colorOf(toggle, "checkedEdgeColor").rgb(), restEdge.rgb());

    // Checked under the pointer, as a click does: on a dark plot the
    // unchecked wash goes at once rather than fading under the checked
    // fill, which took the glyph under 4.5:1 for a moment.
    toggle->setProperty("checked", false);
    QTest::mouseMove(window, toggle->mapToScene(QPointF(toggle->width() / 2, toggle->height() / 2)).toPoint());
    QTRY_VERIFY(toggle->property("hovered").toBool());
    (void)animations.step(1000);
    QVERIFY(toggleHover->isVisible());
    toggle->setProperty("checked", true);
    QCOMPARE(toggleHover->isVisible(), !darkPlot);
    if (darkPlot) {
        const QImage image = window->grabWindow();
        const QColor drawn = pixelAt(image, toggle->mapToScene(QPointF(3.5, 3.5)) * grabScale(image, window));
        QVERIFY2(contrastRatio(text, drawn) >= 4.5, qPrintable(describeContrast(QStringLiteral("the glyph"), text, drawn)));
    }
}

void UiFoundationsTest::viewerToolButtonCheckedIsAFillAStepPastHover_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("plotMode");
    QTest::newRow("spectrogram, dark") << true << 0;
    QTest::newRow("waveform, dark") << true << 1;
    QTest::newRow("waveform, light") << false << 1;
}

// A checked toggle on a plot, such as the album art viewer's Image Details,
// is a clear step past an unchecked button's hover and press: rest, hover
// and checked each a step of their own, and a press a step back from the
// hover, inside its edge. On a dark plot it is drawn
// as the visualization viewer's chosen mode is, the segment's fill, 3:1 or
// more on the plate, inside its quiet 1 px edge, with its glyph 4.5:1 on
// the fill (at 28 % and no edge it was 2.29:1, dimmer than the chosen mode,
// and 1.09:1 from a press). On a light plot the fill alone says checked,
// to its edge, with no outline (an 18 % fill was 1.14:1 from the hover's,
// and a 1 px outline, which read as keyboard focus, carried it); the
// outline is keyboard focus's alone.
void UiFoundationsTest::viewerToolButtonCheckedIsAFillAStepPastHover() {
    QFETCH(bool, dark);
    QFETCH(int, plotMode);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight,
                                                                               kPlotItems + QStringLiteral(R"QML(
        Rectangle {
            objectName: "strip"
            x: 16
            y: 150
            width: 160
            height: 40
            color: plot.plotColors.plotStrip

            Components.ViewerToolButton {
                objectName: "checkedToggle"
                x: 8
                y: 8
                uiPalette: tokens
                plotColors: plot.plotColors
                checked: true
                text: "Image Details"
                icon.name: "ferrous-fixture-square"
            }

            Components.ViewerToolButton {
                objectName: "hoveredButton"
                x: 60
                y: 8
                uiPalette: tokens
                plotColors: plot.plotColors
                text: "Reset Zoom"
                icon.name: "ferrous-fixture-square"
            }

            Components.ViewerToolButton {
                objectName: "chosenSegment"
                x: 112
                y: 8
                uiPalette: tokens
                plotColors: plot.plotColors
                segment: true
                checked: true
                text: "Spectrogram"
                icon.name: "ferrous-fixture-square"
            }
        }
)QML")),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *plot = itemNamed(root.get(), QStringLiteral("plot"));
    QQuickItem *strip = itemNamed(root.get(), QStringLiteral("strip"));
    QQuickItem *checked = itemNamed(root.get(), QStringLiteral("checkedToggle"));
    QQuickItem *hovered = itemNamed(root.get(), QStringLiteral("hoveredButton"));
    QQuickItem *segment = itemNamed(root.get(), QStringLiteral("chosenSegment"));
    QVERIFY(plot && strip && checked && hovered && segment);
    plot->setProperty("plotMode", plotMode);
    QObject *plotColors = plot->property("plotColors").value<QObject *>();
    QVERIFY(plotColors != nullptr);
    const QColor surface = colorOf(strip, "color");
    const QColor text = colorOf(plotColors, "plotText");
    const bool darkPlot = relativeLuminance(colorOf(plotColors, "plotBg")) < 0.2;

    SteppedAnimationDriver animations;
    QTest::mouseMove(window, QPoint(2, 2));
    const QPoint inside = hovered->mapToScene(QPointF(hovered->width() / 2, hovered->height() / 2)).toPoint();
    QTest::mouseMove(window, inside);
    QTRY_VERIFY(hovered->property("hovered").toBool());
    (void)animations.step(1000);
    QImage image = window->grabWindow();
    const auto drawnAt = [&](QQuickItem *button, QPointF at) {
        return pixelAt(image, button->mapToScene(at) * grabScale(image, window));
    };
    const qreal middle = checked->height() / 2;
    const QColor checkedFill = drawnAt(checked, QPointF(3.5, 3.5));
    const QColor hoverFill = drawnAt(hovered, QPointF(3.5, 3.5));
    // Pressed, sunk in: a step back from the hover (viewerToolButtonHoverReadsOnThePlot).
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, inside);
    QTRY_VERIFY(hovered->property("down").toBool());
    image = window->grabWindow();
    const QColor pressedFill = drawnAt(hovered, QPointF(3.5, 3.5));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, inside);
    image = window->grabWindow();

    // Rest, hover and checked: each a step past the one before; pressed,
    // short of the hover's fill, so it never reads as checked.
    const qreal hoverStep = contrastRatio(hoverFill, surface);
    const qreal pressedStep = contrastRatio(pressedFill, surface);
    const qreal checkedStep = contrastRatio(checkedFill, surface);
    QVERIFY2(pressedStep < hoverStep,
             qPrintable(QStringLiteral("pressed %1, hovered %2").arg(pressedFill.name(), hoverFill.name())));
    QVERIFY2(hoverStep >= 1.2 && checkedStep / pressedStep >= (darkPlot ? 1.4 : 1.2),
             qPrintable(QStringLiteral("rest, hover %1, pressed %2, checked %3")
                            .arg(hoverStep, 0, 'f', 2).arg(pressedStep, 0, 'f', 2).arg(checkedStep, 0, 'f', 2)));
    QVERIFY2(contrastRatio(checkedFill, hoverFill) >= 1.4,
             qPrintable(describeContrast(QStringLiteral("the checked fill"), checkedFill, hoverFill)));
    QVERIFY2(checkedStep >= (darkPlot ? 3.0 : 1.9),
             qPrintable(describeContrast(QStringLiteral("the checked fill"), checkedFill, surface)));
    QVERIFY(!childNamed(checked, QStringLiteral("viewerToolButtonFocusRing"))->isVisible());
    if (darkPlot) {
        // The chosen mode's fill and edge, its glyph 4.5:1 on the fill.
        QVERIFY2(channelDistance(checkedFill, drawnAt(segment, QPointF(3.5, 3.5))) <= 2,
                 qPrintable(checkedFill.name() + QStringLiteral(", the chosen mode's ")
                            + drawnAt(segment, QPointF(3.5, 3.5)).name()));
        QVERIFY2(contrastRatio(text, checkedFill) >= 4.5,
                 qPrintable(describeContrast(QStringLiteral("the glyph"), text, checkedFill)));
        QVERIFY(childNamed(checked, QStringLiteral("viewerToolButtonCheckedEdge"))->isVisible());
        for (const QPointF at : {QPointF(0.5, middle), QPointF(checked->width() - 0.5, middle)}) {
            const QColor edge = drawnAt(checked, at);
            QVERIFY2(channelDistance(edge, drawnAt(segment, at)) <= 2,
                     qPrintable(edge.name() + QStringLiteral(", the chosen mode's ") + drawnAt(segment, at).name()));
            QVERIFY2(contrastRatio(edge, checkedFill) >= 1.2 && relativeLuminance(edge) > relativeLuminance(checkedFill),
                     qPrintable(describeContrast(QStringLiteral("the edge"), edge, checkedFill)));
        }
        return;
    }
    // No outline: its edge is its fill, on every side.
    for (const QPointF at : {QPointF(0.5, middle), QPointF(checked->width() - 0.5, middle),
                             QPointF(checked->width() / 2 - 6, 0.5),
                             QPointF(checked->width() / 2 - 6, checked->height() - 0.5)}) {
        QVERIFY2(channelDistance(drawnAt(checked, at), checkedFill) <= 3,
                 qPrintable(QStringLiteral("at %1,%2: %3, its fill %4")
                                .arg(at.x()).arg(at.y()).arg(drawnAt(checked, at).name(), checkedFill.name())));
    }
    QVERIFY(!childNamed(checked, QStringLiteral("viewerToolButtonCheckedEdge"))->isVisible());
}

void UiFoundationsTest::viewerToolButtonShowsPressAndFocusOnACheckedToggle_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("plotMode");
    QTest::newRow("spectrogram, dark") << true << 0;
    QTest::newRow("spectrogram, light") << false << 0;
    QTest::newRow("waveform, light") << false << 1;
}

// A checked toggle on a plot, such as the album art viewer's Image Details,
// focused from the keyboard: the focus ring is 2 px, 1 px outside the
// button, so its checked fill, and on a dark plot its edge, still show
// whole inside it (the ring was drawn over the fill's edge and erased it).
// Pressed, with Space, from the first frame (a checked toggle showed no
// press): on a dark plot its fill gives way to 30 % inside its edge, toward
// the unchecked button the release leaves, its glyph 4.5:1 or more; on a
// light one its fill steps past its hovered 38 % to 46 %.
void UiFoundationsTest::viewerToolButtonShowsPressAndFocusOnACheckedToggle() {
    QFETCH(bool, dark);
    QFETCH(int, plotMode);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight,
                                                                               kPlotItems + QStringLiteral(R"QML(
        Rectangle {
            objectName: "strip"
            x: 16
            y: 150
            width: 120
            height: 40
            color: plot.plotColors.plotStrip

            Components.ViewerToolButton {
                objectName: "toggle"
                x: 8
                y: 8
                uiPalette: tokens
                plotColors: plot.plotColors
                checked: true
                text: "Image Details"
                icon.name: "ferrous-fixture-square"
            }
        }
)QML")),
                                                       &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *plot = itemNamed(root.get(), QStringLiteral("plot"));
    QQuickItem *strip = itemNamed(root.get(), QStringLiteral("strip"));
    QQuickItem *toggle = itemNamed(root.get(), QStringLiteral("toggle"));
    QVERIFY(plot != nullptr && strip != nullptr && toggle != nullptr);
    plot->setProperty("plotMode", plotMode);
    QObject *plotColors = plot->property("plotColors").value<QObject *>();
    QVERIFY(plotColors != nullptr);
    const QColor text = colorOf(plotColors, "plotText");
    const QColor surface = colorOf(strip, "color");
    const bool darkPlot = relativeLuminance(colorOf(plotColors, "plotBg")) < 0.2;
    const qreal rest = darkPlot ? darkSegmentFillOpacity(text, surface) : 0.32;
    QQuickItem *ring = childNamed(toggle, QStringLiteral("viewerToolButtonFocusRing"));
    QQuickItem *checkedEdge = childNamed(toggle, QStringLiteral("viewerToolButtonCheckedEdge"));
    QQuickItem *pressedFill = childNamed(toggle, QStringLiteral("viewerToolButtonPressed"));
    QVERIFY(ring != nullptr && checkedEdge != nullptr && pressedFill != nullptr);

    QTest::mouseMove(window, QPoint(2, 2));
    toggle->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(toggle->property("visualFocus").toBool());
    QVERIFY(ring->isVisible());
    QCOMPARE(checkedEdge->isVisible(), darkPlot);
    // Animation time stands still: what shows is each change's first frame.
    SteppedAnimationDriver animations;
    const auto drawnAt = [&](QPointF at) {
        const QImage image = window->grabWindow();
        return pixelAt(image, toggle->mapToScene(at) * grabScale(image, window));
    };
    const qreal middle = toggle->height() / 2;
    // The ring 1 px outside the button, 2 px wide; between them what the
    // button is on; the button's own edge inside, whole.
    const QRectF ringRect = ring->mapRectToItem(toggle, QRectF(0, 0, ring->width(), ring->height()));
    QCOMPARE(ringRect, QRectF(-3, -3, toggle->width() + 6, toggle->height() + 6));
    const QColor focusRing = colorOf(toggle, "focusRingColor");
    QVERIFY2(channelDistance(drawnAt(QPointF(-2.5, middle)), focusRing) <= 3,
             qPrintable(drawnAt(QPointF(-2.5, middle)).name()));
    QVERIFY2(channelDistance(drawnAt(QPointF(-0.5, middle)), surface) <= 3,
             qPrintable(drawnAt(QPointF(-0.5, middle)).name()));
    const QColor restFill = drawnAt(QPointF(3.5, 3.5));
    QColor restTint = text;
    restTint.setAlphaF(float(rest));
    QVERIFY2(channelDistance(restFill, drawnOver(restTint, surface)) <= 3, qPrintable(restFill.name()));
    const QColor drawnEdge = drawnAt(QPointF(0.5, middle));
    const QColor edge = darkPlot ? colorOf(toggle, "checkedEdgeColor") : restFill;
    QVERIFY2(channelDistance(drawnEdge, edge) <= 3,
             qPrintable(QStringLiteral("the checked edge under focus is %1, not %2")
                            .arg(drawnEdge.name(), edge.name())));

    // Pressed with Space: the step past the hovered fill, from the first
    // frame, inside the edge, under the whole glyph.
    QTest::keyPress(window, Qt::Key_Space);
    QVERIFY(toggle->property("down").toBool());
    QVERIFY(pressedFill->isVisible());
    const QColor pressed = colorOf(pressedFill, "color");
    QCOMPARE(pressed.rgb(), text.rgb());
    QVERIFY2(std::abs(pressed.alphaF() - (darkPlot ? 0.30 : rest + 0.14)) < 0.005,
             qPrintable(QString::number(pressed.alphaF())));
    QCOMPARE(qvariant_cast<QQuickItem *>(toggle->property("contentItem"))->opacity(), 1.0);
    const QColor drawnPressed = drawnAt(QPointF(3.5, 3.5));
    QVERIFY2(channelDistance(drawnPressed, drawnOver(pressed, surface)) <= 3,
             qPrintable(QStringLiteral("the first frame of the press is %1, not %2")
                            .arg(drawnPressed.name(), drawnOver(pressed, surface).name())));
    if (darkPlot) {
        // Short of the rest, clear of an unchecked press (the hover's
        // wash), the glyph whole.
        const QColor uncheckedPress = drawnOver(colorOf(toggle, "hoverColor"), surface);
        QVERIFY2(contrastRatio(restFill, drawnPressed) > 1.25,
                 qPrintable(describeContrast(QStringLiteral("the pressed toggle"), drawnPressed, restFill)));
        QVERIFY2(contrastRatio(drawnPressed, uncheckedPress) > 1.25,
                 qPrintable(describeContrast(QStringLiteral("the pressed toggle"), drawnPressed, uncheckedPress)));
        QVERIFY2(contrastRatio(text, drawnPressed) >= 4.5,
                 qPrintable(describeContrast(QStringLiteral("the glyph"), text, drawnPressed)));
        QVERIFY2(channelDistance(drawnAt(QPointF(0.5, middle)), edge) <= 3,
                 qPrintable(drawnAt(QPointF(0.5, middle)).name()));
    } else {
        QColor hoveredTint = text;
        hoveredTint.setAlphaF(float(rest + 0.06));
        const QColor hovered = drawnOver(hoveredTint, surface);
        QVERIFY2(contrastRatio(drawnPressed, surface) > contrastRatio(hovered, surface) + 0.3,
                 qPrintable(describeContrast(QStringLiteral("the pressed toggle"), drawnPressed, surface)));
        QVERIFY2(contrastRatio(drawnPressed, restFill) > 1.3,
                 qPrintable(describeContrast(QStringLiteral("the pressed toggle"), drawnPressed, restFill)));
        QVERIFY2(channelDistance(drawnAt(QPointF(0.5, middle)), drawnPressed) <= 3,
                 qPrintable(drawnAt(QPointF(0.5, middle)).name()));
    }
    QTest::keyRelease(window, Qt::Key_Space);
    QVERIFY(!toggle->property("down").toBool());
    QVERIFY2(channelDistance(drawnAt(QPointF(3.5, 3.5)), restFill) <= 3,
             qPrintable(drawnAt(QPointF(3.5, 3.5)).name()));
}

void UiFoundationsTest::plotToolButtonDrawsCheckedAndFocusApart_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("plotMode");
    QTest::newRow("spectrogram, dark") << true << 0;
    QTest::newRow("spectrogram, light") << false << 0;
    QTest::newRow("waveform, dark") << true << 1;
    QTest::newRow("waveform, light") << false << 1;
}

// Checked is a solid fill with the glyph or letter in the checked glyph
// colour; keyboard focus is a separate 2 px ring 1 px outside the button,
// with a 1 px gap in the plate's colour; checked and focused shows both.
// Each state is drawn and measured: the fill on the plate (3:1), the glyph
// or letter on the fill (4.5:1) and the ring on the plate (3:1).
void UiFoundationsTest::plotToolButtonDrawsCheckedAndFocusApart() {
    QFETCH(bool, dark);
    QFETCH(int, plotMode);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, kPlotItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *plot = itemNamed(root.get(), QStringLiteral("plot"));
    QVERIFY(plot != nullptr);
    plot->setProperty("plotMode", plotMode);
    QObject *plotColors = plot->property("plotColors").value<QObject *>();
    QVERIFY(plotColors != nullptr);
    QQuickItem *iconButton = itemNamed(root.get(), QStringLiteral("firstButton"));
    QQuickItem *button = itemNamed(root.get(), QStringLiteral("secondButton"));
    QVERIFY(iconButton != nullptr && button != nullptr);
    QCOMPARE(button->size(), QSizeF(24, 24));
    QQuickItem *fill = childNamed(button, QStringLiteral("plotToolButtonChecked"));
    QQuickItem *gap = childNamed(button, QStringLiteral("plotToolButtonFocusGap"));
    QQuickItem *ring = childNamed(button, QStringLiteral("plotToolButtonFocusRing"));
    QQuickItem *letter = childNamed(button, QStringLiteral("plotToolButtonGlyph"));
    QQuickItem *icon = childNamed(iconButton, QStringLiteral("plotToolButtonIcon"));
    QVERIFY(fill != nullptr && gap != nullptr && ring != nullptr && letter != nullptr && icon != nullptr);
    QVERIFY(letter->isVisible());
    QCOMPARE(letter->property("text").toString(), QStringLiteral("M"));

    // The ring: 2 px, from 1 px to 3 px outside the button; the gap: the
    // 1 px between, in the plate's colour.
    QObject *ringBorder = ring->property("border").value<QObject *>();
    QObject *gapBorder = gap->property("border").value<QObject *>();
    QCOMPARE(ringBorder->property("width").toReal(), 2.0);
    QCOMPARE(ring->mapRectToItem(button, QRectF(0, 0, ring->width(), ring->height())), QRectF(-3, -3, 30, 30));
    QCOMPARE(gapBorder->property("width").toReal(), 1.0);
    QCOMPARE(gap->mapRectToItem(button, QRectF(0, 0, gap->width(), gap->height())), QRectF(-1, -1, 26, 26));
    QCOMPARE(colorOf(ring, "color").alphaF(), 0.0f);
    QCOMPARE(colorOf(gap, "color").alphaF(), 0.0f);

    const QColor floor = colorOf(plotColors, "plotBg");
    const QColor plate = drawnOver(colorOf(plotColors, "plotPlate"), floor);
    const QColor plateEdge = drawnOver(colorOf(plotColors, "plotPlateEdge"), floor);
    const QColor checkedFill = colorOf(plotColors, "checkedFill");
    const QColor focusRing = colorOf(plotColors, "plotFocusRing");
    QVERIFY(channelDistance(colorOf(gapBorder, "color"), plate) <= 1);
    QVERIFY(sameColor(colorOf(ringBorder, "color"), focusRing));

    struct State {
        const char *name;
        bool checked;
        bool focused;
    };
    const QList<State> states{
        {"at rest", false, false},
        {"checked", true, false},
        {"focused", false, true},
        {"checked and focused", true, true},
    };
    for (const State &state : states) {
        const QString name = QString::fromLatin1(state.name);
        button->setProperty("checked", state.checked);
        iconButton->setProperty("checked", state.checked);
        if (state.focused) {
            button->forceActiveFocus(Qt::TabFocusReason);
        } else {
            plot->forceActiveFocus(Qt::OtherFocusReason);
        }
        QTRY_COMPARE(button->property("visualFocus").toBool(), state.focused);
        QCOMPARE(fill->isVisible(), state.checked);
        QCOMPARE(ring->isVisible(), state.focused);
        QCOMPARE(gap->isVisible(), state.focused);
        QVERIFY(sameColor(colorOf(fill, "color"), checkedFill));
        const QColor letterColor = colorOf(letter, "color");
        QVERIFY2(sameColor(letterColor, colorOf(plotColors, state.checked ? "checkedGlyph" : "plotText")),
                 qPrintable(name));

        const QImage image = window->grabWindow();
        QVERIFY(!image.isNull());
        const qreal scale = grabScale(image, window);
        const QPointF origin = button->mapToScene(QPointF(0, 0)) * scale;
        const auto pixel = [&](qreal x) { return pixelAt(image, origin + QPointF(x * scale, 12 * scale)); };
        const auto expect = [&](qreal x, const QColor &wanted, const QString &what) {
            const QColor actual = pixel(x);
            QVERIFY2(channelDistance(actual, wanted) <= 3,
                     qPrintable(QStringLiteral("%1, %2 at x %3 is %4, not %5")
                                    .arg(name, what)
                                    .arg(x)
                                    .arg(actual.name(), wanted.name())));
        };
        // Inside the button, clear of its letter; then, on its right: the
        // gap, the ring's two pixels (the second over the plate's edge),
        // and the plot.
        const QColor inside = state.checked ? checkedFill : plate;
        expect(2.5, inside, QStringLiteral("inside"));
        expect(24.5, plate, QStringLiteral("the gap"));
        expect(25.5, state.focused ? focusRing : plate, QStringLiteral("the ring"));
        expect(26.5, state.focused ? focusRing : plateEdge, QStringLiteral("the ring's outer pixel"));
        expect(27.5, floor, QStringLiteral("the plot"));

        // Measured on what was drawn.
        const QColor drawnInside = pixel(2.5);
        const QColor drawnGap = pixel(24.5);
        if (state.checked) {
            QVERIFY2(contrastRatio(drawnInside, drawnGap) >= 3.0,
                     qPrintable(describeContrast(name + QStringLiteral(": the fill on the plate"), drawnInside, drawnGap)));
        }
        QVERIFY2(contrastRatio(letterColor, drawnInside) >= 4.5,
                 qPrintable(describeContrast(name + QStringLiteral(": the letter"), letterColor, drawnInside)));

        // The letter is drawn: its most contrasting pixel is the letter's
        // colour, within antialiasing, and stands out from the button.
        const QRectF letterRect =
            letter->mapRectToScene(QRectF(0, 0, letter->width(), letter->height()));
        QColor letterPixel = drawnInside;
        for (int y = static_cast<int>(letterRect.top() * scale); y < static_cast<int>(letterRect.bottom() * scale); ++y) {
            for (int x = static_cast<int>(letterRect.left() * scale); x < static_cast<int>(letterRect.right() * scale);
                 ++x) {
                const QColor candidate = image.pixelColor(x, y);
                if (contrastRatio(candidate, drawnInside) > contrastRatio(letterPixel, drawnInside)) {
                    letterPixel = candidate;
                }
            }
        }
        QVERIFY2(channelDistance(letterPixel, letterColor) <= 24,
                 qPrintable(QStringLiteral("%1: the letter's strongest pixel is %2, not %3")
                                .arg(name, letterPixel.name(), letterColor.name())));
        QVERIFY2(contrastRatio(letterPixel, drawnInside) >= 4.5,
                 qPrintable(describeContrast(name + QStringLiteral(": the drawn letter"), letterPixel, drawnInside)));

        // The icon is drawn in the glyph colour: the middle of the fixture's
        // square, against the button around it.
        const QColor iconColor = colorOf(plotColors, state.checked ? "checkedGlyph" : "plotText");
        QVERIFY(sameColor(colorOf(icon, "color"), iconColor));
        const QPointF iconOrigin = iconButton->mapToScene(QPointF(0, 0)) * scale;
        const QColor iconPixel = pixelAt(image, iconOrigin + QPointF(12 * scale, 12 * scale));
        const QColor iconBehind = pixelAt(image, iconOrigin + QPointF(2.5 * scale, 12 * scale));
        QVERIFY2(channelDistance(iconPixel, iconColor) <= 3,
                 qPrintable(QStringLiteral("%1: the icon is %2, not %3").arg(name, iconPixel.name(), iconColor.name())));
        QVERIFY2(contrastRatio(iconPixel, iconBehind) >= 4.5,
                 qPrintable(describeContrast(name + QStringLiteral(": the drawn icon"), iconPixel, iconBehind)));
        if (state.focused) {
            const QColor drawnRing = pixel(25.5);
            QVERIFY2(contrastRatio(drawnRing, drawnGap) >= 3.0,
                     qPrintable(describeContrast(name + QStringLiteral(": the ring on the plate"), drawnRing, drawnGap)));
        }
    }

    // Space checks the focused button.
    button->setProperty("checked", false);
    button->forceActiveFocus(Qt::TabFocusReason);
    QTRY_VERIFY(button->property("visualFocus").toBool());
    QTest::keyClick(window, Qt::Key_Space);
    QTRY_VERIFY(button->property("checked").toBool());
}

void UiFoundationsTest::plotToolButtonIsAnAccessibleCheckableButton() {
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root = createWindow(engine, themedWindowQml(kBreezeDark, kPlotItems), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    auto *window = qobject_cast<QQuickWindow *>(root.get());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QQuickItem *button = itemNamed(root.get(), QStringLiteral("secondButton"));
    QVERIFY(button != nullptr);

    QAccessibleInterface *accessible = QAccessible::queryAccessibleInterface(button);
    QVERIFY(accessible != nullptr);
    // Qt reports a checkable button as a check box: a toggle button.
    QCOMPARE(accessible->role(), QAccessible::CheckBox);
    QCOMPARE(accessible->text(QAccessible::Name), QStringLiteral("Mute L"));
    QVERIFY(!accessible->state().checked);
    QVERIFY(button->property("activeFocusOnTab").toBool());

    // A click checks it.
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, button->mapToScene(QPointF(12, 12)).toPoint());
    QTRY_VERIFY(button->property("checked").toBool());
    QVERIFY(accessible->state().checked);
}

void UiFoundationsTest::activeSelectionIsUnmistakableInDark_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// On dark, the selection of the list with the keyboard is unmistakable
// against another list's (they were 1.04:1 and 6 ΔE apart), and still under
// the pointer, with every text and mark of a selected row keeping its
// contrast on it. Light's is the 43 % mix, its marks the theme's own.
void UiFoundationsTest::activeSelectionIsUnmistakableInDark() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);
    const QColor active = colorOf(tokens, "selection");
    const QColor inactive = colorOf(tokens, "selectionInactive");
    const QColor inactiveHovered = colorOf(tokens, "selectionInactiveHovered");
    if (dark) {
        // 1.16:1 in weight carries most of it (rowStatesStepApartInWeight
        // holds the whole ladder), 8.5 ΔE with the hue.
        QVERIFY2(contrastRatio(active, inactive) >= 1.16 && labDistance(active, inactive) >= 8.5,
                 qPrintable(describeContrast(QStringLiteral("active on inactive"), active, inactive)
                            + QStringLiteral(", %1 ΔE").arg(labDistance(active, inactive))));
        // Another list's under the pointer is still the less selected.
        QVERIFY2(contrastRatio(active, colorOf(tokens, "view")) > contrastRatio(inactiveHovered, colorOf(tokens, "view"))
                     && labDistance(active, inactiveHovered) >= 7.5,
                 qPrintable(inactiveHovered.name()));
    } else {
        QVERIFY(sameColor(active, fromHex(QStringLiteral("#acdcf6"))));
        QVERIFY(sameColor(colorOf(tokens, "negativeSelected"), colorOf(tokens, "negative")));
    }
    const QList<std::pair<const char *, double>> drawn{
        {"text", 4.5}, {"textColumn", 4.5}, {"textSecondarySelected", 4.5}, {"nowSelected", 4.5},
        {"textTertiarySelected", 5.4}, {"negativeSelected", 3.0}, {"focusRing", 3.0}};
    for (const char *under : {"selection", "selectionInactive", "selectionHovered", "selectionInactiveHovered"}) {
        for (const auto &[token, minimum] : drawn) {
            QVERIFY2(contrastRatio(colorOf(tokens, token), colorOf(tokens, under)) >= minimum,
                     qPrintable(describeContrast(QLatin1String(token) + QStringLiteral(" on ") + QLatin1String(under),
                                                 colorOf(tokens, token), colorOf(tokens, under))));
        }
    }
}

void UiFoundationsTest::selectedRowTextsNeverReadUnderTheirFigures_data() {
    QTest::addColumn<bool>("dark");
    QTest::newRow("breeze dark") << true;
    QTest::newRow("breeze light") << false;
}

// On every selection tint, a selected row's secondary text (its length, an
// unreadable title) and its column text (artist, album) read at least a step
// over its tertiary figures, as they do on the view: the figures are held at
// rowFigureContrast, 5.4:1, for antialiasing, and at 4.5:1 the length and an
// unreadable title read weaker than the track number beside them. They stay
// under the title.
void UiFoundationsTest::selectedRowTextsNeverReadUnderTheirFigures() {
    QFETCH(bool, dark);
    QQmlEngine engine;
    QString errorText;
    const std::unique_ptr<QObject> root =
        createWindow(engine, themedWindowQml(dark ? kBreezeDark : kBreezeLight, QString()), &errorText);
    QVERIFY2(root != nullptr, qPrintable(errorText));
    QObject *tokens = root->property("tokens").value<QObject *>();
    QVERIFY(tokens != nullptr);
    QVariant number;
    QVERIFY(QMetaObject::invokeMethod(tokens, "textTertiaryOn", Q_RETURN_ARG(QVariant, number),
                                      Q_ARG(QVariant, QVariant(true)), Q_ARG(QVariant, QVariant(false))));
    const QColor figures = number.value<QColor>();
    const QColor text = colorOf(tokens, "text");
    for (const char *under : {"selection", "selectionInactive", "selectionHovered", "selectionInactiveHovered",
                              "selectionPressed"}) {
        const QColor tint = colorOf(tokens, under);
        for (const char *token : {"textSecondarySelected", "textColumnSelected"}) {
            const QColor color = colorOf(tokens, token);
            QVERIFY2(contrastRatio(color, tint) >= 1.08 * contrastRatio(figures, tint)
                         && contrastRatio(color, tint) >= tokens->property("rowSecondaryContrast").toDouble()
                         && contrastRatio(text, tint) > contrastRatio(color, tint),
                     qPrintable(describeContrast(QLatin1String(token) + QStringLiteral(" on ") + QLatin1String(under),
                                                 color, tint)
                                + QStringLiteral(", ") + describeContrast(QStringLiteral("figures"), figures, tint)));
        }
    }
}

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
    // tests run in; TestSessionIsolation.h. With the style, Kirigami draws
    // theme icons in the colour asked for, as the plot tool buttons' glyphs
    // need. KDE's icon loader recolours an icon by name when the theme
    // follows the colour scheme, as Breeze does. Without a theme, it looks
    // for the Breeze that an app can embed, which this one does not.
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
    if (!installIconFixture(fixtures.filePath(QStringLiteral("data-dirs")))) {
        return 1;
    }
    QApplication app(argc, argv);
    returnFocusFromClosedPopups();
    UiFoundationsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_ui_foundations.moc"
