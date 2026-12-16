// SPDX-License-Identifier: GPL-3.0-or-later

use std::fs;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Instant;

use crossbeam_channel::RecvTimeoutError;
use rusqlite::Connection;

use super::*;
use crate::library::scan::scan_test_hooks::{hold_read, scans_of};
use crate::library::scan::write_test_track;
use crate::library::scan::ScanTuning;
use crate::library::schema::{user_version, SCHEMA_VERSION};
use crate::library::test_fixtures::{build_version_0_library, schema_objects};
use crate::library::LibraryService;

fn root(path: &str) -> PathBuf {
    PathBuf::from(path)
}

fn rescan(path: &str) -> LibraryCommand {
    LibraryCommand::RescanRoot(root(path))
}

fn add(path: &str, name: &str) -> LibraryCommand {
    LibraryCommand::AddRoot {
        path: root(path),
        name: name.to_string(),
    }
}

fn rename(path: &str, name: &str) -> LibraryCommand {
    LibraryCommand::RenameRoot {
        path: root(path),
        name: name.to_string(),
    }
}

fn queued(queue: &CommandQueue) -> (Vec<LibraryCommand>, Vec<LibraryCommand>) {
    (
        queue.priority.iter().cloned().collect(),
        queue.normal.iter().cloned().collect(),
    )
}

#[test]
fn repeated_rescans_of_a_queued_root_merge() {
    let mut queue = CommandQueue::default();
    queue.push(rescan("/a"), None);
    queue.push(rescan("/b"), None);
    queue.push(rescan("/a"), None);
    queue.push(rescan("/b"), None);

    assert_eq!(queued(&queue), (vec![], vec![rescan("/a"), rescan("/b")]));
}

#[test]
fn rescans_merge_with_a_running_scan_only_of_roots_it_has_yet_to_start() {
    let mut queue = CommandQueue::default();
    let remaining = [root("/c")];
    let running = RunningScan {
        remaining: &remaining,
    };
    queue.push(rescan("/c"), Some(running));
    assert_eq!(queued(&queue), (vec![], vec![]));

    // The scan may have walked past the change: /b is scanned again after it,
    // once however often it is asked for.
    queue.push(rescan("/b"), Some(running));
    queue.push(rescan("/b"), Some(running));
    // A root the scan has finished is scanned again.
    queue.push(rescan("/a"), Some(running));
    assert_eq!(queued(&queue), (vec![], vec![rescan("/b"), rescan("/a")]));

    // So is every root, for a rescan of every root, which the queued rescans
    // merge into.
    queue.push(LibraryCommand::RescanAll, Some(running));
    queue.push(LibraryCommand::RescanAll, Some(running));
    queue.push(rescan("/b"), Some(running));
    assert_eq!(queued(&queue), (vec![], vec![LibraryCommand::RescanAll]));
}

#[test]
fn a_rescan_of_every_root_replaces_queued_rescans_of_single_roots() {
    let mut queue = CommandQueue::default();
    queue.push(rescan("/a"), None);
    queue.push(add("/new", "New"), None);
    queue.push(LibraryCommand::RescanAll, None);
    queue.push(rescan("/b"), None);
    queue.push(LibraryCommand::RescanAll, None);

    assert_eq!(
        queued(&queue),
        (vec![], vec![add("/new", "New"), LibraryCommand::RescanAll])
    );
}

#[test]
fn removing_a_root_drops_its_queued_commands_and_runs_first() {
    let mut queue = CommandQueue::default();
    queue.push(rescan("/a"), None);
    queue.push(add("/b", ""), None);
    queue.push(rename("/a", "Renamed"), None);
    queue.push(rescan("/b"), None);
    queue.push(LibraryCommand::RemoveRoot(root("/a")), None);
    queue.push(LibraryCommand::RemoveRoot(root("/a")), None);

    assert_eq!(
        queued(&queue),
        (
            vec![LibraryCommand::RemoveRoot(root("/a"))],
            vec![add("/b", "")]
        )
    );
    assert_eq!(
        queue.pop(false, |_| false),
        Some(LibraryCommand::RemoveRoot(root("/a")))
    );
}

#[test]
fn renaming_a_root_that_is_not_added_yet_waits_for_the_add() {
    let mut queue = CommandQueue::default();
    queue.push(LibraryCommand::ScanRoot(root("/a")), None);
    queue.push(rename("/a", "Name"), None);
    queue.push(rename("/b", "Other"), None);
    queue.push(add("/a", "Again"), None);

    assert_eq!(
        queued(&queue),
        (
            vec![rename("/b", "Other")],
            vec![add("/a", "Again"), rename("/a", "Name")]
        )
    );
}

