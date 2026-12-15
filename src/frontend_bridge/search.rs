// SPDX-License-Identifier: GPL-3.0-or-later

use crate::path_key::{path_key, path_label};
use std::borrow::Cow;
use std::cell::Cell;
use std::cmp::Ordering;
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, OnceLock};
use std::time::Instant;

use crossbeam_channel::{Receiver, Sender};
use unicode_normalization::UnicodeNormalization;

use crate::collation::CollationKey;
use crate::library::{
    KeyedText, LibraryRoot, LibrarySearchTrack, LibrarySnapshot, LibraryTrack, SearchTags,
};

use super::library_tree::{
    album_row_key, artist_row_key, filename_track_number, section_row_key, track_row_key,
    tree_track_rank,
};
use super::queue_search::{
    newer_job, search_queue, QueueSearchCache, QueueSearchFrame, QueueSearchJob,
};
use super::search_query::{SearchFields, SearchQuery};
use super::search_suggest::{corrected_query, SearchVocabulary};

use super::{
    BridgeSearchResultRow, BridgeSearchResultRowType, BridgeSearchResultsFrame, BridgeState,
};

#[cfg(feature = "profiling-logs")]
macro_rules! profile_eprintln {
    ($($arg:tt)*) => {
        eprintln!($($arg)*);
    };
}

#[cfg(not(feature = "profiling-logs"))]
macro_rules! profile_eprintln {
    ($($arg:tt)*) => {};
}

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

#[derive(Debug, Clone)]
pub(super) struct TreePathContext {
    pub(super) artist_name: String,
    pub(super) artist_key: String,
    pub(super) root_label: String,
    pub(super) album_folder: Option<String>,
    pub(super) album_key: Option<String>,
    pub(super) section_key: Option<String>,
    /// The folder between the album folder and the track.
    pub(super) section_name: Option<String>,
    pub(super) track_key: String,
    pub(super) is_main_level_album_track: bool,
    pub(super) is_disc_section_album_track: bool,
}

#[derive(Default)]
struct HitAlbumAcc {
    match_detail: String,
    artist_name: String,
    album_title: String,
    artist_key: String,
    root_label: String,
    year_counts: HashMap<i32, usize>,
    genre_counts: HashMap<String, usize>,
}

/// The most results of a type a search shows, as the UI's
/// `GlobalSearchResultsModel::kMaxShownPerType`.
const MAX_SEARCH_ROWS_PER_TYPE: usize = 2_000;

struct SearchResultLimits {
    artist: usize,
    album: usize,
    track: usize,
}

type SearchGroupMap = HashMap<String, (f32, String, String)>;

struct SearchRowBuckets {
    track_count: u32,
    /// The best track rows, best first.
    track_rows: Vec<BridgeSearchResultRow>,
    artist_groups: SearchGroupMap,
    album_groups: SearchGroupMap,
    album_hit_stats: HashMap<String, HitAlbumAcc>,
}

struct SearchRowAccumulator {
    track_count: u32,
    roots: Vec<LibraryRoot>,
    roots_by_path: HashMap<PathBuf, PreparedSearchRoot>,
    artist_groups: SearchGroupMap,
    album_groups: SearchGroupMap,
    album_hit_stats: HashMap<String, HitAlbumAcc>,
    track_rows: Vec<BridgeSearchResultRow>,
}

impl SearchRowAccumulator {
    fn new(roots: Vec<LibraryRoot>) -> Self {
        Self {
            track_count: 0,
            roots_by_path: roots_by_path_for_search(&roots),
            roots,
            artist_groups: HashMap::new(),
            album_groups: HashMap::new(),
            album_hit_stats: HashMap::new(),
            track_rows: Vec::new(),
        }
    }

    fn push_hit(
        &mut self,
        hit: &LibrarySearchTrack,
        query: &SearchQuery,
        fields: &SearchFields,
    ) -> Option<RankedSearchRow> {
        let context = derive_hit_context(hit, &self.roots, &self.roots_by_path)?;

        let hit_artist = if hit.artist.trim().is_empty() {
            context.artist_name.clone()
        } else {
            hit.artist.trim().to_string()
        };
        let hit_album = if hit.album.trim().is_empty() {
            context
                .album_folder
                .clone()
                .unwrap_or_else(|| String::from("Unknown Album"))
        } else {
            hit.album.trim().to_string()
        };
        let artist_fields = KeyedText::from_pairs(vec![
            ("artist", normalize_for_search(&context.artist_name)),
            ("root", normalize_for_search(&context.root_label)),
        ]);
        if query.allows_type("artist") && query.matches(&artist_fields) {
            let score = entity_score(query, "artist", &context.artist_name, &artist_fields);
            let artist_entry = self
                .artist_groups
                .entry(context.artist_key.clone())
                .or_insert((
                    score,
                    context.artist_name.clone(),
                    context.root_label.clone(),
                ));
            if score < artist_entry.0 {
                artist_entry.0 = score;
                artist_entry.1.clone_from(&context.artist_name);
                artist_entry.2.clone_from(&context.root_label);
            }
        }
        self.push_album(hit, &context, &hit_artist, &hit_album, query, fields);
        if !query.allows_type("track") {
            return None;
        }
        self.track_count = self.track_count.saturating_add(1);
        let row = build_track_search_result_row(hit, &context, &hit_artist, &hit_album);
        let album_place = if title_matches(query, fields) {
            None
        } else {
            AlbumTrackPlace::of(hit, &context)
        };
        Some(RankedSearchRow { row, album_place })
    }

    fn push_album(
        &mut self,
        hit: &LibrarySearchTrack,
        context: &TreePathContext,
        hit_artist: &str,
        hit_album: &str,
        query: &SearchQuery,
        fields: &SearchFields,
    ) {
        // Match the main-album queue: bonus folders remain searchable as tracks.
        if !query.allows_type("album")
            || (!context.is_main_level_album_track && !context.is_disc_section_album_track)
        {
            return;
        }
        if let Some(album_key_value) = context.album_key.clone() {
            let context_artist = normalize_for_search(&context.artist_name);
            let album_name = normalize_for_search(hit_album);
            // Lyrics can narrow an album-name query, but must not introduce
            // unrelated parent albums into an ordinary lyric search.
            let name_matches = query
                .terms
                .iter()
                .any(|term| term.matches("album", &album_name));
            if query.matches_with(
                fields,
                |key| {
                    !matches!(key, "title" | "path" | "track" | "disc")
                        && (key != "lyrics" || name_matches)
                },
                &[("artist", &context_artist), ("album", &album_name)],
            ) {
                let score = entity_score(query, "album", hit_album, fields);
                let album_entry = self.album_groups.entry(album_key_value.clone()).or_insert((
                    score,
                    hit_album.to_string(),
                    context.root_label.clone(),
                ));
                if score < album_entry.0 {
                    album_entry.0 = score;
                    album_entry.1 = hit_album.to_string();
                    album_entry.2.clone_from(&context.root_label);
                }
                update_album_hit_stats(
                    &mut self.album_hit_stats,
                    album_key_value.clone(),
                    context,
                    hit_album,
                    hit.year,
                    hit.genre.trim(),
                );
                if let Some(stats) = self.album_hit_stats.get_mut(&album_key_value) {
                    stats.match_detail = hidden_match_detail(
                        query,
                        fields,
                        &[
                            ("root", &context.root_label),
                            ("artist", hit_artist),
                            ("album", hit_album),
                            ("genre", &hit.genre),
                            (
                                "year",
                                &hit.year.map_or_else(String::new, |year| year.to_string()),
                            ),
                        ],
                    );
                }
            }
        }
    }

    fn finish(self) -> SearchRowBuckets {
        SearchRowBuckets {
            track_count: self.track_count,
            track_rows: self.track_rows,
            artist_groups: self.artist_groups,
            album_groups: self.album_groups,
            album_hit_stats: self.album_hit_stats,
        }
    }
}

#[derive(Debug, Clone, Default)]
pub(super) struct PreparedSearchLibrary {
    tracks: Vec<Arc<PreparedTrackEntry>>,
    album_inventory: HashMap<String, AlbumInventoryAcc>,
    artist_album_counts: HashMap<String, u32>,
    /// The words of the library's names, for spelling suggestions: made
    /// the first time a search of this library finds nothing.
    vocabulary: OnceLock<Arc<SearchVocabulary>>,
}

impl PreparedSearchLibrary {
    /// The fields and title of the library's track at `index`, if it is
    /// the track at `path`: the index is of the library this was prepared
    /// from.
    pub(super) fn track_of(&self, index: usize, path: &Path) -> Option<(&SearchFields, &str)> {
        self.tracks
            .get(index)
            .filter(|entry| entry.track.path == path)
            .map(|entry| (&entry.fields, entry.track.title.as_str()))
    }
}

/// Global search's index of `library`, for the tests of the searches that
/// share it.
#[cfg(test)]
pub(super) fn prepared_library_for_tests(library: &LibrarySnapshot) -> PreparedSearchLibrary {
    prepare_search_library(library)
}

/// The album group a track belongs to, for the album inventory.
#[derive(Debug, Clone)]
struct AlbumMembership {
    album_key: String,
    artist_key: String,
    in_main_album: bool,
    /// For cover candidates, the disc name or an empty key for the album folder.
    cover_section: Option<String>,
}

/// One track as the search index has it. The index is kept for every
/// track of the library, so it shares the track's details with the library
/// rather than copying them.
#[derive(Debug)]
struct PreparedTrackEntry {
    track: Arc<LibraryTrack>,
    /// The normalized text of each field a query matches, by key.
    fields: SearchFields,
    album: Option<AlbumMembership>,
}

/// The prepared entry of each library track, by the track's address. The
/// library shares the tracks a change keeps, so a library that changed
/// only prepares its changed tracks again.
#[derive(Debug, Default)]
struct SearchTrackMemo {
    roots: Vec<LibraryRoot>,
    entries: HashMap<usize, Arc<PreparedTrackEntry>>,
}

/// How many tracks a preparation reads between checks for a newer query.
const PREPARE_CANCEL_POLL_TRACKS: usize = 1024;

#[derive(Default)]
pub(super) struct SearchWorkerPreparedCache {
    source_library: Option<Arc<LibrarySnapshot>>,
    source_search_revision: Option<u64>,
    prepared: Option<Arc<PreparedSearchLibrary>>,
    memo: SearchTrackMemo,
    /// How many tracks were prepared, rather than reused.
    #[cfg(test)]
    tracks_prepared: usize,
}

impl SearchWorkerPreparedCache {
    /// The index of `library`, prepared unless it is cached. `newer` is
    /// asked between tracks for a query that replaces the one waiting for
    /// the index; the preparation then stops with it, and keeps the tracks
    /// it prepared for next time.
    #[cfg_attr(
        not(feature = "profiling-logs"),
        allow(unused_variables, unused_assignments)
    )]
    fn prepared_for(
        &mut self,
        library: &Arc<LibrarySnapshot>,
        newer: impl FnMut() -> Option<SearchWorkerQuery>,
    ) -> Result<Arc<PreparedSearchLibrary>, SearchWorkerQuery> {
        if let (Some(source), Some(prepared)) = (&self.source_library, &self.prepared) {
            let revision = library.search_revision;
            if revision != 0 && self.source_search_revision == Some(revision) {
                self.source_library = Some(Arc::clone(library));
                return Ok(Arc::clone(prepared));
            }
            if revision == 0 && Arc::ptr_eq(source, library) {
                return Ok(Arc::clone(prepared));
            }
        }
        #[allow(unused_variables)]
        let started = Instant::now();
        let prepared = prepare_search_library_with(library.as_ref(), &mut self.memo, newer);
        #[cfg(test)]
        {
            self.tracks_prepared += prepared.1;
        }
        let prepared = Arc::new(prepared.0?);
        if search_profile_enabled() {
            profile_eprintln!(
                "[search-worker] cache rebuild tracks={} elapsed_ms={}",
                prepared.tracks.len(),
                started.elapsed().as_millis()
            );
        }
        self.source_library = Some(Arc::clone(library));
        self.source_search_revision =
            (library.search_revision != 0).then_some(library.search_revision);
        self.prepared = Some(Arc::clone(&prepared));
        Ok(prepared)
    }
}

pub(super) enum SearchBuildOutcome {
    Frame(BridgeSearchResultsFrame),
    Cancelled(SearchWorkerQuery),
}

enum PreparedSearchOutcome {
    Hits(SearchRowBuckets),
    Cancelled(SearchWorkerQuery),
}

#[derive(Debug, Clone, Default)]
struct AlbumInventoryAcc {
    main_track_count: u32,
    main_total_length: f32,
    has_main_duration: bool,
    cover: Option<(String, Arc<LibraryTrack>)>,
}

#[derive(Debug)]
pub(super) struct SearchWorkerQuery {
    /// How many artists, albums and tracks to show: each at least its
    /// default limit, and 0 keeps that limit. A section's "Show all" raises
    /// only its own (#1043).
    pub(super) limits: [u32; 3],
    pub(super) seq: u32,
    pub(super) query: String,
    pub(super) library: Arc<LibrarySnapshot>,
}

#[derive(Clone)]
pub(super) struct PreparedSearchRoot {
    pub(super) path: PathBuf,
    pub(super) root_key: String,
    pub(super) root_label: String,
}

/// A track row as the search ranks it.
struct RankedSearchRow {
    row: BridgeSearchResultRow,
    /// Its place in its album, for a track whose title the query does not
    /// match: tracks that match through their album, or another detail
    /// they share, equally well show in their album's order.
    album_place: Option<AlbumTrackPlace>,
}

/// Where a track is among the tracks of its album, in the order the
/// library tree plays them: the album folder's own tracks, then its disc
/// sections, then its other sections, each section by name; within each,
/// by [`tree_track_rank`], then by path. The album's artist and folder,
/// as the tree has them, come first, so that each album's tracks stay
/// together whatever their tags say, as on a compilation.
#[derive(Debug, PartialEq, Eq, PartialOrd, Ord)]
struct AlbumTrackPlace {
    artist: (CollationKey, String),
    album: (CollationKey, String),
    album_key: String,
    section_rank: u8,
    section: (CollationKey, String),
    track_rank: (u8, u32),
    path: (CollationKey, String),
}

impl AlbumTrackPlace {
    /// The place of `hit`, or `None` for a track in no album of the tree.
    fn of(hit: &LibrarySearchTrack, context: &TreePathContext) -> Option<Self> {
        let album_key = context.album_key.clone()?;
        let album = context.album_folder.clone().unwrap_or_default();
        let section = context.section_name.as_deref().unwrap_or_default();
        let path = path_key(&hit.path).into_owned();
        Some(Self {
            artist: (
                CollationKey::new(&context.artist_name),
                context.artist_name.clone(),
            ),
            album: (CollationKey::new(&album), album),
            album_key,
            section_rank: match &context.section_name {
                None => 0,
                Some(name) if is_main_album_disc_section(name) => 1,
                Some(_) => 2,
            },
            section: (
                CollationKey::new(section),
                context.section_key.clone().unwrap_or_default(),
            ),
            track_rank: tree_track_rank(hit.track_no, filename_track_number(&hit.path)),
            path: (CollationKey::new(&path), path),
        })
    }
}

impl PartialEq for RankedSearchRow {
    fn eq(&self, other: &Self) -> bool {
        self.cmp(other) == Ordering::Equal
    }
}
impl Eq for RankedSearchRow {}
impl PartialOrd for RankedSearchRow {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}
impl Ord for RankedSearchRow {
    fn cmp(&self, other: &Self) -> Ordering {
        // Score first, then one order for each kind of equal match, so
        // that rows of an album and rows of others sort consistently.
        score_cmp(&self.row, &other.row)
            .then_with(|| match (&self.album_place, &other.album_place) {
                (Some(a), Some(b)) => a.cmp(b),
                (None, None) => Ordering::Equal,
                (None, Some(_)) => Ordering::Less,
                (Some(_), None) => Ordering::Greater,
            })
            .then_with(|| tie_cmp(&self.row, &other.row))
    }
}

// ---------------------------------------------------------------------------
// Config / limit functions
// ---------------------------------------------------------------------------

fn search_profile_enabled() -> bool {
    cfg!(feature = "profiling-logs") && std::env::var_os("FERROUS_SEARCH_PROFILE").is_some()
}

fn search_short_query_char_threshold() -> usize {
    std::env::var("FERROUS_SEARCH_SHORT_QUERY_CHARS")
        .ok()
        .and_then(|raw| raw.trim().parse::<usize>().ok())
        .map_or(1, |v| v.clamp(1, 8))
}

