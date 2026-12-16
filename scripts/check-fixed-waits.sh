#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Counts the tests' fixed real-time waits and fails when a kind has more than
# the committed number. A fixed wait costs its time in every run and assumes
# how fast the machine is; a test should wait for its condition (QTRY_*,
# QTest::qWaitFor) or step time instead (#994).
#
#   check-fixed-waits.sh <repository> <counts>
#
# <counts> has a line "<kind> <number>" for each kind below. Remove waits and
# lower the number with them; the check fails only when a number grows, and
# then lists that kind's sites.
#
#   qwait-literal   QTest::qWait(<n>) with n >= 50 ms, in ui/tests
#   qwait-computed  QTest::qWait(<expression>), in ui/tests
#   qsleep          QTest::qSleep, in ui/tests
#   thread-sleep    msleep, usleep and sleep_for, in ui/tests
#   frames-over     framesOver, which counts real frames, in ui/tests
#   elapsed-predicate  simple clock-only predicates in Qt qWaitFor/QTRY_VERIFY
#                      or Rust wait_until, listen_until and wait_for calls
#   rust-sleep      thread::sleep and sleep(), in Rust test code: the files
#                   named tests.rs, *_tests.rs or test_*.rs, and the inline
#                   test-only modules of a file (`#[cfg(test)]` or
#                   `#[cfg(all(test, ...))]` before `mod x {`), to the brace
#                   that closes them

set -euo pipefail
# Numbers with a decimal point, and file names sorted alike, in any locale.
export LC_ALL=C

