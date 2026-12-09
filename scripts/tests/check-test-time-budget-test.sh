#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Checks scripts/check-test-time-budget.sh on QTest JUnit reports: a row or
# a function over the budget fails, unless the budget allows the function,
# and a function's rows add up across reports.
# Usage: check-test-time-budget-test.sh <absolute scratch work dir>

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CHECK="${SCRIPT_DIR}/../check-test-time-budget.sh"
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
cd "${WORK_DIR}"

# Two shards of one class, as QTest writes them.
cat >shard1.xml <<'EOF'
<?xml version="1.0" encoding="UTF-8" ?>
<testsuite name="DialogsTest" tests="4" failures="0" errors="0" skipped="0" time="12.000">
  <testcase name="initTestCase" classname="DialogsTest" time="0.500"/>
  <testcase name="opens(10 pt, dark)" classname="DialogsTest" time="4.000"/>
  <testcase name="closes" classname="DialogsTest" time="1.000"/>
  <testcase name="sweeps(left &#x002D; edge)" classname="DialogsTest" time="6.500"/>
</testsuite>
EOF
cat >shard2.xml <<'EOF'
<?xml version="1.0" encoding="UTF-8" ?>
<testsuite name="DialogsTest" tests="2" failures="0" errors="0" skipped="0" time="8.000">
  <testcase name="opens(24 pt, light)" classname="DialogsTest" time="4.500"/>
  <testcase name="sweeps(right)" classname="DialogsTest" time="3.000"/>
</testsuite>
EOF
budget() {
    printf '%s\n' '# A comment.' "row $1" "function $2" "${@:3}" >budget.txt
}
# A report that runs `closes` again, as a test at another scale does, which
# counts once, at its longest.
cat >rerun.xml <<'EOF'
<?xml version="1.0" encoding="UTF-8" ?>
<testsuite name="DialogsTest" tests="1" failures="0" errors="0" skipped="0" time="1.000">
  <testcase name="closes" classname="DialogsTest" time="0.800"/>
</testsuite>
EOF
check() {
    GITHUB_ACTIONS="" bash "${CHECK}" budget.txt shard1.xml shard2.xml rerun.xml >out.log 2>&1
}

# Within the budget.
budget 7 10
check || fail "the check failed within the budget: $(cat out.log)"
grep -q '^ *9.50 s  DialogsTest::sweeps (2 rows, longest 6.50 s)$' out.log \
    || fail "the longest functions are not listed: $(cat out.log)"
grep -q '^ *1.00 s  DialogsTest::closes (1 rows, longest 1.00 s)$' out.log \
    || fail "a row run twice is not counted once at its longest: $(cat out.log)"

# opens' rows add up to 8.5 s, over 8 s a function.
budget 7 8
if check; then
    fail "a function over the budget passed"
fi
grep -q '^DialogsTest::opens: 8.50 s in all, over the 8 s' out.log || fail "no message: $(cat out.log)"
grep -q '^DialogsTest::sweeps: 9.50 s in all' out.log || fail "no message for sweeps: $(cat out.log)"

# sweeps' row "left - edge" took 6.5 s, over 6 s a row.
budget 6 20
if check; then
    fail "a row over the budget passed"
fi
grep -q '^DialogsTest::sweeps: its row left_-_edge took 6.50 s, over the 6 s' out.log \
    || fail "no message: $(cat out.log)"

# The budget allows a function with a reason.
budget 6 20 'allow DialogsTest::sweeps sweeps every edge'
check || fail "an allowed function failed: $(cat out.log)"
grep -q 'DialogsTest::sweeps (2 rows, longest 6.50 s), allowed$' out.log || fail "not marked allowed: $(cat out.log)"

# An allowance needs a reason, and the limits must be given.
budget 6 20 'allow DialogsTest::sweeps'
if check; then
    fail "an allowance without a reason was taken"
fi
printf '%s\n' 'row 5' >budget.txt
if check; then
    fail "a budget without a function limit was taken"
fi

# In GitHub Actions, as an error annotation.
budget 6 20
if GITHUB_ACTIONS=true bash "${CHECK}" budget.txt shard1.xml shard2.xml >out.log 2>&1; then
    fail "a row over the budget passed in GitHub Actions"
fi
grep -q '^::error title=Test time budget::DialogsTest::sweeps: ' out.log || fail "no annotation: $(cat out.log)"

# With --warn, it warns and passes.
GITHUB_ACTIONS=true bash "${CHECK}" --warn budget.txt shard1.xml shard2.xml >out.log 2>&1 \
    || fail "--warn failed: $(cat out.log)"
grep -q '^::warning title=Test time budget::DialogsTest::sweeps: ' out.log || fail "no warning: $(cat out.log)"

echo PASS
