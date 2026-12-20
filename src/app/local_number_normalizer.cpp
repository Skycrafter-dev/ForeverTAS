#include "app/local_number_normalizer.h"
#include <QRegularExpression>
#include <QHash>
#include <QStringList>
#include <optional>

namespace forevertas::language {
namespace {
using Opt = std::optional<int>;
const QStringList units = QStringLiteral("zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen").split(' ');
const QStringList tens = QStringLiteral("twenty thirty forty fifty sixty seventy eighty ninety").split(' ');
const QStringList ordinals = QStringLiteral("first second third fourth fifth sixth seventh eighth ninth tenth eleventh twelfth thirteenth fourteenth fifteenth sixteenth seventeenth eighteenth nineteenth twentieth").split(' ');
QString suffix(int n) { if(n%100>=11 && n%100<=13)return "th";return n%10==1?"st":n%10==2?"nd":n%10==3?"rd":"th"; }
Opt under100(const QStringList &w) {
    if(w.isEmpty() || w.size()>2)return {};
    int u=int(units.indexOf(w[0])),t=int(tens.indexOf(w[0]));
    if(w.size()==1 && u>=0)return u;
    if(t<0)return {};
    if(w.size()==1)return (t+2)*10;
    auto d=int(units.indexOf(w[1])); if(d<1 || d>9)return {}; return (t+2)*10+d;
}
Opt under1000(QStringList w){
    if(w.size()<2 || w[1]!="hundred")return under100(w);
    const int d=int(units.indexOf(w[0])); if(d<1 || d>9)return {};
    w=w.mid(2); if(w.isEmpty())return d*100;
    if(w.first()=="and")w.removeFirst();
    auto tail=under100(w);if(!tail||*tail==0)return {};return d*100+*tail;
}
Opt cardinal(const QStringList &w){
    const int split=int(w.indexOf("thousand"));
    if(split<0)return under1000(w);
    auto high=under1000(w.mid(0,split)); if(!high||!*high)return {};
    auto rem=w.mid(split+1);if(rem.isEmpty())return *high*1000;
    if(rem.first()=="and")rem.removeFirst();
    auto low=under1000(rem);if(!low||!*low)return {};return *high*1000+*low;
}
int digit(const QString& w){ const int n=int(units.indexOf(w)); if(n>=0 && n<=9)return n;return w=="oh"?0:w.size()==1 && w[0].isDigit()?w[0].digitValue():-1; }
bool numerical(const QString&w){return units.contains(w)||tens.contains(w)||w=="hundred"||w=="thousand";}
QString numAt(const QStringList&w, int &i){
    const int start=i;
    int j=i;
    QString val;
    if(w[j].size()<10 && !w[j].isEmpty() && w[j].front().isDigit()){
        bool ok=false;w[j].toInt(&ok);if(!ok)return {};val=w[j++];
    }else{
        while(j<w.size() && (numerical(w[j]) ||
             (w[j]=="and" && j>start && (w[j-1]=="hundred"||w[j-1]=="thousand") && j+1<w.size()&&numerical(w[j+1]))))++j;
        if(j==start && w[start]!="point")return {};
        if(j==start)val="0";
        else {auto n=cardinal(w.mid(start,j-start));if(!n){i=j;return w.mid(start,j-start).join(' ');} val=QString::number(*n);}
    }
    if(j<w.size() && w[j]=="point"){
        int k=j+1;QString fractional;
        while(k<w.size()&&digit(w[k])>=0){fractional+=QString::number(digit(w[k++]));}
        if(!fractional.isEmpty()&&fractional.size()<=6){val+="."+fractional;j=k;}
    }
    i=j;return val;
}
void phrase(QString &v, const char* pat, const QString& rep) {
    thread_local QHash<QString,QRegularExpression> fixed;
    const auto key=QString::fromLatin1(pat);auto it=fixed.constFind(key);
    if(it==fixed.constEnd()){QRegularExpression expr(key);expr.optimize();it=fixed.insert(key,expr);}
    v.replace(*it,rep);
}
}
QString NormalizeSpoken(const QString& input){
    if(input.size()>1200 || input.contains('\n')||input.contains('\r')||input.contains(QChar::Null))return input;
    QString s=input.simplified().toLower();
    s.replace(QChar(0x2019),u'\'');
    static const QRegularExpression requested(R"(^(?:would you|can you|could you|please |i(?:'d| would) like|i want|i need))");
    if(requested.match(s).hasMatch())phrase(s,R"((?:,? for me|,? for us)([?!.]?)$)","\\1");
    phrase(s,R"(^let's )","");
    phrase(s,R"(^(?:(?:hey|okay|ok|well|um|uh)[, ]+|(?:could|can|would) you (?:please )?|please |i(?:'d| would) like (?:you )?to |i (?:want|need) (?:you )?to )+)","");
    phrase(s,R"((?:[, ]+(?:please|thanks|thank you))?[?!.]+$)","");
    phrase(s,R"([, ]+(?:please|thanks|thank you)$)","");
    s=s.simplified();
    // ASR sentence punctuation may fall between parts of a noun phrase.
    // Do not reinterpret a digit comma digit, an unknown numeric format.
    phrase(s,R"((?<=[a-z]),(?= [a-z]))","");
    // Protect literal names and labels: a tab called "One More" stays "one more".
    static const QRegularExpression names(R"(^(?:rename .*? to |(?:save|export) .*? as |(?:name|call) (?:this |the )?(?:tab|tas) |(?:switch|go) to the .+ tab$))");
    if(names.match(s).hasMatch())return s;
    // Courtesy and conversational framing are removable only outside literal
    // names; do not strip a directional phrase such as "from now to 5s".
    phrase(s,R"(^(?:(?:go ahead (?:and |with )?|(?:alright|all right|sure|hey forevertas)[, ]+|would it be possible to |(?:can|could) we |let us |let's )))","");
    phrase(s,R"((?:,? for (?:me|us)|,? please|,? right now| now)$)","");
    s=s.simplified();
    phrase(s,R"(\b(?:c p u|c pu)\b)","cpu");phrase(s,R"(\bg p u\b)","gpu");
    phrase(s,R"(\bcheck[ -]point\b)","checkpoint");
    phrase(s,R"(\b(?:a|one) (second|minute) and a half\b)","1.5 \\1s");
    // "two and a half seconds": the whole number and a half (before "half a second" can take the half).
    phrase(s,R"(\b([0-9]+|one|two|three|four|five|six|seven|eight|nine|ten|eleven|twelve|fifteen|twenty|thirty) and a half\b)","\\1 point 5");
    // "a tenth of a second" ("two tenths" waits: the shift frame does not read "back" yet).
    phrase(s,R"(\b(?:a|one) tenth of (?:a|one) second\b)","0.1 seconds");
    // Playback rates said in words.
    phrase(s,R"(\b(?:double|twice the) speed\b)","2x speed");
    phrase(s,R"(\b(?:at )?twice as fast\b)","at 2x speed");
    phrase(s,R"(\b(?:a )?quarter speed\b)","0.25x speed");
    phrase(s,R"(\b(?:a )?single (tick|frame|second)\b)","1 \\1");
    phrase(s,R"(\b(?:three quarters of (?:a |one )?|three quarter )seconds?\b)","0.75 seconds");
    phrase(s,R"(\b(?:a quarter of (?:a |one )?|quarter (?:of a |a )?)seconds?\b)","0.25 seconds");
    phrase(s,R"(\b(?:half (?:of )?(?:a |one )?)seconds?\b)","0.5 seconds");
    phrase(s,R"(\b(?:half (?:of )?(?:a |one )?)minutes?\b)","0.5 minutes");
    phrase(s,R"(\bhalf (?:speed|as fast)\b)","0.5x speed");
    phrase(s,R"(\b(?:a|an) (millisecond|second|minute|hour|tick)\b)","1 \\1");
    // A compact hundredths reading is a time ONLY in a whole timeline seek.
    static const QRegularExpression centis(R"(^(go to|go at|jump to|seek to|skip to) ([a-z -]+?) (twenty|thirty|forty|fifty|sixty|seventy|eighty|ninety)(?: (one|two|three|four|five|six|seven|eight|nine))?(?: seconds?)?$)");
    if(auto m=centis.match(s);m.hasMatch()){
        auto a=cardinal(m.captured(2).split(' ',Qt::SkipEmptyParts)); auto b=cardinal((m.captured(3)+" "+m.captured(4)).simplified().split(' '));
        if(a&&b&&*a>0)s=m.captured(1)+" "+QString::number(*a+*b/100.,'g',12)+" seconds";
    }
    // A hyphen between English number words is not a minus sign.
    static const QRegularExpression wordHyphen(R"((?<=\p{L})-(?=\p{L}))");s.replace(wordHyphen," ");
    QStringList w=s.split(' ',Qt::SkipEmptyParts),out;
    for(int i=0;i<w.size();){
        if(w[i]=="one" && i>0 &&
           QStringList{"that","this","other","another","same","the","previous","next"}.contains(w[i-1])) {
            out<<w[i++];continue; // a referential pronoun, not the digit 1
        }
        const int start=i; auto v=numAt(w,i); if(i>start){out<<v;continue;}
        const int ord=int(ordinals.indexOf(w[i]));
        if(ord>=0 && !(i>0 && w[i-1]=="guided") && i+1<w.size() && QStringList{"pass","modifier","checkpoint","tab","run","result","option","input","slot"}.contains(w[i+1])){
            out<<QString::number(ord+1)+suffix(ord+1);++i;continue;
        }
        out<<w[i++];
    }
    s=out.join(' ');
    phrase(s,R"(\bminus ([0-9]))","-\\1");
    phrase(s,R"(\b([0-9]+(?:\.[0-9]+)?) times (?:the )?(?:normal )?speed\b)","\\1x speed");
    phrase(s,R"(\bplus ([0-9]))","+\\1");
    phrase(s,R"(^(?:go (?:to|at)|take me to|jump to|seek(?: to)?|skip to|back to) (?:the )?(?:start|beginning|zero|0)(?: (?:of (?:the )?(?:race|replay|run)|seconds?))?$)","go to 0 seconds");
    return s;
}
}
