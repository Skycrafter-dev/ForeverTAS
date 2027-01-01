#include "mutations/input_insertion_mutator.h"

#include "mutations/input_event_utils.h"
#include "mutations/modifier_utils.h"

#include <algorithm>
#include <stdexcept>

namespace forevertas {
namespace {

struct ChannelSettings {
    bool enabled = false;
    std::uint32_t minimumCount = 0u;
    std::uint32_t maximumCount = 0u;
    std::int64_t maximumHoldMs = 0;
};

struct Settings {
    ModifierWindow window;
    ChannelSettings steering;
    ChannelSettings accelerate;
    ChannelSettings brake;
    bool steeringOffset = false;
    AnalogInputState steeringAbsoluteMinimum = kAnalogInputMinimum;
    AnalogInputState steeringAbsoluteMaximum = kAnalogInputMaximum;
    AnalogInputState steeringOffsetMinimum = 0;
    AnalogInputState steeringOffsetMaximum = 0;
    std::int64_t steeringMinimumHoldMs = 0;
};

std::optional<ChannelSettings> ParseChannel(const OptionSettings &settings,
                                            const char *enabledKey,
                                            const char *minimumCountKey,
                                            const char *countKey,
                                            const char *holdKey) {
    const auto enabled = ParseBoolean(settings.at(enabledKey));
    const auto minimumCount =
            ParseUnsignedDecimal32(settings.at(minimumCountKey));
    const auto count = ParseUnsignedDecimal32(settings.at(countKey));
    const auto hold = ParseSignedDecimal(settings.at(holdKey));
    if (!enabled || !minimumCount || !count || !hold) return std::nullopt;
    return ChannelSettings{*enabled, *minimumCount, *count, *hold};
}

std::optional<Settings> ParseSettings(const OptionSettings &settings) {
    const auto window = ParseModifierWindow(settings);
    const auto steering = ParseChannel(settings,
                                       "steerEnabled",
                                       "steerMinCount",
                                       "steerMaxCount",
                                       "steerMaxHoldMs");
    const auto accelerate = ParseChannel(settings,
                                         "accelerateEnabled",
                                         "accelerateMinCount",
                                         "accelerateMaxCount",
                                         "accelerateMaxHoldMs");
    const auto brake = ParseChannel(settings,
                                    "brakeEnabled",
                                    "brakeMinCount",
                                    "brakeMaxCount",
                                    "brakeMaxHoldMs");
    const auto absoluteMinimum =
            ParseNormalizedAnalogInput(settings.at("steerAbsoluteMin"));
    const auto absoluteMaximum =
            ParseNormalizedAnalogInput(settings.at("steerAbsoluteMax"));
    const auto offsetMinimum =
            ParseSteeringChange(settings.at("steerOffsetMin"));
    const auto offsetMaximum =
            ParseSteeringChange(settings.at("steerOffsetMax"));
    const std::string &mode = settings.at("steerMode");
    const auto minimumHoldSetting = settings.find("steerMinHoldMs");
    const auto minimumHold = minimumHoldSetting == settings.end()
            ? std::optional<std::int64_t>(0)
            : ParseSignedDecimal(minimumHoldSetting->second);
    if (!window || !steering || !accelerate || !brake || !absoluteMinimum || !minimumHold ||
        !absoluteMaximum || !offsetMinimum || !offsetMaximum ||
        (mode != "absolute" && mode != "offset")) {
        return std::nullopt;
    }
    return Settings{*window,
                    *steering,
                    *accelerate,
                    *brake,
                    mode == "offset",
                    *absoluteMinimum,
                    *absoluteMaximum,
                    *offsetMinimum,
                    *offsetMaximum,
                    *minimumHold};
}

void RemoveChannelEvents(std::vector<SandboxInputEvent> &inputs,
                         SandboxInputAction action,
                         std::int64_t start,
                         std::int64_t end) {
    inputs.erase(std::remove_if(inputs.begin(), inputs.end(),
                                [=](const SandboxInputEvent &event) {
                                    return event.action == action &&
                                           event.timeMs >= start &&
                                           event.timeMs <= end;
                                }),
                 inputs.end());
}

class InputInsertionMutator final : public InputMutator {
public:
    explicit InputInsertionMutator(Settings settings) : settings_(settings) {}

