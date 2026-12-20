#include "local_nbest.h"
#include "local_number_normalizer.h"
#include "local_pass_window.h"
#include "local_search_plan.h"
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
namespace forevertas::app {
namespace {
QStringList numerals(const QString &text){
    const auto spoken=language::NormalizeSpoken(text);QStringList result;
    static const QRegularExpression numeric(R"((?<![a-z0-9])[-+]?[0-9]+(?:\.[0-9]+)?)");
    auto it=numeric.globalMatch(spoken);while(it.hasNext()){
        const auto token=it.next().captured();bool ok=false;const auto value=token.toDouble(&ok);
        result<<((ok&&std::isfinite(value))?QString::number(value,'g',14):token);
    }
    return result;
}
bool same(const LocalIntent &a,const LocalIntent &b){
    return a.action==b.action&&a.argument==b.argument&&a.integer==b.integer&&a.rate==b.rate&&
           a.predicate.channel==b.predicate.channel&&a.predicate.access==b.predicate.access&&
           a.replayEvent==b.replayEvent&&a.replayChoice==b.replayChoice&&a.openedReplaySeek==b.openedReplaySeek&&
           a.pickupReference==b.pickupReference&&a.replayFollowup==b.replayFollowup&&a.optionValue==b.optionValue&&
           ((!a.passWindow&&!b.passWindow)||(a.passWindow&&b.passWindow&&*a.passWindow==*b.passWindow));
}
}
NBestDecision RankHypotheses(const QList<SpeechHypothesis>& alternatives,const LiveIntentResolver &live,const QString &witness){
 NBestDecision result;result.liveChecked=bool(live);
 auto fail=[&](NBestStatus kind,const QString &why){result.status=kind;result.reason=why;result.intent.reset();result.text.clear();return result;};
 if(alternatives.isEmpty()||alternatives.size()>12)return fail(NBestStatus::Invalid,"No bounded hypothesis list.");
 const auto highest=std::max_element(alternatives.begin(),alternatives.end(),[](const auto&a,const auto&b){return a.ranking<b.ranking;});
 std::optional<LocalAction> action;std::optional<QStringList> quantities;double best=0;
 // Readings far below the best one are not evidence either way ("finish timer" 4.3 nats under "finish time").
 constexpr double kMargin=3.0;
 static const QRegularExpression withdraw(R"(\b(?:do not|don.t|never mind|forget (?:it|that)|cancel that|no wait|wait no|instead|maybe|unless|what if|no actually)\b)",QRegularExpression::CaseInsensitiveOption);
 for(const auto &[text,ranking]:alternatives) {
  if(text.size()>256||text.contains('\n')||text.contains('\r')||text.contains(QChar::Null)||!std::isfinite(ranking))
    return fail(NBestStatus::Invalid,"Invalid hypothesis metadata.");
  if(text.trimmed().isEmpty())continue;
  if(ranking<highest->ranking-kMargin)continue;
  if(withdraw.match(text).hasMatch())return fail(NBestStatus::Disagreement,"A reading contains a withdrawal or condition.");
  // Compound search programs retain their own independently witnessed native
  // validator. Never replace one with a plausible shorter single command.
  const auto plan=ParseLocalSearchPlan(text);
  if(plan.plan||plan.state!=PlanParseState::Other)return fail(NBestStatus::NoGroundedCommand,"Use the composed command validator.");
  QString why;auto parsed=ParseLocalIntent(text,why);if(!parsed)continue;
  // Answers to an earlier question are not standalone operations. Only
  // the dialogue controller may consume them in its active answer state.
  if(parsed->replayChoice || parsed->pickupReference==LocalPickupReference::ClarificationReply)continue;
  // Do not recover a bare noun from a rejected top path ("the" -> "the
  // time"). A direct imperative or a genuinely corroborated reading is different.
  const auto surface=language::NormalizeSpoken(text);
  if(witness.isEmpty() && ranking<highest->ranking && surface.startsWith("the ") && surface.count(' ')<2)continue;
  if(action&&*action!=parsed->action)return fail(NBestStatus::Disagreement,"The readings disagree on the action.");
  action=parsed->action;
  // A lattice without a navigation verb is particularly prone to turning
  // a bare reference ("the last checkpoint") into an unintended seek.
  // Leave native typed shortcuts untouched, but do not recover them from
  // a lower speech alternative unless the independently heard intent agrees.
  if(parsed->action==LocalAction::Seek && parsed->replayEvent && witness.isEmpty()){
      static const QRegularExpression move(R"(^(?:go|take|jump|skip|seek|move|scrub|navigate|bring|put|set)\b)");
      if(!move.match(language::NormalizeSpoken(text)).hasMatch())continue;
  }
  auto grounded=live?live(*parsed):parsed;if(!grounded)continue;
  // Only readings that are a command can disagree on a number ("enable three searches" is no command).
  const auto numbers=numerals(text);
  if(quantities&&*quantities!=numbers)return fail(NBestStatus::Disagreement,"The readings disagree on a number or omit it.");
  quantities=numbers;
  if(result.intent&&!same(*result.intent,*grounded))return fail(NBestStatus::Disagreement,"The readings disagree on a command argument.");
  ++result.grounded;
  if(!result.intent||ranking>best){result.intent=std::move(grounded);result.text=text;best=ranking;}
 }
 if(!witness.isEmpty()){
    if(withdraw.match(witness).hasMatch())
        return fail(NBestStatus::Disagreement,"The independent reading disagrees on a quantity or withdrawal.");
    QString why;const auto corroborates=ParseLocalIntent(witness,why);
    if(corroborates){
        if(quantities&&numerals(witness)!=*quantities)
            return fail(NBestStatus::Disagreement,"The independent reading disagrees on a quantity or withdrawal.");
        if(action&&corroborates->action!=*action)return fail(NBestStatus::Disagreement,"The independent reading disagrees on the action.");
        const auto bound=live?live(*corroborates):corroborates;
        if(result.intent&&(!bound||!same(*bound,*result.intent)))return fail(NBestStatus::Disagreement,"The independent reading disagrees on a command argument.");
        result.witnessAgreed=true;
    }
 }
 if(!result.intent)return fail(NBestStatus::NoGroundedCommand,"No complete, available command in these readings.");
 result.status=NBestStatus::Consensus;return result;
}
}
