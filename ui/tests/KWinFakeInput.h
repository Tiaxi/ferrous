// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QDeadlineTimer>
#include <QFile>
#include <QPointF>
#include <QString>
#include <QtEndian>
#include <QtGlobal>

#include <cerrno>
#include <cstring>
#include <optional>
#include <utility>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

// Real input through the session's KWin: a client of KWin's fake-input
// protocol (org_kde_kwin_fake_input, fake-input.xml in
// plasma-wayland-protocols), written against Wayland's wire format so that
// it needs no Wayland library.
//
// QTest's events go to the app's windows directly, past the compositor.
// KWin lets a client open a popup window, such as a menu (AppMenu.qml),
// only on an input event it had from the compositor, and places that window
// itself; input through this client is such input. It moves KWin's pointer,
// presses its buttons and keys, and KWin sends the client's surfaces the
// events, with serials, as for a mouse or a keyboard.
//
// KWin offers the protocol only to a client whose executable a .desktop
// file names with X-KDE-Wayland-Interfaces=org_kde_kwin_fake_input;
// tests/run_under_kwin.sh writes one for the test in its session's data
// folder. tools/ui-capture/kwin_input.py is the same client in Python.
class KWinFakeInput {
public:
    // evdev's codes of the buttons and keys the tests use.
    static constexpr quint32 LeftButton = 0x110;  // BTN_LEFT
    static constexpr quint32 RightButton = 0x111; // BTN_RIGHT
    static constexpr quint32 KeyEscape = 1;       // KEY_ESC
    static constexpr quint32 KeyLeftShift = 42;   // KEY_LEFTSHIFT
    static constexpr quint32 KeyDown = 108;       // KEY_DOWN

    KWinFakeInput() = default;
    ~KWinFakeInput() {
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }
    KWinFakeInput(const KWinFakeInput &) = delete;
    KWinFakeInput &operator=(const KWinFakeInput &) = delete;

