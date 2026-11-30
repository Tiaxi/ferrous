// SPDX-License-Identifier: GPL-3.0-or-later

#include "QmlTypes.h"

#include <QString>
#include <qqml.h>

#include "DiagnosticsLogView.h"
#include "GlobalMenu.h"
#include "InputModality.h"
#include "LevelMeterItem.h"
#include "Localization.h"
#include "PlaybackClock.h"
#include "SpectrogramItem.h"
#include "SpectrogramViewFollow.h"
#include "StandardKeys.h"
#include "WaveformEditorItem.h"
#include "WaveformItem.h"
#include "WindowPresence.h"

void registerFerrousQmlTypes() {
    FerrousLocalization::registerQmlTypes();
    qmlRegisterType<SpectrogramItem>("FerrousUi", 1, 0, "SpectrogramItem");
    // Where a centered spectrogram's view is, shared by the lanes of a plot.
    qmlRegisterType<SpectrogramViewFollow>("FerrousUi", 1, 0, "SpectrogramViewFollow");
    qmlRegisterType<WaveformItem>("FerrousUi", 1, 0, "WaveformItem");
    qmlRegisterType<WaveformEditorItem>("FerrousUi", 1, 0, "WaveformEditorItem");
    qmlRegisterType<DiagnosticsLogView>("FerrousUi", 1, 0, "DiagnosticsLogView");
    qmlRegisterType<LevelMeterItem>("FerrousUi", 1, 0, "LevelMeterItem");
    qmlRegisterType<WindowPresence>("FerrousUi", 1, 0, "WindowPresence");
    InputModality::registerQmlTypes();
    GlobalMenu::registerQmlTypes();
    StandardKeys::registerQmlTypes();
    qmlRegisterUncreatableType<PlaybackClock>(
        "FerrousUi", 1, 0, "PlaybackClock", QStringLiteral("The bridge owns the playback clock"));
}
