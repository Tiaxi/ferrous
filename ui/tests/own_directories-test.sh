#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Checks own_directories.sh, the test programs' launcher: each run has a
# temporary directory and XDG directories of its own, made empty in
# $TMPDIR; the command keeps its arguments and exit status; and CTest puts
# the launcher before the tests of the programs built in BUILD_DIR.

set -euo pipefail

USAGE="usage: $(basename "$0") <launcher> <work dir> <build dir> <ctest>"
LAUNCHER="${1:?${USAGE}}"
WORK_DIR="${2:?${USAGE}}"
BUILD_DIR="${3:?${USAGE}}"
CTEST="${4:?${USAGE}}"

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

rm -rf -- "${WORK_DIR}"
mkdir -p "${WORK_DIR}/parent"

# Prints the directories it was given, one a line, and fails unless each
# is an empty directory.
cat >"${WORK_DIR}/report.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
for directory in "${TMPDIR}" "${XDG_CONFIG_HOME}" "${XDG_DATA_HOME}" "${XDG_CACHE_HOME}"; do
    [[ -d "${directory}" && -z "$(ls -A "${directory}")" ]] || exit 10
    echo "${directory}"
done
EOF

run_report() {
    TMPDIR="${WORK_DIR}/parent" \
        XDG_CONFIG_HOME=/nonexistent/config \
        XDG_DATA_HOME=/nonexistent/data \
        XDG_CACHE_HOME=/nonexistent/cache \
        bash "${LAUNCHER}" bash "${WORK_DIR}/report.sh"
}