#[test]
fn shutting_down_drops_queued_rescans_but_runs_other_commands() {
    let mut queue = CommandQueue::default();
    queue.push(rescan("/a"), None);
    queue.push(add("/b", "B"), None);
    queue.push(LibraryCommand::RescanAll, None);
    queue.push(rename("/c", "C"), None);

    assert_eq!(queue.pop(true, |_| false), Some(rename("/c", "C")));
    assert_eq!(queue.pop(true, |_| false), Some(add("/b", "B")));
    assert_eq!(queue.pop(true, |_| false), None);
}

fn changed(root_path: &str, paths: &[&str]) -> LibraryCommand {
    LibraryCommand::ScanPaths {
        root: root(root_path),
        paths: paths.iter().map(|path| root(path)).collect(),
    }
}

#[test]
fn scans_of_changed_paths_of_a_root_merge() {
    let mut queue = CommandQueue::default();
    queue.push(changed("/a", &["/a/1", "/a/2"]), None);
    queue.push(changed("/b", &["/b/1"]), None);
    queue.push(changed("/a", &["/a/2", "/a/3"]), None);

    assert_eq!(
        queued(&queue),
        (
            vec![],
            vec![
                changed("/a", &["/a/1", "/a/2", "/a/3"]),
                changed("/b", &["/b/1"])
            ]
        )
    );
}

#[test]
fn a_queued_scan_of_the_whole_root_covers_its_changed_paths() {
    let mut queue = CommandQueue::default();
    queue.push(changed("/a", &["/a/1"]), None);
    queue.push(changed("/b", &["/b/1"]), None);
    queue.push(changed("/c", &["/c/1"]), None);
    // Replaced by the rescans.
    queue.push(rescan("/a"), None);
    queue.push(LibraryCommand::RescanAll, None);
    assert_eq!(queued(&queue), (vec![], vec![LibraryCommand::RescanAll]));

    let mut queue = CommandQueue::default();
    queue.push(add("/a", ""), None);
    queue.push(rescan("/b"), None);
    // Covered by them.
    queue.push(changed("/a", &["/a/1"]), None);
    queue.push(changed("/b", &["/b/1"]), None);
    queue.push(changed("/c", &["/c/1"]), None);
    assert_eq!(
        queued(&queue),
        (
            vec![],
            vec![add("/a", ""), rescan("/b"), changed("/c", &["/c/1"])]
        )
    );
    queue.push(LibraryCommand::RemoveRoot(root("/c")), None);
    assert_eq!(queued(&queue).1, vec![add("/a", ""), rescan("/b")]);
}

#[test]
fn only_a_running_scan_that_has_yet_to_start_a_root_covers_its_changed_paths() {
    let remaining = [root("/c")];
    let full = RunningScan {
        remaining: &remaining,
    };
    let mut queue = CommandQueue::default();
    queue.push(changed("/c", &["/c/1"]), Some(full));
    assert_eq!(queued(&queue), (vec![], vec![]));
    // The scan of /b may have walked past the path.
    queue.push(changed("/b", &["/b/1"]), Some(full));
    assert_eq!(queued(&queue), (vec![], vec![changed("/b", &["/b/1"])]));

    // A scan of changed paths does not cover a rescan of their root.
    let partial = RunningScan { remaining: &[] };
    let mut queue = CommandQueue::default();
    queue.push(rescan("/b"), Some(partial));
    queue.push(changed("/b", &["/b/2"]), Some(partial));
    assert_eq!(queued(&queue), (vec![], vec![rescan("/b")]));
}

#[test]
fn the_watchers_newest_status_runs_first_and_its_scans_stop_at_shutdown() {
    let unwatched = |path: &str| {
        LibraryCommand::SetUnwatchedRoots(vec![crate::library::UnwatchedRoot {
            expected: true,
            path: root(path),
            reason: "reason".to_string(),
        }])
    };
    let mut queue = CommandQueue::default();
    queue.push(changed("/a", &["/a/1"]), None);
    queue.push(unwatched("/a"), None);
    queue.push(unwatched("/b"), None);
    assert_eq!(
        queued(&queue),
        (vec![unwatched("/b")], vec![changed("/a", &["/a/1"])])
    );
    assert_eq!(queue.pop(true, |_| false), Some(unwatched("/b")));
    assert_eq!(queue.pop(true, |_| false), None);
}

/// A library folder with stub tracks, and a database beside it.
struct Fixture {
    folder: PathBuf,
    db: PathBuf,
    root: PathBuf,
}

