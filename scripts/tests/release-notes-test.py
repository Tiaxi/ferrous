#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Test release notes on a scratch tree, without GitHub or built packages."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


REPOSITORY = "https://example.org/owner/player"
TAG = "v1.2.3"


class ReleaseNotesTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        root = Path(scratch.name)
        self.script = root / "scripts/release-notes.py"
        self.script.parent.mkdir()
        shutil.copyfile(Path(__file__).resolve().parents[1] / self.script.name, self.script)
        self.metadata = root / "ui/io.github.tiaxi.ferrous.metainfo.xml"
        self.metadata.parent.mkdir()
        self.assets = root / "release assets"
        self.assets.mkdir()
        for name in ("ferrous-1.2.3-2.x86_64.rpm", "ferrous-1.2.3.flatpak", "SHA256SUMS"):
            (self.assets / name).touch()

    def render(self, releases, success=True):
        self.metadata.write_text(f"<component><releases>{releases}</releases></component>", encoding="utf-8")
        result = subprocess.run(
            [sys.executable, self.script, REPOSITORY, TAG, self.assets],
            capture_output=True, text=True, check=False,
        )
        if success:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, "")
        return result.stdout

    def test_downloads_precede_current_highlights_and_comparison(self):
        body = self.render("""
            <release version="1.2.3">
              <description>
                <p>Changes to playback
                   &amp; search.</p>
                <ul><li>Find a song</li><li>Play it next</li></ul>
              </description>
            </release>
            <release version="1.2.2"><description><p>Old news</p></description></release>
            <release version="1.2.1"/>
        """)
        start = body.index("Changes to playback & search.")
        for asset in self.assets.iterdir():
            self.assertIn(f"({REPOSITORY}/releases/download/{TAG}/{asset.name})", body[:start])
        self.assertIn(f"({REPOSITORY}/blob/{TAG}/docs/INSTALL.md#prebuilt-packages)", body[:start])
        self.assertIn("- Find a song\n- Play it next", body[start:])
        self.assertNotIn("Old news", body)
        self.assertIn(f"({REPOSITORY}/compare/v1.2.2...{TAG})", body[start:])

    def test_empty_new_release_does_not_borrow_older_notes(self):
        body = self.render("""
            <release version="1.2.3"/>
            <release version="1.2.2"><description><p>Old news</p></description></release>
        """)
        self.assertNotIn("Old news", body)
        self.assertNotIn("What’s new", body)
        self.assertIn("SHA256SUMS", body)
        self.assertIn("/compare/v1.2.2...v1.2.3", body)

    def test_first_release_links_to_history(self):
        body = self.render('<release version="1.2.3"/>')
        self.assertIn(f"({REPOSITORY}/commits/{TAG})", body)

    def test_invalid_inputs_produce_no_release_body(self):
        self.render('<release version="1.2.2"/>', success=False)
        release = '<release version="1.2.3"/>'
        (self.assets / "other.rpm").touch()
        self.render(release, success=False)
        (self.assets / "other.rpm").unlink()
        (self.assets / "SHA256SUMS").unlink()
        self.render(release, success=False)


if __name__ == "__main__":
    unittest.main()
