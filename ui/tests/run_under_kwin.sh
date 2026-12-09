#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Runs a Qt test program on Wayland, in a nested, headless KWin of its own
# (kwin_wayland --virtual), and exits with the program's status.
# Usage: tests/run_under_kwin.sh <test program> [test arguments...]
#
# Everything is private to the run: a session bus of its own
# (dbus-run-session), which starts no services (session-bus.conf),
# temporary HOME and XDG folders, and no display variables, so nothing
# opens on the desktop and nothing reaches a Ferrous that is running
# there. The program's .desktop file in the run's data
# folder lets it use KWin's fake-input protocol (tests/KWinFakeInput.h).
#
# Exits 77, which CTest counts as a skip, when kwin_wayland or
# dbus-run-session is missing, or when there is no DRM render node
# (/dev/dri/renderD*): KWin 6.8 cannot composite without one, so it never
# draws, and Qt never shows a popup window. GitHub's hosted runners have
# none, so CI skips these tests. FERROUS_TEST_REQUIRE_KWIN=1 makes a skip a
# failure. FERROUS_KWIN_RENDER_NODES, a glob, names the render nodes to look
# for instead, for tests/run_under_kwin-test.sh.

set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "usage: $(basename "$0") <test program> [test arguments...]" >&2
    exit 2
fi
program="$(realpath "$1")"
shift
bus_config="$(realpath "$(dirname -- "${BASH_SOURCE[0]}")/session-bus.conf")"

skip() {
    if [[ "${FERROUS_TEST_REQUIRE_KWIN:-0}" == 1 ]]; then
        echo "run_under_kwin: $1 (FERROUS_TEST_REQUIRE_KWIN=1)" >&2
        exit 1
    fi
    echo "run_under_kwin: $1; skipping" >&2
    exit 77
}
for tool in kwin_wayland dbus-run-session; do
    if ! command -v "${tool}" >/dev/null 2>&1; then
        skip "${tool} is missing (install kwin and dbus-daemon to run this test)"
    fi
done
if ! compgen -G "${FERROUS_KWIN_RENDER_NODES:-/dev/dri/renderD*}" >/dev/null; then
    skip "there is no DRM render node, which KWin needs to draw"
fi

run=""
runtime=""
cleanup() { rm -rf ${run:+"${run}"} ${runtime:+"${runtime}"}; }
trap cleanup EXIT
run="$(mktemp -d "${TMPDIR:-/tmp}/ferrous-kwin-test.XXXXXX")"
mkdir -p "${run}/home" "${run}/config" "${run}/data/applications" "${run}/cache" "${run}/tmp"
# KWin's Wayland socket goes in XDG_RUNTIME_DIR, and a Unix socket's path
# has room for 107 bytes. Under TMPDIR, which scripts/run-tests.sh nests in
# a folder of its own, the path can be longer, and KWin then fails to start
# (#913). So the runtime folder is a short one in /tmp, private (mktemp -d
# makes it 700), and removed with the rest.
runtime="$(mktemp -d /tmp/ferrous-kwin.XXXXXX)"

# KWin offers its fake-input protocol and its screenshots to the
# executables that a .desktop file declares them for.
cat > "${run}/data/applications/ferrous-test-input.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Ferrous test input
NoDisplay=true
Exec=${program}
X-KDE-Wayland-Interfaces=org_kde_kwin_fake_input
X-KDE-DBUS-Restricted-Interfaces=org.kde.KWin.ScreenShot2
EOF

# Windows open at the screen's top left, where the tests look for them.
cat > "${run}/config/kwinrc" <<EOF
[Windows]
Placement=ZeroCornered
EOF

# The virtual screen, at scale 1.
cat > "${run}/config/kwinoutputconfig.json" <<EOF
[
 {"name": "outputs", "data": [{"connectorName": "Virtual-0", "scale": 1,
   "mode": {"basic": {"width": 1920, "height": 1200, "refreshRate": 60000}, "flags": 1}}]},
 {"name": "setups", "data": [{"lidClosed": false, "outputs": [
   {"enabled": true, "outputIndex": 0, "position": {"x": 0, "y": 0}, "priority": 0}]}]}
]
EOF

# The session KWin starts and ends with: the program, with its arguments.
{
    echo '#!/usr/bin/env bash'
    echo 'export QT_QPA_PLATFORM=wayland WAYLAND_DISPLAY=ferrous-test'
    echo 'status=0'
    printf '%q ' "${program}" "$@"
    echo '> "${FERROUS_KWIN_RUN}/test.log" 2>&1 || status=$?'
    echo 'echo "${status}" > "${FERROUS_KWIN_RUN}/status"'
} > "${run}/launch.sh"
chmod 755 "${run}/launch.sh"

# KWin itself runs offscreen as a Qt program, and KWin and the program
# render with Mesa's software OpenGL: with a GPU's driver (radv), KWin's
# screenshots of its virtual screen, which the tests read, were black.
env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u DBUS_SESSION_BUS_ADDRESS -u SESSION_MANAGER \
    -u XDG_ACTIVATION_TOKEN -u DESKTOP_STARTUP_ID -u XDG_SESSION_TYPE -u QT_SCALE_FACTOR \
    -u QT_SCREEN_SCALE_FACTORS -u QT_QPA_PLATFORMTHEME -u XDG_CURRENT_DESKTOP \
    HOME="${run}/home" \
    XDG_CONFIG_DIRS=/etc/xdg \
    XDG_DATA_DIRS=/usr/local/share:/usr/share \
    XDG_CONFIG_HOME="${run}/config" \
    XDG_DATA_HOME="${run}/data" \
    XDG_CACHE_HOME="${run}/cache" \
    XDG_RUNTIME_DIR="${runtime}" \
    TMPDIR="${run}/tmp" \
    QT_QPA_PLATFORM=offscreen \
    LIBGL_ALWAYS_SOFTWARE=1 \
    FERROUS_KWIN_RUN="${run}" \
    timeout --kill-after=10 "${FERROUS_KWIN_TEST_TIMEOUT:-170}" \
    dbus-run-session --config-file="${bus_config}" -- \
    kwin_wayland --virtual --socket ferrous-test --width 1920 --height 1200 \
        --no-lockscreen --no-global-shortcuts --no-kactivities --inputmethod /bin/true \
        --exit-with-session "${run}/launch.sh" \
    > "${run}/kwin.log" 2>&1 || true

if [[ -f "${run}/test.log" ]]; then
    cat "${run}/test.log"
fi
if [[ ! -f "${run}/status" ]]; then
    echo "run_under_kwin: the test never finished; KWin's log:" >&2
    cat "${run}/kwin.log" >&2
    exit 1
fi
status="$(cat "${run}/status")"
if [[ "${status}" != 0 ]]; then
    echo "run_under_kwin: KWin's log:" >&2
    cat "${run}/kwin.log" >&2
fi
exit "${status}"