impl Fixture {
    fn new(name: &str, tracks: &[&str]) -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let folder = crate::paths::test_root().join(format!(
            "library-worker-{name}-{}",
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        let _ = fs::remove_dir_all(&folder);
        let root = folder.join("music");
        fs::create_dir_all(&root).expect("library folder");
        let root = root.canonicalize().expect("canonical root");
        for track in tracks {
            write_test_track(&root.join(track), track.as_bytes());
        }
        Self {
            db: folder.join("library.sqlite3"),
            folder,
            root,
        }
    }

    fn track(&self, name: &str) -> PathBuf {
        self.root.join(name)
    }

    /// The service, with its first snapshot read.
    fn start(&self) -> (LibraryService, Events) {
        let (service, events) = LibraryService::with_database(
            self.db.clone(),
            Duration::from_secs(5),
            ScanTuning {
                batch_rows: 2,
                batch_interval: Duration::from_secs(60),
                workers: 2,
            },
        );
        let mut events = Events::new(events);
        next_snapshot(&mut events, |_| true);
        (service, events)
    }

    fn conn(&self) -> Connection {
        Connection::open(&self.db).expect("open test library")
    }

    fn indexed(&self) -> Vec<PathBuf> {
        let conn = self.conn();
        let mut stmt = conn
            .prepare("SELECT path FROM tracks ORDER BY path")
            .expect("prepare");
        stmt.query_map([], |row| row.get::<_, String>(0))
            .expect("query")
            .map(|path| PathBuf::from(path.expect("path")))
            .collect()
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.folder);
    }
}

/// The library as the worker's events have it after one of them.
#[derive(Debug, Clone)]
struct View {
    roots: Vec<crate::library::LibraryRoot>,
    tracks: Vec<std::sync::Arc<crate::library::LibraryTrack>>,
    scan_in_progress: bool,
    last_error: Option<String>,
    loaded: bool,
}

/// The worker's events, applied as they are received.
struct Events {
    rx: Receiver<LibraryEvent>,
    mirror: crate::library::LibraryMirror,
}

impl Events {
    fn new(rx: Receiver<LibraryEvent>) -> Self {
        Self {
            rx,
            mirror: crate::library::LibraryMirror::default(),
        }
    }

    fn view(&self) -> View {
        View {
            roots: self.mirror.snapshot.roots.clone(),
            tracks: self.mirror.snapshot.tracks.clone(),
            scan_in_progress: self.mirror.status.scan_in_progress,
            last_error: self
                .mirror
                .status
                .last_error
                .as_ref()
                .map(ToString::to_string),
            loaded: self.mirror.status.loaded,
        }
    }
}

/// The library after the first event that leaves it satisfying `wanted`,
/// waiting up to 20 s.
fn next_snapshot(events: &mut Events, mut wanted: impl FnMut(&View) -> bool) -> View {
    let deadline = Instant::now() + Duration::from_secs(20);
    loop {
        match events.rx.recv_deadline(deadline) {
            Ok(event) => {
                events.mirror.apply(&event);
                let view = events.view();
                if wanted(&view) {
                    return view;
                }
            }
            Err(error) => panic!("no such snapshot: {error}"),
        }
    }
}

fn idle_with_tracks(snapshot: &View, count: usize) -> bool {
    !snapshot.scan_in_progress && snapshot.tracks.len() == count
}

#[test]
fn removing_a_root_during_its_scan_does_not_wait_for_the_scan() {
    let fixture = Fixture::new("remove", &["a.mp3", "b.mp3", "c.mp3", "d.mp3", "e.mp3"]);
    let (started, release) = hold_read(&fixture.track("c.mp3"));
    let (service, mut events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: "Music".to_string(),
    });
    started
        .recv_timeout(Duration::from_secs(20))
        .expect("the scan reads the held file");

    service.command(LibraryCommand::RemoveRoot(fixture.root.clone()));

    // The read is still held: the scan has not finished.
    let removed = next_snapshot(&mut events, |snapshot| snapshot.roots.is_empty());
    assert!(removed.tracks.is_empty(), "{:?}", removed.tracks);
    assert_eq!(removed.last_error, None);
    drop(release);
    let done = next_snapshot(&mut events, |snapshot| !snapshot.scan_in_progress);
    assert!(done.roots.is_empty());
    assert_eq!(done.last_error, None);
    drop(service);
    assert_eq!(fixture.indexed(), Vec::<PathBuf>::new());
    let roots: i64 = fixture
        .conn()
        .query_row("SELECT COUNT(*) FROM roots", [], |row| row.get(0))
        .expect("roots");
    assert_eq!(roots, 0, "the stopped scan did not add the root back");
}

