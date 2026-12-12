# Development

Run commands from the repository root. See [installation](INSTALL.md) for build dependencies.

## Build and run

```bash
./scripts/run-ui.sh
./scripts/run-ui.sh --no-run
```

The launcher configures CMake, builds the Rust static library and the app, and launches the app unless `--no-run` is given. It builds only the `ferrous` target, not the tests; `./scripts/run-tests.sh` builds those in the same build directory. Set `CMAKE_BUILD_PARALLEL_LEVEL` to limit the build jobs. CMake builds the Rust library with `--locked` and the `cargo` it finds at configure time: `$CARGO` when set, otherwise the first `cargo` on the path, and `~/.cargo/bin/cargo` only when the path has none. Set the `FERROUS_CARGO` cache variable to choose another.

Repository scripts load optional `build.env` settings. Start with `cp build.env.example build.env` and replace the placeholder values. Last.fm builds need `FERROUS_LASTFM_API_KEY` and `FERROUS_LASTFM_SHARED_SECRET` at compile time; they are optional for other features. `FERROUS_DNF_CMD` overrides the local RPM installation command. Keep credentials out of version control.

Set `FERROUS_UI_BUILD_DIR` to use another UI build directory. Each UI build directory builds the Rust archive in its own Cargo target directory, `cargo/` inside it, so builds with and without profiling never link each other's archive; `CARGO_TARGET_DIR` does not move it, and the `FERROUS_CARGO_TARGET_DIR` cache variable does. The launcher also accepts `CMAKE_BUILD_TYPE` and `CMAKE_GENERATOR`.

Cargo's default features are `gst`, the GStreamer playback backend, and `cli`, the command-line frontend, so plain `cargo run`, `cargo test` and `cargo build` use GStreamer. Build with `--no-default-features --features cli` for the mock backend. `profiling-logs` adds the profiling output described below. The CMake build selects its own features. Release builds keep Rust line tables, so backtraces, coredumps and debuginfo packages show Rust files and line numbers.

## Validation

Install rustfmt, Clippy, and cargo-audit before running the checks:

```bash
rustup component add rustfmt clippy
cargo install cargo-audit
```

Use the repository script for validation:

| Change | Command |
| --- | --- |
| Rust/backend only | `./scripts/run-tests.sh --rust-only` |
| UI/QML only | `./scripts/run-tests.sh --ui-only` |
| Both stacks, build configuration, or uncertain scope | `./scripts/run-tests.sh` |

The Rust path runs formatting, `cargo check`, strict Clippy (`--all-targets -- -D warnings -D clippy::pedantic`; test code is exempt from the pedantic group only), tests, and cargo-audit with the ignore list in `.cargo/audit.toml`, in that order. CI runs the same Clippy and audit checks, and builds with `--locked`. The script builds without Cargo's default features and with `cli` and the features in `FERROUS_TEST_FEATURES`, `gst` unless set. The UI path configures and builds with CMake, then runs all registered Qt tests through CTest with offscreen rendering where configured. UI builds also rebuild the Rust static library. The script configures profiling logs off. Tests run with temporary `TMPDIR`, `XDG_CONFIG_HOME`, `XDG_DATA_HOME`, and `XDG_CACHE_HOME` directories that the script removes afterwards, and on a session bus that starts no services (`ui/tests/session-bus.conf`); Rust unit tests also resolve the XDG directories under a per-process temporary root regardless of the environment.

CTest runs the UI tests in parallel, as many at once as `CTEST_PARALLEL_LEVEL` says, or half the CPUs, at most 8, without it. The tests mostly wait on animations and timers, so the run takes about a fifth of the time it takes one test at a time, as long as the longest test; half the CPUs leaves room for other work, which would make the tests' timing less reliable. Each test program runs through `ui/tests/own_directories.sh`, which CMake sets as the tests' launcher (`CMAKE_TEST_LAUNCHER`, so the tests need CMake 3.29 or newer): it gives the program a `TMPDIR` and XDG config, data, and cache directories of its own, made empty in the run's `TMPDIR`, so that tests running at the same time share no settings, library, caches, or temporary files. It also runs the program on a session bus of its own (`dbus-run-session` with `ui/tests/session-bus.conf`), which has no service directories: a test never reaches the desktop's bus, nor starts a desktop service such as the desktop portal or the secret store, which would take the bus daemon's environment, with the real `HOME`, and outlive the bus. `ferrous_test_launcher_own_directories` checks that the bus refuses to start a service and that nothing of it outlives the program. Every test shares three things that are the build's, in `ui/build`, and never the user's: the compiled QML (`QML_DISK_CACHE_PATH`; Qt compiles a changed file again, which `ferrous_test_qml_disk_cache_follows_edits` checks), a font configuration of the system's fonts without the system's many rules (`FONTCONFIG_FILE`, from `ui/tests/fonts.conf.in`; `ferrous_test_fonts_resolve_as_the_systems` checks that the app's families resolve to the same fonts), and the GStreamer registry (`FERROUS_TEST_GSTREAMER_REGISTRY`, set as `GST_REGISTRY` by `ui/tests/TestUserDirectories.h`). A test that cannot run beside others needs `RUN_SERIAL` or a `RESOURCE_LOCK` in `ui/CMakeLists.txt`, with a comment that says why; none does yet. Only a failed test's output is shown, since the lines of tests that run at the same time are interleaved; `--verbose` shows every test's output (`ctest -V`).

```bash
CTEST_PARALLEL_LEVEL=1 ./scripts/run-tests.sh --ui-only    # one test at a time
./scripts/run-tests.sh --ui-only --no-configure --no-build --verbose
```

