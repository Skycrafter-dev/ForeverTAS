#include "evaluators/checkpoint_time_evaluator.h"

#include "searches/option_settings_utils.h"
#include "time_format.h"

#include <stdexcept>

namespace forevertas {
namespace {
struct Settings {
    bool finish = false;
    std::uint32_t checkpointIndex = 0;
    std::uint32_t lap = 1;
    std::optional<std::uint32_t> checkpointSlot;
    std::uint64_t eventIndex = 0;
};

Settings ParseSettings(const OptionSettings &settings) {
    return {settings.at("eventType") == "finish",
            *ParseUnsignedDecimal32(settings.at("checkpointIndex")) - 1u,
            *ParseUnsignedDecimal32(settings.at("lap")),
            settings.at("checkpointSlot") == "-1" ? std::nullopt
                    : ParseUnsignedDecimal32(settings.at("checkpointSlot")),
            *ParseUnsignedDecimal64(settings.at("eventIndex"))};
}

class CheckpointTimeSession final : public IterationEvaluationSession {
public:
    std::unique_ptr<IterationEvaluationSession> Clone() const override {
        return std::make_unique<CheckpointTimeSession>(*this);
    }
    explicit CheckpointTimeSession(Settings settings) : settings_(settings) {}
    bool IsComplete() const override { return reported_; }
    std::optional<EvaluationSample> Observe(
            const std::optional<forevervalidator::experimental::PhysicsSandboxStateView> &,
            const forevervalidator::experimental::PhysicsSandboxStateView &current) override {
        if (reported_) return std::nullopt;
        for (const auto &event : current.acceptedCheckpointEvents) {
            if (event.tick != current.tick || event.timeMs != current.timeMs ||
                event.finish != settings_.finish || event.lap != settings_.lap ||
                (!settings_.finish && event.checkpointIndex != settings_.checkpointIndex) ||
                (settings_.checkpointSlot && event.checkpointSlot != *settings_.checkpointSlot) ||
                (settings_.eventIndex != 0 && event.eventIndex != settings_.eventIndex)) continue;
            reported_ = true;
            const auto description =
                    (event.finish ? std::string("Finish")
                                  : "Checkpoint " + std::to_string(std::uint64_t{event.checkpointIndex} + 1u)) +
                    " of lap " + std::to_string(event.lap) + " (map slot " +
                    std::to_string(event.checkpointSlot) + ", event index " +
                    std::to_string(event.eventIndex) + "): " + FormatRaceTimeMilliseconds(event.timeMs);
            return EvaluationSample{static_cast<double>(event.timeMs),
                                    static_cast<double>(event.timeMs), description};
        }
        return std::nullopt;
    }

    std::size_t WorseTicks(const forevervalidator::experimental::PhysicsSandboxTicks &ticks,
                           std::size_t first, std::size_t last,
                           const EvaluationSample &) const override {
        return ticks.QuietTicks(first, last);
    }

private:
    Settings settings_;
    bool reported_ = false;
};

class CheckpointTimeEvaluator final : public IterationEvaluator {
public:
    explicit CheckpointTimeEvaluator(Settings settings) : settings_(settings) {}
    EvaluationPlan Plan(std::int64_t horizonMs, std::int64_t,
                        std::uint32_t tickDurationMs) const override {
        return {tickDurationMs, horizonMs};
    }
    bool ReadsDriveOnly() const override { return true; }

    std::unique_ptr<IterationEvaluationSession> CreateSession() const override {
        return std::make_unique<CheckpointTimeSession>(settings_);
    }
    bool IsBetter(const EvaluationSample &candidate, const EvaluationSample &incumbent) const override {
        return candidate.score < incumbent.score;
    }
    // Checkpoint samples report their own event time, so later attempts lose.
    std::optional<double> LatestImprovingTimeMs(const EvaluationSample &incumbent) const override {
        return incumbent.timeMs;
    }
private:
    Settings settings_;
};
}  // namespace

OptionSettings DefaultCheckpointTimeOptionSettings() {
    return {{"eventType", "checkpoint"}, {"checkpointIndex", "1"}, {"lap", "1"},
            {"checkpointSlot", "-1"}, {"eventIndex", "0"}};
}

std::optional<std::string> ValidateCheckpointTimeOptionSettings(
        const OptionSettings &settings, std::uint32_t tickDurationMs) {
    if (const auto error = ValidateOptionSettingKeys(settings, DefaultCheckpointTimeOptionSettings())) return error;
    if (tickDurationMs == 0) return "the tick length is 0";
    if (settings.at("eventType") != "checkpoint" && settings.at("eventType") != "finish")
        return "choose a checkpoint or the finish";
    const auto checkpoint = ParseUnsignedDecimal32(settings.at("checkpointIndex"));
    const auto lap = ParseUnsignedDecimal32(settings.at("lap"));
    if (!checkpoint || *checkpoint == 0 || !lap || *lap == 0)
        return "the checkpoint number and the lap start at 1";
    if (settings.at("checkpointSlot") != "-1" && !ParseUnsignedDecimal32(settings.at("checkpointSlot")))
        return "the map slot must be -1 (any) or a whole number, 0 or more";
    if (!ParseUnsignedDecimal64(settings.at("eventIndex")))
        return "the event index must be 0 (any) or a whole number above it";
    return std::nullopt;
}

std::unique_ptr<IterationEvaluator> CreateCheckpointTimeEvaluator(
        const OptionSettings &settings, std::uint32_t tickDurationMs) {
    if (const auto error = ValidateCheckpointTimeOptionSettings(settings, tickDurationMs))
        throw std::invalid_argument(*error);
    return std::make_unique<CheckpointTimeEvaluator>(ParseSettings(settings));
}
}  // namespace forevertas
