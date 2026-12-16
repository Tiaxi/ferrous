// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Shapes

Shape {
    id: line
    required property bool dark
    width: 1
    ShapePath {
        strokeColor: line.dark ? "#ffdf42" : "#795000"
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