Running `ctest --test-dir ui/build` directly also gives each test program directories of its own, in `$TMPDIR` or `/tmp`, and leaves them there; `-j` runs tests in parallel. CI runs as many UI tests at a time as its runner has CPUs, since nothing else runs there, and the RPM spec's `%check` runs as many as RPM's build job count (`%{_smp_build_ncpus}`), when it's set. Its UI jobs compile through ccache, and the Rust library through sccache, whose objects each push to `main` saves for later runs; a pull request's run restores them and saves none. With Ninja, a test program's sources compile while Cargo builds the Rust library; only its link waits for it.

A UI test that plays a format whose GStreamer decoder may be missing skips without it: `gstreamerStoppedTrackPlaysAgainWithItsOverview` needs `avdec_ac3`, from the libav plugin (`gstreamer1-plugin-libav`; Fedora's own build has it). With `FERROUS_TEST_REQUIRE_DECODERS=1` it fails instead. CI's UI jobs and the RPM spec's `%check` set it, since they install the plugin, so that the test cannot stop running there unnoticed.

`ferrous_menu_window_tests` checks the menus' windows on KWin with real input, as the menus' tests in `ferrous_ui_menus_tests` cannot offscreen: that the menu bar's menus open under their titles, context menus at the pointer and submenus beside their item; that the pointer moves between the menu bar's menus; that a context menu opened while the last one closes shows; and that submenus switch and pick an item once. `ui/tests/run_under_kwin.sh` runs it in a nested, headless KWin (`kwin_wayland --virtual`) with a session bus and XDG directories of its own, so nothing shows on the desktop and nothing reaches a Ferrous that is running. The test moves KWin's pointer and presses its keys through KWin's fake-input protocol (`ui/tests/KWinFakeInput.h`), and reads where KWin shows each menu from KWin's own screenshots. It needs KWin (`kwin` on Fedora) and a DRM render node (`/dev/dri/renderD*`, which any GPU has), and skips without them: CI's runners have no render node, so CI skips it, as does the RPM spec's `%check`, which does not install KWin. With `FERROUS_TEST_REQUIRE_KWIN=1` a skip is a failure. It runs with the other UI tests, or alone:

```bash
ctest --test-dir ui/build -R '^ferrous_menu_window_tests$' --output-on-failure
ui/tests/run_under_kwin.sh ui/build/ferrous_menu_window_tests submenusOpenBesideTheirItemAndSwitch
```

The app's C++ classes build once, as the static library `ferrous_ui_core`, which the app and the test programs that use those classes link (`ferrous_add_app_test` in `ui/CMakeLists.txt`). Add a new class's source to the library, not to each program: configuring fails for a program that links the library and also compiles one of its sources. The small unit tests, such as `ferrous_playback_clock_tests`, compile the few sources they test themselves and don't link the library.

Helpers that more than one test program uses are in headers in `ui/tests/`, each defined once: `TestMessages.h` captures the warnings and errors that Qt logs, so that a test fails for one it does not expect; `TestColor.h` has the contrast and colour arithmetic; `TestItems.h` finds items by name and tells where they are; `TestMotion.h` samples the frames a window draws and steps animation time; `TestSessionIsolation.h` keeps a test independent of the desktop session it runs in (call it in `main()` before the application exists); `TestPlatform.h` draws offscreen by default; `TestUserDirectories.h` gives a test empty XDG directories; and `TestMainWindow.h` loads the main window with its fallback bridge. Add a helper to one of them rather than copying it into another test file.

The QML smoke tests are one binary, `ferrous_qml_smoke_tests`, with its tests grouped by area. Each test class is in a file of its own, `ui/tests/tst_qml_smoke_<name>.cpp`, with the helpers only its tests use; `ui/tests/QmlSmokeTest.h` has the base class and the helpers that more than one class uses, and `ui/tests/tst_qml_smoke.cpp` has `main()` and the classes of each area. The files compile in parallel, and a change to one recompiles only that file. Each class has an area of its own, such as `spectrogram`, `spectrogram_playback`, `waveform` and `waveform_scene_graph`; an area may have more than one, which run in turn in its process, but CI's per-function report keeps only the last class's times then. Add a new test to the class of its area in the file whose topic fits, and a new class to `kSmokeTestAreas`. CTest runs each area as `ferrous_qml_smoke_<area>`, in a process of its own (or, for a sharded area, one per shard) and with a timeout, so a crash or hang costs only that area's results; `ctest --test-dir ui/build -R '^ferrous_qml_smoke_waveform_follow$'` runs one. Run the binary with `-area <name>` for one area, or with test function names as any Qt test. Offscreen, the spectrogram draws its canvas in tiles, as it does with any renderer but OpenGL; CI also runs the spectrogram's pixel comparisons natively with OpenGL, where its canvas is in textures updated in place. `ferrous_qml_module_tests` loads the QML module that the app links, so it fails for a QML file missing from `qt_add_qml_module` in `ui/CMakeLists.txt`; `ferrous_qml_cache_linked` checks that the app has the module's compiled QML. The QML compiles to bytecode only, not to C++: compiled bindings call Qt's private API, whose symbols carry the exact Qt minor version, so the package would need a rebuild for each Qt update. `<binary>_no_private_qt_api` fails for any executable of the build that refers to Qt's private API; use public API instead. Qt test binaries draw offscreen unless `QT_QPA_PLATFORM` or `-platform` chooses another platform, so running one directly opens no windows. Tests that step animation time with `SteppedAnimationDriver` (`ui/tests/TestMotion.h`) run Qt Quick's basic render loop whatever `QSG_RENDER_LOOP` says, as `ferrous_ui_motion_tests` does: Qt takes an animation driver of the test's own only while the render loop has installed none. CTest runs `ferrous_ui_motion_tests`, `ferrous_ui_main_window_tests`, `ferrous_ui_dialogs_tests` and the smoke tests' `transport_input`, `waveform`, `album_art` and `tag_editor` areas in shards, `<name>_shard_<k>_of_<n>`, in parallel: with `FERROUS_TEST_SHARD=<k>/<n>`, the binary runs every n-th of the tests that `-datatags` lists (functions without data, and rows of data-driven ones), from the k-th, and without the variable, all of them (`ui/tests/TestShard.h`). `<name>_shards_run_every_test` checks that the shards together run each test once. The tests' own sources build with `-Og -g1` whatever the build type but Debug, as their run time is the QML's they load: optimised with full debug info, the largest took over a minute each to build.

Keep Clippy and audit enabled. Fix failures and new warnings; report checks that could not run. For documentation-only changes, verify commands and claims against the source, check relative links, and run `git diff --check`.

CI also tests the mock playback backend. To exercise that path locally through the script:

```bash
FERROUS_TEST_FEATURES=' ' ./scripts/run-tests.sh --rust-only
```

The single space deliberately selects no backend feature; an empty value falls back to `gst` in the script. Add this run when changing shared playback behavior or mock-only tests. Without the script, `cargo test --no-default-features --features cli` tests the mock backend.

Three checks keep the tests fast (#994). `ferrous_test_fixed_waits` fails when the tests have more fixed real-time waits of a kind than [`scripts/fixed-waits.txt`](../scripts/fixed-waits.txt) allows: `QTest::qWait` with a literal of 50 ms or more or with a computed time, `qSleep`, `msleep`/`usleep`/`sleep_for`, `framesOver`, and `thread::sleep` in Rust test code. Wait for the condition (`QTRY_*`, `QTest::qWaitFor`, a channel) or step time instead, and lower the number when you remove waits. In CI, each UI test function should keep within the budget in [`ui/tests/time-budget.txt`](../ui/tests/time-budget.txt), for a row and for all its rows together, unless the file allows it with a reason; CI warns for one over it, rather than failing, as a function's time varies up to twofold between GitHub's runners. Each UI test process may load `Main.qml` no more times than [`ui/tests/main-window-loads.txt`](../ui/tests/main-window-loads.txt) allows it, none where the file doesn't name it: a load costs about half a second, and the first load past the budget fails its test function. Check more in a window the test has loaded (`runInTurn` in `ui/tests/TestMainWindow.h`) rather than load one for each row or check, or raise the budget with the reason in the commit. To count each test's loads, run `ctest` with `FERROUS_TEST_MAIN_WINDOW_LOADS_LOG` set to a file, which lists them as `<test> <loads>`.

A Rust test should take at most 10 s in a full parallel run. The GStreamer engine tests play their fixtures in real time, so a test that loops over cases runs each case as a `#[test]` of its own (`test_on_each_output!` and the helpers in `engine_tests`) to let them run in parallel, and a track that only has to start a pipeline run lasts 4 s, the shortest that run's path allows (see `Fixtures::wav`). The known exceptions play three tracks through in real time to check their handoffs: `marking_a_row_with_shuffle_on_drops_the_staged_pick_and_keeps_the_round`, `a_jump_to_a_row_with_shuffle_on_drops_the_staged_pick_and_keeps_the_round`, `an_undo_that_puts_back_a_marked_copy_of_the_staged_file_keeps_the_handoff` and `replay_gain::each_gapless_successor_plays_at_its_own_gain_from_its_first_sample`; the FLAC seek tests that wait for their frame (`a_flac_seek_waiting_for_its_frame_*`) take about 10 s. `run-tests.sh` does not enforce the budget: libtest reports a test's time only with its unstable `--report-time`, and the real-time tests' times rise with the machine's load, so a hard limit would fail on a busy runner rather than for a slow test. To list the slowest tests:

```bash
RUSTC_BOOTSTRAP=1 cargo test --lib -- -Z unstable-options --report-time 2>/dev/null \
  | grep -E '^test .* <[0-9.]+s>$' | sed -E 's/.*<([0-9.]+)s>$/\1 &/' | sort -rn | head -20
```

Optional coverage gate (default minimum line coverage: 35%, overridden by `FERROUS_COVERAGE_MIN`):

```bash
rustup component add llvm-tools-preview
cargo install cargo-llvm-cov
./scripts/run-tests.sh --rust-only --coverage
```

### Continuous integration

The [CI workflow](../.github/workflows/ci.yml) runs on each pull request and each push to `main`, and on the tagged commit of a release. Its jobs:

| Job | What it checks |
| --- | --- |
| Rust Lint | Formatting, Clippy with all features and with the mock backend's, and cargo-audit, on the pinned toolchain |
| Rust Tests (GStreamer backend, profiling instrumentation), Fedora 44 and 45 | The backend's tests with the profiling instrumentation built in, on the pinned toolchain, against each supported Fedora's libraries |
| Rust Tests (mock backend) | The mock playback backend, which links no GStreamer, on Fedora 44 |
| Rust Tests (GStreamer backend) (Fedora Rust) | The backend as the release builds it: Fedora's Rust, without the instrumentation |
| Restore UI Test Times | Each UI test's time in the latest run, the pull request's own or else `main`'s, which the UI parts split the tests by |
| UI Tests (Debug, profiling, part 1 and 2 of 2) | The whole UI suite in a Debug build with the profiling instrumentation, so that `Q_ASSERT` fires. The parts split the tests so that each takes about as long by those times, the longest first (`scripts/ci-ui-test-parts.sh`); a test without a time of its own, such as a new one, gets its shards' share or the median. Part 2 also runs the tests that need a native platform, the OpenGL rendering and Global Menu tests, under Xvfb (`scripts/ci-native-ui-tests.sh`) |
| UI Test Time Budget | Each UI test function's time, from both parts' QTest reports, against `ui/tests/time-budget.txt` (`scripts/check-test-time-budget.sh`); it saves the tests' times for the next runs |
| UI Build (RelWithDebInfo, no profiling) + Its Tests | The release's build type, which must build without compiler or CMake warnings, the tests whose code the instrumentation changes, `ferrous_bridge_client_tests` and the smoke tests' `spectrogram` areas, and the native platform's tests |

The whole CTest suite runs in the release's build type in the RPM spec's `%check`, when the [release workflow](../.github/workflows/release.yml) builds the packages, rather than on each pull request. The Rust GStreamer tests and the Debug UI tests play through RPM Fusion's full FFmpeg; the RelWithDebInfo job and `%check` use Fedora's own.

The jobs run in CI's container image, `ghcr.io/tiaxi/ferrous-ci:f44` and `:f45`: Fedora with the RPM spec's BuildRequires and the tools only CI needs, which [`.github/ci-image/packages.sh`](../.github/ci-image/packages.sh) lists, so that a job does not install them from Fedora's mirrors. It has only Fedora's own packages, as the image is public: the jobs that need RPM Fusion's FFmpeg, which is patent-encumbered, add it when they start (`packages.sh rpmfusion`). The [CI image workflow](../.github/workflows/ci-image.yml) builds the image with [its Containerfile](../.github/ci-image/Containerfile) each week and when a push to `main` changes the Containerfile, `packages.sh` or the spec; a pull request that changes them builds it without pushing it. CI's first job checks that each image can be pulled; where one cannot, as before its first build, the jobs run on plain Fedora and install the packages themselves. A job also installs them when its checkout's package lists differ from the image's, as in a pull request that adds a dependency. A new package on ghcr.io is private, and CI pulls only public ones, so after the image's first push its package must be made public once, in the package's settings. To build the image locally:

```bash
podman build -f .github/ci-image/Containerfile --build-arg FEDORA=44 -t ferrous-ci:f44 .
```

The release builds its packages on plain Fedora with only the spec's BuildRequires, not in CI's image, so that a missing BuildRequires fails there.

### Builds in several checkouts at once

Builds and test runs in several checkouts or worktrees at once, for example by agents working in parallel, can together take more memory than the machine has: some test sources take over 1 GB per compiler process. `./scripts/build-slot.sh <command> [args...]` runs a command once it holds one of a fixed number of slots, which every checkout of the same user shares, and waits for one to come free otherwise:

```bash
./scripts/build-slot.sh ./scripts/run-tests.sh --ui-only
BUILD_SLOTS=1 BUILD_SLOT_JOBS=4 ./scripts/build-slot.sh cargo test
```

`BUILD_SLOTS` sets the number of slots, 2 by default; the commands sharing them should agree on it. The slots are lock files in `~/.cache/build-slot` of the account's home directory, whatever `HOME` and `XDG_CACHE_HOME` say, as test and app runs often point those at temporary directories; `BUILD_SLOT_DIR` chooses another directory. `BUILD_SLOT_JOBS` sets `CMAKE_BUILD_PARALLEL_LEVEL` and `CARGO_BUILD_JOBS` where they are not already set; without it, the job counts are left alone. The command runs `BUILD_SLOT_NICE` steps nicer, 10 by default. With ccache installed, the script points CMake's C and C++ compiler launchers at it, unless they are set (empty ones build without it), and sets `CCACHE_BASEDIR` to `HOME` unless it is set (an empty one turns ccache's path rewriting off), so that checkouts can share compiled objects; CMake reads the launchers when it first configures a build directory. Builds with debug info, which the tests' sources always have, share objects across checkouts only with ccache's `hash_dir` off (`CCACHE_NOHASHDIR=true`), at the cost of debug info that names the directory of the checkout that compiled them first; the script leaves that choice to you. The command does not inherit the lock, so a process it leaves running does not keep its slot, and a signal to the script alone waits for the command to exit before the slot is given back. The script exits with the command's status.

### Stress runs

Timing-sensitive tests fail only now and then, mostly on a loaded machine. `./scripts/stress-tests.sh` runs the suites again and again to find them: the Rust tests with the GStreamer backend (`gst`) and with the mock backend (`mock`), and the CTest tests (`ctest`), 30 times each by default. It builds first unless given `--no-build`. Run *i* of a suite uses the *i*-th value of its parallelism list, cycling: `--test-threads` 1, libtest's default and 32 for the mock backend; 4, the default and 32 for GStreamer, whose tests play their fixtures in real time; and `ctest -j` 1, 4 and the number of CPUs. Every third run is under load, from `stress-ng --cpu` with twice as many workers as CPUs, or busy shell loops without `stress-ng`; the load ends with the run.

```bash
./scripts/stress-tests.sh                             # 30 runs of each suite
./scripts/stress-tests.sh --suite mock --runs 10      # one suite
./scripts/stress-tests.sh --suite ctest --runs 5 --first 6 --no-build
```

`--first` numbers the runs from another index, so a long loop can be split into several invocations that keep the cycle of parallelism and load. Each run writes its log to `target/stress/<suite>-<i>.log` and appends a line to `target/stress/summary.txt` with its parallelism, whether it was loaded, the load average at its start and end, and its duration; a failed run adds the tests that failed. The runs use throwaway user and temporary directories, as `run-tests.sh` does, and the script exits with a failure when any run failed. `--help` lists the other options.

Fix a test that fails there where its timing assumption is: wait for the signal, state or message it needs instead of a fixed time, drive time the test sets (`TestTime` and the clocks' time sources in the Qt tests) instead of the wall clock, and isolate tests that share global state. A longer timeout alone does not fix it.

## Debugging

The backend CLI uses the in-process bridge without Qt:

```bash
cargo run --bin frontend_cli
```

It prints its commands at startup and reads them from standard input until `quit` or the end of the input, so it also takes commands from a pipe. These cover playback, seeking, volume, display settings, and snapshots; the UI does not launch this CLI as a subprocess.

For crash investigation, `./scripts/run-ui.sh --coredump` enables core dumps and prints `coredumpctl` commands.

The launcher also provides cleanup options that delete local app state:

| Option | Deletes |
| --- | --- |
| `--nuke-db` | Library database, including waveform cache, and SQLite WAL/SHM files |
| `--nuke-session` | Saved queue/session |
| `--nuke-thumbnails` | Library thumbnail cache that older versions kept under `$XDG_CACHE_HOME/ferrous` |
| `--nuke-all` | All three of the above; settings and embedded cover cache remain |
| `--clear-diagnostics-log` | Current diagnostics log |

The launcher lists what these options would delete and asks before deleting it. Pass `--yes` to delete without asking; without a terminal, the options need it. See [data locations](INSTALL.md#data-locations). Use `./scripts/run-ui.sh --help` for the complete launcher interface.

A GStreamer test that times out reports its pipeline's state, the elements still changing state, and its latest bus messages. Starving the tests of CPU makes stalls more likely, for example with `taskset -c 0,1 cargo test --features gst --lib -- --test-threads=4`. With `FERROUS_TEST_THREAD_DUMPS` set to a directory, the report also names a file there with the `gdb` stacks of every thread, taken while the pipeline stalls. This needs `gdb` and a `ptrace` scope that lets a process trace its parent (`kernel.yama.ptrace_scope` 0).

## Profiling

See [visualization architecture](VISUALIZATION_ARCHITECTURE.md) for decoder ownership, cache budgets, cancellation, and visibility scheduling.

Profiling logs are disabled at compile time by default. To build and run with UI instrumentation:

```bash
./scripts/run-ui.sh --profile-logs
```

This enables `FERROUS_ENABLE_PROFILE_LOGS` and launches with `FERROUS_PROFILE_UI=1` unless already set. For Rust backend profiling:

```bash
FERROUS_PROFILE=1 cargo run --bin frontend_cli --features profiling-logs
```

With a profiling build, these runtime variables select additional output:

| Variable | Purpose |
| --- | --- |
| `FERROUS_PROFILE_UI=1` | UI timing and seek diagnostics |
| `FERROUS_PROFILE=1` | Backend timing logs and UI profiling |
| `FERROUS_PROFILE_WAVEFORM=1` | Waveform editor timing logs |
| `FERROUS_SEARCH_PROFILE=1` | Rust search timing |
| `FERROUS_PROFILE_SPECTROGRAM_TRACE=1` | Detailed UI spectrogram traces |
| `FERROUS_PROFILE_HEARTBEAT_TRACE=1` | Detailed Rust heartbeat traces |

The desktop app copies console output to the diagnostics log available through **Help › Diagnostics…**. Waveform editor entries use the `[ui-waveform-editor]` prefix.

Recent Issues shows only errors that get in the user's way, such as a track that can't be played, a setting that wasn't saved, or Last.fm needing to be reconnected, and errors in Ferrous's own logic. `BridgeClient::reportError` writes each of them to the diagnostics log too, as `[<category>] error: <message> (<file>)` or `warning:`. What the user need not act on, such as a temporary Last.fm failure that is retried or a fallback that works, goes to the log only: the backend writes it to standard error with `log_warning` or `log_info` (`src/frontend_bridge/errors.rs`), as `[ferrous] [<category>] warning: <message>`. Routine activity worth tracing is logged with `log_info` as `[ferrous] [<category>] info: <message>`: each Last.fm Now Playing update and scrobble batch, with the tracks and Last.fm's answer, but never a key, secret, or request signature. An error that never reaches the UI, because the channel to it is closed, it gave way to the count of earlier errors, or the app quit before the UI took it, is logged by the backend in the same form, so each error is logged once.

The log reads as a trace of what the app did, one line per event and never one per frame, tick or snapshot; the profiling logs above cover timing. At info level it has:

- **Startup and shutdown:** the UI's `[app] info: Ferrous <version> started: …` line, with the Qt and KDE Frameworks versions, the desktop, Qt platform, style, icon theme and locale, and the backend's `[ferrous] [system] info: Backend started: …` line, with the compiler and GStreamer versions and the config, data and cache folders. A clean quit ends with `Backend stopped cleanly: …` and `[app] info: Ferrous quit cleanly.`
- **Playback:** each track start and how it began (`user`, `gapless`, `next in queue`, `Repeat-One`, `restored session`), playing, pausing and resuming with the position, stopping, each seek that lands, and repeat and shuffle changes. Playback errors are logged as errors. Each MPRIS command a client sends, such as a media key's, is an `[mpris] info:` line. Ferrous plays to the audio server's default output and leaves the output device to it, so device changes are not logged.
- **Library:** each scan's start and end, with its root, the files it added, changed and removed, and how long it took; what asked for it, when not the user: the start of watching, the 30-minute check of roots that are not watched, mount changes, or more file changes than the watches can follow. A scan of the files the watches saw change logs as `Scanning <n> changed paths in "<root>"`. Roots that become unavailable or available again, and roots that cannot be watched. Root changes and rescans the user asks for.
- **Tags:** each tag save, with its fields and files, each rename, and each file that failed.
- **Analysis:** a waveform decode that stopped at a read error, once per play. A file that is cut off is shown in Recent Issues, so it is logged as a warning.
- **Last.fm:** authentication changes, besides the Now Playing and scrobble lines above.
- **Settings:** each save of the settings logs the keys it changed with their new values, such as `Settings changed: fft_size=4096.` The Last.fm user name is logged only as changed.

Log lines quote paths in double quotes. `FERROUS_LOG=debug` adds `debug:` lines: each command the UI sends the backend, cut to 400 characters, and the UI's screens and platform theme at startup. The log keeps full paths, since it stays on the user's machine; **Copy Without Paths** in the Diagnostics dialog copies it with each path in a library root replaced by `<library N>/…`, any other path by `<path>`, and a quoted file name by `<file>`, keeping their extensions, for a bug report (`DiagnosticsLog::withoutPaths`). It keeps Ferrous's own folders, with the home folder as `~`, and system paths. It removes only paths and file names: the artists and titles in the Last.fm lines stay. Log lines quote a path in double quotes with its `"` and `\` escaped by a backslash (`quoted_path` in Rust, `DiagnosticsLog::quotedPath` in C++), as Rust's `{:?}` does; a quoted path with other quotes after it on its line, which a path an older build logged with unescaped quotes in it would look like, is redacted to the end of the line, unless it is one of Ferrous's own folders, so a line that quotes several library paths keeps only the first one's placeholder. The Last.fm account name is never logged. The UI writes its log lines, and reads the log for the Diagnostics dialog, on a thread of its own (`DiagnosticsLog::Writer`), so neither logging nor opening the dialog waits for the disk. The console output, which `ConsoleTee` copies on threads of its own, goes through the same queue as the UI's lines (`DiagnosticsLog::LineQueue`), which stamps each line as it queues it, so the file and the dialog list both in the order they were logged. The UI's lines go to the file a batch at a time; the console's go at once, with the UI's that waited before them, so the file has them while the GUI thread hangs. When the process aborts, the file has only what the writer appended before it ended. While the dialog is open, the lines reach it in batches (`BridgeClient::diagnosticsLinesAdded`), after the rest, and its copies include them.

To measure spectrogram CPU projection with synthetic resident data after a UI test build:

```bash
FERROUS_BENCHMARK_SPECTROGRAM=1 QT_QPA_PLATFORM=offscreen \
  ./ui/build/ferrous_qml_smoke_tests spectrogramRebuildBenchmark
```

This optional benchmark covers two FFT sizes, two pane heights, and linear/logarithmic frequency scales at 3440 pixels wide. For each, it reports the time to rasterize a full canvas on a worker (`raster_ms`), the render sync's time to hand that work to a worker (`request_ms`), the UI thread's time to put the result in place (`install_ms`), the render sync's time to pass its tiles on for upload (`handoff_ms`), and an image checksum. It excludes decoding, transport, and GPU uploads. Use the same optimized build and machine for comparisons; normal test runs skip it.

The canvas is drawn at device pixels. Add `FERROUS_BENCHMARK_SPECTROGRAM_SCALE=2` (or `1.5`, `1.25`) to measure it at that device pixel ratio: the panes keep their logical size and the canvas gets that many device pixels to a logical one. Under `QT_QPA_PLATFORM=offscreen`, the smoke tests add offscreen screens at 2, 1.5 and 1.25 beside the default one, which the HiDPI tests and the windowed parts of this benchmark move their windows to; they skip without them.

`spectrogramOverlayBenchmark` takes the same two variables. It measures the render sync's share of a 3440×719 pane's grid and crosshair overlays, with both grids and their labels shown: an ordinary frame, a time-grid refresh, a refresh of both grids, a crosshair move and a resize frame, as `mean_ms` and `worst_ms`.

`spectrogramPlaybackBenchmark` takes them too. It plays a 1720×719 pane rolling, centered and scrolling, centered with the whole track in view, and centered with both grids, time labels and the pointer over it. For each, it reports the frames the window draws a second of real playback (`frames_per_s`) and the renderer's mean time for them, then, over 120 frames 1/60 s apart, the canvas textures made a frame (`textures_per_frame`), the uploads into canvas textures kept from frame to frame (`uploads_per_frame`), the canvas pixels passed on for both (`texture_kib_per_frame`), the overlay textures made and their size, the texture nodes changed a frame, and the render sync's time. With OpenGL, the canvas is in textures updated in place, which needs a native platform (`QT_QPA_PLATFORM=xcb QT_QUICK_BACKEND=rhi QSG_RHI_BACKEND=opengl`); with other renderers, including the offscreen platform's, in tiles made again when they change.

`spectrogramRingChangeBenchmark` times the first data of a track change and of an FFT size switch for a 3440-pixel stereo pane, rolling and centered, each making room for a new ring at the lookahead budget, as `first_chunk_ms` and `fft_switch_ms` (median and worst).

To compare waveform CPU painting with scene graph preparation using synthetic resident data:

```bash
FERROUS_BENCHMARK_WAVEFORM=1 QT_QPA_PLATFORM=xcb QT_QUICK_BACKEND=rhi \
  QSG_RHI_BACKEND=opengl QSG_RENDER_LOOP=basic \
  ./ui/build/ferrous_qml_smoke_tests waveformSceneGraphBenchmark
```

This optional benchmark uses 1200×180 and 3440×1440 viewports at overview, intermediate, and sample zoom levels, without and with the grid and its labels. It reports CPU milliseconds per frame and texture creation requests/payload bytes after warmup. It excludes decoding, GPU submission, presentation, and display refresh limits; it does not measure displayed FPS. Use the same optimized build, machine, and renderer for comparisons. The native command requires an X display (Xvfb works for automated checks); use `QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software` to measure the software fallback.

With the same variable, `waveformEditorPlaybackBenchmark` reports the frames a window draws a second while a four-minute track plays, over the whole track and zoomed in.

The waveform editor retains image tiles in the scene graph and moves their source coordinates during playback. While playing, a pool of worker threads makes every playback tile the view lacks, and those playback reaches in the next 50 ms, from a copy of the detail they show; a deep zoom moves the view on by more than its width a frame. Until a tile arrives, the frame draws the detail's envelope, its lowest and highest value in each column, in its place, so no tile is rasterized while the GUI thread waits for the frame and the view is never empty. Tiles come in strips no taller than 2048 device pixels, which the scene graph takes as textures without copying them. Samples 2 logical pixels apart or more, which show markers, are drawn directly as geometry at any scale rather than in tiles: rasterizing their markers again each frame costs more. That geometry is kept from frame to frame in chunks of 512 device columns along the track, each built once in coordinates of its own and moved into the view by a translation, the view moving whole device columns; a frame builds only the chunks that come into view and drops those that leave it. A frame that moved on by the view's width or more since the last, as frames slower than the view can be followed in do at the deepest zoom of a 96 kHz track, builds each chunk for the samples the view shows alone, as no later frame shows them; the frames after it do so until one moves on by less than 80% of the width, so that a view moving on by about its width a frame does not switch between the two and build every chunk again each time. A chunk draws the markers of the samples it owns, by frame of the track, and the segments from them, with three samples either side as context for their joins and curves, so that chunks meet as one stroke. Chunks are built again when anything they show changes: the zoom, scale, size, lanes, view mode, muted or soloed channels, the file or its sample rate, a jump of the playback clock, or a new detail window holding more of the samples a chunk takes shape from. Each chunk is in a transform node that Qt's renderer makes a batch root once it moves, so that moving it changes a matrix; these nodes are reused for later chunks rather than added and removed, which would rebuild the renderer's batches. `waveformEditorDeepZoomPlaybackBenchmark` reports the time a frame of a 3440×1412 view at 2x spends drawing the waveform at several zooms while playing, after a seek, at 120 and 360 frames a second, with the variable above, and the geometry vertices it draws, the bytes it uploads, and the chunks it builds a frame. Native sample curves and markers use antialiased geometry, in nodes of at most 65,532 vertices: Qt's renderer merges such nodes with 16-bit indices, so the vertices of a larger one past 65,535 would not be drawn. Samples closer than 4.2 logical pixels are joined by straight segments rather than curves, and their markers are squares in whole device pixels, one quad each rather than 30 antialiased vertices: there a marker is as wide as the interval to the next sample, so the curve's bends do not show. Each segment's stroke takes its own normal, so that steep segments keep the pen's width; gentle bends are mitred and sharper ones bevelled, as QPainter joins them. `waveformSceneGraphCloseSamplesLookAsBefore` draws the geometry as a GPU would and compares it with the curves and antialiased markers; with `FERROUS_WAVEFORM_GRAB_DIR` set to a directory, it saves both pictures there. `waveformSceneGraphSampleChunkBoundariesDoNotShow` compares frames drawn in chunks with the same frames drawn whole, and saves both there too. Labels use a bounded raster cache and are laid out only when first drawn. The software renderer keeps a single raster pass at sample zoom. Texture resources belong to the render node and are recreated with the window's scene graph. CI compares the native output with the shared raster reference at 1× and 2× scaling, including rulers, crosshairs, split channels, and texture tile boundaries.

For backend measurements (analysis throughput per file, seek latency, waveform detail windows, and the app's per-thread CPU and wakeups), see the harness in [`scripts/perf`](../scripts/perf/README.md); for the desktop app's frame rate, uploads and GUI-thread stalls on the real display, its [UI harness](../scripts/perf/README-ui.md).

For screenshots of the whole interface, see the UI capture harness in [`tools/ui-capture`](../tools/ui-capture/README.md). It builds a source tree, shoots each UI state in both Breeze themes and records transitions frame by frame, in a nested headless KWin and a private D-Bus session. It then reports clipped text, contrast, and motion, and packs the images for review. `tools/ui-capture/shoot_round.sh <round> --focus-only dialogs` captures one area in a few minutes. The harness is optional and needs the [optional developer tools](INSTALL.md#optional-developer-tools), including GStreamer's `fakeaudiosink` (`gstreamer1-plugins-bad-free` on Fedora), without which it refuses to start the app; neither CI nor the tests run it.

Other useful runtime controls:

| Variable | Purpose / default |
| --- | --- |
| `FERROUS_UI_SHOW_FPS=1` | Show spectrogram FPS on startup |
| `FERROUS_UI_PAINT_FBO=1` | Request framebuffer rendering for the waveform overview |
| `FERROUS_UI_SEARCH_DEBOUNCE_MS` | UI search debounce, 40 ms |
| `FERROUS_BRIDGE_PLAYING_HEARTBEAT_MS` | Playback heartbeat, 40 ms |
| `FERROUS_BRIDGE_PAUSED_HEARTBEAT_MS` | Paused heartbeat, 333 ms |
| `FERROUS_BRIDGE_ANALYSIS_SNAPSHOT_MS` | Analysis snapshot interval, 16 ms |

## UI design

Follow the [UI design rules](UI_DESIGN.md) for colour tokens, sizing at large fonts, dialogs, states and motion. The same page lists what was tried and rejected, and why.

## Translations

Ferrous translates its interface with [KI18n](https://invent.kde.org/frameworks/ki18n), from the `ferrous` gettext domain. There are no translations yet; the template and the code paths are in place.

- QML marks a string with the `I18n` singleton of `FerrousUi 1.0`, with one of KI18n's semantic context markers: `I18n.i18nc("@action:button", "Save")`. Counts use the plural forms, `I18n.i18ncp("@info:status", "%1 track", "%1 tracks", count)`, never a hand-built plural. JavaScript libraries import the module: `.import FerrousUi 1.0 as FerrousUi`.
- C++ uses `i18nc()` and `i18ncp()` from `<KLocalizedString>`; CMake sets `TRANSLATION_DOMAIN` for every target.
- Logic never compares or parses shown text. Pass codes, enums, or properties, and turn them into text only for display.
- Messages from the Rust backend, such as playback, scan, and tag errors, are still English. Translating them is a follow-up: the backend would send a code and its arguments, for the UI to translate. A failed tag save or rename already sends a `cause` code beside its message where the step and the system's error make the cause sure (`src/edit_failure.rs`). `failureCauseText()` in `TagEditorController` puts it in words for Tag Change Details. An error without a code shows no cause. A failed save before quitting sends what it couldn't save and, once for each folder and cause, the cause and the folder (`src/save_cause.rs`, `src/frontend_bridge/quit_failure.rs`), and `QuitSaveFailedDialog` words them, with the system's text behind Details. Last.fm's status line on Configure's Last.fm page is sent as a kind and its values (`src/lastfm/status.rs`), and `lastFmStatusText()` in `ui/src/LastFmStatusText.cpp` words it, with the track, the path or the system's reason in it as they are. An error for Recent Issues can carry the system's text apart from its message (`BridgeError::detail`), which the entry shows on a line of its own; a failed save of the settings or the queue does, and so does a track that failed to play, whose rows in the queue and the library give that reason.

To write the translation template, `po/ferrous.pot`, which is not committed:

```bash
./scripts/extract-messages.sh
# Or into ui/build/po/ferrous.pot:
cmake --build ui/build --target extract-messages
```

The script runs `ui/Messages.sh`, the extraction script that KDE's translation tooling looks for, with `xgettext` and KI18n's keywords. The `ferrous_translation_template` test checks the template, and `ferrous_i18n_tests` runs the interface under `x-test`, a pseudo-translation made at build time that wraps every message in `⟦` and `⟧`. Gettext translates nothing under the C locale, so that test runs in `en_US.UTF-8` (`glibc-langpack-en` on Fedora).

## Packaging

See [local package builds](INSTALL.md#local-package-builds) for RPM instructions. `./scripts/install-rpm.sh` installs the newest local RPM without rebuilding it. `./scripts/smoke-test-rpm.sh [rpm-path]` installs the newest local RPM, or the given one, in a fresh Fedora container with podman and network access, then validates the installed files and checks that Ferrous starts. It takes the Fedora release from the package's dist tag; a release package has none, so pass `--fedora <version>` for it. The checks inside the container are `scripts/check-rpm-install.sh`, which the release workflow runs too.

The Flatpak's manifest, its vendored crate list and how to build, lint and maintain it are in [packaging/flatpak](../packaging/flatpak/README.md). After a change to the crates in `Cargo.lock`, run `packaging/flatpak/update-cargo-sources.sh` and commit `packaging/flatpak/cargo-sources.json` with it; the [Flatpak workflow](../.github/workflows/flatpak.yml) fails on a stale list. `packaging/flatpak/smoke-test.sh` starts an installed Flatpak headless on a private bus and checks that it plays, exports MPRIS and quits.

### Prepare a release

1. Run `./scripts/bump-version.sh X.Y.Z` to update Cargo.toml, Cargo.lock, the RPM spec
   and the newest [AppStream release](../ui/io.github.tiaxi.ferrous.metainfo.xml).
2. In that new `<release>` entry, add a short `<description>` for listeners. Use
   paragraphs (`<p>`) and, if useful, a list (`<ul>` with `<li>` items).
   Both software centres and the GitHub release use this text.
3. Run `./scripts/check-release-version.sh vX.Y.Z` before tagging. It checks Cargo.toml,
   the RPM spec and the newest AppStream version. Commit the changes before creating the tag.

CMake picks up version changes from Cargo.toml. The UI tests check the AppStream
version and run the script tests on scratch files. With `appstreamcli` and
`desktop-file-validate` installed, they also validate the metadata and desktop entry.

When the player’s appearance or controls change, run
`tools/ui-capture/shoot_round.sh --release-media` from the checkout you want to show.
Review the [demo and social preview](../tools/ui-capture/README.md#release-media)
in `dist/media/`. This optional step runs locally and leaves the release assets below unchanged.

### What the tag publishes

Pushing a `vX.Y.Z` tag starts the [release workflow](../.github/workflows/release.yml).
It checks the version and runs CI on the tagged commit before publishing.

- **RPM.** Every supported Fedora release builds the RPM and runs the full UI suite in
  `%check`. The workflow publishes only the oldest supported Fedora’s build, which
  uses the oldest required Qt and glibc. It installs and starts that same RPM on
  every supported Fedora release. Experimental builds can fail without blocking publication.
- **Flatpak.** The [Flatpak workflow](../.github/workflows/flatpak.yml) builds, lints,
  installs and smoke-tests the bundle.
- **Downloads.** [The collector](../scripts/collect-release-assets.sh) requires exactly
  one RPM and one Flatpak and writes `SHA256SUMS`. These three files are the release assets.

The [release notes script](../scripts/release-notes.py) links directly to the collected files
and the tagged installation guide. It adds the newest AppStream description if present.
The full changelog compares the two newest AppStream versions, so keep them in release
order, newest first. With only one entry the link opens the tag’s commit history.

To preview the Markdown locally, point the script at the collector’s output directory.
This reads local files and writes the preview to standard output.

```bash
python3 scripts/release-notes.py https://github.com/Tiaxi/ferrous \
  "v$(./scripts/cargo-package-version.sh)" release-assets
```

### Fedora version changes

Keep the RPM build host until it reaches end of life, then move up one release.
The published package is `ferrous-X.Y.Z-1.x86_64.rpm`. Its RPM changelog has one
entry based on the version and the packaged commit’s date.

Never re-release a version that had per-Fedora packages. At the same version,
RPM ranks `1.fc44` above `1`. A higher version upgrades those packages normally.

### Application icons

The app icon is one hand-drawn SVG per size in `ui/assets/icons/hicolor/<size>/apps/ferrous.svg`: 16, 22, 24, 32, 36, 48, 64, 128 and 256 px, the 24 px one the 22 px drawing moved in on a larger canvas; for 2x scaling the 16 and 22 px drawings at twice the size (`16x16@2`, `22x22@2`), the 64 px composition in the 32, 36 and 48 px slots (`32x32@2`, `36x36@2`, `48x48@2`) and the 64 px drawing doubled (`64x64@2`), each with a 2 px rim; and a scalable drawing for the sizes between. Edit each size on its own pixel grid rather than scaling another. The build installs them into the hicolor icon theme and builds them in, for the window icon and the queue's first-run image. The hicolor theme's own index gives a 24 px slot the 22 px drawing, at 1x and 2x, as its 22 px directories serve 20 to 24 px and come first; the 24 px drawing serves the window icon's 24 px slot, and there is no `24x24@2`. `ferrous_app_icon_tests` draws each size and checks it, then checks a `cmake --install` of the `desktop_integration` component (the desktop file, the AppStream metadata and the icons) into the build directory, that the hicolor theme gives each size its own drawing, at 1x and 2x, and which drawing each slot takes with hicolor's own index.
