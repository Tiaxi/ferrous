// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import "." as Components

// A run of a search result's context (SearchPalette.contextMatchRuns), at
// the palette's context column: the matches semibold in the row's primary
// ink, the rest in its secondary ink, so a reader sees at a glance why a
// result whose title has no match was found (weight alone was too slight
// to pick up at the context's small size). A row has one for each of the
// palette's maxContextRuns, plain items as its title's runs
// (SearchPaletteTitleRun), and sets their inks. The row's first shows the
// whole context, regular, where the row has no runs.
Text {
    id: root
    required property Components.SearchPalette searchPalette
    property var run: null
    // The row's secondary ink, and its primary, which its titles have, for
    // the matches: the text colour, on the selection too.
    property color restColor: root.searchPalette.uiPalette.textSecondary
    property color matchColor: root.searchPalette.uiPalette.text
    // The first run's: the whole context and its room, for a row without
    // runs.
    property bool first: false
    property string wholeText: ""
    property real wholeWidth: 0
    objectName: root.searchPalette.namePrefix + "ResultContext"
    visible: root.run ? root.run.width > 0 : root.first
    x: root.searchPalette.contextX + (root.run ? root.run.x : 0)
    width: root.run ? root.run.width : root.wholeWidth
    height: parent ? parent.height : 0
    verticalAlignment: Text.AlignVCenter
    text: root.run ? root.run.text : root.wholeText
    textFormat: Text.PlainText
    elide: Text.ElideRight
    font.family: root.searchPalette.uiPalette.baseFont.family
    font.pointSize: root.searchPalette.uiPalette.smallPointSize
    font.weight: root.run && root.run.match ? Font.DemiBold : Font.Normal
    color: root.run && root.run.match ? root.matchColor : root.restColor
}