fn search_artist_row_limit() -> usize {
    std::env::var("FERROUS_SEARCH_ARTIST_LIMIT")
        .ok()
        .and_then(|raw| raw.trim().parse::<usize>().ok())
        .map_or(5, |v| v.clamp(1, 400))
}

fn search_artist_row_limit_short() -> usize {
    std::env::var("FERROUS_SEARCH_ARTIST_LIMIT_SHORT")
        .ok()
        .and_then(|raw| raw.trim().parse::<usize>().ok())
        .map_or(5, |v| v.clamp(1, 400))
}

fn search_album_row_limit() -> usize {
    std::env::var("FERROUS_SEARCH_ALBUM_LIMIT")
        .ok()
        .and_then(|raw| raw.trim().parse::<usize>().ok())
        .map_or(10, |v| v.clamp(1, 800))
}

fn search_album_row_limit_short() -> usize {
    std::env::var("FERROUS_SEARCH_ALBUM_LIMIT_SHORT")
        .ok()
        .and_then(|raw| raw.trim().parse::<usize>().ok())
        .map_or(10, |v| v.clamp(1, 800))
}

fn search_track_row_limit() -> usize {
    std::env::var("FERROUS_SEARCH_TRACK_LIMIT")
        .ok()
        .and_then(|raw| raw.trim().parse::<usize>().ok())
        .map_or(20, |v| v.clamp(1, 2_000))
}

fn search_track_row_limit_short() -> usize {
    std::env::var("FERROUS_SEARCH_TRACK_LIMIT_SHORT")
        .ok()
        .and_then(|raw| raw.trim().parse::<usize>().ok())
        .map_or(20, |v| v.clamp(1, 2_000))
}

fn search_cancel_poll_rows() -> usize {
    std::env::var("FERROUS_SEARCH_CANCEL_POLL_ROWS")
        .ok()
        .and_then(|raw| raw.trim().parse::<usize>().ok())
        .map_or(64, |v| v.clamp(16, 4_096))
}

// ---------------------------------------------------------------------------
// Normalize / split / match
// ---------------------------------------------------------------------------

/// Lowercase and fold to base letters (see [`crate::collation::fold`]), so
/// that "jorunn" matches "Jórunn" and "oyvind" matches "Øyvind".
pub(super) fn normalize_for_search(text: &str) -> String {
    crate::collation::fold(text)
}

pub(super) fn split_search_terms(query: &str) -> Vec<String> {
    query
        .split_whitespace()
        .map(|term| normalize_for_search(term.trim()))
        .filter(|term| !term.is_empty())
        .collect::<Vec<_>>()
}

#[cfg(test)]
fn query_terms_match_text(terms: &[String], text: &str) -> bool {
    if terms.is_empty() {
        return false;
    }
    let text_n = normalize_for_search(text);
    terms.iter().all(|term| text_n.contains(term))
}

// ---------------------------------------------------------------------------
// Disc section detection
// ---------------------------------------------------------------------------

pub(crate) fn is_main_album_disc_section(section_name: &str) -> bool {
    let section = section_name.trim().to_ascii_lowercase();
    if section.is_empty() {
        return false;
    }
    for prefix in ["cd", "disc", "disk", "dvd"] {
        let Some(rest) = section.strip_prefix(prefix) else {
            continue;
        };
        let mut saw_digit = false;
        let mut valid = true;
        for ch in rest.chars() {
            if ch.is_ascii_digit() {
                saw_digit = true;
                continue;
            }
            if !saw_digit && matches!(ch, ' ' | '-' | '_' | '.') {
                continue;
            }
            if saw_digit && matches!(ch, ' ' | '-' | '_' | '.' | '(' | ')' | '[' | ']') {
                continue;
            }
            if saw_digit && ch.is_ascii_alphabetic() {
                continue;
            }
            valid = false;
            break;
        }
        if valid && saw_digit {
            return true;
        }
    }
    false
}

// ---------------------------------------------------------------------------
// Tree path context
// ---------------------------------------------------------------------------

fn pick_root_for_path<'a>(roots: &'a [LibraryRoot], path: &Path) -> Option<&'a LibraryRoot> {
    roots
        .iter()
        .filter(|root| path.starts_with(&root.path))
        .max_by_key(|root| root.path.components().count())
}

pub(super) fn derive_tree_path_context_for_root(
    path: &Path,
    root: &PreparedSearchRoot,
    fallback_artist: &str,
) -> Option<TreePathContext> {
    let rel = path.strip_prefix(&root.path).ok()?;
    let components = rel
        .components()
        .filter_map(|component| {
            let std::path::Component::Normal(name) = component else {
                return None;
            };
            Some(path_key(Path::new(name)).into_owned())
        })
        .collect::<Vec<_>>();
    if components.is_empty() {
        return None;
    }

    let artist_name = if components.len() >= 2 {
        components[0].clone()
    } else if fallback_artist.trim().is_empty() {
        String::from("Unknown Artist")
    } else {
        path_key(Path::new(fallback_artist.trim())).into_owned()
    };
    let artist_key = artist_row_key(&root.root_key, &artist_name);
    let track_key = track_row_key(&path_key(path));

    if components.len() <= 2 {
        return Some(TreePathContext {
            artist_name: path_label(&artist_name).into_owned(),
            artist_key,
            root_label: root.root_label.clone(),
            album_folder: None,
            album_key: None,
            section_key: None,
            section_name: None,
            track_key,
            is_main_level_album_track: false,
            is_disc_section_album_track: false,
        });
    }

    let album_folder = components[1].clone();
    let album_key = album_row_key(&root.root_key, &artist_name, &album_folder);
    let section_key = if components.len() >= 4 {
        Some(section_row_key(
            &root.root_key,
            &artist_name,
            &album_folder,
            &components[2],
        ))
    } else {
        None
    };
    let is_main_level_album_track = components.len() == 3;
    let is_disc_section_album_track =
        components.len() == 4 && is_main_album_disc_section(&components[2]);
    Some(TreePathContext {
        artist_name: path_label(&artist_name).into_owned(),
        artist_key,
        root_label: root.root_label.clone(),
        album_folder: Some(path_label(&album_folder).into_owned()),
        album_key: Some(album_key),
        section_key,
        section_name: (components.len() >= 4).then(|| path_label(&components[2]).into_owned()),
        track_key,
        is_main_level_album_track,
        is_disc_section_album_track,
    })
}

pub(super) fn derive_tree_path_context(
    path: &Path,
    roots: &[LibraryRoot],
    fallback_artist: &str,
) -> Option<TreePathContext> {
    let root = pick_root_for_path(roots, path)?;
    let prepared = PreparedSearchRoot {
        path: root.path.clone(),
        root_key: path_key(&root.path).into_owned(),
        root_label: root.search_label(),
    };
    derive_tree_path_context_for_root(path, &prepared, fallback_artist)
}

/// A library root with the key its tree nodes use, worked out once for all
/// of its tracks.
pub(super) struct KeyedRoot<'a> {
    path: &'a Path,
    key: Cow<'a, str>,
    depth: usize,
}

pub(super) fn keyed_roots(roots: &[LibraryRoot]) -> Vec<KeyedRoot<'_>> {
    roots
        .iter()
        .map(|root| KeyedRoot {
            path: &root.path,
            key: path_key(&root.path),
            depth: root.path.components().count(),
        })
        .collect()
}

/// A track's place in the library tree, as in [`TreePathContext`], borrowed
/// from its path, so that matching every library track against a selection
/// allocates nothing for tracks with UTF-8 paths.
pub(super) struct TreePathParts<'a> {
    pub(super) root_key: &'a str,
    pub(super) artist_name: Cow<'a, str>,
    /// The album folder, for tracks at least two levels below the artist.
    pub(super) album_folder: Option<Cow<'a, str>>,
    /// The folder between the album folder and the track, for tracks one
    /// level below the album folder.
    section: Option<Cow<'a, str>>,
    /// Whether the track is directly in its album folder.
    pub(super) is_main_level_album_track: bool,
}

impl<'a> TreePathParts<'a> {
    /// The folder between the album folder and the track, for tracks one
    /// level below the album folder.
    pub(super) fn section(&self) -> Option<&Cow<'a, str>> {
        self.section.as_ref()
    }

    /// Whether the track is in a disc section (Disc 1, CD 2, …) directly
    /// below its album folder.
    pub(super) fn is_disc_section_album_track(&self) -> bool {
        self.section
            .as_deref()
            .is_some_and(is_main_album_disc_section)
    }
}

/// The borrowed form of [`derive_tree_path_context`].
pub(super) fn tree_path_parts<'a>(
    path: &'a Path,
    roots: &'a [KeyedRoot<'a>],
    fallback_artist: &'a str,
) -> Option<TreePathParts<'a>> {
    let root = roots
        .iter()
        .filter(|root| path.starts_with(root.path))
        .max_by_key(|root| root.depth)?;
    let rel = path.strip_prefix(root.path).ok()?;
    let mut count = 0usize;
    let mut first = [None, None, None];
    for component in rel.components() {
        let std::path::Component::Normal(name) = component else {
            continue;
        };
        if let Some(slot) = first.get_mut(count) {
            *slot = Some(path_key(Path::new(name)));
        }
        count += 1;
    }
    let [artist_folder, album_folder, section] = first;
    if count == 0 {
        return None;
    }
    let artist_name = match artist_folder {
        Some(folder) if count >= 2 => folder,
        _ if fallback_artist.trim().is_empty() => Cow::Borrowed("Unknown Artist"),
        _ => path_key(Path::new(fallback_artist.trim())),
    };
    if count <= 2 {
        return Some(TreePathParts {
            root_key: &root.key,
            artist_name,
            album_folder: None,
            section: None,
            is_main_level_album_track: false,
        });
    }
    Some(TreePathParts {
        root_key: &root.key,
        artist_name,
        album_folder,
        section: section.filter(|_| count == 4),
        is_main_level_album_track: count == 3,
    })
}

// ---------------------------------------------------------------------------
// Search building helpers
// ---------------------------------------------------------------------------

fn update_album_hit_stats(
    album_hit_stats: &mut HashMap<String, HitAlbumAcc>,
    album_key: String,
    context: &TreePathContext,
    hit_album: &str,
    year: Option<i32>,
    genre: &str,
) {
    let stats_entry = album_hit_stats.entry(album_key).or_default();
    if stats_entry.artist_name.is_empty() {
        stats_entry.artist_name.clone_from(&context.artist_name);
    }
    if stats_entry.artist_key.is_empty() {
        stats_entry.artist_key.clone_from(&context.artist_key);
    }
    if stats_entry.root_label.is_empty() {
        stats_entry.root_label.clone_from(&context.root_label);
    }
    if stats_entry.album_title.is_empty() {
        stats_entry.album_title.clone_from(&hit_album.to_string());
    }
    if let Some(year) = year {
        *stats_entry.year_counts.entry(year).or_insert(0) += 1;
    }
    if !genre.is_empty() {
        *stats_entry
            .genre_counts
            .entry(genre.to_string())
            .or_insert(0) += 1;
    }
}

fn build_track_search_result_row(
    hit: &LibrarySearchTrack,
    context: &TreePathContext,
    hit_artist: &str,
    hit_album: &str,
) -> BridgeSearchResultRow {
    BridgeSearchResultRow {
        match_detail: String::new(),
        row_type: BridgeSearchResultRowType::Track,
        score: hit.score,
        year: hit.year,
        track_number: hit.track_no,
        count: 0,
        length_seconds: hit.duration_secs,
        label: if hit.title.trim().is_empty() {
            hit.path
                .file_name()
                .map_or_else(String::new, |name| name.to_string_lossy().to_string())
        } else {
            hit.title.trim().to_string()
        },
        artist: hit_artist.to_string(),
        album: hit_album.to_string(),
        root_label: context.root_label.clone(),
        genre: hit.genre.trim().to_string(),
        cover_path: hit.cover_path.clone(),
        cover_stamp: hit.cover_stamp,
        artist_key: context.artist_key.clone(),
        album_key: context.album_key.clone().unwrap_or_default(),
        section_key: context.section_key.clone().unwrap_or_default(),
        track_key: context.track_key.clone(),
        track_path: path_key(&hit.path).into_owned(),
    }
}

fn empty_search_results_frame(seq: u32) -> SearchBuildOutcome {
    SearchBuildOutcome::Frame(BridgeSearchResultsFrame {
        seq,
        rows: Vec::new(),
        totals: [0; 3],
        suggestion: String::new(),
        refresh: false,
    })
}

fn search_result_limits(query_text: &str) -> SearchResultLimits {
    let is_short_query = query_text.chars().count() <= search_short_query_char_threshold();
    SearchResultLimits {
        artist: if is_short_query {
            search_artist_row_limit_short()
        } else {
            search_artist_row_limit()
        },
        album: if is_short_query {
            search_album_row_limit_short()
        } else {
            search_album_row_limit()
        },
        track: if is_short_query {
            search_track_row_limit_short()
        } else {
            search_track_row_limit()
        },
    }
}

fn choose_most_common_year(counts: &HashMap<i32, usize>) -> Option<i32> {
    let mut best: Option<(i32, usize)> = None;
    for (&year, &count) in counts {
        best = match best {
            Some((best_year, best_count))
                if count > best_count || (count == best_count && year < best_year) =>
            {
                Some((year, count))
            }
            None => Some((year, count)),
            other => other,
        };
    }
    best.map(|(year, _)| year)
}

fn choose_most_common_genre(counts: &HashMap<String, usize>) -> String {
    let mut best: Option<(&str, usize)> = None;
    for (genre, &count) in counts {
        let key = genre.as_str();
        best = match best {
            Some((best_genre, best_count))
                if count > best_count || (count == best_count && key < best_genre) =>
            {
                Some((key, count))
            }
            None => Some((key, count)),
            other => other,
        };
    }
    best.map_or_else(String::new, |(genre, _)| genre.to_string())
}

fn finalize_search_rows(
    prepared: &PreparedSearchLibrary,
    limits: &SearchResultLimits,
    artist_groups: SearchGroupMap,
    album_groups: SearchGroupMap,
    album_hit_stats: &HashMap<String, HitAlbumAcc>,
    mut track_rows: Vec<BridgeSearchResultRow>,
) -> Vec<BridgeSearchResultRow> {
    let mut artist_rows = artist_groups
        .into_iter()
        .map(
            |(artist_key, (score, artist_name, root_label))| BridgeSearchResultRow {
                match_detail: String::new(),
                row_type: BridgeSearchResultRowType::Artist,
                score,
                year: None,
                track_number: None,
                count: prepared
                    .artist_album_counts
                    .get(&artist_key)
                    .copied()
                    .unwrap_or(0),
                length_seconds: None,
                label: artist_name.clone(),
                artist: artist_name,
                album: String::new(),
                root_label,
                genre: String::new(),
                cover_path: String::new(),
                cover_stamp: 0,
                artist_key,
                album_key: String::new(),
                section_key: String::new(),
                track_key: String::new(),
                track_path: String::new(),
            },
        )
        .collect::<Vec<_>>();

    let mut album_rows = album_groups
        .into_iter()
        .filter_map(|(album_key, (score, fallback_title, root_label))| {
            let stats = album_hit_stats.get(&album_key)?;
            let inventory = prepared.album_inventory.get(&album_key);
            let (cover_path, cover_stamp) = inventory
                .and_then(|album| album.cover.as_ref())
                .map(|(_, track)| (track.cover_path.trim().to_owned(), track.cover_stamp))
                .unwrap_or_default();
            Some(BridgeSearchResultRow {
                match_detail: stats.match_detail.clone(),
                row_type: BridgeSearchResultRowType::Album,
                score,
                year: choose_most_common_year(&stats.year_counts),
                track_number: None,
                count: inventory.map_or(0, |value| value.main_track_count),
                length_seconds: inventory
                    .and_then(|value| value.has_main_duration.then_some(value.main_total_length)),
                label: if stats.album_title.is_empty() {
                    fallback_title
                } else {
                    stats.album_title.clone()
                },
                artist: stats.artist_name.clone(),
                album: if stats.album_title.is_empty() {
                    String::new()
                } else {
                    stats.album_title.clone()
                },
                root_label: if stats.root_label.is_empty() {
                    root_label
                } else {
                    stats.root_label.clone()
                },
                genre: choose_most_common_genre(&stats.genre_counts),
                cover_path,
                cover_stamp,
                artist_key: stats.artist_key.clone(),
                album_key,
                section_key: String::new(),
                track_key: String::new(),
                track_path: String::new(),
            })
        })
        .collect::<Vec<_>>();

    artist_rows.sort_by(search_row_cmp);
    album_rows.sort_by(search_row_cmp);
    artist_rows.truncate(limits.artist);
    album_rows.truncate(limits.album);
    track_rows.truncate(limits.track);

    let mut rows = Vec::with_capacity(artist_rows.len() + album_rows.len() + track_rows.len());
    rows.extend(artist_rows);
    rows.extend(album_rows);
    rows.extend(track_rows);
    rows
}

