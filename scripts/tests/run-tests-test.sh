#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Exercise both UI runners with real CMake and CTest, without building Qt.

set -euo pipefail

scripts="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
mkdir -p "${1:?expected a scratch directory}"
cd "$1"
repo="$(mktemp -d "${PWD}/repo.XXXXXX")"
trap 'rm -rf -- "${repo}"' EXIT
mkdir -p "${repo}/scripts" "${repo}/ui/tests"
cp "${scripts}"/{run-tests,stress-tests,test-session,load-build-env,cmake-configure}.sh "${repo}/scripts/"
cp "${scripts}/../ui/tests/session-bus.conf" "${repo}/ui/tests/"
cat >"${repo}/ui/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.29)
project(RunnerTest NONE)
option(FERROUS_ENABLE_PROFILE_LOGS "Profiling" OFF)
include(CTest)
if(BUILD_TESTING)
    add_test(NAME probe COMMAND "${CMAKE_COMMAND}" -E touch ran)
endif()
EOF

unset CTEST_NO_TESTS_ACTION
export CMAKE_GENERATOR=Ninja
export FERROUS_STRESS_DIR="${repo}/logs"
check_runner() {
    local runner="$1" skip="$2"
    shift 2
    local command=("${repo}/scripts/${runner}.sh" "$@")
    export FERROUS_UI_BUILD_DIR="${repo}/${runner}"
    cmake -S "${repo}/ui" -B "${FERROUS_UI_BUILD_DIR}" -DBUILD_TESTING=OFF

    if "${command[@]}" "${skip}"; then
        echo "${runner} passed an empty test suite" >&2
        exit 1
    fi
    # Reconfigure the same tree, then reuse it without configuring.
    "${command[@]}"
    if [[ ! -f "${FERROUS_UI_BUILD_DIR}/ran" ]]; then
        echo "${runner} did not run the test after reconfiguring" >&2
        exit 1
    fi
    "${command[@]}" "${skip}"
}

check_runner run-tests --no-configure --ui-only --no-build
check_runner stress-tests --no-build --suite ctest --runs 1
