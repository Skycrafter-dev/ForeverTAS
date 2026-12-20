#include "app/local_option_discovery.h"
#include "app/search_configuration_model.h"
#include "app/setup_store.h"
#include "searches/algorithm_registry.h"

#include <QCoreApplication>
#include <QString>
#include <QVariantMap>
#include <iostream>
#include <stdexcept>

namespace {
using namespace forevertas;
using namespace forevertas::app;
using S=LocalOptionStatus;
using O=LocalOptionOwner;
using F=LocalOptionField;
using K=LocalOptionValueKind;
int checks=0;
void Check(bool ok,const char *because) {
    ++checks;
    if (!ok) throw std::runtime_error(because);
}
struct Fixture {
    SetupStore store;
    SearchConfigurationModel configuration{store};
    LocalOptionContext context{{QStringLiteral("tab-a"),QStringLiteral("tas-a"),QStringLiteral("A12"),
             QStringLiteral("stock-run"),0,2},OptionReplayState::Loaded,6380,9650,false};
    LocalOptionSnapshot current() {
        context.scope.setupRevision=store.revision();
        return ReadLocalOptionsFromModel(configuration,context);
    }
    LocalOptionReply query(LocalOptionQuery q) {
        const auto before=store.values();
        const auto revision=store.revision();
        const auto reply=DiscoverLocalOptions(current(),q);
        Check(store.values()==before && store.revision()==revision,"discovery changed live setup");
        return reply;
    }
};
LocalOptionQuery Query(O role,F field=F::All) {
    LocalOptionQuery q;
    q.owner=role;
    q.field=field;
    return q;
}
const LocalOptionValue &Field(const LocalOptionReply &reply) {
    Check(reply.status==S::Ok && reply.fields.size()==1,"expected one scoped field");
    return reply.fields.front();
}

void ActiveOwnerAndSettings() {
    Fixture f;
    auto q=Query(O::Strategy,F::Named);
    q.fieldName=QStringLiteral("build ON each new best");
    Check(f.configuration.setSearchAlgorithmSetting(QStringLiteral("autoPromoteBest"),QStringLiteral("false")),
          "could not configure native strategy");
    const auto reply=f.query(q);
    const auto &option=Field(reply);
    Check(reply.owner && reply.owner->id==QLatin1String(kBasicBruteForceSearchId),"picked another strategy");
    Check(option.key==QLatin1String("autoPromoteBest") && option.kind==K::Boolean &&
          option.configured==QStringLiteral("false") && option.configuredBool==false && option.nativeDefault.has_value(),
          "configured boolean or default was not resolved from registry/model");
    q.ownerIdOrLabel=QStringLiteral("tree-search");
    Check(f.query(q).status==S::Missing,"inactive strategy looked like the active owner");
    q.ownerIdOrLabel.clear();
    q.oneBasedPass=1;
    Check(f.query(q).status==S::Invalid,"pass selector was ignored on strategy query");
    q.oneBasedPass.reset();
    q.fieldName.clear();
    Check(f.query(q).status==S::Invalid,"empty named field broadened to all options");
    q.fieldName=QStringLiteral("setTarget()\n");
    Check(f.query(q).status==S::Invalid,"unscoped method-like request passed bounds");
    q.fieldName.clear();
    q.field=static_cast<F>(40);
    Check(f.query(q).status==S::Invalid,"unknown typed field defaulted to all options");
}

void WindowClocksAndLinkedContext() {
    Fixture f;
    bool added=f.configuration.addModifierPass(QString::fromLatin1(kSmoothSteeringModifierId));
    Check(added,"could not add actual native modifier");
    const int row=static_cast<int>(f.configuration.modifierPasses().size());
    const int i=row-1;
    Check(f.configuration.setModifierPassSetting(i,QStringLiteral("maxTimeMs"),QStringLiteral("4320")),
          "could not store modifier fixed limit");
    Check(f.configuration.setModifierPassSetting(i,QStringLiteral("maxTimeMode"),QStringLiteral("horizon")),
          "could not configure modifier horizon mode");
    Check(f.configuration.setModifierPassChain(i,{{QStringLiteral("linked"),true}}),
          "could not set native chain");
    auto q=Query(O::ModifierPass,F::WindowEnd);
    q.oneBasedPass=row;
    auto reply=f.query(q);
    const auto &m=Field(reply);
    Check(reply.owner->linkedWindow && reply.owner->enabled.value_or(false) &&
          m.key==QLatin1String("maxTimeMs") && m.kind==K::InputClockMs &&
          m.configured==QStringLiteral("4320") && m.resolvedOwnerMs==9640 &&
          m.projectedSimulationMs==9650 && m.windowState==LocalOptionWindowState::Resolved,
          "input clock horizon conflated with simulation time or raw stored value");

    auto target=Query(O::Target,F::WindowEnd);
    if (f.configuration.evaluationTargetId()!=QLatin1String(kVelocityEvaluationId))
        Check(f.configuration.setEvaluationTargetId(QString::fromLatin1(kVelocityEvaluationId)),
              "could not select native speed target");
    f.configuration.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"),QStringLiteral("4320"));
    Check(f.configuration.setEvaluationTargetSetting(QStringLiteral("maxTimeMode"),QStringLiteral("horizon")),
          "could not configure target horizon policy");
    reply=f.query(target);
    const auto &t=Field(reply);
    Check(t.kind==K::TargetClockMs && t.resolvedOwnerMs==9650 &&
          t.projectedSimulationMs==9650 && t.configured==QStringLiteral("4320"),
          "target evaluation time was accidentally translated like user inputs");

    auto mode=Query(O::ModifierPass,F::Named);
    mode.oneBasedPass=row;
    mode.fieldName=QStringLiteral("Radius");
    reply=f.query(mode);
    const auto &radius=Field(reply);
    Check(radius.key==QLatin1String("radiusMs") && radius.kind==K::MillisecondDuration &&
          !radius.projectedSimulationMs,"duration was converted into a clock tick");

    Check(f.configuration.setModifierPassSetting(i,QStringLiteral("maxTimeMode"),QStringLiteral("fixed")) &&
          f.configuration.setModifierPassSetting(i,QStringLiteral("maxTimeMs"),QStringLiteral("9820")),
          "could not set fixed modifier window");
    reply=f.query(q);
    const auto &fixed=Field(reply);
    Check(fixed.configured==QStringLiteral("9820") && fixed.resolvedOwnerMs==9820 &&
          fixed.clampedToHorizon && fixed.projectedSimulationMs==9650,
          "clamped projection hid or changed configured window");

    f.context.replay=OptionReplayState::Loading;
    f.context.cursorSimulationMs.reset();
    f.context.horizonSimulationMs.reset();
    reply=f.query(target);
    Check(Field(reply).windowState==LocalOptionWindowState::MissingHorizon &&
          !reply.context.cursorSimulationMs && reply.context.replay==OptionReplayState::Loading,
          "unloaded timeline invented a cursor or horizon");
}

void ExactRowsAndNativeAccess() {
    Fixture f;
    for (int i=static_cast<int>(f.configuration.modifierPasses().size())-1;i>=0;--i)
        Check(f.configuration.removeModifierPass(i),"could not clear test passes");
    for (int i=0;i<2;++i) {
        Check(f.configuration.addModifierPass(QString::fromLatin1(kInputInsertionModifierId)),
              "could not add matching native type");
        f.configuration.setModifierPassSetting(i,QStringLiteral("brakeEnabled"),QStringLiteral("true"));
        f.configuration.setModifierPassSetting(i,QStringLiteral("brakeMaxCount"),QStringLiteral("1"));
    }
    Check(f.configuration.setModifierPassEnabled(1,false),"could not mark second pass disabled");
    auto q=Query(O::ModifierPass,F::Named);
    q.fieldName=QStringLiteral("Enable brake insertion");
    q.ownerIdOrLabel=QStringLiteral("Input insertion");
    q.passEffect=OptionAccessPredicate{ModifierChannel::Brake,ModifierAccess::Writes};
    auto reply=f.query(q);
    Check(reply.status==S::Ambiguous && reply.choiceCount==2 && !reply.owner && reply.fields.empty() &&
          reply.choices[0].oneBasedPass==1 && reply.choices[1].oneBasedPass==2 &&
          reply.choices[1].enabled==false,
          "same-type passes were silently collapsed, or disabled was confused with writer metadata");

    q.oneBasedPass=2;
    reply=f.query(q);
    const auto &named=Field(reply);
    Check(reply.owner->oneBasedPass==2 && reply.owner->enabled==false &&
          named.key==QLatin1String("brakeEnabled") && named.configuredBool==true,
          "explicit exact row or configured write predicate was lost");

    q.passEffect=OptionAccessPredicate{ModifierChannel::Gas,ModifierAccess::Writes};
    Check(f.query(q).status==S::Missing,"input insertion Brake writer turned into an analog Gas writer");
    q.passEffect=OptionAccessPredicate{ModifierChannel::Brake,ModifierAccess::Writes};
    q.oneBasedPass=3;
    Check(f.query(q).status==S::Missing,"bad row silently widened selector");

    q.oneBasedPass=1;
    Check(f.configuration.setModifierPassSetting(0,QStringLiteral("brakeEnabled"),QStringLiteral("maybe")),
          "could not set deliberately invalid metadata");
    Check(f.query(q).status==S::Unavailable,"unknown access metadata was treated as known");
    q.oneBasedPass.reset();
    q.passEffect=OptionAccessPredicate{static_cast<ModifierChannel>(75),ModifierAccess::Writes};
    Check(f.query(q).status==S::Invalid,"unrecognised channel was accepted");
}

void ScopeAndOpaqueValue() {
    Fixture f;
    auto q=Query(O::Target);
    q.expected=f.current().context.scope;
    f.context.cursorSimulationMs=7000;
    Check(f.query(q).status==S::Ok,"read-only option identity unnecessarily changed with viewer cursor");
    f.context.scope.runId=QStringLiteral("other-run");
    Check(f.query(q).status==S::Stale,"another run took over a bound option query");
    f.context.scope.runId=QStringLiteral("stock-run");
    f.context.scope.tabId=QStringLiteral("tab-b");
    Check(f.query(q).status==S::Stale,"another tab took over a bound option query");
    f.context.scope.tabId=QStringLiteral("tab-a");
    const auto before=f.store.values();
    f.configuration.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"),QStringLiteral("4400"));
    f.store.replace(before);
    f.configuration.reload();
    Check(f.store.values()==before && f.query(q).status==S::Stale,
          "an edit-and-revert reused an old setup-bound identity");

    Check(f.configuration.setEvaluationTargetId(QString::fromLatin1(kScriptedTargetEvaluationId)) &&
          f.configuration.setEvaluationTargetSetting(QStringLiteral("script"),QStringLiteral("do-not-disclose")),
          "could not use real scripted target option");
    q.expected.reset();q.field=F::Named;q.fieldName=QStringLiteral("script");
    const auto reply=f.query(q);
    const auto &v=Field(reply);
    Check(v.kind==K::Opaque && v.configuredPresent && v.configuredWithheld && !v.configured && !v.nativeDefault,
          "read-only discovery leaked a free-form script");
}
} // namespace

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {
        ActiveOwnerAndSettings();
        WindowClocksAndLinkedContext();
        ExactRowsAndNativeAccess();
        ScopeAndOpaqueValue();
        std::cout<<"passed "<<checks<<" native read-only option checks\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr<<error.what()<<" (after check "<<checks<<")\n";
        return 1;
    }
}
