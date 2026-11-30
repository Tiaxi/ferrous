#!/usr/bin/env python3
"""Unit tests of a plot's seam fact (motion_strip.plot_seams): a straight edge across the plot that shows during a
recording and goes again, where two parts of the plot show different exposures or resolutions side by side (#738),
apart from the plot's own edges: content edges, grid lines, the playhead and the crosshair, scrolling, a seek, a
cross-fade and the plot filling in.

Needs no KWin, app or shots: the recordings are synthetic. Run with
`python3 -m unittest discover -s tools/ui-capture -p 'test_*.py'`."""
import os
import shutil
import sys
import tempfile
import unittest

import numpy as np
from PIL import Image

_TMP = tempfile.mkdtemp(prefix="ui-capture-test-")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import motion_strip  # noqa: E402

PANE = (10, 40, 640, 240)  # x, y, w, h in the recording's images
AT = (0, 26)  # where those start in the window
STEP = 17.0
MARGIN = 400  # content beyond the pane either side, for scrolling


def tearDownModule():
    shutil.rmtree(_TMP)


def content(seed=0, edge=330):
    """A spectrogram-like plot wider than the pane: noise over levels that rise towards its foot (the low
    frequencies), thin transients every 90 px, a content edge (silence to music, brighter from `edge` on) and a tone
    line across."""
    rng = np.random.default_rng(seed)
    h, w = PANE[3], PANE[2] + 2 * MARGIN
    a = np.linspace(30.0, 90.0, h)[:, None] + rng.normal(0, 12, size=(h, w))
    a[:, MARGIN + edge:] += 30.0
    for x in range(7, w, 90):
        a[:, x:x + 2] += 60.0
    a[150:152, :] += 80.0
    return a


