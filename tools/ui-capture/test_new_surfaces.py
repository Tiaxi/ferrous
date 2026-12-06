#!/usr/bin/env python3
"""Unit tests of the states and packs of the surfaces added since 0.4.0 (focus.NEW_SURFACES): the scopes' list, what
each pack holds, the wait for a Configure page to be made and laid out, the Properties and library-row macros, and
the ReplayGain fixtures. Needs no KWin or app; the fixture test runs ffmpeg when there is one.

    python3 -m unittest discover -s tools/ui-capture -p 'test_*.py'
"""
import json
import os
import shutil
import subprocess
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

import focus  # noqa: E402
import make_replaygain_fixtures as rg  # noqa: E402
import pack  # noqa: E402
import runner  # noqa: E402
import states  # noqa: E402


def tearDownModule():
    shutil.rmtree(_TMP)


def cells(rows):
    for c in rows:
        if isinstance(c, list):
            yield from cells(c)
        else:
            yield c


def tiles(scope):
    """Every shot tile of a scope's sheets: (area, state, crop, theme, variant)."""
    sc = focus.SCOPES[scope]
    for _nm, _title, theme, rows in sc["sheets"]:
        for c in cells(rows):
            if isinstance(c, dict):
                continue
            opts = c[4] if len(c) > 4 else {}
            yield c[0], c[1], c[2], opts.get("theme", theme), opts.get("variant", ""), opts


class NewSurfacesList(unittest.TestCase):
    def test_new_surfaces_stands_for_the_four_scopes_in_one_run(self):
        self.assertEqual(focus.resolve("new-surfaces"),
                         ["search-palettes", "properties", "configure-playback", "queue-marks"])
        self.assertEqual(focus.NEW_SURFACES, focus.resolve("new-surfaces"))

    def test_it_mixes_with_other_names(self):
        self.assertEqual(focus.resolve("dialogs,new-surfaces,properties"),
                         ["dialogs", "search-palettes", "properties", "configure-playback", "queue-marks"])

    def test_their_sessions_are_the_new_ones_and_those_they_reuse(self):
        new = {"palettes", "properties", "replaygain", "marks", "surfaces-24", "surfaces-narrow"}
        used = set(focus.sessions_of(focus.NEW_SURFACES))
        self.assertLessEqual(new, used)
        self.assertLessEqual(used - new, {"menus"} | {s for s, *_ in __import__("chrome").SESSIONS})


class NewSurfacePacks(unittest.TestCase):
    def test_each_stays_within_the_cap(self):
        for nm in focus.NEW_SURFACES:
            with self.subTest(scope=nm):
                self.assertLessEqual(len(focus.SCOPES[nm]["images"]), pack.FOCUS_MAX_IMAGES)

    def test_each_has_the_whole_window_at_rest_in_both_themes_at_24_pt_and_where_the_window_is_narrow(self):
        """The rules of the last climb: the whole window at 1600x1000 and 10 pt, and at 24 pt, in dark and light;
        1000x720 where width matters (Properties is a window of its own, the same size in every main window)."""
        for nm in focus.NEW_SURFACES:
            whole = [(th, var) for _a, _s, crop, th, var, _o in tiles(nm) if crop is None]
            with self.subTest(scope=nm):
                self.assertIn("dark", {th for th, var in whole if var == ""})
                self.assertIn("light", {th for th, var in whole if var == ""})
                self.assertTrue(any("font24" in var for _th, var in whole))
                if nm != "properties":
                    self.assertTrue(any(var == "1000x720" for _th, var in whole))

    def test_a_transient_state_is_shown_in_the_whole_window_too(self):
        hovered = {"search-palettes": "queue-help-hover", "queue-marks": "marks-hover",
                   "configure-playback": "replaygain-auto-shuffle-tooltip"}
        for nm, st in hovered.items():
            with self.subTest(scope=nm):
                self.assertIn((st, None), {(s, crop) for _a, s, crop, *_ in tiles(nm)})

    def test_every_tile_is_a_line_of_the_state_table(self):
        shot = {(a, s) for _sess, a, s, *_ in states.STATES}
        for nm in focus.NEW_SURFACES:
            for a, s, *_ in tiles(nm):
                with self.subTest(scope=nm, tile=s):
                    self.assertIn((a, s), shot)

    def test_no_pack_text_grades_or_sets_targets(self):
        words = ("score", "grade", "target", "exit criteri", "pass mark")
        for nm in focus.NEW_SURFACES:
            sc = focus.SCOPES[nm]
            text = json.dumps([sc["title"], sc["sheets"], sc["images"], sc.get("notes", [])]).lower()
            for w in words:
                with self.subTest(scope=nm, word=w):
                    self.assertNotIn(w, text)

    def test_the_properties_and_playback_dialog_shots_are_checked_to_be_of_their_window(self):
        for _sess, area, st, *_ in states.STATES:
            if area == "dialog" and (st.startswith("properties-") or st.startswith("preferences-playback-")):
                with self.subTest(state=st):
                    self.assertIn(st, states.DIALOG_EXPECT)


