#!/usr/bin/env python3
"""Unit tests of the harness's network block (#785): every app it starts runs behind a proxy that refuses every
request, set before any state runs, and the failed iTunes search (states.m_itunesfail) still checks it.

Self-contained: a temporary work folder, no KWin, no app, no network. Run with
  python3 -m unittest discover -s tools/ui-capture -p 'test_*.py'
"""
import os
import re
import shutil
import sys
import tempfile
import unittest
from unittest import mock

_TMP = tempfile.mkdtemp(prefix="ui-capture-test-")
# (before the harness's modules load: shotlib and driver read these when imported)
os.environ.setdefault("SHOT_WORK", os.path.join(_TMP, "work"))
os.environ.setdefault("SHOT_OUT", os.path.join(_TMP, "unused", "shots"))
os.environ.setdefault("SHOT_APP", os.path.join(_TMP, "no-app"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import driver  # noqa: E402
import states  # noqa: E402

REFUSED = "3 127.0.0.1 9"  # the probe's netproxy reply: QNetworkProxy::HttpProxy, its host and port


def tearDownModule():
    shutil.rmtree(_TMP)


class FakeProc:
    pid = 0
    returncode = 0

    def poll(self):
        return None

    def wait(self, timeout=None):
        return 0


class OfflineEnvTest(unittest.TestCase):
    def test_every_proxy_variable_is_the_refusing_proxy(self):
        env = driver.offline_env({"PATH": "/bin", "https_proxy": "http://proxy.example:3128"})
        for k in driver.PROXY_VARS:
            self.assertEqual(env[k], "http://127.0.0.1:9", k)
        self.assertEqual(env["PATH"], "/bin")

    def test_no_host_is_exempt(self):
        env = driver.offline_env({"no_proxy": "*", "NO_PROXY": "example.org"})
        self.assertFalse(set(driver.NO_PROXY_VARS) & set(env))


class AppStartTest(unittest.TestCase):
    """driver.App as a session starts it: the probe's hello, then the proxy, before the app is handed to a state."""

    def start(self, netproxy_reply=REFUSED, sent=None, **app_kw):
        work = tempfile.mkdtemp(dir=_TMP)
        sent, popen = ([] if sent is None else sent), []

        def cmd(app, text, timeout=20):
            sent.append(text)
            return netproxy_reply if text.startswith("netproxy") else "ok"

        def fake_popen(argv, env=None, **kw):
            popen.append(env)
            return FakeProc()

        with mock.patch.object(driver, "WORK", work), \
                mock.patch.object(driver, "require_fake_sink", lambda: None), \
                mock.patch.object(driver, "kdeglobals", lambda *a: "[General]\n"), \
                mock.patch.object(driver.subprocess, "Popen", fake_popen), \
                mock.patch.object(driver.App, "wait_reply", lambda app, rid, timeout=20: "started"), \
                mock.patch.object(driver.App, "cmd", cmd), \
                mock.patch.dict(os.environ, {"https_proxy": "", "no_proxy": "*"}):
            os.environ.pop("SHOT_KWIN", None)
            app = driver.App("offline-test", **app_kw)
        app.fifo.close()
        app.log.close()
        return app, sent, popen[0]

    def test_the_first_command_sets_the_refusing_proxy(self):
        _, sent, _ = self.start()
        self.assertEqual(sent, ["netproxy 127.0.0.1 9"])

    def test_the_apps_environment_sends_every_request_to_it(self):
        _, _, env = self.start(extra_env={"HTTPS_PROXY": "http://proxy.example:3128"})
        for k in driver.PROXY_VARS:
            self.assertEqual(env[k], "http://127.0.0.1:9", k)
        self.assertFalse(set(driver.NO_PROXY_VARS) & set(env))

    def test_an_app_without_the_proxy_is_stopped_loudly(self):
        for reply in ("2  0", "3 127.0.0.1 8", "unknown command"):
            with self.subTest(reply=reply):
                sent = []
                with self.assertRaisesRegex(RuntimeError, "could leave the machine"):
                    self.start(netproxy_reply=reply, sent=sent)
                self.assertEqual(sent, ["netproxy 127.0.0.1 9", "quit"])  # (quit at once: no state runs)


class ItunesStandInTest(unittest.TestCase):
    """The iTunes stand-in (states.FAKE_ITUNES) answers everything the dialog asks its bridge: the real search that
    opening the dialog starts fails at once behind the refusing proxy, and showed through as "Couldn't search
    iTunes" in the shots of an empty result."""
    DIALOG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "ui", "qml", "dialogs",
                          "ItunesArtworkDialog.qml")

    def test_every_itunes_name_the_dialog_reads_is_the_stand_ins(self):
        with open(self.DIALOG, encoding="utf-8") as f:
            read = set(re.findall(r"uiBridge\.(\w*[Ii]tunes\w*)", f.read()))
        stand_in = set(re.findall(r"(\w+):", states.FAKE_ITUNES.split("var o={", 1)[1].split("};", 1)[0]))
        self.assertIn("itunesArtworkFailed", read)
        self.assertEqual(read - stand_in, set())

    def test_only_the_error_state_shows_a_failed_search(self):
        for arg, failed in (("empty", False), ("searching", False), ("results", False), ("loading", False),
                            ("error", True)):
            with self.subTest(arg=arg):
                s = mock.Mock()
                with mock.patch.object(states, "itunes_status", lambda kind, n=5: f"{kind} text: detail"), \
                        mock.patch.object(states, "itunes_rows", lambda *a, **kw: [{}] * 5):
                    states.m_itunes(mock.Mock(s=s), arg)
                no_error = s.ev.call_args[0][0].endswith(", '')")  # (the stand-in's last argument: its error text)
                self.assertEqual(no_error, not failed)


class ItunesFailTest(unittest.TestCase):
    """m_itunesfail in a session that already runs behind the proxy: it sets it again, checks it, then searches."""

    def run_macro(self, netproxy_reply=REFUSED, fails=True, calls=None):
        calls, facts = ([] if calls is None else calls), []
        s = mock.Mock(tag="dark", suffix="dark")
        s.cmd.side_effect = lambda c, timeout=20: calls.append(("cmd", c)) or netproxy_reply
        s.ev.side_effect = lambda js: calls.append(("ev", js)) or (
            '["iTunes search failed: Proxy connection refused", "Proxy connection refused"]'
            if js.startswith("JSON.stringify") else True)
        s.a.wait_for.side_effect = lambda *a, **kw: fails
        r = mock.Mock(s=s)
        with mock.patch.object(states, "_fact", lambda r, key, text, **d: facts.append((key, text))), \
                mock.patch.object(states.time, "sleep", lambda t: None):
            states.m_itunesfail(r, "")
        return calls, facts

    def test_the_search_runs_only_after_the_proxy_is_checked(self):
        calls, facts = self.run_macro()
        self.assertEqual(calls[0], ("cmd", "netproxy 127.0.0.1 9"))
        self.assertIn("searchCurrentTrackArtworkSuggestions", calls[1][1])
        self.assertEqual([k for k, _ in facts], ["itunes-failed-dark"])
        self.assertIn("Proxy connection refused", facts[0][1])

    def test_no_search_without_the_proxy(self):
        calls = []
        with self.assertRaisesRegex(RuntimeError, "no search was started"):
            self.run_macro(netproxy_reply="2  0", calls=calls)
        self.assertEqual(calls, [("cmd", "netproxy 127.0.0.1 9")])

    def test_a_search_that_does_not_fail_is_loud(self):
        with self.assertRaisesRegex(RuntimeError, "did not fail"):
            self.run_macro(fails=False)


if __name__ == "__main__":
    unittest.main()
