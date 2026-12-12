#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write a GitHub release body from the tagged AppStream entry and collected assets."""

import argparse
from pathlib import Path
from urllib.parse import quote
import xml.etree.ElementTree as ET


METAINFO = Path(__file__).resolve().parents[1] / "ui/io.github.tiaxi.ferrous.metainfo.xml"


def highlights(release):
    """Render the paragraphs and lists used in the original AppStream description."""
    def text(node):
        return " ".join("".join(node.itertext()).split())

    blocks = []
    for node in release.findall("description/*"):
        if node.tag == "p":
            blocks.append(text(node))
        elif node.tag in ("ul", "ol"):
            marker = "-" if node.tag == "ul" else "1."
            blocks.append("\n".join(f"{marker} {text(item)}" for item in node.findall("li")))
    return "\n\n".join(blocks).strip()


def release_notes(repository, tag, assets):
    releases = ET.parse(METAINFO).findall("./releases/release")
    if not releases or tag != "v" + releases[0].attrib["version"]:
        raise ValueError(f"{tag} does not match the newest AppStream release")

    # Use the actual upload names, including the RPM release and architecture.
    def download(pattern):
        files = list(assets.glob(pattern))
        if len(files) != 1 or not files[0].is_file():
            raise ValueError(f"expected exactly one {pattern} file in {assets}")
        return f"{repository}/releases/download/{tag}/{quote(files[0].name)}"

    guide = f"{repository}/blob/{tag}/docs/INSTALL.md#prebuilt-packages"
    sections = [
        "## Download for Linux (x86_64)",
        f"**[Fedora RPM]({download('*.rpm')})** · **[Flatpak]({download('*.flatpak')})**",
        "Choose the Fedora RPM for Last.fm scrobbling. The Flatpak ships without it.",
        f"[Installation guide]({guide}) · [SHA256SUMS]({download('SHA256SUMS')})",
    ]

    # bump-version.sh creates an empty release until the author adds a description.
    notes = highlights(releases[0])
    if notes:
        sections.extend(["## What’s new", notes])

    if len(releases) > 1:
        previous = releases[1].attrib["version"]
        sections.append(f"[Full changelog]({repository}/compare/v{previous}...{tag})")
    else:
        sections.append(f"[Full history]({repository}/commits/{tag})")
    return "\n\n".join(sections)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("repository", help="repository URL, e.g. https://github.com/Tiaxi/ferrous")
    parser.add_argument("tag", help="release tag, e.g. v1.2.3")
    parser.add_argument("assets", type=Path, help="directory produced by collect-release-assets.sh")
    args = parser.parse_args()
    try:
        print(release_notes(args.repository.rstrip("/"), args.tag, args.assets))
    except (OSError, ET.ParseError, KeyError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