fn search_row_cmp(a: &BridgeSearchResultRow, b: &BridgeSearchResultRow) -> Ordering {
    score_cmp(a, b).then_with(|| tie_cmp(a, b))
}

fn score_cmp(a: &BridgeSearchResultRow, b: &BridgeSearchResultRow) -> Ordering {
    a.score.partial_cmp(&b.score).unwrap_or(Ordering::Equal)
}

/// The order of rows that match equally well: by name, A–Z.
fn tie_cmp(a: &BridgeSearchResultRow, b: &BridgeSearchResultRow) -> Ordering {
    a.label
        .to_lowercase()
        .cmp(&b.label.to_lowercase())
        .then_with(|| a.artist.to_lowercase().cmp(&b.artist.to_lowercase()))
        .then_with(|| a.artist_key.cmp(&b.artist_key))
        .then_with(|| a.album_key.cmp(&b.album_key))
        .then_with(|| {
            a.track_path
                .to_lowercase()
                .cmp(&b.track_path.to_lowercase())
        })
}

// ---------------------------------------------------------------------------
// Roots / hit context / inventory
// ---------------------------------------------------------------------------

fn roots_by_path_for_search(roots: &[LibraryRoot]) -> HashMap<PathBuf, PreparedSearchRoot> {
    roots
        .iter()
        .map(|root| {
            (
                root.path.clone(),
                PreparedSearchRoot {
                    path: root.path.clone(),
                    root_key: path_key(&root.path).into_owned(),
                    root_label: root.search_label(),
                },
            )
        })
        .collect::<HashMap<_, _>>()
}

fn derive_hit_context(
    hit: &LibrarySearchTrack,
    roots: &[LibraryRoot],
    roots_by_path: &HashMap<PathBuf, PreparedSearchRoot>,
) -> Option<TreePathContext> {
    roots_by_path
        .get(&hit.root_path)
        .and_then(|root| derive_tree_path_context_for_root(&hit.path, root, &hit.artist))
        .or_else(|| derive_tree_path_context(&hit.path, roots, &hit.artist))
}

#[cfg(test)]
fn prepare_search_library(library: &LibrarySnapshot) -> PreparedSearchLibrary {
    prepare_search_library_with(library, &mut SearchTrackMemo::default(), || None)
        .0
        .unwrap_or_default()
}

/// The search index of `library`, reusing the entries in `memo` of tracks
/// it shares with the library they were prepared for. Stops with the query
/// `newer` returns, keeping what it prepared in `memo`. Also returns how
/// many tracks it prepared.
fn prepare_search_library_with(
    library: &LibrarySnapshot,
    memo: &mut SearchTrackMemo,
    mut newer: impl FnMut() -> Option<SearchWorkerQuery>,
) -> (Result<PreparedSearchLibrary, SearchWorkerQuery>, usize) {
    if library.roots.is_empty() {
        return (Ok(PreparedSearchLibrary::default()), 0);
    }
    if memo.roots != library.roots {
        // Root labels and paths are part of every entry.
        memo.roots.clone_from(&library.roots);
        memo.entries.clear();
    }
    let roots_by_path = roots_by_path_for_search(&library.roots);

    let mut entries = HashMap::with_capacity(library.tracks.len());
    let mut prepared_count = 0;
    for (index, track) in library.tracks.iter().enumerate() {
        if index % PREPARE_CANCEL_POLL_TRACKS == 0 && index > 0 {
            if let Some(next) = newer() {
                memo.entries.extend(entries);
                return (Err(next), prepared_count);
            }
        }
        let address = Arc::as_ptr(track) as usize;
        let entry = match memo.entries.get(&address) {
            Some(entry) if Arc::ptr_eq(&entry.track, track) => Arc::clone(entry),
            _ => {
                prepared_count += 1;
                Arc::new(prepare_search_track(track, &roots_by_path))
            }
        };
        entries.insert(address, entry);
    }

    let mut tracks = Vec::with_capacity(library.tracks.len());
    let mut album_inventory: HashMap<String, AlbumInventoryAcc> = HashMap::new();
    let mut artist_album_counts: HashMap<String, u32> = HashMap::new();
    for track in &library.tracks {
        let entry = &entries[&(Arc::as_ptr(track) as usize)];
        if let Some(album) = &entry.album {
            let inventory = album_inventory
                .entry(album.album_key.clone())
                .or_insert_with(|| {
                    // Count each library album group once, including multi-disc albums.
                    let count = artist_album_counts
                        .entry(album.artist_key.clone())
                        .or_default();
                    *count = count.saturating_add(1);
                    AlbumInventoryAcc::default()
                });
            // The tree takes album-folder covers first, then discs in key
            // order. Keep the first covered track within each whole disc.
            if let Some(section) = &album.cover_section {
                if inventory
                    .cover
                    .as_ref()
                    .is_none_or(|(current, _)| section < current)
                {
                    inventory.cover = Some((section.clone(), Arc::clone(track)));
                }
            }
            if album.in_main_album {
                inventory.main_track_count = inventory.main_track_count.saturating_add(1);
                if let Some(duration) = track.duration_secs {
                    if duration.is_finite() && duration >= 0.0 {
                        inventory.main_total_length += duration;
                        inventory.has_main_duration = true;
                    }
                }
            }
        }
        tracks.push(Arc::clone(entry));
    }
    memo.entries = entries;

    (
        Ok(PreparedSearchLibrary {
            tracks,
            album_inventory,
            artist_album_counts,
            vocabulary: OnceLock::new(),
        }),
        prepared_count,
    )
}

fn prepare_search_track(
    track: &Arc<LibraryTrack>,
    roots_by_path: &HashMap<PathBuf, PreparedSearchRoot>,
) -> PreparedTrackEntry {
    // Within its root, so the folders above the root, such as `home` and
    // the user's name, don't match every track.
    let relative_path = track
        .path
        .strip_prefix(&track.root_path)
        .ok()
        .filter(|relative| {
            !track.root_path.as_os_str().is_empty() && !relative.as_os_str().is_empty()
        })
        .unwrap_or(&track.path);
    let path_string = relative_path.to_string_lossy();
    let artist = track.artist.trim();
    let root = roots_by_path.get(&track.root_path);
    let fields = TrackSearchText {
        tags: &track.search_tags,
        title: &track.title,
        artist,
        album: &track.album,
        genre: &track.genre,
        path: &path_string,
        year: track.year,
        track_no: track.track_no,
        root_label: root.map(|root| root.root_label.as_str()),
    }
    .fields();

    // When the stored root is missing, use the innermost configured
    // root so legacy rows share the album key of their search hits.
    let album_membership = root
        .or_else(|| {
            track
                .path
                .ancestors()
                .find_map(|dir| roots_by_path.get(dir))
        })
        .and_then(|root| derive_tree_path_context_for_root(&track.path, root, artist))
        .and_then(|context| {
            let in_main_album =
                context.is_main_level_album_track || context.is_disc_section_album_track;
            // The tree includes nested disc tracks in the cover choice,
            // even when they are outside the search album's queue.
            let cover_section = if track.cover_path.trim().is_empty() {
                None
            } else if context.is_main_level_album_track {
                Some(String::new())
            } else {
                context
                    .section_name
                    .filter(|name| is_main_album_disc_section(name))
            };
            context.album_key.map(|album_key| AlbumMembership {
                album_key,
                artist_key: context.artist_key,
                in_main_album,
                cover_section,
            })
        });

    PreparedTrackEntry {
        track: Arc::clone(track),
        fields,
        album: album_membership,
    }
}

/// The text of a track that a query can match.
pub(super) struct TrackSearchText<'a> {
    pub(super) tags: &'a SearchTags,
    pub(super) title: &'a str,
    pub(super) artist: &'a str,
    pub(super) album: &'a str,
    pub(super) genre: &'a str,
    /// The part of the track's path that matches.
    pub(super) path: &'a str,
    pub(super) year: Option<i32>,
    pub(super) track_no: Option<u32>,
    /// The label of the library root the track is in.
    pub(super) root_label: Option<&'a str>,
}

impl TrackSearchText<'_> {
    /// Keep each value separate so a phrase cannot span two tags or a
    /// tag and its display text. Different terms can still match each.
    pub(super) fn fields(&self) -> SearchFields {
        let mut fields = Vec::new();
        for (key, values) in self.tags.iter() {
            // The track's own numbers and library root take precedence.
            if (key == "year" && self.year.is_some())
                || (key == "track" && self.track_no.is_some())
                || (key == "root" && self.root_label.is_some())
            {
                continue;
            }
            fields.extend(values.map(|value| (key, normalize_for_search(value))));
        }
        for (key, value) in [
            ("title", self.title.trim()),
            ("artist", self.artist.trim()),
            ("album", self.album.trim()),
            ("genre", self.genre.trim()),
            ("path", self.path),
        ] {
            let pair = (key, normalize_for_search(value));
            if !pair.1.is_empty() && !fields.contains(&pair) {
                fields.push(pair);
            }
        }
        if let Some(year) = self.year {
            fields.push(("year", year.to_string()));
        }
        if let Some(number) = self.track_no {
            fields.push(("track", number.to_string()));
        }
        if let Some(label) = self.root_label {
            fields.push(("root", normalize_for_search(label)));
        }
        KeyedText::from_pairs(fields)
    }
}

// ---------------------------------------------------------------------------
// Prepared library search
// ---------------------------------------------------------------------------

// Punctuation separates name words for ranking, while retrieval continues to
// accept literal substrings and quoted phrases.
fn name_words(text: &str) -> String {
    text.split(|ch: char| !ch.is_alphanumeric())
        .filter(|word| !word.is_empty())
        .collect::<Vec<_>>()
        .join(" ")
}

fn name_score(terms: &[String], name: &str) -> f32 {
    if terms.is_empty() {
        return 5.0;
    }
    let name = name_words(name);
    let phrase = name_words(&terms.join(" "));
    if phrase.is_empty() {
        return 5.0;
    }
    if name == phrase {
        return 0.0;
    }
    if name.starts_with(&phrase) {
        return if name[phrase.len()..].starts_with(' ') {
            1.0
        } else {
            1.5
        };
    }
    for (offset, _) in name.match_indices(&phrase) {
        if name[..offset].ends_with(' ') {
            let tail = &name[offset + phrase.len()..];
            return if tail.is_empty() || tail.starts_with(' ') {
                2.0
            } else {
                2.5
            };
        }
    }
    if terms
        .iter()
        .all(|term| name.split_whitespace().any(|word| word == term))
    {
        return 3.0;
    }
    if name.contains(&phrase) {
        return 3.5;
    }
    if terms.iter().all(|term| name.contains(&name_words(term))) {
        return 3.75;
    }
    5.0
}

fn entity_score(query: &SearchQuery, primary: &str, name: &str, fields: &SearchFields) -> f32 {
    let folded = normalize_for_search(name);
    let terms: Vec<_> = query
        .terms
        .iter()
        .filter(|term| {
            if term.field.is_some_and(|field| field != primary) {
                return false;
            }
            // A matching year or library-root word is context, unless it also
            // belongs to the entity's name. Ordinary album/lyric words stay in it.
            let context = term.field.is_none()
                && !folded.contains(&term.value)
                && ((term.value.len() == 4
                    && term.value.chars().all(|ch| ch.is_ascii_digit())
                    && fields.values("year").any(|year| year == term.value))
                    || fields.values("root").any(|root| {
                        root == term.value || root.split_whitespace().any(|word| word == term.value)
                    }));
            !context
        })
        .collect();
    let values: Vec<_> = terms.iter().map(|term| term.value.clone()).collect();
    let spelling = name_words(&name.nfc().collect::<String>().to_lowercase());
    let spelling_penalty = if terms
        .iter()
        .any(|term| folded.contains(&term.value) && !spelling.contains(&name_words(&term.spelling)))
    {
        0.05
    } else {
        0.0
    };
    let direct = name_score(&values, &folded);
    if direct < 5.0 {
        return direct + spelling_penalty;
    }
    let supporting = metadata_score(query, fields, primary == "title");
    let name_terms: Vec<_> = values
        .into_iter()
        .filter(|term| folded.contains(term))
        .collect();
    if name_terms.is_empty() {
        return supporting + 0.5;
    }
    let partial = name_score(&name_terms, &folded);
    // All query name words outrank a subset of them, even when that subset is
    // an exact shorter title ("You Lose!" must beat "Lose" + album metadata).
    let tier = if supporting >= 6.0 { supporting } else { 4.0 };
    tier + partial / 10.0 + spelling_penalty
}

/// How well a track titled `title`, with `fields`, answers `query`, as
/// global search ranks its tracks: lower is better.
pub(super) fn track_score(query: &SearchQuery, title: &str, fields: &SearchFields) -> f32 {
    entity_score(query, "title", title.trim(), fields)
}

/// Whether a word of `query` matches the titles in `fields`.
fn title_matches(query: &SearchQuery, fields: &SearchFields) -> bool {
    fields
        .values("title")
        .any(|title| query.terms.iter().any(|term| term.matches("title", title)))
}

fn metadata_score(query: &SearchQuery, fields: &SearchFields, include_title: bool) -> f32 {
    if query.matches_with(
        fields,
        |key| {
            (include_title || key != "title")
                && !matches!(key, "comment" | "lyrics" | "path" | "root")
        },
        &[],
    ) {
        return 5.0;
    }
    if query.matches_with(
        fields,
        |key| (include_title || key != "title") && !matches!(key, "path" | "root"),
        &[],
    ) {
        return 6.0;
    }
    7.0
}

fn hidden_match_detail(
    query: &SearchQuery,
    fields: &SearchFields,
    visible: &[(&str, &str)],
) -> String {
    let mut reasons = Vec::new();
    for term in &query.terms {
        if term.field == Some("type") {
            continue;
        }
        if visible
            .iter()
            .any(|(key, value)| term.matches(key, &normalize_for_search(value)))
        {
            continue;
        }
        let priority = [
            "title",
            "artist",
            "album",
            "albumartist",
            "genre",
            "year",
            "date",
            "composer",
            "conductor",
            "performer",
            "label",
            "comment",
            "lyrics",
            "track",
            "disc",
            "path",
            "root",
        ];
        if let Some(field) = priority
            .iter()
            .find(|field| fields.values(field).any(|value| term.matches(field, value)))
        {
            let label = match *field {
                "albumartist" => "Album artist",
                "artist" => "Artist",
                "title" => "Title",
                "composer" => "Composer",
                "conductor" => "Conductor",
                "performer" => "Performer",
                "comment" => "Comment",
                "lyrics" => "Lyrics",
                "label" => "Label",
                "date" => "Date",
                "path" => "Path",
                "root" => "Library",
                "track" => "Track number",
                "disc" => "Disc",
                _ => field,
            };
            let reason = format!(
                "{label}: {}",
                term.value.chars().take(80).collect::<String>()
            );
            if !reasons.contains(&reason) {
                reasons.push(reason);
            }
        }
        if reasons.len() >= 3 {
            break;
        }
    }
    reasons.join(" · ")
}

fn search_tracks_prepared(
    query: &str,
    prepared: &PreparedSearchLibrary,
    roots: &[LibraryRoot],
    limit: usize,
    queries: &SearchQueries<'_>,
) -> PreparedSearchOutcome {
    let query = SearchQuery::parse(query);
    let mut accumulator = SearchRowAccumulator::new(roots.to_vec());
    let mut ranked = std::collections::BinaryHeap::<RankedSearchRow>::new();
    let cancel_poll_rows = search_cancel_poll_rows();
    for (index, entry) in prepared.tracks.iter().enumerate() {
        if index % cancel_poll_rows == 0 {
            if let Some(next) = queries.latest() {
                return PreparedSearchOutcome::Cancelled(next);
            }
        }
        if !query.matches(&entry.fields) {
            continue;
        }
        let track = &entry.track;
        let title = track.title.trim();
        let score = track_score(&query, title, &entry.fields);
        let hit = LibrarySearchTrack {
            path: track.path.clone(),
            root_path: track.root_path.clone(),
            title: title.to_string(),
            artist: track.artist.trim().to_string(),
            album: track.album.trim().to_string(),
            cover_path: track.cover_path.clone(),
            cover_stamp: track.cover_stamp,
            genre: track.genre.trim().to_string(),
            year: track.year,
            track_no: track.track_no,
            duration_secs: track.duration_secs,
            score,
        };
        // Collect every matching group before bounding track rows: one large
        // album must not consume the candidate budget for all other albums.
        if let Some(mut candidate) = accumulator.push_hit(&hit, &query, &entry.fields) {
            let row = &mut candidate.row;
            row.match_detail = hidden_match_detail(
                &query,
                &entry.fields,
                &[
                    ("root", &row.root_label),
                    ("title", &hit.title),
                    ("artist", &hit.artist),
                    ("album", &hit.album),
                    ("genre", &hit.genre),
                    (
                        "year",
                        &hit.year.map_or_else(String::new, |year| year.to_string()),
                    ),
                ],
            );
            if ranked.len() < limit {
                ranked.push(candidate);
            } else if ranked.peek().is_some_and(|worst| candidate < *worst) {
                ranked.pop();
                ranked.push(candidate);
            }
        }
    }
    if let Some(next) = queries.latest() {
        return PreparedSearchOutcome::Cancelled(next);
    }
    accumulator.track_rows = ranked
        .into_sorted_vec()
        .into_iter()
        .map(|ranked| ranked.row)
        .collect();
    PreparedSearchOutcome::Hits(accumulator.finish())
}

