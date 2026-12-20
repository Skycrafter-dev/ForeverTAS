#include "app/local_pass_subset.h"

#include "searches/algorithm_registry.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QVariantMap>

#include <algorithm>
#include <numeric>
#include <utility>

namespace forevertas::app {
namespace {

using Status=LocalPassSubsetStatus;
using Domain=LocalPassOrdinalDomain;
constexpr int kMaxPasses=1024, kMaxExclusions=64;

LocalPassSubsetReply Fail(Status s,const QString &why) { return {s,why,{},std::nullopt}; }
QByteArray Hash(const QByteArray &v) { return QCryptographicHash::hash(v,QCryptographicHash::Sha256); }
bool ScopeExists(const LocalPassScope &s) { return !s.tabId.isEmpty() && !s.tasId.isEmpty(); }

bool SafeNativeVariant(const QVariant &v,int depth,qsizetype &budget) {
    if (depth>8 || --budget<0) return false;
    switch (v.typeId()) {
    case QMetaType::UnknownType:
    case QMetaType::Bool:
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::Double:
    case QMetaType::Float: return true;
    case QMetaType::QString: budget-=v.toString().size(); return budget>=0;
    case QMetaType::QVariantMap: {
        const auto m=v.toMap();
        for (auto i=m.cbegin();i!=m.cend();++i) {
            budget-=i.key().size();
            if (!SafeNativeVariant(i.value(),depth+1,budget)) return false;
        }
        return true;
    }
    case QMetaType::QVariantList:
        for (const auto &item:v.toList()) if (!SafeNativeVariant(item,depth+1,budget)) return false;
        return true;
    default: return false;
    }
}

bool Known(Domain domain) {
    switch (domain) {
    case Domain::Unspecified: case Domain::SetupOrder: case Domain::CapabilityOrder:
    case Domain::DropdownOrder: case Domain::IncludedOrder: return true;
    }
    return false;
}
bool Known(LocalPassCapability p) {
    if (p.access!=ModifierAccess::Reads && p.access!=ModifierAccess::Writes) return false;
    switch (p.channel) {
    case ModifierChannel::Steering: case ModifierChannel::Accelerate:
    case ModifierChannel::Brake: case ModifierChannel::Gas: return true;
    }
    return false;
}
bool Bounded(const LocalPassRange &r) {
    return Known(r.domain) && r.first>=1 && r.last>=r.first && r.last<=kMaxPasses;
}
QByteArray IntentToken(const LocalPassSubsetQuery &q) {
    QByteArray data;
    QDataStream out(&data,QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    out << "forevertas/pass-subset-intent/v1" << q.allExplicit << q.capability.has_value();
    if (q.capability)
        out << int(q.capability->channel) << int(q.capability->access);
    const auto write=[&](const auto &r) { out << int(r.domain) << r.first << r.last; };
    out << q.include.has_value();
    if (q.include) write(*q.include);
    out << int(q.exclude.size());
    for (const auto &r:q.exclude) write(r);
    return Hash(data);
}
LocalPassSubsetReply ClarifyDomain(bool excluding,const LocalPassDropdown *dropdown) {
    auto response=Fail(Status::Ambiguous,excluding
        ? QStringLiteral("Which order names the excluded rows: the Passes list, capability matches, or just this selected subset?")
        : QStringLiteral("Do those numbers refer to the Passes list or the rows matching the requested capability?"));
    response.clarificationDomains={Domain::SetupOrder,Domain::CapabilityOrder};
    if (excluding) response.clarificationDomains.push_back(Domain::IncludedOrder);
    if (dropdown) {
        response.clarificationDomains.push_back(Domain::DropdownOrder);
        response.detail=excluding
            ? QStringLiteral("Which rows should be excluded: from the Passes list, the matches, this subset, or the dropdown?")
            : QStringLiteral("Which order gives those numbers: the Passes list, the matches, or the dropdown?");
    }
    return response;
}

struct DropdownView {
    std::vector<int> orderedRows;
    std::vector<int> dropdownOrdinalByRow;
    QByteArray token;
};
std::optional<DropdownView> CheckDropdown(const LocalPassSnapshot &snap,const LocalPassDropdown &menu) {
    if (!(snap.scope()==menu.scope) || snap.listToken()!=menu.setupListToken ||
        menu.orderedEntries.size()>snap.rows().size()) return {};
    DropdownView result;
    result.dropdownOrdinalByRow.resize(snap.rows().size());
    QByteArray data;
    QDataStream out(&data,QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    out << "forevertas/pass-dropdown/v1" << snap.listToken() << int(menu.orderedEntries.size());
    for (const auto &entry:menu.orderedEntries) {
        const auto row=entry.setupOrdinal;
        if (row<=0 || size_t(row)>snap.rows().size() ||
            result.dropdownOrdinalByRow[row-1] || snap.rows()[row-1].nativeTypeId!=entry.nativeTypeId) return {};
        result.orderedRows.push_back(row);
        result.dropdownOrdinalByRow[row-1]=int(result.orderedRows.size());
        out << row << entry.nativeTypeId;
    }
    result.token=Hash(data);
    return result;
}

} // namespace

bool LocalPassScope::operator==(const LocalPassScope &o) const {
    return tabId==o.tabId && tasId==o.tasId && mapKey==o.mapKey && runId==o.runId &&
        setupRevision==o.setupRevision && searchSerial==o.searchSerial && baseRevision==o.baseRevision;
}
bool LocalPassTarget::operator==(const LocalPassTarget &o) const {
    return setupOrdinal==o.setupOrdinal && nativeTypeId==o.nativeTypeId && label==o.label &&
           enabledBefore==o.enabledBefore && dropdownOrdinal==o.dropdownOrdinal;
}
bool PreparedLocalPassSubset::operator==(const PreparedLocalPassSubset &o) const {
    return scope==o.scope && setupListToken==o.setupListToken && dropdownToken==o.dropdownToken &&
           queryToken==o.queryToken && targets==o.targets &&
           matchedBeforeExclusions==o.matchedBeforeExclusions && excluded==o.excluded;
}

std::optional<LocalPassSnapshot> ReadLocalPassSnapshot(
        const LocalPassScope &scope,const QVariantList &orderedNativeRows) {
    if (!ScopeExists(scope) || orderedNativeRows.size()>kMaxPasses) return {};
    qsizetype budget=1024*1024;
    LocalPassSnapshot snapshot;
    snapshot.scope_=scope;
    for (const auto &item:orderedNativeRows) {
        if (item.typeId()!=QMetaType::QVariantMap || !SafeNativeVariant(item,0,budget)) return {};
        const auto row=item.toMap();
        const auto id=row.value(QStringLiteral("id"));
        const auto settings=row.value(QStringLiteral("settings"));
        const auto enabled=row.value(QStringLiteral("enabled"),true);
        if (id.typeId()!=QMetaType::QString || id.toString().isEmpty() || id.toString().size()>128 ||
            settings.typeId()!=QMetaType::QVariantMap || enabled.typeId()!=QMetaType::Bool) return {};
        LocalPassRow parsed{id.toString(),{},enabled.toBool()};
        const auto options=settings.toMap();
        for (auto i=options.cbegin();i!=options.cend();++i)
            parsed.settings.emplace(i.key().toStdString(),i.value().toString().toStdString());
        snapshot.rows_.push_back(std::move(parsed));
    }
    QByteArray data;
    QDataStream out(&data,QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    // Exact ordered native settings, flags, chain and remembered state.
    // Only the hash is returned, never the serialized private setup.
    out << "forevertas/observed-pass-list/v1" << orderedNativeRows;
    snapshot.listToken_=Hash(data);
    return snapshot;
}

LocalPassSubsetReply PlanLocalPassSubset(const LocalPassSnapshot &snap,const LocalPassSubsetQuery &q,
                                         const LocalPassDropdown *dropdown) {
    if (!ScopeExists(snap.scope()) || snap.listToken().isEmpty())
        return Fail(Status::Unavailable,QStringLiteral("There is no active native pass setup."));
    if (q.expected && !(*q.expected==snap.scope()))
        return Fail(Status::Stale,QStringLiteral("The tab, run, base or setup changed. Resolve the pass list again."));
    if ((q.capability && !Known(*q.capability)) || (q.allExplicit && q.include) ||
        q.exclude.size()>kMaxExclusions)
        return Fail(Status::Invalid,QStringLiteral("Use one explicit selection and supported input capability."));
    if (!q.allExplicit && !q.include)
        return Fail(Status::Ambiguous,QStringLiteral("Which passes? Name a directed range or explicitly say all matches."));
    if (q.include && (!Bounded(*q.include) || q.include->domain==Domain::IncludedOrder))
        return Fail(Status::Invalid,QStringLiteral("Use a bounded 1-based selection range with a defined order."));
    if (std::any_of(q.exclude.begin(),q.exclude.end(),[](const auto &range) { return !Bounded(range); }))
        return Fail(Status::Invalid,QStringLiteral("Use a valid 1-based excluded row or range."));
    const auto menu=dropdown?CheckDropdown(snap,*dropdown):std::nullopt;
    if (dropdown && !menu)
        return Fail(Status::Stale,QStringLiteral("That dropdown does not describe this precise setup. Open the list again."));
    if (q.include && q.include->domain==Domain::Unspecified) return ClarifyDomain(false,dropdown);
    if (std::any_of(q.exclude.begin(),q.exclude.end(),[](const auto &range) {
        return range.domain==Domain::Unspecified;
    })) return ClarifyDomain(true,dropdown);

    std::vector<int> setup(snap.rows().size()), matches;
    std::iota(setup.begin(),setup.end(),1);
    for (const int row:setup) {
        if (q.capability) {
            const auto &native=snap.rows()[row-1];
            const auto *r=FindModifier(native.nativeTypeId.toStdString());
            const auto match=r?r->accesses(native.settings,q.capability->channel,q.capability->access):std::nullopt;
            if (!match)
                return Fail(Status::Unavailable,QStringLiteral("Pass %1 has missing or invalid input-access metadata.").arg(row));
            if (!*match) continue;
        }
        matches.push_back(row);
    }
    std::vector<int> selected;
    const auto domain=[&](Domain kind)->const std::vector<int>* {
        switch (kind) {
        case Domain::SetupOrder: return &setup;
        case Domain::CapabilityOrder: return &matches;
        case Domain::DropdownOrder: return menu?&menu->orderedRows:nullptr;
        case Domain::IncludedOrder: return &selected;
        default: return nullptr;
        }
    };
    const auto select=[&](const auto &r)->std::optional<std::vector<int>> {
        const auto *order=domain(r.domain);
        if (!order || size_t(r.last)>order->size()) return {};
        return std::vector<int>(order->begin()+r.first-1,order->begin()+r.last);
    };
    const auto selectionError=[&](const auto &r) {
        if (r.domain==Domain::DropdownOrder && !menu)
            return Fail(Status::Unavailable,QStringLiteral("The actual ordered pass dropdown was not bound."));
        return Fail(Status::Missing,QStringLiteral("A requested row is outside that ordinal scope."));
    };
    if (q.include) {
        const auto include=select(*q.include);
        if (!include) return selectionError(*q.include);
        // Keep native setup order, even when a verified dropdown differs.
        // Include range and configured capability are an intersection.
        for (const int row:matches)
            if (std::find(include->begin(),include->end(),row)!=include->end()) selected.push_back(row);
    } else {
        selected=matches;
    }

    std::vector<bool> excluded(snap.rows().size(),false);
    for (const auto &restriction:q.exclude) {
        const auto rows=select(restriction);
        if (!rows) return selectionError(restriction);
        for (const int row:*rows) {
            if (!std::binary_search(selected.begin(),selected.end(),row))
                return Fail(Status::Invalid,QStringLiteral("Excluded setup row %1 is outside the selected set.").arg(row));
            excluded[row-1]=true;
        }
    }
    PreparedLocalPassSubset plan{snap.scope(),snap.listToken(),menu?menu->token:QByteArray{},
                                 IntentToken(q),{},int(selected.size()),0};
    for (const int row:selected) {
        if (excluded[row-1]) { ++plan.excluded; continue; }
        const auto &native=snap.rows()[row-1];
        const auto *r=FindModifier(native.nativeTypeId.toStdString());
        if (!r) return Fail(Status::Unavailable,QStringLiteral("One selected pass kind is not registered."));
        const auto place=menu?menu->dropdownOrdinalByRow[row-1]:0;
        plan.targets.push_back({row,native.nativeTypeId,QString::fromStdString(r->displayName),
                                native.enabled,place?std::optional<int>(place):std::nullopt});
    }
    if (plan.targets.empty()) return Fail(Status::Empty,QStringLiteral("No passes remain selected. Nothing is prepared."));
    return {Status::Prepared,QStringLiteral("Resolved exact pass rows. No changes were made."),{},std::move(plan)};
}

LocalPassSubsetReply RevalidateLocalPassSubset(
        const LocalPassSnapshot &snap,const LocalPassSubsetQuery &q,const PreparedLocalPassSubset &old,
        const LocalPassDropdown *dropdown) {
    if (!(old.scope==snap.scope()) || old.setupListToken!=snap.listToken())
        return Fail(Status::Stale,QStringLiteral("The original setup is no longer current."));
    auto reply=PlanLocalPassSubset(snap,q,dropdown);
    if (!reply.prepared || !(*reply.prepared==old))
        return Fail(Status::Stale,QStringLiteral("The original selector or exact prepared targets changed."));
    return reply;
}

} // namespace forevertas::app