#[test]
fn renaming_a_root_during_its_scan_applies_at_once() {
    let fixture = Fixture::new("rename", &["a.mp3", "b.mp3", "c.mp3"]);
    let (started, release) = hold_read(&fixture.track("b.mp3"));
    let (service, mut events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: "Old".to_string(),
    });
    started
        .recv_timeout(Duration::from_secs(20))
        .expect("the scan reads the held file");

    service.command(LibraryCommand::RenameRoot {
        path: fixture.root.clone(),
        name: "New".to_string(),
    });

    let renamed = next_snapshot(&mut events, |snapshot| {
        snapshot
            .roots
            .first()
            .is_some_and(|root| root.name == "New")
    });
    assert!(renamed.scan_in_progress, "the scan is still running");
    drop(release);
    let done = next_snapshot(&mut events, |snapshot| idle_with_tracks(snapshot, 3));
    assert_eq!(done.roots[0].name, "New");
    assert_eq!(done.last_error, None);
}

#[test]
fn rescans_requested_during_a_scan_of_the_root_merge_with_it() {
    let fixture = Fixture::new("merge", &["a.mp3", "b.mp3", "c.mp3"]);
    let (service, mut events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: String::new(),
    });
    next_snapshot(&mut events, |snapshot| idle_with_tracks(snapshot, 3));
    write_test_track(&fixture.track("b.mp3"), b"changed");
    let (started, release) = hold_read(&fixture.track("b.mp3"));
    service.command(LibraryCommand::RescanRoot(fixture.root.clone()));
    started
        .recv_timeout(Duration::from_secs(20))
        .expect("the rescan reads the changed file");

    for _ in 0..3 {
        service.command(LibraryCommand::RescanRoot(fixture.root.clone()));
    }
    // Applied while the scan runs, so the rescans before it were received
    // then too.
    service.command(LibraryCommand::RenameRoot {
        path: fixture.root.clone(),
        name: "Seen".to_string(),
    });
    next_snapshot(&mut events, |snapshot| {
        snapshot.scan_in_progress
            && snapshot
                .roots
                .first()
                .is_some_and(|root| root.name == "Seen")
    });
    // Queued after any rescan that did not merge.
    let missing = fixture.folder.join("not-a-root");
    service.command(LibraryCommand::RescanRoot(missing));
    drop(release);

    let done = next_snapshot(&mut events, |snapshot| {
        snapshot
            .last_error
            .as_deref()
            .is_some_and(|error| error.contains("is not configured"))
    });
    assert_eq!(done.tracks.len(), 3);
    assert_eq!(
        scans_of(&fixture.root),
        3,
        "the add, the rescan, and one more for the rescans asked for during it"
    );
}

#[test]
fn a_rescan_asked_for_after_a_running_scan_passed_the_change_finds_it() {
    let fixture = Fixture::new("passed", &[]);
    fs::create_dir_all(fixture.root.join("a")).expect("folder");
    fs::create_dir_all(fixture.root.join("z")).expect("folder");
    write_test_track(&fixture.track("a/1.mp3"), b"a1");
    write_test_track(&fixture.track("z/2.mp3"), b"z2");
    let (service, mut events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: String::new(),
    });
    next_snapshot(&mut events, |snapshot| idle_with_tracks(snapshot, 2));
    // The rescan reads z/2.mp3 after walking past a/.
    write_test_track(&fixture.track("z/2.mp3"), b"z2 changed");
    let (started, release) = hold_read(&fixture.track("z/2.mp3"));
    service.command(LibraryCommand::RescanRoot(fixture.root.clone()));
    started
        .recv_timeout(Duration::from_secs(20))
        .expect("the rescan reads the changed file");

    // Added where the running scan has been, and a rescan asked for, as the
    // watcher does when it lost track of the changes.
    write_test_track(&fixture.track("a/new.mp3"), b"new");
    service.command(LibraryCommand::RescanRoot(fixture.root.clone()));
    // Applied while the scan runs, so the rescan before it was received then
    // too.
    service.command(LibraryCommand::RenameRoot {
        path: fixture.root.clone(),
        name: "Seen".to_string(),
    });
    next_snapshot(&mut events, |snapshot| {
        snapshot.scan_in_progress
            && snapshot
                .roots
                .first()
                .is_some_and(|root| root.name == "Seen")
    });
    drop(release);

    let done = next_snapshot(&mut events, |snapshot| idle_with_tracks(snapshot, 3));
    assert!(done
        .tracks
        .iter()
        .any(|track| track.path == fixture.track("a/new.mp3")));
}

