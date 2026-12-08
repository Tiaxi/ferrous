#!/usr/bin/env python3
"""Unit tests of runner.py's schedule: the session-time estimates (this round, the work folder's history, other
rounds, defaults, in that order), the history a whole run records, and the queue its workers share.

Needs no KWin, app or shots. Run with `python3 -m unittest discover -s tools/ui-capture -p 'test_*.py'`."""
import contextlib
import io
import json
import os
import shutil
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

_TMP = tempfile.mkdtemp(prefix="ui-capture-test-")
# (before the harness's modules load: shotlib reads the round's folder when imported)
os.environ.setdefault("SHOT_WORK", os.path.join(_TMP, "work"))
os.environ.setdefault("SHOT_OUT", os.path.join(_TMP, "round", "shots"))
os.environ.setdefault("SHOT_APP", os.path.join(_TMP, "no-app"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import runner  # noqa: E402


def tearDownModule():
    shutil.rmtree(_TMP)


def timing(rd, session, theme, total, line_s=(), **kw):
    os.makedirs(os.path.join(rd, "timings"), exist_ok=True)
    with open(os.path.join(rd, "timings", f"{session}_{theme}.json"), "w") as f:
        json.dump(dict(session=session, theme=theme, total=total, lines={}, line_s=list(line_s), **kw), f)


class Schedule(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp(dir=_TMP)
        self.rounds = os.path.join(self.d, "rounds")
        self.rd = os.path.join(self.rounds, "r2")
        os.makedirs(self.rd)
        self.hist = os.path.join(self.d, "work", "run", runner.HISTORY)

    def write(self, hist):
        with open(self.hist, "w") as f:
            f.write(hist if isinstance(hist, str) else json.dumps(hist))

    def test_order_round_then_history_then_other_rounds_then_defaults(self):
        other = os.path.join(self.rounds, "r1")
        timing(other, "main", "dark", 11.0)
        timing(other, "menus", "dark", 12.0)
        timing(other, "queue", "dark", 13.0)
        os.makedirs(os.path.dirname(self.hist))
        self.write({"main:dark": dict(total=21.0), "menus:dark": dict(total=22.0)})
        timing(self.rd, "main", "dark", 31.0)
        est = runner.estimates(self.rd, history=self.hist)
        self.assertEqual(est(("main", "dark", None)), 31.0)  # this round
        self.assertEqual(est(("menus", "dark", None)), 22.0)  # the history
        self.assertEqual(est(("queue", "dark", None)), 13.0)  # another round
        self.assertGreater(est(("bigfont", "dark", None)), 60)  # a default from a measured run, not an old guess
        self.assertEqual(est(("no-such-session", "dark", None)), 30)

    def test_a_new_out_folder_takes_the_history(self):
        # (no rounds beside it: before the history, every session got a default)
        os.makedirs(os.path.dirname(self.hist))
        self.write({"bigfont:light": dict(total=94.6)})
        self.assertEqual(runner.estimates(self.rd, history=self.hist)(("bigfont", "light", None)), 94.6)

    def test_a_part_of_a_session_is_the_whole_less_the_lines_after_it(self):
        with mock.patch.object(runner.states, "STATES", [("s", "a", str(k), "", "") for k in range(4)]):
            timing(self.rd, "s", "dark", 20.0, line_s=[1.0, 2.0, 3.0, 8.0])
            self.assertEqual(runner.estimates(self.rd, history=self.hist)(("s", "dark", 2)), 9.0)
            timing(self.rd, "s", "dark", 20.0)  # (no line times: by the share of its lines)
            self.assertEqual(runner.estimates(self.rd, history=self.hist)(("s", "dark", 2)), 10.0)

    def test_the_timings_of_a_part_are_no_estimate_of_the_session(self):
        timing(self.rd, "bigfont", "dark", 5.0, part=9)
        self.assertGreater(runner.estimates(self.rd, history=self.hist)(("bigfont", "dark", None)), 60)

    def test_record_history_keeps_other_sessions_and_skips_parts(self):
        os.makedirs(os.path.dirname(self.hist))
        self.write({"main:dark": dict(total=1.0), "icons:light": dict(total=2.0)})
        timing(self.rd, "main", "dark", 85.0, line_s=[4.0])
        timing(self.rd, "icons", "light", 1.0, part=True)
        timing(self.rd, "queue", "dark", 3.0)
        runner.record_history(self.rd, [("main", "dark", None), ("motion", "dark", None), ("icons", "light", None),
                                        ("queue", "dark", 5)], path=self.hist)
        self.assertEqual(runner.load_json(self.hist),
                         {"main:dark": dict(total=85.0, lines=[4.0]), "icons:light": dict(total=2.0)})
        self.assertFalse(os.path.exists(self.hist + ".tmp"))

    def test_record_history_starts_a_missing_or_broken_file(self):
        timing(self.rd, "main", "dark", 85.0)
        want = {"main:dark": dict(total=85.0, lines=[])}
        runner.record_history(self.rd, [("main", "dark", None)], path=self.hist)
        self.assertEqual(runner.load_json(self.hist), want)
        self.write("{not json")
        runner.record_history(self.rd, [("main", "dark", None)], path=self.hist)
        self.assertEqual(runner.load_json(self.hist), want)

    def test_a_job_crosses_to_its_worker_unchanged(self):
        for job in (("main", "dark", None), ("narrow-bigfont", "light", 11)):
            self.assertEqual(runner.decode_job(runner.encode_job(job)), job)

    def test_each_queued_job_is_claimed_once(self):
        a, b = ("main", "dark", None), ("main", "light", None)
        self.assertTrue(runner.claim(self.d, a))
        self.assertFalse(runner.claim(self.d, a))
        self.assertTrue(runner.claim(self.d, b))

    def test_a_claimed_job_that_never_finished_is_lost(self):
        a, b = ("main", "dark", None), ("main", "light", None)
        runner.claim(self.d, a)
        runner.claim(self.d, b)
        runner.mark_done(self.d, b)
        self.assertEqual(runner.unfinished(self.d, [a, b]), [a])

    def test_a_worker_records_its_failures_before_the_job_counts_as_finished(self):
        claims = os.path.join(self.d, "claims")
        os.makedirs(claims)
        seen = []

        def done(folder, job):
            with open(os.path.join(self.rd, "failures.txt")) as f:
                seen.append(f.read())

        argv = ["runner.py", "--jobs", "main:dark:3", "--claims", claims]
        with mock.patch.object(sys, "argv", argv), mock.patch.object(runner, "mark_done", done), \
                mock.patch.dict(os.environ, SHOT_OUT=os.path.join(self.rd, "shots")), \
                mock.patch.object(runner, "run_session", return_value=["main/dark: broke"]) as run, \
                contextlib.redirect_stdout(io.StringIO()):
            runner.main()
        self.assertEqual(seen, ["main/dark: broke\n"])
        self.assertEqual(len(run.call_args.args[2]), 3)  # (only the lines up to the cut)


class QuietRecordings(unittest.TestCase):
    """First Play from idle records while no other session starts (runner.QuietGate), on the claims folder."""

    def setUp(self):
        self.d = tempfile.mkdtemp(dir=_TMP)

    def gates(self, n):
        return [runner.QuietGate(self.d) for _ in range(n)]  # (one per worker; each opens its own lock files)

    def run_thread(self, fn):
        t = threading.Thread(target=fn, daemon=True)
        t.start()
        return t

    def test_a_quiet_recording_waits_for_the_start_ups_running(self):
        a, b, rec = self.gates(3)
        events = []
        with a.startup(), b.startup():
            def record():
                with rec.quiet():
                    events.append("recording")
            t = self.run_thread(record)
            time.sleep(0.2)
            self.assertEqual(events, [])  # (two sessions still starting)
            events.append("start-ups done")
        t.join(5)
        self.assertEqual(events, ["start-ups done", "recording"])
        self.assertGreater(rec.waited_s, 0.15)

    def test_no_session_starts_while_a_quiet_recording_waits_or_runs(self):
        a, late, rec = self.gates(3)
        events = []
        recording = threading.Event()
        release = threading.Event()
        with a.startup():
            def record():
                with rec.quiet():
                    recording.set()
                    release.wait(5)
                    events.append("recording done")
            turnstile_held = threading.Event()
            flock = runner.fcntl.flock

            def noted(fd, op):  # (the recording has the turnstile: it waits for a's start-up)
                flock(fd, op)
                if threading.current_thread() is not threading.main_thread() and op == runner.fcntl.LOCK_EX:
                    turnstile_held.set()
            with mock.patch.object(runner.fcntl, "flock", noted):
                t = self.run_thread(record)
                self.assertTrue(turnstile_held.wait(5))

            def start():
                with late.startup():
                    events.append("late start-up")
            u = self.run_thread(start)
            time.sleep(0.2)
            self.assertEqual(events, [])  # (the later start-up queues behind the waiting recording)
        self.assertTrue(recording.wait(5))
        time.sleep(0.2)
        self.assertEqual(events, [])
        release.set()
        t.join(5)
        u.join(5)
        self.assertEqual(events, ["recording done", "late start-up"])

    def test_start_ups_run_side_by_side(self):
        a, b = self.gates(2)
        with a.startup():
            done = []

            def start():
                with b.startup():
                    done.append(1)
            t = self.run_thread(start)
            t.join(2)
            self.assertEqual(done, [1])

    def test_two_quiet_recordings_take_turns(self):
        a, b = self.gates(2)
        inside, overlap = [], []

        def record(g):
            with g.quiet():
                inside.append(1)
                overlap.append(len(inside))
                time.sleep(0.15)
                inside.pop()
        ts = [self.run_thread(lambda g=g: record(g)) for g in (a, b)]
        for t in ts:
            t.join(5)
        self.assertEqual(overlap, [1, 1])

    def test_one_worker_alone_waits_for_nothing(self):
        g = runner.QuietGate(None)
        with g.startup(), g.quiet():
            pass
        self.assertEqual(os.listdir(self.d), [])

    def test_only_the_first_play_recordings_are_quiet(self):
        firsts = {l[2] for l in runner.states.STATES if l[1] == "motion" and l[3].startswith("strip ")
                  and "first play from idle" in l[4].lower()}
        self.assertEqual(runner.states.QUIET_STRIPS, {"first-play-from-idle", "first-play-no-art"})
        self.assertEqual(firsts, runner.states.QUIET_STRIPS)
        self.assertLessEqual(runner.states.QUIET_STRIPS, runner.states.STRIP_BOTH_THEMES)  # (dark beside light)

    def strip_step(self, state):
        r = runner.Runner(mock.Mock())
        r.line_state, r.line_desc = state, ""
        held = []
        r.s.strip.side_effect = lambda *a, **k: held.append(gate.recording)
        gate = mock.Mock(waited_s=0.0, recording=False)

        @contextlib.contextmanager
        def quiet():
            gate.recording = True
            yield
            gate.recording = False
        gate.quiet = quiet
        with mock.patch.object(runner, "GATE", gate), contextlib.redirect_stdout(io.StringIO()):
            r.step_strip("1.8 0.1 - :: wait 0")
        return held

    def test_the_strip_step_records_first_play_through_the_gate(self):
        self.assertEqual(self.strip_step("first-play-from-idle"), [True])
        self.assertEqual(self.strip_step("first-play-no-art"), [True])
        self.assertEqual(self.strip_step("track-change-same-album"), [False])

    def test_a_session_starts_through_the_gate_and_its_worker_shares_the_claims_folder(self):
        claims = os.path.join(self.d, "claims")
        os.makedirs(claims)
        seen, threads = [], []

        def session(name, tag, **kw):
            held = runner.QuietGate(claims)  # (a quiet recording now waits: the start-up holds the gate)
            got = []

            def record():
                with held.quiet():
                    got.append(1)
            threads.append(self.run_thread(record))
            threads[-1].join(0.3)
            seen.append((runner.GATE.folder, list(got)))
            raise RuntimeError("no app here")
        argv = ["runner.py", "--jobs", "main:dark:1", "--claims", claims]
        with mock.patch.object(sys, "argv", argv), mock.patch.dict(os.environ, SHOT_OUT=os.path.join(self.d, "r", "shots")), \
                mock.patch.object(runner, "Session", session), mock.patch.object(runner, "GATE", runner.QuietGate()), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            os.makedirs(os.path.join(self.d, "r"))
            runner.main()
        self.assertEqual(seen, [(claims, [])])
        threads[0].join(5)  # (and once the start-up is over, the recording goes ahead)
        self.assertFalse(threads[0].is_alive())


if __name__ == "__main__":
    unittest.main()
