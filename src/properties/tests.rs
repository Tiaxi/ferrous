// SPDX-License-Identifier: GPL-3.0-or-later

use std::sync::atomic::{AtomicUsize, Ordering};

use rusqlite::params;

use super::*;
use crate::frontend_bridge::library_tree::{album_row_key, artist_row_key, section_row_key};
use crate::vorbis_comment_scan::fixtures::{
    comment_block, flac, flac_blocks, opus, picture_block, vorbis, PICTURE, VORBIS_COMMENT,
};

/// A folder of its own under the tests' temporary root.
fn test_dir(name: &str) -> PathBuf {
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    let dir = crate::paths::test_root().join(format!(
        "properties-{name}-{}",
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).expect("create test dir");
    dir.canonicalize().expect("canonical test dir")
}

fn write(path: &Path, bytes: &[u8]) -> PathBuf {
    fs::create_dir_all(path.parent().expect("parent")).expect("create folders");
    fs::write(path, bytes).expect("write fixture");
    path.to_path_buf()
}

/// A FLAC file with these Vorbis comments: 1 s of 16-bit stereo at
/// 44.1 kHz, as its stream info says.
fn tagged_flac(path: &Path, comments: &[&[u8]]) -> PathBuf {
    write(path, &flac(&[&comment_block(comments)]))
}

/// An empty library database of the current schema.
fn library() -> Connection {
    let conn = Connection::open_in_memory().expect("db");
    crate::library::init_library_schema(&conn).expect("schema");
    conn
}

fn add_root(conn: &Connection, root: &Path, name: &str, last_scanned_at: Option<i64>) {
    conn.execute(
        "INSERT INTO roots(path, name, added_at, last_scanned_at) VALUES (?1, ?2, 1, ?3)",
        params![root.to_string_lossy(), name, last_scanned_at],
    )
    .expect("root row");
}

/// A library row of `path`, under `root`, with what the summaries read.
fn add_track(
    conn: &Connection,
    root: &Path,
    path: &Path,
    artist: &str,
    year: Option<i32>,
    duration_secs: Option<f64>,
    size_bytes: i64,
) {
    conn.execute(
        "INSERT INTO tracks(path, root_path, title, artist, album, year, duration_secs, \
         mtime_ns, size_bytes, indexed_at) VALUES (?1, ?2, 'T', ?3, 'A', ?4, ?5, 1, ?6, 1)",
        params![
            path.to_string_lossy(),
            root.to_string_lossy(),
            artist,
            year,
            duration_secs,
            size_bytes
        ],
    )
    .expect("track row");
}

fn not_cancelled() -> bool {
    false
}

/// [`super::load_track`] for a caller that waits for it.
fn load_track(path: &Path, conn: Option<&Connection>) -> TrackProperties {
    super::load_track(path, conn, &not_cancelled).expect("not cancelled")
}

#[cfg(feature = "gst")]
#[test]
fn audio_formats_have_consistent_library_and_player_details() {
    let dir = test_dir("audio-formats");
    for &(name, bytes) in crate::audio_fixtures::TONES {
        let path = write(&dir.join(name), bytes);
        let indexed = crate::library::read_track_info(&path);
        let player = crate::metadata::load_metadata_for_path(&path);
        let properties = load_track(&path, None);
        assert!(properties.failure.is_none(), "{name}: {properties:?}");
        assert_eq!(properties.format, player.format_label, "{name}");
        let rate = if name == "tone.wv" { 8000 } else { 16000 };
        assert_eq!(properties.sample_rate_hz, Some(rate), "{name}");
        assert_eq!(player.sample_rate_hz, Some(rate), "{name}");
        assert_eq!(properties.channels, Some(1), "{name}");
        assert!(indexed.duration_secs.is_some_and(|s| s > 0.0), "{name}");
        assert_eq!(
            properties.duration_secs.map(|s| s as f32),
            indexed.duration_secs,
            "{name}"
        );
        if name == "float.aif" {
            assert_eq!(properties.bit_depth, Some(32));
        }
        if matches!(name, "tone.aiff" | "tone.wma" | "tone.mka" | "tone.m4b") {
            assert_eq!(indexed.title, "Signal", "{name}");
            assert_eq!(indexed.artist, "Ensemble", "{name}");
            assert_eq!(indexed.album, "Suite", "{name}");
            assert_eq!(player.title, indexed.title, "{name}");
            assert_eq!(properties.tags.artist, indexed.artist, "{name}");
            assert_eq!(properties.tags.album, indexed.album, "{name}");
        }
    }
}

fn request(items: Vec<PropertiesItem>) -> PropertiesRequest {
    PropertiesRequest { items }
}

fn track_item(path: &Path) -> PropertiesItem {
    PropertiesItem::Track {
        path: path.to_string_lossy().into_owned(),
    }
}

fn row(key: String) -> PropertiesItem {
    PropertiesItem::Row { key }
}

/// The summary `items` get from `conn`.
fn set_of(conn: &Connection, items: Vec<PropertiesItem>) -> SetProperties {
    match load_set(&request(items).items, conn, &not_cancelled) {
        Ok(set) => set,
        Err(error) => panic!("no summary: {error:?}"),
    }
}

fn close(actual: Option<f64>, expected: f64) -> bool {
    actual.is_some_and(|value| (value - expected).abs() < 1e-6)
}

#[test]
fn a_track_shows_its_tags_and_its_files_technical_details() {
    let dir = test_dir("tags");
    let path = tagged_flac(
        &dir.join("03 - Song.flac"),
        &[
            b"TITLE=Song",
            b"ARTIST=Someone",
            b"ALBUM=Record",
            b"ALBUMARTIST=Band",
            b"GENRE=Jazz",
            b"COMPOSER=Writer",
            b"COMMENT=A note",
            b"DATE=2001-05-02",
            b"TRACKNUMBER=3",
            b"TRACKTOTAL=9",
            b"DISCNUMBER=1",
            b"DISCTOTAL=2",
        ],
    );

    let track = load_track(&path, Some(&library()));

    assert_eq!(track.failure, None);
    assert_eq!(track.file_name, "03 - Song.flac");
    assert_eq!(track.folder, dir.to_string_lossy());
    assert_eq!(
        track.size_bytes,
        Some(fs::metadata(&path).expect("stat").len())
    );
    assert!(track.modified_secs.is_some_and(|secs| secs > 0));
    assert_eq!(track.format, "FLAC");
    assert_eq!(track.sample_rate_hz, Some(44_100));
    assert_eq!(track.bit_depth, Some(16));
    assert_eq!(track.channels, Some(2));
    assert!(close(track.duration_secs, 1.0), "{:?}", track.duration_secs);
    assert_eq!(
        track.tags,
        TrackTags {
            title: "Song".into(),
            artist: "Someone".into(),
            album: "Record".into(),
            album_artist: "Band".into(),
            genre: "Jazz".into(),
            composer: "Writer".into(),
            comment: "A note".into(),
            year: Some(2001),
            track_number: Some(3),
            track_total: Some(9),
            disc_number: Some(1),
            disc_total: Some(2),
        }
    );
    assert_eq!(track.replay_gain, ReplayGainValues::default());
    assert_eq!(track.embedded_pictures, 0);
    assert_eq!(track.in_library, Some(false), "outside the library");
    assert_eq!(track.library_folder, None);
}

#[test]
fn replay_gain_comes_from_vorbis_comments() {
    let dir = test_dir("vorbis-gain");
    let path = write(
        &dir.join("gain.ogg"),
        &vorbis(&[
            b"REPLAYGAIN_TRACK_GAIN=-6.50 dB",
            b"REPLAYGAIN_TRACK_PEAK=0.988",
            b"REPLAYGAIN_ALBUM_GAIN=+1.25 dB",
            b"REPLAYGAIN_ALBUM_PEAK=1.000000",
        ]),
    );

    let track = load_track(&path, None);

    assert_eq!(track.failure, None);
    assert_eq!(track.format, "Vorbis");
    assert_eq!(
        track.replay_gain,
        ReplayGainValues {
            track_gain: Some(-6.5),
            track_peak: Some(0.988),
            album_gain: Some(1.25),
            album_peak: Some(1.0),
        }
    );
}

#[test]
fn an_opus_files_r128_gains_take_the_place_of_its_replay_gain_tags() {
    let dir = test_dir("opus-gain");
    let path = write(
        &dir.join("gain.opus"),
        &opus(&[
            // -10 dB to the R128 level is -5 dB to ReplayGain's.
            b"R128_TRACK_GAIN=-2560",
            b"R128_ALBUM_GAIN=256",
            b"REPLAYGAIN_TRACK_GAIN=+3.00 dB",
            b"REPLAYGAIN_TRACK_PEAK=0.5",
        ]),
    );

    let track = load_track(&path, None);

    assert_eq!(track.failure, None);
    assert_eq!(track.format, "Opus");
    assert_eq!(
        track.replay_gain,
        ReplayGainValues {
            track_gain: Some(-5.0),
            track_peak: Some(0.5),
            album_gain: Some(6.0),
            album_peak: None,
        }
    );
}

#[test]
fn a_track_tells_whether_it_has_embedded_art() {
    let dir = test_dir("art");
    let comments = comment_block(&[b"TITLE=Covered"]);
    let picture = picture_block(b"\xff\xd8\xff\xd9");
    let with_art = write(
        &dir.join("art.flac"),
        &flac_blocks(&[(VORBIS_COMMENT, &comments), (PICTURE, &picture)]),
    );
    let without_art = tagged_flac(&dir.join("plain.flac"), &[b"TITLE=Plain"]);

    assert_eq!(load_track(&with_art, None).embedded_pictures, 1);
    assert_eq!(load_track(&without_art, None).embedded_pictures, 0);
}

#[test]
fn a_track_tells_whether_the_library_has_it() {
    let root = test_dir("in-library");
    let inside = tagged_flac(&root.join("Artist/Album/01.flac"), &[b"TITLE=In"]);
    let outside = tagged_flac(&test_dir("outside").join("02.flac"), &[b"TITLE=Out"]);
    let conn = library();
    add_root(&conn, &root, "", None);
    add_track(&conn, &root, &inside, "Artist", None, Some(1.0), 10);

    let track = load_track(&inside, Some(&conn));
    assert_eq!(track.in_library, Some(true));
    assert_eq!(
        track.library_folder.as_deref(),
        Some(&*root.to_string_lossy())
    );

    let track = load_track(&outside, Some(&conn));
    assert_eq!(track.in_library, Some(false));

    // A library that cannot be read leaves it unknown, and says why; the
    // file's details still show.
    let response = load(
        &request(vec![track_item(&outside)]),
        || Err("no database".to_string()),
        &not_cancelled,
    )
    .expect("a response");
    let PropertiesResponse::Track(track) = response else {
        panic!("a track's details");
    };
    assert_eq!(track.in_library, None);
    assert_eq!(track.library_error.as_deref(), Some("no database"));
    assert_eq!(track.tags.title, "Out");
}

#[test]
fn a_file_that_cannot_be_read_says_why() {
    let dir = test_dir("unreadable");
    let garbage = write(&dir.join("broken.flac"), b"not audio at all");

    let missing = load_track(&dir.join("gone.flac"), None);
    assert_eq!(
        missing.failure.as_ref().map(|failure| failure.reason),
        Some("missing")
    );
    assert_eq!(missing.file_name, "gone.flac");
    assert_eq!(missing.size_bytes, None);

    let broken = load_track(&garbage, None);
    let failure = broken.failure.expect("a failure");
    assert_eq!(failure.reason, "unreadable");
    assert!(!failure.detail.is_empty());
    // What could be found without reading it still shows.
    assert_eq!(broken.size_bytes, Some(16));
    assert_eq!(broken.format, "FLAC");

    let folder = load_track(&dir, None);
    assert_eq!(folder.failure.map(|failure| failure.reason), Some("folder"));
}

/// A library folder with two artists, three albums, an album subfolder and
/// a file directly in the folder:
///
/// - `Artist A/Album One`: `01.flac` and `CD2/03.flac`, with album gains,
///   and `02.wav`, at another rate and without one;
/// - `Artist A/Album Two/01.flac`;
/// - `Artist B/Album Three/01.flac`;
/// - `loose.flac`, by its tag's artist.
struct Fixture {
    root: PathBuf,
    conn: Connection,
    album_one: Vec<PathBuf>,
    loose: PathBuf,
}

fn fixture() -> Fixture {
    let root = test_dir("library");
    let gain: &[&[u8]] = &[b"REPLAYGAIN_ALBUM_GAIN=-3.00 dB"];
    let one = tagged_flac(&root.join("Artist A/Album One/01.flac"), gain);
    let two = root.join("Artist A/Album One/02.wav");
    crate::metadata::write_tagged_test_wave(&two, Some("Two"), Some("Artist A"));
    let three = tagged_flac(&root.join("Artist A/Album One/CD2/03.flac"), gain);
    let other = tagged_flac(&root.join("Artist A/Album Two/01.flac"), &[]);
    let third = tagged_flac(&root.join("Artist B/Album Three/01.flac"), &[]);
    let loose = tagged_flac(&root.join("loose.flac"), &[b"ARTIST=Loose"]);

    let conn = library();
    add_root(&conn, &root, "Music", Some(1_000));
    add_track(
        &conn,
        &root,
        &one,
        "Artist A",
        Some(1999),
        Some(100.0),
        1_000,
    );
    add_track(
        &conn,
        &root,
        &two,
        "Artist A",
        Some(2001),
        Some(50.0),
        2_000,
    );
    add_track(&conn, &root, &three, "Artist A", None, None, 3_000);
    add_track(
        &conn,
        &root,
        &other,
        "Artist A",
        Some(2010),
        Some(10.0),
        4_000,
    );
    add_track(&conn, &root, &third, "Artist B", None, Some(20.0), 5_000);
    add_track(&conn, &root, &loose, "Loose", None, Some(5.0), 6_000);
    Fixture {
        root,
        conn,
        album_one: vec![one, two, three],
        loose,
    }
}

impl Fixture {
    fn key(&self) -> String {
        self.root.to_string_lossy().into_owned()
    }
}

#[test]
fn an_album_sums_up_its_tracks_and_the_formats_and_gains_they_mix() {
    let library = fixture();
    let album = album_row_key(&library.key(), "Artist A", "Album One");

    let set = set_of(&library.conn, vec![row(album)]);

    assert_eq!(set.track_count, 3);
    assert_eq!((set.artist_count, set.album_count), (1, 1));
    assert!((set.duration_secs - 150.0).abs() < 1e-6);
    assert_eq!(set.tracks_without_duration, 1);
    assert_eq!(set.size_bytes, 6_000);
    assert_eq!((set.first_year, set.last_year), (Some(1999), Some(2001)));
    assert_eq!(
        set.folders,
        vec![library
            .root
            .join("Artist A/Album One")
            .to_string_lossy()
            .into_owned()]
    );
    assert_eq!(
        set.formats,
        Some(vec![
            FormatCount {
                format: "FLAC".into(),
                sample_rate_hz: Some(44_100),
                bit_depth: Some(16),
                tracks: 2,
            },
            FormatCount {
                format: "WAV".into(),
                sample_rate_hz: Some(1_000),
                bit_depth: Some(16),
                tracks: 1,
            },
        ])
    );
    // The wave file has no album gain.
    assert_eq!(set.tracks_with_album_gain, Some(2));
    assert_eq!(set.unreadable_count, 0);
    assert!(set.roots.is_empty());
    assert_eq!(library.album_one.len(), 3);
}

#[test]
fn an_album_subfolder_sums_up_its_own_tracks() {
    let library = fixture();
    let section = section_row_key(&library.key(), "Artist A", "Album One", "CD2");

    let set = set_of(&library.conn, vec![row(section)]);

    assert_eq!(set.track_count, 1);
    assert_eq!(set.size_bytes, 3_000);
    assert_eq!(set.tracks_with_album_gain, Some(1));
    assert_eq!(
        set.folders,
        vec![library
            .root
            .join("Artist A/Album One/CD2")
            .to_string_lossy()
            .into_owned()]
    );
}

#[test]
fn an_artist_sums_up_its_albums_without_reading_the_files() {
    let library = fixture();
    let artist = artist_row_key(&library.key(), "Artist A");

    let set = set_of(&library.conn, vec![row(artist)]);

    assert_eq!(set.track_count, 4);
    assert_eq!((set.artist_count, set.album_count), (1, 2));
    assert!((set.duration_secs - 160.0).abs() < 1e-6);
    assert_eq!(set.size_bytes, 10_000);
    assert_eq!((set.first_year, set.last_year), (Some(1999), Some(2010)));
    assert_eq!(set.formats, None);
    assert_eq!(set.tracks_with_album_gain, None);
    assert_eq!(
        set.folders,
        vec![library.root.join("Artist A").to_string_lossy().into_owned()]
    );
}

#[test]
fn a_library_folder_and_the_whole_library_sum_up_every_track_and_their_scans() {
    let library = fixture();
    let expected_root = RootScan {
        path: library.key(),
        name: "Music".into(),
        last_scanned_at: Some(1_000),
    };
    // Another folder, never scanned, with no tracks.
    let empty = test_dir("empty-root");
    add_root(&library.conn, &empty, "", None);

    let folder = set_of(&library.conn, vec![row(root_row_key(&library.key()))]);
    assert_eq!(folder.track_count, 6);
    // The loose file's artist is its tag's, as in the tree.
    assert_eq!((folder.artist_count, folder.album_count), (3, 3));
    assert_eq!(folder.size_bytes, 21_000);
    assert_eq!(folder.folders, vec![library.key()]);
    assert_eq!(folder.roots, vec![expected_root.clone()]);
    assert_eq!(folder.formats, None);

    let whole = set_of(&library.conn, vec![PropertiesItem::Library]);
    assert_eq!(whole.track_count, 6);
    assert_eq!((whole.artist_count, whole.album_count), (3, 3));
    assert_eq!(whole.size_bytes, 21_000);
    assert_eq!(whole.folder_count, 2);
    let mut expected = vec![
        expected_root,
        RootScan {
            path: empty.to_string_lossy().into_owned(),
            name: String::new(),
            last_scanned_at: None,
        },
    ];
    expected.sort_by(|a, b| a.path.to_lowercase().cmp(&b.path.to_lowercase()));
    assert_eq!(whole.roots, expected);
}

#[test]
fn several_items_sum_up_their_tracks_once_with_those_outside_the_library() {
    let library = fixture();
    let outside = tagged_flac(&test_dir("selection-outside").join("x.flac"), &[]);
    let album = album_row_key(&library.key(), "Artist B", "Album Three");
    let artist = artist_row_key(&library.key(), "Artist B");

    let set = set_of(
        &library.conn,
        vec![
            row(album),
            // Its album's tracks are counted once.
            row(artist),
            track_item(&library.loose),
            track_item(&outside),
        ],
    );

    assert_eq!(set.track_count, 3);
    assert_eq!(set.outside_library, 1);
    assert_eq!((set.artist_count, set.album_count), (2, 1));
    let outside_size = fs::metadata(&outside).expect("stat").len();
    assert_eq!(set.size_bytes, 5_000 + 6_000 + outside_size);
    // 20 s and 5 s from the library, 1 s from the file's stream info.
    assert!(
        (set.duration_secs - 26.0).abs() < 1e-6,
        "{}",
        set.duration_secs
    );
    assert_eq!(set.formats, None, "not only albums");
}

#[test]
fn an_album_names_the_files_it_cannot_read() {
    let library = fixture();
    let broken = write(
        &library.root.join("Artist B/Album Three/02.flac"),
        b"broken",
    );
    add_track(
        &library.conn,
        &library.root,
        &broken,
        "Artist B",
        None,
        None,
        6,
    );
    let gone = library.root.join("Artist B/Album Three/03.flac");
    add_track(
        &library.conn,
        &library.root,
        &gone,
        "Artist B",
        None,
        None,
        7,
    );
    // A raw stream named only by its extension is not one that was read.
    let raw = write(
        &library.root.join("Artist B/Album Three/04.ac3"),
        b"not a stream",
    );
    add_track(
        &library.conn,
        &library.root,
        &raw,
        "Artist B",
        None,
        None,
        12,
    );
    let album = album_row_key(&library.key(), "Artist B", "Album Three");

    let set = set_of(&library.conn, vec![row(album)]);

    assert_eq!(set.track_count, 4);
    assert_eq!(set.unreadable_count, 3);
    let reasons: Vec<(String, &str)> = set
        .unreadable
        .iter()
        .map(|file| (file.path.clone(), file.failure.reason))
        .collect();
    assert_eq!(
        reasons,
        vec![
            (broken.to_string_lossy().into_owned(), "unreadable"),
            (gone.to_string_lossy().into_owned(), "missing"),
            (raw.to_string_lossy().into_owned(), "unreadable"),
        ]
    );
    // Nor is it when asked about alone.
    let track = load_track(&raw, None);
    assert_eq!(
        track.failure.map(|failure| failure.reason),
        Some("unreadable")
    );
    assert_eq!(set.formats.as_ref().map(Vec::len), Some(1));
}

#[test]
fn a_file_outside_the_library_that_cannot_be_read_is_named_with_its_size() {
    let library = fixture();
    let broken = write(&test_dir("selection-broken").join("y.flac"), b"broken");

    let set = set_of(
        &library.conn,
        vec![track_item(&library.loose), track_item(&broken)],
    );

    assert_eq!(set.track_count, 2);
    assert_eq!(set.outside_library, 1);
    assert_eq!(set.size_bytes, 6_000 + 6);
    assert_eq!(set.tracks_without_duration, 1);
    assert_eq!(set.unreadable_count, 1);
    assert_eq!(set.unreadable[0].path, broken.to_string_lossy());
    assert_eq!(set.unreadable[0].failure.reason, "unreadable");
}

#[test]
fn a_track_request_stops_before_reading_once_its_caller_no_longer_waits() {
    let dir = test_dir("cancelled-track");
    let path = tagged_flac(&dir.join("a.flac"), &[b"TITLE=A"]);
    let opened = std::cell::Cell::new(false);
    let cancelled = || true;
    let result = load(
        &request(vec![track_item(&path)]),
        || {
            opened.set(true);
            Ok(library())
        },
        &cancelled,
    );
    assert_eq!(result.err(), Some(Cancelled));
    assert!(!opened.get(), "the library is not opened");
    // Nor is the file read once the caller stops waiting after the stat.
    assert_eq!(
        super::load_track(&path, None, &cancelled).err(),
        Some(Cancelled)
    );
    // Nor are its tags read again once it stops waiting during the first
    // read, nor its stream probed once it stops waiting while they are: the
    // last check comes right before the probe, for a raw stream too, whose
    // tags are read once.
    let raw = write(&dir.join("b.ac3"), b"not a stream");
    for (path, stop_at) in [(&path, 2), (&path, 3), (&raw, 2)] {
        let checks = std::cell::Cell::new(0);
        let stops = || {
            checks.set(checks.get() + 1);
            checks.get() >= stop_at
        };
        assert_eq!(
            super::load_track(path, None, &stops).err(),
            Some(Cancelled),
            "{} at check {stop_at}",
            path.display()
        );
        assert_eq!(checks.get(), stop_at, "{}", path.display());
    }
}

#[test]
fn a_summary_stops_once_its_caller_no_longer_waits() {
    let library = fixture();
    let cancelled = || true;
    let result = load(
        &request(vec![PropertiesItem::Library]),
        || Ok(library.conn),
        &cancelled,
    );
    assert_eq!(result.err(), Some(Cancelled));
}

#[test]
fn requests_and_responses_have_the_dialogs_shape() {
    let parsed = parse_request(
        br#"{"items":[{"kind":"track","path":"/a.flac"},{"kind":"row","key":"album|/m|A|B"},{"kind":"library"}]}"#,
    )
    .expect("a request");
    assert_eq!(
        parsed.items,
        vec![
            PropertiesItem::Track {
                path: "/a.flac".into()
            },
            PropertiesItem::Row {
                key: "album|/m|A|B".into()
            },
            PropertiesItem::Library,
        ]
    );
    assert!(parse_request(b"{}").is_err());

    let response = serialize_response(&PropertiesResponse::Set(Box::default())).expect("JSON");
    let json: serde_json::Value = serde_json::from_slice(&response).expect("JSON");
    assert_eq!(json["kind"], "set");
    assert_eq!(json["trackCount"], 0);
    let response = serialize_response(&PropertiesResponse::Track(Box::new(load_track(
        Path::new("/nonexistent/properties.flac"),
        None,
    ))))
    .expect("JSON");
    let json: serde_json::Value = serde_json::from_slice(&response).expect("JSON");
    assert_eq!(json["kind"], "track");
    assert_eq!(json["failure"]["reason"], "missing");
    assert!(json["failure"]["detail"].is_string());
}

/// A library folder with a link inside it to an album folder elsewhere,
/// with the album's track in the library under the link's path, as a scan
/// keeps it, and a file of the same name in another folder.
struct LinkedAlbum {
    conn: Connection,
    root: PathBuf,
    /// The track as the library holds it, through the link.
    linked: PathBuf,
    /// The same file by its canonical path, as the queue holds it.
    canonical: PathBuf,
    /// Another file of the same name, outside the library.
    other: PathBuf,
}

fn linked_album() -> LinkedAlbum {
    let base = test_dir("linked");
    // Not audio, so the length shown is the library's.
    let canonical = write(&base.join("elsewhere/Album/01.flac"), b"audio");
    let other = write(&base.join("elsewhere/Other/01.flac"), b"audio");
    let root = base.join("Music");
    fs::create_dir_all(&root).expect("library folder");
    std::os::unix::fs::symlink(canonical.parent().expect("album"), root.join("Album"))
        .expect("link");
    let linked = root.join("Album/01.flac");
    let conn = library();
    add_root(&conn, &root, "", None);
    add_track(&conn, &root, &linked, "Artist", None, Some(42.0), 5);
    LinkedAlbum {
        conn,
        root,
        linked,
        canonical,
        other,
    }
}

#[test]
fn a_track_is_in_the_library_by_either_spelling_of_a_path_through_a_link() {
    let album = linked_album();
    for path in [&album.linked, &album.canonical] {
        let track = load_track(path, Some(&album.conn));
        assert_eq!(track.in_library, Some(true), "{}", path.display());
        assert_eq!(
            track.library_folder.as_deref(),
            Some(&*album.root.to_string_lossy()),
            "{}",
            path.display()
        );
        assert!(close(track.duration_secs, 42.0), "{}", path.display());
        assert_eq!(
            track.path,
            path.to_string_lossy(),
            "the dialog names the path asked about"
        );
    }

    // A file of the same name in another folder is another file.
    let track = load_track(&album.other, Some(&album.conn));
    assert_eq!(track.in_library, Some(false));
    assert_eq!(track.library_folder, None);
}

#[test]
fn a_track_through_a_link_is_counted_once_in_a_selection() {
    let album = linked_album();
    let set = set_of(
        &album.conn,
        vec![
            row(root_row_key(&album.root.to_string_lossy())),
            track_item(&album.canonical),
            track_item(&album.other),
        ],
    );
    assert_eq!(set.track_count, 2);
    assert_eq!(set.outside_library, 1, "only the other file");
}

#[test]
fn finding_a_track_through_a_link_stops_once_its_caller_no_longer_waits() {
    let album = linked_album();
    let asked = std::cell::Cell::new(0);
    // Waits while the path asked about is resolved, then stops before the
    // library's folders are.
    let cancelled = || {
        asked.set(asked.get() + 1);
        asked.get() > 1
    };
    assert_eq!(
        super::load_track(&album.canonical, Some(&album.conn), &cancelled).err(),
        Some(Cancelled)
    );
}
