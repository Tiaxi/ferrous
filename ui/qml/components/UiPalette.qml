// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick 2.15
import org.kde.kirigami 2.20 as Kirigami
import "../logic/ColorUtils.js" as ColorUtils

QtObject {
    id: root

    required property var windowRoot

    readonly property bool themeIsDark: ColorUtils.colorLuma(root.windowRoot.palette.window) < 0.45

    // The colour tokens of the #373 design. Every one comes from the
    // window's palette and the Kirigami theme, except the amber of `now`
    // and the spectrogram's plot set, which are not theme colours. The mix
    // amounts are per theme brightness; the comments give what Breeze Dark
    // and Breeze Light produce.

    // Window background: the menu bar, transport, status bar and dialogs'
    // button rows. #202326 / #eff0f1.
    readonly property color chrome: root.windowRoot.palette.window
    // View background: all content. #141618 / #ffffff.
    readonly property color view: root.windowRoot.palette.base
    // View text. #fcfcfc / #232629.
    readonly property color text: Kirigami.Theme.textColor
    // The theme's inactive text, which the lines and the quieter text
    // colours are mixed from. #a1a9b1 / #707d8a.
    readonly property color _inactiveText: Kirigami.Theme.disabledTextColor
    readonly property color accent: Kirigami.Theme.highlightColor
    // Between inactive text and text. #aeb7bd (7.75:1 on chrome) / #4f5a63
    // (7.1:1 on view).
    readonly property color textSecondary: ColorUtils.mixColor(
        root._inactiveText, root.text, root.themeIsDark ? 0.15 : 0.41)
    // Counts, years and track numbers. #91989f / #59626d: lightened or
    // darkened from the mix to be 4.6:1 on the view's hover tint, a margin over
    // 4.5:1 that rendering cannot round away (6.2:1 on view in both).
    // On a row, use textTertiaryOn(selected, hovered): on a selected row
    // it is 3.7:1 on the focused tint, and short of rowFigureContrast on a
    // hovered one.
    readonly property color textTertiary: root.readableOn(root.themeIsDark
        ? ColorUtils.mixColor(root._inactiveText, root.view, 0.134)
        : ColorUtils.mixColor(root._inactiveText, root.text, 0.185),
        [root.view, ColorUtils.drawnOver(root.hover, root.view)], 4.6)
    // The contrast of a row's tertiary figures on a hovered or selected
    // row's tint. Small figures drawn with subpixel antialiasing reach a
    // strongest pixel lighter than their colour, by up to 14% in contrast
    // (in Breeze Light a selected row's 5.08:1 "1" drew at 4.39:1, a
    // hovered row's 4.64:1 "3 tracks" at 4.48:1): at 5.4:1 they
    // draw at 4.5:1 or more. They stay well under the text's contrast.
    readonly property real rowFigureContrast: 5.4
    // Tertiary text on a hovered list row: lightened or darkened to be
    // rowFigureContrast on it, only there, so the rest keeps its step below
    // the secondary colour. On a dialog's list row as well, whose hover is
    // the buttons' tint, the stronger of the two on light.
    readonly property color textTertiaryHovered: root.readableOn(root.textTertiary,
        [root.hoveredRow, ColorUtils.drawnOver(root.hover, root.view)], root.rowFigureContrast)
    // Tertiary text on a selected row, the pointer over it or not, and the
    // list focused or not: the secondary colour, darkened or lightened to
    // be rowFigureContrast on each selection tint.
    readonly property color textTertiarySelected: root.readableOn(root.textSecondary,
        root._selectedRows, root.rowFigureContrast)
    // A field's placeholder, such as Edit Tags' "Mixed", which
    // tells what saving does: the theme's own placeholder colour, its
    // inactive text, darkened or lightened where it is under 4.6:1 on the
    // view, a margin over 4.5:1. #a1a9b1 / #697582 (Breeze Light's own is
    // 4.2:1 on white).
    readonly property color placeholderText: root.readableOn(root._inactiveText, [root.view], 4.6)
    // The artist and album cells of the queue: darkened or lightened where
    // they fall short of 4.5:1 on a selected row under the pointer, as on
    // light. #c5c5c6 / #535557 (#c2c2c3 / #5a5c5e as mixed).
    readonly property color textColumn: root.readableOn(ColorUtils.mixColor(root.text, root.view, 0.25),
        [root.view].concat(root._selectedRows), 4.5)
    // The 1 px line where two regions meet. #383b40 / #d6d9dc.
    readonly property color seam: ColorUtils.mixColor(
        root.chrome, root._inactiveText, root.themeIsDark ? 0.18 : 0.20)
    // The 1 px line under a header row. #26292c / #ebedef.
    readonly property color hairline: ColorUtils.mixColor(
        root.view, root._inactiveText, root.themeIsDark ? 0.128 : 0.137)
    // The 1 px line between chrome and content. #383b40 / #c9cdd1.
    readonly property color chromeLine: ColorUtils.mixColor(
        root.chrome, root._inactiveText, root.themeIsDark ? 0.18 : 0.30)
    // The status bar's progress bars, the library scan's and the Last.fm
    // slot's. The fill: the secondary text, the ink of the glyph and the
    // words beside it, so that a bar, the full one of a scrobble being sent
    // too, is never louder than they are (lightened to 3.1:1 on its
    // trough, it was the brightest mark of the Last.fm slot, over its
    // glyph's letters).
    readonly property color statusBarFill: root.textSecondary
    // The trough is framed: its 1 px frame 4:1 on the status bar, so that
    // the whole reads as a shape of its own at 1x (at 3.2:1 the 1 px frame
    // of the Last.fm slot's 5 px trough read faint on a dark bar), and
    // inside it the view, which the fill stands out on at its full
    // contrast (9.3:1 / 7.1:1), so that the share done and the share to
    // come read apart however much of it is filled. A solid trough could
    // not be 3:1 on both the status bar and the fill: midway between them
    // it was 2.7:1 / 2.5:1 on each, and listening at 0 % and almost done
    // were hard to tell from the trough's end at 1x. The frame stays well
    // under the fill, so the fill is still the bar's strongest mark and
    // no louder than the glyph beside it. #818284 / #737577.
    readonly property color statusBarTroughFrame: root._drawnAt(root.text, root.chrome, 4.0)
    readonly property color statusBarTrough: root.view
    // A queue column's resize handle at rest: a short stroke 3.2:1 on the
    // view, a margin over 3:1, so a pointer user finds it before crossing
    // it (in the seam colour, 1.6:1 / 1.4:1, it read as a faint rule), and
    // well under the column labels it stands beside. #666b70 / #8b9095.
    readonly property color columnHandleRest: root._drawnAt(root.text, root.view, 3.2)
    // The lists' scrollbar thumb (LaneScrollBar), on the view: at rest
    // 3.2:1, a margin over 3:1, as the position cue of every long list and,
    // in a narrow search palette, the one sign that a group goes on below
    // (at 22 % of the text, 2.0:1 / 1.56:1, it faded into the view). Under
    // the pointer, as it widens, 4.5:1, and held down 6:1, each a clear step
    // past the one before. #68696a / #8d8e90, #7f8081 / #747678, #949595 /
    // #616365.
    readonly property color scrollThumb: root._drawnAt(root.text, root.view, 3.2)
    readonly property color scrollThumbHovered: root._drawnAt(root.text, root.view, 4.5)
    readonly property color scrollThumbPressed: root._drawnAt(root.text, root.view, 6.0)
    // Text over the row: the hover tint. The least of it, in whole
    // percent, that is 1.3:1 on the view, so a hovered row stands out in
    // any theme: 10% (#2b2d2f) / 14% (#e0e1e1). It stays nearer to the view
    // than the selection, which is further from it in hue as well.
    readonly property color hover: root._tintOf(root.text, root.view, 1.3)
    // A pressed button: text over it, a clear step past the hover tint, so
    // a press reads apart from a hover (at 10% it read as the hover).
    // The least, in whole percent, that is 1.65:1 on the view: 17% / 25%.
    readonly property color pressed: root._tintOf(root.text, root.view, 1.65)
    // The hover tint of the main window's lists, the library's and the
    // queue's: text over the row, the least of it in whole percent that is
    // 1.35:1 on a dark view and 1.21:1 on a light one: 11 % (#2e2f31) /
    // 10 % (#e9e9ea). It is the bottom step of the rows' ladder, hover <
    // inactive selection < selection < hovered selection, each step some
    // 1.15:1 on dark and 1.1:1 on light, so a row's state reads by its
    // weight and not only by its hue: at 13 % / 14 % (1.45:1 / 1.31:1)
    // the hover was 1.06:1 / 1.02:1 from the inactive selection, and the
    // two read as one band to someone who tells the blue from the grey
    // poorly. On dark, any fainter and a hovered row fades across a wide
    // list (at 1.3:1 it did); on light, where a grey band reads sooner,
    // the ladder's top is held under the focus ring's 3:1, and this leaves
    // its steps room. It is neutral, the selections blue.
    readonly property color rowHover: root._tintOf(root.text, root.view, root.themeIsDark ? 1.35 : 1.21)
    // A hovered row of the library or the queue: rowHover on the view.
    readonly property color hoveredRow: ColorUtils.drawnOver(root.rowHover, root.view)
    // The view mixed with the accent: 1.83:1 / 1.47:1 on the view, a
    // clear step past the inactive selection in weight as well as in
    // colour (at 26 %, #1f3e4e, the two were 1.04:1 apart on dark, and
    // nothing said which list takes Enter or Delete after a click; at
    // 38 %, #b5e0f7, the light one was 1.05:1 from it). No stronger: the
    // hovered step above it has to keep the text 7:1 and the light focus
    // ring 3:1, and room for it there is what makes it seen. #21475b /
    // #acdcf6.
    readonly property color selection: ColorUtils.mixColor(
        root.view, root.accent, root.themeIsDark ? 0.32 : 0.43)
    // The selection of a list without keyboard focus: quieter than the
    // selection, yet a step further from the view than a hovered row:
    // 1.56:1 / 1.34:1 on the view, between rowHover's 1.35:1 / 1.21:1 and
    // the selection's 1.83:1 / 1.47:1. It differs from the selection by
    // its colour as well as by its weight: the view mixed with 25 % / 33 %
    // of the accent, then at 60 % of that mix's saturation and the same
    // luminance, so it reads as a selection at rest rather than a second
    // active one (at full saturation, #1e3a4a / #bfe4f8, it was some
    // 1.5 / 2.8 ΔE from the selection). #293b45 / #cde2ed.
    readonly property color selectionInactive: root._desaturated(
        ColorUtils.mixColor(root.view, root.accent, root.themeIsDark ? 0.25 : 0.33), 0.6)
    // A selected queue row under the pointer: the text colour over the
    // selection, active or inactive, so a selected row answers the pointer
    // as the others do, the top step of the rows' ladder, 1.25:1 / 1.13:1
    // past the selection. See _selectionHoverShare: 8 % / 7 % in Breeze,
    // #335568 / #a2cfe8; the inactive one 5 % / 7 %, #33454e / #c1d5df. The
    // secondary and column text, the amber and the warning mark are made
    // readable on it.
    readonly property color selectionHovered: ColorUtils.mixColor(
        root.selection, root.text, root._selectionHoverShare)
    readonly property color selectionInactiveHovered: ColorUtils.mixColor(
        root.selectionInactive, root.text, root._selectionInactiveHoverShare)
    // A selected queue row held down by the pointer, until it is let go
    // or dragged: the hovered selection at a higher saturation and the
    // same luminance, a more intense blue, #215673 / #94d1f1 in Breeze, so
    // a press reads apart from the pointer resting on the row (it was the
    // hovered colour). Every text keeps its contrast on it: any darker
    // put the light secondary text and the dark amber under 4.5:1, and the
    // light focus ring under 3:1. A pressed row's list has focus, so there
    // is no inactive one.
    readonly property color selectionPressed: root._desaturated(root.selectionHovered, root._pressedSaturation)
    // How much more saturated the pressed selection is: some 6 ΔE from
    // the hovered one in both themes. Light blues saturate sooner: at the
    // dark theme's 1.6, Breeze Light's #84d3fc, 12 ΔE away, was the
    // loudest fill of the list for a state that lasts while a button is
    // held.
    readonly property real _pressedSaturation: root.themeIsDark ? 1.6 : 1.3
    readonly property var _selectedRows: [root.selection, root.selectionInactive,
                                          root.selectionHovered, root.selectionInactiveHovered,
                                          root.selectionPressed]
    // The contrast of a selected row's secondary text, its length and an
    // unreadable title, and of its column text on each selection tint: a
    // step over the figures' rowFigureContrast, as on the view, so that
    // neither reads under the row's track number (at 4.5:1, a selected
    // row's "3:20" and an unreadable title read weaker than its "3").
    readonly property real rowSecondaryContrast: 6.0
    // The secondary text on a selected row: lightened or darkened to be
    // rowSecondaryContrast on each selection tint. #dee1e4 / #3c4249.
    readonly property color textSecondarySelected: root.readableOn(root.textSecondary, root._selectedRows,
                                                                   root.rowSecondaryContrast)
    // The artist and album cells of a selected queue row, likewise.
    // #e1e1e1 / #414344.
    readonly property color textColumnSelected: root.readableOn(root.textColumn, root._selectedRows,
                                                                root.rowSecondaryContrast)
    // An unreadable file's mark on a selected row: the negative colour, 3:1
    // on each. #ef7682 / #c4293b.
    readonly property color negativeSelected: root.readableOn(root.negative, root._selectedRows, 3)
    // The 1 px ring on the focused row: the accent, lighter on dark and
    // darker on light, to stand out from the selection tint. #6cc5f2 / #1a74a8.
    readonly property color focusRing: root.themeIsDark
        ? root._withHslLightness(root.accent, 1.03, 0.686)
        : root._withHslLightness(root.accent, 0.89, 0.38)
    // #3daee9 / #1b73a1: the accent, darkened on light to read as text, and
    // at least 4.5:1 on both the window colour (dialogs, Recent Issues) and
    // the view: a theme whose accent falls short on either has the link's
    // lightness moved away from them until it reaches that.
    readonly property color link: root.readableOn(root.themeIsDark ? root.accent : root.focusRing,
                                                  [root.chrome, root.view], 4.5)
    // The place of a queue row marked to play next: the accent, at its own
    // saturation, on the row's figures' ladder. It sits beside the row's
    // number, a figure as small, so each state holds it to the figures'
    // rowFigureContrast (at 4.5:1 the light hovered row drew its "1" at
    // 3.86:1). At rest and on a selected row it keeps the accent's hue
    // and saturation and no more than that contrast, so it reads blue
    // beside the grey number: held to the number's own contrast as well,
    // the light place took the number's luminance (#196790 beside
    // #5b6475), and a dark selected row's turned near white (#b0def6
    // beside #d1d6d3), on the row just marked. Use playNextOn(selected,
    // hovered). #3daee9 / #126e9f on the view.
    readonly property color playNext: root.readableOn(root.accent, [root.view], root.rowFigureContrast)
    // On a hovered row, and on a dialog's hovered list row: no weaker
    // than the number beside it, which steps up there too. #46b2ea /
    // #0f5b83.
    readonly property color playNextHovered: root.readableBeside(root.playNext, root.textTertiaryHovered,
        [root.hoveredRow, ColorUtils.drawnOver(root.hover, root.view)], root.rowFigureContrast)
    // On a selected row, the list focused or not. #7dc9f0 / #0e557a.
    readonly property color playNextSelected: root.readableOn(root.accent,
        [root.selection, root.selectionInactive], root.rowFigureContrast)
    // On a selected row under the pointer or held down: a step past the
    // selected one, as the row's tint steps up, and no weaker than the
    // number beside it on any selection tint, as the tint fades between
    // them. #b0def6 / #0c4b6c.
    readonly property color playNextSelectedHovered: root.readableBeside(root.accent, root.textTertiarySelected,
        root._selectedRows, root.rowFigureContrast)
    // #ed5a6a / #c4293b: the theme's negative text, lightened on dark and
    // darkened on light for text contrast.
    readonly property color negative: root.themeIsDark
        ? root._withHslLightness(Kirigami.Theme.negativeTextColor, 1.18, 0.639)
        : root._withHslLightness(Kirigami.Theme.negativeTextColor, 0.96, 0.465)
    // The theme's neutral (warning) colour, as a glyph draws it on the
    // window's background and the view's: 3:1 on both, the least for a
    // mark that is not text. Breeze's #f67400 as it is on dark, darkened on
    // light. Recent Issues' warning triangle; never the main window, whose
    // amber marks only what is playing.
    readonly property color neutral: root.readableOn(Kirigami.Theme.neutralTextColor, [root.chrome, root.view], 3)
    // The seek bar's waveform. #b9e1f5 / #2c566c.
    readonly property color wave: ColorUtils.mixColor(root.text, root.accent, 0.35)
    // The visualization pane's waveform: in a light theme the seek bar's;
    // in a dark one quieter, the accent's hue at 55 % of its saturation and
    // 61 % lightness, #70a9c7, some 7.1:1 on the view (the seek bar's
    // #b9e1f5, 13:1 over some 29 % of the pane, was the brightest mass of
    // the dark window, and #87bad4, 8.6:1, still outshone the cover). One
    // tone: no played part apart. The waveform's level meter is mixed from
    // it.
    readonly property color paneWave: root.themeIsDark ? root._withHslLightness(root.accent, 0.55, 0.61) : root.wave
    // Fixed: the spectrogram colour map's amber. It marks only what is
    // playing: the playing row's glyph and title, the playing tree row and
    // the name of a collapsed tree row that holds it, on a row that is not
    // selected (a selected one takes `nowSelected`). The light one is the
    // map's amber darkened to be 4.5:1 on the view and on a hovered row, a
    // list's or another item's. #f2b035 / #905200 (darkened for the
    // selection too, as it was, every playing row on white read brown,
    // #7c4600).
    readonly property color now: root.themeIsDark
        ? root._nowDark
        : root.readableOn(root._nowLight,
            [root.view, root.hoveredRow, ColorUtils.drawnOver(root.hover, root.view)], 4.5)
    readonly property color _nowDark: "#f2b035"
    readonly property color _nowLight: "#955500"
    // The amber of a selected playing row: `now`, made 4.5:1 on every
    // selection tint, lighter on dark (under the pointer too, whose step
    // the amber no longer holds back), darker on light. #f4b94d / #7c4600.
    readonly property color nowSelected: root.readableOn(root.now, root._selectedRows, 4.5)
    // The amber of a mark that is not text, the seek playhead's, on the
    // opaque `backgrounds` it is drawn on: the map's amber, or on light ones
    // as much darker as reaching 3:1 on them needs, the least for a mark
    // (the text's #7c4600 read as a brown tick on the light transport).
    // #f2b035 / #ac740b on Breeze's Header colours.
    function nowMarkOn(backgrounds) {
        return root.readableOn(root._nowDark, backgrounds, 3)
    }
    // The opacity of the amber name of a collapsed tree row that holds the
    // playing track while it is paused: 70%, or more where that is under
    // 4.5:1 on the row's background, plain or hovered, so the name stays as
    // readable as the queue's amber title. `now` on an unselected row;
    // `nowSelected` on a selected one, under the pointer too, whose own
    // opacity spares unselected rows its higher one (`nowSelected` is just
    // 4.5:1 on a hovered selection, so hardly fades there).
    readonly property real nowPausedOpacity: root._pausedOpacity(root.now,
        [root.view, root.hoveredRow, ColorUtils.drawnOver(root.hover, root.view)])
    readonly property real nowSelectedPausedOpacity: root._pausedOpacity(root.nowSelected, root._selectedRows)
    function _pausedOpacity(color, backgrounds) {
        let opacity = 0.7
        for (let i = 0; i < backgrounds.length; ++i) {
            opacity = Math.max(opacity, ColorUtils.opacityForContrast(color, backgrounds[i], 0.7, 4.5))
        }
        return opacity
    }
    // The scrim behind the search palette: black, 65% on dark, where less
    // left the window behind it nearly as bright as the palette,
    // and 25% on light, where black reads much sooner.
    readonly property color dim: Qt.rgba(0, 0, 0, root.themeIsDark ? 0.65 : 0.25)

    // The hover and pressed tints on another opaque `background` than the
    // view, such as the transport's Header chrome: as strong on it as
    // `hover` and `pressed` are on the view.
    function hoverOn(background) {
        return root._tintOf(root.text, background, 1.3)
    }
    function pressedOn(background) {
        return root._tintOf(root.text, background, 1.65)
    }

    // `color`, or, where it is under `ratio` on any of the opaque
    // `backgrounds`, the nearest HSL lightness of it that reaches it on all
    // of them: darker on light backgrounds, lighter on dark ones.
    function readableOn(color, backgrounds, ratio) {
        return root._readableAt(color, backgrounds, backgrounds.map(function() { return ratio }))
    }

    // readableOn, and on each background at least as far as `reference`,
    // the text it stands beside, is: never the weaker of the two there.
    function readableBeside(color, reference, backgrounds, ratio) {
        return root._readableAt(color, backgrounds, backgrounds.map(function(background) {
            return Math.max(ratio, ColorUtils.contrastRatio(reference, background))
        }))
    }

    // `color`, or the nearest HSL lightness of it that is ratios[i] on
    // backgrounds[i], each of them.
    function _readableAt(color, backgrounds, ratios) {
        const reaches = function(candidate) {
            for (let i = 0; i < backgrounds.length; ++i) {
                if (ColorUtils.contrastRatio(candidate, backgrounds[i]) < ratios[i]) {
                    return false
                }
            }
            return true
        }
        if (reaches(color)) {
            return color
        }
        const darker = ColorUtils.relativeLuminance(backgrounds[0]) > 0.18
        for (let step = 1; step <= 100; ++step) {
            const lightness = color.hslLightness + (darker ? -step : step) / 100
            if (lightness < 0 || lightness > 1) {
                break
            }
            const candidate = root._withHslLightness(color, 1, lightness)
            if (reaches(candidate)) {
                return candidate
            }
        }
        return darker ? Qt.rgba(0, 0, 0, 1) : Qt.rgba(1, 1, 1, 1)
    }

    // `color` at the least opacity, in whole percent from 5% up to 30%,
    // that is `ratio` on the opaque `background`.
    // `color` drawn over `background` at the least alpha, in whole percent,
    // that is `ratio` on it: opaque.
    function _drawnAt(color, background, ratio) {
        for (let percent = 1; percent < 100; ++percent) {
            const drawn = ColorUtils.drawnOver(ColorUtils.withAlpha(color, percent / 100), background)
            if (ColorUtils.contrastRatio(drawn, background) >= ratio) {
                return drawn
            }
        }
        return ColorUtils.drawnOver(color, background)
    }

    // The meter's peak tick: the bar's own hue, lightened over a dark
    // trough or deepened over a light one until it reads at `ratio` on it.
    // The peak belongs to the bar, in its hue; the reference ticks beside
    // it stay neutral, so the two no longer read as one set of small marks.
    function _peakOf(hue, background, ratio) {
        const toward = ColorUtils.relativeLuminance(background) < 0.18 ? Qt.rgba(1, 1, 1, 1) : Qt.rgba(0, 0, 0, 1)
        for (let percent = 0; percent <= 100; ++percent) {
            const peak = ColorUtils.mixColor(hue, toward, percent / 100)
            if (ColorUtils.contrastRatio(peak, background) >= ratio)
                return Qt.rgba(peak.r, peak.g, peak.b, 1)
        }
        return toward
    }

    function _tintOf(color, background, ratio) {
        for (let percent = 5; percent < 30; ++percent) {
            const tint = ColorUtils.withAlpha(color, percent / 100)
            if (ColorUtils.contrastRatio(ColorUtils.drawnOver(tint, background), background) >= ratio) {
                return tint
            }
        }
        return ColorUtils.withAlpha(color, 0.3)
    }

    // The share of the text colour over the selection under the pointer:
    // the least, in whole percent, that steps it 1.25:1 past the
    // selection, so a hovered selected row reads at a glance (at 5 %,
    // 1.15:1, a single dark row was easy to miss), and no more than keeps
    // the text 7:1 and the focus ring 3:1 on it and on the pressed
    // selection. 8 % / 7 % in Breeze: on light the focus ring stops it at
    // 1.13:1. The other texts and the marks of a selected row are made
    // readable on it in turn (`textSecondarySelected`, `textColumn`,
    // `nowSelected`, `negativeSelected`).
    readonly property real _selectionHoverShare: root._hoverShare(root.selection, function(hovered) {
        return ColorUtils.contrastRatio(root.focusRing, root._desaturated(hovered, root._pressedSaturation)) >= 3
            && ColorUtils.contrastRatio(root.text, root._desaturated(hovered, root._pressedSaturation)) >= 7
    })
    // The inactive selection's: as far, yet no further than the active
    // one's, and on dark short of the active selection's weight on the
    // view, so another list's selection under the pointer never outweighs
    // the focused list's (on light the two are some 10 ΔE apart in
    // colour). 5 % / 7 % in Breeze.
    readonly property real _selectionInactiveHoverShare: root._hoverShare(root.selectionInactive, function(hovered, share) {
        return share <= root._selectionHoverShare
            && (!root.themeIsDark
                || ColorUtils.contrastRatio(hovered, root.view) < ColorUtils.contrastRatio(root.selection, root.view))
    })

    // The share of the text over `selection` under the pointer: the least,
    // in whole percent, that is 1.25:1 on it, or else the most that keeps
    // the text 7:1 and the focus ring 3:1 on it and that `allows(hovered,
    // share)`.
    function _hoverShare(selection, allows) {
        let share = 0
        for (let percent = 1; percent <= 30; ++percent) {
            const hovered = ColorUtils.mixColor(selection, root.text, percent / 100)
            if (ColorUtils.contrastRatio(root.text, hovered) < 7
                    || ColorUtils.contrastRatio(root.focusRing, hovered) < 3
                    || !allows(hovered, percent / 100)) {
                break
            }
            share = percent / 100
            if (ColorUtils.contrastRatio(hovered, selection) >= 1.25) {
                break
            }
        }
        return share
    }

    // Tertiary text steps up to the selected row's own on a selected row,
    // and to the hovered row's own on a hovered one.
    function textTertiaryOn(selected, hovered) {
        return selected ? root.textTertiarySelected : (hovered ? root.textTertiaryHovered : root.textTertiary)
    }

    // A place to play next steps up with the row's number beside it.
    function playNextOn(selected, hovered) {
        return selected ? (hovered ? root.playNextSelectedHovered : root.playNextSelected)
                        : (hovered ? root.playNextHovered : root.playNext)
    }

    // `base` with its saturation scaled by `saturationScale` and its HSL
    // lightness moved so that its relative luminance, and so its contrast
    // with any colour, stays as it was.
    function _desaturated(base, saturationScale) {
        const target = ColorUtils.relativeLuminance(base)
        let low = 0
        let high = 1
        for (let i = 0; i < 24; ++i) {
            const middle = (low + high) / 2
            if (ColorUtils.relativeLuminance(root._withHslLightness(base, saturationScale, middle)) < target) {
                low = middle
            } else {
                high = middle
            }
        }
        return root._withHslLightness(base, saturationScale, (low + high) / 2)
    }

    // `base` with its saturation scaled by `saturationScale` and its HSL
    // lightness set to `lightness`, as an RGB colour like the others.
    function _withHslLightness(base, saturationScale, lightness) {
        const hsl = Qt.hsla(Math.max(0, base.hslHue),
                            ColorUtils.clamp01(base.hslSaturation * saturationScale),
                            lightness, 1)
        return Qt.rgba(hsl.r, hsl.g, hsl.b, 1)
    }

    // The colours of everything drawn on a visualization: they come from
    // the plot it sits on, never from the window.
    component PlotColors: QtObject {
        // The floor, where the plot has nothing to draw.
        required property color plotBg
        // A label plate, with a 1 px edge outside it.
        required property color plotPlate
        required property color plotPlateEdge
        // A viewer's title strip over the plot: opaque, so nothing under it,
        // such as the playhead or the plot itself, shows through.
        required property color plotStrip
        required property color plotText
        required property color plotTextSecondary
        // Text.Outline around scale labels.
        required property color plotOutline
        // The 1 px line between lanes.
        required property color plotLaneSeam
        required property color plotTick
        // The crosshair's 1 px dashed lines, which tie its readouts on the
        // axes to the point under the pointer: translucent, so that over
        // the data they take its tone, and at least 3:1 on the floor they
        // cross, the most of the plot's lines short of the playhead and the
        // readout's text.
        required property color plotGuide
        required property color plotLink
        // The level meter: its track, the bar on it, the gaps under its
        // lamp and its peak tick, and its scale's ticks. On the
        // spectrogram, the fill is the colour map's.
        required property color meterTrough
        required property color meterFill
        required property color meterSeam
        required property color meterPeak
        required property color meterClipOff
        required property color meterTick
        // The 3 px of the meter's column between the plot's seam and the
        // trough: the plot's floor, in every mode, so the column is the
        // seam, a breath of the floor and the trough, which its own step
        // off the floor sets apart (the waveform's tips and the kHz ticks
        // ran into a column with the seam alone). A line there, 3:1 on the
        // trough and some 5:1 on the floor, stood beside the seam as a
        // double-ruled wire down the pane's edge, louder than any seam of
        // the window.
        required property color meterKeyline
        // The meter before any audio, while the pane is at rest: its track
        // in the plot's floor and its marks in the rest lines' colour, so
        // it is of one piece with the pane waiting (a lit trough stood out
        // as the one instrument switched on).
        required property color meterRestTrough
        required property color meterRestTick
        // A checked tool button on a plate: a solid fill, at least 3:1 on
        // the plate, and its glyph or letter, at least 4.5:1 on the fill.
        required property color checkedFill
        required property color checkedGlyph
        // The 1 px edge inside a chosen choice on a plate, as the mode
        // switch's chosen segment and a viewer's info toggle while on, over
        // their neutral fill (the fill alone was 1.4 to 1.7:1): at least
        // 3:1 on the plate and on the fill.
        required property color segmentEdge
        // A tool button's keyboard focus ring, at least 3:1 on the plate.
        required property color plotFocusRing
        // An error's mark on the plot, such as a viewer's button to Recent
        // Issues: the negative colour as it reads on the plot's own
        // brightness, so a dark plot keeps it red in a light theme too.
        required property color plotNegative
    }

    // The plot's floor: black, fixed, the same in both themes, and the
    // spectrogram colour map's lowest colour, silence
    // (SpectrogramColorMap::kFloor, which a test keeps equal to it), as in
    // SoX's and Adobe Audition's spectral displays. It is also what the
    // spectrogram shows where it has no column to draw while a track is
    // loaded: while it is analysed, paused before its first column, and the
    // part of a rolling view not yet filled, so the pane is never two
    // grounds at once. An indigo floor (#762) matched the pane but made the
    // map climb out of indigo, and the quietest levels all but vanished
    // into it.
    readonly property color plotFloor: "#000000"
    // The lines across a lane of a loaded track not yet drawn: white 11 %
    // over the black floor, #1c1c1c, 1.2:1.
    readonly property color plotFloorLine: ColorUtils.drawnOver(Qt.rgba(1, 1, 1, 0.11), root.plotFloor)
    // The spectrogram's ground while no track is loaded (first run, or
    // since the queue was cleared): the app icon's deep indigo, as the
    // no-cover stand-in, so the resting window shows a Ferrous pane
    // waiting rather than a black slab, worst in a light theme. Whenever a
    // track is loaded the ground is plotFloor, from the frame the track
    // comes in (no fade: fades in this pane dipped through black), so
    // indigo and black never show together. Silence in the colour map
    // stays black (#948).
    readonly property color plotRestFloor: root.coverStandIn
    // Its lines across the lanes: white 13 % over it, #332649, 1.38:1, a
    // step clearer than 11 % (1.3:1, lost on a monitor that crushes
    // darks) and well under the seam's lit edge (2.6:1), so the lanes'
    // boundary still outranks them.
    readonly property color plotRestLine: ColorUtils.drawnOver(Qt.rgba(1, 1, 1, 0.13), root.plotRestFloor)
    // The app icon's deep indigo: the ground of the plot at rest
    // (plotRestFloor), the same in both themes, and in a dark theme of the
    // stand-ins for a missing cover (noCoverTile).
    readonly property color coverStandIn: "#14062e"
    // A 1 px edge around the library's and the search's no-art thumbnail
    // in a dark theme: lighter than the tile, towards the app icon's rim,
    // as the icon's tile has one, so it reads as a cover rather than a
    // hole.
    readonly property color coverStandInEdge: ColorUtils.mixColor(root.coverStandIn, Qt.color("#6a4ad0"), 0.45)
    // The stand-in for a missing cover, the now-playing panel's at any
    // size and the no-cover tile of the library and the search
    // (NoCoverTile): the icon's indigo in a dark theme. In a
    // light one a light indigo tile with a darker indigo rim (a near-black
    // square was the heaviest mass of a white sidebar, over the track's
    // own text, and a run of albums without covers a column of them down a
    // white list); the library's mark on it is a darker indigo
    // (no-art-mark-light.svg, 6.5:1).
    readonly property color noCoverTile: root.themeIsDark ? root.coverStandIn : "#ebe7f4"
    readonly property color noCoverTileEdge: root.themeIsDark ? root.coverStandInEdge : "#c9c2dc"
    // The now-playing stand-in's 1 px edge where it meets the view: in a
    // dark theme a muted violet a step over the plot's seam (#382d50, at
    // 1.43:1 on the view, the wide tile's foot all but vanished), 1.5:1,
    // its chroma under half the thumbnail's (#3b2577, which at 360 px read
    // as a saturated violet fringe, a frame on one side); in a light one
    // the light tile's rim.
    readonly property color standInEdge: root.themeIsDark ? "#463a62" : root.noCoverTileEdge
    // The now-playing stand-in's mark (AlbumArtTile), as drawn on that
    // tile: a cover's mark, not the plot's data, one ladder of contrast in
    // both themes. The glide in the icon's amber, its hue and chroma kept,
    // 5.1:1 (on the dark tile its value as at 68 %; mixed toward the floor
    // it read as ochre); the harmonics in its rose and magenta, the 3rd
    // some 3.8:1 and the 2nd a step lighter between them, 4.4:1, as the
    // icon's rose is, so the two harmonics are not one value; the wide
    // mark's 4th, as the icon draws it from 128 px, a faint violet, 3.2:1,
    // the dimmest trace (at 2.9:1, at 360 px it read as faint as the
    // floor's grain). In a light theme the same hues darkened to the same
    // ratios on the light tile, but the glide: an amber at full saturation,
    // 4.6:1, still the strongest trace (darkened to 5.1:1, at 90 %, #83590d,
    // it read as brown beside the violet and the magenta, and at the icon's
    // 78 %, #7c5b1b, as olive).
    readonly property color standInGlide: root.themeIsDark ? "#b07a1a" : "#925d00"
    readonly property color standInHarmonic: root.themeIsDark ? "#bd5872" : "#a74e64"
    readonly property color standInHighHarmonic: root.themeIsDark ? "#b04698" : "#b9499f"
    readonly property color standInFourthHarmonic: root.themeIsDark ? "#8049ac" : "#a75fe0"
    // The seam between the lanes while no track is loaded: a cut, the
    // plot's deep violet under the indigo ground (1.05:1 on it), as the
    // level meter's seams are (a lighter seam, #372b4d at 1.47:1, read as
    // one more of the rest lines), in the plot's own hue (the playing
    // seam's neutral grey stood apart from the violet ground and its
    // lines). Playing, the seam is plotLaneSeam's lighter violet, which
    // shows between lanes of silence.
    readonly property color plotRestLaneSeam: root.spectrogramPlot.meterSeam
    // The top 1 px of that cut, lit in the plot's violet: 2.6:1 on the
    // ground, nearly twice the rest lines' 1.38:1, so the cut reads as the
    // lanes' boundary and not as one more line (dark alone, at 1.05:1, the seam
    // all but vanished between the louder lines; a single lighter seam read
    // as a rest line; the edge over its dark groove is a shape the lines
    // don't have).
    readonly property color plotRestLaneSeamEdge: "#5d4d80"
    // Playing, the foot of each lane over a seam: its last row in the
    // rest seam's deep violet, over plotLaneSeam's lighter one, so the
    // seam is built in two parts as the rest seam is, and the lanes part by
    // structure rather than by their lowest bins (alone, the 1 px seam ran
    // right under each lane's lowest band, often its brightest, and in 5.1
    // and 7.1 the lanes read as ruled by their data). It costs the lane its
    // lowest row.
    readonly property color plotLaneSeamFoot: root.plotRestLaneSeam
    // The never-played waveform's centre lines, one to a lane: the text
    // over the view, the least in whole percent that is 1.3:1 on it, as the
    // spectrogram's rest lines are faint on its floor.
    readonly property color waveformRestLine: ColorUtils.drawnOver(
        root._tintOf(root.text, root.view, 1.3), root.view)
    // The seam between its lanes: 1 px, as every seam of the window, at 2:1
    // on the view, so that it outranks the rest lines (a 3 px bar of the
    // window's seam outweighed the 1 px seams it meets, H26).
    readonly property color waveformRestSeam: root._drawnAt(root.text, root.view, 2)

    // The spectrogram is the same dark colour map in both themes, so its
    // set is fixed, on the plot's floor, which is also the colour map's
    // lowest entry, silence within a track. What is drawn on it is
    // neutral.
    readonly property PlotColors spectrogramPlot: PlotColors {
        id: spectrogramColors
        plotBg: root.plotFloor
        // A neutral dark over the floor.
        plotPlate: Qt.rgba(20 / 255, 20 / 255, 20 / 255, 0.88)
        plotPlateEdge: Qt.rgba(1, 1, 1, 0.14)
        // The plate over black, solid and neutral: #121212.
        plotStrip: Qt.tint("#000000", spectrogramColors.plotPlate)
        plotText: "#ececec"
        plotTextSecondary: Qt.rgba(236 / 255, 236 / 255, 236 / 255, 0.72)
        plotOutline: "#000000"
        // In the plot's own violet, desaturated, and lighter than the
        // floor: 1.66:1 on its black, so the seam between lanes reads (at
        // 1.18:1 it did not), between lanes of silence too.
        plotLaneSeam: "#382d50"
        // The scale's ticks: its ink at 60 %, a step under its labels, so
        // the level meter's peak tick stays the one full-white mark beside
        // the kHz scale (at 75 % the two read as one cluster, H29).
        plotTick: Qt.rgba(236 / 255, 236 / 255, 236 / 255, 0.6)
        // White at 62 %, #9e9e9e on the black floor, 7.8:1.
        plotGuide: Qt.rgba(1, 1, 1, 158 / 255)
        plotLink: "#7cc8f0"
        // In the colour map's violet, not neutral grey, so the meter reads
        // as part of the plot. The trough is 1.5:1 on the floor; the rungs
        // are the app icon's harmonic magenta, 3.2:1 on the trough (the colour
        // map's capped #c20055 was 2.3:1) and clearly not the
        // clip lamp's red.
        meterTrough: "#30244a"
        meterFill: "#c149a0"
        meterSeam: "#0a0318"
        // A pale tint of the rungs' magenta, 8:1 on the trough: the bar's
        // own mark, apart from the white reference ticks (in near white
        // the two read as one set of small marks beside the kHz scale).
        meterPeak: root._peakOf(spectrogramColors.meterFill, spectrogramColors.meterTrough, 8)
        meterClipOff: Qt.rgba(1, 1, 1, 0.2)
        // The marks: white over the trough, 4:1 on it, a step over the
        // rungs' 3.2:1, so the references read at a glance beside them (at
        // 40 % they were 2.4:1 and receded behind the ladder, H26).
        meterTick: root._drawnAt(Qt.rgba(1, 1, 1, 1), spectrogramColors.meterTrough, 4)
        // None: the floor.
        meterKeyline: root.plotFloor
        // The pane's ground while no track is loaded, and on it marks in
        // white 20 %, #433858, 1.78:1: a step over the rest lines' 13 %, as
        // a mark a few pixels long needs more than a line across the lane
        // to show (a meter without marks read as a scrollbar's track).
        meterRestTrough: root.plotRestFloor
        meterRestTick: ColorUtils.drawnOver(Qt.rgba(1, 1, 1, 0.2), root.plotRestFloor)
        checkedFill: root.accent
        checkedGlyph: "#000000"
        // The dark theme's tertiary text, as the plot is dark in both.
        segmentEdge: "#8f959a"
        // The dark theme's focus ring, as the plot is dark in both.
        plotFocusRing: root._withHslLightness(root.accent, 1.03, 0.686)
        // The dark theme's negative, #ed5a6a, as the plot is dark in both.
        plotNegative: root._withHslLightness(Kirigami.Theme.negativeTextColor, 1.18, 0.639)
    }

    // The waveform is drawn on the view colour, so its set follows the
    // theme.
    readonly property PlotColors waveformPlot: PlotColors {
        id: waveformColors
        plotBg: root.view
        plotPlate: ColorUtils.withAlpha(root.view, 0.94)
        // The plates' 1 px edge: in a light theme the line between chrome
        // and content, 1.6:1 on white, as the plates are white on the
        // white plot and their edge is all that outlines them (the seam,
        // 1.42:1, left them ghostly); in a dark one the seam.
        plotPlateEdge: root.themeIsDark ? root.seam : root.chromeLine
        plotStrip: root.view
        plotText: root.text
        plotTextSecondary: root.textSecondary
        plotOutline: root.view
        // The line between the waveform's lanes, in the pane and in a
        // viewer alike, 1.5:1 on the view, a step stronger than the
        // hairline, which all but vanished between the channels (#ebedef,
        // 1.17:1, on white; #26292c, 1.24:1, on dark): in a light theme
        // #cdd2d6, in a dark one the text over the view at the least that
        // is 1.5:1, #343638.
        plotLaneSeam: root.themeIsDark ? root._drawnAt(root.text, root.view, 1.5) : "#cdd2d6"
        plotTick: root.textSecondary
        // The text at 45 %, or more where that is under 3:1 on the view: in
        // a light theme 50 %, #919294 on white, 3.1:1 (at 45 %, #9c9d9e,
        // 2.7:1, the line from a readout to its point faded out across a
        // blank lane); in a dark one 45 %, #7c7e7f, 4.4:1.
        plotGuide: root._guideOn(root.text, root.view)
        plotLink: root.link
        // The meter in the waveform's colour, so it reads as the plot's own
        // instrument rather than as a piece of the queue's scrollbar above
        // it, whose greys it had: the waveform's colour mixed about 35 %
        // toward the view, less where that would be under 4.2:1 on the
        // trough in a dark theme (#6394ae, 15 %: at 3:1, #547d93, the live
        // level took a second look beside the peak and the marks, still
        // under the waveform's 5.4:1 and the amber's 7.3:1), or in a light
        // theme under 4.4:1 (#4c6f82, 15 %: at 3:1
        // the rungs and their gaps averaged 1.8:1 against the unlit ladder
        // and the lit column read as a hatch continuing the queue's
        // scrollbar, H27) (no seam across its top: under the queue's seam it made
        // one 2 px thick over the meter's column). From the pane's waveform
        // colour, so it stays the plot's own. The trough frames the body,
        // a step off the view, so the column reads as an instrument and not
        // as the waveform's tail (at 1.2:1 it did not show).
        meterTrough: root.themeIsDark ? "#2b2d2f" : "#e8e9ea"
        meterFill: root._waveformMeterFill(root.paneWave, root.view,
                                           ColorUtils.drawnOver(waveformColors.meterTrough, root.view),
                                           root.themeIsDark ? 4.2 : 4.4)
        meterSeam: root.view
        // The pane's waveform hue, lightened in a dark theme and deepened
        // in a light one, 8:1 on the trough: the bar's own mark, apart from
        // the neutral reference ticks (in the text colour the peak beside
        // the -6 dB tick read as one more tick).
        meterPeak: root._peakOf(root.paneWave, ColorUtils.drawnOver(waveformColors.meterTrough, root.view), 8)
        // The unlit clip lamp, over the trough: in a light theme text at
        // 27 %, some 1.7:1 on it (at 18 %, 1.4:1, the lamp all but vanished
        // and its gap read as a notch at the bar's top).
        meterClipOff: ColorUtils.withAlpha(root.text, root.themeIsDark ? 0.18 : 0.27)
        // The meter's marks: the text colour over the trough, 4:1 on it, a
        // step over the rungs' 3:1 (at 30 % they were 1.8:1 in a light
        // theme and all but vanished, H26).
        meterTick: root._drawnAt(root.text, ColorUtils.drawnOver(waveformColors.meterTrough, root.view), 4)
        // None, the view, in both themes: the trough's step off the view
        // sets the column apart, inset in the view as above and below it
        // (a line in the waveform's hue down the window's edge beside the
        // plot's grey seam read as the queue scrollbar's groove continued
        // in a light theme, and as a double rule in a dark one).
        meterKeyline: root.view
        // The view, and on it marks a step over the waveform's rest lines
        // (1.3:1), at 1.7:1 as the spectrogram's are: the marks are 3 px
        // ticks, which in the rest lines' colour all but vanished.
        meterRestTrough: root.view
        meterRestTick: ColorUtils.drawnOver(root._tintOf(root.text, root.view, 1.7), root.view)
        // The accent is 2.4:1 on white: the light fill is the focus ring's
        // darker blue. #3daee9 / #1a74a8.
        checkedFill: root.themeIsDark ? root.accent : root.focusRing
        checkedGlyph: root.themeIsDark ? root.view : "#ffffff"
        segmentEdge: root.textTertiary
        plotFocusRing: root.focusRing
        plotNegative: root.negative
    }

    // A plot's guide line: its text at 45 %, or at the least whole percent
    // over that which is 3.1:1 on its floor: a margin over 3:1 for how
    // the painter rounds its blend to whole 8-bit channels (at 3:1 itself,
    // 49 % in a light theme, one step of rounding takes it under).
    function _guideOn(text, floor) {
        return ColorUtils.withAlpha(text, ColorUtils.opacityForContrast(text, floor, 0.45, 3.1))
    }

    // A waveform's colour toward its view: 35 %, or by 5 % steps less,
    // the most of it that is `ratio`:1 on `trough`.
    function _waveformMeterFill(wave, view, trough, ratio) {
        for (let amount = 0.35; amount > 0; amount -= 0.05) {
            const fill = ColorUtils.mixColor(wave, view, amount)
            if (ColorUtils.contrastRatio(fill, trough) >= ratio)
                return fill
        }
        return wave
    }

    // The plot set for a visualization mode: 0 is the spectrogram, 1 the
    // waveform.
    function plotColors(visualizationMode) {
        return visualizationMode === 1 ? root.waveformPlot : root.spectrogramPlot
    }

    // The plot set for a mode in a viewer: the spectrogram's, or the
    // viewers' waveform, dark in either theme.
    function viewerPlotColors(visualizationMode) {
        return visualizationMode === 1 ? root.viewerWaveformPlot : root.spectrogramPlot
    }

    // The visualization's ground for a mode, with or without a track
    // loaded: the waveform's is the view colour either way; the
    // spectrogram's the indigo plotRestFloor while no track is loaded and
    // the black plotFloor whenever one is.
    function visualizationFloor(visualizationMode, trackLoaded) {
        if (visualizationMode === 1) {
            return root.waveformPlot.plotBg
        }
        return trackLoaded ? root.plotFloor : root.plotRestFloor
    }

    // The ground in a viewer: as visualizationFloor, with the viewers'
    // dark waveform.
    function viewerFloor(visualizationMode, trackLoaded) {
        return visualizationMode === 1 ? root.viewerWaveformPlot.plotBg
            : root.visualizationFloor(visualizationMode, trackLoaded)
    }

    // A media surface, such as the album art viewer: dark in both themes,
    // as a cover reads best on black and a light theme's white around it
    // would outshine it. It is the spectrogram's set on a
    // black floor, so both viewers are of one family: the art on black,
    // the title strip and the details on the set's strip colour.
    readonly property PlotColors mediaPlot: PlotColors {
        id: mediaColors
        plotBg: "#000000"
        plotPlate: spectrogramColors.plotPlate
        plotPlateEdge: spectrogramColors.plotPlateEdge
        plotStrip: spectrogramColors.plotStrip
        plotText: spectrogramColors.plotText
        plotTextSecondary: spectrogramColors.plotTextSecondary
        plotOutline: spectrogramColors.plotOutline
        // Nothing is darker than the floor, so the seam is a little lighter.
        plotLaneSeam: "#1a1a1a"
        plotTick: spectrogramColors.plotTick
        plotGuide: spectrogramColors.plotGuide
        plotLink: spectrogramColors.plotLink
        meterTrough: spectrogramColors.meterTrough
        meterFill: spectrogramColors.meterFill
        meterSeam: spectrogramColors.meterSeam
        meterPeak: spectrogramColors.meterPeak
        meterClipOff: spectrogramColors.meterClipOff
        meterTick: spectrogramColors.meterTick
        meterKeyline: spectrogramColors.meterKeyline
        meterRestTrough: spectrogramColors.meterRestTrough
        meterRestTick: spectrogramColors.meterRestTick
        checkedFill: spectrogramColors.checkedFill
        checkedGlyph: spectrogramColors.checkedGlyph
        segmentEdge: spectrogramColors.segmentEdge
        plotFocusRing: spectrogramColors.plotFocusRing
        plotNegative: spectrogramColors.plotNegative
    }

    // The viewers' waveform: a media surface too, dark in both themes, as
    // the spectrogram and album art viewers are (in a light theme, the
    // waveform viewer was some 72 % white over the whole screen, and
    // switching it to the spectrogram flipped the screen from white to
    // black). The same plot, overlays and sizes as the main pane's, in the
    // dark theme's colours: in a dark theme its own waveform's, and in a
    // light one Breeze Dark's, as drawn there (a test keeps the two
    // equal). The main pane's waveform follows the theme.
    readonly property PlotColors viewerWaveformPlot: root.themeIsDark ? root.waveformPlot : root.darkWaveformPlot
    // Its wave, and before any audio its lanes' centre lines and the seam
    // between them, as the pane's paneWave, waveformRestLine and
    // waveformRestSeam.
    readonly property color viewerPaneWave: root.themeIsDark ? root.paneWave : root._darkPaneWave
    readonly property color viewerWaveformRestLine: root.themeIsDark ? root.waveformRestLine
        : ColorUtils.drawnOver(root._tintOf(root._darkText, root._darkView, 1.3), root._darkView)
    readonly property color viewerWaveformRestSeam: root.themeIsDark ? root.waveformRestSeam
        : root._drawnAt(root._darkText, root._darkView, 2)

    // Breeze Dark's view, text, inactive text and window colours, which the
    // dark waveform is drawn from in a light theme, and what the dark theme
    // mixes from them, as the tokens above do.
    readonly property color _darkView: "#141618"
    readonly property color _darkText: "#fcfcfc"
    readonly property color _darkInactiveText: "#a1a9b1"
    readonly property color _darkChrome: "#202326"
    readonly property color _darkTextSecondary: ColorUtils.mixColor(root._darkInactiveText, root._darkText, 0.15)
    readonly property color _darkSeam: ColorUtils.mixColor(root._darkChrome, root._darkInactiveText, 0.18)
    readonly property color _darkTextTertiary: root.readableOn(
        ColorUtils.mixColor(root._darkInactiveText, root._darkView, 0.134),
        [root._darkView, ColorUtils.drawnOver(root._tintOf(root._darkText, root._darkView, 1.3), root._darkView)], 4.6)
    readonly property color _darkPaneWave: root._withHslLightness(root.accent, 0.55, 0.61)

    // The waveform's set as a dark theme draws it (waveformPlot there).
    readonly property PlotColors darkWaveformPlot: PlotColors {
        id: darkWaveformColors
        plotBg: root._darkView
        plotPlate: ColorUtils.withAlpha(root._darkView, 0.94)
        plotPlateEdge: root._darkSeam
        plotStrip: root._darkView
        plotText: root._darkText
        plotTextSecondary: root._darkTextSecondary
        plotOutline: root._darkView
        plotLaneSeam: root._drawnAt(root._darkText, root._darkView, 1.5)
        plotTick: root._darkTextSecondary
        plotGuide: root._guideOn(root._darkText, root._darkView)
        plotLink: root.readableOn(root.accent, [root._darkChrome, root._darkView], 4.5)
        meterTrough: "#2b2d2f"
        meterFill: root._waveformMeterFill(root._darkPaneWave, root._darkView,
                                           ColorUtils.drawnOver(darkWaveformColors.meterTrough, root._darkView), 4.2)
        meterSeam: root._darkView
        meterPeak: root._peakOf(root._darkPaneWave,
                                ColorUtils.drawnOver(darkWaveformColors.meterTrough, root._darkView), 8)
        meterClipOff: ColorUtils.withAlpha(root._darkText, 0.18)
        meterTick: root._drawnAt(root._darkText,
                                 ColorUtils.drawnOver(darkWaveformColors.meterTrough, root._darkView), 4)
        meterKeyline: root._darkView
        meterRestTrough: root._darkView
        meterRestTick: ColorUtils.drawnOver(root._tintOf(root._darkText, root._darkView, 1.7), root._darkView)
        checkedFill: root.accent
        checkedGlyph: root._darkView
        segmentEdge: root._darkTextTertiary
        plotFocusRing: root._withHslLightness(root.accent, 1.03, 0.686)
        plotNegative: root._withHslLightness(Kirigami.Theme.negativeTextColor, 1.18, 0.639)
    }

    // The colours before #373's tokens. They stay until every user has
    // moved to the tokens above.
    readonly property color uiPaneColor: root.windowRoot.palette.window
    readonly property color uiSurfaceColor: root.windowRoot.palette.window
    readonly property color uiSurfaceAltColor: root.windowRoot.palette.alternateBase
    readonly property color uiSurfaceRaisedColor: root.windowRoot.palette.base
    readonly property color uiHeaderColor: ColorUtils.mixColor(
        uiSurfaceAltColor,
        Kirigami.Theme.highlightColor,
        themeIsDark ? 0.12 : 0.10)
    readonly property color uiSectionColor: ColorUtils.mixColor(
        uiSurfaceAltColor,
        Kirigami.Theme.highlightColor,
        themeIsDark ? 0.18 : 0.16)
    readonly property color uiColumnsColor: ColorUtils.mixColor(
        uiSurfaceAltColor,
        Kirigami.Theme.highlightColor,
        themeIsDark ? 0.11 : 0.09)
    readonly property color uiBorderColor: ColorUtils.mixColor(
        uiSurfaceColor,
        Kirigami.Theme.textColor,
        themeIsDark ? 0.30 : 0.18)
    readonly property color uiTextColor: Kirigami.Theme.textColor
    readonly property color uiMutedTextColor: ColorUtils.mixColor(
        Kirigami.Theme.disabledTextColor,
        Kirigami.Theme.textColor,
        themeIsDark ? 0.12 : 0.06)
    readonly property color uiSelectionColor: ColorUtils.mixColor(
        Kirigami.Theme.highlightColor,
        uiSurfaceColor,
        themeIsDark ? 0.08 : 0.06)
    readonly property color uiSelectionTextColor: Kirigami.Theme.highlightedTextColor
    readonly property color uiActiveIndicatorColor: ColorUtils.mixColor(
        Kirigami.Theme.highlightColor,
        Kirigami.Theme.positiveTextColor,
        0.35)
    readonly property color uiAccentColor: Kirigami.Theme.highlightColor
    readonly property color uiAccentTextColor: Kirigami.Theme.highlightedTextColor

    // The font of the window's text, which sizes the rows. A window root
    // that is not a window has no font of its own.
    readonly property font baseFont: root.windowRoot.font !== undefined
        ? root.windowRoot.font
        : Qt.application.font
    // The base font, bold. List rows draw plain Text with these fonts and
    // this palette's colours rather than styled controls, which each set up
    // a Kirigami theme of their own.
    // A font's pointSize in QML is its size in points even when it was set
    // in pixels.
    readonly property font boldFont: Qt.font({
        family: root.baseFont.family,
        pointSize: root.baseFont.pointSize,
        bold: true
    })
    // The height of a list row: a line of text and a small spacing above
    // and below it, 26 px with the default 10 pt font (a grid unit and
    // 8 px). The rows and the scrolling, paging and drop positions that
    // count in rows all use it, so they follow the font size.
    readonly property real rowHeight: Math.round(root._baseFontMetrics.height)
        + 2 * Kirigami.Units.smallSpacing
    // Dolphin's list step is twice the font height per system scroll line.
    // QFontMetrics rounds the ascent and descent separately. Plasma
    // applies the mouse's speed to the wheel angle.
    readonly property real wheelScrollDistance: 2 * Application.styleHints.wheelScrollLines
        * (Math.round(root._baseFontMetrics.ascent) + Math.round(root._baseFontMetrics.descent))
    // Kirigami's grid unit on the window's font: the height of a line of
    // it, made even, as Kirigami.Units.gridUnit is of the platform's font;
    // 18 px with the default 10 pt font, 44 px at 24 pt.
    readonly property real gridUnit: 2 * Math.ceil(root._baseFontMetrics.height / 2)
    // The base font's size in points, for text sized relative to it.
    readonly property real basePointSize: root.baseFont.pointSize > 0
        ? root.baseFont.pointSize
        : root.baseFont.pixelSize * 0.75
    // The small text of the design, for headers, counts and the plot's
    // labels: 12 px with the default 10 pt font. Set it as font.pointSize:
    // Qt.font() would round it to whole points.
    readonly property real smallPointSize: root.basePointSize * 0.9
    // The smallest text of the design, for the labels of the plot's short
    // lanes: 11 px with the default 10 pt font.
    readonly property real compactPointSize: root.basePointSize * 0.825
    // The size of a Kirigami.Heading of `level` on the window's font, for
    // plain text that is to be one: 1.35, 1.2, 1.15, 1.1 and 1.05 times it
    // for levels 1 to 5.
    function headingPointSize(level) {
        const factors = [1.35, 1.20, 1.15, 1.10, 1.05]
        return root.basePointSize * (factors[level - 1] || 1)
    }
    // The text of a viewer over the whole screen, its title strip and the
    // album art's details alike: a step larger, 1.2 times the window's
    // (so the strip and the details are on one type scale).
    readonly property real fullscreenTextScale: 1.2
    // Old-style figures line up in columns with tabular figures.
    readonly property var tabularFigures: ({ "tnum": 1 })

    // The design's glyphs and small buttons are sized for the default 10 pt
    // font: a larger font scales them, as it does the transport's, and a
    // smaller one keeps them.
    readonly property real fontScale: Math.max(1, root.basePointSize / 10)
    function scaledSize(size) {
        return Math.max(size, Math.round(size * root.fontScale))
    }
    // The glyph of a small tool button, 16 px, and the button, 24 px, or
    // the glyph and 4 px around it.
    readonly property int toolIconSize: root.scaledSize(Kirigami.Units.iconSizes.small)
    readonly property int toolButtonSize: Math.max(24, root.toolIconSize + 8)
    // A glyph beside a line of text, a list row's or a button caption's:
    // the largest icon size a line of the font holds, 16 px with the
    // default 10 pt font and 32 px at 24 pt. The dialogs' measures that
    // bound text, tuned at 10 pt, follow the font through scaledSize(), so
    // the default font draws every dialog as it was (unscaled, glyphs and
    // widths stayed at their 10 pt sizes at 24 pt).
    readonly property int labelIconSize: Kirigami.Units.iconSizes.sizeForLabels

    readonly property FontMetrics _baseFontMetrics: FontMetrics {
        font: root.baseFont
    }
}
