#pragma once
// The app's check of a voice module's answer (voice-interface 5): every step
// names a capability of the action surface with arguments of the right names,
// types and ranges, and refers only to items the context lists. Nothing of a
// program runs unless all of it passes; the module never decides safety.
//
// The rules come from the capabilities document (forevertas.capabilities/1,
// src/app/action_surface.h), so the app, the module host's load and self-test
// (src/app/voice_wasm_host.cpp) and any standalone tool check answers with the
// same code and the same table. Qt Core only.
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace forevertas::app {

class VoiceAnswerRules {
public:
    struct Arg {
        QString name, type, of;
        bool required = true;
        std::optional<double> min, max;
        QStringList values;
    };
    struct Capability {
        QString name, kind, safety;
        bool argsPending = false;
        QString argsEncoding;   // "" = typed args below; else args is one object in this encoding
        QList<Arg> args;
        bool changes() const { return safety != QLatin1String("read") && safety != QLatin1String("view"); }
        bool setup() const { return kind == QLatin1String("setup"); }
    };
    VoiceAnswerRules() = default;
    explicit VoiceAnswerRules(const QJsonObject &capabilitiesDocument);
    const Capability *find(const QString &name) const;
    int interfaceVersion() const { return interfaceVersion_; }
    bool empty() const { return capabilities_.isEmpty(); }

private:
    QHash<QString, Capability> capabilities_;
    int interfaceVersion_ = 1;
};

// The decoder of an args encoding (interface 1: cc-engine's LocalIntent codec):
// "" when `args` decodes completely for `capability`, else why not. Registered
// once at start by every program that checks answers (the app, the module
// check tool); without one, encoded args must still be one JSON object of at
// most 16 KiB.
using VoiceArgsDecoder = QString (*)(const QString &capability, const QJsonObject &args);
void SetVoiceArgsDecoder(const QString &encoding, VoiceArgsDecoder decoder);

struct VoiceAnswerCheck {
    bool ok = false;
    QString kind;     // program, clarify, refuse, none
    QString problem;  // the first problem found, for the log
};

// `request` is the request the answer is for (its id, context_revision and
// context); `currentRevision` is the app's context revision now: an answer to
// an older state is refused when it changes anything (stale answer). A module
// self-test passes the request's own revision.
VoiceAnswerCheck CheckVoiceAnswer(const QJsonObject &answer, const QJsonObject &request, qint64 currentRevision,
                                  const VoiceAnswerRules &rules);

// One program (a list of steps), the same rules; used for clarify options too.
QString CheckVoiceSteps(const QJsonValue &steps, const QJsonObject &context, const VoiceAnswerRules &rules);

}  // namespace forevertas::app
