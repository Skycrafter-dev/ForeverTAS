#include "app/local_pass_subset.h"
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
using S=LocalPassSubsetStatus;
using D=LocalPassOrdinalDomain;
int checks=0;
void Check(bool ok,const char *because) {
    ++checks;
    if (!ok) throw std::runtime_error(because);
}

struct Fixture {
    SetupStore store;
    SearchConfigurationModel configuration{store};
    LocalPassScope scope{QStringLiteral("tab-a"),QStringLiteral("tas-a"),QStringLiteral("map-a"),
                         QStringLiteral("run-a"),0,2,4};
    Fixture() {
        for (int i=static_cast<int>(configuration.modifierPasses().size())-1;i>=0;--i)
            Check(configuration.removeModifierPass(i),"could not reset fixture");
        for (const char *id:{kInputInsertionModifierId,kSmoothSteeringModifierId,kInputDeletionModifierId,
                             kExistingEventPerturbationModifierId,kInputInsertionModifierId})
            Check(configuration.addModifierPass(QString::fromLatin1(id)),"native fixture pass not available");
        for (const int i:{0,2,4}) {
            configuration.setModifierPassSetting(i,QStringLiteral("brakeEnabled"),QStringLiteral("true"));
            configuration.setModifierPassSetting(i,QStringLiteral("brakeMaxCount"),QStringLiteral("1"));
        }
        Check(configuration.setModifierPassEnabled(2,false),"expected actual disabled row");
        configuration.setModifierPassSetting(3,QStringLiteral("toggleAccelerate"),QStringLiteral("true"));
        configuration.setModifierPassSetting(3,QStringLiteral("toggleBrake"),QStringLiteral("false"));
        configuration.setModifierPassSetting(3,QStringLiteral("maxCount"),QStringLiteral("4"));
    }
    LocalPassSnapshot current() {
        scope.setupRevision=store.revision();
        auto snapshot=ReadLocalPassSnapshot(scope,configuration.modifierPasses());
        Check(bool(snapshot),"could not capture actual native ordered setup");
        return *snapshot;
    }
    LocalPassSubsetReply plan(const LocalPassSubsetQuery &q,const LocalPassDropdown *menu=nullptr) {
        const auto before=store.values();
        const auto revision=store.revision();
        auto result=PlanLocalPassSubset(current(),q,menu);
        Check(store.values()==before && store.revision()==revision,"subset planning modified real setup");
        return result;
    }
};

LocalPassSubsetQuery Brake(ModifierAccess access=ModifierAccess::Writes) {
    LocalPassSubsetQuery q;
    q.allExplicit=true;
    q.capability=LocalPassCapability{ModifierChannel::Brake,access};
    return q;
}

std::vector<int> Rows(const LocalPassSubsetReply &reply) {
    Check(reply.status==S::Prepared && reply.prepared.has_value(),"expected prepared native rows");
    std::vector<int> result;
    for (const auto &row:reply.prepared->targets) result.push_back(row.setupOrdinal);
    return result;
}

void RegisteredCapabilityAndExplicitScope() {
    Fixture f;
    auto q=Brake();
    const auto result=f.plan(q);
    Check(Rows(result)==std::vector<int>({1,3,5}),"Brake predicate picked an unrelated pass");
    Check(result.prepared->targets[1].enabledBefore==false &&
          result.prepared->targets.front().nativeTypeId==result.prepared->targets.back().nativeTypeId,
          "disabled configured match omitted or duplicate type collapsed");
    Check(Rows(f.plan(Brake(ModifierAccess::Reads)))==std::vector<int>({1,3,5}),
          "native declared brake readers not selected");
    q.capability=LocalPassCapability{ModifierChannel::Gas,ModifierAccess::Writes};
    Check(Rows(f.plan(q))==std::vector<int>({4}),"analog Gas expanded to digital Brake");
    q.allExplicit=false;
    const auto missing=f.plan(q);
    Check(missing.status==S::Ambiguous && !missing.prepared,"no affirmative scope broadened to all");
    q=Brake();
    q.exclude={{D::Unspecified,1,1}};
    const auto unknown=f.plan(q);
    Check(unknown.status==S::Ambiguous && unknown.clarificationDomains.size()==3 && !unknown.prepared,
          "bare ‘except first’ silently guessed a domain");
    q.exclude={{D::SetupOrder,2,2}};
    Check(f.plan(q).status==S::Invalid,"out-of-set exclusion silently ignored");
    q.exclude={{D::SetupOrder,9,9}};
    Check(f.plan(q).status==S::Missing,"bad exclusion range was dropped");
    q.exclude={{D::CapabilityOrder,1,3}};
    const auto empty=f.plan(q);
    Check(empty.status==S::Empty && !empty.prepared,"excluding every target re-expanded the operation");
}