#[test]
fn rescanning_an_outer_root_keeps_an_inner_roots_hard_links() {
    let fixture = Fixture::new("hard-links", &["x.mp3"]);
    let inner = fixture.root.join("inner");
    fs::create_dir_all(&inner).expect("inner root");
    write_test_track(&inner.join("a.mp3"), b"a");
    fs::hard_link(inner.join("a.mp3"), inner.join("b.mp3")).expect("hard link");
    let (service, mut events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: inner.clone(),
        name: String::new(),
    });
    next_snapshot(&mut events, |snapshot| idle_with_tracks(snapshot, 1));
    // An outer root from before nested roots were refused.
    fixture
        .conn()
        .execute(
            "INSERT INTO roots(path, name, added_at) VALUES (?1, '', 0)",
            [fixture.root.to_string_lossy()],
        )
        .expect("outer root");
    service.command(LibraryCommand::RescanRoot(fixture.root.clone()));
    next_snapshot(&mut events, |snapshot| {
        snapshot.roots.len() == 2 && idle_with_tracks(snapshot, 2)
    });

    fs::remove_file(inner.join("a.mp3")).expect("remove");
    service.command(LibraryCommand::ScanPaths {
        root: inner.clone(),
        paths: vec![inner.join("a.mp3")],
    });
    let done = next_snapshot(&mut events, |snapshot| {
        !snapshot.scan_in_progress
            && snapshot
                .tracks
                .iter()
                .all(|track| track.path != inner.join("a.mp3"))
    });
    let mut paths: Vec<PathBuf> = done.tracks.iter().map(|track| track.path.clone()).collect();
    paths.sort();
    assert_eq!(paths, vec![inner.join("b.mp3"), fixture.track("x.mp3")]);
}

#[test]
fn stopping_the_service_stops_a_scan_and_keeps_its_committed_batches() {
    let fixture = Fixture::new("shutdown", &["a.mp3", "b.mp3", "c.mp3", "d.mp3"]);
    let (started, release) = hold_read(&fixture.track("d.mp3"));
    let (service, events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: String::new(),
    });
    started
        .recv_timeout(Duration::from_secs(20))
        .expect("the scan reads the held file");
    // Batches are published at intervals; wait for the first in the database.
    let deadline = Instant::now() + Duration::from_secs(20);
    while fixture.indexed().len() < 2 {
        assert!(Instant::now() < deadline, "no batch was committed");
        std::thread::sleep(Duration::from_millis(10));
    }

    drop(service);

    // The worker holds the only event sender, so the events close when it
    // has ended, without waiting for the held read.
    let deadline = Instant::now() + Duration::from_secs(20);
    loop {
        match events.rx.recv_deadline(deadline) {
            Ok(_) => {}
            Err(RecvTimeoutError::Disconnected) => break,
            Err(RecvTimeoutError::Timeout) => panic!("the worker did not stop"),
        }
    }
    let indexed = fixture.indexed();
    assert_eq!(indexed.len(), 2, "one batch: {indexed:?}");
    assert!(!indexed.contains(&fixture.track("d.mp3")));
    assert!(
        !fixture.folder.join("library.sqlite3-wal").exists(),
        "the log was checkpointed when the database closed"
    );
    assert!(
        release.try_send(()).is_ok(),
        "the held read ended before the worker"
    );
}

#[test]
fn the_worker_migrates_a_version_0_library_and_publishes_all_of_it() {
    let fixture = Fixture::new("migrate", &[]);
    let roots = build_version_0_library(&fixture.db, 200);
    let (service, events) = LibraryService::with_database(
        fixture.db.clone(),
        Duration::from_secs(5),
        ScanTuning {
            batch_rows: 2,
            batch_interval: Duration::from_secs(60),
            workers: 2,
        },
    );

    let mut events = Events::new(events);
    let first = next_snapshot(&mut events, |_| true);

    assert_eq!(first.last_error, None);
    assert_eq!(
        first
            .roots
            .iter()
            .map(|root| root.path.clone())
            .collect::<Vec<_>>(),
        {
            let mut paths: Vec<PathBuf> = roots.iter().map(|(path, _)| path.clone()).collect();
            paths.sort_by_key(|path| path.to_string_lossy().to_lowercase());
            paths
        }
    );
    assert_eq!(first.tracks.len(), 600);
    assert_eq!(first.roots[0].name, "Spaced name");
    drop(service);
    let conn = fixture.conn();
    assert_eq!(user_version(&conn).expect("version"), SCHEMA_VERSION);
    assert!(schema_objects(&conn)
        .iter()
        .all(|(_, name, _)| !name.starts_with("tracks_fts")));
}

