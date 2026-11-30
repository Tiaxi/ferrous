// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

// The desktop entry Ferrous runs as, which names its windows to the
// compositor and its player to MPRIS clients, so that both find its name and
// icon.
namespace FerrousDesktopEntry {

// The installed desktop entry's name, without ".desktop": "ferrous", as the
// RPM and the CMake install name it, or the app ID "io.github.tiaxi.ferrous",
// as Flatpak names it. "ferrous" comes first: an installed Flatpak exports
// its entry to the host, where the RPM's own entry is the one for it. Empty
// when neither is installed, as for a build run from its build directory.
QString installedName();

} // namespace FerrousDesktopEntry
