#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Require the tag editor's permission checks across both CI parts' QTest reports."""

from pathlib import Path
import sys
import xml.etree.ElementTree as ET


REQUIRED = {
    "BridgeClientTest::tagEditorShowsTheCauseOfARealFailure(read-only file)",
    "BridgeClientTest::tagEditorShowsTheCauseOfARealFailure(read-only folder)",
    "BridgeClientTest::tagEditorShowsTheCauseOfARealFailure(unreadable file)",
    "BridgeClientTest::tagEditorShowsTheCauseOfARealFailure(rename in a read-only folder)",
    "TagEditorSmokeTest::saveDetailsReadAsAReport(default font)",
    "TagEditorSmokeTest::saveDetailsReadAsAReport(24 pt)",
}


def main(reports):
    missing = REQUIRED.copy()
    errors = []
    for report in sorted(reports.glob("*/qtest/*.xml")):
        # The launcher reserves a file even for -check-areas, which exits
        # before running QTest. An empty file proves no row ran.
        if not report.stat().st_size:
            continue
        try:
            suite = ET.parse(report)
        except ET.ParseError as error:
            errors.append(f"{report}: {error}")
            continue
        for case in suite.iter("testcase"):
            row = f"{case.get('classname')}::{case.get('name')}"
            if row in REQUIRED:
                missing.discard(row)
                for child in case:
                    if child.tag in ("skipped", "failure", "error"):
                        errors.append(f"{report}: {child.tag}: {row}")

    errors.extend(f"Missing: {row}" for row in sorted(missing))
    if errors:
        sys.exit("\n".join(errors))
    print(f"All {len(REQUIRED)} tag editor permission checks passed.")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(f"Usage: {sys.argv[0]} <ui-test-reports>")
    main(Path(sys.argv[1]))
