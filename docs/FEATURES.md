# Listening with Ferrous

[Play music](#playback) · [Manage the queue](#play-next) · [ReplayGain](#replaygain) ·
[Visualizations](#spectrogram-and-waveform) · [Edit tags](#tag-editor) ·
[Album art](#album-art) · [Last.fm](#lastfm) · [Formats](#supported-formats)

## Playback

To try a track, choose **File › Open Files…**. To browse a collection,
choose **File › Add Library Folder…**, then double-click an album.

**Opening files replaces the queue.** This also applies when you open files from
Dolphin or the command line while Ferrous is running. To keep the current queue,
choose **File › Add Files to Queue…**, **File › Add Folder to Queue…** or drag
files into place. Ferrous also imports M3U and M3U8 playlists.

Choose **File › Save Queue as Playlist…** (`Ctrl+Shift+S`) to save a UTF-8 M3U8
playlist. It keeps the queue order and repeated tracks, even with shuffle or
Play Next enabled. Tracks in the playlist’s folder or its subfolders use relative
paths so you can move them together. Other tracks use absolute paths.
To return to the saved queue, choose **File › Open Files…** and open the playlist.

- Tracks with the same file extension, such as two FLAC files, play gaplessly.
- Choose **Playback › Stop After Current Track** to finish the song and stop once, even with repeat on. Cancel it in the menu or status bar. Pausing and seeking keep it on. Stopping or changing tracks clears it. **Play** starts the finished song again, with shuffle and Play Next marks intact.
- The **Playback** menu controls shuffle and repeat. You can repeat one track or the whole queue.
- **View › Follow Current Track in Queue** keeps the playing row in view.
- When you reopen Ferrous, it restores the queue, playback position, shuffle and repeat settings.

See [Keyboard and mouse](SHORTCUTS.md) for playback controls and shortcuts.

### Audio output

Choose **Settings › Configure Ferrous… › Playback › Audio output** to send
music to a device such as a USB DAC while other apps keep using the desktop
output. Choose **System default** to let the desktop route Ferrous again.

Ferrous remembers the device. If it is unavailable at startup, playback uses
the system default. Disconnecting the selected device during playback pauses
the music by default. Clear **Pause when the selected device disconnects**
to let Ferrous continue on the system default. Your desktop can still send a
Pause command when you unplug a device. Ferrous switches back when the
device reconnects. If paused, press Play to resume.

## Library

Ferrous groups the music in your folders by artist and album. It scans the folders
on startup and watches for files you add, change or remove.

Manage folders under **Settings › Configure Ferrous… › Library**. If an album is
missing, select its folder and choose **Rescan**. Removing a folder from the
library leaves its files on disk.

If a folder is marked **Not watched for changes**, Ferrous checks it every 30 minutes.
This can happen with network shares, FUSE mounts or folders that exceed the system’s
watch limit. You can turn off **Watch library folders for changes** on the same page.

## Play Next

To play an album in the middle of shuffle, select it in the library and press
`Shift+Enter`. The album plays in order after the current track and any earlier
picks. Shuffle then resumes.

| Where you start | What happens |
| --- | --- |
| Library or library search | `Shift+Enter` adds new rows at the end of the queue and marks them. A track already in the queue gets a second copy. |
| Queue | `Q` marks the selected rows without moving them. If all are marked, it unmarks them. |
| [Find in Queue](SEARCH.md#find-in-queue) | `Ctrl+Enter` or `Shift+Enter` marks or unmarks just the row you found. |

The numbers beside the tracks show their play order. A group joins in queue order,
after any existing marks. In a mixed selection, tracks already marked keep their places.
In an empty queue, the first added track becomes current and the rest are marked.

### What plays after a marked track?

**Next** goes to the first marked track, even when repeating one track. A mark clears
as its track starts. You can mark the current track to hear it again.

- **Shuffle on.** Once the marks run out, shuffle continues. Marked tracks count as played this round.
- **Shuffle off.** Playback continues from the last marked row.
- **Previous** goes back through the tracks you actually heard.

Marks follow their rows when you reorder the queue. Stopping, playing another track
or restarting Ferrous keeps pending marks. **Edit › Clear Play Next** clears them all.

## Find in Queue

Press `Ctrl+J` to jump to a track without replacing the queue. If a file appears
twice, you can choose which copy to play. See [Search](SEARCH.md) for filters and shortcuts.

## Undo and redo

**Replaced the queue by mistake?** Close search if it’s open, then press `Ctrl+Z`.
Use `Ctrl+Shift+Z` to redo. The **Edit** menu names the change each command will make.

| Change | What Undo does |
| --- | --- |
| Add files, a folder or a selection | Removes the whole addition in one step, including any Play Next marks added with it |
| Remove tracks, clear or replace the queue | Restores the previous rows, selection and marks |
| Move tracks | Puts them back in their previous positions |
| Mark existing rows with `Q` | Marking alone has no undo step. Press `Q` again on the marked rows to unmark them. |

Restoring the queue keeps a surviving track playing. Otherwise the restored current
track starts out stopped. Undoing an addition removes its tracks just like **Delete**.
If that removes the playing track, another takes its place unless the queue is empty.

Ferrous keeps up to 100 changes until you quit. Large queues can reduce that number.
Making a new queue edit clears the remaining redo history.

## ReplayGain

ReplayGain uses loudness tags in your files. Choose a mode under
**Settings › Configure Ferrous… › Playback**.

| Mode | When to use it |
| --- | --- |
| **Off** (default) | Play without a gain adjustment |
| **Track gain** | Bring individual songs to a similar loudness |
| **Album gain** | Match albums while preserving the differences between their tracks |
| **Auto** | Use track gain for shuffle picks and album gain for everything you choose, including Play Next |

Auto keeps its choice through a seek or a repeat of the same track. Changes take
effect when you choose **Apply** or **OK**, even during playback. Hover over the
gain in the status bar to see which value Ferrous used and whether it reduced
the gain to avoid clipping.

### Why does a track sound different?

- **Missing tags.** Album gain falls back to track gain. If the chosen mode has no
  usable tag, Ferrous uses the fallback gain, initially 0 dB.
- **Preamp.** Adjusts every gain, including the fallback, by −15 to +15 dB.
- **Peaks.** A peak tag can limit the gain to prevent clipping. There’s no limiter.
- **Volume and plots.** ReplayGain leaves the volume control independent. The waveform
  and spectrogram show the original file levels.

Ferrous reads `REPLAYGAIN_*` tags and Opus `R128_*` gains. To measure loudness
and write tags, use a tool such as [rsgain](https://github.com/complexlogic/rsgain).

## Spectrogram and waveform

Press `Ctrl+1` for the spectrogram or `Ctrl+2` for the waveform. The wheel zooms
in and out, down to individual samples in the waveform. In the waveform or
a **Centered** spectral plot, [click to mark where playback starts](SHORTCUTS.md#set-a-playback-marker)
or [drag to scrub](SHORTCUTS.md#scrub-through-a-track) in either direction.
Releasing the button leaves the marker where you stopped scrubbing. Double-click a plot
to open its viewer. All plots start at the same time scale. Press `Ctrl+0`
to return to that scale, or scroll out to see the whole waveform.
If the waveform shows more time or finer detail than the spectrogram can,
switch back to return to the original waveform view.

For stereo and multichannel recordings, two more plots show how the channels
differ over time. Switch between them with the buttons on the plot or the **View**
menu. On mono tracks Ferrous shows the spectrogram until a pair is available
again. Choosing another plot changes which one Ferrous remembers.

- **Spectral Pan** (`Ctrl+3`) shows the first channel at the top and the second
  at the bottom. Equal levels appear in the center, even with opposite polarity.
- **Spectral Phase** (`Ctrl+4`) shows the second channel’s phase relative to the
  first, from −180° at the top through 0° in the center to +180° at the bottom.
  The guides mark ±90°. Opposite polarity appears at the edges, where equally
  strong signals cancel in mono. The plot leaves gaps where either signal is
  too quiet for a useful reading.

Blue shows bass, green the midrange and red the treble. Brighter traces show
stronger signals. Where colors mix, the crosshair reports the strongest
contributing frequency. For more than two channels, use the two selectors
on the plot to choose a pair. Choosing the other selector’s channel swaps
the pair. This has no effect on playback.

Under **Settings › Configure Ferrous… › Visualization**, choose how to see the track.

| Setting | Effect |
| --- | --- |
| **Rolling** | Shows the sound up to the playhead as the track plays |
| **Centered** | Shows the passage around the playhead and lets you explore ahead |
| **Downmix** or **Per channel** | Combine the channels in one view or give each its own lane with mute, solo, volume and, where available, pan controls |
| **Axis labels and time scale** | Show the time scale and the frequency, pan or phase axis for the current spectral plot |
| **Frequency legend in Pan and Phase** | Show the color key in the lower left, independently of the axes |
| **Crosshair on hover** | Read the time and level under the pointer, plus frequency in the spectral plots |

Both the axes and the frequency legend can also be toggled from **View**.

In **Per channel**, hover over the speaker beside **M** and **S** to adjust one
lane. Move away to hide the slider, or click the speaker to keep it open.
Click again or press **Escape** to close it. Choose **Channel Mixer** beside
the plot controls to show all levels.
If the pane is too small, the mixer opens in the visualization viewer.
Use the arrow keys to adjust a focused volume slider in 0.5 dB steps. **Home** silences
the channel. **End** or a double-click restores the original level (0 dB).
Right-click a speaker or slider to reset one channel or all channels.

When independent channels are mixed to stereo, a pan slider appears beside
each volume slider. **C** means center. Use the arrow keys to move left or
right, or **Home** and **End** to go all the way. Double-click or press **0**
to center one channel. Right-click a slider and choose **Center All Channels**
to restore the stereo mix without changing levels. Panning reduces the
channel in the opposite speaker and leaves the other channels alone.

Levels and pan affect playback, including scrubbing. The plots and meters
still show the source signals. Mute, Solo, seeking and Repeat-One keep your
mix. A new track starts with every channel centered at 0 dB. In Preferences,
**Channel controls** sets when the buttons appear.

You can also change the FFT window, dynamic range and frequency scale. **Limit to
22.05 or 24 kHz** hides higher frequencies in high-resolution recordings.

To inspect another passage while playback continues, see [Scrolling and zooming](SHORTCUTS.md#scrolling-and-zooming).

![A zoomed waveform with the visible passage marked on the seek bar](assets/screenshots/waveform-dark.png)

## Properties

Right-click an item in the library, queue or search results and choose **Properties**.
This opens a read-only view. For a track, **Copy Path** copies the full file
location to the clipboard. **File › Library Properties** covers the whole collection.

| Selection | What you can check |
| --- | --- |
| Track | File location, format, sample rate, bit depth, channels, tags, ReplayGain, embedded art and places in the queue |
| Album | Duration, size, mixed formats and sample rates, album gain coverage and unreadable files |
| Artist or library folder | Albums, tracks, years, total duration and size. Library folders also show the last scan. |
| Several items | Combined totals, counting each track once |

![Track properties with file details, tags and ReplayGain](assets/screenshots/properties-dark.png)

## Tag editor

Select tracks in the library or queue, right-click and choose **Edit Tags…**.
A field marked **Mixed** has different values across the selection.

| To | In the editor |
| --- | --- |
| Keep each file’s value | Leave **Mixed** alone |
| Set one value for all selected files | Type the new value |
| Clear the tag in every selected file | Press `Backspace` or `Delete` in the empty **Mixed** field, then leave the field |
| Number selected tracks | Choose **Tools › Auto Number…** |
| Discard an edit before saving | Use **Revert** beside the field |

Typing into a mixed field and erasing what you typed preserves the original values.
**Save** writes changes to the files. If a file fails to save, its original stays intact
and Ferrous reports the error.

![Editing six tracks together, with different titles and track numbers marked Mixed](assets/screenshots/edit-tags-light.png)

### Rename files from tags

Choose **Tools › Rename Files…** and review the old and new names side by side.
Ferrous flags names it can’t use. If a file changes or moves, or a proposed name
becomes unavailable before you confirm, Ferrous cancels the rename. Open the
preview again to check the new list.

## Album art

Ferrous looks for a JPEG or PNG named `cover`, `folder` or `front`, in that order,
ignoring case. Otherwise it uses the first JPEG or PNG by name. A folder image
takes priority over artwork embedded in a track.

### Replace a cover

Right-click the cover and choose **Replace from iTunes…**. Preview a suggestion
and use `Left` and `Right` to compare it with your current cover. **Apply iTunes
Artwork** chooses the suggestion even if the current cover is visible.

**Ferrous keeps no backup of replaced artwork.** Save a copy first if you want to keep it.

| What’s in the track’s folder | What Ferrous writes |
| --- | --- |
| A named cover image | Replaces that file in its original format |
| Other JPEG or PNG images only | Adds `cover.jpg` or `cover.png` and keeps the existing images |
| No JPEG or PNG images | Embeds the artwork in every track in that folder with the same album tag |

Before embedding, Ferrous checks all affected files. If any fails the check, it
writes nothing. If a write fails later, Ferrous reports which track failed.

The suggestion stays tied to the original album if playback moves on. If the
track used for the search changed, moved or disappeared, search again.

![Comparing suggested album covers from iTunes](assets/screenshots/itunes-dark.png)

## Last.fm

Scrobbling records the songs you listen to on Last.fm. It’s available in the
[Fedora RPM](INSTALL.md#fedora-rpm) and [configured source builds](DEVELOPMENT.md#build-and-run).
The Flatpak ships without it.

1. Open **Settings › Configure Ferrous… › Last.fm** and choose **Connect…**.
2. Authorize Ferrous in your browser, then choose **Complete Connection** in Ferrous.
3. Enable **Scrobble played tracks to Last.fm** and choose **Apply**.

### When does a play count?

A track must be **longer than 30 seconds**. It qualifies after you listen to
half the track or four minutes, whichever comes first. Seeking ahead adds no
listening time. When you [scrub](SHORTCUTS.md#scrub-through-a-track), each
pass counts the length of audio you hear in either direction. Scrubbing five
seconds of audio at 20% speed adds five seconds. Hover over the Last.fm
indicator for progress.

Ferrous saves each qualifying play and sends it immediately by default.
Under **Send scrobbles**, choose **When the track ends or changes** to wait until
the track ends, another starts or you stop playback. Pausing keeps it queued.
If you quit first, Ferrous sends it after the next launch.

Tracks with a title and artist can appear as **Now Playing** before they qualify.
Clear **Show tracks too short to scrobble as now playing** to exclude short tracks.

### Pause or recover scrobbling

- Click the Last.fm indicator to pause until you click again or quit. If a track
  plays during the pause, it won’t count unless it already qualified.
  Now Playing updates stop and queued scrobbles wait until you resume.
- If Last.fm is unavailable, Ferrous retries automatically. Right-click the indicator
  and choose **Last.fm Settings…** for the next retry or **Reconnect…** if asked.
- Ferrous discards queued scrobbles older than 14 days. If more than 10,000 remain,
  it drops the oldest first.
  Check **Recent Issues** for rejected scrobbles or account problems.

### Switch accounts

Use **Reconnect…** to switch accounts and keep pending scrobbles. Ferrous saves
them for the previous account, even after a restart. Reconnect that account to
send them. **Disconnect** discards the current account’s pending scrobbles.

Plays queued before your first sign-in go to the first account you connect.
**Cancel Connection** keeps those plays.

## Desktop integration

Use Plasma’s media widget, lock screen or media keys to control playback.
If you use Plasma’s Global Menu, Ferrous moves its menus there. Removing the
widget brings the menus back into the window.

Ferrous follows your Breeze colours, accent and animation speed, including
when you turn animations off.

## Supported formats

Ferrous plays MP3, FLAC, M4A/AAC, Ogg Vorbis, Opus, WAV, Monkey’s Audio
(`.ape`), AC-3, DTS and the formats below. It imports M3U and M3U8 playlists.

| Format | What to expect |
| --- | --- |
| MOGG (`.mogg`) | Standalone, unencrypted Ogg Vorbis only. Ferrous skips wrapped or encrypted files. |
| M4B | An audiobook plays as a single track. |
| AIFF and AIFF-C (`.aif`, `.aiff`, `.aifc`) | Compressed AIFF-C needs a decoder for the codec inside the file. |
| WavPack (`.wv`) | Ferrous plays the standalone stream without applying a separate `.wvc` correction file. |
| WMA, Matroska audio (`.mka`) and Sun/NeXT audio (`.au`) | Read-only in Ferrous. Playback and visualization depend on the codec inside the file. |
| MKV, MP4, MOV, WebM and AVI | Ferrous plays the selected audio track only. Tags and embedded artwork are read-only. |

Open a local video, drop it on Ferrous or add it to the queue. With several
soundtracks, choose one under **Playback → Audio Track**, or right-click
the format in the status bar. With keyboard focus there, press **Shift+F10**.
The menu shows which audio track is selected and marks missing decoders.
The file’s default plays first. Your selection stays with that queue entry,
including on Repeat One. Opening the file again starts with its default.

To include videos in library scans and when adding folders to the queue,
enable **Include videos in folder scans** in
**Configure Ferrous → Library**. This is off by default. You can always
add individual videos and playlists that name them.

For MOGG recordings with more than two channels, Ferrous defaults to
**Independent Channels**. It numbers the lanes in decoded order and mixes
each channel equally into both stereo speakers until you pan it. Choose
**Per channel** to inspect, mute, solo, adjust or pan each stem. For recordings
with three to eight channels, the Vorbis decoder can reorder channels for
speaker playback. If you have a stem list in file order, use **Solo** to
check which instrument each lane contains.

For a surround recording, choose **Automatic** under **MOGG Channel Layout**
in the **Playback** menu or right-click the format in the status bar.
Ferrous uses the decoder’s speaker positions when available. This hides
and bypasses pan until you return to **Independent Channels**. Without
positions, the lanes stay numbered and you can still pan them in stereo.
The choice lasts through seeks and Repeat-One. A different recording starts
with independent channels.

The [Flatpak](INSTALL.md#flatpak) includes its own codecs. The Fedora RPM
recommends `gstreamer1-plugin-libav` for Monkey’s Audio, WMA, AC-3 and DTS.
WMA also needs `gstreamer1-plugins-ugly-free`. DNF installs both by default.
If you disabled weak dependencies, [install them separately](INSTALL.md#fedora-packages).

Some codecs, such as E-AC-3, need [full FFmpeg from RPM Fusion](https://rpmfusion.org/Howto/Multimedia).