if [[ $# -ne 2 ]]; then
    echo "usage: $(basename "$0") <repository> <counts>" >&2
    exit 2
fi
repository="$1"
counts="$2"

# Prints "<kind> <file>:<line>" for each site.
sites() {
    # Join a wait across lines up to its first semicolon. Match the whole
    # predicate, not a time comparison inside a condition or a timer that
    # the body restarts when something changes.
    local predicates='
        FNR == 1 { call_start = 0 }
        function pure_delay(call, rust) {
            if (rust) {
                if (!sub(/^.*[(,](move)?\|[^|]*\|\{?/, "", call)) return 0
                if (!sub(/\}?,?\);$/, "", call)) return 0
                if (!sub(/^((std::time::)?Instant::now\(\)|[a-zA-Z0-9_]+\.elapsed\(\))>=?/, "", call)) return 0
                return call ~ /^([a-zA-Z0-9_.:]+\+)?[a-zA-Z0-9_.:]+(\([a-zA-Z0-9_]+\))?$/
            }
            if (!sub(/^(qWaitFor\(\[[^]]*\](\(\))?\{return|QTRY_VERIFY2?(_WITH_TIMEOUT)?\()/, "", call)) return 0
            return call ~ /^[a-zA-Z0-9_]+\.(hasExpired\([a-zA-Z0-9_]*\)|elapsed\(\)>=?[a-zA-Z0-9_]+)[;),]/
        }
        function check_predicate(line, rust,    part, start) {
            if (!call_start && line !~ /wait_until|listen_until|wait_for|qWaitFor|QTRY_VERIFY/) return
            gsub(/"([^"\\]|\\.)*"/, "", line)
            gsub(/[ \t]/, "", line)
            while (line != "") {
                start = index(line, ";")
                part = start ? substr(line, 1, start) : line
                line = start ? substr(line, start + 1) : ""
                if (match(part, /(wait_until|listen_until|wait_for|qWaitFor|QTRY_VERIFY2?(_WITH_TIMEOUT)?)\(/)) {
                    call_start = FNR
                    predicate = substr(part, RSTART)
                } else if (call_start) predicate = predicate part
                if (!start || !call_start) continue
                if (pure_delay(predicate, rust)) print "elapsed-predicate", FILENAME ":" call_start
                call_start = 0
            }
        }
    '
    local cpp=()
    mapfile -t cpp < <(cd "${repository}" && find ui/tests -type f \( -name '*.cpp' -o -name '*.h' \) | LC_ALL=C sort)
    if [[ ${#cpp[@]} -gt 0 ]]; then
        (cd "${repository}" && awk "${predicates}"'
            # Comments do not wait.
            { line = $0; sub(/\/\/.*/, "", line) }
            {
                check_predicate(line, 0)
                rest = line
                while (match(rest, /qWait\([^;]*/)) {
                    call = substr(rest, RSTART, RLENGTH)
                    rest = substr(rest, RSTART + RLENGTH)
                    argument = call
                    sub(/^qWait\( */, "", argument)
                    if (argument ~ /^[0-9]+(ms)? *\)/) {
                        if (argument + 0 >= 50) print "qwait-literal", FILENAME ":" FNR
                    } else if (argument !~ /^\)/) {
                        print "qwait-computed", FILENAME ":" FNR
                    }
                }
            }
            line ~ /qSleep\(/ { print "qsleep", FILENAME ":" FNR }
            line ~ /(^|[^A-Za-z0-9_])(msleep|usleep|sleep_for)\(/ { print "thread-sleep", FILENAME ":" FNR }
            line ~ /framesOver\(/ && line !~ /^inline .*framesOver\(/ { print "frames-over", FILENAME ":" FNR }
        ' "${cpp[@]}")
    fi
    local rust=()
    mapfile -t rust < <(cd "${repository}" && find src -type f -name '*.rs' | LC_ALL=C sort)
    if [[ ${#rust[@]} -gt 0 ]]; then
        (cd "${repository}" && awk "${predicates}"'
            FNR == 1 {
                name = FILENAME
                sub(/.*\//, "", name)
                test_file = name ~ /^(tests|test_[a-z0-9_]+|[a-z0-9_]+_tests)\.rs$/
                after_cfg_test = 0
                depth = 0
            }
            {
                line = $0
                sub(/\/\/.*/, "", line)
                if (!depth && after_cfg_test && line ~ /^[ \t]*(pub(\([a-z]+\))? )?mod [A-Za-z0-9_]+ *\{/) depth = -1
                if (line ~ /^[ \t]*#\[cfg\((test|all\(test,.*\))\)\][ \t]*$/) after_cfg_test = 1
                else if (line !~ /^[ \t]*(#\[.*\])?[ \t]*$/) after_cfg_test = 0
                in_module = depth != 0
                if (test_file || in_module) check_predicate(line, 1)
                if ((test_file || in_module) && line ~ /(thread::sleep|(^|[^A-Za-z0-9_:])sleep)\(/ && line !~ /fn sleep\(/)
                    print "rust-sleep", FILENAME ":" FNR
                # The module ends at the brace that closes its own, counted
                # from its line; braces in strings count too.
                if (depth) {
                    if (depth < 0) depth = 0
                    copy = line
                    depth += gsub(/\{/, "", copy)
                    copy = line
                    depth -= gsub(/\}/, "", copy)
                }
            }
        ' "${rust[@]}")
    fi
}

all_sites="$(sites)"
status=0
kinds=(qwait-literal qwait-computed qsleep thread-sleep frames-over rust-sleep elapsed-predicate)
for kind in "${kinds[@]}"; do
    allowed="$(awk -v kind="${kind}" '$1 == kind { print $2 }' "${counts}")"
    if ! [[ "${allowed}" =~ ^[0-9]+$ ]]; then
        echo "${counts} has no count for ${kind}." >&2
        status=1
        continue
    fi
    found="$(awk -v kind="${kind}" '$1 == kind' <<<"${all_sites}" | wc -l)"
    if ((found > allowed)); then
        echo "${kind}: ${found} fixed waits, more than the ${allowed} in ${counts}. Wait for a condition or step time instead (docs/DEVELOPMENT.md). The sites:" >&2
        awk -v kind="${kind}" '$1 == kind { print "  " $2 }' <<<"${all_sites}" >&2
        status=1
    elif ((found < allowed)); then
        echo "${kind}: ${found}, below the ${allowed} in ${counts}; lower it to ${found}."
    else
        echo "${kind}: ${found}"
    fi
done
exit "${status}"
