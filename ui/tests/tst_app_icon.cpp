// SPDX-License-Identifier: GPL-3.0-or-later

// The app icon (#373): a drawing of its own for each size, built in for the
// window icon and installed in the hicolor icon theme with the desktop file.
// The drawings are locked; the tests check the rules every drawing follows,
// so that a change to one fails on the rule it breaks.

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QIcon>
#include <QImage>
#include <QImageReader>
#include <QPixmap>
#include <QRect>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include "AppIcon.h"
#include "DesktopEntry.h"
#include "TestColor.h"
#include "TestPlatform.h"
#include "TestSessionIsolation.h"

namespace {

QImage render(const QString &path, int size) {
    QImageReader reader(path);
    reader.setScaledSize(QSize(size, size));
    return reader.read().convertToFormat(QImage::Format_ARGB32);
}

QByteArray contentsOf(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// The bounding box of the pixels that pass a test.
QRect boundsWhere(const QImage &image, const std::function<bool(QRgb)> &test) {
    QRect bounds;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (test(image.pixel(x, y))) {
                bounds |= QRect(x, y, 1, 1);
            }
        }
    }
    return bounds;
}

// The tile's square, rim included, found from its opaque pixels.
QRect tileOf(const QImage &image) {
    return boundsWhere(image, [](QRgb p) { return qAlpha(p) > 0; });
}

// The largest difference in any channel between two images of a size.
int maxDifference(const QImage &a, const QImage &b) {
    if (a.size() != b.size()) {
        return 256;
    }
    int largest = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y);
            const QRgb q = b.pixel(x, y);
            largest = std::max({largest, channelDistance(QColor(p), QColor(q)), std::abs(qAlpha(p) - qAlpha(q))});
        }
    }
    return largest;
}

// A drawing's file with only some of its lines, rendered at a size.
QImage renderLines(const QString &path, int size, const std::function<bool(const QString &)> &keep) {
    QStringList lines = QString::fromUtf8(contentsOf(path)).split(QLatin1Char('\n'));
    lines.removeIf([&](const QString &line) { return !keep(line); });
    QByteArray bytes = lines.join(QLatin1Char('\n')).toUtf8();
    QBuffer buffer(&bytes);
    QImageReader reader(&buffer, "svg");
    reader.setScaledSize(QSize(size, size));
    return reader.read().convertToFormat(QImage::Format_ARGB32);
}

bool isShape(const QString &line) {
    return line.contains(QLatin1String("<rect")) || line.contains(QLatin1String("<path "));
}

// Each trace of a drawing alone, by its id, rendered at a size without the
// tile, the rim or the other traces: each pixel's alpha is how much of it the
// trace covers.
QHash<QString, QImage> traceCoverage(const QString &path, int size) {
    static const QRegularExpression pathId(QStringLiteral("<path id=\"(\\w+)\""));
    QHash<QString, QImage> traces;
    for (const QString &line : QString::fromUtf8(contentsOf(path)).split(QLatin1Char('\n'))) {
        const QRegularExpressionMatch match = pathId.match(line);
        if (match.hasMatch()) {
            traces.insert(match.captured(1), renderLines(path, size, [&](const QString &other) { return other == line || !isShape(other); }));
        }
    }
    return traces;
}

// How much of a pixel a trace drawn alone covers, 0 to 1.
double alphaAt(const QImage &trace, int x, int y) {
    return qAlpha(trace.pixel(x, y)) / 255.0;
}

// A pixel a trace touches, past its faintest antialiasing.
constexpr double kTouched = 0.04;

// A trace drawn alone, column by column: how much of the column it covers,
// the rows it touches and the height of its centre.
struct Column {
    double sum = 0;
    int top = -1;
    int bottom = -1;
    double centre = -1;
};

Column columnOf(const QImage &trace, int x) {
    Column column;
    double moment = 0;
    for (int y = 0; y < trace.height(); ++y) {
        const double c = alphaAt(trace, x, y);
        if (c > kTouched) {
            column.top = column.top < 0 ? y : column.top;
            column.bottom = y;
        }
        column.sum += c;
        moment += c * (y + 0.5);
    }
    column.centre = column.sum > 0 ? moment / column.sum : -1;
    return column;
}

