// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.kde.kirigami 2.20 as Kirigami
import FerrousUi 1.0
import "../components" as Components
import "." as Preferences

// The account, which connects and disconnects at once, and the scrobbling
// settings, which change on OK or Apply.
Preferences.PreferencesPage {
    id: root

    required property var uiBridge

    // 0: disconnected; 1: awaiting browser approval; 2: connected;
    // 3: reauthentication required; 4: error.
    readonly property int authState: root.uiBridge.lastFmAuthState || 0
    readonly property bool connected: root.authState === 2
    // A missing session key or an expired session leaves the account saved.
    readonly property bool hasAccount: (root.uiBridge.lastFmUsername || "").length > 0
    readonly property bool buildConfigured: root.uiBridge.lastFmBuildConfigured === true
    // Which rows show. The rows' spacing follows these, not whether a row
    // shows: while the page is out of view no row does, and the page keeps
    // its height for Configure's.
    // The first line already says when the build has no Last.fm, and a
    // queue another build left is not this one's to send.
    readonly property bool showsStatus: (root.uiBridge.lastFmStatusText || "").length > 0 && root.buildConfigured
    readonly property bool showsPending: (root.uiBridge.lastFmPendingScrobbleCount || 0) > 0 && root.buildConfigured
    readonly property bool showsDropped: (root.uiBridge.lastFmDroppedScrobbleCount || 0) > 0 && root.buildConfigured

    title: I18n.i18nc("@title preferences page", "Last.fm")

    // Without Last.fm in the build, the page is this one statement: it was
    // the Account line, under the setting it disables and a help about a
    // rule the build hasn't, and then a lone disabled check box under it.
    // Centred in the room under the title, under the page's own glyph (one
    // line at the top left stood over the empty page). Over the page, not
    // in its form, which keeps its height for Configure's. Built from its
    // parts, as the iTunes dialog's empty state is: PlaceholderMessage's
    // selectable text would take Ctrl+C and Ctrl+A from the Edit menu.
    property Item unavailablePlaceholder: ColumnLayout {
        objectName: "lastFmUnavailable"
        parent: root
        visible: !root.buildConfigured
        anchors.horizontalCenter: parent.horizontalCenter
        y: Math.round(Math.max(root.bodyTop, root.bodyTop + (root.height - root.bodyTop - height) / 2))
        width: Math.min(root.width - 2 * root.pageSideInset, root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 24))
        spacing: Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing

        // 48 px with the default font, and larger with a larger one, as
        // the line under it.
        Kirigami.Icon {
            objectName: "lastFmUnavailableIcon"
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: root.uiPalette.scaledSize(Kirigami.Units.iconSizes.large)
            Layout.preferredHeight: root.uiPalette.scaledSize(Kirigami.Units.iconSizes.large)
            source: Qt.resolvedUrl("../assets/lastfm.svg")
            isMask: true
            color: root.uiPalette.textSecondary
            Accessible.ignored: true
        }

        Label {
            objectName: "lastFmUnavailableLabel"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: I18n.i18nc("@info", "Last.fm isn’t available in this build.")
        }
    }

    CheckBox {
        id: scrobblingCheckBox
        objectName: "lastFmScrobblingCheckBox"
        // A build without Last.fm can't send a scrobble, as the line above
        // says: there is no setting to show. Its label is emptied with it,
        // as Account's is.
        visible: root.buildConfigured
        Kirigami.FormData.label: root.buildConfigured ? I18n.i18nc("@label", "Scrobbling:") : ""
        text: I18n.i18nc("@option:check", "Scrobble played tracks to Last.fm")
        checked: root.settings.value("lastFmScrobblingEnabled")
        onToggled: root.settings.setValue("lastFmScrobblingEnabled", checked)
    }

    Components.FormHelpText {
        objectName: "lastFmScrobblingHelp"
        uiPalette: root.uiPalette
        checkBox: scrobblingCheckBox
        // When the app would scrobble is nothing to a build that can't.
        visible: root.buildConfigured
        text: I18n.i18nc("@info", "Tracks longer than 30 seconds qualify for scrobbling after you listen to half "
            + "the track or 4 minutes, whichever comes first.")
    }

    // Last.fm's own clients send a track of any length as now playing, so
    // this is on for a new install.
    CheckBox {
        objectName: "lastFmNowPlayingShortTracksCheckBox"
        visible: root.buildConfigured
        text: I18n.i18nc("@option:check", "Show tracks too short to scrobble as now playing")
        checked: root.settings.value("lastFmNowPlayingShortTracks")
        onToggled: root.settings.setValue("lastFmNowPlayingShortTracks", checked)
    }

    CheckBox {
        id: showScrobbleProgressCheckBox
        objectName: "lastFmShowScrobbleProgressCheckBox"
        visible: root.connected
        text: I18n.i18nc("@option:check", "Show the Last.fm status in the status bar")
        checked: root.settings.value("lastFmShowScrobbleProgress")
        onToggled: root.settings.setValue("lastFmShowScrobbleProgress", checked)
    }

    // When a scrobble goes to Last.fm, a choice of its own after the
    // scrobbling switches. Either way it is saved as soon as the play
    // qualifies, so quitting doesn't lose it; held until the track ends, it
    // is sent then, or after the next start if the app quits first. At once
    // is what Ferrous always did, so it is a new install's.
    Components.DialogComboBox {
        objectName: "lastFmSendScrobblesComboBox"
        visible: root.buildConfigured
        Kirigami.FormData.label: root.buildConfigured ? I18n.i18nc("@label:listbox", "Send scrobbles:") : ""
        Layout.preferredWidth: Math.max(Kirigami.Units.gridUnit * 11, implicitWidth)
        model: [
            I18n.i18nc("@item:inlistbox when a scrobble is sent to Last.fm", "As soon as a track qualifies"),
            I18n.i18nc("@item:inlistbox when a scrobble is sent to Last.fm", "When the track ends or changes")
        ]
        currentIndex: root.settings.value("lastFmSendScrobblesAtPlayEnd") === true ? 1 : 0
        onActivated: function(index) { root.settings.setValue("lastFmSendScrobblesAtPlayEnd", index === 1) }
    }

    // The account is a group of its own, as General's groups are apart
    // (it stood 4 px under the scrobbling group's last row).
    Components.FormGroupGap {
        objectName: "lastFmAccountGap"
        uiPalette: root.uiPalette
        visible: root.buildConfigured
    }

    // The line's measure grows with the font (it wrapped at 432 px at
    // 24 pt, beside twice that free). What the form needs for it does not:
    // it still wraps where the page is narrow.
    Label {
        objectName: "lastFmAccountLabel"
        visible: root.buildConfigured
        // Emptied with the row: a label keeps its place while the page is
        // out of view, which would count a row that never shows.
        Kirigami.FormData.label: root.buildConfigured ? I18n.i18nc("@label", "Account:") : ""
        Layout.fillWidth: true
        Layout.preferredWidth: Math.min(implicitWidth, Kirigami.Units.gridUnit * 24)
        Layout.maximumWidth: root.uiPalette.scaledSize(Kirigami.Units.gridUnit * 24)
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        // A reconnect keeps the account until it completes; the line asks
        // for the approval then, which no status repeats.
        text: {
            if (root.authState === 1)
                return I18n.i18nc("@info", "Allow Ferrous in the browser, then complete the connection.")
            if (!root.hasAccount)
                return I18n.i18nc("@info", "Not connected.")
            // A failed reconnect can leave the previous session active.
            if (root.authState === 4)
                return root.uiBridge.lastFmUsername
            return root.connected
                ? I18n.i18nc("@info %1 is the Last.fm account's name", "Connected as %1.", root.uiBridge.lastFmUsername)
                : I18n.i18nc("@info %1 is the Last.fm account's name", "%1 is not connected.", root.uiBridge.lastFmUsername)
        }
    }

    // Only the buttons that apply now, their glyphs at the size of the
    // Library page's. Straight under the account, before its status, whose
    // lines come, go and wrap as tracks play and scrobbles are sent (under
    // them, Disconnect moved with each).
    RowLayout {
        id: accountButtons
        objectName: "lastFmAccountButtons"
        Layout.topMargin: Kirigami.Units.smallSpacing
        Layout.bottomMargin: Kirigami.Units.smallSpacing
        readonly property real glyphSize: root.uiPalette.labelIconSize
        spacing: Kirigami.Units.largeSpacing
        visible: root.buildConfigured

        Button {
            objectName: "lastFmConnectButton"
            visible: root.authState === 0 && !root.hasAccount
            icon.width: accountButtons.glyphSize
            icon.height: accountButtons.glyphSize
            icon.name: "internet-services"
            text: I18n.i18nc("@action:button", "Connect…")
            onClicked: root.uiBridge.beginLastFmAuth()
        }

        Button {
            objectName: "lastFmCompleteButton"
            visible: root.authState === 1
            icon.width: accountButtons.glyphSize
            icon.height: accountButtons.glyphSize
            icon.name: "dialog-ok-apply"
            text: I18n.i18nc("@action:button", "Complete Connection")
            onClicked: root.uiBridge.completeLastFmAuth()
        }

        Button {
            objectName: "lastFmReconnectButton"
            visible: root.hasAccount && root.authState !== 1
            icon.width: accountButtons.glyphSize
            icon.height: accountButtons.glyphSize
            icon.name: "view-refresh"
            text: I18n.i18nc("@action:button", "Reconnect…")
            onClicked: root.uiBridge.beginLastFmAuth()
        }

        Button {
            objectName: "lastFmDisconnectButton"
            visible: root.hasAccount || root.authState !== 0
            icon.width: accountButtons.glyphSize
            icon.height: accountButtons.glyphSize
            icon.name: root.hasAccount ? "network-disconnect" : "dialog-cancel"
            text: root.hasAccount
                ? I18n.i18nc("@action:button", "Disconnect")
                : I18n.i18nc("@action:button", "Cancel Connection")
            onClicked: root.uiBridge.disconnectLastFm()
        }
    }

    Components.FormHelpText {
        id: statusLabel
        objectName: "lastFmStatusLabel"
        uiPalette: root.uiPalette
        // The scrobbles' lines go on from it, as one status.
        trailingSpace: root.showsPending || root.showsDropped
            ? 0
            : Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing - statusLabel.rowSpacing
        visible: root.showsStatus
        text: root.uiBridge.lastFmStatusText || ""
    }

    Components.FormHelpText {
        id: pendingLabel
        objectName: "lastFmPendingLabel"
        uiPalette: root.uiPalette
        // The dropped scrobbles' line goes on from it.
        trailingSpace: root.showsDropped
            ? 0
            : Kirigami.Units.largeSpacing + Kirigami.Units.smallSpacing - pendingLabel.rowSpacing
        visible: root.showsPending
        text: I18n.i18ncp("@info", "%1 scrobble is waiting to be sent.", "%1 scrobbles are waiting to be sent.",
            root.uiBridge.lastFmPendingScrobbleCount || 0)
    }

    // Scrobbles older than Last.fm accepts, or the oldest past the queue's
    // limit, are dropped unsent; this run's count. The diagnostics log says
    // which. Worded as the line above it, without "queue", which everywhere
    // else in Ferrous is the play queue ("discarded from the queue" read as
    // tracks lost from it).
    Components.FormHelpText {
        id: droppedLabel
        objectName: "lastFmDroppedLabel"
        uiPalette: root.uiPalette
        visible: root.showsDropped
        text: I18n.i18ncp("@info", "%1 old scrobble was discarded unsent.",
            "%1 old scrobbles were discarded unsent.", root.uiBridge.lastFmDroppedScrobbleCount || 0)
    }
}