void OrderedRangesAndExclusionBaseline() {
    Fixture f;
    auto q=Brake();
    q.allExplicit=false;
    q.include=LocalPassRange{D::CapabilityOrder,2,3}; // native rows 3 and 5
    q.exclude={{D::IncludedOrder,1,1}};
    Check(Rows(f.plan(q))==std::vector<int>({5}),"included ordinal used global row index");
    q.exclude={{D::CapabilityOrder,1,1}};
    Check(f.plan(q).status==S::Invalid,"pre-inclusion capability order was silently rebased");
    q.include=LocalPassRange{D::SetupOrder,2,5};
    q.exclude={{D::SetupOrder,3,3}};
    Check(Rows(f.plan(q))==std::vector<int>({5}),"absolute range did not intersect actual writer set");

    q=Brake();
    q.exclude={{D::IncludedOrder,1,1},{D::IncludedOrder,2,2},{D::SetupOrder,1,1}};
    const auto stable=f.plan(q);
    Check(Rows(stable)==std::vector<int>({5}) && stable.prepared->excluded==2 &&
          stable.prepared->matchedBeforeExclusions==3,
          "later exclusion shifted after earlier one or duplicate was counted twice");
    q=Brake();
    q.allExplicit=false;
    q.include=LocalPassRange{D::IncludedOrder,1,2};
    Check(f.plan(q).status==S::Invalid,"circular inclusion domain accepted");
}

LocalPassDropdown Menu(const LocalPassSnapshot &snap,std::initializer_list<int> rows) {
    LocalPassDropdown d{snap.scope(),snap.listToken(),{}};
    for (const auto row:rows) d.orderedEntries.push_back({row,snap.rows().at(row-1).nativeTypeId});
    return d;
}

void DropdownIsASeparateBoundDomain() {
    Fixture f;
    const auto snap=f.current();
    auto menu=Menu(snap,{5,1,3});
    auto q=Brake();
    q.allExplicit=false;
    q.include=LocalPassRange{D::DropdownOrder,1,2};
    Check(f.plan(q).status==S::Unavailable,"missing dropdown silently fell back to setup order");
    const auto planned=f.plan(q,&menu);
    Check(Rows(planned)==std::vector<int>({1,5}) && planned.prepared->targets[0].dropdownOrdinal==2 &&
          planned.prepared->targets[1].dropdownOrdinal==1,
          "dropdown entry index conflated with native current setup order");
    const auto now=RevalidateLocalPassSubset(snap,q,*planned.prepared,&menu);
    Check(now.status==S::Prepared,"same canonical target list did not revalidate");
    auto swapped=Menu(snap,{1,5,3});
    Check(RevalidateLocalPassSubset(snap,q,*planned.prepared,&swapped).status==S::Stale,
          "changed dropdown identity accepted because final setup row numbers coincided");
    auto duplicate=Menu(snap,{5,5,3});
    Check(f.plan(q,&duplicate).status==S::Stale,"duplicated native row in dropdown accepted");
    auto wrong=menu;
    wrong.orderedEntries[0].nativeTypeId=QString::fromLatin1(kSmoothSteeringModifierId);
    Check(f.plan(q,&wrong).status==S::Stale,"wrong mapped type silently selected");
    auto outOfBounds=menu;
    outOfBounds.orderedEntries[2].setupOrdinal=9;
    Check(f.plan(q,&outOfBounds).status==S::Stale,"invalid mapped row silently truncated");
    auto unspecified=q;
    unspecified.include->domain=D::Unspecified;
    const auto clarify=f.plan(unspecified,&menu);
    Check(clarify.status==S::Ambiguous && !clarify.prepared &&
          clarify.clarificationDomains.back()==D::DropdownOrder,"valid current chooser unavailable for clarification");
    Check(f.plan(unspecified,&duplicate).status==S::Stale,
          "invalid or stale chooser was offered as a clarification alternative");
    q.exclude={{D::DropdownOrder,1,1}};
    Check(Rows(f.plan(q,&menu))==std::vector<int>({1}),"excluded dropdown row used setup index");
}