// ---------------------------------------------------------------------------
// Build search results frame
// ---------------------------------------------------------------------------

fn build_search_results_frame(
    query: &SearchWorkerQuery,
    prepared_cache: &mut SearchWorkerPreparedCache,
    queries: &SearchQueries<'_>,
) -> SearchBuildOutcome {
    let seq = query.seq;
    let query_text = query.query.trim();
    if split_search_terms(query_text).is_empty() {
        return empty_search_results_frame(seq);
    }
    let library = query.library.as_ref();
    if library.roots.is_empty() {
        return empty_search_results_frame(seq);
    }
    let prepared = match prepared_cache.prepared_for(&query.library, || queries.latest()) {
        Ok(prepared) => prepared,
        Err(next) => return SearchBuildOutcome::Cancelled(next),
    };
    let (totals, rows) = match search_rows(
        query_text,
        query.limits,
        prepared.as_ref(),
        &library.roots,
        queries,
    ) {
        Ok(found) => found,
        Err(next) => return SearchBuildOutcome::Cancelled(next),
    };
    let suggestion = if rows.is_empty() {
        match search_suggestion(query_text, prepared.as_ref(), &library.roots, queries) {
            Ok(suggestion) => suggestion,
            Err(next) => return SearchBuildOutcome::Cancelled(next),
        }
    } else {
        String::new()
    };
    SearchBuildOutcome::Frame(BridgeSearchResultsFrame {
        seq,
        totals,
        rows,
        suggestion,
        refresh: false,
    })
}

/// The totals and the rows `query_text` shows: up to `limits` of artists,
/// albums and tracks, each at least its default limit and at most
/// [`MAX_SEARCH_ROWS_PER_TYPE`]; 0 keeps the default. Stops with a newer
/// query.
fn search_rows(
    query_text: &str,
    limits: [u32; 3],
    prepared: &PreparedSearchLibrary,
    roots: &[LibraryRoot],
    queries: &SearchQueries<'_>,
) -> Result<([u32; 3], Vec<BridgeSearchResultRow>), SearchWorkerQuery> {
    let defaults = search_result_limits(query_text);
    let raised = |default: usize, limit: u32| {
        usize::try_from(limit)
            .unwrap_or(MAX_SEARCH_ROWS_PER_TYPE)
            .min(MAX_SEARCH_ROWS_PER_TYPE)
            .max(default)
    };
    let limits = SearchResultLimits {
        artist: raised(defaults.artist, limits[0]),
        album: raised(defaults.album, limits[1]),
        track: raised(defaults.track, limits[2]),
    };
    let buckets = match search_tracks_prepared(query_text, prepared, roots, limits.track, queries) {
        PreparedSearchOutcome::Hits(rows) => rows,
        PreparedSearchOutcome::Cancelled(next) => return Err(next),
    };
    let totals = [
        u32::try_from(buckets.artist_groups.len()).unwrap_or(u32::MAX),
        u32::try_from(buckets.album_groups.len()).unwrap_or(u32::MAX),
        buckets.track_count,
    ];
    let rows = finalize_search_rows(
        prepared,
        &limits,
        buckets.artist_groups,
        buckets.album_groups,
        &buckets.album_hit_stats,
        buckets.track_rows,
    );
    Ok((totals, rows))
}

/// A spelling correction of `query_text`, which found nothing, that shows
/// results when searched, or an empty string. Stops with a newer query.
fn search_suggestion(
    query_text: &str,
    prepared: &PreparedSearchLibrary,
    roots: &[LibraryRoot],
    queries: &SearchQueries<'_>,
) -> Result<String, SearchWorkerQuery> {
    let vocabulary = if let Some(vocabulary) = prepared.vocabulary.get() {
        Arc::clone(vocabulary)
    } else {
        let built = Arc::new(SearchVocabulary::build(
            prepared.tracks.iter().map(|entry| entry.track.as_ref()),
            || queries.latest(),
        )?);
        Arc::clone(prepared.vocabulary.get_or_init(|| built))
    };
    let Some(suggestion) = corrected_query(query_text, &vocabulary, &mut || queries.latest())?
    else {
        return Ok(String::new());
    };
    // Offer it only if searching it shows results: the same search, with
    // its type filters and the rules of which artists and albums show.
    let (_, rows) = search_rows(&suggestion, [0; 3], prepared, roots, queries)?;
    Ok(if rows.is_empty() {
        String::new()
    } else {
        suggestion
    })
}

// ---------------------------------------------------------------------------
// Worker / drain / process
// ---------------------------------------------------------------------------

/// What woke the search worker.
enum SearchWorkerWake {
    Library(SearchWorkerQuery),
    Queue(QueueSearchJob),
    Closed,
}

/// Global search's queries, as the worker reads them before and during a
/// search. A newer query stops the search running; a library change does
/// not, and is kept for after it, so that the open query is then searched
/// again in the newer library (#1045).
pub(super) struct SearchQueries<'a> {
    rx: &'a Receiver<SearchWorkerQuery>,
    /// The library of a change that came during a search, for after it.
    changed_library: Cell<Option<Arc<LibrarySnapshot>>>,
}

impl<'a> SearchQueries<'a> {
    pub(super) fn new(rx: &'a Receiver<SearchWorkerQuery>) -> Self {
        Self {
            rx,
            changed_library: Cell::new(None),
        }
    }

    /// The newest query that came, if any, to search instead: in the
    /// library of any change that came after it.
    fn latest(&self) -> Option<SearchWorkerQuery> {
        let mut latest: Option<SearchWorkerQuery> = None;
        while let Ok(next) = self.rx.try_recv() {
            if !next.is_library_change() {
                // It has a library newer than any change before it.
                self.changed_library.take();
                latest = Some(next);
            } else if let Some(query) = &mut latest {
                query.library = next.library;
            } else {
                self.changed_library.set(Some(next.library));
            }
        }
        latest
    }

    /// `query`, or the newest query that came since; a library change
    /// that came after either gives it the newer library.
    fn newest(&self, mut query: SearchWorkerQuery) -> SearchWorkerQuery {
        while let Ok(next) = self.rx.try_recv() {
            if next.is_library_change() && !query.is_library_change() {
                query.library = next.library;
            } else {
                query = next;
            }
        }
        query
    }

    /// The change that came during the search before, if any.
    fn take_library_change(&self) -> Option<SearchWorkerQuery> {
        self.changed_library
            .take()
            .map(SearchWorkerQuery::library_change)
    }
}

impl SearchWorkerQuery {
    /// The bridge's message that the library changed: no query.
    pub(super) fn library_change(library: Arc<LibrarySnapshot>) -> Self {
        Self {
            limits: [0; 3],
            seq: 0,
            query: String::new(),
            library,
        }
    }

    fn is_library_change(&self) -> bool {
        self.seq == 0 && self.query.is_empty()
    }
}

/// The query whose results the UI shows, to search again when the library
/// changes: the last one asked, unless it was empty.
struct OpenSearch {
    seq: u32,
    query: String,
    limits: [u32; 3],
}

/// Global search's side of the worker: the index of the library, and the
/// open query.
#[derive(Default)]
struct GlobalSearch {
    prepared_cache: SearchWorkerPreparedCache,
    open: Option<OpenSearch>,
}

impl GlobalSearch {
    /// Answers `query`, or for a library change prepares the index of the
    /// new library and searches the open query again in it, as a refresh
    /// of its rows. `None` when there is nothing to answer.
    fn handle(
        &mut self,
        query: &SearchWorkerQuery,
        queries: &SearchQueries<'_>,
    ) -> Option<SearchBuildOutcome> {
        if !query.is_library_change() {
            self.open = (!split_search_terms(&query.query).is_empty()).then(|| OpenSearch {
                seq: query.seq,
                query: query.query.clone(),
                limits: query.limits,
            });
            return Some(build_search_results_frame(
                query,
                &mut self.prepared_cache,
                queries,
            ));
        }
        let Some(open) = &self.open else {
            // An interactive query that stops the preparation keeps what
            // was prepared.
            return self
                .prepared_cache
                .prepared_for(&query.library, || queries.latest())
                .err()
                .map(SearchBuildOutcome::Cancelled);
        };
        let again = SearchWorkerQuery {
            limits: open.limits,
            seq: open.seq,
            query: open.query.clone(),
            library: Arc::clone(&query.library),
        };
        Some(
            match build_search_results_frame(&again, &mut self.prepared_cache, queries) {
                SearchBuildOutcome::Frame(frame) => {
                    SearchBuildOutcome::Frame(BridgeSearchResultsFrame {
                        refresh: true,
                        ..frame
                    })
                }
                cancelled @ SearchBuildOutcome::Cancelled(_) => cancelled,
            },
        )
    }
}

/// The search worker: global search's queries, and Find in Queue's, which
/// shares global search's index of the library. A query of one never
/// cancels a search of the other; each waits for the search running.
pub(super) fn run_search_worker(
    query_rx: &Receiver<SearchWorkerQuery>,
    results_tx: &Sender<BridgeSearchResultsFrame>,
    queue_rx: &Receiver<QueueSearchJob>,
    queue_results_tx: &Sender<QueueSearchFrame>,
) {
    let queries = SearchQueries::new(query_rx);
    let mut global = GlobalSearch::default();
    let mut queue_cache = QueueSearchCache::default();
    let profile_search = search_profile_enabled();
    let mut queue_rx = queue_rx.clone();
    // A library query to run next: one that cancelled the search before,
    // or a library change that came during it.
    let mut next_query: Option<SearchWorkerQuery> = None;
    loop {
        let query = match next_query.take().or_else(|| queries.take_library_change()) {
            Some(query) => query,
            None => match wait_for_search(query_rx, &mut queue_rx) {
                SearchWorkerWake::Library(query) => query,
                SearchWorkerWake::Queue(job) => {
                    let frame = run_queue_search(
                        job,
                        &mut global.prepared_cache,
                        &mut queue_cache,
                        &queue_rx,
                    );
                    let _ = queue_results_tx.send(frame);
                    continue;
                }
                SearchWorkerWake::Closed => break,
            },
        };
        let query = queries.newest(query);

        #[allow(unused_variables)]
        let query_started = Instant::now();
        match global.handle(&query, &queries) {
            None => {}
            Some(SearchBuildOutcome::Frame(frame)) => {
                if profile_search {
                    profile_eprintln!(
                        "[search-worker] seq={} refresh={} chars={} tracks={} rows={} elapsed_ms={}",
                        frame.seq,
                        frame.refresh,
                        query.query.chars().count(),
                        query.library.tracks.len(),
                        frame.rows.len(),
                        query_started.elapsed().as_millis()
                    );
                }
                let _ = results_tx.send(frame);
            }
            Some(SearchBuildOutcome::Cancelled(next)) => {
                if profile_search {
                    profile_eprintln!(
                        "[search-worker] cancel seq={} -> {} elapsed_ms={}",
                        query.seq,
                        next.seq,
                        query_started.elapsed().as_millis()
                    );
                }
                next_query = Some(next);
            }
        }
    }
}

/// Wait for a query of either search. Closed once global search's channel
/// is; a closed queue channel is no longer listened to.
fn wait_for_search(
    query_rx: &Receiver<SearchWorkerQuery>,
    queue_rx: &mut Receiver<QueueSearchJob>,
) -> SearchWorkerWake {
    loop {
        crossbeam_channel::select! {
            recv(query_rx) -> query => {
                return query.map_or(SearchWorkerWake::Closed, SearchWorkerWake::Library);
            }
            recv(queue_rx) -> job => match job {
                Ok(job) => return SearchWorkerWake::Queue(job),
                Err(_) => *queue_rx = crossbeam_channel::never(),
            },
        }
    }
}

/// Search the queue for `job`, or for the newest job that replaced it
/// while it ran.
fn run_queue_search(
    mut job: QueueSearchJob,
    prepared_cache: &mut SearchWorkerPreparedCache,
    queue_cache: &mut QueueSearchCache,
    queue_rx: &Receiver<QueueSearchJob>,
) -> QueueSearchFrame {
    loop {
        if let Some(newer) = newer_job(queue_rx) {
            job = newer;
        }
        // Global search's index of the library, prepared once per library
        // for both searches; a query of global search waits for it.
        let prepared = if job.query.is_empty() || job.library.tracks.is_empty() {
            None
        } else {
            prepared_cache.prepared_for(&job.library, || None).ok()
        };
        match search_queue(&job, prepared.as_deref(), queue_cache, queue_rx) {
            Ok(frame) => return frame,
            Err(newer) => job = newer,
        }
    }
}

pub(super) fn process_search_results(frame: BridgeSearchResultsFrame, state: &mut BridgeState) {
    state.pending_search_results = Some(frame);
}

