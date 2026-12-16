# Development

[Build and run](#build-and-run) · [Validate a change](#validation) · [Debug](#debugging) ·
[Translate](#translations) · [Testing](TESTING.md) · [Profiling](PROFILING.md) · [Releasing](RELEASING.md)

## Build and run

Install the [Fedora packages](INSTALL.md#fedora-packages). **Quit any running
copy of Ferrous** so that it won’t handle the new launch. From the repository
root, build and start the app with one command.

```bash
./scripts/run-ui.sh
```

The launcher builds the Rust library and the Qt app in `ui/build`.
Use `./scripts/run-ui.sh --no-run` to build without opening a window.

**Last.fm is optional.** For scrobbling, copy [build.env.example](../build.env.example)
to `build.env` and set `FERROUS_LASTFM_API_KEY` and `FERROUS_LASTFM_SHARED_SECRET`
before building. Keep that file out of Git. The launcher loads it automatically.
Direct CMake and Cargo commands need the variables exported in your shell.

## Validation

| What changed? | Run |
| --- | --- |
| Rust backend only | `./scripts/run-tests.sh --rust-only` |
| Qt or QML only | `./scripts/run-tests.sh --ui-only` |
| Both, the build, or anything you’re unsure about | `./scripts/run-tests.sh` |
| Documentation only | Check commands against the implementation, follow local links and run `git diff --check`. |

Rust checks need rustfmt, Clippy and cargo-audit. These setup commands assume
you use rustup.

```bash
rustup component add rustfmt clippy
cargo install cargo-audit
```

Keep Clippy and audit enabled. Fix new warnings and report any checks you
couldn’t run. For shared playback changes, also [test the mock backend](TESTING.md#rust-backends).

**To rerun one failing UI test**, use its CTest name after the UI test build.
This example checks how the waveform follows playback.

```bash
ctest --test-dir ui/build -R '^ferrous_qml_smoke_waveform_follow$' --output-on-failure
```

The [testing guide](TESTING.md) covers individual test functions, [KWin and decoder
requirements](TESTING.md#when-a-test-skips), coverage and writing isolated tests.

### Playback threads

The [bridge](../src/frontend_bridge/mod.rs) creates the engine, sends commands,
polls for position and processes events on `ferrous-bridge`. In the
[GStreamer backend](../src/playback/backend_gst.rs), `run_gst_engine` handles
commands and pipeline bus messages on a separate thread, `ferrous-playback-gst`.

Use workers for new file reads. A manual skip still reads metadata on the
playback thread in `FileStamp::of` and again in `record_opened` when the run
starts. For a gapless handoff, a streaming thread stages the successor and
calls `record_opened` in `about-to-finish`. The playback thread commits the
change on `StreamStart`, possibly before the file result arrives.

When moving reads to a worker, test a manual skip, a gapless transition and
a Repeat One replay. Give the two plays distinct test stamps. Hold back the
first result until `TrackChanged` reports a new `track_token`, even when
Repeat One keeps the same path and queue index. Deliver the new result,
then the old one. After each delivery, check that the current snapshot’s
[`recording_stamp()`](../src/playback/mod.rs) returns the new stamp.
At `StreamStart`, `current_file` captures only what’s available then.

### Stress runs

If a test fails intermittently, [repeat its suite](TESTING.md#stress-runs)
with different worker counts. The stress script deliberately adds CPU load on
some runs. Start with `./scripts/stress-tests.sh --suite ctest --runs 3` for Qt.

## Build options

| To change | Set |
| --- | --- |
| Build directory | `FERROUS_UI_BUILD_DIR` for the launcher and test runner. Adjust the `ui/build` paths in examples too. |
| Build type or generator | The launcher defaults to `CMAKE_BUILD_TYPE=RelWithDebInfo` and `CMAKE_GENERATOR=Ninja`. Use a fresh directory when changing generators. |
| Build concurrency | `CMAKE_BUILD_PARALLEL_LEVEL` for CMake and `CARGO_BUILD_JOBS` for Cargo. |
| Cargo executable | Set `CARGO` before the first configure. To change it later, set the `FERROUS_CARGO` CMake cache entry. |

[The desktop build](../ui/CMakeLists.txt) selects GStreamer and builds the Rust
library with `--release --locked`. It keeps a separate `cargo/` directory inside
each UI build so profiling and regular builds can coexist. To move it, set
`FERROUS_CARGO_TARGET_DIR` in CMake. This build passes an explicit `--target-dir`,
which takes precedence over `CARGO_TARGET_DIR`.

### Builds in several checkouts at once

If simultaneous builds exhaust memory, run each through the [shared build slots](../scripts/build-slot.sh).

```bash
BUILD_SLOT_JOBS=6 ./scripts/build-slot.sh ./scripts/run-tests.sh --ui-only
```

- `BUILD_SLOTS` limits concurrent commands across checkouts. The default is two.
  Use the same limit and lock directory for all of them.
- `BUILD_SLOT_JOBS` sets both build job counts unless already set.
  [CTest parallelism](TESTING.md#running-ui-tests) is independent.
- `BUILD_SLOT_DIR` overrides `.cache/build-slot` in the account’s home directory.
  `BUILD_SLOT_NICE` defaults to 10.

The wrapper uses ccache when available. To opt out, set
`CMAKE_C_COMPILER_LAUNCHER` and `CMAKE_CXX_COMPILER_LAUNCHER` to empty strings
before configuring the build directory for the first time.

## Debugging

### Diagnostics

Start with **Help › Diagnostics…**. Recent Issues shows problems that need
attention. The [local log](INSTALL.md#data-locations) also records successful
operations, retries and fallbacks.

**Before sharing a log**, use **Copy Without Paths** and review the result.
System paths, Ferrous directories, artist names and track titles can remain.

| Symptom | Look for |
| --- | --- |
| A track started unexpectedly | The reason for the track change, seek positions, shuffle, repeat and MPRIS commands |
| A library change didn’t appear | Scan triggers, watch failures, unavailable folders and counts of changed files |
| A tag edit or rename failed | The fields and files involved and the reported cause |
| Last.fm is behind | Connection changes, Now Playing updates and scrobble responses |

Use `FERROUS_LOG=debug ./scripts/run-ui.sh` to include bridge commands, screens
and the platform theme. For a crash, `./scripts/run-ui.sh --coredump` enables
core dumps and prints `coredumpctl` commands. Rust release builds keep file
and line information for backtraces.

### Run the backend without Qt

`cargo run --bin frontend_cli` starts the [interactive CLI](../src/bin/frontend_cli.rs).
It uses the same in-process bridge as the app and defaults to GStreamer.
Try `snap` to inspect its state and `quit` to exit. It also reads commands
from a pipe.

### Remove saved data

**These launcher flags delete local data.** Check [data locations](INSTALL.md#data-locations)
before using them. The launcher lists the affected files and asks for confirmation.
`--yes` bypasses the prompt and is required without a terminal.

| Flag | Removes |
| --- | --- |
| `--nuke-db` | Library database, waveform cache and SQLite WAL and SHM files |
| `--nuke-session` | Saved queue and playback session |
| `--nuke-thumbnails` | Library thumbnails from older versions |
| `--nuke-all` | The three items above. Settings, embedded covers and the diagnostics log remain. |
| `--clear-diagnostics-log` | Current diagnostics log |

## Profiling

Use `./scripts/run-ui.sh --profile-logs` for UI timing. For a slow seek, start
with the [backend measurements](../scripts/perf/README.md#the-driver). For a
slow frame, [choose a rendering benchmark](PROFILING.md#rendering-benchmarks).
The [visualization architecture](VISUALIZATION_ARCHITECTURE.md) explains
which threads decode the audio and when the UI redraws.

## UI design

Follow the [design guide](UI_DESIGN.md) for sizing, colour, focus and motion.
Use the [capture harness](../tools/ui-capture/README.md#running) to review both
themes in a private desktop session. A focused run for dialogs is
`tools/ui-capture/shoot_round.sh r1 --focus-only dialogs`.

### Application icons

Edit each [hicolor SVG](../ui/assets/icons/hicolor) on its own pixel grid.
At 24 px, the window icon uses the 24 px drawing, while hicolor picks the
22 px drawing at both 1× and 2×.
Check both embedded and installed icons with
`ctest --test-dir ui/build -R '^ferrous_app_icon_tests$' --output-on-failure`.
CTest installs the desktop integration files in the build tree for this test.

## Translations

Use KI18n’s `ferrous` domain. Give each string a context and use plural forms for counts.

| Where | Example |
| --- | --- |
| QML | `I18n.i18nc("@action:button", "Save")` |
| QML count | `I18n.i18ncp("@info:status", "%1 track", "%1 tracks", count)` |
| JavaScript library | `.import FerrousUi 1.0 as FerrousUi`, then use `FerrousUi.I18n` |
| C++ | Include `<KLocalizedString>` and use `i18nc` or `i18ncp`. CMake sets `TRANSLATION_DOMAIN`. |

Keep logic independent of displayed text. Pass a code and arguments across the
bridge and translate them in the UI. See [Last.fm status codes](../src/lastfm/status.rs)
and [their display text](../ui/src/LastFmStatusText.cpp). For playback and scan
errors, see [BackendErrorText.cpp](../ui/src/BackendErrorText.cpp). The
[tag editor](../ui/src/TagEditorController.cpp) also uses the file’s failure
cause. Keep the system’s diagnostic detail separate for the log.

Use `./scripts/extract-messages.sh` to regenerate `po/ferrous.pot` locally.
It calls [KDE’s extraction script](../ui/Messages.sh).
Leave the generated file out of Git. These commands write it under `ui/build/po/`
and [test the translations](TESTING.md#translations).

```bash
cmake --build ui/build --target extract-messages
ctest --test-dir ui/build -R '^ferrous_(translation_template|i18n_tests)$' --output-on-failure
```

## Continuous integration

[CI](../.github/workflows/ci.yml) runs on pull requests, pushes to `main` and
the commit tagged for release. See [what each job tests](TESTING.md#continuous-integration)
for the toolchains, codecs and renderers that can differ from your machine.

When adding a dependency, update the [RPM spec](../packaging/rpm/ferrous.spec)
and [installation guide](INSTALL.md#build-dependencies) together. Tools used
only in CI go in the [CI image package list](../.github/ci-image/packages.sh).

## Packaging

- [Build an RPM locally](INSTALL.md#local-package-builds) or [build a Flatpak](../packaging/flatpak/README.md).
- <a id="prepare-a-release"></a>[Prepare a release](RELEASING.md#prepare-a-release) and preview the download links and highlights.
- <a id="what-the-tag-publishes"></a>[Check what the tag publishes](RELEASING.md#what-the-tag-publishes).
- <a id="fedora-version-changes"></a>[Update the Fedora build targets](RELEASING.md#fedora-version-changes) when support changes.
