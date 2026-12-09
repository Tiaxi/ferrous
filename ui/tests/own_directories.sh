#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# CTest's launcher for the test programs: runs the command it is given with
# a temporary directory and XDG config, data and cache directories of its
# own, made in $TMPDIR, so that tests run at the same time (ctest -j) share
# no settings, library, caches or temporary files, and none reaches the
# real ones. scripts/run-tests.sh points $TMPDIR at a directory it removes
# when the run ends.
#
# The command also has a session bus of its own (session-bus.conf), which
# starts no services: a test never reaches the desktop's bus, nor starts
# the desktop portal or the secret store on its own (#1000).
#
# dbus-run-session replaces this script rather than running below it:
# CTest stops a test that times out by killing the process it started,
# which would leave a child of this script running. CTest kills the
# process's children with it, the bus and the command.

set -euo pipefail

if [[ $# -eq 0 ]]; then
    echo "usage: $(basename "$0") <command> [arguments...]" >&2
    exit 2
fi

root="$(mktemp -d "${TMPDIR:-/tmp}/$(basename -- "$1").XXXXXX")"
mkdir "${root}/tmp" "${root}/config" "${root}/data" "${root}/cache"
export TMPDIR="${root}/tmp"
export XDG_CONFIG_HOME="${root}/config"
export XDG_DATA_HOME="${root}/data"
export XDG_CACHE_HOME="${root}/cache"

# With FERROUS_TEST_JUNIT_DIR set, as in CI, a test program (a name that ends
# in _tests) also writes QTest's JUnit report, with each test function's and
# row's time, to a file of its own there; its output is as without. The
# options go first: the smoke tests' -check-areas takes every argument after
# it.
if [[ -n "${FERROUS_TEST_JUNIT_DIR:-}" && "$(basename -- "$1")" == *_tests ]]; then
    report="$(mktemp --suffix=.xml "${FERROUS_TEST_JUNIT_DIR}/$(basename -- "$1").XXXXXX")"
    set -- "$1" -o "${report},junitxml" -o -,txt "${@:2}"
fi
exec dbus-run-session --config-file="$(dirname -- "${BASH_SOURCE[0]}")/session-bus.conf" -- "$@"
