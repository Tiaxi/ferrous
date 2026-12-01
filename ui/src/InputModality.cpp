// SPDX-License-Identifier: GPL-3.0-or-later

#include "InputModality.h"

#include <QCoreApplication>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMetaType>
#include <QPointingDevice>
#include <QPointerEvent>
#include <qqml.h>

namespace {

bool isModifierKey(int key) {
    switch (key) {
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Meta:
    case Qt::Key_Alt:
    case Qt::Key_AltGr:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
    case Qt::Key_Hyper_L:
    case Qt::Key_Hyper_R:
    case Qt::Key_CapsLock:
    case Qt::Key_NumLock:
    case Qt::Key_ScrollLock:
        return true;
    default:
        return false;
    }
}

bool isFromTouchScreen(const QPointerEvent *event) {
    const QPointingDevice *device = event->pointingDevice();
    return device != nullptr && device->type() == QInputDevice::DeviceType::TouchScreen;
}

} // namespace

InputModality::InputModality(QObject *parent) : QObject(parent) {
    if (QCoreApplication *app = QCoreApplication::instance()) {
        app->installEventFilter(this);
    }
}

InputModality::~InputModality() {
    if (QCoreApplication *app = QCoreApplication::instance()) {
        app->removeEventFilter(this);
    }
}

void InputModality::registerQmlTypes() {
    qmlRegisterSingletonType<InputModality>(
        "FerrousUi", 1, 0, "InputModality",
        [](QQmlEngine *, QJSEngine *) -> QObject * { return new InputModality(); });
    qmlRegisterType<WindowPointer>("FerrousUi", 1, 0, "WindowPointer");
    qmlRegisterType<HoverPosition>("FerrousUi", 1, 0, "HoverPosition");
}

bool InputModality::eventFilter(QObject *watched, QEvent *event) {
    switch (event->type()) {
    case QEvent::KeyPress:
        if (!isModifierKey(static_cast<QKeyEvent *>(event)->key())) {
            setKeyboard(true);
        }
        break;
    case QEvent::FocusIn:
        switch (static_cast<QFocusEvent *>(event)->reason()) {
        case Qt::TabFocusReason:
        case Qt::BacktabFocusReason:
        case Qt::ShortcutFocusReason:
            setKeyboard(true);
            break;
        case Qt::MouseFocusReason:
            setKeyboard(false);
            break;
        default:
            break;
        }
        break;
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::TouchBegin:
    case QEvent::TabletPress:
        setKeyboard(false);
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

void InputModality::setKeyboard(bool keyboard) {
    if (m_keyboard != keyboard) {
        m_keyboard = keyboard;
        emit keyboardChanged();
    }
}

WindowPointer::WindowPointer(QObject *parent) : QObject(parent) {}

void WindowPointer::setWindow(QWindow *window) {
    if (m_window == window) {
        return;
    }
    if (m_window) {
        m_window->removeEventFilter(this);
    }
    m_window = window;
    setTouch(false);
    if (m_window) {
        m_window->installEventFilter(this);
    }
    emit windowChanged();
}

// The window's own events, as it filters no other object's: the items
// under a pointer get the events Qt makes for them from these.
bool WindowPointer::eventFilter(QObject *watched, QEvent *event) {
    switch (event->type()) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
        if (isFromTouchScreen(static_cast<const QPointerEvent *>(event))) {
            setTouch(true);
        }
        break;
    case QEvent::MouseMove:
    case QEvent::Enter:
        if (m_touch && !isFromTouchScreen(static_cast<const QPointerEvent *>(event))) {
            setTouch(false);
        }
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

void WindowPointer::setTouch(bool touch) {
    if (m_touch != touch) {
        m_touch = touch;
        emit touchChanged();
    }
}

HoverPosition::HoverPosition(QObject *parent) : QObject(parent) {}

void HoverPosition::setHandler(QObject *handler) {
    if (m_handler == handler) {
        return;
    }
    disconnect(m_hoveredConnection);
    disconnect(m_pointConnection);
    m_handler = handler;
    m_pointProperty = {};
    m_hoveredProperty = {};
    m_positionProperty = {};
    m_scenePositionProperty = {};
    if (handler != nullptr) {
        const QMetaObject *meta = handler->metaObject();
        m_hoveredProperty = meta->property(meta->indexOfProperty("hovered"));
        m_pointProperty = meta->property(meta->indexOfProperty("point"));
        if (const QMetaObject *point = m_pointProperty.metaType().metaObject()) {
            m_positionProperty = point->property(point->indexOfProperty("position"));
            m_scenePositionProperty = point->property(point->indexOfProperty("scenePosition"));
        }
        if (!m_hoveredProperty.hasNotifySignal() || !m_pointProperty.hasNotifySignal()
            || !m_positionProperty.isValid() || !m_scenePositionProperty.isValid()) {
            qWarning("HoverPosition: %s is not a hover handler", meta->className());
        }
        const QMetaMethod follow = staticMetaObject.method(staticMetaObject.indexOfSlot("follow()"));
        if (m_hoveredProperty.hasNotifySignal()) {
            m_hoveredConnection = connect(handler, m_hoveredProperty.notifySignal(), this, follow);
        }
        if (m_pointProperty.hasNotifySignal()) {
            m_pointConnection = connect(handler, m_pointProperty.notifySignal(), this, follow);
        }
    }
    follow();
    emit handlerChanged();
}

void HoverPosition::follow() {
    bool hovered = false;
    QPointF position;
    QPointF scenePosition;
    if (m_handler) {
        hovered = m_hoveredProperty.read(m_handler).toBool();
        const QVariant point = m_pointProperty.read(m_handler);
        if (point.isValid()) {
            position = m_positionProperty.readOnGadget(point.constData()).toPointF();
            scenePosition = m_scenePositionProperty.readOnGadget(point.constData()).toPointF();
        }
    }
    // Exactly, as QML compares a point it is given: any move is told.
    const auto moved = [](QPointF a, QPointF b) { return a.x() != b.x() || a.y() != b.y(); };
    const bool hoveredChanged = hovered != m_hovered;
    const bool positionChanged = moved(position, m_position);
    const bool scenePositionChanged = moved(scenePosition, m_scenePosition);
    m_hovered = hovered;
    m_position = position;
    m_scenePosition = scenePosition;
    if (positionChanged) {
        emit this->positionChanged();
    }
    if (scenePositionChanged) {
        emit this->scenePositionChanged();
    }
    if (hoveredChanged) {
        emit this->hoveredChanged();
    }
}
