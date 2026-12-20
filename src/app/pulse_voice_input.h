#pragma once
#include <QByteArray>
#include <QString>
#include <memory>

namespace forevertas::app {
// Linux Pulse/PipeWire-Pulse capture only. No raw samples, device names, or
// recognized words are persisted. SDL remains the device catalogue/fallback.
class PulseVoiceInput {
public:
    explicit PulseVoiceInput(const QString &name);
    ~PulseVoiceInput();
    bool start();
    QByteArray take(QString &error);
    void revoke();
private:
    struct State;
    std::unique_ptr<State> d_;
};
}
