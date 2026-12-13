// SPDX-License-Identifier: GPL-3.0-or-later

#include "QmlSmokeTest.h"

void QmlSmokeTest::initTestCase() {
    startCapturingMessages();
    // Every area runs alone, so none may rely on another's registrations.
    registerFerrousQmlTypes();
}

void QmlSmokeTest::init() {
    clearCapturedMessages();
    // Each test starts its bridges with empty user directories, so none
    // restores the session, settings or library an earlier test saved.
    m_userDirectories.emplace(m_userDirectoriesParent);
    QVERIFY(m_userDirectories->isValid());
}

void QmlSmokeTest::cleanup() {
    // The test's bridges are destroyed by now.
    m_userDirectories.reset();
    const QString warnings = takeCapturedMessagesText();
    QVERIFY2(warnings.isEmpty(), qPrintable(warnings));
}

void QmlSmokeTest::cleanupTestCase() {
    stopCapturingMessages();
}

void presentWithoutDrawing(QWindow &window) {
    WindowPresence *presence = WindowPresence::of(&window);
    presence->m_isVisible = [](const QWindow &) { return true; };
    presence->m_isExposed = [](const QWindow &) { return true; };
    presence->update();
}

void setTestExposed(QWindow &window, bool exposed) {
    for (WindowPresence *presence : window.findChildren<WindowPresence *>()) {
        if (presence->window() == &window) {
            presence->m_isExposed = [exposed](const QWindow &) { return exposed; };
        }
    }
    QExposeEvent event(exposed ? QRegion(QRect(QPoint(), window.size())) : QRegion());
    QCoreApplication::sendEvent(&window, &event);
}

void endTestUnexposedGrace(QWindow &window) {
    for (WindowPresence *presence : window.findChildren<WindowPresence *>()) {
        if (presence->window() == &window && presence->m_unexposedGrace.isActive()) {
            presence->m_unexposedGrace.stop();
            presence->unexposedGraceEnded();
        }
    }
}

int drawnCanvasFragments(QSGNode *node) {
    QSGNode *tilesRoot = node != nullptr ? node->childAtIndex(1) : nullptr;
    int fragments = 0;
    for (int i = 0; tilesRoot != nullptr && i < tilesRoot->childCount(); ++i) {
        const auto *fragment = static_cast<QSGSimpleTextureNode *>(tilesRoot->childAtIndex(i));
        if (!fragment->rect().isEmpty()) {
            ++fragments;
        }
    }
    return fragments;
}

void prepareHighRatePlayback(
    SpectrogramItem &item, int width, int height, int bins, bool rolling, int hop) {
    item.setWidth(width);
    item.setHeight(height);
    item.setDisplayMode(rolling ? 0 : 1);
    item.setPlaying(true);
    constexpr int columns = 12'000;
    item.feedPrecomputedChunk(
        QByteArray(bins * columns, '\x50'), bins, 0, columns,
        0, 200'000, 384'000, hop, false, true, 1, true, 1);
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_renderZoomLevel = item.referenceHopLocked() / hop;
    }
    setTestPosition(item, 0.5);
}

void WaylandFrameCadence::noteRequests(qint64 atNs) {
    const quint64 made = requests();
    const quint64 madeWindow = windowRequests();
    if (made == m_seen && madeWindow == m_seenWindow) {
        return;
    }
    m_paintRequested = m_paintRequested || made != m_seen;
    m_seen = made;
    m_seenWindow = madeWindow;
    m_requested = true;
    if (m_callbackNs < 0 && m_immediateNs < 0) {
        m_immediateNs = atNs + 10'000;
    }
}

void WaylandFrameCadence::commit(qint64 ns) {
    // Its callback comes with the next refresh.
    const qint64 since = ns - firstVblankNs;
    m_callbackNs = firstVblankNs + (since < 0 ? 0 : (since / refreshNs + 1) * refreshNs);
    m_slotNs = ns + kSlotNs;
}

void WaylandFrameCadence::startFrame(qint64 startNs, bool atCallback) {
    frames.push_back({startNs, atCallback, m_paintRequested});
    m_requested = false;
    m_paintRequested = false;
    time.nowNs = startNs + kSyncNs;
    sync(frames.back().paints);
    // The render thread commits the frame with the callback outstanding,
    // or at once.
    if (m_callbackNs >= 0) {
        m_commitWaits = true;
    } else {
        commit(startNs + kRenderNs);
    }
    noteRequests(time.nowNs);
}

