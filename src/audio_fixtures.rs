// SPDX-License-Identifier: GPL-3.0-or-later

//! Short mono tones shared by playback, analysis and metadata tests.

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
