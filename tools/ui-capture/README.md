# UI capture harness

Takes faithful screenshots and frame-by-frame recordings of the Ferrous UI, measures them, and packs them into
review-sized images with text reports. It drives a Release build of a source tree through the state table in
`states.py` (about 550 grabs and recordings, plus setup steps), one fresh, isolated app per session and theme, in
both Breeze themes, at several window sizes, fonts and scales.

Everything runs headless and private: a nested `kwin_wayland --virtual` (so Qt Quick renders with OpenGL, as on a
desktop), a private D-Bus session, throwaway `HOME` and XDG folders, `fakeaudiosink`, a generated fixture
library, and a proxy at 127.0.0.1:9 that refuses every request the app makes. Nothing opens on the screen,
nothing plays aloud, nothing reaches the network, and nothing reaches a Ferrous you are running.

This is an optional developer tool. It is not part of the build, the tests or CI.

## Setup

On Fedora, besides the [build dependencies](../../docs/INSTALL.md#build-dependencies):

```bash
sudo dnf install python3-pillow python3-numpy python3-mutagen python3-dbus \
  ImageMagick ffmpeg-free kwin plasma-integration plasma-breeze-common \
  google-noto-sans-fonts kf6-kiconthemes rsync bc binutils util-linux-core \
  gstreamer1 gstreamer1-plugins-bad-free
```

With RPM Fusion's `ffmpeg` installed, leave out `ffmpeg-free`; either has the encoders.

- Python 3 with Pillow, numpy, mutagen (tags for the large library) and dbus-python (KWin's screenshot and window
  interfaces).
- ImageMagick (`magick`) and ffmpeg with the FLAC, MP3 (`libmp3lame`) and Opus encoders, for the fixtures.
- `kwin_wayland`, `dbus-run-session`, `busctl`; the KDE platform theme (`plasma-integration`), the Breeze colour
  schemes and icons, and Noto Sans, so the app looks as it does on Plasma.
- GStreamer's `fakeaudiosink` (`gstreamer1-plugins-bad-free`) and `gst-launch-1.0` (`gstreamer1`). Every app
  plays to `fakeaudiosink`; the app falls back to a real audio device when it cannot create its sink, so
  `shoot_round.sh` and `driver.py` refuse to start any app unless `gst-launch-1.0` can create and run it.
- `unshare` (user and mount namespaces, for the neutral paths below), `flock`, `rsync`, `bc`, `nm`.
- `g++`, `pkg-config` and the Qt 6 development files for the two probes, and the KF6 IconThemes library, which
  `iconprobe` links.

The probes are built by `build_probes.sh`, which `shoot_round.sh` runs before each capture. They use public Qt API
only and are rebuilt when their source, their flags, the compiler or the system Qt change (by content: another
checkout of the same source needs no rebuild):

- `shotprobe.cpp`: loaded into the app with `LD_PRELOAD`; reads commands from a FIFO (evaluate QML, find, click,
  key, hover, grab, record frames, walk the item tree) and writes replies to a file;
- `iconprobe.cpp`: asks Qt's and KDE's icon lookup which `hicolor` folder they take for each size and device
  pixel ratio.

## Release media

Run this from the checkout you want to show. The command builds Ferrous, plays the
synthetic album from the README screenshots in a private session and writes to
`dist/media/`. It never uploads anything.

```bash
tools/ui-capture/shoot_round.sh --release-media
tools/ui-capture/shoot_round.sh --release-media --preview-only
```

In addition to [setup](#setup), install `inkscape` and `rsms-inter-fonts`. For the
videos, use `ffprobe` and an FFmpeg build with the `libx264` and `aac` encoders.
Allow about 7 GiB of free RAM while recording and 2 GiB of temporary disk space
for frames, in addition to the cached build and fixtures. The preview alone skips
the recording and video encoders.

| File | Use |
| --- | --- |
| `ferrous-demo-share.mp4` | Smaller video for release announcements |
| `ferrous-demo.mp4` | Higher-quality copy of the same 25-second take |
| `ferrous-social.png` | GitHub social preview, 1280 × 640 and under 1 MB |
| `ferrous-social.svg` | Editable card with the app icon and screenshot embedded |

Use `--out DIR` to keep a separate set. A failed capture or check leaves the previous
exports in place. Watch the video once with sound and check the card at thumbnail
size before sharing. Leave the exports out of Git.

The [recording script](release_media.py) times the keys and audio to the track.
At 44.1 kHz the default spectrogram advances only 43 pixels per second. The demo
zooms to 60 pixels per second and checks for movement in the encoded video during
four steady passages. If a check fails, look for a loaded machine or a change to
the visualization or its controls. Live rendering can vary slightly between takes.
Edit [the artwork](release_art.py) to change the card, key hints or closing title.

## Paths and options

| Setting | Default | What it is |
| --- | --- | --- |
| `<source-dir>` (2nd argument) | the checkout that holds this folder | the tree under test |
| `--out DIR` or `SHOT_OUT_ROOT` | `$SHOT_WORK/rounds` | where `<round>/` and `<round>-focus/` go |
| `SHOT_WORK` | `$XDG_CACHE_HOME/ferrous-ui-capture` | source mirror (`src/`), build (`build/`), probes (`probe/`), fixtures (`fixtures/`), app folders and the template library DB (`run/`), `tmp-<round>/` |
| `SHOT_BUILD_WRAPPER` | none | a command the compiles run under, e.g. one that holds a build slot or lowers priority |
| `SHOT_BUILD_TAG` | none | a separate mirror and build (`src$TAG`, `build$TAG`), so a test of the harness never shares a binary with a real round; runs of every tag still take turns (see the run lock below) |
| `SHOT_NEUTRAL=0` | `1` | run the app at the real paths instead of `/mnt/ferrous` |

The icon comparison sheets read candidate icon trees from outside the source, and only when set:
`SHOT_ICON_B` with `SHOT_ICON_AB=1`, `SHOT_ICON_VARIANTS_DIR` with `SHOT_ICON_VARIANT_NAMES` (and
`SHOT_ICON_VARIANTS=1` to require them), `SHOT_ICON_BEFORE`. `SHOT_DIALOG_HOVER=1` adds the dialogs' hovered
footer and sidebar states. `SHOT_FOCUS_WHOLE=1` makes a focus capture shoot whole sessions (see Running). See
the comments in `states.py`.

## Running

A full capture: every state, both themes, all reports. About 4.5 minutes once built (a 16-thread machine, 8
workers: about 210 s shooting, 60 s reports and packing). The first run also
builds the app into the work folder (about 90 seconds with a warm compiler cache) and generates the fixtures
(about 8 minutes, mostly the large library); later runs reuse both, and the build is then a no-op of under a second.

```bash
tools/ui-capture/shoot_round.sh r1                      # this checkout
tools/ui-capture/shoot_round.sh r2 ~/src/ferrous-branch --out /tmp/ui-rounds
```

A focus capture shoots what the packs of the named scopes of `focus.py` read, each state once (the union of theirs),
and packs only their images, into `<round>-focus/`; when the whole run passes (no failed check or state), it
publishes each to `<round>/focus/<scope>/`. So does a full capture given `--focus`. A scope's folder is the whole of one reviewer task: `FOCUS.md`, `FOCUS-FACTS.md` and the
images. The round's packs of other scopes stay.

```bash
tools/ui-capture/shoot_round.sh r1 --census                      # the seven census packs, one run: 4 min
tools/ui-capture/shoot_round.sh r1 --focus-only dialogs          # one pack: 15 s (app-icon) to 2 min (whole-app)
tools/ui-capture/shoot_round.sh r1 --focus-only viewers,dialogs  # several, one run
tools/ui-capture/shoot_round.sh r1 --focus-only new-surfaces     # the four packs of the screens added since 0.4.0: 45 s
tools/ui-capture/shoot_round.sh r1 --focus census                # the full capture and the census packs: 4.5 min
```

`census` stands for the seven census scopes in either list, and `--census` is `--focus-only census`. The census
grades the whole app surface by surface:

| Scope | Areas |
| --- | --- |
| `nowplaying-plot` | now playing; the visualization pane |
| `viz-interaction` | visualization interaction: zoom, the seek bar's view band, pan, autoscroll, follow, seek |
| `chrome` | transport; queue; status bar |
| `library-search` | library; search; menus |
| `dialogs` | dialogs |
| `viewers` | album art and visualization viewers |
| `whole-app` | the app as one system: spacing, type, colour, states, motion, consistency, identity, KDE fit, accessibility |

`new-surfaces` stands for the four scopes of the screens added since 0.4.0 (`focus.NEW_SURFACES`), each its own
reviewer task:

| Scope | Screens |
| --- | --- |
| `search-palettes` | Find in Queue; global search and Find in Queue in their shared frame |
| `properties` | Properties of a track, an album, an artist and a library folder |
| `configure-playback` | Configure › Playback (ReplayGain) and the status bar's ReplayGain readout |
| `queue-marks` | the queue's play-next marks, its menus, selection and undo; View › Lock Panes; the crosshair in a pan; silence in the spectrogram |

`app-icon`, `showcase` and `metadata` are scopes outside the census. `showcase` shoots the README's and AppStream's
screenshots (`docs/assets/screenshots`): whole windows in both themes, from the showcase library (below). Its pack
is fitted for a look; the images published are the full-size shots in `<round>-focus/shots/`, saved again losslessly
with Pillow (`optimize=True`; an opaque shot as RGB).

To follow one recording through the library, Find in Queue, the queue and Now Playing, run

```bash
tools/ui-capture/shoot_round.sh r1 --focus-only metadata
```

Open `r1/focus/metadata/FOCUS.md` under the output folder. Compare queue rows 2 and 3 of *The Lantern Atlas*
at the default font (10 pt) and 24 pt in Breeze Dark. Both are the same ensemble’s Nocturne. The harness selects
the *Live · Glass Hall* recording in the library, then selects row 3 in Find in Queue and presses Enter.
Look for the movement at the end of each title, the album name, the other performers and the last row’s
missing tags. Each session generates six fictional FLAC recordings and two covers in its own folder.
The metadata sessions run only on request and stay out of the census and ordinary full captures.

Of each session and theme, a focus capture runs the lines up to the last one that makes something any of the packs
reads (`focus_select.py`), and none of a session they read nothing of. A state's lines before it always run, so it
looks as it does in a full capture. `whole-app` reads every shot of its run (the worst value in the round of each
layout finding), so a census, or any list with that scope, is cut only after a session's last shot.

Whatever the scopes, a focus capture also shoots the first line of the `main`, `narrow`, `bigfont` and
`narrow-bigfont` sessions in the dark theme, for the chrome's heights (below): a session that none of its scopes
lists runs that line alone.

What a line makes is read from the state table and from the few helpers in `states.py` that write facts, shots,
floors, accessibility events and contrast measures (`_fact`, `_save_shot`, ...): write through those, with the key's
start as a literal where it can be. A key known only at run time counts as needed by every scope; a write the
selection cannot read makes focus captures shoot whole sessions, and say so in the log (`whole sessions are shot`).
`SHOT_FOCUS_WHOLE=1` forces whole sessions, to check a cut.

When a round needs both the census packs and the full capture's checks, `--focus census` is the cheaper way
(about 270 s, against 240 + 265 s for the two runs): the full capture shoots every census state anyway. But it
publishes the packs only when the full capture's own checks pass too; while one of those fails, use `--census`.

While fixing one area: `--only AREA[,AREA]`, `--sessions S1,S2` or `--themes dark` re-shoot just those states
into an existing round (wiping nothing) and rebuild its sheets and `INDEX.md`. `--only` also shoots the chrome's
rest shots, and the heights of a session or theme the run did not shoot are said to be from an earlier run.
`--workers N` sets the parallel
sessions (at most 8; default: half the CPU threads, from 4 to 8). They mostly wait, but as they start and analyse
their first tracks 8 fill every CPU for a second or two; 12 already cost the recordings' timing fidelity.

`--compare-chrome ROUND` (a round's name under the output folder, or its folder) compares the chrome's heights
with that earlier round's and flags each that changed by more than 3 px (`chrome.TOLERANCE`).

`--pack-jobs N` sets the worker processes of `pack.py` (default: half the CPU threads, from 2 to 8). Memory grows
with them: each holds one recording's frames, as tiles, up to 256 MB of them (`framestore.py`). Beside a build, use
`--pack-jobs 3`.

Where the time went is in `<round>/timings/`: `phases.tsv` (the run's phases and reports), `pack.tsv` (pack.py's
steps) and one file per session and theme (startup, each line, and each step verb's and macro's total).

The exit status is not 0 when a state failed (`failures.txt`, 4), a check in the pack failed (a dialog shot not
of its dialog, a missing core image, an image over its size, a home-folder path left in a shot, an image the
privacy check cannot verify: 3), or `CONTRAST.md` is incomplete (5).

### What a run does

1. Mirrors the source with `rsync` (no `.git` or build folders) into `$SHOT_WORK/src` and builds the `ferrous`
   target there (Release, `BUILD_TESTING=OFF`). The build always runs; it is a no-op when nothing changed. The
   mirror compares files by content and writes each changed file with the time of the sync, so a capture builds
   the tree it was given even after a capture of another branch: the build recompiles what changed and re-runs
   CMake when `ui/CMakeLists.txt` changed, whatever the times in the source tree.
2. Builds the probes, generates any missing fixtures, and rescans the fixture library into a template database
   with the new binary when the Rust sources or the fixtures changed.
3. Runs `states.py` with `runner.py` in isolated workers, each at `nice 10` and with its own GStreamer registry and
   shader cache, kept from round to round (`run/gst-registry-w*`, `run/mesa-cache-w*`). They share one queue, the
   longest sessions first (by the work folder's history of their times, `run/session-times.json`); a session that a
   worker did not finish fails the run. The recordings of First Play from idle (`states.QUIET_STRIPS`) are the
   app's response time, and the round's start-up load stretched them (all workers launching their apps at once).
   So each one records while no other session starts: every session's start-up, from launching its app to its
   first frames, holds a lock in the shared queue's folder, and a quiet recording waits until no start-up holds it
   and keeps new ones from starting until it is done (`runner.QuietGate`; the wait is `quiet_wait` in the session's
   `timings/` file). The rest of the round runs on beside it.
4. Writes `MOTION.md`, `CONTRAST.md` and `LAYOUT.md`, measures the chrome's heights (`chrome.py`), then `pack.py`
   builds the sheets, strips and `INDEX.md`.

## Fixtures

Generated, never copied: `make_fixtures.py` (the main library: invented artists, albums and titles, synthesized
tones and noise in FLAC, MP3 and Opus, mono to 7.1, up to 192 kHz, plain covers), `make_extra_fixtures.py` (a short
track, a truncated FLAC, an untagged file), `make_cover_art.py` (generated landscape covers), `make_library2.py`
(a second root), `make_broadband_fixtures.py` (bright, level-moving signals for the plot and meter),
`make_standin_fixtures.py` (tracks without any art), `make_replaygain_fixtures.py` (an invented album with ReplayGain
tags, outside the library: track and album gains, a track gain alone, none, a gain the peak limits, and a track at a
long nested path for Properties), `make_large_library.py` (320 invented artists for the
density shots) and `make_showcase_fixtures.py` (the showcase library: hard links to the main library and one
album of synthesized music with rich spectral content, chords, bass, drums and sweeps, and ReplayGain tags, for the showcase shots). `shoot_round.sh` runs each when its output is missing; delete `$SHOT_WORK/fixtures` to regenerate.

## Output

`<round>/`: `shots/` (every grab at full size, with its `layout/` walk and `index/` entries), `sheets/` (contact
sheets: tiles cropped to their subject, one theme per sheet, sized so each tile stays at least 700 px wide after a
1568 px downscale), `strips/` (one merged image per recorded transition, its frame pages in `strips/frames/`),
`strips-raw/` (every recorded frame and its traces), `timings/`, `run.log`, `worker*.log`, `failures.txt`, and the
reports below. `INDEX.md` lists every image with an ID: the core set first (S01… sheets, M01… transitions, D1…
documents), then everything else as reference.

### Reports

- **`LAYOUT.md`, `layout.json`**: with every grab, the probe walks the item tree of every shown window (main
  window, popups, viewers, dialog windows) and records text clipped by its window, an ancestor or its popup; text
  wider than its box and not elided; items out of bounds; overlapping siblings in layouts; elided text; and each
  visible text's colour, font and whether a modal dim covers it. `layout.py` drops allow-listed findings
  (`states.ELIDE_OK`, `LAYOUT_IGNORE`, `CONTRAST_SKIP`), samples each text's rendered background from the shot for
  WCAG contrast (4.5:1, 3:1 for large text), and groups one line per component and issue with its states, worst
  value and shots. Findings in QML that is not the app's own (Breeze, Qt Quick Controls, Kirigami) go to a
  reference section.
- **The chrome's heights** (`chrome.py`, `chrome.txt`): the probe's layout walk records the main window's chrome
  items (menu bar, transport band, the seam under it, the panes' split view, status bar: rect and whether shown).
  From the walk of `main/library-idle`, the first line of the default (1600×1000, 10 pt), narrow (1000×720), 24 pt
  and least window (1000×720 at 24 pt) sessions, `chrome.py` records each one's height in logical px and the
  height left for the panes, the menu bar as 0 (hidden) while it is not shown (Plasma's Global Menu has the menus):
  a `chrome-<session>` fact per theme in `facts.jsonl`, a line in `CORE-FACTS.md` and in every `FOCUS-FACTS.md`, and
  the run's summary (`chrome.txt`). With `--compare-chrome`, the changes since that round are in all three.
- **`CONTRAST.md`**: the `contrast` session's `measure` steps record each item's rect, declared colour and palette
  role; `contrast.py` samples the grab (background: the most frequent colour; foreground: the pixel of highest
  contrast, a glyph stem's core; focus rings: the band along the rect's edge) and reports WCAG ratios per theme
  beside the declared colour's ratio, with the shot and pixel box of every sample.
- **`MOTION.md`**: every QML animation, Behavior, Transition, Timer and tooltip delay in the source, and the C++
  lines that time visual change, with `file:line` (`motion_inventory.py`).
- **`MOTION-METRICS.md`** and the **strips**: a recorded transition is every frame the window rendered while the
  action ran, with the probe's trace of item opacities, rects and running animations. Each gets one merged image
  (1200 px wide, under the 1568 px downscale) with a caption that keeps apart the latency (input to first change),
  each transition (a run of changes; runs more than 100 ms apart are separate) and the recording; up to 12 key
  frames with real timestamps; a graph of the animated items' opacity, ink per scope (text and other) and the
  runtime animation timeline; and measured flags: blink (a dip and return within 250 ms: of the ink per scope to
  half or less; of a changed item's opacity, such as a popup's or a list's, to half or less or by over a quarter for
  over 30 ms, where the frames show it in that item's own rect, so a wide change box cannot average it away); for
  a pan, whether all lanes' crosshair x agree in every frame (each lane's dashed line found in the pixels); a whole
  window under the darker end of a transition (its mean luminance, of the sRGB values as the compositor blends them
  and over the eye's 45 ms, under 97 % of that end); for a cross-fade (`cross_fade` in `states.MOTION_FOCUS`: the
  windowed viewers' opening and closing) how far any frame falls under the one-layer mix of its two ends, fitted at
  one opacity, over 3 % failing (a popup whose floor and content fade apart); for a plot recording (`seam` in
  `states.MOTION_FOCUS`), a seam: a straight edge across most of a lane's height or width, where two parts of the
  plot show different exposures or resolutions side by side, that shows after the action and is gone by the end
  (its place, length, frames and time; the plot's own edges are none of them: those of the frames before and after,
  followed as the content moves, an edge both of whose sides are one blend of those two frames, an edge beside the
  plot's blank floor as it fills in, and thin lines such as the playhead and the crosshair); text overlap
  (two texts in one place, one mid-fade), movement after the stated end, and frames that are neither the start nor
  the end nor a blend of them. Key frames are far slower than real time, so each image also has **real-speed rows**,
  labelled as a simulation: each cell is the time-weighted mean of the frames on screen in the 45 ms before it (the
  eye's integration time), 5 moments around the main transition, then 8 cells one 60 Hz frame apart. Some
  recordings also get a whole-region perceived sheet and a smooth-pursuit simulation of a sliding label. The dark |
  light pairs of First Play from idle state each theme's time from the action to the first changed frame of the
  whole window, from the recording's own frames and timestamps, under the title and in the caption; a time over
  60 ms is marked as a capture-load outlier (measured alone, the app shows its first new frame after about 30 ms).
- **`CORE-FACTS.md`**: the core images' measured facts as text (tile states, key colours, layout and contrast rows,
  motion metrics, geometry samples).
- **`FOCUS.md`, `FOCUS-FACTS.md`** (in `<round>/focus/<scope>/`): that pack's images (`F01_…png`) with what each shows
  and what to look at; then, for exactly these images, the same facts as `CORE-FACTS.md` plus the scope's sampled
  facts (`facts.jsonl`: fills, edges, plate and glyph sizes, focus owners), floor regions and accessibility lines.
- **`BUGS.md`**: a stub for non-visual bugs noticed while driving the app.

### Pack limits

The pack is made for reviewers whose image input downscales anything over about 1568 px on the long side or
1.15 MP. Every image fits 1.15 MP: a 1:1 image as drawn, or the pack fails; the others are fitted to 1.0 MP.

A focus pack holds at most 14 images, counting the contact sheets of "neither" frames that follow a recording which
has them. Over 14, or with an image over 1.15 MP, `pack.py` fails (exit 3) and no pack of the run is published,
so a pack cannot grow round by round: an image added to a full scope replaces another. Keep a scope that shows
recordings under 14, so a "neither" sheet has room.

The core set in `INDEX.md` is about 20 images under the same per-image limits. The full capture is for the
automatic checks and whoever leads a review; a reviewer gets one focus pack.

## Privacy

Only generated fixtures are shown. The app runs in a private user and mount namespace (`neutral_ns.sh`) where the
work folder is bind-mounted at `/mnt/ferrous`, so the folder rows, the art viewer's Folder row and the diagnostics
log name no home folder. As a second guard, the probe records every text that names the real home folder with its
rect, and `pack.py` paints those out of every shot and frame and fails if any remain.

The check fails closed: an image without the evidence it reads is unverified, and an unverified image fails the
pack like a path left in a shot (exit 3; a focus-only run then publishes nothing). The evidence is:

- for a shot, its layout walk, so `SHOT_LAYOUT=0` fails the check;
- for a composite (an image a macro cuts from grabs that have no entry of their own, such as the 1:1 sheets), the
  layout walk of every grab it was cut from, none of which may name the home folder, since a composite cannot be
  painted. Every image a macro saves lists all the grabs and shots that macro has used so far, so each image cut
  from one grab lists it;
- for an image drawn without app pixels (the icon sheets, drawn from SVGs), the marker `no_app_pixels`, which a
  macro sets with `draws_without_app_pixels()`. A macro that saves an image from no grab without it fails its
  state, and an index entry with neither sources nor the marker fails the check;
- for a recording, its item trace, and the neutral paths: the trace records where items are, not their text, so
  frames recorded with `SHOT_NEUTRAL=0` cannot be checked. A run at the real paths therefore fails the check
  whenever it records a transition. A menu drawn into a recording's frames needs its items in the trace too.

## Known traps

- **Always rebuild.** The build step always runs. Never point `SHOT_APP` at a binary someone else may rebuild
  mid-run, and never skip the build because the mirror looked unchanged: a failed build would leave an older
  binary under a newer source.
- **Don't overlap captures with builds.** A census or a full capture uses about 10 GB over the idle baseline at
  its peak, while packing (shooting with 8 workers: about 5 GB); with a build beside it, a 32 GB machine can run
  out of memory. The recordings are also timing measurements, which a busy machine skews. Runs take one lock per work folder (`$SHOT_WORK/.run.lock`), whatever
  their build tag: a second run waits for the first. Every tag shares the probes, the fixtures, the template
  database, the setup app and the bus sockets, so runs that must go side by side need separate work folders
  (`SHOT_WORK`). Use `SHOT_BUILD_WRAPPER` to keep the compile step in line with your other builds.
- **Neutral paths need user namespaces.** `neutral_ns.sh` needs unprivileged user and mount namespaces (on by
  default on Fedora); the work folder must not be under `/mnt`, which the namespace covers. Paths outside the work
  folder (such as the source tree) stay real. `SHOT_NEUTRAL=0` runs without; the pack then paints the paths out
  of the shots, but it cannot check recordings, so its privacy check fails when there are any (see Privacy).
- **The probe's input goes to the app's windows**: the middle button (`mpress`, `mdmove`, `mrelease`, `mclick`),
  the pointer leaving the window (`leave`), keys, held keys (`keydown`, `keyup`). Such a key is past Qt's shortcut
  map, so the focused item gets it: where a shortcut must take it first (the search palette's Menu key), use
  `kkey`, a real key through KWin. The pointer's cursor is KWin's, so no grab or recording shows it.
- **Offscreen and private only.** Each app runs in its own `dbus-run-session` with a private bus socket and its
  own XDG folders, so the single-instance handoff and MPRIS never reach a Ferrous you are running; the driver
  records the private bus's names at start, and the template scan refuses to run if a Ferrous or MPRIS name is
  already there. Its `XDG_RUNTIME_DIR`, which holds the sockets of KWin and the bus, is a short private folder of
  its own in `/run/user/<uid>` (or `/tmp`), so no work folder or round name can make a socket's path too long; the
  driver removes it when the app quits. Run it from a terminal session; it unsets `DISPLAY` and `WAYLAND_DISPLAY` for the app and opens
  no window. Use `SHOT_KWIN=1` (the default in `shoot_round.sh`): plain `QT_QPA_PLATFORM=offscreen` uses the
  software renderer, which draws the plots wrong.
- **A grab takes as long as the machine is busy** (it encodes a PNG and walks the layout). Never make one race
  a timer of the app's, as `closeups` once raced a tooltip's 700 ms delay with two: hold the timer back
  (`states.tooltip_held`) or wait for the state.
- **Fresh template database.** The library database stores absolute paths. It is rebuilt when its key (Rust
  sources, fixtures, the library's path, neutral or not) changes; a session fails loudly if the library's roots
  are not the fixture library.
- **KWin's own window animations** are not in the recordings: they run in the compositor, and KWin's screenshot
  interface manages only about 17 frames a second.
- **Menus are windows of their own** (#642). KWin opens such a popup window only for a client that has had input
  from the compositor, and the probe's events go to the app's windows directly. So each session first presses
  Shift once through KWin's fake-input protocol (`kwin_input.py`; the driver's `.desktop` file lets this Python
  use it). After that the probe sends a key to the open menu's window, and a pointer event to the menu window
  under it, as KWin would.
- **Qt's pointer starts at 0, 0.** On Wayland Qt knows the pointer from where it last entered a window, and the
  probe's events are no enter. Until one, a closing menu hovered what is at 0, 0, File, and later clicks on the
  menu bar opened File in place of the menu clicked. So each session also moves KWin's pointer into the window
  at `away`'s neutral spot and out again, and `menu I` fails unless menu I is what shows.
- **A main-window grab draws in its open menus**, each at its place, and grows right and down for a menu that
  reaches past the window, mid grey there. The menus' KWin shadows are not in it. A main-window strip does the same
  for every frame (`popup_frames.py`): the probe records each menu window's frames and notes where it shows, moves
  and hides, and its item trace has the menus' items at their place in the main window, so the privacy check covers
  them. A menu is cut at the strip's crop; without one the frames grow for it. A `win=` strip records its window
  alone.
- **Scale 2 is KWin's output scale**, as on Plasma: the driver writes the session's `kwinoutputconfig.json` (KWin's
  `--scale` alone sizes the virtual output but leaves its scale at 1), and the app gets no Qt scale variable. With
  `QT_SCALE_FACTOR` instead, QtWayland would open a menu window at half its offset from the window (#665). KWin's
  coordinates (window frames, area captures) are then logical px like the app's, and its captures, its decorations
  and every grab are in device px. A session fails when its window's device pixel ratio is not its scale.

## Files

| File | Role |
| --- | --- |
| `shoot_round.sh` | the entry point: mirror, build, probes, fixtures, template DB, shoot, analyse, pack |
| `build_probes.sh` | builds `shotprobe.so` and `iconprobe` into `$SHOT_PROBE_DIR` (default `$SHOT_WORK/probe`), where `driver.py` loads both from |
| `neutral_ns.sh` | runs a command with the work folder at `/mnt/ferrous` |
| `driver.py` | starts one isolated app (KWin, D-Bus, XDG folders, settings, theme) and talks to the probe |
| `kwin_input.py` | sends real input through the session's KWin (its fake-input protocol), with no Wayland library; `ui/tests/KWinFakeInput.h` does the same for the UI tests' checks of the menus' windows on KWin |
| `shotlib.py` | a session: grabs, recordings, KWin window captures, the shot index |
| `runner.py` | runs the state table in parallel workers; its docstring lists the step syntax |
| `states.py` | the state table, sessions, macros, sheets, the core set and the checks a state must pass |
| `focus.py` | the focus scopes and the census: sessions, sheets and images with what to look at |
| `focus_select.py` | which lines of each session a focus capture shoots, and what its pack builds |
| `colours.py`, `framestore.py` | exact colour counts, and a recording's frames decoded once, for the analysers |
| `popup_frames.py` | draws a main-window strip's menus into its frames |
| `layout.py`, `contrast.py`, `motion_strip.py`, `motion_inventory.py` | the analysers |
| `chrome.py` | the chrome's heights from the rest shots' layout walks, compared with an earlier round |
| `pack.py` | sheets, strips, privacy painting, `INDEX.md`, `CORE-FACTS.md`, the focus packs |
| `setup_db_round.py` | scans the fixture library into the template DB |
| `make_*.py` | the fixture generators |
| `shotprobe.cpp`, `iconprobe.cpp` | the probes |

`test_*.py` are unit tests of the harness that need no KWin, app or shots:
`python3 -m unittest discover -s tools/ui-capture -p 'test_*.py'`.

To add a state, add one line to `states.STATES`: `(session, area, state, steps, description)`, with steps separated
by ` | ` (see `runner.py`). Lines run in order in one app per session and theme; a state starting with `_` is setup
only.
