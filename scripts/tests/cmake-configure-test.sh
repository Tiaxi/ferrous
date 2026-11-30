#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Checks that scripts/cmake-configure.sh passes a clean configure, fails one
# that prints any kind of CMake warning, passes cmake's own failure on, and
# lets the output through.
# Usage: cmake-configure-test.sh <absolute scratch work dir>

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CONFIGURE="${SCRIPT_DIR}/../cmake-configure.sh"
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

# A stand-in cmake, first on PATH, that prints $FAKE_OUTPUT on stderr, as
# cmake prints its warnings, exits with $FAKE_STATUS, and records its
# arguments.
mkdir -p "${WORK_DIR}/bin"
fake="${WORK_DIR}/bin/cmake"
cat >"${fake}" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "$*" >"${FAKE_ARGS}"
printf '%b' "${FAKE_OUTPUT}" >&2
exit "${FAKE_STATUS}"
EOF
chmod +x "${fake}"
export PATH="${WORK_DIR}/bin:${PATH}" FAKE_ARGS="${WORK_DIR}/args"

# As CI runs it: the script itself, not through bash.
run() {
    FAKE_OUTPUT="$1" FAKE_STATUS="$2" "${CONFIGURE}" -S src -B build >"${WORK_DIR}/out" 2>&1
}

if ! run '-- Configuring done\n-- Generating done\n' 0; then
    fail "a clean configure failed: $(cat "${WORK_DIR}/out")"
fi
[[ "$(cat "${FAKE_ARGS}")" == "-S src -B build" ]] || fail "cmake got: $(cat "${FAKE_ARGS}")"
grep -q -- '-- Generating done' "${WORK_DIR}/out" || fail "the output did not pass through"

for warning in 'CMake Warning at x.cmake:1 (message):' 'CMake Warning (dev) at x.txt:2:' \
        'CMake Deprecation Warning at x.txt:3 (cmake_minimum_required):'; do
    if run "${warning}\n  text\n-- Configuring done\n" 0; then
        fail "a configure that printed '${warning}' passed"
    fi
    grep -q 'CMake warning' "${WORK_DIR}/out" || fail "no reason given for '${warning}'"
done

# A line that only mentions a warning is not one.
if ! run '-- Checking for -Wall warning flags\n' 0; then
    fail "a line mentioning warnings failed the configure"
fi

set +e
run 'CMake Error at x.txt:1:\n' 3
status=$?
set -e
[[ ${status} -eq 3 ]] || fail "cmake's own failure gave status ${status}, not 3"

echo "cmake-configure: ok"
