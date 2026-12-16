// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Shapes

Shape {
    id: line
    required property bool dark
    readonly property color ink: dark ? "#ffdf42" : "#795000"
    width: 1
    ShapePath {
        strokeColor: line.ink
        strokeWidth: 1
        strokeStyle: ShapePath.DashLine
        dashPattern: [1, 3]
        capStyle: ShapePath.RoundCap
        fillColor: "transparent"
        startX: 0
        startY: 0
        PathLine { x: 0; y: line.height }
    }
}
