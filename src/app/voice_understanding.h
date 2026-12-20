#pragma once

// Where the app gets the meaning of a request's text: a voice-module answer (interface 1). The app
// installs the module chain (selected, previous, bundled module). Without a module that passed its
// checks voice control is off (VoiceUnderstandingProblem says why); the in-app reference
// (AnswerLocalVoiceRequest) answers only where tests ask for it. Thread-safe: LocalControl asks on
// the GUI thread, the speech recognizer asks about partials on its own thread.

#include "app/local_voice_decision.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace forevertas::app {

using VoiceUnderstanding = std::function<QJsonObject(const QJsonObject &request)>;
void SetVoiceUnderstanding(VoiceUnderstanding understanding);
// The checked module that actually answered on this thread, including a fallback.
void ResetAnsweredVoiceVersion();
QString AnsweredVoiceVersion();

// Adds interface, id, context_revision, final and context to `fields` and asks; {} = no answer.
QJsonObject AskVoiceUnderstanding(QJsonObject fields, bool final);

// Answers every request with these modules (VoiceModules::chain(): selected, previous, bundled; each
// already checked with its self-test), loaded on a background thread; a request that arrives first
// waits for them. A fault falls through to the next module (VoiceModuleChain); no module answering
// = no action. No paths, or none loads: voice control is off.
// Completion may run on its loader thread. It reports whether a checked module was actually loaded.
void InstallVoiceModuleChain(const QStringList &paths, const QString &appVersion, std::function<void(bool)> ready = {});

// Binding a reading's intent to the current run (LocalControl::bindSpeechCandidate): read-only.
using VoiceBinder = std::function<std::optional<LocalIntent>(const LocalIntent &)>;
// Asks with `fields` and answers the module's "bind" requests in the same turn: each intent it lists
// is bound with `bind` and the request is asked again with request.bindings (at most 4 rounds; the
// live state cannot move in between). {} with *error when there is no usable answer.
QJsonObject AskVoiceUnderstandingBound(QJsonObject fields, const VoiceBinder &bind, QString *error);

// Why no answer came: voice control off (no module passed its checks) or not ready yet.
QString VoiceUnderstandingProblem();
// Tests and golden generation only: the in-app reference answers every request.
void UseReferenceVoiceUnderstanding();

// Tests only (golden recording): sees every final request (with its bindings) and its answer.
using VoiceRequestObserver = std::function<void(const QJsonObject &request, const QJsonObject &answer)>;
void SetVoiceRequestObserver(VoiceRequestObserver observer);

// `context`: the request's context object (e.g. {"pending_choice": true}); empty = {}.
std::optional<LocalVoiceDecision> UnderstandVoiceText(const LocalVoiceInput &input, QString *error,
                                                     const QJsonObject &context = {});
std::optional<LocalSearchPrefix> UnderstandVoicePrefix(const QString &partial);

}  // namespace forevertas::app