void WaylandFrameCadence::run(qint64 endNs, const std::function<void(qint64)> &refresh) {
    // A frame asked for to begin with, as playback starting asks for one.
    m_seen = requests();
    m_seenWindow = windowRequests();
    m_requested = true;
    m_paintRequested = true;
    m_immediateNs = time.nowNs;
    const qint64 since = time.nowNs - firstVblankNs;
    m_nextVblankNs = firstVblankNs + (since <= 0 ? 0 : (since / refreshNs + 1) * refreshNs);
    while (true) {
        const qint64 wakeAt = wakeNs();
        qint64 next = std::min(endNs, m_nextVblankNs);
        for (const qint64 at : {m_immediateNs, m_slotNs, wakeAt}) {
            if (at >= 0 && at < next) {
                next = at;
            }
        }
        if (next >= endNs) {
            time.nowNs = endNs;
            return;
        }
        if (next == m_nextVblankNs) {
            m_nextVblankNs += refreshNs;
            const bool callback = m_callbackNs == next;
            if (callback) {
                m_callbackNs = -1;
                if (m_commitWaits) {
                    m_commitWaits = false;
                    commit(next);
                }
            }
            time.nowNs = next;
            refresh(next);
            if (callback && m_requested) {
                startFrame(next, true);
            }
        } else if (next == m_immediateNs) {
            m_immediateNs = -1;
            startFrame(next, false);
        } else if (next == m_slotNs) {
            m_slotNs = -1;
            time.nowNs = next;
            swapped();
            noteRequests(next);
        } else {
            time.nowNs = next;
            wakes.push_back(next);
            wake();
            noteRequests(next);
        }
    }
}

const WaylandFrameCadence::Frame *WaylandFrameCadence::paintStartedAfter(
    qint64 vblankNs, qint64 withinNs) const {
    for (const Frame &frame : frames) {
        if (frame.paints && frame.startNs >= vblankNs && frame.startNs < vblankNs + withinNs) {
            return &frame;
        }
    }
    return nullptr;
}

QString checkFramesKeepToRefreshes(WaylandFrameCadence &window,
    const std::function<bool(qint64)> &stale, const std::function<qint64()> &steps,
    double stepsPerRefresh) {
    const qint64 refresh = window.refreshNs;
    const qint64 startNs = window.time.nowNs;
    // After the first frames, which settle the view.
    const qint64 checkedFromNs = startNs + 20 * refresh;
    std::vector<qint64> staleRefreshes;
    qint64 firstStep = -1;
    window.run(startNs + 360 * refresh, [&](qint64 vblankNs) {
        if (vblankNs < checkedFromNs) {
            return;
        }
        if (firstStep < 0) {
            firstStep = steps();
        }
        // What a frame starting with this refresh would show: something
        // other than the frame on screen?
        if (stale(vblankNs + WaylandFrameCadence::kSyncNs)) {
            staleRefreshes.push_back(vblankNs);
        }
    });
    const auto at = [startNs](qint64 ns) {
        return QStringLiteral("%1 ms").arg((ns - startNs) / 1e6, 0, 'f', 3);
    };
    QStringList skipped;
    for (const qint64 vblankNs : staleRefreshes) {
        if (window.paintStartedAfter(vblankNs, refresh / 4) == nullptr && skipped.size() < 5) {
            skipped << at(vblankNs);
        }
    }
    if (!skipped.isEmpty()) {
        return QStringLiteral("refreshes skipped at %1").arg(skipped.join(QStringLiteral(", ")));
    }
    const bool steady = stepsPerRefresh >= 0.75;
    int drawn = 0;
    for (const WaylandFrameCadence::Frame &frame : window.frames) {
        if (frame.startNs < checkedFromNs) {
            continue;
        }
        drawn += frame.paints ? 1 : 0;
        const qint64 sinceVblank = ((frame.startNs - window.firstVblankNs) % refresh + refresh) % refresh;
        if (sinceVblank >= refresh / 4 || (steady && !frame.atCallback)) {
            return QStringLiteral("a frame at %1 started %2 ms after its refresh%3")
                .arg(at(frame.startNs))
                .arg(sinceVblank / 1e6, 0, 'f', 3)
                .arg(frame.atCallback ? QString() : QStringLiteral(", woken"));
        }
    }
    const auto woken = std::count_if(window.wakes.cbegin(), window.wakes.cend(),
        [checkedFromNs](qint64 ns) { return ns >= checkedFromNs; });
    if (steady && woken > 0) {
        return QStringLiteral("%1 frames woken by the timer").arg(woken);
    }
    const qint64 moved = steps() - firstStep;
    if (stepsPerRefresh >= 1.0 ? drawn < 339 : drawn < moved - 1 || drawn > moved + moved / 20 + 2) {
        return QStringLiteral("%1 frames for %2 steps").arg(drawn).arg(moved);
    }
    return QString();
}

