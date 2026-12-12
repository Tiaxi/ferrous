# UI performance harness

**These scripts open windows on your desktop and can play audio.** Close
Ferrous before measuring and leave it closed until the run ends. For
headless work, use the [rendering benchmarks](../../docs/PROFILING.md#rendering-benchmarks)
or the [UI capture harness](../../tools/ui-capture/README.md#running).

**Use a disposable run directory.** [The driver](ui_driver.py) deletes
and recreates it. Keep samples and databases outside it.

The driver isolates the app’s home, config, data, cache and temporary
files. By default it shares your session bus, so an existing instance
can take over the launch. MPRIS calls target only the process the driver
started.

## Build

Run from the repository root. Only the probe needs the Qt Gui and Quick
private headers. On Fedora, install `qt6-qtbase-private-devel` and
`qt6-qtdeclarative-devel` matching the app’s Qt version.

```bash
CXXFLAGS="-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer" \
RUSTFLAGS="-C force-frame-pointers=yes" \
FERROUS_UI_BUILD_DIR="$PWD/target/perf-ui/ui-build" ./scripts/run-ui.sh --no-run

cmake -S scripts/perf/ui-probe -B target/perf-ui/probe -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build target/perf-ui/probe
```

Set `FERROUS_PERF_APP` or `FERROUS_PERF_PROBE` to use another binary.
Rebuild the probe when the app’s Qt version changes.

### Check the setup

This opens an empty player, prints the window size and a CPU sample,
then quits. The example uses a private D-Bus session.

```bash
out=$(mktemp -d "$PWD/target/perf-ui/check.XXXXXXXX")
dbus-run-session --config-file=ui/tests/session-bus.conf -- \
  python3 scripts/perf/ui_driver.py smoke "$out/run"
python3 scripts/perf/ui_summarize.py "$out/run/probe/probe.log"
```

If the probe never connects, check `$out/run/app.log`. Keep logs and
item dumps local until you’ve checked for file paths and track names.

## Scripts

Run the scripts with `python3`. Give each script and build its own
results folder (`OUT`). For repeated runs, `RUN` means `OUT/run-REP/`.
Use a new `REP` each time to keep the previous run’s probe log.

| Question | Script in `scripts/perf/` | Read the results |
| --- | --- | --- |
| What does each visualization cost? | `ui_states.py OUT REP SAMPLES [IDS]` | `ui_states_table.py OUT` for median CPU, wakeups, frame times and uploads |
| Which interactions stall the GUI? | `ui_stalls.py OUT REP SAMPLES DB [NAMES]` | `ui_stalls_table.py RUN...` for stall counts and durations |
| Where did a stall spend time? | Set `PERF_RECORD=1` for `ui_stalls.py` | `ui_stall_stacks.py RUN [MIN_MS]` for GUI thread stacks, starting at 8 ms by default |
| How long until the first frame? | `ui_startup.py OUT REP DB [WATCH]` | `startup-times.jsonl`. Compare watching on (`1`, default) and off (`0`). |
| How much does zoom cost? | `ui_waveform_zoom.py OUT FILE` | Compare the whole waveform with 8× and 64× zoom in `OUT/states.jsonl` and the three probe logs. |
| How many draw calls per frame? | `ui_batches.py OUT FILE` | Run `ui_summarize.py` on `OUT/run-batches/probe/probe.log`. |
| Which functions use the CPU? | `ui_flame.py OUT FILE NAME [JS...]` | `NAME.svg` and `NAME.folded`. Requires `perf` and Inferno. |

### Choose inputs

- Use absolute paths for `FILE` and `SAMPLES`. Name samples `<ID>.<ext>`.
  `ui_states.py` defaults to `S01` (44.1 kHz stereo) and `S05` (96 kHz 5.1).
  `ui_stalls.py` queues `S01` through `S06` and starts on `S05`.
- `DB` is a library database. The app can migrate its private copy and
  rescan the folders named in it. The large-queue scenario uses the tracks
  in that library. Some interactions use fixed screen coordinates in
  [ui_stalls.py](ui_stalls.py). Check them against your window layout.
- Keep the display awake. [hold_display.py](hold_display.py) inhibits
  sleep for a given number of seconds. Use the same window size and
  refresh rate for comparisons.

The state, stall, startup and flame graph scripts wait up to 15 minutes
for the one-minute load average to fall to 3 or below. They then proceed
even if the machine is still busy.

### Read a run

Pass `RUN/probe/probe.log` to [ui_summarize.py](ui_summarize.py) for
per-window measurements in each marked interval. Add `--json` for one
object per interval.

**The missed-refresh and render-budget calculations assume 360 Hz.**
On other displays, use the frame intervals and render times directly.
A plot can intentionally skip refreshes when its pixels haven’t changed.
See [frame scheduling](../../docs/VISUALIZATION_ARCHITECTURE.md#frame-scheduling).

## The probe (`ui-probe/`)

The driver loads [the probe](ui-probe/probe.cpp) with `LD_PRELOAD`.
It writes `probe.log` and reads commands from the `cmd` FIFO in
`FERROUS_PROBE_OUT`. Frame records (`F`) include sync, rendering, CPU,
texture and buffer uploads, texture creation and draw calls.

| Command | Purpose |
| --- | --- |
| `mark begin NAME` and `mark end NAME` | Delimit a measurement interval. |
| `stall on [ms]` and `stall off` | Log GUI delays (`S`) and a histogram. The threshold defaults to 3 ms. Set `FERROUS_PROBE_STALL=3` to start at launch. |
| `dirty on` and `dirty off FILE` | Record which items needed updates at each sync. |
| `dump FILE`, `winstate` | Inspect item geometry and window state. |
| `click`, `drag`, `move`, `wheel`, `key`, `type` | Drive the window. See the [scenario examples](ui_stalls.py) for arguments. |
| `eval JS`, `setprop NAME PROP NUMBER` | Evaluate QML expressions or change a named item’s property. |
| `resize W H`, `minimize`, `restore`, `maximize`, `cover [off]`, `quit` | Change the window or end the run. |

**Leave the stall watchdog off when measuring CPU or wakeups.** It posts a GUI
event every millisecond and changes the measurement itself.
