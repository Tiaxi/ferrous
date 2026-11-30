// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QRgb>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

// The spectrogram's colour map and how it places a level on it.
namespace SpectrogramColorMap {

// The map's lowest colour, silence: the plot's floor (UiPalette's
// plotFloor, the same in both themes), so that silence within a track is
// the indigo the pane shows wherever it has no column, not a black hole.
inline constexpr QRgb kFloor = qRgb(0x14, 0x06, 0x2e);

// Where the map leaves its blend from the floor and follows SoX's ramp.
// SoX's ramp is darker than the floor up to about 0.11, so the blend has
// to run past that; at 0.20 each level the plot draws (256 of them) over
// the blend and where it joins the ramp is at least as light as the one
// under it.
inline constexpr double kFloorBlendEnd = 0.20;

// SoX's default spectrogram palette (spectrogram.c, perm=0), its red,
// green and blue from 0 to 1: procedural sine and linear ramps from black
// through dark blue, purple, magenta, red, orange and yellow to white, as
// Adobe Audition 3.0's spectral display.
inline std::array<double, 3> soxRamp(double x) {
    x = std::clamp(x, 0.0, 1.0);
    constexpr double kQuarterTurn = std::numbers::pi / 2.0;
    // Red: a sine ramp from 0.13 to 0.73, then saturated.
    const double red = x < 0.13 ? 0.0 : (x < 0.73 ? std::sin((x - 0.13) / 0.60 * kQuarterTurn) : 1.0);
    // Green: a sine ramp from 0.60 to 0.91, then saturated.
    const double green = x < 0.60 ? 0.0 : (x < 0.91 ? std::sin((x - 0.60) / 0.31 * kQuarterTurn) : 1.0);
    // Blue: a half sine up to 0.60, none to 0.78, then a linear ramp.
    const double blue = x < 0.60
        ? 0.5 * std::sin(x / 0.60 * std::numbers::pi)
        : (x < 0.78 ? 0.0 : (x - 0.78) / 0.22);
    return {red, green, blue};
}

// The colour at `x`, from 0 (silence, the floor) to 1 (full scale, white):
// SoX's ramp from kFloorBlendEnd up; under it, a straight blend in linear
// light from the floor to the ramp's colour there. In linear light, the
// steps just over silence are the blend's largest to the eye, so quiet
// detail keeps what contrast the floor leaves it.
inline QRgb colorAt(double x) {
    x = std::clamp(x, 0.0, 1.0);
    std::array<double, 3> rgb;
    if (x >= kFloorBlendEnd) {
        rgb = soxRamp(x);
    } else {
        const auto toLinear = [](double c) {
            return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
        };
        const auto fromLinear = [](double c) {
            return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
        };
        const std::array<double, 3> base{qRed(kFloor) / 255.0, qGreen(kFloor) / 255.0, qBlue(kFloor) / 255.0};
        const std::array<double, 3> end = soxRamp(kFloorBlendEnd);
        const double t = x / kFloorBlendEnd;
        for (size_t i = 0; i < rgb.size(); ++i) {
            const double from = toLinear(base[i]);
            rgb[i] = fromLinear(from + (toLinear(end[i]) - from) * t);
        }
    }
    const auto channel = [](double value) {
        return std::clamp(static_cast<int>(0.5 + 255.0 * value), 0, 255);
    };
    return qRgb(channel(rgb[0]), channel(rgb[1]), channel(rgb[2]));
}

// The view's range in dB below full scale, as Preferences set it, within
// the limits the spectrogram draws with.
inline double clampedDbRange(double dbRange) {
    return std::clamp(dbRange, 50.0, 150.0);
}

// Where a level of `db` dBFS falls on the map, from 0 to 1, in a view of
// `dbRange` dB: linear in dB over the range, then curved so that the quiet
// part of the range takes less of the map.
inline double position(double db, double dbRange) {
    const double range = clampedDbRange(dbRange);
    if (!std::isfinite(db)) {
        return 0.0;
    }
    const double normalized = std::clamp(db + range, 0.0, range) / range;
    constexpr double kCurve = 1.3;
    return normalized > 0.0 ? std::pow(normalized, 2.0 - kCurve * normalized) : 0.0;
}

} // namespace SpectrogramColorMap