QScreen *hiDpiTestScreen(double scale) {
    const QString name =
        QStringLiteral("ferrous-hidpi-%1").arg(static_cast<int>(std::lround(scale * 100.0)));
    const QList<QScreen *> screens = QGuiApplication::screens();
    const auto found = std::find_if(screens.begin(), screens.end(),
        [&name](const QScreen *screen) { return screen->name() == name; });
    return found != screens.end() ? *found : nullptr;
}

bool moveWindowToScreen(QQuickWindow &window, QScreen *screen) {
    window.setScreen(screen);
    window.setPosition(screen->geometry().topLeft() + QPoint(16, 16));
    return QTest::qWaitFor([&window, screen]() {
        return window.screen() == screen
            && std::abs(window.effectiveDevicePixelRatio() - screen->devicePixelRatio()) < 1e-9;
    }, 5000);
}

bool showOnScreen(QQuickWindow &window, double scale) {
    QScreen *screen = hiDpiTestScreen(scale);
    if (screen == nullptr) {
        return false;
    }
    window.resize(240, 160);
    if (!moveWindowToScreen(window, screen)) {
        return false;
    }
    window.show();
    return QTest::qWaitForWindowExposed(&window, 5000)
        && std::abs(window.effectiveDevicePixelRatio() - scale) < 1e-9;
}

OverlayOnScreen overlayOnScreen(QSGNode *node, int layer) {
    OverlayOnScreen shown;
    QSGNode *root = node->childAtIndex(layer);
    // Its images, then its lines' casings and its lines over them.
    QSGNode *images = root->childAtIndex(0);
    QSGNode *casings = root->childAtIndex(1);
    QSGNode *lines = root->childAtIndex(2);
    for (int i = 0; i < casings->childCount(); ++i) {
        const auto *casing = static_cast<QSGSimpleRectNode *>(casings->childAtIndex(i));
        if (!casing->rect().isEmpty()) {
            shown.casings.push_back(casing->rect());
        }
    }
    for (int i = 0; i < lines->childCount(); ++i) {
        const auto *line = static_cast<QSGSimpleRectNode *>(lines->childAtIndex(i));
        if (!line->rect().isEmpty()) {
            shown.lines.push_back(line->rect());
        }
    }
    for (int i = 0; i < images->childCount(); ++i) {
        const auto *image = static_cast<QSGSimpleTextureNode *>(images->childAtIndex(i));
        if (!image->rect().isEmpty() && image->texture() != nullptr) {
            shown.images.push_back({image->rect(), image->texture()->textureSize()});
        }
    }
    return shown;
}

OverlayOnScreen crosshairOnScreen(QSGNode *node) {
    OverlayOnScreen shown;
    for (const int layer : {kCrosshairChild, kCrosshairValueChild, kCrosshairTimeChild}) {
        const OverlayOnScreen part = overlayOnScreen(node, layer);
        shown.lines += part.lines;
        shown.casings += part.casings;
        shown.images += part.images;
    }
    return shown;
}

bool sendPendingBackendZoom(SpectrogramItem &item) {
    // At once, as the debounce's end would: its 150 ms are real time.
    if (item.m_zoomDebounceTimer->isActive()) {
        item.m_zoomDebounceTimer->stop();
        QMetaObject::invokeMethod(item.m_zoomDebounceTimer, "timeout");
    }
    return !item.m_zoomDebounceTimer->isActive();
}

void rebuildCanvasNow(
    SpectrogramItem &item, int width, int height,
    qint64 displayLeft, qint64 displayRight, bool rollingMode) {
    const auto job = item.makeRasterJobLocked(
        width, height, displayLeft, displayRight, rollingMode, 0.0);
    const auto result = job ? SpectrogramItem::rasterize(*job) : nullptr;
    if (!result || !item.installRasterResultLocked(*result)) {
        item.invalidateCanvas();
        return;
    }
    item.m_precomputedCanvasDirty = false;
}

