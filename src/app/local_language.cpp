#include "local_language.h"
#include "local_number_normalizer.h"
#include <QRegularExpression>
#include <array>
namespace forevertas::language {
namespace {
struct Pattern { const char *input; const char *output; };
const Pattern patterns[] = {
#include "local_language_frames.inc"
{R"((?:select|set|choose|pick|use) (?:the )?([a-z][a-z0-9 ]{0,35}?) as (?:the |our |my )?(?:search )?(target|strategy|algorithm))","set %2 to %1"},
{R"((?:what(?:'s| is) (?:the )?status of (?:my |the |our )?(?:current )?search|(?:tell|show) me how (?:the |my )?search is (?:doing|going)|how far along is (?:my |the )?search))","search status"},
{R"((?:which|what) (?:race |replay )?time am i (?:on|at))","where am I?"},
{R"((?:start|begin) looking for (?:better|improved) inputs)","start search"},
{R"((?:begin|start) (?:the |my )?(?:replay|race) playing)","play"},
{R"((?:halt|stop|pause) (?:the |my )?(?:race|replay) playback)","pause"},
{R"((?:play (?:it |this |the replay )?at|set (?:the )?(?:replay|race) to) (?:half(?: (?:normal )?speed)?|0\.5x speed))","speed 0.5x"},
{R"((?:move|shift|set) (?:the )?(?:timeline|playhead|replay) ([0-9]+(?:\.[0-9]+)?) seconds? (?:earlier|back))","rewind %1 seconds"},
{R"((?:list|display|show(?: me)?|which are) (?:all |the |my )*(?:modifiers|modifier passes))","list the passes"},
{R"((?:list|display|show me) (?:every|each|all) (?:the )?checkpoints?(?: (?:on|in) (?:this|the) (?:map|track|run))?)","list checkpoints"},
{R"((?:let me see|list|show|give me) (?:all |my |our |the )*(?:saved|past|prior|historical|previous) (?:results|runs))","list saved results"},
{R"((?:which|what) (?:folder|directory) (?:contains|holds|stores) (?:my |our |the )?results)","where are results saved"},
{R"((?:choose|change|set|pick) (?:a |the )?(results|packs) (?:directory|folder))","choose-directory"},
{R"((?:choose|change|set|pick) (?:a |the )?(?:directory|folder) for (results|packs))","choose-directory"},
{R"((?:start|begin|enable) (?:drawing|sketching)(?: on (?:the )?(?:map|track))?)","start drawing"},
{R"((?:what can i say about|which commands work (?:on|with)) (passes|inputs|search|tabs|viewer|map|settings|results)(?: (?:by|using|with) voice)?)","what can i say about %1"},

{R"((?:go|take me|jump|move|step) back(?: in time)?|back to (?:where i was|the previous position)|return to (?:my |the )?(?:last|previous) (?:position|jump))","navigation back"},
// A time to go to. "Skip 5 seconds" and "jump 5 seconds" are amounts, not places: they go forward (below).
{R"((?:(?:go|jump|move|skip|scrub|take me|navigate|bring me|set (?:the )?(?:playhead|clock|timeline)|seek) (?:(?:to |at |back to )(?:time |timestamp )?|time |timestamp )|(?:go|take me|navigate|bring me|set (?:the )?(?:playhead|clock|timeline)|seek) )([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s)?)","go to %1 seconds"},
{R"((?:jump|move|scrub) ([0-9]+(?:\.[0-9]+)?))","go to %1 seconds"},
{R"((?:jump|skip|move|go|step|take (?:me|it)|wind) (?:back|backwards|backward) (?:by )?([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s))","rewind %1 seconds"},
{R"((?:go|jump|move|skip|take me|seek|scrub|navigate|bring me) (?:to |at |back to )?(?:the )?(?:beginning|start|very start|beginning of (?:this|the) (?:race|replay|run)))","go to 0 seconds"},
{R"((?:go|jump|move|skip|take me|seek|scrub|navigate|bring me) (?:to |at )?(?:the )?(end|finish)(?: (?:of (?:the |this )?(?:race|replay|run)|line))?)","go to the end"},
{R"((?:activate|enable|switch on|turn on|use) (?:the )?(?:optimized|optimised|fast) cpu(?: (?:mode|backend|simulation|simulator|engine))?)","use the optimized cpu simulation"},
{R"((?:select|switch to|change to|pick|choose|use) (?:the )?([a-z][a-z0-9 ]{0,35}?) (target|strategy|algorithm))","set %2 to %1"},
{R"((?:make|set|switch|change|choose|select|use|pick) (?:our |my |the )?(?:search )?(strategy|algorithm|target) (?:be |as |over to |to |to use )?([a-z][a-z0-9 ]{0,35}))","set %1 to %2"},
{R"((?:what(?:'s| is)|tell me|give me|read(?: out)?|show) (?:the |my |our )?(?:current |replay |race |playhead )?(?:playhead position|replay time|race time|current time|timestamp|time on the timeline))","where am I?"},
{R"((?:what(?:'s| is)|show|give me|tell me) (?:the |our |my )?(?:current )?(?:bruteforce|search|solver) (?:state|status|progress)|how (?:is|is the|'s the) (?:bruteforce|search) (?:doing|going))","search status"},
{R"((?:what(?:'s| is)|show|tell me|read(?: out)?) (?:the |my |our )?(?:current |search )?best(?: (?:result|score|attempt))?)","show current best result"},
{R"((?:what(?:'s| is)|show|tell me|give me) (?:the |my |our )?(?:baseline|base(?: run)?) (?:result|score))","show base score"},
{R"((?:show|display|list|enumerate|bring up|let me see|tell me|which|what) (?:me )?(?:all |every |the |our |my |available )*(tabs|passes|setups|checkpoints|inputs)(?: (?:do i have|are available|are there|exist|are saved|in this (?:run|map)))?)","list %1"},
{R"((?:show|display|list|bring up|let me see|tell me|which|what) (?:me )?(?:all |the |available |supported )*(?:search )?(strategies|targets|modifiers)(?: (?:are available|are there|can i (?:use|pick)|exist))?)","which %1 are there"},
{R"((?:show|give me|open|list|display) (?:the |my |our |all )?(?:search |run )?(?:history|saved runs|past results|previous results))","list saved results"},
{R"((?:start|launch|begin|run|kick off|commence) (?:the |my |a |our |this )?(?:search|bruteforce|brute force|optimizer|optimisation|optimization)(?: (?:now|please))?)","start search"},
{R"((?:stop|cancel|halt|end|terminate) (?:the |my |our |this )?(?:running |active |current )?(?:search|bruteforce|brute force|optimizer|optimisation|optimization))","stop search"},
{R"((?:start|resume|continue|unpause|play) (?:the |my |our |this )?(?:playback|race playback|replay|race|run|timeline)|resume|unpause)","play"},
{R"((?:pause|freeze|stop|hold) (?:the |this |my |our )?(?:playback|race playback|replay|race|run|timeline))","pause"},
{R"((?:speed (?:up )?(?:the |this )?(?:race|replay|playback)(?: up)?|play (?:it )?faster|increase (?:the )?playback speed))","faster"},
{R"((?:slow (?:down )?(?:the |this )?(?:race|replay|playback)(?: down)?|play (?:it )?slower|decrease (?:the )?playback speed))","slower"},
{R"((?:set|change|switch) (?:the |my )?(?:playback|replay|race|simulation) speed to ([0-9]+(?:\.[0-9]+)?) ?(?:x|times|times normal(?: speed)?)?)","speed %1x"},
{R"((?:open|create|add|give me|make) (?:a |one )?(?:new |empty |blank )tab|(?:open|create|add|give me|make) another tab)","open a new tab"},
{R"((?:copy|clone|duplicate|make a copy of) (?:the |this |my |current |active |selected )*tab)","duplicate this tab"},
{R"((?:close|dismiss) (?:the |this |my |current |active |selected )*tab)","close this tab"},
{R"((?:switch|jump|move|go|navigate) (?:over )?to (?:the )?(next|previous|last) tab)","%1 tab"},
{R"((?:switch|jump|move|go|navigate|focus|select|open) (?:over )?(?:to )?(?:the )?tab (?:number )?([1-9][0-9]*))","switch to tab %1"},
{R"((?:open|switch to|select|load) (?:the )?tas (?:number )?([1-9][0-9]*))","open tas %1"},
{R"((?:switch|turn|toggle) (?:the )?pass (?:number )?([1-9][0-9]*) (on|off))","%2 pass %1"},
{R"((?:turn|switch) (on|off) (?:the )?pass (?:number )?([1-9][0-9]*))","%1 pass %2"},
{R"((?:activate|enable|deactivate|disable|describe|inspect|delete|remove|copy|clone|duplicate|reset|restore) (?:the )?([1-9][0-9]*)(?:st|nd|rd|th) (?:input )?(?:pass|modifier))","ordinal-pass"},
{R"((enable|disable|describe|inspect|delete|remove|copy|clone|duplicate|reset|restore|activate|deactivate) (?:the )?(?:input )?(?:pass|modifier)(?: number| #)? ([1-9][0-9]*))","named-pass"},
{R"((?:set|use|run (?:on|with)|allocate|assign|give (?:the )?search|change (?:the )?(?:worker count|number of threads) to) ([1-9][0-9]*) (?:cpu )?(?:cores?|threads?|workers?))","use %1 cpu workers"},
{R"((?:give me|create|make|start|branch) (?:a |another )?(?:new |fresh )?(?:tas|run) (?:from|at) (?:here|this (?:point|position|time)|the playhead))","branch a new tas here"},
{R"((?:go|skip|jump|move|navigate|take me) (?:over )?to (?:the )?(next|previous|last) (?:input|input event|input change))","go to the %1 input"},
{R"((?:set|move|change) (?:the )?(?:end of (?:the )?search|search end|search horizon|simulation horizon|search duration) to ([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s)?)","set search end to %1s"},
{R"((?:set|switch|change|use) (?:the )?(?:camera|camera view) (?:to )?(near|far|chase|cockpit|free))","%1 camera"},
{R"((?:revert|undo|reverse) (?:my |the |that |this |last |previous )*(?:voice )?(?:change|edit|action|command))","undo that"},
{R"((?:repeat|redo|reapply) (?:my |the |that |this |last |previous )*(?:voice )?(?:change|edit|action|command))","redo that"},
{R"((?:show|summarize|describe|give me|read out) (?:my |the |our |current |active )*(?:search )?setup(?: summary| overview| configuration)?)","summarize the setup"},
{R"((?:hide|dismiss|close|clear) (?:all|every) (?:the )?(?:panels?|sidebars?))","hide all panels"},
{R"((?:restore|reset|put back) (?:my |our |the |default )*(?:layout|window layout)(?: to (?:its |the )?(?:defaults?|original layout))?)","reset the layout"},
{R"((?:show|open|display|bring up|reveal) (?:my |the |our )?(history|search|setup|passes|inputs|results|viewer) (?:panel|pane|sidebar))","show the %1 panel"},
{R"((?:hide|dismiss|close|remove) (?:my |the |our )?(history|search|setup|passes|inputs|results|viewer) (?:panel|pane|sidebar))","close the %1 panel"},
{R"((?:copy|put) (?:the |our |my )?(run|settings) code(?: (?:to|on) (?:the |my )?clipboard)?)","copy the %1 code"},
{R"((?:start|enable|begin|turn on) (?:manual )?driving(?: mode)?)","start driving"},
{R"((?:stop|disable|end|turn off|leave|exit) (?:manual )?driving(?: mode)?)","stop driving"},
{R"((?:exit|end|turn off|leave|stop) (?:the )?(?:debugger|debug mode|debugging))","stop debugging"},
{R"((?:launch|enter|enable|begin|start) (?:the )?(?:debugger|debug mode|debugging))","start debugging"},
{R"((?:how do i|help me|what can i|which commands can i) (?:use|control|change|say about) (?:the )?(passes|inputs|search|tabs|viewer|map|settings|results)(?: (?:via|with|by) voice)?)","what can i say about %1"},
{R"((?:what can you do|show me (?:my |the )?(?:options|available commands)|what(?:'s| is) available here|which actions (?:are available|can i take)))","what can i do here"},
// A relative seek forward ("go forward 3 seconds"): the viewer's Go to reads "+3".
{R"((?:fast forward|(?:go|skip|jump|move|scrub|seek|head) (?:forward|forwards|ahead|on)|forward|forwards)(?: by)? ([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s))","go to +%1 seconds"},
{R"((?:go|skip|jump|move|scrub|fast forward) ([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s) (?:forward|forwards|ahead|on|later))","go to +%1 seconds"},
// An amount with no direction is forward; only "back" and "rewind" go back.
{R"(skip (?:by )?([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s)?)","go to +%1 seconds"},
{R"((?:jump|move|scrub) (?:by )?([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s))","go to +%1 seconds"},
{R"((?:go|seek) by ([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s))","go to +%1 seconds"},
{R"((?:go|skip|jump|move|scrub) (?:the |my )?(?:timeline|replay|race|playhead) (?:forward |forwards |ahead )?(?:by )?([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s))","go to +%1 seconds"},
// Where every pass may change inputs, said as one bound: from a time on, or until a time.
{R"((?:change|set|make|let|have)? ?(?:all |the |my )*(?:input )?(?:passes|pass|mutations|modifications|modifiers|input changes|changes)(?: window)? (?:to )?(?:start|begin) (?:from|at) ([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s))","set input modification window from %1 seconds until the finish"},
{R"((?:change|set|make|let|have)? ?(?:all |the |my )*(?:input )?(?:passes|pass|mutations|modifications|modifiers|input changes|changes)(?: window)? (?:to )?(?:stop|end|finish) (?:from|at|after|by) ([0-9]+(?:\.[0-9]+)?) ?(?:seconds?|secs?|s))","set input modification window from 0 seconds until %1 seconds"},
{R"((?:go|jump|skip|take me|move) to (?:the )?(?:very )?last inputs?(?:'s)?(?: time)?)","go to the last input"},
// A box placed in front of or behind the car with no distance: the default box (10 m) just clear of the car.
{R"((?:put|place|add|make|set|create|drop|spawn)(?: me)? (?:a |the |one |another )?(?:new )?box(?: target)? (?:in front of|ahead of|before|in the front of) (?:the |my |a )?car)","put a box target 10 m in front of the car"},
{R"((?:put|place|add|make|set|create|drop|spawn)(?: me)? (?:a |the |one |another )?(?:new )?box(?: target)? (?:behind|in back of|after) (?:the |my |a )?car)","put a box target 10 m behind the car"}
};
struct Rule {QRegularExpression input; QString output;};
const QList<Rule> &rules(){static const auto out=[] {QList<Rule> v;for(const auto &p:patterns){
 auto re=QRegularExpression(QRegularExpression::anchoredPattern(QString::fromLatin1(p.input)));
 Q_ASSERT(re.isValid());re.optimize();v.append({re,QString::fromLatin1(p.output)});}return v;}();return out;}
}
QString CanonicalCommand(const QString &raw) {
 if(raw.size()>256||raw.contains('\n')||raw.contains('\r')||raw.contains(QChar::Null))return {};
 const QString q=NormalizeSpoken(raw);
 static const QRegularExpression guard(R"(\b(?:not|don't|never|unless|except|instead|maybe|actually|cancel that|forget it|then|or)\b)");
 if(q.isEmpty()||guard.match(q).hasMatch())return {};
 for(const auto &[re,rep]:rules()){
  auto m=re.match(q);if(!m.hasMatch())continue;
  if(rep=="step-nav"||rep=="step-nav-reverse"||rep=="single-step"){
   const auto dir=m.captured(rep=="step-nav-reverse"?2:1);
   const QString count=rep=="single-step"?"1":m.captured(rep=="step-nav"?2:1);
   return QStringLiteral("step ")+(dir.startsWith("back")?"back ":"forward ")+count+" ticks";
  }
  if(rep=="toggle-feature"||rep=="toggle-feature-prefix"){
   const auto verb=m.captured(rep=="toggle-feature"?2:1),feature=m.captured(rep=="toggle-feature"?1:2);
   const bool on=verb=="on"||verb=="activate"||verb=="enable";
   if(feature=="trajectory")return QStringLiteral("trajectory ")+(on?"on":"off");
   return QStringLiteral("turn ")+(on?"on ":"off ")+feature;
  }
  if(rep=="change-input"){
   auto kind=m.captured(1);if(kind=="steering")kind="steer";if(kind=="acceleration")kind="accelerate";
   return "change the "+kind+" at "+m.captured(2)+" seconds to "+m.captured(3);
  }
  if(rep=="copy-code")return m.captured(1)=="run"?"copy the run code":"copy the settings code";
  if(rep=="pass-range"||rep=="pass-filter"){
   const auto verb=m.captured(1);
   const QString op=(verb=="show"||verb=="list")?"list":
     (verb=="disable"||verb=="deactivate"||verb.endsWith(" off"))?"disable":"enable";
   if(rep=="pass-range")return op+" passes "+m.captured(2)+" to "+m.captured(3);
   auto ch=m.captured(3);
   if(ch=="braking"||ch=="brakes")ch="brake";
   if(ch=="steer")ch="steering";
   if(ch=="accelerator"||ch=="throttle")ch="acceleration";
   auto access=m.captured(2);
   if((access.startsWith("read")||access.startsWith("inspect"))&&op!="list")return {};
   return op+" all passes that "+((access.startsWith("read")||access.startsWith("inspect"))?"read ":"modify ")+ch+" inputs";
  }
  if(rep=="choose-directory")return m.captured(1)=="packs"?"set the packs folder":"choose the results folder";
  if(rep=="named-pass"||rep=="ordinal-pass"){
   const auto verb=q.section(' ',0,0);
   QString op=verb; if(verb=="copy"||verb=="clone")op="duplicate";else if(verb=="inspect")op="describe";
   else if(verb=="delete")op="remove";else if(verb=="activate")op="enable";else if(verb=="deactivate")op="disable";else if(verb=="restore")op="reset";
   QString n=rep=="named-pass"?m.captured(2):m.captured(1);
   return op+" pass "+n+(op=="reset"?" to its defaults":"");
  }
  QString out=rep;
  for(int i=m.lastCapturedIndex();i>0;--i)out.replace("%"+QString::number(i),m.captured(i));
  if(out.startsWith("on pass "))out.replace(0,2 ,"enable");
  if(out.startsWith("off pass "))out.replace(0,3,"disable");
  if(out=="list inputs")out="show inputs";else if(out=="list passes")out="list the passes";
  return out;
 }
 return q;
}
QStringList CommandHints(){return {"go to zero","go back in time","go back","change the target to pose","rewind two seconds","go to checkpoint time"};}
}
