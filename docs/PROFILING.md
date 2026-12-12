# Profiling Ferrous

Choose a measurement that covers the delay you see. Run commands from the
repository root and compare the same build type, machine, renderer and scale.

| Question | Start here |
| --- | --- |
| When does a seek land? When do spectrogram columns reach the playhead? | [Seek timings](../scripts/perf/README.md#seek-timings) with `seek FILE` |
| Does opening the waveform decode the file twice? | [Backend harness](../scripts/perf/README.md#the-driver), `overview-window FILE` |
| Which part of a frame is expensive? | [Rendering benchmarks](#rendering-benchmarks) with synthetic data |
| Does the desktop app stall or miss frames? | [UI harness](../scripts/perf/README-ui.md) on the real display |
| What happened before an error? | [Diagnostics](DEVELOPMENT.md#diagnostics) in a regular build |

**The UI harness opens windows and can play audio.** Close any running Ferrous
instance first. Some backend measurements also play audio. For headless
screenshots or motion review, use [UI capture](../tools/ui-capture/README.md#running).

## Timing logs

The default build omits profiling logs. The launcher can compile them in and
enable UI timing in one step.

```bash
./scripts/run-ui.sh --profile-logs
```

This sets the CMake option `FERROUS_ENABLE_PROFILE_LOGS` and defaults
`FERROUS_PROFILE_UI` to `1` for the launch. To inspect the Rust backend
without Qt, enable the same instrumentation through Cargo.

```bash
FERROUS_PROFILE=1 cargo run --bin frontend_cli --features profiling-logs
```

| Runtime variable | Output in a profiling build |
| --- | --- |
| `FERROUS_PROFILE_UI=1` | UI and seek timing, including waveform editor lines |
| `FERROUS_PROFILE=1` | Backend and UI timing |
| `FERROUS_PROFILE_WAVEFORM=1` | Waveform editor timing, prefixed with `[ui-waveform-editor]` |
| `FERROUS_SEARCH_PROFILE=1` | Rust search timing |
| `FERROUS_PROFILE_SPECTROGRAM_TRACE=1` | Detailed spectrogram traces in the UI |
| `FERROUS_PROFILE_HEARTBEAT_TRACE=1` | Detailed heartbeat traces in Rust |

The desktop app copies console output into **Help › Diagnostics…**.
[Review the log before sharing it](DEVELOPMENT.md#diagnostics).
To keep instrumentation enabled while running ordinary tests, use a
[separate build directory](DEVELOPMENT.md#build-options) for profiling.
The test runner configures profiling off.

## Rendering benchmarks

Build the test binary with `./scripts/run-tests.sh --ui-only`. The examples below
use `ui/build` and run the opt-in benchmarks in isolated sessions. Each function
name can also be passed on its own.

**Read `frames_per_s` as frames drawn by the test window.** A view that moves
by whole pixels can draw infrequently when zoomed out. To judge scrolling
smoothness, check the spacing and movement of consecutive frames too.

### Spectrogram

```bash
FERROUS_BENCHMARK_SPECTROGRAM=1 QT_QPA_PLATFORM=offscreen \
  ui/tests/own_directories.sh ui/build/ferrous_qml_smoke_tests \
  spectrogramRebuildBenchmark spectrogramOverlayBenchmark \
  spectrogramRingChangeBenchmark spectrogramPlaybackBenchmark
```

| Benchmark | What it exercises | What to compare |
| --- | --- | --- |
| `spectrogramRebuildBenchmark` | A 3440-pixel-wide canvas, two FFT sizes, two heights and both frequency scales | Worker time (`raster_ms`), request, install and handoff times, and the image checksum |
| `spectrogramOverlayBenchmark` | An idle frame, grid refreshes, moving the crosshair and resizing | `mean_ms` and `worst_ms` for each operation |
| `spectrogramRingChangeBenchmark` | Starting a stereo track or switching FFT size in rolling and centered modes | Median and worst `first_chunk_ms` and `fft_switch_ms`, ring capacity and memory |
| `spectrogramPlaybackBenchmark` | Rolling, centered scrolling, a whole track and a centered view with grids and pointer | `frames_per_s` and `render_mean_ms`, then sync time, texture creation, uploads, bytes and node changes per frame |

The rebuild test starts with decoded data. It excludes transport, decoding
and GPU uploads. The playback test measures the window for two seconds, then
steps through 120 frames at 1/60 s intervals to isolate scene graph work.

For rebuild, overlay or playback at higher pixel density, add
`FERROUS_BENCHMARK_SPECTROGRAM_SCALE=1.25`, `1.5` or `2`. Leave
`QT_SCALE_FACTOR` and `QT_SCREEN_SCALE_FACTORS` unset so the [offscreen test
screens](../ui/tests/tst_qml_smoke.cpp) are available.

### Waveform

To measure playback and the first frames after a deep-zoom seek, use the
offscreen platform with the scale variables unset. The deep-zoom case needs
the synthetic 2× screen.

```bash
FERROUS_BENCHMARK_WAVEFORM=1 QT_QPA_PLATFORM=offscreen \
  ui/tests/own_directories.sh ui/build/ferrous_qml_smoke_tests \
  waveformEditorPlaybackBenchmark waveformEditorDeepZoomPlaybackBenchmark
```

- `waveformEditorPlaybackBenchmark` reports `frames_per_s` for a four-minute
  track shown in full and at 8× zoom.
- `waveformEditorDeepZoomPlaybackBenchmark` steps six lanes of 96 kHz samples
  at 120 and 360 Hz. Compare first-frame time, p95, complete frames, vertices,
  uploaded bytes and chunks built per frame at the same zoom.

To compare raster painting with scene graph preparation, run
`waveformSceneGraphBenchmark`. The [KWin launcher](../ui/tests/run_under_kwin.sh)
exercises Qt’s OpenGL path with Mesa software rendering in a virtual display.
It needs KWin and a DRM render node. The second command exercises Qt Quick’s
software renderer.

```bash
FERROUS_BENCHMARK_WAVEFORM=1 QT_QUICK_BACKEND=rhi QSG_RHI_BACKEND=opengl QSG_RENDER_LOOP=basic \
  ui/tests/run_under_kwin.sh ui/build/ferrous_qml_smoke_tests waveformSceneGraphBenchmark

FERROUS_BENCHMARK_WAVEFORM=1 QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  ui/tests/own_directories.sh ui/build/ferrous_qml_smoke_tests waveformSceneGraphBenchmark
```

The test covers 1200×180 and 3440×1440 views, three zoom levels and the grid
on and off. `raster_ms` and `scene_ms` are CPU time per frame. `uploads` and
`bytes` are totals over the 180 measured frames after warmup. These figures
exclude decoding, GPU submission, presentation and display refresh limits.

For visual differences, set `FERROUS_WAVEFORM_GRAB_DIR` to a directory and run
`waveformSceneGraphCloseSamplesLookAsBefore` or
`waveformSceneGraphSampleChunkBoundariesDoNotShow` with the same test binary.
See [how the waveform is drawn](VISUALIZATION_ARCHITECTURE.md#waveform-rendering)
to interpret changes in geometry or uploads.

## Runtime controls

These controls also work in ordinary builds. Keep them consistent between runs.

| Variable | Effect or default interval |
| --- | --- |
| `FERROUS_UI_SHOW_FPS=1` | Show the spectrogram FPS counter at startup |
| `FERROUS_UI_PAINT_FBO=1` | Request framebuffer rendering for the waveform overview |
| `FERROUS_UI_SEARCH_DEBOUNCE_MS` | Search delay, 40 ms |
| `FERROUS_BRIDGE_PLAYING_HEARTBEAT_MS` | Playback heartbeat, 40 ms |
| `FERROUS_BRIDGE_PAUSED_HEARTBEAT_MS` | Paused heartbeat, 333 ms |
| `FERROUS_BRIDGE_ANALYSIS_SNAPSHOT_MS` | Analysis snapshot interval, 16 ms |
