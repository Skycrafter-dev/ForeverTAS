#pragma once

// Where the app gets the meaning of a request's text: a voice-module answer (interface 1). The app
// installs the module chain (selected, previous, bundled module). Without a module that passed its
// checks voice control is off (VoiceUnderstandingProblem says why); the in-app reference
// (AnswerLocalVoiceRequest) answers only where tests ask for it. Thread-safe: LocalControl asks on
// the GUI thread, the speech recognizer asks about partials on its own thread.

#include "app/local_voice_decision.h"
#include "app/voice_index.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace forevertas::app {

// The longest text one command may have, typed or heard: a longer one is refused at once instead of using up the
// module's fuel first. The interface names no limit; this is the longest text the module
// reads as one whole search plan (single commands end at 256, programs at 600, plans at 620 without the words around them).
inline constexpr qsizetype kMaxVoiceText = 750;
QString VoiceTextTooLong();  // what the user is told then

using VoiceUnderstanding = std::function<QJsonObject(const QJsonObject &request)>;
void SetVoiceUnderstanding(VoiceUnderstanding understanding);
// The checked module that actually answered on this thread, including a fallback.
void ResetAnsweredVoiceVersion();
QString AnsweredVoiceVersion();

// Adds interface, id, context_revision, final and context to `fields` and asks; {} = no answer.
QJsonObject AskVoiceUnderstanding(QJsonObject fields, bool final);

// Answers every request with these modules (VoiceModules::chainFiles(): selected, previous, bundled; each
// already checked with its self-test), loaded on a background thread. What answered before goes on
// answering until they are loaded; without anything before, a request that arrives first waits for them.
// A file whose bytes are not the ones that were checked (SHA-256) is not used. A fault falls through to
// the next module (VoiceModuleChain); no module answering = no action. No files, or none loads: voice
// control is off. The newest call wins, whichever loads first.
// Completion may run on its loader thread. It reports whether a checked module was actually loaded.
void InstallVoiceModuleChain(const QList<VoiceModuleFile> &files, const QString &appVersion, std::function<void(bool)> ready = {});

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
                                                     const QJsonObject &context = {}, const QJsonArray &alternatives = {});
// A partial over kMaxVoiceText has no prefix (the module is not asked).
std::optional<LocalSearchPrefix> UnderstandVoicePrefix(const QString &partial);

}  // namespace forevertas::app
