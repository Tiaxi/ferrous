#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Starts the installed Ferrous Flatpak headless and checks that it works in
# its sandbox: it owns its MPRIS and single-instance names, plays a generated
# FLAC file from a folder granted to it with the file's tags in MPRIS, hands
# a second launch's file to the first, quits over MPRIS, and keeps its
# settings in the sandbox's own folders.
#
# It runs on a private D-Bus session bus that starts no services, with a
# temporary home and runtime folder, offscreen, and plays to GStreamer's
# fakeaudiosink: nothing opens on the screen, nothing plays aloud, and
# nothing reaches a Ferrous or a desktop you are running. A per-user
# installation is found through FLATPAK_USER_DIR, which defaults to the
# caller's own; the system installation is used as usual.
#
# Needs flatpak, dbus-daemon and gdbus.

set -euo pipefail

APP_ID=io.github.tiaxi.ferrous
MPRIS_NAME=org.mpris.MediaPlayer2.ferrous
INSTANCE_NAME=org.ferrous.Application
TITLE=FerrousSmokeTone
HANDOFF_TITLE=FerrousSmokeHandoff

fail() {
    echo "smoke-test: $*" >&2
    exit 1
}

for cmd in flatpak dbus-daemon gdbus; do
    command -v "${cmd}" >/dev/null 2>&1 || fail "${cmd} not found"
done

work="$(mktemp -d)"
bus_pid=""
app_pid=""
# The running app's Flatpak instance, which `flatpak kill` stops whole.
instance_file="${work}/instance-id"
cleanup() {
    if [[ -s "${instance_file}" ]]; then
        flatpak kill "$(cat "${instance_file}")" 2>/dev/null || true
    fi
    if [[ -n "${app_pid}" ]] && kill -0 "${app_pid}" 2>/dev/null; then
        kill "${app_pid}" 2>/dev/null || true
        wait "${app_pid}" 2>/dev/null || true
    fi
    if [[ -n "${bus_pid}" ]]; then
        kill "${bus_pid}" 2>/dev/null || true
    fi
    rm -rf "${work}"
}
trap cleanup EXIT

export FLATPAK_USER_DIR="${FLATPAK_USER_DIR:-${XDG_DATA_HOME:-${HOME}/.local/share}/flatpak}"
flatpak info "${APP_ID}" >/dev/null 2>&1 || fail "${APP_ID} is not installed"

home="${work}/home"
runtime="${work}/run"
music="${work}/music"
mkdir -p "${home}" "${runtime}" "${music}"
chmod 0700 "${runtime}"
export HOME="${home}" XDG_RUNTIME_DIR="${runtime}"
unset XDG_CONFIG_HOME XDG_DATA_HOME XDG_CACHE_HOME XDG_CURRENT_DESKTOP QT_QPA_PLATFORMTHEME \
    WAYLAND_DISPLAY DISPLAY PULSE_SERVER DBUS_SESSION_BUS_ADDRESS

# A session bus of its own, which activates no services: no portal or
# keyring of the desktop starts on it.
cat >"${work}/bus.conf" <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:path=${runtime}/bus</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
bus_pid="$(dbus-daemon --config-file="${work}/bus.conf" --fork --print-pid)"
export DBUS_SESSION_BUS_ADDRESS="unix:path=${runtime}/bus"

run_app() {
    flatpak run --filesystem="${music}" \
        --env=QT_QPA_PLATFORM=offscreen \
        --env=FERROUS_GST_OUTPUT_SINK=fakeaudiosink \
        "$@"
}

bus_call() {
    gdbus call --session "$@"
}

has_owner() {
    bus_call --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus \
        --method org.freedesktop.DBus.NameHasOwner "$1" | grep -q true
}

player_property() {
    bus_call --dest "${MPRIS_NAME}" --object-path /org/mpris/MediaPlayer2 \
        --method org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player "$1"
}

# wait_for <seconds> <description> <command...>
wait_for() {
    local seconds="$1" what="$2"
    shift 2
    local deadline=$((SECONDS + seconds))
    until "$@"; do
        if ((SECONDS >= deadline)); then
            fail "timed out waiting for ${what}"
        fi
        if [[ -n "${app_pid}" ]] && ! kill -0 "${app_pid}" 2>/dev/null; then
            fail "Ferrous exited while waiting for ${what}"
        fi
        sleep 0.5
    done
}

