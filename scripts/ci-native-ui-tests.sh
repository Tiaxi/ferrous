#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The UI tests that need a native platform, which CI runs under Xvfb after
# CTest: the native waveform and spectrogram rendering and texture reuse,
# with OpenGL, and the menus' export to a Global Menu over DBusMenu, which Qt
# does for X11 and Wayland windows only (offscreen, the export's test skips).
#
#   ci-native-ui-tests.sh <build-dir>

set -euo pipefail

build="${1:?Usage: $(basename "$0") <build-dir>}"

# Starts Xvfb on display :$1 with the screen size $2 and waits for its socket.
start_xvfb() {
    Xvfb ":$1" -screen 0 "$2" -nolisten tcp &
    xvfb_pids+=("$!")
    for _ in 1 2 3 4 5; do
        [[ -S "/tmp/.X11-unix/X$1" ]] && return 0
        sleep 1
    done
}

xvfb_pids=()
trap 'kill "${xvfb_pids[@]}" 2>/dev/null || true' EXIT

start_xvfb 99 3440x1440x24
(
    export DISPLAY=:99 QT_QPA_PLATFORM=xcb QT_QUICK_BACKEND=rhi
    export QSG_RHI_BACKEND=opengl QSG_RENDER_LOOP=basic LIBGL_ALWAYS_SOFTWARE=1
    smoke="${build}/ferrous_qml_smoke_tests"
    "${smoke}" waveformSceneGraphMatchesRaster waveformSceneGraphReusesTextures \
        waveformSceneGraphDrawsEveryLaneAtDeepZoom
    QT_SCALE_FACTOR=2 "${smoke}" waveformSceneGraphMatchesRaster \
        waveformSceneGraphDrawsEveryLaneAtDeepZoom
    QSG_RENDER_LOOP=threaded "${smoke}" waveformSceneGraphMatchesRaster
    # The spectrogram's canvas textures, updated in place, against the
    # canvas: each scale's rows run where the window has that scale.
    "${smoke}" spectrogramSceneGraphDrawsTheCanvas \
        spectrogramScrollingFramesMoveAPixelAtATime spectrogramWideCanvasDrawsEveryTile \
        spectrogramCanvasTexturesSurviveSceneGraphChanges
    for scale in 1.25 1.5 2; do
        QT_SCALE_FACTOR="${scale}" "${smoke}" spectrogramSceneGraphDrawsTheCanvas
    done
    QSG_RENDER_LOOP=threaded "${smoke}" spectrogramSceneGraphDrawsTheCanvas
)

start_xvfb 98 1280x800x24
DISPLAY=:98 QT_QPA_PLATFORM=xcb LIBGL_ALWAYS_SOFTWARE=1 "${build}/ferrous_global_menu_tests" \
    windowsMenusGoToTheGlobalMenuOverDBusMenu nativeMenuTakesItsItemsOnceInItsMenuBar
