// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

QtObject {
    property bool loading: false
    property string kind: ""
    property string subject: ""
    property string title: ""
    property int itemCount: 0
    property var details: ({})
    property string errorText: ""
    property var queueRows: []
    signal changed()
    function load(request) { return false }
    function close() {}
}
