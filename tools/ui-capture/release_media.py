#!/usr/bin/env python3
"""The Ferrous release demo and social card. Run through shoot_round.sh --release-media."""
import argparse
import bisect
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import tempfile
import time

import numpy as np
from PIL import Image

from make_showcase_fixtures import SR, TRACKS
from release_art import TITLE, draw_card, draw_titles

ROOT = Path(__file__).resolve().parents[2]
WIDTH, HEIGHT, FPS = 1440, 810, 60
TRACK, NEXT = "Paper Satellites", "Low Orbit"
BPM = next(bpm for name, _, _, bpm in TRACKS if name == TRACK)
BAR = round(4 * 60 / BPM * SR) / SR  # the synthesizer rounds each bar to whole samples
START = 53 * BAR
STILL = 10.4 * BAR
FRAMES = round(11 * BAR * FPS)
TOTAL = round(12 * BAR * FPS)  # one more bar under the closing title

# Action time in the take, label, keys. The cue appears just before the key press.
CUES = {
    "open": (1.95, "Expand view", "F11"),
    "wave": (7.23, "Waveform", "Ctrl+2"),
    "find": (14.55, "Find in Queue", "Ctrl+J"),
    "next": (17.60, "Play Next", "Shift+Enter"),
}


def preflight(preview_only):
    for cmd in ["inkscape", "fc-match", "ffmpeg"] + ([] if preview_only else ["ffprobe"]):
        if not shutil.which(cmd):
            raise SystemExit(f"Missing {cmd}. See tools/ui-capture/README.md.")
    if "Inter" not in subprocess.check_output(["fc-match", "-f", "%{family}", "Inter"], text=True).split(","):
        raise SystemExit("Install rsms-inter-fonts for the release artwork.")
    if not preview_only:
        encoders = subprocess.check_output(["ffmpeg", "-hide_banner", "-encoders"], text=True)
        for name in ("libx264", "aac"):
            if name not in encoders.split():
                raise SystemExit(f"Release videos need FFmpeg with the {name} encoder.")


def clock_sample(s):
    """Match the track clock to the probe's timestamp (frames.tsv) and Python's monotonic clock."""
    before = float(s.cmd("now")) / 1000
    start = time.monotonic()
    position = s.a.ev("playbackController.playbackClock.currentPositionSeconds()")
    end = time.monotonic()
    after = float(s.cmd("now")) / 1000
    return position - (before + after) / 2, position - (start + end) / 2


def record(s, runner, folder):
    from shotlib import CTRL, SHIFT

    samples = [clock_sample(s) for _ in range(3)]
    origin = START - statistics.median(local for _, local in samples)

    def at(seconds):
        # Time the actions to the music, independently of how long earlier commands took.
        delay = origin + seconds - time.monotonic()
        if delay < -0.2:
            raise RuntimeError(f"Missed the cue at {seconds:.2f} s by {-delay:.2f} s")
        time.sleep(max(0, delay))

    at(-0.4)
    s.cmd("stripstart")
    at(CUES["open"][0])
    s.key("F11")
    at(5.5)
    runner.run_steps("until viewerController.spectrogramViewerOpen && spectrogramSurface.canvasCurrent")
    samples.append(clock_sample(s))
    at(CUES["wave"][0])
    s.key(ord("2"), CTRL)
    for i in range(5):
        at(8.27 + i * 0.45)
        s.cmd(f"wheel {WIDTH // 2} {HEIGHT // 2} 120")
    at(11.25)
    runner.run_steps("until viewerController.visualizationMode === 1 && waveformSurface.pictureReady")
    samples.append(clock_sample(s))
    at(12.37)
    s.key(ord("1"), CTRL)
    at(13.45)
    s.key("F11")
    at(CUES["find"][0])
    s.key(ord("J"), CTRL)
    at(15.15)
    s.type("low", delay=0.25)
    at(16.45)
    runner.run_steps("expect qsearch-results")
    row = s.queue_index(NEXT)
    if s.a.ev("queueSearchDialog.selectedQueueRow()") != row:
        s.key("Down")
    at(CUES["next"][0])
    if s.a.ev("queueSearchDialog.selectedQueueRow()") != row:
        raise RuntimeError(f"Find in Queue did not select {NEXT}")
    s.key("Return", SHIFT)
    at(19.2)
    runner.run_steps("expect qsearch-marked:1")
    s.key("Escape")
    at(20)
    runner.run_steps("until !queueSearchDialog.visible && !viewerController.spectrogramViewerOpen "
                     "&& viewerController.visualizationMode === 0 && spectrogramSurface.canvasCurrent")
    at(FRAMES / FPS + 0.4)
    samples.append(clock_sample(s))
    runner.run_steps("expect playing | expect marks:1")
    print("Saving the recording…")
    print(s.cmd(f"stripstop {folder}", timeout=180))
    offsets = [offset for offset, _ in samples]
    if max(offsets) - min(offsets) > 0.1:
        raise RuntimeError("The playback clock drifted during the take")
    return statistics.median(offsets)