# make_fixture <file> <title>: ten seconds of a tagged tone, made in the
# sandbox with the runtime's GStreamer, which also shows that the granted
# folder is writable there.
make_fixture() {
    run_app --command=gst-launch-1.0 "${APP_ID}" -q \
        audiotestsrc num-buffers=430 ! audioconvert ! taginject "tags=title=$2,artist=Ferrous" \
        ! flacenc ! filesink "location=$1" >/dev/null
    [[ -s "$1" ]] || fail "the fixture $1 was not written"
}
fixture="${music}/tone.flac"
handoff_fixture="${music}/handoff.flac"
make_fixture "${fixture}" "${TITLE}"
make_fixture "${handoff_fixture}" "${HANDOFF_TITLE}"

flatpak run --instance-id-fd=3 --filesystem="${music}" \
    --env=QT_QPA_PLATFORM=offscreen \
    --env=FERROUS_GST_OUTPUT_SINK=fakeaudiosink \
    "${APP_ID}" >"${work}/app.log" 2>&1 3>"${instance_file}" &
app_pid=$!
echo "smoke-test: started Ferrous"

wait_for 90 "the MPRIS name" has_owner "${MPRIS_NAME}"
has_owner "${INSTANCE_NAME}" || fail "${INSTANCE_NAME} has no owner"
desktop_entry="$(bus_call --dest "${MPRIS_NAME}" --object-path /org/mpris/MediaPlayer2 \
    --method org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2 DesktopEntry)"
[[ "${desktop_entry}" == *"'${APP_ID}'"* ]] || fail "MPRIS DesktopEntry is ${desktop_entry}"
echo "smoke-test: owns ${MPRIS_NAME} and ${INSTANCE_NAME}; DesktopEntry ${APP_ID}"

bus_call --dest "${MPRIS_NAME}" --object-path /org/mpris/MediaPlayer2 \
    --method org.mpris.MediaPlayer2.Player.OpenUri "file://${fixture}" >/dev/null
is_playing() { player_property PlaybackStatus | grep -q "'Playing'"; }
wait_for 30 "playback" is_playing
has_title() { player_property Metadata | grep -q "'$1'"; }
wait_for 10 "the track's title in MPRIS" has_title "${TITLE}"
# "(<<int64 1234>>,)": the last number.
position() { player_property Position | grep -oE '[0-9]+' | tail -n 1; }
first="$(position)"
sleep 1.5
second="$(position)"
((second > first)) || fail "the position did not advance (${first} then ${second})"
echo "smoke-test: plays the fixture, title ${TITLE} from its tags, position ${first} then ${second} us"

# A second launch hands its file to the running one, which takes it as the
# current track, and exits.
if ! timeout 60 flatpak run --filesystem="${music}" --env=QT_QPA_PLATFORM=offscreen "${APP_ID}" "${handoff_fixture}" \
    >"${work}/second.log" 2>&1; then
    cat "${work}/second.log" >&2
    fail "the second launch did not hand over and exit"
fi
wait_for 30 "the handed-over track's title in MPRIS" has_title "${HANDOFF_TITLE}"
echo "smoke-test: a second launch handed its file to the first"

bus_call --dest "${MPRIS_NAME}" --object-path /org/mpris/MediaPlayer2 \
    --method org.mpris.MediaPlayer2.Quit >/dev/null
status=0
timeout 60 tail --pid="${app_pid}" -f /dev/null || fail "Ferrous did not quit"
wait "${app_pid}" || status=$?
app_pid=""
: >"${instance_file}"
if ((status != 0)); then
    cat "${work}/app.log" >&2
    fail "Ferrous exited with ${status}"
fi
settings="${home}/.var/app/${APP_ID}/config/ferrous/session.json"
[[ -s "${settings}" ]] || fail "no session saved at ${settings}"
echo "smoke-test: quit, with its session in ~/.var/app/${APP_ID}"
echo "smoke-test: passed"
