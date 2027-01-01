#include "app/local_feature_setup.h"

#include "app/app_preferences.h"
#include "app/dock_layout.h"
#include "app/script_bank.h"
#include "app/search_controller.h"
#include "conditions/condition_program.h"
#include "evaluators/built_in_targets.h"
#include "evaluators/scripted_target_evaluator.h"
#include "searches/algorithm_registry.h"
#include "searches/option_settings_utils.h"
#include "input_timeline_time.h"
#include "viewer/race_viewer_controller.h"

#include <QLocale>
#include <QRegularExpression>
#include <cmath>
#include <utility>

namespace forevertas::app {
namespace {
using F = LocalFeatureSetup;
using S = LocalFeatureEdit::Scope;
const auto kPassRows = QStringLiteral("composition/modifiers");
const auto kConditions = QStringLiteral("search/conditionScript");
const auto kSelection = QStringLiteral("selection/evaluationTarget");
constexpr int kMillisecondsLimit = 36000000;

OptionSettings Options(const QVariantMap &values) {
    OptionSettings out;
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        out.emplace(it.key().toStdString(), it.value().toString().toStdString());
    return out;
}

QString StoreTargetPrefix(const QString &id) {
    return QStringLiteral("configuration/evaluation/%1/").arg(id);
}
}  // namespace

std::optional<LocalFeatureEdit> SearchController::stageLocalFeatureEdit(
        LocalFeatureSetup kind, const QJsonObject &args, QString &problem) const {
    problem.clear();
    const auto fail = [&](QString why) -> std::optional<LocalFeatureEdit> { problem = std::move(why); return {}; };
    if (!localVoiceSearchSetupEditable() || !setup_)
        return fail(tr("Finish the current operation first."));
    const auto num = [&](const char *name, int min, int max) {
        return LocalFeatureInteger(args.value(QLatin1String(name)), min, max);
    };
    LocalFeatureEdit edit{S::Target, {}, {}, evaluationTargetId(), {}, 0, 0, {}};
    const auto patch = [&](const QString &key, const QVariant &next) {
        const auto old = setup_->value(key);
        if (old == next) return;
        edit.before.insert(key, old);
        edit.after.insert(key, next);
    };
    const auto setTarget = [&](const char *name, const QString &value) {
        const auto key = QString::fromLatin1(name);
        if (evaluationTargetSettings().value(key).toString() != value)
            patch(StoreTargetPrefix(edit.targetId) + key, value);
    };
    switch (kind) {
    case F::VelocityHold: {
        const auto ticks = num("ticks", 1, 16);
        if (args.size() != 2 || !ticks || args.value(QStringLiteral("kind")).toString() != QLatin1String("speed"))
            return fail(tr("Choose how long the speed must hold: 1 to 16 ticks."));
        if (edit.targetId != QLatin1String(kVelocityEvaluationId))
            return fail(tr("Select the Velocity target first."));
        setTarget("holdTicks", QString::number(*ticks));
        edit.speech = tr("Speed hold: %1 ticks.").arg(*ticks);
        break;
    }
    case F::TriggerWeight: {
        const auto percent = num("speed_percent", 0, 100);
        if (args.size() != 1 || !percent) return fail(tr("Use a speed weight from 0 to 100 percent."));
        if (entryTriggers().isEmpty()) return fail(tr("Add a box or a shape to this map first."));
        // The app's own script, as its tile writes it; one already in use keeps
        // its box or shape.
        const auto &bank = ScriptBank::Instance();
        const auto name = QStringLiteral("Entry time + speed");
        const auto custom = QString::fromLatin1(kScriptedTargetEvaluationId);
        const auto current = evaluationTargetId() == custom
                ? evaluationTargetSettings().value(QStringLiteral("script")).toString() : QString{};
        const auto script = bank.setLet(bank.builtInKindId(current, name).isEmpty() ? builtInTargetScript(name) : current,
                                        QStringLiteral("speed_weight"), QString::number(*percent / 100.0));
        edit.scope = S::CustomTarget;
        edit.targetId = custom;
        if (evaluationTargetId() != custom) patch(kSelection, custom);
        patch(StoreTargetPrefix(custom) + QStringLiteral("script"), script);
        edit.speech = tr("Entry time and speed: %1% speed.").arg(*percent);
        break;
    }
    case F::PoseSecondary: {
        const auto goal = args.value(QStringLiteral("goal")).toString();
        if (args.size() != 1 || (goal != QLatin1String("speed") && goal != QLatin1String("time")))
            return fail(tr("Choose speed or time as the secondary goal."));
        if (edit.targetId != QLatin1String(kPoseTargetEvaluationId)) return fail(tr("Select a Pose target first."));
        setTarget("secondaryMode", goal);
        setTarget("secondaryEnabled", QStringLiteral("true"));
        edit.speech = tr("Pose secondary goal: %1.").arg(goal);
        break;
    }
    case F::SteeringHold: {
        const auto ordinal = num("pass_number", 1, 128);
        const auto rows = modifierPasses();
        if (!ordinal || *ordinal > rows.size()) return fail(tr("Choose an existing input-insertion pass."));
        const auto index = static_cast<int>(*ordinal - 1);
        const auto row = rows.at(index).toMap();
        if (row.value(QStringLiteral("id")).toString() != QLatin1String(kInputInsertionModifierId))
            return fail(tr("This setting belongs to an input-insertion pass."));
        const auto settings = row.value(QStringLiteral("settings")).toMap();
        QVariantMap changes;
        const bool hasMin = args.contains(QStringLiteral("minimum_ms"));
        const bool hasMax = args.contains(QStringLiteral("maximum_ms"));
        const auto current = [&](const char *key) -> std::optional<qint64> {
            const auto n = ParseSignedDecimal(settings.value(QLatin1String(key)).toString().toStdString());
            return n ? std::optional<qint64>(*n) : std::nullopt;
        };
        const auto lo = hasMin ? num("minimum_ms",0,10000) : current("steerMinHoldMs");
        const auto hi = hasMax ? num("maximum_ms",0,10000) : current("steerMaxHoldMs");
        if (args.size() != 1 + hasMin + hasMax || (!hasMin && !hasMax) || !lo || !hi || *lo < 0 ||
                *lo > *hi || *lo % kSearchTickDurationMs || *hi % kSearchTickDurationMs)
            return fail(tr("Use an ordered range in 10 ms ticks."));
        if (hasMin) changes.insert(QStringLiteral("steerMinHoldMs"), QString::number(*lo));
        if (hasMax) changes.insert(QStringLiteral("steerMaxHoldMs"), QString::number(*hi));
        edit.speech = tr("Pass %1 steering hold: %2 to %3 ms.").arg(*ordinal).arg(*lo).arg(*hi);
        // Stage through the same parser/serializer as the GUI, off the live
        // store. Commit the entire row change once, including a two-bound range.
        SetupStore shadow(setup_->values());
        SearchConfigurationModel configuration(shadow);
        if (configuration.modifierPasses() != rows)
            return fail(tr("The pass list changed. Ask again."));
        for (auto it = changes.cbegin(); it != changes.cend(); ++it)
            configuration.setModifierPassSetting(index, it.key(), it.value().toString());
        const auto candidate = configuration.modifierPasses().at(index).toMap().value(QStringLiteral("settings")).toMap();
        for (auto it = changes.cbegin(); it != changes.cend(); ++it)
            if (candidate.value(it.key()) != it.value()) return fail(tr("This pass does not accept that setting."));
        if (kind == F::SteeringHold) {
            const auto horizon = ParseSignedDecimal(simulationHorizonMs().toStdString());
            const auto definition = FindModifier(kInputInsertionModifierId);
            const auto p = horizon ? ResolveHorizonWindowSettings(Options(candidate), kSearchTickDurationMs, *horizon, true)
                                   : std::nullopt;
            if (!p || !definition) return fail(tr("Choose this pass's time window first."));
            if (const auto error = definition->validateSettings(*p, kSearchTickDurationMs))
                return fail(QString::fromStdString(*error));
        }
        edit.scope = S::Modifier;
        patch(kPassRows, shadow.value(kPassRows));
        break;
    }
    case F::AntiTrigger: {
        const auto box = num("box_number",1,128);
        const auto from = num("from_ms",0,kMillisecondsLimit);
        const auto to = num("to_ms",10,kMillisecondsLimit);
        if (args.size() != 3 || !box || !from || !to || *from >= *to)
            return fail(tr("Name a box and an increasing window in 10 ms ticks."));
        const auto script = stageAntiTriggerRule(static_cast<int>(*box - 1), QString::number(*from),
                                                QString::number(*to), problem);
        if (!script) return {};
        edit.scope = S::Conditions;
        patch(kConditions, *script);
        edit.speech = tr("Added an anti-trigger rule for box %1.").arg(*box);
        break;
    }
    case F::CheckpointCollisionDistance: {
        const auto relation = args.value(QStringLiteral("relation")).toString();
        const auto mm = num("millimetres", 0, 10000000);
        const bool numbered = args.contains(QStringLiteral("checkpoint"));
        const auto cp = num("checkpoint", 0, 1023);
        const auto op = relation == u"lt" ? QStringLiteral("<") : relation == u"lte" ? QStringLiteral("<=") :
                        relation == u"gt" ? QStringLiteral(">") : relation == u"gte" ? QStringLiteral(">=") : QString{};
        if ((!numbered && args.size() != 2) || (numbered && (args.size() != 3 || !cp)) || !mm || op.isEmpty())
            return fail(tr("Name an existing map checkpoint and a distance threshold."));
        const auto point = cp ? QStringLiteral("checkpoint(%1)").arg(*cp) : QStringLiteral("checkpoint");
        // Source is constructed from bounded integers and fixed tokens, never copied
        // from the transcript. Express the physical hull distance in metres.
        const auto m = QStringLiteral("%1.%2").arg(*mm / 1000).arg(*mm % 1000, 3, 10, QLatin1Char('0'));
        const auto expression = QStringLiteral("distance(car, %1) %2 %3").arg(point, op, m);
        if (!CompileConditionScript(expression.toStdString()).program)
            return fail(tr("Checkpoint collision distance is unavailable here."));
        edit.scope = S::Conditions;
        auto script = conditionScript();
        if (!script.split(u'\n').contains(expression)) {
            if (!script.isEmpty() && !script.endsWith(u'\n')) script += u'\n';
            script += expression;
        }
        if (script.toUtf8().size() > 16384) return fail(tr("Shorten Conditions before adding another rule."));
        patch(kConditions, script);
        edit.speech = tr("Added a checkpoint distance condition.");
        break;
    }
    case F::RaceGoal: {
        const auto goal = args.value(QStringLiteral("goal")).toString();
        if (args.size() != 1 || goal != QLatin1String(kStuntPointsEvaluationId))
            return fail(tr("Choose Stunt Points."));
        bool available = false;
        for (const auto &row : evaluationTargetOptions())
            available |= row.toMap().value(QStringLiteral("id")).toString() == goal;
        if (!available) return fail(tr("That target is not available in this tab."));
        edit.scope = S::EvaluationSelection;
        if (evaluationTargetId() != goal) patch(kSelection, goal);
        edit.speech = tr("Selected Stunt Points.");
        break;
    }
    case F::LastImprovementCondition: {
        static const QRegularExpression single(QStringLiteral(
            R"(^car[.](x|y|z|speed|yaw|pitch|roll) *(?:>=|<=|>|<|=|!=) *last_improvement[.]\1$)"));
        const auto expression = args.value(QStringLiteral("expr")).toString();
        if (args.size() != 1 || expression.size() > 100 || expression.contains(u'\n') ||
            expression.contains(u'\r') || !single.match(expression).hasMatch() ||
            !CompileConditionScript(expression.toStdString()).program)
            return fail(tr("Compare one car field with the same field of the last improvement."));
        edit.scope = S::Conditions;
        edit.speech = tr("Added a last-improvement condition.");
        auto script = conditionScript();
        if (script.split(u'\n').contains(expression)) break;
        if (!script.isEmpty() && !script.endsWith(u'\n')) script += u'\n';
        script += expression;
        if (script.toUtf8().size() > 16384) return fail(tr("Shorten Conditions before adding another rule."));
        patch(kConditions, script);
        break;
    }
    case F::SearchConditionWindow: {
        static const QRegularExpression form(QStringLiteral(
            R"(^\s*(?:always|once) +([0-9]{1,5}(?:[.][0-9]{1,3})?) *(?:-|[.][.]) *([0-9]{1,5}(?:[.][0-9]{1,3})?) *:)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto expression = args.value(QStringLiteral("expr")).toString();
        const auto match = form.match(expression);
        if (args.size() != 1 || expression.size() > 200 || expression.contains(u'\n') ||
            expression.contains(u'\r') || !match.hasMatch() ||
            match.captured(1).toDouble() > kMillisecondsLimit / 1000. ||
            match.captured(2).toDouble() > kMillisecondsLimit / 1000.)
            return fail(tr("Use one Always or Once window with both endpoints in race seconds."));
        ConditionVariables variables;
        if (evaluationTargetId() == QLatin1String(kPointTargetEvaluationId)) {
            const auto settings = evaluationTargetSettings();
            const auto axis = [&](const char *name) {
                bool numeric = false;
                const auto n = settings.value(QLatin1String(name)).toDouble(&numeric);
                return numeric && std::isfinite(n) ? std::optional<double>{n} : std::nullopt;
            };
            const auto x=axis("x"), y=axis("y"), z=axis("z");
            if (x && y && z) variables.emplace("bf_target_point", ConditionVariable{*x, *y, *z, true});
        }
        const auto triggers=conditionTriggers();
        const auto one=CompileConditionScript(expression.toStdString(), variables, triggers);
        if (!one.program || one.program->cuda.windows.size()!=1)
            return fail(one.error ? QString::fromStdString(*one.error) : tr("Use one valid search condition window."));
        edit.scope = S::Conditions;
        edit.speech = tr("Added a search condition window.");
        auto script = conditionScript();
        if (script.split(u'\n').contains(expression)) break;
        if (!script.isEmpty() && !script.endsWith(u'\n')) script += u'\n';
        script += expression;
        const auto merged=CompileConditionScript(script.toStdString(), variables, triggers);
        if (merged.error) return fail(QString::fromStdString(*merged.error));
        patch(kConditions,script);
        break;
    }
    case F::TrajectoryTail:
    case F::ComparisonOffset:
    case F::ComparisonInputs:
    case F::ComparisonShift:
    case F::SearchControlsPanel:
    case F::InGameWireframe:
    case F::SimplifiedRealCar:
        return fail(tr("That setting belongs to the viewer."));
    }
    if (edit.scope != S::Target && edit.scope != S::CustomTarget) edit.targetId.clear();
    return edit;
}

bool SearchController::applyLocalFeatureEdit(const LocalFeatureEdit &edit, bool undo) {
    if (!localVoiceSearchSetupEditable() || !setup_) return false;
    if (edit.scope != S::Target && edit.scope != S::Modifier && edit.scope != S::Conditions &&
        edit.scope != S::EvaluationSelection && edit.scope != S::CustomTarget) return false;
    if ((edit.scope == S::Target || (edit.scope == S::CustomTarget && !edit.after.contains(kSelection))) &&
        evaluationTargetId() != edit.targetId) return false;
    const auto &expected = undo ? edit.after : edit.before;
    const auto &wanted = undo ? edit.before : edit.after;
    auto values = setup_->values();
    QStringList targetFields;
    const auto prefix = StoreTargetPrefix(edit.targetId);
    for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
        const auto key = it.key();
        if (!wanted.contains(key) || values.value(key) != it.value()) return false;
        switch (edit.scope) {
        case S::Target:
            if (!key.startsWith(prefix) || !evaluationTargetSettings().contains(key.mid(prefix.size()))) return false;
            targetFields << key.mid(prefix.size());
            break;
        case S::Modifier: if (key != kPassRows) return false; break;
        case S::Conditions: if (key != kConditions) return false; break;
        case S::EvaluationSelection: if (key != kSelection) return false; break;
        case S::CustomTarget: if (key != kSelection && key != prefix + QStringLiteral("script")) return false; break;
        default: return false;
        }
    }
    if (expected.keys() != wanted.keys()) return false;
    if (expected == wanted) return true;
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        if (it.value().isValid()) values.insert(it.key(), it.value());
        else values.remove(it.key());
    }
    const auto revision = setup_->revision();
    setup_->replace(values);
    if (setup_->revision() != revision + 1 || setup_->values() != values) return false;
    switch (edit.scope) {
    case S::Target:
        configuration_.reloadLocalFeatureTargetFields(targetFields);
        emit evaluationTargetSettingsChanged();
        break;
    case S::Modifier:
        configuration_.reloadLocalFeaturePasses();
        emit modifierPassesChanged();
        break;
    case S::Conditions:
        conditionScript_ = values.value(kConditions).toString();
        emit conditionScriptChanged();
        break;
    case S::EvaluationSelection:
    case S::CustomTarget:
        configuration_.reloadLocalFeatureEvaluationSelection();
        ++windowChainRevision_;
        emit windowChainsChanged();
        emit evaluationTargetIdChanged();
        emit evaluationTargetSettingsChanged();
        synchronizeSelectedCuboid();
        synchronizeSelectedCustomVolume();
        synchronizeSelectedPoseTarget();
        break;
    default:
        return false;
    }
    refreshValidation();
    return true;
}

bool ApplyLocalFeatureViewEdit(viewer::RaceViewerController &race, const LocalFeatureEdit &edit, bool undo) {
    if (edit.scope == S::SearchControlsPanel) {
        if (!edit.panel || !edit.panel->layout) return false;
        const auto &panel = *edit.panel;
        return panel.layout->applyVoiceSearchControls(undo ? panel.after : panel.before,
                                                       undo ? panel.before : panel.after);
    }
    if (edit.scope == LocalFeatureEdit::Scope::ComparisonInputs)
        return race.applyLocalComparisonEdge(edit.comparisonEdge, undo);
    const auto expected = undo ? edit.viewAfter : edit.viewBefore;
    const auto wanted = undo ? edit.viewBefore : edit.viewAfter;
    if (edit.scope == S::GraphicsView) {
        if (!edit.graphicsView || !race.loaded()) return false;
        const auto &edge = *edit.graphicsView;
        const auto view = edge.view.lock();
        return view && view->ready(edge.option) &&
               AppPreferences::Instance().applyLocalGraphicsView(edge.option, expected != 0, wanted != 0,
                                                                  edge.externalRevision);
    }
    if (edit.scope == S::TrajectoryTail) {
        auto &prefs = AppPreferences::Instance();
        if (prefs.trajectoryTailMs() != expected || wanted < 0 || wanted > AppPreferences::kMaxTrajectoryTailMs) return false;
        prefs.setTrajectoryTailMs(static_cast<int>(wanted));
        return prefs.trajectoryTailMs() == wanted;
    }
    if (edit.scope != S::ComparisonOffset || !edit.comparisonSerial ||
            race.localSettledComparisonSerial() != edit.comparisonSerial || race.comparisonOffsetMs() != expected ||
            wanted < -race.comparisonOffsetLimitMs() || wanted > race.comparisonOffsetLimitMs()) return false;
    race.setComparisonOffsetMs(wanted);
    return race.localSettledComparisonSerial() == edit.comparisonSerial && race.comparisonOffsetMs() == wanted;
}

}  // namespace forevertas::app