#[test]
fn the_worker_reports_a_damaged_database_that_it_moved_aside() {
    let fixture = Fixture::new("damaged", &[]);
    fs::write(&fixture.db, b"not a database".repeat(400)).expect("damaged file");
    let (service, events) = LibraryService::with_database(
        fixture.db.clone(),
        Duration::from_secs(5),
        ScanTuning {
            batch_rows: 2,
            batch_interval: Duration::from_secs(60),
            workers: 2,
        },
    );

    let mut events = Events::new(events);
    let first = next_snapshot(&mut events, |_| true);

    let error = first.last_error.expect("the move is shown");
    assert!(error.contains("was damaged"), "{error}");
    assert!(error.contains(".damaged-"), "{error}");
    assert!(first.roots.is_empty());
    assert!(first.loaded, "the new, empty library is the library");
    drop(service);
}

fn service_on(db: &Path) -> (LibraryService, Events) {
    let (service, events) = LibraryService::with_database(
        db.to_path_buf(),
        Duration::from_secs(5),
        ScanTuning {
            batch_rows: 2,
            batch_interval: Duration::from_secs(60),
            workers: 2,
        },
    );
    (service, Events::new(events))
}

#[test]
fn the_worker_publishes_an_empty_library_it_read_as_loaded() {
    let fixture = Fixture::new("empty", &[]);
    let (service, mut events) = service_on(&fixture.db);

    let event = events
        .rx
        .recv_timeout(Duration::from_secs(20))
        .expect("the library is sent");
    assert!(!event.stopped, "the worker goes on");
    events.mirror.apply(&event);
    let first = events.view();

    assert!(first.loaded, "no roots, as read from the database");
    assert!(first.roots.is_empty());
    assert_eq!(first.last_error, None);
    drop(service);
}

#[test]
fn a_database_the_worker_cannot_open_is_an_error_and_no_library() {
    // A folder where the database should be: SQLite cannot open it, and it
    // is not a damaged database to move aside (#759).
    let fixture = Fixture::new("unopenable", &[]);
    fs::create_dir_all(&fixture.db).expect("folder in the database's place");
    let (service, mut events) = service_on(&fixture.db);

    let event = events
        .rx
        .recv_timeout(Duration::from_secs(20))
        .expect("the failure is sent");
    // It is the worker's last: it stops, having said why (#774).
    assert!(event.stopped, "the worker says it stops");
    assert!(
        matches!(
            events.rx.recv_timeout(Duration::from_secs(20)),
            Err(crossbeam_channel::RecvTimeoutError::Disconnected)
        ),
        "nothing follows"
    );
    events.mirror.apply(&event);
    let first = events.view();

    let error = first.last_error.expect("the failure is shown");
    assert!(
        error.contains("could not open the library database"),
        "{error}"
    );
    assert!(
        !first.loaded,
        "a library that was not read is not one without folders"
    );
    assert!(fixture.db.is_dir(), "the folder is left alone");
    drop(service);
}

/// The events until the worker is idle again after a command.
fn events_until_idle(events: &mut Events) -> Vec<LibraryEvent> {
    let deadline = Instant::now() + Duration::from_secs(20);
    let mut received = Vec::new();
    loop {
        let event = events
            .rx
            .recv_deadline(deadline)
            .expect("the command finishes");
        events.mirror.apply(&event);
        let idle = !event.status.scan_in_progress;
        received.push(event);
        if idle && received.len() > 1 {
            return received;
        }
    }
}

#[test]
fn an_unchanged_rescan_publishes_its_progress_and_no_rows() {
    let names: Vec<String> = (0..40).map(|index| format!("{index:02}.mp3")).collect();
    let names: Vec<&str> = names.iter().map(String::as_str).collect();
    let fixture = Fixture::new("unchanged-rescan", &names);
    let (service, mut events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: String::new(),
    });
    next_snapshot(&mut events, |snapshot| idle_with_tracks(snapshot, 40));
    events.mirror.drain(&events.rx);

    service.command(LibraryCommand::RescanRoot(fixture.root.clone()));
    let rescan = events_until_idle(&mut events);

    assert!(
        rescan.iter().any(|event| event.status.scan_in_progress),
        "the rescan's progress is published"
    );
    for event in &rescan {
        assert!(
            event.changes.is_empty(),
            "an unchanged rescan sends no rows: {:?}",
            event.changes
        );
    }
    assert_eq!(events.mirror.snapshot.tracks.len(), 40);
}

