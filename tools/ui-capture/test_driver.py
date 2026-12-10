#!/usr/bin/env python3
"""Unit tests of driver.py's KWin session: how a session's scale reaches KWin and the app (#665), and the short
runtime folder that holds its sockets (#1012).

Self-contained: a temporary work folder, no KWin, no app. Run with
  python3 -m unittest discover -s tools/ui-capture -p 'test_*.py'
"""
import json
import os
import sys
import re
import stat
import tempfile
import unittest
from unittest import mock

_WORK = tempfile.TemporaryDirectory(prefix="ui-capture-test-")
# driver.py reads these when imported; never the real work folder or a real binary
os.environ["SHOT_WORK"] = _WORK.name
os.environ["SHOT_APP"] = os.path.join(_WORK.name, "no-such-ferrous")
os.environ.pop("SHOT_NEUTRAL_WORK", None)
os.environ.pop("SHOT_PROBE_DIR", None)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import driver  # noqa: E402
import kwin_input  # noqa: E402

# A Unix socket's path has room for 107 bytes and its terminating NUL (sun_path).
MAX_SOCKET_PATH = 107


def tearDownModule():
    _WORK.cleanup()


class AppCachesTest(unittest.TestCase):
    def caches(self, **env):
        old = {k: os.environ.pop(k, None) for k in ("SHOT_RUN_PREFIX", "SHOT_CACHE_SLOT")}
        os.environ.update(env)
        try:
            return driver.app_caches()
        finally:
            for k, v in old.items():
                os.environ.pop(k, None)
                if v is not None:
                    os.environ[k] = v

    def test_a_worker_keeps_its_caches_from_round_to_round(self):
        a = self.caches(SHOT_RUN_PREFIX="r1-w3", SHOT_CACHE_SLOT="w3")
        self.assertEqual(a, self.caches(SHOT_RUN_PREFIX="r2-w3", SHOT_CACHE_SLOT="w3"))

    def test_parallel_workers_share_none(self):
        a, b = (self.caches(SHOT_RUN_PREFIX=f"r1-w{i}", SHOT_CACHE_SLOT=f"w{i}") for i in (0, 1))
        self.assertFalse(set(a.values()) & set(b.values()))

    def test_an_app_outside_the_workers_has_its_prefixs(self):
        self.assertIn("gst-registry-setup.bin", self.caches(SHOT_RUN_PREFIX="setup")["GST_REGISTRY"])


class KWinSessionTest(unittest.TestCase):
    def session(self, scale, size=(1600, 1000)):
        iso = tempfile.mkdtemp(dir=_WORK.name)
        argv = driver.kwin_session(iso, size, scale, 'exec "/app"')
        with open(os.path.join(iso, "config", "kwinoutputconfig.json")) as f:
            config = json.load(f)
        with open(os.path.join(iso, "launch.sh")) as f:
            launcher = f.read()
        return argv, config, launcher

    def test_output_is_logical_size_at_the_scale(self):
        for scale in (1, 2):
            argv, config, _ = self.session(scale)
            opt = lambda name: argv[argv.index(name) + 1]
            # the same logical output at every scale: the window's size plus room, scaled by KWin alone
            self.assertEqual((opt("--width"), opt("--height"), opt("--scale")), ("2000", "1400", str(scale)))
            outputs = {o["name"]: o["data"] for o in config}
            out = outputs["outputs"][0]
            self.assertEqual(out["connectorName"], "Virtual-0")
            self.assertEqual(out["scale"], scale)
            self.assertEqual((out["mode"]["basic"]["width"], out["mode"]["basic"]["height"]),
                             (2000 * scale, 1400 * scale))
            self.assertEqual(outputs["setups"][0]["outputs"][0]["outputIndex"], 0)
            self.assertTrue(outputs["setups"][0]["outputs"][0]["enabled"])

    def test_app_is_not_scaled_by_qt(self):
        for scale in (1, 2):
            argv, _, launcher = self.session(scale)
            self.assertEqual(argv[-1].rsplit("/", 1)[-1], "launch.sh")
            self.assertNotIn("export QT_SCALE_FACTOR", launcher)
            unset = next(ln for ln in launcher.splitlines() if ln.startswith("unset "))
            for var in ("QT_SCALE_FACTOR", "QT_SCREEN_SCALE_FACTORS", "QT_ENABLE_HIGHDPI_SCALING"):
                self.assertIn(var, unset.split())
            self.assertIn("QT_QPA_PLATFORM=wayland", launcher)
            self.assertTrue(launcher.rstrip().endswith('exec "/app"'))
        # scale 2 differs from scale 1 only in KWin's output
        self.assertEqual(self.session(1)[2], self.session(2)[2])

    def test_output_has_room_for_the_window(self):
        argv, config, _ = self.session(2, size=(1000, 720))
        self.assertEqual((argv[argv.index("--width") + 1], argv[argv.index("--height") + 1]), ("1400", "1120"))
        self.assertEqual(config[0]["data"][0]["mode"]["basic"]["width"], 2800)


