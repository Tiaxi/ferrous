# UI design rules

**Amber shows what’s playing.** In both examples, the playing track appears
in the library and the queue. Only the library row has a selection tint.
The small blue numbers in the queue show what plays next.

| [Breeze Dark](assets/screenshots/main-dark.png) | [Breeze Light](assets/screenshots/main-light.png) |
| --- | --- |
| ![Dark window with an amber playing track and two numbered Play Next marks](assets/screenshots/main-dark.png) | ![Light window showing the same playback and selection states above a dark spectrogram](assets/screenshots/main-light.png) |

[Colours and sizing](#tokens) · [States](#states) · [Wording](#typography-and-wording) ·
[Dialogs](#dialogs) · [Plots and viewers](#visualization-and-viewers) ·
[Motion](#motion) · [Review](#reviewing-a-change)

## Platform fit

Use Qt Quick Controls, Kirigami units and Breeze icons. Follow the keyboard
and window conventions a Plasma user knows from Dolphin and Kate. Stay on
Qt’s public API to avoid tying the package to one exact Qt version.

- **Keep the main window quiet.** Routine activity belongs in the status
  bar. Problems go to Recent Issues. Open a dialog when the listener
  needs to make a decision.
- **Use Plasma’s menu placement.** Show the menu bar in the window unless
  [Global Menu](../ui/qml/components/GlobalMenuBar.qml) takes over.
- **Let content meet at the edges.** Separate the library, queue and plot
  with thin seams. Keep the plot edge to edge. Cards, rounded panels and
  decorative borders take room from the music and compete with the data.
- **Give temporary information temporary space.** A tooltip or drag preview
  overlays the layout. Reserving a lane for the seek time once made a
  48 px transport row take 80 px even at rest.

## Tokens

Use [UiPalette.qml](../ui/qml/components/UiPalette.qml) for colours and sizes.
It derives values from the window and Kirigami theme and adjusts contrast
for the surface underneath. Keep exact colour mixes there. Avoid the legacy
`ui*` colours in new components.

### Surfaces and lines

| Surface | Use |
| --- | --- |
| Status bar, dialogs and their footers | `chrome` |
| Library, queue, Now Playing and search results | `view` |
| Transport | Breeze’s Header colours, so the controls and menu bar form one band |
| Between panes | `seam` |
| Below a header within a pane | `hairline` |
| Where chrome meets content | `chromeLine` |
| Behind the search palette | `dim`, strong enough to separate the palette even in Breeze Dark |
| Over a visualization | The [plot’s colours](#plot-colours) |

### Text

Keep at least **4.5:1 contrast for text** and **3:1 for meaningful graphics**
against the surface where they appear. Check the rendered result. Small
antialiased figures lose contrast, especially on a tinted row.

| Content | Token |
| --- | --- |
| Titles and primary information | `text` |
| Explanations, help and artist or album details | `textSecondary` |
| Artist and Album columns in the queue | `textColumn` |
| Counts, years and track numbers | `textTertiary` or `textTertiaryOn(selected, hovered)` on rows |
| Secondary text and columns on a selection | `textSecondarySelected` and `textColumnSelected` |
| Field hints, links and errors | `placeholderText`, `link` and `negative` |

The palette targets 5.4:1 for small figures on hover and selection, and
6:1 for secondary and column text on selections. A track’s length should
stay at least as legible as its number. Use `readableOn` when a custom
fill changes the background.

### Type and size

Start with the window’s `baseFont` and `basePointSize`. Use `smallPointSize`
for counts and headers, `compactPointSize` for short lane labels and
`headingPointSize(level)` for headings. Use `tabularFigures` where times
or counts need to line up.

## The one font rule

**If a measurement makes room for text, it follows the font.** Check
both 10 pt and 24 pt. A fixed width can cut off a sentence while there’s
empty space beside it.

| What you’re sizing | How to size it |
| --- | --- |
| Rows and spacing | Use `rowHeight` and `gridUnit`. Grow thumbnails with the row so a cover still looks like a cover. |
| Icons next to text | Use `labelIconSize` for button icons, page icons and severity marks. Use `toolIconSize` and `toolButtonSize` for small tools. |
| Insets, widths or icons tuned at 10 pt | Pass them through `scaledSize()`. A gutter framing a picture can stay fixed. |
| Lines of text | Use the font’s average character width. Allow about 46 characters for compact dialogs, up to 63 for form help and about 40 for art details. |
| Fullscreen text | Use `fullscreenTextScale` for the strip, zoom readout, details and preview actions. The file name should never outrank the track title. |

## States

A row can be playing, selected, focused and under the pointer at the same
time. Make each state legible on its own and in combination.

### Row and button states

Use [RowBackground](../ui/qml/components/RowBackground.qml) for list rows.
From weakest to strongest, the fills are hover, inactive selection, active
selection and hovered active selection. Change their brightness as well as
their hue so it’s clear which list will receive Enter or Delete.

| State | Treatment |
| --- | --- |
| Rest | Flat tool buttons show only their glyph. |
| Hover | Use `rowHover` in the library and queue, `hover` in dialog lists and `hoverOn(bg)` on other surfaces. Fade it in and out. |
| Selection | Use `selection` in the focused list and `selectionInactive` elsewhere. A selected queue row still responds to hover. |
| Press | Show `pressed` or `pressedOn(bg)` immediately. The queue uses `selectionPressed` to strengthen a selected row without reducing text contrast. |
| Keyboard focus | Show `focusRing` only while navigating by keyboard. A ring can mark an unselected row. |
| Checked | Tint a checked tool button. On a plot, distinguish a [toggle from a choice](#plot-controls). Reserve the focus ring for the keyboard. |
| Unavailable | Disable the command. Use [ConditionalMenuItem](../ui/qml/components/ConditionalMenuItem.qml) when only the menu entry needs to be disabled. |

**Keep the focus ring whole.** A row’s ring grows with the font. Leave the
selection flush with adjacent selected rows. When the scrollbar appears,
end the ring, hover and selection together at `scrollbarLane` so the thumb
cannot cover the ring or leave a strip of tint beyond it.

Give custom buttons and links a clear keyboard outline. On album art, draw
it inside the tile with a contrasting inner edge. On a plot, leave a gap
between a checked button and its ring so both states remain visible.

### Data and playback

| Meaning | Treatment |
| --- | --- |
| Playing or paused | Amber play or pause glyph and a DemiBold title in `now`. On a selection use `nowSelected`. |
| Collapsed branch containing the track | Amber name alone. An extra play glyph looks clickable. Use the palette’s paused opacity for the row’s selection state. |
| Current track after Stop | Neutral stop mark. The status bar’s playback glyph also stays neutral. |
| Play Next | A right-aligned number in the accent colour. [PlayNextMark](../ui/qml/components/PlayNextMark.qml) uses `playNextOn` to keep it readable beside the row number. |
| Unreadable file | A cross inside a ring in `negative` or `negativeSelected`. It takes precedence over a stop mark. |

Use Breeze icons or Ferrous SVGs for these states. Text symbols change
shape with the font.

### Transport and sidebar

- [Transport](../ui/qml/panes/TransportBar.qml) uses `wave` for the seek
  waveform and `nowMarkOn` for its amber playhead. Keep the zoom range
  behind the waveform. The seek time can borrow the idle menu bar’s row,
  leaving the point under the pointer visible. Button and volume tooltips
  open below the transport.
- [Now Playing](../ui/qml/components/NowPlayingPanel.qml) gives the library
  the spare room when nothing is playing. Once a track appears, keep the same
  panel height across tracks at a given layout size. At large fonts, centre
  the title beside the cover when the text needs a separate header.
- Keep a [missing cover](../ui/qml/components/AlbumArtTile.qml) in the same
  slot as real art. In lists, the quieter [thumbnail](../ui/qml/components/NoCoverTile.qml)
  keeps a run of missing covers from dominating the titles. A library folder’s
  name and count identify its header without an icon that would indent it
  past its artists.
- The [Last.fm indicator](../ui/qml/components/ScrobbleIndicator.qml) uses
  a short bar beside the glyph for listening progress. A ring around it
  looks like a busy spinner. Reserve words for a backlog or failure.

## Typography and wording

Give each string a translation context. Use `I18n.i18nc` in QML, `i18nc`
in C++ and `i18ncp` for counts. See [Translations](DEVELOPMENT.md#translations).

- Use Title Case for actions, menus and window titles. Use sentence case
  for messages. Write a single ellipsis (…) when an action needs more input.
- Name the action and its target. **Play Album** and **Add Album to Queue**
  should read the same in the library and search. Use **Queue** as a noun.
- **Open Folder** opens the selected folder. **Open Containing Folder**
  takes the listener to a track’s folder. Use **Remove** for taking an
  item out of a list and **Delete** for deleting data.
- Use [AppMenuItem](../ui/qml/components/AppMenuItem.qml) for consistent
  icons and shortcuts. Start a new group with a separator above its
  heading so Shuffle cannot look like another Repeat option.

### Search results

A [search result](assets/screenshots/find-in-queue-light.png) should explain
why it matched, even when the title contains none of the query.

- Use DemiBold for the matching part of the title. If only the
  [context line](../ui/qml/components/SearchPaletteContextRun.qml) matches,
  use DemiBold and primary text colour there. Keep surrounding words secondary.
- Keep each key beside its action in the footer. Leave more space between
  pairs and wrap whole pairs when the font grows.
- Show a tooltip only for clipped text or extra information. Place it
  outside the palette when possible and keep the query and footer clear.
- Keep old results readable while the next query runs, but prevent actions
  on stale rows. [Dim them only after 250 ms](../ui/qml/components/SearchPaletteResultsView.qml).
  Dimming on every keystroke makes the list flash.

## Dialogs

Use [DialogWindow](../ui/qml/components/DialogWindow.qml) so KWin can
position and resize dialogs beyond the player. Search and
[Recent Issues](../ui/qml/dialogs/RecentErrorsDialog.qml) open as popups.

### Make the safe action easy

**Open a destructive confirmation with Cancel focused and set as the
default.** In [ConfirmDialog](../ui/qml/dialogs/ConfirmDialog.qml), set
`destructive` for actions such as removing a library folder, deleting the
log or replacing album art. An accidental Enter or Space must leave the
user’s data intact.

| Input | Expected result |
| --- | --- |
| Enter in a text field | Accept the text. Leave the dialog open unless the field itself submits it. |
| Enter on a button | Activate that button. |
| Enter elsewhere | Activate the footer’s `primary` button if the focused control didn’t handle the key. |
| Escape or window close | Cancel. Give a popup inside the dialog the first chance to handle Escape. |

Use [DialogButtons](../ui/qml/components/DialogButtons.qml) for KDE order.
Align the footer with the content and keep Defaults on the left. Give
each action a Breeze icon. A lone text button among icons can look like
a label. Keep the icon’s native colours. Use `document-swap` for Replace
Album Art because a red cross suggests deletion.

### Messages and paths

Lead with one DemiBold sentence saying what happened or what decision
is needed. Explain the consequence underneath. Give the system’s own
error a separate line so readers can find the cause without parsing a log.

- Use [MessageLabel](../ui/qml/components/MessageLabel.qml) for messages
  containing paths or errors. Break between folder names where possible
  and keep codes such as `(os error 13)` together. Preserve the original
  string for copying and assistive technology.
- For a path the listener can read but cannot edit, use
  [PathLabel](../ui/qml/components/PathLabel.qml). Elide the middle and
  show the full path in a tooltip.
- Separate a failed search from an empty result. In
  [artwork search](../ui/qml/dialogs/ItunesArtworkDialog.qml), an empty
  result needs a short explanation. A failure replaces the spinner with
  the error glyph and includes the reason.
- In Recent Issues, mark severity by shape and colour and use DemiBold
  for unseen issues. A link’s press needs an immediate, stronger fill
  than its hover so the listener knows the click registered.

### Size to the content

Start with [CompactDialogWindow](../ui/qml/components/CompactDialogWindow.qml)
for a short question. Allow room for the widest control and the complete
button row. Recalculate height as text wraps. When space runs out, keep the
buttons reachable and scroll the content above them.

| Surface | What to keep readable |
| --- | --- |
| [Configure](../ui/qml/dialogs/PreferencesDialog.qml) | Fit the tallest page where possible. Separate two groups with space. For three or more, add headings smaller than the page title. Align [help](../ui/qml/components/FormHelpText.qml) with the control’s text. |
| [Library folders](../ui/qml/preferences/LibraryPage.qml) | Keep the list recognizable with a single folder. Align paths in one column and stack them under names when space runs out. |
| [Rename Files](../ui/qml/dialogs/RenamePreviewDialog.qml) | Size to the names within the available width. Give old names, arrows and new names separate columns so a reader can compare down the list. |
| [Edit Tags](../ui/qml/dialogs/TagEditorDialog.qml) | Keep row identifiers visible while scrolling. Share spare width between the title, file name and folder. Show edited values in DemiBold and let long changes wrap. |
| [Tag Change Details](../ui/qml/dialogs/TagEditorStatusDetailsDialog.qml) | Keep the status cell short, such as “Not saved”. Group details by outcome, failures first, with the cause under each file. |
| [Diagnostics](../ui/qml/dialogs/DiagnosticsDialog.qml) | Keep related actions together. Use one row where it fits and two when needed. Label deletion **Delete Log**. |
| [About](../ui/qml/dialogs/AboutDialog.qml) | Keep the KDE tab layout, with the active tab meeting the frame of its page. |

## Visualization and viewers

The plot fills its pane. Put controls over it and leave the scale on the
data. For decoding, frame timing and how the plots share the playhead, see
[visualization architecture](VISUALIZATION_ARCHITECTURE.md).

### Plot colours

Choose colours for the surface under the controls. A light window can
contain both a light waveform and a dark spectrogram.

| Surface | Palette | Reason |
| --- | --- | --- |
| [Main pane](../ui/qml/viewers/PlotLayer.qml) | `plotColors(mode)` | The spectrogram stays dark. The waveform follows the window theme and uses `paneWave` for its larger area. |
| [Visualization viewer](../ui/qml/viewers/SpectrogramViewerShell.qml) | `viewerPlotColors(mode)` | Both modes stay dark so switching plots in Breeze Light won’t flash a screen of white. |
| [Album art viewer](../ui/qml/viewers/AlbumArtSurface.qml) | `mediaPlot` | A bright surround can outshine the cover. Keep the background black in both themes. |

Before the first track, draw quiet lines across each spectrogram lane on
the indigo `plotRestFloor`. The queue already explains how to start.
[Switch to black](../ui/qml/viewers/SpectrogramSurface.qml) on the first
frame with data so there’s no empty black frame. An idle waveform needs
only a centre line per lane and a stronger seam between lanes.

Keep the plot playhead neutral. Amber already represents audio intensity
in the spectrogram. The seek bar is the only place for an amber playhead.

### Plot controls

- **Lane labels.** Give every [lane head](../ui/qml/components/PlotLaneHead.qml)
  the width of the longest label so Mute, Solo and Volume line up. Reveal them
  on the same backing without moving the label. A checked control stays
  visible so the listener can see why a lane is silent and undo it.
  Use the full channel name in accessible labels, such as “Mute Left”.
  Align the mixer sliders across lanes and reserve space for the widest
  level readout so the handle stays under the pointer as the level changes.
- **Toggles and choices.** Mute and Solo use `checkedFill`. The selected
  [plot mode](../ui/qml/components/PlotModeSwitch.qml) gets a neutral fill.
  Outline the other mode on hover so only one looks selected. Tab reaches
  the group once. Left and Right move the choice and focus together.
- **Scale and crosshair.** Place frequency ticks to the right of the values.
  A tick on the left looks like a minus sign. Leave space before the meter
  so the scales stay separate. Outline labels over bright audio. Keep
  [crosshair readouts](../ui/src/CrosshairReadout.h) clear of the controls.
- **Level meter.** Keep it beside each lane so a surround recording leaves
  room for the audio. The [meter](../ui/src/LevelMeterItem.cpp) distinguishes
  the level, held peak and scale with rungs, a horizontal line and side
  ticks. Keep the ticks at rest so the meter still reads as an instrument.

### Viewer controls

Use one [control group](../ui/qml/components/ViewerControls.qml) per viewer.
In a window, put it on a single corner plate. In fullscreen, use the title
strip when enabled and the corner otherwise. The strip overlays the content
without resizing it. The [first lane label](../ui/qml/logic/PlotLanes.js)
and the strip title take turns in the same space. Check that a
[viewer button](../ui/qml/components/ViewerToolButton.qml) visibly responds
to hover and press even when checked.

In the main pane, let the zoom and mode controls grow to the left. Keep
Reset and the switch under the pointer as other information appears.

### Album art and previews

Centre the fitted image in the space left of the details, with a gutter
between it and the divider. Put Copy Path beside **Folder** so the path has
the whole line below. If the viewer opens with details shown, put them
in place on the first frame so Copy Path is immediately reachable.

In an [artwork preview](../ui/qml/viewers/AlbumArtSurface.qml), distinguish
**the image on screen** from **the image Apply will save**. The choice under
**Artwork Preview** shows either **Current Album Art** or **iTunes Artwork**.
Keep **Apply iTunes Artwork** explicit even while the current cover is on
screen. Stack the actions when both captions won’t fit side by side.

## Motion

Use Kirigami durations so Plasma’s animation speed applies. When the
duration is zero, show the final state immediately. Draw the playhead,
scrolling and seeks directly from the [playback clock](VISUALIZATION_ARCHITECTURE.md#frame-scheduling).

| Change | Transition |
| --- | --- |
| Press, selection, focus, meter or scale toggle | Immediate |
| Hover, search palette and its backdrop, Play and Pause glyphs | `shortDuration`. Fade the two glyphs using one progress value so the button never goes blank. |
| Playing track changes | [Fade the old row’s amber](../ui/qml/components/NowFadeOut.qml) over `shortDuration`. Cross-fade to the new row in the queue. Mark the new row immediately in the tree. |
| Wheel scrolling in the library, queue and search results | Ease out over `shortDuration`. Further ticks extend the destination. A reversal starts at the displayed position. Touchpad gestures, scrollbar drags and keyboard navigation move the list immediately. |
| Tree expands or collapses | Move the rows below the children over `longDuration`. |
| Queue reorder | Slide displaced rows over `shortDuration` during a drag. Apply keyboard moves immediately. |
| Spectrogram and waveform switch | Fade the waveform over the live spectrogram in `shortDuration`. Keep the labels, switch and meter in place. |
| Viewer controls | [Hide together](../ui/qml/components/FullscreenControlsAutoHide.qml) after five idle seconds. Keep them visible during a drag or while they have keyboard focus. |

### Changing tracks

Keep the library still as one track replaces another. For the same album,
fade just the words and numbers that change in place over `shortDuration`.
For another album, change the cover and text together over `longDuration`.
Let the old text leave early enough that the two titles never read as one.

On first play, reveal the cover at its final size as the panel grows.
Give each line room before showing it. The wide layout uses `veryLongDuration`
for the longer move and the narrow layout uses `longDuration`. When returning
to **Nothing playing**, reverse the movement and keep the track visible
as the space closes around it.

### Interrupting a transition

Start from what the listener can see. A second track change halfway through
a fade should continue from the current opacities. Keep the outgoing image
visible until its replacement can draw.

Apply the same rule to viewers. Fade a windowed viewer as one picture,
retaining the cover or last plot frame through close. When toggling details
in an open viewer, fade the column in place and let the art glide to its
new centre. Moving the text too makes it harder to read.

<a id="tried-and-rejected"></a>

## Reviewing a change

1. **Compare both themes.** Start with Breeze Dark and check Breeze Light
   with equal care. Use the [capture harness](../tools/ui-capture/README.md#running)
   at 10 pt and 24 pt. Check narrow windows for clipped labels, overlapping
   controls and actions that fall off screen.
2. **Use the keyboard and pointer.** Tab through controls, open a menu,
   move focus between lists and check what Enter and Escape do. Try a
   selected row under the pointer with the scrollbar visible.
3. **Check the transition.** Interrupt it halfway and try it with animations
   off. [Motion tests](../ui/tests/tst_ui_motion.cpp) step the
   [test clock](../ui/tests/TestMotion.h) so a slow machine cannot skip
   the moment a label disappears or two layers overlap.

Use [UI tests](TESTING.md#writing-tests) to catch defects such as lost
focus, unreadable text or an unreachable button. Judge spacing, colour
and icon choices in the captures. If you change a rule, explain how the
new design addresses the problem that led to it.
