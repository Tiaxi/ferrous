// SPDX-License-Identifier: GPL-3.0-or-later

//! Renames of indexed files through `rename_rows`, against the test process's
//! library database.

use std::fs;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use rusqlite::{params, Connection};

use super::{
    failed_rename_results, load_rows_for_paths, preview_rename_rows, rename_rows, PlannedRename,
    RenameRequest, RenameResponse,
};
use crate::edit_failure::{EditFailure, EditStep, FailureCause};
use crate::library::{index_tracks_for_test, FailedRename, FileAfterFailedRename};
use crate::tag_write::write_test_flac;

/// `(rowid, path, root_path, title, track_no)` for the rows under one root.
type TrackRow = (i64, PathBuf, PathBuf, String, Option<i64>);

fn fixture_dir(name: &str) -> PathBuf {
    // Tests run in parallel, and two can ask in the same nanosecond:
    // the count keeps their names apart.
    static NEXT_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map_or(0, |duration| duration.as_nanos());
    let dir = std::env::temp_dir().join(format!(
        "ferrous-tag-editor-rename-{name}-{}-{nanos}-{}",
        std::process::id(),
        NEXT_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
    ));
    fs::create_dir_all(&dir).expect("create test dir");
    dir.canonicalize().expect("canonical test dir")
}

/// Writes `(file name, title, track number)` fixtures and indexes them.
fn indexed_fixtures(dir: &Path, files: &[(&str, &str, &str)]) -> Vec<PathBuf> {
    let paths = files
        .iter()
        .map(|(file_name, title, track_no)| {
            let path = dir.join(file_name);
            write_test_flac(&path, &[("TITLE", title), ("TRACKNUMBER", track_no)]);
            path
        })
        .collect::<Vec<_>>();
    index_tracks_for_test(dir, &paths);
    paths
}

fn library_db() -> Connection {
    Connection::open(crate::paths::library_db_path().expect("test library path"))
        .expect("test library db")
}

fn track_rows(root: &Path) -> Vec<TrackRow> {
    let conn = library_db();
    let mut stmt = conn
        .prepare(
            "SELECT rowid, path, root_path, title, track_no FROM tracks \
             WHERE root_path = ?1 ORDER BY path",
        )
        .expect("prepare");
    stmt.query_map(params![root.to_string_lossy()], |row| {
        Ok((
            row.get(0)?,
            PathBuf::from(row.get::<_, String>(1)?),
            PathBuf::from(row.get::<_, String>(2)?),
            row.get(3)?,
            row.get(4)?,
        ))
    })
    .expect("query")
    .collect::<Result<_, _>>()
    .expect("rows")
}

fn rename_paths(paths: &[PathBuf]) -> RenameResponse {
    let response = load_rows_for_paths(paths);
    assert!(response.failures.is_empty(), "{:?}", response.failures);
    rename_rows(RenameRequest {
        rows: response.rows,
        planned_renames: None,
    })
}

fn previewed_request(paths: &[PathBuf]) -> RenameRequest {
    let loaded = load_rows_for_paths(paths);
    assert!(loaded.failures.is_empty(), "{:?}", loaded.failures);
    let request = RenameRequest {
        rows: loaded.rows,
        planned_renames: None,
    };
    let preview = preview_rename_rows(&request);
    assert!(
        preview.results.iter().all(|row| row.ok),
        "{:?}",
        preview.results
    );
    confirmed_request(request, preview)
}

// Like the controller, submit only rows the preview says will move.
fn confirmed_request(mut request: RenameRequest, preview: RenameResponse) -> RenameRequest {
    let planned: std::collections::HashMap<_, _> = preview
        .results
        .into_iter()
        .filter(|row| row.ok && row.new_path.as_ref() != Some(&row.path))
        .map(|row| {
            (
                row.path,
                PlannedRename {
                    new_path: row.new_path.expect("proposed name"),
                    source_revision: row.source_revision.expect("previewed source"),
                },
            )
        })
        .collect();
    request.rows.retain(|row| planned.contains_key(&row.path));
    request.planned_renames = Some(planned);
    request
}

