#pragma once
#include "local_nbest.h"
#include <QVariantList>
namespace forevertas::app {
// intent: bound to the current run; parsed: as the text parsed (what a later click checks again).
struct BeamChoice {QString text;QStringList numbers;double score=0.;LocalIntent intent;std::optional<LocalIntent> parsed{};};
struct BeamChoices {QList<BeamChoice> entries;bool numericOnly=false;bool navigation=false;bool withdrawal=false;bool topGrounded=false;int unavailable=0;};
// Reinterpret evidence as displayed, selectable options, never execute a command.
BeamChoices InspectBeamChoices(const QList<SpeechHypothesis>&,const LiveIntentResolver&);
QStringList ChoiceVocabulary(const QList<BeamChoice>&choices);
// The text-only rules InspectBeamChoices applies to one reading (`surface` = NormalizeSpoken(text)):
// a reading that retracts itself, the numbers shown on its option, and whether it can be an option.
bool BeamChoiceWithdrawal(const QString &surface);
QStringList BeamChoiceNumbers(const QString &surface);
bool BeamChoiceOffered(const QString &text, const LocalIntent &parsed);
enum class ChoiceAnswer {Select, Cancel, Unrelated};
struct ChoiceSelection{ChoiceAnswer action=ChoiceAnswer::Unrelated;int index=-1;bool genericDefault=false;};
ChoiceSelection ResolveChoiceAnswer(const QString& words,const QList<BeamChoice> &choices,
                                   bool explicitOptionNumber = false);
}