class FakeProc:
    """An app that has exited by the time a test quits it: quit()'s own quit command fails at once."""
    pid = 0
    returncode = 0

    def poll(self):
        return 0

    def wait(self, timeout=None):
        return 0


class RuntimeDirTest(unittest.TestCase):
    """KWin's and the bus's sockets are in a short folder of the session's own, whatever the work folder and the
    round name (#1012: under <work>/run/<name>, KWin's socket path grew past 107 bytes and KWin never started)."""

    # the round name that failed, at the length a session gives it (prefix, round, state, theme), and longer
    NAME = "r1-w3-fix-wide-stand-in-margins-and-large-font-year-firstplay-noart-light" * 3

    def start(self, name=NAME, hello="started"):
        work = tempfile.mkdtemp(dir=_WORK.name, prefix="a-deep-work-folder-" + "w" * 80)
        envs = []

        def cmd(app, text, timeout=20):
            return "3 127.0.0.1 9" if text.startswith("netproxy") else "ok"

        def wait_reply(app, rid, timeout=20):
            if isinstance(hello, Exception):
                raise hello
            return hello

        def fake_popen(argv, env=None, **kw):
            envs.append(env)
            return FakeProc()

        with mock.patch.object(driver, "WORK", work), \
                mock.patch.object(driver, "require_fake_sink", lambda: None), \
                mock.patch.object(driver, "kdeglobals", lambda *a: "[General]\n"), \
                mock.patch.object(driver.subprocess, "Popen", fake_popen), \
                mock.patch.object(driver.App, "wait_reply", wait_reply), \
                mock.patch.object(driver.App, "cmd", cmd), \
                mock.patch.dict(os.environ, {"SHOT_KWIN": "1"}):
            app = driver.App(name)
        return app, envs[0]

    def bus_socket(self, app):
        with open(os.path.join(app.iso, "session-bus.conf")) as f:
            return re.search(r"<listen>unix:path=([^<]+)</listen>", f.read()).group(1)

    def test_a_long_round_name_leaves_the_sockets_short(self):
        app, env = self.start()
        try:
            self.assertGreater(len(os.path.join(app.iso, "runtime", "shotwl").encode()), MAX_SOCKET_PATH)  # (as before)
            self.assertEqual(env["XDG_RUNTIME_DIR"], app.runtime)
            for sock in (kwin_input.socket_path(app.runtime), self.bus_socket(app)):
                self.assertEqual(os.path.dirname(sock), app.runtime)
                self.assertLessEqual(len(sock.encode()), MAX_SOCKET_PATH, sock)
            st = os.stat(app.runtime)
            self.assertEqual(stat.S_IMODE(st.st_mode), 0o700)
            self.assertEqual(st.st_uid, os.getuid())
        finally:
            app.quit()
        self.assertFalse(os.path.exists(app.runtime))

    def test_parallel_sessions_share_no_runtime_folder(self):
        a, _ = self.start()
        b, _ = self.start()  # (the same name: workers of two runs)
        try:
            self.assertNotEqual(a.runtime, b.runtime)
            self.assertNotEqual(self.bus_socket(a), self.bus_socket(b))
        finally:
            a.quit()
            b.quit()

    def test_a_failed_start_removes_it(self):
        made = []
        real = driver.session_runtime_dir

        def recording():
            made.append(real())
            return made[-1]

        with mock.patch.object(driver, "session_runtime_dir", recording):
            try:
                self.start(hello=TimeoutError("no reply 0"))  # (an app that never answers)
            except TimeoutError:
                # checked while the exception still holds the App: removed by the start's own cleanup, not
                # by the finalizer once the App is gone
                self.assertEqual(len(made), 1)
                self.assertFalse(os.path.exists(made[0]))
            else:
                self.fail("the start did not fail")


if __name__ == "__main__":
    unittest.main()
