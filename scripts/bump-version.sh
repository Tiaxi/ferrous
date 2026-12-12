#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Bump the app version in all locations that reference it.
# Usage: ./scripts/bump-version.sh 0.2.0

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

if [[ $# -ne 1 ]]; then
    echo "Usage: $(basename "$0") <new-version>" >&2
    echo "Example: $(basename "$0") 0.2.0" >&2
    exit 1
fi

NEW_VERSION="$1"

if ! [[ "${NEW_VERSION}" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "Error: version must be in semver format (e.g. 0.2.0)" >&2
    exit 1
fi

# Cargo.toml — single source of truth. Only the [package] table's version:
# other tables, such as a dependency's, have their own.
CARGO_TOML="${REPO_ROOT}/Cargo.toml"
cargo_toml_tmp="$(mktemp "${CARGO_TOML}.XXXXXX")"
trap 'rm -f -- "${cargo_toml_tmp}"' EXIT
if ! "${SCRIPT_DIR}/cargo-package-version.sh" --set "${NEW_VERSION}" "${CARGO_TOML}" \
    >"${cargo_toml_tmp}"; then
    echo "Error: could not set the [package] version in ${CARGO_TOML}" >&2
    exit 1
fi
chmod --reference="${CARGO_TOML}" "${cargo_toml_tmp}"
mv -f -- "${cargo_toml_tmp}" "${CARGO_TOML}"

# Regenerate Cargo.lock to match
(cd "${REPO_ROOT}" && cargo update -p ferrous --quiet)

# RPM spec fallback
sed -i "s/%{!?ferrous_version:%global ferrous_version .*}/%{!?ferrous_version:%global ferrous_version ${NEW_VERSION}}/" \
    "${REPO_ROOT}/packaging/rpm/ferrous.spec"

# AppStream release history, newest first
METAINFO="${REPO_ROOT}/ui/io.github.tiaxi.ferrous.metainfo.xml"
if ! grep -qF "<release version=\"${NEW_VERSION}\"" "${METAINFO}"; then
    sed -i "s|^\( *\)<releases>\$|&\n\1  <release version=\"${NEW_VERSION}\" date=\"$(date -u +%F)\"/>|" \
        "${METAINFO}"
fi

echo "Bumped version to ${NEW_VERSION} in:"
echo "  Cargo.toml"
echo "  Cargo.lock"
echo "  packaging/rpm/ferrous.spec"
echo "  ui/io.github.tiaxi.ferrous.metainfo.xml"
echo ""
echo "Next steps:"
echo "  Describe what changed for listeners in the ${NEW_VERSION} entry in ui/io.github.tiaxi.ferrous.metainfo.xml."
echo "  ./scripts/check-release-version.sh v${NEW_VERSION}"
echo "  git add -p && git commit -m 'chore: bump version to ${NEW_VERSION}'"
echo "  git tag v${NEW_VERSION}"
