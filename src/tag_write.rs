// SPDX-License-Identifier: GPL-3.0-or-later

//! Saving edited tags without losing what was not edited.
//!
//! Callers read files through lofty's generic [`Tag`], which loses details
//! that [`save_tag`] restores before writing.

use std::collections::HashSet;
use std::fs::File;
use std::path::Path;

use lofty::ape::{ApeItem, ApeTag};
use lofty::config::{ParseOptions, WriteOptions};
use lofty::error::LoftyError;
use lofty::file::{AudioFile, FileType};
use lofty::id3::v2::{Id3v2Tag, Id3v2Version};
use lofty::mp4::{Atom, AtomData, AtomIdent, Ilst};
use lofty::ogg::{OggPictureStorage, VorbisComments};
use lofty::picture::PictureInformation;
use lofty::prelude::{SplitTag, TagExt};
use lofty::tag::{ItemKey, Tag, TagItem, TagType};

use crate::edit_failure::{EditFailure, EditStep};
use crate::safe_save::{rewrite_if_unchanged, FileRevision};
use crate::vorbis_comment_scan::skipped_comments;

/// Discovery supplies read-only metadata for formats without a native
/// writer. Refuse before a tag edit or an album-wide artwork change.
pub(crate) fn check_editable_format(path: &Path) -> Result<(), String> {
    if crate::video::is_video(path) || crate::metadata::uses_discoverer(path) {
        return Err(format!(
            "Tags in {} files are read-only in Ferrous.",
            crate::metadata::format_label_for_extension(path)
        ));
    }
    Ok(())
}

/// Save `tag`, as read from `path` and then edited, back into the file.
///
/// The file is replaced through [`rewrite_if_unchanged`], so a failure
/// leaves it unchanged. Two details of the original file are kept:
///
/// * The `ID3v2` version. lofty writes `ID3v2.4` by default, which some
///   older players cannot read; files read as v2.3 (or v2.2, which lofty
///   cannot write) are written as v2.3.
/// * Everything in Vorbis comments, APE tags, and MP4 `ilst` atoms that the
///   edit did not change. The generic tag drops unknown items of the first
///   two, and keeps only the first value of each MP4 atom and the first MP4
///   picture, so the edit is applied to the file's own tag instead. See
///   [`Changes`] for how an edit is told apart from what the generic tag lost.
///
/// lofty does not read some Vorbis comments, such as ones whose value is
/// not UTF-8, or some FLAC picture blocks, so its own tag cannot keep them.
/// Such files are not saved.
///
/// # Errors
///
/// Returns a message when the file cannot be read, the tag cannot be
/// written without losing what it holds, or the file cannot be replaced.
/// The file is unchanged then.
pub(crate) fn save_tag(
    path: &Path,
    file_type: FileType,
    tag: &Tag,
    original: FileRevision,
) -> Result<FileRevision, EditFailure> {
    let describe = |err: &LoftyError| format!("failed to save tags for {}: {err}", path.display());
    let mut tag = tag.clone();
    let write_options = if writes_id3v23(path, file_type, tag.tag_type())? {
        describe_pictures(&mut tag);
        WriteOptions::new().use_id3v23(true)
    } else {
        WriteOptions::new()
    };
    // Edit before the file is touched, so a refused edit leaves it unchanged.
    let native = read_native_tag(path, file_type, tag.tag_type()).map_err(|err| describe(&err))?;
    // Checked for FLAC files without comments too: writing the new comments
    // replaces their picture blocks.
    if tag.tag_type() == TagType::VorbisComments {
        let refuse = |err: String| format!("failed to save tags for {}: {err}", path.display());
        if let Some(refusal) = skipped_comments(path, file_type)
            .map_err(refuse)?
            .save_refusal()
        {
            return Err(EditFailure::cannot_preserve_tags(refuse(refusal)));
        }
    }
    let edited = match native {
        Some(NativeTag::Vorbis(original)) => {
            Some(NativeTag::Vorbis(edit_vorbis_comments(original, &tag)))
        }
        Some(NativeTag::Ape(original)) => Some(NativeTag::Ape(edit_ape_tag(original, &tag))),
        Some(NativeTag::Ilst(original)) => Some(NativeTag::Ilst(
            edit_ilst(original, &tag).map_err(|err| {
                EditFailure::cannot_preserve_tags(format!(
                    "failed to save tags for {}: {err}",
                    path.display()
                ))
            })?,
        )),
        None => None,
    };
    rewrite_if_unchanged(path, original, |file| {
        match edited {
            Some(NativeTag::Vorbis(edited)) => edited.save_to(file, write_options),
            Some(NativeTag::Ape(edited)) => edited.save_to(file, write_options),
            Some(NativeTag::Ilst(edited)) => edited.save_to(file, write_options),
            None => tag.save_to(file, write_options),
        }
        .map_err(|err| EditFailure::lofty(EditStep::Write, &err, describe(&err)))
    })
}

/// Whether [`save_tag`] writes a tag of `tag_type` into `path` as `ID3v2.3`:
/// for an `ID3v2` tag where the file's tag is v2.3 or v2.2.
///
/// # Errors
///
/// Returns a message when the file's `ID3v2` tag cannot be read.
pub(crate) fn writes_id3v23(
    path: &Path,
    file_type: FileType,
    tag_type: TagType,
) -> Result<bool, String> {
    if tag_type != TagType::Id3v2 {
        return Ok(false);
    }
    id3v2_version(path, file_type)
        .map(|version| matches!(version, Some(Id3v2Version::V2 | Id3v2Version::V3)))
        .map_err(|err| format!("failed to save tags for {}: {err}", path.display()))
}

/// lofty 0.24 ends a missing picture description with one zero byte, but
/// `ID3v2.3` stores it as UTF-16, which needs two, and the picture frame can no
/// longer be read. An empty description is written correctly and reads back
/// as missing.
fn describe_pictures(tag: &mut Tag) {
    for index in 0..tag.pictures().len() {
        if tag.pictures()[index].description().is_none() {
            let mut picture = tag.pictures()[index].clone();
            picture.set_description(Some(String::new()));
            tag.set_picture(index, picture);
        }
    }
}

/// What one item of a file's own tag becomes in the generic tag.
#[derive(Debug, Default)]
struct Mapping {
    keys: Vec<ItemKey>,
    pictures: bool,
}

/// Numbers and their totals, which MP4 and APE tags store together in one
/// item, such as a `trkn` atom or a `Track` item of `3/12`.
const NUMBER_PAIRS: [(ItemKey, ItemKey); 2] = [
    (ItemKey::TrackNumber, ItemKey::TrackTotal),
    (ItemKey::DiscNumber, ItemKey::DiscTotal),
];

impl Mapping {
    /// The mapping of a native tag holding a single item, given as the
    /// generic tag lofty converts it to.
    ///
    /// The generic tag shows no key for an empty half of a number pair, but
    /// the item holds its place: a new total replaces the item, so it has to
    /// be rewritten with the number.
    fn of(tag: &Tag) -> Self {
        let mut keys = tag.items().map(TagItem::key).collect::<Vec<_>>();
        for (number, total) in NUMBER_PAIRS {
            let has_number = keys.contains(&number);
            let has_total = keys.contains(&total);
            if has_number && !has_total {
                keys.push(total);
            } else if has_total && !has_number {
                keys.push(number);
            }
        }
        Self {
            keys,
            pictures: !tag.pictures().is_empty(),
        }
    }
}

