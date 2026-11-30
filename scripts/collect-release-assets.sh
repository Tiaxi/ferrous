#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Collects the RPM that the release workflow downloaded into a directory of
# release assets and writes SHA256SUMS for it, so that `sha256sum -c
# SHA256SUMS` works in a directory of downloaded assets. A release has one
# RPM, built on the oldest supported Fedora, for every supported Fedora.
#
# The RPM is found at any depth: actions/download-artifact extracts a lone
# artifact straight into the download directory, and puts each artifact in a
# directory of its own when it downloads more than one.

set -euo pipefail

usage() {
    cat <<USAGE
Usage: $(basename "$0") DOWNLOAD_DIR ASSETS_DIR

Moves the one *.rpm under DOWNLOAD_DIR into ASSETS_DIR, which must not exist
yet, and writes ASSETS_DIR/SHA256SUMS. Fails, and moves nothing, unless
DOWNLOAD_DIR holds exactly one RPM.

Options:
  -h, --help           Show this help
USAGE
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help)
            usage
            exit 0
            ;;
        --)
            shift
            break
            ;;
        -*)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
        *)
            break
            ;;
    esac
    shift
done

if [[ $# -ne 2 ]]; then
    usage >&2
    exit 2
fi
download_dir="$1"
assets_dir="$2"

if [[ ! -d "${download_dir}" ]]; then
    echo "${download_dir} is not a directory." >&2
    exit 1
fi
if [[ -e "${assets_dir}" ]]; then
    echo "${assets_dir} already exists." >&2
    exit 1
fi

mapfile -d '' -t rpms < <(find "${download_dir}" -type f -name '*.rpm' -print0 | LC_ALL=C sort -z)
if [[ ${#rpms[@]} -eq 0 ]]; then
    echo "No packages to release in ${download_dir}." >&2
    exit 1
fi
# Two packages would be two builds of the release, and a user could not tell
# which one to install.
if [[ ${#rpms[@]} -ne 1 ]]; then
    echo "A release has one package, but ${download_dir} holds ${#rpms[@]}:" >&2
    printf '  %s\n' "${rpms[@]}" >&2
    exit 1
fi
rpm="${rpms[0]}"
name="$(basename "${rpm}")"

mkdir -p "${assets_dir}"
mv -- "${rpm}" "${assets_dir}/${name}"

cd "${assets_dir}"
sha256sum -- "${name}" >SHA256SUMS
sha256sum --check --strict --quiet SHA256SUMS
cat SHA256SUMS
