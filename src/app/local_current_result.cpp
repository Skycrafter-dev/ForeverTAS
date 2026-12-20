#include "app/local_current_result.h"

#include "app/local_result_discovery.h"
#include "app/tab_manager.h"
#include "app/tab_session.h"
#include "searches/algorithm_registry.h"

#include <QThread>

namespace forevertas::app {
namespace {

QVariantMap Receipt(const char *state, const QString &brief, const QString &message, const QVariantMap &data = {}) {
    return {{QStringLiteral("status"), QString::fromLatin1(state)}, {QStringLiteral("brief"), brief},
            {QStringLiteral("message"), message}, {QStringLiteral("data"), data}};
}

QVariantMap Blocked(const QString &brief) { return Receipt("blocked", brief, brief); }

QVariantMap ContextChanged() {
    return Receipt("stale", QStringLiteral("Search context changed"), QStringLiteral("The selected search or tab changed. Ask again."));
}

bool Matches(const LocalResultContext &current, const LocalCurrentResultScope &bound) {
    return current.tabId == bound.tabId && current.tasId == bound.tasId && current.mapKey == bound.mapKey &&
           current.runId == bound.runId && current.setupRevision == bound.setupRevision &&
           current.searchSerial == bound.searchSerial && current.baseRevision == bound.baseRevision;
}

QString FinishText(double seconds) {
    QString text = QString::number(seconds, 'f', 9);
    const auto decimal = text.indexOf(u'.');
    while (decimal != -1 && text.size() > decimal + 4 && text.endsWith(u'0')) text.chop(1);
    return text;
}

}  // namespace

QVariantMap DescribeLocalCurrentResult(const LocalResultSnapshot &snapshot, const LocalCurrentResultScope &bound) {
    const auto &context = snapshot.context;
    if (!Matches(context, bound)) return ContextChanged();
    if (!context.searchSerial) return Blocked(QStringLiteral("No search result in this tab"));
    LocalResultRequest query;
    query.scope = LocalResultScopeKind::CurrentJob;
    query.selection = LocalResultSelection::CurrentRetained;
    const auto reply = DiscoverLocalResult(snapshot, query);
    if (reply.status == LocalResultStatus::Missing)
        return Blocked(context.running ? QStringLiteral("No result yet") : QStringLiteral("No retained result"));
    if (reply.status == LocalResultStatus::Stale) return ContextChanged();
    if (reply.status != LocalResultStatus::Ok || !reply.result)
        return Blocked(QStringLiteral("No verified current result"));
    const auto &row = *reply.result;
    if (row.identity.provenance != LocalResultProvenance::NativeRetained ||
        !row.nativeWinner || !row.searchedBaseRevision || !row.primary.compareValid ||
        row.live != context.running)
        return Blocked(QStringLiteral("No verified current result"));
    // The engine also publishes the baseline as it is being evaluated, so
    // a score at iteration zero can be only a prefix of that baseline.
    // Wait for a mutation iteration before describing the retained row.
    // Iterations do not determine the winner's provenance.
    if (!row.attempts || !*row.attempts)
        return Blocked(QStringLiteral("No post-baseline result yet"));

    const bool scripted = row.targetId == QLatin1String(kScriptedTargetEvaluationId);
    // The table's displayed metric may not be the objective used by the
    // search. Describe only the first recorded objective in that case, not
    // a private script label, reranking, or a claim about a secondary metric.
    if (scripted && (row.primary.objectiveIndex != 0 || row.primary.direction != LocalResultDirection::Higher))
        return Blocked(QStringLiteral("The script's first score is not available"));
    if (!scripted && row.primary.objectiveIndex.has_value())
        return Blocked(QStringLiteral("The result's ordering is not available"));
    if (row.targetId == QLatin1String(kDistanceTargetEvaluationId))
        return Blocked(QStringLiteral("This target uses a compound result"));

    const bool baseline = row.nativeWinner == LocalResultWinner::Baseline;
    const double value = scripted ? row.primary.comparisonValue : row.primary.displayValue;
    const auto unit = scripted ? QString() : row.primary.unit;
    const auto name = scripted ? QStringLiteral("Objective 1 score") : row.primary.label;
    const auto number = row.primary.kind == QLatin1String("finishTime") ? FinishText(value) :
                        row.primary.kind == QLatin1String("speed") ? QString::number(value, 'f', 2) :
                        QString::number(value, 'g', 8);
    const auto shown = number + (unit.isEmpty() ? QString() : u' ' + unit);
    QString prefix = context.stopping ? QStringLiteral("Stopping") :
            context.running ? QStringLiteral("Live") : QStringLiteral("Last retained");
    if (baseline) prefix += QStringLiteral(" base");
    if (row.approximateComparison) prefix += QStringLiteral(" (approx.)");
    if (row.fromOlderBase) prefix += QStringLiteral(" · older base");
    const auto brief = QStringLiteral("%1 · %2 %3").arg(prefix, name, shown);
    QString details = brief;
    details += baseline ? QStringLiteral("\nThe retained winner is this restart’s evaluated base.")
                        : QStringLiteral("\nThe best retained by this job, not a result selected in History.");
    if (row.fromOlderBase)
        details += QStringLiteral(" Search ran from base r%1; the current base is r%2.")
                    .arg(*row.searchedBaseRevision).arg(context.baseRevision);
    if (scripted) details += QStringLiteral("\nFirst native objective score; other objectives may also rank the result.");
    return Receipt("ok",brief, details,
                   {{QStringLiteral("scope"), QStringLiteral("current-job")},
                    {QStringLiteral("phase"), context.stopping ? QStringLiteral("stopping")
                         : context.running ? QStringLiteral("live") : QStringLiteral("last-retained")},
                    {QStringLiteral("winner"), baseline ? QStringLiteral("baseline") : QStringLiteral("mutation")},
                    {QStringLiteral("target"), row.targetId}, {QStringLiteral("metric"),name},
                    {QStringLiteral("value"),value}, {QStringLiteral("unit"),unit},
                    {QStringLiteral("direction"),row.primary.direction == LocalResultDirection::Lower
                          ? QStringLiteral("lower") : QStringLiteral("higher")},
                    {QStringLiteral("approximate"), row.approximateComparison}});
}

QVariantMap InspectLocalCurrentResult(const TabManager &tabs, const LocalCurrentResultScope &bound) {
    if (QThread::currentThread() != tabs.thread()) return Blocked(QStringLiteral("No selected search"));
    const auto snapshot = ReadActiveLocalCurrentResult(tabs);
    if (!snapshot) return Blocked(QStringLiteral("No selected search"));
    if (!Matches(snapshot->context,bound)) return ContextChanged();
    const auto *const tab = tabs.current();
    if (!tab->controller()->failureDiagnostic().isEmpty())
        return Blocked(QStringLiteral("The last search failed"));
    return DescribeLocalCurrentResult(*snapshot,bound);
}

}  // namespace forevertas::app
