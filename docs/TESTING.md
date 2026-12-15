# Testing Ferrous

[Choose a suite](DEVELOPMENT.md#validation) · [Rerun a UI test](#running-ui-tests) ·
[Investigate a skip](#when-a-test-skips) · [Rust backends](#rust-backends) · [Stress runs](#stress-runs) ·
[Write a test](#writing-tests) · [CI](#continuous-integration)

Run commands from the repository root. Examples use the default UI build directory.
If you set `FERROUS_UI_BUILD_DIR`, substitute that directory for `ui/build`.

## Running UI tests

Start with `./scripts/run-tests.sh --ui-only`. It configures CMake with profiling
off, builds the app, its Rust library and the tests, then runs CTest.
`./scripts/run-ui.sh` alone only builds the app and its dependencies.

| To rerun | Command |
| --- | --- |
| One CTest entry | `ctest --test-dir ui/build -R '^ferrous_qml_smoke_waveform_follow$' --output-on-failure` |
| All tests that failed last time | `ctest --test-dir ui/build --rerun-failed --output-on-failure` |
| All UI tests with full output, using the existing build | `./scripts/run-tests.sh --ui-only --no-configure --no-build --verbose` |
| The suite one process at a time | `CTEST_PARALLEL_LEVEL=1 ./scripts/run-tests.sh --ui-only` |

Use `ctest --test-dir ui/build -N` to list registered names. Large suites run in
**shards**. A failure in `ferrous_qml_smoke_waveform_shard_1_of_2` identifies
one part of the `waveform` area. To run that whole area or a single QTest
function, use the [test launcher](../ui/tests/own_directories.sh) directly.

```bash
ui/tests/own_directories.sh ui/build/ferrous_qml_smoke_tests -area waveform
ui/tests/own_directories.sh ui/build/ferrous_qml_smoke_tests waveformSceneGraphCloseSamplesLookAsBefore
```

By default the test script runs half the CPU count in parallel, capped at eight.
`CTEST_PARALLEL_LEVEL` changes the number of test processes. Use
[build slots](DEVELOPMENT.md#builds-in-several-checkouts-at-once) to limit simultaneous builds.

### When a test skips

| Test | Needs | Make a missing dependency fail the test |
| --- | --- | --- |
| AC-3 playback in the UI suite | `avdec_ac3` from `gstreamer1-plugin-libav` on Fedora | `FERROUS_TEST_REQUIRE_DECODERS=1` |
| Menu windows under KWin | `kwin_wayland`, `dbus-run-session` and a DRM render node (`/dev/dri/renderD*`) | `FERROUS_TEST_REQUIRE_KWIN=1` |

The [KWin launcher](../ui/tests/run_under_kwin.sh) checks menu placement and input
in a nested headless session. The first command runs the suite. The second runs
one submenu case.

```bash
ctest --test-dir ui/build -R '^ferrous_menu_window_tests$' --output-on-failure
ui/tests/run_under_kwin.sh ui/build/ferrous_menu_window_tests submenusOpenBesideTheirItemAndSwitch
```

Native OpenGL and Global Menu tests need a real window system. CI supplies one
with [Xvfb](../scripts/ci-native-ui-tests.sh). The [rendering benchmarks](PROFILING.md#rendering-benchmarks)
are opt-in and normally skip.

### Translations

After [marking strings for translation](DEVELOPMENT.md#translations), check both
`ferrous_translation_template` and `ferrous_i18n_tests`. The first checks extraction.
The second runs the interface with the `x-test` catalogue, which wraps translated
messages in `⟦⟧`. It uses `en_US.UTF-8` because gettext skips translations in the
C locale. Install `glibc-langpack-en` on Fedora.

## Rust backends

`./scripts/run-tests.sh --rust-only` runs formatting, `cargo check`, strict Clippy
on all targets, library and binary tests, then `cargo audit` using
[the project’s advisory exceptions](../.cargo/audit.toml). Clippy treats warnings
and the pedantic group as errors. Test code is exempt from the pedantic group.

For shared playback changes, run **both backends**. GStreamer exercises the
gapless handoff through `about-to-finish`. The mock backend has no such phase.

```bash
./scripts/run-tests.sh --rust-only
FERROUS_TEST_FEATURES=' ' ./scripts/run-tests.sh --rust-only
```

The single space matters. The script disables Cargo’s default features and always
adds `cli`. An unset or empty `FERROUS_TEST_FEATURES` adds `gst`. Whitespace alone
leaves just `cli`. For a single mock test, pass its name after
`ui/tests/own_directories.sh cargo test --no-default-features --features cli --lib`.

### Coverage

```bash
rustup component add llvm-tools-preview
cargo install cargo-llvm-cov
./scripts/run-tests.sh --rust-only --coverage
```

Coverage runs all workspace targets through `cargo llvm-cov`. The default minimum
is 35% line coverage. Set `FERROUS_COVERAGE_MIN` to change it.

## Stress runs

The [stress script](../scripts/stress-tests.sh) repeats suites at different levels
of parallelism. **Every third run adds CPU load** by default. Use `--load-every 0`
on a shared machine to vary parallelism without generating extra load.

```bash
./scripts/stress-tests.sh --suite mock --runs 10 --load-every 0
./scripts/stress-tests.sh --suite ctest --runs 5 --first 6 --no-build
```

Without arguments, the script builds each suite once and runs it 30 times. `--first`
continues the worker and load cycles at the given run number. Use `--no-build`
only with a current build.

| Suite | Default worker counts, in order | Override |
| --- | --- | --- |
| `gst` | 4, Rust default, 32 | `--threads` |
| `mock` | 1, Rust default, 32 | `--threads` |
| `ctest` | 1, 4, CPU count | `--jobs` |

Look in `target/stress/summary.txt` for the failed run’s settings, then open
`target/stress/<suite>-<number>.log`. Set `FERROUS_STRESS_DIR` to keep a run
separate. Any failed run gives the script a failing exit status.

For a GStreamer timeout, check the [pipeline report](../src/playback/pipeline_trace.rs)
for pending state changes and recent bus messages. Set `FERROUS_TEST_THREAD_DUMPS`
to an existing directory to collect thread stacks on a stall. This requires
`gdb` and permission for a child process to trace its parent.

## Writing tests

Use self-contained fixtures. A test must run without personal media, network
access or saved application state. Cover both Rust and Qt for a change that
crosses the bridge.

### Test isolation

[The test runner](../scripts/run-tests.sh) creates temporary XDG config, data,
cache and scratch directories and removes them on exit. Each CTest program
also gets its own directories and a [private D-Bus session](../ui/tests/session-bus.conf)
that starts no desktop services. Running CTest or `own_directories.sh` directly
leaves the temporary directories under `TMPDIR` or `/tmp`.

The build shares three resources across UI tests — compiled QML, a font
configuration and the GStreamer registry. Give tests that need exclusive
access a `RESOURCE_LOCK` or `RUN_SERIAL` in [CMake](../ui/CMakeLists.txt)
and explain why.

Before creating the Qt application, call a helper from
[TestSessionIsolation.h](../ui/tests/TestSessionIsolation.h). Use
`isolateFromDesktopSessionWithAppLook()` for the desktop controls style and
Breeze icons. Otherwise choose the style and icon theme your test needs.

### Where a new test goes

- **QML behavior.** Extend the appropriate `ui/tests/tst_qml_smoke_<area>.cpp`
  class. Shared smoke helpers live in [QmlSmokeTest.h](../ui/tests/QmlSmokeTest.h).
  Register a new area in [`kSmokeTestAreas`](../ui/tests/tst_qml_smoke.cpp) and
  [`FERROUS_QML_SMOKE_AREAS`](../ui/CMakeLists.txt).
- **App classes.** Add production sources to `ferrous_ui_core` once.
  `ferrous_add_app_test` links the library. Small standalone tests compile the
  few sources they need.
- **New QML files.** Register them with `qt_add_qml_module`. The module and cache
  tests check that Ferrous loads the module and links its bytecode. Use public Qt
  APIs so `<binary>_no_private_qt_api` passes.

| Need | Shared helper |
| --- | --- |
| Load the main window once and check several states | [TestMainWindow.h](../ui/tests/TestMainWindow.h) |
| Sample frames or step an animation | [TestMotion.h](../ui/tests/TestMotion.h) |
| Find items or measure contrast | [TestItems.h](../ui/tests/TestItems.h) and [TestColor.h](../ui/tests/TestColor.h) |
| Catch unexpected Qt warnings and errors | [TestMessages.h](../ui/tests/TestMessages.h) |
| Select the platform or isolate a test’s files | [TestPlatform.h](../ui/tests/TestPlatform.h) and [TestUserDirectories.h](../ui/tests/TestUserDirectories.h) |

### Timing and reliability

Wait for the condition the test needs with `QTRY_*`, `QTest::qWaitFor` or a
channel. Step time for animations and timers. A longer timeout can leave the
same race in place.

| Check | What to do |
| --- | --- |
| [Fixed waits](../scripts/fixed-waits.txt) | An increase fails validation. Lower the count when removing waits. |
| [Main window loads](../ui/tests/main-window-loads.txt) | Reuse a window with `runInTurn`. Set `FERROUS_TEST_MAIN_WINDOW_LOADS_LOG` to a file to count loads. Explain any necessary increase. |
| [UI time budget](../ui/tests/time-budget.txt) | CI warns when a function or its data rows exceed their budget. Check the slow rows in the QTest report. |

Aim for under ten seconds per Rust test in a parallel run. Split independent
real-time playback cases so they can run concurrently. Some multi-track handoff
tests need longer. This local command lists the 20 slowest library tests using
libtest’s unstable timing report. Enabling it can trigger a rebuild.

```bash
RUSTC_BOOTSTRAP=1 ui/tests/own_directories.sh cargo test --lib -- -Z unstable-options --report-time \
  | sed -nE 's/^test (.*) \.\.\. .* <([0-9.]+)s>$/\2 s  \1/p' \
  | LC_ALL=C sort -rn | sed -n '1,20p'
```

## Continuous integration

The [workflow](../.github/workflows/ci.yml) tests different builds so a failure
in just one job can narrow the search.

| Job | What differs |
| --- | --- |
| Rust lint | Formatting, Clippy with all features and with the mock backend, and audit on the pinned toolchain |
| Rust tests | GStreamer with profiling on both supported Fedoras, plus the mock backend and a GStreamer build with Fedora’s Rust on the older one |
| UI Debug | Full suite with assertions and profiling, split into two jobs. The second also runs native OpenGL and Global Menu tests. |
| UI RelWithDebInfo | Profiling off. Compiler and CMake warnings fail the build. Runs bridge, spectrogram and native tests. |
| [RPM release](RELEASING.md#what-the-tag-publishes) | Full CTest suite in the release build on each supported Fedora |

**Codec differences.** Rust GStreamer and UI Debug jobs use RPM Fusion’s full
FFmpeg. UI RelWithDebInfo and the RPM’s `%check` use Fedora’s FFmpeg.
CI’s UI jobs and the RPM require the playback test decoders.

**Test distribution.** [The splitter](../scripts/ci-ui-test-parts.sh) uses past
CTest durations to balance the Debug jobs. Within a sharded suite,
[TestShard.h](../ui/tests/TestShard.h) distributes test functions and data rows.
`<name>_shards_run_every_test` checks coverage. Both UI builds run CTest as an
unprivileged user so read-only files and folders exercise permission errors.
The time-budget job saves timings for later runs and [checks the combined
Debug QTest reports](../scripts/check-permission-tests.py) for all six tag
editor permission cases. A skipped or missing row fails the job.

### CI images

The [image workflow](../.github/workflows/ci-image.yml) rebuilds the Fedora
images weekly and when their inputs change. Pull requests build without
publishing. CI falls back to plain Fedora when it cannot pull the image, and
[installs missing dependencies](../.github/ci-image/packages.sh) when the package
lists have changed. Release RPMs always build on plain Fedora.

To reproduce the Fedora 44 image locally, use the [Containerfile](../.github/ci-image/Containerfile).

```bash
podman build -f .github/ci-image/Containerfile --build-arg FEDORA=44 -t ferrous-ci:f44 .
```
