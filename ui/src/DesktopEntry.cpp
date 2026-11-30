// SPDX-License-Identifier: GPL-3.0-or-later

#include "DesktopEntry.h"

#include <QStandardPaths>
#include <QStringList>

namespace FerrousDesktopEntry {

QString installedName() {
    const QStringList names{QStringLiteral("ferrous"), QStringLiteral("io.github.tiaxi.ferrous")};
    for (const QString &name : names) {
        const QString located = QStandardPaths::locate(
            QStandardPaths::ApplicationsLocation, name + QStringLiteral(".desktop"), QStandardPaths::LocateFile);
        if (!located.isEmpty()) {
            return name;
        }
    }
    return {};
}

} // namespace FerrousDesktopEntry
