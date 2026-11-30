#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Installs a Ferrous RPM on the Fedora system this runs on, checks the
# installed files, the desktop entry, the AppStream metadata and the
# executable's libraries, and starts Ferrous offscreen. It installs packages
# as root, so it runs only in a disposable container: scripts/smoke-test-rpm.sh
# runs it in a fresh one with podman, and the release workflow in a job's
# Fedora container.

set -euo pipefail

usage() {
    cat <<USAGE
Usage: $(basename "$0") RPM_PATH

Installs RPM_PATH with dnf in this Fedora container, as root, then checks the
installed package and that Ferrous starts and keeps running offscreen.

Environment:
  DNF_OPTS             Extra options for dnf, split on whitespace
USAGE
}

if [[ $# -eq 1 && ( "$1" == -h || "$1" == --help ) ]]; then
    usage
    exit 0
fi
if [[ $# -ne 1 ]]; then
    usage >&2
    exit 2
fi
rpm_path="$1"

# Podman marks its containers with /run/.containerenv and Docker, which runs
# GitHub's container jobs, with /.dockerenv.
if [[ ! -e /run/.containerenv && ! -e /.dockerenv ]]; then
    echo "$(basename "$0") installs packages as root and runs only in a container;" \
        "use scripts/smoke-test-rpm.sh on a desktop." >&2
    exit 1
fi
if [[ ! -f "${rpm_path}" ]]; then
    echo "${rpm_path} is not a file." >&2
    exit 1
fi

# DNF_OPTS holds several options, so it is split on purpose.
read -r -a dnf_opts <<<"${DNF_OPTS:-}"
# Container images skip documentation unless tsflags is cleared.
dnf -y -q "${dnf_opts[@]}" --setopt=tsflags= install \
    "$(realpath "${rpm_path}")" appstream desktop-file-utils dbus-daemon

for path in /usr/bin/ferrous \
    /usr/share/applications/ferrous.desktop \
    /usr/share/icons/hicolor/16x16/apps/ferrous.svg \
    /usr/share/icons/hicolor/16x16@2/apps/ferrous.svg \
    /usr/share/icons/hicolor/22x22/apps/ferrous.svg \
    /usr/share/icons/hicolor/22x22@2/apps/ferrous.svg \
    /usr/share/icons/hicolor/24x24/apps/ferrous.svg \
    /usr/share/icons/hicolor/32x32/apps/ferrous.svg \
    /usr/share/icons/hicolor/32x32@2/apps/ferrous.svg \
    /usr/share/icons/hicolor/36x36/apps/ferrous.svg \
    /usr/share/icons/hicolor/36x36@2/apps/ferrous.svg \
    /usr/share/icons/hicolor/48x48/apps/ferrous.svg \
    /usr/share/icons/hicolor/48x48@2/apps/ferrous.svg \
    /usr/share/icons/hicolor/64x64/apps/ferrous.svg \
    /usr/share/icons/hicolor/64x64@2/apps/ferrous.svg \
    /usr/share/icons/hicolor/128x128/apps/ferrous.svg \
    /usr/share/icons/hicolor/256x256/apps/ferrous.svg \
    /usr/share/icons/hicolor/scalable/apps/ferrous.svg \
    /usr/share/metainfo/io.github.tiaxi.ferrous.metainfo.xml \
    /usr/share/licenses/ferrous/LICENSE \
    /usr/share/doc/ferrous/README.md; do
    if [[ ! -f "${path}" ]]; then
        echo "Missing installed file: ${path}" >&2
        exit 1
    fi
done
desktop-file-validate /usr/share/applications/ferrous.desktop
appstreamcli validate --no-net /usr/share/metainfo/io.github.tiaxi.ferrous.metainfo.xml
if ldd /usr/bin/ferrous | grep "not found"; then
    echo "ferrous links against missing libraries." >&2
    exit 1
fi

# The container starts without a desktop, so this also catches runtime QML
# modules that only a Plasma session would provide.
export XDG_RUNTIME_DIR=/tmp/xdg-runtime
mkdir -m 700 -p "${XDG_RUNTIME_DIR}"
status=0
QT_QPA_PLATFORM=offscreen FERROUS_GST_OUTPUT_SINK=fakesink \
    dbus-run-session -- timeout 15 ferrous >/tmp/ferrous.log 2>&1 || status=$?
# timeout exits with 124 when Ferrous is still running.
if [[ ${status} -ne 124 ]]; then
    echo "Ferrous exited during startup with status ${status}:" >&2
    cat /tmp/ferrous.log "${HOME}/.local/share/ferrous/diagnostics.log" >&2 || true
    exit 1
fi
echo "Ferrous started and kept running on $(. /etc/os-release && echo "${PRETTY_NAME}")."