    MutationResult Mutate(const MutationRequest &request) const override {
        if (SegmentPassIsEmpty(request)) return UnchangedSegmentPass(request);
        std::vector<SandboxInputEvent> inputs = request.baselineInputs;
        const std::vector<SandboxInputEvent> original = inputs;
        ModifierRandomEngine random = ModifierRandom(
                settings_.window.seed, request.iterationIndex, request.passIndex);
        const std::int64_t tick = request.tickDurationMs;
        // A segment draw inserts uniformly inside the segment, which is an
        // ordinary uniform draw conditioned on starting there.
        std::int64_t firstTick = settings_.window.minimumTimeMs / tick;
        std::int64_t lastTick = settings_.window.maximumTimeMs / tick;
        if (request.segment != nullptr) {
            firstTick = std::max(
                    firstTick,
                    (request.segment->anchorRange.minimumTimeMs + tick - 1) /
                            tick);
            lastTick = std::min(
                    lastTick,
                    request.segment->anchorRange.maximumTimeMs / tick);
        }
        const bool insertable = firstTick <= lastTick;

        const auto randomTime = [&]() {
            return RandomInteger<std::int64_t>(
                           random, firstTick, lastTick) * tick;
        };
        const auto randomHold = [&](std::int64_t maximum) {
            if (maximum <= 0) return std::int64_t{0};
            return RandomInteger<std::int64_t>(
                           random, 0, maximum / tick) * tick;
        };

        // A positive hold is a real lower bound, including at the window
        // tail. In Tree/Adaptive only the anchor (not the whole hold) must
        // be inside the segment, as with ordinary steering insertions.
        const std::int64_t minimumHold = settings_.steeringMinimumHoldMs;
        const std::int64_t passEnd = settings_.window.maximumTimeMs;
        const std::int64_t steeringLastTick = std::min(lastTick, (passEnd - minimumHold) / tick);
        const std::uint32_t steeringCount = !settings_.steering.enabled || firstTick > steeringLastTick
                ? 0u
                : request.segment != nullptr
                ? SegmentSlotCount(request, 0u)
                : RandomInteger(random,
                                settings_.steering.minimumCount,
                                settings_.steering.maximumCount);
        for (std::uint32_t index = 0u; index < steeringCount; ++index) {
            const std::int64_t start = minimumHold == 0 ? randomTime()
                    : RandomInteger(random, firstTick, steeringLastTick) * tick;
            const std::int64_t maximumHold = settings_.steering.maximumHoldMs;
            // Keep the legacy distribution and random consumption at zero.
            std::int64_t hold;
            if (minimumHold == 0) {
                hold = std::min(passEnd - start, randomHold(maximumHold));
            } else {
                hold = RandomInteger(random, minimumHold / tick,
                                     std::min(maximumHold, passEnd - start) / tick) * tick;
            }
            const std::int64_t end = start + hold;
            const AnalogInputState previous = SteeringStateAt(inputs, start);
            const AnalogInputState value = settings_.steeringOffset
                    ? SaturateAnalogInputState(
                              static_cast<std::int64_t>(previous) +
                              RandomInteger<AnalogInputState>(
                                      random,
                                      settings_.steeringOffsetMinimum,
                                      settings_.steeringOffsetMaximum))
                    : RandomInteger<AnalogInputState>(
                              random,
                              settings_.steeringAbsoluteMinimum,
                              settings_.steeringAbsoluteMaximum);
            RemoveChannelEvents(inputs, SandboxInputAction::Steer, start, end);
            inputs.push_back(AnalogEvent(start, SandboxInputAction::Steer,
                                         value));
            if (end > start) {
                inputs.push_back(AnalogEvent(
                        end,
                        SandboxInputAction::Steer,
                        SteeringStateAt(original, end)));
            }
            RecordMutationAnchor(request, start, 0u);
        }

        const auto insertSwitch = [&](const ChannelSettings &channel,
                                      SandboxInputAction action,
                                      std::uint32_t slot) {
            if (!channel.enabled) return;
            const std::uint32_t count = request.segment != nullptr
                    ? (insertable ? SegmentSlotCount(request, slot) : 0u)
                    : RandomInteger(random,
                                    channel.minimumCount,
                                    channel.maximumCount);
            for (std::uint32_t index = 0u; index < count; ++index) {
                const std::int64_t start = randomTime();
                const std::int64_t end = std::min(
                        settings_.window.maximumTimeMs,
                        start + randomHold(channel.maximumHoldMs));
                const bool previous = SwitchStateAt(inputs, action, start);
                RemoveChannelEvents(inputs, action, start, end);
                inputs.push_back(SwitchEvent(start, action, !previous));
                if (end > start) {
                    inputs.push_back(SwitchEvent(
                            end, action, SwitchStateAt(original, action, end)));
                }
                RecordMutationAnchor(request, start, slot);
            }
        };
        insertSwitch(settings_.accelerate, SandboxInputAction::Accelerate, 1u);
        insertSwitch(settings_.brake, SandboxInputAction::Brake, 2u);
        NormalizeMutableInputEvents(inputs,
                                    request.baselineInputs,
                                    request.AlignmentTickMs(),
                                    request.mutableFromTimeMs);
        if (request.pruneRedundantAnalogInsertions &&
            (request.keepInputTimes
                     ? InputEventsAreCanonical(MutableInputEvents(original, request.mutableFromTimeMs), 0u)
                     : InputEventsAreCanonical(original, request.tickDurationMs))) {
            AnalogInputState held = 0;
            std::size_t source = 0u;
            std::size_t retained = 0u;
            for (const auto &event : inputs) {
                while (source < original.size() && original[source].timeMs < event.timeMs) ++source;
                bool originalEvent = false;
                for (auto match = source; match < original.size() &&
                     original[match].timeMs == event.timeMs; ++match) {
                    originalEvent |= SameInputEvent(original[match], event);
                }
                if (event.action == SandboxInputAction::Steer &&
                    event.value.kind == forevervalidator::experimental::PhysicsSandboxInputValueKind::Analog) {
                    if (!originalEvent && event.value.analog == held) continue;
                    held = event.value.analog;
                }
                inputs[retained++] = event;
            }
            inputs.resize(retained);
        }
        return {inputs, EffectiveInputChangeCount(original, inputs)};
    }

