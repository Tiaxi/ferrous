# UI capture harness

Capture Ferrous in a private, headless KWin session with generated music
and silent playback. The harness pairs screenshots and recorded transitions
with measurements of layout, contrast and motion.

[Setup](#setup) · [Choose a scope](#choose-a-scope) · [Reports](#reports) ·
[Motion metrics](#motion-metrics) · [Release media](#release-media) ·
[Privacy](#privacy) · [Troubleshooting](#known-traps)

## Running

After [setup](#setup), run this from the repository root. Choose a fresh
**round** name (`r1` here) to keep earlier results. The **scope**
(`dialogs`) picks the screens to review.

```bash
tools/ui-capture/shoot_round.sh r1 --focus-only dialogs
```

**Open `FOCUS.md` at the path printed after `focus pack published`.**
By default it’s in `~/.cache/ferrous-ui-capture/rounds/r1/focus/dialogs/`.
The first run can take several minutes to build Ferrous and generate music.

Here’s how to check a [destructive confirmation](../../docs/UI_DESIGN.md#make-the-safe-action-easy).

1. Find **Confirmations** in `FOCUS.md` and open the numbered PNG it lists.
2. Look at **Delete Diagnostics Log**. Which button would Enter activate?
3. Find the same image ID in `FOCUS-FACTS.md`. Check that **Cancel** has
   keyboard focus and is the default button.

### Choose a scope

| To review | Pass after `--focus-only` |
| --- | --- |
| Now Playing and the main visualization pane | `nowplaying-plot` |
| Zoom, pan, autoscroll, follow and seek | `viz-interaction` |
| Transport, queue and status bar | `chrome` |
| Library, search and menus | `library-search` |
| Dialogs | `dialogs` |
| Album art and visualization viewers | `viewers` |
| Consistency, accessibility and motion across the app | `whole-app` |

`--census` runs these seven scopes together. Combine individual scopes with
commas, as in `--focus-only viewers,dialogs`. Shared states run once.

The following scopes are available separately.

| Scope | What to look for |
| --- | --- |
| `search-palettes` | Compare Find in Library and Find in Queue. |
| `properties` | Check tracks, albums, artists and library folders. |
| `configure-playback` | Compare ReplayGain settings with the status bar readout. |
| `queue-marks` | Check Play Next, selection, undo, Lock Panes and plot interactions. |
| `metadata` | Follow one recording through the library, search, queue and Now Playing at 10 pt and 24 pt in Breeze Dark. |
| `app-icon` | Compare icon sizes and device pixel ratios. |
| `showcase` | Review the [README and AppStream screenshots](../../docs/assets/screenshots). Take full-size originals from `<round>-focus/shots/` after a focus-only run. |

`new-surfaces` groups the first four scopes in this table. For `metadata`,
compare queue rows 2 and 3. They have the same title but different recordings.
Request this scope explicitly, even on a full run.

### Choose how much to capture

| Arguments to `shoot_round.sh` | Result |
| --- | --- |
| `r1 --focus-only dialogs` | Capture the states needed for the dialogs pack. |
| `r2 --census` | Build all seven review packs. Equivalent to `r2 --focus-only census`. |
| `r3` | Run all standard sessions, checks and reports. Start at `r3/INDEX.md`. |
| `r4 --focus census` | Run the full capture and build the seven packs from the same run. |

Add `--compare-chrome r1` to compare with an earlier round by name or path.
Changes over 3 logical pixels in the heights of the menu, transport, status
bar or panes are flagged in `chrome.txt` and the facts reports.

### Repeat part of a round

For a quick check, refresh part of an existing round.

```bash
tools/ui-capture/shoot_round.sh r3 --sessions transport --themes dark
```

`--sessions` selects whole sequences in [states.py](states.py). Use
`--only transport` to pick an area across sessions. This skips other areas
except for setup and the idle shots used to measure window heights. If a
screen depends on earlier actions, rerun its whole session.

Partial runs keep unrelated shots and rebuild the sheets and `INDEX.md`.
Reports can mix revisions. Use a fresh round for a clean comparison.

## Setup

Install the [Fedora build dependencies](../../docs/INSTALL.md#fedora-packages)
and these additional packages. If you already use RPM Fusion’s `ffmpeg`,
omit `ffmpeg-free`.

```bash
sudo dnf install python3-pillow python3-numpy python3-mutagen python3-dbus \
  ImageMagick ffmpeg-free kwin plasma-integration plasma-breeze-common \
  google-noto-sans-fonts kf6-kiconthemes rsync bc binutils util-linux-core \
  gstreamer1 gstreamer1-plugins-bad-free
```

- Fixture generation needs `magick` and FFmpeg with FLAC, `libmp3lame` and
  `libopus`. Report images use the regular and bold Noto Sans font files.
- The script and [driver](driver.py) both check that `gst-launch-1.0` can
  run `fakeaudiosink`. If either check fails, the capture stops before
  Ferrous can fall back to a real audio device.
- [Neutral paths](neutral_ns.sh) require unprivileged user and mount
  namespaces. Keep the work folder outside `/mnt`.

The harness is optional and runs separately from the app build and CI.

## Output

A `--focus-only` run writes to **two places** under the [output root](#paths-and-options).
Review `r1/focus/dialogs/` and troubleshoot in `r1-focus/`.

| Where | What’s there |
| --- | --- |
| `<round>/focus/<scope>/` | Last successful pack for that scope, including the two reports, numbered images and source metadata. |
| `<round>-focus/` | Working files from the latest `--focus-only` or `--census` run. Paths in its facts report start here. |
| `<round>/` | Full or partial run, including `INDEX.md`, reports and working files. Packs built with `--focus` use these files. |

**Check the exit status before reviewing.** Failed checks leave earlier
packs in place. A successful run replaces only the scopes it built.
The next focus-only run reuses the working folder even for different
scopes. A full rerun replaces previous captures but keeps `BUGS.md`.

### Reports

For a full round, start with the core images in `INDEX.md`. Follow an
image ID to `CORE-FACTS.md` for measurements. Then open the report that
answers your question.

| Question | Open | What to check |
| --- | --- | --- |
| Is a label clipped or a control out of reach? | `LAYOUT.md`, `layout.json` | Worst case by component, affected states and screenshots. Framework findings appear separately. |
| Is the text or focus ring legible? | `CONTRAST.md` | Rendered pixels alongside declared colours, by theme. Open the cited screenshot at the recorded coordinates. |
| How much space is left for the panes? | `chrome.txt` | Heights in logical pixels at 10 and 24 pt, each at 1600 × 1000 and 1000 × 720. A hidden menu bar counts as zero. |
| Which code controls the timing? | `MOTION.md` | Source locations for animations, transitions, timers, tooltips and C++ timing. |
| What did the window actually draw? | `MOTION-METRICS.md` and `strips/` | Match each transition to its frames using the [metrics below](#motion-metrics). |
| Why was the capture slow? | `timings/` | `phases.tsv` for the run, `pack.tsv` for packing and a JSON file for each session and theme. |

[Layout checks](layout.py) use each window’s item tree and sample the
background under text. They flag contrast below 4.5:1 for ordinary text
or 3:1 for large text. [Contrast checks](contrast.py) measure specific
controls, including focus rings, from the screenshots. A focused run
without those samples omits `CONTRAST.md`. Check `FOCUS-FACTS.md` instead.

For more detail, `shots/` contains full-size grabs, `sheets/` groups
screens by subject and `strips/frames/` shows individual frame pages.
The raw recordings and item traces live in `strips-raw/`.

### Motion metrics

Open a merged image in `strips/`. It shows timestamped frames, opacity
and the animation timeline. Time zero is the input. A five-second wait
before controls fade out belongs to the recording. Only the fade counts
toward the transition duration.

| Reading | How to interpret it |
| --- | --- |
| Latency | Input to first visible change. Subtract the matching baseline, when available, to estimate the app’s response time. |
| Transitions | First to last change in each burst. A gap over 100 ms separates bursts. A hold between them counts only toward the recording. |
| Recording | The whole interval, including time before the action and after the UI settles. |
| Blink | A dip and recovery within 250 ms. Look for text or other content falling to half strength. Per-item checks also catch opacity drops over 25% lasting more than 30 ms. |
| Window dip | The window briefly falls below 97% of the darker endpoint’s mean brightness. Inspect the fade. |
| One-layer mix | A cross-fade falls more than 3% below the expected blend. Check whether the background and content fade separately. |
| Text overlap | Two labels share space above 30% opacity while one fades. Check the titles at the indicated time. |
| After stated end | Movement after the animation should have finished. The report separates app content from tooltips and popups. |
| Neither | A frame doesn’t match either endpoint or a blend of the two. Look for an unexpected placeholder or the wrong image. |
| Seam | A temporary edge spans most of a lane. Inspect whether adjacent parts of a plot briefly use different resolution or brightness. |
| Crosshair | On a pan, compare the horizontal position of the dashed line in every lane. |

The **real-speed rows** simulate motion by averaging the preceding 45 ms
of frames, weighted by time on screen. Use the original frames to locate
a defect. Recordings omit KWin’s own window animations and the pointer.

If the first frame change in **First Play** takes over 60 ms, repeat
on an idle machine. Other work can delay the capture. The timing file’s
`quiet_wait` measures time spent waiting for other sessions to start
before the recording begins.

### Pack limits

A focus pack can contain **14 images** at most, including extra sheets
for `Neither` frames. Leave room for those when adding a recording.
[The packer](pack.py) fits most review images to 1.0 megapixel. A 1:1
crop must fit at its original resolution. The hard limit is 1.15 megapixels
per focus or core image. These limits let reviewers read small text
without a second resize.

## Release media

Run this from the checkout you want to show. It builds Ferrous, plays the
synthetic showcase album in a private session and writes to `dist/media/`.
Nothing is uploaded.

```bash
tools/ui-capture/shoot_round.sh --release-media
```

For the social card alone, use
`tools/ui-capture/shoot_round.sh --release-media --preview-only`.
Both commands accept `--out DIR`. Choose a directory outside `/mnt`.
A failed capture or verification leaves previous exports in place.

| File | Use |
| --- | --- |
| `ferrous-social.png` | GitHub social preview, 1280 × 640 and under 1 MB |
| `ferrous-social.svg` | Editable card with the icon and screenshot embedded |
| `ferrous-demo-share.mp4` | Smaller video for announcements |
| `ferrous-demo.mp4` | Higher-quality copy of the same take, about 25 seconds at 1440 × 810 and 60 fps |

Both modes need [setup](#setup), Inkscape and Inter (`rsms-inter-fonts`).
The videos also need `ffprobe` and FFmpeg with `libx264` and `aac`. Allow
about 7 GiB of free RAM and 2 GiB of temporary disk space for recording,
in addition to the cached build and fixtures.

**Why check motion in a 60 fps file?** At 44.1 kHz and default zoom, the
spectrogram moves only about 43 pixels per second. The [recorder](release_media.py)
changes zoom to target 60 and checks four steady passages in each encoded
video. It rejects a passage with fewer than 57 moving frames per second.
If that happens, try an idle machine and check whether the controls or
visualization changed.

Watch the demo with sound and check the card at thumbnail size before
sharing. Keep exports out of Git. Edit [release_art.py](release_art.py)
to change the card, key hints or closing title.

## Privacy

**Review files before sharing.** For a focused review, select the numbered
images, `FOCUS.md` and `FOCUS-FACTS.md`. Check the source revision, branch
and commit subject in the report. Leave out `source.json`, which contains
the absolute checkout path. Logs, layout dumps and raw traces are for
local debugging.

Each app gets a private D-Bus session, a virtual KWin display, disposable
home and XDG directories, generated media and a silent audio sink.
[The driver](driver.py) sends the app’s network requests through a local
proxy that refuses them. Your running Ferrous instance stays separate.

The harness mounts its work folder at `/mnt/ferrous` inside a private
namespace. [The packer](pack.py) checks for home paths using recorded
text and geometry. It can cover known text on a screenshot. It cannot
read arbitrary text from pixels.

| Capture | Evidence required for the privacy check |
| --- | --- |
| Screenshot | The probe’s layout walk. Setting `SHOT_LAYOUT=0` removes this evidence. |
| Composite of several grabs | A clean layout walk for each source. A cropped composite cannot be redacted afterward. |
| Image rendered directly from SVGs | Explicit `no_app_pixels` marker from `draws_without_app_pixels()`. |
| Recording | Neutral paths and an item trace (`opacity.tsv`), including any menu windows drawn into the frames. |

Missing evidence fails the pack with exit 3. `SHOT_NEUTRAL=0` exposes real
paths to the app. A recording made that way cannot pass verification.

## Paths and options

Pass the round name first and an optional checkout second. This example
uses a neighbouring checkout and a separate output directory.

```bash
tools/ui-capture/shoot_round.sh r5 ../ferrous-branch --out /tmp/ui-rounds --focus-only dialogs
```

| Setting | Default and effect |
| --- | --- |
| `SHOT_WORK` | `$XDG_CACHE_HOME/ferrous-ui-capture`, falling back to `~/.cache/ferrous-ui-capture`. Holds the source mirror, build, probes, fixtures and app sessions. |
| `--out DIR` | Sets the root for rounds. Otherwise use `SHOT_OUT_ROOT` or `$SHOT_WORK/rounds`. Release media uses its own destination. |
| `--workers N` | Parallel app sessions. Defaults to half the CPU threads, bounded to 4–8. The maximum is eight. |
| `--pack-jobs N` | Parallel packing processes. Defaults to half the CPU threads, bounded to 2–8. Use `--pack-jobs 3` to reduce peak memory. |
| `SHOT_BUILD_WRAPPER` | Optional wrapper for compiling the app and probes, such as a [build slot](../../docs/DEVELOPMENT.md#builds-in-several-checkouts-at-once). |
| `SHOT_BUILD_TAG` | Suffix for a separate mirror and build. Use letters, digits, `-` or `_`. All tags share the work folder’s run lock. |

Keep `SHOT_WORK` dedicated to the harness. The mirror step removes files
from its own `src` directory that the supplied checkout no longer contains.
A second run using the same work folder waits for the first to finish.

For extra dialog hover states, set `SHOT_DIALOG_HOVER=1`. For icon
comparisons, [states.py](states.py) documents `SHOT_ICON_B` with
`SHOT_ICON_AB=1`, `SHOT_ICON_BEFORE`, `SHOT_ICON_VARIANTS_DIR` and
`SHOT_ICON_VARIANT_NAMES`. Set `SHOT_ICON_VARIANTS=1` to require the
named variants.

## Known traps

If a command fails, start with the last lines of `run.log` in the working
folder. A focus-only run uses `<round>-focus/`. Errors before the build
may appear only in the terminal.

| Exit | What to check |
| --- | --- |
| 2 | Check the round name, arguments, scope names and the audio sink. The round must be a name without slashes. |
| 3 | Read the pack checks in `INDEX.md` and `run.log`. Look for an unexpected dialog, missing image, pack over its limit or unverified [privacy evidence](#privacy). |
| 4 | Find the failed state in `failures.txt` and its session in `worker*.log`. A worker that exits early also leaves an unfinished session. |
| 5 | The contrast script failed. Check its output in `run.log` before relying on `CONTRAST.md`. |
| 6 | The capture could not set up neutral paths. Check user and mount namespaces and the location of `SHOT_WORK`. |

Build tools and other subprocesses can return their own codes. A successful
run can still report visual defects. Read the findings and check the final
`renderer check: all OpenGL (3)` line.

| Symptom | Next step |
| --- | --- |
| Missing core images in a focus-only run | `missing (partial run)` is expected for unrelated images. Check that the requested scope got a fresh `FOCUS.md`. |
| Memory pressure or erratic timings | Run separately from heavy builds. Reduce `--workers` and `--pack-jobs`. Each packing worker can cache 256 MiB of frame tiles on top of its other allocations. |
| A grab misses a tooltip | Wait for the state or use `states.tooltip_held`. Encoding a screenshot and walking the layout can outlast an app timer. |
| A key reaches the wrong item | Use `key` for the focused item and `kkey` through KWin when Qt must match a shortcut first. |
| A menu is missing or misplaced | Keep the session’s initial Shift and pointer entry through KWin. Let KWin set the output scale. Forcing `QT_SCALE_FACTOR` can halve menu offsets at 2×. |
| A menu ends at the edge of a strip | A crop clips the menu too. A `win=` strip records just the named window. Main-window captures include open menus without compositor shadows. |
| A focus run captures more than expected | Look for `whole sessions are shot` in the log. Check how [focus_select.py](focus_select.py) identifies the files a macro writes. |

## Files

### What a run does

1. [shoot_round.sh](shoot_round.sh) records the source revision, mirrors
   the tree by content and builds the `ferrous` target in Release mode with
   tests disabled. Always let the incremental build run. A previous build
   may have failed after updating the mirror.
2. [build_probes.sh](build_probes.sh) rebuilds the [UI probe](shotprobe.cpp)
   and [icon probe](iconprobe.cpp) when their inputs change. The harness
   then prepares [fixtures](#fixtures) and a [template database](setup_db_round.py).
3. [runner.py](runner.py) starts the longest sessions first using previous
   timings. During First Play recordings, `QuietGate` keeps new app launches
   from skewing latency. Other sessions can continue.
4. The analysers write the [reports](#reports). [pack.py](pack.py) checks
   privacy, then builds the review images. The shell script copies each
   requested pack into place only after the checks and states pass.

A `--focus-only` capture runs each session up to the last step its packs need.
Earlier steps establish the same state as a full run. Each pack also
needs the idle window at four sizes and font combinations for
[chrome measurements](chrome.py). `whole-app` uses all shots in its
sessions to find the worst layout cases.

### Add a state

Add a tuple to `STATES` in [states.py](states.py). Its fields are
`(session, area, state, steps, description)`. Separate steps with ` | `.
A state whose name starts with `_` runs setup without taking a screenshot.
The `motion` area records transitions.

Use `_fact` and `_save_shot` with literal key prefixes where possible.
[Focus selection](focus_select.py) reads these calls to work out which
steps a [scope](focus.py) needs. Set `SHOT_FOCUS_WHOLE=1` to compare
against a run of the same sessions without cutting them short.

Run the harness tests from the repository root. They need no running
player, KWin session or existing captures.

```bash
python3 -m unittest discover -s tools/ui-capture -p 'test_*.py'
```

### Where to change the harness

| Task | Files |
| --- | --- |
| Drive the app, capture a window or send compositor input | [driver.py](driver.py), [shotlib.py](shotlib.py), [kwin_input.py](kwin_input.py) |
| Define sessions, actions or review packs | [states.py](states.py), [runner.py](runner.py), [focus.py](focus.py) |
| Measure layout, contrast or window heights | [layout.py](layout.py), [contrast.py](contrast.py), [colours.py](colours.py), [chrome.py](chrome.py) |
| Inspect motion or build frame strips | [motion_inventory.py](motion_inventory.py), [motion_strip.py](motion_strip.py), [framestore.py](framestore.py), [popup_frames.py](popup_frames.py) |

## Fixtures

The harness generates all media locally. Ordinary captures reuse the library
in `$SHOT_WORK/fixtures`. Choose a fresh `SHOT_WORK` to regenerate everything
without disturbing earlier runs.

| What you need | Generator |
| --- | --- |
| Synthetic audio, tags and covers | [Main library](make_fixtures.py), [cover art](make_cover_art.py), [second library](make_library2.py) |
| Missing art, missing tags or truncated audio | [Stand-ins](make_standin_fixtures.py), [extra fixtures](make_extra_fixtures.py) |
| Dense lists or similar recordings | [Large library](make_large_library.py), [metadata](make_metadata_fixtures.py) |
| Bright plots, moving levels or gain tags | [Broadband signals](make_broadband_fixtures.py), [ReplayGain](make_replaygain_fixtures.py) |
| Screenshots, demo and social card | [Showcase album](make_showcase_fixtures.py) |

The template database stores absolute paths. Changes to Rust sources,
`Cargo.lock`, the library path, neutral mode or fixture names and sizes
trigger a rescan. A session checks for the expected library root on startup.
