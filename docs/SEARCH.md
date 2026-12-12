# Search the library or queue

**To play a song without replacing your queue**, press `Ctrl+J`, type part of its name
and press `Enter`. Use `Ctrl+F` to look beyond the queue, including whole albums and artists.

Both searches are in the **Edit** menu. They use the same filters, but the keys do
different things once you select a result.

| On a result | Find in Library (`Ctrl+F`) | Find in Queue (`Ctrl+J`) |
| --- | --- | --- |
| `Enter` or double-click | **Replace the queue** and play the selection | Play this row in the existing queue |
| `Ctrl+Enter` | Add to the end of the queue | Mark or unmark this row for Play Next |
| `Shift+Enter` | Add to the queue and mark for Play Next | Mark or unmark this row for Play Next |
| `Alt+Enter` | Show in the library | Select and show in the queue |

Adding or marking tracks leaves search open. If a track is already in the queue,
adding it from the library creates another copy. Use [Find in Queue](#find-in-queue)
to mark the existing copy instead.

## Phrases and filters

Every word and filter must match. Unquoted words can come from different fields
or credits. For example, `ambient 1997` can match a recording’s genre and year.

Put a phrase in double quotes to keep the words together in one value.
For example, `artist:"london symphony"` must match a single artist credit.

| Try | Finds |
| --- | --- |
| `"blue skies"` | Those words together, in that order |
| `type:album year:1997` | Albums from 1997 |
| `type:track albumartist:"london symphony"` | Tracks credited to that album artist |
| `genre:ambient comment:remaster` | Ambient music with “remaster” in a comment |
| `composer:sibelius conductor:salonen` | Recordings with both credits |
| `lyrics:"silver moon"` | Tracks with that phrase in their lyrics |
| `date:1997-05` | Recording or original release dates containing that month |
| `track:1 disc:2` | Track 1 on disc 2 |
| `root:classical` | Music in a library folder named Classical |

### All filters

| Search in | Fields |
| --- | --- |
| Result type | `type:artist`, `type:album`, `type:track` |
| Names | `title:`, `artist:`, `album:`, `albumartist:` |
| Credits | `composer:`, `conductor:`, `performer:`, `label:` |
| Other tags | `genre:`, `year:`, `date:`, `comment:`, `lyrics:`, `track:`, `disc:` |
| Files and folders | `path:`, `root:` |

- `album_artist:` and `album-artist:` also mean `albumartist:`. Use `publisher:` for `label:` or `filename:` for `path:`.
- `year:`, `track:` and `disc:` match complete numbers. Other text can match part of a word.
- A type on its own lists that kind of result. Unknown or conflicting types return nothing.
- Unknown prefixes count as ordinary text. Boolean operators and number ranges have no special meaning.

## Working with results

Use the arrow keys or `Page Up` and `Page Down` to move through results.
`Home` and `End` jump to the first and last results, or to the ends of the text while typing.
Press `Ctrl+F` in either search to edit the query and `Esc` to close it.

Right-click a result to see its actions and [Properties](FEATURES.md#properties).
The help button shows filter syntax and shortcuts.

## Find in Library

Ferrous groups matches into Artists, Albums and Tracks. The group with the strongest
match comes first. Choose **Show all** to expand a group. If you reach the limit of
2,000 results per type, add a filter to narrow the search.

Exact names rank ahead of whole words, prefixes and partial words. Comments and
lyrics rank below names, and paths come last. Search ignores case and accents
(`oyvind` finds Øyvind), but prefers the spelling you typed when matches are otherwise equal.

An empty search shows recent queries you used this session. If a search finds nothing,
press `Enter` on a suggested spelling to try it.

## Find in Queue

With the queue focused, `J` opens this search too. Results stay in queue order,
with the best match selected. If two rows match equally well, the earlier one wins.
A song in the queue twice appears twice, each time with its own row number.

Playing a result keeps shuffle on if it was on. The song counts as played for this
round, and **Previous** returns to the song you came from. With shuffle off,
playback continues from the chosen row. To hear it after the current song,
use [Play Next](FEATURES.md#play-next).

All queue results are tracks. `type:track` matches every row, while `type:album`
and `type:artist` return nothing.

![Find in Queue with a track marked to play next](assets/screenshots/find-in-queue-light.png)

## Why did this match?

- **An album matched through one song.** Ferrous checks tags on the main album and its disc folders.
  Playing the album plays the whole main album. Matches in bonus folders appear as tracks.
- **A guest artist has no artist result.** Artist results follow the library’s folders.
  Guest credits can still find tracks and albums.
- **A folder name matched.** Paths start at the library folder you added. For queued files
  outside the library, Ferrous searches the containing folder’s name and the file name.

### Existing libraries

Search can only use tags Ferrous can read from the file. Edits and rescans refresh the index.
After an upgrade, missing fields fill in while you browse. Offline folders keep their cached
tracks until Ferrous can scan them again.