// The columns a trace drawn alone touches.
std::pair<int, int> columnsOf(const QImage &trace) {
    int first = -1;
    int last = -1;
    for (int x = 0; x < trace.width(); ++x) {
        if (columnOf(trace, x).top >= 0) {
            first = first < 0 ? x : first;
            last = x;
        }
    }
    return {first, last};
}

// The sizes with a drawing of their own for their slot at 2x scaling: 16 to
// 48 px their 1x drawings doubled, 64 px its drawing doubled. None for 24 px,
// whose slot at 2x takes the 22 px slot's (hicolorsOwnIndexPicksTheSlotsDrawings).
constexpr std::array<int, 6> kDoubledSizes{16, 22, 32, 36, 48, 64};

// The drawing for a size's slot at 2x scaling.
QString doubledPath(int size) {
    return QStringLiteral(":/icons/hicolor/%1x%1@2/apps/ferrous.svg").arg(size);
}

// A drawing as the tests check it: its file, the slot it is drawn for and its
// scale there, and its rim in device pixels: 1 at 1x, 2 at 2x. The scalable
// drawing is checked at 128 px, where its 1.5 unit rim is 3 whole device
// pixels.
struct Drawing {
    QString path;
    int slot = 0;
    int scale = 1;
    int rim = 1;

    int device() const { return slot * scale; }

    // The ids of the series, top harmonic first, as drawn: from 32 px the
    // fundamental and its 2nd and 3rd harmonics; in the 16 to 24 px slots the
    // fundamental and the 3rd (a middle trace there fuses with its neighbours).
    QStringList seriesIds() const {
        if (slot >= 32) {
            return {QStringLiteral("h3"), QStringLiteral("h2"), QStringLiteral("fundamental")};
        }
        return {QStringLiteral("h3"), QStringLiteral("fundamental")};
    }
};

} // namespace

Q_DECLARE_METATYPE(Drawing)