def capture(folder, preview_only):
    # These imports require the isolated harness environment, even at module import time.
    from runner import Runner
    from shotlib import Session
    from states import SHOWCASE_ALBUM

    if os.environ.get("SHOT_NEUTRAL_WORK") != "/mnt/ferrous" or not os.environ.get("SHOT_KWIN"):
        raise RuntimeError("Run through shoot_round.sh --release-media for an isolated capture")
    track = next(Path(SHOWCASE_ALBUM).glob(f"?? - {TRACK}.flac"))
    s = Session("release-media", "dark", size=(WIDTH, HEIGHT), font_pt=11, db=False,
                settings_extra="show_spectrogram_crosshair=0\n", bus_config=ROOT / "ui/tests/session-bus.conf")
    try:
        runner = Runner(s)
        first = START + (STILL if preview_only else 0)
        runner.run_steps("js root.uiBridge.setViewerFullscreenMode(0) | js root.uiBridge.setReplayGainMode(2) | "
                         f"macro showcase | play {TRACK.replace(' ', '_')} {int(first - 7)} 8 | "
                         "until Number(root.uiBridge.replayGainSource) === 2 && root.uiBridge.currentTrackCoverPath !== '' | "
                         "js libraryController.showTrackInLibrary(root.uiBridge.currentTrackPath) | "
                         "js queueController.clearSelection() | unfocus")
        if s.a.ev("root.uiBridge.currentTrackPath") != str(track):
            raise RuntimeError("The playing file does not match the showcase soundtrack")
        s.a.ev("windowLayoutController.sidebarWidthRatio = 0.235")
        s.a.ev("windowLayoutController.queueHeightRatio = 0.455")
        s.move(650, 10)  # blank menu bar, away from both the queue and the viewer controls
        # The plots move in whole pixels. At 1x, 44.1 kHz / 1024 samples per column gives
        # only 43 moves per second. Use a 735-sample hop and start the waveform at the same pace.
        s.a.ev(f"spectrogramSurface._viewerZoomLevel = spectrogramSurface._widgetZoomLevel = 1024 / {SR / FPS}")
        s.a.ev(f"waveformSurface.waveformItem.zoomLevel = root.uiBridge.durationSeconds * {FPS} / {WIDTH}")
        runner.run_steps("until spectrogramSurface.canvasCurrent | expect now-row | expect playing")
        if s.queue_index(NEXT) < 0:
            raise RuntimeError(f"Missing showcase track: {NEXT}")
        if preview_only:
            s.a.ev(f"root.uiBridge.togglePlayNext([{s.queue_index(NEXT)}])")
            runner.run_steps("expect marks:1")
            delay = first - s.a.ev("playbackController.playbackClock.currentPositionSeconds()")
            if not 0 < delay < 10:
                raise RuntimeError("Missed the preview position in the track")
            time.sleep(delay)
            still = folder / "still.png"
            s.cmd(f"grab {still}")
            return still, None, track
        print("Recording the showcase album…")
        offset = record(s, runner, folder)
    finally:
        s.quit()
    frames = select_frames(folder, offset)
    return frames[round(STILL * FPS)], frames, track


