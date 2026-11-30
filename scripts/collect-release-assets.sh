#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Collects the RPM and the Flatpak bundle that the release workflow
# downloaded into a directory of release assets and writes SHA256SUMS for
# them, so that `sha256sum -c SHA256SUMS` works in a directory of downloaded
# assets. A release has one RPM, built on the oldest supported Fedora, for
# every supported Fedora, and one Flatpak bundle for other distributions.
#
# The files are found at any depth: actions/download-artifact extracts a lone
# artifact straight into the download directory, and puts each artifact in a
# directory of its own when it downloads more than one.

set -euo pipefail

usage() {
    cat <<USAGE
Usage: $(basename "$0") DOWNLOAD_DIR ASSETS_DIR

Moves the one *.rpm and the one *.flatpak under DOWNLOAD_DIR into
ASSETS_DIR, which must not exist yet, and writes ASSETS_DIR/SHA256SUMS. Fails,
and moves nothing, unless DOWNLOAD_DIR holds exactly one of each.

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

# Prints the one file under the download directory whose name ends in $1,
# which $2 describes. Fails unless there is exactly one: two would be two
# builds of the release, and a user could not tell which one to install.
find_one() {
    local suffix="$1" kind="$2"
    local -a found
    mapfile -d '' -t found < <(find "${download_dir}" -type f -name "*${suffix}" -print0 | LC_ALL=C sort -z)
    if [[ ${#found[@]} -eq 0 ]]; then
        echo "No ${kind} to release in ${download_dir}." >&2
        return 1
    fi
    if [[ ${#found[@]} -ne 1 ]]; then
        echo "A release has one ${kind}, but ${download_dir} holds ${#found[@]}:" >&2
        printf '  %s\n' "${found[@]}" >&2
        return 1
    fi
    printf '%s' "${found[0]}"
}

# Both are found before either moves.
rpm="$(find_one .rpm RPM)"
bundle="$(find_one .flatpak 'Flatpak bundle')"
rpm_name="$(basename "${rpm}")"
bundle_name="$(basename "${bundle}")"

mkdir -p "${assets_dir}"
mv -- "${rpm}" "${assets_dir}/${rpm_name}"
mv -- "${bundle}" "${assets_dir}/${bundle_name}"

cd "${assets_dir}"
sha256sum -- "${rpm_name}" "${bundle_name}" >SHA256SUMS
sha256sum --check --strict --quiet SHA256SUMS
cat SHA256SUMS
