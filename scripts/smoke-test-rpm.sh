#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
RPM_ROOT="${REPO_ROOT}/dist/rpm/RPMS"
FEDORA_RELEASE=""

usage() {
    cat <<USAGE
Usage: $(basename "$0") [--fedora VERSION] [rpm-path]

Install a built Ferrous RPM in a fresh Fedora container with podman, then check
the installed files, validate the desktop entry and AppStream metadata, check
that the executable's libraries resolve, and start Ferrous offscreen, with
scripts/check-rpm-install.sh. If no path is provided, the newest local RPM
under dist/rpm/RPMS is tested.

Options:
  --fedora VERSION     Fedora image to use (default: the RPM's fcNN dist tag;
                       required for a release package, which has none)
  -h, --help           Show this help
USAGE
}

rpm_path=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --fedora)
            shift
            FEDORA_RELEASE="${1:-}"
            if [[ -z "${FEDORA_RELEASE}" ]]; then
                echo "--fedora requires a value." >&2
                exit 1
            fi
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 1
            ;;
        *)
            rpm_path="$1"
            ;;
    esac
    shift
done

if ! command -v podman >/dev/null 2>&1; then
    echo "podman is required for the RPM smoke test." >&2
    exit 1
fi

if [[ -z "${rpm_path}" && -d "${RPM_ROOT}" ]]; then
    rpm_path="$(find "${RPM_ROOT}" -type f -name 'ferrous-[0-9]*.rpm' -printf '%T@ %p\n' \
        | sort -n | tail -1 | cut -d' ' -f2-)"
fi
if [[ -z "${rpm_path}" || ! -f "${rpm_path}" ]]; then
    echo "No Ferrous RPM found; build one with scripts/build-rpm.sh." >&2
    exit 1
fi
rpm_path="$(realpath "${rpm_path}")"
rpm_name="$(basename "${rpm_path}")"

if [[ -z "${FEDORA_RELEASE}" ]]; then
    if [[ "${rpm_name}" =~ \.fc([0-9]+)\. ]]; then
        FEDORA_RELEASE="${BASH_REMATCH[1]}"
    else
        echo "Cannot tell the Fedora release from ${rpm_name}; pass --fedora." >&2
        exit 1
    fi
fi

echo "Testing ${rpm_name} in fedora:${FEDORA_RELEASE}"

podman run --rm \
    -v "${rpm_path}:/rpm/${rpm_name}:ro,Z" \
    -v "${SCRIPT_DIR}/check-rpm-install.sh:/usr/local/bin/check-rpm-install:ro,z" \
    "fedora:${FEDORA_RELEASE}" \
    check-rpm-install "/rpm/${rpm_name}"
