#!/usr/bin/env python3
"""Unit tests of chrome.py: the chrome's heights measured from a layout walk, compared with an earlier round,
written as facts and summary lines, put in every focus pack's facts, and shot by every focus capture.

Needs no KWin, app or shots. Run with `python3 -m unittest discover -s tools/ui-capture -p 'test_*.py'`."""
import json
import os
import re
import shutil
import sys
import tempfile
import unittest

_TMP = tempfile.mkdtemp(prefix="ui-capture-test-")
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import chrome  # noqa: E402

focus = focus_select = pack = shotlib = states = None


def setUpModule():
    """The harness's modules, imported as these tests start: shotlib reads SHOT_OUT when first imported, and unittest
    discover imports every test module before it runs any, so one that set it on import would set it for all."""
    global focus, focus_select, pack, shotlib, states
    os.environ.setdefault("SHOT_WORK", os.path.join(_TMP, "work"))
    os.environ.setdefault("SHOT_OUT", os.path.join(_TMP, "round", "shots"))
    os.environ.setdefault("SHOT_APP", os.path.join(_TMP, "no-app"))
    import focus
    import focus_select
    import pack
    import shotlib
    import states


def suffix(theme, kw):
    return shotlib.session_suffix(theme, kw.get("scale", 1), kw.get("size", (1600, 1000)), kw.get("suffix_extra", ""))


def item(y, h, visible=True, w=1600):
    return dict(rect=[0, y, w, h], visible=visible)


def window(menu=30, transport=80, seam=1, status=28, height=1000, menu_visible=True, extra=0):
    """A main window of a layout walk, its items stacked as Main.qml lays them out."""
    y, ch = 0, {}
    if menu is not None:
        ch["mainMenuBar"] = item(0, menu, menu_visible)
        y += menu if menu_visible else 0
    y += extra  # (e.g. the backend's error message over the transport band)
    ch["transportBar"] = item(y, transport)
    ch["transportSeam"] = item(y + transport, seam)
    panes = height - y - transport - seam - status
    ch["mainSplit"] = item(y + transport + seam, panes)
    ch["statusBar"] = item(height - status, status)
    return dict(main=True, size=[1600, height], chrome=ch, texts=[], findings=[])


class Measure(unittest.TestCase):
    def test_the_heights_and_the_room_left_for_the_panes(self):
        m = chrome.measure(window())
        self.assertEqual((m["menu"], m["transport"], m["seam"], m["status"], m["panes"], m["other"]),
                         (30, 80, 1, 28, 861, 0))
        self.assertTrue(m["menu_shown"])
        self.assertEqual(chrome.describe(m),
                         "menu bar 30, transport band 80, seam 1, status bar 28, panes 861 of 1000")

    def test_a_hidden_menu_bar_is_zero_and_said_to_be_hidden(self):
        for w in (window(menu_visible=False), window(menu=None)):  # (the Global Menu has the menus; no item at all)
            m = chrome.measure(w)
            self.assertEqual((m["menu"], m["menu_shown"], m["panes"], m["other"]), (0, False, 891, 0))
            self.assertIn("menu bar 0 (hidden)", chrome.describe(m))

    def test_room_the_chrome_does_not_account_for_is_named(self):
        m = chrome.measure(window(extra=40))
        self.assertEqual((m["panes"], m["other"]), (821, 40))
        self.assertTrue(chrome.describe(m).endswith(", other 40"))

    def test_a_walk_without_the_chrome_or_with_a_band_not_shown_fails(self):
        w = window()
        del w["chrome"]
        with self.assertRaisesRegex(ValueError, "no chrome"):
            chrome.measure(w)
        for name in ("transportBar", "transportSeam", "mainSplit", "statusBar"):
            w = window()
            w["chrome"][name]["visible"] = False
            with self.assertRaisesRegex(ValueError, f"{name} is not shown"):
                chrome.measure(w)
            del w["chrome"][name]
            with self.assertRaisesRegex(ValueError, f"{name} is missing"):
                chrome.measure(w)


