#include "local_beam_choices.h"
#include "local_number_normalizer.h"
#include <QJsonArray>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
namespace forevertas::app {
namespace {
QStringList numbers(const QString&input){
 static const QRegularExpression numeric(R"((?<![a-z0-9])[-+]?[0-9]+(?:\.[0-9]+)?)");
 auto it=numeric.globalMatch(language::NormalizeSpoken(input));QStringList out;
 while(it.hasNext()){bool ok=false;auto s=it.next().captured();auto n=s.toDouble(&ok);out<<((ok&&std::isfinite(n))?QString::number(n,'g',14):s);}
 return out;
}
static bool eligibleNav(LocalAction a){return a==LocalAction::Seek||a==LocalAction::Rewind;}
bool sameChoice(const BeamChoice&a,const BeamChoice&b){
 const auto &x=a.intent,&y=b.intent;
 return x.action==y.action&&x.integer==y.integer&&x.rate==y.rate&&x.argument==y.argument&&x.optionValue==y.optionValue&&
 x.replayEvent==y.replayEvent&&x.predicate.channel==y.predicate.channel&&x.predicate.access==y.predicate.access;
}
}
bool BeamChoiceWithdrawal(const QString &surface){
 static const QRegularExpression retract(R"(\b(?:don't|do not|never mind|forget it|cancel that|no wait|no actually|instead|maybe|unless|what if|suppose)\b)");
 return retract.match(surface).hasMatch();
}
QStringList BeamChoiceNumbers(const QString &surface){return numbers(surface);}
static bool offerable(const QString &text){return text.size()<=256&&!text.contains('\n');}
static bool offerableIntent(const LocalIntent &p){
 return !(p.replayChoice||p.pickupReference==LocalPickupReference::ClarificationReply||p.passWindow||p.openedReplaySeek);
}
bool BeamChoiceOffered(const QString &text, const LocalIntent &parsed){return offerable(text)&&offerableIntent(parsed);}
BeamChoices InspectBeamChoices(const QList<SpeechHypothesis>& source,const LiveIntentResolver&live){
 BeamChoices out;if(!live||source.size()>12)return out;
 auto rows=source;for(const auto &h:rows)if(!std::isfinite(h.ranking)||!offerable(h.text))return {};
 std::stable_sort(rows.begin(),rows.end(),[](const auto&a,const auto&b){return a.ranking>b.ranking;});
 // A card offers only readings within a real margin of the best one.
 if(!rows.isEmpty()){const double floor=rows.first().ranking-3.0;
  rows.erase(std::remove_if(rows.begin(),rows.end(),[&](const auto&h){return h.ranking<floor;}),rows.end());}
 bool hasNumbers=false,differentNumbers=false,sameAction=true,validEveryAction=true;std::optional<LocalAction> firstAction;QStringList firstNumbers;
 for(qsizetype position=0;position<rows.size();++position){
  const auto &[text,score]=rows[position];
  const auto surface=language::NormalizeSpoken(text);
  if(BeamChoiceWithdrawal(surface))out.withdrawal=true;
  QString why;auto p=ParseLocalIntent(text,why);if(!p){validEveryAction=false;++out.unavailable;continue;}
  if(!offerableIntent(*p)){validEveryAction=false;++out.unavailable;continue;}
  const auto nums=numbers(surface);
  if(!firstAction){firstAction=p->action;firstNumbers=nums;}
  else {sameAction&=*firstAction==p->action;differentNumbers|=firstNumbers!=nums;}
  hasNumbers|=!nums.isEmpty();
  auto bound=live(*p);if(!bound){validEveryAction=false;++out.unavailable;continue;}
  if(position==0)out.topGrounded=true;
  BeamChoice choice{text,nums,score,*bound,*p};
  if(std::none_of(out.entries.begin(),out.entries.end(),[&](const auto &old){return sameChoice(old,choice);}))out.entries<<choice;
 }
 // Only harmless replay navigation has an automatic ambiguity path. Selecting
 // an option, restarting, changing target or jumping between tabs is never it.
 out.numericOnly=sameAction&&differentNumbers&&hasNumbers;
 out.navigation=out.topGrounded&&out.numericOnly&&firstAction&&eligibleNav(*firstAction)&&!out.withdrawal&&validEveryAction&&out.entries.size()>=2;
 return out;
}
namespace {
QString countWords(qint64 n){
 static const QStringList d=QStringLiteral("zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen").split(' ');
 static const QStringList tens=QStringLiteral("twenty thirty forty fifty sixty seventy eighty ninety").split(' ');
 if(n<0)return QStringLiteral("minus ")+countWords(-n);
 if(n<20)return d[int(n)];
 if(n<100)return tens[int(n/10)-2]+(n%10?" "+countWords(n%10):QString{});
 if(n<1000)return countWords(n/100)+" hundred"+(n%100?" "+countWords(n%100):QString{});
 if(n<1000000)return countWords(n/1000)+" thousand"+(n%1000?" "+countWords(n%1000):QString{});
 return {};
}
}
QStringList ChoiceVocabulary(const QList<BeamChoice>&choices){
 QStringList out{"yes","confirm","do it","no","cancel","cancelled","never mind"};
 const QStringList ordinal=QStringLiteral("first second third fourth fifth sixth seventh eighth ninth tenth eleventh twelfth").split(' ');
 for(qsizetype i=0;i<choices.size()&&i<ordinal.size();++i){
    out<<ordinal[i]<<("the "+ordinal[i]+" one")<<("the "+ordinal[i]+" option");
    for(auto number:choices[i].numbers){
        static const QRegularExpression ordinary(R"(^-?[0-9]{1,6}(?:\.[0-9]{1,6})?$)");
        if(!ordinary.match(number).hasMatch())continue;
        const bool negative=number.startsWith('-');if(negative)number.remove(0,1);
        auto pieces=number.split('.');auto say=(negative?QStringLiteral("minus "):QString{})+countWords(pieces[0].toLongLong());
        if(pieces.size()==2){say+=" point";for(const QChar d:pieces[1])say+=" "+countWords(d.digitValue());}
        out<<say;
    }
 }
 out.removeDuplicates();return out;
}
ChoiceSelection ResolveChoiceAnswer(const QString&raw,const QList<BeamChoice>&choices,bool explicitOptionNumber){
 if(choices.isEmpty()||raw.size()>60||raw.contains('\n')||raw.contains('\r')||raw.contains(QChar::Null))return {};
 auto original=raw.simplified().toLower();
 // A decoder may emit a single trailing punctuation mark. Never drop words,
 // internal punctuation, corrections, or concatenated answers.
 static const QRegularExpression tail(R"([.,!?]$)");original.remove(tail);
 auto s=language::NormalizeSpoken(original);
 if(s=="no"||s=="cancel"||s=="canceled"||s=="cancelled"||s=="never mind"||s=="nevermind")return {ChoiceAnswer::Cancel,-1};
 if(s=="yes"||s=="confirm"||s=="do it")return {ChoiceAnswer::Select,0,true};
 static const QStringList ord{"first","second","third","fourth","fifth","sixth","seventh","eighth","ninth","tenth","eleventh","twelfth"};
 static const QRegularExpression ordinal(R"(^(?:the |choose |pick |use )?(?:the )?(first|second|third|fourth|fifth|sixth|seventh|eighth|ninth|tenth|eleventh|twelfth)(?: one| option| choice)?[.!?]?$)");
 if(auto m=ordinal.match(original);m.hasMatch()){const int index=int(ord.indexOf(m.captured(1)));if(index>=0&&index<choices.size())return {ChoiceAnswer::Select,index};return {};}
 if(explicitOptionNumber){
     static const QRegularExpression choiceNumber(
         R"(^(?:choose |pick |use )?(?:the )?(?:option|choice) (1[0-2]|[1-9]|one|two|three|four|five|six|seven|eight|nine|ten|eleven|twelve)$)");
     if(const auto m=choiceNumber.match(original);m.hasMatch()){
         static const QStringList words{"one","two","three","four","five","six","seven","eight","nine","ten","eleven","twelve"};
         bool ok=false;const auto token=m.captured(1);const auto number=token.toInt(&ok);
         const int index=ok?number-1:int(words.indexOf(token));
         if(index>=0 && index<choices.size())return {ChoiceAnswer::Select,index};
         return {};
     }
 }
 static const QRegularExpression numeric(R"(^[-+]?[0-9]+(?:\.[0-9]+)?$)");
 if(!numeric.match(s).hasMatch())return {};
 bool ok=false;const double number=s.toDouble(&ok);if(!ok||!std::isfinite(number))return {};
 const auto key=QString::number(number,'g',14);int match=-1;
 for(qsizetype i=0;i<choices.size();++i)if(choices[i].numbers.contains(key)){if(match>=0)return {};match=int(i);}
 return match<0?ChoiceSelection{}:ChoiceSelection{ChoiceAnswer::Select,match};
}
}
