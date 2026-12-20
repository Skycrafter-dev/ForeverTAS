#include "local_clarification.h"
#include "local_number_normalizer.h"
#include <QRegularExpression>
namespace forevertas::language {
QString ClarifyCommand(const QString &raw) {
 if(raw.size()>256||raw.contains('\n')||raw.contains('\r')||raw.contains(QChar::Null))return {};
 const QString text=NormalizeSpoken(raw);
 struct Spec {const char*pattern;const char*question;};
 static const Spec spec[]{
 {R"((?:switch|go|jump|swap) to (?:the )?(?:other|different|another|next) (?:one|thing|item))","Which tab, run, or setting do you mean?"},
 {R"((?:move|shift|put) (?:that|this|the other) (?:thing|one|item)? ?(?:over there|there|over|to another (?:place|position)))","Which item should move, and to which position?"},
 {R"((?:change|set|switch|select|use|pick) (?:the |our |my )?(?:search )?target(?: to)?|change target to (?:it|that|there))","Which target should I select?"},
 {R"((?:change|set|switch|select|use|pick) (?:the |our |my )?(?:search )?(?:strategy|algorithm)(?: to)?)","Which search strategy should I select?"},
 {R"((?:go|take me|jump|skip|seek|move) (?:to |at )?(?:that time|there|a checkpoint|some checkpoint|some time))","Which checkpoint or replay time?"},
 {R"((?:delete|remove|disable|enable|inspect|reset|move) (?:the |that |this |some |a )?(?:pass|modifier)(?: to)?)","Which pass number or name?"},
 {R"((?:open|select|focus|go to) (?:the |my |another )?tab(?: number)?)","Which tab number or name?"},
 {R"((?:rename|name) (?:the |this |my |current )?(?:tab|tas)(?: to)?)","What name should I use?"},
 {R"((?:ping|notify|alert|tell) me (?:when|after|at) (?:it|that|the search)(?: happens| finishes| is done)?)","What result or attempt count should trigger the alert?"},
 {R"((?:delete|shift|change|move|remove) (?:the |my )?inputs(?: (?:from|between|after|at))?)","Which input time or range?"},
 {R"((?:apply|start|stop|undo) (?:it|the other one|something))","Which action do you mean?"},
 {R"(stop)","Pause playback, or stop the search?"}
 };
 static const auto rules=[] {QList<QPair<QRegularExpression,QString>> out;for(const auto &s:spec){
    QRegularExpression rx(QRegularExpression::anchoredPattern(QString::fromLatin1(s.pattern)));rx.optimize();
    out.append({rx,QString::fromLatin1(s.question)});}return out;}();
 for(const auto &[r,question]:rules)if(r.match(text).hasMatch())return question;
 return {};
}
}
