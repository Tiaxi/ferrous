# Library search

Open global search with Ctrl+F or **Edit › Find in Library…**. Search matches titles, artists (including repeated values), albums, album artists, genres, years/dates, composers, conductors, performers, labels/publishers, comments, lyrics, and filenames/folder paths across the indexed library. Paths match from the library root down, so the folders above a root, such as `home` or the user name, match nothing. Matching ignores case and accents, and letters such as ø, æ, ß and ł match their base letters (`oyvind` finds Øyvind); all query words must match, and words may match different fields. Substring matches remain available even when other results match a word prefix.

Exact entity names rank first, followed by whole-word and prefix matches, substrings, and supporting metadata. Name ranking treats punctuation as word separators, so `you lose` recognizes You Lose! as an exact name. All name words together outrank a shorter name plus incidental album metadata. Matching year and library-root terms provide context: `1997 kindle` ranks Kindle with year 1997 ahead of Intro/Kindle with 1997 in its album name, while `somnambulat surround` keeps the album's name relevance when Surround is its library root. Matching the spelling typed ranks ahead of accent-folded alternatives of otherwise equal relevance; accent-insensitive matches remain available. Comments and lyrics rank below name matches; path-only matches rank last.

Search opens as a palette under the transport, over a dimmed window. Results come in sections, Artists, Albums and Tracks, in the order of each section's best match. Albums go before tracks, and tracks before artists, when their best matches are equal, so a weak album match cannot jump ahead of a stronger track. Within a section, results follow their relevance. Artists and albums follow the library's folder grouping, including separate copies in different library roots.

Each result appears once in a single-line row: the album cover (or the artist glyph), the name with the matching text in semibold, and its context in one column: artist and year for albums, artist and album for tracks, album count for artists. Tracks show their length. Artist album counts include all album groups in that library root, regardless of the search result limit. Genre and other tag details appear when they explain a match; library roots appear when they match the query or distinguish copies. Full result context is available in hover details. Matches in fields that are not normally displayed include a short explanation, such as `Album artist: orchestra` or `Comment: remaster`. The track that is playing shows the play glyph over its cover and an amber title.

The first result is selected automatically, and the bar at the bottom names what the keys do for the selected row. The help button opens search syntax and keyboard help.

A section that shows fewer results than were found ends in a link, such as "Show all 26 tracks"; Enter or a click shows them, and the selection moves to the first one revealed. A section with another after it shows its first 5 results, so that every section starts on the first screen; the last section, or the only one, shows up to 5 artists, 10 albums or 20 tracks by default. Results are bounded at 2,000 per type to keep interaction responsive; past that, a note says how many show, and refining the query narrows them.

When a search finds nothing and a misspelled word has a close match in the library's titles, artists and albums, the palette offers "Search ‘meridian’ instead" as a selected row; Enter or a click searches it. A correction is offered only when it finds something. Before typing, the palette lists the searches whose results were used in this session.

