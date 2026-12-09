#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Checks run_under_kwin.sh's session under a long TMPDIR (#913): KWin's
# Wayland socket must fit a Unix socket's path, 107 bytes, wherever TMPDIR
# is. Stand-ins for kwin_wayland and dbus-run-session, and a render node of
# the test's own, let it run without KWin or a GPU, as on CI's runners. The
# stand-in KWin starts the session only when its socket's path fits, as the
# real one fails to listen otherwise. The check also covers the program's
# exit status and that the script removes the folders it made.

set -euo pipefail

USAGE="usage: $(basename "$0") <run_under_kwin.sh> <work dir>"
RUNNER="${1:?${USAGE}}"
WORK_DIR="${2:?${USAGE}}"

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

rm -rf -- "${WORK_DIR}"
mkdir -p "${WORK_DIR}/bin"
WORK_DIR="$(realpath "${WORK_DIR}")"

# Longer than 61 bytes, so that the socket's path would not fit in it:
# run_under_kwin.sh's folder in it and the socket below take 46 more.
long_tmpdir="${WORK_DIR}/a-temporary-folder-whose-name-alone-is-long-enough-to-overflow-a-unix-socket-path"
mkdir -p "${long_tmpdir}"
(($(printf '%s' "${long_tmpdir}" | wc -c) > 61)) || fail "the long TMPDIR is too short: ${long_tmpdir}"
touch "${WORK_DIR}/renderD128"

# Records the bus configuration it is given.
cat >"${WORK_DIR}/bin/dbus-run-session" <<'EOF'
#!/usr/bin/env bash
if [[ "${1:-}" == --config-file=* ]]; then
    echo "${1#--config-file=}" >"${STUB_LOG}/bus-config"
    shift
fi
[[ "${1:-}" == -- ]] && shift
exec "$@"
EOF

# Records where its socket would be, and runs the session when that fits.
cat >"${WORK_DIR}/bin/kwin_wayland" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
socket=""
session=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --socket) socket="$2"; shift ;;
        --exit-with-session) session="$2"; shift ;;
    esac
    shift
done
path="${XDG_RUNTIME_DIR}/${socket}"
echo "${path}" >"${STUB_LOG}/socket"
stat -c '%a' "${XDG_RUNTIME_DIR}" >"${STUB_LOG}/runtime-mode"
if (($(printf '%s' "${path}" | wc -c) > 107)); then
    echo "kwin_wayland (stand-in): ${path} is too long for a Unix socket" >&2
    exit 1
fi
"${session}"
EOF

# The test program: reports its runtime folder and exits with the status
# it is given.
cat >"${WORK_DIR}/program.sh" <<'EOF'
#!/usr/bin/env bash
echo "${XDG_RUNTIME_DIR}" >"${STUB_LOG}/program-runtime"
exit "$1"
EOF
chmod 755 "${WORK_DIR}/bin/dbus-run-session" "${WORK_DIR}/bin/kwin_wayland" "${WORK_DIR}/program.sh"

run_runner() {
    PATH="${WORK_DIR}/bin:${PATH}" \
        TMPDIR="${long_tmpdir}" \
        STUB_LOG="${WORK_DIR}" \
        FERROUS_KWIN_RENDER_NODES="${WORK_DIR}/renderD*" \
        FERROUS_TEST_REQUIRE_KWIN=1 \
        bash "${RUNNER}" "${WORK_DIR}/program.sh" "$1"
}

status=0
run_runner 0 >"${WORK_DIR}/output" 2>&1 || status=$?
[[ ${status} -eq 0 ]] || fail "the run failed (${status}) under a long TMPDIR: $(cat "${WORK_DIR}/output")"
socket="$(cat "${WORK_DIR}/socket")"
(($(printf '%s' "${socket}" | wc -c) <= 107)) || fail "the socket's path is too long: ${socket}"
[[ "$(cat "${WORK_DIR}/runtime-mode")" == 700 ]] || fail "the runtime folder is not private"
# The bus starts no services (#1000).
[[ "$(cat "${WORK_DIR}/bus-config" 2>/dev/null)" == "$(realpath "$(dirname -- "${RUNNER}")/session-bus.conf")" ]] \
    || fail "the session bus is not the tests' own: $(cat "${WORK_DIR}/bus-config" 2>/dev/null)"
runtime="$(dirname "${socket}")"
[[ "$(cat "${WORK_DIR}/program-runtime")" == "${runtime}" ]] \
    || fail "the program's XDG_RUNTIME_DIR is not KWin's: $(cat "${WORK_DIR}/program-runtime")"
[[ ! -e "${runtime}" ]] || fail "the runtime folder was left behind: ${runtime}"
[[ -z "$(ls -A "${long_tmpdir}")" ]] || fail "the run left files in TMPDIR: $(ls -A "${long_tmpdir}")"

status=0
run_runner 3 >"${WORK_DIR}/output" 2>&1 || status=$?
[[ ${status} -eq 3 ]] || fail "the program's status 3 came back as ${status}"
runtime="$(dirname "$(cat "${WORK_DIR}/socket")")"
[[ ! -e "${runtime}" ]] || fail "the runtime folder was left behind after a failure: ${runtime}"

rm -rf -- "${WORK_DIR}"
echo "PASS"
