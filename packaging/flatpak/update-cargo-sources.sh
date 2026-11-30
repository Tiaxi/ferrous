#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Regenerates cargo-sources.json, the crates of Cargo.lock that the Flatpak
# build vendors offline, with flatpak-builder-tools' flatpak-cargo-generator.
# Run it after every change to Cargo.lock. The generator is a pinned commit,
# checked against its SHA-256; it runs under uv, which installs its Python
# modules, or else under python3 with aiohttp, tomlkit and PyYAML installed.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"

GENERATOR_COMMIT=9d86d336a39b9af38b86f114b6ce5820fe260f91
GENERATOR_SHA256=0a2db6be87d75910facef28ab46d4d6460802e8419ab850d0caa6a364d26b380
GENERATOR_URL="https://raw.githubusercontent.com/flatpak/flatpak-builder-tools/${GENERATOR_COMMIT}/cargo/flatpak-cargo-generator.py"

work_dir="$(mktemp -d)"
# Written beside the file it replaces, then renamed over it.
output="$(mktemp "${SCRIPT_DIR}/.cargo-sources.XXXXXX")"
trap 'rm -rf "${work_dir}" "${output}"' EXIT

generator="${work_dir}/flatpak-cargo-generator.py"
curl --fail --silent --show-error --location --retry 3 --output "${generator}" "${GENERATOR_URL}"
echo "${GENERATOR_SHA256}  ${generator}" | sha256sum --check --quiet

if command -v uv >/dev/null 2>&1; then
    uv run --quiet --script "${generator}" "${REPO_ROOT}/Cargo.lock" -o "${output}"
else
    python3 -I "${generator}" "${REPO_ROOT}/Cargo.lock" -o "${output}"
fi
chmod 0644 "${output}"
mv -- "${output}" "${SCRIPT_DIR}/cargo-sources.json"
echo "Wrote ${SCRIPT_DIR}/cargo-sources.json"
