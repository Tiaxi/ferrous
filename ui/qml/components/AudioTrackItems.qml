// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQml.Models
import QtQuick.Controls
import FerrousUi 1.0
import "." as Components
import "../logic/FormatUtils.js" as FormatUtils

// The same section in Playback (also mirrored to Plasma's Global Menu)
// and in the format's context menu. Append it only when there is a choice.
Instantiator {
    id: root
    required property var uiBridge
    required property Menu targetMenu
    readonly property var tracks: root.uiBridge.audioTracks || []
    model: root.tracks.length > 1 ? root.tracks.length + 1 : 0
    delegate: Components.AppMenuItem {
        required property int index
        readonly property bool isHeading: index === 0
        readonly property var track: root.tracks[index - 1] || ({})
        objectName: isHeading ? "audioTrackHeading" : "audioTrackChoice"
        enabled: !isHeading && !track.unavailable
        checkable: !isHeading
        autoExclusive: !isHeading
        checked: !isHeading && (root.uiBridge.audioTrack > 0
            ? index === root.uiBridge.audioTrack : track.preferred === true)
        text: isHeading ? I18n.i18nc("@title:menu", "Audio Track")
            : FormatUtils.audioTrackLabel(track).replace(/&/g, "&&")
        onTriggered: {
            if (enabled)
                root.uiBridge.selectAudioTrack(index)
        }
    }
    onObjectAdded: (index, item) => root.targetMenu.addItem(item)
    onObjectRemoved: (index, item) => root.targetMenu.removeItem(item)
}
