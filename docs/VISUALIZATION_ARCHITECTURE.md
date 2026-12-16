# Visualization architecture

At `0:10`, a centered spectrogram can already show a drum hit at `0:12`.
Playback supplies the clock. Analysis reads the file independently, so it
can decode ahead, jump to a passage or scan the whole track for peaks.

[Seeks and track changes](#spectrogram-transitions) · [Threads and queues](#ownership-and-backpressure) ·
[Memory](#memory-limits) · [Waveform](#waveform-queries) · [Rendering](#qt-rendering-and-visibility) ·
[Frame timing](#frame-scheduling) · [Tests](#validation-and-profiling)

## Playback and analysis

The [engine](../src/playback/clock.rs) timestamps each position sample with
`CLOCK_MONOTONIC` and reports whether playback is advancing. Qt’s
[PlaybackClock](../ui/src/PlaybackClock.h) extrapolates that position for
the transport bar, plots, level meter and MPRIS. Small corrections briefly
adjust the clock’s speed. A seek or track change resets its starting point.

Three identifiers answer different questions when work finishes late.

| Question | What to check |
| --- | --- |
| Is this the same play? | Check the **track token** before applying a snapshot. Even Repeat One starts a new play. |
| Are these columns still valid? | Check the spectrogram **generation**. A zoom can change it mid-track. A gapless transition can keep it across two plays. |
| Can we reuse cached audio? | Check the **file identity**. A replacement can have the same path, length and modification time. |

### How samples line up

[Analysis](../src/analysis/decoders.rs) tries Symphonia first, except for
raw AC-3 and DTS, which go directly to GStreamer. GStreamer also handles
files that Symphonia cannot open or from which it decodes no audio.

- **Start of track.** Symphonia trims MP3 encoder delay and padding and Ogg
  Vorbis pre-skip. Symphonia 0.5 lacks equivalent trimming for AAC.
- **Seek.** Decode the preroll the codec needs, then trim by packet timestamps
  to the requested frame. Overlapping packets contribute only new frames.
- **Matroska.** Map each buffer timestamp to stream time through its GStreamer
  segment. Between discontinuities, count decoded samples when timestamps
  differ from the expected position by up to two milliseconds. This keeps
  sub-millisecond packets intact. Seek 100 ms early to give the decoder
  overlap samples. If the first cue still lands past the target, decode
  from the beginning. Trim to the requested frame in both cases.
- **Gaps.** The spectrogram and overview fill gaps with silence in bounded
  batches. Waveform detail preserves the difference between missing samples
  and recorded silence.
- **Format changes.** If the GStreamer decoder changes rate midstream, it
  converts those samples to the initial rate to keep one timeline. Each
  spectrogram lane gets every frame, even when the channel count changes.
  Mono supplies all lanes.

### How to read a spectrogram column

The [column hop](../src/analysis/column_hop.rs) is the number of samples
between columns. Each column sits on a fixed sample grid, so a drum hit
stays at the same time after a seek or pan.

The FFT size determines how many samples each analysis window covers.
The worker centers the windows on the grid. When several windows contribute
to one column, it keeps the peak in each frequency bin.

| Sample rate | Column spacing at 1× | Optional upper frequency limit |
| --- | --- | --- |
| Multiple of 11,025 Hz | About 23.2 ms (1,024 samples at 44.1 kHz) | 22,050 Hz |
| Other rates | About 21.3 ms (1,024 samples at 48 kHz) | 24,000 Hz |

For example, 48 and 96 kHz files scroll at the same speed. At 1× their
columns are 1,024 and 2,048 samples apart respectively. Zooming in reduces
the hop. With short-track stretching enabled, [fit zoom](../src/analysis/centered_view.rs)
can reach 64× to fill the view. Wheel zoom stops at 16×.

The [frequency cap](../src/analysis/frequency_cap.rs) defaults to off. It
keeps the full FFT and sends only bins up to the lower of the cap and
Nyquist. At 96 kHz this roughly halves the bytes per column. Qt uses
`sampleRate / fftSize` Hz per bin for the image, grid and crosshair.
Both values come from the displayed session, so a change in playback’s
reported rate cannot rescale existing columns.

### Spectral Pan and Spectral Phase

The [pair projection](../src/analysis/spectral_pair.rs) compares complex FFT
bins from two synchronized native channels before computing power. Pan is
the difference in magnitudes (second minus first) divided by the greater
magnitude. Phase is the angle of the second bin times the conjugate of the
first. Both channels must reach −100 dBFS in that bin. An unavailable
channel silences the pair instead of duplicating a mono signal.

The worker splits each bin between the two nearest positions on a 361-row
axis. Within a window, it adds the stronger channel’s frequency-weighted
magnitudes in three overlapping bands. A five-tap binomial filter spreads
each trace along the axis before conversion to dB. It wraps at ±180° in
Phase and stops at the channel edges in Pan. Each row retains at least
its original magnitude. When a column covers fewer than two windows,
the filter gives neighboring rows more weight to keep sparse traces visible.

Bins at or below 30 Hz have no color and do not compete for the peak.
The worker splits each bin’s power between its two rows and uses squared
filter weights for neighboring rows. The strongest contribution selects one
window for all three colors and the peak readout. This keeps simultaneous
tones mixed without turning successive tones white when zoomed out.

Qt paints the strongest peak when several rows or columns share a pixel.
The crosshair uses the rows in that pixel at the pointer’s time. Qt maps
the selected dB range directly to brightness. The legend samples the
same color curves at −12 dBFS.

Command 92 selects the plot and ordered pair independently of the ordinary
channel preference. Pair frames (0xA3) extend the 0xA2 header with that same
four-byte tag. Qt rejects old plots and pairs before routing any columns.
One lane uses six bytes per row, bottom first, with three color levels, the
peak level and a little-endian 16-bit bin. The column stride includes all
six bytes in both the ring and staging budgets.

## Spectrogram transitions

The worker decodes columns in **sessions**. Each Qt pane stores them in a
**ring buffer** that reuses space as old columns fall out of view. A new
session can reuse columns if their meaning and position still match.

**Rolling** shows what has played. **Centered** shows a window of the file
that can extend ahead of the playhead.

| Event | Rolling | Centered |
| --- | --- | --- |
| Playback advances | Fill history, then decode ahead at up to twice real time. | Prioritize the right edge while filling the left. |
| User seeks | Seek in the playing file. Keep visible history. | Reuse buffered columns where possible. Otherwise seek or restart around the view. |
| Stop, then play the same track | Keep history on stop. Restart the session on play. | Seek to zero, then to the new position. A whole track can stay in the ring throughout. |
| Manual track change | Clear history. | Start on the new timeline. Replaying the same file can transfer matching columns to the new token. |
| Gapless playback, including Repeat One | Append a compatible successor to the continuous timeline. | Start the successor at column zero, using staged columns if available. |
| Zoom, FFT size, frequency cap or channel view changes | Rebuild around the playhead. | Rebuild around the current view, even after a pan. |

The [bridge](../src/frontend_bridge/events.rs) distinguishes ordinary
position updates from explicit seeks. A seek can skip intervening audio.
If the output queue is full or the worker may be reading another file,
control starts a fresh session so the seek can supersede the old work.

### Filling a centered view

The [control thread](../src/analysis/mod.rs) first checks whether the running
session can reach the requested view. The [worker](../src/analysis/session.rs)
then checks what it has actually decoded. It can keep the view if the ring
still holds the left edge and the playhead column is available or next in line.

**After a large jump, fill the playhead first.** When at least 64 columns
precede it in the new window, the worker changes the decoding order.

1. Decode from the playhead to two seconds beyond the right edge.
2. Fill the missing columns on the left. Return to the right if playback
   catches up.
3. Continue forward. If the right side already reached the end of the file,
   publish the end after the left side arrives.

Use the actual end of the audio even if a duration estimate put the target
past it. A worker parked at the end can still seek. After a failed session
the plot clears and the next seek starts a new session.

**Panning changes the priority.** The user can move the view without seeking
the audio. When the ring still holds part of the view, the worker starts with
the edge the pan uncovered. A backward pan fills from the left. A forward pan
continues from the last column sent, unless queued columns would be discarded.

### Gapless playback

GStreamer’s `about-to-finish` lets analysis prepare the next track.
A probe guides staging. The worker verifies the sample rate and channel
count when it opens the file.

- **Rolling.** Playback time returns to zero at the boundary. The worker
  reports where the successor starts on the continuous timeline. Until then,
  control uses the outgoing track’s last position. A rate or channel count
  mismatch starts a fresh session. A different bin count also clears the ring.
- **Centered.** A staging worker prepares a prefix. At the switch, the main
  worker sends the outgoing track’s actual extent, then the matching prefix.
  Decoding from zero replaces those columns in place. Qt keeps the outgoing
  image until the successor’s playback starts.

Cancelling a predicted successor cannot undo a switch the worker already
made. Control tracks that possibility until the worker confirms or rejects
the continuation, or a fresh session opens the playing file.

## Ownership and backpressure

| Owner | Work it does |
| --- | --- |
| [Analysis control](../src/analysis/mod.rs) | Tracks the active play, settings and view. Creates generations and decides when to restart, stage or cancel work. |
| [File helper](../src/analysis/track_io.rs) | Reads file stamps, probes formats and handles overview caches so a slow file or database cannot block seeks on the control thread. |
| [Spectrogram worker](../src/analysis/session.rs) | Owns the decoder, FFT plans, peak hold and pending batch. It is the only writer of spectral chunks, including resets and staged data. |
| [Spectral relay](../src/frontend_bridge/ffi.rs) | Serializes batches before taking the queue lock. It can wait for Qt while playback commands and snapshots continue through a separate path. |
| [Qt pane](../ui/src/SpectrogramItem.cpp) | Owns its raw column ring and rendered canvas under a mutex. Panes can share immutable frequency projections and colour tables. |

For four or more channels, the worker can split [FFT batches](../src/analysis/stft_batch.rs)
across itself and up to two helpers. It interleaves results in channel order.
GStreamer already decodes on separate threads, so its sessions skip these
helpers. On Linux the [background workers](../src/worker_thread.rs) yield
CPU priority to playback and the UI.

Restarting on an unchanged file can reuse GStreamer’s pipeline and seek
index. This avoids reading from the start on every pan. Stopping the session,
changing files or encountering a failure releases it. Symphonia decoders
reopen on restart.

### From Rust to Qt

[The output channel](../src/analysis/output.rs) preserves the active stream’s
order. Dropping its oldest batch would leave holes in the image. When the
queue fills, the producer waits. A generation change lets a blocked sender
abandon obsolete work. Shutdown wakes the relay.

- A **reset** tells Qt how to place subsequent columns and whether to clear
  history. A centered refill of the same play can keep overlapping columns.
  A change in the data layout invalidates them.
- A **chunk** packs all channels of one column together, one byte per frequency bin for an ordinary spectrogram.
  It carries the column index, sample rate, hop, FFT size and session width.
  A newer track token can arrive without a reset during rolling gapless playback.
- A **completion** gives the decoded extent. Qt applies it to the matching
  track so a late end marker cannot shorten the next one.

Keep the [Rust interface](../src/frontend_bridge/ffi.rs),
[C++ declarations](../ui/src/FerrousBridgeFfi.h) and
[command codec](../ui/src/BinaryBridgeCodec.cpp) in sync. Return each Rust
buffer to its matching free function with the original length.

### Memory limits

| Storage | Limit and behavior |
| --- | --- |
| [GStreamer analysis sink](../src/analysis/decoders.rs) | Eight buffers. A full sink pauses the producer without losing audio. |
| [Spectral output](../src/frontend_bridge/mod.rs) | Four batches before serialization. The serialized queue holds up to 16 MiB. |
| Centered successor | Up to 8 MiB of staged columns. |
| [Spectrogram lookahead](../src/analysis/retention.rs) | 64 MiB across channels for speculative work. The minimum needed to display the view takes precedence. |
| [Waveform samples](../src/analysis/waveform_service.rs) | 32 MiB of recently used audio samples (PCM), plus the final tile and the last tile decoded. |
| Fine summaries, 64–512 frames per point | Separate 16 MiB cache. With only the meter reading, this and the PCM cache shrink to 2 MiB each. |
| Coarse summaries, 1,024–16,384 frames per point | 16 MiB for the open file. One pending file can retain another 16 MiB and its final PCM tile. |

Rust and Qt share `ferrous_ffi_spectrogram_ring_capacity`. In addition to
lookahead, the ring keeps one view of history in centered mode and two in
rolling mode. The calculation uses at least 1,920 logical pixels. Opening
a wider viewer grows the ring. It can shrink on a reset that clears history.

The first lane can also keep one ring per inactive single-lane plot
(downmix, Pan or Phase). Only the selected plot receives new columns.
On return, the lane can redraw matching columns while the worker refills
the view. The ordered channel pair, track token and column spacing must
match. Changing tracks, switching between Rolling and Centered, or
changing the FFT size or frequency cap discards the saved rings.
Taking the window off screen releases them along with the active ring.
Rolling history that still spans a gapless transition belongs to the
continuous timeline. The first plot switch starts a new timeline for
the playing file, so that history cannot be restored on return.

These budgets exclude the rendered images, decoder state and work in flight.
On glibc, [allocator setup](../ui/src/HeapAllocator.cpp) sets the mapping and
trim thresholds to 128 KiB unless overridden through `GLIBC_TUNABLES`.
[HeapTrimmer](../ui/src/HeapTrimmer.cpp) schedules a trim when the track or
queue length changes or the main window goes off screen. A worker runs it
after five seconds without another request.

## Waveform queries

The **overview** is a compact set of peaks for the whole track. The
**detail window** gives the editor or level meter the extrema for a specific
time range at a chosen resolution. A saved overview alone cannot answer
a per-channel query.

### Overview and coverage

On a cache miss, a background job reads the entire source at its native
rate. Each peak includes every sample in its interval across all channels.
For [FLAC](../src/analysis/overview_decoder.rs), one reader sends batches
of independent frames to at most three helpers. The job consumes the results
in file order, including any decode errors. The file is read sequentially
even when the decoders work in parallel.

The job sends a [first preview](../src/analysis/fft.rs) once it has enough peaks
and subsequent previews at least 240 ms apart. Each update says how much
audio it covers.

- **Complete.** [The cache](../src/analysis/cache.rs) keeps up to 256 tracks
  in memory and prunes the database to the 32,768 most recently used entries
  (up to 128 MiB of peak data, plus SQLite overhead). Stopping with a track
  selected keeps its overview.
- **Interrupted by a read error.** Show the covered portion and try again
  on the next play. Only complete overviews are saved.
- **File ends early.** For lossless or PCM audio with a known length,
  compare the last decoded packet’s end with the header. An interior gap
  alone does not shorten the track. The bridge reports the cut once per play
  in Recent Issues. `ANALYSIS_FLAG_WAVEFORM_ENDS_EARLY` tells the plot to
  mark where the audio ends.

### Detail and cache reuse

Qt workers request and parse [waveform windows](../src/analysis/waveform_window.rs).
The `WVF2` reply carries minima and maxima for each native channel, followed
by those of the arithmetic downmix. **Mix the samples before measuring peaks.**
Two channels with opposite signals can each peak at full scale while their
mix is silent.

The [Rust service](../src/analysis/waveform_service.rs) shares a decoder
between readers of the same file. Each request holds it for one 16,384-frame
tile at a time, so the meter can read between tiles of a long editor request.

- **Close up.** Below 64 frames per point, use PCM. Read clipped endpoints
  from samples too, so no peak outside the requested range slips in.
- **Zoomed out.** Use the [summary pyramid](../src/analysis/waveform_pyramid.rs).
  The overview uses the track length and channel count to choose the finest
  coarse level that fits the full track in 16 MiB. Each row keeps the exact
  extrema over 1,024 to 16,384 frames. For finer views, or tiles that still
  do not fit, reuse fine summaries or decode the requested range.
- **After an [overview decode](../src/analysis/waveform_prefill.rs).** Reuse
  the coarse summaries and final PCM tile only after a complete decode with
  the same decoder, rate, channel count and file identity. The identity
  includes the path, device, inode, length, modification time and change time.

The editor and meter [retain the file](../ui/src/WaveformReaderLease.cpp)
while they need it. The last release closes the decoder off the GUI thread.
The current track’s coarse data can wait for the next reader. Cancelled
requests leave no partially decoded tile in the cache.

### When playback outruns detail

The editor keeps one request in flight. While playing, 90% of the extra
range lies ahead of the view. Paused, the margins are equal. A request
that still overlaps a moving view can finish. The editor then asks for
any missing range.

At deep zoom, playback can leave the available data behind. Keep overlapping
samples and tiles visible and leave gaps blank. Redrawing the same incomplete
raster every frame would waste a full-screen upload. On zoom out, keep the old
view until the new detail is ready. Both requests and tiles carry generation
numbers so a late result cannot overwrite a newer one.

## Qt rendering and visibility

### Switching plots and hiding windows

[Main.qml](../ui/qml/Main.qml) keeps the spectrogram running under the
waveform so switching back is immediate. While covered, it ignores input
and stays out of the accessibility tree. Switching to the waveform keeps
the spectrogram visible until the waveform has a picture to show.

All plots share a default time scale. The spectrogram’s width, sample
rate and column spacing determine the span in seconds. The waveform
divides the track duration by that span to get its default zoom factor,
with a minimum of 1 for a track that fits. The controls show zoom
relative to that default. Reset Zoom restores the shared scale.

Switching plots transfers the requested span even while the spectrogram
waits for new columns. At either spectrogram zoom limit, the waveform
keeps its own scale for the return trip. Scrolling out to the whole
waveform keeps that choice on a round trip during the same play.

While the window is on screen, a hidden waveform can fetch detail at
the initial scale when the overview alone cannot draw the channels or mix
accurately. It waits for a complete overview so it can reuse the new
summaries. On a cache hit or if the file ends early, the editor requests
detail only when shown. It keeps the result and releases its reader.

[WindowPresence](../ui/src/WindowPresence.cpp) checks visibility, minimization
and exposure. A previously exposed window gets two seconds of grace if it
loses exposure. This avoids restarting analysis during a brief resize or
desktop switch. Hiding the window ends its activity immediately.

| What goes off screen? | What happens |
| --- | --- |
| One spectrogram pane, while another remains visible | Keep incoming columns. Skip playback frames and canvas updates until the pane returns. |
| The last visible spectrogram pane | [BridgeClient](../ui/src/BridgeClient.cpp) stops spectral decoding and staging. All panes release their rings and canvases. Transport and track updates continue. |
| A waveform window | Cancel detail work and release the reader. On return, request only detail the current view lacks. The overview job runs independently. |
| The level meter | Clear levels, cancel queries and release the reader. |

**What if a reset is still in the queue?** Qt waits for Rust to acknowledge
the stops it sent, then accepts only generations newer than the last stop.
That keeps stale resets and data out of the empty ring. On return, decoding
starts at the latest position, with a view of history in rolling mode.

### Frame scheduling

A 60 Hz display can show the same plot on consecutive refreshes. At 48 kHz,
1× zoom and 100% display scale, a scrolling spectrogram moves **46.875 pixels
per second** (48,000 ÷ 1,024). It moves in whole device pixels. To investigate
a jump, compare the distance moved with the elapsed playback time.

[PlaybackFrameScheduler](../ui/src/PlaybackFrameScheduler.h) coordinates the
spectrogram panes and waveform editor in each window. After a frame swap,
the items work out when the next pixel or column will change.

| When the next change is due | How Qt schedules it |
| --- | --- |
| Next refresh | Request the frame immediately after the swap. Missing the Wayland frame callback can delay it by a full refresh. |
| One refresh later, during frequent motion | Keep the window updating through the intervening refresh. The plot can reuse its image. |
| Further ahead | Use one timer shared by the window’s plots, aligned to the observed refresh interval. |

A small clock correction reschedules the next frame. A seek, track change,
pause or resume draws immediately. QML’s time text changes once per second
and the seek bar steps by device pixel. Relative seeks and MPRIS read the
clock directly, even when the main window’s display timer is off.

**Fast waveform scrolling** has a separate limit. Above 4,000 logical pixels
per second, the editor targets 120 fps at evenly spaced refreshes. That’s
every third refresh at 360 Hz and every second at 240 Hz. The limit lifts
below 3,200 pixels per second to avoid repeated switching near the cutoff.

### Panning and following playback

A [middle drag or autoscroll](SHORTCUTS.md#explore-a-passage-while-the-music-plays)
detaches a zoomed waveform or centered spectrogram. [ViewAutoscroll](../ui/src/ViewAutoscroll.cpp)
uses pointer distance and elapsed time between frames. It retains fractional
movement and stops requesting frames in the dead zone or at a track boundary.

[SpectrogramViewFollow](../ui/src/SpectrogramViewFollow.cpp) shares one view
across lanes. It sends the view’s center time and track token to Rust at
most once every 50 ms during movement, then sends the final position.
Returning to the playhead clears the anchor immediately. Rust ignores anchors
from an earlier play.

On release, [ViewFollow](../ui/src/ViewFollow.h) decides when to glide back.

- **Playhead before 85% of the view.** Start the glide when it reaches 85%.
- **Past 85% but still visible.** Start at the right edge and keep the
  playhead in sight as it returns to the middle.
- **Already beyond the view.** Leave the view where the user put it.

The glide follows playback time. Switching between centered plots transfers
the center of a detached view and arms it again for the current playhead.

A [scrub](SHORTCUTS.md#scrub-through-a-track) parks the last drawn range
on release. A rolling spectrogram shows playback history and accepts no
scrub gestures. Scrubbing the waveform leaves that history alone until the
final seek.

The engine takes the [playback marker](SHORTCUTS.md#set-a-playback-marker)
and the paused position from the same scrub progress sample. It handles
Play/Pause in command order, so Space immediately after release can use
the pending cue before the UI receives a paused snapshot. Subsequent plays
return to the marker. Like the scrub cue, that jump takes no user seek serial.
The marker belongs to the current play and is omitted from saved sessions.

The engine numbers each start from a marker before it cues the audio.
The waveform and centered plots use that number once, even when the first
snapshot already shows advancing playback. The view holds through preroll.
For a marker or scrub endpoint between 15% and 85% of the last drawn range,
the playhead crosses the parked view until it reaches the 85% point. The
spectrogram keeps decoding around the view’s center until the glide starts.
In either outer margin, the glide starts at the marker as playback advances.
An offscreen marker goes straight to the usual following view.

**Switching from centered to rolling** needs a whole view of history behind
the playhead. A centered session can fill the missing left half. If the session
followed a user-moved view, analysis restarts around the playhead instead.

### Spectrogram rendering

Each [spectrogram pane](../ui/src/SpectrogramItem.h) keeps three forms of
the same view.

1. **Ring.** Raw frequency bins occupy blocks of 64 columns allocated on
   first write. Rolling sessions normally append in arrival order. Centered
   sessions place columns by index so the left side can arrive last. The
   reset carries that choice across a mode switch, even if Qt has switched
   to rolling before the first batch arrives.
2. **Canvas.** A small pan redraws only the exposed pixels. A worker
   rasterizes larger moves. While it works, the old image stays aligned
   to its original times. Only a result matching both the latest request
   and the current ring generation can replace it.
3. **Textures.** OpenGL uploads changed spans of a persistent texture.
   Other renderers replace affected 64-column tiles. Moving to a different
   window creates textures for its graphics context. Moving just the
   playhead leaves the canvas textures alone.

After a centered seek, the pane can hold its previous image until the
playhead column arrives, then show gaps on the left as they fill. A zoom
preview waits for coverage of the whole view. Columns decoded ahead of
playback need no extra frame until they enter the visible range.

### Waveform rendering

The [waveform editor](../ui/src/WaveformEditorItem.cpp) chooses how to draw
the [available detail](#when-playback-outruns-detail) based on zoom and speed.

| View | What changes as the track plays |
| --- | --- |
| Scrolling waveform | Workers draw tiles up to 50 ms ahead. The scene graph reuses textures. Available minima and maxima fill the columns of pending tiles. |
| Individual samples | At two logical pixels per sample, the native renderer moves existing geometry and builds new chunks at the edge. The software renderer keeps one raster pass. |
| A whole view or more per frame | Build only the visible parts of each chunk. Reuse chunks again when movement falls below 80% of the view width per frame. |

Each chunk owns its sample markers and the segments starting at those samples.
It reads three neighbouring samples on each side so curves meet at the boundary.
Changes to the track, detail, zoom, channel selection or geometry invalidate
affected chunks.

See the [editor](../ui/src/WaveformEditorItem.h) for chunk sizing and the
[scene graph](../ui/src/WaveformSceneGraph.cpp) for the vertex limit that
keeps each node within Qt’s 16-bit index range.

## The plot layer

[PlotLayer.qml](../ui/qml/viewers/PlotLayer.qml) provides the lane labels,
Mute, Solo and Volume controls, plot switch, meter and end-of-file warning. Both
plots use the same [lane boundaries](../ui/qml/logic/PlotLanes.js).
The spectral plots share a time scale. The same setting controls the
spectrogram’s frequency scale and the pan and phase labels and guides.
The pair plots have an independent frequency legend. See the
[design guide](UI_DESIGN.md#visualization-and-viewers) for layout and
[plot colours](UI_DESIGN.md#plot-colours).

[Crosshair readouts](../ui/src/CrosshairReadout.h) reserve space using the
widest possible text so values changing under the pointer cannot make a
label appear and disappear. Each readout follows its own axis and avoids
the lane controls. In rolling history, a time left of a gapless boundary
belongs to the previous track.

### Channel positions

The metadata worker [probes speaker positions](../src/analysis/channel_layout.rs)
in native PCM order. Known layouts get a name and icon. For an unknown
layout the status bar keeps the channel count and unidentified surround
lanes use numbers. Late labels update the lanes, meter tooltips and
accessible names without clearing the plot.

The [channel mixer](../ui/qml/components/ChannelSlider.qml) follows the decoded
order in both plots. The [playback gain stage](../src/playback/gain_stage.rs)
applies each level before speaker conversion, together with ReplayGain to
avoid rounding twice. A new source starts at unity. A Repeat-One replay keeps
the levels from the previous pass. The output makes that choice when the
stream starts, before the engine receives the track change.

[Channel pan](../src/playback/channel_pan.rs) follows the same source
lifetime. Playback reports the lane count for pan only when the effective
input is unpositioned and the converter produces stereo. Centered playback
uses the converter’s usual output. When panning, the mixer reads its input
after gain, mute and solo and writes the stereo mix in the negotiated format
before resampling. Playback and scrubbing use the same per-sample ramps.
Positioned routing bypasses the stored pan values.

### Level meter

[LevelMeterItem](../ui/src/LevelMeterItem.cpp) measures the source before
listening volume, channel levels, mute and solo. A single lane shows the loudest channel.
Separate lanes show their own channels. That’s why the meter can still
light up when a downmixed waveform shows cancellation.

The meter requests up to 2,048 points over two seconds through the editor’s
`WVF2` interface. It keeps a current window, a staged replacement and at most
one request in flight. Each bin counts once, when the playhead reaches its
end. This keeps the decay independent of the display refresh rate.

- The scale runs from −60 to 0 dBFS. The fill rises immediately and falls
  at 20 dB/s. The peak holds for 1.5 seconds before falling at the same
  rate. Full scale lights the clip indicator for two seconds.
- Pause lets levels decay. Stop and discontinuities clear them. Once a
  paused or stopped meter settles, it requests no frames and runs no timer.
- The [meter setting](../src/frontend_bridge/config.rs) defaults to off
  for new installs. Older settings files without `show_level_meter` keep
  it on. An enabled meter reserves its width even when playback stops.

## Validation and profiling

Run [the full suite](DEVELOPMENT.md#validation) for changes that cross the
Rust and Qt boundary. Use GStreamer for gapless playback. The mock backend
has no `about-to-finish` phase.

| If you change… | Check these cases |
| --- | --- |
| [Session scheduling](../src/analysis/session.rs) | Seek near the end, pan both ways and change modes before the reset arrives. Check the [Qt canvas](../ui/tests/tst_qml_smoke_spectrogram_canvas.cpp) for missing or misplaced columns. |
| [Playback transitions](../ui/tests/tst_qml_smoke_spectrogram_playback.cpp) | Try a compatible successor, a different rate or channel count, Repeat One and a seek while the next file is staged. |
| [Waveform delivery](../ui/tests/tst_qml_smoke_waveform.cpp) | Cancel a request, switch plots before detail arrives and check [partial coverage](../ui/tests/tst_qml_smoke_waveform_coverage.cpp). |
| [Clock and frame timing](../ui/tests/tst_playback_clock.cpp) | Compare steady playback, pause and resume. Check [meter decay](../ui/tests/tst_level_meter.cpp) and a window leaving and returning to the screen. |

See [profiling](PROFILING.md) for seek latency, rendering benchmarks and
frame pacing on a real display.