def frame(c, shift=0, playhead=None, crosshair=None, seam=None, blur=None, hseam=None, fill=None, lanes=1,
          lane_seam=None):
    """The recording's image: the plot `c` scrolled by `shift` px (its content at x moves to x + shift), its static
    overlay (grid lines, the lane bounds), a solid playhead and a dashed crosshair at their x; and a seam: from
    column `seam`[0] on brighter by `seam`[1], or blurred from `blur` on, or from row `hseam`[0] on brighter by
    `hseam`[1]; `fill`: the plot drawn left of it only, its floor beyond; `lane_seam`: (lane, x, delta)."""
    x, y, w, h = PANE
    p = c[:, MARGIN - shift:MARGIN - shift + w].copy()
    if seam:
        p[:, seam[0]:] += seam[1]
    if blur is not None:  # (a box blur 9 px across, both ways: a coarser picture's, scaled up)
        k, b = 9, p
        for ax in (0, 1):
            pad = [(0, 0), (0, 0)]
            pad[ax] = (k // 2 + 1, k // 2)
            cs = np.cumsum(np.pad(b, pad, mode="edge"), axis=ax)
            b = (np.take(cs, range(k, cs.shape[ax]), axis=ax) - np.take(cs, range(cs.shape[ax] - k), axis=ax)) / k
        p[:, blur:] = b[:, blur:]
    if hseam:
        p[hseam[0]:, :] += hseam[1]
    if lane_seam:
        i, sx, d = lane_seam
        lh = h // lanes
        p[i * lh:(i + 1) * lh, sx:] += d
    for gy in range(30, h, 60):  # grid lines
        p[gy, :] += 25.0
    for i in range(1, lanes):  # lane bounds
        p[i * (h // lanes), :] = 140.0
    if fill is not None:
        p[:, fill:] = 20.0
    if playhead is not None:
        p[:, playhead - 1:playhead + 2] = (15.0, 250.0, 15.0)
    if crosshair is not None:
        rows = np.flatnonzero(np.arange(h) % 7 < 4)
        p[rows, crosshair] = 0.65 * p[rows, crosshair] + 0.35 * 255.0
    a = np.full((PANE[1] + h + 20, PANE[0] + w + 30), 30.0)
    a[y:y + h, x:x + w] = p
    return Image.fromarray(a.clip(0, 255).astype(np.uint8)).convert("RGB")


def seams(ims, lanes=1, before=2):
    """plot_seams of frames STEP ms apart, the first `before` of them before the action."""
    times = [(k - before) * STEP for k in range(len(ims))]
    spans = [(t, t + STEP) for t in times]
    return motion_strip.plot_seams(ims, times, spans, PANE, lanes, AT)


class Seams(unittest.TestCase):
    def test_a_seam_that_shows_and_goes_is_flagged_with_its_place_length_and_frames(self):
        c = content()
        ims = ([frame(c, playhead=500)] * 3 + [frame(c, playhead=500, seam=(200, 30))] * 6
               + [frame(c, playhead=500)] * 3)
        got = seams(ims)["found"]
        self.assertEqual(len(got), 1, got)
        s = got[0]
        self.assertEqual((s["axis"], s["lane"], s["first"], s["last"], s["frames"]), ("x", 0, 3, 8, 6))
        self.assertLessEqual(abs(s["at"] - (AT[0] + PANE[0] + 200)), 2)
        self.assertGreaterEqual(s["length"], 0.9 * (PANE[3] - 6))
        self.assertEqual((s["start_ms"], s["ms"]), (17, 102))
        text = motion_strip.seam_text(dict(lanes=1, found=got))
        self.assertIn("SEAM (FAIL): vertical at x ", text)
        self.assertIn("f0003-f0008 (6 frames) from +17 ms for 102 ms", text)

    def test_a_darker_part_is_a_seam_too(self):
        c = content()
        ims = [frame(c)] * 3 + [frame(c, seam=(420, -20))] * 2 + [frame(c)] * 3
        self.assertEqual([(s["axis"], s["frames"]) for s in seams(ims)["found"]], [("x", 2)])

    def test_two_resolutions_side_by_side_are_a_seam(self):
        c = content()
        ims = [frame(c)] * 3 + [frame(c, blur=250)] * 4 + [frame(c)] * 3
        got = seams(ims)["found"]
        self.assertEqual([(s["axis"], s["frames"]) for s in got], [("x", 4)])
        self.assertLessEqual(abs(got[0]["at"] - (AT[0] + PANE[0] + 250)), 3)

    def test_a_blurred_side_as_even_as_the_floor_is_a_seam(self):
        # (a plain stretch of the plot, fine grain only: blurred, its right part is as even as a floor, but at the
        # level of what it blurs)
        c = content()
        rng = np.random.default_rng(3)
        c[:, MARGIN + 200:MARGIN + 600] = 50.0 + rng.normal(0, 6, size=(PANE[3], 400))
        ims = [frame(c)] * 3 + [frame(c, blur=400)] * 3 + [frame(c)] * 3
        self.assertEqual([(s["axis"], s["frames"]) for s in seams(ims)["found"]], [("x", 3)])

    def test_a_horizontal_seam_is_flagged_in_rows(self):
        c = content()
        ims = [frame(c)] * 3 + [frame(c, hseam=(100, 30))] * 3 + [frame(c)] * 3
        got = seams(ims)["found"]
        self.assertEqual([(s["axis"], s["frames"]) for s in got], [("y", 3)])
        self.assertLessEqual(abs(got[0]["at"] - (AT[1] + PANE[1] + 100)), 2)
        self.assertGreaterEqual(got[0]["length"], 0.9 * PANE[2])

    def test_a_seam_in_one_lane_names_that_lane(self):
        c = content()
        ims = [frame(c, lanes=2)] * 3 + [frame(c, lanes=2, lane_seam=(1, 300, 30))] * 3 + [frame(c, lanes=2)] * 3
        got = seams(ims, lanes=2)
        self.assertEqual(got["lanes"], 2)
        self.assertEqual([(s["axis"], s["lane"]) for s in got["found"]], [("x", 1)])
        self.assertIn("in lane 2", motion_strip.seam_text(got))

    def test_a_seam_in_one_of_six_lanes_names_that_lane(self):
        # (a 5.1 plot: six lanes of 40 px)
        c = content()
        ims = [frame(c, lanes=6)] * 3 + [frame(c, lanes=6, lane_seam=(4, 300, 30))] * 3 + [frame(c, lanes=6)] * 3
        got = seams(ims, lanes=6)
        self.assertEqual([(s["axis"], s["lane"], s["frames"]) for s in got["found"]], [("x", 4, 3)])
        hs = [frame(c, lanes=6)] * 3 + [frame(c, lanes=6, hseam=(100, 30))] * 3 + [frame(c, lanes=6)] * 3
        got = seams(hs, lanes=6)["found"]  # (row 100: inside lane 3, rows 80 to 120)
        self.assertEqual([(s["axis"], s["lane"], s["frames"]) for s in got], [("y", 2, 3)])
        self.assertLessEqual(abs(got[0]["at"] - (AT[1] + PANE[1] + 100)), 2)

    def test_a_split_of_plain_content_is_a_seam_though_both_sides_are_even(self):
        # (a plot's plain stretch, its right half a brighter level for three frames: both sides as even as a floor)
        c = content()
        c[:, MARGIN + 200:MARGIN + 600] = 45.0
        ims = [frame(c)] * 3 + [frame(c, seam=(400, 25))] * 3 + [frame(c)] * 3
        self.assertEqual([(s["axis"], s["frames"]) for s in seams(ims)["found"]], [("x", 3)])

    def test_a_seam_still_there_at_the_end_is_the_plots_own(self):
        c = content()
        ims = [frame(c)] * 3 + [frame(c, seam=(200, 30))] * 5
        self.assertEqual(seams(ims)["found"], [])

    def test_frames_without_a_seam_are_clean(self):
        c = content()
        got = seams([frame(c)] * 8)
        self.assertEqual(got["found"], [])
        self.assertEqual(motion_strip.seam_text(got), "A seam in the plot (a straight edge across it that shows and "
                                                      "goes again): none")

    def test_the_plots_own_edges_a_moving_playhead_and_the_crosshair_are_none(self):
        c = content()  # (its content edge, transients, tone line and grid lines throughout)
        ims = [frame(c, playhead=100 + 9 * k, crosshair=320 if 3 <= k < 8 else None, lanes=2) for k in range(12)]
        self.assertEqual(seams(ims, lanes=2)["found"], [])

    def test_a_playhead_beside_a_content_edge_is_none(self):
        c = content()
        ims = [frame(c, playhead=330 + 6 + k, crosshair=326) for k in range(10)]
        self.assertEqual(seams(ims)["found"], [])

    def test_a_content_edge_beside_data_being_drawn_is_none(self):
        # (the plot's content edge at 330 throughout, new columns of data drawn beside it in every frame: neither
        # settled frame shows them, but the edge is where it was)
        c, rng = content(), np.random.default_rng(7)
        ims = []
        for k in range(10):
            c = c.copy()
            c[:, MARGIN + 336:MARGIN + 380] = (np.linspace(30.0, 90.0, PANE[3])[:, None] + 30.0
                                               + rng.normal(0, 12, size=(PANE[3], 44)))
            ims.append(frame(c))
        self.assertEqual(seams(ims)["found"], [])

    def test_content_that_scrolls_and_jumps_on_a_seek_is_none(self):
        c = content()
        shifts = [0, 2, 4, 150, 152, 154, 156, 158, 160, 162]  # (playback, then a seek 146 px on)
        self.assertEqual(seams([frame(c, shift=s, playhead=500) for s in shifts])["found"], [])

    def test_content_panned_further_than_a_step_a_frame_is_none(self):
        c = content()
        shifts = [0, 0, 0, 25, 50, 75, 100, 125, 150, 150]  # (a pan's animation: its content edge 25 px a frame)
        self.assertEqual(seams([frame(c, shift=s) for s in shifts])["found"], [])

    def test_a_scrolling_content_edge_that_wavers_around_the_span_limit_is_none(self):
        # (#889: the rolling view's track start, mid-fade: the edge scrolls left a whole px a frame, steps in 76 % of
        # the bands for one frame, then 62 % for two, then 97 % to the end. The fade's frames sit half a px off the
        # settled ones, so no blend of the settled frames shows them. Its dip under SEAM_SPAN breaks no plot edge;
        # one that all but goes (38 %) leaves the frame that rose over the limit new, a seam)
        h, w = PANE[3], PANE[2] + 2 * MARGIN
        rows = lambda seed: np.linspace(40.0, 80.0, h)[:, None] + np.random.default_rng(seed).normal(0, 10, (h, w))
        before, after = rows(12), rows(11)

        def wavering(dip):
            ims = [frame(before)] * 2
            for k, share in enumerate([0.73, dip, dip] + [0.95] * 8):
                c = after.copy()
                c[:int(share * h), MARGIN + 400:] += 30.0
                if k < 3:
                    c[:, :-1] = (c[:, :-1] + c[:, 1:]) / 2
                ims.append(frame(c, shift=-k))
            return seams(ims)["found"]
        self.assertEqual(wavering(0.62), [])
        got = wavering(0.38)
        self.assertEqual([(s["axis"], s["first"], s["frames"]) for s in got], [("x", 2, 1)])
        self.assertLessEqual(abs(got[0]["at"] - (AT[0] + PANE[0] + 400)), 2)

    def test_a_weak_edge_between_a_plot_edge_and_a_seam_hands_the_seam_no_ownership(self):
        # (the plot's edge at 400 in the settled frames; between them a weak edge, 62 % of the bands, 7 px off, then
        # for three frames a step 14 px off: a seam, though each is within SEAM_MOVE of the one before)
        h, w = PANE[3], PANE[2] + 2 * MARGIN
        base = np.linspace(40.0, 80.0, h)[:, None] + np.random.default_rng(13).normal(0, 10, (h, w))
        for x in (40, 120, 200, 280, 520, 600):  # (transients that stay put: the plot is not scrolling)
            base[:, MARGIN + x:MARGIN + x + 2] += 60.0

        def step(x, share=1.0):
            c = base.copy()
            c[:int(share * h), MARGIN + x:] += 30.0
            return frame(c)
        ims = [step(400)] * 2 + [step(407, 0.62)] + [step(414)] * 3 + [step(400)] * 3
        got = seams(ims)["found"]
        self.assertEqual([(s["axis"], s["first"], s["frames"]) for s in got], [("x", 3, 3)])
        self.assertLessEqual(abs(got[0]["at"] - (AT[0] + PANE[0] + 414)), 2)

    def test_a_cross_fade_between_two_plots_is_none(self):
        a, b = content(0, edge=330), content(5, edge=150)
        fa, fb = (np.asarray(frame(v), dtype=np.float32) for v in (a, b))
        mix = lambda t: Image.fromarray((fa * (1 - t) + fb * t).astype(np.uint8))
        ims = [mix(0.0)] * 3 + [mix(t) for t in (0.2, 0.4, 0.6, 0.8)] + [mix(1.0)] * 3
        self.assertEqual(seams(ims)["found"], [])

    def test_the_plot_filling_in_is_none(self):
        c = content()
        ims = [frame(c, fill=0)] * 2 + [frame(c, fill=f) for f in (90, 210, 330, 450, 570)] + [frame(c)] * 3
        self.assertEqual(seams(ims)["found"], [])

    def test_a_recording_without_frames_after_the_action_is_not_read(self):
        c = content()
        self.assertEqual(seams([frame(c), frame(c, seam=(200, 30))], before=2)["found"], [])


class InARecording(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # (pack reads the round's folders from the environment as it loads, and states the app's: so not while the
        # test modules load)
        os.environ.setdefault("SHOT_WORK", os.path.join(_TMP, "work"))
        os.environ.setdefault("SHOT_OUT", os.path.join(_TMP, "unused", "shots"))
        os.environ.setdefault("SHOT_APP", os.path.join(_TMP, "no-app"))
        import pack
        import states
        cls.pack = pack
        cls.states = states

    def measured(self, ims):
        d = tempfile.mkdtemp(dir=_TMP)
        with open(os.path.join(d, "opacity.tsv"), "w") as f:
            f.write("#t0\t1000\n")
        meta = dict(name="zoom", theme="dark", desc="a zoom", crop=[*AT, *ims[0].size], scale=1,
                    items=dict(spectrogramPane=[PANE[0] + AT[0], PANE[1] + AT[1], PANE[2], PANE[3]]))
        frames = [dict(t=1000 + STEP * (k - 2), i=k, file=f"f{k:04d}.png") for k in range(len(ims))]
        return motion_strip.measure(frames, ims, 1000.0, PANE, [0, len(ims) - 1], meta, d,
                                    focus=dict(seam="spectrogramPane"))

    def test_the_fact_leads_the_caption_the_facts_and_the_metrics_table(self):
        c = content()
        flagged = self.measured([frame(c)] * 3 + [frame(c, seam=(200, 30))] * 4 + [frame(c)] * 3)[0]
        clean = self.measured([frame(c, playhead=100 + 9 * k) for k in range(8)])[0]
        self.assertEqual(len(flagged["seam"]["found"]), 1)
        self.assertEqual(clean["seam"]["found"], [])
        cap = motion_strip.caption(flagged, [], False)
        self.assertTrue(cap.startswith("A seam in the plot (a straight edge across it that shows and goes again): "
                                       "SEAM (FAIL): vertical at x "))
        self.assertTrue(self.pack.strip_facts(flagged).startswith("A seam in the plot"))
        self.assertIn("SEAM (FAIL)", self.pack.strip_facts(flagged))
        self.assertIn("goes again): none", self.pack.strip_facts(clean))

        strips = [dict(name=n, theme="dark", file=n + ".png", metrics=m) for n, m in (("a", flagged), ("b", clean))]
        unchecked = dict(clean)
        del unchecked["seam"]
        strips.append(dict(name="c", theme="dark", file="c.png", metrics=unchecked))
        rd = tempfile.mkdtemp(dir=_TMP)
        self.pack.write_motion_metrics(rd, strips)
        with open(os.path.join(rd, "MOTION-METRICS.md")) as f:
            table = [ln for ln in f.read().split("\n") if ln.startswith("|")]
        self.assertEqual({ln.count("|") for ln in table}, {table[0].count("|")})
        col = [c_.strip() for c_ in table[0].split("|")].index("seam")
        cells = [[c_.strip() for c_ in ln.split("|")][col] for ln in table[2:]]
        self.assertRegex(cells[0], r"^SEAM vertical at x \d+, \d+ px, 4 frames from \+\d+ ms for 68 ms$")
        self.assertEqual(cells[1:], ["none", "—"])

    def test_the_plots_zoom_pan_and_mode_switch_recordings_are_checked(self):
        names = {r[2] for r in self.states.STATES}
        checked = {n for n, fo in self.states.MOTION_FOCUS.items() if fo.get("seam")}
        self.assertLessEqual(checked, names)
        self.assertLessEqual({"spectrogram-zoom", "zoom-reset-lane", "vi-pan-spectrogram", "mode-switch-lane"},
                             checked)
        # (the facts they had keep)
        self.assertEqual(self.states.MOTION_FOCUS["spectrogram-zoom"]["presence"], "spectrogramPane")
        self.assertEqual(self.states.MOTION_FOCUS["vi-pan-waveform"]["lanes"], "spectrogramPane")


if __name__ == "__main__":
    unittest.main()
