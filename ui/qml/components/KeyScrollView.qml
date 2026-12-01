// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Window 2.15
import org.kde.kirigami 2.20 as Kirigami

// A view that Tab reaches and the arrow, Page, Home and End keys scroll.
// Other keys, such as a viewer's Escape, go on.
ScrollView {
    id: root

    // How far the arrow keys scroll.
    property real lineStep: Kirigami.Units.gridUnit
    // How much of its height shows the content, a page of it: less for a
    // view that leaves out some of its bottom; and the least it shows at
    // any scroll, a page up, so that from anywhere it lands on, the page
    // reaches the one it left.
    property real shownHeight: root.contentItem.height
    property real leastShownHeight: root.shownHeight

    contentWidth: availableWidth
    clip: true
    activeFocusOnTab: true
    focusPolicy: Qt.StrongFocus

    // The frame shows while the view itself has the keyboard, which it
    // keeps in its flickable. A control in it with the keyboard draws its
    // own: the view is a focus scope, which has active focus then too.
    readonly property bool framed: root.activeFocus
        && (root.Window.activeFocusItem === root || root.Window.activeFocusItem === root.contentItem)

    // How far in from the view's edges the frame stands, on each side:
    // clear of a view's own inset, or of its scroll bar.
    property real frameLeftMargin: 0
    property real frameTopMargin: 0
    property real frameRightMargin: 0
    property real frameBottomMargin: 0

    background: Item {
        Rectangle {
            objectName: "keyScrollViewFrame"
            anchors.fill: parent
            anchors.leftMargin: root.frameLeftMargin
            anchors.topMargin: root.frameTopMargin
            anchors.rightMargin: root.frameRightMargin
            anchors.bottomMargin: root.frameBottomMargin
            color: "transparent"
            radius: Kirigami.Units.cornerRadius
            border.width: 2
            border.color: root.framed ? Kirigami.Theme.focusColor : "transparent"
        }
    }

    function scrollBy(pixels) {
        const flickable = root.contentItem
        const bottom = Math.max(0, flickable.contentHeight - flickable.height)
        flickable.contentY = Math.max(0, Math.min(bottom, flickable.contentY + pixels))
    }

    // Scrolls no further than it takes to show the content from top to bottom.
    function reveal(top, bottom) {
        const flickable = root.contentItem
        if (top < flickable.contentY) {
            root.scrollBy(top - flickable.contentY)
        } else if (bottom > flickable.contentY + flickable.height) {
            root.scrollBy(Math.min(top - flickable.contentY,
                bottom - flickable.contentY - flickable.height))
        }
    }

    Keys.onPressed: function(event) {
        root.scrollForKey(event)
    }

    // Scrolls for an arrow, Page, Home or End key, and accepts it; leaves
    // any other key. Also for the keys of controls outside the view.
    function scrollForKey(event) {
        const page = Math.max(root.lineStep, root.shownHeight - root.lineStep)
        const pageUp = Math.max(root.lineStep, Math.min(root.leastShownHeight, root.shownHeight) - root.lineStep)
        const all = root.contentItem.contentHeight
        switch (event.key) {
        case Qt.Key_Up: root.scrollBy(-root.lineStep); break
        case Qt.Key_Down: root.scrollBy(root.lineStep); break
        case Qt.Key_PageUp: root.scrollBy(-pageUp); break
        case Qt.Key_PageDown: root.scrollBy(page); break
        case Qt.Key_Home: root.scrollBy(-all); break
        case Qt.Key_End: root.scrollBy(all); break
        default:
            event.accepted = false
            return
        }
        event.accepted = true
    }
}
