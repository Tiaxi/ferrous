// SPDX-License-Identifier: GPL-3.0-or-later

//! Exercise the real dispatcher with Qt's IDs. For layouts shared with
//! BridgeClientTest, each producer must emit exactly what the other side reads.

use super::*;
use crate::frontend_bridge::queue_undo::tests::enum_members;
use crate::playback::{ChannelLevelChange, ChannelPanChange, MoggChannelMode, ScrubCommand};
use std::collections::BTreeMap;

const HEADER: &str = include_str!("../../../../ui/src/BinaryBridgeCodec.h");

#[test]
fn snapshot_sections_match_qt() {
    let sections = enum_members(HEADER, "enum SnapshotSection : quint16 {")
        .map(|(name, value)| {
            let bit: u32 = value.strip_prefix("1u << ").unwrap().parse().unwrap();
            (name, 1_u16 << bit)
        })
        .collect::<BTreeMap<_, _>>();
    // A Rust-only addition would otherwise be absent from both maps.
    let rust_count = include_str!("../../ffi.rs")
        .lines()
        .filter(|line| line.starts_with("const SECTION_") || line.starts_with("const _SECTION_"))
        .count();
    assert_eq!(rust_count, sections.len(), "Rust and Qt section counts");
    assert_eq!(
        sections,
        BTreeMap::from([
            ("SectionPlayback", SECTION_PLAYBACK),
            ("SectionQueue", SECTION_QUEUE),
            ("SectionLibraryMeta", SECTION_LIBRARY_META),
            ("SectionReservedLibraryTree", _SECTION_LIBRARY_TREE_RESERVED),
            ("SectionMetadata", SECTION_METADATA),
            ("SectionSettings", SECTION_SETTINGS),
            ("SectionError", SECTION_ERROR),
            ("SectionStopped", SECTION_STOPPED),
            ("SectionLastFm", SECTION_LASTFM),
            ("SectionStateSaved", SECTION_STATE_SAVED),
            ("SectionQueueUndo", SECTION_QUEUE_UNDO),
            ("SectionWindowLayout", SECTION_WINDOW_LAYOUT),
            ("SectionPlayNext", SECTION_PLAY_NEXT),
            ("SectionQueueSearch", SECTION_QUEUE_SEARCH),
            ("SectionPlaylistSaved", SECTION_PLAYLIST_SAVED),
        ])
    );
}

fn fixtures() -> serde_json::Value {
    serde_json::from_str(include_str!("../../../../ui/tests/bridge_protocol.json")).unwrap()
}

fn bytes(name: &str) -> Vec<u8> {
    let fixtures = fixtures();
    let hex = fixtures[name].as_str().unwrap();
    (0..hex.len())
        .step_by(2)
        .map(|i| u8::from_str_radix(&hex[i..i + 2], 16).unwrap())
        .collect()
}

const TOKEN: u64 = 0x0102_0304_0506_0708;

#[test]
fn command_payload_limit_matches_qt() {
    assert_eq!(fixtures()["maxPayloadBytes"], MAX_COMMAND_PAYLOAD_BYTES);
}