bool advanceCanvasLocked(
    SpectrogramItem &item, qint64 displayLeft, qint64 displayRight, bool rollingMode) {
    return item.advancePrecomputedCanvasLocked(displayLeft, displayRight, rollingMode,
        item.m_now(), SpectrogramItem::gridSubpixelOffset(displayLeft, item.canvasZoomLocked()));
}

QImage canvasInViewOrder(const SpectrogramItem &item) {
    const QImage &canvas = item.m_canvas;
    const int filled = std::min(item.m_canvasFilledCols, canvas.width());
    const int start = (item.m_canvasWriteX - filled + canvas.width()) % canvas.width();
    QImage unwrapped(filled, canvas.height(), canvas.format());
    for (int x = 0; x < filled; ++x) {
        for (int y = 0; y < canvas.height(); ++y) {
            unwrapped.setPixel(x, y, canvas.pixel((start + x) % canvas.width(), y));
        }
    }
    return unwrapped;
}

bool spectrogramRasterPending(SpectrogramItem &item) {
    QMutexLocker lock(&item.m_stateMutex);
    return item.m_rasterPending;
}

void windowFrame(SpectrogramItem &item) {
    item.prepareFrame();
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_frameNow.reset();
    }
    item.handleWindowAfterAnimating();
}

QSGNode *paintSettled(SpectrogramItem &item, QSGNode *node) {
    node = item.updatePaintNode(node, nullptr);
    for (int round = 0; round < 8 && spectrogramRasterPending(item); ++round) {
        if (!QTest::qWaitFor([&item]() { return !spectrogramRasterPending(item); }, 5000)) {
            break;
        }
        {
            // Its window may have painted it meanwhile, taking what changed
            // of its canvas for the window's own node: this node needs it too.
            QMutexLocker lock(&item.m_stateMutex);
            item.markCanvasDirtyLocked();
        }
        node = item.updatePaintNode(node, nullptr);
    }
    return node;
}

void appendUtf8(QByteArray &out, const QString &value) {
    const QByteArray utf8 = value.toUtf8();
    appendLe<quint32>(out, static_cast<quint32>(utf8.size()));
    out.append(utf8);
}

QByteArray encodeRows(const QVector<BinaryTreeRow> &rows) {
    QByteArray out;
    appendLe<quint32>(out, static_cast<quint32>(rows.size()));
    for (const BinaryTreeRow &row : rows) {
        out.append(static_cast<char>(row.rowType));
        appendLe<quint16>(out, row.depth);
        appendLe<qint32>(out, row.sourceIndex);
        appendLe<quint32>(out, row.trackNumber);
        appendLe<quint32>(out, row.childCount);
        appendLe<qint32>(out, row.year);
        appendUtf8(out, row.title);
        appendUtf8(out, row.key);
        appendUtf8(out, row.artist);
        appendUtf8(out, row.path);
        appendUtf8(out, row.coverPath);
        appendLe<quint64>(out, row.coverStamp);
        appendUtf8(out, row.trackPath);
        appendLe<quint32>(out, static_cast<quint32>(row.playPaths.size()));
        for (const QString &playPath : row.playPaths) {
            appendUtf8(out, playPath);
        }
    }
    return out;
}

QByteArray sampleArtistAlbumTreeBinary(quint64 albumCoverStamp) {
    const QString trackPath = QStringLiteral("/music/artist/album/track01.flac");
    QVector<BinaryTreeRow> rows;
    rows.push_back(BinaryTreeRow{
        1,
        0,
        -1,
        0,
        1,
        QStringLiteral("Artist A (1)"),
        QStringLiteral("artist|Artist A"),
        QStringLiteral("Artist A"),
        QStringLiteral("/music/Artist A"),
        {},
        {},
        {},
    });
    rows.push_back(BinaryTreeRow{
        2,
        1,
        0,
        0,
        1,
        QStringLiteral("Album A"),
        QStringLiteral("album|Artist A|Album A"),
        QStringLiteral("Artist A"),
        QStringLiteral("/music/Artist A/Album A"),
        QStringLiteral("/music/Artist A/Album A/cover.jpg"),
        {},
        {},
        albumCoverStamp,
    });
    rows.push_back(BinaryTreeRow{
        4,
        2,
        -1,
        1,
        0,
        QStringLiteral("01 - Track 01"),
        QStringLiteral("track|/music/artist/album/track01.flac"),
        QStringLiteral("Artist A"),
        trackPath,
        {},
        trackPath,
        QStringList{trackPath},
    });
    return encodeRows(rows);
}

