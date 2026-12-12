"""Artwork shared by the social card and the demo. All assets are embedded in the SVGs."""
import base64
from pathlib import Path
import subprocess
from xml.etree import ElementTree as ET
from xml.sax.saxutils import escape

from PIL import Image

ICON = Path(__file__).resolve().parents[2] / "ui/assets/icons/hicolor/256x256/apps/ferrous.svg"
TITLE = "Ferrous — Music player for KDE Plasma"


def render(path, width, height, contents):
    svg = path.with_suffix(".svg")
    svg.write_text(f"""<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
    width="{width}" height="{height}" viewBox="0 0 {width} {height}">
<title>{TITLE}</title>
{contents}
</svg>""")
    subprocess.run(["inkscape", str(svg), "--export-area-page", "--export-type=png",
                    f"--export-filename={path}", "--export-png-color-mode=RGBA_8"], check=True)
    with Image.open(path) as image:
        if image.size != (width, height):
            raise RuntimeError(f"Unexpected size for {path.name}: {image.size}")
        image.verify()


def background(w, h):
    return f"""
<defs>
  <linearGradient id="bg" x2="95%" y2="100%">
    <stop stop-color="#161423"/><stop offset="1" stop-color="#0b0913"/>
  </linearGradient>
  <radialGradient id="haze">
    <stop stop-color="#6749d0" stop-opacity=".64"/><stop offset="1" stop-color="#5935cb" stop-opacity="0"/>
  </radialGradient>
  <radialGradient id="flare">
    <stop stop-color="#e25387" stop-opacity=".33"/><stop offset="1" stop-color="#b53881" stop-opacity="0"/>
  </radialGradient>
</defs>
<rect width="{w}" height="{h}" fill="url(#bg)"/>
<ellipse cx="{w*.71}" cy="{h*.36}" rx="{.6*w}" ry="{h*.94}" fill="url(#haze)"/>
<ellipse cx="{w*.88}" cy="{h*.83}" rx="{.45*w}" ry="{.74*h}" fill="url(#flare)"/>"""


def icon(x, y, size):
    # The 256 px icon's tile occupies 52 units inside the 64-unit Breeze grid.
    logo = ET.parse(ICON).getroot()
    logo.attrib.update(x=str(x), y=str(y), width=str(size), height=str(size), viewBox="6 6 52 52")
    return ET.tostring(logo, encoding="unicode")


def text(x, y, value, size, weight, tracking, color, anchor="start"):
    return (f'<text x="{x}" y="{y}" text-anchor="{anchor}" font-family="Inter" font-size="{size}" '
            f'font-weight="{weight}" letter-spacing="{tracking}" fill="{color}">{escape(value)}</text>')


def draw_card(folder, still):
    with Image.open(still) as image:
        if image.width * 9 != image.height * 16:
            raise RuntimeError(f"Expected a widescreen player capture, got {image.size}")
        image.verify()
    capture = base64.b64encode(still.read_bytes()).decode("ascii")
    path = folder / "ferrous-social.png"
    render(path, 1280, 640, f"""{background(1280, 640)}
<defs>
  <filter id="soft" x="-35%" y="-50%" width="170%" height="200%" color-interpolation-filters="sRGB">
    <feGaussianBlur stdDeviation="25"/>
  </filter>
  <clipPath id="window"><rect x="444" y="95" width="800" height="450" rx="7"/></clipPath>
</defs>
<rect x="444" y="110" width="800" height="450" rx="7" filter="url(#soft)" fill="#04010c" opacity=".8"/>
<image x="444" y="95" width="800" height="450" xlink:href="data:image/png;base64,{capture}" clip-path="url(#window)"/>
<rect x="443.5" y="94.5" width="801" height="451" rx="7.5" stroke="#ddd1ff" stroke-opacity=".31" fill="none"/>
{icon(56, 167, 134)}
{text(49, 407, "Ferrous", 92, 700, -3, "#fcfbff")}
{text(55, 466, "Music player for KDE Plasma", 25, 450, -.6, "#d4cfe6")}""")
    if path.stat().st_size >= 1_000_000:
        raise RuntimeError("The GitHub social preview must be smaller than 1 MB")
    return [path, path.with_suffix(".svg")]


def draw_titles(folder, size, cues):
    render(folder / "outro.png", *size, f"""{background(*size)}
{icon(629, 190, 182)}
{text(716, 512, "Ferrous", 118, 700, -4, "#fcfbff", "middle")}
{text(720, 592, "github.com/Tiaxi/ferrous", 36, 450, -.7, "#e0dbf0", "middle")}""")
    widths = {"open": (144, 44), "wave": (122, 75), "find": (159, 72), "next": (111, 124)}
    for name, (_, action, keys) in cues.items():
        label, key = widths[name]
        w = label + key + 74
        render(folder / f"{name}.png", w, 66, f"""
<rect x="1" y="1" width="{w-2}" height="64" rx="12" fill="#14141b" fill-opacity=".97" stroke="#79778a" stroke-width="1.5"/>
{text(23, 42, action, 25, 550, -.6, "#faf9ff")}
<rect x="{label+41}" y="14" width="{key+16}" height="38" rx="6" fill="#373742" stroke="#747283"/>
{text(label+49+key/2, 40, keys, 21, 550, -.2, "#f3f1fc", "middle")}""")
