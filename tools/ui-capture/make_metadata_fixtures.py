"""A fictional chamber work in several editions, in queue order. Made only in a fresh capture session."""
import os
import subprocess

from PIL import Image, ImageDraw

WORK = "The Lantern Atlas, Suite for Viola, Harp and Strings"
ENSEMBLE = "Vela Strings · Анна Таль"
# The middle movement has the same title and performers on two releases. Only the album tells them apart.
TRACKS = [
    ("I. Prelude", ENSEMBLE, "Studio · North Pier"),
    ("II. Nocturne", ENSEMBLE, "Studio · North Pier"),
    ("II. Nocturne", ENSEMBLE, "Live · Glass Hall"),
    ("III. Finale", ENSEMBLE, "Live · Glass Hall"),
    ("II. Nocturne", "Νήμα Quartet", "Evening Sessions"),
    ("II. Nocturne", "", ""),
]


def make(root, duration=40):
    """Generate tones, tags and folder art before adding this directory as a library root."""
    os.mkdir(root)
    paths = []
    for i, (movement, artist, album) in enumerate(TRACKS, 1):
        folder = os.path.join(root, artist or "Sketches", album)
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, f"{i:02} - {movement}.flac")
        cmd = ["ffmpeg", "-nostdin", "-loglevel", "error", "-f", "lavfi", "-i",
               f"sine=frequency={220 + 55 * i}:duration={duration}", "-c:a", "flac",
               "-metadata", f"title={WORK} — {movement}"]
        if artist:
            cmd += ["-metadata", f"artist={artist}", "-metadata", f"album={album}"]
        subprocess.run(cmd + [path], check=True)
        paths.append(path)
    for album, colour in (("Studio · North Pier", "#23558b"), ("Live · Glass Hall", "#993944")):
        cover = Image.new("RGB", (400, 400), colour)
        draw = ImageDraw.Draw(cover)
        for radius in range(40, 200, 20):
            draw.ellipse((200 - radius, 200 - radius, 200 + radius, 200 + radius), outline="#ffdc96", width=5)
        cover.save(os.path.join(root, ENSEMBLE, album, "cover.jpg"))
    return paths