    std::uint32_t RandomSeed() const override { return settings_.window.seed; }

    std::unique_ptr<InputMutator> WithinTimes(
            const MutationTimeRange &range) const override {
        Settings part = settings_;
        if (!ClipModifierWindow(part.window, range)) return nullptr;
        return std::make_unique<InputInsertionMutator>(part);
    }

    std::int64_t EarliestMutationTimeMs() const override {
        return settings_.window.minimumTimeMs;
    }

    MutationTimeRange AffectedTimeRange() const override {
        return MutationTimeRange{
                settings_.window.minimumTimeMs,
                settings_.window.maximumTimeMs};
    }

private:
    Settings settings_;
};

std::optional<std::string> ValidateChannel(const ChannelSettings &channel,
                                           std::uint32_t tickDurationMs,
                                           const char *name) {
    if (channel.maximumHoldMs < 0 ||
        channel.maximumHoldMs % tickDurationMs != 0) {
        return std::string(name) +
                " maximum hold time must be a non-negative whole-tick value";
    }
    if (channel.minimumCount > channel.maximumCount) {
        return std::string(name) +
                " minimum count must not exceed maximum count";
    }
    if (channel.enabled && channel.maximumCount > kMaximumChangesPerAttempt) {
        return std::string(name) + " maximum count must not exceed " +
                std::to_string(kMaximumChangesPerAttempt);
    }
    return std::nullopt;
}

}  // namespace

OptionSettings DefaultInputInsertionSettings() {
    return {{"minTimeMs", "1000"},
            {"maxTimeMs", "5990"},
            {"seed", "1179926867"},
            {"steerEnabled", "true"},
            {"steerMode", "offset"},
            {"steerAbsoluteMin", "-1"},
            {"steerAbsoluteMax", "1"},
            {"steerOffsetMin", "-0.2"},
            {"steerOffsetMax", "0.2"},
            {"steerMinCount", "0"},
            {"steerMaxCount", "2"},
            {"steerMinHoldMs", "0"},
            {"steerMaxHoldMs", "200"},
            {"accelerateEnabled", "false"},
            {"accelerateMinCount", "0"},
            {"accelerateMaxCount", "1"},
            {"accelerateMaxHoldMs", "200"},
            {"brakeEnabled", "false"},
            {"brakeMinCount", "0"},
            {"brakeMaxCount", "1"},
            {"brakeMaxHoldMs", "200"}};
}

std::optional<std::string> ValidateInputInsertionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    auto defaults = DefaultInputInsertionSettings();
    // Existing saved/shared settings predate this optional zero default.
    if (settings.find("steerMinHoldMs") == settings.end())
        defaults.erase("steerMinHoldMs");
    if (const auto error = ValidateOptionSettingKeys(settings, defaults)) return error;
    const auto parsed = ParseSettings(settings);
    if (!parsed) return kUnreadableSetting;
    if (const auto error = ValidateModifierWindow(parsed->window,
                                                   tickDurationMs)) return error;
    if (const auto error = ValidateChannel(
                parsed->steering, tickDurationMs, "steering")) return error;
    const std::int64_t minimumHold = parsed->steeringMinimumHoldMs;
    if (minimumHold % tickDurationMs != 0)
        return "steering minimum hold time must be a non-negative whole-tick value";
    if (minimumHold > parsed->steering.maximumHoldMs)
        return "steering minimum hold time must not exceed maximum hold time";
    if (parsed->steering.enabled && parsed->steering.maximumCount != 0u &&
        minimumHold > parsed->window.maximumTimeMs - parsed->window.minimumTimeMs)
        return "steering minimum hold time must fit inside the pass window";
    if (const auto error = ValidateChannel(
                parsed->accelerate, tickDurationMs, "accelerate")) return error;
    if (const auto error = ValidateChannel(
                parsed->brake, tickDurationMs, "brake")) return error;
    if (parsed->steeringAbsoluteMinimum >
                parsed->steeringAbsoluteMaximum ||
        parsed->steeringOffsetMinimum > parsed->steeringOffsetMaximum) {
        return "a steering minimum is above its maximum";
    }
    return std::nullopt;
}

std::unique_ptr<InputMutator> CreateInputInsertionMutator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error = ValidateInputInsertionSettings(
                settings, tickDurationMs)) throw std::invalid_argument(*error);
    return std::make_unique<InputInsertionMutator>(*ParseSettings(settings));
}

}  // namespace forevertas
