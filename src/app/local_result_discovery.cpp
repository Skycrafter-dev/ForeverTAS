#include "app/local_result_discovery.h"

#include "searches/algorithm_registry.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QIODevice>
#include <QMetaType>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace forevertas::app {
namespace {

constexpr qsizetype kHistoryBudget=256, kChoices=6;

std::optional<quint64> Count(const QVariant &value) {
    // Metadata stores exact attempt counts as decimal text; do not make a
    // double or negative value look like a different integer.
    if (!value.isValid() || value.isNull()) return {};
    const auto text=value.toString();
    if (text.isEmpty() || text.size()>20) return {};
    for (const auto c:text) if (c<u'0' || c>u'9') return {};
    bool okay=false;
    const auto result=text.toULongLong(&okay);
    return okay?std::optional<quint64>(result):std::nullopt;
}

std::optional<double> Number(const QVariant &v) {
    if (!v.isValid() || v.isNull()) return {};
    switch(v.typeId()) {
    case QMetaType::Double: case QMetaType::Float: case QMetaType::Int:
    case QMetaType::UInt: case QMetaType::LongLong: case QMetaType::ULongLong:
        break;
    default: return {}; // No coercion of missing, blank, bool, or a note into a score.
    }
    const auto n=v.toDouble();
    return std::isfinite(n)?std::optional<double>(n):std::nullopt;
}

bool ShortLabel(const QString &label) {
    if (label.isEmpty() || label.size()>84) return false;
    for (const auto c:label)
        if (!(c.isLetterOrNumber() || c==u' ' || c==u'(' || c==u')' ||
              c==u'-' || c==u'_' || c==u'%' || c==u'/'))
            return false;
    return true;
}

QByteArray ColumnContract(const QVariantList &columns) {
    if (columns.size()>128) return {};
    QByteArray descriptor;
    QDataStream out(&descriptor,QIODevice::WriteOnly);
    for (const auto &column:columns) {
        const auto v=column.toMap();
        if (v.isEmpty()) return {};
        // In particular, Scripted's tooltip carries the actual objective
        // text. Do not compare two unlike expressions simply because both
        // are called "Objective 1", and do not echo private script text.
        for (const auto *key : {"label","kind","better","objective","tooltip"}) {
            const auto part=v.value(QString::fromLatin1(key)).toString();
            if (part.size()>4096) return {};
            out << part;
        }
    }
    return QCryptographicHash::hash(descriptor,QCryptographicHash::Sha256);
}

std::optional<LocalResultPrimary> Primary(const QVariantMap &row) {
    const auto columns=row.value(QStringLiteral("columns")).toList();
    const auto metrics=row.value(QStringLiteral("metrics")).toList();
    if (columns.isEmpty() || metrics.isEmpty()) return {};
    const auto col=columns.front().toMap();
    const auto raw=Number(metrics.front());
    LocalResultPrimary r;
    r.label=col.value(QStringLiteral("label")).toString();
    r.kind=col.value(QStringLiteral("kind")).toString();
    r.columnContract=ColumnContract(columns);
    if (!raw || !ShortLabel(r.label)) return {};
    r.displayValue=*raw;
    if (r.kind==QLatin1String("speed")) {
        r.displayValue*=3.6;r.unit=QStringLiteral("km/h");
    } else if (r.kind==QLatin1String("finishTime")) {
        r.displayValue/=1e9;r.unit=QStringLiteral("s");
    } else if (r.kind==QLatin1String("time") || r.kind==QLatin1String("elapsed")) {
        r.displayValue/=1e3;r.unit=QStringLiteral("s");
    } else if (r.kind==QLatin1String("distance")) r.unit=QStringLiteral("m");
    else if (r.kind==QLatin1String("drift")) r.unit=QStringLiteral("mm");
    else if (r.kind!=QLatin1String("integer") && r.kind!=QLatin1String("number")) return {};
    if (!std::isfinite(r.displayValue)) return {};
    const auto better=col.value(QStringLiteral("better")).toString();
    if (better==QLatin1String("higher")) r.direction=LocalResultDirection::Higher;
    if (better==QLatin1String("lower")) r.direction=LocalResultDirection::Lower;
    std::optional<double> order=*raw;
    // The native table sorts a scripted metric column by its corresponding
    // objective score, not the differently presented metric underneath it.
    if (col.contains(QStringLiteral("objective"))) {
        const auto i=Count(col.value(QStringLiteral("objective")));
        const auto objectives=row.value(QStringLiteral("objectiveScores")).toList();
        if (!i || *i>=static_cast<quint64>(objectives.size()) || *i>=256u) return r;
        r.objectiveIndex=static_cast<int>(*i);
        order=Number(objectives.at(*r.objectiveIndex));
    }
    if (order && !r.columnContract.isEmpty() && r.direction!=LocalResultDirection::Unordered) {
        r.compareValid=true;
        r.comparisonValue=*order;
    }
    return r;
}

std::optional<LocalDiscoveredResult> Adapt(const QVariantMap &row,const QByteArray &session,
                                          int currentBase,bool liveSource) {
    const auto restart=Count(row.value(QStringLiteral("restart")));
    if (session.isEmpty() || !restart || row.isEmpty()) return {};
    const auto aborted=row.value(QStringLiteral("aborted"));
    if (aborted.typeId()!=QMetaType::Bool || aborted.toBool()) return {};
    LocalDiscoveredResult result;
    result.targetId=row.value(QStringLiteral("targetId")).toString();
    if (result.targetId.size()>128 || !FindEvaluationTarget(result.targetId.toStdString())) return {};
    const auto primary=Primary(row);
    if (!primary) return {};
    result.primary=*primary;
    const auto physical=row.value(QStringLiteral("running"));
    if (physical.isValid() && physical.typeId()!=QMetaType::Bool) return {};
    result.live=physical.toBool();
    result.savedInputDeclared=!row.value(QStringLiteral("inputFile")).toString().isEmpty();
    if (!liveSource && (result.live || !result.savedInputDeclared)) return {};
    result.approximateComparison=!row.value(QStringLiteral("approximate")).toMap().isEmpty();
    result.identity.provenance=liveSource?LocalResultProvenance::NativeRetained:LocalResultProvenance::SavedCompleted;
    result.identity.sessionToken=session;
    result.identity.restart=*restart;
    if (const auto n=Count(row.value(QStringLiteral("baseRevision"))); n && *n<=std::numeric_limits<int>::max()) {
        result.searchedBaseRevision=static_cast<int>(*n);
        result.fromOlderBase=*result.searchedBaseRevision!=currentBase;
    }
    result.attempts=Count(row.value(QStringLiteral("attemptsExact"),row.value(QStringLiteral("attempts"))));
    if (liveSource) {
        result.reportedImprovements=Count(row.value(QStringLiteral("improvements")));
        const auto winner=row.value(QStringLiteral("winnerSource")).toString();
        if (winner==QLatin1String("baseline")) result.nativeWinner=LocalResultWinner::Baseline;
        if (winner==QLatin1String("mutation")) result.nativeWinner=LocalResultWinner::Mutation;
    } else {
        const auto when=QDateTime::fromString(row.value(QStringLiteral("savedUtc")).toString(),Qt::ISODateWithMs);
        if (when.isValid()) result.observedSaveUtcMs=when.toMSecsSinceEpoch();
    }

    // Ordinary progress reports change attempts/time without replacing the
    // retained result. Keep an observation identity scoped to tracked best
    // metadata, not a purported proof of the particular input bytes.
    QByteArray material;
    QDataStream token(&material,QIODevice::WriteOnly);
    token << "forevertas/observed-result/v1" << session << *restart << result.targetId
          << result.primary.label << result.primary.kind << result.primary.columnContract << result.primary.displayValue
          << result.primary.compareValid << result.primary.comparisonValue
          << static_cast<int>(result.primary.direction)
          << result.primary.objectiveIndex.value_or(-1)
          << (result.searchedBaseRevision?*result.searchedBaseRevision:-1)
          << result.approximateComparison
          << (result.nativeWinner ? static_cast<int>(*result.nativeWinner) : -1)
          << (result.reportedImprovements?QString::number(*result.reportedImprovements):QString{})
          << (result.observedSaveUtcMs?QString::number(*result.observedSaveUtcMs):QString{});
    const auto score=Number(row.value(QStringLiteral("score")));
    const auto instant=Number(row.value(QStringLiteral("evaluationTimeMs")));
    token << score.has_value() << score.value_or(0.) << instant.has_value() << instant.value_or(0.);
    result.identity.rowToken=QCryptographicHash::hash(material,QCryptographicHash::Sha256);
    return result;
}

bool Comparable(const LocalDiscoveredResult &a,const LocalDiscoveredResult &b) {
    return a.targetId==b.targetId && a.searchedBaseRevision && a.searchedBaseRevision==b.searchedBaseRevision &&
           a.approximateComparison==b.approximateComparison &&
           a.primary.label==b.primary.label && a.primary.kind==b.primary.kind &&
           a.primary.direction==b.primary.direction && a.primary.objectiveIndex==b.primary.objectiveIndex &&
           a.primary.columnContract==b.primary.columnContract &&
           a.primary.compareValid && b.primary.compareValid;
}

bool ValidQuery(const LocalResultRequest &q) {
    if (q.historyBaseRevision && *q.historyBaseRevision<0) return false;
    if (q.scope==LocalResultScopeKind::CurrentJob)
        return q.selection==LocalResultSelection::CurrentRetained && !q.viewedPageOnly && !q.historyBaseRevision;
    if (q.scope!=LocalResultScopeKind::SelectedHistory || q.selection==LocalResultSelection::CurrentRetained)
        return false;
    return q.selection==LocalResultSelection::SelectedCompleted ||
           q.selection==LocalResultSelection::LatestCompleted ||
           q.selection==LocalResultSelection::BestDisplayedPrimary;
}

} // namespace

