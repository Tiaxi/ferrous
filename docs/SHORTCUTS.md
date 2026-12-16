# Keyboard and mouse

[Playback](#shortcuts) · [Library and queue](#library-and-queue) · [Search](SEARCH.md) ·
[Zoom and pan](#scrolling-and-zooming) · [Viewers](#viewers) · [Change a shortcut](#change-a-shortcut)

## Shortcuts

These are the defaults. Ferrous uses Plasma’s standard shortcuts for Open, Quit,
Undo, Redo, Find and Configure Ferrous. Menus show your current assignments.
Press `Alt` with an underlined letter to open a menu.

### Main window and viewers

| Action | Keys |
| --- | --- |
| Play or pause | `Space` |
| Stop | `Ctrl+Shift+Space` |
| Previous or next track | `Ctrl+Left` or `Ctrl+Right` |
| Seek back or forward 5 seconds | `Shift+Left` or `Shift+Right` |
| Lower or raise volume by 5% | `Alt+Down` or `Alt+Up` |
| Mute or unmute | `Ctrl+Shift+M` |
| Switch to the spectrogram or waveform | `Ctrl+1` or `Ctrl+2` |
| Switch to Spectral Pan or Spectral Phase on a track with at least two channels | `Ctrl+3` or `Ctrl+4` |
| Open or close the visualization viewer | `F11` |
| Open or close the album art viewer | `Shift+F11` |
| Reset the visualization’s zoom | `Ctrl+0` |
| Follow the playhead again | `F` |
| Quit | `Ctrl+Q` |

Text fields keep their editing keys. When a button has focus, `Space` presses it.

### Main window only

| Action | Keys |
| --- | --- |
| Open files | `Ctrl+O` |
| Save queue as playlist | `Ctrl+Shift+S` |
| Find in Library | `Ctrl+F` |
| Find in Queue | `Ctrl+J` |
| [Undo or redo a queue change](FEATURES.md#undo-and-redo) | `Ctrl+Z` or `Ctrl+Shift+Z` |
| Select the previous or next queue row | `Ctrl+Up` or `Ctrl+Down` |
| Move selected tracks up or down | `Ctrl+Shift+Up` or `Ctrl+Shift+Down` |
| Configure Ferrous | `Ctrl+Shift+,` |
| Configure Keyboard Shortcuts | `Ctrl+Alt+,` |

## Library and queue

**In the library, `Enter` replaces the queue.** In the queue, it plays the selected row in place.
For the keys inside either search, see [Search](SEARCH.md).

| With focus in | Action | Keys |
| --- | --- | --- |
| Library | Expand or collapse a row | `Right` or `Left` |
| Library | Add the selection to the end of the queue | `Ctrl+Enter` |
| Library | Add the selection and mark it to [play next](FEATURES.md#play-next) | `Shift+Enter` |
| Queue | Mark selected tracks to play next, or unmark them | `Q` |
| Queue | Find in Queue | `J` |
| Queue | Remove selected tracks from the queue | `Delete` |

In either list, move with `Up`, `Down`, `Page Up`, `Page Down`, `Home` or `End`.
Hold `Shift` to extend the selection. Press `Menu` or `Shift+F10` to open the context menu.

- **Clear a selection.** Press `Esc` or click below the last row. During a queue drag,
  the first `Esc` cancels the drag and keeps the selection.
- **Jump to an artist.** Type the start of the name in the library. This also takes
  the `F` key, so use **View › Follow Playhead** while the library has focus.

### Resize queue columns

Drag the dividers in the header to resize Artist, Album and Length. Title takes the space left over.
Double-click a divider to restore its default. Ferrous remembers the widths.

With the keyboard, press `Tab` to reach the dividers before the queue rows.
Use `Up` and `Down` to choose one. `Left` widens the column to its right,
`Right` narrows it and `Home` restores its default width.

## Scrolling and zooming

The wheel zooms the plot around the playhead. After you pan away, it zooms around
the pointer. A band on the seek bar shows which part of the track you’re looking at.

### Set a playback marker

Click the waveform or a **Centered** spectral plot to mark where Play starts.
You can do this while playing, paused or stopped. The click leaves the playhead
where it is. A dotted yellow line marks the position on the plot and seek bar.

Press `Space` to pause as usual. Press it again to play from the marker.
To listen to the same passage again, pause and play again. Without a marker,
playback resumes where you paused.

Play moves the playhead straight to the marker. In the middle 70% of the
plot, the view stays still until the playhead reaches 85% of the way across.
Then the plot glides back to following the playhead. Near either edge, the
glide starts immediately. Pausing freezes the view. If the marker is offscreen,
the plot jumps to it immediately.

Click elsewhere on the plot to move the marker. Hover near the dotted line
to highlight the area you can click to clear it. You can also choose
**Playback › Clear Playback Marker** or assign a shortcut
to this action in **Configure Keyboard Shortcuts**. Seeking, stopping and
starting another track or a new repeat also clear the marker. Zooming, panning
and switching views keep it. In **Rolling** mode it appears only on the seek bar.

### Scrub through a track

In the waveform or a **Centered** spectral plot, hold the left mouse button
and drag horizontally. A dotted yellow line marks where you pressed.
Move right to hear the track forwards or left to hear it backwards.
The farther you drag, the faster it plays, up to normal speed.
Hold the pointer still to keep that speed. Move it back to the press position
to slow to silence. The playhead shows what you hear.

Release to pause and set the [playback marker](#set-a-playback-marker)
where the scrub ended, replacing any previous marker. This works even if
the track was stopped when you began. The view stays where you left it,
ready for another scrub. Press `Space` to play from that point.

**Rolling** shows playback history. To scrub, switch to the waveform or
choose **Centered** in [Visualization settings](FEATURES.md#spectrogram-and-waveform).

### Explore a passage while the music plays

Use the waveform or **Centered** mode in a spectral plot. Panning and autoscroll
work when the view shows only part of the track. The **Rolling** plot
always follows playback.

| To | Do this |
| --- | --- |
| Pan without seeking | Hold the middle button and drag |
| Start autoscroll | Middle-click, then move left or right. Move farther to scroll faster. |
| Stop autoscroll | Middle-click again or press `Esc`. The viewer stays open. |
| Seek without moving the view | Enable **Crosshair on hover** in [Visualization settings](FEATURES.md#spectrogram-and-waveform), then right-click the plot |
| Return to playback | Press `F` or choose **View › Follow Playhead** |
| Reset zoom and follow playback | Press `Ctrl+0` or choose **View › Reset Zoom** |

**Not following** means the view can stay where you left it. If the playhead
crosses the view, the plot starts following again near the right edge.
While paused, the view stays put.

Seeking from the keyboard, seek bar or desktop brings the view back to the playhead.
So do stopping, starting another track and repeating the current one.
Switching between the waveform and any **Centered** spectral plot keeps the
passage you panned to. The **Rolling** plot keeps the time scale
and shows the history up to the playhead.

### What Reset Zoom shows

All plots return to the same time scale. To see the entire waveform, scroll out.
By default, short tracks stretch to fill the view. To change this, open
**Settings › Configure Ferrous… › Visualization** and clear
**Stretch tracks shorter than the view to fill it**. With stretching off,
a short track can leave empty space in a spectral plot. The waveform
always fills the available width.

## Viewers

Double-click the plot or cover to open its viewer. With the cover focused, `Enter`
also opens the viewer, or the cover menu if there’s no artwork. Press `Esc` to close.
To use the whole screen, go to **Settings › Configure Ferrous… › General**
and set **Fullscreen viewers** to **Fill the screen**. You can also enable
**Show the title strip when the pointer moves** there.

Move the pointer or press a key to show hidden controls. Use `Tab` to reach them,
including the visualization mode switch. Press `Space` to activate a focused control.

| Album art viewer | Control |
| --- | --- |
| Zoom around the pointer | Scroll the wheel |
| Zoom in or fit the image again | Double-click the image |
| Show or hide image details | `I` |
| Compare current and suggested art | `Left` or `Right` |
| Open the context menu | `Menu` or `Shift+F10` |
| Close the viewer | Click beside the image or press `Shift+F11` |

During an [iTunes preview](FEATURES.md#album-art), details stay visible and `Esc`
returns to the results. **Apply iTunes Artwork** always applies the suggestion,
even when you’re looking at your current cover.

## Panes

Drag the divider between the library and queue or between the queue and plot.
**View › Lock Panes** prevents accidental drags. Ferrous remembers the proportions
and the lock setting when you reopen the window.

## Controls and dialogs

Use `Tab` and `Shift+Tab` to move between controls.

- **Seek bar.** With the bar focused, `Left` and `Right` seek 5 seconds.
- **Configure Ferrous.** Use `Up` and `Down` in the page list, or `Ctrl+Tab` and
  `Ctrl+Shift+Tab` anywhere in the dialog. `Ctrl+Page Down` and `Ctrl+Page Up` work too.
  **Apply** or **OK** saves changes. `Esc` cancels pending changes. Library folder
  and Last.fm account changes take effect immediately.
- **Edit Tags.** `Tab` visits the fields, their Revert buttons, then the files and
  column controls. Use `Space` or `Enter` to revert. See [editing mixed values](FEATURES.md#tag-editor)
  before clearing a field.
- **Recent Issues.** Scroll with the arrow or page keys. `Tab` reaches each issue’s
  action, **Open Diagnostics…** and **Clear All**.

## Change a shortcut

1. Open **Settings › Configure Keyboard Shortcuts…** and select an action.
2. Choose **Custom** and press the keys for the main or alternate shortcut.
   If another action uses that combination, you can reassign it.
3. Choose **Apply** or **OK**. The change also applies in viewers.

**Default** resets the selected action. **Defaults** resets all actions.
Keys reserved for lists, text fields and dialogs, such as `Enter`, `Q`, `J`, `Delete`
and unmodified arrows, can’t be reassigned.
