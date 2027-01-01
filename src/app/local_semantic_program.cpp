#include "app/local_semantic_program.h"
#include "app/local_number_normalizer.h"
#include <QRegularExpression>
#include <QStringList>
#include <optional>
namespace forevertas::language {
namespace {
struct Term {QRegularExpression rx;QString canonical;};
struct Frame {QRegularExpression rx;QString output;};
QRegularExpression re(const QString &source) {QRegularExpression r(source);Q_ASSERT(r.isValid());r.optimize();return r;}
const QList<Term>& words(){
 static const auto terms=[]{
  QList<Term> rows;
  auto term=[&](const char*pattern,const char*dest){rows<<Term{re("\\b(?:"+QString::fromLatin1(pattern)+")\\b"),QString::fromLatin1(dest)};};
  // Ordered multi-word expressions before individual nouns; opposing
  // operators and run roles never collapse into the same concept.
  term("tool assisted (?:speed ?run|run)|tas run","tas");
  term("brute force(?:r| search)?|bruteforce(?:r| search)?|optimization search|optimisation search","search");
  term("baseline(?: run)?|starting run|original run","base");
  term("comparison ghost|ghost car|reference ghost","comparison car");
  term("best (?:so far|attempt|result)|leading (?:attempt|run|result)|strongest (?:attempt|result)","best");
  term("(?:saved|historical) (?:attempt|run|result)|history (?:entry|row|item|record|run|result)","history result");
  term("highlighted|currently selected|that i(?: have|.ve) highlighted","selected");
  term("checkpoint gate|check point","checkpoint");term("collected|collects|collected at|takes|reaches","collect");
  term("playback cursor|replay cursor|timeline cursor|playhead position","playhead");
  term("progress|coming along|getting on|going so far","status");
  term("health check|overview of the session|application state","app status");
  term("optimization objective|evaluation objective|objective function|evaluation target|objective","target");
  term("search method|search algorithm|optimization algorithm|search technique|algorithm","strategy");
  term("search horizon|simulation cutoff|simulation cut off|evaluation horizon","horizon");
  term("configuration values|parameter values|parameters|configuration","settings");
  term("preset|set-up","setup");term("processor threads?|cpu threads?|worker threads?|cpu cores?","workers");
  term("input modification passes|modifier passes|mutation passes|input modifiers","passes");term("modifier pass|mutation pass","pass");
  term("throttle|accelerator|gas","acceleration");term("brakes|braking","brake");term("steer|wheel","steering");
  term("control channels?|input channel|control inputs?|control events?|input events?|button inputs?","inputs");
  term("switch back on|switch on|turn back on|turn on|activate","enable");term("switch off|turn off|deactivate","disable");
  term("duplicate|clone|make a copy of|make another copy of|open a copy of","duplicate");
  term("reset|restore defaults for|factory reset","reset");
  term("read|looks? at|inspects?|examines?","read");term("modif(?:y|ies)|writes? to|edits?|alters?|touch(?:es)?|changes?","modify");
  term("get rid of|erase|clear out|discard|remove|delete","remove");
  term("unpause|resume","resume");term("suspend|freeze","pause");
  term("begin|kick off|launch|initiate|start up","start");term("halt|terminate|finish off","stop");
  term("list out|enumerate|give me a listing of|give me a list of|let me see|pull up|display|show me","show");
  term("bring up|open up","open");term("shut|dismiss","close");
  term("jump|navigate|bring me|take me|skip|scrub|go","go");
  term("earlier|backward|backwards|back in time","back");term("later|forwards","forward");
  term("iterations?|trials?","attempts");term("millisecond(?:s)?|msecs?","ms");term("seconds?|secs?","s");term("minutes?|mins?","min");
  term("absolute earliest|very first","first");term("prior|preceding","previous");term("following|subsequent","next");
  term("brute forcing|optimizing","searching");
  return rows;
 }();return terms;
}
const QList<Frame>& programs(){
 static const auto frames=[]{
  QList<Frame> v;auto f=[&](const char *pattern,const char *result){v<<Frame{re("^(?:"+QString::fromLatin1(pattern)+")$"),QString::fromLatin1(result)};};
  const char *numbers="[0-9]+(?:\\.[0-9]+)?";Q_UNUSED(numbers);
  // Search state / configuration, distinguishing CURRENT, BASE, BEST and HISTORY.
  f("(?:what(?: is|'s)|give me|show|tell me|run|do) (?:a )?(?:quick )?app status(?: (?:on|of|for) forevertas)?|how is forevertas doing","status");
  f("(?:how (?:is|'s) (?:my |the |our )?(?:current |ongoing |active )?search (?:status|doing|progressing|going)|(?:what is|show|report|tell me) (?:my |the |our )?(?:current |ongoing |active )?search status)","search status");
  f("(?:what(?: is|'s)|show|report|let me know|tell me) (?:the |our |my )?(?:current )?(?:best|best score)(?: (?:right now|so far|at the moment))?|how (?:good|fast) is (?:our |my |the )?(?:current )?best(?: so far)?","show current best result");
  f("(?:what (?:settings|parameters) (?:is|does) (?:the |my )?(?:current )?strategy (?:use|using)(?: right now)?|how (?:is|was) (?:the |my )?(?:active |current )?strategy configured|show (?:my |the )?(?:current )?strategy settings)","show strategy settings");
  f("(?:what (?:was|is) (?:the |our )?(?:base|base run)(?: score| result)|how (?:did|does) (?:the |our )?base(?: run)? score|score (?:for|of) (?:the |our )?base(?: run)?)","show base score");
  f("(?:what (?:is|does) (?:the |my )?(?:current )?(?:search )?(?:condition|constraint)(?: (?:say|require|look like))?|show (?:the |my )?(?:current )?(?:search )?(?:condition|constraint))","show the condition");
  f("(?:remove|reset|drop) (?:my |the )?(?:active |current )?(?:search |evaluation )?(?:constraint|condition)","clear the condition");
  f("(?:what (?:strategies|algorithms|targets) (?:can i (?:pick|choose|use)|are available)|(?:show|list) (?:all |my |the )?(?:available |possible )?(strategies|targets))","__options");
  f("(?:abort|stop|cancel) (?:the |my |current |ongoing )*(?:evaluation of (?:the )?base(?: run)?|base(?: run)? evaluation|base scoring)","cancel the base evaluation");
  f("(?:score|rate|evaluate|assess) (?:the |our |my )?(?:current )?base(?: run)?(?: again)?","evaluate the base");
  f("(?:start|run|get) (?:the |a |my |our )?(?:new )?search(?: (?:going|running|now))?","start search");
  f("(?:stop|cancel|pause) (?:the |my |our )?(?:active |current |ongoing )?search(?: now)?","stop search");
  f("(?:set|switch|change|move) (?:the |my )?(?:search )?(target|strategy) (?:to|over to|to use) (?:the )?([a-z][a-z0-9 ]{0,37})","set %1 to %2");
  f("(?:search|run (?:the )?search|simulate) (?:with|using|on) (?:the )?optimized cpu(?: backend| engine| simulation)?","use the optimized cpu simulation");
  f("(?:set|use|give (?:the )?search) (?:the )?([0-9]+) (?:cpu )?workers(?: (?:for|on) (?:the )?search)?","use %1 cpu workers");
  f("(?:stop|end|cut off) (?:the )?(?:search |evaluation |simulation )?(?:horizon|evaluation|simulation|search) (?:at|after) ([0-9]+(?:\\.[0-9]+)?) ?s","set search end to %1s");
  f("(?:turn off|disable|stop) (?:all |the )?(?:automatic |scheduled )?(?:search )?restarts","turn off automatic restarts");
  f("(?:restart|reset) (?:the )?search (?:once|after|every) ([0-9]+) attempts","restart the search after %1 attempts");
  f("(?:restart|reset) (?:the )?search (?:once |after )?every ([0-9]+(?:\\.[0-9]+)?) min","restart the search every %1 minutes");
  f("(?:restart|reset) (?:the )?search (?:once|when|as soon as) (?:the |our )?best (?:score )?(?:hits|reaches|is at) ([0-9]+(?:\\.[0-9]+)?)","restart when the best reaches %1");
  // Navigation and playback: a seek by reference is distinct from a relative rewind.
  f("what (?:race |replay )?time (?:does|is) (?:the |my )?playhead(?: (?:sit|sitting|set))? at|where is (?:the |my )?playhead(?: (?:right )?now)?","where am I?");
  f("go (?:me )?(?:to|at) (?:the )?(?:instant|moment|point|time) (?:when |where |that )?(?:the |my )?(?:car|player|run) (?:first )?collect (?:the )?(?:(first|next|last) )?checkpoint","__checkpoint");
  f("(?:go|position (?:the )?playhead) (?:over )?(?:to|at) (?:the )?(?:checkpoint|checkpoint pickup)(?: time| timestamp| moment)?","go at checkpoint time");
  f("go (?:back )?(?:to|at) (?:the )?(?:very )?(?:beginning|starting line|start of (?:the )?(?:race|replay|run))","go to zero");
  f("(?:go|move|put (?:the )?playhead) (?:to|at) (?:exactly )?([0-9]+(?:\\.[0-9]+)?) ?s(?: (?:into|in) (?:the )?(?:run|replay|race))?","go to %1 seconds");
  // Back only when "back" or "rewind" is said: "skip by 10 seconds" is not a rewind.
  f("rewind (?:(?:the |my )?(?:timeline|replay|race|playhead) )?(?:back )?(?:by )?([0-9]+(?:\\.[0-9]+)?) ?s(?: back)?","rewind %1 seconds");
  f("(?:go|move) (?:(?:the |my )?(?:timeline|replay|race|playhead) )?back (?:by )?([0-9]+(?:\\.[0-9]+)?) ?s","rewind %1 seconds");
  f("(?:go|move) (?:(?:the |my )?(?:timeline|replay|race|playhead) )?(?:by )?([0-9]+(?:\\.[0-9]+)?) ?s back","rewind %1 seconds");
  f("(?:return|go) (?:back )?to (?:the |my )?(?:last|previous) (?:jump|playhead position|replay position|place on the timeline)","go back");
  f("(?:let me watch|watch|play|run) (?:this|it|the replay|the race)(?: back)? at (?:half|0\\.5)(?: of)? (?:the )?(?:normal )?(?:playback )?speed","speed 0.5x");
  f("(?:play|watch|run) (?:this|it|the replay|the race) at ([0-9]+(?:\\.[0-9]+)?) ?(?:x|times)(?: (?:the )?normal(?: speed)?)?","speed %1x");
  f("(?:resume|start|continue) (?:the |my )?(?:race video|timeline playback|race playback|replay playback|playback)(?: from here)?","play");
  f("(?:pause|stop|hold) (?:the |my )?(?:race video|timeline playback|race playback|replay playback|playback)(?: here)?","pause");
  f("(?:(?:put|place|enable) (?:me )?(?:back )?(?:in|into) (?:manual )?(?:control|driving mode)|(?:take|give me) (?:manual )?(?:driving )?control (?:of|over) (?:the )?car)","start driving");
  f("(?:leave|exit|stop) (?:the )?(?:manual )?(?:drive|driving)(?: mode)?|hand (?:manual )?control (?:of (?:the )?driving )?back","stop driving");
  f("(?:go|move) (?:over )?to (?:the |my )?(next|previous) (?:control |button )?(?:inputs|input)(?: event)?","go to the %1 input");
  // Typed pass capabilities. Read and write are never inferred from the channel name alone.
  f("(?:which|what|show|list) (?:of the |all |the )?passes (?:that |which )?(?:(?:can|will) )?(read|modify) (?:the )?(steering|brake|acceleration)(?: inputs| channel)?(?: rather than writing to it)?","list passes that %1 %2 inputs");
  f("(enable|disable) (?:all |every |the )?(?:of the )?passes (?:that |which )?(?:can |will )?(read|modify) (?:the )?(steering|brake|acceleration)(?: inputs| channel)?","%1 all passes that %2 %3 inputs");
  f("none of (?:the )?passes (?:that |which )?(?:can )?modify (steering|brake|acceleration)(?: inputs)? should (?:be|remain) (?:on|enabled|active)","disable all passes that modify %1 inputs");
  f("(?:enable|activate) (?:only )?pass (?:number )?([0-9]+)|disable pass (?:number )?([0-9]+)","__passone");
  f("(?:duplicate|copy) (?:the )?pass (?:at (?:position|index) |number )?([0-9]+)","duplicate pass %1");
  f("(?:remove|drop) (?:the )?(?:modifier )?pass (?:at (?:position|index) |number )?([0-9]+)","remove pass %1");
  f("(?:tell me about|what (?:does|is)|describe|explain) (?:the )?pass (?:number )?([0-9]+)(?: (?:do|doing|for))?","describe pass %1");
  f("(?:move|reorder|put) (?:the )?pass (?:number )?([0-9]+) (?:into|to|at) (?:position |slot |index )?([0-9]+)","move pass %1 to position %2");
  f("(?:undo|revert|reverse) (?:my |the )?(?:previous |last )?(?:change|edit|modification) (?:to|of) (?:the )?(?:pass list|passes)","undo last pass edit");
  f("(?:show|list|what are) (?:all |every |the )?(?:of the )?(?:configured |active |installed )?passes(?: in (?:this |the )?setup)?","list the passes");
  // Context-specific panels, tabs and saved-run actions.
  f("(?:create|add|give me|open) (?:another |a |one )?(?:fresh |clean |new )?(?:empty |blank )?tab","open a new tab");
  f("(?:open|create|make) (?:another|a second) copy of (?:the |my |this |current )*tab|duplicate (?:the |my |this |current )*tab","duplicate this tab");
  f("(?:go|switch|move|cycle) (?:one )?tab (?:to )?(?:the )?(right|left)|(?:go|switch|move|cycle) (?:to )?(?:the )?(next|previous) tab","__tabdir");
  f("(?:go|switch|move|focus) (?:over )?(?:to|on) (?:the )?tab (?:number |at index )?([0-9]+)","switch to tab %1");
  f("(?:show|tell me|list|what are) (?:all |the )?(?:currently )?open tabs","list tabs");
  f("(?:close|discard) (?:the |my |this )?(?:active|current|selected) tab","close this tab");
  f("(?:summarize|outline|show) (?:the |my )?(?:active |current )?(?:search )?setup(?: summary| overview)?","summarize the setup");
  f("(?:open|show|display) (?:the |my )?(history|search|inputs) (?:panel|pane|sidebar)","show the %1 panel");
  f("(?:hide|close) (?:the |my )?(history|search|inputs) (?:panel|pane|sidebar)","close the %1 panel");
  f("(?:hide|close|remove) (?:every|all)(?: of the)? (?:tool )?(?:panels|panes|sidebars)","hide all panels");
  f("(?:reset|restore) (?:the |my )?(?:original |default )?(?:panel |window |interface )?(?:arrangement|layout)(?: to (?:the )?defaults?)?","reset the layout");
  f("(?:open|enter|start) (?:the )?(?:simulation )?debugger|start debugging (?:the )?simulation","start debugging");
  f("(?:leave|exit|stop|close) (?:the )?(?:simulation )?debugger|stop debugging (?:the )?simulation","stop debugging");
  f("(?:show|list) (?:all |the )?(?:saved |available |named )?(?:setups|setup presets)|which setups (?:are available|can i use)","list setups");
  f("(?:remove|unload|clear) (?:the |my )?(?:current )?(?:comparison car|comparison replay|comparison vehicle)","remove the comparison car");
  f("(?:open|load) (?:the |a )?(?:first run|first-run|beginner) (?:tutorial|guide|example)|(?:start|show) (?:the )?(?:guided first run|first run guide)","open the guided first run");
  f("(?:show|list) (?:all |the )?(?:previous|past|historical|saved) (?:search )?(?:history )?(?:attempts|results|runs|outcomes)","list saved results");
  f("(?:open|give) (?:the |my )?(selected history result|history result (?:i have )?selected) (?:in (?:its own|a separate|a new) tab|its own tab)","open the selected history result in a new tab");
  f("(?:copy|grab|put) (?:the |my )?(?:run|replay) (?:share |sharing )?code(?: (?:on|to|into) (?:the |my )?clipboard)?","copy the run code");
  f("(?:copy|grab|put) (?:the |my )?(?:setup|settings) (?:share |sharing )?code(?: (?:on|to|into) (?:the |my )?clipboard)?","copy the settings code");
  return v;
 }();return frames;
}
}
QString CompileSemanticGoal(const QString &raw) {
 if(raw.isEmpty()||raw.size()>256||raw.contains('\n')||raw.contains('\r')||raw.contains(QChar::Null))return {};
 auto s=NormalizeSpoken(raw).toLower().simplified();if(s.isEmpty())return {};
 static const auto stop=re("\\b(?:suppose|what if|instead of|do not|don't|maybe|unless|never mind|forget it|cancel that|no wait|or maybe|but|then|except|assuming|hypothetically)\\b");
 if(stop.match(s).hasMatch())return {};
 static const auto prefix=re("^(?:(?:could|would|can) you(?: please)? |please |i(?: would|'d) like (?:you )?to |i (?:want|need) (?:you )?to )");
 s.remove(prefix);s.remove(re("[.!?]$"));s=s.simplified();
 for(const auto &[r,t]:words())s.replace(r,t);
 QString selected;
 for(const auto &[r,value]:programs()){
     const auto m=r.match(s);if(!m.hasMatch())continue;
     QString candidate=value;
     if(value=="__checkpoint"){auto k=m.captured(1);candidate=k.isEmpty()?"go at checkpoint time":"go to the "+k+" checkpoint";}
     else if(value=="__passone"){const auto a=m.captured(1);candidate=a.isEmpty()?"disable pass "+m.captured(2):"enable pass "+a;}
     else if(value=="__tabdir"){const auto d=m.captured(1)+m.captured(2);candidate=(d=="right"||d=="next")?"next tab":"previous tab";}
     else if(value=="__options"){candidate=s.contains("targets")?"which targets are there":"which strategies are there";}
     else for(int i=m.lastCapturedIndex();i>0;--i)candidate.replace("%"+QString::number(i),m.captured(i));
     if(!selected.isEmpty()&&selected!=candidate)return {};
     selected=candidate;
 }
 return selected;
}
}