namespace {

// Every drawing: each size's, each doubled slot's, and the scalable one, for
// the slots no other drawing matches.
void addDrawingRows() {
    QTest::addColumn<Drawing>("drawing");
    for (const int size : FerrousAppIcon::kSizes) {
        QTest::addRow("%dpx", size) << Drawing{FerrousAppIcon::resourcePath(size), size, 1, 1};
    }
    for (const int size : kDoubledSizes) {
        QTest::addRow("%dpx@2", size) << Drawing{doubledPath(size), size, 2, 2};
    }
    QTest::addRow("scalable") << Drawing{FerrousAppIcon::resourcePath(0), 128, 1, 3};
}

// The tile inside its rim.
QRect insideRim(const QImage &image, const Drawing &drawing) {
    return tileOf(image).adjusted(drawing.rim, drawing.rim, -drawing.rim, -drawing.rim);
}

// The numbers of an SVG path's data, each with the command it belongs to and
// its place among that command's numbers.
struct PathNumber {
    QChar command;
    int place = 0;
    double value = 0;
};

std::vector<PathNumber> pathNumbers(const QString &data) {
    static const QRegularExpression token(QStringLiteral("[A-Za-z]|-?[0-9]+(?:\\.[0-9]+)?"));
    std::vector<PathNumber> numbers;
    QChar command;
    int place = 0;
    for (const QRegularExpressionMatch &match : token.globalMatch(data)) {
        const QString text = match.captured(0);
        if (text.front().isLetter()) {
            command = text.front();
            place = 0;
            continue;
        }
        numbers.push_back({command, place++, text.toDouble()});
    }
    return numbers;
}

// Each shape of a drawing, in order, by its element and id: a rect's
// numbers, or a path's data's.
QList<std::pair<QString, std::vector<PathNumber>>> shapesOf(const QString &path) {
    QList<std::pair<QString, std::vector<PathNumber>>> shapes;
    QXmlStreamReader svg(contentsOf(path));
    while (!svg.atEnd()) {
        if (svg.readNext() != QXmlStreamReader::StartElement) {
            continue;
        }
        const QXmlStreamAttributes attributes = svg.attributes();
        const QString id = svg.name().toString() + QLatin1Char('#') + attributes.value(QLatin1String("id")).toString();
        if (svg.name() == QLatin1String("rect")) {
            std::vector<PathNumber> numbers;
            for (const char *name : {"x", "y", "width", "height", "rx"}) {
                numbers.push_back({QLatin1Char('R'), 0, attributes.value(QLatin1String(name)).toDouble()});
            }
            shapes.push_back({id, numbers});
        } else if (svg.name() == QLatin1String("path")) {
            shapes.push_back({id, pathNumbers(attributes.value(QLatin1String("d")).toString())});
        }
    }
    return shapes;
}

QString installPrefix() {
    return qEnvironmentVariable("FERROUS_APP_ICON_INSTALL_PREFIX");
}

QString installedIcon(const QString &directory) {
    return QDir(installPrefix()).filePath(QStringLiteral("share/icons/hicolor/%1/apps/ferrous.svg").arg(directory));
}

// The theme icon's pixmap for a slot, with an index.theme for the hicolor
// theme of these directories, each with its keys, over the test's install.
QImage themeIconAt(const QList<std::pair<QString, QString>> &directories, int size, qreal scale) {
    QTemporaryDir index;
    QStringList names;
    QString text;
    for (const auto &[name, keys] : directories) {
        names << name;
        text += QStringLiteral("\n[%1]\n%2Context=Applications\n").arg(name, keys);
    }
    text += QStringLiteral("\n[scalable/apps]\nMinSize=1\nSize=128\nMaxSize=256\nContext=Applications\nType=Scalable\n");
    names << QStringLiteral("scalable/apps");
    text.prepend(QStringLiteral("[Icon Theme]\nName=Hicolor\nDirectories=%1\n").arg(names.join(QLatin1Char(','))));
    QFile theme(index.filePath(QStringLiteral("hicolor/index.theme")));
    if (!index.isValid() || !QDir(index.path()).mkpath(QStringLiteral("hicolor")) || !theme.open(QIODevice::WriteOnly)
        || theme.write(text.toUtf8()) <= 0) {
        return {};
    }
    theme.close();
    // A theme icon looks itself up again when the theme changes: render it
    // before the theme is restored.
    const QStringList searchPaths = QIcon::themeSearchPaths();
    const QString themeName = QIcon::themeName();
    QIcon::setThemeSearchPaths({index.path(), QDir(installPrefix()).filePath(QStringLiteral("share/icons"))});
    QIcon::setThemeName(QStringLiteral("hicolor"));
    const QImage shown = QIcon::fromTheme(QStringLiteral("ferrous")).pixmap(QSize(size, size), scale).toImage();
    QIcon::setThemeName(themeName);
    QIcon::setThemeSearchPaths(searchPaths);
    return shown.convertToFormat(QImage::Format_ARGB32);
}

} // namespace

class AppIconTest : public QObject {
    Q_OBJECT

private slots:
    void everySizeIsBuiltIn_data();
    void everySizeIsBuiltIn();
    void doubledSlotsDrawTheir1xCompositionAtTwice_data();
    void doubledSlotsDrawTheir1xCompositionAtTwice();
    void drawing24pxIsThe22pxMovedIn();
    void windowIconHasEachSizesDrawing();
    void everySizeInstalls_data();
    void everySizeInstalls();
    void noDrawingForA24pxSlotAt2x();
    void iconThemeGivesEachSizeItsDrawing_data();
    void iconThemeGivesEachSizeItsDrawing();
    void hicolorsOwnIndexPicksTheSlotsDrawings_data();
    void hicolorsOwnIndexPicksTheSlotsDrawings();
    void desktopFileNamesTheIcon();
    void desktopEntryIsTheInstalledOne_data();
    void desktopEntryIsTheInstalledOne();
    void contentSniffingFindsAnSvg_data() { addDrawingRows(); }
    void contentSniffingFindsAnSvg();
};

