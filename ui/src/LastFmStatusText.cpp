// SPDX-License-Identifier: GPL-3.0-or-later

#include "LastFmStatusText.h"

#include <KLocalizedString>
#include <QStringList>

#include <algorithm>
#include <limits>

namespace {

using BinaryBridgeCodec::DecodedLastFmStatus;

// Why a request failed, without a full stop: the statuses that tell it go
// on after it.
QString requestFailureText(const DecodedLastFmStatus &status) {
    const QString code = QString::number(status.code);
    switch (status.failure) {
    case BinaryBridgeCodec::LastFmRequestFailureUnreachable:
        return i18nc("@info:status %1 is the system's reason", "Couldn’t reach Last.fm: %1", status.text);
    case BinaryBridgeCodec::LastFmRequestFailureHttpError:
        return i18nc("@info:status %1 is an HTTP status code", "Last.fm answered with HTTP error %1", code);
    case BinaryBridgeCodec::LastFmRequestFailureApiError:
        return i18nc("@info:status %1 is Last.fm's error code, %2 its message", "Last.fm reported error %1: %2",
                     code, status.text);
    case BinaryBridgeCodec::LastFmRequestFailureInvalidReply:
        return i18nc("@info:status", "Last.fm sent a reply that Ferrous couldn’t understand");
    case BinaryBridgeCodec::LastFmRequestFailureUnreadableReply:
        return i18nc("@info:status %1 is an HTTP status code, %2 the system's reason",
                     "Couldn’t read Last.fm’s reply (HTTP %1): %2", code, status.text);
    default:
        return i18nc("@info:status", "A request to Last.fm failed");
    }
}

// The retry after `delayMs`, after `reason`: in minutes from two minutes
// on, else in seconds.
QString retryText(const QString &reason, quint32 delayMs) {
    const quint32 seconds = delayMs / 1000;
    if (seconds >= 120) {
        return i18ncp("@info:status %2 is why sending the scrobbles failed", "%2; trying again in %1 minute.",
                      "%2; trying again in %1 minutes.", static_cast<int>(seconds / 60), reason);
    }
    return i18ncp("@info:status %2 is why sending the scrobbles failed", "%2; trying again in %1 second.",
                  "%2; trying again in %1 seconds.", static_cast<int>(std::max<quint32>(seconds, 1)), reason);
}

QString statusText(const DecodedLastFmStatus &status) {
    switch (status.kind) {
    case BinaryBridgeCodec::LastFmStatusNotConfigured:
        return i18nc("@info", "Last.fm isn’t available in this build.");
    case BinaryBridgeCodec::LastFmStatusNoPendingConnection:
        return i18nc("@info:status", "There’s no connection to complete. Connect again.");
    case BinaryBridgeCodec::LastFmStatusSessionKeyMissing:
        return i18nc("@info:status",
                     "The keyring has no session key for this account. Reconnect to resume scrobbling.");
    case BinaryBridgeCodec::LastFmStatusSessionKeyUnreadable:
        return status.text.isEmpty()
            ? i18nc("@info:status", "Couldn’t read this account’s session key from the keyring.")
            : i18nc("@info:status %1 is the keyring's reason",
                    "Couldn’t read this account’s session key from the keyring: %1", status.text);
    case BinaryBridgeCodec::LastFmStatusSessionKeyNotSaved:
        return status.text.isEmpty()
            ? i18nc("@info:status", "Couldn’t save the session key in the keyring.")
            : i18nc("@info:status %1 is the keyring's reason", "Couldn’t save the session key in the keyring: %1",
                    status.text);
    case BinaryBridgeCodec::LastFmStatusSessionKeyNotRemoved:
        return status.text.isEmpty()
            ? i18nc("@info:status", "Disconnected, but couldn’t remove the session key from the keyring.")
            : i18nc("@info:status %1 is the keyring's reason",
                    "Disconnected, but couldn’t remove the session key from the keyring: %1", status.text);
    case BinaryBridgeCodec::LastFmStatusNowPlaying:
        return i18nc("@info:status %1 is the artist, %2 the track title", "Now playing: %1 – %2", status.text,
                     status.title);
    case BinaryBridgeCodec::LastFmStatusRequestFailed:
        return requestFailureText(status);
    case BinaryBridgeCodec::LastFmStatusScrobblesStayQueued:
        return i18nc("@info:status %1 is why Last.fm refused the scrobbles", "%1. The scrobbles stay queued.",
                     requestFailureText(status));
    case BinaryBridgeCodec::LastFmStatusRetrying:
        return retryText(requestFailureText(status), status.delayMs);
    case BinaryBridgeCodec::LastFmStatusDailyLimitReached:
        return retryText(i18nc("@info:status", "Last.fm’s daily scrobble limit is reached"), status.delayMs);
    case BinaryBridgeCodec::LastFmStatusSessionExpired:
        return i18nc("@info:status", "Last.fm no longer accepts this connection. Reconnect to resume scrobbling.");
    case BinaryBridgeCodec::LastFmStatusScrobblesSent:
        return i18nc("@info:status", "All scrobbles have been sent.");
    case BinaryBridgeCodec::LastFmStatusScrobblesIgnored: {
        const QString reason = status.text.isEmpty()
            ? i18nc("@info:status %1 is Last.fm's code for why it ignored a scrobble", "ignore code %1",
                    QString::number(status.code))
            : status.text;
        return i18ncp("@info:status %2 is Last.fm's reason", "Last.fm ignored %1 scrobble: %2",
                      "Last.fm ignored %1 scrobbles: %2",
                      static_cast<int>(std::min<quint32>(status.count, std::numeric_limits<int>::max())), reason);
    }
    default:
        return {};
    }
}

} // namespace

QString lastFmStatusText(const DecodedLastFmStatus &status) {
    QStringList lines;
    switch (status.queueLoadProblem) {
    case BinaryBridgeCodec::LastFmQueueLoadMovedAside:
        lines << i18nc("@info:status %1 is a file path", "Saved scrobbles couldn’t be read; the file was kept as %1.",
                       status.queueLoadPath);
        break;
    case BinaryBridgeCodec::LastFmQueueLoadUnreadable:
        lines << i18nc("@info:status %1 is a file path, %2 the system's reason",
                       "Saved scrobbles in %1 couldn’t be read (%2). New scrobbles are kept in memory only; "
                       "Ferrous tries to save them again when it quits.",
                       status.queueLoadPath, status.queueLoadReason);
        break;
    default:
        break;
    }
    if (status.queueSaveFailed) {
        lines << i18nc("@info:status %1 is a file path, %2 the system's reason",
                       "Scrobbles waiting to be sent couldn’t be saved to %1 (%2).", status.queueSavePath,
                       status.queueSaveReason);
    }
    if (const QString text = statusText(status); !text.isEmpty()) {
        lines << text;
    }
    return lines.join(QLatin1Char(' '));
}
