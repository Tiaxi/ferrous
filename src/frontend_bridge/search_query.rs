// SPDX-License-Identifier: GPL-3.0-or-later

use super::search::normalize_for_search;
use crate::library::KeyedText;
use unicode_normalization::UnicodeNormalization;

/// The normalized text of each field of a track, artist or album a query
/// can match, by key.
pub(super) type SearchFields = KeyedText;

#[derive(Debug)]
pub(super) struct SearchTerm {
    pub(super) field: Option<&'static str>,
    pub(super) value: String,
    pub(super) spelling: String,
}

#[derive(Debug)]
pub(super) struct SearchQuery {
    pub(super) terms: Vec<SearchTerm>,
}

pub(super) fn field_key(name: &str) -> Option<&'static str> {
    match name.to_ascii_lowercase().as_str() {
        "type" => Some("type"),
        "title" => Some("title"),
        "artist" => Some("artist"),
        "album" => Some("album"),
        "albumartist" | "album_artist" | "album-artist" => Some("albumartist"),
        "genre" => Some("genre"),
        "year" => Some("year"),
        "date" => Some("date"),
        "composer" => Some("composer"),
        "conductor" => Some("conductor"),
        "performer" => Some("performer"),
        "label" | "publisher" => Some("label"),
        "comment" => Some("comment"),
        "lyrics" => Some("lyrics"),
        "path" | "filename" => Some("path"),
        "root" => Some("root"),
        "track" => Some("track"),
        "disc" => Some("disc"),
        _ => None,
    }
}

impl SearchQuery {
    pub(super) fn parse(raw: &str) -> Self {
        let mut tokens = Vec::new();
        let mut token = String::new();
        let mut quoted = false;
        for ch in raw.chars() {
            if ch == '"' {
                quoted = !quoted;
            } else if ch.is_whitespace() && !quoted {
                if !token.is_empty() {
                    tokens.push(std::mem::take(&mut token));
                }
            } else {
                token.push(ch);
            }
        }
        if !token.is_empty() {
            tokens.push(token);
        }
        let terms = tokens
            .into_iter()
            .map(|token| {
                if let Some((name, value)) = token.split_once(':') {
                    if let Some(field) = field_key(name) {
                        return SearchTerm {
                            field: Some(field),
                            value: normalize_for_search(value.trim()),
                            spelling: value.trim().nfc().collect::<String>().to_lowercase(),
                        };
                    }
                }
                SearchTerm {
                    field: None,
                    value: normalize_for_search(token.trim()),
                    spelling: token.trim().nfc().collect::<String>().to_lowercase(),
                }
            })
            .collect();
        Self { terms }
    }

    pub(super) fn matches(&self, fields: &SearchFields) -> bool {
        self.matches_with(fields, |_| true, &[])
    }

    pub(super) fn matches_with(
        &self,
        fields: &SearchFields,
        include: impl Fn(&str) -> bool,
        extra: &[(&str, &str)],
    ) -> bool {
        !self.terms.is_empty()
            && self
                .terms
                .iter()
                .filter(|term| term.field != Some("type"))
                .all(|term| {
                    !term.value.is_empty()
                        && (fields
                            .iter()
                            .any(|(field, value)| include(field) && term.matches(field, value))
                            || extra
                                .iter()
                                .any(|(field, value)| term.matches(field, value)))
                })
    }

    pub(super) fn allows_type(&self, row_type: &str) -> bool {
        self.terms
            .iter()
            .filter(|term| term.field == Some("type"))
            .all(|term| term.value == row_type)
    }
}

impl SearchTerm {
    pub(super) fn matches(&self, field: &str, value: &str) -> bool {
        if self.field.is_some_and(|key| key != field) || self.value.is_empty() {
            return false;
        }
        if self.field.is_some() && matches!(field, "year" | "track" | "disc") {
            value.split_whitespace().any(|part| part == self.value)
        } else {
            value.contains(&self.value)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_fields_and_quoted_phrases_without_interpreting_unknown_prefixes() {
        let fields = SearchFields::from_pairs(vec![
            ("albumartist", "vetur ljos"),
            ("year", "1997"),
            ("comment", "anniversary remaster"),
            ("path", "/music/live:oslo.flac"),
        ]);
        assert!(
            SearchQuery::parse("album_artist:\"Vetur Ljós\" year:1997 comment:remaster")
                .matches(&fields)
        );
        assert!(SearchQuery::parse("live:oslo").matches(&fields));
        assert!(!SearchQuery::parse("year:199").matches(&fields));
        assert!(!SearchQuery::parse("artist:remaster").matches(&fields));
        assert!(!SearchQuery::parse("comment:").matches(&fields));
        assert!(!SearchQuery::parse("\"ros sigur\"").matches(&fields));
        assert!(!SearchQuery::parse("\"\"").matches(&fields));
    }
}