void AppIconTest::everySizeIsBuiltIn_data() {
    QTest::addColumn<int>("size");
    for (const int size : FerrousAppIcon::kSizes) {
        QTest::addRow("%dpx", size) << size;
    }
}

void AppIconTest::everySizeIsBuiltIn() {
    QFETCH(int, size);
    const QString path = FerrousAppIcon::resourcePath(size);
    QVERIFY2(QFile::exists(path), qPrintable(path));
    // Drawn at its own size, as declared in the file.
    QImageReader reader(path);
    QCOMPARE(reader.size(), QSize(size, size));
    const QImage image = render(path, size);
    QVERIFY2(!image.isNull(), qPrintable(reader.errorString()));
    // Any other size gets the scalable drawing.
    QVERIFY(QFile::exists(FerrousAppIcon::resourcePath(0)));
    QCOMPARE(FerrousAppIcon::resourcePath(40), QStringLiteral(":/icons/hicolor/scalable/apps/ferrous.svg"));
}

void AppIconTest::doubledSlotsDrawTheir1xCompositionAtTwice_data() {
    QTest::addColumn<int>("size");
    for (const int size : kDoubledSizes) {
        QTest::addRow("%dpx@2", size) << size;
    }
}

// A slot at 2x scaling shows the drawing it shows at 1x, doubled (otherwise
// the theme falls back to a larger size's drawing, with more traces or a
// lighter composition, or to the scalable one, so that a slot's icon changes
// with the scale): twice the 1x tile, and each trace from twice its 1x start
// to the tile's inner edge, its end centred on twice the 1x end's rows. From
// 32 to 48 px every coordinate and width of the file is twice the 1x file's,
// to within the files' rounding, the arcs' flags kept. (The 16 and 22 px
// slots' are smooth curves of their 1x strokes' heights doubled, the 64 px
// slot's the 64 px strokes doubled.)
void AppIconTest::doubledSlotsDrawTheir1xCompositionAtTwice() {
    QFETCH(int, size);
    const Drawing drawing{doubledPath(size), size, 2, 2};
    const Drawing single{FerrousAppIcon::resourcePath(size), size, 1, 1};
    QVERIFY2(QFile::exists(drawing.path), qPrintable(drawing.path));
    QCOMPARE(QImageReader(drawing.path).size(), QSize(2 * size, 2 * size));
    const QImage image = render(drawing.path, 2 * size);
    const QImage singleImage = render(single.path, size);
    const QRect singleTile = tileOf(singleImage);
    QCOMPARE(tileOf(image), QRect(singleTile.topLeft() * 2, singleTile.size() * 2));

    const QRect inside = insideRim(image, drawing);
    const QHash<QString, QImage> cover = traceCoverage(drawing.path, 2 * size);
    const QHash<QString, QImage> singleCover = traceCoverage(single.path, size);
    for (const QString &id : drawing.seriesIds()) {
        const QImage &trace = cover.value(id);
        const QImage &singleTrace = singleCover.value(id);
        const auto [first, last] = columnsOf(trace);
        const auto [singleFirst, singleLast] = columnsOf(singleTrace);
        QVERIFY2(std::abs(first - 2 * singleFirst) <= 1,
                 qPrintable(QStringLiteral("%1 from %2, the 1x from %3").arg(id).arg(first).arg(singleFirst)));
        QCOMPARE(last, inside.right());
        QCOMPARE(last + 1, 2 * (singleLast + 1));
        const double endCentre = columnOf(trace, last).centre;
        const double singleEnd = columnOf(singleTrace, singleLast).centre;
        QVERIFY2(std::abs(endCentre - 2 * singleEnd) <= 0.3,
                 qPrintable(QStringLiteral("%1 ends at %2, the 1x at %3").arg(id).arg(endCentre).arg(singleEnd)));
    }

    if (size < 32 || size > 48) {
        return;
    }
    const auto shapes = shapesOf(drawing.path);
    const auto singleShapes = shapesOf(single.path);
    QCOMPARE(shapes.size(), singleShapes.size());
    for (qsizetype n = 0; n < shapes.size(); ++n) {
        const auto &[id, numbers] = shapes[n];
        const auto &[singleId, singleNumbers] = singleShapes[n];
        QCOMPARE(id, singleId);
        QCOMPARE(numbers.size(), singleNumbers.size());
        for (size_t i = 0; i < numbers.size(); ++i) {
            QCOMPARE(numbers[i].command, singleNumbers[i].command);
            // An arc's rotation and flags, its 3rd to 5th numbers, are kept.
            const bool flag = numbers[i].command == QLatin1Char('A') && numbers[i].place >= 2 && numbers[i].place <= 4;
            const double wanted = flag ? singleNumbers[i].value : 2 * singleNumbers[i].value;
            QVERIFY2(std::abs(numbers[i].value - wanted) <= 0.0025,
                     qPrintable(QStringLiteral("%1, number %2: %3, not %4").arg(id).arg(i).arg(numbers[i].value).arg(wanted)));
        }
    }
}