class OnlyRuns(unittest.TestCase):
    """`--only AREA` runs a session's setup lines and that area's lines alone (runner.in_only), so what a shot needs
    from before it is done in setup lines or in lines of its own area."""

    @staticmethod
    def steps_before(session, only, state):
        out = []
        for sess, area, st, steps, _d in states.STATES:
            if sess != session:
                continue
            if st == state:
                return " | ".join(out)
            if st.startswith("_") or runner.in_only(sess, area, st, {only}):
                out.append(steps)
        raise LookupError(state)

    def test_only_dialog_opens_the_library_before_a_tracks_properties(self):
        self.assertIn("macro librow album|Afterimage", self.steps_before("properties", "dialog", "properties-track"))

    def test_only_dialog_sets_album_gain_before_configure_shows_it(self):
        for sess in ("replaygain", "surfaces-24"):
            with self.subTest(session=sess):
                before = self.steps_before(sess, "dialog", "preferences-playback-album")
                self.assertEqual(before.rsplit("setReplayGainMode(", 1)[1][:2], "2)")  # (the last mode set)

    def test_only_search_keeps_find_in_queue_open_to_its_no_results(self):
        before = self.steps_before("palettes", "search", "queue-no-results")
        self.assertNotIn("esc", before.rpartition(states._QS_OPEN)[2])

    def test_only_menu_or_main_still_open_find_in_queue_and_mark_two_results(self):
        for only, state in (("menu", "context-queue-search-result"), ("main", "queue-marked-from-search")):
            with self.subTest(only=only):
                before = self.steps_before("palettes", only, state)
                self.assertIn("queueSearchDialog.openPalette()", before)
                self.assertIn("togglePlayNext([23]);b.togglePlayNext([20])", before)  # (both, in their order)

    def test_only_one_area_still_sets_up_the_marks_shuffle_and_lock(self):
        self.assertIn("togglePlayNext", self.steps_before("marks", "main", "marks-shuffle"))
        self.assertIn("setShuffleEnabled(true)", self.steps_before("marks", "queue", "marks-playing-row"))
        self.assertIn("lockPanesAction.trigger()", self.steps_before("marks", "main", "seam-pressed-locked"))


class FakeSession:
    """A session whose evaluations answer from a list, the last one again once it runs out."""

    def __init__(self, answers):
        self.answers = list(answers)
        self.asked = []

    def ev(self, js):
        self.asked.append(js)
        return self.answers.pop(0) if len(self.answers) > 1 else self.answers[0]


class Fake:
    def __init__(self, answers):
        self.s = FakeSession(answers)


class ConfigurePageWait(unittest.TestCase):
    def test_it_waits_for_the_page_to_be_made_and_its_sizes_to_hold_still(self):
        r = Fake(["page 3 not made", "page 3 not laid out", "ok 882x700 680x400", "ok 882x779 680x420",
                  "ok 882x779 680x420", "ok 882x779 680x420"])
        with mock.patch.object(states.time, "sleep"):
            states.wait_pref_page(r, 3)
        self.assertEqual(len(r.s.asked), 6)  # (the same sizes three times running)
        self.assertTrue(all(q.endswith("(3)") for q in r.s.asked))

    def test_a_page_never_made_fails_the_state(self):
        r = Fake(["page 3 not made"])
        clock = iter(range(0, 1000))
        with mock.patch.object(states.time, "sleep"), mock.patch.object(states.time, "time", lambda: next(clock)):
            with self.assertRaisesRegex(RuntimeError, "not settled: page 3 not made"):
                states.wait_pref_page(r, 3, timeout=5)

    def test_openprefs_ends_with_the_wait(self):
        r = mock.Mock()
        titles = [t for t, _ in states.PREF_PAGES]
        r.s.ev.side_effect = [json.dumps(titles), True, titles.index("Playback")]
        with mock.patch.object(states, "wait_pref_page") as wait:
            states.m_openprefs(r, "Playback")
        wait.assert_called_once_with(r, titles.index("Playback"))

    def test_the_pages_without_a_source_are_the_dialogs(self):
        with mock.patch.dict(os.environ, {"SHOT_SRC": ""}):
            got = [t for t, _ in states._pref_pages()]
        src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
        with mock.patch.dict(os.environ, {"SHOT_SRC": src}):
            self.assertEqual(got, [t for t, _ in states._pref_pages()])


class PropertiesMacros(unittest.TestCase):
    def test_a_library_row_is_found_by_its_type_and_title_with_the_title_quoted(self):
        js = states._lib_row_js('track|Say "When"', "return 'ok'")
        self.assertIn('("track","Say \\"When\\"")', js)

    def test_a_row_not_drawn_fails_the_state_with_the_rows_that_are(self):
        r = mock.Mock()
        r.s.ev.return_value = "no root row Fixtures (rows: artist Aster Vale)"
        with self.assertRaisesRegex(LookupError, "rows: artist Aster Vale"):
            states.m_props(r, "lib root|Fixtures")
        with self.assertRaisesRegex(LookupError, "rows: artist Aster Vale"):
            states.m_librow(r, "root|Fixtures")

    def test_properties_must_open_with_what_it_shows(self):
        r = mock.Mock()
        r.s.ev.return_value = "ok"
        r.s.a.wait_for.return_value = False
        with self.assertRaisesRegex(RuntimeError, "did not open"):
            states.m_props(r, "queue last")
        self.assertIn("root.uiBridge.queueLength-1", r.s.ev.call_args[0][0])

    def test_the_macros_are_registered(self):
        self.assertIs(states.MACROS["props"], states.m_props)
        self.assertIs(states.MACROS["librow"], states.m_librow)