class Compare(unittest.TestCase):
    def test_changes_within_the_tolerance_are_not_flagged(self):
        a = chrome.measure(window())
        self.assertEqual(chrome.compare(chrome.measure(window(transport=80 + chrome.TOLERANCE, height=1003)), a), [])

    def test_a_band_that_grows_is_flagged_with_the_panes_it_takes(self):
        a = chrome.measure(window(transport=48))
        b = chrome.measure(window(transport=80))
        self.assertEqual(chrome.compare(b, a), [("transport band", 48, 80), ("panes", 893, 861)])
        self.assertEqual(chrome.change_text(chrome.compare(b, a)),
                         "transport band 48 -> 80 (+32), panes 893 -> 861 (-32)")

    def test_a_menu_bar_hidden_since_counts_by_its_height(self):
        a, b = chrome.measure(window()), chrome.measure(window(menu_visible=False))
        self.assertEqual(chrome.compare(b, a), [("menu bar", 30, 0), ("panes", 861, 891)])


class Round(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp(dir=_TMP)

    def shoot(self, rd, session, theme="dark", layout=True, **kw):
        """The rest shot of a session as a capture leaves it: its index entry and its layout walk."""
        skw = states.SESSIONS[session]
        w, h = skw.get("size", (1600, 1000))
        file = f"main_library-idle_{suffix(theme, skw)}"
        e = dict(file=file + ".png", area="main", state="library-idle", theme=theme, scale=1, size=f"{w}x{h}",
                 window="main")
        if layout:
            e["layout"] = f"layout/{file}.json"
            os.makedirs(os.path.join(rd, "layout"), exist_ok=True)
            with open(os.path.join(rd, e["layout"]), "w") as f:
                json.dump(dict(windows=[dict(main=False, size=[300, 200], texts=[]), window(**kw)]), f)
        os.makedirs(os.path.join(rd, "index"), exist_ok=True)
        p = os.path.join(rd, "index", f"{session}_{suffix(theme, skw)}.json")
        old = []
        if os.path.exists(p):
            with open(p) as f:
                old = json.load(f)
        with open(p, "w") as f:
            json.dump(old + [dict(e, file="main_other_" + e["file"], state="other"), e], f)

    def run_round(self, rd, baseline=None):
        return chrome.run(rd, baseline)

    def test_each_session_shot_is_measured_and_the_others_said_not_shot(self):
        rd = os.path.join(self.d, "r1")
        self.shoot(rd, "main")
        self.shoot(rd, "main", "light")
        self.shoot(rd, "narrow-bigfont", transport=158, height=720)
        facts, lines = self.run_round(rd)
        self.assertEqual([(f["key"], f["theme"]) for f in facts],
                         [("chrome-main", "dark"), ("chrome-main", "light"), ("chrome-narrow-bigfont", "dark")])
        self.assertEqual(facts[2]["heights"]["transport"], 158)
        self.assertEqual(facts[2]["text"], "Chrome, least window (1000x720, 24 pt, dark): menu bar 30, transport band "
                                           "158, seam 1, status bar 28, panes 503 of 720")
        self.assertEqual(lines[1:], [
            "    default (1600x1000, 10 pt): menu bar 30, transport band 80, seam 1, status bar 28, panes 861 of 1000",
            "    narrow: not shot in this run", "    24 pt: not shot in this run",
            "    least window (1000x720, 24 pt): menu bar 30, transport band 158, seam 1, status bar 28, panes 503 of 720"])

    def test_a_theme_that_differs_gets_a_line_of_its_own(self):
        rd = os.path.join(self.d, "r1")
        self.shoot(rd, "main")
        self.shoot(rd, "main", "light", status=30)
        _, lines = self.run_round(rd)
        self.assertIn("default (1600x1000, 10 pt, light): menu bar 30, transport band 80, seam 1, status bar 30", lines[2])

    def test_a_shot_that_cannot_be_measured_is_flagged_not_fatal(self):
        rd = os.path.join(self.d, "r1")
        self.shoot(rd, "narrow", height=720)
        self.shoot(rd, "bigfont", layout=False)
        p = os.path.join(rd, "layout", f"main_library-idle_{suffix('dark', states.SESSIONS['narrow'])}.json")
        with open(p) as f:
            lj = json.load(f)
        del lj["windows"][1]["chrome"]["statusBar"]
        with open(p, "w") as f:
            json.dump(lj, f)
        facts, lines = self.run_round(rd)
        self.assertEqual([f["heights"] for f in facts], [None, None])
        self.assertIn("!!! narrow (1000x720, 10 pt): not measured (statusBar is missing)", lines)
        self.assertIn("!!! 24 pt (1600x1000, 24 pt): not measured (the shot has no layout walk)", lines)

    def test_a_round_without_an_index_has_nothing_shot(self):
        facts, lines = self.run_round(os.path.join(self.d, "none"))
        self.assertEqual(facts, [])
        self.assertEqual(lines[1:], [f"    {label}: not shot in this run" for _, label, *_ in chrome.SESSIONS])

    def test_a_comparison_flags_what_grew_since_the_earlier_round(self):
        r1, r2 = os.path.join(self.d, "r1"), os.path.join(self.d, "r2")
        self.shoot(r1, "main", transport=48)
        self.shoot(r1, "bigfont", transport=100)
        with open(os.path.join(r1, "facts.jsonl"), "w") as f:  # (as chrome.main writes them)
            for f_ in self.run_round(r1)[0]:
                f.write(json.dumps(f_) + "\n")
        self.shoot(r2, "main", transport=80)
        self.shoot(r2, "bigfont", transport=102)
        facts, lines = self.run_round(r2, r1)
        self.assertEqual(facts[0]["changes"], [("transport band", 48, 80), ("panes", 893, 861)])
        self.assertIn("CHANGED since r1: transport band 48 -> 80 (+32), panes 893 -> 861 (-32)", facts[0]["text"])
        self.assertEqual(facts[1]["changes"], [])  # (2 px: within the tolerance)
        self.assertTrue(lines[0].endswith(f"compared with r1, over {chrome.TOLERANCE} px flagged):"))
        self.assertTrue(lines[1].startswith("!!! default"))
        self.assertTrue(lines[3].startswith("    24 pt"))

    def test_an_earlier_focus_capture_is_compared_with_and_a_round_without_heights_said(self):
        r1, r2 = os.path.join(self.d, "r1"), os.path.join(self.d, "r2")
        self.shoot(r1 + "-focus", "main", transport=48)
        os.makedirs(r1)
        with open(os.path.join(r1 + "-focus", "facts.jsonl"), "w") as f:
            f.write(json.dumps(dict(key="other", theme="dark", suffix="x", text="not chrome")) + "\n")
            for f_ in self.run_round(r1 + "-focus")[0]:
                f.write(json.dumps(f_) + "\n")
        self.shoot(r2, "main")
        self.assertEqual(self.run_round(r2, r1)[0][0]["changes"][0], ("transport band", 48, 80))
        r0 = os.path.join(self.d, "r0")
        os.makedirs(r0)
        _, lines = self.run_round(r2, r0)
        self.assertEqual(lines[-1], f"    (no chrome heights in {r0} to compare with)")

    def test_a_theme_that_changed_alone_keeps_its_line(self):
        r1, r2 = os.path.join(self.d, "r1"), os.path.join(self.d, "r2")
        self.shoot(r1, "main")
        self.shoot(r1, "main", "light", transport=56)
        with open(os.path.join(r1, "facts.jsonl"), "w") as f:
            for f_ in self.run_round(r1)[0]:
                f.write(json.dumps(f_) + "\n")
        self.shoot(r2, "main")
        self.shoot(r2, "main", "light")  # (both 48 px now: the light theme's band shrank, the dark one's did not)
        facts, lines = self.run_round(r2, r1)
        self.assertEqual(facts[0]["heights"], facts[1]["heights"])
        self.assertTrue(lines[2].startswith("!!! default (1600x1000, 10 pt, light)"), lines)
        self.assertIn("CHANGED since r1: transport band 56 -> 80 (+24)", lines[2])
        self.assertIn("default, light: menu bar 30, transport band 80", chrome.facts_line(facts))

    def test_a_rest_shot_from_before_the_run_is_said_to_be_from_an_earlier_one(self):
        rd = os.path.join(self.d, "r1")
        self.shoot(rd, "main")
        self.shoot(rd, "narrow", height=720)
        old = os.path.join(rd, "layout", f"main_library-idle_{suffix('dark', states.SESSIONS['narrow'])}.json")
        t = os.path.getmtime(old)
        os.utime(old, (t - 60, t - 60))
        facts, lines = chrome.run(rd, since=t - 1)
        self.assertEqual([f_.get("earlier", False) for f_ in facts], [False, True])
        self.assertTrue(lines[2].endswith("panes 581 of 720 (shot in an earlier run of this round)"), lines)
        self.assertNotIn("earlier run", lines[1])

    def test_the_facts_line_names_each_session_once_in_the_dark_theme(self):
        rd = os.path.join(self.d, "r1")
        self.shoot(rd, "main", "light")
        self.shoot(rd, "main")
        self.shoot(rd, "narrow", height=720)
        self.shoot(rd, "narrow", "light", height=720, menu_visible=False)
        facts, _ = self.run_round(rd)
        line = chrome.facts_line(facts + [dict(key="other", theme="dark", suffix="x", text="x")])
        self.assertTrue(line.startswith("The chrome's heights at rest (logical px, `main/library-idle`"))
        self.assertIn("default (1600x1000, 10 pt): menu bar 30, transport band 80", line)
        self.assertEqual(line.count("default"), 1)  # (the light theme's are the same)
        self.assertIn("narrow, light: menu bar 0 (hidden)", line)
        self.assertIn("24 pt: not shot in this run; least window: not shot in this run.", line)

    def test_every_focus_facts_document_has_the_line_and_the_other_facts_do_not_repeat_it(self):
        rd = os.path.join(self.d, "r1")
        self.shoot(rd, "bigfont", transport=158)
        with open(os.path.join(rd, "facts.jsonl"), "w") as f:
            for f_ in self.run_round(rd)[0] + [dict(key="dlg-x", theme="dark", suffix="s", text="a dialog fact")]:
                f.write(json.dumps(f_) + "\n")
        for fact_keys in (None, ["dlg-"], []):  # CORE-FACTS.md; a scope's FOCUS-FACTS.md; a scope without facts
            pack.write_core_facts(rd, [], [], {}, out="FACTS.md", fact_keys=fact_keys)
            with open(os.path.join(rd, "FACTS.md"), encoding="utf-8") as f:
                text = f.read()
            self.assertIn("## The chrome's heights\n\n- The chrome's heights at rest", text, fact_keys)
            self.assertIn("24 pt (1600x1000, 24 pt): menu bar 30, transport band 158", text)
            self.assertEqual(text.count("transport band 158"), 1, fact_keys)
            self.assertEqual("a dialog fact" in text, fact_keys != [], fact_keys)

    def tearDown(self):
        shutil.rmtree(self.d)


class Harness(unittest.TestCase):
    def test_the_sessions_are_default_narrow_24pt_and_the_least_window(self):
        for session, _label, size, pt, _variant in chrome.SESSIONS:
            kw = states.SESSIONS[session]
            self.assertEqual((kw.get("size", (1600, 1000)), kw.get("font_pt", 10), kw.get("scale", 1),
                              kw.get("suffix_extra", "")), (size, pt, 1, "_font24" if pt == 24 else ""), session)
        self.assertEqual([s for s, *_ in chrome.SESSIONS], ["main", "narrow", "bigfont", "narrow-bigfont"])

    def test_the_rest_shot_is_each_sessions_first_line_away_from_the_window(self):
        for session, *_ in chrome.SESSIONS:
            first = next(line for line in states.STATES if line[0] == session)
            self.assertEqual(first[1:3], chrome.REST, session)
            self.assertTrue(first[3].startswith("away"), session)  # (the pointer off the window: at rest)

    def test_each_variant_picks_its_sessions_rest_shot_and_no_other(self):
        for session, *_, variant in chrome.SESSIONS:
            for other, kw in states.SESSIONS.items():
                w, h = kw.get("size", (1600, 1000))
                e = dict(area=chrome.REST[0], state=chrome.REST[1], theme=chrome.THEME, scale=kw.get("scale", 1),
                         size=f"{w}x{h}", file=f"main_library-idle_{suffix(chrome.THEME, kw)}.png")
                has_rest = any(line[0] == other and line[1:3] == chrome.REST for line in states.STATES)
                if has_rest:
                    self.assertEqual(focus_select.tile_matches(e, *chrome.REST, chrome.THEME, variant), other == session,
                                     (session, other))

    def test_the_probe_records_the_items_measured_and_the_app_names_them(self):
        with open(os.path.join(HERE, "shotprobe.cpp"), encoding="utf-8") as f:
            src = f.read()
        listed = re.search(r"kChromeItems\{([^}]*)\}", src).group(1)
        self.assertEqual(re.findall(r'"(\w+)"', listed), [n for n, _ in chrome.CHROME_ITEMS])
        with open(os.path.join(HERE, "..", "..", "ui", "qml", "Main.qml"), encoding="utf-8") as f:
            qml = f.read()
        for name, _ in chrome.CHROME_ITEMS:
            self.assertIn(f'objectName: "{name}"', qml, name)

    def test_a_partial_run_of_other_areas_shoots_the_rest_shots_too(self):
        import runner
        for session, *_ in chrome.SESSIONS:
            self.assertTrue(runner.in_only(session, *chrome.REST, ["transport"]), session)
        self.assertTrue(runner.in_only("main", "transport", "at-rest", ["transport"]))
        self.assertFalse(runner.in_only("main", "main", "playing-spectrogram-centered", ["transport"]))
        self.assertFalse(runner.in_only("empty", *chrome.REST, ["transport"]))  # (not a session measured)

    def test_every_focus_capture_shoots_the_rest_shots_in_the_dark_theme(self):
        for name in focus.SCOPES:
            ss = focus.sessions_of([name])
            self.assertLessEqual({s for s, *_ in chrome.SESSIONS}, set(ss), name)
            jobs = [(s, t) for s in ss for t in (states.SESSIONS[s].get("themes") or ("dark", "light"))]
            out, problems = focus_select.prefixes([focus.SCOPES[name]], jobs, states, suffix)
            self.assertEqual(problems, [], name)
            for session, *_ in chrome.SESSIONS:
                self.assertGreaterEqual(out.get((session, chrome.THEME), 0), 1, (name, session))
        # (a scope that reads none of them otherwise: one line each, and not the light theme)
        out, _ = focus_select.prefixes([focus.SCOPES["app-icon"]],
                                       [(s, t) for s in focus.sessions_of(["app-icon"]) for t in ("dark", "light")
                                        if s in {c for c, *_ in chrome.SESSIONS}], states, suffix)
        self.assertEqual(out, {(s, "dark"): 1 for s, *_ in chrome.SESSIONS})


def tearDownModule():
    shutil.rmtree(_TMP)


if __name__ == "__main__":
    unittest.main()