QString formatQmlErrors(const QList<QQmlError> &errors) {
    QStringList lines;
    lines.reserve(errors.size());
    for (const QQmlError &error : errors) {
        lines.push_back(error.toString());
    }
    return lines.join('\n');
}

QObject *findObjectByStringProperty(QObject *root, const char *propertyName, const QString &expectedValue) {
    if (!root) {
        return nullptr;
    }
    if (root->property(propertyName).toString() == expectedValue) {
        return root;
    }
    const QObjectList children = root->children();
    for (QObject *child : children) {
        if (QObject *match = findObjectByStringProperty(child, propertyName, expectedValue)) {
            return match;
        }
    }
    return nullptr;
}

QQuickItem *findQuickItemByObjectName(QQuickItem *root, const QString &objectName) {
    if (root->objectName() == objectName) {
        return root;
    }
    for (QQuickItem *child : root->childItems()) {
        if (QQuickItem *match = findQuickItemByObjectName(child, objectName)) {
            return match;
        }
    }
    return nullptr;
}

QObject *createQmlObjectFromSource(
    QQmlEngine &engine,
    const QByteArray &qmlSource,
    const QUrl &baseUrl,
    QString *errorText) {
    QQmlComponent component(&engine);
    component.setData(qmlSource, baseUrl);
    if (!component.errors().isEmpty()) {
        if (errorText) {
            *errorText = formatQmlErrors(component.errors());
        }
        return nullptr;
    }

    QObject *object = component.create();
    if (!object && errorText) {
        *errorText = formatQmlErrors(component.errors());
    }
    return object;
}

QQuickWindow *loadMainWindowShown(QQmlApplicationEngine &engine, LibraryTreeModel &libraryModel) {
    MainWindowOptions options;
    options.activate = false;
    return loadMainWindow(engine, libraryModel, options);
}

QStringList errorHistoryMessages(QObject *errors) {
    QStringList messages;
    auto *entries = qvariant_cast<QAbstractItemModel *>(errors->property("entries"));
    if (entries == nullptr) {
        return messages;
    }
    const int messageRole = entries->roleNames().key("message");
    for (int row = 0; row < entries->rowCount(); ++row) {
        messages.push_back(entries->index(row, 0).data(messageRole).toString());
    }
    return messages;
}

QList<QQuickItem *> visibleTextItems(QQuickItem *root, const QString &text) {
    QList<QQuickItem *> found;
    const std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
        if (!item->isVisible()) {
            return;
        }
        if (item->property("text").toString() == text && item->property("lineCount").isValid()) {
            found.push_back(item);
        }
        for (QQuickItem *child : item->childItems()) {
            visit(child);
        }
    };
    visit(root);
    return found;
}

bool clearOfTheOtherButtons(QQuickItem *button) {
    QQuickItem *parentRow = button->parentItem();
    const QRectF own = sceneRectOf(button);
    if (parentRow == nullptr || !sceneRectOf(parentRow).contains(own)
        || own.left() < 0 || own.right() > button->window()->width()) {
        return false;
    }
    QQuickItem *row = button->parentItem();
    while (row != nullptr && row->parentItem() != nullptr
           && !row->objectName().contains(QStringLiteral("Controls"))
           && !row->objectName().contains(QStringLiteral("Strip"))) {
        row = row->parentItem();
    }
    if (row == nullptr) {
        return false;
    }
    const QRectF rect = sceneRectOf(button);
    const std::function<bool(QQuickItem *)> overlaps = [&](QQuickItem *item) {
        if (!item->isVisible()) {
            return false;
        }
        if (item != button && item->property("flat").isValid()
            && sceneRectOf(item).intersects(rect)) {
            return true;
        }
        for (QQuickItem *child : item->childItems()) {
            if (overlaps(child)) {
                return true;
            }
        }
        return false;
    };
    return !overlaps(row);
}

QPoint centerInWindow(QQuickItem *item) {
    return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
}

bool finishIncubation(QQmlEngine &engine) {
    QQmlIncubationController *controller = engine.incubationController();
    if (controller == nullptr) {
        return true;
    }
    return QTest::qWaitFor([controller]() { return controller->incubatingObjectCount() == 0; });
}