/// The parts of a generic tag an edit changed.
///
/// The edited tag is compared with the generic tag the file's own tag
/// converts to now, which is what the caller read and edited. Keys whose
/// items are the same in both were not edited, even where the generic tag
/// shows less than the file holds, so the file's own items for them are
/// kept byte for byte. Items for the changed keys are rewritten from the
/// edited tag. An item that holds several keys, such as an MP4 track number
/// and total, is rewritten whole when any of them changed, even one it holds
/// no value for; see [`Mapping::of`].
#[derive(Debug)]
struct Changes {
    keys: HashSet<ItemKey>,
    pictures: bool,
}

impl Changes {
    fn between(original: &Tag, edited: &Tag) -> Self {
        let keys = original
            .items()
            .chain(edited.items())
            .map(TagItem::key)
            .filter(|&key| !original.get_items(key).eq(edited.get_items(key)))
            .collect();
        Self {
            keys,
            pictures: original.pictures() != edited.pictures(),
        }
    }

    fn touches(&self, mapping: &Mapping) -> bool {
        (self.pictures && mapping.pictures)
            || mapping.keys.iter().any(|key| self.keys.contains(key))
    }

    /// Which native items the edit replaces. Every key of a replaced item is
    /// rewritten, so the other items with those keys are replaced too.
    fn replaced(&mut self, mappings: &[Mapping]) -> Vec<bool> {
        let mut replaced = vec![false; mappings.len()];
        loop {
            let mut grew = false;
            for (mapping, replaced) in mappings.iter().zip(&mut replaced) {
                if !*replaced && self.touches(mapping) {
                    *replaced = true;
                    for key in &mapping.keys {
                        grew |= self.keys.insert(*key);
                    }
                }
            }
            if !grew {
                return replaced;
            }
        }
    }

    /// The items and pictures of `edited` that replace the native ones.
    fn edited_part(&self, edited: &Tag) -> Tag {
        let mut part = Tag::new(edited.tag_type());
        for item in edited
            .items()
            .filter(|item| self.keys.contains(&item.key()))
        {
            part.push_unchecked(item.clone());
        }
        if self.pictures {
            for picture in edited.pictures() {
                part.push_picture(picture.clone());
            }
        }
        part
    }
}

/// Merge native items: kept items stay in place, and the new items for a key
/// take the place of the first replaced item that held it, through `adopt`.
/// New items for keys the tag did not hold go at the end.
fn place_items<T>(
    original: impl IntoIterator<Item = ((T, Mapping), bool)>,
    new: impl IntoIterator<Item = (T, Mapping)>,
    adopt: impl Fn(&T, T) -> T,
) -> Vec<T> {
    let mut new = new.into_iter().map(Some).collect::<Vec<_>>();
    let mut merged = Vec::new();
    for ((item, mapping), replaced) in original {
        if !replaced {
            merged.push(item);
            continue;
        }
        for slot in &mut new {
            let belongs = slot.as_ref().is_some_and(|(_, new_mapping)| {
                new_mapping
                    .keys
                    .first()
                    .is_some_and(|key| mapping.keys.contains(key))
            });
            if let Some((new_item, _)) = slot.take_if(|_| belongs) {
                merged.push(adopt(&item, new_item));
            }
        }
    }
    merged.extend(new.into_iter().flatten().map(|(item, _)| item));
    merged
}

/// Vorbis comments have no generic key for the vendor string, so lofty shows
/// it as the encoder when no `ENCODER` comment exists, and writes the first
/// encoder value back as the vendor. The vendor is never changed here: an
/// edited encoder is written as `ENCODER` comments.
const VORBIS_ENCODER_KEY: &str = "ENCODER";

fn edit_vorbis_comments(mut original: VorbisComments, edited: &Tag) -> VorbisComments {
    let mut changes = Changes::between(&original.clone().into(), edited);
    let items = original
        .items()
        .map(|(key, value)| (key.to_string(), value.to_string()))
        .collect::<Vec<_>>();
    let mappings = items
        .iter()
        .map(|(key, value)| vorbis_mapping(key, value))
        .collect::<Vec<_>>();
    let replaced = changes.replaced(&mappings);
    let mut part = changes.edited_part(edited);
    let encoders = part
        .get_strings(ItemKey::EncoderSoftware)
        .map(str::to_string)
        .collect::<Vec<_>>();
    part.remove_key(ItemKey::EncoderSoftware);
    let mut converted = VorbisComments::from(part);
    let new = converted
        .take_items()
        .chain(
            encoders
                .into_iter()
                .map(|value| (VORBIS_ENCODER_KEY.to_string(), value)),
        )
        .map(|(key, value)| {
            let mapping = vorbis_mapping(&key, &value);
            ((key, value), mapping)
        });
    // Keys are case-insensitive, so an edited comment keeps its spelling.
    let mut merged = place_items(
        items.into_iter().zip(mappings).zip(replaced),
        new,
        |(key, _), (_, value)| (key.clone(), value),
    );
    if merged.iter().all(|(key, _)| pushable_vorbis_key(key)) {
        drop(original.take_items());
    } else {
        // lofty reads and writes comments with an empty name but will not
        // push them, so the comments are not taken out. Splitting removes
        // the ones with a generic key and keeps the others, which are never
        // replaced, in order. The rest follow them.
        let pictures = original.remove_pictures();
        original = original.split_tag().0.into();
        for (picture, info) in pictures {
            // Cannot fail: the information is given, not read from the picture.
            let _ = original.insert_picture(picture, Some(info));
        }
        merged.retain(|(key, value)| !vorbis_mapping(key, value).keys.is_empty());
    }
    for (key, value) in merged {
        original.push(key, value);
    }
    if changes.pictures {
        let previous = original.remove_pictures();
        for picture in edited.pictures() {
            // Kept pictures keep their information. lofty's conversion drops
            // a picture whose information it cannot read from the image.
            let info = previous
                .iter()
                .find(|(kept, _)| kept == picture)
                .map_or_else(
                    || PictureInformation::from_picture(picture).unwrap_or_default(),
                    |(_, info)| *info,
                );
            // Cannot fail: the information is given, not read from the picture.
            let _ = original.insert_picture(picture.clone(), Some(info));
        }
    }
    original
}

fn pushable_vorbis_key(key: &str) -> bool {
    let mut single = VorbisComments::new();
    single.push(key.to_string(), String::new());
    !single.is_empty()
}

fn vorbis_mapping(key: &str, value: &str) -> Mapping {
    let mut single = VorbisComments::new();
    single.push(key.to_string(), value.to_string());
    // No generic key has a name lofty will not push, such as an empty one.
    // The split below would show only the vendor string, as the encoder.
    if single.is_empty() {
        return Mapping::default();
    }
    let (remainder, tag) = single.split_tag();
    // The split adds the vendor string after the comment's own item, which
    // stays in the remainder when lofty has no generic key for it.
    let key = tag.items().next().map(TagItem::key);
    Mapping {
        keys: key
            .filter(|_| remainder.items().len() == 0)
            .into_iter()
            .collect(),
        pictures: false,
    }
}