// The 24 px drawing is the 22 px one moved a pixel in on a 24 px canvas, as
// Breeze draws its 24 px icons, for the window icon's 24 px slot (otherwise
// the slot takes the 32 px drawing scaled down, three thin traces, or the
// 22 px one scaled up): pixel for pixel the same, moved, with nothing else on
// the canvas.
void AppIconTest::drawing24pxIsThe22pxMovedIn() {
    QCOMPARE(QImageReader(FerrousAppIcon::resourcePath(24)).size(), QSize(24, 24));
    const QImage image = render(FerrousAppIcon::resourcePath(24), 24);
    QImage moved(24, 24, QImage::Format_ARGB32);
    moved.fill(Qt::transparent);
    const QImage source = render(FerrousAppIcon::resourcePath(22), 22);
    for (int y = 0; y < 22; ++y) {
        for (int x = 0; x < 22; ++x) {
            moved.setPixel(x + 1, y + 1, source.pixel(x, y));
        }
    }
    QVERIFY2(maxDifference(image, moved) <= 2, qPrintable(QString::number(maxDifference(image, moved))));
}

void AppIconTest::windowIconHasEachSizesDrawing() {
    const QIcon icon = FerrousAppIcon::icon();
    QVERIFY(!icon.isNull());
    const QList<QSize> available = icon.availableSizes();
    for (const int size : FerrousAppIcon::kSizes) {
        QVERIFY2(available.contains(QSize(size, size)), qPrintable(QString::number(size)));
        // At each size, that size's drawing, not another scaled.
        const QImage expected = render(FerrousAppIcon::resourcePath(size), size);
        const QImage shown = icon.pixmap(QSize(size, size), 1.0).toImage().convertToFormat(QImage::Format_ARGB32);
        QVERIFY2(maxDifference(shown, expected) <= 2, qPrintable(QString::number(size)));
    }
}

void AppIconTest::everySizeInstalls_data() {
    addDrawingRows();
}

// Each drawing installs in its hicolor directory, the built-in file.
void AppIconTest::everySizeInstalls() {
    if (installPrefix().isEmpty()) {
        QSKIP("FERROUS_APP_ICON_INSTALL_PREFIX names no install; CTest installs one");
    }
    QFETCH(Drawing, drawing);
    const QString path = installedIcon(drawing.path.section(QLatin1Char('/'), 3, 3));
    QVERIFY2(QFile::exists(path), qPrintable(path));
    const QByteArray installed = contentsOf(path);
    QVERIFY(!installed.isEmpty());
    QCOMPARE(installed, contentsOf(drawing.path));
}

