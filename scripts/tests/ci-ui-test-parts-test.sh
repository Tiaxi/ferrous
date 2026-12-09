#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Checks scripts/ci-ui-test-parts.sh: the times it records from CTest's JUnit
# file, their merge, and parts that between them run every test once, with
# about the same seconds each.
# Usage: ci-ui-test-parts-test.sh <absolute scratch work dir>

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PARTS="${SCRIPT_DIR}/../ci-ui-test-parts.sh"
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
mkdir -p "${WORK_DIR}/build"
cd "${WORK_DIR}"

# times: each test case's seconds, and the extra entries.
cat >ctest.xml <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<testsuite name="(empty)" tests="3" failures="1">
	<testcase name="long_shard_1_of_2" classname="long_shard_1_of_2" time="120.5" status="run">
	</testcase>
	<testcase name="short" classname="short" time="0.004" status="run">
	</testcase>
	<testcase name="failed" classname="failed" time="7.5" status="fail">
		<failure message="Failed"/>
	</testcase>
</testsuite>
EOF
bash "${PARTS}" times ctest.xml 12 /nonexistent part1.txt native=21 2>/dev/null
expected="$(printf '%s\n' '# run 12' 'long_shard_1_of_2 120.50' 'short 0.00' 'failed 7.50' 'native 21.00')"
[[ "$(cat part1.txt)" == "${expected}" ]] || fail "unexpected times: $(cat part1.txt)"
if bash "${PARTS}" times ctest.xml run12 /nonexistent bad.txt 2>/dev/null; then
    fail "a run that is no number was taken"
fi

# A runner that took twice the planned seconds of the tests over 1 s, 128
# against 64 s here, has its times halved.
printf '%s\n' '# run 11' 'long_shard_1_of_2 60.25' 'failed 3.75' 'short 0.5' >planned.txt
bash "${PARTS}" times ctest.xml 12 planned.txt scaled.txt native=21 2>scaled.log
expected="$(printf '%s\n' '# run 12' 'long_shard_1_of_2 60.25' 'short 0.00' 'failed 3.75' 'native 10.50')"
[[ "$(cat scaled.txt)" == "${expected}" ]] || fail "unexpected scaled times: $(cat scaled.txt)"
grep -q '^The runner took 2.00 times the planned seconds.$' scaled.log || fail "no speed: $(cat scaled.log)"
# Planned times of under a minute in all say too little to scale by.
printf '%s\n' 'long_shard_1_of_2 20' >few.txt
bash "${PARTS}" times ctest.xml 12 few.txt unscaled.txt 2>/dev/null
grep -qx 'long_shard_1_of_2 120.50' unscaled.txt || fail "scaled by too few times: $(cat unscaled.txt)"

# merge: every test, a later run's seconds over an earlier's, whatever the
# order of the files; a missing file is skipped; the output may be an input.
printf '%s\n' '# run 9' 'short 3' 'old 5' >older.txt
printf '%s\n' '# run 13' 'other 2' >part2.txt
cp older.txt merged.txt
bash "${PARTS}" merge merged.txt part1.txt merged.txt part2.txt missing.txt
expected="$(printf '%s\n' '# run 13' 'failed 7.50' 'long_shard_1_of_2 120.50' 'native 21.00' 'old 5' 'other 2' 'short 0.00')"
[[ "$(cat merged.txt)" == "${expected}" ]] || fail "unexpected merge: $(cat merged.txt)"
bash "${PARTS}" merge none.txt missing.txt
[[ -f none.txt && ! -s none.txt ]] || fail "a merge of nothing is not an empty file"

# plan: a build's tests, some with times of their own and some without.
{
    for test in a_long b_mid c_mid d_short e_short re_shard_1_of_3 re_shard_2_of_3 re_shard_3_of_3 \
        whole_shard_1_of_2 whole_shard_2_of_2 new_test; do
        echo "add_test(${test} \"true\")"
    done
} >build/CTestTestfile.cmake
# re_ had two shards and has three now, whole_ had none and has two now; the
# missing new_test gets the median of the build's tests' times, 30.
printf '%s\n' '# run 13' 'a_long 60' 'b_mid 30' 'c_mid 30' 'd_short 10' 'e_short 10' \
    're_shard_1_of_2 15' 're_shard_2_of_2 15' 'whole 40' 'gone 99' 'step 25' >costs.txt
plan() {
    bash "${PARTS}" plan "$1" build "$2" "$3" "tests$2.txt" "cost$2.txt" "${@:4}" 2>"plan$2.log"
}
plan costs.txt 1 2 2=step
plan costs.txt 2 2 2=step
all="$(sort tests1.txt tests2.txt)"
expected="$(printf '%s\n' a_long b_mid c_mid d_short e_short new_test re_shard_1_of_3 re_shard_2_of_3 \
    re_shard_3_of_3 whole_shard_1_of_2 whole_shard_2_of_2)"
[[ "${all}" == "${expected}" ]] || fail "the parts do not run every test once: ${all}"
# 60 + 30 + 30 + 10 + 10 + 3 * 10 + 2 * 20 + 30 = 240 s, and 25 s after
# part 2's tests.
grep -qx 'part 1: 130 s' plan1.log && grep -qx 'part 2: 135 s' plan1.log \
    || fail "unbalanced parts: $(cat plan1.log)"
[[ "$(head -n 1 tests1.txt)" == a_long ]] || fail "part 1 does not start with its longest test"
grep -qx 're_shard_2_of_3 1 10.00' cost1.txt || fail "a re-sharded test's cost is not its shards' share"
grep -qx 'whole_shard_1_of_2 1 20.00' cost1.txt || fail "a newly sharded test's cost is not its share"
grep -qx 'new_test 1 30.00' cost1.txt || fail "a new test's cost is not the median"
[[ "$(tail -n 1 cost1.txt)" == --- ]] || fail "the cost data does not end as CTest's does"
cmp -s cost1.txt cost2.txt || fail "the parts' cost data differ"

# Without times, the parts split the tests by count.
plan /nonexistent 1 2
plan /nonexistent 2 2
[[ "$(wc -l <tests1.txt)" -eq 6 && "$(wc -l <tests2.txt)" -eq 5 ]] \
    || fail "without times the parts are $(wc -l <tests1.txt) and $(wc -l <tests2.txt) tests"

if bash "${PARTS}" plan costs.txt build 3 2 t.txt c.txt 2>/dev/null; then
    fail "part 3 of 2 was planned"
fi

echo PASS