/// Edit the APE tag. An edited item keeps the key spelling and read-only flag
/// of the item it replaces, since the flag describes the item rather than its
/// value; unedited items keep their flags too.
fn edit_ape_tag(original: ApeTag, edited: &Tag) -> ApeTag {
    let mut changes = Changes::between(&original.clone().into(), edited);
    let read_only = original.read_only;
    let items = original.into_iter().collect::<Vec<_>>();
    let mappings = items.iter().map(ape_mapping).collect::<Vec<_>>();
    let mut replaced = changes.replaced(&mappings);
    let new = ApeTag::from(changes.edited_part(edited))
        .into_iter()
        .collect::<Vec<_>>();
    // An APE tag holds one item per key, so a new item, such as a cover,
    // also replaces an item lofty has no generic key for.
    for (item, replaced) in items.iter().zip(&mut replaced) {
        *replaced |= new
            .iter()
            .any(|new_item| new_item.key().eq_ignore_ascii_case(item.key()));
    }
    let new = new.into_iter().map(|item| {
        let mapping = ape_mapping(&item);
        (item, mapping)
    });
    let mut merged = ApeTag::new();
    merged.read_only = read_only;
    let items = items.into_iter().zip(mappings).zip(replaced);
    for item in place_items(items, new, adopt_ape_item) {
        merged.insert(item);
    }
    merged
}

fn adopt_ape_item(old: &ApeItem, new: ApeItem) -> ApeItem {
    let mut item = ApeItem::new(old.key().to_string(), new.value().clone()).unwrap_or(new);
    item.read_only = old.read_only;
    item
}

fn ape_mapping(item: &ApeItem) -> Mapping {
    let mut single = ApeTag::new();
    single.insert(item.clone());
    Mapping::of(&single.into())
}

/// Edit the MP4 `ilst`. Atoms the edit did not change keep all their values.
///
/// # Errors
///
/// Returns a message when kept UTF-16 text cannot be written without merging
/// atoms or changing which value is read; see [`utf16_text_as_utf8`].
fn edit_ilst(mut original: Ilst, edited: &Tag) -> Result<Ilst, String> {
    let mut changes = Changes::between(&original.clone().into(), edited);
    let mappings = (&original)
        .into_iter()
        .map(|atom| {
            let mut single = Ilst::new();
            single.replace_atom(atom.clone());
            Mapping::of(&single.into())
        })
        .collect::<Vec<_>>();
    let mut replaced = changes.replaced(&mappings);
    let new = Ilst::from(changes.edited_part(edited));
    // A new atom also replaces one with its identifier that lofty has no
    // generic key for, so the two are not merged into one atom.
    for (atom, replaced) in (&original).into_iter().zip(&mut replaced) {
        *replaced |= (&new)
            .into_iter()
            .any(|new_atom| new_atom.ident() == atom.ident());
    }
    let kept_mappings = mappings
        .into_iter()
        .zip(&replaced)
        .filter(|&(_, &replaced)| !replaced)
        .map(|(mapping, _)| mapping)
        .collect::<Vec<_>>();
    let mut replaced = replaced.into_iter();
    original.retain(|_| !replaced.next().unwrap_or_default());
    let mut original = utf16_text_as_utf8(original, &kept_mappings)?;
    // Inserting merges the values of atoms with the same identifier, as the
    // edited tag holds one item per value.
    for atom in new {
        original.insert(atom);
    }
    Ok(original)
}

/// lofty 0.24 writes UTF-16 text as UTF-8 bytes marked as UTF-16, which reads
/// back as other text. Kept UTF-16 values are written as UTF-8 instead, with
/// the same text, as the generic tag writes them. `mappings` holds the mapping
/// of each atom of `ilst`, in order.
///
/// lofty cannot change an atom in place, and inserting an atom merges it into
/// an atom with its identifier. When no identifier repeats, which is the
/// common case, nothing can merge, so the `ilst` is rebuilt in its order with
/// each UTF-16 atom converted where it was. Every atom keeps its place, so the
/// first atom read for a generic key stays the same.
///
/// When identifiers repeat, rebuilding would merge those atoms, whose
/// boundaries players read. Only the UTF-16 atoms are then taken out,
/// converted, and put back at the end; the others stay as they are. Putting
/// an atom back merges it into another atom with its identifier, and moving
/// it can change which value is read first for a generic key it shares with
/// another atom, such as `----:com.apple.iTunes:BPM` and
/// `----:com.apple.iTunes:bpm`. If a UTF-16 atom shares its identifier or a
/// generic key with any other atom, the save is refused.
fn utf16_text_as_utf8(mut ilst: Ilst, mappings: &[Mapping]) -> Result<Ilst, String> {
    let is_utf16 = |atom: &Atom<'_>| atom.data().any(|data| matches!(data, AtomData::UTF16(_)));
    let as_utf8 = |atom: Atom<'static>| {
        let ident = atom.ident().clone().into_owned();
        let data = atom
            .into_data()
            .map(|data| match data {
                AtomData::UTF16(text) => AtomData::UTF8(text),
                data => data,
            })
            .collect();
        // Every atom read holds at least one value.
        Atom::from_collection(ident, data)
    };
    if !(&ilst).into_iter().any(is_utf16) {
        return Ok(ilst);
    }
    let atoms = (&ilst).into_iter().collect::<Vec<_>>();
    let repeats = atoms.iter().enumerate().any(|(index, atom)| {
        atoms[..index]
            .iter()
            .any(|earlier| earlier.ident() == atom.ident())
    });
    if !repeats {
        let mut rebuilt = Ilst::new();
        for atom in ilst {
            let atom = if is_utf16(&atom) {
                as_utf8(atom)
            } else {
                Some(atom)
            };
            if let Some(atom) = atom {
                rebuilt.insert(atom);
            }
        }
        return Ok(rebuilt);
    }

    for ((index, atom), mapping) in atoms.iter().enumerate().zip(mappings) {
        if !is_utf16(atom) {
            continue;
        }
        let others = atoms.iter().zip(mappings).enumerate();
        for (_, (other, other_mapping)) in others.filter(|&(other, _)| other != index) {
            if other.ident() == atom.ident() {
                return Err(format!(
                    "the existing tag has more than one {} atom and one of them holds \
                     UTF-16 text, which cannot be saved without merging them",
                    describe_atom(atom.ident())
                ));
            }
            if mapping
                .keys
                .iter()
                .any(|key| other_mapping.keys.contains(key))
            {
                return Err(format!(
                    "the existing tag's {} atom holds UTF-16 text and is read as the \
                     same field as its {} atom, so it cannot be saved without changing \
                     which of them is read",
                    describe_atom(atom.ident()),
                    describe_atom(other.ident())
                ));
            }
        }
    }
    let utf16 = atoms
        .into_iter()
        .filter(|atom| is_utf16(atom))
        .cloned()
        .collect::<Vec<_>>();
    ilst.retain(|atom| !is_utf16(atom));
    for atom in utf16.into_iter().filter_map(as_utf8) {
        ilst.insert(atom);
    }
    Ok(ilst)
}

