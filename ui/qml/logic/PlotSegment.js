.pragma library
.import "ColorUtils.js" as ColorUtils

// The colours of a chosen choice on a plot's plate, a `segment` of a mode
// switch, as PlotToolButton draws them on the main pane's plot: the
// viewers' mode switch (ViewerToolButton's `segment`) takes them from here,
// so both switches show a choice one way. `plotColors` is UiPalette's
// PlotColors; see PlotToolButton for why each step is what it is.

// The plate under the button, opaque. A viewer's title strip is the same
// colour as the plot's plates drawn over its floor.
function plateColor(plotColors) {
    return Qt.tint(plotColors.plotBg, plotColors.plotPlate)
}

function isLightPlate(plotColors) {
    return ColorUtils.relativeLuminance(plateColor(plotColors)) > 0.5
}

// The least opacity of the plot's text colour, from `least` up in whole
// percent, whose tint on the plate is `ratio` on `over`.
function _tintFor(plotColors, least, over, ratio) {
    const plate = plateColor(plotColors)
    for (let percent = Math.round(least * 100); percent < 100; ++percent) {
        const tint = ColorUtils.drawnOver(ColorUtils.withAlpha(plotColors.plotText, percent / 100), plate)
        if (ColorUtils.contrastRatio(tint, over) >= ratio)
            return percent / 100
    }
    return 1
}

// The chosen one's fill: the plot's text colour, 3.15:1 on a dark plate,
// and 7:1 on a light one, where its glyph takes the plate's colour.
function fillColor(plotColors) {
    const plate = plateColor(plotColors)
    const opacity = isLightPlate(plotColors)
        ? _tintFor(plotColors, 0.24, plate, 7)
        : _tintFor(plotColors, 0.24, plate, 3.15)
    return ColorUtils.withAlpha(plotColors.plotText, opacity)
}

// The chosen one's 1 px edge: on a dark plate a quiet highlight, the
// plot's text over the fill 1.25:1 on it; on a light one the fill itself.
function edgeColor(plotColors) {
    const fill = ColorUtils.drawnOver(fillColor(plotColors), plateColor(plotColors))
    if (isLightPlate(plotColors))
        return fill
    for (let percent = 1; percent < 100; ++percent) {
        const edge = ColorUtils.drawnOver(ColorUtils.withAlpha(plotColors.plotText, percent / 100), fill)
        if (ColorUtils.contrastRatio(edge, fill) >= 1.25)
            return edge
    }
    return plotColors.plotText
}

// A hovered one's outline, 4.5:1 on the plate in both themes.
function hoverEdgeColor(plotColors) {
    const plate = plateColor(plotColors)
    return ColorUtils.drawnOver(
        ColorUtils.withAlpha(plotColors.plotText, _tintFor(plotColors, 0.01, plate, 4.5)), plate)
}

// The others' glyphs: at 72 %, 85 % under the pointer, whole while pressed.
const restGlyphOpacity = 0.72
const hoverGlyphOpacity = 0.85
