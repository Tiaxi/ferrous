// SPDX-License-Identifier: GPL-3.0-or-later

#include "TagEditorController.h"

#include "BridgeClient.h"
#include "FerrousBridgeFfi.h"
#include "TrackPath.h"

#include <algorithm>
#include <cstdio>
#include <utility>
#include <KLocalizedString>
#include <QFutureWatcher>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QtGlobal>

namespace {

QString readString(const QJsonObject &object, const char *key) {
    return object.value(QLatin1String(key)).toString();
}

QString displayNameForPath(const QString &path) {
    return QFileInfo(TrackPath::displayPath(path)).fileName();
}

// "<done>; <failed>.", as in "Saved 2 files; 1 failed."
QString partialResultText(const QString &done, qsizetype failed) {
    return i18nc("@info:status files done; files that failed", "%1; %2.",
                 done, i18ncp("@info:status", "%1 failed", "%1 failed", failed));
}

// A file's line in plain text: its name and, where it failed, why.
QString fileLine(const QString &name, const QString &error) {
    return error.isEmpty() ? name : QStringLiteral("%1: %2").arg(name, error);
}

// Whether a cause code is about the file's folder, which the details then
// name on a line of their own under it.
bool causeNamesFolder(const QString &code) {
    return code == QLatin1String("folderNotWritable");
}

// A failed save's or rename's cause in plain words, from the code the
// backend sends beside the error (FailureCause in src/edit_failure.rs);
// empty without a code or for one not known here. The error's own words are
// never read for it. A batch's rename stops at the file that failed, which
// gets the system's cause, and the others say what became of them (#741).
// A cause about the folder leads in to it, where `hasFolder`, as the quit
// failure's does.
QString failureCauseText(const QString &code, bool hasFolder) {
    if (code == QLatin1String("folderNotWritable")) {
        return hasFolder
            ? i18nc("@info why files could not be saved, before the folder's path",
                    "You don’t have permission to write in this folder:")
            : i18nc("@info why a file could not be saved", "You don’t have permission to write in this folder.");
    }
    if (code == QLatin1String("fileNotWritable")) {
        return i18nc("@info why a file could not be saved", "You don’t have permission to change this file.");
    }
    if (code == QLatin1String("fileNotReplaceable")) {
        return i18nc("@info why a file could not be saved", "You don’t have permission to replace this file.");
    }
    if (code == QLatin1String("fileNotReadable")) {
        return i18nc("@info why a file could not be saved", "You don’t have permission to read this file.");
    }
    if (code == QLatin1String("readOnlyFileSystem")) {
        return i18nc("@info why a file could not be saved", "The file system is read-only.");
    }
    if (code == QLatin1String("cannotPreserveTags")) {
        return i18nc("@info why a file could not be saved", "Saving would change or delete other data in this file.");
    }
    if (code == QLatin1String("noSpace")) {
        return i18nc("@info why a file could not be saved", "There isn’t enough free space on the disk.");
    }
    if (code == QLatin1String("renameTargetExists")) {
        return i18nc("@info why a rename stopped", "A file with the new name already exists.");
    }
    if (code == QLatin1String("renameNotPermitted")) {
        return i18nc("@info why the file a batch rename stopped at could not be renamed",
                     "Renaming stopped: you don’t have permission.");
    }
    if (code == QLatin1String("renameReadOnlyFileSystem")) {
        return i18nc("@info why the file a batch rename stopped at could not be renamed",
                     "Renaming stopped: a file system is read-only.");
    }
    if (code == QLatin1String("renameNoSpace")) {
        return i18nc("@info why the file a batch rename stopped at could not be renamed",
                     "Renaming stopped: there isn’t enough free space.");
    }
    if (code == QLatin1String("renameStoppedElsewhere")) {
        return i18nc("@info why a file was not renamed with the others",
                     "Not renamed: renaming stopped at another file.");
    }
    if (code == QLatin1String("renameUndone")) {
        return i18nc("@info why a renamed file has its original name again",
                     "Renamed back: renaming stopped at another file.");
    }
    if (code == QLatin1String("renameNotUndone")) {
        return i18nc("@info why a file has a name it was not given",
                     "Renaming stopped at another file, and this file couldn’t be renamed back.");
    }
    return {};
}

// TagMessage in src/tag_editor/mod.rs supplies values separately from the
// diagnostic. Never use a diagnostic, a field label or a path as a code.
QString editMessage(const QJsonObject &item) {
    const QString code = readString(item, "code");
    if (code == QLatin1String("renameStranded")) {
        return i18nc("@info %1 is the file’s current path",
                     "Couldn’t restore the original name. The file is now at “%1”.", readString(item, "location"));
    }
    if (readString(item, "cause") == QLatin1String("fileChanged")) {
        return i18nc("@info why a file could not be saved or renamed",
                     "The file changed since its tags were loaded. Reload the tags before editing it again.");
    }
    if (code == QLatin1String("readTags")) {
        return i18nc("@info", "Couldn’t read the tags.");
    }
    if (code == QLatin1String("changedWhileReading")) {
        return i18nc("@info", "The file changed while its tags were being read. Reload the tags.");
    }
    if (code == QLatin1String("readOnlyFormat")) {
        return i18nc("@info %1 is a file format", "Tags in %1 files are read-only in Ferrous.", readString(item, "format"));
    }
    if (code == QLatin1String("saveTags")) {
        const QString system = readString(item, "system");
        if (system.isEmpty()) {
            const QString cause = failureCauseText(readString(item, "cause"), false);
            return cause.isEmpty() ? i18nc("@info", "Couldn’t save the tags.") : cause;
        }
        const QString path = TrackPath::displayPath(readString(item, "path"));
        if (readString(item, "cause") == QLatin1String("folderNotWritable")) {
            return i18nc("@info folder path, system error", "Couldn’t create a temporary file in %1: %2",
                         QFileInfo(path).absolutePath(), system);
        }
        return i18nc("@info file path, system error", "Couldn’t save the tags in %1: %2", path, system);
    }
    if (code == QLatin1String("invalidYear")) {
        const QString value = readString(item, "value");
        return item.value("id3v23").toBool()
            ? i18nc("@info date entered for an ID3v2.3 tag",
                    "“%1” isn’t a valid date for ID3v2.3. Use a year from 1000 onwards and the format YYYY, YYYY-MM-DD or YYYY-MM-DDTHH:MM.", value)
            : i18nc("@info date entered for a tag",
                    "“%1” isn’t a valid date. Enter a four-digit year or an ISO 8601 date and time.", value);
    }
    if (code == QLatin1String("separateTotal")) {
        return readString(item, "field") == QLatin1String("trackNo")
            ? i18nc("@info", "Enter the track number under Track and the total under Tracks.")
            : i18nc("@info", "Enter the disc number under Disc and the total under Discs.");
    }
    if (code == QLatin1String("invalidNumber")) {
        const QString field = readString(item, "field");
        const QString label = field == QLatin1String("trackNo") ? i18nc("@label tag field", "Track")
            : field == QLatin1String("discNo") ? i18nc("@label tag field", "Disc")
            : field == QLatin1String("totalTracks") ? i18nc("@label tag field", "Tracks")
                                                    : i18nc("@label tag field", "Discs");
        const QString value = readString(item, "value");
        const QString max = QString::number(item.value("max").toInteger());
        return item.value("labels").toBool()
            ? i18nc("@info value, tag field, largest number",
                    "“%1” isn’t valid for %2. Enter a whole number from 1 to %3 or a label such as A1.", value, label, max)
            : i18nc("@info value, tag field, largest number",
                    "“%1” isn’t valid for %2. Enter a whole number from 1 to %3 or leave it empty.", value, label, max);
    }
    if (code == QLatin1String("missingFolder")) {
        return i18nc("@info", "The file has no parent folder.");
    }
    if (code == QLatin1String("missingExtension")) {
        return i18nc("@info", "The file has no usable extension.");
    }
    if (code == QLatin1String("missingTrack")) {
        return i18nc("@info", "Enter a track number to rename the file.");
    }
    if (code == QLatin1String("missingTitle")) {
        return i18nc("@info", "Enter a title to rename the file.");
    }
    if (code == QLatin1String("targetExists")) {
        return i18nc("@info %1 is a path", "“%1” already exists.", TrackPath::displayPath(readString(item, "newPath")));
    }
    if (code == QLatin1String("targetConflict")) {
        return i18nc("@info %1 is a path", "“%1” would have the same name.", TrackPath::displayPath(readString(item, "other")));
    }
    if (code == QLatin1String("renameFile")) {
        return i18nc("@info", "Couldn’t rename the file.");
    }
    if (code == QLatin1String("renameRestored")) {
        return i18nc("@info", "Renaming failed. The file has its original name.");
    }
    if (code == QLatin1String("renamePlanChanged")) {
        return i18nc("@info", "The files changed after the rename preview, so nothing was renamed. Use Rename Files again to see the new names.");
    }
    if (code == QLatin1String("requestFailed")) {
        return i18nc("@info", "The tag editor couldn’t complete the request.");
    }
    return readString(item, "error");
}

QString editError(const QJsonObject &item) {
    const QString message = editMessage(item);
    const QString system = readString(item, "system");
    // Save errors already include the folder or file and the system reason.
    if (system.isEmpty() || readString(item, "code") == QLatin1String("saveTags")) return message;
    return i18nc("@info tag error and system reason", "%1 (%2)", message, system);
}

// The failures in the order of their lines.
void sortFailures(QVector<TagEditorFailure> &failures) {
    std::sort(failures.begin(), failures.end(), [](const TagEditorFailure &a, const TagEditorFailure &b) {
        return fileLine(a.name, a.error) < fileLine(b.name, b.error);
    });
}

// The details of an action: a section of the files it failed for, which
// comes first, as whoever opens the details wants that, and one of the
// files it did; each a heading, its files, each by name with the error
// apart and, where it is known, its cause in plain words, with the folder
// where the cause is about it, and whether it lists failures, which the
// Details window sets apart.
QVariantList buildActionDetails(const QStringList &successLines, const QVector<TagEditorFailure> &failures) {
    const auto item = [](const QString &name, const QString &error, const QString &cause, const QString &folder) {
        QVariantMap values{{QStringLiteral("name"), name}, {QStringLiteral("error"), error}};
        const bool namesFolder = causeNamesFolder(cause) && !folder.isEmpty();
        if (const QString text = failureCauseText(cause, namesFolder); !text.isEmpty()) {
            values.insert(QStringLiteral("cause"), text);
            if (namesFolder) {
                values.insert(QStringLiteral("folder"), folder);
            }
        }
        return values;
    };
    QVariantList sections;
    if (!failures.isEmpty()) {
        QVariantList items;
        items.reserve(failures.size());
        for (const TagEditorFailure &failure : failures) {
            items.push_back(item(failure.name, failure.error, failure.cause, failure.folder));
        }
        sections.push_back(QVariantMap{{QStringLiteral("heading"), i18nc("@title list of files", "Failed:")},
                                       {QStringLiteral("items"), items},
                                       {QStringLiteral("failed"), true}});
    }
    if (!successLines.isEmpty()) {
        QVariantList items;
        items.reserve(successLines.size());
        for (const QString &line : successLines) {
            items.push_back(item(line, QString(), QString(), QString()));
        }
        sections.push_back(QVariantMap{{QStringLiteral("heading"), i18nc("@title list of files", "Succeeded:")},
                                       {QStringLiteral("items"), items},
                                       {QStringLiteral("failed"), false}});
    }
    return sections;
}

// The details as plain text: each heading over its files' lines, indented,
// and a blank line between sections.
QString actionDetailsText(const QVariantList &sections) {
    QStringList texts;
    texts.reserve(sections.size());
    for (const QVariant &section : sections) {
        const QVariantMap map = section.toMap();
        QStringList lines{map.value(QStringLiteral("heading")).toString()};
        const QVariantList items = map.value(QStringLiteral("items")).toList();
        for (const QVariant &item : items) {
            const QVariantMap file = item.toMap();
            lines.push_back(QStringLiteral("  ")
                            + fileLine(file.value(QStringLiteral("name")).toString(),
                                       file.value(QStringLiteral("error")).toString()));
        }
        texts.push_back(lines.join(QLatin1Char('\n')));
    }
    return texts.join(QStringLiteral("\n\n"));
}

TagEditorRowState rowFromJson(const QJsonObject &object) {
    TagEditorRowState row;
    row.path = readString(object, "path");
    row.fileRevision = readString(object, "fileRevision");
    row.fileName = readString(object, "fileName");
    row.directory = readString(object, "directory");
    row.formatKind = readString(object, "formatKind");
    row.title = readString(object, "title");
    row.artist = readString(object, "artist");
    row.album = readString(object, "album");
    row.albumArtist = readString(object, "albumArtist");
    row.genre = readString(object, "genre");
    row.year = readString(object, "year");
    row.trackNo = readString(object, "trackNo");
    row.discNo = readString(object, "discNo");
    row.totalTracks = readString(object, "totalTracks");
    row.totalDiscs = readString(object, "totalDiscs");
    row.comment = readString(object, "comment");
    row.originalTitle = row.title;
    row.originalArtist = row.artist;
    row.originalAlbum = row.album;
    row.originalAlbumArtist = row.albumArtist;
    row.originalGenre = row.genre;
    row.originalYear = row.year;
    row.originalTrackNo = row.trackNo;
    row.originalDiscNo = row.discNo;
    row.originalTotalTracks = row.totalTracks;
    row.originalTotalDiscs = row.totalDiscs;
    row.originalComment = row.comment;
    const QJsonObject extraValues = object.value(QStringLiteral("extraValues")).toObject();
    for (auto it = extraValues.constBegin(); it != extraValues.constEnd(); ++it) {
        QStringList values;
        for (const QJsonValue &value : it.value().toArray()) {
            values.push_back(value.toString());
        }
        if (!values.isEmpty()) {
            row.extraValues.insert(it.key(), values);
        }
    }
    return row;
}

QJsonObject rowToJson(const TagEditorRowState &row) {
    QJsonObject object;
    object.insert(QStringLiteral("path"), row.path);
    object.insert(QStringLiteral("fileRevision"), row.fileRevision);
    object.insert(QStringLiteral("fileName"), row.fileName);
    object.insert(QStringLiteral("directory"), row.directory);
    object.insert(QStringLiteral("formatKind"), row.formatKind);
    object.insert(QStringLiteral("title"), row.title);
    object.insert(QStringLiteral("artist"), row.artist);
    object.insert(QStringLiteral("album"), row.album);
    object.insert(QStringLiteral("albumArtist"), row.albumArtist);
    object.insert(QStringLiteral("genre"), row.genre);
    object.insert(QStringLiteral("year"), row.year);
    object.insert(QStringLiteral("trackNo"), row.trackNo);
    object.insert(QStringLiteral("discNo"), row.discNo);
    object.insert(QStringLiteral("totalTracks"), row.totalTracks);
    object.insert(QStringLiteral("totalDiscs"), row.totalDiscs);
    object.insert(QStringLiteral("comment"), row.comment);
    return object;
}

QByteArray buildPathBlob(const QStringList &paths) {
    QJsonArray entries;
    for (const QString &path : paths) {
        QJsonObject object;
        object.insert(QStringLiteral("path"), path);
        entries.push_back(object);
    }
    return QJsonDocument(entries).toJson(QJsonDocument::Compact);
}

QByteArray buildSelectionBlob(const QVariantList &selections) {
    return QJsonDocument::fromVariant(QVariant(selections)).toJson(QJsonDocument::Compact);
}

QByteArray buildSaveBlob(const QVector<TagEditorRowState> &rows) {
    QJsonArray rowArray;
    for (const TagEditorRowState &row : rows) {
        if (!row.dirty) {
            continue;
        }
        // The backend writes only these fields and keeps everything else in the file.
        QJsonObject object = rowToJson(row);
        object.insert(
            QStringLiteral("changedFields"),
            QJsonArray::fromStringList(TagEditorTableModel::changedFields(row)));
        rowArray.push_back(object);
    }
    QJsonObject root;
    root.insert(QStringLiteral("rows"), rowArray);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QString nytTitleCaseWord(const QString &word) {
    QString out = word.toLower();
    bool capitalizeNext = true;
    for (int i = 0; i < out.size(); ++i) {
        if (capitalizeNext && out[i].isLetterOrNumber()) {
            out[i] = out[i].toUpper();
            capitalizeNext = false;
        } else if (out[i] == QLatin1Char('-')) {
            capitalizeNext = true;
        }
    }
    return out;
}

bool isNytSmallWord(const QString &word) {
    static const QSet<QString> smallWords{
        QStringLiteral("a"),   QStringLiteral("an"),  QStringLiteral("and"),
        QStringLiteral("as"),  QStringLiteral("at"),  QStringLiteral("but"),
        QStringLiteral("by"),  QStringLiteral("en"),  QStringLiteral("for"),
        QStringLiteral("if"),  QStringLiteral("in"),  QStringLiteral("of"),
        QStringLiteral("on"),  QStringLiteral("or"),  QStringLiteral("the"),
        QStringLiteral("to"),  QStringLiteral("v"),   QStringLiteral("vs"),
        QStringLiteral("via"),
    };
    return smallWords.contains(word);
}

struct TitleCaseToken {
    QString text;
    bool isWord{false};
};

bool followsStrongBreak(const QVector<TitleCaseToken> &tokens, int tokenIndex) {
    for (int i = tokenIndex - 1; i >= 0; --i) {
        if (tokens[i].isWord) {
            break;
        }
        if (tokens[i].text.contains(QLatin1Char(':'))
            || tokens[i].text.contains(QLatin1Char('?'))
            || tokens[i].text.contains(QLatin1Char('!')))
        {
            return true;
        }
    }
    return false;
}

QString nytHyphenTitleCase(const QString &word, bool firstWord, bool lastWord, bool afterBreak) {
    const QStringList parts = word.split(QLatin1Char('-'));
    if (parts.isEmpty()) {
        return word;
    }

    QStringList outParts;
    outParts.reserve(parts.size());
    for (int i = 0; i < parts.size(); ++i) {
        const QString lowered = parts[i].toLower();
        if (i == 0) {
            if (!firstWord && !lastWord && !afterBreak && isNytSmallWord(lowered)) {
                outParts.push_back(lowered);
            } else {
                outParts.push_back(nytTitleCaseWord(parts[i]));
            }
            continue;
        }

        const QString previousLowered = parts[i - 1].toLower();
        const bool doubledVowelPrefix = previousLowered.size() >= 2
            && previousLowered.size() <= 3
            && !previousLowered.isEmpty()
            && !lowered.isEmpty()
            && previousLowered.back() == lowered.front()
            && QStringLiteral("aeiou").contains(previousLowered.back());
        if (i == 1 && doubledVowelPrefix) {
            outParts.push_back(lowered);
            continue;
        }
        outParts.push_back(nytTitleCaseWord(parts[i]));
    }
    return outParts.join(QLatin1Char('-'));
}

QString englishTitleCaseText(const QString &text) {
    QVector<TitleCaseToken> tokens;
    QString current;
    bool inWord = false;
    const auto flushCurrent = [&tokens, &current, &inWord]() {
        if (current.isEmpty()) {
            return;
        }
        tokens.push_back(TitleCaseToken{current, inWord});
        current.clear();
    };

    for (const QChar ch : text) {
        const bool wordChar = ch.isLetterOrNumber() || ch == QLatin1Char('\'');
        if (current.isEmpty()) {
            current.append(ch);
            inWord = wordChar;
            continue;
        }
        if (wordChar == inWord) {
            current.append(ch);
            continue;
        }
        flushCurrent();
        current.append(ch);
        inWord = wordChar;
    }
    flushCurrent();

    QVector<int> wordIndices;
    for (int i = 0; i < tokens.size(); ++i) {
        if (tokens[i].isWord) {
            wordIndices.push_back(i);
        }
    }
    if (wordIndices.isEmpty()) {
        return text;
    }

    for (int wordPosition = 0; wordPosition < wordIndices.size(); ++wordPosition) {
        const int tokenIndex = wordIndices[wordPosition];
        const bool firstWord = wordPosition == 0;
        const bool lastWord = wordPosition == wordIndices.size() - 1;
        const bool afterBreak = followsStrongBreak(tokens, tokenIndex);
        const QString lowered = tokens[tokenIndex].text.toLower();
        if (tokens[tokenIndex].text.contains(QLatin1Char('-'))) {
            tokens[tokenIndex].text = nytHyphenTitleCase(
                tokens[tokenIndex].text,
                firstWord,
                lastWord,
                afterBreak);
        } else if (!firstWord && !lastWord && !afterBreak && isNytSmallWord(lowered)) {
            tokens[tokenIndex].text = lowered;
        } else {
            tokens[tokenIndex].text = nytTitleCaseWord(tokens[tokenIndex].text);
        }
    }

    QString out;
    for (const TitleCaseToken &token : tokens) {
        out.append(token.text);
    }
    return out;
}

QString finnishCapitalizeText(const QString &text) {
    const QString lowered = text.toLower();
    if (lowered.isEmpty()) {
        return lowered;
    }
    QString out = lowered;
    out[0] = out[0].toUpper();
    return out;
}

QString genreCapitalizeText(const QString &text) {
    return finnishCapitalizeText(text);
}

QString paddedNumber(int value, int width) {
    return QString::number(value).rightJustified(width, QLatin1Char('0'));
}

struct GroupInfo {
    int startIndex{0};
    int rowCount{0};
};

QVector<GroupInfo> buildGroups(
    const QVector<int> &rows,
    const TagEditorTableModel &model,
    bool resetOnFolder,
    bool resetOnDiscChange)
{
    QVector<GroupInfo> groups;
    if (rows.isEmpty()) {
        return groups;
    }

    GroupInfo current;
    current.startIndex = rows[0];
    current.rowCount = 1;
    QString previousDirectory = model.fieldValue(rows[0], QStringLiteral("directory"));
    QString previousDisc = model.fieldValue(rows[0], QStringLiteral("discNo"));

    for (int i = 1; i < rows.size(); ++i) {
        const int rowIndex = rows[i];
        const QString directory = model.fieldValue(rowIndex, QStringLiteral("directory"));
        const QString disc = model.fieldValue(rowIndex, QStringLiteral("discNo"));
        const bool folderChanged = resetOnFolder && directory != previousDirectory;
        const bool discChanged = resetOnDiscChange
            && !disc.isEmpty()
            && !previousDisc.isEmpty()
            && disc != previousDisc;
        if (folderChanged || discChanged) {
            groups.push_back(current);
            current = GroupInfo{rowIndex, 1};
        } else {
            current.rowCount += 1;
        }
        previousDirectory = directory;
        previousDisc = disc;
    }
    groups.push_back(current);
    return groups;
}

} // namespace

TagEditorController::TagEditorController(BridgeClient *bridge, QObject *parent)
    : QObject(parent)
    , m_bridge(bridge)
    , m_tableModel(this) {
    connect(&m_tableModel, &TagEditorTableModel::dirtyStateChanged, this, &TagEditorController::dirtyChanged);
    connect(&m_tableModel, &TagEditorTableModel::rowErrorsChanged, this, &TagEditorController::rowErrorsChanged);
    connect(&m_tableModel, &TagEditorTableModel::rowsChanged, this, &TagEditorController::bulkSummaryChanged);
    m_workerPool = new QThreadPool();
}

TagEditorController::~TagEditorController() {
    // Pending results are dropped with the watchers; only the workers remain.
    ++m_operationGeneration;
    if (m_workerPool->waitForDone(kExitWaitMs)) {
        delete m_workerPool;
        return;
    }
    // Deleting the pool would wait for the stalled operation, so it is left
    // to end with the process. Tag saves and renames replace each file in one
    // rename, so the file keeps its old tags or gets its new ones.
    std::fprintf(stderr,
                 "[ferrous] a tag editor file operation was still running at exit; "
                 "its changes may not have been saved\n");
}

QByteArray TagEditorController::executeOperation(Operation operation, const QByteArray &payload,
                                                 const RenameGate &renameGate) {
    const auto *data = reinterpret_cast<const std::uint8_t *>(payload.constData());
    const auto size = static_cast<std::size_t>(payload.size());
    std::size_t len = 0;
    std::uint8_t *raw = nullptr;
    switch (operation) {
    case Operation::Load: raw = ferrous_ffi_tag_editor_load(data, size, &len); break;
    case Operation::Save: raw = ferrous_ffi_tag_editor_save(data, size, &len); break;
    case Operation::Rename:
        // Through the gate, the bridge learns of the renames in order with imports.
        raw = renameGate ? ferrous_ffi_rename_gate_rename(renameGate.get(), data, size, &len)
                         : ferrous_ffi_tag_editor_rename(data, size, &len);
        break;
    case Operation::PreviewRename:
        raw = ferrous_ffi_tag_editor_preview_rename(data, size, &len);
        break;
    }
    QByteArray response;
    if (raw != nullptr) {
        response = QByteArray(reinterpret_cast<const char *>(raw), static_cast<qsizetype>(len));
        ferrous_ffi_tag_editor_free_buffer(raw, len);
    }
    return response;
}

void TagEditorController::runOperation(Operation operation, const QByteArray &payload,
                                       std::function<void(const QByteArray &)> apply) {
    const quint64 generation = ++m_operationGeneration;
    RenameGate renameGate;
    if (operation == Operation::Rename && m_bridge != nullptr) renameGate = m_bridge->renameGate();
    auto *watcher = new QFutureWatcher<QByteArray>(this);
    connect(watcher, &QFutureWatcher<QByteArray>::finished, this,
            [this, watcher, generation, apply = std::move(apply)]() {
        watcher->deleteLater();
        if (generation == m_operationGeneration) apply(watcher->result());
    });
    // The worker owns its input, function, and gate reference; it never accesses a
    // controller or bridge.
    watcher->setFuture(
        QtConcurrent::run(m_workerPool, m_executeOperation, operation, payload, renameGate));
}

QObject *TagEditorController::tableModel() const {
    return const_cast<TagEditorTableModel *>(&m_tableModel);
}

bool TagEditorController::isOpen() const {
    return m_open;
}

bool TagEditorController::loading() const {
    return m_loading;
}

bool TagEditorController::saving() const {
    return m_saving;
}

bool TagEditorController::dirty() const {
    return m_tableModel.hasDirtyRows();
}

QString TagEditorController::statusText() const {
    return m_statusText;
}

QString TagEditorController::statusDetails() const {
    return m_statusDetails;
}

QVariantList TagEditorController::statusDetailSections() const {
    return m_statusDetailSections;
}

bool TagEditorController::hasRowErrors() const {
    return m_tableModel.hasRowErrors();
}

bool TagEditorController::statusIsError() const {
    return m_statusIsError;
}

int TagEditorController::selectedCount() const {
    return static_cast<int>(m_selectedRows.size());
}

QStringList TagEditorController::operationFiles() const {
    return m_operationFiles;
}

bool TagEditorController::openForPaths(const QStringList &paths) {
    if (m_loading || m_saving) {
        return false;
    }

    QStringList sanitized;
    sanitized.reserve(paths.size());
    for (const QString &path : paths) {
        const QString trimmed = path.trimmed();
        if (!trimmed.isEmpty() && !sanitized.contains(trimmed)) {
            sanitized.push_back(trimmed);
        }
    }
    if (sanitized.isEmpty()) {
        return false;
    }

    const QByteArray payload = buildPathBlob(sanitized);
    return openSelection(QJsonDocument::fromJson(payload).array().toVariantList());
}

bool TagEditorController::openSelection(const QVariantList &selections) {
    if (m_loading || m_saving || selections.isEmpty()) {
        return false;
    }

    m_loading = true;
    emit loadingChanged();

    m_open = true;
    m_tableModel.clear();
    m_loadedPaths.clear();
    setStatusText(i18nc("@info:status", "Loading tags..."));
    emit openChanged();
    runLoad(buildSelectionBlob(selections));
    return true;
}

void TagEditorController::runLoad(const QByteArray &payload) {
    const quint64 generation = ++m_operationGeneration;
    auto *watcher = new QFutureWatcher<LoadResult>(this);
    connect(watcher, &QFutureWatcher<LoadResult>::finished, this, [this, watcher, generation]() {
        watcher->deleteLater();
        if (generation == m_operationGeneration) applyLoadResult(watcher->result());
    });
    // Like runOperation, the worker owns its input and function.
    watcher->setFuture(QtConcurrent::run(m_workerPool, [execute = m_executeOperation, payload]() {
        return parseLoadResponse(execute(Operation::Load, payload, RenameGate()));
    }));
}

TagEditorController::LoadResult TagEditorController::parseLoadResponse(const QByteArray &response) {
    LoadResult result;
    QVector<TagEditorRowState> &rows = result.rows;
    QStringList &resolvedPaths = result.resolvedPaths;
    QString &errorText = result.errorText;
    QVector<TagEditorFailure> &failed = result.failures;
    const QJsonDocument document = QJsonDocument::fromJson(response);
    if (document.isObject()) {
        const QJsonObject root = document.object();
        errorText = editError(root);
        const QJsonArray resolved = root.value(QStringLiteral("resolvedPaths")).toArray();
        if (!resolved.isEmpty()) {
            resolvedPaths.clear();
            for (const QJsonValue &value : resolved) {
                resolvedPaths.push_back(value.toString());
            }
        }
        const QJsonArray rowArray = root.value(QStringLiteral("rows")).toArray();
        rows.reserve(rowArray.size());
        for (const QJsonValue &value : rowArray) {
            if (value.isObject()) {
                rows.push_back(rowFromJson(value.toObject()));
            }
        }
        const QJsonArray failures = root.value(QStringLiteral("failures")).toArray();
        for (const QJsonValue &value : failures) {
            const QJsonObject failure = value.toObject();
            failed.push_back({displayNameForPath(readString(failure, "path")), editError(failure), {}, {}});
        }
    } else {
        errorText = i18nc("@info:status", "failed to parse tag load response");
    }
    if (errorText.isEmpty() && !failed.isEmpty()) {
        errorText = partialResultText(
            i18ncp("@info:status", "Loaded %1 file", "Loaded %1 files", rows.size()),
            failed.size());
    }
    sortFailures(failed);
    return result;
}

void TagEditorController::applyLoadResult(LoadResult result) {
    // A preview of the rows replaced here is out of date.
    m_renamePreview = {};
    const QString &errorText = result.errorText;
    m_tableModel.setRows(std::move(result.rows));
    m_loadedPaths = std::move(result.resolvedPaths);
    resetSelection();
    // It stays open with the rows that loaded. A load that gave none,
    // because every file failed or none was found, leaves it closed: it
    // opened as an empty table. The failures are reported either way.
    const bool wasOpen = m_open;
    m_open = !m_loadedPaths.isEmpty() && m_tableModel.rowCount() > 0;
    if (wasOpen != m_open) {
        emit openChanged();
    }
    setStatusText(errorText, buildActionDetails({}, result.failures), !errorText.isEmpty());
    if (!errorText.isEmpty()) {
        reportFailures(errorText, result.failures);
    }

    m_loading = false;
    emit loadingChanged();
    emit bulkSummaryChanged();
}

void TagEditorController::close() {
    if (m_saving) return;
    ++m_operationGeneration;
    m_renamePreview = {};
    const bool wasLoading = m_loading;
    const bool wasOpen = m_open;
    m_loading = false;
    m_open = false;
    // The table's view lets go of the rows before they go. Emptied under
    // the view, a row it was still making past the visible ones was
    // cancelled once the table no longer had it, and Qt warned (#749).
    if (wasLoading) {
        emit loadingChanged();
    }
    if (wasOpen) {
        emit openChanged();
    }
    m_loadedPaths.clear();
    m_tableModel.clear();
    resetSelection();
    setStatusText(QString());
}

void TagEditorController::reload() {
    if (m_loadedPaths.isEmpty()) {
        return;
    }
    openForPaths(m_loadedPaths);
}

bool TagEditorController::save() {
    if (m_saving || m_loading || m_loadedPaths.isEmpty() || !m_tableModel.hasDirtyRows()) {
        return false;
    }

    m_operationFiles.clear();
    for (const TagEditorRowState &row : m_tableModel.rows()) {
        if (row.dirty) {
            m_operationFiles.push_back(row.fileName);
        }
    }
    m_saving = true;
    emit savingChanged();

    runOperation(Operation::Save, buildSaveBlob(m_tableModel.rows()), [this](const QByteArray &response) {
        applySaveResult(response);
    });
    return true;
}

void TagEditorController::applySaveResult(const QByteArray &response) {
    QHash<QString, QString> errorsByPath;
    QHash<QString, QString> savedRevisions;
    QString status;
    QStringList successLines;
    QVector<TagEditorFailure> failures;

    const QJsonDocument document = QJsonDocument::fromJson(response);
    if (document.isObject()) {
        const QJsonObject root = document.object();
        status = editError(root);
        const QJsonArray successArray = root.value(QStringLiteral("successfulPaths")).toArray();
        for (const QJsonValue &value : successArray) {
            savedRevisions.insert(value.toString(), {});
        }
        const QJsonArray results = root.value(QStringLiteral("results")).toArray();
        for (const QJsonValue &value : results) {
            if (!value.isObject()) {
                continue;
            }
            const QJsonObject item = value.toObject();
            const QString path = item.value(QStringLiteral("path")).toString();
            if (path.isEmpty()) {
                continue;
            }
            if (item.value(QStringLiteral("ok")).toBool()) {
                savedRevisions.insert(path, readString(item, "fileRevision"));
                successLines.push_back(displayNameForPath(path));
            } else {
                const QString error = editError(item);
                errorsByPath.insert(path, error);
                const QString targetPath = item.value(QStringLiteral("newPath")).toString();
                const QString oldName = displayNameForPath(path);
                const QString targetName = targetPath.isEmpty() ? QString() : displayNameForPath(targetPath);
                // A cause used as the message needs no second line.
                const bool causeIsMessage = readString(item, "code") == QLatin1String("saveTags")
                    && readString(item, "system").isEmpty();
                failures.push_back({targetName.isEmpty() ? oldName
                                                         : QStringLiteral("%1 -> %2").arg(oldName, targetName),
                                    error, causeIsMessage ? QString() : readString(item, "cause"),
                                    QFileInfo(TrackPath::displayPath(path)).absolutePath()});
            }
        }
    } else {
        status = i18nc("@info:status", "failed to parse tag save response");
    }

    const bool success = document.isObject() && status.isEmpty()
        && !savedRevisions.isEmpty() && errorsByPath.isEmpty();
    m_tableModel.applySaveResults(errorsByPath, savedRevisions);
    if (!savedRevisions.isEmpty() && m_bridge != nullptr) {
        QStringList paths = savedRevisions.keys();
        paths.sort();
        m_bridge->refreshEditedPaths(paths);
    }
    if (status.isEmpty()) {
        if (errorsByPath.isEmpty()) {
            status = i18ncp("@info:status", "Saved %1 file.", "Saved %1 files.", savedRevisions.size());
        } else {
            status = partialResultText(
                i18ncp("@info:status", "Saved %1 file", "Saved %1 files", savedRevisions.size()),
                errorsByPath.size());
        }
    }
    successLines.sort();
    sortFailures(failures);
    setStatusText(status, buildActionDetails(successLines, failures), !success);
    if (!success) {
        reportFailures(status, failures);
    }

    m_operationFiles.clear();
    m_saving = false;
    emit savingChanged();
    emit bulkSummaryChanged();
    emit saveFinished(success);
}

QByteArray TagEditorController::buildRenameRequest(QStringList *fileNames) const {
    QVector<int> rows;
    rows.reserve(m_selectedRows.size());
    for (int row : m_selectedRows) {
        if (row >= 0 && row < m_tableModel.rowCount()) {
            rows.push_back(row);
        }
    }
    std::sort(rows.begin(), rows.end());

    QJsonArray rowArray;
    for (int rowIndex : rows) {
        const TagEditorRowState *row = m_tableModel.rowAt(rowIndex);
        if (row == nullptr) {
            continue;
        }
        rowArray.push_back(rowToJson(*row));
        if (fileNames != nullptr) {
            fileNames->push_back(row->fileName);
        }
    }
    if (rowArray.isEmpty()) {
        return {};
    }
    QJsonObject root;
    root.insert(QStringLiteral("rows"), rowArray);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool TagEditorController::renameSelectedFiles() {
    if (m_loading || m_saving || m_bridge == nullptr || m_selectedRows.isEmpty()) {
        return false;
    }
    RenameRequest request;
    request.payload = buildRenameRequest(&request.fileNames);
    return startRename(std::move(request));
}

bool TagEditorController::renamePreviewedFiles() {
    if (m_loading || m_saving || m_bridge == nullptr) {
        return false;
    }
    RenameRequest request = std::exchange(m_renamePreview, {});
    if (request.payload.isEmpty()) {
        setStatusText(i18nc("@info:status",
                            "The rename preview is out of date, so nothing was renamed. "
                            "Use Rename Files again."),
                      {}, true);
        return false;
    }
    return startRename(std::move(request));
}

bool TagEditorController::startRename(RenameRequest request) {
    if (request.payload.isEmpty()) {
        return false;
    }
    m_renamePreview = {};
    m_operationFiles = std::move(request.fileNames);
    m_saving = true;
    emit savingChanged();
    runOperation(Operation::Rename, request.payload, [this](const QByteArray &response) {
        applyRenameResult(response);
    });
    return true;
}

bool TagEditorController::previewRenameSelectedFiles() {
    if (m_loading || m_saving || m_selectedRows.isEmpty()) {
        return false;
    }
    RenameRequest request;
    request.payload = buildRenameRequest(&request.fileNames);
    if (request.payload.isEmpty()) {
        return false;
    }
    // Nothing is written. Another operation started meanwhile supersedes
    // the preview, whose answer is then dropped. The rows are captured now,
    // so the rename the user confirms is the one previewed, whatever the
    // selection or the tags are by then.
    m_renamePreview = {};
    m_pendingRenamePreview = request;
    runOperation(Operation::PreviewRename, request.payload, [this](const QByteArray &response) {
        applyRenamePreview(response, std::exchange(m_pendingRenamePreview, {}));
    });
    return true;
}

void TagEditorController::applyRenamePreview(const QByteArray &response,
                                             const RenameRequest &previewed) {
    m_renamePreview = {};
    const QJsonDocument document = QJsonDocument::fromJson(response);
    if (!document.isObject()) {
        emit renamePreviewReady({}, i18nc("@info", "failed to parse the file rename preview"));
        return;
    }
    const QJsonObject object = document.object();
    const QString error = editError(object);
    QVariantList rows;
    QJsonObject planned;
    const QJsonArray results = object.value(QStringLiteral("results")).toArray();
    for (const QJsonValue &value : results) {
        const QJsonObject item = value.toObject();
        const QString path = item.value(QStringLiteral("path")).toString();
        if (path.isEmpty()) {
            continue;
        }
        const QString newPath = item.value(QStringLiteral("newPath")).toString();
        QVariantMap row;
        row.insert(QStringLiteral("path"), path);
        row.insert(QStringLiteral("newPath"), newPath);
        row.insert(QStringLiteral("oldName"), displayNameForPath(path));
        row.insert(QStringLiteral("newName"),
                   newPath.isEmpty() ? QString() : displayNameForPath(newPath));
        const bool ok = item.value(QStringLiteral("ok")).toBool();
        row.insert(QStringLiteral("ok"), ok);
        row.insert(QStringLiteral("unchanged"), ok && newPath == path);
        row.insert(QStringLiteral("error"), editError(item));
        rows.push_back(row);
        if (ok && !newPath.isEmpty() && newPath != path) {
            // Keep the backend's revision opaque. Device and inode numbers
            // need not be exactly representable as JSON numbers in Qt.
            planned.insert(path, QJsonObject{
                {QStringLiteral("newPath"), newPath},
                {QStringLiteral("sourceRevision"), item.value(QStringLiteral("sourceRevision")).toString()},
            });
        }
    }
    // Confirming renames only what the preview showed going ahead, from
    // and to those paths; the backend refuses if the files changed since.
    if (error.isEmpty() && !planned.isEmpty()) {
        const QJsonArray previewedRows = QJsonDocument::fromJson(previewed.payload)
                                             .object()
                                             .value(QStringLiteral("rows"))
                                             .toArray();
        QJsonArray plannedRows;
        QStringList fileNames;
        for (qsizetype index = 0; index < previewedRows.size(); ++index) {
            const QJsonObject row = previewedRows.at(index).toObject();
            if (planned.contains(row.value(QStringLiteral("path")).toString())) {
                plannedRows.push_back(row);
                fileNames.push_back(previewed.fileNames.value(index));
            }
        }
        QJsonObject request;
        request.insert(QStringLiteral("rows"), plannedRows);
        request.insert(QStringLiteral("plannedRenames"), planned);
        m_renamePreview.payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
        m_renamePreview.fileNames = fileNames;
    }
    emit renamePreviewReady(rows, error);
}

void TagEditorController::applyRenameResult(const QByteArray &response) {
    const QJsonDocument document = QJsonDocument::fromJson(response);

    QHash<QString, QString> renamedPaths;
    QHash<QString, QString> revisions;
    QHash<QString, QString> errorsByPath;
    QString status;
    QStringList renamedLines;
    QVector<TagEditorFailure> failures;
    if (document.isObject()) {
        const QJsonObject object = document.object();
        status = editError(object);
        const QJsonArray results = object.value(QStringLiteral("results")).toArray();
        for (const QJsonValue &value : results) {
            if (!value.isObject()) {
                continue;
            }
            const QJsonObject item = value.toObject();
            const QString path = item.value(QStringLiteral("path")).toString();
            const QString newPath = item.value(QStringLiteral("newPath")).toString();
            if (path.isEmpty()) {
                continue;
            }
            // The backend can also have moved a file and put it back.
            if (const QString revision = readString(item, "sourceRevision"); !revision.isEmpty()) {
                revisions.insert(path, revision);
            }
            if (item.value(QStringLiteral("ok")).toBool()) {
                const QString resolvedNewPath = newPath.isEmpty() ? path : newPath;
                if (resolvedNewPath == path) {
                    continue;
                }
                renamedPaths.insert(path, resolvedNewPath);
                const QString oldName = displayNameForPath(path);
                const QString newName = displayNameForPath(resolvedNewPath);
                renamedLines.push_back(
                    oldName == newName
                        ? oldName
                        : QStringLiteral("%1 -> %2").arg(oldName, newName));
            } else {
                const QString error = editError(item);
                errorsByPath.insert(path, error);
                // A rename has no cause about the folder to name.
                failures.push_back({displayNameForPath(path), error, readString(item, "cause"), {}});
            }
        }
    } else {
        status = i18nc("@info:status", "failed to parse file rename response");
    }

    const bool failed = !status.isEmpty() || !errorsByPath.isEmpty();
    m_tableModel.applyRenameResults(renamedPaths, errorsByPath, revisions);
    m_loadedPaths = m_tableModel.loadedPaths();

    if (status.isEmpty()) {
        if (errorsByPath.isEmpty()) {
            status = i18ncp("@info:status", "Renamed %1 file.", "Renamed %1 files.", renamedPaths.size());
        } else {
            status = partialResultText(
                i18ncp("@info:status", "Renamed %1 file", "Renamed %1 files", renamedPaths.size()),
                errorsByPath.size());
        }
    }
    renamedLines.sort();
    sortFailures(failures);
    setStatusText(status, buildActionDetails(renamedLines, failures), failed);
    if (failed) {
        reportFailures(status, failures);
    }
    emit bulkSummaryChanged();
    m_operationFiles.clear();
    m_saving = false;
    emit savingChanged();
    emit renameFinished();
}

void TagEditorController::setSelectedRows(const QVariantList &rows) {
    QSet<int> next;
    for (const QVariant &value : rows) {
        bool ok = false;
        const int row = value.toInt(&ok);
        if (ok && row >= 0 && row < m_tableModel.rowCount()) {
            next.insert(row);
        }
    }
    setSelection(std::move(next));
}

void TagEditorController::setSelection(QSet<int> rows) {
    if (rows == m_selectedRows) {
        return;
    }
    m_selectedRows = std::move(rows);
    m_tableModel.setSelection(m_selectedRows);
    emit selectionChanged();
    emit bulkSummaryChanged();
}

void TagEditorController::selectRange(int first, int last) {
    const int rowCount = m_tableModel.rowCount();
    if (rowCount == 0) {
        return;
    }
    const int start = qBound(0, qMin(first, last), rowCount - 1);
    const int end = qBound(0, qMax(first, last), rowCount - 1);
    QSet<int> next;
    next.reserve(end - start + 1);
    for (int row = start; row <= end; ++row) {
        next.insert(row);
    }
    setSelection(std::move(next));
}

void TagEditorController::toggleRowSelected(int row) {
    if (row < 0 || row >= m_tableModel.rowCount()) {
        return;
    }
    QSet<int> next = m_selectedRows;
    if (!next.remove(row)) {
        next.insert(row);
    }
    setSelection(std::move(next));
}

void TagEditorController::selectAllRows() {
    selectRange(0, m_tableModel.rowCount() - 1);
}

QVariantList TagEditorController::selectedRows() const {
    QVariantList out;
    for (int row : m_selectedRows) {
        out.push_back(row);
    }
    return out;
}

QString TagEditorController::bulkValue(const QString &field) const {
    const QVector<int> rows = targetRows();
    if (rows.isEmpty() || bulkValueMixed(field)) {
        return {};
    }
    return m_tableModel.fieldValue(rows[0], field);
}

bool TagEditorController::bulkValueMixed(const QString &field) const {
    const QVector<int> rows = targetRows();
    if (rows.isEmpty()) {
        return false;
    }
    const QString first = m_tableModel.fieldValue(rows[0], field);
    for (int i = 1; i < rows.size(); ++i) {
        if (m_tableModel.fieldValue(rows[i], field) != first) {
            return true;
        }
    }
    return false;
}

QString TagEditorController::extraValuesNote(const QString &field) const {
    const QVector<int> rows = targetRows();
    int rowsWithExtras = 0;
    QStringList firstExtras;
    for (int rowIndex : rows) {
        const TagEditorRowState *row = m_tableModel.rowAt(rowIndex);
        const QStringList extras = row == nullptr
            ? QStringList()
            : TagEditorTableModel::keptExtraValues(*row, field);
        if (extras.isEmpty()) {
            continue;
        }
        if (rowsWithExtras == 0) {
            firstExtras = extras;
        }
        ++rowsWithExtras;
    }
    if (rowsWithExtras == 0) {
        return {};
    }
    if (rows.size() == 1) {
        return i18nc("@info the file's other values of a tag",
                     "Also: %1. Editing replaces every value with the one above.",
                     firstExtras.join(QStringLiteral("; ")));
    }
    return i18ncp("@info",
                  "%1 of these files has more than one value. Editing replaces "
                  "them all with the one above.",
                  "%1 of these files have more than one value. Editing replaces "
                  "them all with the one above.",
                  rowsWithExtras);
}

bool TagEditorController::anyFieldChanged(const QVector<int> &rows, const QString &field) const {
    return std::any_of(rows.cbegin(), rows.cend(), [this, &field](int row) {
        return m_tableModel.fieldValue(row, field) != m_tableModel.originalFieldValue(row, field);
    });
}

void TagEditorController::revertRows(const QVector<int> &rows, const QString &field) {
    if (m_loading || m_saving) return;
    bool changed = false;
    for (int row : rows) {
        changed = m_tableModel.setFieldValue(row, field, m_tableModel.originalFieldValue(row, field))
            || changed;
    }
    if (changed) {
        notifyRowMutation();
    }
}

bool TagEditorController::bulkFieldChanged(const QString &field) const {
    return anyFieldChanged(targetRows(), field);
}

QString TagEditorController::bulkOriginalValue(const QString &field) const {
    const QVector<int> rows = targetRows();
    if (rows.isEmpty() || bulkOriginalValueMixed(field)) {
        return {};
    }
    return m_tableModel.originalFieldValue(rows[0], field);
}

bool TagEditorController::bulkOriginalValueMixed(const QString &field) const {
    const QVector<int> rows = targetRows();
    if (rows.isEmpty()) {
        return false;
    }
    const QString first = m_tableModel.originalFieldValue(rows[0], field);
    return std::any_of(rows.cbegin() + 1, rows.cend(), [this, &field, &first](int row) {
        return m_tableModel.originalFieldValue(row, field) != first;
    });
}

void TagEditorController::revertBulkField(const QString &field) {
    revertRows(targetRows(), field);
}

bool TagEditorController::fieldChanged(const QString &field) const {
    return anyFieldChanged(allRows(), field);
}

void TagEditorController::revertField(const QString &field) {
    revertRows(allRows(), field);
}

void TagEditorController::applyBulkField(const QString &field, const QString &value) {
    if (m_loading || m_saving) return;
    for (int row : targetRows()) {
        m_tableModel.setFieldValue(row, field, value);
    }
    notifyRowMutation();
}

void TagEditorController::applyBulkFieldToRows(
    const QVariantList &rows,
    const QString &field,
    const QString &value)
{
    if (m_loading || m_saving) return;
    QSet<int> targetSet;
    for (const QVariant &entry : rows) {
        bool ok = false;
        const int row = entry.toInt(&ok);
        if (ok && row >= 0 && row < m_tableModel.rowCount()) {
            targetSet.insert(row);
        }
    }

    QVector<int> targets;
    if (targetSet.isEmpty()) {
        return;
    }
    targets.reserve(targetSet.size());
    for (int row : targetSet) {
        targets.push_back(row);
    }
    std::sort(targets.begin(), targets.end());

    for (int row : targets) {
        m_tableModel.setFieldValue(row, field, value);
    }
    notifyRowMutation();
}

void TagEditorController::setCell(int row, const QString &field, const QString &value) {
    if (m_loading || m_saving) return;
    if (m_tableModel.setFieldValue(row, field, value)) {
        notifyRowMutation();
    }
}

void TagEditorController::applyEnglishTitleCase(const QString &field) {
    if (m_loading || m_saving) return;
    for (int row : targetRows()) {
        m_tableModel.setFieldValue(
            row,
            field,
            englishTitleCaseText(m_tableModel.fieldValue(row, field)));
    }
    notifyRowMutation();
}

void TagEditorController::applyFinnishCapitalize(const QString &field) {
    if (m_loading || m_saving) return;
    for (int row : targetRows()) {
        m_tableModel.setFieldValue(
            row,
            field,
            finnishCapitalizeText(m_tableModel.fieldValue(row, field)));
    }
    notifyRowMutation();
}

void TagEditorController::applyGenreCapitalize() {
    if (m_loading || m_saving) return;
    for (int row : targetRows()) {
        m_tableModel.setFieldValue(
            row,
            QStringLiteral("genre"),
            genreCapitalizeText(m_tableModel.fieldValue(row, QStringLiteral("genre"))));
    }
    notifyRowMutation();
}

void TagEditorController::autoNumber(
    int startingTrack,
    int startingDisc,
    bool writeDiscNumbers,
    bool writeTotals,
    bool resetOnFolder,
    bool resetOnDiscChange)
{
    if (m_loading || m_saving) return;
    const QVector<int> rows = targetRows();
    if (rows.isEmpty()) {
        return;
    }

    const int firstTrack = qMax(1, startingTrack);
    const int firstDisc = qMax(1, startingDisc);
    const QVector<GroupInfo> groups = buildGroups(rows, m_tableModel, resetOnFolder, resetOnDiscChange);
    const int maxTrackValue = [&groups, firstTrack]() {
        int maxValue = firstTrack;
        for (const GroupInfo &group : groups) {
            maxValue = qMax(maxValue, firstTrack + group.rowCount - 1);
        }
        return maxValue;
    }();
    const int maxDiscValue = qMax(firstDisc, firstDisc + groups.size() - 1);
    const int trackWidth = QString::number(maxTrackValue).size();
    const int discWidth = QString::number(maxDiscValue).size();
    const int totalDiscCount = groups.size();

    int currentDisc = firstDisc;
    int rowCursor = 0;
    for (const GroupInfo &group : groups) {
        int currentTrack = firstTrack;
        for (int offset = 0; offset < group.rowCount; ++offset) {
            const int rowIndex = rows[rowCursor++];
            m_tableModel.setFieldValue(rowIndex, QStringLiteral("trackNo"), paddedNumber(currentTrack, trackWidth));
            if (writeDiscNumbers) {
                m_tableModel.setFieldValue(
                    rowIndex,
                    QStringLiteral("discNo"),
                    paddedNumber(currentDisc, discWidth));
            }
            if (writeTotals) {
                m_tableModel.setFieldValue(
                    rowIndex,
                    QStringLiteral("totalTracks"),
                    paddedNumber(group.rowCount, trackWidth));
                if (writeDiscNumbers) {
                    m_tableModel.setFieldValue(
                        rowIndex,
                        QStringLiteral("totalDiscs"),
                        paddedNumber(totalDiscCount, discWidth));
                }
            }
            ++currentTrack;
        }
        ++currentDisc;
    }

    QStringList successLines;
    successLines.reserve(rows.size());
    for (int rowIndex : rows) {
        const TagEditorRowState *row = m_tableModel.rowAt(rowIndex);
        if (row == nullptr) {
            continue;
        }
        successLines.push_back(
            writeDiscNumbers && !row->discNo.isEmpty()
                ? i18nc("@item file name, track number, disc number", "%1: track %2, disc %3",
                        displayNameForPath(row->path), row->trackNo, row->discNo)
                : i18nc("@item file name, track number", "%1: track %2",
                        displayNameForPath(row->path), row->trackNo));
    }
    successLines.sort();
    setStatusText(
        i18ncp("@info:status", "Auto-numbered %1 file.", "Auto-numbered %1 files.", successLines.size()),
        buildActionDetails(successLines, {}));
    notifyRowMutation();
}

QStringList TagEditorController::loadedPaths() const {
    return m_loadedPaths;
}

QVariantList TagEditorController::leadingRows(int limit) const {
    const QHash<int, QByteArray> roles = m_tableModel.roleNames();
    const int count = std::min(limit, m_tableModel.rowCount());
    QVariantList rows;
    rows.reserve(count);
    for (int row = 0; row < count; ++row) {
        const QModelIndex index = m_tableModel.index(row);
        QVariantMap values;
        for (auto role = roles.cbegin(); role != roles.cend(); ++role) {
            values.insert(QString::fromUtf8(role.value()), m_tableModel.data(index, role.key()));
        }
        rows.push_back(values);
    }
    return rows;
}

QVector<int> TagEditorController::targetRows() const {
    QVector<int> rows;
    rows.reserve(m_selectedRows.size());
    if (!m_selectedRows.isEmpty()) {
        for (int row : m_selectedRows) {
            if (row >= 0 && row < m_tableModel.rowCount()) {
                rows.push_back(row);
            }
        }
        std::sort(rows.begin(), rows.end());
        return rows;
    }
    return allRows();
}

QVector<int> TagEditorController::allRows() const {
    QVector<int> rows;
    rows.reserve(m_tableModel.rowCount());
    for (int row = 0; row < m_tableModel.rowCount(); ++row) {
        rows.push_back(row);
    }
    return rows;
}

void TagEditorController::reportFailures(const QString &status, const QVector<TagEditorFailure> &failures) {
    // The tag editor lists every failure; the error list shows the first.
    constexpr qsizetype kShownFailures = 10;
    QStringList lines{status};
    for (const TagEditorFailure &failure : failures.mid(0, kShownFailures)) {
        lines.push_back(fileLine(failure.name, failure.error));
    }
    if (failures.size() > kShownFailures) {
        lines.push_back(i18ncp("@info %1 is a count; Edit Tags is the window's title",
                               "…and %1 more; Edit Tags lists them all.",
                               "…and %1 more; Edit Tags lists them all.",
                               failures.size() - kShownFailures));
    }
    emit errorReported(lines.join(QLatin1Char('\n')));
}

void TagEditorController::setStatusText(const QString &text, const QVariantList &detailSections,
                                        bool isError) {
    if (m_statusText == text && m_statusDetailSections == detailSections && m_statusIsError == isError) {
        return;
    }
    m_statusText = text;
    m_statusDetailSections = detailSections;
    m_statusDetails = actionDetailsText(detailSections);
    m_statusIsError = isError;
    emit statusChanged();
}

void TagEditorController::resetSelection() {
    if (m_selectedRows.isEmpty()) {
        return;
    }
    m_selectedRows.clear();
    m_tableModel.setSelection(m_selectedRows);
    emit selectionChanged();
}

void TagEditorController::notifyRowMutation() {
    emit bulkSummaryChanged();
}
