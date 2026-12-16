#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Checks scripts/check-fixed-waits.sh on a scratch tree: which waits it
# counts, and that it fails only when a kind has more than its number.
# Usage: check-fixed-waits-test.sh <absolute scratch work dir>

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CHECK="${SCRIPT_DIR}/../check-fixed-waits.sh"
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
mkdir -p "${WORK_DIR}/repo/ui/tests" "${WORK_DIR}/repo/src/a"
cd "${WORK_DIR}"

cat >repo/ui/tests/tst_one.cpp <<'EOF'
void waits() {
    QTest::qWait(200);
    QTest::qWait(49);
    QTest::qWait(0);
    QTest::qWait(300ms); QTest::qWait(kDelay * 2);
    QTest::qWaitFor([] { return true; }, 1000);
    // QTest::qWait(5000) in a comment does not count.
    QTest::qSleep(10);
    QThread::msleep(5);
    std::this_thread::sleep_for(1ms);
    QCOMPARE(framesOver(window, 500), 0);
    QTRY_VERIFY_WITH_TIMEOUT(timer.elapsed() >= 400, 5000);
    QTest::qWaitFor([&] {
        return deadline.hasExpired();
    }, 5000);
    QTest::qWaitFor([&] { return ready() || timer.elapsed() >= 400; }, 5000);
    QTest::qWaitFor([&] {
        if (changed()) timer.restart();
        return timer.elapsed() >= 400;
    }, 5000);
}
EOF
cat >repo/ui/tests/TestMotion.h <<'EOF'
inline int framesOver(QQuickWindow *window, int ms) {
    QTest::qWait(ms);
}
EOF
cat >repo/src/a/mod.rs <<'EOF'
fn production() {
    std::thread::sleep(Duration::from_millis(5));
}

#[cfg(test)]
mod helpers;

#[cfg(test)]
#[allow(clippy::pedantic)]
mod tests {
    fn waits() {
        std::thread::sleep(Duration::from_millis(5));
        sleep(Duration::from_millis(5)); // counted
        // thread::sleep(...) in a comment does not count.
        let text = format!("{}", 1);
    }
}

fn production_after_the_tests() {
    std::thread::sleep(Duration::from_millis(5));
}

#[cfg(all(test, feature = "gst"))]
pub(crate) mod gst_tests {
    fn waits() {
        std::thread::sleep(Duration::from_millis(5));
        engine.wait_until("time passed", |_| Instant::now() >= until);
        engine.wait_until("ready or timeout", |e| e.ready || Instant::now() >= until);
        engine.wait_until("ready or timeout", |e| {
            started.elapsed() >= millis(400) || e.ready
        });
    }
}
EOF
cat >repo/src/a/b_tests.rs <<'EOF'
fn waits() {
    thread::sleep(Duration::from_millis(5));
    wait_until("delay", || {
        started.elapsed() >= Duration::from_millis(400)
    });
    engine.wait_until("delay", |_| Instant::now() >= started + millis(400));
    engine.listen_until("delay", |_: &Engine| Instant::now() >= self.until);
}
EOF
cat >repo/src/a/not_a_test.rs <<'EOF'
fn waits() {
    thread::sleep(Duration::from_millis(5));
    wait_until("delay", || {
        started.elapsed() >= Duration::from_millis(400)
    });
}
EOF

expected="$(printf '%s\n' 'qwait-literal: 2' 'qwait-computed: 2' 'qsleep: 1' 'thread-sleep: 2' \
    'frames-over: 1' 'rust-sleep: 4' 'elapsed-predicate: 6')"
counts() {
    printf '%s\n' "qwait-literal $1" "qwait-computed $2" "qsleep $3" "thread-sleep $4" \
        "frames-over $5" "rust-sleep $6" "elapsed-predicate $7" >counts.txt
}

counts 2 2 1 2 1 4 6
output="$(bash "${CHECK}" repo counts.txt)" || fail "the check failed at its counts: ${output}"
[[ "${output}" == "${expected}" ]] || fail "unexpected counts: ${output}"

# More than allowed fails and lists the kind's sites.
counts 2 2 1 2 1 3 6
if bash "${CHECK}" repo counts.txt >out.log 2>&1; then
    fail "the check passed with more Rust sleeps than allowed"
fi
grep -q '^rust-sleep: 4 fixed waits, more than the 3' out.log || fail "no message: $(cat out.log)"
grep -qx '  src/a/b_tests.rs:2' out.log || fail "the sites are not listed: $(cat out.log)"
grep -qx '  src/a/mod.rs:26' out.log || fail "a cfg(all(test, ...)) module is not counted: $(cat out.log)"
grep -qE 'src/a/mod.rs:(2|21)$' out.log && fail "a sleep outside the tests was counted: $(cat out.log)"

counts 2 2 1 2 1 4 0
if bash "${CHECK}" repo counts.txt >out.log 2>&1; then
    fail "the check passed with pure delays in wait predicates"
fi
for site in src/a/mod.rs:27 src/a/b_tests.rs:{3,6,7} ui/tests/tst_one.cpp:12 ui/tests/tst_one.cpp:13; do
    grep -Fxq "  ${site}" out.log || fail "missing delay at ${site}: $(cat out.log)"
done

# Fewer passes, and asks for the lower number.
counts 3 2 1 2 1 4 6
output="$(bash "${CHECK}" repo counts.txt)" || fail "the check failed below its counts: ${output}"
grep -q '^qwait-literal: 2, below the 3 in counts.txt; lower it to 2.$' <<<"${output}" \
    || fail "no request to lower the count: ${output}"

# A kind without a number fails.
grep -v '^qsleep ' counts.txt >partial.txt
if bash "${CHECK}" repo partial.txt >out.log 2>&1; then
    fail "the check passed without a count for qsleep"
fi

echo PASS