def select_frames(folder, offset):
    """Resample by render time, keeping video and soundtrack aligned across missed refreshes."""
    times, paths = [], []
    for line in (folder / "frames.tsv").read_text().splitlines():
        if line.startswith("frame\t"):
            _, _, ms, window, filename = line.split("\t")
            path = folder / filename
            if window != "0" or not path.is_file():
                raise RuntimeError(f"Unexpected window or missing frame at {ms} ms")
            times.append(float(ms) / 1000 + offset - START)
            paths.append(path)
    if not times or times[0] > 0 or times[-1] < FRAMES / FPS:
        raise RuntimeError("The recording does not cover the full demo")
    if any(not 0 <= b - a <= 0.2 for a, b in zip(times, times[1:])):
        raise RuntimeError("Frame timestamps out of order or a gap over 200 ms. Record on an idle machine.")
    # Take the circular mean of the timestamps modulo one refresh. Sampling halfway
    # between refreshes would skip and repeat frames with just a millisecond of jitter.
    phase = np.angle(np.exp(2j * np.pi * FPS * np.asarray(times)).mean()) / (2 * np.pi * FPS)
    frames = []
    for i in range(FRAMES):
        t = i / FPS + phase
        j = bisect.bisect_left(times, t)
        if j and t - times[j - 1] <= times[j] - t:
            j -= 1
        frames.append(paths[j])
    return frames


def encode(work, output, frames, track):
    # Feed the exact same captured frames to both encodes. Repeated frames are links, never copies.
    for i, frame in enumerate(frames):
        (work / f"demo{i:04}.png").symlink_to(frame)
    draw_titles(work, (WIDTH, HEIGHT), CUES)
    gain = subprocess.check_output(["ffprobe", "-v", "error", "-show_entries", "format_tags=replaygain_album_gain",
                                    "-of", "default=nw=1:nk=1", track], text=True)
    album_db = float(gain.split()[0])
    duration = TOTAL / FPS
    cmd = ["ffmpeg", "-nostdin", "-v", "error", "-filter_complex_threads", "3",
           "-framerate", str(FPS), "-i", work / "demo%04d.png",
           "-ss", str(START), "-t", str(duration), "-i", track]
    filters = ["[0:v]setsar=1,format=rgb24[base]"]
    prev = "base"
    for i, (name, (press, _, _)) in enumerate(CUES.items(), 2):
        cmd.extend(["-loop", "1", "-framerate", str(FPS), "-t", "2", "-i", work / f"{name}.png"])
        filters.append(f"[{i}:v]format=rgba,fade=in:d=0.1:alpha=1,fade=out:st=1.84:d=0.15:alpha=1,"
                       f"setpts=PTS-STARTPTS+{press - 0.25}/TB[cue{i}]")
        filters.append(f"[{prev}][cue{i}]overlay=x=(W-w)/2:y=H-h-72:format=rgb:eof_action=pass[{name}]")
        prev = name
    cmd.extend(["-framerate", str(FPS), "-i", work / "outro.png"])
    filters.append(f"[{len(CUES)+2}:v]setsar=1,format=rgb24,tpad=stop_mode=clone:stop={TOTAL-FRAMES-1}[slate]")
    filters.append(f"[{prev}][slate]concat=n=2:v=1:a=0,scale=out_color_matrix=bt709:out_range=tv,"
                   f"format=yuv420p,fps={FPS},split[master][share]")
    cmd.extend(["-filter_complex", ";".join(filters)])
    videos = []
    for label, suffix, crf in [("master", "", 17), ("share", "-share", 22)]:
        path = output / f"ferrous-demo{suffix}.mp4"
        cmd.extend(["-map", f"[{label}]", "-map", "1:a:0", "-map_metadata", "-1", "-map_chapters", "-1",
                    "-c:v", "libx264", "-preset", "fast", "-crf", str(crf), "-g", str(2 * FPS), "-threads:v", "3",
                    "-colorspace", "bt709", "-color_trc", "bt709", "-color_primaries", "bt709",
                    "-c:a", "aac", "-b:a", "192k", "-af",
                    f"volume={album_db}dB,afade=in:d=0.04,afade=out:st={duration-1.6}:d=1.55",
                    "-metadata", f"title={TITLE}", "-movflags", "+faststart", "-t", str(duration), path])
        videos.append(path)
    print("Encoding both MP4s…")
    subprocess.run(cmd, check=True)
    return videos