bool clickButton(QObject *window, const QString &objectName) {
    QObject *button = window->findChild<QObject *>(objectName);
    return button != nullptr && QMetaObject::invokeMethod(button, "clicked");
}

void callMprisQuit() {
    MprisController mpris(nullptr);
    mpris.quitApplication();
}

QQuickItem *shownItemNamed(QQuickItem *root, const QString &objectName) {
    for (QQuickItem *child : root->childItems()) {
        if (!child->isVisible()) {
            continue;
        }
        if (child->objectName() == objectName) {
            return child;
        }
        if (QQuickItem *found = shownItemNamed(child, objectName)) {
            return found;
        }
    }
    return nullptr;
}

void giveSampleDetail(WaveformEditorItem &item, int rate, int channels, double start, double end,
    bool sameSource) {
    const qint64 firstFrame = std::llround(start * rate);
    const int points = static_cast<int>(std::llround((end - start) * rate));
    if (!sameSource) item.clearDetailLocked();
    item.m_sampleRateHz = rate;
    item.m_channelCount = channels;
    auto &detail = item.m_detail;
    detail = {};
    detail.sampleRateHz = rate;
    detail.channelCount = channels;
    detail.startSeconds = static_cast<double>(firstFrame) / rate;
    detail.endSeconds = static_cast<double>(firstFrame + points) / rate;
    detail.framesPerPoint = 1;
    detail.pointCount = points;
    detail.extrema.resize(static_cast<std::size_t>(points) * channels * 2);
    for (int point = 0; point < points; ++point) {
        const double frame = static_cast<double>(firstFrame + point);
        for (int channel = 0; channel < channels; ++channel) {
            // Off the lane's center line, which is drawn over the waveform.
            const auto value = static_cast<float>(
                0.5 + 0.35 * std::sin(frame * 0.05 * (1.0 + 0.2 * channel) + channel));
            const std::size_t index = (static_cast<std::size_t>(point) * channels + channel) * 2;
            detail.extrema[index] = value;
            detail.extrema[index + 1] = value;
        }
    }
}

QString lanesWithEmptyColumns(const QImage &image, int lanes, int skipFirst, int skipLast) {
    const QImage pixels = image.convertToFormat(QImage::Format_RGB32);
    QString result;
    for (int lane = 0; lane < lanes; ++lane) {
        const int top = lane * pixels.height() / lanes + 1;
        const int bottom = (lane + 1) * pixels.height() / lanes - 1;
        // Raw pixels and flags, as an unoptimized build checks millions.
        std::vector<unsigned char> drawn(static_cast<std::size_t>(pixels.width()), 0);
        unsigned char *const flags = drawn.data();
        const int width = pixels.width();
        int left = width;
        for (int y = top; y < bottom && left > 0; ++y) {
            const auto *row = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
            for (int x = 0; x < width; ++x) {
                const QRgb pixel = row[x];
                const auto green = static_cast<int>((pixel >> 8) & 0xffU);
                const auto red = static_cast<int>((pixel >> 16) & 0xffU);
                // As isWaveformPixel.
                if (flags[x] == 0 && green >= 70 && green >= red + 40) {
                    flags[x] = 1;
                    --left;
                }
            }
        }
        int empty = 0;
        int first = -1;
        for (int x = 0; x < width; ++x) {
            if (flags[x] != 0 || (x >= skipFirst && x <= skipLast)) continue;
            if (first < 0) first = x;
            ++empty;
        }
        if (empty > 0) {
            result += QStringLiteral("lane %1: %2 of %3 columns empty from %4; ")
                .arg(lane).arg(empty).arg(pixels.width()).arg(first);
        }
    }
    return result;
}

double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

