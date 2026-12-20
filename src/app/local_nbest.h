#pragma once
#include "local_intent.h"
#include <QList>
#include <functional>
namespace forevertas::app {
struct SpeechHypothesis {QString text; double ranking=0.;};
// No opaque model score is interpreted as a confidence or compared between
// recognizers. A score orders alternatives from ONE decoder on ONE utterance.
enum class NBestStatus { Consensus, NoGroundedCommand, Disagreement, Invalid };
struct NBestDecision {NBestStatus status=NBestStatus::Invalid;QString text,reason;std::optional<LocalIntent> intent;int grounded=0;bool liveChecked=false;bool witnessAgreed=false;};
// Return a copy with named slots bound to stable registry IDs; nullopt means
// unavailable or ambiguous. The resolver is read-only. Missing live callback
// is supported for measurement only; it is never evidence of execution.
using LiveIntentResolver=std::function<std::optional<LocalIntent>(const LocalIntent&)>;
NBestDecision RankHypotheses(const QList<SpeechHypothesis>& alternatives,const LiveIntentResolver &live={},const QString &witness={});
}