def movement(pixels):
    """Horizontal displacement in each frame pair. Test translation, not noise or a blinking cursor."""
    rows = pixels[:, ::8, :].astype(np.int16)
    return np.argmin([np.abs(rows[1:, :, :-6] - rows[:-1, :, dx:dx + rows.shape[2] - 6]).mean(axis=(1, 2))
                      for dx in range(7)], axis=0)


def check_scroll(pixels, label):
    shift = movement(pixels)
    rate = FPS * np.mean(shift > 0)
    print(f"  {label}: {rate:.1f} moving frames/s")
    if rate < 0.95 * FPS:
        raise RuntimeError(f"Uneven scrolling in {label}. Check zoom and system load.")


def verify_video(path):
    streams = json.loads(subprocess.check_output(["ffprobe", "-v", "error", "-show_streams", "-of", "json", path]))
    video, audio = streams["streams"]
    expected = {"codec_name": "h264", "width": WIDTH, "height": HEIGHT, "avg_frame_rate": f"{FPS}/1",
                "nb_frames": str(TOTAL), "pix_fmt": "yuv420p"}
    if any(video.get(key) != value for key, value in expected.items()):
        raise RuntimeError(f"Unexpected video format or duration in {path.name}")
    if audio["codec_name"] != "aac" or audio["channels"] != 2 or abs(float(audio["duration"]) - TOTAL / FPS) > 1 / FPS:
        raise RuntimeError(f"Unexpected audio format or duration in {path.name}")
    # To the right of both playheads, away from the keys, with texture in both views.
    raw = subprocess.check_output(["ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path, "-vf",
                                   "crop=432:128:880:484,extractplanes=y", "-f", "rawvideo", "-"])
    pixels = np.frombuffer(raw, np.uint8).reshape(TOTAL, 128, 432)
    for name, start, end in [("spectrogram", 0.2, 1.7), ("viewer", 2.5, 7), ("waveform", 10.7, 12.2),
                             ("return", 20, 22.5)]:
        check_scroll(pixels[round(start * FPS):round(end * FPS)], f"{path.name} {name} ({start}–{end} s)")


def main(argv=None):
    parser = argparse.ArgumentParser(prog="shoot_round.sh --release-media", description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, default=ROOT / "dist/media", help="destination (default: dist/media)")
    parser.add_argument("--preview-only", action="store_true", help="only generate the social PNG and SVG")
    parser.add_argument("--check", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.check:
        # Check before neutral_ns.sh mounts a private tmpfs over /mnt. Files written
        # there would appear to succeed and then vanish as soon as the command exits.
        if args.out.resolve().is_relative_to("/mnt"):
            parser.error("Choose an output directory outside /mnt, which the capture session masks")
        preflight(args.preview_only)
        return
    args.out.mkdir(parents=True, exist_ok=True)
    # Stage beside the final files. A failed recording or verification leaves the previous exports alone.
    with tempfile.TemporaryDirectory(prefix="record-") as tmp, \
            tempfile.TemporaryDirectory(dir=args.out, prefix=".media-") as staged:
        work, output = Path(tmp), Path(staged)
        still, frames, track = capture(work, args.preview_only)
        files = draw_card(output, still)
        if frames:
            videos = encode(work, output, frames, track)
            for path in videos:
                verify_video(path)
            files.extend(videos)
        for path in files:
            if (args.out / path.name).is_dir():
                raise IsADirectoryError(args.out / path.name)
        for path in files:
            dest = args.out / path.name
            path.replace(dest)
            print(f"{dest} ({dest.stat().st_size:,} bytes)")


if __name__ == "__main__":
    main()
