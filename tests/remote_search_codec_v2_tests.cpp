#include "evaluators/volume_entry_evaluator.h"
#include "app/remote/remote_codec.h"
#include "app/remote/search_capabilities.h"
#include "app/remote/window_share_ledger.h"
#include "searches/window_clock_evidence.h"
#include "conditions/condition_catalog.h"
#include "mutations/input_insertion_mutator.h"
#include "searches/algorithm_registry.h"
#include <QJsonDocument>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace forevertas;
namespace wire = forevertas::app::remote;
namespace fv = forevervalidator::experimental;
int checks = 0;
void Check(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); ++checks; }
template<class F> void Refuses(F f, const char *why) {
    try { f(); } catch (const std::exception &) { ++checks; return; }
    throw std::runtime_error(why);
}
QJsonObject NetworkCopy(const QJsonObject &o) {
    return QJsonDocument::fromJson(QJsonDocument(o).toJson(QJsonDocument::Compact)).object();
}
SearchRequest Read(const QJsonObject &o) { return wire::DecodeRequest(NetworkCopy(o), "worker-packs", "worker-map"); }
void Cond(SearchRequest &r, const char *s) {
    auto parsed = CompileConditionScript(s);
    if (!parsed.program) throw std::runtime_error(parsed.error.value_or("condition did not compile"));
    r.condition = std::move(parsed.program);
}
SearchRequest Base() {
    SearchRequest r("host-packs","host-replay");
    r.backend = PhysicsBackend::OptimizedCpu;
    r.parallelSampleCount = 7; r.calibrateCudaParallelSampleCount = true;
    r.validationSeed = 0xfedcba98u;
    r.mapFingerprint = 0xfedcba9876543210u;
    r.simulationHorizonMs = 10000;
    auto parsed = ParseInputScript("0.01 press up\n0.03 steer -1200");
    if (!parsed) throw std::runtime_error(*parsed.error);
    r.baseInputCommands = std::move(parsed.commands);
    return r;
}
SearchRequest Trip(const SearchRequest &r) {
    Check(wire::RequestNeedsExtendedSearch(r), "family not advertised");
    const auto o = wire::EncodeRequest(r);
    Check(o.value("requestVersion").toInt() == 2 && !o.contains("backend"), "legacy worker could accept extended header");
    Check(!ParsePhysicsBackend(o.value("backend").toString().toStdString()), "legacy backend gate could pass");
    const auto restored = Read(o);
    Check(restored.packDirectory == "worker-packs" && restored.replayPath == "worker-map", "host file binding leaked");
    Check(NetworkCopy(wire::EncodeRequest(restored)) == NetworkCopy(o), "wire was not canonical and stable");
    const auto same=[](const auto &x,const auto &y){ return x.id==y.id && x.settings==y.settings; };
    Check(restored.backend==r.backend && restored.parallelSampleCount==7 && restored.calibrateCudaParallelSampleCount &&
          restored.validationSeed==r.validationSeed &&
          restored.mapFingerprint==r.mapFingerprint &&
          restored.simulationHorizonMs==10000 && restored.baseInputCommands.size()==2 &&
          restored.baseInputCommands[1].value.analog==-1200 && restored.baseInputCommands[1].sourceLine==2 &&
          restored.baseInputCommands[0].action==r.baseInputCommands[0].action &&
          same(restored.searchAlgorithm,r.searchAlgorithm) &&
          std::equal(restored.modifiers.begin(),restored.modifiers.end(),r.modifiers.begin(),r.modifiers.end(),same) &&
          same(restored.evaluationTarget,r.evaluationTarget), "ordinary settings not preserved in extended family");
    return restored;
}
template<class F> QJsonObject Body(QJsonObject o, F f) {
    auto b=o["body"].toObject(); f(b); o["body"]=b; return o;
}
template<class F> QJsonObject Condition(QJsonObject o, F f) {
    return Body(o,[&](QJsonObject &b){auto c=b["condition"].toObject(); f(c); b["condition"]=c;});
}
void Test() {
    // whatever the host calls its replay, the worker's file has a name every system can have
    for (const char *name : {"why?.Replay.Gbx", "AUX.Replay.Gbx", "best \"cut\".replay.gbx", "../../up.Replay.Gbx", ".Replay.Gbx"})
        Check(wire::ReplayFileName(QString::fromLatin1(name)) == QStringLiteral("search.Replay.Gbx"),
              "a worker names a replay as its host does");
    Check(wire::ReplayFileName(QStringLiteral("a:b.Challenge.Gbx")) == QStringLiteral("search.Challenge.Gbx") &&
          wire::ReplayFileName(QStringLiteral("con")) == QStringLiteral("search.Gbx") &&
          wire::ReplayFileName({}) == QStringLiteral("search.Gbx"), "a worker's replay lost its kind");
    {
        wire::WindowShareLedger fixed(4u,10,2,false);
        fixed.Finish(4,16,false); fixed.Finish(4,std::nullopt,false);
        Refuses([&]{fixed.Finish(3,14,false);},"finite successful share stopped short");
        Refuses([&]{fixed.Finish(3,std::nullopt,false);},"finite no-score share stopped short");
        fixed.Finish(1,16,true); fixed.Finish(0,std::nullopt,true);
        Refuses([&]{fixed.Finish(1,18,true);},"late winner outside stopped finite shard");
        Refuses([&]{fixed.Finish(5,std::nullopt,true);},"stop admitted too many attempts");
        Refuses([&]{fixed.Finish(0,10,true);},"winner with no completed attempts");
        wire::WindowShareLedger grants(3u,0,1,true);
        grants.Granted(10,2); grants.Granted(12,1); grants.Granted(20,1);
        grants.Finish(3,11,false); grants.Finish(3,20,false);
        Refuses([&]{grants.Finish(3,19,false);},"winner in different dynamic share");
        Refuses([&]{grants.Finish(3,13,false);},"winner in gap between dynamic blocks");
        Refuses([&]{grants.Finish(2,10,false);},"partial exhaustive dynamic job");
        wire::WindowShareLedger endless(std::nullopt,0,1,true);
        endless.Granted(50,2); endless.Finish(1,50,true);
        Refuses([&]{endless.Finish(3,std::nullopt,true);},"more completed than granted");
        Refuses([&]{endless.Granted(51,2);},"overlapping job grants");
        Refuses([&]{endless.Granted(UINT64_MAX,1);},"allocation wrapped");
    }
    auto r=Base();
    {
        auto body = Base(); Cond(body,"once 0-1: car.prev.velocity.localpitch > -100\ncar.velocity.localyaw > -100");
        auto restored = Trip(body);
        const auto want = wire::SearchRequirements(restored);
        auto caps = wire::SearchCapabilities();
        Check(want.value("features").toArray().contains("bodyAngularVelocityV1") &&
              wire::MissingSearchCapabilities(caps,want).isEmpty(), "body fields require exact compatible room support");
        auto features=caps.value("features").toArray();
        for (qsizetype i=features.size(); i-->0;) if (features.at(i).toString()=="bodyAngularVelocityV1") features.removeAt(i);
        caps["features"]=features;
        Check(wire::MissingSearchCapabilities(caps,want).contains("bodyAngularVelocityV1"), "old worker must not handle body rates");
    }
    {
        // The latest ticks: the four functions, in Conditions and in a Custom target
        auto history = Base();
        Cond(history,"ticks_at_least(3, 8, car.y > 1)\nonce 0-1: max_ticks(32, car.speed) > ticks_ago(31, car.speed)\n"
                     "sum_ticks(4, car.speed) > 2\nticks_ago(3, car.speed) > 1");
        const auto restored = Trip(history);
        Check(restored.condition && restored.condition->cuda.instructions.size() == history.condition->cuda.instructions.size(),
              "a condition on the latest ticks changed on the way");
        const auto want = wire::SearchRequirements(restored);
        auto caps = wire::SearchCapabilities();
        Check(want.value("features").toArray().contains("temporalTickPredicatesV1") &&
              wire::MissingSearchCapabilities(caps,want).isEmpty(), "the latest ticks were not asked of the worker");
        auto features=caps.value("features").toArray();
        for (qsizetype i=features.size(); i-->0;) if (features.at(i).toString()=="temporalTickPredicatesV1") features.removeAt(i);
        caps["features"]=features;
        Check(wire::MissingSearchCapabilities(caps,want).contains("temporalTickPredicatesV1"),
              "an old worker would read the latest ticks");
        auto custom = Base();
        custom.evaluationTarget={kScriptedTargetEvaluationId,DefaultScriptedTargetOptionSettings()};
        custom.evaluationTarget.settings["script"]="max sum_ticks(8, car.velocity.localpitch)";
        const auto customRequirements = wire::SearchRequirements(Trip(custom)).value("features").toArray();
        Check(customRequirements.contains("temporalTickPredicatesV1"), "a Custom target's latest ticks were not asked");
        // (entries came in the same version, also those without first())
        ConditionTrigger box;
        box.name = "Box 1";
        box.sizeX = box.sizeY = box.sizeZ = 4.0;
        custom.evaluationTarget.settings["triggers"]=EncodeConditionTriggers({box});
        for (const char *script : {"max first(car.y > 1)","max entry_speed(box1)"}) {
            custom.evaluationTarget.settings["script"]=script;
            Check(wire::SearchRequirements(Trip(custom)).value("features").toArray().contains("temporalTickPredicatesV1"),
                  "an entry was not asked of the worker");
        }
        // a turned box, which a computer without its angles would score straight
        const auto asksForTurns = [](const SearchRequest &request) {
            return wire::SearchRequirements(request).value("features").toArray().contains("turnedBoxesV1");
        };
        auto entry = Base();
        entry.evaluationTarget={kVolumeEntryEvaluationId,DefaultVolumeEntryOptionSettings()};
        Check(!wire::RequestNeedsExtendedSearch(entry) && wire::SearchRequirements(entry).isEmpty() && !asksForTurns(custom),
              "a straight box was called turned");
        entry.evaluationTarget.settings["yawDegrees"]="30";
        box.yawDegrees = 30.0;
        custom.evaluationTarget.settings["triggers"]=EncodeConditionTriggers({box});
        Check(asksForTurns(entry) && asksForTurns(custom), "a turned box was not asked of the worker");
        // the car's angles and car.cps, which a computer from before 0.5.2 reads otherwise
        const auto asksForAngles = [](const SearchRequest &request) {
            return wire::SearchRequirements(request).value("features").toArray().contains("pitchAndLapsV2");
        };
        auto plain = Base();
        Cond(plain,"car.y > 1");
        Check(!asksForAngles(plain), "a plain rule was called one on angles or laps");
        for (const char *rule : {"car.cps >= 3","deg(car.pitch) > 100","car.prev.roll < 1","car.yaw > 0"}) {
            auto angles = Base();
            Cond(angles,rule);
            Check(asksForAngles(angles), "the car's angles or car.cps were not asked of the worker");
        }
        auto steepest = Base();
        steepest.evaluationTarget={kScriptedTargetEvaluationId,DefaultScriptedTargetOptionSettings()};
        steepest.evaluationTarget.settings["script"]="max car.pitch";
        Check(asksForAngles(steepest), "a Custom target's pitch was not asked of the worker");
        // one inside another
        auto inside = Base();
        Cond(inside,"ticks_ago(5, ticks_at_least(2, 4, car.y > 1))\nmax_ticks(3, sum_ticks(4, ticks_ago(2, car.speed))) > 1");
        const auto insideBack = Trip(inside);
        Check(insideBack.condition && insideBack.condition->TemporalPredicateCount()==5u &&
              insideBack.condition->FirstTemporalScoringTickMs(1000,10u)==920, "readings inside others changed on the way");
        // a worker takes only shapes the language can write
        const auto wired=wire::EncodeRequest(history);
        const auto edit=[&](unsigned opcode, int column, const QJsonValue &value) {
            return Condition(wired,[&](QJsonObject &c) {
                auto rows=c["instructions"].toArray();
                bool changed=false;
                for (qsizetype i=0;i<rows.size();++i) {
                    auto row=rows[i].toArray();
                    if (row[0].toInt()!=static_cast<int>(opcode)) continue;
                    row[column]=value; rows[i]=row; changed=true; break;
                }
                Check(changed,"the edited function is not on the wire");
                c["instructions"]=rows;
            });
        };
        using Op=fv::PhysicsSandboxCudaConditionOpcode;
        const auto atLeast=static_cast<unsigned>(Op::TicksAtLeast);
        const auto ago=static_cast<unsigned>(Op::TickAgo), sum=static_cast<unsigned>(Op::SumTicks);
        (void)Read(edit(atLeast,2,2.0));
        for (const auto &bad : {edit(atLeast,2,9.0),edit(atLeast,2,0.0),edit(atLeast,2,2.5),edit(atLeast,3,33.0),
                                edit(atLeast,4,200.0),edit(ago,2,32.0),edit(ago,2,-1.0),edit(sum,3,0.0)})
            Refuses([&]{(void)Read(bad);},"an impossible reading of the latest ticks was accepted");
        for (const Op own : {Op::FirstTick,Op::TriggerEntryTime,Op::TriggerEntrySpeed,Op::TriggerDistance})
            Refuses([&]{(void)Read(edit(atLeast,0,static_cast<int>(own)));},"a condition took a Custom target's own function");
    }
    const auto ordinary=wire::EncodeRequest(r);
    Check(!wire::RequestNeedsExtendedSearch(r) && !ordinary.contains("requestVersion") && !ordinary.contains("body") &&
          ParsePhysicsBackend(ordinary["backend"].toString().toStdString())==r.backend,"v1 request shape changed");
    Check(wire::EncodeRequest(Read(ordinary))==ordinary,"ordinary v1 roundtrip changed");
    auto extended=r; Cond(extended,"car.points > 2");
    const auto pw=wire::EncodeRequest(extended);
    (void)Read(pw);
    Refuses([&]{Read(pw["body"].toObject());},"unwrapped extended request accepted by a v2 worker");
    auto bad=pw; bad["path"]=QJsonObject{}; Refuses([&]{Read(bad);},"unknown envelope part accepted");
    for(auto invalid:{QJsonValue(1),QJsonValue(3),QJsonValue("2"),QJsonValue(2.5)}) {
        bad=pw;bad["requestVersion"]=invalid;Refuses([&]{Read(bad);},"bad request revision accepted");
    }
    bad=pw;bad["backend"]="reference";Refuses([&]{Read(bad);},"mixed envelope accepted");
    Refuses([&]{Read(Body(pw,[](auto &bdy){bdy["calibrate"]="true";}));},"text bool accepted");
    Refuses([&]{Read(Body(pw,[](auto &bdy){bdy["horizonMs"]=10.5;}));},"fractional integral field accepted");
    Refuses([&]{Read(Body(pw,[](auto &bdy){bdy["parallelSampleCount"]=4294967296.;}));},"overflowing count accepted");
    Refuses([&]{Read(Body(pw,[](auto &bdy){bdy["extra"]=QString(1900001,'A');}));},"oversized envelope accepted");
    auto stunts=r; Cond(stunts,"always 0.1-0.2: car.points = 0\nonce 0.303-0.507: race.stunts > 1\ncar.points > 2");
    stunts.condition->cuda.windowsMetBefore=2; stunts.condition->cuda.lastRestartTimeSeconds=1.25;
    stunts.condition->cuda.lastImprovementTimeSeconds=3.5;
    const auto st=Trip(stunts);
    Check(st.condition->UsesStuntPoints() && st.condition->cuda.windowsMetBefore==2 &&
          st.condition->cuda.windows[1].fromMs==303 && st.condition->cuda.windows[1].toMs==507 && st.condition->cuda.lastRestartTimeSeconds==1.25 &&
          st.condition->cuda.lastImprovementTimeSeconds==3.5, "native stunts timing/condition bits lost");
    const auto sw=wire::EncodeRequest(stunts);
    Refuses([&]{Read(Condition(sw,[](auto &c){c["windowsMetBefore"]=1;}));},"met-before accepted against always window");
    Refuses([&]{Read(Condition(sw,[](auto &c){auto w=c["windows"].toArray(),many=QJsonArray();
                                 for(int i=0;i<17;++i){many.append(w[0]);} c["windows"]=many;}));},"too many windows accepted");
    auto custom=r;custom.evaluationTarget={kScriptedTargetEvaluationId,FindEvaluationTarget(kScriptedTargetEvaluationId)->defaultSettings};
    custom.evaluationTarget.settings["script"]="max car.points * 2 + race.stunts"; Trip(custom);
    custom.evaluationTarget.settings["script"]="min distance(car, finish)"; Trip(custom);
    auto trigger=r;Cond(trigger,"distance(car, checkpoint(2)) < 14");
    const auto tr=Trip(trigger); Check(tr.condition->UsesCarTriggerDistance(),"car geometry operand disappeared");
    const auto tw=wire::EncodeRequest(trigger);
    Refuses([&]{Read(Condition(tw,[](auto &c){auto ops=c["instructions"].toArray();auto row=ops[0].toArray();
                                        row[2]=-.5;ops[0]=row;c["instructions"]=ops;}));},"fractional trigger slot accepted");
    auto last=r;Cond(last,"car.y > last_improvement.y\ncar.speed > last_improvement.speed");
    const auto lr=Trip(last);
    Check(lr.condition->LastImprovementReads()==last.condition->LastImprovementReads() &&
          lr.condition->LastImprovementReads().size()==2,"native reading order changed");
    Check(lr.condition->BakeLastImprovementReferences(nullptr).has_value(),"restored seed rules invalid");
    std::vector<NativeConditionReading> accepted;
    for(auto source:lr.condition->LastImprovementReads())
        accepted.push_back({source, source==fv::PhysicsSandboxCudaConditionValue::Position ?
                            ConditionVariable{1,2,3,true}:ConditionVariable{31,0,0,false}});
    const auto bound=lr.condition->BakeLastImprovementReferences(&accepted);
    Check(bound.has_value(),"restored rules cannot bind native readings");
    std::swap(accepted[0],accepted[1]);
    Check(!lr.condition->BakeLastImprovementReferences(&accepted),"misordered native readings accepted");
    Cond(last,"car.y > last_improvement.y\ncar.speed > last_improvement.speed\ncar.roll = last_improvement.roll");
    const auto capturedProgram=Trip(last);
    fv::PhysicsSandboxStateView tick{};
    tick.car.position={1,2,3}; tick.car.linearSpeed={3,4,0}; tick.car.rotationZ=.5f;tick.car.rotationW=.8660254f;
    const auto sample=capturedProgram.condition->ReadLastImprovementState(tick);
    Check(sample.size()==3 && sample[0].value.vector && sample[0].value.y==2 &&
          !sample[1].value.vector && sample[1].value.x==5 && !sample[2].value.vector,
          "actual accepted CPU scoring tick not captured in native read order");
    const auto later=tick;
    ConditionExecutionContext byState,byCaptured;
    byState.lastImprovementState=&tick;
    byCaptured.lastImprovementNativeReadings=std::make_shared<const std::vector<NativeConditionReading>>(sample);
    fv::PhysicsSandboxStateView faster=later;faster.car.position.y+=1; faster.car.linearSpeed.x+=2;
    Check(capturedProgram.condition->Evaluate(later,faster,byState) &&
          capturedProgram.condition->Evaluate(later,faster,byCaptured), "captured vector/angle did not match CPU judge");
    // Exercise every last_improvement source the compiler actually exposes,
    // including wheel/attitude components and vectors, via its own grammar.
    int catalogCases=0;
    for(const auto &symbol:ConditionSymbols()) {
        if(!symbol.lastImprovement) continue;
        auto one=r;
        const auto text=(symbol.type=="vector" ? "distance("+symbol.name+", (0,0,0)) >= 0"
                                               : symbol.name+" = "+symbol.name);
        Cond(one,text.c_str());
        const auto carried=Read(wire::EncodeRequest(one));
        const auto values=carried.condition->ReadLastImprovementState(tick);
        Check(values.size()==1 && values[0].source==symbol.value &&
              carried.condition->BakeLastImprovementReferences(&values).has_value(), "catalog native read type mismatch");
        ConditionExecutionContext ref;
        ref.lastImprovementNativeReadings=std::make_shared<const std::vector<NativeConditionReading>>(values);
        Check(carried.condition->Evaluate(tick,tick,byState) && carried.condition->Evaluate(tick,tick,ref),
              "catalog source changed between accepted state and native read");
        ++catalogCases;
    }
    std::cout<<catalogCases<<" accepted-car symbols matched their native CPU read and typed transport\n";
    auto invalidTick=tick;invalidTick.car.position.y=std::numeric_limits<float>::quiet_NaN();
    Refuses([&]{capturedProgram.condition->ReadLastImprovementState(invalidTick);},"invalid native reading accepted");
    const auto lw=wire::EncodeRequest(last);
    const auto lc=lw["body"].toObject()["condition"].toObject(); const auto ops=lc["instructions"].toArray();
    Check(ops[0].toArray()[0].toDouble()==4294967282.0,"accepted-car marker lost unsigned code");
    auto badOp=[&](auto o, int idx, int field, QJsonValue invalid) {
        return Condition(o,[&](auto &c){auto all=c["instructions"].toArray();auto row=all[idx].toArray();
                             row[field]=invalid;all[idx]=row;c["instructions"]=all;});
    };
    Refuses([&]{Read(badOp(lw,0,0,4294967295.0));},"unknown unsigned opcode accepted");
    Refuses([&]{Read(badOp(lw,0,0,-14));},"signed host opcode accepted");
    Refuses([&]{Read(badOp(lw,0,2,0));},"empty reference rule accepted");
    Refuses([&]{Read(badOp(lw,0,2,2));},"rule spanning external stack entries accepted");
    Refuses([&]{Read(badOp(lw,0,2,static_cast<int>(ops.size()-1)));},"nested dependency marker accepted");
    Refuses([&]{Read(badOp(lw,2,1,static_cast<int>(fv::PhysicsSandboxCudaConditionValue::MapLaps)));},
            "accepted-car rule could substitute a map field");
    Refuses([&]{Read(badOp(lw,1,1,999));},"unknown condition source accepted");
    Refuses([&]{Read(Condition(lw,[&](auto &c){c["windows"]=QJsonArray{QJsonObject{{"once",false},{"fromMs",0},
                            {"toMs",10},{"instructions",ops}}};}));},"accepted native reference in window accepted");
    Refuses([&]{Read(Condition(lw,[&](auto &c){QJsonArray a;for(int i=0;i<2049;++i)a.append(ops[1]);c["instructions"]=a;}));},
            "oversized program accepted");
    auto combined=r;combined.evaluationTarget=custom.evaluationTarget;
    Cond(combined,"car.y > last_improvement.y\ndistance(car, finish) >= 0\ncar.points > 0");Trip(combined);
    SearchLiveUpdate sr;sr.bestScore=17.25;sr.bestEvaluationTimeMs=6150;sr.bestEvaluationDescription="scored native tick";
    sr.objectiveScores={3,17.25};sr.metricValues={12.25,-0.5};sr.iterations=9007199254741001ULL;
    const auto old=NetworkCopy(wire::EncodeLive(sr));
    Check(!old.contains("scoringVersion") && !wire::DecodeResult(old).hasScoringMetadata,"v1 result claimed v2 evidence");
    Refuses([&]{wire::DecodeResult(old,true);},"v1 result accepted as certified family result");
    auto rw=old;rw["scoringVersion"]=2;const auto outcome=wire::DecodeResult(rw,true);
    Check(outcome.hasScoringMetadata && outcome.bestEvaluationTimeMs==6150 && outcome.bestScore==sr.bestScore &&
          outcome.bestEvaluationDescription==sr.bestEvaluationDescription && outcome.objectiveScores==sr.objectiveScores &&
          outcome.metricValues==sr.metricValues && outcome.iterations==sr.iterations, "full scorer evidence changed");
    for(const auto *key:{"metrics","objectives","score","timeMs","description"}) {
        bad=rw;bad.remove(key);Refuses([&]{wire::DecodeResult(bad,true);},"v2 accepted incomplete scoring metadata");
    }
    auto window=r;Cond(window,"once 0.20-0.22: iterations = 2");
    Check(wire::RequestNeedsExtendedSearch(window) && !AttemptWindowNeedsClock(window),
          "window ordinal relied on a nonzero windowsMetBefore mask or unrelated capability");
    Cond(window,"always 0.20-0.22: time_since(last_restart.time) > 0.65");
    Check(wire::RequestNeedsExtendedSearch(window) && AttemptWindowNeedsClock(window),
          "clock receipt was not a distinct capability");
    auto clock=QJsonObject{{"ordinal","2"},{"restart",300.0},{"improvement",301.0},{"batch",false},
                           {"rows",QJsonArray{QJsonArray{200,302.125},QJsonArray{210,302.25}}}};
    auto envelope=rw;envelope["windowClockV1"]=clock;
    const auto exact=wire::DecodeResult(NetworkCopy(envelope),true).windowClock;
    Check(bool(exact),"clock evidence lost in wire roundtrip");
    ConditionExecutionContext at{2,0,0,999};
    exact->apply(210,at);
    Check(at.currentTimeSeconds==302.25 && at.lastRestartTimeSeconds==300 && at.lastImprovementTimeSeconds==301,
          "exact replay used its own clock instead of observed native values");
    Refuses([&]{exact->apply(220,at);},"missing tick accepted as fresh host time");
    at.iterations=0;
    Refuses([&]{exact->apply(200,at);},"wrong ordinal accepted");
    clock["rows"]=QJsonArray{QJsonArray{210,302.25},QJsonArray{200,302.125}};
    envelope["windowClockV1"]=clock;
    Refuses([&]{wire::DecodeResult(envelope,true);},"reordered clock receipt accepted");
    clock["rows"]=QJsonArray{};envelope["windowClockV1"]=clock;
    Refuses([&]{wire::DecodeResult(envelope,true);},"empty clock receipt accepted");
    bad=rw;bad["scoringVersion"]=3;Refuses([&]{wire::DecodeResult(bad);},"unknown scoring revision accepted");
    bad=rw;bad["metrics"]=QJsonArray{"0"};Refuses([&]{wire::DecodeResult(bad,true);},"result lost numeric type");
    bad=rw;QJsonArray many;for(int i=0;i<1025;++i)many.append(i);bad["objectives"]=many;
    Refuses([&]{wire::DecodeResult(bad,true);},"oversized result objectives accepted");
    bad=rw;bad["metrics"]=QJsonArray{std::numeric_limits<double>::quiet_NaN()};
    Refuses([&]{wire::DecodeResult(bad,true);},"nonfinite native score metric decoded");
}
void RealBaseline(const char *packs,const char *replay) {
    SearchRequest r(packs,replay);
    r.backend=PhysicsBackend::OptimizedCpu;
    r.simulationHorizonMs=1700;
    r.baseInputCommands=ParseInputScript("0.90 press up").commands;
    r.modifiers={{kInputInsertionModifierId,DefaultInputInsertionSettings()}};
    r.modifiers[0].settings["minTimeMs"]="10";r.modifiers[0].settings["maxTimeMs"]="890";
    const auto *custom=FindEvaluationTarget(kScriptedTargetEvaluationId);
    r.evaluationTarget={custom->id,custom->defaultSettings};
    r.evaluationTarget.settings["minTimeMs"]="1200";r.evaluationTarget.settings["maxTimeMs"]="1200";
    r.evaluationTarget.settings["script"]="min race.time\nmax car.speed";
    const auto requestWire=wire::EncodeRequest(r);
    const auto other=wire::DecodeRequest(NetworkCopy(requestWire),packs,replay);
    auto a=EvaluateBaseline(r),b=EvaluateBaseline(other);
    Check(a && b,"native baseline missing");
    const auto resultWire=NetworkCopy(wire::EncodeResult(*b,true));
    const auto result=wire::DecodeResult(resultWire,true);
    Check(result.hasScoringMetadata && result.bestEvaluationTimeMs==1200 && result.bestScore==a->bestScore &&
          result.objectiveScores==a->objectiveScores && result.metricValues==a->metricValues &&
          result.bestInputs.size()==a->bestInputs.size(),"native scoring roundtrip mismatch");
    Check(wire::EncodeEvents(result.bestInputs)==wire::EncodeEvents(a->bestInputs) &&
          result.objectiveScores.size()==2,"native Base or custom objective count changed");
    Check(!wire::DecodeResult(wire::EncodeResult(*b)).hasScoringMetadata,"legacy result certified unexpectedly");
    std::cout<<"Native Optimized CPU accepted tick: "<<result.bestEvaluationTimeMs<<" ms, "
             <<result.objectiveScores.size()<<" objectives, "<<result.metricValues.size()
             <<" metrics, "<<result.bestInputs.size()<<" inputs; both judges agree\n";
    b->metricValues={std::numeric_limits<double>::quiet_NaN()};
    Refuses([&]{wire::EncodeResult(*b,true);},"nonfinite native score metric encoded");
}
// A best another machine reports is checked before anything is made of it.
void Lives() {
    SearchLiveUpdate live;
    live.bestScore = 12.5; live.bestEvaluationTimeMs = 1000; live.winnerSource = SearchWinnerSource::Mutation;
    live.objectiveScores = {1, 2}; live.metricValues = {3};
    fv::PhysicsSandboxInputEvent event; event.timeMs = 10; live.bestInputs = {event};
    const auto good = wire::EncodeLive(live);
    Check(wire::DecodeLive(NetworkCopy(good)).bestInputs.size() == 1, "a real best was refused");
    auto unknown = good; unknown["score"] = QJsonValue::Null;
    Check(wire::DecodeLive(unknown).bestInputs.size() == 1, "a best whose score is no number in JSON was refused");
    const auto with = [&](const char *key, QJsonValue value) { auto o = good; o[QLatin1String(key)] = value; return o; };
    const auto event5 = [](QJsonArray e) { return QJsonArray{QJsonValue(e)}; };
    for (const auto &bad : {with("source", 99), with("source", -1), with("source", 0.5), with("inputs", 7),
                            with("inputs", QJsonArray{1}), with("inputs", event5({1, 2})), with("inputs", event5({10, 99, 0, 0, 0})),
                            with("inputs", event5({10, 0, 9, 0, 0})), with("inputs", event5({10, 0, 0, 77, 0})),
                            with("inputs", event5({1e18, 0, 0, 0, 0})), with("score", "x"), with("timeMs", 1e18),
                            with("objectives", 5), with("objectives", QJsonArray{"x"}), with("metrics", QJsonArray{QJsonObject{}}),
                            QJsonObject{}})
        Refuses([&] { (void)wire::DecodeLive(bad); }, "a best that makes no sense was taken");
    QJsonArray many;
    for (int i = 0; i < 100000; ++i) many.append(1);
    Refuses([&] { (void)wire::DecodeLive(with("metrics", many)); }, "a best of any size was taken");
}
}
int main(int argc,char **argv) {try {Test();Lives();if(argc==3) RealBaseline(argv[1],argv[2]);std::cout<<"remote search codec: "<<checks<<" checks passed\n";return 0;}
            catch(const std::exception &e){std::cerr<<"after "<<checks<<" checks: "<<e.what()<<'\n';return 1;}}