class ReplayGainFixtures(unittest.TestCase):
    def test_the_tracks_cover_each_gain_case(self):
        gains = [t[5] for t in rg.TRACKS]
        both = [g for g in gains if "REPLAYGAIN_TRACK_GAIN" in g and "REPLAYGAIN_ALBUM_GAIN" in g]
        self.assertGreaterEqual(len(both), 2)
        self.assertNotEqual(both[0]["REPLAYGAIN_TRACK_GAIN"], both[0]["REPLAYGAIN_ALBUM_GAIN"])
        self.assertIn({"REPLAYGAIN_TRACK_GAIN", "REPLAYGAIN_TRACK_PEAK"}, [set(g) for g in gains])  # a track gain alone
        self.assertIn({}, gains)  # no tags
        self.assertTrue(any(g.get("REPLAYGAIN_TRACK_GAIN", "").startswith("+") for g in gains))  # one to limit
        self.assertGreater(len(rg.path_of("/r", 4)), 150)  # the long path

    def test_a_folder_it_did_not_make_is_left_alone(self):
        root = os.path.join(_TMP, "not-generated")
        os.makedirs(root)
        with open(os.path.join(root, "keep.txt"), "w") as f:
            f.write("kept")
        with mock.patch.object(subprocess, "run") as run, self.assertRaises(SystemExit):
            rg.make(root, duration=1)
        run.assert_not_called()
        self.assertEqual(os.listdir(root), ["keep.txt"])
        self.assertEqual([n for n in os.listdir(_TMP) if n.startswith(".not-generated")], [])

    def test_a_failed_run_leaves_no_staging_folder_and_no_set(self):
        root = os.path.join(_TMP, "failing")
        with mock.patch.object(subprocess, "run", side_effect=subprocess.CalledProcessError(1, "ffmpeg")):
            with self.assertRaises(subprocess.CalledProcessError):
                rg.make(root, duration=1)
        self.assertFalse(os.path.exists(root))
        self.assertEqual([n for n in os.listdir(_TMP) if n.startswith(".failing")], [])

    def test_the_states_play_the_generated_files(self):
        self.assertEqual(states.RG, [rg.path_of(states.RG_DIR, i) for i in range(len(rg.TRACKS))])

    @unittest.skipUnless(shutil.which("ffmpeg"), "no ffmpeg")
    def test_it_writes_the_tags_and_marks_a_whole_set(self):
        root = os.path.join(_TMP, "rg")
        rg.make(root, duration=1)
        self.assertTrue(os.path.exists(os.path.join(root, ".done")))
        self.assertFalse(os.path.exists(root + ".partial"))
        try:
            from mutagen.flac import FLAC
        except ImportError:
            self.skipTest("no mutagen")
        for i, track in enumerate(rg.TRACKS):
            tags = FLAC(rg.path_of(root, i)).tags
            for key, value in track[5].items():
                self.assertEqual(tags[key], [value])
            self.assertEqual(tags["title"], [track[2]])
        mtime = os.path.getmtime(rg.path_of(root, 0))
        with mock.patch.object(subprocess, "run") as run:
            rg.make(root, duration=1)  # (a whole set is left alone)
        run.assert_not_called()
        self.assertEqual(os.path.getmtime(rg.path_of(root, 0)), mtime)


def _edit_distance(a, b):
    row = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        prev, row[0] = row[0], i
        for j, cb in enumerate(b, 1):
            prev, row[j] = row[j], min(row[j] + 1, row[j - 1] + 1, prev + (ca != cb))
    return row[-1]


class RenameBatchTest(unittest.TestCase):
    """The Rename Files batch: five files keep their names, and each of the seven renamed gets a name that differs
    at a glance, so no row of the preview reads as a rename to the same name ("12 - Afterward.flac → 12 -
    Afterword.flac" was read as one)."""

    @staticmethod
    def new_name(index, title):
        # the app's rule, a slash and the spaces round it one space (src/tag_editor rename_target_path_for_row)
        return f"{index + 1:02d} - {' '.join(title.replace('/', ' ').split())}.flac"

    def test_five_keep_their_names_and_seven_are_renamed(self):
        kept = [name for i, (name, title) in enumerate(states.RENAME_BATCH) if name == self.new_name(i, title)]
        self.assertEqual(len(states.RENAME_BATCH), 12)
        self.assertEqual(len(kept), 5)

    def test_each_renamed_file_gets_a_name_that_differs_at_a_glance(self):
        for i, (name, title) in enumerate(states.RENAME_BATCH):
            new = self.new_name(i, title)
            if new != name:
                self.assertGreater(_edit_distance(name, new), 2, f"{name} → {new}")


if __name__ == "__main__":
    unittest.main()
