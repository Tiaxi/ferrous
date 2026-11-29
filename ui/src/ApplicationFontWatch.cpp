// SPDX-License-Identifier: GPL-3.0-or-later

#include "ApplicationFontWatch.h"

#include <QEvent>
#include <QGuiApplication>
#include <QPointer>

ApplicationFontWatch::ApplicationFontWatch(QObject *application)
    : QObject(application) {
    application->installEventFilter(this);
}

ApplicationFontWatch *ApplicationFontWatch::instance() {
    // A test program may make another application after the first.
    static QPointer<ApplicationFontWatch> watch;
    if (watch == nullptr) {
        watch = new ApplicationFontWatch(qGuiApp);
    }
    return watch;
}

bool ApplicationFontWatch::eventFilter(QObject *watched, QEvent *event) {
    // A filter on the application sees every event of the GUI thread's
    // objects; this one only looks at the application's own.
    if (watched == parent() && event->type() == QEvent::ApplicationFontChange) {
        emit changed();
    }
    return QObject::eventFilter(watched, event);
}
