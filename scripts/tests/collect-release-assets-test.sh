#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Runs scripts/collect-release-assets.sh on stand-in RPMs and Flatpak bundles
# in the layouts that actions/download-artifact produces: a lone artifact
# extracted straight into the download directory, and one directory per
# artifact. Checks the assets and SHA256SUMS it writes, and that it fails
# without moving anything unless there is exactly one RPM and one bundle.
# Usage: collect-release-assets-test.sh <absolute scratch work dir>

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COLLECT="${SCRIPT_DIR}/../collect-release-assets.sh"
WORK_DIR="${1:?usage: $(basename "$0") <work dir>}"
if [[ "${WORK_DIR}" != /* ]]; then
    echo "The work dir must be an absolute path." >&2
    exit 1
fi

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

rm -rf -- "${WORK_DIR}"
mkdir -p "${WORK_DIR}"
cd "${WORK_DIR}"

release_rpm="ferrous-1.2.3-1.x86_64.rpm"
release_bundle="ferrous-1.2.3.flatpak"

# Writes a stand-in package whose contents name it, so each checksum differs.
fake_package() {
    mkdir -p "$(dirname "$1")"
    printf 'stand-in for %s\n' "$(basename "$1")" >"$1"
}

# Runs the collect script in case directory $1 with the remaining arguments,
# keeping its output in $1/out and $1/err.
collect() {
    local case_dir="$1"
    shift
    bash "${COLLECT}" "$@" >"${case_dir}/out" 2>"${case_dir}/err"
}

# Checks that the assets in $1 are exactly the packages named after it, plus a
# SHA256SUMS that lists each of them and passes its own check.
expect_assets() {
    local assets="$1"
    shift
    local expected actual
    expected="$(printf '%s\n' "$@" SHA256SUMS | LC_ALL=C sort)"
    actual="$(cd "${assets}" && find . -mindepth 1 -printf '%P\n' | LC_ALL=C sort)"
    [[ "${actual}" == "${expected}" ]] \
        || fail "${assets} holds: ${actual//$'\n'/ }; expected: ${expected//$'\n'/ }"
    local name
    for name in "$@"; do
        grep -qE "^[0-9a-f]{64}  ${name//./\\.}\$" "${assets}/SHA256SUMS" \
            || fail "${assets}/SHA256SUMS does not list ${name}: $(cat "${assets}/SHA256SUMS")"
    done
    [[ "$(wc -l <"${assets}/SHA256SUMS")" -eq $# ]] \
        || fail "${assets}/SHA256SUMS lists more than the packages: $(cat "${assets}/SHA256SUMS")"
    (cd "${assets}" && sha256sum --check --strict --quiet SHA256SUMS) \
        || fail "${assets}/SHA256SUMS does not match the packages"
}

# The release's one artifact, which download-artifact extracts straight into
# packages/.
case_dir="${WORK_DIR}/lone-artifact"
fake_package "${case_dir}/packages/x86_64/${release_rpm}"
fake_package "${case_dir}/packages/${release_bundle}"
collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets" \
    || fail "a lone artifact was not collected: $(cat "${case_dir}/err")"
expect_assets "${case_dir}/assets" "${release_rpm}" "${release_bundle}"
grep -qF "${release_rpm}" "${case_dir}/out" || fail "the checksums were not printed"
grep -qF "${release_bundle}" "${case_dir}/out" || fail "the checksums were not printed"
[[ -z "$(find "${case_dir}/packages" -type f)" ]] || fail "a package was left in packages/"

# Each artifact in a directory of its own, as the release workflow downloads
# them.
case_dir="${WORK_DIR}/per-artifact"
fake_package "${case_dir}/packages/rpm-package/x86_64/${release_rpm}"
fake_package "${case_dir}/packages/flatpak-bundle/${release_bundle}"
collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets" \
    || fail "per-artifact directories were not collected: $(cat "${case_dir}/err")"
expect_assets "${case_dir}/assets" "${release_rpm}" "${release_bundle}"

# Both files at the top of the download directory.
case_dir="${WORK_DIR}/flat"
fake_package "${case_dir}/packages/${release_rpm}"
fake_package "${case_dir}/packages/${release_bundle}"
collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets" \
    || fail "packages at the top of the download directory were not collected: $(cat "${case_dir}/err")"
expect_assets "${case_dir}/assets" "${release_rpm}" "${release_bundle}"

# Checks that a failed collection in case dir $1 left its $3 downloaded
# files alone, made no assets, and named the reason $2.
expect_failure() {
    local case_dir="$1" reason="$2" files="$3"
    [[ ! -e "${case_dir}/assets" ]] || fail "${case_dir}: assets were made"
    [[ "$(find "${case_dir}/packages" -type f 2>/dev/null | wc -l)" -eq "${files}" ]] \
        || fail "${case_dir}: a failed collection moved packages"
    grep -qF "${reason}" "${case_dir}/err" \
        || fail "${case_dir}: the error does not say \"${reason}\": $(cat "${case_dir}/err")"
}

# Two builds of the release, one per Fedora, as releases up to 0.4.0 had.
case_dir="${WORK_DIR}/one-per-fedora"
fake_package "${case_dir}/packages/rpm-package-fc44/x86_64/ferrous-1.2.3-1.fc44.x86_64.rpm"
fake_package "${case_dir}/packages/rpm-package-fc45/x86_64/ferrous-1.2.3-1.fc45.x86_64.rpm"
fake_package "${case_dir}/packages/flatpak-bundle/${release_bundle}"
if collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets"; then
    fail "two RPMs were collected"
fi
expect_failure "${case_dir}" "A release has one RPM, but ${case_dir}/packages holds 2" 3
grep -qF "ferrous-1.2.3-1.fc45.x86_64.rpm" "${case_dir}/err" \
    || fail "the error does not list the packages: $(cat "${case_dir}/err")"

# Two artifacts with a package of the same name.
case_dir="${WORK_DIR}/duplicate"
fake_package "${case_dir}/packages/rpm-package/x86_64/${release_rpm}"
fake_package "${case_dir}/packages/rpm-package-again/x86_64/${release_rpm}"
fake_package "${case_dir}/packages/flatpak-bundle/${release_bundle}"
if collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets"; then
    fail "two RPMs with the same name were collected"
fi
expect_failure "${case_dir}" "A release has one RPM, but ${case_dir}/packages holds 2" 3

# Two Flatpak bundles, such as an old one beside the release's.
case_dir="${WORK_DIR}/two-bundles"
fake_package "${case_dir}/packages/rpm-package/x86_64/${release_rpm}"
fake_package "${case_dir}/packages/flatpak-bundle/${release_bundle}"
fake_package "${case_dir}/packages/flatpak-bundle/ferrous.flatpak"
if collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets"; then
    fail "two Flatpak bundles were collected"
fi
expect_failure "${case_dir}" "A release has one Flatpak bundle, but ${case_dir}/packages holds 2" 3
grep -qF "ferrous.flatpak" "${case_dir}/err" \
    || fail "the error does not list the bundles: $(cat "${case_dir}/err")"

# A release without its Flatpak bundle, as if that artifact was not
# downloaded: the RPM stays where it is.
case_dir="${WORK_DIR}/no-bundle"
fake_package "${case_dir}/packages/rpm-package/x86_64/${release_rpm}"
if collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets"; then
    fail "a release without a Flatpak bundle was collected"
fi
expect_failure "${case_dir}" "No Flatpak bundle to release" 1

# A release with its bundle but no RPM.
case_dir="${WORK_DIR}/no-rpm"
fake_package "${case_dir}/packages/flatpak-bundle/${release_bundle}"
if collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets"; then
    fail "a release without an RPM was collected"
fi
expect_failure "${case_dir}" "No RPM to release" 1

# No packages at all, in empty artifact directories.
case_dir="${WORK_DIR}/none"
mkdir -p "${case_dir}/packages/rpm-package"
touch "${case_dir}/packages/rpm-package/notes.txt"
if collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets"; then
    fail "a release without packages was collected"
fi
expect_failure "${case_dir}" "No RPM to release" 1

case_dir="${WORK_DIR}/missing-download-dir"
mkdir -p "${case_dir}"
if collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets"; then
    fail "a missing download directory was collected"
fi
expect_failure "${case_dir}" "is not a directory" 0

# The removed --require-dist option is refused rather than taken for a
# directory.
case_dir="${WORK_DIR}/require-dist"
fake_package "${case_dir}/packages/x86_64/${release_rpm}"
fake_package "${case_dir}/packages/${release_bundle}"
if collect "${case_dir}" --require-dist fc44 "${case_dir}/packages" "${case_dir}/assets"; then
    fail "--require-dist was accepted"
fi
expect_failure "${case_dir}" "Unknown option: --require-dist" 2

# An existing assets directory is not reused.
case_dir="${WORK_DIR}/assets-exist"
fake_package "${case_dir}/packages/x86_64/${release_rpm}"
fake_package "${case_dir}/packages/${release_bundle}"
mkdir -p "${case_dir}/assets"
if collect "${case_dir}" "${case_dir}/packages" "${case_dir}/assets"; then
    fail "an existing assets directory was reused"
fi
grep -qF "already exists" "${case_dir}/err" || fail "the error does not name the existing directory"
[[ -f "${case_dir}/packages/x86_64/${release_rpm}" ]] || fail "a failed collection moved packages"
[[ -f "${case_dir}/packages/${release_bundle}" ]] || fail "a failed collection moved packages"

echo "collect-release-assets tests passed"