bool LocalResultOwnerTag::operator==(const LocalResultOwnerTag &o) const {
    return tasId==o.tasId && mapKey==o.mapKey && tabId==o.tabId && searchSerial==o.searchSerial;
}

bool LocalResultContext::operator==(const LocalResultContext &o) const {
    // Running → completed by itself doesn't change a bound identity, but
    // a new search, history selection, setup or replay does.
    return tabId==o.tabId && tasId==o.tasId && mapKey==o.mapKey && runId==o.runId &&
           setupRevision==o.setupRevision && searchSerial==o.searchSerial && baseRevision==o.baseRevision &&
           currentJobToken==o.currentJobToken && historySessionToken==o.historySessionToken &&
           currentOwner==o.currentOwner && historyOwner==o.historyOwner;
}
bool LocalResultRef::operator==(const LocalResultRef &o) const {
    return provenance==o.provenance && sessionToken==o.sessionToken && restart==o.restart && rowToken==o.rowToken;
}

LocalResultSnapshot ReadLocalCachedResults(const LocalResultContext &context,const QVariantMap &liveRow,
        const QVariantList &historyRows,qint64 selectedCycleRestart,bool older,bool newer) {
    LocalResultSnapshot result;
    result.context=context;
    const auto sameTas=[&](const LocalResultOwnerTag &owner) {
        return !owner.tasId.isEmpty() && !owner.mapKey.isEmpty() &&
               owner.tasId==context.tasId && owner.mapKey==context.mapKey;
    };
    const bool liveOwner=sameTas(context.currentOwner) && context.currentOwner.tabId==context.tabId &&
                         context.currentOwner.searchSerial==context.searchSerial;
    if (liveOwner) {
        result.retained=Adapt(liveRow,context.currentJobToken,context.baseRevision,true);
        result.retainedIncomplete=!liveRow.isEmpty() && !result.retained.has_value();
    } else result.retainedOwnerUnknown=!liveRow.isEmpty();
    const bool historyOwner=sameTas(context.historyOwner);
    result.historyOwnerUnknown=!historyOwner && (!historyRows.isEmpty() || !context.historySessionToken.isEmpty());
    result.historyHasOlder=older;
    result.historyHasNewer=newer;
    result.historyTruncated=historyRows.size()>kHistoryBudget;
    if (selectedCycleRestart>=0)
        result.selectedCycleRestart=static_cast<quint64>(selectedCycleRestart);
    const auto stop=std::min(kHistoryBudget,historyRows.size());
    for (qsizetype i=0;historyOwner && i<stop;++i)
        if (auto row=Adapt(historyRows.at(i).toMap(),context.historySessionToken,context.baseRevision,false))
            result.completed.push_back(std::move(*row));
    return result;
}