#[test]
fn qt_commands_reach_the_intended_handlers() {
    use BridgeAnalysisCommand as A;
    use BridgeCommand::*;
    use BridgeLibraryCommand as L;
    use BridgePlaybackCommand as P;
    use BridgeQueueCommand as Q;
    use BridgeSettingsCommand as S;

    let mut ids = enum_members(HEADER, "enum CommandId : quint16 {")
        .map(|(name, value)| (name, value.parse::<u16>().unwrap()))
        .collect::<BTreeMap<_, _>>();
    // Renames (formerly 62) reach the bridge through the import gate,
    // in order with import results, never as a later UI command.
    assert!(!ids.values().any(|&id| id == 62));

    // Even a command with a required payload reports truncation, not
    // "unknown". Catch Rust-only additions as well as a revived 62.
    let mut known = vec![false; 65536];
    for &id in ids.values() {
        assert!(!known[usize::from(id)], "duplicate command {id}");
        known[usize::from(id)] = true;
    }
    for id in 0..=u16::MAX {
        if !known[usize::from(id)] {
            assert_eq!(
                parse_binary_command(&encode_command(id, &[])).unwrap_err(),
                format!("unknown binary command id {id}")
            );
        }
    }

    // Most commands need only a valid payload to distinguish the variant.
    // For the shared Qt vectors check the fields too.
    let mut parse = |name: &str, payload: Option<&[u8]>| {
        let id = ids.remove(name).unwrap_or_else(|| panic!("missing {name}"));
        let packet = match payload {
            Some(data) => encode_command(id, data),
            None => bytes(name),
        };
        assert_eq!(packet[..2], id.to_le_bytes(), "{name}");
        parse_binary_command(&packet)
            .unwrap_or_else(|e| panic!("{name} ({id}): {e}"))
            .unwrap()
    };
    macro_rules! check {
        ($($name:ident, $payload:expr => $pattern:pat $(if $guard:expr)?,)+) => {
            $(
                let command = parse(stringify!($name), $payload);
                assert!(matches!(&command, $pattern $(if $guard)?),
                        "{}: {command:?}", stringify!($name));
            )+
        };
    }
    let zeros = |n| Some(&[0_u8; 32][..n]);
    check! {
        CmdSetPlaybackMarker, None =>
            Playback(P::SetPlaybackMarker { track_token: TOKEN, position: Some(at) }) if *at == Duration::from_millis(1250),
        CmdTogglePlayPause, zeros(0) => Playback(P::TogglePlayPause),
        CmdPlay, zeros(0) => Playback(P::Play),
        CmdPause, zeros(0) => Playback(P::Pause),
        CmdStop, zeros(0) => Playback(P::Stop),
        CmdNext, zeros(0) => Playback(P::Next),
        CmdPrevious, zeros(0) => Playback(P::Previous),
        CmdSetVolume, zeros(8) => Playback(P::SetVolume(_)),
        CmdSeek, zeros(8) => Playback(P::Seek(_)),
        CmdPlayAt, zeros(12) => QueueAt { command: Q::PlayAt(_), .. },
        CmdSelectQueue, zeros(20) => SelectQueueAt { .. },
        CmdRemoveAt, zeros(12) => QueueAt { command: Q::Remove(_), .. },
        CmdMoveQueue, zeros(16) => QueueAt { command: Q::Move { .. }, .. },
        CmdClearQueue, zeros(0) => Queue(Q::Clear),
        CmdAddTrack, zeros(4) => Library(L::AddTrack(_)),
        CmdPlayTrack, zeros(4) => Library(L::PlayTrack(_)),
        CmdReplaceAlbum, zeros(4) => Library(L::ReplaceWithAlbum(_)),
        CmdAppendAlbum, zeros(4) => Library(L::AppendAlbum(_)),
        CmdReplaceAlbumByKey, zeros(8) => Library(L::ReplaceAlbumByKey { .. }),
        CmdAppendAlbumByKey, zeros(8) => Library(L::AppendAlbumByKey { .. }),
        CmdReplaceArtistByKey, zeros(4) => Library(L::ReplaceArtistByKey { .. }),
        CmdAppendArtistByKey, zeros(4) => Library(L::AppendArtistByKey { .. }),
        CmdAddRoot, zeros(8) => Library(L::AddRoot { .. }),
        CmdRemoveRoot, zeros(4) => Library(L::RemoveRoot(_)),
        CmdRescanRoot, zeros(4) => Library(L::RescanRoot(_)),
        CmdRescanAll, zeros(0) => Library(L::RescanAll),
        CmdSetRepeatMode, zeros(1) => Playback(P::SetRepeatMode(_)),
        CmdSetShuffle, zeros(1) => Playback(P::SetShuffle(_)),
        CmdSetDbRange, zeros(4) => Settings(S::SetDbRange(_)),
        CmdSetLogScale, zeros(1) => Settings(S::SetLogScale(_)),
        CmdSetShowFps, zeros(1) => Settings(S::SetShowFps(_)),
        CmdSetLibrarySortMode, zeros(4) => Settings(S::SetLibrarySortMode(_)),
        CmdSetFftSize, zeros(4) => Settings(S::SetFftSize(_)),
        CmdSetSpectrogramViewMode, zeros(1) => Settings(S::SetSpectrogramViewMode(_)),
        CmdRequestSnapshot, zeros(0) => RequestSnapshot,
        CmdShutdown, zeros(0) => Shutdown,
        CmdSetNodeExpanded, zeros(5) => Library(L::SetNodeExpanded { .. }),
        CmdSetSearchQuery, zeros(8) => Library(L::SetSearchQuery { .. }),
        CmdReplaceAllTracks, zeros(0) => Library(L::ReplaceAllTracks),
        CmdAppendAllTracks, zeros(0) => Library(L::AppendAllTracks),
        CmdSetSystemMediaControls, zeros(1) => Settings(S::SetSystemMediaControlsEnabled(_)),
        CmdSetLastFmScrobblingEnabled, zeros(1) => Settings(S::SetLastFmScrobblingEnabled(_)),
        CmdBeginLastFmAuth, zeros(0) => Settings(S::BeginLastFmAuth),
        CmdCompleteLastFmAuth, zeros(0) => Settings(S::CompleteLastFmAuth),
        CmdDisconnectLastFm, zeros(0) => Settings(S::DisconnectLastFm),
        CmdSetViewerFullscreenMode, zeros(1) => Settings(S::SetViewerFullscreenMode(_)),
        CmdRenameRoot, zeros(8) => Library(L::RenameRoot { .. }),
        CmdApplyAlbumArt, zeros(12) => Library(L::ApplyAlbumArt { .. }),
        CmdRefreshEditedPaths, zeros(4) => Library(L::RefreshEditedPaths(_)),
        CmdReplaceRootByPath, zeros(4) => Library(L::ReplaceRootByPath { .. }),
        CmdAppendRootByPath, zeros(4) => Library(L::AppendRootByPath { .. }),
        CmdSetSpectrogramDisplayMode, zeros(1) => Settings(S::SetSpectrogramDisplayMode(_)),
        CmdSetSpectrogramCrosshair, zeros(1) => Settings(S::SetShowSpectrogramCrosshair(_)),
        CmdSetSpectrogramScale, zeros(1) => Settings(S::SetShowSpectrogramScale(_)),
        CmdToggleChannelMute, None => Playback(P::ToggleChannelMute(4)),
        CmdSoloChannel, None => Playback(P::SoloChannel(5)),
        CmdSetChannelButtonsVisibility, zeros(1) => Settings(S::SetChannelButtonsVisibility(_)),
        CmdSetSpectrogramZoomEnabled, zeros(1) => Settings(S::SetSpectrogramZoomEnabled(_)),
        CmdSetSpectrogramZoomLevel, Some(&1_f32.to_le_bytes()) =>
            Analysis(A::SetSpectrogramZoomLevel(_)),
        CmdSetSpectrogramWidgetWidth, zeros(4) => Analysis(A::SetSpectrogramWidgetWidth(_)),
        CmdSetPreventDisplaySleepInFullscreen, zeros(1) =>
            Settings(S::SetPreventDisplaySleepInFullscreen(_)),
        CmdSetLibraryViewState, zeros(12) => Library(L::SetViewState { .. }),
        CmdShowTrackInLibrary, zeros(4) => Library(L::ShowTrackInLibrary(_)),
        CmdRemoveMany, zeros(12) => QueueAt { command: Q::RemoveMany(_), .. },
        CmdSetSpectrogramActive, zeros(1) => Analysis(A::SetSpectrogramActive(_)),
        CmdSetShowLevelMeter, zeros(1) => Settings(S::SetShowLevelMeter(_)),
        CmdSaveState, None => SaveState(0x1234_5678),
        CmdSetLibraryWatchEnabled, zeros(1) => Settings(S::SetLibraryWatchEnabled(_)),
        CmdUndoQueueChange, zeros(8) => Queue(Q::Undo(_)),
        CmdQueueLibraryItems, zeros(17) => Library(L::QueueItems { .. }),
        CmdMoveQueueRows, zeros(17) => QueueAt { command: Q::MoveRows { .. }, .. },
        CmdSetWindowLayout, zeros(29) => Settings(S::SetWindowLayout(_)),
        CmdSetQueueColumnWidths, zeros(10) => Settings(S::SetQueueColumnWidths { .. }),
        CmdSetSpectrogramFrequencyCap, zeros(1) => Settings(S::SetSpectrogramFrequencyCap(_)),
        CmdSetLastFmScrobblingPaused, zeros(1) => Settings(S::SetLastFmScrobblingPaused(_)),
        CmdSetLastFmShowScrobbleProgress, zeros(1) => Settings(S::SetLastFmShowScrobbleProgress(_)),
        CmdSetShowFullscreenTitleStrip, zeros(1) => Settings(S::SetShowFullscreenTitleStrip(_)),
        CmdSetStretchShortTracks, zeros(1) => Settings(S::SetStretchShortTracks(_)),
        CmdSetSpectrogramViewAnchor, zeros(17) => Analysis(A::SetSpectrogramViewAnchor { .. }),
        CmdRedoQueueChange, zeros(8) => Queue(Q::Redo(_)),
        CmdSetKeyboardShortcuts, zeros(8) => Settings(S::SetKeyboardShortcuts { .. }),
        CmdSetReplayGain, zeros(9) => Settings(S::SetReplayGain(_)),
        CmdSetShowReplayGainInStatusBar, zeros(1) => Settings(S::SetShowReplayGainInStatusBar(_)),
        CmdTogglePlayNext, zeros(12) => QueueAt { command: Q::TogglePlayNext(_), .. },
        CmdClearPlayNext, zeros(0) => Queue(Q::ClearPlayNext),
        CmdJumpTo, zeros(12) => QueueAt { command: Q::JumpTo(_), .. },
        CmdSetQueueSearchQuery, None => QueueSearch { seq: 0x1234_abcd, query } if query == "café",
        CmdSetLastFmNowPlayingShortTracks, zeros(1) =>
            Settings(S::SetLastFmNowPlayingShortTracks(_)),
        CmdSetLastFmSendScrobblesAtPlayEnd, zeros(1) =>
            Settings(S::SetLastFmSendScrobblesAtPlayEnd(_)),
        CmdSetStopAfterCurrent, zeros(9) => Playback(P::SetStopAfterCurrent { .. }),
        CmdSaveQueueAsPlaylist, zeros(12) => SaveQueueAsPlaylist { .. },
        CmdSetAudioOutput, zeros(9) => Settings(S::SetAudioOutput(_)),
        CmdSetSpectralPlot, zeros(4) => Analysis(A::SetSpectralPlot(_)),
        CmdSetFrequencyLegend, zeros(1) => Settings(S::SetShowFrequencyLegend(_)),
        CmdSelectAudioTrack, zeros(12) => Playback(P::SelectAudioTrack { .. }),
        CmdSetIncludeVideos, zeros(1) => Settings(S::SetIncludeVideos(_)),
        CmdBeginScrub, Some(&[1; 32]) => Playback(P::Scrub(ScrubCommand::Begin { .. })),
        CmdScrubRate, Some(&[1; 16]) => Playback(P::Scrub(ScrubCommand::Rate { .. })),
        CmdEndScrub, Some(&[1; 8]) => Playback(P::Scrub(ScrubCommand::End { .. })),
        CmdSetChannelLevel, None =>
            Playback(P::ChannelLevels(ChannelLevelChange { track_token: TOKEN, adjustment: Some((3, 121)) })),
        CmdResetChannelLevels, None =>
            Playback(P::ChannelLevels(ChannelLevelChange { track_token: TOKEN, adjustment: None })),
        CmdSetMoggMode, None =>
            Playback(P::SetMoggMode { track_token: TOKEN, mode: MoggChannelMode::Automatic }),
        CmdSetChannelPan, None =>
            Playback(P::ChannelPans(ChannelPanChange { track_token: TOKEN, adjustment: Some((6, -87)) })),
        CmdResetChannelPans, None =>
            Playback(P::ChannelPans(ChannelPanChange { track_token: TOKEN, adjustment: None })),
    }
    assert!(ids.is_empty(), "untested Qt commands: {ids:?}");
}

