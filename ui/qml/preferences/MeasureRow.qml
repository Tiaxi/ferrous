// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15

// A row of a page measure (PageMeasure) in place of a control: an empty item
// as large as the control, with its label (Kirigami.FormData.label) and its
// Layout properties as the page gives them.
Item {
    // Whether the page's control shows: a hidden row takes no room.
    property bool shown: true
    // The measures' probes, from the page measure this row is in.
    readonly property var probes: parent ? parent.probes : null

    Accessible.ignored: true
}
