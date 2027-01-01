#ifndef FOREVERTAS_APP_REMOTE_KEEP_ALIVE_H
#define FOREVERTAS_APP_REMOTE_KEEP_ALIVE_H

#include "diagnostics/diagnostics_log.h"

#include <QTimer>
#include <QWebSocket>

#include <memory>

namespace forevertas::app::remote {

// How often a connection to the relay is asked whether it still lives (tests: FOREVERTAS_RELAY_PING_MS).
inline int KeepAliveMs() {
    const int asked = qEnvironmentVariableIntValue("FOREVERTAS_RELAY_PING_MS");
    return asked > 0 ? asked : 30000;
}

// A connection lost without a word (a router restarted, a computer that slept) looks open for ever to the side that
// only listens. While it is open, "ping" goes to the relay, which answers "pong" without waking up; with nothing at
// all heard after two of them the connection is given up (disconnected follows, as for any drop). answers: whether
// the relay is known to answer; if not (a room on an older relay), only once it has.
inline void KeepAlive(QWebSocket *socket, bool answers) {
    struct State {
        bool answers;
        int unanswered = 0;
    };
    const auto state = std::make_shared<State>(State{answers});
    auto *const timer = new QTimer(socket);
    timer->setInterval(KeepAliveMs());
    QObject::connect(socket, &QWebSocket::connected, timer, [timer] { timer->start(); });
    QObject::connect(socket, &QWebSocket::disconnected, timer, &QTimer::stop);
    QObject::connect(socket, &QWebSocket::textMessageReceived, timer, [state](const QString &text) {
        state->unanswered = 0;
        if (text == QLatin1String("pong")) state->answers = true;
    });
    // (counted in pings, not in time: a thread that was busy for minutes reads what arrived before it gives up)
    QObject::connect(timer, &QTimer::timeout, socket, [state, socket] {
        if (state->answers && state->unanswered >= 2) {
            diagnostics::Log("remote: the relay is silent: the connection is given up");
            socket->abort();
            return;
        }
        ++state->unanswered;
        socket->sendTextMessage(QStringLiteral("ping"));
    });
}

}  // namespace forevertas::app::remote

#endif
