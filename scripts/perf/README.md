# Backend performance harness

**`seek` and `idle` play audio by default.** The desktop scripts
`app_states.sh` and `app_library.sh` open a window and play audio.
Both scripts and `run_seek_matrix.sh` stop if Ferrous is already running.
Leave it closed until the run ends.

Start with the silent `analysis` example below. For frame timing and GUI
stalls, use the [UI harness](README-ui.md).

## Build

From the repository root, build the [driver](../../examples/perf_analysis.rs)
and analyse the short tone included in the [test fixtures](../../src/analysis/fixtures/README.md).

```bash
cargo build --release --example perf_analysis
mkdir -p target/perf/runs
run=$(mktemp -d "$PWD/target/perf/runs/analysis.XXXXXXXX")
scripts/perf/iso.sh "$run" target/release/examples/perf_analysis \
  analysis "$PWD/src/analysis/fixtures/seek-tone.mp3"
```

Check that `spectral_eof` is `true` and `spectral_columns` is positive.
Use a longer file for timing comparisons.

**Use [iso.sh](iso.sh) with a fresh directory for each direct run.** This
keeps the driver away from your settings and library database. The wrapper
isolates home, XDG config, data, cache and temporary files. It shares
`target/perf/gst-registry.bin` across runs to avoid a plugin rescan.
Audio output and the session bus stay unchanged.

## The driver

Replace `analysis` and the file path in the example with the mode and
sample you need. Each run prints one JSON object with per-thread CPU time.
Digits in thread names become `#` so related threads group together.

| Mode | What to compare |
| --- | --- |
| `analysis FILE` | Time to first and final waveform peaks and spectrogram columns. Check `spectral_eof` before comparing whole tracks. |
| `seek FILE` | How soon playback resumes and spectrogram data arrives. See [seek timings](#seek-timings). |
| `window FILE` | Repeated and adjacent waveform windows, then jumps around the file. With `--duration SECONDS` it also reads the whole track twice before and once after those windows. |
| `overview-window FILE` | Cost of decoding the overview, then the first and second whole-track detail queries. Compare `overview_first_ms`, `overview_done_ms`, `overview_process_cpu_ms`, `overview_process_read_bytes`, `window_ms` and `window_again_ms`. The process read counts use Linux `rchar` before the detail queries and the increase over both queries (`windows_process_read_bytes`). They include cached reads and do not measure network traffic. |
| `idle FILE` | Voluntary context switches per second while paused and stopped. `--hold` sets the sample length in seconds, 10 by default. The driver’s own `perf-sampler` wakes 20 times a second. |

For silent playback, first check that GStreamer can run `fakeaudiosink`.
Ferrous can fall back to a real audio device if the sink is missing.

```bash
gst-launch-1.0 -q audiotestsrc num-buffers=1 ! fakeaudiosink
```

If that succeeds, prefix the `iso.sh` command with
`FERROUS_GST_OUTPUT_SINK=fakeaudiosink`.

### Analysis settings

Use `--fft`, `--width`, `--view per-channel` or `--view downmix`, and
`--mode centered` or `--mode rolling`. In `analysis`, `--zoom 0.5` puts
twice as much audio in each column as the default zoom of 1.

A centered session can finish its lookahead before reaching the end of
the file. `FERROUS_SPECTROGRAM_LOOKAHEAD_SECONDS=100000` raises the time
limit while the [memory budget](../../docs/VISUALIZATION_ARCHITECTURE.md#memory-limits)
still applies. Compare `spectral_hash` to check that two runs produced
the same chunk positions, sizes and levels in the same order.

### Seek timings

`--seeks 0.3,0.38 --settle 0.05,5` seeks to 30% of the track, waits
50 ms, then seeks to 38% and observes the next five seconds. The last
settle time applies to any remaining seeks. `--warmup` sets the initial
playback time. `--idle` also waits for the overview and allows two seconds
for lookahead before the first seek.

| Field | First event after the request |
| --- | --- |
| `landed_ms` | The engine reports that it applied the seek. |
| `advancing_ms` | Playback advances after landing. |
| `first_chunk_ms` | A spectrogram reset arrives. |
| `target_chunk_ms` | A chunk covers the playhead. |
| `view_ms` | All columns for a centered view at zoom 1 have arrived. `--width` sets the view width in columns. |

The driver counts columns from the last reset or, if there was none,
from the seek. A `null` column time can mean the view was already buffered
or the observation ended too soon. When `reset` is `false`, the
[seek summary](summarize_seek.py) counts `target_chunk_ms` as zero.

## Scripts

- `DIR` is the absolute path to a folder of samples named `S01.flac`,
  `S02.mp3` and so on. `IDS` are space-separated names without extensions.
- `OUT` is a JSON Lines file. Use a new file for each script and build.
- `REPS` is the repeat count. Run one measurement at a time and compare medians.

| Script in `scripts/perf/` | Measures |
| --- | --- |
| `run_analysis_matrix.sh OUT REPS DIR [IDS]` | Four analysis configurations, defaulting to `S01` through `S12`. |
| `run_seek_matrix.sh OUT REPS DIR IDS` | Idle and busy seeks in both display modes. `PERF_CONFIGS` selects configurations and `PERF_ARGS` adds driver options. |
| `run_window.sh OUT SELECTION DIR REPS IDS` | Detail windows with a fresh service each run. The last 10-second window starts at 210 seconds. |
| `run_overview_window.sh OUT SELECTION DIR REPS IDS` | First detail query after a fresh overview. Like the seek matrix, accepts `PERF_BIN` to select a driver. |
| `run_nfs.sh OUT SELECTION` | Three reads in place. The first is labelled cold. The script does not flush the filesystem cache. |
| `gst_seek_probe.py FILE MODE TARGETS` | Bare GStreamer `playbin3` with a silent sink. Targets are seconds. Modes are `accurate`, `key_unit`, `key_snap` and `two_step`. |

A `SELECTION` file has one tab-separated line per sample with no header.
Use ID, description, duration in seconds, kbps, MiB, extension without the
dot and absolute path, in that order. `run_nfs.sh` takes only ID,
description, duration and path.

Run `summarize_analysis.py OUT SELECTION` or `summarize_seek.py OUT SELECTION`
to produce Markdown tables.

### Desktop CPU and flame graphs

Build only the target you need.

```bash
# Desktop app for app_states.sh and app_library.sh
FERROUS_UI_BUILD_DIR="$PWD/target/perf/ui-build" ./scripts/run-ui.sh --no-run

# Driver with frame pointers for flame.sh
CARGO_TARGET_DIR=target/fp RUSTFLAGS="-C force-frame-pointers=yes" \
  cargo build --release --example perf_analysis
```

Both app scripts use [app-settings.txt](app-settings.txt) and share your
session bus. Opening Ferrous during a run can send commands to the test
instance.

- `app_states.sh OUT REP STEREO SURROUND RAW` measures CPU and wakeups
  while idle, playing, paused and stopped. Pass absolute paths to the
  three files and a different `REP` for each run. Summarize with
  `summarize_app.py OUT`.
- `app_library.sh OUT DB FILE` measures a startup rescan and playback.
  It copies the database. The copy still points to the original folders.
- `threadsample.py PID SECONDS LABEL` reports CPU and context switches.
- `flame.sh NAME OUTDIR ARGS` uses `perf` and Inferno to write folded
  stacks and an SVG. Supply an existing output folder and driver arguments.
  [folded_top.py](folded_top.py) and [folded_incl.py](folded_incl.py)
  report self and inclusive samples.
