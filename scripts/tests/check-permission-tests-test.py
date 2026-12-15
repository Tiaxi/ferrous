#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the permission check with QTest reports from two CI jobs."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CHECK = Path(__file__).resolve().parents[1] / "check-permission-tests.py"


class PermissionTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        first = self.root / "part-1/qtest"
        second = self.root / "part-2/qtest"
        first.mkdir(parents=True)
        second.mkdir(parents=True)
        (first / "areas.xml").touch()
        (first / "bridge.xml").write_text("""<testsuite name="BridgeClientTest">
          <testcase classname="BridgeClientTest" name="tagEditorShowsTheCauseOfARealFailure(read&#x002D;only file)"/>
          <testcase classname="BridgeClientTest" name="tagEditorShowsTheCauseOfARealFailure(read-only folder)"/>
          <testcase classname="BridgeClientTest" name="tagEditorShowsTheCauseOfARealFailure(unreadable file)"/>
          <testcase classname="BridgeClientTest" name="tagEditorShowsTheCauseOfARealFailure(rename in a read-only folder)"/>
        </testsuite>""")
        (first / "editor.xml").write_text("""<testsuite name="TagEditorSmokeTest">
          <testcase classname="TagEditorSmokeTest" name="saveDetailsReadAsAReport(default font)"/>
          <testcase classname="TagEditorSmokeTest" name="anotherTest"><skipped/></testcase>
        </testsuite>""")
        self.shard = second / "editor.xml"
        self.shard.write_text("""<testsuite name="TagEditorSmokeTest">
          <testcase classname="TagEditorSmokeTest" name="saveDetailsReadAsAReport(24 pt)"/>
        </testsuite>""")

    def check(self):
        return subprocess.run([sys.executable, CHECK, self.root], capture_output=True, text=True)

    def test_combines_shards_and_allows_unrelated_skips(self):
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_skipped_row_fails_even_with_no_test_failures(self):
        self.shard.write_text("""<testsuite name="TagEditorSmokeTest" failures="0" skipped="1">
          <testcase classname="TagEditorSmokeTest" name="saveDetailsReadAsAReport(24 pt)">
            <skipped message="The user may write to any folder, such as root."/>
          </testcase>
        </testsuite>""")
        result = self.check()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("skipped: TagEditorSmokeTest::saveDetailsReadAsAReport(24 pt)", result.stderr)

    def test_duplicate_does_not_replace_an_omitted_row(self):
        self.shard.write_text(self.shard.read_text().replace("24 pt", "default font"))
        result = self.check()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Missing: TagEditorSmokeTest::saveDetailsReadAsAReport(24 pt)", result.stderr)


if __name__ == "__main__":
    unittest.main()