#[test]
fn a_rescan_publishes_only_the_rows_that_changed() {
    let names: Vec<String> = (0..40).map(|index| format!("{index:02}.mp3")).collect();
    let names: Vec<&str> = names.iter().map(String::as_str).collect();
    let fixture = Fixture::new("changed-rescan", &names);
    let (service, mut events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: String::new(),
    });
    next_snapshot(&mut events, |snapshot| idle_with_tracks(snapshot, 40));
    events.mirror.drain(&events.rx);
    // The scan reads this file again, but its row stays the same.
    write_test_track(&fixture.track("07.mp3"), b"changed, and longer");
    fs::remove_file(fixture.track("08.mp3")).expect("remove a track");
    write_test_track(&fixture.track("new.mp3"), b"new");

    service.command(LibraryCommand::RescanRoot(fixture.root.clone()));
    let rescan = events_until_idle(&mut events);

    let mut upserted: Vec<PathBuf> = rescan
        .iter()
        .flat_map(|event| {
            event
                .changes
                .upserted
                .iter()
                .map(|track| track.path.clone())
        })
        .collect();
    upserted.sort();
    let removed: Vec<PathBuf> = rescan
        .iter()
        .flat_map(|event| event.changes.removed.iter().cloned())
        .collect();
    assert_eq!(upserted, [fixture.track("new.mp3")]);
    assert_eq!(removed, [fixture.track("08.mp3")]);
    // The changed file is reported in the state it was read in, so the
    // bridge can read the playing track's tags again; new files are not.
    let changed_files: Vec<_> = rescan
        .iter()
        .flat_map(|event| event.changes.changed_files.iter().cloned())
        .collect();
    let changed = fixture.track("07.mp3");
    let read_state = crate::library::track_file_fingerprint(&changed).expect("changed file");
    assert_eq!(changed_files, [(changed, read_state)]);
    assert!(rescan.iter().all(|event| event.changes.roots.is_none()));
    assert_eq!(events.mirror.paths(), fixture.indexed());
}

#[test]
fn reading_rows_again_corrects_a_copy_that_diverged() {
    let fixture = Fixture::new("read-rows", &["a.mp3", "b.mp3"]);
    let (service, mut events) = fixture.start();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: String::new(),
    });
    next_snapshot(&mut events, |snapshot| idle_with_tracks(snapshot, 2));
    events.mirror.drain(&events.rx);
    // A copy that applied an older change after a newer one: a's details
    // are stale, and it has a track the database no longer has.
    let a = fixture.track("a.mp3");
    let stale = fixture.track("stale.mp3");
    events.mirror.snapshot.apply_changes(
        &crate::library::LibraryChanges {
            upserted: vec![
                std::sync::Arc::new(crate::library::LibraryTrack {
                    path: a.clone(),
                    title: "Stale".to_string(),
                    ..crate::library::LibraryTrack::default()
                }),
                std::sync::Arc::new(crate::library::LibraryTrack {
                    path: stale.clone(),
                    ..crate::library::LibraryTrack::default()
                }),
            ],
            ..crate::library::LibraryChanges::default()
        },
        |path| {
            if path == a {
                vec![0]
            } else {
                Vec::new()
            }
        },
    );

    service.command(LibraryCommand::ReadRows(vec![a.clone(), stale]));
    let corrected = next_snapshot(&mut events, |snapshot| snapshot.tracks.len() == 2);

    let read = corrected
        .tracks
        .iter()
        .find(|track| track.path == a)
        .expect("a is still there");
    assert_ne!(read.title, "Stale");
    assert_eq!(events.mirror.paths(), fixture.indexed());
}

#[test]
fn each_root_of_a_scan_is_numbered_before_its_reads() {
    let fixture = Fixture::new("read-after-roots", &["a.mp3", "b.mp3"]);
    // Scanned after `music`.
    let next = fixture.folder.join("next");
    fs::create_dir_all(&next).expect("second root");
    let next = next.canonicalize().expect("canonical root");
    for name in ["c.mp3", "d.mp3"] {
        write_test_track(&next.join(name), name.as_bytes());
    }
    let (service, mut events) = fixture.start();
    for root in [&fixture.root, &next] {
        service.command(LibraryCommand::AddRoot {
            path: root.clone(),
            name: String::new(),
        });
    }
    next_snapshot(&mut events, |view| idle_with_tracks(view, 4));

    // The rescan waits in the first root.
    write_test_track(&fixture.track("a.mp3"), b"a.mp3, changed");
    let (started, release) = hold_read(&fixture.track("a.mp3"));
    let before_scan = crate::library::next_file_sequence();
    service.command(LibraryCommand::RescanAll);
    started
        .recv_timeout(Duration::from_secs(20))
        .expect("the scan reads the held file");
    // A rename numbered now read the second root's files before the scan
    // did; they change after it.
    let renamed = crate::library::next_file_sequence();
    let (added, deleted) = (next.join("e.mp3"), next.join("d.mp3"));
    write_test_track(&added, b"e.mp3");
    fs::remove_file(&deleted).expect("delete a track");
    drop(release);

    let deadline = Instant::now() + Duration::from_secs(20);
    let mut second_root = Vec::new();
    while events.view().scan_in_progress || !events.mirror.paths().contains(&added) {
        let event = events.rx.recv_deadline(deadline).expect("an event");
        events.mirror.apply(&event);
        assert!(
            before_scan < event.read_after,
            "{before_scan} < {}",
            event.read_after
        );
        let paths = event
            .changes
            .upserted
            .iter()
            .map(|track| &track.path)
            .chain(&event.changes.removed);
        if paths.into_iter().any(|path| path.starts_with(&next)) {
            second_root.push(event.read_after);
        }
    }
    assert!(!events.mirror.paths().contains(&deleted));
    assert!(
        !second_root.is_empty() && second_root.iter().all(|&number| renamed < number),
        "{renamed} < {second_root:?}"
    );
}