/// An atom identifier as players show it, such as `©ART` or
/// `----:com.apple.iTunes:CUSTOM`.
fn describe_atom(ident: &AtomIdent<'_>) -> String {
    match ident {
        AtomIdent::Fourcc(fourcc) => fourcc.iter().copied().map(char::from).collect(),
        AtomIdent::Freeform { mean, name } => format!("----:{mean}:{name}"),
    }
}

fn id3v2_version(path: &Path, file_type: FileType) -> Result<Option<Id3v2Version>, LoftyError> {
    fn read_version<T: AudioFile>(
        path: &Path,
        id3v2: impl FnOnce(&T) -> Option<&Id3v2Tag>,
    ) -> Result<Option<Id3v2Version>, LoftyError> {
        let options = ParseOptions::new()
            .read_properties(false)
            .read_cover_art(false);
        read(path, options, |file: T| {
            id3v2(&file).map(Id3v2Tag::original_version)
        })
    }

    // These are the formats where ID3v2 is a writable tag.
    match file_type {
        FileType::Mpeg => read_version(path, lofty::mpeg::MpegFile::id3v2),
        FileType::Aac => read_version(path, lofty::aac::AacFile::id3v2),
        FileType::Aiff => read_version(path, lofty::iff::aiff::AiffFile::id3v2),
        FileType::Wav => read_version(path, lofty::iff::wav::WavFile::id3v2),
        _ => Ok(None),
    }
}

/// A file's own tag of a type whose generic conversion loses items or values.
enum NativeTag {
    Vorbis(VorbisComments),
    Ape(ApeTag),
    Ilst(Ilst),
}

fn read_native_tag(
    path: &Path,
    file_type: FileType,
    tag_type: TagType,
) -> Result<Option<NativeTag>, LoftyError> {
    // Same options as the generic read, so the conversions match the edited tag.
    let options = ParseOptions::new().read_properties(false);
    let vorbis = |tag: Option<VorbisComments>| tag.map(NativeTag::Vorbis);
    let ape = |tag: Option<ApeTag>| tag.map(NativeTag::Ape);
    Ok(match (file_type, tag_type) {
        (FileType::Flac, TagType::VorbisComments) => {
            vorbis(read(path, options, |mut file: lofty::flac::FlacFile| {
                // FLAC keeps pictures in their own blocks. The generic tag
                // shows them after the comments' own pictures, and writing
                // the comments writes all of them as blocks.
                let pictures = file.remove_pictures();
                file.remove_vorbis_comments().map(|mut comments| {
                    for (picture, info) in pictures {
                        // Cannot fail: the information is given, not read
                        // from the picture.
                        let _ = comments.insert_picture(picture, Some(info));
                    }
                    comments
                })
            })?)
        }
        (FileType::Vorbis, TagType::VorbisComments) => {
            vorbis(read(path, options, |mut file: lofty::ogg::VorbisFile| {
                Some(file.remove_vorbis_comments())
            })?)
        }
        (FileType::Opus, TagType::VorbisComments) => {
            vorbis(read(path, options, |mut file: lofty::ogg::OpusFile| {
                Some(file.remove_vorbis_comments())
            })?)
        }
        (FileType::Speex, TagType::VorbisComments) => {
            vorbis(read(path, options, |mut file: lofty::ogg::SpeexFile| {
                Some(file.remove_vorbis_comments())
            })?)
        }
        (FileType::Ape, TagType::Ape) => {
            ape(read(path, options, |mut file: lofty::ape::ApeFile| {
                file.remove_ape()
            })?)
        }
        (FileType::Mpc, TagType::Ape) => ape(read(
            path,
            options,
            |mut file: lofty::musepack::MpcFile| file.remove_ape(),
        )?),
        (FileType::WavPack, TagType::Ape) => ape(read(
            path,
            options,
            |mut file: lofty::wavpack::WavPackFile| file.remove_ape(),
        )?),
        (FileType::Mp4, TagType::Mp4Ilst) => {
            read(path, options, |mut file: lofty::mp4::Mp4File| {
                file.remove_ilst()
            })?
            .map(NativeTag::Ilst)
        }
        _ => None,
    })
}

/// Read `path` as the concrete file type `T` and take what `take` needs from it.
/// A new tag of `tag_type` for a file that has none, holding what `shown`,
/// the tag readers show, holds.
///
/// A tag written with only some items would otherwise hide the rest of
/// `shown`, such as the title of an MP3 with only `ID3v1`. Items `tag_type`
/// cannot store are dropped, except a `Year`, which `ID3v1` holds and
/// `ID3v2` cannot: it becomes the recording date, which `ID3v2.4` writes as
/// `TDRC` and `ID3v2.3` as `TYER`.
pub(crate) fn seeded_tag(shown: Option<&Tag>, tag_type: TagType) -> Tag {
    let Some(shown) = shown else {
        return Tag::new(tag_type);
    };
    let mut seeded = shown.clone();
    if ItemKey::Year.map_key(tag_type).is_none()
        && ItemKey::RecordingDate.map_key(tag_type).is_some()
        && seeded.get(ItemKey::RecordingDate).is_none()
    {
        if let Some(year) = seeded.get_string(ItemKey::Year).map(str::to_string) {
            seeded.remove_key(ItemKey::Year);
            seeded.insert_text(ItemKey::RecordingDate, year);
        }
    }
    seeded.re_map(tag_type);
    seeded
}

fn read<T: AudioFile, R>(
    path: &Path,
    options: ParseOptions,
    take: impl FnOnce(T) -> R,
) -> Result<R, LoftyError> {
    let mut file = File::open(path)?;
    Ok(take(crate::panic_guard::guard_tag_read(path, || {
        T::read_from(&mut file, options)
    })?))
}

/// Audio frames for MP3 fixtures.
#[cfg(test)]
pub(crate) const TEST_MP3: &[u8] = include_bytes!("analysis/fixtures/seek-tone.mp3");

/// Write a FLAC stream with the given Vorbis comments and no audio frames.
#[cfg(test)]
pub(crate) fn write_test_flac(path: &Path, comments: &[(&str, &str)]) {
    use crate::vorbis_comment_scan::fixtures;

    let comments = comments
        .iter()
        .map(|(key, value)| format!("{key}={value}").into_bytes())
        .collect::<Vec<_>>();
    let comments = comments.iter().map(Vec::as_slice).collect::<Vec<_>>();
    let block = fixtures::comment_block(&comments);
    std::fs::write(path, fixtures::flac(&[&block])).expect("write FLAC fixture");
}

