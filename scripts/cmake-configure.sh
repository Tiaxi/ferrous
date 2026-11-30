#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Runs `cmake` with the given arguments, as a configure step, and fails when
# it fails or when it prints a CMake warning: a configure that warns is a
# build that warns (AGENTS.md). Its output passes through as it comes.
# Usage: cmake-configure.sh <cmake arguments...>

set -euo pipefail

log="$(mktemp)"
trap 'rm -f -- "${log}"' EXIT

set +e
cmake "$@" 2>&1 | tee "${log}"
statuses=("${PIPESTATUS[@]}")
set -e
if [[ ${statuses[0]} -ne 0 ]]; then
    exit "${statuses[0]}"
fi
if [[ ${statuses[1]} -ne 0 ]]; then
    echo "Could not keep cmake's output to look for warnings." >&2
    exit 1
fi

# "CMake Warning", "CMake Warning (dev)" and "CMake Deprecation Warning".
warnings="$(grep -c -E '^CMake (Deprecation )?Warning' "${log}" || true)"
if [[ ${warnings} -gt 0 ]]; then
    echo "Configuring printed ${warnings} CMake warning(s); fix them rather than ignore them." >&2
    exit 1
fi