| Action | Control |
| --- | --- |
| Move through results | Up/Down; Page Up/Page Down; Home/End in the results |
| Edit the query at its beginning/end | Home/End while typing |
| Move keyboard focus | Tab/Shift+Tab |
| Play the selection and replace the queue | Enter or double-click |
| Add the selection to the queue | Ctrl+Enter or Add to Queue in the context menu |
| Add the selection to the queue marked to [play next](FEATURES.md#play-next) | Shift+Enter or Play Next in the context menu |
| Show the selection in the library | Alt+Enter or Show in Library in the context menu |
| Show the selection's [properties](FEATURES.md#properties) | Properties in the context menu |
| Return to the query | Ctrl+F |
| Close search | Esc |

Search runs in a background worker. Enter, Ctrl+Enter, Shift+Enter or Alt+Enter pressed in the search field while a query runs acts on the selection once that query's results arrive, never on an older query's results. Editing the query, Up, Down, Page Up, Page Down, Esc or closing the palette cancels it. Clicks on an older query's results do nothing.

## Find in Queue

Find in Queue (Ctrl+J, J in the queue, or **Edit › Find in Queue…**) searches the queue alone, with the same matching and query syntax as global search, so `artist:` and quoted phrases work the same way in both. It matches each queue row's title, artist, album, tags such as the album artist, and file name. A track in the library matches as global search matches it, its path from the library root down; a file outside the library matches its folder's name and its file name. Every row is a track, so `type:track` finds them all and the other types find none. The search runs in the background, as global search's does, and finds every match.

The results are the matching rows in the queue's order, each with its place in the queue, rather than ranked: a file in the queue twice gives two results. When a query's results arrive, the best match is selected and scrolled into view, ranked as global search ranks tracks, so a row whose title is the query beats rows found through their album or another field; of equal matches, the earliest row is selected. Enter and the other keys act on it, and the bar at the bottom names what they do. When the queue's edits search the same query again, the selection stays on its row. A row marked to [play next](FEATURES.md#play-next) shows its place among the marked rows, and Shift+Enter unmarks it.

| Action | Control |
| --- | --- |
| Move through results | Up/Down; Page Up/Page Down; Home/End in the results |
| Play the selection, without replacing the queue | Enter or double-click |
| Mark the selection to play next, or unmark it | Shift+Enter or Ctrl+Enter, or Play Next in the context menu |
| Select and show the selection in the queue | Alt+Enter or Show in Queue in the context menu |
| Show the selection's track's [properties](FEATURES.md#properties) | Properties in the context menu |
| Return to the query | Ctrl+F |
| Close | Esc |

A result acts on its own row, wherever the queue's edits have moved it since the search; once its row has been removed, the result is gone, and a key acts on no other row in its place. [Find in Queue](FEATURES.md#find-in-queue) in the feature guide says what Enter does with shuffle on.

## Phrases and filters

Put double quotes around words that must occur together within a single field value. For example, a quoted phrase must fit within one artist credit. Unquoted words can match different credits or fields. All terms and filters are combined with AND.

| Example | Finds |
| --- | --- |
| `type:album signify year:1996` | Only matching albums; `type:track` and `type:artist` select the other result types |
| `"blue skies"` | That phrase, rather than the words in a different order |
| `albumartist:"london symphony" year:1997` | Tracks credited to that album artist with the year tag 1997 |
| `genre:ambient comment:remaster` | Ambient music with remaster in a comment |
| `composer:sibelius conductor:salonen` | Matching composer and conductor credits |
| `lyrics:"silver moon"` | That phrase in lyrics |
| `date:1997-05` | A recording/original-release date containing that month |
| `track:1 disc:2` | Track 1 on disc 2 |
| `root:classical` | Music in the library root named Classical |

Available fields: `type`, `title`, `artist`, `album`, `albumartist`, `genre`, `year`, `date`, `composer`, `conductor`, `performer`, `label`, `comment`, `lyrics`, `path`, `root`, `track`, and `disc`. `album_artist`/`album-artist`, `publisher`, and `filename` are aliases for `albumartist`, `label`, and `path`. Type accepts `album`, `track`, or `artist`; conflicting or unknown types return no results. A type-only query lists that result type. Bare words such as `album` retain their literal meaning. Year, track, and disc filters match complete numbers. Unknown prefixes are treated as ordinary text, so filenames containing colons remain searchable. Unclosed quotes are accepted while typing. Boolean operators and numeric ranges are not supported; typo correction is only the suggestion offered when nothing matches.

Album results can also match genre, dates, credits, and other metadata from main-album tracks and recognized disc folders. Bonus-folder matches appear as tracks. Lyrics alone return matching tracks, without adding unrelated parent albums; lyrics may still narrow a query that also matches the album name. Playing an album still plays the main album, not only its matching tracks. Artist results represent library folders; searching a guest artist or performer may therefore return tracks/albums without an artist-folder result.

## Existing libraries

On upgrade, missing search-tag data is backfilled by the library worker after the cached library appears. Offline roots retain their cached tracks and are filled on a later scan or startup when available. Metadata edits and rescans refresh these fields. The scanner collects supported text values from all tag blocks; fields unsupported by a file format or its tag reader cannot be indexed. Raw AC3/DTS APE tags additionally expose the album-artist, comment, and disc fields supported by the raw-audio reader.