fn file_names(dir: &Path) -> Vec<String> {
    let mut names = fs::read_dir(dir)
        .expect("read dir")
        .map(|entry| {
            entry
                .expect("entry")
                .file_name()
                .to_string_lossy()
                .into_owned()
        })
        .collect::<Vec<_>>();
    names.sort();
    names
}

fn assert_renamed(response: &RenameResponse, expected: &[PathBuf]) {
    assert!(
        response.results.iter().all(|result| result.ok),
        "{:?}",
        response.results
    );
    let mut successful = response.successful_paths.clone();
    successful.sort();
    let mut expected = expected
        .iter()
        .map(|path| path.to_string_lossy().into_owned())
        .collect::<Vec<_>>();
    expected.sort();
    assert_eq!(successful, expected);
}

#[test]
fn renaming_an_indexed_track_moves_its_row() {
    let dir = fixture_dir("plain");
    let paths = indexed_fixtures(&dir, &[("01 - Old.flac", "New", "1")]);
    let bytes = fs::read(&paths[0]).expect("read");
    let before = track_rows(&dir);
    let renamed = dir.join("01 - New.flac");

    let response = rename_paths(&paths);

    assert_renamed(&response, std::slice::from_ref(&renamed));
    assert_eq!(fs::read(&renamed).expect("read"), bytes);
    assert_eq!(file_names(&dir), ["01 - New.flac"]);
    assert_eq!(
        track_rows(&dir),
        [(
            before[0].0,
            renamed,
            dir.clone(),
            "New".to_string(),
            Some(1)
        )]
    );
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn track_labels_cannot_move_files_into_a_subfolder() {
    let dir = fixture_dir("track-labels");
    let subfolder = dir.join("A");
    fs::create_dir(&subfolder).expect("create subfolder");
    let paths = indexed_fixtures(&dir, &[("x.flac", "One", "A/1"), ("y.flac", "Two", "A1")]);
    let request = previewed_request(&paths);

    let response = rename_rows(request);

    assert!(file_names(&subfolder).is_empty());
    let expected = [dir.join("A 1 - One.flac"), dir.join("A1 - Two.flac")];
    assert_renamed(&response, &expected);
    assert_eq!(
        track_rows(&dir)
            .into_iter()
            .map(|row| row.1)
            .collect::<Vec<_>>(),
        expected
    );
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn swapping_two_indexed_tracks_keeps_files_and_rows_consistent() {
    let dir = fixture_dir("swap");
    // Each file is named after the other's tags.
    let paths = indexed_fixtures(
        &dir,
        &[("01 - One.flac", "Two", "2"), ("02 - Two.flac", "One", "1")],
    );
    let bytes = paths
        .iter()
        .map(|path| fs::read(path).expect("read"))
        .collect::<Vec<_>>();
    let before = track_rows(&dir);

    let response = rename_rows(previewed_request(&paths));

    assert_renamed(&response, &paths);
    assert_eq!(file_names(&dir), ["01 - One.flac", "02 - Two.flac"]);
    assert_eq!(fs::read(&paths[0]).expect("read"), bytes[1]);
    assert_eq!(fs::read(&paths[1]).expect("read"), bytes[0]);
    // Each row follows its file and now matches the tags under its path.
    assert_eq!(
        track_rows(&dir),
        [
            (
                before[1].0,
                paths[0].clone(),
                dir.clone(),
                "One".to_string(),
                Some(1)
            ),
            (
                before[0].0,
                paths[1].clone(),
                dir.clone(),
                "Two".to_string(),
                Some(2)
            ),
        ]
    );
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn renumbering_a_chain_of_indexed_tracks_moves_each_row_once() {
    let dir = fixture_dir("chain");
    let paths = indexed_fixtures(
        &dir,
        &[
            ("01 - Song.flac", "Song", "2"),
            ("02 - Song.flac", "Song", "3"),
            ("03 - Song.flac", "Song", "4"),
        ],
    );
    let before = track_rows(&dir);
    let renamed = ["02 - Song.flac", "03 - Song.flac", "04 - Song.flac"].map(|name| dir.join(name));

    let response = rename_paths(&paths);

    assert_renamed(&response, &renamed);
    assert_eq!(
        file_names(&dir),
        ["02 - Song.flac", "03 - Song.flac", "04 - Song.flac"]
    );
    let expected = before
        .iter()
        .zip(&renamed)
        .zip(2..)
        .map(|((row, path), track_no)| {
            (
                row.0,
                path.clone(),
                dir.clone(),
                "Song".to_string(),
                Some(track_no),
            )
        })
        .collect::<Vec<_>>();
    assert_eq!(track_rows(&dir), expected);
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn a_failed_database_update_puts_swapped_files_back() {
    let dir = fixture_dir("swap-failure");
    let paths = indexed_fixtures(
        &dir,
        &[("01 - One.flac", "Two", "2"), ("02 - Two.flac", "One", "1")],
    );
    let bytes = paths
        .iter()
        .map(|path| fs::read(path).expect("read"))
        .collect::<Vec<_>>();
    let before = track_rows(&dir);
    // Fails only the update that gives a row this fixture's second path.
    library_db()
        .execute(
            &format!(
                "CREATE TRIGGER rename_tests_fail_swap BEFORE UPDATE OF path ON tracks \
                 WHEN new.path = '{}' BEGIN SELECT RAISE(ABORT, 'injected failure'); END",
                paths[1].to_string_lossy()
            ),
            [],
        )
        .expect("failure trigger");

    let response = rename_paths(&paths);

    library_db()
        .execute("DROP TRIGGER rename_tests_fail_swap", [])
        .expect("drop failure trigger");
    assert!(response.successful_paths.is_empty());
    assert_eq!(response.results.len(), 2);
    // The batch stopped at the library's update, not at a file, so each
    // file has the error and says it keeps its name.
    for result in &response.results {
        assert!(!result.ok, "{result:?}");
        let error = result.error.as_deref().unwrap_or_default();
        assert!(error.contains("injected failure"), "{error}");
        let sent = serde_json::to_value(result).unwrap();
        assert!(
            sent["system"]
                .as_str()
                .is_some_and(|reason| reason.contains("injected failure")),
            "{sent}"
        );
        let restored = super::tests::load_one(Path::new(&result.path));
        assert_eq!(
            result.source_revision.as_ref(),
            Some(&restored.file_revision)
        );
        assert!(
            error.ends_with("the file keeps its original name"),
            "{error}"
        );
        assert_eq!(result.cause, None);
    }
    assert_eq!(file_names(&dir), ["01 - One.flac", "02 - Two.flac"]);
    for (path, original) in paths.iter().zip(&bytes) {
        assert_eq!(&fs::read(path).expect("read"), original);
    }
    assert_eq!(track_rows(&dir), before);
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn a_different_file_whose_name_differs_only_in_case_is_not_replaced() {
    let dir = fixture_dir("case-collision");
    let paths = indexed_fixtures(
        &dir,
        &[
            ("01 - Song.flac", "song", "1"),
            ("01 - song.flac", "Other", "2"),
        ],
    );
    if file_names(&dir).len() != 2 {
        eprintln!("skipping: {} is case-insensitive", dir.display());
        fs::remove_dir_all(dir).expect("cleanup");
        return;
    }
    let bytes = paths
        .iter()
        .map(|path| fs::read(path).expect("read"))
        .collect::<Vec<_>>();
    let before = track_rows(&dir);

    // Renaming the first file to its tags' name would replace the second.
    let response = rename_paths(&paths[..1]);

    assert!(response.successful_paths.is_empty());
    assert_eq!(response.results.len(), 1);
    let result = &response.results[0];
    assert!(!result.ok, "{result:?}");
    assert_eq!(
        result.error.as_deref(),
        Some(format!("target already exists: {}", paths[1].to_string_lossy()).as_str())
    );
    assert_eq!(file_names(&dir), ["01 - Song.flac", "01 - song.flac"]);
    for (path, original) in paths.iter().zip(&bytes) {
        assert_eq!(&fs::read(path).expect("read"), original);
    }
    assert_eq!(track_rows(&dir), before);
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn a_case_only_rename_of_one_file_still_works() {
    let dir = fixture_dir("case-only");
    let paths = indexed_fixtures(&dir, &[("01 - song.flac", "Song", "1")]);
    let bytes = fs::read(&paths[0]).expect("read");
    let before = track_rows(&dir);
    let renamed = dir.join("01 - Song.flac");

    let response = rename_paths(&paths);

    assert_renamed(&response, std::slice::from_ref(&renamed));
    assert_eq!(file_names(&dir), ["01 - Song.flac"]);
    assert_eq!(fs::read(&renamed).expect("read"), bytes);
    assert_eq!(
        track_rows(&dir),
        [(
            before[0].0,
            renamed,
            dir.clone(),
            "Song".to_string(),
            Some(1)
        )]
    );
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn a_dangling_symlink_at_the_target_is_not_replaced() {
    let dir = fixture_dir("dangling-target");
    let paths = indexed_fixtures(&dir, &[("01 - Old.flac", "New", "1")]);
    let bytes = fs::read(&paths[0]).expect("read");
    let target = dir.join("01 - New.flac");
    std::os::unix::fs::symlink(dir.join("missing.flac"), &target).expect("symlink");

    let response = rename_paths(&paths);

    assert!(response.successful_paths.is_empty());
    assert_eq!(
        response.results[0].error.as_deref(),
        Some(format!("target already exists: {}", target.to_string_lossy()).as_str())
    );
    assert_eq!(fs::read(&paths[0]).expect("read"), bytes);
    assert!(fs::symlink_metadata(&target).expect("link").is_symlink());
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn a_rename_preview_lists_each_new_name_and_conflict_and_changes_nothing() {
    let dir = fixture_dir("preview");
    let paths = indexed_fixtures(
        &dir,
        &[
            ("01 - Old.flac", "New", "1"),
            ("02 - Same.flac", "Same", "2"),
            // Both are named "03 - Twin.flac" by their tags.
            ("x.flac", "Twin", "3"),
            ("y.flac", "Twin", "3"),
        ],
    );
    let taken = dir.join("04 - Taken.flac");
    fs::write(&taken, b"not ours").expect("existing file");
    let blocked = indexed_fixtures(&dir, &[("z.flac", "Taken", "4")]);
    let before = file_names(&dir);
    let rows_before = track_rows(&dir);

    let mut all = paths.clone();
    all.extend(blocked);
    let loaded = load_rows_for_paths(&all);
    assert!(loaded.failures.is_empty(), "{:?}", loaded.failures);
    let preview = preview_rename_rows(&RenameRequest {
        rows: loaded.rows,
        planned_renames: None,
    });

    let text = |path: &Path| path.to_string_lossy().into_owned();
    let summary: Vec<(String, Option<String>, bool)> = preview
        .results
        .iter()
        .map(|row| (row.path.clone(), row.new_path.clone(), row.ok))
        .collect();
    assert_eq!(
        summary,
        [
            (text(&all[0]), Some(text(&dir.join("01 - New.flac"))), true),
            (text(&all[1]), Some(text(&all[1])), true),
            (text(&all[2]), Some(text(&dir.join("03 - Twin.flac"))), true),
            (
                text(&all[3]),
                Some(text(&dir.join("03 - Twin.flac"))),
                false
            ),
            (text(&all[4]), Some(text(&taken)), false),
        ]
    );
    assert!(preview.results[3]
        .error
        .as_deref()
        .is_some_and(|error| error.contains("conflicts with another selected file")));
    assert_eq!(
        preview.results[4].error.as_deref(),
        Some(format!("target already exists: {}", text(&taken)).as_str())
    );
    assert!(preview.successful_paths.is_empty());
    assert_eq!(file_names(&dir), before, "nothing was renamed");
    assert_eq!(track_rows(&dir), rows_before);
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn a_stationary_file_blocks_only_the_renames_that_depend_on_it() {
    for reverse in [false, true] {
        let dir = fixture_dir("stationary");
        let paths = indexed_fixtures(
            &dir,
            &[
                ("x.flac", "Two", "2"),
                ("02 - Two.flac", "One", "1"),
                ("01 - One.flac", "One", "1"),
                ("free.flac", "Three", "3"),
            ],
        );
        let loaded = load_rows_for_paths(&paths);
        assert!(loaded.failures.is_empty(), "{:?}", loaded.failures);
        let mut request = RenameRequest {
            rows: loaded.rows,
            planned_renames: None,
        };
        if reverse {
            request.rows.reverse();
        }
        let preview = preview_rename_rows(&request);
        for (index, path) in paths.iter().enumerate() {
            let row = preview
                .results
                .iter()
                .find(|row| Path::new(&row.path) == path)
                .expect("preview row");
            if index < 2 {
                assert!(!row.ok, "{row:?}");
                assert_eq!(
                    row.new_path.as_deref().map(Path::new),
                    Some(paths[index + 1].as_path())
                );
                assert!(row
                    .error
                    .as_deref()
                    .is_some_and(|error| error.contains("target already exists")));
            } else {
                assert!(row.ok, "{:?}", row.error);
            }
        }
        let response = rename_rows(confirmed_request(request, preview));
        assert_renamed(&response, &[dir.join("03 - Three.flac")]);
        assert_eq!(
            file_names(&dir),
            [
                "01 - One.flac",
                "02 - Two.flac",
                "03 - Three.flac",
                "x.flac"
            ]
        );
        fs::remove_dir_all(dir).expect("cleanup");
    }
}

#[test]
fn a_rename_confirmed_from_a_preview_runs_only_while_its_plan_holds() {
    let dir = fixture_dir("planned");
    let paths = indexed_fixtures(&dir, &[("x.flac", "One", "1"), ("y.flac", "Two", "2")]);
    let request = previewed_request(&paths[..1]);
    let renamed = dir.join("01 - One.flac");

    // The destination was taken after the preview: nothing is renamed.
    fs::write(&renamed, b"not ours").expect("taken destination");
    let response = rename_rows(request.clone());
    assert_eq!(
        response.error.as_deref(),
        Some(super::RENAME_PLAN_CHANGED_MESSAGE)
    );
    assert!(response.results.is_empty() && response.successful_paths.is_empty());
    assert_eq!(file_names(&dir), ["01 - One.flac", "x.flac", "y.flac"]);
    fs::remove_file(&renamed).expect("free the destination");

    // A plan that names another destination than the rows give.
    let mut changed = request.clone();
    changed.rows[0].title = "Elsewhere".to_string();
    let response = rename_rows(changed);
    assert_eq!(
        response.error.as_deref(),
        Some(super::RENAME_PLAN_CHANGED_MESSAGE)
    );
    assert_eq!(file_names(&dir), ["x.flac", "y.flac"]);

    // The plan holds: exactly its rename runs.
    let response = rename_rows(request);
    assert_eq!(response.error, None);
    assert_renamed(&response, std::slice::from_ref(&renamed));
    assert_eq!(file_names(&dir), ["01 - One.flac", "y.flac"]);
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn replacing_the_last_previewed_source_cancels_the_whole_rename() {
    let dir = fixture_dir("replaced");
    let paths = indexed_fixtures(&dir, &[("x.flac", "One", "1"), ("y.flac", "Two", "2")]);
    let before = track_rows(&dir);
    let request = previewed_request(&paths);

    // Keep both size and modification time. The old file still exists when
    // we create its replacement, so they cannot have the same inode.
    let replacement = dir.join("replacement.flac");
    write_test_flac(&replacement, &[("TITLE", "New"), ("TRACKNUMBER", "3")]);
    let original = fs::metadata(&paths[1]).expect("original");
    let file = fs::File::open(&replacement).expect("replacement");
    assert_eq!(file.metadata().expect("metadata").len(), original.len());
    file.set_modified(original.modified().expect("mtime"))
        .expect("set mtime");
    fs::rename(replacement, &paths[1]).expect("replace second source");
    let contents = paths
        .iter()
        .map(|path| fs::read(path).expect("read"))
        .collect::<Vec<_>>();

    let response = rename_rows(request);

    assert_eq!(
        response.error.as_deref(),
        Some(super::RENAME_PLAN_CHANGED_MESSAGE)
    );
    assert!(response.results.is_empty() && response.successful_paths.is_empty());
    assert_eq!(file_names(&dir), ["x.flac", "y.flac"]);
    for (path, bytes) in paths.iter().zip(contents) {
        assert_eq!(fs::read(path).expect("read"), bytes);
    }
    assert_eq!(track_rows(&dir), before);
    fs::remove_dir_all(dir).expect("cleanup");
}

#[test]
fn each_file_of_a_stopped_rename_says_what_became_of_it() {
    let pair = |name: &str| {
        (
            PathBuf::from(format!("/fixture/{name}.flac")),
            PathBuf::from(format!("/fixture/{name} renamed.flac")),
        )
    };
    let renames = ["a", "b", "c", "d"].map(pair);
    let denied = std::io::Error::from_raw_os_error(libc::EACCES);
    let error = EditFailure::io(EditStep::Rename, &denied, "denied".to_string());
    let stranded = PathBuf::from("/fixture/.ferrous-rename-1.tmp");
    let failed = FailedRename::for_test(
        &renames,
        error,
        Some(2),
        vec![
            FileAfterFailedRename::Restored,
            FileAfterFailedRename::Stranded(renames[1].1.clone()),
            FileAfterFailedRename::Stranded(stranded),
            FileAfterFailedRename::Unchanged,
        ],
    );
    let pairs = renames
        .iter()
        .map(|(old, new)| {
            (
                old.to_string_lossy().into_owned(),
                new.to_string_lossy().into_owned(),
            )
        })
        .collect();

    let results = failed_rename_results(pairs, &failed);
    let sent = serde_json::to_value(&results).expect("rename payload");
    assert_eq!(sent[2]["system"], denied.to_string());
    for i in [0, 1, 3] {
        assert!(
            sent[i]["system"].is_null(),
            "no error attributed to a different file"
        );
    }
    assert_eq!(sent[2]["code"], "renameStranded");
    assert_eq!(sent[2]["location"], "/fixture/.ferrous-rename-1.tmp");

    let expected = [
        (
            "renamed back to its original name, because renaming stopped at /fixture/c.flac",
            Some(FailureCause::RenameUndone),
        ),
        (
            "renaming stopped at /fixture/c.flac, and giving this file its original name back \
             failed; it is now at /fixture/b renamed.flac",
            Some(FailureCause::RenameNotUndone),
        ),
        (
            "denied; giving the file its original name back failed; it is now at \
             /fixture/.ferrous-rename-1.tmp",
            Some(FailureCause::RenameNotPermitted),
        ),
        (
            "not renamed, because renaming stopped at /fixture/c.flac",
            Some(FailureCause::RenameStoppedElsewhere),
        ),
    ];
    assert_eq!(results.len(), expected.len());
    for (((old, new), result), (error, cause)) in renames.iter().zip(&results).zip(expected) {
        assert_eq!(result.path, old.to_string_lossy());
        assert_eq!(result.new_path.as_deref(), Some(&*new.to_string_lossy()));
        assert!(!result.ok);
        assert_eq!(result.error.as_deref(), Some(error));
        assert_eq!(result.cause, cause);
    }
}