    // Connects to the compositor of $WAYLAND_DISPLAY and binds its fake
    // input; false, with error() saying why, when it cannot.
    bool connectToCompositor() {
        const QByteArray display = qgetenv("WAYLAND_DISPLAY");
        if (display.isEmpty()) {
            return fail(QStringLiteral("WAYLAND_DISPLAY is not set"));
        }
        QByteArray path = display;
        if (!display.startsWith('/')) {
            const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
            if (runtime.isEmpty()) {
                return fail(QStringLiteral("XDG_RUNTIME_DIR is not set"));
            }
            path = runtime + '/' + display;
        }
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        if (static_cast<size_t>(path.size()) >= sizeof(address.sun_path)) {
            return fail(QStringLiteral("the compositor's socket path is too long"));
        }
        std::memcpy(address.sun_path, path.constData(), static_cast<size_t>(path.size()));
        m_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (m_fd < 0
            || ::connect(m_fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) {
            return fail(QStringLiteral("cannot connect to %1: %2")
                            .arg(QFile::decodeName(path), QString::fromLocal8Bit(std::strerror(errno))));
        }
        const quint32 registry = newId();
        send(DisplayId, DisplayGetRegistry, u32(registry));
        std::optional<std::pair<quint32, quint32>> fakeInput;
        if (!roundtrip([&](quint32 object, quint16 opcode, const QByteArray &body) {
                if (object != registry || opcode != RegistryGlobal) {
                    return;
                }
                int at = 0;
                const quint32 name = readU32(body, at);
                const QByteArray interface = readString(body, at);
                const quint32 version = readU32(body, at);
                if (interface == "org_kde_kwin_fake_input") {
                    fakeInput = std::make_pair(name, version);
                }
            })) {
            return false;
        }
        if (!fakeInput) {
            return fail(QStringLiteral("KWin offers this client no org_kde_kwin_fake_input: is the test's "
                                       ".desktop file, with X-KDE-Wayland-Interfaces, in the session's data "
                                       "folder? See tests/run_under_kwin.sh"));
        }
        if (fakeInput->second < 4) {
            return fail(QStringLiteral("org_kde_kwin_fake_input version %1: keys need 4").arg(fakeInput->second));
        }
        m_fakeInput = newId();
        // wl_registry.bind with an untyped new_id: name, interface, version, id
        send(registry, RegistryBind,
             u32(fakeInput->first) + string("org_kde_kwin_fake_input") + u32(4) + u32(m_fakeInput));
        send(m_fakeInput, FakeAuthenticate, string("Ferrous tests") + string("drives a test session"));
        return roundtrip();
    }

    QString error() const { return m_error; }

    // KWin's pointer to `point` of the desktop, in logical px.
    bool moveTo(QPointF point) {
        send(m_fakeInput, FakePointerMotionAbsolute, fixed(point.x()) + fixed(point.y()));
        return roundtrip();
    }

    bool press(quint32 button) { return buttonState(button, 1); }
    bool release(quint32 button) { return buttonState(button, 0); }
    bool click(quint32 button) { return press(button) && release(button); }

    // A key (an evdev code) pressed, released, or both.
    bool pressKey(quint32 code) { return keyState(code, 1); }
    bool releaseKey(quint32 code) { return keyState(code, 0); }
    bool key(quint32 code) { return pressKey(code) && releaseKey(code); }

private:
    static constexpr quint32 DisplayId = 1;
    static constexpr quint16 DisplaySync = 0;
    static constexpr quint16 DisplayGetRegistry = 1;
    static constexpr quint16 DisplayError = 0;
    static constexpr quint16 RegistryBind = 0;
    static constexpr quint16 RegistryGlobal = 0;
    static constexpr quint16 CallbackDone = 0;
    static constexpr quint16 FakeAuthenticate = 0;
    static constexpr quint16 FakeButton = 2;
    static constexpr quint16 FakePointerMotionAbsolute = 9;
    static constexpr quint16 FakeKeyboardKey = 10;

    bool buttonState(quint32 button, quint32 state) {
        send(m_fakeInput, FakeButton, u32(button) + u32(state));
        return roundtrip();
    }

    bool keyState(quint32 code, quint32 state) {
        send(m_fakeInput, FakeKeyboardKey, u32(code) + u32(state));
        return roundtrip();
    }

    bool fail(const QString &error) {
        m_error = error;
        return false;
    }

    quint32 newId() { return m_nextId++; }

    static QByteArray u32(quint32 value) {
        QByteArray out(4, Qt::Uninitialized);
        qToLittleEndian(value, out.data());
        return out;
    }

    // wl_fixed: 24.8 fixed point.
    static QByteArray fixed(qreal value) { return u32(static_cast<quint32>(qRound(value * 256.0))); }

    static QByteArray string(const QByteArray &text) {
        QByteArray out = u32(static_cast<quint32>(text.size() + 1)) + text + '\0';
        while (out.size() % 4 != 0) {
            out.append('\0');
        }
        return out;
    }

    static quint32 readU32(const QByteArray &body, int &at) {
        if (at + 4 > body.size()) {
            at = body.size();
            return 0;
        }
        const quint32 value = qFromLittleEndian<quint32>(body.constData() + at);
        at += 4;
        return value;
    }

    static QByteArray readString(const QByteArray &body, int &at) {
        const int length = static_cast<int>(readU32(body, at));
        if (length <= 0 || at + length > body.size()) {
            at = body.size();
            return {};
        }
        const QByteArray text = body.mid(at, length - 1);
        at += (length + 3) & ~3;
        return text;
    }

    void send(quint32 object, quint16 opcode, const QByteArray &body = {}) {
        if (m_fd < 0) {
            return;
        }
        const QByteArray message =
            u32(object) + u32((static_cast<quint32>(8 + body.size()) << 16) | opcode) + body;
        qsizetype sent = 0;
        while (sent < message.size()) {
            const ssize_t n = ::send(m_fd, message.constData() + sent, static_cast<size_t>(message.size() - sent),
                                     MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                fail(QStringLiteral("cannot write to KWin: %1").arg(QString::fromLocal8Bit(std::strerror(errno))));
                ::close(m_fd);
                m_fd = -1;
                return;
            }
            sent += n;
        }
    }

    // Until KWin has handled every request sent so far (wl_display.sync's
    // done), passing each other event to `onEvent`.
    template <typename OnEvent>
    bool roundtrip(OnEvent onEvent) {
        if (m_fd < 0) {
            return m_error.isEmpty() ? fail(QStringLiteral("not connected to KWin")) : false;
        }
        const quint32 callback = newId();
        send(DisplayId, DisplaySync, u32(callback));
        const QDeadlineTimer deadline(5000);
        for (;;) {
            while (m_buffer.size() >= 8) {
                const quint32 object = qFromLittleEndian<quint32>(m_buffer.constData());
                const quint32 word = qFromLittleEndian<quint32>(m_buffer.constData() + 4);
                const int size = static_cast<int>(word >> 16);
                if (size < 8) {
                    return fail(QStringLiteral("KWin sent a message of %1 bytes").arg(size));
                }
                if (m_buffer.size() < size) {
                    break;
                }
                const auto opcode = static_cast<quint16>(word & 0xFFFF);
                const QByteArray body = m_buffer.mid(8, size - 8);
                m_buffer.remove(0, size);
                if (object == DisplayId && opcode == DisplayError) {
                    int at = 8;
                    return fail(QStringLiteral("KWin: %1").arg(QString::fromUtf8(readString(body, at))));
                }
                if (object == callback && opcode == CallbackDone) {
                    return true;
                }
                onEvent(object, opcode, body);
            }
            pollfd readable{m_fd, POLLIN, 0};
            const int ready = ::poll(&readable, 1, static_cast<int>(deadline.remainingTime()));
            if (ready < 0 && errno == EINTR) {
                continue;
            }
            if (ready <= 0) {
                return fail(QStringLiteral("KWin did not answer in 5 s"));
            }
            char chunk[4096];
            const ssize_t n = ::recv(m_fd, chunk, sizeof(chunk), 0);
            if (n <= 0) {
                return fail(QStringLiteral("KWin closed the connection"));
            }
            m_buffer.append(chunk, static_cast<qsizetype>(n));
        }
    }

    bool roundtrip() {
        return roundtrip([](quint32, quint16, const QByteArray &) {});
    }

    int m_fd = -1;
    quint32 m_nextId = 2;
    quint32 m_fakeInput = 0;
    QByteArray m_buffer;
    QString m_error;
};