LocalResultReply DiscoverLocalResult(const LocalResultSnapshot &snapshot,const LocalResultRequest &query) {
    LocalResultReply out;
    out.context=snapshot.context;
    const auto reply=[&](LocalResultStatus status,const QString &why) {
        out.status=status;
        out.message=why;
        return out;
    };
    const auto one=[&](const LocalDiscoveredResult &result,const QString &why) {
        if (query.exactResult && !(*query.exactResult==result.identity))
            return reply(LocalResultStatus::Stale,QStringLiteral("The observed result changed. Ask about it again."));
        out.result=result;
        return reply(LocalResultStatus::Ok,why);
    };
    const auto choose=[&](const std::vector<const LocalDiscoveredResult*> &choices,const QString &why) {
        out.choiceCount=static_cast<qsizetype>(choices.size());
        for (const auto *row:choices) {
            if (out.choices.size()>=static_cast<std::size_t>(kChoices)) break;
            out.choices.push_back(*row);
        }
        return reply(LocalResultStatus::Ambiguous,why);
    };
    if (snapshot.context.tabId.isEmpty() || snapshot.context.tasId.isEmpty())
        return reply(LocalResultStatus::Unavailable,QStringLiteral("There is no active TAS context to inspect."));
    if (query.expected && !(*query.expected==snapshot.context))
        return reply(LocalResultStatus::Stale,QStringLiteral("The tab, run, base, setup or search selection has changed."));
    if (!ValidQuery(query))
        return reply(LocalResultStatus::Invalid,QStringLiteral("Choose either the current job or a specific history question."));

    if (query.scope==LocalResultScopeKind::CurrentJob) {
        if (snapshot.retainedOwnerUnknown)
            return reply(LocalResultStatus::Unavailable,QStringLiteral("The cached result cannot be bound to this exact TAS and job."));
        if (snapshot.retainedIncomplete)
            return reply(query.exactResult ? LocalResultStatus::Stale : LocalResultStatus::Incomplete,
                         QStringLiteral("The current job's retained row is incomplete."));
        if (!snapshot.retained)
            return reply(query.exactResult?LocalResultStatus::Stale:LocalResultStatus::Missing,
                         QStringLiteral("This job has not reported a retained result."));
        return one(*snapshot.retained,
                   QStringLiteral("Current job's native retained result, which may still be its starting run."));
    }
    if (snapshot.historyOwnerUnknown)
        return reply(LocalResultStatus::Unavailable,QStringLiteral("The selected history cannot be bound to this TAS and map."));
    if (snapshot.context.historySessionToken.isEmpty())
        return reply(LocalResultStatus::Missing,QStringLiteral("No history session is selected."));

    // Never call a current page complete when the table says it has more.
    if (!query.viewedPageOnly && (snapshot.historyTruncated ||
        (query.selection==LocalResultSelection::BestDisplayedPrimary &&
         (snapshot.historyHasNewer || snapshot.historyHasOlder)) ||
        (query.selection==LocalResultSelection::LatestCompleted && snapshot.historyHasNewer)))
        return reply(LocalResultStatus::Incomplete,
                     QStringLiteral("This cached page is not enough to answer for the whole session. Choose this page or the relevant history page."));

    std::vector<const LocalDiscoveredResult*> eligible;
    for (const auto &row:snapshot.completed) {
        if (query.historyBaseRevision && row.searchedBaseRevision!=query.historyBaseRevision) continue;
        if (query.selection==LocalResultSelection::SelectedCompleted &&
            row.identity.restart!=snapshot.selectedCycleRestart) continue;
        eligible.push_back(&row);
    }
    if (eligible.empty()) {
        if (!query.viewedPageOnly && query.selection==LocalResultSelection::LatestCompleted && snapshot.historyHasOlder)
            return reply(LocalResultStatus::Incomplete,QStringLiteral("No completed result here; earlier cached pages aren't present."));
        return reply(query.exactResult?LocalResultStatus::Stale:LocalResultStatus::Missing,
                     QStringLiteral("No eligible saved, completed result is available in this scope."));
    }
    if (query.selection==LocalResultSelection::SelectedCompleted) {
        if (eligible.size()!=1) return choose(eligible,QStringLiteral("More than one row claims the selected restart."));
        return one(*eligible.front(),QStringLiteral("Selected completed history result."));
    }
    if (query.selection==LocalResultSelection::LatestCompleted) {
        const auto latest=(*std::max_element(eligible.begin(),eligible.end(),[](auto *a,auto *b) {
            return a->identity.restart < b->identity.restart;
        }))->identity.restart;
        eligible.erase(std::remove_if(eligible.begin(),eligible.end(),[&](auto *p){return p->identity.restart!=latest;}),eligible.end());
        if (eligible.size()!=1) return choose(eligible,QStringLiteral("More than one completed row claims the latest restart."));
        return one(*eligible.front(),query.viewedPageOnly?QStringLiteral("Latest completed result on the viewed page."):
                  QStringLiteral("Latest completed result in the selected session."));
    }

    if (!eligible.front()->primary.compareValid)
        return reply(LocalResultStatus::Unavailable,
                     QStringLiteral("This target has no usable recorded primary ordering."));
    for (const auto *candidate:eligible) {
        if (!Comparable(*eligible.front(),*candidate))
            return choose(eligible,QStringLiteral("These rows have different or unknown target, base or score conventions. Choose a comparable base or one result."));
    }
    const bool higher=eligible.front()->primary.direction==LocalResultDirection::Higher;
    const auto *best=eligible.front();
    for (const auto *row:eligible) {
        const double a=row->primary.comparisonValue,b=best->primary.comparisonValue;
        if (higher?a>b:a<b) best=row;
    }
    eligible.erase(std::remove_if(eligible.begin(),eligible.end(),[&](auto *p) {
        return p->primary.comparisonValue!=best->primary.comparisonValue;
    }),eligible.end());
    if (eligible.size()>1)
        return choose(eligible,QStringLiteral("More than one eligible result has the same displayed primary ranking. Choose a restart."));
    return one(*eligible.front(),query.viewedPageOnly?QStringLiteral("Best displayed primary result on this page, not a whole-history or multi-objective winner."):
               QStringLiteral("Best displayed primary result in this session, not a multi-objective winner."));
}

} // namespace forevertas::app
