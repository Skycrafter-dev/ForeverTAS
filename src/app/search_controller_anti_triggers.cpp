// The Conditions panel's two parts, both kept in the one condition script
// (conditions/anti_trigger_rules.h): the rules' text and the anti-triggers.
#include "app/search_controller.h"

#include "conditions/anti_trigger_rules.h"
#include "conditions/condition_program.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <utility>

namespace forevertas::app {
namespace {

constexpr qsizetype kMaximumScriptBytes = 16384;

struct NamedTrigger {
    QString kind;
    int index = -1;
    QString id;
    QString name;
};

// The boxes and shapes: a car pose has no inside to stay out of.
QList<NamedTrigger> NamedTriggers(const QVariantList &boxes, const QVariantList &shapes) {
    QList<NamedTrigger> found;
    const auto add = [&found](const QString &kind, const QVariantList &items) {
        for (qsizetype index = 0; index < items.size(); ++index) {
            const QVariantMap item = items.at(index).toMap();
            found.push_back({kind, static_cast<int>(index), item.value(QStringLiteral("id")).toString(),
                             item.value(QStringLiteral("name")).toString()});
        }
    };
    add(QStringLiteral("box"), boxes);
    add(QStringLiteral("shape"), shapes);
    return found;
}

QList<NamedTrigger> Called(const QList<NamedTrigger> &triggers, const std::string &name) {
    QList<NamedTrigger> found;
    std::copy_if(triggers.begin(), triggers.end(), std::back_inserter(found), [&name](const NamedTrigger &trigger) {
        return SameConditionTriggerName(trigger.name.toStdString(), name);
    });
    return found;
}

ConditionScriptParts Parts(const QString &script) { return SplitConditionScript(script.toStdString()); }
QString Script(const ConditionScriptParts &parts) { return QString::fromStdString(JoinConditionScript(parts)); }

// Where an anti-trigger that lasts to the search's end ends.
std::optional<std::int64_t> SearchEnd(const QString &horizonMs) {
    const auto horizon = ParseSignedDecimal(horizonMs.toStdString());
    if (!horizon || *horizon < kSearchTickDurationMs || *horizon > kMaximumSimulationHorizonMs) return {};
    return *horizon - *horizon % kSearchTickDurationMs;
}

}  // namespace

QString SearchController::conditionRules() const {
    return QString::fromStdString(Parts(conditionScript_).rules);
}

void SearchController::setConditionRules(const QString &value) {
    auto parts = Parts(conditionScript_);
    // (a whole script pasted into the rules brings its anti-triggers along)
    auto given = Parts(value);
    parts.rules = std::move(given.rules);
    for (const AntiTriggerRule &rule : given.antiTriggers)
        if (std::find(parts.antiTriggers.begin(), parts.antiTriggers.end(), rule) == parts.antiTriggers.end())
            parts.antiTriggers.push_back(rule);
    setConditionScript(Script(parts));
}

QVariantList SearchController::antiTriggers() const {
    const auto parts = Parts(conditionScript_);
    if (parts.antiTriggers.empty()) return {};
    const auto known = NamedTriggers(cuboidTargets_.targets(), customVolumeTargets_.targets());
    const ConditionTriggers triggers = conditionTriggers();
    QVariantList rows;
    for (const AntiTriggerRule &rule : parts.antiTriggers) {
        const QString name = QString::fromStdString(rule.trigger);
        const auto called = Called(known, rule.trigger);
        QString problem;
        if (called.isEmpty()) {
            problem = tr("This map has no box or shape called %1. Choose another one, or remove this line.").arg(name);
        } else if (called.size() > 1) {
            problem = tr("More than one trigger is called %1. Rename one in the Triggers panel.").arg(name);
        } else {
            const std::string condition = AntiTriggerCondition(rule);
            const auto compiled = CompileConditionScript(condition, {}, triggers);
            if (compiled.error) {
                problem = QString::fromStdString(
                        ConditionErrorInPanel(WriteAntiTriggerRule(rule), *compiled.error));
            }
        }
        rows.append(QVariantMap{
                {QStringLiteral("name"), called.isEmpty() ? name : called.front().name},
                {QStringLiteral("kind"), called.isEmpty() ? QString() : called.front().kind},
                {QStringLiteral("index"), called.isEmpty() ? -1 : called.front().index},
                {QStringLiteral("enabled"), rule.enabled},
                {QStringLiteral("minTimeMs"), QString::number(rule.fromMs)},
                {QStringLiteral("maxTimeMs"), QString::number(rule.toMs)},
                {QStringLiteral("maxTimeMode"), rule.toSearchEnd ? QStringLiteral("horizon") : QStringLiteral("fixed")},
                {QStringLiteral("problem"), problem}});
    }
    return rows;
}

// The script with that rule in row `row` (or added, -1); nothing, with why in
// `problem`, when it can't be.
std::optional<QString> SearchController::stageAntiTrigger(int row, AntiTriggerRule rule, QString &problem) const {
    problem.clear();
    const auto fail = [&problem](const QString &message) -> std::optional<QString> {
        problem = message;
        return {};
    };
    if (running() || evaluatingBase() || shuttingDown_)
        return fail(tr("Stop the search before changing its conditions."));
    const auto end = SearchEnd(simulationHorizonMs_);
    if (rule.toSearchEnd) rule.toMs = std::max(rule.fromMs, end.value_or(rule.toMs));
    if (!end || rule.fromMs < 0 || rule.fromMs > rule.toMs || rule.toMs < kSearchTickDurationMs ||
        rule.toMs > *end || rule.fromMs % kSearchTickDurationMs != 0 || rule.toMs % kSearchTickDurationMs != 0)
        return fail(tr("Choose a start and an end on whole race ticks (0.01 s), the start first and the end "
                       "no later than the search's end."));
    if (QString::fromStdString(rule.trigger).trimmed().isEmpty() ||
        rule.trigger.find_first_of("\r\n") != std::string::npos)
        return fail(tr("Give this trigger a one-line name first."));
    const std::string condition = AntiTriggerCondition(rule);
    const auto compiled = CompileConditionScript(condition, {}, conditionTriggers());
    // (one whose trigger is gone can still be switched off, or given another window)
    const auto known = NamedTriggers(cuboidTargets_.targets(), customVolumeTargets_.targets());
    if (compiled.error && !(row >= 0 && Called(known, rule.trigger).isEmpty()))
        return fail(QString::fromStdString(ConditionErrorInPanel(WriteAntiTriggerRule(rule), *compiled.error)));

    auto parts = Parts(conditionScript_);
    if (row >= static_cast<int>(parts.antiTriggers.size())) return fail(tr("The anti-triggers changed. Try again."));
    for (std::size_t other = 0; other < parts.antiTriggers.size(); ++other) {
        if (static_cast<int>(other) == row || AntiTriggerCondition(parts.antiTriggers[other]) != condition) continue;
        if (row < 0 && !parts.antiTriggers[other].enabled) {
            parts.antiTriggers[other].enabled = true;  // (it was only switched off)
            return Script(parts);
        }
        return fail(tr("%1 is already an anti-trigger with this time window.").arg(QString::fromStdString(rule.trigger)));
    }
    if (row < 0) parts.antiTriggers.push_back(std::move(rule));
    else parts.antiTriggers[static_cast<std::size_t>(row)] = std::move(rule);
    const QString script = Script(parts);
    if (script.toUtf8().size() > kMaximumScriptBytes)
        return fail(tr("The conditions are too long: shorten the rules, or remove an anti-trigger, first."));
    return script;
}

std::optional<QString> SearchController::stageAntiTriggerRule(int boxIndex, const QString &fromMs,
                                                             const QString &toMs, QString &problem) const {
    const auto boxes = cuboidTargets_.targets();
    if (boxIndex < 0 || boxIndex >= boxes.size()) {
        problem = tr("Choose a box first.");
        return {};
    }
    AntiTriggerRule rule;
    rule.trigger = boxes.at(boxIndex).toMap().value(QStringLiteral("name")).toString().toStdString();
    rule.fromMs = ParseSignedDecimal(fromMs.toStdString()).value_or(-1);
    rule.toMs = ParseSignedDecimal(toMs.toStdString()).value_or(-1);
    return stageAntiTrigger(-1, std::move(rule), problem);
}

QString SearchController::changeAntiTrigger(int row, const AntiTriggerRule &rule) {
    QString problem;
    const auto script = stageAntiTrigger(row, rule, problem);
    if (script) setConditionScript(*script);
    return problem;
}

std::optional<AntiTriggerRule> SearchController::antiTriggerAt(int row) const {
    auto parts = Parts(conditionScript_);
    if (row < 0 || row >= static_cast<int>(parts.antiTriggers.size())) return {};
    return std::move(parts.antiTriggers[static_cast<std::size_t>(row)]);
}

QString SearchController::addAntiTrigger(const QString &kind, int index) {
    AntiTriggerRule rule;
    rule.toSearchEnd = true;
    return changeAntiTriggerTo(-1, std::move(rule), kind, index);
}

QString SearchController::setAntiTriggerTrigger(int row, const QString &kind, int index) {
    auto rule = antiTriggerAt(row);
    if (!rule) return tr("The anti-triggers changed. Try again.");
    return changeAntiTriggerTo(row, std::move(*rule), kind, index);
}

QString SearchController::changeAntiTriggerTo(int row, AntiTriggerRule rule, const QString &kind, int index) {
    const auto known = NamedTriggers(cuboidTargets_.targets(), customVolumeTargets_.targets());
    const auto found = std::find_if(known.begin(), known.end(), [&kind, index](const NamedTrigger &trigger) {
        return trigger.kind == kind && trigger.index == index;
    });
    if (found == known.end()) return tr("Choose one of the map's boxes or shapes.");
    rule.trigger = found->name.toStdString();
    return changeAntiTrigger(row, rule);
}

QString SearchController::setAntiTriggerWindow(int row, const QString &fromMs, const QString &toMs, bool toSearchEnd) {
    auto rule = antiTriggerAt(row);
    if (!rule) return tr("The anti-triggers changed. Try again.");
    rule->fromMs = ParseSignedDecimal(fromMs.toStdString()).value_or(-1);
    rule->toMs = ParseSignedDecimal(toMs.toStdString()).value_or(-1);
    rule->toSearchEnd = toSearchEnd;
    return changeAntiTrigger(row, *rule);
}

bool SearchController::setAntiTriggerEnabled(int row, bool enabled) {
    if (running() || evaluatingBase() || shuttingDown_) return false;
    auto parts = Parts(conditionScript_);
    if (row < 0 || row >= static_cast<int>(parts.antiTriggers.size())) return false;
    parts.antiTriggers[static_cast<std::size_t>(row)].enabled = enabled;
    setConditionScript(Script(parts));
    return true;
}

bool SearchController::removeAntiTrigger(int row) {
    if (running() || evaluatingBase() || shuttingDown_) return false;
    auto parts = Parts(conditionScript_);
    if (row < 0 || row >= static_cast<int>(parts.antiTriggers.size())) return false;
    parts.antiTriggers.erase(parts.antiTriggers.begin() + row);
    setConditionScript(Script(parts));
    return true;
}

// The anti-triggers that last to the search's end, ended there.
QString SearchController::withSearchEnd(const QString &script) const {
    const auto end = SearchEnd(simulationHorizonMs_);
    auto parts = Parts(script);
    bool changed = false;
    for (AntiTriggerRule &rule : parts.antiTriggers) {
        if (!rule.toSearchEnd || !end) continue;
        const std::int64_t last = std::max(rule.fromMs, *end);
        changed |= last != rule.toMs;
        rule.toMs = last;
    }
    return changed ? Script(parts) : script;
}

// An anti-trigger names its box or shape as every condition does. Its text is
// not shown, so a new name given to that trigger is written into it here.
void SearchController::followAntiTriggerNames(bool renamed) {
    if (antiTriggerMap_ != triggersMapKey_) return;  // (useMapTriggers is at it)
    auto parts = Parts(conditionScript_);
    if (parts.antiTriggers.empty()) return;
    const auto known = NamedTriggers(cuboidTargets_.targets(), customVolumeTargets_.targets());
    bool changed = false;
    for (AntiTriggerRule &rule : parts.antiTriggers) {
        const QString name = QString::fromStdString(rule.trigger);
        const auto called = Called(known, rule.trigger);
        if (!called.isEmpty()) {
            if (called.size() == 1) antiTriggerIds_.insert(name, called.front().id);
            continue;
        }
        const QString id = antiTriggerIds_.value(name);
        const auto same = std::find_if(known.begin(), known.end(),
                                       [&id](const NamedTrigger &trigger) { return !id.isEmpty() && trigger.id == id; });
        if (!renamed || same == known.end()) continue;
        rule.trigger = same->name.toStdString();
        antiTriggerIds_.insert(same->name, id);
        changed = true;
    }
    if (changed) setConditionScript(Script(parts));
}

}  // namespace forevertas::app