// No 24x24@2 drawing, built in or installed: the hicolor theme's 22 px
// directories serve 20 to 24 px and come first, so a 24 px slot at 2x takes
// 22x22@2 (hicolorsOwnIndexPicksTheSlotsDrawings), and the window icon has
// 1x pixmaps only. The 24 px drawing stays, for the window icon's 24 px slot
// (windowIconHasEachSizesDrawing), and says so, so that no one takes it for
// what the icon theme shows at 24 px.
void AppIconTest::noDrawingForA24pxSlotAt2x() {
    QVERIFY(!QFile::exists(doubledPath(24)));
    QVERIFY(QFile::exists(FerrousAppIcon::resourcePath(24)));
    const QString note = QString::fromUtf8(contentsOf(FerrousAppIcon::resourcePath(24))).section(QStringLiteral("-->"), 0, 0);
    QVERIFY(note.contains(QLatin1String("serves only the built-in window icon's 24 px pixmap")));
    QVERIFY(note.contains(QLatin1String("hicolor's 22 px directories serve the 24 px slot")));
    QVERIFY(std::find(FerrousAppIcon::kSizes.cbegin(), FerrousAppIcon::kSizes.cend(), 24) != FerrousAppIcon::kSizes.cend());
    if (installPrefix().isEmpty()) {
        QSKIP("FERROUS_APP_ICON_INSTALL_PREFIX names no install; CTest installs one");
    }
    QVERIFY(QFile::exists(installedIcon(QStringLiteral("24x24"))));
    QVERIFY(!QDir(installPrefix()).exists(QStringLiteral("share/icons/hicolor/24x24@2")));
}

void AppIconTest::iconThemeGivesEachSizeItsDrawing_data() {
    QTest::addColumn<int>("size");
    QTest::addColumn<int>("scale");
    for (const int size : FerrousAppIcon::kSizes) {
        QTest::addRow("%dpx", size) << size << 1;
    }
    for (const int size : kDoubledSizes) {
        QTest::addRow("%dpx@2", size) << size << 2;
    }
}

// With an index of each fixed size and its 2x, the theme gives each slot
// its drawing at 1x, and at 2x the slot's drawing at 2x.
void AppIconTest::iconThemeGivesEachSizeItsDrawing() {
    if (installPrefix().isEmpty()) {
        QSKIP("FERROUS_APP_ICON_INSTALL_PREFIX names no install; CTest installs one");
    }
    QFETCH(int, size);
    QFETCH(int, scale);
    QList<std::pair<QString, QString>> directories;
    for (const int fixed : FerrousAppIcon::kSizes) {
        directories.push_back({QStringLiteral("%1x%1/apps").arg(fixed), QStringLiteral("Size=%1\nType=Fixed\n").arg(fixed)});
        directories.push_back({QStringLiteral("%1x%1@2/apps").arg(fixed), QStringLiteral("Size=%1\nScale=2\nType=Fixed\n").arg(fixed)});
    }
    const QImage shown = themeIconAt(directories, size, scale);
    const QImage expected = render(installedIcon((scale == 1 ? QStringLiteral("%1x%1") : QStringLiteral("%1x%1@2")).arg(size)), size * scale);
    QVERIFY2(maxDifference(shown, expected) <= 2, qPrintable(QString::number(maxDifference(shown, expected))));
}