#[test]
fn events_are_numbered_before_the_reads_of_their_rows() {
    let fixture = Fixture::new("read-after", &["a.mp3", "b.mp3", "c.mp3"]);
    let (started, release) = hold_read(&fixture.track("b.mp3"));
    let (service, mut events) = fixture.start();
    let before_scan = crate::library::next_file_sequence();
    service.command(LibraryCommand::AddRoot {
        path: fixture.root.clone(),
        name: String::new(),
    });
    started
        .recv_timeout(Duration::from_secs(20))
        .expect("the scan reads the held file");

    // Rows read again between the files of the scan go out with rows that
    // the scan may have begun to read before them, so with the scan's
    // number.
    let before_rows = crate::library::next_file_sequence();
    let missing = fixture.track("missing.mp3");
    service.command(LibraryCommand::ReadRows(vec![missing.clone()]));
    let deadline = Instant::now() + Duration::from_secs(20);
    let mut numbers = Vec::new();
    loop {
        let event = events.rx.recv_deadline(deadline).expect("an event");
        events.mirror.apply(&event);
        if !event.changes.is_empty() {
            numbers.push(event.read_after);
        }
        if event.changes.removed.contains(&missing) {
            break;
        }
    }
    drop(release);
    let deadline = Instant::now() + Duration::from_secs(20);
    while !idle_with_tracks(&events.view(), 3) {
        let event = events.rx.recv_deadline(deadline).expect("an event");
        events.mirror.apply(&event);
        if !event.changes.is_empty() {
            numbers.push(event.read_after);
        }
    }
    assert!(
        numbers
            .iter()
            .all(|&number| before_scan < number && number < before_rows),
        "{before_scan} < {numbers:?} < {before_rows}"
    );

    let before_read = crate::library::next_file_sequence();
    service.command(LibraryCommand::ReadRows(vec![fixture.track("a.mp3")]));
    let event = events
        .rx
        .recv_timeout(Duration::from_secs(20))
        .expect("the row read again");
    assert!(!event.changes.upserted.is_empty());
    assert!(before_read < event.read_after);
    assert!(event.read_after < crate::library::next_file_sequence());
}

#[test]
fn a_scan_waiting_for_watches_lets_the_commands_after_it_run() {
    let mut queue = CommandQueue::default();
    queue.push(rescan("/a"), None);
    queue.push(rescan("/b"), None);
    queue.push(add("/c", ""), None);
    let waits = |cmd: &LibraryCommand| *cmd == rescan("/a");

    assert_eq!(queue.pop(false, waits), Some(rescan("/b")));
    assert_eq!(queue.pop(false, waits), Some(add("/c", "")));
    assert_eq!(queue.pop(false, waits), None);
    // Removing the root drops its walk.
    queue.push(LibraryCommand::RemoveRoot(root("/a")), None);
    assert_eq!(
        queued(&queue),
        (vec![LibraryCommand::RemoveRoot(root("/a"))], Vec::new())
    );
}

#[test]
fn only_walks_of_roots_not_yet_watched_wait_and_only_while_watching_is_on() {
    let unconfirmed = HashMap::from([(root("/a"), 1)]);
    let changed_a = LibraryCommand::ScanPaths {
        root: root("/a"),
        paths: vec![root("/a/1.mp3")],
    };
    assert!(waits_for_watches(&rescan("/a"), true, &unconfirmed));
    assert!(waits_for_watches(&changed_a, true, &unconfirmed));
    assert!(!waits_for_watches(&rescan("/b"), true, &unconfirmed));
    assert!(!waits_for_watches(&add("/a", ""), true, &unconfirmed));
    assert!(!waits_for_watches(
        &LibraryCommand::RescanAll,
        true,
        &unconfirmed
    ));
    assert!(!waits_for_watches(&rescan("/a"), false, &unconfirmed));
}