void prepareWholeTrackPlayback(SpectrogramItem &item, double position) {
    item.setWidth(400);
    item.setHeight(100);
    item.setDisplayMode(1);
    constexpr int bins = 64;
    constexpr int hop = 20'480;
    constexpr int columns = 380;
    item.feedPrecomputedChunk(QByteArray(bins * columns, '\x50'), bins, 0, columns,
        0, columns, 48'000, hop, true, true, 1, true, 1);
    {
        QMutexLocker lock(&item.m_stateMutex);
        item.m_renderZoomLevel = 1024.0 / hop;
    }
    setTestPosition(item, position);
    item.setPlaying(true);
    setTestPosition(item, position);
}

bool playbackFrameScheduled(const SpectrogramItem &item) {
    return item.m_frameScheduler != nullptr && item.m_frameScheduler->dueNs(&item) >= 0;
}

void feedColumnStripes(SpectrogramItem &item) {
    QByteArray data(kStripeBins * kStripeColumns, Qt::Uninitialized);
    for (int column = 0; column < kStripeColumns; ++column) {
        std::fill_n(data.data() + static_cast<qsizetype>(column) * kStripeBins, kStripeBins,
            static_cast<char>(40 + (column * 53) % 180));
    }
    item.feedPrecomputedChunk(data, kStripeBins, 0, kStripeColumns, 0, kStripeColumns,
        48'000, 1024, true, true, 1, true, 1);
}

void prepareScrollingPlayback(SpectrogramItem &item, TestTime &time, int mode, double height) {
    time.drive(item);
    item.setWidth(400);
    item.setHeight(height);
    item.setDisplayMode(mode);
    feedColumnStripes(item);
    setTestPosition(item, 40.0);
    item.setPlaying(true);
    setTestPosition(item, 40.0);
}

void addScrollingRows() {
    QTest::addColumn<int>("mode");
    QTest::addColumn<double>("scale");
    for (const double scale : {1.0, 1.25, 1.5, 2.0}) {
        QTest::addRow("rolling %gx", scale) << 0 << scale;
        QTest::addRow("centered %gx", scale) << 1 << scale;
    }
}

QQuickWindow *loadActiveMainWindow(QQmlApplicationEngine &engine, LibraryTreeModel &libraryModel) {
    return loadMainWindow(engine, libraryModel);
}

QQuickWindow *viewerWindowNamed(QQmlApplicationEngine &engine, const QString &name) {
    return qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()->findChild<QObject *>(name));
}

bool sendWheel(QQuickWindow *window, QPointF scenePosition, QPoint pixelDelta, QPoint angleDelta,
               Qt::ScrollPhase phase, const QPointingDevice *device) {
    QWheelEvent event(scenePosition, window->mapToGlobal(scenePosition),
                      pixelDelta, angleDelta, Qt::NoButton, Qt::NoModifier, phase, false,
                      Qt::MouseEventNotSynthesized, device);
    QSpontaneKeyEvent::setSpontaneous(&event);
    QCoreApplication::sendEvent(window, &event);
    return event.isAccepted();
}

QQuickItem *visibleItemNamed(QQuickWindow *window, const QString &objectName) {
    const std::function<QQuickItem *(QQuickItem *)> find = [&](QQuickItem *item) -> QQuickItem * {
        if (item->objectName() == objectName && item->isVisible()) {
            return item;
        }
        for (QQuickItem *child : item->childItems()) {
            if (QQuickItem *found = find(child)) {
                return found;
            }
        }
        return nullptr;
    };
    return find(window->contentItem());
}

bool anyMenuVisible(QObject *root, const QString &objectName) {
    const QList<QObject *> menus = root->findChildren<QObject *>(objectName);
    return std::any_of(menus.cbegin(), menus.cend(), [](QObject *menu) {
        return menu->property("visible").toBool();
    });
}

QRectF sceneRectOf(const QQuickItem *item) {
    return item->mapRectToScene(item->boundingRect());
}

QList<QQuickItem *> visibleItemsNamed(QQuickItem *root, const QString &objectName) {
    QList<QQuickItem *> found;
    const std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
        if (item->objectName() == objectName && item->isVisible()) {
            found.push_back(item);
        }
        for (QQuickItem *child : item->childItems()) {
            visit(child);
        }
    };
    visit(root);
    return found;
}

QQuickItem *firstVisibleItemNamed(QQuickItem *root, const QString &objectName) {
    const QList<QQuickItem *> found = visibleItemsNamed(root, objectName);
    return found.isEmpty() ? nullptr : found.constFirst();
}

void setPlayingTrack(QObject *bridge) {
    bridge->setProperty("currentTrackTitle", QStringLiteral("Morning Tide Field"));
    bridge->setProperty("currentTrackArtist", QStringLiteral("The Quiet Meridian"));
    bridge->setProperty("currentTrackAlbum", QStringLiteral("Small Hours"));
    bridge->setProperty("currentTrackPath", QStringLiteral("/music/Morning Tide Field.flac"));
    bridge->setProperty("durationText", QStringLiteral("03:49"));
    bridge->setProperty("durationSeconds", 229.0);
    bridge->setProperty("playbackState", QStringLiteral("Playing"));
}

