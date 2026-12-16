// SPDX-License-Identifier: GPL-3.0-or-later

#include "BackendErrorText.h"
#include "TrackPath.h"

#include <KLocalizedString>
#include <QFileInfo>
#include <QStringList>

namespace BackendErrorText {

// ErrorText in src/frontend_bridge/errors.rs. The subject stays an opaque
// path key for the queue. Decode only a copy for display.
QString message(const QJsonObject &text, const QString &subject) {
    if (text.isEmpty()) return {};
    const QString code = text.value("code").toString();
    const QString path = TrackPath::displayPath(subject);
    const QString name = QFileInfo(path).fileName();
    if (code == QLatin1String("skipped")) {
        return name.isEmpty() ? i18nc("@info", "Playback failed. Skipped this track.")
                              : i18nc("@info %1 is a file name", "Couldn’t play “%1”. Skipped this track.", name);
    }
    if (code == QLatin1String("stopped")) {
        return name.isEmpty() ? i18nc("@info", "Playback failed and stopped.")
                              : i18nc("@info %1 is a file name", "Couldn’t play “%1”. Playback stopped.", name);
    }
    if (code == QLatin1String("stoppedAfterFailures")) {
        const auto count = text.value("count").toInteger();
        return name.isEmpty()
            ? i18ncp("@info", "Playback stopped after %1 track failed.",
                     "Playback stopped after %1 tracks in a row failed.", count)
            : i18ncp("@info %2 is a file name", "Couldn’t play “%2”. Playback stopped after %1 track failed.",
                     "Couldn’t play “%2”. Playback stopped after %1 tracks in a row failed.", count, name);
    }
    if (code == QLatin1String("engineUnavailable")) {
        return i18nc("@info", "Playback is unavailable.");
    }
    if (code == QLatin1String("notReleased")) {
        return path.isEmpty() ? i18nc("@info", "Couldn’t close a file after playback.")
                              : i18nc("@info %1 is a path", "Couldn’t close “%1” after playback. Check whether the drive or network share is responding.", path);
    }
    if (code == QLatin1String("notResumed")) {
        return path.isEmpty() ? i18nc("@info", "Couldn’t resume the last track.")
                              : i18nc("@info %1 is a path", "Couldn’t resume “%1”. Check that the file is available.", path);
    }
    if (code == QLatin1String("scrubFailed")) {
        return i18nc("@info", "Couldn’t scrub this track.");
    }
    if (code == QLatin1String("endsEarly")) {
        const QString frames = text.value("frames").toString();
        const QString at = text.value("at").toString();
        return frames.isEmpty()
            ? i18nc("@info file name, time", "%1 ends early. Its audio is cut off, so playback stops at %2.", name, at)
            : i18nc("@info file name, codec, time",
                    "%1 ends early. The last %2 frame is cut off, so playback stops at %3.", name, frames, at);
    }
    if (code == QLatin1String("refreshTags")) {
        return i18nc("@info", "Couldn’t update the library with the edited tags. Rescan the library to refresh them.");
    }
    if (code == QLatin1String("playbackShutdown")) {
        return i18nc("@info", "Playback did not finish shutting down. A file may still be open.");
    }
    if (code == QLatin1String("playbackStopped")) {
        return i18nc("@info", "Playback stopped unexpectedly. Restart Ferrous to play music again.");
    }
    if (code == QLatin1String("libraryStopped")) {
        return i18nc("@info", "The library stopped unexpectedly. Restart Ferrous to use it again.");
    }
    if (code == QLatin1String("tagRefreshStopped")) {
        return text.value("restarted").toBool()
            ? i18nc("@info", "Updating tags was interrupted. Rescan the library to see any missing changes.")
            : i18nc("@info", "Updating tags stopped unexpectedly. Restart Ferrous to see saved changes.");
    }
    return {};
}

// ScanMessage in src/library/mod.rs. Both Recent Issues and the notes on
// each folder in Configure use the same wording.
static QString scanProblem(const QJsonObject &text) {
    const QString code = text.value("code").toString();
    const QString root = text.value("root").toString();
    const auto count = text.value("count").toInteger();
    if (code == QLatin1String("addRoot")) {
        return i18nc("@info %1 is a folder", "Couldn’t add “%1” to the library.", root);
    }
    if (code == QLatin1String("insideRoot")) {
        return i18nc("@info folders", "Couldn’t add “%1”. It’s already inside the library folder “%2”.",
                     root, text.value("other").toString());
    }
    if (code == QLatin1String("containsRoot")) {
        return i18nc("@info folders", "Couldn’t add “%1”. Remove its subfolder “%2” from the library first.",
                     root, text.value("other").toString());
    }
    if (code == QLatin1String("rootGone")) {
        return i18nc("@info %1 is a folder", "“%1” is no longer in the library.", root);
    }
    if (code == QLatin1String("scanFailed")) {
        return i18nc("@info %1 is a folder", "Couldn’t scan “%1”.", root);
    }
    if (code == QLatin1String("unreadable")) {
        return i18ncp("@info %2 is a folder, %3 the first unreadable path",
                      "Couldn’t read %1 folder or file in “%2” (“%3”). Kept the tracks already indexed there.",
                      "Couldn’t read %1 folders or files in “%2”, starting with “%3”. Kept the tracks already indexed there.",
                      count, root, text.value("first").toString());
    }
    if (code == QLatin1String("offline")) {
        return i18ncp("@info %2 is a folder",
                      "Found no audio files in “%2”. Kept %1 indexed track in case the folder is offline. Remove the folder from the library to remove the track.",
                      "Found no audio files in “%2”. Kept %1 indexed tracks in case the folder is offline. Remove the folder from the library to remove the tracks.",
                      count, root);
    }
    if (code == QLatin1String("moreRoots")) {
        return i18ncp("@info", "%1 more library folder had problems.", "%1 more library folders had problems.", count);
    }
    if (code == QLatin1String("renameRoot")) {
        return i18nc("@info %1 is a folder", "Couldn’t rename “%1” in the library.", root);
    }
    if (code == QLatin1String("removeRoot")) {
        return i18nc("@info %1 is a folder", "Couldn’t remove “%1” from the library.", root);
    }
    if (code == QLatin1String("readRows")) {
        return i18nc("@info", "Couldn’t read the updated tracks from the library.");
    }
    if (code == QLatin1String("cleanCovers")) {
        return i18nc("@info", "Couldn’t remove unused covers from the cache.");
    }
    if (code == QLatin1String("unsupportedMogg")) {
        return i18nc("@info", "Ferrous can only play standalone, unencrypted Ogg Vorbis recordings in MOGG files.");
    }
    return i18nc("@info", "Couldn’t finish scanning the library.");
}

QString scan(const QJsonArray &messages) {
    QStringList lines;
    for (const auto &entry : messages) {
        const QJsonObject text = entry.toObject();
        lines.append(scanProblem(text));
        // Keep the reason beside its own folder, also in a multi-root report.
        const QString reason = text.value("reason").toString();
        if (!reason.isEmpty()) lines.append(reason);
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace BackendErrorText