void ExactRevisionOrderAndRevalidation() {
    Fixture f;
    const auto snap=f.current();
    auto q=Brake();
    q.expected=snap.scope();
    q.exclude={{D::SetupOrder,1,3}};
    // The SetupOrder range includes 2 which is not an eligible writer.
    Check(f.plan(q).status==S::Invalid,"incompatible excluded range was silently narrowed");
    q.exclude={{D::CapabilityOrder,1,2}};
    const auto prepared=f.plan(q);
    Check(Rows(prepared)==std::vector<int>({5}),"base plan did not prepare final row");
    auto altered=q;
    altered.exclude={{D::SetupOrder,1,1},{D::SetupOrder,3,3}};
    Check(Rows(f.plan(altered))==std::vector<int>({5}),"equivalent final rows expected for token test");
    Check(RevalidateLocalPassSubset(snap,altered,*prepared.prepared).status==S::Stale,
          "different interpreted request reused the old receipt");

    const auto before=f.configuration.modifierPasses();
    Check(f.configuration.setModifierPassEnabled(4,false) &&
          f.configuration.setModifierPassEnabled(4,true),"could not create setup ABA edit");
    const auto after=f.current();
    Check(after.listToken()==snap.listToken() && after.scope().setupRevision!=snap.scope().setupRevision,
          "fixture did not produce identical rows at a new revision");
    Check(f.plan(q).status==S::Stale &&
          RevalidateLocalPassSubset(after,q,*prepared.prepared).status==S::Stale,
          "setup edit-and-revert invalidation missed");

    auto replaced=before;
    auto scratch=replaced.at(1).toMap();
    auto settings=scratch.value(QStringLiteral("settings")).toMap();
    settings.insert(QStringLiteral("seed"),QStringLiteral("1234567"));
    scratch.insert(QStringLiteral("settings"),settings);
    replaced[1]=scratch;
    auto sameRevision=ReadLocalPassSnapshot(snap.scope(),replaced);
    Check(sameRevision && sameRevision->listToken()!=snap.listToken() &&
          RevalidateLocalPassSubset(*sameRevision,q,*prepared.prepared).status==S::Stale,
          "changed native setup-list content escaped receipt verification");
    auto changedRun=snap.scope();
    changedRun.runId=QStringLiteral("other-run");
    const auto other=ReadLocalPassSnapshot(changedRun,before);
    Check(other && PlanLocalPassSubset(*other,q).status==S::Stale,"selected run change reused an old plan");
}

void InvalidNativeInputsFailClosed() {
    Fixture f;
    Check(f.configuration.setModifierPassSetting(0,QStringLiteral("brakeEnabled"),QStringLiteral("maybe")),
          "could not create invalid capability metadata");
    const auto bad=f.plan(Brake());
    Check(bad.status==S::Unavailable && !bad.prepared,"unknown configured effect became nonmatch");
    auto q=Brake();
    q.capability->access=static_cast<ModifierAccess>(22);
    Check(f.plan(q).status==S::Invalid,"unrecognized typed effect treated as a valid filter");
    q=Brake();
    q.exclude={{D::SetupOrder,3,1}};
    Check(f.plan(q).status==S::Invalid,"reversed exclusion silently coerced");
    auto malformed=f.configuration.modifierPasses();
    auto row=malformed.front().toMap();
    row.insert(QStringLiteral("enabled"),QStringLiteral("not a native flag"));
    malformed[0]=row;
    const auto snap=f.current();
    Check(!ReadLocalPassSnapshot(snap.scope(),malformed),"malformed row treated as a native setup");
}

} // namespace

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {
        RegisteredCapabilityAndExplicitScope();
        OrderedRangesAndExclusionBaseline();
        DropdownIsASeparateBoundDomain();
        ExactRevisionOrderAndRevalidation();
        InvalidNativeInputsFailClosed();
        std::cout<<"passed "<<checks<<" native read-only pass-subset checks\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr<<error.what()<<" (after check "<<checks<<")\n";return 1;
    }
}
