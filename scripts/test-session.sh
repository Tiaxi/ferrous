#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later

# The runner owns the throwaway root and removes it on exit. Give the
# command and its bus daemon the same directories. The private bus starts
# no services, so tests cannot reach or start desktop services (#1000).
with_test_session() {
    local root="$1"
    shift
    mkdir -p "${root}"/{tmp,config,data,cache}
    TMPDIR="${root}/tmp" \
        XDG_CONFIG_HOME="${root}/config" \
        XDG_DATA_HOME="${root}/data" \
        XDG_CACHE_HOME="${root}/cache" \
        dbus-run-session --config-file="${REPO_ROOT}/ui/tests/session-bus.conf" -- "$@"
}