#[test]
fn rust_frames_for_qt() {
    let failure = QuitSaveFailure {
        settings: true,
        queue: false,
        scrobbles: true,
        reasons: vec![
            QuitSaveReason {
                cause: SaveCause::NoSpace,
                folder: Some("/test/é".into()),
            },
            QuitSaveReason {
                cause: SaveCause::Busy,
                folder: None,
            },
        ],
        details: vec!["full".into(), "busy".into()],
    };
    assert_eq!(
        encode_state_saved_event(0x1234_5678, &Err(failure)),
        bytes("SectionStateSaved")
    );

    let search = QueueSearchFrame {
        seq: 0x1234_abcd,
        revision: TOKEN,
        best: Some(7),
        rows: vec![2, 7, 9000],
    };
    assert_eq!(
        encode_queue_search_event(&search),
        bytes("SectionQueueSearch")
    );

    let mut snapshot = sample_snapshot();
    let playback = &mut snapshot.playback;
    playback.current = None;
    playback.track_token = TOKEN;
    playback.playback_marker = Some(Duration::from_millis(1250));
    playback.marker_play_serial = 12;
    playback.muted_channels_mask = 2;
    playback.soloed_channels_mask = 8;
    playback.channel_levels = vec![0, 12, 121].into();
    playback.mogg_mode = MoggChannelMode::Automatic;
    playback.stereo_mix = crate::playback::StereoMix::Unpositioned(6);
    playback.channel_pans = vec![-87, 100].into();
    assert_eq!(
        encode_packet(&[(SECTION_PLAYBACK, encode_playback_section(&snapshot))]),
        bytes("SectionPlayback")
    );
}