/// Write an MP3 with an ID3v2.3 tag holding a full recording date and a cover.
#[cfg(test)]
pub(crate) fn write_test_mp3_with_id3v23(path: &Path) {
    std::fs::write(path, TEST_MP3).expect("write MP3 fixture");
    let mut tag = Tag::new(TagType::Id3v2);
    tag.insert_text(ItemKey::TrackTitle, "Old".to_string());
    tag.insert_text(ItemKey::TrackArtist, "Artist".to_string());
    tag.insert_text(ItemKey::AlbumTitle, "Album".to_string());
    tag.insert_text(ItemKey::RecordingDate, "1997-05-12".to_string());
    tag.insert_text(ItemKey::OriginalReleaseDate, "1995".to_string());
    // Most tagged files have covers without a description.
    tag.push_picture(
        lofty::picture::Picture::unchecked(b"\xff\xd8\xff\xd9".to_vec())
            .mime_type(lofty::picture::MimeType::Jpeg)
            .pic_type(lofty::picture::PictureType::CoverFront)
            .description("")
            .build(),
    );
    tag.save_to_path(path, WriteOptions::new().use_id3v23(true))
        .expect("write ID3v2.3 tag");
    assert_eq!(&std::fs::read(path).expect("read fixture")[..4], b"ID3\x03");
}

/// Write an MP3 whose only tag is an `ID3v1` tag holding `items`.
#[cfg(test)]
pub(crate) fn write_test_mp3_with_only_id3v1(path: &Path, items: &[(ItemKey, &str)]) {
    use lofty::file::TaggedFileExt;

    std::fs::write(path, TEST_MP3).expect("write MP3 fixture");
    TagType::Id3v2
        .remove_from_path(path)
        .expect("strip ID3v2 tag");
    let mut tag = Tag::new(TagType::Id3v1);
    for (key, value) in items {
        tag.insert_text(*key, (*value).to_string());
    }
    tag.save_to_path(path, WriteOptions::new())
        .expect("write ID3v1 tag");
    let tagged = lofty::read_from_path(path).expect("read fixture");
    assert!(tagged.tag(TagType::Id3v2).is_none());
}

/// Write an MP4 (ALAC) file holding `ilst`.
#[cfg(test)]
pub(crate) fn write_test_mp4(path: &Path, ilst: &Ilst) {
    std::fs::write(path, include_bytes!("analysis/fixtures/tag-tone.m4a")).expect("write MP4");
    ilst.save_to_path(path, WriteOptions::new())
        .expect("write ilst");
}

/// Write an Opus file holding `comments`.
#[cfg(test)]
pub(crate) fn write_test_opus(path: &Path, comments: &VorbisComments) {
    std::fs::write(path, include_bytes!("analysis/fixtures/tag-tone.opus")).expect("write Opus");
    comments
        .save_to_path(path, WriteOptions::new())
        .expect("write Vorbis comments");
}

/// Write a WavPack file holding `tag`.
#[cfg(test)]
pub(crate) fn write_test_wavpack(path: &Path, tag: &ApeTag) {
    std::fs::write(path, include_bytes!("analysis/fixtures/tag-tone.wv")).expect("write WavPack");
    tag.save_to_path(path, WriteOptions::new())
        .expect("write APE tag");
}

