// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>

// Tells of a change of the application's font, as Plasma's font settings
// make while the app runs, to what draws text in it outside of QML: the
// plots' scales and readouts. QGuiApplication tells of one only with
// QEvent::ApplicationFontChange, sent to itself alone, neither to its
// windows nor to their items (QGuiApplication::fontChanged is deprecated),
// so one filter on the application hears it for them all.
class ApplicationFontWatch final : public QObject {
    Q_OBJECT

public:
    // The application's, made on first use on the GUI thread, which the
    // items using it are made on; it goes with the application.
    static ApplicationFontWatch *instance();

signals:
    // The application's font changed: QGuiApplication::font() is the new one.
    void changed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    explicit ApplicationFontWatch(QObject *application);
};
