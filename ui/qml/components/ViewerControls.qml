// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import QtQuick.Controls 2.15
import FerrousUi 1.0
import "." as Components

// The controls of a viewer, as flat 24 px tool buttons (or a title strip's
// size, `viewerButtonSize` with `viewerIconSize` glyphs) 4 px apart on the
// window's colours, or with `plotColors` on the plot's: a button to Recent
// Issues with their count while there are new ones (the viewer covers the
// status bar), "Not following" while the visualization's view is moved away
// from the playhead, a quiet zoom readout and Reset's glyph while the view
// is zoomed, the viewer's own buttons (declared inside, which take
// `plotColors` themselves) and Close.
//
// The items are placed by bindings rather than a Row: a positioner places
// an item that has just appeared only when the window next draws, so the
// readout and Reset would show where they were last until then.
Item {
    id: root

    required property var uiPalette
    required property var closeViewer
    // The plot's colours (UiPalette's PlotColors), or null for the window's.
    property var plotColors: null
    // The view's zoom, 1 at the default; Reset calls resetView.
    property real zoomLevel: 1.0
    property var resetView: null
    // Whether the view does not follow the playhead, as the plot's zoom
    // plate says, and Follow Playhead's shortcut for that.
    property bool noticeShown: false
    property real availableWidth: Infinity
    property string followShortcut: ""
    property string resetToolTip: I18n.i18nc("@info:tooltip", "Reset Zoom")
    property var errorController: null
    // The readout's size: the small font's, or a title strip's own.
    property real readoutPointSize: root.uiPalette.smallPointSize
    property string closeButtonName: "viewerCloseButton"
    // Optional controls before zoom, such as the channel mixer.
    property alias leadingControls: leading.data
    // The viewer's own button before Close, if it has one.
    default property alias viewerControls: viewerControlsRow.data
    // The zoom set off from the viewer's controls by a 1 px divider,
    // `dividerGap` on either side of it, on both viewers' plates and strips.
    property bool dividers: false
    // The viewer's own controls set off from Close by a 1 px divider, as
    // the zoom is: the visualization viewer's mode switch, a choice of two,
    // and the album art viewer's Image Details, beside the button that
    // closes the viewer, so both viewers' rows end the same way (the album
    // art viewer's Close followed Image Details 4 px on). The button to
    // Recent Issues is always set off so from Close where nothing is
    // between them, as during an album art preview, which hides Image
    // Details (beside Close, an error's circled cross read as a second way
    // out).
    property bool closeDivided: false
    // Close, unless the viewer has none here, as with its strip turned off.
    property bool closeShown: true
    // Its buttons' size and their glyphs', which the viewer's own buttons
    // declared inside take too (ViewerToolButton): the design's small tool
    // button, or a title strip's, on its larger type.
    property int viewerButtonSize: root.uiPalette.toolButtonSize
    property int viewerIconSize: root.uiPalette.toolIconSize
    // What a plate under the controls has around them: the readout's text
    // and the dividers are 6 px in from a plate's edge, as on the plot's.
    property real platePadding: 2
    // How far outside its buttons a focused one's ring reaches: 3 px, its
    // 2 px line 1 px clear of the button; on the title strip, 2 px.
    property int focusRingOutset: 3
    // How far below the controls the outer edge of the plate or strip they
    // are on is, which the buttons' tooltips stand clear of.
    property real edgeBelow: 0
    // The button among them the pointer is on, whose tooltip shows rather
    // than the one of the button the keyboard focused (the two overlapped).
    property Item hoveredButton: null

    readonly property bool zoomed: Math.abs(root.zoomLevel - 1.0) > 0.001
    readonly property int unseenIssueCount: root.errorController ? root.errorController.unseenCount : 0
    // Whether an error, rather than warnings alone, is among them.
    readonly property bool unseenIssuesIncludeError: root.errorController
        ? (Number(root.errorController.unseenErrorCount) || 0) > 0
        : false
    // Between buttons: 4 px, and as much more as the font is larger, to
    // 8 px (fixed, it read tight between 24 pt's 46 to 52 px buttons).
    readonly property real spacing: Math.min(8, root.uiPalette.scaledSize(4))
    // On either side of a divider: 6 px, so the line stands centred between
    // the buttons it parts, and a chosen segment's edge or a hovered
    // button's fill never comes 4 px near it (at 4 px before it and 8 px
    // after, it stood off-centre, against Reset's and Close's hover); as
    // much more as the font is larger, to 10 px, as the spacing grows.
    readonly property real dividerGap: Math.min(10, root.uiPalette.scaledSize(6))
    // Which items take room, whatever the auto-hide does.
    readonly property bool readoutShown: root.zoomed
    readonly property bool resetShown: root.zoomed && root.resetView !== null
    readonly property bool issuesShown: root.unseenIssueCount > 0
    readonly property bool viewerControlsShown: viewerControlsRow.implicitWidth > 0

    implicitWidth: root.closeShown ? closeButton.x + closeButton.width
                                   : viewerControlsRow.x + viewerControlsRow.implicitWidth
    implicitHeight: root.viewerButtonSize

    // First, while there are new issues, so it is never Close's neighbour
    // (a red circled cross beside Close's cross read as a second way out),
    // and set off from the rest by a divider.
    Components.ViewerToolButton {
        id: issuesButton
        objectName: "viewerIssuesButton"
        x: 0
        visible: root.issuesShown
        // Its count beside the glyph, as in the status bar it stands in
        // for: a bare circled cross beside Close read as a second way out.
        display: AbstractButton.TextBesideIcon
        labelPointSize: root.readoutPointSize
        uiPalette: root.uiPalette
        plotColors: root.plotColors
        text: I18n.i18ncp("@action:button", "%1 new issue", "%1 new issues",
            root.unseenIssueCount)
        toolTipText: I18n.i18nc("@info:tooltip %1 is the issue count", "%1: Show Recent Issues",
            text)
        // The status bar's glyph for the most severe new issue: an error's
        // ring with a cross, or the warning's triangle.
        icon.name: root.unseenIssuesIncludeError
            ? Qt.resolvedUrl("../assets/status-error.svg")
            : Qt.resolvedUrl("../assets/status-warning.svg")
        // A click leaves the focus where it is: Recent Issues takes it, and
        // the button goes once they are seen, so the focus would come back
        // to a button that is no longer there.
        focusPolicy: Qt.TabFocus
        // An error's in the negative colour as it reads where the button
        // is: the window's, or the plot's own, red on the black of the
        // spectrogram and the album art in a light theme too (it was the
        // plot's white there, and lost what marked it as an error).
        // Warnings alone are in the words' colour, as the status bar never
        // marks them red.
        glyphColor: !root.unseenIssuesIncludeError ? issuesButton.baseTextColor
            : root.plotColors ? root.plotColors.plotNegative
            : root.uiPalette.negative
        onClicked: root.errorController.historyRequested()
    }

    // Where what follows the issues' button starts: after its divider, or
    // at the start without it.
    readonly property bool _issuesDivided: root.issuesShown
        && (root.closeShown || root._viewShown || root.viewerControlsShown)
    readonly property real _afterIssues: !root.issuesShown ? 0
        : root._issuesDivided ? issuesButton.width + 2 * root.dividerGap + 1
        : issuesButton.width + root.spacing

    Rectangle {
        objectName: "viewerControlsIssuesDivider"
        visible: root._issuesDivided
        x: issuesButton.width + root.dividerGap
        y: root._dividerInset
        width: 1
        height: Math.max(0, root.height - 2 * root._dividerInset)
        color: root.plotColors ? root.plotColors.plotPlateEdge : root.uiPalette.seam
    }

    Row {
        id: leading
        x: root._afterIssues
        anchors.verticalCenter: parent.verticalCenter
    }

    readonly property real _beforeZoom: root._afterIssues
        + (leading.implicitWidth > 0 ? leading.implicitWidth + 2 * root.dividerGap + 1 : 0)

    Rectangle {
        visible: leading.implicitWidth > 0
        x: leading.x + leading.implicitWidth + root.dividerGap
        y: root._dividerInset
        width: 1
        height: Math.max(0, root.height - 2 * root._dividerInset)
        color: root.plotColors ? root.plotColors.plotPlateEdge : root.uiPalette.seam
    }

    Components.FollowNotice {
        id: notice
        objectName: "viewerFollowNotice"
        x: Math.max(0, root._beforeZoom - root._dividerInset)
        visible: root.noticeShown
        height: root.viewerButtonSize
        uiPalette: root.uiPalette
        plotColors: root.plotColors
        pointSize: root.readoutPointSize
        // The extra modes leave less space for the notice in a narrow
        // fullscreen strip. Keep the buttons and the zoom readout anchored.
        maximumTextWidth: root.availableWidth - root._beforeZoom
            - (root.readoutShown ? readout.width + root.spacing : 0)
            - (root.resetShown ? resetButton.width : 0)
            - viewerControlsRow.implicitWidth - closeButton.width
            - 2 * (2 * root.dividerGap + 1) - 7
        shortcut: root.followShortcut
        divided: root.readoutShown
        inset: root._dividerInset
    }

    // Quiet: only while the view is zoomed. On the album art viewer's
    // corner plate, 6 px in from its edge, as the plot's zoom readout is.
    Components.ZoomReadout {
        id: readout
        objectName: "viewerZoomReadout"
        // Its text 6 px from the notice's or the issues' divider, as from
        // a plate's edge.
        x: root.noticeShown ? notice.x + notice.implicitWidth + root.platePadding
            : Math.max(0, root._beforeZoom - root._dividerInset)
        leftPadding: 6 - root.platePadding
        visible: root.readoutShown
        height: root.viewerButtonSize
        uiPalette: root.uiPalette
        plotColors: root.plotColors
        zoomLevel: root.zoomLevel
        pointSize: root.readoutPointSize
        rightPadding: 0
    }

    // The plot's Reset Zoom (PlotZoomPlate) (as the word "Reset" in the
    // strip, it was another control than the glyph in the window), the
    // buttons' spacing after the readout's text, so its hover fill and its
    // focus ring, 3 px outside it, stand clear of the text (2 px after it,
    // the fill crowded the "%" and the ring ran 1 px over it).
    Components.ViewerToolButton {
        id: resetButton
        objectName: "viewerResetButton"
        x: readout.x + (root.readoutShown ? readout.width + root.spacing : 0)
        visible: root.resetShown
        uiPalette: root.uiPalette
        plotColors: root.plotColors
        text: root.resetToolTip
        icon.name: "zoom-original"
        onClicked: root.resetView()
    }

    // Where the view's part, the notice and the zoom, ends, and what
    // follows it starts: the notice alone ends at its text, as the readout
    // does (its inset for a plate's edge put the divider 4 px further off).
    readonly property real _zoomEnd: root.resetShown ? resetButton.x + resetButton.width
        : root.readoutShown ? readout.x + readout.width
        : notice.x + notice.implicitWidth - notice.inset
    readonly property bool _viewShown: root.readoutShown || root.noticeShown
    readonly property bool _zoomDivided: root.dividers && root._viewShown
    readonly property real _dividerInset: 6 - root.platePadding
    readonly property real _afterZoom: !root._viewShown ? root._beforeZoom
        : root._zoomDivided ? root._zoomEnd + 2 * root.dividerGap + 1
        : root._zoomEnd + root.spacing

    Rectangle {
        objectName: "viewerControlsDivider"
        visible: root._zoomDivided
        x: root._zoomEnd + root.dividerGap
        y: root._dividerInset
        width: 1
        height: Math.max(0, root.height - 2 * root._dividerInset)
        color: root.plotColors ? root.plotColors.plotPlateEdge : root.uiPalette.seam
    }

    // The viewer's own button, such as the album art viewer's info toggle.
    Item {
        id: viewerControlsRow
        x: root._afterZoom
        implicitWidth: childrenRect.width
        implicitHeight: root.viewerButtonSize
        width: implicitWidth
        height: implicitHeight
    }

    // What Close follows, and whether a divider sets it off: the viewer's
    // own controls, where asked. Without them, Close follows the zoom's
    // divider or the issues', or starts the row.
    readonly property bool _closeDivided: root.closeShown && root.closeDivided && root.viewerControlsShown
    readonly property real _beforeCloseEnd: viewerControlsRow.x + viewerControlsRow.implicitWidth

    Rectangle {
        objectName: "viewerControlsCloseDivider"
        visible: root._closeDivided
        x: root._beforeCloseEnd + root.dividerGap
        y: root._dividerInset
        width: 1
        height: Math.max(0, root.height - 2 * root._dividerInset)
        color: root.plotColors ? root.plotColors.plotPlateEdge : root.uiPalette.seam
    }

    Components.ViewerToolButton {
        id: closeButton
        objectName: root.closeButtonName
        visible: root.closeShown
        x: root._closeDivided ? root._beforeCloseEnd + 2 * root.dividerGap + 1
            : viewerControlsRow.x + (root.viewerControlsShown ? viewerControlsRow.implicitWidth + root.spacing : 0)
        uiPalette: root.uiPalette
        plotColors: root.plotColors
        text: I18n.i18nc("@action:button", "Close")
        // The tooltip names the key, as Image Details' does; the
        // accessible name stays the action alone.
        toolTipText: I18n.i18nc("@info:tooltip %1 is the key", "Close (%1)", "Esc")
        icon.name: "window-close"
        onClicked: root.closeViewer()
    }
}
