// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15

// A page's place among Configure's pages: the page, made the first time it
// shows, and until then its measure (PageMeasure), which gives the sizes
// the page would. Configure opens as large as its largest page (#585), and
// making every page before its first frame took about two thirds of the
// time it took to open (#734).
Item {
    id: root

    // The page, and its measure.
    property Component page: null
    property Component measure: null
    // Whether the page is in view.
    property bool current: false
    // Whether the page has been made: once in view, or from the start for a
    // page with no measure. It stays.
    readonly property bool made: pageLoader.active

    // The page, once made, and its measure until then.
    readonly property Item item: pageLoader.item
    readonly property Item measureItem: measureLoader.item
    // The page's sizes, from the page or its measure (PreferencesPage).
    readonly property real wholeHeight: root._source ? root._source.wholeHeight : 0
    readonly property real wideWidth: root._source ? root._source.wideWidth : 0
    readonly property real minimumWidth: root._source ? root._source.minimumWidth : 0
    readonly property real preferredWidth: root._source ? root._source.preferredWidth : 0
    readonly property real labelWidth: root._source ? root._source.labelWidth : 0

    readonly property var _source: pageLoader.item || measureLoader.item

    // Makes the page, in place of its measure. The loaders are set here,
    // not bound: a page completes while its loader activates, and a binding
    // of `active` on what this sets then ran again inside itself (a binding
    // loop).
    function make() {
        if (!pageLoader.active) {
            // The page first: its sizes replace the measure's at once.
            pageLoader.active = true
            measureLoader.active = false
        }
    }

    visible: root.current
    onCurrentChanged: {
        if (root.current) {
            root.make()
        }
    }
    Component.onCompleted: {
        if (root.current || root.measure === null) {
            root.make()
        } else {
            measureLoader.active = true
        }
    }

    Loader {
        id: pageLoader
        anchors.fill: parent
        active: false
        sourceComponent: root.page
    }

    Loader {
        id: measureLoader
        anchors.fill: parent
        active: false
        sourceComponent: root.measure
    }
}