void AppIconTest::hicolorsOwnIndexPicksTheSlotsDrawings_data() {
    QTest::addColumn<int>("size");
    QTest::addColumn<qreal>("scale");
    QTest::addColumn<QString>("directory");
    for (const int size : {16, 22, 32, 48}) {
        QTest::addRow("%dpx", size) << size << 1.0 << QStringLiteral("%1x%1").arg(size);
        QTest::addRow("%dpx@2", size) << size << 2.0 << QStringLiteral("%1x%1@2").arg(size);
        QTest::addRow("%dpx@1.5", size) << size << 1.5 << QStringLiteral("%1x%1@2").arg(size);
    }
    // The 22 px directories reach to 24 px, and come first.
    QTest::addRow("24px") << 24 << 1.0 << QStringLiteral("22x22");
    QTest::addRow("24px@2") << 24 << 2.0 << QStringLiteral("22x22@2");
    // 36 px, between the 32 and 48 px directories' reach, its own.
    QTest::addRow("36px") << 36 << 1.0 << QStringLiteral("36x36");
    QTest::addRow("36px@2") << 36 << 2.0 << QStringLiteral("36x36@2");
    QTest::addRow("36px@1.5") << 36 << 1.5 << QStringLiteral("36x36@2");
    // 64 px at 1.25x to 2x, where KDE's lookup took the 256 px drawing and
    // Qt's the scalable one. (At 1x Qt's own lookup, unlike KDE's, takes
    // the 256 px directory before the 64 px one.)
    QTest::addRow("64px@2") << 64 << 2.0 << QStringLiteral("64x64@2");
    QTest::addRow("64px@1.5") << 64 << 1.5 << QStringLiteral("64x64@2");
    QTest::addRow("64px@1.25") << 64 << 1.25 << QStringLiteral("64x64@2");
    QTest::addRow("128px") << 128 << 1.0 << QStringLiteral("128x128");
}

// The hicolor theme's own index, as the hicolor-icon-theme package has it
// (0.18): its application directories are "Threshold" ones, each serving
// its size and 2 px either side, and its 256 and 512 px ones scalable from
// 64 px. Qt's theme lookup, and KDE's, which a Plasma session uses (the
// same slots, checked by hand), take the first directory that serves a
// size, at the scale rounded up: so a slot at 1.25x or 1.5x takes the 2x
// drawing. A 24 px slot takes the 22 px drawing (the 24 px directories come
// after it), as Breeze's own application icons, which have no 24 px drawing,
// show theirs.
void AppIconTest::hicolorsOwnIndexPicksTheSlotsDrawings() {
    if (installPrefix().isEmpty()) {
        QSKIP("FERROUS_APP_ICON_INSTALL_PREFIX names no install; CTest installs one");
    }
    QFETCH(int, size);
    QFETCH(qreal, scale);
    QFETCH(QString, directory);
    QList<std::pair<QString, QString>> directories;
    for (const int fixed : {16, 22, 24, 32, 36, 48, 64, 72, 96, 128, 192, 256, 512}) {
        for (const QString &suffix : {QString(), QStringLiteral("@2")}) {
            QString keys = fixed >= 256 ? QStringLiteral("MinSize=64\nSize=%1\nMaxSize=%1\nType=Scalable\n").arg(fixed)
                                        : QStringLiteral("Size=%1\nType=Threshold\n").arg(fixed);
            if (!suffix.isEmpty()) {
                keys += QStringLiteral("Scale=2\n");
            }
            directories.push_back({QStringLiteral("%1x%1%2/apps").arg(fixed).arg(suffix), keys});
        }
    }
    const QImage shown = themeIconAt(directories, size, scale);
    const int device = qRound(size * scale);
    QCOMPARE(shown.size(), QSize(device, device));
    const QImage expected = render(installedIcon(directory), device);
    QVERIFY2(maxDifference(shown, expected) <= 2, qPrintable(QString::number(maxDifference(shown, expected))));
}

void AppIconTest::desktopFileNamesTheIcon() {
    if (installPrefix().isEmpty()) {
        QSKIP("FERROUS_APP_ICON_INSTALL_PREFIX names no install; CTest installs one");
    }
    const QString path = QDir(installPrefix()).filePath(QStringLiteral("share/applications/ferrous.desktop"));
    QVERIFY2(QFile::exists(path), qPrintable(path));
    const QStringList lines = QString::fromUtf8(contentsOf(path)).split(QLatin1Char('\n'));
    QVERIFY(lines.contains(QStringLiteral("Icon=ferrous")));
    const QStringList types = lines.filter(QStringLiteral("MimeType=")).join(QString()).section(QLatin1Char('='), 1)
                                  .split(QLatin1Char(';'));
    for (const auto *type : {"video/x-matroska", "video/mp4", "video/quicktime", "video/webm", "video/x-msvideo",
                             "audio/x-aiff", "audio/x-aifc", "audio/x-wavpack", "audio/x-ape", "audio/x-ms-wma",
                             "audio/matroska", "audio/x-m4b", "audio/basic"}) {
        QVERIFY2(types.contains(QString::fromLatin1(type)), type);
    }
}

