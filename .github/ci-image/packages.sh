#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The Fedora packages that CI's jobs need: the RPM spec's BuildRequires, so
# that CI builds and tests with what the release build has, and the tools
# that only CI uses, listed below. The CI image (Containerfile) is these
# packages on Fedora; a job installs them itself when its image is not
# current: when it fell back to plain Fedora because the image could not be
# pulled, or when its checkout changed this file, the Containerfile or the
# spec's BuildRequires after the image was built.
#
#   packages.sh install    install the packages and record the digest of
#                          their lists in the image
#   packages.sh current    succeed when the image has this checkout's lists
#   packages.sh ensure     install the packages unless the image is current
#   packages.sh rpmfusion  replace Fedora's ffmpeg-free with RPM Fusion's
#                          full FFmpeg, at a job's start
#
# The image has only Fedora's own packages: it is public, and RPM Fusion's
# FFmpeg is patent-encumbered, so the jobs that test with it add it with
# `rpmfusion` instead.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "${here}/../.." && pwd)"
spec="${root}/packaging/rpm/ferrous.spec"
stamp=/usr/share/ferrous-ci/packages.sha256

# Give up on a stalled mirror instead of waiting on it.
dnf_opts=(--setopt=retries=3 --setopt=timeout=30 --setopt=minrate=10240)

# What CI needs besides the spec's BuildRequires: the Rust jobs' C compiler
# and test user tools (util-linux has setpriv, shadow-utils useradd), the UI
# jobs' ccache and sccache, and Xvfb with Mesa's software OpenGL for the native rendering
# tests. distribution-gpg-keys has RPM Fusion's signing keys, which
# `rpmfusion` checks the RPM Fusion release package against. The packages the
# spec's BuildRequires name by pkgconfig are named here too, as CI installed
# them before the image.
ci_packages=(
    git
    curl
    tar
    zstd
    util-linux
    util-linux-core
    shadow-utils
    distribution-gpg-keys
    gcc
    gcc-c++
    ccache
    sccache
    cmake
    ninja-build
    rust
    cargo
    pkgconf-pkg-config
    dbus-devel
    dbus-daemon
    glib2-devel
    gstreamer1-devel
    gstreamer1-plugins-base-devel
    gstreamer1-plugins-good
    gstreamer1-plugins-bad-free
    gstreamer1-plugins-ugly-free
    gstreamer1-plugin-libav
    qt6-qtbase-devel
    qt6-qtdeclarative-devel
    qt6-qtquickcontrols2-devel
    kf6-kirigami-devel
    kf6-ki18n-devel
    kf6-qqc2-desktop-style
    kf6-kdeclarative
    breeze-icon-theme
    google-noto-sans-vf-fonts
    gettext
    glibc-langpack-en
    xorg-x11-server-Xvfb
    mesa-dri-drivers
)

# The digest of what decides the image's packages: the Containerfile, this
# script and the spec's BuildRequires, but not the rest of the spec, such as
# its version, which changes with each release.
digest() {
    {
        cat "${here}/Containerfile" "${here}/packages.sh"
        grep -E '^BuildRequires:' "${spec}"
    } | sha256sum | cut -d' ' -f1
}

# Runs a command up to three times: a mirror that times out or refuses the
# connection usually answers a moment later.
retry() {
    local attempt
    for attempt in 1 2 3; do
        if "$@"; then
            return 0
        fi
        if [[ "${attempt}" -lt 3 ]]; then
            echo "Failed (attempt ${attempt} of 3); trying again: $*" >&2
            sleep $((attempt * 15))
        fi
    done
    echo "Failed three times: $*" >&2
    return 1
}

install_packages() {
    # --allowerasing: Fedora's container image has curl-minimal, which curl
    # replaces.
    retry dnf -y "${dnf_opts[@]}" install --allowerasing "${ci_packages[@]}"
    # Fails for a BuildRequires that Fedora does not have, as rpmbuild would.
    retry dnf -y "${dnf_opts[@]}" builddep "${spec}"
    mkdir -p "$(dirname "${stamp}")"
    digest >"${stamp}"
}

is_current() {
    [[ -r "${stamp}" ]] && [[ "$(cat "${stamp}")" == "$(digest)" ]]
}

install_rpmfusion() {
    # RPM Fusion's full FFmpeg, as on the release platform, so that the libav
    # plugin has the AC-3, DTS, AAC and MP3 codecs the fixture tests use.
    # The release RPM comes from a mirror, so check its signature against
    # RPM Fusion's key from Fedora's signed distribution-gpg-keys.
    local fedora release_rpm
    fedora="$(rpm -E %fedora)"
    rpm --import "/usr/share/distribution-gpg-keys/rpmfusion/RPM-GPG-KEY-rpmfusion-free-fedora-${fedora}"
    release_rpm="${RUNNER_TEMP:-/tmp}/rpmfusion-free-release-${fedora}.noarch.rpm"
    # Retry refused connections and other errors too: the mirror redirector
    # sometimes refuses them.
    curl --fail --silent --show-error --location --retry 3 --retry-all-errors --max-time 120 \
        --output "${release_rpm}" \
        "https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-${fedora}.noarch.rpm"
    rpm --checksig "${release_rpm}"
    retry dnf -y "${dnf_opts[@]}" --setopt=localpkg_gpgcheck=1 install "${release_rpm}"
    # In place of ffmpeg-free's libraries, which Fedora's libav plugin links.
    retry dnf -y "${dnf_opts[@]}" install --allowerasing ffmpeg-libs
    rpm -q ffmpeg-libs gstreamer1-plugin-libav
}

case "${1:-}" in
    install)
        install_packages
        ;;
    current)
        is_current
        ;;
    ensure)
        if is_current; then
            echo "The CI image has this checkout's packages."
        else
            if [[ -r "${stamp}" ]]; then
                echo "The CI image predates this checkout's package lists; installing the packages."
            else
                echo "Not the CI image; installing the packages."
            fi
            install_packages
        fi
        ;;
    rpmfusion)
        install_rpmfusion
        ;;
    *)
        echo "Usage: $(basename "$0") install|current|ensure|rpmfusion" >&2
        exit 2
        ;;
esac
