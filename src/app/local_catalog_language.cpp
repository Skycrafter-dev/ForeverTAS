#include "local_catalog_language.h"
#include <QRegularExpression>
#include <QStringList>
namespace forevertas::language {
CatalogShape ShapeOf(QString text) {
 const auto orig=text.simplified().toLower();
 if(orig.size()>256)return {};
 struct Rewrite {QRegularExpression rx;QString dest;};
 static const auto rw=[] {
 QList<Rewrite> out;
 auto rule=[&](const char *from,const char *to){QRegularExpression r(QString::fromLatin1(from));Q_ASSERT(r.isValid());r.optimize();out.append({r,QString::fromLatin1(to)});};
 // Explicit equivalences for this product's vocabulary. No prefix-match
 // scoring and no dropping content to force a candidate.
 rule(R"(\b(?:brute force|brute forcing|bruteforcing)\b)","bruteforce");
 rule(R"(\b(?:optimised|accelerated) cpu\b)","optimized cpu");
 rule(R"(\b(?:optimization|optimisation|bruteforce) (?:process|job|search)\b)","search");
 rule(R"(\b(?:track map|track layout|map overview)\b)","map layout");
 rule(R"(\b(?:world space y|world height|y coordinate)\b)","world y");
 rule(R"(\bcheck[ -]point\b)","checkpoint");
 rule(R"(\b(?:time attack script|tool assisted speedrun)\b)","tas");
 rule(R"(\b(?:saved|historical) (?:search )?result\b)","history result");
 rule(R"(\b(?:compare car|comparison ghost|ghost used for comparison)\b)","comparison car");
 rule(R"(\b(?:accel|throttle) inputs?\b)","acceleration inputs");
 rule(R"(\b(?:braking|brakes) inputs?\b)","brake inputs");
 rule(R"(\b(?:steer|wheel) inputs?\b)","steering inputs");
 rule(R"(\b(?:enable|activate|switch on|turn on)\b)","enable");
 rule(R"(\b(?:disable|deactivate|switch off|turn off)\b)","disable");
 rule(R"(\b(?:that|which) (?:change|edit|alter|write to|operate on|modify)\b)","that modify");
 rule(R"(\b(?:that|which) (?:read from|inspect|look at|read)\b)","that read");
 rule(R"(\b(?:cpu threads?|processor cores?|cpu cores?)\b)","cpu workers");
 rule(R"(\b(?:attempt count|number of attempts)\b)","attempts");
 rule(R"(\b(?:automatically restarting|automatic restart)\b)","automatic restarts");
 rule(R"(\b(?:past|earlier) results\b)","saved results");
 rule(R"(\b(?:active tab|current tab)\b)","this tab");
 rule(R"(\b(?:files folder|directory)\b)","folder");
 rule(R"(\b(?:pane|sidebar)\b)","panel");
 rule(R"(\b(?:selected|highlighted)\b)","selected");
 rule(R"(\b(?:active|current) best\b)","current best");
 rule(R"(\b(?:normal|standard) speed\b)","1x");
 rule(R"(\b(?:millisecond|msecs?|milliseconds)\b)","ms");
 rule(R"(\b(?:second|secs?|seconds)\b)","seconds");
 rule(R"(\b(?:minute|mins?|minutes)\b)","minutes");
 rule(R"(\b(?:hours?|hrs?)\b)","hours");
 rule(R"(\b(?:position|slot) number\b)","position");
 rule(R"(\b(?:(?:me|us) )?(?:all of the|every one of the)\b)","all");
 rule(R"(^what(?:'s| is) (?:the )?status of (?:my |the )?(?:current )?search$)","search status");
 rule(R"(^(?:can i (?:see|view)|let me (?:see|inspect)|give me (?:a )?(?:list|listing) of|could i see|pull up|bring up|display|show me|show us|list out|enumerate|view|show|list)\b)","show");
 rule(R"(^(?:run|launch|begin|start|kick off) (?:the |my |a )?(?:bruteforce|search)\b)","start search");
 rule(R"(^(?:stop|halt|end|terminate|cancel) (?:the |my |current |running )?(?:bruteforce|search)\b)","stop search");
 rule(R"(^(?:open up|bring up)\b)","open");
 rule(R"(^(?:clone|make a copy of|duplicate)\b)","duplicate");
 rule(R"(^(?:delete|remove|get rid of)\b)","remove");
 rule(R"(^(?:make a fresh|create a new|make a new|open a new|create another)\b)","open new");
 rule(R"(^(?:set up|configure)\b)","set");
 rule(R"(^(?:shut|dismiss|close)\b)","close");
 rule(R"(^(?:restore|reset)\b)","reset");
 rule(R"(^(?:walk me through|tell me about|explain)\b)","explain");
 rule(R"(^(?:seek|bring me|take me|skip|move|jump|navigate|go) (?:over )?(?:to|at)\b)","go to");
 rule(R"(^(?:choose|pick|select)\b)","select");
 rule(R"(^(?:do an evaluation of|assess|evaluate)\b)","evaluate");
 rule(R"(^(?:put|set|change) (?:the )?(target|strategy|algorithm) (?:over )?to\b)","set \\1 to");
 rule(R"(^(?:the |our |my )?([a-z]+) list$)","show \\1");
 rule(R"(\b(?:the|a|an|please)\b)","");
 return out;
 }();
 for(const auto &[re,rep]:rw)text.replace(re,rep);
 text=text.simplified().toLower();
 if(text.endsWith('?')||text.endsWith('.')||text.endsWith('!'))text.chop(1);
 CatalogShape out;
 static const QRegularExpression num(R"((?<![a-z0-9])[-+]?[0-9]+(?:\.[0-9]+)?(?!(?:st|nd|rd|th)\b))");
 auto it=num.globalMatch(text);qsizetype end=0;
 while(it.hasNext()){auto m=it.next();out.key+=text.mid(end,m.capturedStart()-end)+"#";out.values<<m.captured();end=m.capturedEnd();}
 out.key+=text.mid(end);
 return out;
}
}
