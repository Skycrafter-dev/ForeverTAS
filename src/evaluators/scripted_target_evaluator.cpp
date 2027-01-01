#include "evaluators/scripted_target_evaluator.h"
#include "evaluators/distance_target_evaluator.h"

#include "ascii_case.h"
#include "conditions/condition_program.h"
#include "searches/option_settings_utils.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace forevertas {
namespace {

enum class ObjectiveKind { Min, Max, Target };

struct Objective {
    ObjectiveKind kind;
    double target = 0.0;
    std::string expression;
    ScalarExpressionProgram program;
    bool temporal = false;
};

struct ScriptedSettings {
    std::int64_t minimumTimeMs = 0;
    std::int64_t maximumTimeMs = 0;
    std::vector<Objective> objectives;
    std::uint32_t temporalCount = 0u;
};

std::string_view Trim(std::string_view text) {
    while (!text.empty() && std::isspace(
                   static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(
                   static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return text;
}

// Where a target line's value ends: at the first blank outside parentheses
// (a let's value is read in parentheses, and may hold blanks).
std::size_t TargetValueEnd(std::string_view text) {
    std::size_t depth = 0u;
    for (std::size_t i = 0u; i < text.size(); ++i) {
        if (text[i] == '(') ++depth;
        else if (text[i] == ')' && depth != 0u) --depth;
        else if (depth == 0u && (text[i] == ' ' || text[i] == '\t')) return i;
    }
    return std::string_view::npos;
}

// A target's value: a number, or an expression of numbers alone.
std::optional<double> ReadTargetValue(const std::string &text) {
    if (const auto number = ParseFiniteDouble(text)) return number;
    const auto compiled = CompileScalarExpression(text);
    if (!compiled.program || ReadsState(compiled.program->instructions)) return std::nullopt;
    return compiled.program->Evaluate({}, {}, {});
}

std::optional<ScriptedSettings> ParseSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs,
        std::string *error) {
    const auto minimum = ParseSignedDecimal(settings.at("minTimeMs"));
    const auto maximum = ParseSignedDecimal(settings.at("maxTimeMs"));
    if (!minimum || !maximum || *minimum < 0 || *maximum < 0 ||
        (*maximum != 0 && *maximum < *minimum) ||
        tickDurationMs == 0u ||
        *minimum % tickDurationMs != 0 ||
        *maximum % tickDurationMs != 0) {
        *error = "times can't be below 0, the maximum can't be before the minimum, and they go in steps of 10 ms";
        return std::nullopt;
    }
    ScriptedSettings parsed{*minimum, *maximum, {}};
    // the map's boxes, shapes and poses its lines may name (given with the search)
    const auto given = settings.find("triggers");
    const ConditionTriggers triggers =
            given != settings.end() ? DecodeConditionTriggers(given->second) : ConditionTriggers{};
    // its let lines read as the values they name
    const ScriptLetsResult lets = ExpandScriptLets(settings.at("script"));
    if (lets.error) {
        *error = *lets.error;
        return std::nullopt;
    }
    std::istringstream lines(lets.expanded);
    std::string line;
    std::size_t lineNumber = 0;
    while (std::getline(lines, line)) {
        ++lineNumber;
        std::string_view source = line;
        source = Trim(StripScriptComment(source));
        if (source.empty()) continue;
        const std::size_t commandEnd = source.find_first_of(" \t");
        const std::string command(source.substr(0, commandEnd));
        const std::string lower = AsciiLower(command);
        source = commandEnd == std::string_view::npos
                ? std::string_view{}
                : Trim(source.substr(commandEnd));
        Objective objective;
        if (lower == "min") objective.kind = ObjectiveKind::Min;
        else if (lower == "max") objective.kind = ObjectiveKind::Max;
        else if (lower == "target") {
            objective.kind = ObjectiveKind::Target;
            const std::size_t valueEnd = TargetValueEnd(source);
            const auto target = ReadTargetValue(std::string(source.substr(0, valueEnd)));
            if (!target || valueEnd == std::string_view::npos) {
                *error = "line " +
                        std::to_string(lineNumber) +
                        ": write it as target VALUE EXPRESSION";
                return std::nullopt;
            }
            objective.target = *target;
            source = Trim(source.substr(valueEnd));
        } else {
            *error = "line " + std::to_string(lineNumber) +
                    ": it must start with min, max or target";
            return std::nullopt;
        }
        if (source.empty()) {
            *error = "line " + std::to_string(lineNumber) +
                    ": there is nothing after it";
            return std::nullopt;
        }
        objective.expression = std::string(source);
        auto compiled = CompileScalarExpression(objective.expression, {}, triggers, true);
        if (!compiled.program) {
            *error = "line " + std::to_string(lineNumber) +
                    ": " + compiled.error.value_or("invalid expression");
            return std::nullopt;
        }
        using forevervalidator::experimental::PhysicsSandboxCudaConditionValue;
        for (const auto &instruction : compiled.program->instructions) {
            if (instruction.opcode ==
                        forevervalidator::experimental::
                                PhysicsSandboxCudaConditionOpcode::Scalar &&
                (instruction.value == PhysicsSandboxCudaConditionValue::Iterations ||
                 instruction.value == PhysicsSandboxCudaConditionValue::LastImprovementTime ||
                 instruction.value == PhysicsSandboxCudaConditionValue::LastRestartTime ||
                 instruction.value == PhysicsSandboxCudaConditionValue::CurrentTime)) {
                *error = "line " +
                        std::to_string(lineNumber) +
                        ": search values (like the best so far) can't be targets, only the car's state";
                return std::nullopt;
            }
        }
        const auto temporals = CountTemporalPredicates(compiled.program->instructions);
        parsed.temporalCount += temporals;
        if (parsed.temporalCount > forevervalidator::experimental::kMaximumTemporalPredicates) {
            *error = "Custom targets allow at most eight readings of the latest ticks (ticks_at_least, ticks_ago, sum_ticks, max_ticks, first), those inside another one included";
            return std::nullopt;
        }
        objective.temporal = temporals != 0u;
        objective.program = std::move(*compiled.program);
        parsed.objectives.push_back(std::move(objective));
    }
    if (parsed.objectives.empty()) {
        *error = "write at least one min, max or target line";
        return std::nullopt;
    }
    return parsed;
}

class ScriptedSession final : public IterationEvaluationSession {
public:
    std::unique_ptr<IterationEvaluationSession> Clone() const override {
        return std::make_unique<ScriptedSession>(*this);
    }

    explicit ScriptedSession(const ScriptedSettings &settings)
        : settings_(settings),
          scores_(settings.objectives.size(),
                  -std::numeric_limits<double>::infinity()),
          values_(settings.objectives.size(), 0.0),
          nextScores_(settings.objectives.size()),
          nextValues_(settings.objectives.size()),
          history_(settings.temporalCount == 0u ? 0u : settings.objectives.size()) {}

    void SetExecutionContext(
            const ConditionExecutionContext &context) override {
        context_ = context;
    }

    std::optional<EvaluationSample> Observe(
            const std::optional<forevervalidator::experimental::
                                        PhysicsSandboxStateView> &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current) override {
        if (!Accumulate(previous, current)) return std::nullopt;
        return Accumulated();
    }

    std::optional<double> Accumulate(
            const std::optional<forevervalidator::experimental::
                                        PhysicsSandboxStateView> &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current) override {
        if (!previous) return std::nullopt;
        AdvanceHistories(*previous, current);
        for (std::size_t index = 0; index < settings_.objectives.size();
             ++index) {
            const Objective &objective = settings_.objectives[index];
            const auto value = objective.temporal
                    ? objective.program.ReadTemporal(*previous, current, context_, history_[index])
                    : objective.kind == ObjectiveKind::Min
                      ? objective.program.Evaluate(*previous, current, context_, Enough(index))
                      : objective.program.Evaluate(*previous, current, context_);
            if (!value) return std::nullopt;
            const double score = objective.kind == ObjectiveKind::Min
                    ? -*value
                    : objective.kind == ObjectiveKind::Max
                      ? *value
                      : -std::abs(*value - objective.target);
            if (!std::isfinite(score)) return std::nullopt;
            const bool isBest = score > scores_[index];
            nextScores_[index] = isBest ? score : scores_[index];
            nextValues_[index] = isBest ? *value : values_[index];
        }
        // the time is when the first objective reached its best
        if (nextScores_.front() > scores_.front()) {
            timeMs_ = static_cast<double>(current.timeMs);
        }
        scores_.swap(nextScores_);
        values_.swap(nextValues_);
        sampled_ = true;
        return timeMs_;
    }

    std::optional<EvaluationSample> Accumulated() const override {
        if (!sampled_) return std::nullopt;
        std::ostringstream description;
        description.precision(8);
        for (std::size_t index = 0; index < settings_.objectives.size();
             ++index) {
            if (index != 0) description << "; ";
            const Objective &objective = settings_.objectives[index];
            description << (objective.kind == ObjectiveKind::Min
                                    ? "min "
                                    : objective.kind == ObjectiveKind::Max
                                      ? "max " : "target ")
                        << objective.expression << "=" << values_[index];
        }
        return EvaluationSample{scores_.front(), timeMs_,
                                description.str(), scores_, values_};
    }

    void ObserveRejectedTick(
            const forevervalidator::experimental::PhysicsSandboxStateView &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView &current) override {
        AdvanceHistories(previous, current);
    }

    void SeekBetterThan(const EvaluationSample &incumbent) override {
        if (incumbent.objectiveScores.size() == settings_.objectives.size()) sought_ = incumbent.objectiveScores;
    }

private:
    // A value of an objective to be least above this need not be exact: it is
    // not the run's best, or the first objective, which decides, is worse than
    // what is sought. (Each objective keeps its own best of the run, so the
    // others matter whenever the first gets better.)
    double Enough(std::size_t index) const {
        return -(index == 0u && !sought_.empty() ? std::max(scores_[0], sought_[0]) : scores_[index]);
    }

    void AdvanceHistories(
            const forevervalidator::experimental::PhysicsSandboxStateView &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView &current) {
        for (std::size_t index = 0; index < history_.size(); ++index) {
            const auto &objective = settings_.objectives[index];
            if (objective.temporal) objective.program.AdvanceTemporal(previous, current, context_, history_[index]);
        }
    }

    const ScriptedSettings &settings_;
    ConditionExecutionContext context_;
    std::vector<double> scores_;
    std::vector<double> values_;
    std::vector<double> sought_;   // SeekBetterThan's, if any
    // The tick's being worked out: it counts only if every objective reads.
    std::vector<double> nextScores_;
    std::vector<double> nextValues_;
    std::vector<forevervalidator::experimental::TemporalHistory> history_;   // the objectives' (none reads any: empty)
    double timeMs_ = 0.0;
    bool sampled_ = false;
};

class ScriptedEvaluator final : public IterationEvaluator {
public:
    explicit ScriptedEvaluator(ScriptedSettings settings)
        : settings_(std::move(settings)) {}

    void BindScene(const forevervalidator::experimental::PhysicsSandbox &scene) override {
        if (!std::any_of(settings_.objectives.begin(), settings_.objectives.end(), [](const Objective &objective) {
                return UsesCarTriggerDistance(objective.program.instructions);
            })) return;
        const auto view = scene.ReadScene();
        if (!view) throw std::invalid_argument("the map's checkpoint and finish geometry could not be read");
        const auto geometry = CarTriggerDistances::Prepare(view.Value());
        for (Objective &objective : settings_.objectives) {
            if (UsesCarTriggerDistance(objective.program.instructions))
                objective.program.BindCarTriggerDistances(geometry);
        }
    }

    EvaluationPlan Plan(std::int64_t horizon,
                        std::int64_t earliestMutationTimeMs,
                        std::uint32_t tickDurationMs) const override {
        static_cast<void>(earliestMutationTimeMs);
        // The shared pre-mutation prefix can dominate individual objectives,
        // so Pareto scores must include the entire requested window.
        return {std::max<std::int64_t>(settings_.minimumTimeMs,
                                       tickDurationMs),
                settings_.maximumTimeMs == 0
                        ? horizon : settings_.maximumTimeMs};
    }

    std::unique_ptr<IterationEvaluationSession> CreateSession()
            const override {
        return std::make_unique<ScriptedSession>(settings_);
    }

    bool IsBetter(const EvaluationSample &candidate,
                  const EvaluationSample &incumbent) const override {
        if (candidate.objectiveScores.size() !=
            incumbent.objectiveScores.size()) return false;
        bool anyBetter = false;
        for (std::size_t index = 0;
             index < candidate.objectiveScores.size(); ++index) {
            if (candidate.objectiveScores[index] <
                incumbent.objectiveScores[index]) return false;
            anyBetter |= candidate.objectiveScores[index] >
                    incumbent.objectiveScores[index];
        }
        return anyBetter;
    }

    bool IsEquivalent(const EvaluationSample &,
                      const EvaluationSample &) const override {
        return false;
    }

    bool CompareAtEndOnly() const override { return true; }
    bool UsesSearchClock() const override {
        return std::any_of(settings_.objectives.begin(), settings_.objectives.end(), [](const Objective &objective) {
            return forevertas::UsesSearchClock(objective.program.instructions);
        });
    }

    bool ReadsDriveOnly() const override {
        return std::all_of(settings_.objectives.begin(), settings_.objectives.end(), [](const Objective &objective) {
            return forevertas::ReadsDriveOnly(objective.program.instructions);
        });
    }

    bool ReadsCarCondition() const override {
        return std::any_of(settings_.objectives.begin(), settings_.objectives.end(), [](const Objective &objective) {
            return forevertas::ReadsCarCondition(objective.program.instructions);
        });
    }

    bool ReadsWheelShapes() const override {
        return std::any_of(settings_.objectives.begin(), settings_.objectives.end(), [](const Objective &objective) {
            return forevertas::ReadsWheelShapes(objective.program.instructions);
        });
    }

    bool UsesAttemptNumber() const override {
        return std::any_of(settings_.objectives.begin(), settings_.objectives.end(), [](const Objective &objective) {
            return forevertas::UsesAttemptNumber(objective.program.instructions);
        });
    }

private:
    ScriptedSettings settings_;
};

}  // namespace

OptionSettings DefaultScriptedTargetOptionSettings() {
    return {{"minTimeMs", "0"}, {"maxTimeMs", "0"},
            {"script", "max car.speed"}};
}

std::optional<std::string> ValidateScriptedTargetOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    // ("triggers" comes with a search, the map's, never from a setup)
    OptionSettings own = settings;
    own.erase("triggers");
    if (const auto keyError = ValidateOptionSettingKeys(
                own, DefaultScriptedTargetOptionSettings())) {
        return keyError;
    }
    std::string error;
    if (!ParseSettings(settings, tickDurationMs, &error)) return error;
    return std::nullopt;
}

bool ScriptedTargetUsesBodyAngularVelocity(const OptionSettings &settings, std::uint32_t tickDurationMs) {
    std::string error;
    const auto parsed = ParseSettings(settings, tickDurationMs, &error);
    return parsed && std::any_of(parsed->objectives.begin(), parsed->objectives.end(), [](const Objective &objective) {
        return UsesBodyAngularVelocity(objective.program.instructions);
    });
}

bool ScriptedTargetUsesPitchAndLapsOf052(const OptionSettings &settings, std::uint32_t tickDurationMs) {
    std::string error;
    const auto parsed = ParseSettings(settings, tickDurationMs, &error);
    return parsed && std::any_of(parsed->objectives.begin(), parsed->objectives.end(), [](const Objective &objective) {
        return UsesPitchAndLapsOf052(objective.program.instructions);
    });
}

bool ScriptedTargetUsesSearchClock(const OptionSettings &settings, std::uint32_t tickDurationMs) {
    std::string error;
    const auto parsed = ParseSettings(settings, tickDurationMs, &error);
    return parsed && std::any_of(parsed->objectives.begin(), parsed->objectives.end(), [](const Objective &objective) {
        return UsesSearchClock(objective.program.instructions);
    });
}

bool ScriptedTargetUsesStuntPoints(const OptionSettings &settings, std::uint32_t tickDurationMs) {
    std::string error;
    const auto parsed = ParseSettings(settings, tickDurationMs, &error);
    return parsed && std::any_of(parsed->objectives.begin(), parsed->objectives.end(), [](const Objective &objective) {
        return UsesStuntPoints(objective.program.instructions);
    });
}

bool ScriptedTargetUsesCarTriggerDistance(const OptionSettings &settings, std::uint32_t tickDurationMs) {
    std::string error;
    const auto parsed = ParseSettings(settings, tickDurationMs, &error);
    return parsed && std::any_of(parsed->objectives.begin(), parsed->objectives.end(), [](const Objective &objective) {
        return UsesCarTriggerDistance(objective.program.instructions);
    });
}

bool ScriptedTargetUsesTriggerZones(const OptionSettings &settings, std::uint32_t tickDurationMs, bool entriesOnly) {
    std::string error;
    const auto parsed = ParseSettings(settings, tickDurationMs, &error);
    using Opcode = forevervalidator::experimental::PhysicsSandboxCudaConditionOpcode;
    return parsed && std::any_of(parsed->objectives.begin(), parsed->objectives.end(), [entriesOnly](const Objective &objective) {
        const auto &instructions = objective.program.instructions;
        return std::any_of(instructions.begin(), instructions.end(), [entriesOnly](const auto &instruction) {
            return instruction.opcode == Opcode::TriggerEntryTime || instruction.opcode == Opcode::TriggerEntrySpeed ||
                   (!entriesOnly && instruction.opcode == Opcode::TriggerDistance);
        });
    });
}

std::uint32_t ScriptedTargetTemporalPredicateCount(const OptionSettings &settings, std::uint32_t tickDurationMs) {
    if (settings.count("script") == 0u || settings.count("minTimeMs") == 0u || settings.count("maxTimeMs") == 0u)
        return 0u;  // the normal configuration validator reports missing fields
    std::string error;
    const auto parsed = ParseSettings(settings, tickDurationMs, &error);
    return parsed ? parsed->temporalCount : 0u;
}

ScriptedTargetSize MeasureScriptedTarget(const OptionSettings &settings, std::uint32_t tickDurationMs) {
    std::string error;
    const auto parsed = ParseSettings(settings, tickDurationMs, &error);
    ScriptedTargetSize size;
    if (!parsed) return size;
    size.lines = parsed->objectives.size();
    size.operations = std::max<std::size_t>(size.lines, 16u) - 16u;
    for (const Objective &objective : parsed->objectives) size.operations += objective.program.instructions.size();
    return size;
}

std::unique_ptr<IterationEvaluator> CreateScriptedTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    std::string error;
    auto parsed = ParseSettings(settings, tickDurationMs, &error);
    if (!parsed) throw std::invalid_argument(error);
    return std::make_unique<ScriptedEvaluator>(std::move(*parsed));
}

forevervalidator::experimental::PhysicsSandboxCudaScriptedEvaluator
BuildCudaScriptedTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    using namespace forevervalidator::experimental;
    std::string error;
    auto parsed = ParseSettings(settings, tickDurationMs, &error);
    if (!parsed) throw std::invalid_argument(error);
    PhysicsSandboxCudaScriptedEvaluator result;
    std::size_t instructionCount = std::max<std::size_t>(parsed->objectives.size(), 16u) - 16u;   // (ScriptedTargetSize)
    for (const Objective &objective : parsed->objectives) {
        instructionCount += objective.program.instructions.size();
        if (instructionCount > kSharedScriptedTargetOperations) {
            throw std::invalid_argument(
                    "Custom targets on graphics cards support at most 2048 "
                    "total expression instructions");
        }
        result.objectives.push_back({
                objective.kind == ObjectiveKind::Min
                        ? PhysicsSandboxCudaScriptedObjectiveKind::Min
                        : objective.kind == ObjectiveKind::Max
                          ? PhysicsSandboxCudaScriptedObjectiveKind::Max
                          : PhysicsSandboxCudaScriptedObjectiveKind::Target,
                objective.target,
                objective.program.instructions});
    }
    return result;
}

}  // namespace forevertas
