"""Release media checks with synthetic frames. No player, KWin, encoder or network."""
import base64
import io
from pathlib import Path
import tempfile
import unittest
from unittest import mock
from xml.etree import ElementTree as ET

import numpy as np
from PIL import Image

import release_art
import release_media as media


class FrameTiming(unittest.TestCase):
    def timeline(self, seconds):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        folder = Path(tmp.name)
        lines = []
        for i, t in enumerate(seconds):
            (folder / f"{i}.png").touch()
            lines.append(f"frame\t{i}\t{(t + 1) * 1000:.3f}\t0\t{i}.png\n")
        (folder / "frames.tsv").write_text("mark\t0\tstart\n" + "".join(lines))
        with mock.patch.object(media, "FRAMES", 10):
            return [int(p.stem) for p in media.select_frames(folder, media.START - 1)]

    def test_jitter_near_half_a_frame_does_not_skip_or_repeat_refreshes(self):
        times = [(i + 0.5) / media.FPS + (-1)**i * 0.0007 for i in range(-1, 11)]
        selected = self.timeline(times)
        self.assertEqual(selected, list(range(selected[0], selected[0] + 10)))

    def test_missed_refresh_does_not_shift_the_rest_of_the_take(self):
        times = [i / media.FPS for i in range(-1, 11) if i != 3]
        frames = self.timeline(times)
        self.assertEqual(frames[4:], list(range(4, 10)))
        self.assertIn(frames[3], (frames[2], frames[4]))

    def test_incomplete_or_stalled_take_fails(self):
        for times in ([], [0.01, 0.2], [-0.01, 0.1], [-0.1, 0.21]):
            with self.subTest(times=times), self.assertRaises(RuntimeError):
                self.timeline(times)


class Scrolling(unittest.TestCase):
    def test_repeated_columns_in_a_60_fps_export_fail_even_if_other_pixels_change(self):
        rng = np.random.default_rng(42)
        canvas = rng.integers(10, 245, size=(24, 200), dtype=np.uint8)

        def scroll(rate):
            positions = np.arange(media.FPS + 1) * rate // media.FPS
            pixels = np.array([canvas[:, x:x + 96] for x in positions])
            pixels[:, :, 0] = np.arange(len(positions))[:, None]  # every frame differs
            return pixels

        media.check_scroll(scroll(media.FPS), "smooth")
        with self.assertRaisesRegex(RuntimeError, "Uneven scrolling"):
            media.check_scroll(scroll(43), "repeated")


class ReleaseFiles(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.video = self.folder / "ferrous-demo.mp4"
        self.card = self.folder / "ferrous-social.png"
        self.video.write_bytes(b"previous video")
        self.card.write_bytes(b"previous preview")

    def test_preflight_rejects_output_hidden_by_the_private_mount(self):
        with mock.patch("sys.stderr", new_callable=io.StringIO) as errors, \
                mock.patch.object(media, "preflight") as tools, self.assertRaises(SystemExit):
            media.main(["--check", "--out", "/mnt/export"])
        self.assertIn("outside /mnt", errors.getvalue())
        tools.assert_not_called()

    def test_preview_only_embeds_its_assets_and_leaves_the_movie_alone(self):
        def capture(work, preview_only):
            self.assertTrue(preview_only)
            still = work / "synthetic.png"
            Image.new("RGB", (160, 90), "blue").save(still)
            self.image = still.read_bytes()
            return still, None, None

        def inkscape(cmd, **kwargs):
            path = Path(cmd[1]).with_suffix(".png")
            Image.new("RGB", (1280, 640), "blue").save(path)

        with mock.patch.object(media, "capture", capture), mock.patch.object(release_art.subprocess, "run", inkscape):
            media.main(["--preview-only", "--out", str(self.folder)])
        self.assertEqual(self.video.read_bytes(), b"previous video")
        self.assertNotEqual(self.card.read_bytes(), b"previous preview")
        svg = self.card.with_suffix(".svg")
        self.assertNotIn(str(self.folder), svg.read_text())
        image = ET.parse(svg).find(".//{http://www.w3.org/2000/svg}image")
        href = image.get("{http://www.w3.org/1999/xlink}href")
        self.assertEqual(href, "data:image/png;base64," + base64.b64encode(self.image).decode())

    def test_failed_video_verification_leaves_all_previous_files_intact(self):
        def staged(output, dest):
            path = output / dest.name
            path.write_bytes(b"candidate")
            return [path]

        with mock.patch.object(media, "capture", return_value=(None, [1], None)), \
                mock.patch.object(media, "draw_card", lambda out, *_: staged(out, self.card)), \
                mock.patch.object(media, "encode", lambda work, out, *_: staged(out, self.video)), \
                mock.patch.object(media, "verify_video", side_effect=RuntimeError("bad take")), \
                self.assertRaisesRegex(RuntimeError, "bad take"):
            media.main(["--out", str(self.folder)])
        self.assertEqual(set(self.folder.iterdir()), {self.video, self.card})
        self.assertEqual(self.video.read_bytes(), b"previous video")
        self.assertEqual(self.card.read_bytes(), b"previous preview")
