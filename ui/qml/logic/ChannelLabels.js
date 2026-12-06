// SPDX-License-Identifier: GPL-3.0-or-later
.pragma library
.import FerrousUi 1.0 as FerrousUi

// Use the decoder's actual order. Count alone cannot identify surround speakers.
function label(count, index, positions) {
    if (positions && positions.length === count && positions[index]) {
        return positions[index]
    }
    if (count <= 1) return "M"
    if (count === 2) return index === 0 ? "L" : "R"
    return (index + 1).toString()
}

// A lane's channel by name, from its label, for what is read out or said in
// full, as a lane's Mute: "Mute Left" rather than "Mute L", and "Mute Rear
// Left" rather than "Mute RL", which a screen reader spells. A label with
// no name here, such as a number or a position past 7.1, stays as it is.
function name(label) {
    const i18n = FerrousUi.I18n
    switch (label) {
    case "M":
        return i18n.i18nc("@item audio channel", "Mono")
    case "L":
        return i18n.i18nc("@item audio channel", "Left")
    case "R":
        return i18n.i18nc("@item audio channel", "Right")
    case "C":
        return i18n.i18nc("@item audio channel", "Center")
    case "LFE":
        return i18n.i18nc("@item audio channel", "Low-Frequency Effects")
    case "RL":
        return i18n.i18nc("@item audio channel", "Rear Left")
    case "RR":
        return i18n.i18nc("@item audio channel", "Rear Right")
    case "RC":
        return i18n.i18nc("@item audio channel", "Rear Center")
    case "SL":
        return i18n.i18nc("@item audio channel", "Side Left")
    case "SR":
        return i18n.i18nc("@item audio channel", "Side Right")
    case "FLC":
        return i18n.i18nc("@item audio channel", "Front Left of Center")
    case "FRC":
        return i18n.i18nc("@item audio channel", "Front Right of Center")
    default:
        return label
    }
}