first="$(run_report)" || fail "the first run's directories were not empty directories"
second="$(run_report)" || fail "the second run's directories were not empty directories"
mapfile -t first_dirs <<<"${first}"
mapfile -t second_dirs <<<"${second}"
[[ ${#first_dirs[@]} -eq 4 && ${#second_dirs[@]} -eq 4 ]] || fail "expected four directories: ${first} / ${second}"

declare -A seen=()
for directory in "${first_dirs[@]}" "${second_dirs[@]}"; do
    [[ "${directory}" == "${WORK_DIR}/parent/"* ]] || fail "${directory} is not in the parent \$TMPDIR"
    [[ -z "${seen[${directory}]:-}" ]] || fail "${directory} is shared"
    seen[${directory}]=1
done
[[ "$(dirname "${first_dirs[0]}")" != "$(dirname "${second_dirs[0]}")" ]] \
    || fail "two runs share a root"
# The root is named after the program, to find what a failed test left.
[[ "$(basename "$(dirname "${first_dirs[0]}")")" == bash.* ]] \
    || fail "the root is not named after the program: ${first_dirs[0]}"

# Arguments, the exit status and standard input reach the command.
status=0
output="$(printf 'in' | TMPDIR="${WORK_DIR}/parent" bash "${LAUNCHER}" \
    bash -c 'read -r line; printf "%s|%s|%s" "$1" "$2" "${line}"; exit 7' _ 'a b' '')" || status=$?
[[ ${status} -eq 7 ]] || fail "exit status ${status}, expected 7"
[[ "${output}" == "a b||in" ]] || fail "unexpected output: ${output}"

# With FERROUS_TEST_JUNIT_DIR, a test program gets QTest's JUnit report
# options first, with a file of its own; another command keeps its
# arguments.
mkdir -p "${WORK_DIR}/junit" "${WORK_DIR}/bin"
printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$@"\n' >"${WORK_DIR}/bin/fake_tests"
chmod +x "${WORK_DIR}/bin/fake_tests"
run_with_junit() {
    TMPDIR="${WORK_DIR}/parent" FERROUS_TEST_JUNIT_DIR="${WORK_DIR}/junit" bash "${LAUNCHER}" "$@"
}
mapfile -t first_args < <(run_with_junit "${WORK_DIR}/bin/fake_tests" -check-areas a b)
mapfile -t second_args < <(run_with_junit "${WORK_DIR}/bin/fake_tests")
[[ ${#first_args[@]} -eq 7 && "${first_args[0]}" == -o
    && "${first_args[1]}" == "${WORK_DIR}/junit/fake_tests."*".xml,junitxml"
    && "${first_args[2]}" == -o && "${first_args[3]}" == "-,txt"
    && "${first_args[*]:4}" == "-check-areas a b" ]] \
    || fail "unexpected test program arguments: ${first_args[*]}"
[[ ${#second_args[@]} -eq 4 && "${second_args[1]}" != "${first_args[1]}" ]] \
    || fail "two runs share a report: ${first_args[1]} / ${second_args[1]}"
other="$(run_with_junit bash -c 'printf "%s|" "$@"' _ x)"
[[ "${other}" == "x|" ]] || fail "a command that is no test program got arguments: ${other}"

# The command has a session bus of its own, never the caller's, and the
# bus starts no services: one that the system's session.conf would start
# from the data directories stays unknown, and nothing of the run is left
# running once the launcher returns (#1000). Activated services take the
# bus daemon's environment, so FERROUS_LAUNCHER_TEST marks them too.
mkdir -p "${WORK_DIR}/services/dbus-1/services"
cat >"${WORK_DIR}/activated.sh" <<EOF
#!/usr/bin/env bash
touch "${WORK_DIR}/activated"
exec sleep 300
EOF
chmod +x "${WORK_DIR}/activated.sh"
cat >"${WORK_DIR}/services/dbus-1/services/org.ferrous.TestActivation.service" <<EOF
[D-BUS Service]
Name=org.ferrous.TestActivation
Exec=${WORK_DIR}/activated.sh
EOF
marker="${WORK_DIR}/bus-run"
# Prints the processes that carry the marker, a line each.
marked_processes() {
    local process
    for process in /proc/[0-9]*; do
        if grep -qzxF "FERROUS_LAUNCHER_TEST=${marker}" "${process}/environ" 2>/dev/null; then
            echo "${process#/proc/} $(tr '\0' ' ' <"${process}/cmdline" 2>/dev/null)"
        fi
    done
}
caller_bus="unix:path=${WORK_DIR}/caller-bus"
status=0
reply="$(TMPDIR="${WORK_DIR}/parent" XDG_DATA_DIRS="${WORK_DIR}/services" \
    DBUS_SESSION_BUS_ADDRESS="${caller_bus}" FERROUS_LAUNCHER_TEST="${marker}" \
    bash "${LAUNCHER}" bash -c '
        [[ "${DBUS_SESSION_BUS_ADDRESS}" != "$1" ]] || exit 10
        dbus-send --session --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus \
            org.freedesktop.DBus.ListNames >/dev/null || exit 11
        dbus-send --session --print-reply --reply-timeout=5000 --dest=org.freedesktop.DBus \
            /org/freedesktop/DBus org.freedesktop.DBus.StartServiceByName string:org.ferrous.TestActivation uint32:0
    ' _ "${caller_bus}" 2>&1)" || status=$?
# The bus daemon gets SIGTERM as the command ends; wait for it to exit.
left=""
for _ in $(seq 100); do
    left="$(marked_processes)"
    [[ -n "${left}" ]] || break
    sleep 0.1
done
if [[ -n "${left}" ]]; then
    # Stopped, so that they hold no pipe of the caller's open.
    awk '{ print $1 }' <<<"${left}" | xargs -r kill 2>/dev/null || true
    fail "processes of the test's bus outlived it: ${left}"
fi
[[ ${status} -ne 10 ]] || fail "the command had the caller's session bus"
[[ ${status} -ne 11 ]] || fail "the command had no session bus: ${reply}"
[[ ! -e "${WORK_DIR}/activated" ]] || fail "the test's bus started a service: ${reply}"
[[ ${status} -ne 0 && "${reply}" == *org.freedesktop.DBus.Error.ServiceUnknown* ]] \
    || fail "the test's bus did not refuse to start a service (${status}): ${reply}"

# Without a command, it fails rather than doing nothing.
if TMPDIR="${WORK_DIR}/parent" bash "${LAUNCHER}" 2>/dev/null; then
    fail "it succeeded without a command"
fi

# CTest runs the test programs through it.
if [[ ! -f "${BUILD_DIR}/CTestTestfile.cmake" ]]; then
    fail "no CTestTestfile.cmake in ${BUILD_DIR}"
fi
launched="$("${CTEST}" --test-dir "${BUILD_DIR}" --show-only=json-v1 -R '^ferrous_playback_clock_tests$')"
grep -q "own_directories.sh" <<<"${launched}" \
    || fail "ferrous_playback_clock_tests does not run through the launcher"

rm -rf -- "${WORK_DIR}"
echo "PASS"