void AppIconTest::desktopEntryIsTheInstalledOne_data() {
    QTest::addColumn<bool>("rpm");
    QTest::addColumn<bool>("flatpak");
    QTest::addColumn<QString>("expected");
    QTest::newRow("neither") << false << false << QString();
    QTest::newRow("RPM") << true << false << QStringLiteral("ferrous");
    QTest::newRow("Flatpak") << false << true << QStringLiteral("io.github.tiaxi.ferrous");
    // On a host with both, where the Flatpak's exported entry comes first in
    // the data directories, the RPM runs as its own entry.
    QTest::newRow("both") << true << true << QStringLiteral("ferrous");
}

void AppIconTest::desktopEntryIsTheInstalledOne() {
    QFETCH(bool, rpm);
    QFETCH(bool, flatpak);
    QFETCH(QString, expected);
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString home = root.filePath(QStringLiteral("home"));
    const QString exports = root.filePath(QStringLiteral("flatpak-exports"));
    const QString system = root.filePath(QStringLiteral("usr"));
    const auto install = [](const QString &dataDir, const QString &name) {
        QVERIFY(QDir().mkpath(dataDir + QStringLiteral("/applications")));
        QFile entry(QStringLiteral("%1/applications/%2.desktop").arg(dataDir, name));
        QVERIFY(entry.open(QIODevice::WriteOnly));
        QVERIFY(entry.write("[Desktop Entry]\nType=Application\nName=Ferrous\n") > 0);
    };
    if (flatpak) {
        install(exports, QStringLiteral("io.github.tiaxi.ferrous"));
    }
    if (rpm) {
        install(system, QStringLiteral("ferrous"));
    }
    const auto saved = [](const char *name) -> std::optional<QByteArray> {
        if (!qEnvironmentVariableIsSet(name)) {
            return std::nullopt;
        }
        return qgetenv(name);
    };
    const std::optional<QByteArray> savedHome = saved("XDG_DATA_HOME");
    const std::optional<QByteArray> savedDirs = saved("XDG_DATA_DIRS");
    const auto restore = qScopeGuard([&savedHome, &savedDirs]() {
        for (const auto &[name, value] : {std::pair{"XDG_DATA_HOME", savedHome}, std::pair{"XDG_DATA_DIRS", savedDirs}}) {
            if (value) {
                qputenv(name, *value);
            } else {
                qunsetenv(name);
            }
        }
    });
    qputenv("XDG_DATA_HOME", QFile::encodeName(home));
    qputenv("XDG_DATA_DIRS", QFile::encodeName(exports + QLatin1Char(':') + system));

    QCOMPARE(FerrousDesktopEntry::installedName(), expected);
}

// Tools that tell an image's format from its first bytes find the drawing an
// SVG: shared-mime-info looks for "<svg" starting in the first 256 bytes, as do
// gdk-pixbuf, Flatpak's icon check when it exports the app's icons, and the
// GTK desktops that show them. The drawing's comment goes inside the svg
// element, where its length cannot push the tag past them.
void AppIconTest::contentSniffingFindsAnSvg() {
    QFETCH(Drawing, drawing);
    const QByteArray source = contentsOf(drawing.path);
    const qsizetype tag = source.indexOf("<svg");
    QVERIFY2(tag >= 0 && tag <= 256, qPrintable(QString::number(tag)));
}

int main(int argc, char **argv) {
    useOffscreenPlatformByDefault(argc, argv);
    // No desktop session's platform theme, whose icon loader could answer
    // for the theme; TestSessionIsolation.h.
    isolateFromDesktopSession();
    QGuiApplication app(argc, argv);
    AppIconTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_app_icon.moc"
