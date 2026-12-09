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
    void tokensMeetTheirContrast_data();
    void tokensMeetTheirContrast();
    void plotColorsFollowThePlot_data();
    void viewerWaveformIsDarkInEitherTheme();
    void plotColorsFollowThePlot();
    void plotGuideReadsOnTheFloor_data();
    void plotGuideReadsOnTheFloor();
    void selectionOutweighsRowHover_data();
    void selectionOutweighsRowHover();
    void unreadableMarkReadsOnEveryRowBackground_data();
    void unreadableMarkReadsOnEveryRowBackground();
    void playNextPlaceReadsBesideTheRowNumber_data();
    void playNextPlaceReadsBesideTheRowNumber();
    void rowBackgroundShowsEachState_data();
    void rowBackgroundShowsEachState();
    void regionHeaderGivesUpTheTotalsBeforeTheName_data();
    void regionHeaderGivesUpTheTotalsBeforeTheName();
    void compactRegionHeaderShowsItsCompactTotals();
    void plotPlateLabelHoldsItsLine_data();
    void plotPlateLabelHoldsItsLine();
    void viewerToolButtonShowsAKeyPressAtOnce_data();
    void viewerToolButtonShowsAKeyPressAtOnce();
    void viewerToolButtonShowsPressAndFocusOnACheckedToggle_data();
    void viewerToolButtonShowsPressAndFocusOnACheckedToggle();
    void plotToolButtonIsAnAccessibleCheckableButton();
    void activeSelectionIsUnmistakableInDark_data();
    void activeSelectionIsUnmistakableInDark();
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
    // At rest, no track loaded: the ground is the app icon's indigo, the
    // no-cover stand-in's; the seam between lanes is a cut, the plot's deep
    // violet, all but that ground, the meter's seam, in the plot's hue
    // rather than the playing seam's grey, under a lit edge well apart from
    // the rest lines.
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

    // The states climb one ladder by luminance, not by hue alone: hover <
    // inactive selection < selection < the selection under the pointer, each
    // step at least 0.12 in contrast on the view and some 1.1:1 apart (the
    // hover and the inactive selection were 1.06:1 apart on dark and 1.02:1
    // on light, one band to someone who tells the blue from the grey
    // poorly). The inactive selection answers the pointer by as much.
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
                < contrastRatio(selection, view));
    }
    // Every text a selected row draws keeps its floor on each state: the
    // title 7:1, the secondary text and the playing amber 4.5:1.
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

    // Under the pointer, a press replaces the hover's fill with the
    // pressed one on its first frame (the hover's wash stayed under it, and
    // a press barely showed), and the release brings the hover back.
    QQuickItem *hover = childNamed(button, QStringLiteral("viewerToolButtonHover"));
    QQuickItem *pressedFill = childNamed(button, QStringLiteral("viewerToolButtonPressed"));
    QVERIFY(hover != nullptr && pressedFill != nullptr);
    const QPoint inside = button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint();
    QTest::mouseMove(window, inside);
    QTRY_VERIFY(button->property("hovered").toBool());
    (void)animations.step(1000);
    QVERIFY(hover->isVisible());
    QCOMPARE(hover->opacity(), 1.0);
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, inside);
    QVERIFY(button->property("down").toBool());
    QVERIFY(!hover->isVisible());
    QVERIFY(pressedFill->isVisible());
    const QColor drawnPointerPress = drawnFill();
    QVERIFY2(channelDistance(drawnPointerPress, drawnOver(pressed, surface)) <= 3,
             qPrintable(QStringLiteral("the first frame of the pointer's press is %1, not %2")
                            .arg(drawnPointerPress.name(), drawnOver(pressed, surface).name())));
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, inside);
    QVERIFY(!button->property("down").toBool());
    QVERIFY(!pressedFill->isVisible());
    QVERIFY(hover->isVisible());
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

// The plot's own tool buttons, beside the viewer's toggles above:
// Checked is a solid fill with the glyph or letter in the checked glyph
// colour; keyboard focus is a separate 2 px ring 1 px outside the button,
// with a 1 px gap in the plate's colour; checked and focused shows both.
// Each state is drawn and measured: the fill on the plate (3:1), the glyph
// or letter on the fill (4.5:1) and the ring on the plate (3:1).
void checkPlotToolButtonDrawsCheckedAndFocusApart(bool dark, int plotMode) {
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

} // namespace

void UiFoundationsTest::viewerToolButtonShowsPressAndFocusOnACheckedToggle_data() {
    QTest::addColumn<bool>("dark");
    QTest::addColumn<int>("plotMode");
    // Whether the viewer's toggle is measured on the plot too; the plot
    // tool buttons are on every one.
    QTest::addColumn<bool>("measuresToggle");
    QTest::newRow("spectrogram, dark") << true << 0 << true;
    QTest::newRow("spectrogram, light") << false << 0 << true;
    QTest::newRow("waveform, dark") << true << 1 << false;
    QTest::newRow("waveform, light") << false << 1 << true;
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
    QFETCH(bool, measuresToggle);
    if (!measuresToggle) {
        checkPlotToolButtonDrawsCheckedAndFocusApart(dark, plotMode);
        return;
    }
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

    // The plot tool buttons draw the same states apart.
    checkPlotToolButtonDrawsCheckedAndFocusApart(dark, plotMode);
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
        // 1.16:1 in weight carries most of it (selectionOutweighsRowHover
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
