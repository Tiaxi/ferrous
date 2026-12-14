// SPDX-License-Identifier: GPL-3.0-or-later

//! Short tones shared by playback, analysis and metadata tests.

pub(crate) const TONES: &[(&str, &[u8])] = &[
    (
        "tone.aiff",
        include_bytes!("analysis/fixtures/tag-tone.aiff"),
    ),
    (
        "float.aif",
        include_bytes!("analysis/fixtures/tag-tone.aifc"),
    ),
    ("tone.wv", include_bytes!("analysis/fixtures/tag-tone.wv")),
    ("tone.ape", include_bytes!("analysis/fixtures/tag-tone.ape")),
    ("tone.wma", include_bytes!("analysis/fixtures/tag-tone.wma")),
    ("tone.mka", include_bytes!("analysis/fixtures/tag-tone.mka")),
    ("tone.m4b", include_bytes!("analysis/fixtures/tag-tone.m4b")),
    ("tone.au", include_bytes!("analysis/fixtures/tag-tone.au")),
];

/// Channel frequencies in decoded order. Each falls to a quarter of its
/// amplitude halfway through the recording.
pub(crate) const MOGG_HZ: [f64; 10] = [200., 300., 400., 80., 500., 600., 700., 800., 900., 1000.];
pub(crate) const MOGG: [(usize, &[u8]); 3] = [
    (6, include_bytes!("analysis/fixtures/channels-6.mogg")),
    (8, include_bytes!("analysis/fixtures/channels-8.mogg")),
    (10, include_bytes!("analysis/fixtures/channels-10.mogg")),
];
