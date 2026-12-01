#!/usr/bin/env python3
"""ReplayGain fixtures: an invented album of tracks with the gain tags a tagger such as rsgain writes, outside the
library, for the status bar's ReplayGain readout in each mode (Configure › Playback) and for Properties' ReplayGain
section. Synthesized tones in FLAC (Vorbis comments, which GStreamer passes on with the stream):

- two tracks with track and album gain (Track and Album give different readouts);
- a track with a track gain alone (Album mode falls back to it: "no album gain");
- a track without gain tags (the untagged gain);
- a track with a positive gain and a high peak (the gain limited by the peak), at a long nested path, for
  Properties' Location row.

Invented names. Made in a staging folder of its own and renamed in, so an interrupted run leaves nothing half made;
`.done` marks a whole set, and a folder without it is never replaced. Usage: make_replaygain_fixtures.py <dir>"""
import os
import shutil
import subprocess
import sys
import tempfile

ARTIST = "Level Ground"
ALBUM = "Even Keel"
ALBUM_DIR = os.path.join(ARTIST, "2021 - " + ALBUM)
# (a long path: Properties' Location row wraps it)
LONG_DIR = os.path.join(ALBUM_DIR, "Outtakes Kept From the Sessions in a Folder With a Considerably Long Name",
                        "Second Thoughts and Alternate Mixes, Sorted by the Day They Were Recorded")
ALBUM_GAIN, ALBUM_PEAK = "-4.80 dB", "0.988525"
TRACKS = [  # (folder, file, title, track number, frequency, gain tags)
    (ALBUM_DIR, "01 - Low Tide.flac", "Low Tide", 1, 220,
     dict(REPLAYGAIN_TRACK_GAIN="-6.20 dB", REPLAYGAIN_TRACK_PEAK="0.912354",
          REPLAYGAIN_ALBUM_GAIN=ALBUM_GAIN, REPLAYGAIN_ALBUM_PEAK=ALBUM_PEAK)),
    (ALBUM_DIR, "02 - High Water.flac", "High Water", 2, 330,
     dict(REPLAYGAIN_TRACK_GAIN="-9.10 dB", REPLAYGAIN_TRACK_PEAK="0.988525",
          REPLAYGAIN_ALBUM_GAIN=ALBUM_GAIN, REPLAYGAIN_ALBUM_PEAK=ALBUM_PEAK)),
    (ALBUM_DIR, "03 - Slack Water.flac", "Slack Water", 3, 440,
     dict(REPLAYGAIN_TRACK_GAIN="-3.50 dB", REPLAYGAIN_TRACK_PEAK="0.703125")),
    (ALBUM_DIR, "04 - Untagged Swell.flac", "Untagged Swell", 4, 550, {}),
    (LONG_DIR, "05 - Far Shore (Alternate Mix).flac", "Far Shore (Alternate Mix)", 5, 275,
     dict(REPLAYGAIN_TRACK_GAIN="+5.00 dB", REPLAYGAIN_TRACK_PEAK="0.966797",
          REPLAYGAIN_ALBUM_GAIN="+5.00 dB", REPLAYGAIN_ALBUM_PEAK="0.966797")),
]


def path_of(root, i):
    folder, name = TRACKS[i][:2]
    return os.path.join(root, folder, name)


def command(out, i, duration=30):
    """The ffmpeg command that writes track `i` to `out`."""
    _folder, _name, title, number, freq, gains = TRACKS[i]
    # a tone over pink noise, its level swelling every 4 s, so the plots and the seek bar have something to draw
    cmd = ["ffmpeg", "-nostdin", "-y", "-loglevel", "error",
           "-f", "lavfi", "-i", f"sine=frequency={freq}:duration={duration}:sample_rate=44100",
           "-f", "lavfi", "-i", f"anoisesrc=color=pink:amplitude=0.3:duration={duration}:sample_rate=44100:seed={number}",
           "-filter_complex", "[0][1]amix=inputs=2:normalize=0,tremolo=f=0.25:d=0.7",
           "-ac", "2", "-c:a", "flac"]
    meta = dict(title=title, artist=ARTIST, album_artist=ARTIST, album=ALBUM, date="2021", genre="Ambient",
                track=f"{number}/{len(TRACKS)}", **gains)
    for k, v in meta.items():
        cmd += ["-metadata", f"{k}={v}"]
    return cmd + [out]


def make(root, duration=30):
    """Writes the set into a staging folder of its own beside `root`, then renames it to `root`. A `root` without
    `.done` is not this generator's (a set is renamed in whole), so it is left alone and the call fails."""
    root = root.rstrip("/")
    if os.path.exists(os.path.join(root, ".done")):
        return
    if os.path.exists(root):
        raise SystemExit(f"make_replaygain_fixtures: {root} exists and is not a generated set; not replacing it")
    parent = os.path.dirname(os.path.abspath(root))
    os.makedirs(parent, exist_ok=True)
    part = tempfile.mkdtemp(prefix=f".{os.path.basename(root)}.", dir=parent)
    try:
        for i in range(len(TRACKS)):
            p = path_of(part, i)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            subprocess.run(command(p, i, duration), check=True)
        with open(os.path.join(part, ".done"), "w"):
            pass
        os.rename(part, root)
    except BaseException:
        shutil.rmtree(part, ignore_errors=True)  # (made here, by this call)
        raise


if __name__ == "__main__":
    make(sys.argv[1])
