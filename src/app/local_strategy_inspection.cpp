#include "app/local_strategy_inspection.h"

#include "app/local_option_discovery.h"
#include "app/tab_manager.h"
#include "app/tab_session.h"
#include "searches/option_settings_utils.h"

#include <algorithm>

#include <QStringList>
#include <QThread>

namespace forevertas::app {
namespace {

QVariantMap Receipt(const char *state, const QString &brief, const QString &message, const QVariantMap &data = {}) {
    return {{QStringLiteral("status"), QString::fromLatin1(state)}, {QStringLiteral("brief"), brief},
            {QStringLiteral("message"), message}, {QStringLiteral("data"), data}};
}

// Do not turn the model into a generic read API. Only describe registered,
// non-opaque native settings whose scalar representation we understand.
QString DisplayValue(const LocalOptionValue &field) {
    if (!field.configured || !field.nativeDefault || field.kind == LocalOptionValueKind::Opaque) return {};
    const auto &stored = *field.configured;
    const auto &fallback = *field.nativeDefault;
    const auto key = field.key;
    if (const auto configured = ParseBoolean(stored.toStdString()); field.configuredBool.has_value() ||
            fallback == QLatin1String("true") || fallback == QLatin1String("false"))
        return !configured ? QString() : *configured ? QStringLiteral("On") : QStringLiteral("Off");

    if (ParseUnsignedDecimal32(fallback.toStdString())) {
        const auto value = ParseUnsignedDecimal32(stored.toStdString());
        if (!value) return {};
        if (field.kind == LocalOptionValueKind::SecondDuration)
            return QStringLiteral("%1 s").arg(*value);
        return QString::number(*value);
    }
    if ((key == QLatin1String("unbranchedSegments") &&
                (stored == QLatin1String("keep") || stored == QLatin1String("draw"))) ||
        (key == QLatin1String("branchedSegmentDistribution") &&
                (stored == QLatin1String("uniform") || stored == QLatin1String("geometric"))) ||
        (key == QLatin1String("segmentChoice") &&
                (stored == QLatin1String("random") || stored == QLatin1String("late") ||
                 stored == QLatin1String("bandit"))))
        return stored;
    return {};
}

}  // namespace

QVariantMap InspectLocalStrategySettings(const TabManager &tabs, const LocalOptionScope &expected,
                                         quint64 expectedSearchSerial) {
    const auto unavailable = [] {
        return Receipt("blocked", QStringLiteral("No selected strategy"), QStringLiteral("No active strategy to inspect."));
    };
    if (QThread::currentThread() != tabs.thread()) return unavailable();
    const auto *const tab = tabs.current();
    if (!tab || !tab->controller()) return unavailable();
    const auto stale = [] {
        return Receipt("stale", QStringLiteral("Context changed"), QStringLiteral("The selected setup changed. Ask again."));
    };
    if (tab->controller()->searchSerial() != expectedSearchSerial) return stale();

    // Read and project synchronously on the owner thread. No deferred result,
    // model mutation, new simulation, render or file access.
    const auto snapshot = ReadActiveLocalOptionSnapshot(tabs);
    if (!snapshot) return unavailable();
    LocalOptionQuery query;
    query.owner = LocalOptionOwner::Strategy;
    query.expected = expected;
    const auto reply = DiscoverLocalOptions(*snapshot, query);
    if (reply.status == LocalOptionStatus::Stale) return stale();
    if (reply.status != LocalOptionStatus::Ok || !reply.owner) return unavailable();

    const auto owner = reply.owner->label;
    const bool running = reply.context.searchRunning;
    QStringList details{running ? QStringLiteral("Selected setup, not the running job · %1").arg(owner)
                                : QStringLiteral("Selected setup · %1").arg(owner)};
    QString concise;
    QString buildOnBest;
    QVariantList settings;
    const bool building = std::any_of(reply.fields.begin(), reply.fields.end(), [](const auto &field) {
        return field.key == QLatin1String("autoPromoteBest") && DisplayValue(field).toLower() == QLatin1String("on");
    });
    for (const auto &field : reply.fields) {
        // (as in the form: only with Build on each new best)
        if (field.key == QLatin1String("collectAttempts") && !building) continue;
        const auto label = field.label.isEmpty() ? field.key : field.label;
        const auto value = DisplayValue(field);
        if (value.isEmpty()) {
            details.append(QStringLiteral("%1: %2").arg(label, field.configuredPresent
                        ? QStringLiteral("not shown") : QStringLiteral("not configured")));
        } else {
            details.append(QStringLiteral("%1: %2").arg(label, value));
            if (field.key == QLatin1String("segmentCount"))
                concise = QStringLiteral("%1 segments").arg(value);
            if (field.key == QLatin1String("autoPromoteBest")) buildOnBest = value.toLower();
        }
        settings.append(QVariantMap{{QStringLiteral("key"), field.key}, {QStringLiteral("label"), label},
                                    {QStringLiteral("value"), value}});
    }
    if (concise.isEmpty() && !buildOnBest.isEmpty())
        concise = QStringLiteral("Build on best %1").arg(buildOnBest);
    const auto remaining = settings.size() - (concise.isEmpty() ? 0 : 1);
    QString brief = (running ? QStringLiteral("Setup: ") : QString()) + owner;
    if (!concise.isEmpty()) brief += QStringLiteral(" · ") + concise;
    if (concise.isEmpty())
        brief += QStringLiteral(" · See settings");
    else if (remaining > 0)
        brief += QStringLiteral(" · %1 more").arg(remaining);
    return Receipt("ok", brief, details.join(u'\n'),
                   {{QStringLiteral("scope"), QStringLiteral("selected-setup")},
                    {QStringLiteral("strategy_id"), reply.owner->id},
                    {QStringLiteral("strategy"), owner},
                    {QStringLiteral("search_running"), running},
                    {QStringLiteral("settings"), settings}});
}

}  // namespace forevertas::app