QString savedCover(const QTemporaryDir &dir, int width, int height) {
    const QString path = dir.filePath(QStringLiteral("cover.png"));
    QImage cover(width, height, QImage::Format_RGB32);
    cover.fill(Qt::darkCyan);
    return cover.save(path) ? path : QString();
}

QRgb colorOf(QObject *object, const char *name) {
    return object->property(name).value<QColor>().rgba();
}

bool tabTo(QQuickWindow *host, QQuickItem *stop) {
    for (int press = 0; press < 24 && host->activeFocusItem() != stop; ++press) {
        QTest::keyClick(host, Qt::Key_Tab);
    }
    return host->activeFocusItem() == stop;
}

bool clickVisibleButton(QQuickWindow *window, const QString &objectName) {
    QQuickItem *button = visibleItemNamed(window, objectName);
    if (button == nullptr || !button->isEnabled()) {
        return false;
    }
    const QPointF center = button->mapToScene(QPointF(button->width() / 2, button->height() / 2));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
    return true;
}

bool popupFadingOut(QObject *popup) {
    return popup->property("visible").toBool() && !popup->property("opened").toBool();
}

QQuickWindow *dialogWindowOf(QObject *dialog) {
    return qobject_cast<QQuickWindow *>(dialog);
}

bool dialogClosing(QObject *dialog) {
    return dialogWindowOf(dialog) != nullptr ? !dialog->property("visible").toBool() : popupFadingOut(dialog);
}

bool clickTwiceAsItCloses(QQuickWindow *window, const QString &objectName, QObject *dialog) {
    QQuickWindow *host = dialogWindowOf(dialog) != nullptr ? dialogWindowOf(dialog) : window;
    QQuickItem *button = visibleItemNamed(host, objectName);
    if (button == nullptr || !button->isEnabled()) {
        return false;
    }
    const QPoint center = centerInWindow(button);
    QTest::mouseClick(host, Qt::LeftButton, Qt::NoModifier, center);
    if (!dialogClosing(dialog)) {
        return false;
    }
    QTest::mouseClick(host, Qt::LeftButton, Qt::NoModifier, center);
    return true;
}

namespace {

// What has the keyboard in a dialog as it opens: a popup's content, or a
// dialog window's body.
QQuickItem *dialogContent(QObject *dialog) {
    const char *name = dialogWindowOf(dialog) != nullptr ? "body" : "contentItem";
    return qobject_cast<QQuickItem *>(qvariant_cast<QObject *>(dialog->property(name)));
}

} // namespace

bool keyboardInPopupContent(QObject *dialog) {
    QQuickItem *content = dialogContent(dialog);
    if (content == nullptr) {
        return false;
    }
    // A window takes keys once the window system activates it.
    if (QQuickWindow *own = dialogWindowOf(dialog)) {
        return QTest::qWaitFor([&]() { return own->isActive() && own->activeFocusItem() == content; });
    }
    return content->hasActiveFocus();
}

bool tabToPopupFooter(QQuickWindow *window, QObject *dialog) {
    QQuickWindow *own = dialogWindowOf(dialog);
    QQuickWindow *host = own != nullptr ? own : window;
    QQuickItem *content = dialogContent(dialog);
    auto *footer = qobject_cast<QQuickItem *>(qvariant_cast<QObject *>(dialog->property("footer")));
    QQuickItem *dialogItem = own != nullptr ? own->contentItem()
                                            : (content != nullptr ? content->parentItem() : nullptr);
    if (dialogItem == nullptr || footer == nullptr) {
        return false;
    }
    for (int i = 0; i < 10; ++i) {
        QTest::keyClick(host, Qt::Key_Tab);
        QQuickItem *focused = host->activeFocusItem();
        if (focused == nullptr || !dialogItem->isAncestorOf(focused)) {
            return false;
        }
        if (footer->isAncestorOf(focused)) {
            return true;
        }
    }
    return false;
}

bool popupsSettled() {
    for (QWindow *window : QGuiApplication::topLevelWindows()) {
        for (QObject *object : window->findChildren<QObject *>()) {
            if (object->inherits("QQuickPopup") && object->property("visible").toBool()
                && !object->property("opened").toBool()) {
                return false;
            }
        }
    }
    return true;
}

// Compiled here, after QmlSmokeTest.h opened the items' private members to
// the tests, not in the build's mocs_compilation.cpp, where an earlier moc file
// would have included their headers without that.
#include "moc_QmlSmokeTest.cpp"