/// Write a Monkey's Audio file holding `tag`: a version 3.99 header for one
/// frame of 8 kHz mono audio, and no audio data.
#[cfg(test)]
pub(crate) fn write_test_monkeys_audio(path: &Path, tag: &ApeTag) {
    let mut bytes = b"MAC ".to_vec();
    bytes.extend_from_slice(&3990_u16.to_le_bytes());
    // The descriptor, which ends 52 bytes into the file.
    let mut descriptor = [0_u8; 46];
    descriptor[2..6].copy_from_slice(&52_u32.to_le_bytes());
    bytes.extend_from_slice(&descriptor);
    // The header: compression level, flags, blocks per frame, blocks in
    // the final frame, frames, bits per sample, channels, and sample rate.
    bytes.extend_from_slice(&2000_u16.to_le_bytes());
    bytes.extend_from_slice(&0_u16.to_le_bytes());
    bytes.extend_from_slice(&73_728_u32.to_le_bytes());
    bytes.extend_from_slice(&800_u32.to_le_bytes());
    bytes.extend_from_slice(&1_u32.to_le_bytes());
    bytes.extend_from_slice(&16_u16.to_le_bytes());
    bytes.extend_from_slice(&1_u16.to_le_bytes());
    bytes.extend_from_slice(&8000_u32.to_le_bytes());
    std::fs::write(path, bytes).expect("write Monkey's Audio");
    tag.save_to_path(path, WriteOptions::new())
        .expect("write APE tag");
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::vorbis_comment_scan::fixtures;
    use lofty::file::TaggedFileExt;
    use lofty::mp4::{AtomIdent, DataType, Mp4File};
    use lofty::ogg::OpusFile;
    use lofty::picture::{MimeType, Picture, PictureType};
    use lofty::prelude::Accessor;
    use lofty::tag::ItemValue;
    use lofty::wavpack::WavPackFile;
    use std::path::PathBuf;
    use std::time::{SystemTime, UNIX_EPOCH};

    fn save_tag(path: &Path, file_type: FileType, tag: &Tag) -> Result<(), EditFailure> {
        super::save_tag(path, file_type, tag, FileRevision::read(path)?).map(|_| ())
    }

    fn test_dir(name: &str) -> PathBuf {
        // Tests run in parallel, and two can ask in the same nanosecond:
        // the count keeps their directories apart.
        static NEXT_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_or(0, |duration| duration.as_nanos());
        let dir = std::env::temp_dir().join(format!(
            "ferrous-tag-write-{name}-{}-{nanos}-{}",
            std::process::id(),
            NEXT_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
        ));
        std::fs::create_dir_all(&dir).expect("create test dir");
        dir
    }

    fn picture(data: &[u8]) -> Picture {
        Picture::unchecked(data.to_vec())
            .mime_type(MimeType::Jpeg)
            .pic_type(PictureType::CoverFront)
            .build()
    }

    /// Replace the pictures of the generic tag read from `path`, as the
    /// artwork action does, and save it.
    fn save_with_picture(path: &Path, data: &[u8]) {
        let tagged = lofty::read_from_path(path).expect("read tags");
        let mut tag = tagged.primary_tag().cloned().expect("primary tag");
        while !tag.pictures().is_empty() {
            tag.remove_picture(0);
        }
        tag.push_picture(picture(data));
        save_tag(path, tagged.file_type(), &tag).expect("save tags");
    }

    #[test]
    fn picture_edits_keep_every_mp4_value() {
        let dir = test_dir("mp4-picture");
        let path = dir.join("song.m4a");
        let artist = AtomIdent::Fourcc(*b"\xa9ART");
        let mut ilst = Ilst::new();
        ilst.insert(
            Atom::from_collection(
                artist.clone(),
                vec![AtomData::UTF8("A".into()), AtomData::UTF8("B".into())],
            )
            .expect("artists"),
        );
        ilst.insert_picture(picture(b"old"));
        write_test_mp4(&path, &ilst);

        save_with_picture(&path, b"new");

        let mut file = File::open(&path).expect("open MP4");
        let ilst = Mp4File::read_from(&mut file, ParseOptions::new())
            .expect("parse MP4")
            .ilst()
            .cloned()
            .expect("ilst");
        let artists = ilst.get(&artist).expect("artists").data().count();
        assert_eq!(artists, 2);
        let pictures = ilst.pictures().expect("pictures").collect::<Vec<_>>();
        assert_eq!(pictures.len(), 1);
        assert_eq!(pictures[0].data(), b"new");
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn picture_edits_keep_every_vorbis_comment() {
        let dir = test_dir("opus-picture");
        let path = dir.join("song.opus");
        let mut comments = VorbisComments::new();
        for (key, value) in [("ARTIST", "A"), ("ENCODER", "Encoder X"), ("ARTIST", "B")] {
            comments.push(key.to_string(), value.to_string());
        }
        comments
            .insert_picture(picture(b"old"), Some(PictureInformation::default()))
            .expect("add picture");
        write_test_opus(&path, &comments);

        save_with_picture(&path, b"new");

        let mut file = File::open(&path).expect("open Opus");
        let after = OpusFile::read_from(&mut file, ParseOptions::new())
            .expect("parse Opus")
            .vorbis_comments()
            .clone();
        let items = after.items().collect::<Vec<_>>();
        assert_eq!(
            items,
            [("ARTIST", "A"), ("ENCODER", "Encoder X"), ("ARTIST", "B")]
        );
        assert_eq!(after.pictures().len(), 1);
        assert_eq!(after.pictures()[0].0.data(), b"new");
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn picture_edits_replace_the_ape_cover_and_keep_flags() {
        let dir = test_dir("wavpack-picture");
        let path = dir.join("song.wv");
        let mut artist =
            ApeItem::new("Artist".into(), ItemValue::Text("A\0B".into())).expect("artist");
        artist.read_only = true;
        let mut tag = ApeTag::new();
        tag.insert(artist.clone());
        tag.insert(
            ApeItem::new(
                "Cover Art (Front)".into(),
                ItemValue::Binary(picture(b"old").as_ape_bytes()),
            )
            .expect("cover"),
        );
        write_test_wavpack(&path, &tag);

        save_with_picture(&path, b"new");

        let mut file = File::open(&path).expect("open WavPack");
        let after = WavPackFile::read_from(&mut file, ParseOptions::new())
            .expect("parse WavPack")
            .ape()
            .cloned()
            .expect("APE tag");
        assert_eq!(after.get("Artist"), Some(&artist));
        let cover = after.get("Cover Art (Front)").expect("cover").value();
        assert_eq!(cover, &ItemValue::Binary(picture(b"new").as_ape_bytes()));
        assert_eq!(after.into_iter().count(), 2);
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    /// Files of each Vorbis comment format holding `comments` byte for byte.
    fn vorbis_comment_files(dir: &Path, comments: &[&[u8]]) -> Vec<PathBuf> {
        let block = fixtures::comment_block(comments);
        [
            ("song.flac", fixtures::flac(&[&block])),
            ("song.opus", fixtures::opus(comments)),
            ("song.ogg", fixtures::vorbis(comments)),
        ]
        .into_iter()
        .map(|(name, bytes)| {
            let path = dir.join(name);
            std::fs::write(&path, bytes).expect("write fixture");
            path
        })
        .collect()
    }

    fn save_title(path: &Path, title: &str) -> Result<(), String> {
        let tagged = lofty::read_from_path(path).expect("read tags");
        let mut tag = tagged.primary_tag().cloned().expect("primary tag");
        tag.set_title(title.to_string());
        save_tag(path, tagged.file_type(), &tag).map_err(String::from)
    }

    #[test]
    fn saves_that_would_delete_unreadable_vorbis_comments_are_refused() {
        let dir = test_dir("vorbis-unreadable");
        let comments: [&[u8]; 5] = [
            b"TITLE=Old",
            b"N\xc3\x84ME=non-ASCII name",
            b"no separator",
            b"ARTIST=\xff not UTF-8",
            b"ALBUM=Album",
        ];
        for path in vorbis_comment_files(&dir, &comments) {
            let before = std::fs::read(&path).expect("read file");

            let error = save_title(&path, "New").expect_err("title save");

            assert!(error.contains(&path.display().to_string()), "{error}");
            assert!(
                error.ends_with(
                    "3 comments in this file can't be read safely (1 with an invalid name, \
                     1 without \"=\", 1 with a value that is not UTF-8); saving would delete them"
                ),
                "{error}"
            );
            assert_eq!(std::fs::read(&path).expect("read file"), before);
            // A cover change goes through the same check.
            let tagged = lofty::read_from_path(&path).expect("read tags");
            let mut tag = tagged.primary_tag().cloned().expect("primary tag");
            tag.push_picture(picture(b"new"));
            let error = save_tag(&path, tagged.file_type(), &tag)
                .expect_err("cover save")
                .to_string();
            assert!(error.contains("can't be read safely"), "{error}");
            assert_eq!(std::fs::read(&path).expect("read file"), before);
        }
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn files_with_readable_vorbis_comments_still_save() {
        let dir = test_dir("vorbis-readable");
        let comments: [&[u8]; 3] = [b"TITLE=Old", b"=empty name", b"ALBUM=Album"];
        for path in vorbis_comment_files(&dir, &comments) {
            save_title(&path, "New").expect("title save");

            let tagged = lofty::read_from_path(&path).expect("read tags");
            let tag = tagged.primary_tag().expect("primary tag");
            assert_eq!(tag.title().as_deref(), Some("New"), "{}", path.display());
            let mut file = File::open(&path).expect("open file");
            let options = ParseOptions::new();
            let comments = match tagged.file_type() {
                FileType::Flac => lofty::flac::FlacFile::read_from(&mut file, options)
                    .expect("parse FLAC")
                    .vorbis_comments()
                    .cloned()
                    .expect("comments"),
                FileType::Opus => OpusFile::read_from(&mut file, options)
                    .expect("parse Opus")
                    .vorbis_comments()
                    .clone(),
                _ => lofty::ogg::VorbisFile::read_from(&mut file, options)
                    .expect("parse Vorbis")
                    .vorbis_comments()
                    .clone(),
            };
            // Comments with an empty name go first; see edit_vorbis_comments.
            assert_eq!(
                comments.items().collect::<Vec<_>>(),
                [("", "empty name"), ("TITLE", "New"), ("ALBUM", "Album")],
                "{}",
                path.display()
            );
        }
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    /// Set the title of the generic tag read from `path`, or of a new one
    /// when the file has none, as the tag editor does, and save it.
    fn save_title_creating_tag(path: &Path, title: &str) -> Result<(), String> {
        let tagged = lofty::read_from_path(path).expect("read tags");
        let mut tag = tagged
            .primary_tag()
            .cloned()
            .unwrap_or_else(|| Tag::new(tagged.primary_tag_type()));
        tag.set_title(title.to_string());
        save_tag(path, tagged.file_type(), &tag).map_err(String::from)
    }

    #[test]
    fn saves_that_would_delete_unreadable_flac_picture_blocks_are_refused() {
        let dir = test_dir("flac-unreadable-picture");
        let comments = fixtures::comment_block(&[b"TITLE=Old"]);
        let readable = fixtures::picture_block(b"cover");
        let malformed = fixtures::malformed_picture_block();
        let with_comments = dir.join("comments.flac");
        std::fs::write(
            &with_comments,
            fixtures::flac_blocks(&[
                (fixtures::VORBIS_COMMENT, &comments),
                (fixtures::PICTURE, &readable),
                (fixtures::PICTURE, &malformed),
            ]),
        )
        .expect("write FLAC");
        // Without a comment block, the new comments are written as a new tag.
        let picture_only = dir.join("picture-only.flac");
        std::fs::write(
            &picture_only,
            fixtures::flac_blocks(&[(fixtures::PICTURE, &malformed)]),
        )
        .expect("write FLAC");
        for path in [with_comments, picture_only] {
            let before = std::fs::read(&path).expect("read file");

            let error = save_title_creating_tag(&path, "New").expect_err("title save");

            assert!(error.contains(&path.display().to_string()), "{error}");
            assert!(
                error.ends_with(
                    "1 picture block in this file can't be read safely; saving would delete it"
                ),
                "{error}"
            );
            assert_eq!(std::fs::read(&path).expect("read file"), before);
        }
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn files_with_readable_flac_picture_blocks_still_save() {
        let dir = test_dir("flac-readable-picture");
        let path = dir.join("song.flac");
        let comments = fixtures::comment_block(&[b"TITLE=Old"]);
        let readable = fixtures::picture_block(b"cover");
        std::fs::write(
            &path,
            fixtures::flac_blocks(&[
                (fixtures::VORBIS_COMMENT, &comments),
                (fixtures::PICTURE, &readable),
            ]),
        )
        .expect("write FLAC");

        save_title(&path, "New").expect("title save");

        let mut file = File::open(&path).expect("open file");
        let flac =
            lofty::flac::FlacFile::read_from(&mut file, ParseOptions::new()).expect("parse FLAC");
        assert_eq!(
            flac.vorbis_comments().and_then(|tag| tag.get("TITLE")),
            Some("New")
        );
        let pictures = flac.pictures();
        assert_eq!(pictures.len(), 1);
        assert_eq!(pictures[0].0.data(), b"cover");
        assert_eq!(pictures[0].0.pic_type(), PictureType::CoverFront);
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn truncated_flac_picture_blocks_fail_to_save_without_a_change() {
        let dir = test_dir("flac-truncated-picture");
        let path = dir.join("song.flac");
        let comments = fixtures::comment_block(&[b"TITLE=Old"]);
        let readable = fixtures::picture_block(b"cover");
        let bytes = fixtures::flac_blocks(&[
            (fixtures::VORBIS_COMMENT, &comments),
            (fixtures::PICTURE, &readable),
        ]);
        std::fs::write(&path, &bytes[..bytes.len() - 1]).expect("write FLAC");
        let tag = {
            let mut tag = Tag::new(TagType::VorbisComments);
            tag.set_title("New".to_string());
            tag
        };
        let before = std::fs::read(&path).expect("read file");

        let error = save_tag(&path, FileType::Flac, &tag)
            .expect_err("truncated save")
            .to_string();

        assert!(error.contains(&path.display().to_string()), "{error}");
        assert_eq!(std::fs::read(&path).expect("read file"), before);
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn malformed_vorbis_comments_fail_to_save_without_a_change() {
        let dir = test_dir("vorbis-malformed");
        let mut block = fixtures::comment_block(&[b"TITLE=Old"]);
        // The comment claims more bytes than the block holds.
        block[20..24].copy_from_slice(&1000_u32.to_le_bytes());
        let path = dir.join("song.flac");
        std::fs::write(&path, fixtures::flac(&[&block])).expect("write FLAC");
        let before = std::fs::read(&path).expect("read file");

        let error = save_tag(&path, FileType::Flac, &Tag::new(TagType::VorbisComments))
            .expect_err("malformed save")
            .to_string();

        assert!(error.starts_with("failed to save tags for "), "{error}");
        assert_eq!(std::fs::read(&path).expect("read file"), before);
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn edited_vorbis_encoder_keeps_comments_with_an_empty_name() {
        let dir = test_dir("flac-empty-name-encoder");
        let path = dir.join("song.flac");
        write_test_flac(&path, &[("TITLE", "Title"), ("", "keep me")]);
        let mut file = File::open(&path).expect("open FLAC");
        let original = lofty::flac::FlacFile::read_from(&mut file, ParseOptions::new())
            .expect("parse FLAC")
            .vorbis_comments()
            .cloned()
            .expect("comments");
        assert_eq!(original.items().len(), 2);
        let mut edited = Tag::from(original.clone());
        edited.insert_text(ItemKey::EncoderSoftware, "Encoder X".to_string());

        let merged = edit_vorbis_comments(original, &edited);

        assert_eq!(merged.vendor(), "ferrous-test");
        assert_eq!(
            merged.items().collect::<Vec<_>>(),
            [
                ("", "keep me"),
                ("TITLE", "Title"),
                ("ENCODER", "Encoder X")
            ]
        );
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn edited_vorbis_encoder_becomes_a_comment_and_keeps_the_vendor() {
        let mut original = VorbisComments::new();
        original.set_vendor("vendor".to_string());
        original.push("TITLE".to_string(), "Title".to_string());
        let mut edited = Tag::from(original.clone());
        assert_eq!(edited.get_string(ItemKey::EncoderSoftware), Some("vendor"));
        edited.insert_text(ItemKey::EncoderSoftware, "Encoder X".to_string());

        let merged = edit_vorbis_comments(original, &edited);

        assert_eq!(merged.vendor(), "vendor");
        assert_eq!(
            merged.items().collect::<Vec<_>>(),
            [("TITLE", "Title"), ("ENCODER", "Encoder X")]
        );
        assert_eq!(Tag::from(merged).title().as_deref(), Some("Title"));
    }

    /// The formats a number pair is saved through: the native MP4 and APE
    /// edits, which store a number and its total in one item, the Vorbis
    /// edit, which stores them apart, and lofty's `ID3v2` writer.
    #[derive(Clone, Copy, Debug)]
    enum PairFormat {
        Mp4,
        Ape,
        Vorbis,
        Id3v23,
        Id3v24,
    }

    impl PairFormat {
        const ALL: [Self; 5] = [
            Self::Mp4,
            Self::Ape,
            Self::Vorbis,
            Self::Id3v23,
            Self::Id3v24,
        ];

        /// Write a file titled `Old` that holds the given halves of `pair`.
        fn write(
            self,
            dir: &Path,
            (number_key, total_key): (ItemKey, ItemKey),
            (number, total): (Option<&str>, Option<&str>),
        ) -> PathBuf {
            let tag_type = match self {
                Self::Mp4 => TagType::Mp4Ilst,
                Self::Ape => TagType::Ape,
                Self::Vorbis => TagType::VorbisComments,
                Self::Id3v23 | Self::Id3v24 => TagType::Id3v2,
            };
            let mut tag = Tag::new(tag_type);
            tag.insert_text(ItemKey::TrackTitle, "Old".to_string());
            for (key, value) in [(number_key, number), (total_key, total)] {
                if let Some(value) = value {
                    tag.insert_text(key, value.to_string());
                }
            }
            let extension = match self {
                Self::Mp4 => "m4a",
                Self::Ape => "wv",
                Self::Vorbis => "flac",
                Self::Id3v23 | Self::Id3v24 => "mp3",
            };
            let path = dir.join(format!("{self:?}.{extension}"));
            match self {
                Self::Mp4 => write_test_mp4(&path, &tag.into()),
                Self::Ape => write_test_wavpack(&path, &tag.into()),
                Self::Vorbis => {
                    let comments = VorbisComments::from(tag);
                    write_test_flac(&path, &comments.items().collect::<Vec<_>>());
                }
                Self::Id3v23 | Self::Id3v24 => {
                    std::fs::write(&path, TEST_MP3).expect("write MP3 fixture");
                    let options = WriteOptions::new().use_id3v23(matches!(self, Self::Id3v23));
                    tag.save_to_path(&path, options).expect("write ID3v2 tag");
                }
            }
            path
        }
    }

    #[derive(Clone, Copy, Debug)]
    enum Half {
        Keep,
        Set(&'static str),
        Clear,
    }

    type Pair = (Option<&'static str>, Option<&'static str>);

    /// The pair before the edit, the edits of the number and the total, and
    /// the pair after it.
    const PAIR_EDITS: [(Pair, Half, Half, Pair); 7] = [
        // Only the total changes.
        (
            (Some("3"), Some("12")),
            Half::Keep,
            Half::Set("14"),
            (Some("3"), Some("14")),
        ),
        // Only the number changes.
        (
            (Some("3"), Some("12")),
            Half::Set("4"),
            Half::Keep,
            (Some("4"), Some("12")),
        ),
        // One half is cleared.
        (
            (Some("3"), Some("12")),
            Half::Clear,
            Half::Keep,
            (None, Some("12")),
        ),
        (
            (Some("3"), Some("12")),
            Half::Keep,
            Half::Clear,
            (Some("3"), None),
        ),
        // A missing half is added.
        (
            (Some("3"), None),
            Half::Keep,
            Half::Set("12"),
            (Some("3"), Some("12")),
        ),
        (
            (None, Some("12")),
            Half::Set("4"),
            Half::Keep,
            (Some("4"), Some("12")),
        ),
        // Both halves change.
        (
            (Some("3"), Some("12")),
            Half::Set("4"),
            Half::Set("14"),
            (Some("4"), Some("14")),
        ),
    ];

    /// The halves of `pair` the generic tag read from `path` shows. lofty
    /// writes a missing number as `0` in APE and `ID3v2` pairs.
    fn read_pair(
        path: &Path,
        (number_key, total_key): (ItemKey, ItemKey),
    ) -> (Option<String>, Option<String>) {
        let tagged = lofty::read_from_path(path).expect("read tags");
        let tag = tagged.primary_tag().expect("primary tag");
        let half = |key| {
            tag.get_string(key)
                .map(str::trim)
                .filter(|value| !value.is_empty() && *value != "0")
                .map(str::to_string)
        };
        (half(number_key), half(total_key))
    }

    fn owned((number, total): Pair) -> (Option<String>, Option<String>) {
        (number.map(str::to_string), total.map(str::to_string))
    }

    #[test]
    fn number_pair_edits_keep_the_other_half() {
        let dir = test_dir("number-pairs");
        for format in PairFormat::ALL {
            for pair in NUMBER_PAIRS {
                for (before, number, total, after) in PAIR_EDITS {
                    let path = format.write(&dir, pair, before);
                    assert_eq!(read_pair(&path, pair), owned(before), "{format:?} {pair:?}");
                    let tagged = lofty::read_from_path(&path).expect("read tags");
                    let mut tag = tagged.primary_tag().cloned().expect("primary tag");
                    for (key, half) in [(pair.0, number), (pair.1, total)] {
                        match half {
                            Half::Keep => {}
                            Half::Set(value) => {
                                tag.insert_text(key, value.to_string());
                            }
                            Half::Clear => tag.remove_key(key),
                        }
                    }

                    save_tag(&path, tagged.file_type(), &tag).expect("save tags");

                    assert_eq!(
                        read_pair(&path, pair),
                        owned(after),
                        "{format:?} {pair:?}: {before:?} edited by {number:?} and {total:?}"
                    );
                }
            }
        }
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn unrelated_edits_keep_mp4_number_pairs_byte_for_byte() {
        let dir = test_dir("mp4-pairs-kept");
        let path = dir.join("song.m4a");
        // iTunes writes six bytes for `disk`; lofty writes eight, so a
        // rewritten atom would differ.
        let pairs = [
            (*b"trkn", vec![0, 0, 0, 3, 0, 12, 0, 0]),
            (*b"disk", vec![0, 0, 0, 1, 0, 2]),
        ]
        .map(|(ident, data)| {
            Atom::new(
                AtomIdent::Fourcc(ident),
                AtomData::Unknown {
                    code: DataType::Reserved,
                    data,
                },
            )
        });
        let mut ilst = Ilst::new();
        for atom in &pairs {
            ilst.insert(atom.clone());
        }
        write_test_mp4(&path, &ilst);
        let read_ilst = || {
            let mut file = File::open(&path).expect("open MP4");
            Mp4File::read_from(&mut file, ParseOptions::new())
                .expect("parse MP4")
                .ilst()
                .cloned()
                .expect("ilst")
        };
        for atom in &pairs {
            assert_eq!(read_ilst().get(atom.ident()), Some(atom));
        }

        save_title(&path, "New").expect("title save");

        let after = read_ilst();
        for atom in &pairs {
            assert_eq!(after.get(atom.ident()), Some(atom));
        }
        assert_eq!(Tag::from(after).title().as_deref(), Some("New"));
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }

    #[test]
    fn unrelated_edits_keep_ape_number_pairs_byte_for_byte() {
        let dir = test_dir("ape-pairs-kept");
        let path = dir.join("song.wv");
        // lofty writes numbers without leading zeros, so a rewritten item
        // would differ.
        let mut track =
            ApeItem::new("Track".into(), ItemValue::Text("03/12".into())).expect("track");
        track.read_only = true;
        let disc = ApeItem::new("Disc".into(), ItemValue::Text("01/2".into())).expect("disc");
        let mut tag = ApeTag::new();
        tag.insert(track.clone());
        tag.insert(disc.clone());
        write_test_wavpack(&path, &tag);

        save_title(&path, "New").expect("title save");

        let mut file = File::open(&path).expect("open WavPack");
        let after = WavPackFile::read_from(&mut file, ParseOptions::new())
            .expect("parse WavPack")
            .ape()
            .cloned()
            .expect("APE tag");
        assert_eq!(after.get("Track"), Some(&track));
        assert_eq!(after.get("Disc"), Some(&disc));
        assert_eq!(Tag::from(after).title().as_deref(), Some("New"));
        std::fs::remove_dir_all(dir).expect("remove test dir");
    }
}