pub(super) fn drain_search_results(
    search_rx: &Receiver<BridgeSearchResultsFrame>,
    state: &mut BridgeState,
) {
    let mut latest = None;
    while let Ok(frame) = search_rx.try_recv() {
        latest = Some(frame);
    }

    if let Some(frame) = latest {
        process_search_results(frame, state);
    }
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use crate::library::LibraryRoot;

    fn p(path: &str) -> PathBuf {
        PathBuf::from(path)
    }

    fn library_root(path: &Path) -> LibraryRoot {
        LibraryRoot {
            path: path.to_path_buf(),
            name: String::new(),
        }
    }

    fn library_track(
        path: &str,
        root: &Path,
        artist: &str,
        album: &str,
        year: Option<i32>,
        track_no: Option<u32>,
    ) -> crate::library::LibraryTrack {
        crate::library::LibraryTrack {
            search_tags: crate::library::SearchTags::default(),
            path: p(path),
            root_path: root.to_path_buf(),
            title: String::new(),
            artist: artist.to_string(),
            album: album.to_string(),
            cover_path: String::new(),
            cover_stamp: 0,
            cover_read_at: crate::library::CoverReadAt::default(),
            genre: String::new(),
            year,
            track_no,
            duration_secs: None,
        }
    }

    #[test]
    fn disc_section_detection_accepts_common_main_disc_names() {
        assert!(is_main_album_disc_section("CD1"));
        assert!(is_main_album_disc_section("CD 2"));
        assert!(is_main_album_disc_section("disc-03"));
        assert!(is_main_album_disc_section("Disk 4 (bonus)"));
        assert!(is_main_album_disc_section("DVD1"));
        assert!(is_main_album_disc_section("DVD 2"));
        assert!(!is_main_album_disc_section("Live"));
        assert!(!is_main_album_disc_section("discography"));
    }

    #[test]
    fn prepare_search_library_counts_main_album_tracks_with_cd_sections() {
        let root = p("/music");
        let snapshot = LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: crate::library::shared_tracks(vec![
                crate::library::LibraryTrack {
                    search_tags: crate::library::SearchTags::default(),
                    path: p("/music/Artist/Album/01 - Intro.flac"),
                    root_path: root.clone(),
                    title: "Intro".to_string(),
                    artist: "Artist".to_string(),
                    album: "Album".to_string(),
                    cover_path: String::new(),
                    cover_stamp: 0,
                    cover_read_at: crate::library::CoverReadAt::default(),
                    genre: String::new(),
                    year: Some(2020),
                    track_no: Some(1),
                    duration_secs: Some(100.0),
                },
                crate::library::LibraryTrack {
                    search_tags: crate::library::SearchTags::default(),
                    path: p("/music/Artist/Album/CD1/02 - Song.flac"),
                    root_path: root.clone(),
                    title: "Song".to_string(),
                    artist: "Artist".to_string(),
                    album: "Album".to_string(),
                    cover_path: String::new(),
                    cover_stamp: 0,
                    cover_read_at: crate::library::CoverReadAt::default(),
                    genre: String::new(),
                    year: Some(2020),
                    track_no: Some(2),
                    duration_secs: Some(120.0),
                },
                crate::library::LibraryTrack {
                    search_tags: crate::library::SearchTags::default(),
                    path: p("/music/Artist/Album/Bonus/03 - Extra.flac"),
                    root_path: root.clone(),
                    title: "Extra".to_string(),
                    artist: "Artist".to_string(),
                    album: "Album".to_string(),
                    cover_path: String::new(),
                    cover_stamp: 0,
                    cover_read_at: crate::library::CoverReadAt::default(),
                    genre: String::new(),
                    year: Some(2020),
                    track_no: Some(3),
                    duration_secs: Some(80.0),
                },
            ]),
            ..LibrarySnapshot::default()
        };

        let prepared = prepare_search_library(&snapshot);
        let album_key = "album|/music|Artist|Album".to_string();
        let inv = prepared
            .album_inventory
            .get(&album_key)
            .expect("album inventory present");
        assert_eq!(inv.main_track_count, 2);
        assert!(inv.has_main_duration);
        assert!((inv.main_total_length - 220.0).abs() < 0.01);
    }

    #[test]
    fn prepared_search_cancels_when_newer_query_arrives() {
        let root = p("/music");
        let snapshot = LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: crate::library::shared_tracks(vec![crate::library::LibraryTrack {
                search_tags: crate::library::SearchTags::default(),
                path: p("/music/Artist/Album/01 - Song.flac"),
                root_path: root,
                title: "Song".to_string(),
                artist: "Artist".to_string(),
                album: "Album".to_string(),
                cover_path: String::new(),
                cover_stamp: 0,
                cover_read_at: crate::library::CoverReadAt::default(),
                genre: String::new(),
                year: Some(2020),
                track_no: Some(1),
                duration_secs: Some(60.0),
            }]),
            ..LibrarySnapshot::default()
        };
        let prepared = prepare_search_library(&snapshot);
        let (tx, rx) = crossbeam_channel::unbounded::<SearchWorkerQuery>();
        tx.send(SearchWorkerQuery {
            limits: [0; 3],
            seq: 99,
            query: "new".to_string(),
            library: Arc::new(snapshot),
        })
        .expect("queue newer search");

        match search_tracks_prepared(
            "song",
            &prepared,
            &[library_root(&p("/music"))],
            10,
            &SearchQueries::new(&rx),
        ) {
            PreparedSearchOutcome::Cancelled(next) => assert_eq!(next.seq, 99),
            PreparedSearchOutcome::Hits(_) => panic!("expected cancellation"),
        }
    }

    #[test]
    fn prepared_cache_reuses_same_search_revision_across_snapshot_arcs() {
        let root = p("/music");
        let library = LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: crate::library::shared_tracks(vec![library_track(
                "/music/Artist/Album/01 - Song.flac",
                &root,
                "Artist",
                "Album",
                Some(2020),
                Some(1),
            )]),
            search_revision: 7,
        };
        let first = Arc::new(library.clone());
        let second = Arc::new(library);

        let mut cache = SearchWorkerPreparedCache::default();
        let prepared_first = cache.prepared_for(&first, || None).expect("prepared");
        let prepared_second = cache.prepared_for(&second, || None).expect("prepared");

        assert!(Arc::ptr_eq(&prepared_first, &prepared_second));
    }

    #[test]
    fn prepared_cache_rebuilds_when_search_revision_changes() {
        let root = p("/music");
        let library = LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: crate::library::shared_tracks(vec![library_track(
                "/music/Artist/Album/01 - Song.flac",
                &root,
                "Artist",
                "Album",
                Some(2020),
                Some(1),
            )]),
            search_revision: 7,
        };
        let first = Arc::new(library.clone());
        let second = Arc::new(LibrarySnapshot {
            search_revision: 8,
            ..library
        });

        let mut cache = SearchWorkerPreparedCache::default();
        let prepared_first = cache.prepared_for(&first, || None).expect("prepared");
        let prepared_second = cache.prepared_for(&second, || None).expect("prepared");

        assert!(!Arc::ptr_eq(&prepared_first, &prepared_second));
    }

    fn many_tracks(root: &Path, count: usize) -> Vec<crate::library::LibraryTrack> {
        (0..count)
            .map(|index| {
                library_track(
                    &format!("/music/Artist {}/Album/{index:04} - Song.flac", index % 20),
                    root,
                    &format!("Artist {}", index % 20),
                    "Album",
                    Some(2020),
                    Some(1),
                )
            })
            .collect()
    }

    fn titles_found(
        cache: &mut SearchWorkerPreparedCache,
        library: &Arc<LibrarySnapshot>,
        query: &str,
    ) -> usize {
        let (_query_tx, query_rx) = crossbeam_channel::unbounded();
        let prepared = cache.prepared_for(library, || None).expect("prepared");
        match search_tracks_prepared(
            query,
            &prepared,
            &library.roots,
            100,
            &SearchQueries::new(&query_rx),
        ) {
            PreparedSearchOutcome::Hits(buckets) => buckets.track_rows.len(),
            PreparedSearchOutcome::Cancelled(_) => panic!("not cancelled"),
        }
    }

    #[test]
    fn a_changed_library_prepares_only_its_changed_tracks_for_search() {
        let root = p("/music");
        let mut library = LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: crate::library::shared_tracks(many_tracks(&root, 3_000)),
            search_revision: 1,
        };
        let first = Arc::new(library.clone());
        let mut cache = SearchWorkerPreparedCache::default();
        assert_eq!(titles_found(&mut cache, &first, "nocturne"), 0);
        assert_eq!(cache.tracks_prepared, 3_000);

        // A scan's change: one track edited, one added.
        let mut edited = (*library.tracks[5]).clone();
        edited.title = "Nocturne".to_string();
        library.tracks[5] = Arc::new(edited);
        let mut added = (*library.tracks[6]).clone();
        added.path = p("/music/Artist 6/Album/added.flac");
        added.title = "Nocturne, added".to_string();
        library.tracks.push(Arc::new(added));
        library.search_revision = 2;
        let second = Arc::new(library);

        assert_eq!(titles_found(&mut cache, &second, "nocturne"), 2);
        assert_eq!(cache.tracks_prepared, 3_002, "only the two changed tracks");
        // Searching the first library again finds what it had.
        assert_eq!(titles_found(&mut cache, &first, "nocturne"), 0);
    }

    #[test]
    fn a_newer_query_stops_preparing_the_index_and_keeps_its_progress() {
        let root = p("/music");
        let library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&root)],
            tracks: crate::library::shared_tracks(many_tracks(&root, 5_000)),
            search_revision: 1,
        });
        let mut newer = Some(SearchWorkerQuery {
            limits: [0; 3],
            seq: 9,
            query: "newer".to_string(),
            library: Arc::clone(&library),
        });
        let mut cache = SearchWorkerPreparedCache::default();
        let mut polls = 0;

        let stopped = cache.prepared_for(&library, || {
            polls += 1;
            if polls == 2 {
                newer.take()
            } else {
                None
            }
        });

        let next = stopped.expect_err("a newer query stops the preparation");
        assert_eq!(next.seq, 9);
        let prepared_before = cache.tracks_prepared;
        assert!(prepared_before < 5_000, "{prepared_before}");
        cache.prepared_for(&library, || None).expect("prepared");
        assert_eq!(cache.tracks_prepared, 5_000, "nothing was prepared twice");
    }

    fn artwork_track(title: &str, file: &str, stamp: u64) -> LibraryTrack {
        let mut track = fixture_track(title, "Artist", "Album", file);
        track.cover_path = format!("/covers/{title}.jpg");
        track.cover_stamp = stamp;
        track
    }

    #[test]
    fn search_artwork_keeps_bonus_and_disc_covers_separate_in_either_order() {
        let disc = artwork_track("Main", "CD1/01", 11);
        let bonus = artwork_track("Extra", "Bonus/01", 22);
        let covers = [vec![bonus.clone(), disc.clone()], vec![disc, bonus]].map(|tracks| {
            fixture_search("artist:Artist", tracks, 20)
                .into_iter()
                .filter(|row| row.row_type != BridgeSearchResultRowType::Artist)
                .map(|row| (row.label, row.cover_path, row.cover_stamp))
                .collect::<Vec<_>>()
        });
        let expected = vec![
            ("Album".to_string(), "/covers/Main.jpg".to_string(), 11),
            ("Main".to_string(), "/covers/Main.jpg".to_string(), 11),
            ("Extra".to_string(), "/covers/Extra.jpg".to_string(), 22),
        ];
        assert_eq!(covers, [expected.clone(), expected]);
    }

    #[test]
    fn search_artwork_uses_the_full_album_even_when_only_one_track_matches() {
        let mut second = artwork_track("Later", "CD2/01", 22);
        second.genre = "Rock".into();
        let first = artwork_track("First", "CD1/01", 11);
        let direct = artwork_track("Intro", "01", 33);
        let mut bonus = artwork_track("Extra", "Bonus/01", 44);
        bonus.genre = "Jazz".into();
        let rows = fixture_search("genre:Jazz", vec![second.clone(), bonus.clone()], 20);
        assert_eq!(rows.len(), 1);
        assert_eq!(track_labels(&rows), ["Extra"]);
        assert_eq!(
            (rows[0].cover_path.as_str(), rows[0].cover_stamp),
            ("/covers/Extra.jpg", 44)
        );

        let album_cover = |tracks| {
            let rows = fixture_search("genre:Rock", tracks, 20);
            assert_eq!(track_labels(&rows), ["Later"]);
            let album = rows
                .into_iter()
                .find(|row| row.row_type == BridgeSearchResultRowType::Album)
                .unwrap();
            (album.cover_path, album.cover_stamp)
        };
        assert_eq!(
            album_cover(vec![second.clone(), first.clone()]),
            (first.cover_path.clone(), 11)
        );
        assert_eq!(
            album_cover(vec![second.clone(), first, direct.clone()]),
            (direct.cover_path, 33)
        );
        // The tree groups all descendants of CD1 together. The first
        // covered track in library order wins, regardless of subfolder.
        let live = artwork_track("Live", "CD1/Live/01", 55);
        let other = artwork_track("Other", "CD1/Archive/01", 66);
        let expected = (live.cover_path.clone(), live.cover_stamp);
        assert_eq!(
            album_cover(vec![second.clone(), live.clone(), other]),
            expected
        );
        second.cover_path.clear();
        assert_eq!(
            album_cover(vec![bonus.clone(), second.clone(), live]),
            expected
        );
        let rows = fixture_search("artist:Artist", vec![bonus, second], 20);
        let empty = rows
            .iter()
            .filter(|row| row.label == "Album" || row.label == "Later")
            .map(|row| (row.cover_path.as_str(), row.cover_stamp))
            .collect::<Vec<_>>();
        assert_eq!(empty, [("", 0), ("", 22)]);
    }

    #[test]
    fn search_artwork_follows_the_native_path_when_the_stored_root_is_missing() {
        use std::os::unix::ffi::OsStrExt;
        let mut track = artwork_track("Main", "CD1/01", 11);
        track.root_path.clear();
        track.path = PathBuf::from(std::ffi::OsStr::from_bytes(
            b"/music/Artist/Alb\xffm/CD1/01.flac",
        ));
        let rows = fixture_search("album:Album", vec![track], 20);
        let album = rows
            .iter()
            .find(|row| row.row_type == BridgeSearchResultRowType::Album)
            .unwrap();
        assert_eq!(
            (album.cover_path.as_str(), album.cover_stamp),
            ("/covers/Main.jpg", 11)
        );
    }

    #[test]
    fn normalize_for_search_strips_diacritics() {
        assert_eq!(normalize_for_search("Jórunn"), "jorunn");
        assert_eq!(normalize_for_search("Björt"), "bjort");
        assert_eq!(normalize_for_search("Vetur Ljós"), "vetur ljos");
        assert_eq!(normalize_for_search("Ásvald"), "asvald");
        assert_eq!(normalize_for_search("café"), "cafe");
        assert_eq!(normalize_for_search("naïve"), "naive");
        // Plain ASCII unchanged
        assert_eq!(normalize_for_search("Plain Harbor"), "plain harbor");
    }

    #[test]
    fn letters_without_a_decomposition_match_their_base_letters() {
        assert_eq!(normalize_for_search("Øyvind"), "oyvind");
        assert_eq!(normalize_for_search("Ærø"), "aero");
        assert_eq!(normalize_for_search("Weiß"), "weiss");
        assert_eq!(normalize_for_search("Łódź"), "lodz");
        let tracks = vec![
            fixture_track("Kjærlighet", "Øyvind Fjellmark", "Weiß", "01"),
            fixture_track("Other", "Szron Wiatr", "Łódź o Świcie", "02"),
        ];
        for (query, title) in [
            ("oyvind", "Kjærlighet"),
            ("kjaerlighet", "Kjærlighet"),
            ("weiss", "Kjærlighet"),
            ("lodz", "Other"),
        ] {
            let rows = fixture_search(query, tracks.clone(), 20);
            let titles: Vec<_> = rows
                .iter()
                .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
                .map(|row| row.label.as_str())
                .collect();
            assert_eq!(titles, [title], "query {query}");
        }
    }

    #[test]
    fn paths_match_within_their_root() {
        let root = p("/home/listener/Music/flac");
        let track = |artist: &str, file: &str| crate::library::LibraryTrack {
            path: root.join(artist).join("Album").join(format!("{file}.mp3")),
            root_path: root.clone(),
            title: file.into(),
            artist: artist.into(),
            album: "Album".into(),
            ..crate::library::LibraryTrack::default()
        };
        let library = LibrarySnapshot {
            roots: vec![LibraryRoot {
                path: root.clone(),
                name: "Main".into(),
            }],
            tracks: crate::library::shared_tracks(vec![
                track("Artist", "one"),
                track("Artist", "two"),
                track("Flac Fans", "three"),
                track("Other", "home movies"),
            ]),
            ..LibrarySnapshot::default()
        };
        let prepared = prepare_search_library(&library);
        let (_tx, rx) = crossbeam_channel::unbounded();
        let tracks_for = |query: &str| -> Vec<String> {
            let PreparedSearchOutcome::Hits(buckets) = search_tracks_prepared(
                query,
                &prepared,
                &library.roots,
                20,
                &SearchQueries::new(&rx),
            ) else {
                panic!("unexpected cancellation")
            };
            let mut paths: Vec<_> = buckets
                .track_rows
                .iter()
                .map(|row| row.track_path.clone())
                .collect();
            paths.sort();
            paths
        };
        // The folders that hold the root, and the root's own folder, are
        // not part of any track's path.
        for query in ["listener", "music", "path:listener"] {
            assert!(tracks_for(query).is_empty(), "query {query}");
        }
        assert_eq!(
            tracks_for("flac"),
            [root.join("Flac Fans/Album/three.mp3").to_string_lossy()]
        );
        assert_eq!(
            tracks_for("home"),
            [root.join("Other/Album/home movies.mp3").to_string_lossy()]
        );
        assert_eq!(tracks_for("path:album/two").len(), 1);
        // The root's name still matches its tracks.
        assert_eq!(tracks_for("main").len(), 4);
    }

    #[test]
    fn query_terms_match_text_accent_insensitive() {
        let terms = split_search_terms("jorunn");
        assert!(query_terms_match_text(&terms, "Jórunn"));
        assert!(query_terms_match_text(&terms, "Jórunn & Alva"));

        let terms2 = split_search_terms("jórunn");
        assert!(query_terms_match_text(&terms2, "Jórunn"));
        assert!(query_terms_match_text(&terms2, "Jorunn"));

        let terms3 = split_search_terms("vetur ljos");
        assert!(query_terms_match_text(&terms3, "Vetur Ljós"));
    }
    fn fixture_track(
        title: &str,
        artist: &str,
        album: &str,
        file: &str,
    ) -> crate::library::LibraryTrack {
        crate::library::LibraryTrack {
            search_tags: crate::library::SearchTags::default(),
            path: p(&format!("/music/{artist}/{album}/{file}.flac")),
            root_path: p("/music"),
            title: title.into(),
            artist: artist.into(),
            album: album.into(),
            ..crate::library::LibraryTrack::default()
        }
    }

    fn fixture_search(
        query: &str,
        tracks: Vec<crate::library::LibraryTrack>,
        limit: usize,
    ) -> Vec<BridgeSearchResultRow> {
        let library = LibrarySnapshot {
            roots: vec![library_root(&p("/music"))],
            tracks: crate::library::shared_tracks(tracks),
            ..LibrarySnapshot::default()
        };
        let prepared = prepare_search_library(&library);
        let (_tx, rx) = crossbeam_channel::unbounded();
        let PreparedSearchOutcome::Hits(buckets) = search_tracks_prepared(
            query,
            &prepared,
            &library.roots,
            limit,
            &SearchQueries::new(&rx),
        ) else {
            panic!("unexpected cancellation")
        };
        finalize_search_rows(
            &prepared,
            &SearchResultLimits {
                artist: limit,
                album: limit,
                track: limit,
            },
            buckets.artist_groups,
            buckets.album_groups,
            &buckets.album_hit_stats,
            buckets.track_rows,
        )
    }

    fn track_labels(rows: &[BridgeSearchResultRow]) -> Vec<&str> {
        rows.iter()
            .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
            .map(|row| row.label.as_str())
            .collect()
    }

    #[test]
    fn tracks_that_match_through_their_album_keep_the_album_order() {
        let numbered = |title: &str, artist: &str, album: &str, file: &str, number| {
            let mut track = fixture_track(title, artist, album, file);
            track.track_no = number;
            track
        };
        let raw_section = |title, number| {
            use std::os::unix::ffi::OsStrExt;
            let mut track = numbered(title, "Nella Vire", "Quiet Orchard", "x", Some(number));
            track.path = track
                .path
                .with_file_name(std::ffi::OsStr::from_bytes(b"\xff"))
                .join(format!("{number}.flac"));
            track
        };
        // Their titles A–Z are not their album order. The tree plays the
        // album folder's own tracks, then each disc by name; in each, the
        // tagged tracks by number, then those whose file name starts with
        // a number by it, then the others by path.
        let tracks = vec![
            numbered("Ember Gate", "Nella Vire", "Quiet Orchard", "CD2/hum", None),
            numbered(
                "Copper Bell",
                "Nella Vire",
                "Quiet Orchard",
                "CD2/b",
                Some(2),
            ),
            numbered(
                "Amber Road",
                "Nella Vire",
                "Quiet Orchard",
                "CD2/a",
                Some(1),
            ),
            // A guest's track, tagged for a deluxe edition: still the album's.
            {
                let mut track = numbered(
                    "Marble Steps",
                    "Nella Vire",
                    "Quiet Orchard",
                    "CD1/b",
                    Some(2),
                );
                track.artist = "Arlo Fenn".into();
                track.album = "Quiet Orchard (Deluxe)".into();
                track
            },
            numbered(
                "Zephyr Lane",
                "Nella Vire",
                "Quiet Orchard",
                "CD1/a",
                Some(1),
            ),
            numbered(
                "Dune Echo",
                "Nella Vire",
                "Quiet Orchard",
                // In a folder of its disc, which the tree plays with it.
                "CD1/x/03 dune",
                None,
            ),
            numbered(
                "Wren Song",
                "Nella Vire",
                "Quiet Orchard",
                "prelude",
                Some(1),
            ),
            // Lookalike sections stay together even when their track numbers overlap.
            raw_section("Raw One", 1),
            raw_section("Raw Two", 2),
            numbered("Twin One", "Nella Vire", "Quiet Orchard", "�/1", Some(1)),
            numbered("Twin Two", "Nella Vire", "Quiet Orchard", "�/2", Some(2)),
            // Another album that matches as well ranks the same: its tracks
            // follow as a run of their own, in its order.
            numbered(
                "Birch Hollow",
                "Osk Tamm",
                "Quiet Orchard Sessions",
                "a",
                Some(2),
            ),
            numbered(
                "Ash Tide",
                "Osk Tamm",
                "Quiet Orchard Sessions",
                "b",
                Some(3),
            ),
            numbered(
                "Moss Field",
                "Osk Tamm",
                "Quiet Orchard Sessions",
                "c",
                Some(1),
            ),
        ];
        let album_order = [
            "Wren Song",
            "Zephyr Lane",
            "Marble Steps",
            "Dune Echo",
            "Amber Road",
            "Copper Bell",
            "Ember Gate",
            "Raw One",
            "Raw Two",
            "Twin One",
            "Twin Two",
            "Moss Field",
            "Birch Hollow",
            "Ash Tide",
        ];
        assert_eq!(
            track_labels(&fixture_search("quiet orchard", tracks.clone(), 20)),
            album_order
        );
        // A limit keeps the first tracks of the album, not the first titles.
        assert_eq!(
            track_labels(&fixture_search("quiet orchard", tracks, 3)),
            album_order[..3]
        );
    }

    #[test]
    fn artist_album_counts_use_full_inventory_and_distinct_root_groups() {
        let mut tracks = vec![
            fixture_track("Intro", "Example", "First", "01"),
            fixture_track("Song", "Example", "First", "CD1/02"),
            fixture_track("Extra", "Example", "First", "Bonus/03"),
            fixture_track("Song", "Example", "Second", "01"),
            fixture_track("Song", "Other", "Third", "01"),
        ];
        let mut copy = fixture_track("Song", "Example", "First", "01");
        copy.root_path = p("/surround");
        copy.path = p("/surround/Example/First/01.flac");
        tracks.push(copy);
        let library = LibrarySnapshot {
            roots: vec![library_root(&p("/music")), library_root(&p("/surround"))],
            tracks: crate::library::shared_tracks(tracks),
            ..LibrarySnapshot::default()
        };
        let prepared = prepare_search_library(&library);
        assert_eq!(prepared.artist_album_counts["artist|/music|Example"], 2);
        assert_eq!(prepared.artist_album_counts["artist|/surround|Example"], 1);
        assert_eq!(prepared.artist_album_counts["artist|/music|Other"], 1);

        // Artist-only searches and limited result lists still report all albums.
        for query in ["example", "example type:artist"] {
            let tracks = library
                .tracks
                .iter()
                .filter(|track| track.root_path == p("/music"))
                .map(|track| (**track).clone())
                .collect();
            let rows = fixture_search(query, tracks, 1);
            let artist = rows
                .iter()
                .find(|row| row.row_type == BridgeSearchResultRowType::Artist)
                .expect("matching artist");
            assert_eq!(artist.count, 2);
            assert_eq!(artist.length_seconds, None);
        }
    }

    #[test]
    fn exact_title_beats_repeated_metadata_and_prefix_matches() {
        let rows = fixture_search(
            "blue",
            vec![
                fixture_track("Intro", "Blue", "Blue", "01"),
                fixture_track("Blue Skies", "Example", "Songs", "02"),
                fixture_track(
                    "Blue",
                    "The Example Ensemble",
                    "Collected Songs of the Northern Landscape",
                    "03",
                ),
            ],
            20,
        );
        let titles: Vec<_> = rows
            .iter()
            .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
            .map(|row| row.label.as_str())
            .collect();
        assert_eq!(titles, ["Blue", "Blue Skies", "Intro"]);
    }

    #[test]
    fn exact_title_with_year_beats_partial_titles_with_year_in_album_names() {
        let mut tracks = vec![
            fixture_track(
                "Intro/Kindle",
                "Juniper Engine",
                "Ash:Echo (Oslo 1997)",
                "01",
            ),
            fixture_track("Kindle II", "Juniper Engine", "Tides Turn: 1991-1997", "02"),
            fixture_track("Kindle", "Juniper Engine", "Pale Harbor", "03"),
            fixture_track("Kindle", "Juniper Engine", "Unkindliness", "04"),
            fixture_track("Drifting", "Juniper Engine", "Kindle", "05"),
        ];
        for (track, year) in tracks.iter_mut().zip([2020, 2002, 1997, 1997, 1996]) {
            track.year = Some(year);
        }
        for query in ["1997 kindle", "kindle 1997"] {
            let rows = fixture_search(query, tracks.clone(), 20);
            let matches: Vec<_> = rows
                .iter()
                .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
                .map(|row| (row.label.as_str(), row.album.as_str()))
                .collect();
            assert_eq!(
                matches,
                [
                    ("Kindle", "Pale Harbor"),
                    ("Kindle", "Unkindliness"),
                    ("Kindle II", "Tides Turn: 1991-1997"),
                    ("Intro/Kindle", "Ash:Echo (Oslo 1997)"),
                ],
                "unexpected ranking for {query}"
            );
            assert!(!rows
                .iter()
                .any(|row| row.row_type == BridgeSearchResultRowType::Album));
        }
        let rows = fixture_search("1996 kindle", tracks, 20);
        let album = rows
            .iter()
            .find(|row| row.row_type == BridgeSearchResultRowType::Album)
            .expect("Kindle album");
        let track = rows
            .iter()
            .find(|row| row.row_type == BridgeSearchResultRowType::Track)
            .expect("Drifting track");
        assert_eq!(album.label, "Kindle");
        assert!(album.score < track.score);
    }

    #[test]
    fn mixed_metadata_preserves_name_quality_without_promoting_comment_or_path_matches() {
        let mut exact = fixture_track("Blue", "Example", "Songs", "01");
        exact.genre = "Jazz".into();
        let mut prefix = fixture_track("Blue Skies", "Example", "Songs", "02");
        prefix.genre = "Jazz".into();
        let mut comment = fixture_track("Blue", "Example", "Other", "03");
        comment.search_tags.insert("comment", ["jazz"]);
        let mut comment_prefix = fixture_track("Blue Skies", "Example", "Other", "04");
        comment_prefix.search_tags.insert("comment", ["jazz"]);
        let mut comment_only = fixture_track("Another Song", "Example", "Other", "05");
        comment_only.search_tags.insert("comment", ["blue jazz"]);
        let path = fixture_track("Blue", "Example", "Other", "jazz");
        let rows = fixture_search(
            "jazz blue",
            vec![path, comment_only, comment_prefix, comment, prefix, exact],
            20,
        );
        let matches: Vec<_> = rows
            .iter()
            .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
            .collect();
        assert_eq!(matches[0].label, "Blue");
        assert_eq!(matches[0].genre, "Jazz");
        assert_eq!(matches[1].label, "Blue Skies");
        assert!(matches[2].match_detail.contains("Comment: jazz"));
        assert_eq!(matches[3].label, "Blue Skies");
        assert_eq!(matches[4].label, "Another Song");
        assert!(matches[5].track_path.contains("jazz.flac"));
        for pair in matches.windows(2) {
            assert!(pair[0].score < pair[1].score);
        }
    }

    #[test]
    fn complete_name_words_beat_incidental_album_words() {
        let rows = fixture_search(
            "you lose",
            vec![
                fixture_track(
                    "Lose",
                    "Glacier Owl Jr.",
                    "You're Drifting All Over Town",
                    "01",
                ),
                fixture_track("You Lose!", "Rosalind Cove", "Velvet Orbit", "02"),
                fixture_track("Where You and I", "Maybe", "Closer to the Ridge", "03"),
            ],
            20,
        );
        let tracks: Vec<_> = rows
            .iter()
            .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
            .collect();
        assert_eq!(tracks.len(), 3);
        assert_eq!(tracks[0].label, "You Lose!");
        assert!(tracks[0].score < tracks[1].score);
    }

    #[test]
    fn word_boundaries_and_original_spelling_rank_before_folded_substrings() {
        let tracks = vec![
            fixture_track("Alabama", "Example", "Songs", "01"),
            fixture_track("Ala purje palaa", "Example", "Songs", "02"),
            fixture_track("Älä purje palaa", "Rauta9", "Songs", "03"),
            fixture_track("Purslane", "Wolf of Rain", "As the Harbors Freeze", "04"),
        ];
        for query in ["älä", "älä pu", "a\u{308}la\u{308} pu"] {
            let rows = fixture_search(query, tracks.clone(), 20);
            let matches: Vec<_> = rows
                .iter()
                .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
                .collect();
            assert_eq!(matches[0].label, "Älä purje palaa", "query {query}");
            assert!(matches[0].score < matches[1].score);
        }
        let rows = fixture_search("ala", tracks, 20);
        let matches: Vec<_> = rows
            .iter()
            .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
            .collect();
        assert_eq!(matches[0].label, "Ala purje palaa");
        assert_eq!(matches[1].label, "Älä purje palaa");
        assert_eq!(matches[2].label, "Alabama");
    }

    #[test]
    fn typographic_apostrophes_and_dashes_match_and_rank_as_their_plain_forms() {
        let tracks = vec![
            fixture_track("Stop", "Night Owls", "Live \u{2013} 1995", "01"),
            fixture_track(
                "Don\u{2019}t Stop Me Now",
                "Night Owls",
                "Live \u{2013} 1995",
                "02",
            ),
            fixture_track(
                "Don\u{2019}t Stop",
                "Night Owls",
                "Live \u{2013} 1995",
                "03",
            ),
            fixture_track("Rock 'n' Roll", "Night Owls", "Studio \u{2014} Takes", "01"),
        ];
        let tracks_found = |query: &str| -> Vec<String> {
            fixture_search(query, tracks.clone(), 20)
                .into_iter()
                .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
                .map(|row| row.label)
                .collect()
        };
        // A straight apostrophe in the query finds the curly one in the tags,
        // and the name that is the whole query ranks first.
        assert_eq!(
            tracks_found("don't stop"),
            ["Don\u{2019}t Stop", "Don\u{2019}t Stop Me Now"]
        );
        // And curly quotes in the query find straight ones in the tags.
        assert_eq!(tracks_found("rock \u{2018}n\u{2019}"), ["Rock 'n' Roll"]);
        // The hyphen and dash family matches `-`, as albums too.
        let rows = fixture_search("live - 1995", tracks.clone(), 20);
        assert_eq!(rows[0].row_type, BridgeSearchResultRowType::Album);
        assert_eq!(rows[0].label, "Live \u{2013} 1995");
        assert_eq!(tracks_found("studio \u{2010} takes"), ["Rock 'n' Roll"]);
    }

    #[test]
    fn a_search_that_finds_nothing_suggests_a_correction_that_finds_something() {
        let library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&p("/music"))],
            tracks: crate::library::shared_tracks(vec![
                fixture_track(
                    "Morning Tide Field",
                    "The Quiet Meridian",
                    "Small Hours",
                    "01",
                ),
                fixture_track("Lantern Signal", "The Quiet Meridian", "Small Hours", "02"),
                fixture_track("Afterglow", "Lumen Drift", "Afterimage", "01"),
                fixture_track("Don\u{2019}t Wait", "Lumen Drift", "Afterimage", "02"),
            ]),
            ..LibrarySnapshot::default()
        });
        let (_tx, rx) = crossbeam_channel::unbounded();
        let mut cache = SearchWorkerPreparedCache::default();
        let mut search = |query: &str| {
            let SearchBuildOutcome::Frame(frame) = build_search_results_frame(
                &SearchWorkerQuery {
                    seq: 1,
                    query: query.into(),
                    library: Arc::clone(&library),
                    limits: [0; 3],
                },
                &mut cache,
                &SearchQueries::new(&rx),
            ) else {
                panic!("unexpected cancellation")
            };
            frame
        };
        let frame = search("merdian");
        assert!(frame.rows.is_empty());
        assert_eq!(frame.suggestion, "meridian");
        // Results: no suggestion.
        let frame = search("meridian");
        assert!(!frame.rows.is_empty());
        assert_eq!(frame.suggestion, "");
        // Each word is known, but not together; no word to correct.
        assert_eq!(search("lantern afterglow").suggestion, "");
        // The corrected query would still find nothing.
        assert_eq!(search("merdian afterglow").suggestion, "");
        assert_eq!(search("zzzzzzzz").suggestion, "");
        assert_eq!(
            search("merdian type:album").suggestion,
            "meridian type:album"
        );
        // A suggestion is offered only if searching it shows results, with
        // its type filters: "lantern" is a title, not an artist.
        assert_eq!(search("lantrn type:artist").suggestion, "");
        assert_eq!(search("lantrn type:track").suggestion, "lantern type:track");
        // "afterglow" is a track's title: no album shows for it.
        assert_eq!(search("afterglw type:album").suggestion, "");
        assert_eq!(
            search("afterimge type:album").suggestion,
            "afterimage type:album"
        );
        // A word with an apostrophe keeps it, curly in the tags or not.
        assert_eq!(search("don't wiat").suggestion, "don't wait");
        assert_eq!(search("merdian type:podcast").suggestion, "");
        assert_eq!(search("merdian type:album type:track").suggestion, "");
        // Whatever is suggested shows results when it is searched.
        for query in [
            "lantrn",
            "lantrn type:artist",
            "lantrn type:album",
            "lantrn type:track",
            "merdian type:artist",
            "merdian type:album",
            "merdian type:track",
            "afterglw type:artist",
            "afterglw type:album",
            "afterglw type:track",
            "lumen drft type:album",
            "afterimge type:track",
        ] {
            let suggestion = search(query).suggestion;
            if !suggestion.is_empty() {
                assert!(
                    !search(&suggestion).rows.is_empty(),
                    "{query} suggests {suggestion}, which shows nothing"
                );
            }
        }
    }

    #[test]
    fn a_suggestion_stops_for_a_newer_query() {
        let tracks: Vec<_> = (0..3000)
            .map(|i| fixture_track(&format!("Song {i}"), "Artist", "Album", &format!("{i:04}")))
            .collect();
        let library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&p("/music"))],
            tracks: crate::library::shared_tracks(tracks),
            ..LibrarySnapshot::default()
        });
        let (tx, rx) = crossbeam_channel::unbounded();
        let mut cache = SearchWorkerPreparedCache::default();
        let query = |seq: u32, query: &str| SearchWorkerQuery {
            seq,
            query: query.into(),
            library: Arc::clone(&library),
            limits: [0; 3],
        };
        let prepared = cache.prepared_for(&library, || None).expect("prepared");
        tx.send(query(3, "song 1")).expect("send");
        let next = search_suggestion("sonx", &prepared, &library.roots, &SearchQueries::new(&rx))
            .expect_err("stops for the newer query");
        assert_eq!(next.seq, 3);
        // What was left half made is not kept: the next suggestion is whole.
        assert!(prepared.vocabulary.get().is_none());
        assert_eq!(
            search_suggestion("sonx", &prepared, &library.roots, &SearchQueries::new(&rx))
                .expect("whole"),
            "song"
        );
        assert!(prepared.vocabulary.get().is_some());
    }

    #[test]
    fn type_filters_and_root_context_preserve_album_relevance_and_totals() {
        let library = Arc::new(LibrarySnapshot {
            roots: vec![LibraryRoot {
                path: p("/music"),
                name: "Surround".into(),
            }],
            tracks: crate::library::shared_tracks(vec![
                fixture_track("Somnambulate", "Juniper Engine", "Somnambulate", "01"),
                fixture_track(
                    "Somnambulate",
                    "Juniper Engine",
                    "Song of a Quiet Planet",
                    "02",
                ),
                fixture_track("Orbit", "Juniper Engine", "Somnambulate", "03"),
            ]),
            ..LibrarySnapshot::default()
        });
        let (_tx, rx) = crossbeam_channel::unbounded();
        let mut cache = SearchWorkerPreparedCache::default();
        for (query, totals) in [
            ("somnambulat surround", [0, 1, 3]),
            ("somnambulat surround type:album", [0, 1, 0]),
            ("type:track somnambulat surround", [0, 0, 3]),
            ("type:artist juniper surround", [1, 0, 0]),
            ("type:album", [0, 2, 0]),
            ("type:podcast", [0, 0, 0]),
            ("type:album type:track", [0, 0, 0]),
            ("type:", [0, 0, 0]),
        ] {
            let SearchBuildOutcome::Frame(frame) = build_search_results_frame(
                &SearchWorkerQuery {
                    seq: 1,
                    query: query.into(),
                    library: Arc::clone(&library),
                    limits: [20; 3],
                },
                &mut cache,
                &SearchQueries::new(&rx),
            ) else {
                panic!("unexpected cancellation")
            };
            assert_eq!(frame.totals, totals, "query {query}");
            if query == "somnambulat surround" {
                let album = frame
                    .rows
                    .iter()
                    .find(|row| row.row_type == BridgeSearchResultRowType::Album)
                    .expect("album");
                let title = frame
                    .rows
                    .iter()
                    .find(|row| {
                        row.row_type == BridgeSearchResultRowType::Track
                            && row.label == "Somnambulate"
                    })
                    .expect("track");
                assert_eq!(album.score, title.score);
                assert!(album.score < 2.0);
            }
            assert!(frame
                .rows
                .iter()
                .all(|row| !row.match_detail.contains("Path: surround")));
        }
    }

    #[test]
    fn lyric_matches_return_tracks_without_promoting_the_parent_album() {
        let mut track = fixture_track("Song", "Artist", "From the North", "01");
        track.search_tags.insert("lyrics", ["you lose"]);
        for query in ["you lose", "lyrics:lose"] {
            let rows = fixture_search(query, vec![track.clone()], 20);
            assert_eq!(rows.len(), 1);
            assert_eq!(rows[0].row_type, BridgeSearchResultRowType::Track);
            assert!(rows[0].match_detail.contains("Lyrics:"));
        }
        assert!(fixture_search("type:album you lose", vec![track.clone()], 20).is_empty());
        let rows = fixture_search("type:album album:north lyrics:lose", vec![track], 20);
        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].row_type, BridgeSearchResultRowType::Album);
    }

    #[test]
    fn substring_and_path_matches_survive_other_prefix_matches() {
        let rows = fixture_search(
            "light",
            vec![
                fixture_track("Moonlight", "Example", "Night", "01"),
                fixture_track("Light Years", "Another", "Day", "02"),
                fixture_track("Instrumental", "Third", "Songs", "light-recording"),
            ],
            20,
        );
        let titles: Vec<_> = rows
            .iter()
            .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
            .map(|row| row.label.as_str())
            .collect();
        assert_eq!(titles, ["Light Years", "Moonlight", "Instrumental"]);
    }

    #[test]
    fn all_terms_can_match_across_accented_metadata() {
        let mut track = fixture_track("Draumur", "Vetur Ljós", "Ágætur dagur", "01");
        track.genre = "Post-rock".into();
        let rows = fixture_search("VETUR agætur rock", vec![track.clone()], 20);
        assert_eq!(
            rows.iter()
                .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
                .count(),
            1
        );
        assert!(fixture_search("vetur missing", vec![track], 20).is_empty());
    }

    #[test]
    fn groups_are_ranked_by_name_before_track_truncation() {
        let mut tracks: Vec<_> = (0..300)
            .map(|i| {
                fixture_track(
                    "Blue",
                    "Blue Orchestra",
                    "Blue Collection",
                    &format!("{i:03}"),
                )
            })
            .collect();
        tracks.push(fixture_track("Intro", "Blue", "Blue", "01"));
        let rows = fixture_search("blue", tracks, 1);
        assert_eq!(rows.len(), 3);
        assert_eq!(rows[0].row_type, BridgeSearchResultRowType::Artist);
        assert_eq!(rows[0].label, "Blue");
        assert_eq!(rows[1].row_type, BridgeSearchResultRowType::Album);
        assert_eq!(rows[1].label, "Blue");
        assert_eq!(rows[1].count, 1);
    }

    #[test]
    fn equal_title_matches_use_title_before_album_order_and_path() {
        let rows = fixture_search(
            "lantern",
            vec![
                fixture_track("Lantern Zulu", "Artist", "Album", "01"),
                fixture_track("Lantern Alpha", "Artist", "Album", "99"),
                fixture_track("Lantern Bay", "Other", "Second", "01"),
            ],
            2,
        );
        assert_eq!(track_labels(&rows), ["Lantern Alpha", "Lantern Bay"]);

        // A match in a later title tag is still a title match, even
        // though only the match detail shows it.
        let mut tracks = vec![
            fixture_track("Zulu", "Artist", "Album", "01"),
            fixture_track("Alpha", "Artist", "Album", "02"),
        ];
        for track in &mut tracks {
            track
                .search_tags
                .insert("title", [&track.title, "Paper Lantern"]);
        }
        let rows = fixture_search(r#"title:"paper lantern""#, tracks, 2);
        assert_eq!(track_labels(&rows), ["Alpha", "Zulu"]);
        assert!(rows
            .iter()
            .all(|row| row.match_detail == "Title: paper lantern"));
    }
    #[test]
    fn totals_count_all_matches_and_expansion_retrieves_more_rows() {
        let library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&p("/music"))],
            tracks: (0..65)
                .map(|i| {
                    fixture_track(
                        &format!("Song {i:03}"),
                        "Artist",
                        "Album",
                        &format!("{i:03}"),
                    )
                })
                .map(std::sync::Arc::new)
                .collect(),
            ..LibrarySnapshot::default()
        });
        let (_tx, rx) = crossbeam_channel::unbounded();
        let mut cache = SearchWorkerPreparedCache::default();
        for (limit, expected) in [(0, 20), (40, 40), (80, 65)] {
            let SearchBuildOutcome::Frame(frame) = build_search_results_frame(
                &SearchWorkerQuery {
                    seq: 1,
                    query: "song".into(),
                    library: Arc::clone(&library),
                    limits: [0, 0, limit],
                },
                &mut cache,
                &SearchQueries::new(&rx),
            ) else {
                panic!("unexpected cancellation")
            };
            assert_eq!(frame.totals, [0, 0, 65]);
            assert_eq!(frame.rows.len(), expected);
        }
    }
    #[test]
    fn expanding_one_type_keeps_the_others_at_their_budgets() {
        let library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&p("/music"))],
            tracks: (0..60)
                .map(|i| {
                    fixture_track(
                        &format!("Cobalt Song {i:02}"),
                        &format!("Cobalt Artist {i:02}"),
                        &format!("Cobalt Album {i:02}"),
                        &format!("{i:02}"),
                    )
                })
                .map(std::sync::Arc::new)
                .collect(),
            ..LibrarySnapshot::default()
        });
        let (_tx, rx) = crossbeam_channel::unbounded();
        let mut cache = SearchWorkerPreparedCache::default();
        let budgets = search_result_limits("cobalt");
        let mut shown = |limits| {
            let SearchBuildOutcome::Frame(frame) = build_search_results_frame(
                &SearchWorkerQuery {
                    seq: 1,
                    query: "cobalt".into(),
                    library: Arc::clone(&library),
                    limits,
                },
                &mut cache,
                &SearchQueries::new(&rx),
            ) else {
                panic!("unexpected cancellation")
            };
            assert_eq!(frame.totals, [60, 60, 60]);
            [
                BridgeSearchResultRowType::Artist,
                BridgeSearchResultRowType::Album,
                BridgeSearchResultRowType::Track,
            ]
            .map(|kind| frame.rows.iter().filter(|row| row.row_type == kind).count())
        };
        // Show all tracks, then albums: the albums expand, the tracks stay
        // expanded, and the artists keep their limit (#1043).
        assert_eq!(shown([0, 0, 60]), [budgets.artist, budgets.album, 60]);
        assert_eq!(shown([0, 60, 0]), [budgets.artist, 60, budgets.track]);
        assert_eq!(shown([0, 60, 60]), [budgets.artist, 60, 60]);
        // A limit below the default keeps the default.
        assert_eq!(
            shown([1, 1, 1]),
            [budgets.artist, budgets.album, budgets.track]
        );
    }

    #[test]
    fn quoted_phrases_stay_within_one_scanned_value_in_library_and_external_queue() {
        let root = crate::paths::test_root().join("search-phrases");
        let folder = root.join("Ensemble/Concert");
        std::fs::create_dir_all(&folder).expect("fixture folder");
        let path = folder.join("01.flac");
        crate::tag_write::write_test_flac(
            &path,
            &[
                ("TITLE", "Blue Skies"),
                ("ARTIST", "First Singer"),
                ("ARTIST", "Second Guest"),
            ],
        );
        let scanned = crate::library::read_track_info(&path);
        std::fs::remove_dir_all(&root).expect("clean up fixture");
        assert_eq!(scanned.title, "Blue Skies");
        assert_eq!(
            scanned.search_tags.values("title").collect::<Vec<_>>(),
            ["Blue Skies"]
        );
        assert_eq!(
            scanned.search_tags.values("artist").collect::<Vec<_>>(),
            ["First Singer", "Second Guest"]
        );
        let library = Arc::new(LibrarySnapshot::new(
            vec![library_root(&root)],
            vec![LibraryTrack {
                path: path.clone(),
                root_path: root,
                title: scanned.title.clone(),
                artist: scanned.artist.clone(),
                search_tags: scanned.search_tags.clone(),
                ..LibraryTrack::default()
            }],
        ));
        let mut job = QueueSearchJob {
            seq: 1,
            revision: 1,
            query: String::new(),
            paths: Arc::from([path.clone()]),
            details: Arc::new(HashMap::from([(path, scanned)])),
            library: Arc::default(),
        };
        let mut cache = SearchWorkerPreparedCache::default();
        let mut queue_cache = QueueSearchCache::default();
        let (_tx, jobs) = crossbeam_channel::unbounded();
        for (query, expected) in [
            (r#"title:"blue skies""#, 1),
            (r#"title:"skies blue""#, 0),
            (r#""skies blue""#, 0),
            (r#"artist:"second guest""#, 1),
            (r#"artist:"singer second""#, 0),
            ("artist:first artist:second", 1),
            ("skies first second", 1),
        ] {
            job.query = query.into();
            let queue = search_queue(&job, None, &mut queue_cache, &jobs).expect("no newer job");
            let tracks = titles_found(&mut cache, &library, query);
            assert_eq!([tracks, queue.rows.len()], [expected; 2], "{query}");
        }
    }

    #[test]
    fn searches_extended_tags_filters_and_phrases_with_match_details() {
        let mut track = fixture_track("Blue Skies", "Soloist", "Concert", "01");
        track.year = Some(1997);
        track.track_no = Some(1);
        track.search_tags = crate::library::SearchTags::from([
            (
                "albumartist".into(),
                vec!["London Symphony Orchestra".into()],
            ),
            (
                "artist".into(),
                vec!["Guest Singer".into(), "Second Singer".into()],
            ),
            ("genre".into(), vec!["Classical".into(), "Choral".into()]),
            ("composer".into(), vec!["Jean Sibelius".into()]),
            ("conductor".into(), vec!["Esa-Pekka Salonen".into()]),
            ("performer".into(), vec!["Helsinki Choir".into()]),
            ("label".into(), vec!["Example Records".into()]),
            ("comment".into(), vec!["Anniversary remaster".into()]),
            ("lyrics".into(), vec!["The silver moon is rising".into()]),
            ("date".into(), vec!["1997-05-12".into()]),
            ("disc".into(), vec!["2".into()]),
        ]);
        for query in [
            r#"albumartist:"london symphony" year:1997"#,
            "second singer",
            "genre:choral",
            "composer:sibelius",
            "conductor:salonen",
            "performer:helsinki",
            "label:records",
            "comment:remaster",
            r#"lyrics:"silver moon""#,
            "date:1997-05",
            "track:1 disc:2",
            r#""blue skies""#,
            "root:music",
        ] {
            let rows = fixture_search(query, vec![track.clone()], 20);
            assert!(
                rows.iter()
                    .any(|row| row.row_type == BridgeSearchResultRowType::Track),
                "missing {query}"
            );
        }
        for query in [
            "year:199",
            "track:10",
            "disc:1",
            "artist:sibelius",
            r#""skies blue""#,
        ] {
            assert!(
                fixture_search(query, vec![track.clone()], 20).is_empty(),
                "unexpected {query}"
            );
        }
        let rows = fixture_search("comment:remaster", vec![track], 20);
        assert!(rows
            .iter()
            .any(|row| row.row_type == BridgeSearchResultRowType::Album));
        assert!(rows
            .iter()
            .all(|row| row.match_detail.contains("Comment: remaster")));
    }

    #[test]
    fn album_metadata_matches_only_tracks_in_the_main_album_queue() {
        for (section, expect_album) in [("Bonus", false), ("CD1", true)] {
            let main = fixture_track("Intro", "Artist", "Album", "01");
            let mut extra = fixture_track("Extra", "Artist", "Album", "02");
            extra.path = p(&format!("/music/Artist/Album/{section}/02.flac"));
            extra
                .search_tags
                .insert("comment", ["Anniversary remaster"]);
            let rows = fixture_search("comment:remaster", vec![main, extra], 20);
            assert!(rows.iter().any(|row| {
                row.row_type == BridgeSearchResultRowType::Track && row.label == "Extra"
            }));
            assert_eq!(
                rows.iter()
                    .any(|row| row.row_type == BridgeSearchResultRowType::Album),
                expect_album,
                "unexpected album match from {section}"
            );
        }
    }

    #[test]
    fn long_comments_and_lyrics_cannot_outrank_title_matches() {
        let mut comment = fixture_track("Intro", "A", "A", "01");
        comment
            .search_tags
            .insert("comment", ["blue ".repeat(1000)]);
        let mut lyrics = fixture_track("Another Song", "B", "B", "01");
        lyrics.search_tags.insert("lyrics", ["blue ".repeat(1000)]);
        let rows = fixture_search(
            "blue",
            vec![comment, lyrics, fixture_track("Blue", "C", "C", "01")],
            20,
        );
        let first_track = rows
            .iter()
            .find(|row| row.row_type == BridgeSearchResultRowType::Track)
            .expect("track");
        assert_eq!(first_track.label, "Blue");
    }
    #[test]
    fn word_prefixes_rank_before_infix_substrings() {
        let rows = fixture_search(
            "light",
            vec![
                fixture_track("Moonlight", "Artist", "Album", "01"),
                fixture_track("Years of Light", "Artist", "Album", "02"),
            ],
            20,
        );
        let titles: Vec<_> = rows
            .iter()
            .filter(|row| row.row_type == BridgeSearchResultRowType::Track)
            .map(|row| row.label.as_str())
            .collect();
        assert_eq!(titles, ["Years of Light", "Moonlight"]);
    }
    #[test]
    fn cache_warmup_does_not_replace_a_queued_query() {
        let library = Arc::new(LibrarySnapshot {
            roots: vec![library_root(&p("/music"))],
            tracks: crate::library::shared_tracks(vec![fixture_track(
                "Blue", "Artist", "Album", "01",
            )]),
            ..LibrarySnapshot::default()
        });
        let (tx, rx) = crossbeam_channel::unbounded();
        let (results_tx, results_rx) = crossbeam_channel::unbounded();
        tx.send(SearchWorkerQuery {
            limits: [0; 3],
            seq: 42,
            query: "blue".into(),
            library: Arc::clone(&library),
        })
        .expect("query");
        tx.send(SearchWorkerQuery {
            limits: [0; 3],
            seq: 0,
            query: String::new(),
            library,
        })
        .expect("warmup");
        drop(tx);
        let (_queue_tx, queue_rx) = crossbeam_channel::unbounded();
        let (queue_results_tx, _queue_results) = crossbeam_channel::unbounded();
        run_search_worker(&rx, &results_tx, &queue_rx, &queue_results_tx);
        let frame = results_rx.try_recv().expect("interactive response");
        assert_eq!(frame.seq, 42);
        assert_eq!(frame.totals[2], 1);
    }

    #[test]
    fn cache_warmup_does_not_cancel_in_progress_search() {
        let library = LibrarySnapshot {
            roots: vec![library_root(&p("/music"))],
            tracks: crate::library::shared_tracks(vec![fixture_track(
                "Blue", "Artist", "Album", "01",
            )]),
            ..LibrarySnapshot::default()
        };
        let prepared = prepare_search_library(&library);
        let (tx, rx) = crossbeam_channel::unbounded();
        tx.send(SearchWorkerQuery {
            limits: [0; 3],
            seq: 0,
            query: String::new(),
            library: Arc::new(library.clone()),
        })
        .expect("warmup");
        let PreparedSearchOutcome::Hits(rows) = search_tracks_prepared(
            "blue",
            &prepared,
            &library.roots,
            20,
            &SearchQueries::new(&rx),
        ) else {
            panic!("warmup cancelled query")
        };
        assert_eq!(rows.track_count, 1);
    }

    fn song_library(titles: impl Fn(usize) -> String, count: usize) -> Arc<LibrarySnapshot> {
        Arc::new(LibrarySnapshot {
            roots: vec![library_root(&p("/music"))],
            tracks: (0..count)
                .map(|i| {
                    Arc::new(fixture_track(
                        &titles(i),
                        "Artist",
                        "Album",
                        &format!("{i:03}"),
                    ))
                })
                .collect(),
            ..LibrarySnapshot::default()
        })
    }

    fn handled_frame(
        global: &mut GlobalSearch,
        query: &SearchWorkerQuery,
    ) -> Option<BridgeSearchResultsFrame> {
        let (_tx, rx) = crossbeam_channel::unbounded();
        global
            .handle(query, &SearchQueries::new(&rx))
            .map(|outcome| match outcome {
                SearchBuildOutcome::Frame(frame) => frame,
                SearchBuildOutcome::Cancelled(_) => panic!("unexpected cancellation"),
            })
    }

    #[test]
    fn a_library_change_searches_the_open_query_again_with_its_limits() {
        let mut global = GlobalSearch::default();
        let library = song_library(|i| format!("Song {i:03}"), 45);
        let query = |seq: u32, text: &str, library: &Arc<LibrarySnapshot>| SearchWorkerQuery {
            limits: [0, 0, 40],
            seq,
            query: text.into(),
            library: Arc::clone(library),
        };
        let frame = handled_frame(&mut global, &query(4, "song", &library)).expect("answer");
        assert!(!frame.refresh);
        assert_eq!((frame.rows.len(), frame.totals[2]), (40, 45));

        // Five songs renamed: the same query, with the same limits, finds
        // what the library now holds.
        let renamed = song_library(
            |i| {
                if i < 5 {
                    format!("Tune {i:03}")
                } else {
                    format!("Song {i:03}")
                }
            },
            45,
        );
        let frame = handled_frame(&mut global, &SearchWorkerQuery::library_change(renamed))
            .expect("the open query searched again");
        assert!(frame.refresh);
        assert_eq!(frame.seq, 4);
        assert_eq!((frame.rows.len(), frame.totals[2]), (40, 40));
        assert_eq!(frame.rows[0].label, "Song 005");

        // Closed: a change only prepares the index.
        let cleared = handled_frame(&mut global, &query(5, "", &library)).expect("answer");
        assert!(cleared.rows.is_empty());
        assert!(handled_frame(&mut global, &SearchWorkerQuery::library_change(library)).is_none());
    }

    #[test]
    fn a_library_change_during_a_search_waits_for_it_and_is_kept() {
        let first = song_library(|i| format!("Song {i}"), 1);
        let second = song_library(|i| format!("Song {i}"), 2);
        let (tx, rx) = crossbeam_channel::unbounded();
        let queries = SearchQueries::new(&rx);
        tx.send(SearchWorkerQuery::library_change(Arc::clone(&first)))
            .expect("change");
        assert!(queries.latest().is_none(), "a change stops no search");
        let kept = queries.take_library_change().expect("kept for after it");
        assert!(Arc::ptr_eq(&kept.library, &first));
        assert!(queries.take_library_change().is_none());

        // A newer query searches the library of a change after it, and
        // makes a change before it moot.
        let query = |seq: u32, library: &Arc<LibrarySnapshot>| SearchWorkerQuery {
            limits: [0; 3],
            seq,
            query: "song".into(),
            library: Arc::clone(library),
        };
        tx.send(SearchWorkerQuery::library_change(Arc::clone(&first)))
            .expect("change");
        tx.send(query(6, &first)).expect("query");
        tx.send(SearchWorkerQuery::library_change(Arc::clone(&second)))
            .expect("change");
        let newer = queries.latest().expect("a newer query");
        assert_eq!(newer.seq, 6);
        assert!(Arc::ptr_eq(&newer.library, &second));
        assert!(queries.take_library_change().is_none());

        // Before a search starts, as well.
        tx.send(SearchWorkerQuery::library_change(Arc::clone(&second)))
            .expect("change");
        let newest = queries.newest(query(7, &first));
        assert_eq!(newest.seq, 7);
        assert!(Arc::ptr_eq(&newest.library, &second));
    }

    /// The normalized fields of `track` as a map of keys to separate values.
    fn fields_as_a_map(
        track: &LibraryTrack,
        roots_by_path: &HashMap<PathBuf, PreparedSearchRoot>,
    ) -> std::collections::BTreeMap<String, Vec<String>> {
        let relative_path = track
            .path
            .strip_prefix(&track.root_path)
            .ok()
            .filter(|relative| {
                !track.root_path.as_os_str().is_empty() && !relative.as_os_str().is_empty()
            })
            .unwrap_or(&track.path);
        let path_n = normalize_for_search(&relative_path.to_string_lossy());
        let mut fields: std::collections::BTreeMap<String, Vec<String>> = track
            .search_tags
            .iter()
            .map(|(key, values)| (key.to_string(), values.map(normalize_for_search).collect()))
            .collect();
        for (key, value) in [
            ("title", normalize_for_search(track.title.trim())),
            ("artist", normalize_for_search(track.artist.trim())),
            ("album", normalize_for_search(track.album.trim())),
            ("genre", normalize_for_search(track.genre.trim())),
            ("path", path_n),
        ] {
            if !value.is_empty() {
                let field = fields.entry(key.into()).or_default();
                if !field.contains(&value) {
                    field.push(value);
                }
            }
        }
        if let Some(year) = track.year {
            fields.insert("year".into(), vec![year.to_string()]);
        }
        if let Some(number) = track.track_no {
            fields.insert("track".into(), vec![number.to_string()]);
        }
        if let Some(root) = roots_by_path.get(&track.root_path) {
            fields.insert("root".into(), vec![normalize_for_search(&root.root_label)]);
        }
        fields
    }

    #[test]
    fn prepared_fields_are_the_normalized_fields_of_the_track_and_its_tags() {
        let roots = vec![LibraryRoot {
            path: p("/music"),
            name: "Main Library".into(),
        }];
        let roots_by_path = roots_by_path_for_search(&roots);
        let mut plain = fixture_track(" Blue  Sky ", "Ártist", "Album", "01 Blue");
        plain.genre = "Post-Rock".into();
        let mut tagged = fixture_track("Song", "Artist", "Album", "02 Song");
        tagged.year = Some(1997);
        tagged.track_no = Some(2);
        tagged.search_tags = crate::library::SearchTags::from([
            // Known keys, repeated values, and keys the track also has.
            ("artist".into(), vec!["Second".into(), "First".into()]),
            ("title".into(), vec!["Sóng (Live)".into()]),
            ("album".into(), vec!["ALBUM".into()]),
            ("comment".into(), vec!["Remaster".into(), String::new()]),
            // Tags with the keys of fields the index sets itself.
            ("year".into(), vec!["1996".into()]),
            ("root".into(), vec!["elsewhere".into()]),
            // Free-form keys, including the case of a known one.
            ("mood".into(), vec!["Calm".into()]),
            ("Title".into(), vec!["Other".into()]),
            (String::new(), vec!["no key".into()]),
        ]);
        let mut outside = fixture_track("Lost", "Artist", "Album", "03 Lost");
        outside.root_path = p("/elsewhere");
        outside.path = p("/elsewhere/03 Lost.flac");
        outside.search_tags = crate::library::SearchTags::from([
            ("year".into(), vec!["2001".into()]),
            ("track".into(), vec!["7".into()]),
        ]);
        let mut rootless = fixture_track("Loose", "", "", "04 Loose");
        rootless.root_path = PathBuf::new();
        for track in [plain, tagged, outside, rootless] {
            let track = Arc::new(track);
            let entry = prepare_search_track(&track, &roots_by_path);
            let expected = fields_as_a_map(&track, &roots_by_path);
            assert_eq!(
                entry.fields.len(),
                expected.values().map(Vec::len).sum::<usize>()
            );
            for (key, values) in &expected {
                assert_eq!(
                    entry.fields.values(key).collect::<Vec<_>>(),
                    *values,
                    "{key}"
                );
            }
            assert!(Arc::ptr_eq(&entry.track, &track));
        }
    }

    /// `count` tracks with the tags a typical library has.
    fn typical_tracks(count: usize) -> Vec<Arc<LibraryTrack>> {
        (0..count)
            .map(|index| {
                let artist = format!("Artist {}", index % 50);
                let album = format!("Album {}", index % 200);
                let title = format!("Song {index}");
                let mut tags = vec![
                    ("album".to_string(), vec![album.clone()]),
                    ("albumartist".to_string(), vec![artist.clone()]),
                    ("artist".to_string(), vec![artist.clone()]),
                    ("date".to_string(), vec![(1970 + index % 50).to_string()]),
                    ("disc".to_string(), vec!["1".to_string()]),
                    ("genre".to_string(), vec!["Rock".to_string()]),
                    ("title".to_string(), vec![title.clone()]),
                ];
                if index % 4 == 0 {
                    tags.push(("comment".to_string(), vec!["Remastered 2011".to_string()]));
                }
                Arc::new(LibraryTrack {
                    search_tags: crate::library::SearchTags::from(
                        tags.into_iter()
                            .collect::<std::collections::BTreeMap<_, _>>(),
                    ),
                    path: p(&format!(
                        "/music/{artist}/{album}/{:02} {title}.flac",
                        index % 12
                    )),
                    root_path: p("/music"),
                    cover_path: format!("/music/{artist}/{album}/cover.jpg"),
                    genre: "Rock".into(),
                    year: Some(1970 + i32::try_from(index % 50).expect("year")),
                    track_no: Some(u32::try_from(index % 12).expect("track")),
                    duration_secs: Some(200.0),
                    title,
                    artist,
                    album,
                    ..LibraryTrack::default()
                })
            })
            .collect()
    }

    /// What `build` returns, with the bytes and allocations it holds on the
    /// heap.
    fn held<T>(build: impl FnOnce() -> T) -> (T, isize, isize) {
        let (bytes, allocations) = (
            crate::test_alloc::live_bytes(),
            crate::test_alloc::live_allocations(),
        );
        let value = build();
        (
            value,
            crate::test_alloc::live_bytes() - bytes,
            crate::test_alloc::live_allocations() - allocations,
        )
    }

    /// The index entry as it was before the index kept its fields compactly
    /// and shared the track's details: a copy of the details with a map of
    /// fields, in an `Arc` of its own.
    type EntryAsBefore = Arc<(
        Arc<(
            (PathBuf, PathBuf, String, String, String, String, String),
            (u64, Option<i32>, Option<u32>, Option<f32>),
            std::collections::BTreeMap<String, String>,
        )>,
        Option<AlbumMembership>,
    )>;

    #[test]
    fn tags_and_index_entries_hold_a_fraction_of_the_heap_of_maps_and_copies() {
        const TRACKS: usize = 2_000;
        let tracks = typical_tracks(TRACKS);
        let roots_by_path = roots_by_path_for_search(&[library_root(&p("/music"))]);

        let (maps, map_bytes, map_allocations) = held(|| {
            tracks
                .iter()
                .map(|track| {
                    track
                        .search_tags
                        .iter()
                        .map(|(key, values)| (key.to_string(), values.map(String::from).collect()))
                        .collect::<std::collections::BTreeMap<String, Vec<String>>>()
                })
                .collect::<Vec<_>>()
        });
        let (tags, tag_bytes, tag_allocations) = held(|| {
            tracks
                .iter()
                .map(|track| track.search_tags.clone())
                .collect::<Vec<_>>()
        });
        assert!(tags
            .iter()
            .zip(&maps)
            .all(|(tags, map)| *tags == map.clone().into()));
        let tag_heap: usize = tags
            .iter()
            .map(crate::library::SearchTags::heap_bytes)
            .sum();
        let tag_inline = TRACKS * std::mem::size_of::<crate::library::SearchTags>();
        assert_eq!(
            usize::try_from(tag_bytes).expect("bytes"),
            tag_heap + tag_inline
        );

        let (entries, entry_bytes, entry_allocations) = held(|| {
            tracks
                .iter()
                .map(|track| Arc::new(prepare_search_track(track, &roots_by_path)))
                .collect::<Vec<_>>()
        });
        let (before, before_bytes, before_allocations) = held(|| {
            entries
                .iter()
                .map(|entry| {
                    let track = &entry.track;
                    let fields = entry
                        .fields
                        .iter()
                        .map(|(key, value)| (key.to_string(), value.to_string()))
                        .collect();
                    Arc::new((
                        Arc::new((
                            (
                                track.path.clone(),
                                track.root_path.clone(),
                                track.title.trim().to_string(),
                                track.artist.trim().to_string(),
                                track.album.trim().to_string(),
                                track.cover_path.clone(),
                                track.genre.trim().to_string(),
                            ),
                            (
                                track.cover_stamp,
                                track.year,
                                track.track_no,
                                track.duration_secs,
                            ),
                            fields,
                        )),
                        entry.album.clone(),
                    ))
                })
                .collect::<Vec<EntryAsBefore>>()
        });
        assert_eq!(before.len(), entries.len());

        eprintln!(
            "{TRACKS} tracks: tags {map_bytes} B in {map_allocations} allocations as maps, \
             {tag_bytes} B in {tag_allocations} compact; index entries {before_bytes} B in \
             {before_allocations} allocations as copies with maps, {entry_bytes} B in \
             {entry_allocations} compact and shared"
        );
        assert!(tag_bytes * 3 < map_bytes, "{tag_bytes} against {map_bytes}");
        assert!(tag_allocations * 5 < map_allocations);
        assert!(
            entry_bytes * 2 < before_bytes,
            "{entry_bytes} against {before_bytes}"
        );
        assert!(entry_allocations * 3 < before_allocations);
    }
}
