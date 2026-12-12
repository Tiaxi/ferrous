// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Window 2.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "../logic/BreakableText.js" as BreakableText
import "../logic/FormatUtils.js" as FormatUtils

// Properties: what is known of a track, an album, an artist, a library
// folder, the whole library or several selected items, read only, in a
// window of its own, as Dolphin's Properties. The backend reads it off the
// UI thread (PropertiesController); a busy indicator shows meanwhile.
Components.DialogWindow {
    id: root

    required property var uiBridge
    // The PropertiesController, or a stand-in without one.
    required property var propertiesApi

    readonly property bool loading: !!root.propertiesApi.loading
    readonly property string kind: root.propertiesApi.kind || ""
    readonly property string subject: root.propertiesApi.subject || ""
    readonly property var details: root.propertiesApi.details || ({})
    readonly property var queueRows: root.propertiesApi.queueRows || []
    // The name the header shows: the row's, or the file's.
    readonly property string itemName: {
        const title = String(root.propertiesApi.title || "").trim()
        if (title.length > 0) {
            return title
        }
        if (root.subject === "library") {
            return I18n.i18nc("@title the whole library", "Library")
        }
        const tags = root.details.tags || {}
        return String(tags.title || root.details.fileName || "")
    }
    readonly property string failureText: root.kind === "track" && root.details.failure
        ? root.failureMessage(root.details.failure.reason || "")
        : ""
    readonly property string failureDetail: root.kind === "track" && root.details.failure
        ? String(root.details.failure.detail || "")
        : ""
    // The file of the track that shows, if one does.
    readonly property string trackPath: !root.loading && root.kind === "track" ? String(root.details.path || "") : ""
    // The sections as they show, each a map of its `id`, its `title` and
    // its `rows`, each a map of its `id`, `label` and `value`, and a path's
    // `path`; or, for what a section does not have, its `id`, its `value`
    // and `note`, a sentence that stands on its own.
    readonly property var sections: root.loading ? []
        : root.kind === "track" ? root.trackSections(root.details, root.queueRows)
        : root.kind === "set" ? root.setSections(root.details)
        : []

    objectName: "propertiesDialog"
    title: {
        if (root.subject === "library") {
            return I18n.i18nc("@title:window", "Library Properties")
        }
        if (root.subject === "selection") {
            return I18n.i18ncp("@title:window", "Properties for %1 Item", "Properties for %1 Items",
                root.propertiesApi.itemCount || 0)
        }
        return root.itemName.length > 0
            ? I18n.i18nc("@title:window %1 is a track, album, artist or folder", "Properties for %1", root.itemName)
            : I18n.i18nc("@title:window", "Properties")
    }
    // At least its buttons, whole: at 24 pt, Open Containing Folder and
    // Close took about 634 px, and 24 grid units, 432 px, let the user cut
    // them off. A track also has Copy Path. Other items have Close alone.
    minimumWidth: Math.ceil(Math.max(Kirigami.Units.gridUnit * 24, propertiesFooter.implicitWidth))
    minimumHeight: Kirigami.Units.gridUnit * 16
    defaultWidth: root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 30)
    // As tall as what its kind of item usually holds, as it opens: the
    // kind is known before the details are read, so the window keeps its
    // height as they show. One height for every kind cut a track off under
    // its ReplayGain heading and left a summary's window half empty.
    defaultHeight: root.summaryLines(root.subject) > 0
        ? root.summaryLines(root.subject) * root.uiPalette.gridUnit + root.contentPadding + root.footer.implicitHeight
        : root.uiPalette.scaledSize(Kirigami.Units.gridUnit * root.gridUnitsTall(root.subject))
    // It opens at its kind's height each time, until the user gives it a
    // size of their own, which it keeps from then on.
    sizesOnEachOpen: !root._userSized

    // The form's spacing: between a section's rows, and between a label
    // and its value. With a larger font, more, up to twice the default
    // font's (4 and 8 px kept 24 pt rows and columns too close to read
    // apart, and the default font's stay as they were).
    readonly property real rowSpacing: Math.min(2 * Kirigami.Units.smallSpacing,
        root.uiPalette.scaledSize(Kirigami.Units.smallSpacing))
    readonly property real labelSpacing: Math.min(2 * Kirigami.Units.largeSpacing,
        root.uiPalette.scaledSize(Kirigami.Units.largeSpacing))

    // The size it last opened at, and whether it had another as it opened
    // again: the user's.
    property size _givenSize: Qt.size(0, 0)
    property bool _userSized: false
    // Whether it has the size it opened at, its kind's, which the user has
    // not changed.
    readonly property bool atOpeningSize: root.visible && !root._userSized
        && root.width === root._givenSize.width && root.height === root._givenSize.height

    onClosed: root.propertiesApi.close()
    onVisibleChanged: {
        if (root.visible) {
            root._givenSize = Qt.size(root.width, root.height)
        }
    }

    Connections {
        target: root
        function onAboutToShow() {
            if (root._givenSize.width > 0
                    && (root.width !== root._givenSize.width || root.height !== root._givenSize.height)) {
                root._userSized = true
            }
            // From its top, whatever the last item's was scrolled to as
            // it closed.
            propertiesScroll.contentItem.contentY = 0
            // The default button has the keyboard, as in KDE's dialogs, so
            // Enter presses Close; the arrow, Page, Home and End keys still
            // scroll the content from it, and Tab goes on to the view.
            propertiesCloseButton.forceActiveFocus(Qt.PopupFocusReason)
        }
    }

    // The window's height for `subject`, in grid units at the default font:
    // a track's every section, with ReplayGain's four rows and the library
    // and queue's under them. What a longer one holds scrolls.
    function gridUnitsTall(subject) {
        switch (subject) {
        case "track":
            return 45
        case "selection":
            return 19
        case "library":
            return 24
        default:
            return 34
        }
    }

    // A summary's height, for an album, an artist or a library folder: its
    // few rows, in lines of the window's font, with Close a little under
    // the last, 20 to 28 px with the default font (36 to 52 px of bare
    // window stood over it), and the dialogs' inset over them and the
    // buttons under them, which grow less than the font. Grid units
    // scaled with the font left 105 to 112 px over Close at 24 pt. 0 for
    // another kind.
    function summaryLines(subject) {
        switch (subject) {
        case "artist":
            return 13.5
        case "album":
        case "section":
            return 16.5
        case "root":
            return 17.5
        default:
            return 0
        }
    }

    // What the header says the item is.
    function subjectText() {
        switch (root.subject) {
        case "track":
            return I18n.i18nc("@info the kind of item whose properties show", "Track")
        case "album":
            return I18n.i18nc("@info the kind of item whose properties show", "Album")
        case "section":
            return I18n.i18nc("@info the kind of item whose properties show", "Album subfolder")
        case "artist":
            return I18n.i18nc("@info the kind of item whose properties show", "Artist")
        case "root":
            return I18n.i18nc("@info the kind of item whose properties show", "Library folder")
        case "library":
            return I18n.i18nc("@info the kind of item whose properties show", "The whole library")
        case "selection":
            return I18n.i18ncp("@info the kind of item whose properties show", "%1 selected item",
                "%1 selected items", root.propertiesApi.itemCount || 0)
        default:
            return ""
        }
    }

    function failureMessage(reason) {
        switch (reason) {
        case "missing":
            return I18n.i18nc("@info", "The file does not exist.")
        case "permission":
            return I18n.i18nc("@info", "Ferrous is not allowed to read the file.")
        case "folder":
            return I18n.i18nc("@info", "This is a folder, not a file.")
        default:
            return I18n.i18nc("@info", "The file couldn’t be read as audio.")
        }
    }

    function formatCount(count) {
        return Number(count).toLocaleString(Qt.locale(), "f", 0)
    }

    function formatSize(bytes) {
        const value = Number(bytes)
        if (!isFinite(value) || value < 0) {
            return ""
        }
        return Qt.locale().formattedDataSize(value, 1, Locale.DataSizeIecFormat)
    }

    // A file's size and its exact bytes, as Dolphin shows them.
    function formatFileSize(bytes) {
        const value = Number(bytes)
        if (!isFinite(value) || value < 0) {
            return ""
        }
        return I18n.i18ncp("@info file size, then its exact bytes", "%2 (%3 byte)", "%2 (%3 bytes)",
            value, root.formatSize(value), root.formatCount(value))
    }

    function formatTime(seconds) {
        const value = Number(seconds)
        if (!isFinite(value) || value <= 0) {
            return ""
        }
        return new Date(value * 1000).toLocaleString(Qt.locale(), Locale.ShortFormat)
    }

    // A length as the queue shows it: "3:25", "1:02:03".
    function formatDuration(seconds) {
        const value = Number(seconds)
        if (!isFinite(value) || value < 0) {
            return ""
        }
        const total = Math.round(value)
        const hours = Math.floor(total / 3600)
        const minutes = Math.floor((total % 3600) / 60)
        const secs = total % 60
        const two = function(n) { return n < 10 ? "0" + n : String(n) }
        return hours > 0 ? hours + ":" + two(minutes) + ":" + two(secs) : minutes + ":" + two(secs)
    }

    function channelsText(channels) {
        const value = Number(channels)
        if (!isFinite(value) || value <= 0) {
            return ""
        }
        if (value === 1) {
            return I18n.i18nc("@info channel layout", "Mono")
        }
        if (value === 2) {
            return I18n.i18nc("@info channel layout", "Stereo")
        }
        return I18n.i18ncp("@info number of audio channels", "%1 channel", "%1 channels", value)
    }

    // "3 of 9", "3", or nothing.
    function numberOfText(number, total) {
        const n = Number(number) || 0
        const t = Number(total) || 0
        if (n <= 0) {
            return ""
        }
        return t > 0 ? I18n.i18nc("@info track or disc number of the album's", "%1 of %2", n, t) : String(n)
    }

    // A peak, in the locale's figures as every number here, gains and
    // sample rates too (FormatUtils with Qt.locale()): in a decimal-comma
    // locale, "0,966797" stood under "+5.0 dB".
    function peakText(peak) {
        const value = Number(peak)
        return isFinite(value) ? value.toLocaleString(Qt.locale(), "f", 6) : ""
    }

    // Rows with values only: what a file does not say is left out.
    function rows(list) {
        return list.filter(function(row) { return row.value !== undefined && String(row.value).length > 0 })
    }

    function trackSections(d, queueRows) {
        const out = []
        out.push({
            id: "file",
            title: I18n.i18nc("@title:group", "File"),
            rows: [{ id: "path", label: I18n.i18nc("@label", "Location:"), path: String(d.path || ""),
                     value: String(d.path || "") }]
                .concat(root.rows([
                    { id: "size", label: I18n.i18nc("@label", "Size:"),
                      value: d.sizeBytes !== undefined && d.sizeBytes !== null ? root.formatFileSize(d.sizeBytes) : "" },
                    { id: "modified", label: I18n.i18nc("@label", "Modified:"), value: root.formatTime(d.modifiedSecs) }
                ]))
        })
        if (!d.failure) {
            out.push({
                id: "audio",
                title: I18n.i18nc("@title:group", "Audio"),
                rows: root.rows([
                    { id: "format", label: I18n.i18nc("@label", "Format:"), value: String(d.format || "") },
                    { id: "length", label: I18n.i18nc("@label", "Length:"),
                      value: d.durationSecs ? root.formatDuration(d.durationSecs) : "" },
                    { id: "sampleRate", label: I18n.i18nc("@label", "Sample rate:"),
                      value: FormatUtils.formatSampleRateText(d.sampleRateHz, Qt.locale()) },
                    { id: "bitDepth", label: I18n.i18nc("@label", "Bit depth:"),
                      value: d.bitDepth ? I18n.i18nc("@info bit depth", "%1-bit", d.bitDepth) : "" },
                    { id: "channels", label: I18n.i18nc("@label", "Channels:"), value: root.channelsText(d.channels) },
                    { id: "bitrate", label: I18n.i18nc("@label", "Bitrate:"),
                      value: d.bitrateKbps ? I18n.i18nc("@info bitrate", "%1 kbps", d.bitrateKbps) : "" }
                ])
            })
            const t = d.tags || {}
            const tagRows = root.rows([
                { id: "title", label: I18n.i18nc("@label", "Title:"), value: t.title || "" },
                { id: "artist", label: I18n.i18nc("@label", "Artist:"), value: t.artist || "" },
                { id: "album", label: I18n.i18nc("@label", "Album:"), value: t.album || "" },
                { id: "albumArtist", label: I18n.i18nc("@label", "Album artist:"), value: t.albumArtist || "" },
                { id: "genre", label: I18n.i18nc("@label", "Genre:"), value: t.genre || "" },
                { id: "composer", label: I18n.i18nc("@label", "Composer:"), value: t.composer || "" },
                { id: "year", label: I18n.i18nc("@label", "Year:"), value: t.year ? String(t.year) : "" },
                { id: "trackNumber", label: I18n.i18nc("@label", "Track:"),
                  value: root.numberOfText(t.trackNumber, t.trackTotal) },
                { id: "discNumber", label: I18n.i18nc("@label", "Disc:"),
                  value: root.numberOfText(t.discNumber, t.discTotal) },
                { id: "comment", label: I18n.i18nc("@label", "Comment:"), value: t.comment || "" }
            ])
            out.push({
                id: "tags",
                title: I18n.i18nc("@title:group", "Tags"),
                rows: tagRows.length > 0 ? tagRows
                    : [{ id: "noTags", note: true, value: I18n.i18nc("@info", "The file has no tags.") }]
            })
            const g = d.replayGain || {}
            const gainRows = root.rows([
                { id: "trackGain", label: I18n.i18nc("@label", "Track gain:"),
                  value: g.trackGain !== undefined && g.trackGain !== null ? FormatUtils.formatGainDb(g.trackGain, Qt.locale()) : "" },
                { id: "trackPeak", label: I18n.i18nc("@label", "Track peak:"),
                  value: g.trackPeak !== undefined && g.trackPeak !== null ? root.peakText(g.trackPeak) : "" },
                { id: "albumGain", label: I18n.i18nc("@label", "Album gain:"),
                  value: g.albumGain !== undefined && g.albumGain !== null ? FormatUtils.formatGainDb(g.albumGain, Qt.locale()) : "" },
                { id: "albumPeak", label: I18n.i18nc("@label", "Album peak:"),
                  value: g.albumPeak !== undefined && g.albumPeak !== null ? root.peakText(g.albumPeak) : "" }
            ])
            out.push({
                id: "replayGain",
                title: I18n.i18nc("@title:group", "ReplayGain"),
                rows: gainRows.length > 0 ? gainRows
                    : [{ id: "noReplayGain", note: true,
                         value: I18n.i18nc("@info", "The file has no ReplayGain tags.") }]
            })
            const pictures = Number(d.embeddedPictures) || 0
            out.push({
                id: "art",
                title: I18n.i18nc("@title:group", "Embedded Art"),
                rows: [pictures > 0
                    ? { id: "embeddedArt", label: I18n.i18nc("@label embedded pictures", "Pictures:"),
                        value: root.formatCount(pictures) }
                    : { id: "noEmbeddedArt", note: true, value: I18n.i18nc("@info", "The file has no pictures.") }]
            })
        }
        // In the library: the folder it is in, a path as Location's is,
        // under a label that says what it is ("Library: In the library
        // folder /…" said "library" twice before the one fact).
        const libraryRow = d.inLibrary === true
            ? { id: "inLibrary", label: I18n.i18nc("@label", "Library folder:"),
                path: String(d.libraryFolder || ""), value: String(d.libraryFolder || "") }
            : { id: "inLibrary", label: I18n.i18nc("@label", "Library:"),
                value: d.inLibrary === false ? I18n.i18nc("@info", "Not in the library")
                    : I18n.i18nc("@info %1 is why the library could not be read", "Not known: %1",
                        d.libraryError || "") }
        const rowNumbers = queueRows.map(function(row) { return root.formatCount(row) })
        out.push({
            id: "library",
            title: I18n.i18nc("@title:group", "Library and Queue"),
            rows: [
                libraryRow,
                { id: "queueRows", label: I18n.i18nc("@label", "In the queue:"),
                  value: rowNumbers.length > 0
                    ? I18n.i18ncp("@info %2 is a list of row numbers", "Row %2", "Rows %2",
                        rowNumbers.length, rowNumbers.join(I18n.i18nc("@info list separator", ", ")))
                    : I18n.i18nc("@info", "Not in the queue") }
            ]
        })
        return out
    }

    function setSections(d) {
        const out = []
        const albumLike = root.subject === "album" || root.subject === "section"
        const folders = (d.folders || []).slice()
        const folderRows = []
        if (root.subject !== "library") {
            for (let i = 0; i < folders.length; ++i) {
                folderRows.push({ id: "folder", path: folders[i],
                    label: i === 0 ? I18n.i18ncp("@label the folders the items are in", "Folder:", "Folders:", d.folderCount || folders.length) : "",
                    value: folders[i] })
            }
            const more = (d.folderCount || 0) - folders.length
            if (more > 0) {
                folderRows.push({ id: "moreFolders", label: "",
                    value: I18n.i18ncp("@info", "and %1 more folder", "and %1 more folders", more) })
            }
        }
        const trackCount = Number(d.trackCount) || 0
        const outside = Number(d.outsideLibrary) || 0
        const firstYear = Number(d.firstYear) || 0
        const lastYear = Number(d.lastYear) || 0
        const contents = folderRows.concat(root.rows([
            { id: "tracks", label: I18n.i18nc("@label", "Tracks:"),
              value: outside > 0
                ? I18n.i18ncp("@info %2 is the tracks, %3 those not in the library",
                    "%2 (%3 not in the library)", "%2 (%3 not in the library)", outside,
                    root.formatCount(trackCount), root.formatCount(outside))
                : root.formatCount(trackCount) },
            // An album's artists go without saying, and so does an
            // artist's one.
            { id: "artists", label: I18n.i18nc("@label", "Artists:"),
              value: albumLike || (root.subject === "artist" && (Number(d.artistCount) || 0) <= 1)
                ? "" : root.formatCount(d.artistCount || 0) },
            { id: "albums", label: I18n.i18nc("@label", "Albums:"),
              value: albumLike ? "" : root.formatCount(d.albumCount || 0) },
            { id: "years",
              label: firstYear > 0 && firstYear !== lastYear ? I18n.i18nc("@label a range of years", "Years:")
                  : I18n.i18nc("@label", "Year:"),
              value: firstYear <= 0 ? ""
                : firstYear === lastYear ? String(firstYear)
                : I18n.i18nc("@info a range of years", "%1–%2", String(firstYear), String(lastYear)) }
        ]))
        out.push({ id: "contents", title: I18n.i18nc("@title:group", "Contents"), rows: contents })

        const withoutLength = Number(d.tracksWithoutDuration) || 0
        out.push({
            id: "totals",
            title: I18n.i18nc("@title:group", "Totals"),
            rows: [
                { id: "length", label: I18n.i18nc("@label", "Length:"),
                  value: withoutLength > 0
                    ? I18n.i18ncp("@info %2 is the total length", "%2 (%1 track of unknown length)",
                        "%2 (%1 tracks of unknown length)", withoutLength, root.formatDuration(d.durationSecs || 0))
                    : root.formatDuration(d.durationSecs || 0) },
                { id: "size", label: I18n.i18nc("@label", "Size:"), value: root.formatSize(d.sizeBytes || 0) }
            ]
        })

        if (d.formats) {
            const formatRows = []
            for (let i = 0; i < d.formats.length; ++i) {
                const format = d.formats[i]
                // A list, with one separator: "FLAC, 24-bit, 48 kHz".
                const parts = [String(format.format || I18n.i18nc("@info", "Unknown format"))]
                const bitDepth = Number(format.bitDepth)
                if (isFinite(bitDepth) && bitDepth > 0) {
                    parts.push(I18n.i18nc("@info bit depth", "%1-bit", Math.round(bitDepth)))
                }
                const sampleRate = FormatUtils.formatSampleRateText(format.sampleRateHz, Qt.locale())
                if (sampleRate.length > 0) {
                    parts.push(sampleRate)
                }
                const formatText = parts.join(I18n.i18nc("@info list separator", ", "))
                // Its tracks only beside another format's: one format's are
                // the album's, which Tracks counts.
                formatRows.push({ id: "format",
                    label: i === 0 ? I18n.i18ncp("@label the formats of the files", "Format:", "Formats:", d.formats.length) : "",
                    value: d.formats.length > 1
                        ? I18n.i18ncp("@info %2 is a format, %1 its tracks", "%2 (%1 track)", "%2 (%1 tracks)",
                            format.tracks, formatText)
                        : formatText })
            }
            const gained = Number(d.tracksWithAlbumGain) || 0
            const read = d.formats.reduce(function(sum, format) { return sum + (Number(format.tracks) || 0) }, 0)
            // How many tracks have one in their tags, which the value says:
            // a bare "0 of 4 tracks" under "Album gain:" read as a gain of
            // 0, and "Tagged on 0 of 4 tracks" as tags put on a track. Of
            // the files that could be read: one that could not may have a
            // gain or not.
            const someUnread = (Number(d.unreadableCount) || 0) > 0
            formatRows.push({ id: "albumGain", label: I18n.i18nc("@label", "Album gain:"),
                value: read === 0 ? ""
                    : someUnread ? I18n.i18ncp("@info how many of the readable tracks have an album gain tag, %2 of %1",
                        "%2 of %1 readable track tagged", "%2 of %1 readable tracks tagged", read, gained)
                    : gained === read && read > 1
                        ? I18n.i18ncp("@info every one of the tracks has an album gain tag", "All %1 track tagged",
                            "All %1 tracks tagged", read)
                    : I18n.i18ncp("@info how many of the tracks have an album gain tag, %2 of %1",
                        "%2 of %1 track tagged", "%2 of %1 tracks tagged", read, gained) })
            // None when no file could be read, which the section of the
            // files that could not be read says: no heading over nothing.
            const fileRows = root.rows(formatRows)
            if (fileRows.length > 0) {
                out.push({ id: "formats", title: I18n.i18nc("@title:group", "Files"), rows: fileRows })
            }
        }

        const roots = d.roots || []
        if (roots.length > 0) {
            // A folder scanned before Ferrous kept the time has none.
            const scannedText = function(entry) {
                return entry.lastScannedAt ? root.formatTime(entry.lastScannedAt)
                    : I18n.i18nc("@info a library folder's last scan time that is not known", "Unknown")
            }
            const scanRows = []
            if (root.subject === "root") {
                // The folder is named above.
                scanRows.push({ id: "lastScanned", label: I18n.i18nc("@label", "Last scanned:"),
                    value: scannedText(roots[0]) })
            } else {
                // Each folder by its name and path, which tells apart two
                // of one name, and when it was last scanned.
                for (let i = 0; i < roots.length; ++i) {
                    const entry = roots[i]
                    const path = String(entry.path || "")
                    const name = String(entry.name || "").trim()
                    scanRows.push({ id: "lastScanned", path: path, value: path,
                        label: I18n.i18nc("@label %1 is a library folder's name", "%1:",
                            name.length > 0 ? name : FormatUtils.basenameFromPath(path)),
                        detail: I18n.i18nc("@info %1 is when the library folder was last scanned",
                            "Last scanned: %1", scannedText(entry)) })
                }
            }
            out.push({
                id: "scans",
                title: root.subject === "root" ? I18n.i18nc("@title:group", "Scanning")
                    : I18n.i18nc("@title:group", "Library Folders"),
                rows: scanRows
            })
        }

        const unreadable = d.unreadable || []
        if (unreadable.length > 0) {
            const unreadableRows = []
            for (let i = 0; i < unreadable.length; ++i) {
                unreadableRows.push({ id: "unreadable", path: unreadable[i].path,
                    label: "", value: unreadable[i].path,
                    detail: root.failureMessage(unreadable[i].reason || "") })
            }
            const more = (d.unreadableCount || 0) - unreadable.length
            if (more > 0) {
                unreadableRows.push({ id: "moreUnreadable", label: "",
                    value: I18n.i18ncp("@info", "and %1 more file", "and %1 more files", more) })
            }
            out.push({
                id: "unreadable",
                title: I18n.i18ncp("@title:group", "%1 File Couldn’t Be Read", "%1 Files Couldn’t Be Read",
                    d.unreadableCount || unreadable.length),
                rows: unreadableRows
            })
        }
        return out
    }

    // Open Containing Folder on the left, apart from Close, as About's
    // Copy Version Information: beside the path it took half the Location
    // row, which cut the path short. Only a track has one file to show.
    // While the content runs on below it, a rule over the buttons, as
    // Configure's, where the content stops: a heading cut off above the
    // buttons read as theirs, or as a section with nothing in it. The
    // buttons are the dialogs' inset below it.
    footer: Control {
        id: propertiesFooter
        leftPadding: 0
        rightPadding: 0
        topPadding: propertiesButtons.inset
        bottomPadding: 0
        // The arrow, Page, Home and End keys scroll the content from the
        // buttons too.
        Keys.onPressed: function(event) {
            propertiesScroll.scrollForKey(event)
        }
        background: Item {
            Rectangle {
                objectName: "propertiesFoldLine"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 1
                visible: propertiesScroll.overflows
                color: root.uiPalette.seam
            }
        }

        contentItem: RowLayout {
            spacing: 0

            Button {
                objectName: "propertiesOpenFolderButton"
                visible: root.trackPath.length > 0
                Layout.leftMargin: propertiesButtons.inset
                Layout.bottomMargin: propertiesButtons.bottomPadding
                icon.width: propertiesButtons.glyphSize
                icon.height: propertiesButtons.glyphSize
                // The action's glyph, monochrome at every size as Close's is,
                // as Diagnostics' Open Folder: "folder-open" is a place's,
                // which Breeze draws in full colour from 32 px, at 24 pt.
                icon.name: "document-open-folder"
                text: I18n.i18nc("@action:button", "Open Containing Folder")
                onClicked: root.uiBridge.openContainingFolder(root.trackPath)
            }

            Button {
                objectName: "propertiesCopyPathButton"
                visible: root.trackPath.length > 0
                Layout.leftMargin: Kirigami.Units.smallSpacing
                Layout.bottomMargin: propertiesButtons.bottomPadding
                icon.width: propertiesButtons.glyphSize
                icon.height: propertiesButtons.glyphSize
                icon.name: "edit-copy"
                text: I18n.i18nc("@action:button", "Copy Path")
                onClicked: {
                    clipboardText.text = root.trackPath
                    clipboardText.selectAll()
                    clipboardText.copy()
                    clipboardText.text = ""
                }

                // TextEdit converts nonbreaking spaces in file names to spaces on copy.
                TextInput {
                    id: clipboardText
                    visible: false
                }
            }

            Components.DialogButtons {
                id: propertiesButtons
                primary: propertiesCloseButton
                Layout.fillWidth: true

                Button {
                    id: propertiesCloseButton
                    objectName: "propertiesCloseButton"
                    text: I18n.i18nc("@action:button", "Close")
                    icon.name: "window-close"
                    DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                    onClicked: root.reject()
                }
            }
        }
    }

    // Tab reaches it, and the arrow, Page, Home and End keys scroll what
    // runs on below the buttons, as a mouse's wheel does.
    Components.KeyScrollView {
        id: propertiesScroll
        objectName: "propertiesScroll"
        // An arrow key scrolls about a row, a line of the window's font:
        // the platform's grid unit, 18 px, moved under half a row at 24 pt.
        lineStep: root.uiPalette.gridUnit
        // Enter presses the default button from the view too, as in KDE's
        // dialogs; the view's own keys scroll it.
        Keys.onReturnPressed: function(event) {
            event.accepted = propertiesButtons.handleEnter(event, Window.activeFocusItem, root.visible)
        }
        Keys.onEnterPressed: function(event) {
            event.accepted = propertiesButtons.handleEnter(event, Window.activeFocusItem, root.visible)
        }
        // From the window's top and sides down to the rule over the
        // buttons, with the content's inset inside it: the scroll bar runs
        // from the title bar to the rule, and what scrolls up is cut at
        // the window's edge. Inset from the edges, the view started its
        // scroll bar, and cut a heading, in the bare window under the
        // title bar.
        anchors.fill: parent
        // The room for it, down to the rule over the buttons.
        readonly property real room: propertiesScroll.height
        // The content's room at its end, from the rule: the inset the
        // buttons have under the rule.
        readonly property real endRoom: root.contentPadding
        // The least room between the rule and the last row the view opens
        // on: a pixel, so the row ends clear of the rule without touching
        // it. The end's room hid a row that fitted over the rule (Album
        // peak with the default font) and so did a row's spacing (Track at
        // 24 pt, its box ending a pixel over the rule), each leaving a band
        // as tall as a row bare over it and ending a group there as if it
        // were whole.
        readonly property real openingRoom: 1
        // Whether the rows run on below the rule, as laid out (a layout's
        // implicit height, read here, laid it out again within this).
        readonly property bool overflows: propertiesContent.y + propertiesContent.height > propertiesScroll.room
        // The window's height is its kind's, chosen before the details are
        // read, so the room may end inside a heading or a row: at 24 pt a
        // track opened on ReplayGain's heading cut through under the
        // sections over it, or on a tag's row cut through its letters, or
        // on a row whole but on the rule. While the window has that
        // height, the view opens instead ending over the first row that
        // would come nearer the rule than its opening room, or the heading
        // over it with its first row, so it opens on whole rows clear of
        // the rule; this much shorter.
        readonly property real openingCut: root.atOpeningSize && propertiesScroll.overflows
            ? propertiesScroll.room - propertiesScroll.wholeRowsHeight(propertiesScroll.room - propertiesScroll.openingRoom)
            : 0
        // How much of the view's height shows the content: as it scrolls
        // down, it ends as much lower, or faster where the content runs on
        // less than the cut, down to the rule at the content's end, where
        // the last row stands its end's room over the rule, as with a size
        // the user gives it, which the view fills. The view itself and its
        // scroll bar run down to the rule throughout.
        shownHeight: {
            const cut = propertiesScroll.openingCut
            const end = propertiesScroll.contentHeight - propertiesScroll.room
            const scrolled = propertiesScroll.contentItem.contentY
            return propertiesScroll.room
                - (end > 0 ? Math.max(0, cut - scrolled * Math.max(1, cut / end)) : cut)
        }
        leastShownHeight: propertiesScroll.room - propertiesScroll.openingCut
        // The scroll bar's room, while it shows, on its side, whether it is
        // the style's to give or an overlay's, so the content's inset stays
        // clear of it (the text ran 3 px under it).
        readonly property real barRoom: propertiesScroll.ScrollBar.vertical.visible
            ? propertiesScroll.ScrollBar.vertical.width : 0
        leftPadding: propertiesScroll.mirrored ? propertiesScroll.barRoom : 0
        rightPadding: propertiesScroll.mirrored ? 0 : propertiesScroll.barRoom

        // The height down to the first row that ends below `limit`, or the
        // heading over it with its first row, from the content's top.
        function wholeRowsHeight(limit) {
            const items = propertiesContent.children
            for (let i = 0; i < items.length; ++i) {
                const item = items[i]
                if (!item.visible || item.height <= 0) {
                    continue
                }
                const top = propertiesContent.y + item.y
                if (item.objectName.indexOf("propertiesSection_") !== 0) {
                    if (top + item.height > limit) {
                        return top > propertiesContent.y ? Math.min(top, limit) : limit
                    }
                    continue
                }
                // A section: its heading goes with its first row.
                let start = top
                const rows = item.children
                for (let r = 0; r < rows.length; ++r) {
                    const row = rows[r]
                    if (!row.visible || row.objectName.indexOf("propertiesRow_") !== 0) {
                        continue
                    }
                    if (start === null) {
                        start = top + row.y
                    }
                    if (top + row.y + row.height > limit) {
                        return start > propertiesContent.y ? Math.min(start, limit) : limit
                    }
                    start = null
                }
            }
            return limit
        }
        // While it runs on, room under the last row, so at the content's
        // end it stands as far over the rule as the buttons under it.
        contentHeight: propertiesContent.y + propertiesContent.height
            + (propertiesScroll.overflows ? propertiesScroll.endRoom : 0)
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        // The frame it shows while it has the keyboard: around the view, a
        // little in from the window's edges, left of the scroll bar, clear
        // of the content's inset (on the text's edge, it ran into it).
        readonly property real frameInset: Kirigami.Units.smallSpacing
        frameLeftMargin: propertiesScroll.leftPadding + propertiesScroll.frameInset
        frameTopMargin: propertiesScroll.frameInset
        frameRightMargin: propertiesScroll.rightPadding + propertiesScroll.frameInset
        frameBottomMargin: propertiesScroll.room - propertiesScroll.shownHeight + propertiesScroll.frameInset

        // What the view leaves out over the rule, as it opens.
        Item {
            objectName: "propertiesShown"
            width: propertiesScroll.availableWidth
            height: propertiesScroll.contentItem.contentY + propertiesScroll.shownHeight
            clip: true

            ColumnLayout {
                id: propertiesContent
                objectName: "propertiesContent"
                // The dialogs' inset, inside the view: the scroll bar, at the
                // view's edge, has the inset on its left too, so the text never
                // runs under it.
                x: root.contentPadding
                y: root.contentPadding
                width: propertiesScroll.availableWidth - 2 * root.contentPadding
                // With the section headings' margin, 12 px between sections
                // with the default font, and more with a larger one: 12 px
                // between 44 px lines ran them together at 24 pt.
                spacing: root.uiPalette.scaledSize(Kirigami.Units.largeSpacing)

                // What the properties are of: its name, and what it is, a
                // step further from the sections than they are from each
                // other, as the window's subject rather than one of them.
                ColumnLayout {
                    objectName: "propertiesHeader"
                    Layout.fillWidth: true
                    Layout.bottomMargin: root.uiPalette.scaledSize(Kirigami.Units.smallSpacing + 2)
                    spacing: 0

                    Label {
                        objectName: "propertiesItemName"
                        Layout.fillWidth: true
                        text: root.subject === "selection" ? root.subjectText() : root.itemName
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        font.weight: Font.DemiBold
                        font.pointSize: root.uiPalette.baseFont.pointSize * 1.2
                        color: root.uiPalette.text
                    }
                    Label {
                        objectName: "propertiesItemKind"
                        Layout.fillWidth: true
                        visible: root.subject !== "selection" && text.length > 0
                        text: root.subjectText()
                        textFormat: Text.PlainText
                        color: root.uiPalette.textSecondary
                    }
                }

                RowLayout {
                    objectName: "propertiesLoading"
                    visible: root.loading
                    spacing: Kirigami.Units.largeSpacing
                    BusyIndicator {
                        running: root.loading && root.visible
                        Layout.preferredWidth: Kirigami.Units.iconSizes.medium
                        Layout.preferredHeight: Kirigami.Units.iconSizes.medium
                    }
                    Label {
                        text: I18n.i18nc("@info:status", "Reading the details…")
                        textFormat: Text.PlainText
                        color: root.uiPalette.textSecondary
                    }
                }

                // A file that could not be read, or a library that could not:
                // what went wrong, then the system's or the backend's words for
                // it in the small font and secondary ink, as Ferrous's other
                // failures show them.
                RowLayout {
                    id: failureRow
                    objectName: "propertiesFailure"
                    readonly property string causeText: root.kind === "error"
                        ? I18n.i18nc("@info", "The details couldn’t be read.")
                        : root.failureText
                    readonly property string detailText: root.kind === "error"
                        ? String(root.propertiesApi.errorText || "")
                        : root.failureDetail
                    // The whole message, as assistive technology reads it.
                    readonly property string message: [failureRow.causeText, failureRow.detailText]
                        .filter(function(part) { return part.length > 0 }).join("\n")
                    Layout.fillWidth: true
                    visible: !root.loading && failureRow.causeText.length > 0
                    spacing: Kirigami.Units.largeSpacing
                    Accessible.role: Accessible.AlertMessage
                    Accessible.name: failureRow.message

                    Kirigami.Icon {
                        Layout.alignment: Qt.AlignTop
                        Layout.preferredWidth: Kirigami.Units.iconSizes.medium
                        Layout.preferredHeight: Kirigami.Units.iconSizes.medium
                        source: "dialog-error"
                        Accessible.ignored: true
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: root.uiPalette.scaledSize(4)

                        Label {
                            Layout.fillWidth: true
                            text: failureRow.causeText
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: root.uiPalette.text
                        }

                        Components.MessageLabel {
                            Layout.fillWidth: true
                            visible: failureRow.detailText.length > 0
                            message: failureRow.detailText
                            font.pointSize: root.uiPalette.smallPointSize
                            color: root.uiPalette.textSecondary
                        }
                    }
                }

                Repeater {
                    model: root.sections

                    delegate: ColumnLayout {
                        id: section
                        required property var modelData
                        objectName: "propertiesSection_" + section.modelData.id
                        Layout.fillWidth: true
                        spacing: root.rowSpacing

                        Label {
                            objectName: "propertiesSectionTitle"
                            Layout.fillWidth: true
                            Layout.topMargin: root.uiPalette.scaledSize(Kirigami.Units.smallSpacing)
                            text: section.modelData.title
                            textFormat: Text.PlainText
                            font.weight: Font.DemiBold
                            color: root.uiPalette.text
                            Accessible.role: Accessible.Heading
                        }

                        // Each row: its label, right-aligned in a column as wide
                        // as the widest of every section, and its value.
                        Repeater {
                            model: section.modelData.rows

                            delegate: RowLayout {
                                id: propertyRow
                                required property var modelData
                                objectName: "propertiesRow_" + propertyRow.modelData.id
                                readonly property string valueText: String(propertyRow.modelData.value || "")
                                // A sentence of what the section does not have:
                                // under the heading, from its edge, in the
                                // labels' quieter ink, with no label's column
                                // left empty before it.
                                readonly property bool note: !!propertyRow.modelData.note
                                Layout.fillWidth: true
                                spacing: root.labelSpacing

                                Label {
                                    id: rowLabel
                                    objectName: "propertiesRowLabel"
                                    visible: !propertyRow.note
                                    Layout.preferredWidth: labelColumn.width
                                    // At the first line of a value that wraps.
                                    Layout.alignment: Qt.AlignTop
                                    horizontalAlignment: Text.AlignRight
                                    text: propertyRow.modelData.label || ""
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    color: root.uiPalette.textSecondary
                                    Accessible.ignored: text.length === 0
                                }

                                // A path, whole: where it is too long for a
                                // line it wraps, as Dolphin's Properties shows a
                                // location, so none of it waits for a hover
                                // (PathLabel's one line cut it in the middle).
                                // A path that wraps shows where its names start
                                // (BreakableText.structuredPath): lines of whole
                                // folders, a folder wider than a line on lines of
                                // its own, its further lines a little in, and the
                                // file's name on a line of its own at the values'
                                // edge. Qt's line breaking alone broke inside a
                                // file's name ("…/01 -" then "Moth Copper.flac"),
                                // and ran one folder's tail and the next onto a
                                // line; a wrapped folder's tail at the values'
                                // edge read as a folder of its own. The value is
                                // not selectable, so the characters that shape
                                // its lines are copied nowhere; the accessible
                                // name is the path as it is. Under it, what the
                                // dialog says of it, if anything.
                                ColumnLayout {
                                    visible: propertyRow.modelData.path !== undefined
                                    Layout.fillWidth: true
                                    spacing: 0
                                    ColumnLayout {
                                        id: propertiesPath
                                        objectName: "propertiesPath"
                                        readonly property string path: propertyRow.modelData.path !== undefined
                                            ? propertyRow.valueText : ""
                                        // How far in a wrapped name's further
                                        // lines start: two of the font's
                                        // characters.
                                        readonly property real indent: Math.round(2 * pathMetrics.averageCharacterWidth)
                                        Layout.fillWidth: true
                                        spacing: 0
                                        Accessible.role: Accessible.StaticText
                                        Accessible.name: propertiesPath.path

                                        FontMetrics {
                                            id: pathMetrics
                                            font: rowLabel.font
                                        }

                                        Repeater {
                                            model: propertyRow.modelData.path === undefined ? []
                                                : BreakableText.structuredPath(propertiesPath.path, propertiesPath.width,
                                                    function(text) { return pathMetrics.advanceWidth(text) },
                                                    propertiesPath.indent)

                                            delegate: Label {
                                                id: pathLine
                                                required property var modelData
                                                objectName: "propertiesPathLine"
                                                // On the side the line starts.
                                                readonly property real indent: pathLine.modelData.continuation
                                                    ? propertiesPath.indent : 0
                                                readonly property bool fromRight:
                                                    pathLine.effectiveHorizontalAlignment === Text.AlignRight
                                                Layout.fillWidth: true
                                                // Every line from the values'
                                                // edge, whatever the style: by
                                                // its own text, a line of a
                                                // right-to-left name would
                                                // stand at the far edge.
                                                horizontalAlignment: Text.AlignLeft
                                                leftPadding: pathLine.fromRight ? 0 : pathLine.indent
                                                rightPadding: pathLine.fromRight ? pathLine.indent : 0
                                                text: pathLine.modelData.text
                                                textFormat: Text.PlainText
                                                wrapMode: Text.Wrap
                                                color: root.uiPalette.text
                                                Accessible.ignored: true
                                            }
                                        }
                                    }
                                    Label {
                                        visible: !!propertyRow.modelData.detail
                                        Layout.fillWidth: true
                                        text: propertyRow.modelData.detail || ""
                                        textFormat: Text.PlainText
                                        wrapMode: Text.Wrap
                                        color: root.uiPalette.textSecondary
                                    }
                                }

                                Label {
                                    objectName: "propertiesRowValue"
                                    visible: propertyRow.modelData.path === undefined
                                    Layout.fillWidth: true
                                    text: propertyRow.valueText
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    color: propertyRow.note ? root.uiPalette.textSecondary : root.uiPalette.text
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // The labels' column: as wide as the widest label of the sections,
    // between bounds that grow with the font as the labels do.
    Item {
        id: labelColumn
        visible: false
        width: {
            let widest = root.uiPalette.gridUnit * 5
            for (let s = 0; s < root.sections.length; ++s) {
                const rows = root.sections[s].rows
                for (let r = 0; r < rows.length; ++r) {
                    widest = Math.max(widest, labelMetrics.advanceWidth(String(rows[r].label || "")))
                }
            }
            return Math.ceil(Math.min(widest, root.uiPalette.gridUnit * 12))
        }
        FontMetrics {
            id: labelMetrics
            font: root.uiPalette.baseFont
        }
    }
}
