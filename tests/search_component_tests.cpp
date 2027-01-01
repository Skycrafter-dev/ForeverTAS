#include "app/rolling_throughput.h"
#include "conditions/condition_catalog.h"
#include "evaluators/iteration_evaluator.h"
#include "evaluators/scripted_target_evaluator.h"
#include "evaluators/time_evaluator.h"
#include "input_timeline_time.h"
#include "mutations/composite_input_mutator.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "mutations/modifier_utils.h"
#include "replay_file_io.h"
#include "mutations/input_insertion_mutator.h"
#include "mutations/smooth_steering_mutator.h"
#include "searches/setting_labels.h"
#include "searches/algorithm_registry.h"
#include "searches/basic_brute_force_search.h"
#include "searches/cuda_batch_calibrator.h"
#include "searches/cuda_calibration_safety.h"
#include "searches/cuda_search_configuration.h"
#include "searches/option_settings_utils.h"
#include "searches/parity_score.h"
#include "searches/search_runner.h"
#include "searches/result_input_script.h"
#include "searches/tree_search.h"
#include "searches/gpu_segment_escalation.h"
#include "time_format.h"
#include "speed_format.h"
#include <forevervalidator/experimental/search_limits.h>

#include <algorithm>
#include <array>
#include "numeric_locale_guard.h"
#include "turkish_locale_guard.h"

#include <clocale>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

using forevertas::AnalogInputState;
using forevertas::EvaluationSample;
using forevertas::InputMutator;
using forevertas::MutationRequest;
using forevertas::MutationResult;
using forevertas::OptionSettings;
using forevertas::SandboxInputAction;
using forevertas::SandboxInputEvent;
using forevervalidator::experimental::PhysicsSandboxInputValueKind;
using forevervalidator::experimental::PhysicsSandboxStateView;
using forevervalidator::experimental::PhysicsSandboxSwitchState;

bool Check(bool condition, const char *message) {
    if (!condition) std::cerr << message << '\n';
    return condition;
}

void ApplyOverrides(
        OptionSettings *settings,
        std::initializer_list<std::pair<const char *, const char *>> overrides) {
    for (const auto &[key, value] : overrides) {
        (*settings)[key] = value;
    }
}

bool ModifierAcceptsDotDecimals(
        const char *id,
        std::initializer_list<std::pair<const char *, const char *>> overrides) {
    const auto *const registration = forevertas::FindModifier(id);
    if (registration == nullptr) return false;
    OptionSettings settings = registration->defaultSettings;
    ApplyOverrides(&settings, overrides);
    return !registration->validateSettings(settings, 10u) &&
            registration->create(settings, 10u) != nullptr;
}

bool EvaluatorAcceptsDotDecimals(
        const char *id,
        std::initializer_list<std::pair<const char *, const char *>> overrides) {
    const auto *const registration = forevertas::FindEvaluationTarget(id);
    if (registration == nullptr) return false;
    OptionSettings settings = registration->defaultSettings;
    ApplyOverrides(&settings, overrides);
    return !registration->validateSettings(settings, 10u) &&
            registration->create(settings, 10u) != nullptr;
}

SandboxInputEvent Analog(std::int32_t timeMs,
                         SandboxInputAction action,
                         AnalogInputState value) {
    SandboxInputEvent event;
    event.timeMs = timeMs;
    event.action = action;
    event.value.kind = PhysicsSandboxInputValueKind::Analog;
    event.value.analog = value;
    return event;
}

SandboxInputEvent Steering(std::int32_t timeMs,
                           AnalogInputState value) {
    return Analog(timeMs, SandboxInputAction::Steer, value);
}

SandboxInputEvent Switch(std::int32_t timeMs,
                         SandboxInputAction action,
                         bool pressed) {
    SandboxInputEvent event;
    event.timeMs = timeMs;
    event.action = action;
    event.value.kind = PhysicsSandboxInputValueKind::Switch;
    event.value.switchState = pressed
            ? PhysicsSandboxSwitchState::Pressed
            : PhysicsSandboxSwitchState::Released;
    return event;
}

bool AllAnalogInputsValid(
        const std::vector<SandboxInputEvent> &events) {
    for (const SandboxInputEvent &event : events) {
        if (event.value.kind == PhysicsSandboxInputValueKind::Analog &&
            !forevervalidator::IsAnalogInputStateValid(
                    event.value.analog)) {
            return false;
        }
    }
    return true;
}

bool SameEvents(const std::vector<SandboxInputEvent> &left,
                const std::vector<SandboxInputEvent> &right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0u; index < left.size(); ++index) {
        if (!forevertas::SameInputEvent(left[index], right[index])) return false;
    }
    return true;
}

std::unique_ptr<forevertas::IterationEvaluator> Evaluator(
        const char *id,
        const OptionSettings *overrideSettings = nullptr) {
    const auto *const registration = forevertas::FindEvaluationTarget(id);
    if (registration == nullptr) return {};
    const OptionSettings &settings = overrideSettings == nullptr
            ? registration->defaultSettings
            : *overrideSettings;
    return registration->create(settings, 10u);
}


bool TestInputOnlyTimelineTimeOrigin() {
    const auto firstInput =
            forevertas::SimulationTimelineTimeFromUserTime(
                    0, forevertas::kInputTimelineTickDurationMs);
    const auto laterInput =
            forevertas::SimulationTimelineTimeFromUserTime(
                    1000, forevertas::kInputTimelineTickDurationMs);
    bool okay = Check(firstInput && *firstInput == 10 &&
                              laterInput && *laterInput == 1010,
                      "user timeline times were not shifted by one tick");
    okay &= Check(
            forevertas::UserTimelineTimeFromSimulationTime(
                    10, forevertas::kInputTimelineTickDurationMs) == 0 &&
                    forevertas::UserTimelineTimeFromSimulationTime(
                            1010,
                            forevertas::kInputTimelineTickDurationMs) == 1000,
            "simulation timeline times did not map back to the user origin");

    const OptionSettings sample{{"minTimeMs", "0"},
                                {"maxTimeMs", "1000"},
                                {"maxTimeShiftMs", "50"},
                                {"radiusMs", "200"},
                                {"maxSteerHoldMs", "300"}};
    const auto converted =
            forevertas::SimulationInputSettingsFromUserTimeline(
                    sample, forevertas::kInputTimelineTickDurationMs);
    okay &= Check(converted && converted->at("minTimeMs") == "10" &&
                              converted->at("maxTimeMs") == "1010" &&
                              converted->at("maxTimeShiftMs") == "50" &&
                              converted->at("radiusMs") == "200" &&
                              converted->at("maxSteerHoldMs") == "300",
                      "timeline conversion changed a duration setting");

    const auto verifyInputSettings = [&okay](const OptionSettings &settings) {
        const auto simulation =
                forevertas::SimulationInputSettingsFromUserTimeline(
                        settings,
                        forevertas::kInputTimelineTickDurationMs);
        if (!simulation) {
            okay &= Check(false,
                          "registered settings could not be timeline-converted");
            return;
        }
        for (const auto &[key, value] : settings) {
            if (forevertas::IsInputTimelineTimeSetting(key)) {
                const auto parsed = forevertas::ParseSignedDecimal(value);
                okay &= Check(parsed &&
                                      simulation->at(key) ==
                                              std::to_string(*parsed + 10),
                              "a registered absolute time was not shifted");
            } else {
                okay &= Check(simulation->at(key) == value,
                              "a registered non-time setting was shifted");
            }
        }
    };
    for (const auto &registration : forevertas::ModifierRegistry()) {
        verifyInputSettings(registration.defaultSettings);
    }

    const std::string largestAlignedTime =
            "9223372036854775800";
    const auto *const stuntRegistration =
            forevertas::FindEvaluationTarget(
                    forevertas::kStuntPointsEvaluationId);
    OptionSettings evaluationSettings =
            stuntRegistration->defaultSettings;
    evaluationSettings["targetTimeMs"] = largestAlignedTime;
    okay &= Check(
            !stuntRegistration->validateSettings(
                    evaluationSettings,
                    forevertas::kInputTimelineTickDurationMs),
            "a large non-input evaluation time was treated as an offset input "
            "time");
    const auto largeTimeEvaluator = stuntRegistration->create(
            evaluationSettings,
            forevertas::kInputTimelineTickDurationMs);
    const forevertas::EvaluationPlan largeTimePlan =
            largeTimeEvaluator->Plan(10000, 1010, 10u);
    okay &= Check(
            largeTimePlan.startTimeMs == 9223372036854775800ll &&
                    largeTimePlan.endTimeMs == 9223372036854775800ll,
            "a large non-input evaluation time was not preserved");

    const auto *const modifierRegistration = forevertas::FindModifier(
            forevertas::kRandomSteeringModifierId);
    OptionSettings inputSettings = modifierRegistration->defaultSettings;
    inputSettings["minTimeMs"] = largestAlignedTime;
    inputSettings["maxTimeMs"] = largestAlignedTime;
    okay &= Check(
            modifierRegistration->validateSettings(
                    inputSettings,
                    forevertas::kInputTimelineTickDurationMs)
                    .has_value(),
            "an overflowing input time offset was accepted");
    return okay;
}

bool TestHumanDurationFormatting() {
    for (const auto &[milliseconds, expected] :
         {std::pair{0.0, "00:00:00.000000"}, {103.751, "00:00:00.103751"},
          {103.752, "00:00:00.103752"}, {59999.9996, "00:01:00.000000"}}) {
        if (!Check(forevertas::FormatInterpolatedTimeMilliseconds(milliseconds) == expected,
                   "interpolated time lost fractional milliseconds or rounded incorrectly")) {
            return false;
        }
    }
    for (const auto &[milliseconds, expected] :
         {std::pair{0.0, "00:00:00.00"}, {500.0, "00:00:00.50"},
          {50.0, "00:00:00.05"}, {13.0, "00:00:00.013"},
          {1000.0, "00:00:01.00"}, {59999.8, "00:01:00.00"}}) {
        if (!Check(forevertas::FormatRaceTimeMilliseconds(milliseconds) == expected,
                   "race timestamps must retain at least two fractional digits")) {
            return false;
        }
    }
    bool okay = Check(
            forevertas::FormatHumanDurationMilliseconds(0.0) ==
                    "00:00:00",
            "zero duration formatting was incorrect");
    okay &= Check(
            forevertas::FormatHumanDurationMilliseconds(13500.0) ==
                    "00:00:13.5",
            "trailing duration zeroes were not trimmed");
    okay &= Check(
            forevertas::FormatHumanDurationMilliseconds(13.0) ==
                    "00:00:00.013",
            "millisecond duration formatting was incorrect");
    okay &= Check(
            forevertas::FormatHumanDurationMilliseconds(3723004.0) ==
                    "01:02:03.004",
            "hour duration formatting was incorrect");
    okay &= Check(
            forevertas::FormatHumanDurationNanoseconds(1234567890u) ==
                    "1.234567890",
            "sub-minute nanosecond formatting was incorrect");
    okay &= Check(
            forevertas::FormatHumanDurationNanoseconds(
                    62000000003u) ==
                    "1:02.000000003",
            "minute nanosecond formatting was incorrect");
    okay &= Check(
            forevertas::FormatHumanDurationNanoseconds(
                    3723000000004u) ==
                    "1:02:03.000000004",
            "hour nanosecond formatting was incorrect");
    okay &= Check(
            forevertas::FormatFixedDurationMilliseconds(0u) ==
                            "00:00:00.000" &&
                    forevertas::FormatFixedDurationMilliseconds(3723004u) ==
                            "01:02:03.004" &&
                    forevertas::FormatFixedSplitMilliseconds(1450u) ==
                            "1.450" &&
                    forevertas::FormatFixedSplitMilliseconds(7410u) ==
                            "7.410",
            "fixed millisecond formatting was incorrect");
    okay &= Check(
            forevertas::FormatSignificantDurationMilliseconds(0u) == "0" &&
                    forevertas::FormatSignificantDurationMilliseconds(
                            14500u) == "14.5" &&
                    forevertas::FormatSignificantDurationMilliseconds(
                            741000u) == "12:21" &&
                    forevertas::FormatSignificantDurationMilliseconds(
                            3723450u) == "1:02:03.45" &&
                    forevertas::FormatSignificantDurationMilliseconds(
                            5u) == "0.005" &&
                    forevertas::FormatSignificantDurationMilliseconds(
                            10u) == "0.01",
            "significant duration formatting was incorrect");
    return okay;
}

bool TestDenseNormalization() {
    std::vector<SandboxInputEvent> events;
    std::vector<SandboxInputEvent> expected;
    std::vector<forevertas::ParsedInputCommand> commands;
    for (int index = 100000; index > 0; --index) {
        const auto first = Steering(index * 10, 1000);
        const auto other = Switch(index * 10, SandboxInputAction::Accelerate, true);
        const auto last = Steering(index * 10, -2000);
        for (const auto &event : {first, other, last}) {
            events.push_back(event);
            commands.push_back({event.timeMs - 10, event.action, event.value, 1u});
        }
    }
    for (int index = 1; index <= 100000; ++index) {
        expected.push_back(Steering(index * 10, -2000));
        expected.push_back(Switch(index * 10, SandboxInputAction::Accelerate, true));
    }
    forevertas::NormalizeInputEvents(events, 10u);
    const auto baseline = forevertas::BuildInputScriptBaseline({}, commands, 10u);
    const auto matches = [&](const auto &actual) {
        return actual.size() == expected.size() &&
                std::equal(actual.begin(), actual.end(), expected.begin(),
                           forevertas::SameInputEvent);
    };
    return Check(matches(events) && baseline && matches(baseline.events),
                 "dense normalization lost last-write values or same-tick action order");
}

bool TestMutableSuffixNormalization() {
    const std::vector<SandboxInputEvent> baseline{
            Steering(90, 1234),
            Switch(70, SandboxInputAction::Accelerate, true),
            Steering(80, -4321),
            Steering(100, 1000),
            Steering(110, 2000)};
    std::vector<SandboxInputEvent> iteration{
            Steering(90, 65536),
            Switch(70, SandboxInputAction::Accelerate, true),
            Steering(80, -4321),
            Steering(100, 1000),
            Steering(110, 2000),
            Steering(50, 9999),
            Steering(115, 70000),
            Steering(110, 3000)};

    forevertas::NormalizeMutableInputEvents(
            iteration, baseline, 10u, 100);

    bool okay = Check(iteration.size() == 5u,
                      "mutable suffix normalization returned the wrong size");
    okay &= Check(forevertas::SameInputEvent(iteration[0], baseline[0]) &&
                          forevertas::SameInputEvent(iteration[1], baseline[1]) &&
                          forevertas::SameInputEvent(iteration[2], baseline[2]),
                  "immutable input prefix was reordered or rewritten");
    okay &= Check(iteration[3].timeMs == 100 &&
                          iteration[3].value.analog == 1000 &&
                          iteration[4].timeMs == 110 &&
                          iteration[4].value.analog == 3000,
                  "mutable input suffix was not normalized independently");
    return okay;
}

bool TestEvaluationTargets() {
    bool okay = true;

    {
        constexpr std::array<const char *, 3> windowTargetIds{
                forevertas::kVelocityEvaluationId,
                forevertas::kPointTargetEvaluationId,
                forevertas::kPoseTargetEvaluationId};
        for (const char *const id : windowTargetIds) {
            const auto *const registration =
                    forevertas::FindEvaluationTarget(id);
            OptionSettings settings = registration->defaultSettings;
            settings["minTimeMs"] = "0";
            settings["maxTimeMs"] = "20";
            std::unique_ptr<forevertas::IterationEvaluator> evaluator =
                    registration->create(settings, 10u);
            const forevertas::EvaluationPlan plan =
                    evaluator->Plan(10000, 0, 10u);
            okay &= Check(
                    plan.startTimeMs == 0 &&
                            plan.endTimeMs == 20,
                    "an evaluation time frame received the input one-tick "
                    "offset");
            settings["minTimeMs"] = "-10";
            okay &= Check(
                    registration->validateSettings(settings, 10u).has_value(),
                    "a negative evaluation time frame was accepted");
        }
    }

    {
        auto evaluator = Evaluator(forevertas::kVelocityEvaluationId);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView state;
        state.timeMs = 1000u;
        state.car.linearSpeed = {3.0f, 4.0f, 12.0f};
        const auto sample = session->Observe(std::nullopt, state);
        okay &= Check(sample && std::abs(sample->score - 13.0) < 1e-9 &&
                              sample->description.Text().find("46.8 km/h (13 m/s)") != std::string::npos &&
                              forevertas::FormatDisplaySpeed(-10.0) == "-36 km/h (-10 m/s)" &&
                              forevertas::FormatDisplaySpeed(0.0) == "0 km/h (0 m/s)",
                      "velocity target returned the wrong total speed");
    }

    {
        const auto *const velocity = forevertas::FindEvaluationTarget(forevertas::kVelocityEvaluationId);
        auto settings = velocity->defaultSettings;
        settings.erase("holdTicks");
        settings.erase("holdDropPercent");
        const auto observe = [](auto &session, std::uint64_t time, float kmh) {
            PhysicsSandboxStateView state;
            state.timeMs = time;
            state.car.linearSpeed = {kmh / 3.6f, 0.0f, 0.0f};
            return session->Observe(std::nullopt, state);
        };
        auto legacy = velocity->create(settings, 10u)->CreateSession();
        const auto legacyPeak = observe(legacy, 1010u, 600.0f);
        okay &= Check(legacyPeak && std::abs(legacyPeak->score * 3.6 - 600.0) < 1e-4,
                      "old settings stopped accepting an instant velocity peak");

        settings["holdTicks"] = "2";
        for (const char *const drop : {"0", "10"}) {
            settings["holdDropPercent"] = drop;
            auto held = velocity->create(settings, 10u)->CreateSession();
            okay &= Check(!observe(held, 1000u, 250.0f), "one tick confirmed a hold");
            const auto peak = observe(held, 1010u, 600.0f);
            okay &= Check(peak && std::abs(peak->score * 3.6 - 250.0) < 1e-4 &&
                                  peak->timeMs == 1010.0,
                          "a one-tick 250 -> 600 -> 250 spike inflated the score");
            okay &= Check(!observe(held, 1020u, 250.0f),
                          "a one-tick uber confirmed on its collapse");
            okay &= Check(observe(held, 1030u, 480.0f).has_value(), "a new window did not reopen");
            auto restored = held->Clone();
            const auto sustained = observe(restored, 1040u, 480.0f);
            okay &= Check(sustained && std::abs(sustained->score * 3.6 - 480.0) < 1e-4 &&
                                  sustained->description.Text().find("Sustained velocity") != std::string::npos,
                          "a genuine adjacent event lost its restored prefix");
            okay &= Check(!observe(held, 1050u, 470.0f),
                          "a condition-rejected tick was bridged across branches");
        }

        settings["holdTicks"] = "3";
        auto tolerant = velocity->create(settings, 10u)->CreateSession();
        okay &= Check(!observe(tolerant, 1000u, 300.0f) &&
                      !observe(tolerant, 1010u, 292.0f),
                      "an unfinished hold at the horizon produced a score");
        const auto minimum = observe(tolerant, 1020u, 275.0f);
        okay &= Check(minimum && std::abs(minimum->score * 3.6 - 275.0) < 1e-4 &&
                                  minimum->timeMs == 1020.0,
                      "the 10% hold should rank the real minimum on its confirmation tick");
        const auto gpuConfig = forevertas::BuildCudaEvaluator({velocity->id, settings}, 10u);
        const auto *packed = gpuConfig
                ? std::get_if<forevervalidator::experimental::PhysicsSandboxCudaVelocityEvaluator>(&*gpuConfig)
                : nullptr;
        okay &= Check(packed && packed->holdTicks == 3u && packed->holdAllowedDrop == 0.1,
                      "GPU velocity hold settings did not pack correctly");

        settings["holdTicks"] = "16";
        auto maximum = velocity->create(settings, 10u)->CreateSession();
        for (unsigned tick = 0u; tick < 40u; ++tick) {
            const auto sample = observe(maximum, 1000u + tick * 10u, 200.0f);
            okay &= Check(sample.has_value() == (tick >= 15u),
                          "velocity hold ring wrap lost or duplicated a sample");
        }
        settings["holdTicks"] = "17";
        okay &= Check(velocity->validateSettings(settings, 10u).has_value(),
                      "overlong velocity hold was accepted");
        settings["holdTicks"] = "2";
        settings["holdDropPercent"] = "100.01";
        okay &= Check(velocity->validateSettings(settings, 10u).has_value(),
                      "out-of-range velocity hold drop was accepted");

        settings["holdDropPercent"] = "10";
        settings["mode"] = "projected";
        auto projected = velocity->create(settings, 10u)->CreateSession();
        okay &= Check(!observe(projected, 1000u, -100.0f), "projected hold confirmed early");
        const auto reverse = observe(projected, 1010u, -105.0f);
        okay &= Check(reverse && std::abs(reverse->score * 3.6 + 105.0) < 1e-4,
                      "negative projected hold was not filtered/ranked by a magnitude tolerance");

        settings["directionMode"] = "point";
        settings["x"] = "10";
        settings["alignmentEnabled"] = "true";
        settings["minAlignmentPercent"] = "87";  // about 30 degrees
        settings["holdDropPercent"] = "0";
        auto towardsPoint = velocity->create(settings, 10u)->CreateSession();
        PhysicsSandboxStateView aimed;
        aimed.timeMs = 1000u;
        aimed.car.position = {0.0f, 0.0f, 0.0f};
        aimed.car.linearSpeed = {15.0f, 0.0f, 0.0f};
        okay &= Check(!towardsPoint->Observe(std::nullopt, aimed),
                      "aligned towards-point peak confirmed before its second tick");
        aimed.timeMs = 1010u;
        aimed.car.linearSpeed = {20.0f, 0.0f, 20.0f};  // 45 degrees from +X
        okay &= Check(!towardsPoint->Observe(std::nullopt, aimed),
                      "a fast but misaligned tick confirmed the aligned peak");
        aimed.timeMs = 1020u;
        aimed.car.position = {10.0f, 0.0f, 5.0f};  // point is now along -Z
        aimed.car.linearSpeed = {0.0f, 0.0f, -14.0f};
        okay &= Check(!towardsPoint->Observe(std::nullopt, aimed),
                      "a towards-point hold bridged a misaligned tick");
        aimed.timeMs = 1030u;
        aimed.car.linearSpeed.z = -16.0f;
        const auto towards = towardsPoint->Observe(std::nullopt, aimed);
        okay &= Check(towards && towards->score == 14.0 && towards->timeMs == 1030.0,
                      "towards-point hold did not use the updated travel direction");
    }

    {
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kVelocityEvaluationId)->defaultSettings;
        settings["mode"] = "projected";
        settings["directionX"] = "1";
        settings["directionY"] = "0";
        settings["directionZ"] = "0";
        settings["alignmentEnabled"] = "true";
        settings["minAlignmentPercent"] = "80";
        auto evaluator = Evaluator(
                forevertas::kVelocityEvaluationId, &settings);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView state;
        state.timeMs = 1000u;
        state.car.linearSpeed = {10.0f, 1.0f, 0.0f};
        const auto accepted = session->Observe(std::nullopt, state);
        state.car.linearSpeed = {1.0f, 10.0f, 0.0f};
        const auto rejected = session->Observe(std::nullopt, state);
        okay &= Check(accepted && std::abs(accepted->score - 10.0) < 1e-9,
                      "projected velocity was incorrect");
        okay &= Check(!rejected,
                      "velocity alignment threshold did not reject a sample");

        // Projection and its optional eligibility filter must be independent.
        settings["alignmentEnabled"] = "false";
        const auto unrestricted = Evaluator(forevertas::kVelocityEvaluationId, &settings);
        const auto offAxis = unrestricted->CreateSession()->Observe(std::nullopt, state);
        state.car.linearSpeed = {-10.0f, 0.0f, 0.0f};
        const auto reverse = unrestricted->CreateSession()->Observe(std::nullopt, state);
        okay &= Check(offAxis && offAxis->score == 1.0 && reverse && reverse->score == -10.0,
                      "disabled alignment still rejected projected velocity samples");

        const auto cuda = forevertas::BuildCudaEvaluator(
                {forevertas::kVelocityEvaluationId, settings}, 10u);
        const auto *const packed = cuda
                ? std::get_if<forevervalidator::experimental::PhysicsSandboxCudaVelocityEvaluator>(&*cuda)
                : nullptr;
        okay &= Check(packed && packed->projected && !packed->alignmentEnabled &&
                              packed->minimumAlignment < -1.0,
                      "GPU descriptor retained a disabled velocity cutoff");
    }

    {
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kPointTargetEvaluationId)->defaultSettings;
        settings["x"] = "5";
        auto evaluator = Evaluator(
                forevertas::kPointTargetEvaluationId, &settings);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView state;
        state.timeMs = 1000u;
        state.car.position = {2.0f, 0.0f, 0.0f};
        const auto sample = session->Observe(std::nullopt, state);
        okay &= Check(sample && std::abs(sample->score - 3.0) < 1e-9,
                      "point target returned the wrong distance");
    }

    {
        auto evaluator = Evaluator(forevertas::kPoseTargetEvaluationId);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView state;
        state.timeMs = 1000u;
        state.car.rotationW = 1.0f;
        const auto sample = session->Observe(std::nullopt, state);
        okay &= Check(sample && std::abs(sample->score) < 1e-9,
                      "matching pose did not produce zero error");
    }

    {
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kPoseTargetEvaluationId)->defaultSettings;
        settings["yawDegrees"] = "20";
        settings["pitchDegrees"] = "10";
        settings["rollDegrees"] = "30";
        auto evaluator = Evaluator(
                forevertas::kPoseTargetEvaluationId, &settings);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView state;
        state.timeMs = 1000u;
        state.car.rotationX = 0.12767944f;
        state.car.rotationY = 0.14487813f;
        state.car.rotationZ = 0.23929833f;
        state.car.rotationW = 0.95154852f;
        const auto sample = session->Observe(std::nullopt, state);
        okay &= Check(sample && std::abs(sample->score) < 2e-4,
                      "Y-up yaw/pitch/roll pose produced rotation error");
    }

    {
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kVolumeEntryEvaluationId)->defaultSettings;
        settings["sizeX"] = "2";
        settings["sizeY"] = "2";
        settings["sizeZ"] = "2";
        auto evaluator = Evaluator(
                forevertas::kVolumeEntryEvaluationId, &settings);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView previous;
        previous.timeMs = 100u;
        previous.car.position = {-10.0f, 0.0f, 0.0f};
        PhysicsSandboxStateView current = previous;
        current.timeMs = 110u;
        current.car.position = {0.0f, 0.0f, 0.0f};
        const auto sample = session->Observe(previous, current);
        okay &= Check(sample && session->IsComplete() &&
                              std::abs(sample->timeMs - 109.0) < 1e-9,
                      "volume entry interpolation was incorrect");
        okay &= Check(!session->Observe(previous, current),
                      "completed volume session emitted another sample");

        session = evaluator->CreateSession();
        previous.car.position = {-10.0f, 5.0f, 0.0f};
        current.car.position = {10.0f, 6.0f, 0.0f};
        okay &= Check(!session->Observe(previous, current) && !session->IsComplete(),
                      "disjoint swept segment entered the volume");
        // A condition-rejected crossing is not passed to Observe. It must not
        // prevent a later eligible crossing from completing this candidate.
        previous.car.position = {-10.0f, 0.0f, 0.0f};
        current.car.position = {0.0f, 0.0f, 0.0f};
        okay &= Check(session->Observe(previous, current) && session->IsComplete(),
                      "later eligible volume crossing did not complete");
    }

    {
        // Fastest entry: the speed at the interpolated entry, and only a
        // car seen entering counts.
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kVolumeEntryEvaluationId)->defaultSettings;
        settings["sizeX"] = "2";
        settings["sizeY"] = "2";
        settings["sizeZ"] = "2";
        settings["measure"] = "speed";
        auto evaluator = Evaluator(
                forevertas::kVolumeEntryEvaluationId, &settings);
        PhysicsSandboxStateView previous;
        previous.timeMs = 100u;
        previous.car.position = {-10.0f, 0.0f, 0.0f};
        previous.car.linearSpeed = {10.0f, 0.0f, 0.0f};
        PhysicsSandboxStateView current = previous;
        current.timeMs = 110u;
        current.car.position = {0.0f, 0.0f, 0.0f};
        current.car.linearSpeed = {20.0f, 0.0f, 0.0f};
        auto session = evaluator->CreateSession();
        const auto sample = session->Observe(previous, current);
        okay &= Check(sample && std::abs(sample->score - 19.0) < 1e-6 &&
                              std::abs(sample->timeMs - 109.0) < 1e-9,
                      "volume entry speed was incorrect");
        auto restored = evaluator->CreateSession();
        okay &= Check(!restored->Observe(std::nullopt, current),
                      "a car already inside counted as a fast entry");
        okay &= Check(!restored->Observe(current, current),
                      "a car staying inside counted as a fast entry");
        if (sample) {
            forevertas::EvaluationSample slower = *sample;
            slower.score = 15.0;
            okay &= Check(evaluator->IsBetter(*sample, slower) &&
                                  !evaluator->LatestImprovingTimeMs(*sample),
                          "a faster entry did not win");
        }

        OptionSettings custom =
                forevertas::FindEvaluationTarget(
                        forevertas::kCustomVolumeEntryEvaluationId)
                        ->defaultSettings;
        custom["measure"] = "speed";
        auto customEvaluator = Evaluator(
                forevertas::kCustomVolumeEntryEvaluationId, &custom);
        PhysicsSandboxStateView inside;
        inside.timeMs = 100u;
        inside.car.position = {0.0f, 1.0f, 0.0f};
        auto customSession = customEvaluator->CreateSession();
        okay &= Check(!customSession->Observe(std::nullopt, inside),
                      "a car already inside a custom volume counted as an "
                      "entry");
    }

    {
        // Velocity towards a point: the direction follows the car.
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kVelocityEvaluationId)->defaultSettings;
        settings["mode"] = "projected";
        settings["directionMode"] = "point";
        settings["x"] = "10";
        settings["y"] = "0";
        settings["z"] = "10";
        auto evaluator = Evaluator(
                forevertas::kVelocityEvaluationId, &settings);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView state;
        state.timeMs = 1000u;
        state.car.position = {10.0f, 0.0f, 0.0f};
        state.car.linearSpeed = {6.0f, 0.0f, 8.0f};
        const auto sample = session->Observe(std::nullopt, state);
        okay &= Check(sample && std::abs(sample->score - 8.0) < 1e-6,
                      "velocity towards a point was incorrect");
    }

    {
        // Pose axis weights: 0 ignores an axis; all at 100 is the plain
        // distance and angle.
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kPoseTargetEvaluationId)->defaultSettings;
        settings["rotationWeightPercent"] = "50";
        PhysicsSandboxStateView state;
        state.timeMs = 1000u;
        state.car.position = {3.0f, 4.0f, 0.0f};
        // 20 degrees of yaw.
        state.car.rotationY = 0.17364818f;
        state.car.rotationW = 0.98480775f;
        const auto score = [&](const OptionSettings &values) {
            auto evaluator = Evaluator(
                    forevertas::kPoseTargetEvaluationId, &values);
            const auto sample =
                    evaluator->CreateSession()->Observe(std::nullopt, state);
            return sample ? sample->score : -1.0;
        };
        const double yaw = 20.0 * 3.14159265358979323846 / 180.0;
        okay &= Check(std::abs(score(settings) - (0.5 * 5.0 + 0.5 * yaw)) < 1e-5,
                      "default pose weights changed the pose error");
        OptionSettings weighted = settings;
        weighted["weightX"] = "0";
        weighted["weightYaw"] = "0";
        okay &= Check(std::abs(score(weighted) - 0.5 * 4.0) < 1e-5,
                      "pose axis weights were not applied");
        weighted["weightRoll"] = "101";
        okay &= Check(forevertas::FindEvaluationTarget(
                              forevertas::kPoseTargetEvaluationId)
                              ->validateSettings(weighted, 10u)
                              .has_value(),
                      "a pose axis weight above 100 was accepted");
    }

    {
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kCustomVolumeEntryEvaluationId)
                        ->defaultSettings;
        auto evaluator = Evaluator(
                forevertas::kCustomVolumeEntryEvaluationId, &settings);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView previous;
        previous.timeMs = 100u;
        previous.car.position = {-10.0f, 1.0f, 0.0f};
        PhysicsSandboxStateView current = previous;
        current.timeMs = 110u;
        current.car.position = {10.0f, 1.0f, 0.0f};
        const auto sample = session->Observe(previous, current);
        okay &= Check(
                sample && std::abs(sample->timeMs - 103.75) < 1e-9 &&
                        sample->description == "Custom volume entry time: 00:00:00.103750",
                "custom volume outside-to-outside interpolation was "
                "incorrect");
        settings["plane"] = "xy";
        settings["polygon"] = "-1,-1;1,-1;1,1;-1,1";
        settings["depth"] = "2";
        evaluator = Evaluator(
                forevertas::kCustomVolumeEntryEvaluationId, &settings);
        session = evaluator->CreateSession();
        previous.car.position = {0.0f, 0.0f, -1.0f};
        current.car.position = {0.0f, 0.0f, 3.0f};
        const auto xySample = session->Observe(previous, current);
        okay &= Check(
                xySample && std::abs(xySample->timeMs - 102.5) < 1e-9,
                "custom XY volume interpolation was incorrect");
        settings["plane"] = "yz";
        evaluator = Evaluator(
                forevertas::kCustomVolumeEntryEvaluationId, &settings);
        session = evaluator->CreateSession();
        previous.car.position = {-1.0f, 0.0f, 0.0f};
        current.car.position = {3.0f, 0.0f, 0.0f};
        const auto yzSample = session->Observe(previous, current);
        okay &= Check(
                yzSample && std::abs(yzSample->timeMs - 102.5) < 1e-9,
                "custom YZ volume interpolation was incorrect");
        settings["polygon"] = "0,0;4,4;0,4;4,0";
        const auto *const registration = forevertas::FindEvaluationTarget(
                forevertas::kCustomVolumeEntryEvaluationId);
        okay &= Check(
                registration->validateSettings(settings, 10u).has_value(),
                "self-intersecting custom polygon was accepted");
        settings["polygon"] = "0,0;10000001,0;0,1";
        okay &= Check(
                registration->validateSettings(settings, 10u).has_value(),
                "out-of-range custom polygon was accepted");
    }

    {
        auto evaluator = Evaluator(
                forevertas::kPreciseFinishTimeEvaluationId);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView previous;
        previous.timeMs = 1230u;
        PhysicsSandboxStateView current = previous;
        current.timeMs = 1240u;
        current.raceCompleted = true;
        current.finishTimeMs = 1234u;
        current.finishTime =
                forevervalidator::FinishTimeEstimate{
                        1234567889u,
                        1234567890u,
                        1234567890u};
        const auto sample = session->Observe(previous, current);
        okay &= Check(
                sample && sample->score == 1234567890.0 &&
                        std::abs(sample->timeMs - 1234.56789) < 1e-9,
                "precise finish target ignored the inclusive upper bound");
        okay &= Check(sample &&
                              sample->description ==
                                      "Precise finish time: 1.234567890",
                      "precise finish target did not show nanoseconds");
        auto laterSession = evaluator->CreateSession();
        current.finishTime =
                forevervalidator::FinishTimeEstimate{
                        1234567890u,
                        1234567891u,
                        1234567891u};
        const auto laterSample =
                laterSession->Observe(previous, current);
        okay &= Check(
                sample && laterSample &&
                        evaluator->IsBetter(*sample, *laterSample),
                "precise finish target did not rank within-tick nanoseconds");
        auto tickOnlySession = evaluator->CreateSession();
        current.finishTime.reset();
        okay &= Check(
                !tickOnlySession->Observe(previous, current),
                "precise finish target fell back to tick time");
    }

    {
        OptionSettings settings =
                forevertas::FindEvaluationTarget(
                        forevertas::kStuntPointsEvaluationId)->defaultSettings;
        settings["targetTimeMs"] = "2500";
        auto evaluator = Evaluator(
                forevertas::kStuntPointsEvaluationId, &settings);
        const forevertas::EvaluationPlan plan =
                evaluator->Plan(10000, 1010, 10u);
        auto session = evaluator->CreateSession();
        PhysicsSandboxStateView previous;
        previous.timeMs = 2490u;
        previous.stuntsScore = 999u;
        PhysicsSandboxStateView current = previous;
        current.timeMs = 2500u;
        current.stuntsScore = 250u;
        const auto sample = session->Observe(previous, current);
        EvaluationSample incumbent{249.0, 2500.0, {}};
        okay &= Check(
                plan.startTimeMs == 2500 &&
                        plan.endTimeMs == 2500,
                "stunt target time received the input one-tick offset");
        okay &= Check(
                sample && sample->score == 250.0 &&
                        sample->timeMs == 2500.0 &&
                        sample->description.Text().find("Stunt points: 250") == 0u,
                "stunt target did not use the deadline's monotonic score");
        okay &= Check(
                sample && evaluator->IsBetter(*sample, incumbent) &&
                        !evaluator->IsBetter(incumbent, *sample),
                "stunt target did not rank the highest score first");
        current.stuntsScore.reset();
        const auto noPoints = evaluator->CreateSession()->Observe(
                previous, current);
        okay &= Check(
                noPoints && noPoints->score == 0.0 &&
                        noPoints->description.Text().find("Stunt points: 0") == 0u,
                "an absent stunt score was not treated as zero points");
        settings["targetTimeMs"] = "2501";
        const auto *const registration =
                forevertas::FindEvaluationTarget(
                        forevertas::kStuntPointsEvaluationId);
        okay &= Check(
                registration->validateSettings(settings, 10u).has_value(),
                "stunt target accepted a time between physics ticks");
    }

    return okay;
}

class AppendSteeringMutator final : public InputMutator {
public:
    explicit AppendSteeringMutator(AnalogInputState value)
        : value_(value) {}

    MutationResult Mutate(const MutationRequest &request) const override {
        std::vector<SandboxInputEvent> inputs = request.baselineInputs;
        inputs.push_back(Steering(1000, value_));
        return {inputs, 1u};
    }

    std::int64_t EarliestMutationTimeMs() const override { return 1000; }
    forevertas::MutationTimeRange AffectedTimeRange() const override {
        return {1000, 1000};
    }

private:
    AnalogInputState value_;
};

class NoOpMutator final : public InputMutator {
public:
    MutationResult Mutate(const MutationRequest &request) const override {
        return {request.baselineInputs, 0u};
    }
    std::int64_t EarliestMutationTimeMs() const override { return 1000; }
    forevertas::MutationTimeRange AffectedTimeRange() const override {
        return {1000, 1000};
    }
};

bool TestModifierComposition() {
    const std::vector<SandboxInputEvent> baseline{Steering(500, 6554)};
    std::vector<std::unique_ptr<InputMutator>> passes;
    passes.push_back(std::make_unique<AppendSteeringMutator>(13107));
    passes.push_back(std::make_unique<AppendSteeringMutator>(45875));
    forevertas::CompositeInputMutator composite(std::move(passes));
    const MutationResult result = composite.Mutate({baseline, 4u, 0u, 10u});
    bool okay = Check(result.mutationCount > 0u,
                      "composed modifiers reported no effective change");
    okay &= Check(result.inputs.size() == 2u,
                  "normalization did not merge same-tick steering events");
    okay &= Check(result.inputs.back().timeMs == 1000 &&
                          result.inputs.back().value.analog == 45875,
                  "normalization did not keep the last pass value");

    std::vector<std::unique_ptr<InputMutator>> noOpPasses;
    noOpPasses.push_back(std::make_unique<NoOpMutator>());
    forevertas::CompositeInputMutator noOp(std::move(noOpPasses));
    const MutationResult unchanged = noOp.Mutate({baseline, 0u, 0u, 10u});
    okay &= Check(unchanged.mutationCount == 0u &&
                          SameEvents(unchanged.inputs, baseline),
                  "no-op composition was not recognized");
    return okay;
}

bool TestModifierDeterminism() {
    const auto *const registration = forevertas::FindModifier(
            forevertas::kRandomSteeringModifierId);
    if (registration == nullptr) {
        return Check(false, "random steering modifier was not registered");
    }
    OptionSettings settings = registration->defaultSettings;
    settings["minTimeMs"] = "1000";
    settings["maxTimeMs"] = "2000";
    std::unique_ptr<InputMutator> modifier = registration->create(settings, 10u);
    const std::vector<SandboxInputEvent> baseline{
            Steering(1000, -6554),
            Steering(1010, -13107),
            Steering(1500, 19661),
            Steering(2010, 26214),
            Steering(2020, 32768)};
    const MutationResult first = modifier->Mutate({baseline, 7u, 0u, 10u});
    const MutationResult repeated = modifier->Mutate({baseline, 7u, 0u, 10u});
    const MutationResult otherIteration = modifier->Mutate(
            {baseline, 8u, 0u, 10u});
    bool okay = Check(modifier->EarliestMutationTimeMs() == 1010,
                      "an input modifier did not receive the one-tick offset");
    okay &= Check(SameEvents(first.inputs, repeated.inputs),
                      "same seed and iteration index were not deterministic");
    okay &= Check(!SameEvents(first.inputs, otherIteration.inputs),
                  "different iteration indices produced identical inputs");
    okay &= Check(AllAnalogInputsValid(first.inputs) &&
                          AllAnalogInputsValid(otherIteration.inputs),
                  "random steering produced an out-of-range input state");
    okay &= Check(forevertas::SameInputEvent(first.inputs.front(),
                                             baseline.front()) &&
                          forevertas::SameInputEvent(first.inputs.back(),
                                                     baseline.back()),
                  "modifier changed events outside its window");
    return okay;
}

// A change can take the steering from full left to full right (reported: it went up to 65536 only); the result stays
// within full lock, and a larger change, or a value set beyond full lock, is refused.
bool TestSteeringChangeAcrossFullLock() {
    struct Case { const char *id, *low, *high, *setLow, *setHigh; OptionSettings settings; };
    const std::vector<Case> cases{
            {forevertas::kExistingEventPerturbationModifierId, "steerDeltaMin", "steerDeltaMax", "steerAbsoluteMin", "steerAbsoluteMax",
             {{"minCount", "1"}, {"maxCount", "1"}, {"maxTimeShiftMs", "0"}}},
            {forevertas::kSmoothSteeringModifierId, "amplitudeMin", "amplitudeMax", nullptr, nullptr,
             {{"deformationCount", "1"}, {"radiusMs", "0"}}},
            {forevertas::kInputInsertionModifierId, "steerOffsetMin", "steerOffsetMax", "steerAbsoluteMin", "steerAbsoluteMax",
             {{"steerMinCount", "1"}, {"steerMaxCount", "1"}, {"accelerateEnabled", "false"}, {"brakeEnabled", "false"}}}};
    const std::vector<SandboxInputEvent> baseline{Steering(500, -65536)};
    bool okay = true;
    for (const Case &pass : cases) {
        const auto *const registration = forevertas::FindModifier(pass.id);
        if (registration == nullptr) return Check(false, "a steering pass is not registered");
        OptionSettings settings = registration->defaultSettings;
        settings["minTimeMs"] = "100";
        settings["maxTimeMs"] = "1000";
        for (const auto &[key, value] : pass.settings) settings[key] = value;
        settings[pass.low] = settings[pass.high] = "2";
        okay &= Check(!registration->validateSettings(settings, 10u), "a change of twice full lock was refused");
        const auto modifier = registration->create(settings, 10u);
        for (std::uint64_t iteration = 0u; iteration < 32u; ++iteration) {
            const MutationResult result = modifier->Mutate({baseline, iteration, 0u, 10u, 100, false});
            okay &= Check(std::any_of(result.inputs.begin(), result.inputs.end(), [](const SandboxInputEvent &event) {
                              return event.action == SandboxInputAction::Steer && event.value.analog == 65536; }),
                          "a change of twice full lock did not take full left to full right");
            okay &= Check(std::all_of(result.inputs.begin(), result.inputs.end(), [](const SandboxInputEvent &event) {
                              return event.value.analog >= -65536 && event.value.analog <= 65536; }),
                          "a change left full lock");
        }
        settings[pass.high] = "2.01";
        okay &= Check(registration->validateSettings(settings, 10u).has_value(), "a change past twice full lock was taken");
        settings[pass.high] = "2";
        if (pass.setHigh != nullptr) {
            settings[pass.setHigh] = "1.01";
            okay &= Check(registration->validateSettings(settings, 10u).has_value(), "a steering value past full lock was taken");
        }
    }
    return okay;
}

bool TestExistingEventWindowPatchParity() {
    const auto *const registration = forevertas::FindModifier(
            forevertas::kExistingEventPerturbationModifierId);
    if (registration == nullptr) {
        return Check(false,
                     "existing-event perturbation modifier was not registered");
    }
    OptionSettings settings = registration->defaultSettings;
    settings["minTimeMs"] = "100";
    settings["maxTimeMs"] = "1000";
    settings["minCount"] = "1";
    settings["maxCount"] = "6";
    settings["maxTimeShiftMs"] = "100";
    settings["steerDeltaMin"] = "-1";
    settings["steerDeltaMax"] = "1";
    std::unique_ptr<InputMutator> modifier =
            registration->create(settings, 10u);
    const std::vector<SandboxInputEvent> baseline{
            Steering(0, -30000),
            Switch(90, SandboxInputAction::Accelerate, true),
            Steering(100, -20000),
            Steering(250, -10000),
            Switch(400, SandboxInputAction::Brake, true),
            Steering(700, 10000),
            Switch(900, SandboxInputAction::Accelerate, false),
            Steering(1000, 20000),
            Steering(1100, 30000),
            Switch(1500, SandboxInputAction::Brake, false)};
    bool okay = true;
    for (std::uint64_t iteration = 0u; iteration < 128u; ++iteration) {
        const MutationResult legacy = modifier->Mutate(
                {baseline, iteration, 0u, 10u, 100, false});
        if (iteration == 0u) {
            constexpr const char *expected =
                    "0.00 steer -30000\n"
                    "0.08 press up\n"
                    "0.09 steer -20000\n"
                    "0.20 steer -19196\n"
                    "0.43 rel down\n"
                    "0.68 steer 46428\n"
                    "0.94 press up\n"
                    "1.00 steer -43769\n"
                    "1.09 steer 30000\n"
                    "1.49 rel down";
            okay &= Check(
                    forevertas::FormatInputScript(legacy.inputs) == expected,
                    "existing-event mutation sequence was not portable");
        }
        const MutationResult window = modifier->Mutate(
                {baseline, iteration, 0u, 10u, 100, true});
        if (!window.windowPatch) {
            return Check(false,
                         "existing-event fast path did not return a window patch");
        }
        const std::vector<SandboxInputEvent> materialized =
                forevertas::ApplyInputWindowPatch(
                        baseline, *window.windowPatch);
        okay &= Check(
                SameEvents(legacy.inputs, materialized),
                "window-local existing-event mutation changed semantics");
        okay &= Check(
                legacy.mutationCount == window.mutationCount,
                "window-local existing-event mutation count changed");
        if (!okay) return false;
    }
    return okay;
}

MutationResult ReferenceSmoothMutation(const MutationRequest &request,
                                       const OptionSettings &settings) {
    auto inputs = request.baselineInputs;
    const auto simulationSettings = *forevertas::SimulationInputSettingsFromUserTimeline(
            settings, request.tickDurationMs);
    const auto window = *forevertas::ParseModifierWindow(simulationSettings);
    auto random = forevertas::ModifierRandom(
            window.seed, request.iterationIndex, request.passIndex);
    const auto tick = request.tickDurationMs;
    const auto radius = std::stoll(settings.at("radiusMs"));
    const auto minimum = *forevertas::ParseNormalizedAnalogInput(settings.at("amplitudeMin"));
    const auto maximum = *forevertas::ParseNormalizedAnalogInput(settings.at("amplitudeMax"));
    for (unsigned deformation = 0; deformation < std::stoul(settings.at("deformationCount"));
         ++deformation) {
        const auto center = forevertas::RandomInteger<std::int64_t>(
                random, window.minimumTimeMs / tick, window.maximumTimeMs / tick) * tick;
        const auto amplitude = forevertas::RandomInteger<AnalogInputState>(random, minimum, maximum);
        const auto start = std::max<std::int64_t>(window.minimumTimeMs, center - radius);
        const auto end = std::min<std::int64_t>(window.maximumTimeMs, center + radius);
        for (auto time = forevertas::AlignInputTime(start, tick); time <= end; time += tick) {
            const double distance = std::abs(static_cast<double>(time - center));
            const double weight = radius == 0 ? 1.0 :
                    0.5 * (1.0 + std::cos(3.14159265358979323846 * distance / radius));
            const auto value = forevertas::SaturateAnalogInputState(
                    static_cast<std::int64_t>(forevertas::SteeringStateAt(inputs, time)) +
                    std::llround(amplitude * weight));
            inputs.push_back(Steering(time, value));
        }
        forevertas::NormalizeMutableInputEvents(
                inputs, request.baselineInputs, tick, request.mutableFromTimeMs);
    }
    return {inputs, forevertas::EffectiveInputChangeCount(request.baselineInputs, inputs)};
}

bool TestSmoothIndexedParity() {
    const auto *registration = forevertas::FindModifier(forevertas::kSmoothSteeringModifierId);
    OptionSettings settings = registration->defaultSettings;
    settings["minTimeMs"] = "100";
    settings["maxTimeMs"] = "800";
    settings["deformationCount"] = "20";
    settings["amplitudeMin"] = "-1";
    settings["amplitudeMax"] = "1";
    const std::vector<SandboxInputEvent> baseline{
        Steering(0, 15000), Switch(80, SandboxInputAction::SteerLeft, true),
        Steering(100, -40000), Switch(100, SandboxInputAction::Brake, true),
        Switch(200, SandboxInputAction::SteerLeft, false), Steering(210, 60000),
        Steering(800, 4000), Switch(900, SandboxInputAction::Accelerate, false)};
    for (const int radius : {0, 100, 500}) {
        settings["radiusMs"] = std::to_string(radius);
        auto mutator = registration->create(settings, 10);
        for (const bool canonical : {true, false}) {
            std::vector<SandboxInputEvent> inputs;
            inputs.reserve(baseline.size() + 1);
            inputs.insert(inputs.end(), baseline.begin(), baseline.end());
            if (!canonical) inputs.push_back(Steering(119, 80000));
            for (const int mutableFrom : {100, 300}) {
                for (unsigned seed = 0; seed < 32; ++seed) {
                    const MutationRequest request{inputs, seed, 3, 10, mutableFrom, false};
                    const auto expected = ReferenceSmoothMutation(request, settings);
                    const auto actual = mutator->Mutate(request);
                    if (!Check(SameEvents(expected.inputs, actual.inputs) &&
                               expected.mutationCount == actual.mutationCount,
                               "indexed smooth steering changed sequential deformation semantics")) {
                        std::cerr << "radius=" << radius << " canonical=" << canonical
                                  << " mutableFrom=" << mutableFrom << " seed=" << seed << '\n';
                        for (std::size_t i = 0; i < std::min(expected.inputs.size(), actual.inputs.size()); ++i) {
                            if (!forevertas::SameInputEvent(expected.inputs[i], actual.inputs[i])) {
                                std::cerr << "first difference at " << i << ": " << expected.inputs[i].timeMs
                                          << '/' << expected.inputs[i].value.analog << " vs " << actual.inputs[i].timeMs
                                          << '/' << actual.inputs[i].value.analog << '\n';
                                break;
                            }
                        }
                        return false;
                    }
                }
            }
        }
    }
    settings["maxTimeMs"] = "19990";
    settings["radiusMs"] = "1000";
    const auto mutator = registration->create(settings, 10);
    std::vector<SandboxInputEvent> dense;
    for (int time = 0; time < 20000; time += 10)
        dense.push_back(Steering(time, (time % 1000) * 64));
    const MutationRequest request{dense, 5, 0, 10, 0, false};
    const auto begin = std::chrono::steady_clock::now();
    const auto expected = ReferenceSmoothMutation(request, settings);
    const auto referenceEnd = std::chrono::steady_clock::now();
    const auto actual = mutator->Mutate(request);
    const auto end = std::chrono::steady_clock::now();
    std::cout << "Smooth steering, 2000 baseline events / 20 deformations: reference "
              << std::chrono::duration<double, std::milli>(referenceEnd - begin).count()
              << " ms; indexed "
              << std::chrono::duration<double, std::milli>(end - referenceEnd).count() << " ms\n";
    return Check(SameEvents(expected.inputs, actual.inputs), "dense smooth parity failed");
}

struct ModifierParitySpec {
    const char *id = nullptr;
    OptionSettings settings;
};

OptionSettings ModifierParitySettings(
        const char *id,
        std::int64_t minimumTimeMs,
        std::int64_t maximumTimeMs,
        std::uint32_t seed) {
    const auto *const registration = forevertas::FindModifier(id);
    if (registration == nullptr) {
        throw std::runtime_error("modifier registration is missing");
    }
    OptionSettings settings = registration->defaultSettings;
    settings["minTimeMs"] = std::to_string(minimumTimeMs);
    settings["maxTimeMs"] = std::to_string(maximumTimeMs);
    settings["seed"] = std::to_string(seed);
    if (std::string(id) == forevertas::kExistingEventPerturbationModifierId) {
        settings["minCount"] = "1";
        settings["maxCount"] = "6";
        settings["maxTimeShiftMs"] = "100";
        settings["steerDeltaMin"] = "-1";
        settings["steerDeltaMax"] = "1";
        settings["toggleAccelerate"] = "true";
        settings["toggleBrake"] = "true";
    } else if (std::string(id) == forevertas::kSmoothSteeringModifierId) {
        settings["deformationCount"] = "3";
        settings["radiusMs"] = "100";
        settings["amplitudeMin"] = "-0.5";
        settings["amplitudeMax"] = "0.5";
    } else if (std::string(id) == forevertas::kInputInsertionModifierId) {
        settings["steerEnabled"] = "true";
        settings["steerMode"] = "offset";
        settings["steerOffsetMin"] = "-0.5";
        settings["steerOffsetMax"] = "0.5";
        settings["steerMinCount"] = "1";
        settings["steerMaxCount"] = "2";
        settings["steerMaxHoldMs"] = "200";
        settings["accelerateEnabled"] = "true";
        settings["accelerateMinCount"] = "1";
        settings["accelerateMaxCount"] = "2";
        settings["accelerateMaxHoldMs"] = "200";
        settings["brakeEnabled"] = "true";
        settings["brakeMinCount"] = "1";
        settings["brakeMaxCount"] = "2";
        settings["brakeMaxHoldMs"] = "200";
    } else if (std::string(id) == forevertas::kInputDeletionModifierId) {
        settings["steerEnabled"] = "true";
        settings["steerMaxCount"] = "3";
        settings["accelerateEnabled"] = "true";
        settings["accelerateMaxCount"] = "2";
        settings["brakeEnabled"] = "true";
        settings["brakeMaxCount"] = "2";
    }
    return settings;
}

std::unique_ptr<forevertas::CompositeInputMutator> BuildParityComposite(
        const std::vector<ModifierParitySpec> &specs) {
    std::vector<std::unique_ptr<InputMutator>> passes;
    passes.reserve(specs.size());
    for (const ModifierParitySpec &spec : specs) {
        const auto *const registration = forevertas::FindModifier(spec.id);
        if (registration == nullptr) {
            throw std::runtime_error("modifier registration is missing");
        }
        if (const auto error = registration->validateSimulationSettings(
                    spec.settings, 10u)) {
            throw std::runtime_error(*error);
        }
        passes.push_back(registration->createFromSimulationSettings(
                spec.settings, 10u));
    }
    return std::make_unique<forevertas::CompositeInputMutator>(
            std::move(passes));
}

std::vector<SandboxInputEvent> ModifierParityBaseline() {
    std::vector<SandboxInputEvent> baseline{
            Steering(0, -32000),
            Switch(10, SandboxInputAction::Accelerate, true),
            Switch(20, SandboxInputAction::Brake, false),
            Steering(100, -28000),
            Switch(120, SandboxInputAction::Accelerate, false),
            Switch(140, SandboxInputAction::Brake, true),
            Steering(200, -22000),
            Steering(300, -16000),
            Switch(320, SandboxInputAction::Accelerate, true),
            Steering(400, -8000),
            Switch(420, SandboxInputAction::Brake, false),
            Steering(500, 0),
            Steering(600, 8000),
            Switch(620, SandboxInputAction::Accelerate, false),
            Steering(700, 16000),
            Switch(720, SandboxInputAction::Brake, true),
            Steering(800, 22000),
            Steering(900, 28000),
            Switch(920, SandboxInputAction::Accelerate, true),
            Steering(1000, 32000),
            Switch(1020, SandboxInputAction::Brake, false),
            Steering(1100, 24000),
            Steering(1200, 12000),
            Switch(1220, SandboxInputAction::Accelerate, false),
            Steering(1300, 0),
            Switch(1320, SandboxInputAction::Brake, true),
            Steering(1400, -12000),
            Steering(1500, -24000),
            Switch(1520, SandboxInputAction::Accelerate, true),
            Steering(1600, -32000),
            Switch(1620, SandboxInputAction::Brake, false),
            Steering(1700, 0),
            Switch(1720, SandboxInputAction::Accelerate, false),
            Steering(2000, 1000)};
    forevertas::NormalizeInputEvents(baseline, 10u);
    return baseline;
}

bool CheckCompositeWindowParity(
        const std::vector<ModifierParitySpec> &specs,
        std::uint64_t iterationCount,
        const char *diagnostic,
        bool pruneRedundantAnalogInsertions = false) {
    const std::vector<SandboxInputEvent> baseline =
            ModifierParityBaseline();
    std::unique_ptr<forevertas::CompositeInputMutator> legacy =
            BuildParityComposite(specs);
    std::unique_ptr<forevertas::CompositeInputMutator> optimized =
            BuildParityComposite(specs);
    const std::int64_t mutableFromTimeMs =
            legacy->EarliestMutationTimeMs();
    for (std::uint64_t iteration = 0u;
         iteration < iterationCount; ++iteration) {
        const MutationResult full = legacy->Mutate(
                {baseline,
                 iteration,
                 0u,
                 10u,
                 mutableFromTimeMs,
                 false,
                 0u,
                 pruneRedundantAnalogInsertions});
        const MutationResult window = optimized->Mutate(
                {baseline,
                 iteration,
                 0u,
                 10u,
                 mutableFromTimeMs,
                 true,
                 0u,
                 pruneRedundantAnalogInsertions});
        if (!window.windowPatch) {
            std::cerr << diagnostic << " did not return a window patch\n";
            return false;
        }
        const std::vector<SandboxInputEvent> materialized =
                forevertas::ApplyInputWindowPatch(
                        baseline, *window.windowPatch);
        if (!SameEvents(full.inputs, materialized) ||
            full.mutationCount != window.mutationCount ||
            full.mutationCount != forevertas::EffectiveInputChangeCount(
                    baseline, *window.windowPatch)) {
            std::cerr << diagnostic << " diverged at iteration "
                      << iteration << '\n';
            return false;
        }
    }
    return true;
}

bool TestAllModifierWindowPatchParity() {
    constexpr const char *ids[] = {
            forevertas::kRandomSteeringModifierId,
            forevertas::kExistingEventPerturbationModifierId,
            forevertas::kSmoothSteeringModifierId,
            forevertas::kInputInsertionModifierId,
            forevertas::kInputDeletionModifierId};
    for (std::uint32_t index = 0u; index < std::size(ids); ++index) {
        const std::vector<ModifierParitySpec> specs{{
                ids[index],
                ModifierParitySettings(
                        ids[index], 100, 1000, 1179926867u + index)}};
        if (!CheckCompositeWindowParity(
                    specs, 128u, "single-pass modifier window path")) {
            return false;
        }
    }
    return true;
}

bool TestMultiPassModifierWindowPatchParity() {
    const std::vector<ModifierParitySpec> allPasses{
            {forevertas::kRandomSteeringModifierId,
             ModifierParitySettings(
                     forevertas::kRandomSteeringModifierId,
                     100, 700, 1179926867u)},
            {forevertas::kInputInsertionModifierId,
             ModifierParitySettings(
                     forevertas::kInputInsertionModifierId,
                     300, 1200, 1179926868u)},
            {forevertas::kExistingEventPerturbationModifierId,
             ModifierParitySettings(
                     forevertas::kExistingEventPerturbationModifierId,
                     500, 1400, 1179926869u)},
            {forevertas::kSmoothSteeringModifierId,
             ModifierParitySettings(
                     forevertas::kSmoothSteeringModifierId,
                     200, 1500, 1179926870u)},
            {forevertas::kInputDeletionModifierId,
             ModifierParitySettings(
                     forevertas::kInputDeletionModifierId,
                     700, 1600, 1179926871u)},
            {forevertas::kInputInsertionModifierId,
             ModifierParitySettings(
                     forevertas::kInputInsertionModifierId,
                     100, 400, 1179926872u)},
            {forevertas::kExistingEventPerturbationModifierId,
             ModifierParitySettings(
                     forevertas::kExistingEventPerturbationModifierId,
                     1200, 1600, 1179926873u)}};
    if (!CheckCompositeWindowParity(
                allPasses, 128u, "seven-pass modifier window path")) {
        return false;
    }

    std::vector<ModifierParitySpec> reversed = allPasses;
    std::reverse(reversed.begin(), reversed.end());
    return CheckCompositeWindowParity(
            reversed, 128u, "reversed seven-pass modifier window path");
}

bool TestEveryOrderedModifierPairWindowPatchParity() {
    constexpr const char *ids[] = {
            forevertas::kRandomSteeringModifierId,
            forevertas::kExistingEventPerturbationModifierId,
            forevertas::kSmoothSteeringModifierId,
            forevertas::kInputInsertionModifierId,
            forevertas::kInputDeletionModifierId};
    for (std::uint32_t first = 0u; first < std::size(ids); ++first) {
        for (std::uint32_t second = 0u; second < std::size(ids); ++second) {
            const std::vector<ModifierParitySpec> specs{
                    {ids[first],
                     ModifierParitySettings(
                             ids[first],
                             100,
                             1100,
                             1179926900u + first * 5u + second)},
                    {ids[second],
                     ModifierParitySettings(
                             ids[second],
                             500,
                             1600,
                             1179927000u + first * 5u + second)}};
            if (!CheckCompositeWindowParity(
                        specs,
                        32u,
                        "ordered two-pass modifier window path")) {
                return false;
            }
        }
    }
    return true;
}

bool TestNonCanonicalModifierWindowFallback() {
    std::vector<SandboxInputEvent> baseline = ModifierParityBaseline();
    baseline[4].timeMs += 1;
    const std::vector<ModifierParitySpec> specs{{
            forevertas::kSmoothSteeringModifierId,
            ModifierParitySettings(
                    forevertas::kSmoothSteeringModifierId,
                    100, 1000, 1179926867u)}};
    std::unique_ptr<forevertas::CompositeInputMutator> legacy =
            BuildParityComposite(specs);
    std::unique_ptr<forevertas::CompositeInputMutator> optimized =
            BuildParityComposite(specs);
    const MutationResult full = legacy->Mutate(
            {baseline, 3u, 0u, 10u, 100, false, 0u});
    const MutationResult fallback = optimized->Mutate(
            {baseline, 3u, 0u, 10u, 100, true, 0u});
    return Check(
            !fallback.windowPatch &&
                    SameEvents(full.inputs, fallback.inputs) &&
                    full.mutationCount == fallback.mutationCount,
            "non-canonical input did not use the full-stream fallback");
}

bool TestModifierWindowBaselineGeneration() {
    const std::vector<ModifierParitySpec> specs{
            {forevertas::kExistingEventPerturbationModifierId,
             ModifierParitySettings(
                     forevertas::kExistingEventPerturbationModifierId,
                     100, 1200, 1179927100u)},
            {forevertas::kInputInsertionModifierId,
             ModifierParitySettings(
                     forevertas::kInputInsertionModifierId,
                     300, 1500, 1179927101u)},
            {forevertas::kSmoothSteeringModifierId,
             ModifierParitySettings(
                     forevertas::kSmoothSteeringModifierId,
                     200, 1400, 1179927102u)}};
    std::vector<SandboxInputEvent> baseline = ModifierParityBaseline();
    std::unique_ptr<forevertas::CompositeInputMutator> optimized =
            BuildParityComposite(specs);
    const std::int64_t mutableFromTimeMs =
            optimized->EarliestMutationTimeMs();
    static_cast<void>(optimized->Mutate(
            {baseline,
             9u,
             0u,
             10u,
             mutableFromTimeMs,
             true,
             0u}));

    const auto changed = std::find_if(
            baseline.begin(), baseline.end(),
            [](const SandboxInputEvent &event) {
                return event.timeMs == 600 &&
                        event.action == SandboxInputAction::Steer;
            });
    if (changed == baseline.end()) {
        return Check(false, "baseline generation test input is missing");
    }
    changed->value.analog = -12345;

    std::unique_ptr<forevertas::CompositeInputMutator> legacy =
            BuildParityComposite(specs);
    const MutationResult expected = legacy->Mutate(
            {baseline,
             9u,
             0u,
             10u,
             mutableFromTimeMs,
             false,
             1u});
    const MutationResult actual = optimized->Mutate(
            {baseline,
             9u,
             0u,
             10u,
             mutableFromTimeMs,
             true,
             1u});
    if (!actual.windowPatch) {
        return Check(false,
                     "changed baseline did not retain the window path");
    }
    return Check(
            SameEvents(
                    expected.inputs,
                    forevertas::ApplyInputWindowPatch(
                            baseline, *actual.windowPatch)) &&
                    expected.mutationCount == actual.mutationCount,
            "window baseline cache ignored its generation change");
}

bool TestInputScriptFormatting() {
    NumericLocaleGuard locale;
    if (!locale.ActivateCommaDecimalLocale()) {
        return Check(false, "no comma-decimal locale is installed for testing");
    }
    const std::vector<SandboxInputEvent> inputs{
            Switch(1350, SandboxInputAction::SteerLeft, true),
            Analog(130, SandboxInputAction::Gas, -16384),
            Switch(110, SandboxInputAction::Accelerate, true),
            Steering(125, 32768),
            Steering(140, -16384),
            Steering(150, forevertas::kAnalogInputMaximum),
            Switch(1340, SandboxInputAction::Brake, false),
            Switch(1360, SandboxInputAction::SteerRight, false),
            Switch(1370, SandboxInputAction::Respawn, true),
            Switch(1380, SandboxInputAction::Respawn, false),
            Switch(90, SandboxInputAction::Brake, true),
            Switch(100, SandboxInputAction::RaceRunning, true),
            Switch(1390, SandboxInputAction::FinishLine, true),
            Switch(1400, SandboxInputAction::Accelerate, false)};
    const std::string formatted =
            forevertas::FormatInputScript(inputs);
    return Check(
            formatted ==
                    "0.00 press up\n"
                    "0.02 steer 32768\n"
                    "0.02 gas -16384\n"
                    "0.03 steer -16384\n"
                    "0.04 steer 65536\n"
                    "1.23 rel down\n"
                    "1.24 press left\n"
                    "1.25 rel right\n"
                    "1.26 press enter",
            "input script formatting was incorrect or locale-sensitive");
}

bool TestScriptKeysAreCommands() {
    const std::vector<SandboxInputEvent> inputs{
        Switch(100, SandboxInputAction::RaceRunning, true),
        Switch(110, SandboxInputAction::Horn, true),
        Switch(120, SandboxInputAction::Horn, false),
        Switch(130, SandboxInputAction::TMUnlimiterKey1, true),
        Switch(140, SandboxInputAction::TMUnlimiterKey2, true),
        Switch(150, SandboxInputAction::Unmapped, true),
    };
    const std::string script = "0.00 press horn\n0.01 rel horn\n0.02 press key1\n0.03 press key2";
    const auto parsed = forevertas::ParseInputScript(script);
    return Check(forevertas::FormatInputScript(inputs) == script, "the keys of map scripts are not in the text") &&
           Check(parsed && parsed.commands.size() == 4u &&
                         parsed.commands[0].action == SandboxInputAction::Horn &&
                         parsed.commands[3].action == SandboxInputAction::TMUnlimiterKey2,
                 "the keys of map scripts are not read from the text");
}

bool TestReleasedFinishMarkerDoesNotEndExport() {
    using namespace forevervalidator::experimental;
    auto nonCanonical = Switch(145, SandboxInputAction::FinishLine, true);
    nonCanonical.value.switchState = PhysicsSandboxSwitchState::NonCanonicalActive;
    const std::vector<SandboxInputEvent> inputs{
        Switch(100, SandboxInputAction::RaceRunning, true),
        Switch(100, SandboxInputAction::FinishLine, false),
        Switch(110, SandboxInputAction::Accelerate, true),
        nonCanonical,
        Steering(160, 2500),
        Switch(210, SandboxInputAction::FinishLine, true),
        Switch(230, SandboxInputAction::Accelerate, false),
    };
    return Check(forevertas::FormatInputScript(inputs) == "0.00 press up\n0.05 steer 2500",
                 "inactive finish markers truncated valid recorded inputs") &&
           Check(forevertas::FormatInputScript(inputs, 250u) == "0.00 press up\n0.05 steer 2500\n0.12 rel up",
                 "an explicit final simulation boundary no longer overrides the recorded finish");
}

// TMI goes back to the last "steer" when the keys are released; the newest
// input wins here, so the script says "steer 0" where that differs.
bool TestKeyReleaseScriptForTmi() {
    const std::vector<SandboxInputEvent> inputs{
            Switch(0, SandboxInputAction::RaceRunning, true),
            Steering(110, 40508),
            Switch(210, SandboxInputAction::SteerLeft, true),
            Switch(310, SandboxInputAction::SteerRight, true),
            Switch(410, SandboxInputAction::SteerLeft, false),
            Switch(410, SandboxInputAction::SteerRight, false),
            Switch(510, SandboxInputAction::SteerLeft, true),
            Switch(610, SandboxInputAction::SteerLeft, false),
            Steering(710, -1000),
            Switch(810, SandboxInputAction::SteerRight, true),
            Switch(910, SandboxInputAction::SteerRight, false),
            Steering(910, 2000)};
    const std::string formatted = forevertas::FormatInputScript(inputs);
    return Check(formatted ==
                         "0.10 steer 40508\n"
                         "0.20 press left\n"
                         "0.30 press right\n"
                         "0.40 rel left\n"
                         "0.40 rel right\n"
                         "0.40 steer 0\n"
                         "0.50 press left\n"
                         "0.60 rel left\n"
                         "0.70 steer -1000\n"
                         "0.80 press right\n"
                         "0.90 rel right\n"
                         "0.90 steer 2000",
                 (std::string("key releases were not written so that TMI steers as here:\n") + formatted).c_str());
}

bool TestInputAdmissionLimit() {
    constexpr auto limit = forevervalidator::experimental::kMaximumSearchInputEvents;
    std::string script;
    script.reserve((limit + 1) * 13);
    for (std::size_t i = 0; i < limit; ++i) script += "0.00 steer 0\n";
    const auto allowed = forevertas::ParseInputScript(script);
    bool okay = Check(allowed && allowed.commands.size() == limit,
                      "exact-limit input script was rejected");
    script += "0.00 steer 0\n";
    const auto excessive = forevertas::ParseInputScript(script);
    okay &= Check(!excessive && excessive.error->find("1048576") != std::string::npos &&
                          excessive.commands.empty(), "oversized script was not rejected before further growth");
    const std::vector<SandboxInputEvent> structural{
            Switch(0, SandboxInputAction::RaceRunning, true)};
    const auto baseline = forevertas::BuildInputScriptBaseline(structural, allowed.commands, 10);
    okay &= Check(!baseline && baseline.events.empty() &&
                          baseline.error->find("1048576") != std::string::npos,
                  "structural events bypassed the baseline cap");
    return okay;
}

bool TestFinishedResultInputExport() {
    const std::vector<SandboxInputEvent> inputs{
        Switch(100, SandboxInputAction::RaceRunning, true),
        Switch(110, SandboxInputAction::Accelerate, true),
        Steering(130, 32768), Switch(140, SandboxInputAction::Accelerate, false)};
    PhysicsSandboxStateView state;
    state.raceCompleted = true;
    state.timeMs = 130;
    state.finishTime = forevervalidator::FinishTimeEstimate{123456788, 123456789, 123456789};
    const std::string expected = "0.00 press up\n0.02 steer 32768";
    bool okay = Check(forevertas::FormatResultInputScript(
            inputs, forevertas::kPreciseFinishTimeEvaluationId, state) == expected,
            "finish export lost the triggering tick or retained late controls");
    auto marked = inputs;
    marked.insert(marked.begin() + 2, Switch(120, SandboxInputAction::FinishLine, true));
    okay &= Check(forevertas::FormatResultInputScript(
            marked, forevertas::kPreciseFinishTimeEvaluationId, state) == expected,
            "stale structural finish marker truncated the achieved finish");
    okay &= Check(forevertas::FormatResultInputScript(
            inputs, forevertas::kVelocityEvaluationId, state) ==
                    forevertas::FormatInputScript(inputs), "non-finish result was trimmed");
    state.raceCompleted = false;
    okay &= Check(forevertas::FormatResultInputScript(
            inputs, forevertas::kPreciseFinishTimeEvaluationId, state) ==
                    forevertas::FormatInputScript(inputs), "unfinished result was trimmed");
    return okay;
}

bool TestInputScriptParsingAndBaseline() {
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    "# Base controls\n"
                    "1.00 PRESS up\n"
                    "0.00 steer 32768\n"
                    "0.00 STEER -16384 // last command wins\n"
                    "0.20 release down\n"
                    "0.30 gas -65536\n");
    bool okay = Check(
            parsed && parsed.commands.size() == 5u,
            "valid input script was not parsed");
    if (!parsed) return false;

    const std::vector<SandboxInputEvent> fixedInputs{
            Switch(0, SandboxInputAction::RaceRunning, true)};
    const forevertas::InputScriptBaselineResult baseline =
            forevertas::BuildInputScriptBaseline(
                    fixedInputs, parsed.commands, 10u);
    okay &= Check(
            baseline && baseline.events.size() == 5u,
            "input script baseline was not materialized");
    if (baseline) {
        okay &= Check(
                baseline.events[0].timeMs == 0 &&
                        baseline.events[0].action ==
                                SandboxInputAction::RaceRunning &&
                        baseline.events[1].timeMs == 10 &&
                        baseline.events[1].action ==
                                SandboxInputAction::Steer &&
                        baseline.events[1].value.analog == -16384 &&
                        baseline.events[2].timeMs == 210 &&
                        baseline.events[3].timeMs == 310 &&
                        baseline.events[4].timeMs == 1010,
                "script controls did not populate the canonical timeline");
    }

    const forevertas::InputScriptParseResult empty =
            forevertas::ParseInputScript(" \n# no controls\n// still empty");
    okay &= Check(empty && empty.commands.empty(),
                  "empty input script was not accepted");

    const auto expectError = [&okay](std::string_view script,
                                     std::string_view fragment) {
        const forevertas::InputScriptParseResult result =
                forevertas::ParseInputScript(script);
        okay &= Check(
                !result && result.error &&
                        result.error->find(fragment) != std::string::npos,
                "invalid input script did not report the expected error");
    };
    expectError("0.001 press up", "10 ms-aligned");
    expectError("78135 press up", "10 ms-aligned");   // milliseconds, as TMInterface's
    expectError("-0.10 press up", "non-negative");
    expectError("0,10 press up", "10 ms-aligned");
    expectError("0.10.0 press up", "10 ms-aligned");
    expectError("0.00 steer 65537", "[-65536, 65536]");
    expectError("0.00 gas -65537", "[-65536, 65536]");
    expectError("0.00 gas 999999999999999999999", "[-65536, 65536]");
    expectError("0.00 launch up", "command must be");
    expectError("0.00 press space", "switch must be");
    expectError("0.00 press up trailing", "expected");
    expectError("\n0.00 rel enter", "Line 2");
    expectError("9223372036854776.00 press up", "10 ms-aligned");
    expectError("9223372036854775.810 press up", "10 ms-aligned");
    for (const char *time : {"1:60", "1:60:00", "1:2:3:4", ":01", "1:",
                             "1::02", "1:-02", "1:00.001", "1:00.0000",
                             "999999999999999:00:00"}) {
        expectError(std::string(time) + " press up", "10 ms-aligned");
    }
    for (const auto &[time, milliseconds] :
         {std::pair{"1:23.450", 83450LL}, {"01:02:03.010", 3723010LL},
          {"100:00", 6000000LL}, {"0:00.00", 0LL}, {"78130", 78130LL}, {"0", 0LL},
          {"9223372036854775.800", 9223372036854775800LL}}) {
        const auto clock = forevertas::ParseInputScript(std::string(time) + " press up");
        okay &= Check(clock && clock.commands.size() == 1u &&
                              clock.commands.front().userTimeMs == milliseconds,
                      "clock input timestamp was not parsed exactly");
    }

    // TMInterface's ranges: the command at the start, undone at the end.
    {
        const auto ranges = forevertas::ParseInputScript(
                "0-1.50 press up\n1:02.00-1:02.50 press left\n2.00-2.30 steer -20000\n"
                "3.00-3.10 gas 40000");
        okay &= Check(ranges && ranges.commands.size() == 8u, "ranges were not parsed");
        if (ranges && ranges.commands.size() == 8u) {
            const auto &c = ranges.commands;
            using forevervalidator::experimental::PhysicsSandboxSwitchState;
            okay &= Check(c[0].userTimeMs == 0 && c[1].userTimeMs == 1500 &&
                                  c[0].value.switchState == PhysicsSandboxSwitchState::Pressed &&
                                  c[1].value.switchState == PhysicsSandboxSwitchState::Released &&
                                  c[1].action == SandboxInputAction::Accelerate &&
                                  c[2].userTimeMs == 62000 && c[3].userTimeMs == 62500 &&
                                  c[3].action == SandboxInputAction::SteerLeft &&
                                  c[3].value.switchState == PhysicsSandboxSwitchState::Released &&
                                  c[4].value.analog == -20000 && c[5].userTimeMs == 2300 &&
                                  c[5].value.analog == 0 && c[6].value.analog == 40000 &&
                                  c[7].action == SandboxInputAction::Gas && c[7].value.analog == 0 &&
                                  c[1].sourceLine == 1u && c[7].sourceLine == 4u,
                          "a range did not give its start and end commands");
        }
    }
    expectError("1.00-1.00 press up", "end after it starts");
    expectError("1.00-0.50 press up", "end after it starts");
    expectError("1.00-2.00 rel up", "range needs press");
    expectError("1.00-2.00 press enter", "range needs press");
    expectError("1.00-2.005 press up", "10 ms-aligned");
    expectError("1.00- press up", "10 ms-aligned");

    const forevertas::InputScriptParseResult tooLate =
            forevertas::ParseInputScript("2.00 press up");
    const forevertas::InputScriptBaselineResult lateInput =
            forevertas::BuildInputScriptBaseline(
                    fixedInputs, tooLate.commands, 10u);
    okay &= Check(
            lateInput && std::any_of(
                    lateInput.events.begin(),
                    lateInput.events.end(),
                    [](const SandboxInputEvent &event) {
                        return event.timeMs == 2010 &&
                                event.action ==
                                SandboxInputAction::Accelerate;
                    }),
            "late canonical input was rejected");

    std::string currentConfigurationScript;
    for (std::size_t line = 1u; line < 300u; ++line) {
        currentConfigurationScript += "# retained input\n";
    }
    currentConfigurationScript += "4.69 steer 65528";
    const forevertas::InputScriptParseResult currentConfiguration =
            forevertas::ParseInputScript(currentConfigurationScript);
    const forevertas::InputScriptBaselineResult currentAccepted =
            forevertas::BuildInputScriptBaseline(
                    fixedInputs,
                    currentConfiguration.commands,
                    10u);
    okay &= Check(
            currentAccepted && currentAccepted.events.size() == 2u &&
                    currentAccepted.events.back().timeMs == 4700 &&
                    currentAccepted.events.back().action ==
                            SandboxInputAction::Steer,
            "current persisted input was rejected");

    const std::string formatted = forevertas::FormatInputScript(fixedInputs);
    const forevertas::InputScriptParseResult roundTrip =
            forevertas::ParseInputScript(formatted);
    const forevertas::InputScriptBaselineResult rebuilt =
            forevertas::BuildInputScriptBaseline(
                    fixedInputs, roundTrip.commands, 10u);
    okay &= Check(
            roundTrip && rebuilt &&
                    forevertas::FormatInputScript(rebuilt.events) == formatted,
            "formatted input script did not round-trip");
    return okay;
}

bool TestAnalogInputRepresentation() {
    const auto half = forevertas::ParseNormalizedAnalogInput("0.5");
    const auto quarterLeft =
            forevertas::ParseNormalizedAnalogInput("-0.25");
    bool okay = Check(half && *half == 32768 &&
                              quarterLeft && *quarterLeft == -16384,
                      "normalized settings were not quantized exactly");
    okay &= Check(!forevertas::ParseNormalizedAnalogInput("1.0001") &&
                          !forevertas::ParseNormalizedAnalogInput("-1.0001"),
                  "out-of-range normalized analog settings were accepted");
    okay &= Check(forevertas::SaturateAnalogInputState(70000) == 65536 &&
                          forevertas::SaturateAnalogInputState(-70000) ==
                                  -65536,
                  "integer analog saturation was incorrect");

    std::vector<SandboxInputEvent> events{
            Steering(100, 70000), Steering(110, -70000)};
    forevertas::NormalizeInputEvents(events, 10u);
    okay &= Check(events.size() == 2u &&
                          events[0].value.analog == 65536 &&
                          events[1].value.analog == -65536 &&
                          AllAnalogInputsValid(events),
                  "input normalization did not enforce integer bounds");
    return okay;
}

// MergeInputEvents (the viewer's run inputs) keeps the fixed events and the
// others not among them, each fixed event standing for one of the others; it
// stays linear on a run of half a million events.
bool TestInputEventMerge() {
    const auto reference = [](const std::vector<SandboxInputEvent> &fixed,
                              const std::vector<SandboxInputEvent> &others) {
        std::vector<SandboxInputEvent> result = fixed;
        std::vector<bool> matched(fixed.size(), false);
        for (const SandboxInputEvent &event : others) {
            std::size_t index = 0u;
            while (index < fixed.size() &&
                   (matched[index] || !forevertas::SameInputEvent(fixed[index], event))) {
                ++index;
            }
            if (index < fixed.size()) {
                matched[index] = true;
            } else {
                result.push_back(event);
            }
        }
        std::stable_sort(result.begin(), result.end(), [](const SandboxInputEvent &left,
                                                          const SandboxInputEvent &right) {
            return left.timeMs < right.timeMs;
        });
        return result;
    };
    std::mt19937 random(7u);
    const auto randomEvents = [&random](int count) {
        std::vector<SandboxInputEvent> events;
        for (int index = 0; index < count; ++index) {
            const std::int32_t time = static_cast<std::int32_t>(random() % 40u) * 10;
            switch (random() % 3u) {
            case 0: events.push_back(Steering(time, static_cast<std::int32_t>(random() % 3u) * 1000 - 1000)); break;
            case 1: events.push_back(Switch(time, SandboxInputAction::Accelerate, random() % 2u == 0u)); break;
            default: events.push_back(Switch(time, SandboxInputAction::Brake, random() % 2u == 0u)); break;
            }
        }
        return events;
    };
    bool okay = true;
    for (int round = 0; round < 200 && okay; ++round) {
        const std::vector<SandboxInputEvent> fixed = randomEvents(static_cast<int>(random() % 12u));
        const std::vector<SandboxInputEvent> others = randomEvents(static_cast<int>(random() % 60u));
        const std::vector<SandboxInputEvent> merged = forevertas::MergeInputEvents(fixed, others);
        const std::vector<SandboxInputEvent> expected = reference(fixed, others);
        okay &= Check(merged.size() == expected.size() &&
                              std::equal(merged.begin(), merged.end(), expected.begin(),
                                         [](const SandboxInputEvent &left, const SandboxInputEvent &right) {
                                             return forevertas::SameInputEvent(left, right);
                                         }),
                      "merged run inputs match the reference merge's");
    }
    // Taken over twice in one tick: left pressed, released and pressed again
    // stays held (the In-game car once drove straight on there).
    const std::vector<SandboxInputEvent> taps = forevertas::MergeInputEvents(
            {Switch(0, SandboxInputAction::Accelerate, true)},
            {Switch(0, SandboxInputAction::Accelerate, true),
             Switch(4240, SandboxInputAction::SteerLeft, true),
             Switch(4240, SandboxInputAction::SteerLeft, false),
             Switch(4240, SandboxInputAction::SteerLeft, true)});
    okay &= Check(taps.size() == 4u && taps[0].action == SandboxInputAction::Accelerate &&
                          forevertas::SwitchStateAt(taps, SandboxInputAction::SteerLeft, 4240),
                  "a press, release and press again in one tick keeps the control held");
    std::vector<SandboxInputEvent> longRun;
    for (std::int32_t tick = 0; tick < 550000; ++tick) longRun.push_back(Steering(tick * 10, tick % 65536));
    const auto started = std::chrono::steady_clock::now();
    const std::vector<SandboxInputEvent> merged = forevertas::MergeInputEvents(longRun, longRun);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
    okay &= Check(merged.size() == longRun.size(), "a run merged with itself keeps each event once");
    okay &= Check(elapsed < std::chrono::milliseconds(2000), "half a million events merge at once");
    return okay;
}

bool TestKeyboardSteeringConversion() {
    std::vector<SandboxInputEvent> events{
            Switch(0, SandboxInputAction::SteerLeft, true),
            Switch(0, SandboxInputAction::SteerRight, true),
            Switch(0, SandboxInputAction::Accelerate, true),
            Switch(10, SandboxInputAction::SteerLeft, false),
            Steering(20, -32768),
            Switch(20, SandboxInputAction::SteerRight, true),
            Switch(30, SandboxInputAction::SteerLeft, true),
            Switch(40, SandboxInputAction::SteerLeft, false),
            Switch(50, SandboxInputAction::SteerRight, false),
            Steering(50, 500),
            Switch(60, SandboxInputAction::SteerRight, false),
            Steering(60, 656),
            Switch(70, SandboxInputAction::SteerLeft, true),
            Switch(70, SandboxInputAction::SteerRight, true),
            Switch(80, SandboxInputAction::SteerLeft, false),
            Switch(90, SandboxInputAction::SteerRight, false)};
    forevertas::ConvertKeyboardSteeringToAnalog(events);

    const std::vector<SandboxInputEvent> expected{
            Switch(0, SandboxInputAction::Accelerate, true),
            Steering(0, -65536),
            Steering(10, 65536),
            Steering(20, 65536),
            Steering(30, -65536),
            Steering(40, 65536),
            Steering(50, 0),
            Steering(60, 656),
            Steering(70, -65536),
            Steering(80, 65536),
            Steering(90, 0)};
    bool okay = Check(
            SameEvents(events, expected),
            "keyboard steering did not follow engine priority semantics");
    okay &= Check(
            std::none_of(
                    events.begin(),
                    events.end(),
                    [](const SandboxInputEvent &event) {
                        return event.action ==
                                       SandboxInputAction::SteerLeft ||
                                event.action ==
                                       SandboxInputAction::SteerRight;
                    }),
            "keyboard steering actions remained after analog conversion");

    std::vector<SandboxInputEvent> unsorted{
            Switch(30, SandboxInputAction::SteerRight, false),
            Switch(10, SandboxInputAction::SteerRight, true),
            Steering(20, -16384)};
    forevertas::ConvertKeyboardSteeringToAnalog(unsorted);
    okay &= Check(
            SameEvents(
                    unsorted,
                    {Steering(10, 65536),
                     Steering(20, -16384),
                     Steering(30, 0)}),
            "unsorted mixed steering inputs were not converted chronologically");

    std::vector<SandboxInputEvent> invalid{
            Steering(10, 70000),
            Switch(20, SandboxInputAction::SteerLeft, true)};
    forevertas::ConvertKeyboardSteeringToAnalog(invalid);
    okay &= Check(
            invalid.size() == 2u &&
                    invalid[0].action == SandboxInputAction::Steer &&
                    invalid[0].value.analog == 70000 &&
                    invalid[1].action == SandboxInputAction::Steer &&
                    invalid[1].value.analog == -65536,
            "keyboard conversion concealed an invalid analog input");
    return okay;
}

bool TestAllModifierAnalogInvariants() {
    const std::vector<SandboxInputEvent> baseline{
            Steering(1000, -32768),
            Switch(1200, SandboxInputAction::Accelerate, true),
            Steering(2000, 0),
            Switch(2500, SandboxInputAction::Brake, true),
            Steering(4000, 32768),
            Switch(5000, SandboxInputAction::Brake, false)};
    for (const auto &registration : forevertas::ModifierRegistry()) {
        std::unique_ptr<InputMutator> modifier = registration.create(
                registration.defaultSettings, 10u);
        for (std::uint64_t iteration = 0u; iteration < 32u; ++iteration) {
            const MutationResult result = modifier->Mutate(
                    {baseline, iteration, 0u, 10u});
            if (!AllAnalogInputsValid(result.inputs)) {
                return Check(false,
                             "modifier produced an out-of-range analog state");
            }
        }
    }
    return true;
}

bool TestRegistries() {
    bool okay = true;
    for (const auto &registration : forevertas::SearchAlgorithmRegistry()) {
        okay &= Check(!registration.settingsComponent.empty(),
                      "search option is missing its QML component");
        okay &= Check(!registration.validateSettings(
                              registration.defaultSettings, 10u),
                      "search option defaults are invalid");
        okay &= Check(registration.create(
                              registration.defaultSettings, 10u) != nullptr,
                      "search option factory returned null");
    }
    for (const auto &registration : forevertas::ModifierRegistry()) {
        okay &= Check(!registration.settingsComponent.empty(),
                      "modifier is missing its QML component");
        okay &= Check(!registration.validateSettings(
                              registration.defaultSettings, 10u),
                      "modifier defaults are invalid");
        okay &= Check(registration.create(
                              registration.defaultSettings, 10u) != nullptr,
                      "modifier factory returned null");
    }
    for (const auto &registration : forevertas::EvaluationTargetRegistry()) {
        okay &= Check(!registration.settingsComponent.empty(),
                      "evaluation target is missing its QML component");
        okay &= Check(!registration.validateSettings(
                              registration.defaultSettings, 10u),
                      "evaluation target defaults are invalid");
        okay &= Check(registration.create(
                              registration.defaultSettings, 10u) != nullptr,
                      "evaluation target factory returned null");
    }
    okay &= Check(forevertas::ModifierRegistry().size() == 5u,
                  "not all required modifiers are registered");
    okay &= Check(forevertas::SearchAlgorithmRegistry().size() == 3u,
                  "not all search algorithms are registered");
    const auto *const escalationSearch = forevertas::FindSearchAlgorithm(
            forevertas::kAdaptiveEscalationSearchId);
    okay &= Check(escalationSearch != nullptr &&
                          escalationSearch->supportsGpuBackends &&
                          escalationSearch->supportsMultiThreadedCpu &&
                          escalationSearch->settingsComponent ==
                                  "AdaptiveEscalationSearchSettings.qml",
                  "adaptive escalation registration is incomplete");
    const auto *const basic =
            forevertas::FindSearchAlgorithm(forevertas::kBasicBruteForceSearchId);
    const auto *const tree =
            forevertas::FindSearchAlgorithm(forevertas::kTreeSearchId);
    okay &= Check(basic != nullptr && basic->supportsGpuBackends &&
                          basic->supportsMultiThreadedCpu,
                  "basic bruteforce lost a backend capability");
    okay &= Check(tree != nullptr && tree->supportsGpuBackends &&
                          tree->supportsMultiThreadedCpu &&
                          tree->settingsComponent ==
                                  "TreeSearchSettings.qml",
                  "tree search registration is incomplete");
    const char *const requiredTargets[] = {
            forevertas::kVelocityEvaluationId,
            forevertas::kStuntPointsEvaluationId,
            forevertas::kPreciseFinishTimeEvaluationId,
            forevertas::kVolumeEntryEvaluationId,
            forevertas::kCustomVolumeEntryEvaluationId,
            forevertas::kGateEntryEvaluationId,
            forevertas::kPointTargetEvaluationId,
            forevertas::kPoseTargetEvaluationId,
            forevertas::kScriptedTargetEvaluationId,
            forevertas::kDistanceTargetEvaluationId,
            forevertas::kCheckpointTimeEvaluationId,
            forevertas::kTimeEvaluationId};
    bool allTargets = forevertas::EvaluationTargetRegistry().size() ==
            std::size(requiredTargets);
    for (const char *const id : requiredTargets) {
        allTargets &= forevertas::FindEvaluationTarget(id) != nullptr;
    }
    okay &= Check(allTargets,
                  "not all required evaluation targets are registered");
    return okay;
}

// Under a Turkish locale the C library's tolower leaves 'I' as it is: words
// written in capitals must read as they do anywhere else.
bool TestKeywordsUnderTurkishLocale() {
    TurkishLocaleGuard locale;
    if (!locale.Activate()) {
        std::cerr << "no Turkish locale can be used here: keyword test skipped\n";
        return true;
    }
    const forevertas::InputScriptParseResult script =
            forevertas::ParseInputScript("1.00 PRESS RIGHT");
    bool okay = Check(
            script && script.commands.size() == 1u &&
                    script.commands[0].action ==
                            forevertas::SandboxInputAction::SteerRight,
            "input script keywords followed the Turkish locale");
    OptionSettings settings = forevertas::DefaultScriptedTargetOptionSettings();
    settings["script"] = "MIN car.y";
    okay &= Check(!forevertas::ValidateScriptedTargetOptionSettings(settings, 10u),
                  "custom target keywords followed the Turkish locale");
    okay &= Check(forevertas::CompileConditionScript(
                          "let limit = 300\nKMH(CAR.SPEED) > LIMIT").program.has_value(),
                  "condition names followed the Turkish locale");
    return okay;
}

bool TestLocaleIndependentFloatingPointSettings() {
    NumericLocaleGuard locale;
    if (!locale.ActivateCommaDecimalLocale()) {
        return Check(false, "no comma-decimal locale is installed for testing");
    }

    const auto parsed = forevertas::ParseFiniteDouble("-12.5e-1");
    bool okay = Check(parsed && std::abs(*parsed + 1.25) < 1e-12,
                      "dot decimal parsing followed LC_NUMERIC");
    const forevertas::InputScriptParseResult parsedScript =
            forevertas::ParseInputScript("12.50 steer -32768");
    okay &= Check(
            parsedScript && parsedScript.commands.size() == 1u &&
                    parsedScript.commands.front().userTimeMs == 12500,
            "input script parsing followed LC_NUMERIC");
    okay &= Check(!forevertas::ParseFiniteDouble("12,5"),
                  "comma decimal input was accepted");
    okay &= Check(!forevertas::ParseFiniteDouble("12.5x"),
                  "floating setting accepted trailing characters");

    const auto analogQuarter =
            forevertas::ParseNormalizedAnalogInput("0.25");
    okay &= Check(analogQuarter && *analogQuarter == 16384,
                  "analog setting quantization followed LC_NUMERIC");
    okay &= Check(!forevertas::ParseNormalizedAnalogInput("0,25"),
                  "comma-decimal analog setting was accepted");

    okay &= Check(
            ModifierAcceptsDotDecimals(
                    forevertas::kExistingEventPerturbationModifierId,
                    {{"steerDeltaMin", "-0.25"},
                     {"steerDeltaMax", "0.25"},
                     {"steerAbsoluteMin", "-0.75"},
                     {"steerAbsoluteMax", "0.75"}}),
            "existing-event decimal settings followed LC_NUMERIC");
    okay &= Check(
            ModifierAcceptsDotDecimals(
                    forevertas::kSmoothSteeringModifierId,
                    {{"amplitudeMin", "-0.25"},
                     {"amplitudeMax", "0.25"}}),
            "smooth-steering decimal settings followed LC_NUMERIC");
    okay &= Check(
            ModifierAcceptsDotDecimals(
                    forevertas::kInputInsertionModifierId,
                    {{"steerAbsoluteMin", "-0.75"},
                     {"steerAbsoluteMax", "0.75"},
                     {"steerOffsetMin", "-0.25"},
                     {"steerOffsetMax", "0.25"}}),
            "input-insertion decimal settings followed LC_NUMERIC");

    okay &= Check(
            EvaluatorAcceptsDotDecimals(
                    forevertas::kVelocityEvaluationId,
                    {{"mode", "projected"},
                     {"alignmentEnabled", "true"},
                     {"directionX", "0.5"},
                     {"directionY", "0.25"},
                     {"directionZ", "0.75"},
                     {"minAlignmentPercent", "12.5"}}),
            "velocity decimal settings followed LC_NUMERIC");
    okay &= Check(
            EvaluatorAcceptsDotDecimals(
                    forevertas::kPointTargetEvaluationId,
                    {{"x", "12.5"}, {"y", "-3.25"}, {"z", "0.75"}}),
            "point-target decimal settings followed LC_NUMERIC");
    okay &= Check(
            EvaluatorAcceptsDotDecimals(
                    forevertas::kPoseTargetEvaluationId,
                    {{"x", "12.5"},
                     {"yawDegrees", "22.5"},
                     {"pitchDegrees", "-7.25"},
                     {"rotationWeightPercent", "37.5"}}),
            "pose-target decimal settings followed LC_NUMERIC");
    okay &= Check(
            EvaluatorAcceptsDotDecimals(
                    forevertas::kVolumeEntryEvaluationId,
                    {{"centerX", "12.5"},
                     {"centerY", "-3.25"},
                     {"sizeX", "1.5"},
                     {"sizeY", "2.25"}}),
            "volume-entry decimal settings followed LC_NUMERIC");
    return okay;
}

bool TestSearchControl() {
    const OptionSettings defaults =
            forevertas::DefaultBasicBruteForceOptionSettings();
    bool okay = Check(
            defaults.at("autoPromoteBest") == "true" &&   // (the best becomes the base by default)
                    !forevertas::ValidateBasicBruteForceOptionSettings(
                            defaults, 10u),
            "default Basic search settings were rejected");
    okay &= Check(
            forevertas::ValidateBasicBruteForceOptionSettings(
                    {{"unexpected", "1"}}, 10u)
                    .has_value(),
            "an unexpected Basic search setting was accepted");
    okay &= Check(
            forevertas::ValidateBasicBruteForceOptionSettings(
                    {{"autoPromoteBest", "yes"}, {"collectAttempts", "0"}}, 10u)
                    .has_value(),
            "an invalid auto-promote setting was accepted");
    okay &= Check(defaults.at("collectAttempts") == "0", "a new best is not built on at once by default");
    for (const char *invalid : {"-1", "", "many", "2000000001"}) {
        okay &= Check(
                forevertas::ValidateBasicBruteForceOptionSettings(
                        {{"autoPromoteBest", "true"}, {"collectAttempts", invalid}}, 10u)
                        .has_value(),
                "an invalid number of attempts to collect was accepted");
    }
    okay &= Check(
            forevertas::ValidateBasicBruteForceOptionSettings(
                    defaults, 0u)
                    .has_value(),
            "zero tick duration was accepted");

    forevertas::SearchRunControl control;
    control.cancellationRequested = []() { return true; };
    try {
        static_cast<void>(forevertas::RunSearch(
                {"unused", "unused"}, &control));
        okay &= Check(false, "immediate hard abort was ignored");
    } catch (const forevertas::SearchCancelled &) {
    } catch (...) {
        okay &= Check(false, "immediate hard abort returned wrong failure");
    }
    return okay;
}

bool TestRollingThroughput() {
    using namespace std::chrono_literals;

    forevertas::app::RollingThroughput throughput;
    bool okay = Check(
            throughput.Observe(0u, 0s) == 0.0,
            "zero-duration throughput was not zero");
    okay &= Check(
            std::abs(throughput.Observe(50u, 5s) - 10.0) < 1e-9,
            "startup throughput average was incorrect");
    okay &= Check(
            std::abs(throughput.Observe(100u, 10s) - 10.0) < 1e-9,
            "ten-second throughput average was incorrect");
    okay &= Check(
            std::abs(throughput.Observe(250u, 15s) - 20.0) < 1e-9,
            "throughput included samples older than ten seconds");

    throughput.Reset();
    static_cast<void>(throughput.Observe(70u, 7s));
    static_cast<void>(throughput.Observe(190u, 13s));
    okay &= Check(
            std::abs(throughput.Observe(290u, 18s) - 20.0) < 1e-9,
            "throughput did not interpolate the ten-second boundary");

    throughput.Reset();
    static_cast<void>(throughput.Observe(100u, 5s));
    okay &= Check(
            throughput.Observe(100u, 15s) == 0.0,
            "idle throughput did not decay over the rolling window");
    return okay;
}

bool TestCudaBatchCalibrationStrategy() {
    using Calibrator = forevertas::CudaBatchCalibrator;
    // A device: a batch of n takes latency + n / rate, floored at one wave's latency.
    struct Device {
        double latency, rate;
        std::uint32_t capacity;
        double Seconds(std::uint32_t n) const {
            return std::max(latency, static_cast<double>(n) / rate) + latency * 0.2;
        }
    };
    // Runs the search loop's calibration; the batches' total time and the pick's throughput.
    const auto calibrate = [](const Device &device, Calibrator::Settings settings, double *spent) {
        settings.latencySeconds = device.Seconds(1u);
        Calibrator calibrator(settings);
        *spent = 0.0;
        for (int batch = 0; batch < 256 && !calibrator.Complete(); ++batch) {
            const std::uint32_t n = calibrator.CurrentBatchSize();
            if (n > device.capacity) {
                calibrator.CapacityUnavailable();
                continue;
            }
            const double seconds = device.Seconds(n);
            *spent += seconds;
            calibrator.Observe(n, std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                          std::chrono::duration<double>(seconds)));
        }
        return calibrator;
    };
    // The best power of two the device holds (what tuning by hand finds).
    const auto handTuned = [](const Device &device) {
        double best = 0.0;
        for (std::uint32_t n = 1u; n <= device.capacity; n *= 2u) {
            best = std::max(best, n / device.Seconds(n));
        }
        return best;
    };
    bool okay = true;
    const Device devices[] = {
            {0.038, 105000.0, 65536u},   // short timeline (RTX 5060: 150 ticks)
            {1.7, 6000.0, 65536u},       // long timeline (1700 ticks)
            {0.3, 40000.0, 16384u},      // memory-bound
            {0.01, 2000000.0, 1u << 22}, // tiny timeline, big device
    };
    for (const Device &device : devices) {
        Calibrator::Settings settings;
        settings.startBatchSize = 8192u;
        double spent = 0.0;
        const Calibrator calibrator = calibrate(device, settings, &spent);
        const std::uint32_t picked = calibrator.CurrentBatchSize();
        okay &= Check(calibrator.Complete(), "GPU calibration did not complete");
        okay &= Check(picked <= device.capacity, "GPU calibration picked a batch the device cannot hold");
        okay &= Check(picked / device.Seconds(picked) >= 0.9 * handTuned(device),
                      "GPU calibration picked a batch under 90% of the best by hand");
        okay &= Check(spent <= settings.budgetSeconds + device.Seconds(picked),
                      "GPU calibration overran its time budget");
    }

    // Noise: one fast pass among short batches does not decide.
    Calibrator noisy(Calibrator::Settings{1024u, 0.05, 10.0, 10.0});
    const auto observeRate = [](Calibrator *c, double rate) {
        const std::uint32_t n = c->CurrentBatchSize();
        c->Observe(n, std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::duration<double>(n / rate)));
    };
    for (double rate : {20000.0, 20000.0, 200000.0}) observeRate(&noisy, rate);   // 1024: median 20000
    for (double rate : {21000.0, 21000.0, 21000.0}) observeRate(&noisy, rate);    // 2048: +5%
    for (double rate : {21100.0, 21100.0, 21100.0}) observeRate(&noisy, rate);    // 4096: +0.5%: done
    okay &= Check(noisy.Complete() && noisy.BestBatchSize() == 4096u,
                  "GPU calibration followed an isolated fast pass");

    // A doubling that surely pays takes one batch.
    Calibrator quick(Calibrator::Settings{1024u, 0.05, 10.0, 10.0});
    for (double rate : {20000.0, 20000.0, 20000.0, 32000.0}) observeRate(&quick, rate);
    okay &= Check(quick.CurrentBatchSize() == 4096u, "GPU calibration measured a clear gain again");

    // A disturbed short batch is measured again.
    Calibrator disturbed(Calibrator::Settings{1024u, 0.05, 10.0, 10.0});
    disturbed.Observe(1024u, std::chrono::milliseconds(500), Calibrator::Disturbance::Possible);
    okay &= Check(!disturbed.HasReliableMeasurement(), "GPU calibration measured a disturbed batch");

    // The candidate budget ends calibration with the best measurement, never without one.
    Calibrator budget(Calibrator::Settings{1024u, 0.05, 10.0, 10.0});
    okay &= Check(!budget.CompleteWithBestMeasurement(), "GPU calibration completed without a measurement");
    for (int i = 0; i < 3; ++i) observeRate(&budget, 10000.0);
    okay &= Check(budget.CompleteWithBestMeasurement() && budget.CurrentBatchSize() == 1024u,
                  "GPU calibration did not keep its best measured batch");

    // Nothing the device holds: halved until it does.
    Calibrator small(Calibrator::Settings{4096u, 0.05, 10.0, 10.0});
    small.CapacityUnavailable();
    okay &= Check(!small.Complete() && small.CurrentBatchSize() == 2048u,
                  "GPU calibration did not halve an unavailable first batch");
    return okay;
}

bool TestCudaCalibrationSafety() {
    using forevertas::CudaCalibrationBatchProfile;
    using forevertas::CudaCalibrationDeviceLimits;
    using forevertas::CudaCalibrationSafetyPlanner;

    constexpr std::uint64_t gib = 1024ull * 1024ull * 1024ull;
    CudaCalibrationDeviceLimits limits;
    limits.totalMemoryBytes = 8u * gib;
    limits.freeMemoryBytes = 6u * gib;
    limits.maximumThreadsPerBlock = 1024u;
    limits.maximumGridDimensionX = 1000000u;
    limits.registersPerBlock = 65536u;
    limits.registersPerMultiprocessor = 65536u;
    limits.maximumThreadsPerMultiprocessor = 2048u;
    limits.maximumBlocksPerMultiprocessor = 32u;
    limits.multiprocessorCount = 32u;

    CudaCalibrationBatchProfile first;
    first.batchSize = 1u;
    first.batchCapacity = 1u;
    first.residentDeviceBytes = 100u * 1024u * 1024u;
    first.kernelMilliseconds = 1.0;
    first.simulationThreadsPerBlock = 256u;
    first.simulationRegistersPerThread = 32u;
    first.simulationActiveBlocksPerMultiprocessor = 8u;
    first.simulationTheoreticalOccupancy = 1.0;

    CudaCalibrationSafetyPlanner planner;
    bool okay = Check(
            !planner.Evaluate(1u, 1u, limits).safe,
            "CUDA calibration accepted an unprofiled device");
    planner.Observe(first);
    okay &= Check(
            planner.Evaluate(2u, 1u, limits).safe,
            "CUDA calibration rejected a safe measured growth step");

    CudaCalibrationBatchProfile second = first;
    second.batchSize = 2u;
    second.batchCapacity = 2u;
    second.residentDeviceBytes = 110u * 1024u * 1024u;
    second.kernelMilliseconds = 2.0;
    planner.Observe(second);

    CudaCalibrationDeviceLimits memoryLimited = limits;
    // (about 1 GB for 100 candidates; a quarter of what is free stays so)
    memoryLimited.freeMemoryBytes = 1u * gib;
    const auto memoryDecision =
            planner.Evaluate(100u, 2u, memoryLimited);
    okay &= Check(
            !memoryDecision.safe &&
                    memoryDecision.requiredTransientBytes > 0u &&
                    memoryDecision.reservedMemoryHeadroomBytes >=
                            256u * 1024u * 1024u,
            "CUDA calibration crossed the reserved memory headroom");

    CudaCalibrationDeviceLimits launchLimited = limits;
    launchLimited.maximumGridDimensionX = 10u;
    okay &= Check(
            !planner.Evaluate(2560u, 2u, launchLimited).safe,
            "CUDA calibration approached the grid launch limit");

    CudaCalibrationDeviceLimits watchdog = limits;
    okay &= Check(
            planner.Evaluate(300u, 2u, watchdog).safe,
            "CUDA calibration rejected a batch because of its predicted duration");

    CudaCalibrationDeviceLimits occupancyLimited = limits;
    occupancyLimited.registersPerMultiprocessor = 32768u;
    okay &= Check(
            !planner.Evaluate(2u, 2u, occupancyLimited).safe,
            "CUDA calibration exceeded multiprocessor occupancy limits");

    CudaCalibrationSafetyPlanner measuredWatchdog;
    CudaCalibrationBatchProfile nearWatchdog = first;
    nearWatchdog.batchSize = 32u;
    nearWatchdog.batchCapacity = 32u;
    nearWatchdog.kernelMilliseconds = 210.0;
    measuredWatchdog.Observe(nearWatchdog);
    watchdog.freeMemoryBytes = limits.freeMemoryBytes;
    const auto measuredWatchdogDecision =
            measuredWatchdog.Evaluate(32u, 32u, watchdog);
    okay &= Check(
            measuredWatchdogDecision.safe &&
                    measuredWatchdogDecision
                            .predictedKernelMilliseconds > 250.0,
            "CUDA calibration rejected a slow measured kernel");

    CudaCalibrationBatchProfile slowerSameBatch = nearWatchdog;
    slowerSameBatch.batchCapacity = 64u;
    slowerSameBatch.kernelMilliseconds = 220.0;
    measuredWatchdog.Observe(slowerSameBatch);
    const auto duplicateBatchDecision =
            measuredWatchdog.Evaluate(64u, 64u, watchdog);
    okay &= Check(
            duplicateBatchDecision.safe &&
                    duplicateBatchDecision
                            .predictedKernelMilliseconds >= 550.0,
            "CUDA calibration ignored the slowest profile for a batch "
            "measured under multiple capacities");

    CudaCalibrationSafetyPlanner decreasingKernel;
    CudaCalibrationBatchProfile slowerSmall = nearWatchdog;
    slowerSmall.batchSize = 2u;
    slowerSmall.batchCapacity = 2u;
    CudaCalibrationBatchProfile fasterLarge = nearWatchdog;
    fasterLarge.batchSize = 4u;
    fasterLarge.batchCapacity = 4u;
    fasterLarge.kernelMilliseconds = 100.0;
    decreasingKernel.Observe(slowerSmall);
    decreasingKernel.Observe(fasterLarge);
    const auto decreasingKernelDecision =
            decreasingKernel.Evaluate(3u, 4u, watchdog);
    okay &= Check(
            decreasingKernelDecision.safe &&
                    decreasingKernelDecision
                            .predictedKernelMilliseconds >= 262.5,
            "CUDA calibration underestimated a noisy decreasing kernel "
            "measurement");

    CudaCalibrationSafetyPlanner localMemory;
    CudaCalibrationBatchProfile localHeavy = first;
    localHeavy.simulationLocalBytesPerThread =
            4u * 1024u * 1024u;
    localMemory.Observe(localHeavy);
    CudaCalibrationDeviceLimits localLimited = limits;
    localLimited.freeMemoryBytes = 1400u * 1024u * 1024u;
    okay &= Check(
            localMemory.Evaluate(512u, 512u, localLimited).safe,
            "CUDA calibration counted the kernels' stacks a second time: "
            "they are taken since the first launch");

    // Another program took what was free: a size that ran in the session as
    // it is takes nothing more, any other still has to fit.
    CudaCalibrationSafetyPlanner heldSession;
    CudaCalibrationBatchProfile ran = first;
    ran.batchSize = ran.batchCapacity = 1024u;
    heldSession.Observe(ran);
    for (const std::uint64_t left : {std::uint64_t{0u}, std::uint64_t{60u} * 1024u * 1024u}) {
        CudaCalibrationDeviceLimits taken = limits;
        taken.freeMemoryBytes = left;
        okay &= Check(heldSession.Evaluate(1024u, 1024u, taken).safe &&
                              heldSession.Evaluate(100u, 1024u, taken).safe &&
                              !heldSession.Evaluate(1025u, 1025u, taken).safe &&
                              !heldSession.Evaluate(2048u, 1024u, taken).safe,
                      "a batch the session already ran was refused, or a larger one was not");
    }
    return okay;
}

bool TestCudaConfigurationCoverage() {
    bool okay = true;
    for (const auto &registration :
         forevertas::ModifierRegistry()) {
        try {
            const auto modifiers = forevertas::BuildCudaModifiers(
                    {{registration.id,
                      registration.defaultSettings}},
                    10u);
            okay &= Check(
                    modifiers.size() == 1u,
                    "a registered modifier was not translated for CUDA");
            if (modifiers.size() == 1u) {
                const auto window = std::visit(
                        [](const auto &modifier) {
                            return modifier.window;
                        },
                        modifiers.front());
                const auto minimum = forevertas::ParseSignedDecimal(
                        registration.defaultSettings.at("minTimeMs"));
                const auto maximum = forevertas::ParseSignedDecimal(
                        registration.defaultSettings.at("maxTimeMs"));
                okay &= Check(
                        minimum && maximum &&
                                window.minimumTimeMs == *minimum + 10 &&
                                window.maximumTimeMs == *maximum + 10,
                        "a CUDA input modifier did not receive the one-tick "
                        "offset");
            }
        } catch (...) {
            okay &= Check(
                    false,
                    "a registered modifier was rejected by CUDA");
        }
    }
    for (const auto &registration :
         forevertas::EvaluationTargetRegistry()) {
        try {
            const auto evaluator = forevertas::BuildCudaEvaluator(
                    {registration.id,
                     registration.defaultSettings},
                    10u);
            okay &= Check(
                    evaluator.has_value(),
                    "a registered evaluator skipped CUDA batching");
            if (registration.id == forevertas::kCustomVolumeEntryEvaluationId) {
                const auto *volume = std::get_if<forevervalidator::experimental::
                        PhysicsSandboxCudaCustomVolumeEntryEvaluator>(&*evaluator);
                okay &= Check(volume && volume->polygon.size() == 3u &&
                              volume->polygon.front().x == -5.0 &&
                              volume->depth == 5.0,
                              "custom volume GPU conversion lost prism geometry");
            }
        } catch (...) {
            okay &= Check(
                    false,
                    "a registered evaluator was rejected by CUDA");
        }
    }
    try {
        static_cast<void>(forevertas::BuildCudaModifiers(
                {{"unsupported-cuda-modifier", {}}}, 10u));
        okay &= Check(
                false,
                "unsupported CUDA modifier did not produce an error");
    } catch (const std::invalid_argument &) {
    }
    try {
        static_cast<void>(forevertas::BuildCudaEvaluator(
                {"unsupported-cuda-evaluator", {}}, 10u));
        okay &= Check(
                false,
                "unsupported CUDA evaluator did not produce an error");
    } catch (const std::invalid_argument &) {
    }
    return okay;
}

bool TestReplayPathRobustness() {
    namespace fs = std::filesystem;

    const auto nonce = std::chrono::steady_clock::now()
                               .time_since_epoch()
                               .count();
    const fs::path directory =
            fs::temp_directory_path() /
            fs::u8path("ForeverTAS replay paths #[]&' " +
                       std::to_string(nonce));
    struct DirectoryCleanup final {
        fs::path path;
        ~DirectoryCleanup() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } cleanup{directory};

    std::error_code error;
    fs::create_directories(directory, error);
    bool okay = Check(
            !error, "special-character replay directory creation failed");
    if (error) {
        return false;
    }

    const std::string fileName =
            "run with spaces #[]&' - "
            "\xE6\xB5\x8B\xE8\xAF\x95 - "
            "\xF0\x9F\x8F\x81.Replay.Gbx";
    const fs::path replayPath = directory / fs::u8path(fileName);
    constexpr std::array<std::byte, 8> payload{
            std::byte{0u},
            std::byte{1u},
            std::byte{2u},
            std::byte{127u},
            std::byte{128u},
            std::byte{200u},
            std::byte{254u},
            std::byte{255u}};
    {
        std::ofstream replay(replayPath, std::ios::binary);
        replay.write(
                reinterpret_cast<const char *>(payload.data()),
                static_cast<std::streamsize>(payload.size()));
        okay &= Check(
                replay.good(),
                "special-character replay file creation failed");
    }

    const std::string replayPathUtf8 = replayPath.u8string();
    const forevervalidator::ReplayIdentity identity{replayPathUtf8};
    auto result =
            forevertas::ReadReplayFileUtf8(replayPathUtf8, identity);
    okay &= Check(
            result &&
                    result.Value().size() == payload.size() &&
                    std::equal(
                            result.Value().begin(),
                            result.Value().end(),
                            payload.begin()),
            "UTF-8 replay path did not preserve the file contents");

    auto empty = forevertas::ReadReplayFileUtf8({}, {});
    okay &= Check(
            !empty &&
                    empty.Error().reason ==
                            forevervalidator::ValidationFailureReason::
                                    EmptyReplayPath,
            "empty replay path did not retain its validation error");

    const std::string missingPath =
            (directory / fs::u8path("missing # \xE2\x98\x83.Gbx"))
                    .u8string();
    auto missing = forevertas::ReadReplayFileUtf8(
            missingPath, {missingPath});
    okay &= Check(
            !missing &&
                    missing.Error().reason ==
                            forevervalidator::ValidationFailureReason::
                                    ReplayFileOpenFailed &&
                    missing.Error().relatedAsset == missingPath,
            "failed UTF-8 replay path did not retain its diagnostic path");
    return okay;
}

bool TestConditionLanguageParity() {
    const std::string script =
            "kmh(car.speed) >= 36\n"
            "deg(car.yaw) > 19.9\n"
            "deg(car.yaw) < 20.1\n"
            "deg(car.pitch) > 9.9\n"
            "deg(car.pitch) < 10.1\n"
            "deg(car.roll) > 29.9\n"
            "deg(car.roll) < 30.1\n"
            "distance(car.pos, variable(bf_target_point)) < 0.01\n"
            "car.prev.x = 1\n"
            "car.localvel.z = 10\n"
            "car.freewheel = 1\n"
            "car.lateralcontact = 1\n"
            "car.is_sliding = 1\n"
            "car.gear = 3\n"
            "car.rpm = 9000\n"
            "car.tr = 0.25\n"
            "car.tt = 2\n"
            "car.tbf = 1.5\n"
            "car.burnout = 1\n"
            "car.burnout_phase = 2\n"
            "car.cps = 3\n"  // two checkpoints and the lap line
            "car.completed_laps = 1\n"
            "car.laps = 1\n"
            "car.wheels.frontleft.groundcontact = 1\n"
            "car.wheels.frontleft.is = 1\n"
            "car.wheels.frontleft.surface = 2\n"
            "iterations = 17\n"
            "time_since(last_improvement.time) = 4";
    forevertas::ConditionVariables variables{{
            "bf_target_point", {4.0, 5.0, 6.0, true}}};
    const forevertas::ConditionCompileResult compiled =
            forevertas::CompileConditionScript(script, variables);
    if (compiled.error) {
        std::cerr << *compiled.error << '\n';
    }
    bool okay = Check(
            compiled.program.has_value() && !compiled.error,
            "BfV2-compatible condition script did not compile");
    if (!compiled.program) return false;
    PhysicsSandboxStateView previous;
    previous.car.position = {1.0f, 2.0f, 3.0f};
    PhysicsSandboxStateView current;
    current.car.position = {4.0f, 5.0f, 6.0f};
    current.car.linearSpeed = {0.0f, 0.0f, 10.0f};
    current.car.localSpeed = {0.0f, 0.0f, 10.0f};
    current.car.rotationX = 0.12767944f;
    current.car.rotationY = 0.14487813f;
    current.car.rotationZ = 0.23929833f;
    current.car.rotationW = 0.95154852f;
    current.car.freeWheeling = true;
    current.car.lateralContact = true;
    current.car.sliding = true;
    current.car.gear = 3;
    current.car.rpm = 9000.0f;
    current.car.turningRate = 0.25f;
    current.car.turboType = 2u;
    current.car.turboBoostFactor = 1.5f;
    current.car.burnoutPhase = 2u;
    current.checkpointsCollected = 2u;
    current.completedLaps = 1u;
    current.car.wheelContact[0] = true;
    current.car.wheelSliding[0] = true;
    current.car.wheelSurface[0] = 2u;
    okay &= Check(
            compiled.program->Evaluate(
                    previous, current,
                    {17u, 100.0, 90.0, 104.0}),
            "compiled condition rejected an eligible tick");
    current.completedLaps = 0u;
    current.checkpointsCollected = 3u;  // car.cps stays 3
    okay &= Check(!compiled.program->Evaluate(previous, current, {17u, 100.0, 90.0, 104.0}),
                  "compiled condition ignored completed laps");
    current.completedLaps = 1u;
    current.checkpointsCollected = 1u;
    okay &= Check(
            !compiled.program->Evaluate(
                    previous, current,
                    {17u, 100.0, 90.0, 104.0}),
            "compiled condition ignored car.cps");
    current.checkpointsCollected = 2u;
    current.car.linearSpeed.z = 9.0f;
    okay &= Check(
            !compiled.program->Evaluate(
                    previous, current,
                    {17u, 100.0, 90.0, 104.0}),
            "compiled condition accepted a tick below the speed threshold");
    const auto invalid = forevertas::CompileConditionScript(
            "kmh(car.speed) > 200\nnot_a_variable = 1");
    okay &= Check(
            !invalid.program && invalid.error &&
                    invalid.error->find("line 2") != std::string::npos,
            "condition compile error did not identify its source line");
    return okay;
}

// A box turned by yaw, pitch and roll: where it is entered, inside() and
// distance() against the car's place turned back into the box, the
// anti-triggers, and the turned volume a graphics card gets.
bool TestTurnedBoxes() {
    using Point = std::array<double, 3>;
    struct Turn { double yaw, pitch, roll; };
    const Point center{3.0, 2.0, -4.0};
    const Point half{2.0, 1.0, 3.0};
    // the yaw undone about y, then the pitch about x, then the roll about z
    const auto inBox = [&](const Turn &turn, Point p) {
        const auto undo = [](double degrees, double *a, double *b) {
            const double angle = -degrees * 3.14159265358979323846 / 180.0;
            const double c = std::cos(angle), s = std::sin(angle);
            const double first = c * *a - s * *b;
            *b = s * *a + c * *b;
            *a = first;
        };
        for (int axis = 0; axis < 3; ++axis) p[axis] -= center[axis];
        undo(turn.yaw, &p[2], &p[0]);
        undo(turn.pitch, &p[1], &p[2]);
        undo(turn.roll, &p[0], &p[1]);
        return p;
    };
    const auto inside = [&](const Turn &turn, const Point &p) {
        const Point local = inBox(turn, p);
        return std::abs(local[0]) <= half[0] && std::abs(local[1]) <= half[1] && std::abs(local[2]) <= half[2];
    };
    const auto distance = [&](const Turn &turn, const Point &p) {
        const Point local = inBox(turn, p);
        return std::hypot(std::max(std::abs(local[0]) - half[0], 0.0), std::max(std::abs(local[1]) - half[1], 0.0),
                          std::max(std::abs(local[2]) - half[2], 0.0));
    };
    const auto settingsOf = [&](const Turn &turn) {
        OptionSettings settings =
                forevertas::FindEvaluationTarget(forevertas::kVolumeEntryEvaluationId)->defaultSettings;
        settings["centerX"] = "3"; settings["centerY"] = "2"; settings["centerZ"] = "-4";
        settings["sizeX"] = "4"; settings["sizeY"] = "2"; settings["sizeZ"] = "6";
        settings["yawDegrees"] = std::to_string(turn.yaw);
        settings["pitchDegrees"] = std::to_string(turn.pitch);
        settings["rollDegrees"] = std::to_string(turn.roll);
        return settings;
    };
    bool okay = true;

    {
        // 2 m wide and turned 45 degrees, its corner is met sqrt(2) m before its center
        OptionSettings settings =
                forevertas::FindEvaluationTarget(forevertas::kVolumeEntryEvaluationId)->defaultSettings;
        settings["sizeX"] = settings["sizeY"] = settings["sizeZ"] = "2";
        settings["yawDegrees"] = "45";
        auto session = Evaluator(forevertas::kVolumeEntryEvaluationId, &settings)->CreateSession();
        PhysicsSandboxStateView previous;
        previous.timeMs = 100u;
        previous.car.position = {-10.0f, 0.0f, 0.0f};
        PhysicsSandboxStateView current = previous;
        current.timeMs = 110u;
        current.car.position = {0.0f, 0.0f, 0.0f};
        const auto sample = session->Observe(previous, current);
        okay &= Check(sample && std::abs(sample->timeMs - (110.0 - std::sqrt(2.0))) < 1e-6,
                      "a box turned 45 degrees was not entered at its corner");
        // settings from before boxes could turn
        for (const char *key : {"yawDegrees", "pitchDegrees", "rollDegrees"}) settings.erase(key);
        okay &= Check(!forevertas::FindEvaluationTarget(forevertas::kVolumeEntryEvaluationId)
                               ->validateSettings(settings, 10u),
                      "a box without angles was refused");
        settings["yawDegrees"] = "much";
        okay &= Check(forevertas::FindEvaluationTarget(forevertas::kVolumeEntryEvaluationId)
                              ->validateSettings(settings, 10u).has_value(),
                      "a box's angle that is no number was accepted");
    }

    const auto near = [](std::optional<double> value, double expected) {
        return value && std::abs(*value - expected) < 1e-6;
    };
    std::mt19937 random(11u);
    std::uniform_real_distribution<float> offset(-5.0f, 5.0f);
    const auto somewhere = [&] {
        PhysicsSandboxStateView state;
        state.car.position = {3.0f + offset(random), 2.0f + offset(random), -4.0f + offset(random)};
        return state;
    };
    const auto pointOf = [](const PhysicsSandboxStateView &state) {
        return Point{state.car.position.x, state.car.position.y, state.car.position.z};
    };
    for (const Turn &turn : {Turn{30, 0, 0}, Turn{0, -50, 0}, Turn{0, 0, 75}, Turn{90, 30, 0}, Turn{20, 35, -60}}) {
        const std::string name = std::to_string(turn.yaw) + " " + std::to_string(turn.pitch) + " " + std::to_string(turn.roll);
        forevertas::ConditionTrigger box;
        box.name = "Box 1";
        box.x = center[0]; box.y = center[1]; box.z = center[2];
        box.sizeX = 4.0; box.sizeY = 2.0; box.sizeZ = 6.0;
        box.yawDegrees = turn.yaw; box.pitchDegrees = turn.pitch; box.rollDegrees = turn.roll;
        // (through their text, as a custom target gets them)
        const auto triggers = forevertas::DecodeConditionTriggers(forevertas::EncodeConditionTriggers({box}));
        const auto in = forevertas::CompileConditionScript("inside(box1)", {}, triggers);
        const auto to = forevertas::CompileScalarExpression("distance(car.position, box1)", {}, triggers);
        if (!Check(in.program && to.program, "conditions on a turned box did not compile")) return false;
        OptionSettings settings = settingsOf(turn);
        const auto evaluator = Evaluator(forevertas::kVolumeEntryEvaluationId, &settings);
        int mismatches = 0, insides = 0;
        for (int sample = 0; sample < 1000; ++sample) {
            const PhysicsSandboxStateView state = somewhere();
            const Point p = pointOf(state);
            const bool expected = inside(turn, p);
            insides += expected;
            if (in.program->Evaluate(state, state, {}) != expected || !near(to.program->Evaluate(state, state, {}), distance(turn, p)) ||
                evaluator->CreateSession()->Observe(std::nullopt, state).has_value() != expected)
                ++mismatches;
        }
        okay &= Check(mismatches == 0 && insides > 10,
                      ("a turned box disagrees with its geometry at " + std::to_string(mismatches) + " of 1000 places: " + name).c_str());

        // on a graphics card
        const forevertas::OptionConfiguration target{forevertas::kVolumeEntryEvaluationId, settings};
        const auto gpu = forevertas::BuildCudaEvaluator(target, 10u);
        const auto *volume = gpu ? std::get_if<forevervalidator::experimental::PhysicsSandboxCudaCustomVolumeEntryEvaluator>(&*gpu) : nullptr;
        if (!Check(volume != nullptr && volume->turned && volume->polygon.size() == 4u && !volume->entrySpeed,
                   "a turned box is no turned volume on a graphics card")) return false;
        // the same volume as a shape on the CPU, with the car's places along
        // the volume's axes from its origin, checked against the box
        OptionSettings shape =
                forevertas::FindEvaluationTarget(forevertas::kCustomVolumeEntryEvaluationId)->defaultSettings;
        const auto text = [](double value) { std::ostringstream out; out.precision(17); out << value; return out.str(); };
        shape["plane"] = volume->plane == decltype(volume->plane)::XY ? "xy" : volume->plane == decltype(volume->plane)::XZ ? "xz" : "yz";
        shape["originX"] = shape["originY"] = shape["originZ"] = "0";
        shape["depth"] = text(volume->depth);
        shape["polygon"].clear();
        for (const auto &corner : volume->polygon)
            shape["polygon"] += (shape["polygon"].empty() ? "" : ";") + text(corner.x) + "," + text(corner.y);
        const auto prismEvaluator = Evaluator(forevertas::kCustomVolumeEntryEvaluationId, &shape);
        const auto along = [&](PhysicsSandboxStateView state) {
            const double x = state.car.position.x - volume->origin.x, y = state.car.position.y - volume->origin.y,
                         z = state.car.position.z - volume->origin.z;
            const auto on = [&](std::size_t axis) {
                return static_cast<float>(x * volume->axes[axis].x + y * volume->axes[axis].y + z * volume->axes[axis].z);
            };
            state.car.position = {on(0u), on(1u), on(2u)};
            return state;
        };
        const auto outside = forevertas::CompileConditionScript("outside(box1)", {}, triggers);
        const auto avoids = forevertas::CompileConditionScript("avoids(box1)", {}, triggers);
        if (!Check(outside.program && avoids.program, "an anti-trigger on a turned box did not compile")) return false;
        int wrongAnti = 0;
        int different = 0, crossings = 0;
        for (int sample = 0; sample < 1000; ++sample) {
            PhysicsSandboxStateView from = somewhere(), into = somewhere();
            from.timeMs = 100u; into.timeMs = 110u;
            const auto a = evaluator->CreateSession()->Observe(from, into);
            const auto b = prismEvaluator->CreateSession()->Observe(along(from), along(into));
            crossings += a.has_value();
            if (a.has_value() != b.has_value() || (a && std::abs(a->timeMs - b->timeMs) > 1e-4)) ++different;
            const bool touched = a.has_value() || inside(turn, pointOf(from));
            if (outside.program->Evaluate(from, into, {}) == inside(turn, pointOf(into)) ||
                avoids.program->Evaluate(from, into, {}) == touched) ++wrongAnti;
        }
        okay &= Check(wrongAnti == 0, ("an anti-trigger on a turned box is wrong at " + std::to_string(wrongAnti) +
                                       " of 1000 moves: " + name).c_str());
        okay &= Check(different == 0 && crossings > 10,
                      ("a graphics card's volume is not the box at " + std::to_string(different) + " of 1000 moves: " + name).c_str());
    }
    // a box that isn't turned stays what it was, on a graphics card and as text
    const auto plain = forevertas::BuildCudaEvaluator({forevertas::kVolumeEntryEvaluationId, settingsOf({0, 0, 0})}, 10u);
    okay &= Check(plain && std::holds_alternative<forevervalidator::experimental::PhysicsSandboxCudaVolumeEntryEvaluator>(*plain),
                  "a box that isn't turned became a prism");
    forevertas::ConditionTrigger straight;
    straight.name = "b"; straight.sizeX = straight.sizeY = straight.sizeZ = 1.0;
    okay &= Check(forevertas::EncodeConditionTriggers({straight}) == "box\tb\t0 0 0 1 1 1\n",
                  "a box that isn't turned is written differently");
    return okay;
}

// inside(...) and distance(..., trigger) against the geometry itself: a box,
// a convex shape, an L-shaped one (cut into triangles) and a pose.
bool TestTriggerConditions() {
    using forevertas::ConditionTrigger;
    ConditionTrigger box;
    box.kind = ConditionTrigger::Kind::Box;
    box.name = "Box 1";
    box.x = 10.0; box.y = 2.0; box.z = -4.0;
    box.sizeX = 4.0; box.sizeY = 2.0; box.sizeZ = 6.0;
    ConditionTrigger square;
    square.kind = ConditionTrigger::Kind::Shape;
    square.name = "Shape 1";
    square.x = 0.0; square.y = 1.0; square.z = 0.0;
    square.plane = 1;  // xz: corners (x, z), depth along y
    square.depth = 3.0;
    square.polygon = {{0.0, 4.0}, {4.0, 4.0}, {4.0, 0.0}, {0.0, 0.0}};  // clockwise
    ConditionTrigger ell;
    ell.kind = ConditionTrigger::Kind::Shape;
    ell.name = "L shape";
    ell.x = 5.0; ell.y = -1.0; ell.z = 2.0;
    ell.plane = 2;  // yz: corners (y, z), depth along x
    ell.depth = 2.0;
    ell.polygon = {{0.0, 0.0}, {4.0, 0.0}, {4.0, 1.0}, {1.0, 1.0}, {1.0, 4.0}, {0.0, 4.0}};
    ConditionTrigger pose;
    pose.kind = ConditionTrigger::Kind::Pose;
    pose.name = "Pose 1";
    pose.x = 1.0; pose.y = 2.0; pose.z = 3.0;
    const forevertas::ConditionTriggers triggers{box, square, ell, pose};

    using Corner = std::pair<double, double>;
    const auto inPolygon = [](const std::vector<Corner> &polygon, double u, double v) {
        bool inside = false;
        for (std::size_t i = 0, j = polygon.size() - 1u; i < polygon.size(); j = i++) {
            const Corner &a = polygon[j];
            const Corner &b = polygon[i];
            if ((a.second > v) != (b.second > v) && u < (b.first - a.first) * (v - a.second) / (b.second - a.second) + a.first)
                inside = !inside;
        }
        return inside;
    };
    const auto axes = [](const ConditionTrigger &shape) {
        return shape.plane == 0 ? std::array<int, 3>{0, 1, 2} : shape.plane == 1 ? std::array<int, 3>{0, 2, 1}
                                                                                 : std::array<int, 3>{1, 2, 0};
    };
    const auto shapeInside = [&](const ConditionTrigger &shape, const std::array<double, 3> &p) {
        const std::array<double, 3> origin{shape.x, shape.y, shape.z};
        const auto a = axes(shape);
        const double n = p[a[2]] - origin[a[2]];
        return n >= 0.0 && n <= shape.depth && inPolygon(shape.polygon, p[a[0]] - origin[a[0]], p[a[1]] - origin[a[1]]);
    };
    const auto shapeDistance = [&](const ConditionTrigger &shape, const std::array<double, 3> &p) {
        const std::array<double, 3> origin{shape.x, shape.y, shape.z};
        const auto a = axes(shape);
        const double u = p[a[0]] - origin[a[0]], v = p[a[1]] - origin[a[1]], n = p[a[2]] - origin[a[2]];
        double plane = 0.0;
        if (!inPolygon(shape.polygon, u, v)) {
            plane = std::numeric_limits<double>::infinity();
            for (std::size_t i = 0; i < shape.polygon.size(); ++i) {
                const Corner &s = shape.polygon[i];
                const Corner &e = shape.polygon[(i + 1u) % shape.polygon.size()];
                const double ex = e.first - s.first, ey = e.second - s.second;
                const double t = std::clamp(((u - s.first) * ex + (v - s.second) * ey) / (ex * ex + ey * ey), 0.0, 1.0);
                plane = std::min(plane, std::hypot(u - s.first - t * ex, v - s.second - t * ey));
            }
        }
        const double normal = std::max({-n, 0.0, n - shape.depth});
        return std::hypot(plane, normal);
    };
    const auto boxInside = [&](const std::array<double, 3> &p) {
        return std::abs(p[0] - box.x) <= box.sizeX / 2.0 && std::abs(p[1] - box.y) <= box.sizeY / 2.0 &&
               std::abs(p[2] - box.z) <= box.sizeZ / 2.0;
    };
    const auto boxDistance = [&](const std::array<double, 3> &p) {
        const double dx = std::max(std::abs(p[0] - box.x) - box.sizeX / 2.0, 0.0);
        const double dy = std::max(std::abs(p[1] - box.y) - box.sizeY / 2.0, 0.0);
        const double dz = std::max(std::abs(p[2] - box.z) - box.sizeZ / 2.0, 0.0);
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };

    bool okay = true;
    const auto condition = [&](const std::string &script) {
        const auto compiled = forevertas::CompileConditionScript(script, {}, triggers);
        okay &= Check(compiled.program.has_value(), ("did not compile: " + script + " " + compiled.error.value_or("")).c_str());
        return compiled.program;
    };
    const auto expression = [&](const std::string &script) {
        const auto compiled = forevertas::CompileScalarExpression(script, {}, triggers);
        okay &= Check(compiled.program.has_value(), ("did not compile: " + script + " " + compiled.error.value_or("")).c_str());
        return compiled.program;
    };
    const auto inBox = condition("inside(box1)");
    const auto inSquare = condition("inside(\"Shape 1\")");
    const auto inEll = condition("inside(lshape)");
    const auto toBox = expression("distance(car.position, BOX1)");
    const auto toSquare = expression("distance(car.pos, shape1)");
    const auto toEll = expression("distance(car.position, \"L shape\")");
    const auto toPose = expression("distance(car.position, pose1)");
    if (!okay) return false;

    std::mt19937 random(7u);
    std::uniform_real_distribution<float> coordinate(-3.0f, 14.0f);
    int mismatches = 0;
    for (int sample = 0; sample < 2000; ++sample) {
        PhysicsSandboxStateView state;
        state.car.position = {coordinate(random), coordinate(random) * 0.5f, coordinate(random) - 5.0f};
        const std::array<double, 3> p{state.car.position.x, state.car.position.y, state.car.position.z};
        const auto near = [](std::optional<double> value, double expected) {
            return value && std::abs(*value - expected) < 1e-6;
        };
        if (inBox->Evaluate(state, state, {}) != boxInside(p) || inSquare->Evaluate(state, state, {}) != shapeInside(square, p) ||
            inEll->Evaluate(state, state, {}) != shapeInside(ell, p) ||
            !near(toBox->Evaluate(state, state, {}), boxDistance(p)) ||
            !near(toSquare->Evaluate(state, state, {}), shapeDistance(square, p)) ||
            !near(toEll->Evaluate(state, state, {}), shapeDistance(ell, p)) ||
            !near(toPose->Evaluate(state, state, {}), std::sqrt((p[0] - 1.0) * (p[0] - 1.0) + (p[1] - 2.0) * (p[1] - 2.0) +
                                                                (p[2] - 3.0) * (p[2] - 3.0))))
            ++mismatches;
    }
    okay &= Check(mismatches == 0, ("trigger conditions disagree with the geometry at " + std::to_string(mismatches) +
                                    " of 2000 positions").c_str());
    const auto refused = [&](const std::string &script, const std::string &message) {
        const auto compiled = forevertas::CompileConditionScript(script, {}, triggers);
        okay &= Check(!compiled.program && compiled.error && compiled.error->find(message) != std::string::npos,
                      ("not refused as expected: " + script + " -> " + compiled.error.value_or("(compiled)")).c_str());
    };
    // as text for a custom target's settings, and back
    const forevertas::ConditionTriggers again =
            forevertas::DecodeConditionTriggers(forevertas::EncodeConditionTriggers(triggers));
    okay &= Check(again.size() == 4u && again[1].name == "Shape 1" && again[1].plane == 1 &&
                          again[2].polygon == ell.polygon && again[0].sizeZ == 6.0 && again[3].z == 3.0,
                  "triggers did not come back the same from their text");
    OptionSettings scripted = forevertas::FindEvaluationTarget(forevertas::kScriptedTargetEvaluationId)->defaultSettings;
    scripted["script"] = "min distance(car.position, shape1)";
    okay &= Check(forevertas::ValidateScriptedTargetOptionSettings(scripted, 10u).has_value(),
                  "a custom target named a trigger it was not given");
    scripted["triggers"] = forevertas::EncodeConditionTriggers(triggers);
    const auto givenError = forevertas::ValidateScriptedTargetOptionSettings(scripted, 10u);
    okay &= Check(!givenError.has_value(),
                  ("a custom target refused a trigger it was given: " + givenError.value_or("")).c_str());
    refused("inside(box9)", "no trigger called 'box9'");
    refused("inside(pose1)", "is a car pose");
    refused("distance(car.velocity, box1) < 2", "takes car.position");
    return okay;
}

bool TestBooleanConditions() {
    using namespace forevertas;
    const auto plain = CompileConditionScript("car.x == 1 OR car.y = 1 AND car.z != 0");
    const auto grouped = CompileConditionScript("(car.x == 1 || car.y == 1) && (car.z != 0)");
    bool okay = Check(plain.program && grouped.program, "boolean grammar did not compile");
    if (!okay) return false;
    PhysicsSandboxStateView state;
    for (int a = 0; a <= 1; ++a) {
        for (int b = 0; b <= 1; ++b) {
            for (int c = 0; c <= 1; ++c) {
                state.car.position = {static_cast<float>(a), static_cast<float>(b), static_cast<float>(c)};
                okay &= Check(plain.program->Evaluate(state, state, {}) == (a || (b && c)),
                              "AND/OR precedence changed the truth table");
                okay &= Check(grouped.program->Evaluate(state, state, {}) == ((a || b) && c),
                              "boolean parentheses changed the truth table");
            }
        }
    }
    const ConditionVariables names{{"a#b//c", {1, 0, 0, false}},
                                   {"quote\"#slash\\", {2, 0, 0, false}}};
    const auto commented = CompileConditionScript(
            "# retained condition\n// another disabled line\n"
            "var(\"a#b//c\") == 1 # inline\n"
            "var(\"quote\\\"#slash\\\\\") != 0 // trailing\n"
            "((1 + 2) * 3) = 9 aNd distance((0,0,0),(1,0,0)) == 1\n", names);
    okay &= Check(commented.program && commented.program->Evaluate(state, state, {}),
                  "quoted comment markers, escapes, vectors, or arithmetic groups failed");
    const auto empty = CompileConditionScript(" \n# disabled\n// disabled\n");
    okay &= Check(!empty.program && !empty.error, "comment-only conditions were not empty");
    for (const std::string source : {
                 "1 == 1\n0 == 1 OR 1 == 1 AND 0 == 1",
                 "(1 == 1 OR 0 == 1) AND 0 == 1"}) {
        const auto result = CompileConditionScript(source);
        okay &= Check(result.program && !result.program->Evaluate(state, state, {}),
                      "line conjunction or boolean grouping accepted a false condition");
    }
    for (const std::string source : {
                 "1 === 1", "1 !== 0", "1 = 1 OR", "(1 = 1", "1 = 1 & 1 = 1",
                 "1 = 1 ANDOR 1 = 1", "1 = 1 ORANGE", "1 = 1 1 = 1",
                 "var(\"unterminated) = 1", "distance(1,(0,0,0)) = 0",
                 "var(\"v\") == 1"}) {
        const auto result = CompileConditionScript("# first line\n" + source,
                {{"v", {0, 0, 0, true}}});
        okay &= Check(!result.program && result.error && result.error->find("line 2") != std::string::npos,
                      "invalid boolean condition lost its source line");
    }
    std::string nested(1000, '(');
    nested += "1 = 1" + std::string(1000, ')');
    const auto tooDeep = CompileConditionScript(nested);
    okay &= Check(tooDeep.error && tooDeep.error->find("nesting") != std::string::npos,
                  "deep boolean input bypassed its nesting limit");
    std::string tooMany = "1";
    for (int i = 0; i < 1024; ++i) tooMany += "+1";
    const auto instructions = CompileConditionScript(tooMany + "=1025");
    okay &= Check(instructions.error && instructions.error->find("2048-instruction") != std::string::npos,
                  "boolean input bypassed its instruction limit");
    std::string stacked;
    for (int i = 0; i < 34; ++i) stacked += "1+(";
    stacked += "1" + std::string(34, ')') + "=35";
    const auto stack = CompileConditionScript(stacked);
    okay &= Check(stack.error && stack.error->find("32-value") != std::string::npos,
                  "deep operands bypassed the shared GPU stack limit");
    okay &= Check(CompileConditionScript(std::string(16385, ' ')).error.has_value(),
                  "oversized source bypassed its limit");
    auto target = DefaultScriptedTargetOptionSettings();
    target["script"] = "// retained target\nmin car.speed // retained objective";
    okay &= Check(!ValidateScriptedTargetOptionSettings(target, 10),
                  "custom targets did not share comment syntax");
    const auto scalar = CompileScalarExpression("var(\"a#b//c\") // trailing", names);
    okay &= Check(scalar.program && scalar.program->Evaluate(state, state, {}) == 1.0,
                  "scalar comments damaged quoted external variable names");
    return okay;
}

bool TestScriptedTarget() {
    OptionSettings settings = forevertas::DefaultScriptedTargetOptionSettings();
    settings["script"] =
            "# BfV2-style objectives\nmax kmh(car.speed) # speed\n"
            "min car.y\ntarget 100 car.x";
    bool okay = Check(
            !forevertas::ValidateScriptedTargetOptionSettings(
                    settings, 10u),
            "valid custom target script did not compile");
    const auto gpu = forevertas::BuildCudaEvaluator(
            {forevertas::kScriptedTargetEvaluationId, settings}, 10u);
    const auto *gpuScript = gpu
            ? std::get_if<forevervalidator::experimental::
                                  PhysicsSandboxCudaScriptedEvaluator>(
                      &*gpu)
            : nullptr;
    okay &= Check(gpuScript && gpuScript->objectives.size() == 3u &&
                          gpuScript->objectives[2].target == 100.0 &&
                          !gpuScript->objectives[0].instructions.empty(),
                  "custom target did not expose GPU objective instructions");
    const auto evaluator = forevertas::CreateScriptedTargetEvaluator(
            settings, 10u);
    okay &= Check(evaluator->CompareAtEndOnly() &&
                          evaluator->Plan(6000, 1000, 10).startTimeMs == 10 &&
                          evaluator->Plan(6000, 1000, 10).endTimeMs == 6000,
                  "custom target lost the pre-mutation evaluation window");
    auto session = evaluator->CreateSession();
    PhysicsSandboxStateView previous;
    PhysicsSandboxStateView current;
    current.timeMs = 1000;
    current.car.linearSpeed = {10.0f, 0.0f, 0.0f};
    current.car.position = {90.0f, 5.0f, 0.0f};
    const auto first = session->Observe(previous, current);
    okay &= Check(first && first->objectiveScores.size() == 3u &&
                          first->metricValues.size() == 3u &&
                          std::abs(first->metricValues[0] - 36.0) < 1e-9,
                  "custom target did not expose all objective metrics");
    previous = current;
    current.timeMs = 1010;
    current.car.linearSpeed = {9.0f, 0.0f, 0.0f};
    current.car.position = {95.0f, 6.0f, 0.0f};
    const auto accumulated = session->Observe(previous, current);
    okay &= Check(accumulated &&
                          accumulated->metricValues[0] == 36.0 &&
                          accumulated->metricValues[1] == 5.0 &&
                          accumulated->metricValues[2] == 95.0,
                  "custom target did not accumulate per-objective bests");
    // its time: when the first objective was best (1000), not the last tick
    okay &= Check(accumulated && accumulated->timeMs == 1000.0,
                  "custom target time was not when its first objective was best");
    previous = current;
    current.timeMs = 1020;
    current.car.linearSpeed = {11.0f, 0.0f, 0.0f};
    const auto faster = session->Observe(previous, current);
    okay &= Check(faster && faster->timeMs == 1020.0,
                  "custom target time did not follow its first objective's new best");
    previous = current;
    current.timeMs = 1030;
    const auto level = session->Observe(previous, current);
    okay &= Check(level && level->timeMs == 1020.0,
                  "custom target time moved on an equal value");
    EvaluationSample better = *accumulated;
    better.objectiveScores[2] += 1.0;
    okay &= Check(evaluator->IsBetter(better, *accumulated),
                  "Pareto improvement was rejected");
    better.objectiveScores[1] -= 1.0;
    okay &= Check(!evaluator->IsBetter(better, *accumulated),
                  "incomparable Pareto result was accepted");
    settings["script"] = "max car.speed\nmin unknown.value";
    const auto invalid =
            forevertas::ValidateScriptedTargetOptionSettings(settings, 10u);
    okay &= Check(invalid && invalid->find("line 2") != std::string::npos,
                  "custom target error did not identify the line");
    settings["script"] = "max car.speed\nmin kmh((1,2,3))";
    const auto nonScalar =
            forevertas::ValidateScriptedTargetOptionSettings(settings, 10u);
    okay &= Check(nonScalar &&
                          nonScalar->find("line 2") != std::string::npos &&
                          nonScalar->find("finite scalar") != std::string::npos,
                  "non-scalar custom target was not rejected at compile time");
    settings["script"] = "max car.speed\nmin iterations";
    const auto dynamicMetric =
            forevertas::ValidateScriptedTargetOptionSettings(settings, 10u);
    okay &= Check(dynamicMetric &&
                          dynamicMetric->find("line 2") != std::string::npos,
                  "search-time custom metric was not rejected at its line");
    // Simulation time is not a custom-target value; the Time target owns it.
    settings["script"] = "min time.ms";
    const auto simulationTime =
            forevertas::ValidateScriptedTargetOptionSettings(settings, 10u);
    okay &= Check(simulationTime && simulationTime->find("line 1") != std::string::npos,
                  "custom targets still accept simulation time");
    okay &= Check(std::none_of(forevertas::ConditionSymbols().begin(),
                               forevertas::ConditionSymbols().end(),
                               [](const auto &symbol) { return symbol.name == "time.ms"; }),
                  "simulation time is still listed as a condition property");

    // Time target: the first tick with all conditions true, earliest or latest.
    auto timeSettings = forevertas::DefaultTimeOptionSettings();
    timeSettings["minTimeMs"] = "20";
    timeSettings["maxTimeMs"] = "100";
    const auto earliest = forevertas::CreateTimeEvaluator(timeSettings, 10u);
    okay &= Check(earliest->Plan(100, 0, 10).startTimeMs == 20 &&
                          earliest->Plan(100, 50, 10).startTimeMs == 20 &&
                          earliest->Plan(100, 0, 10).endTimeMs == 100,
                  "the Time target window skipped ticks before the first mutation");
    auto earliestSession = earliest->CreateSession();
    const auto eligible = forevertas::CompileConditionScript("car.x >= 10");
    std::optional<EvaluationSample> earliestSample;
    int observations = 0;
    for (int tick = 20; tick <= 100 && !earliestSession->IsComplete(); tick += 10) {
        previous = current;
        current.timeMs = tick;
        current.car.position.x = static_cast<float>(tick - 20);
        if (eligible.program->Evaluate(previous, current, {100u, 9000, 8000, 9999})) {
            earliestSample = earliestSession->Observe(previous, current);
            ++observations;
        }
    }
    okay &= Check(earliestSample && earliestSample->score == 30 && earliestSample->timeMs == 30 &&
                          observations == 1 && earliestSession->IsComplete() &&
                          earliestSample->description == "Conditions first met at " +
                                  forevertas::FormatRaceTimeMilliseconds(30),
                  "the Time target did not keep the first tick its conditions held");
    auto laterSession = earliest->CreateSession();
    current.timeMs = 50;
    const auto later = laterSession->Observe(previous, current);
    okay &= Check(later && earliestSample && earliest->IsBetter(*earliestSample, *later) &&
                          !earliest->IsBetter(*later, *earliestSample),
                  "As early as possible preferred a later first match");
    timeSettings["goal"] = "latest";
    const auto latest = forevertas::CreateTimeEvaluator(timeSettings, 10u);
    okay &= Check(later && earliestSample && latest->IsBetter(*later, *earliestSample) &&
                          !latest->IsBetter(*earliestSample, *later),
                  "As late as possible preferred an earlier first match");
    const auto earliestGpu = forevertas::BuildCudaEvaluator(
            {forevertas::kTimeEvaluationId, forevertas::DefaultTimeOptionSettings()}, 10u);
    const auto latestGpu = forevertas::BuildCudaEvaluator(
            {forevertas::kTimeEvaluationId, timeSettings}, 10u);
    const auto *earliestKind = earliestGpu
            ? std::get_if<forevervalidator::experimental::PhysicsSandboxCudaConditionTimeEvaluator>(&*earliestGpu)
            : nullptr;
    const auto *latestKind = latestGpu
            ? std::get_if<forevervalidator::experimental::PhysicsSandboxCudaConditionTimeEvaluator>(&*latestGpu)
            : nullptr;
    okay &= Check(earliestKind && !earliestKind->maximize && latestKind && latestKind->maximize,
                  "the Time target did not map to the GPU first-match evaluator");
    timeSettings["goal"] = "sideways";
    okay &= Check(forevertas::ValidateTimeOptionSettings(timeSettings, 10u).has_value(),
                  "an unknown Time goal was accepted");
    return okay;
}

bool TestSteeringInsertionHoldRange() {
    using namespace forevertas;
    auto settings = DefaultInputInsertionSettings();
    ApplyOverrides(&settings, {{"minTimeMs", "100"}, {"maxTimeMs", "150"},
                              {"steerMode", "absolute"}, {"steerAbsoluteMin", "0.5"},
                              {"steerAbsoluteMax", "0.5"}, {"steerMinCount", "1"},
                              {"steerMaxCount", "1"}, {"steerMinHoldMs", "30"},
                              {"steerMaxHoldMs", "50"}});
    if (const auto error = ValidateInputInsertionSettings(settings, 10u)) {
        std::cerr << "valid steering insertion range 30..50 ms refused: " << *error << '\n';
        return false;
    }

    const auto gpu = BuildCudaModifiers({{kInputInsertionModifierId, settings}}, 10u);
    const auto *const insertion =
            std::get_if<forevervalidator::experimental::PhysicsSandboxCudaInputInsertionModifier>(&gpu.front());
    if (!insertion || insertion->steeringMinimumHoldMs != 30 || insertion->steering.maximumHoldMs != 50)
        return Check(false, "device bridge shifted or lost the steering hold bounds");

    auto mutator = CreateInputInsertionMutator(settings, 10u);
    const std::vector<SandboxInputEvent> baseline{Steering(0, -8192)};
    bool okay = true;
    bool starts[3]{};
    bool lengths[3]{};
    for (std::uint64_t draw = 0u; draw < 256u; ++draw) {
        const auto result = mutator->Mutate({baseline, draw});
        const auto &events = result.inputs;
        if (events.size() != 3u) return Check(false, "positive hold did not have a restore edge");
        const auto start = events[1].timeMs;
        const auto end = events[2].timeMs;
        const auto length = end - start;
        if (start < 100 || start > 120 || end > 150 || length < 30 ||
            length > 50 || start % 10 || end % 10)
            return Check(false, "positive hold sampled outside inclusive tick/length range");
        starts[(start - 100) / 10] = true;
        lengths[(length - 30) / 10] = true;
        okay &= Check(events[1].value.analog == 32768 && events[2].value.analog == -8192,
                      "positive hold did not restore the original steering");
    }
    for (bool sample : starts) okay &= Check(sample, "eligible start tick not sampled");
    for (bool sample : lengths) okay &= Check(sample, "eligible duration not sampled");

    const std::vector<std::vector<std::uint32_t>> allocations{{1u, 0u, 0u}};
    const MutationSegment beyondLastStart{{130, 150}, &allocations};
    const MutationSegment atLastStart{{120, 120}, &allocations};
    MutationRequest segmented{baseline};
    segmented.segment = &beyondLastStart;
    okay &= Check(SameEvents(mutator->Mutate(segmented).inputs, baseline),
                  "Tree inserted before its anchor range or shorter than requested");
    segmented.segment = &atLastStart;
    const auto atEdge = mutator->Mutate(segmented).inputs;
    okay &= Check(atEdge.size() == 3u && atEdge[1].timeMs == 120 && atEdge[2].timeMs == 150,
                  "Tree cannot start in its anchor segment and hold to the pass boundary");

    for (const char *minimum : {"35", "60", "-10"}) {
        auto wrong = settings;
        wrong["steerMinHoldMs"] = minimum;
        okay &= Check(ValidateInputInsertionSettings(wrong, 10u).has_value(),
                      "invalid steering minimum was accepted");
    }
    auto tooShort = settings;
    tooShort["maxTimeMs"] = "120";
    // more changes than an attempt can make while Stop waits for it
    for (const char *const channel : {"steer", "accelerate", "brake"}) {
        auto many = settings;
        many[std::string(channel) + "Enabled"] = "true";
        many[std::string(channel) + "MaxCount"] = "10000";
        okay &= Check(!ValidateInputInsertionSettings(many, 10u), "10000 added inputs were refused");
        many[std::string(channel) + "MaxCount"] = "4000000000";
        okay &= Check(ValidateInputInsertionSettings(many, 10u).has_value(), "4000000000 added inputs were accepted");
    }
    {
        auto bends = DefaultSmoothSteeringSettings();
        bends["deformationCount"] = "10000";
        okay &= Check(!ValidateSmoothSteeringSettings(bends, 10u), "10000 bends were refused");
        bends["deformationCount"] = "4000000000";
        okay &= Check(ValidateSmoothSteeringSettings(bends, 10u).has_value(), "4000000000 bends were accepted");
    }
    okay &= Check(ValidateInputInsertionSettings(tooShort, 10u).has_value(),
                  "hold does not fit the active pass window");
    tooShort["steerEnabled"] = "false";
    okay &= Check(!ValidateInputInsertionSettings(tooShort, 10u),
                  "disabled steering refuses an impossible hold window");

    settings["steerMinHoldMs"] = "0";
    settings["accelerateEnabled"] = settings["brakeEnabled"] = "true";
    const auto explicitDefault = CreateInputInsertionMutator(settings, 10u);
    settings.erase("steerMinHoldMs");
    const auto legacy = CreateInputInsertionMutator(settings, 10u);
    for (std::uint64_t draw = 0u; draw < 256u; ++draw) {
        okay &= Check(SameEvents(explicitDefault->Mutate({baseline, draw}).inputs,
                                 legacy->Mutate({baseline, draw}).inputs),
                      "explicit zero minimum changed an old setup's draw");
    }
    if (okay) std::cout << "steering hold: 256 bounded draws, 256 legacy comparisons, "
                           "two segment edges and five validation cases\n";
    return okay;
}

bool TestRedundantSteeringInsertion() {
    const auto *registration = forevertas::FindModifier(forevertas::kInputInsertionModifierId);
    auto settings = registration->defaultSettings;
    settings["minTimeMs"] = settings["maxTimeMs"] = "100";
    settings["steerMode"] = "absolute";
    settings["steerAbsoluteMin"] = settings["steerAbsoluteMax"] = "0";
    settings["steerMinCount"] = settings["steerMaxCount"] = "1";
    settings["steerMaxHoldMs"] = "0";
    auto mutator = registration->create(settings, 10);
    const std::vector<SandboxInputEvent> zero{Steering(0, 0)};
    MutationRequest request{zero};
    const auto legacy = mutator->Mutate(request);
    request.pruneRedundantAnalogInsertions = true;
    const auto pruned = mutator->Mutate(request);
    bool okay = Check(legacy.inputs.size() == 2 && SameEvents(pruned.inputs, zero) &&
                      pruned.mutationCount == 0, "zero-to-zero insertion was not conservatively pruned");
    const std::vector<SandboxInputEvent> nonzero{Steering(0, 65536)};
    okay &= Check(mutator->Mutate({nonzero, 0, 0, 10, 0, false, 0, true}).inputs.size() == 2,
                  "nonzero-to-zero release was pruned");
    const std::vector<SandboxInputEvent> originalZero{Steering(0, 0), Steering(100, 0)};
    okay &= Check(SameEvents(mutator->Mutate({originalZero, 0, 0, 10, 0, false, 0, true}).inputs,
                            originalZero), "original redundant event was deleted");
    settings["maxTimeMs"] = "300";
    settings["steerMinCount"] = settings["steerMaxCount"] = "3";
    settings["steerMaxHoldMs"] = "200";
    settings["accelerateEnabled"] = settings["brakeEnabled"] = "true";
    settings["accelerateMinCount"] = settings["brakeMinCount"] = "2";
    settings["accelerateMaxCount"] = settings["brakeMaxCount"] = "2";
    mutator = registration->create(settings, 10);
    const std::vector<SandboxInputEvent> original{
        Steering(0, 0), Switch(0, SandboxInputAction::Accelerate, true),
        Steering(120, 32768), Switch(170, SandboxInputAction::Respawn, true),
        Steering(190, 0), Steering(250, -65536), Steering(310, 0)};
    for (std::uint64_t seed = 0; seed < 128; ++seed) {
        const auto unpruned = mutator->Mutate({original, seed});
        const auto retained = mutator->Mutate({original, seed, 0, 10, 0, false, 0, true});
        for (int time = 0; time <= 400; time += 10) {
            okay &= Check(forevertas::SteeringStateAt(unpruned.inputs, time) ==
                          forevertas::SteeringStateAt(retained.inputs, time),
                          "pruning changed an overwritten interval or restoration");
        }
        const auto nonSteering = [](auto events) {
            events.erase(std::remove_if(events.begin(), events.end(),
                    [](const auto &event) { return event.action == SandboxInputAction::Steer; }), events.end());
            return events;
        };
        okay &= Check(SameEvents(nonSteering(unpruned.inputs), nonSteering(retained.inputs)),
                      "pruning changed structural events or subsequent RNG draws");
        okay &= Check(retained.mutationCount == forevertas::EffectiveInputChangeCount(original, retained.inputs),
                      "pruned mutation count describes discarded events");
    }
    okay &= CheckCompositeWindowParity({{forevertas::kInputInsertionModifierId, settings}},
                                       128, "pruned insertion window", true);
    return okay;
}

}  // namespace

// Earliest time whose events differ between two time-sorted timelines.
std::optional<std::int64_t> EarliestDifference(
        const std::vector<SandboxInputEvent> &left,
        const std::vector<SandboxInputEvent> &right) {
    std::size_t index = 0u;
    while (index < left.size() && index < right.size() &&
           forevertas::SameInputEvent(left[index], right[index])) {
        ++index;
    }
    if (index == left.size() && index == right.size()) return std::nullopt;
    if (index == left.size()) return right[index].timeMs;
    if (index == right.size()) return left[index].timeMs;
    return std::min<std::int64_t>(left[index].timeMs, right[index].timeMs);
}

std::size_t CountEvents(const std::vector<SandboxInputEvent> &events,
                        SandboxInputAction action,
                        std::int64_t minimumTimeMs,
                        std::int64_t maximumTimeMs) {
    return static_cast<std::size_t>(std::count_if(
            events.begin(), events.end(),
            [&](const SandboxInputEvent &event) {
                return event.action == action &&
                        event.timeMs >= minimumTimeMs &&
                        event.timeMs <= maximumTimeMs;
            }));
}

bool TestModifierAnchorsAndSegments() {
    constexpr const char *ids[] = {
            forevertas::kRandomSteeringModifierId,
            forevertas::kExistingEventPerturbationModifierId,
            forevertas::kSmoothSteeringModifierId,
            forevertas::kInputInsertionModifierId,
            forevertas::kInputDeletionModifierId};
    const std::vector<SandboxInputEvent> baseline = ModifierParityBaseline();
    const forevertas::MutationTimeRange range{600, 990};
    const std::vector<std::vector<std::uint32_t>> slotCounts{{2u, 1u, 1u}};
    const forevertas::MutationSegment segment{range, &slotCounts};
    bool okay = true;
    for (std::uint32_t index = 0u; index < std::size(ids); ++index) {
        const std::vector<ModifierParitySpec> specs{{
                ids[index],
                ModifierParitySettings(
                        ids[index], 100, 1700, 1179926867u + index)}};
        std::unique_ptr<forevertas::CompositeInputMutator> recorder =
                BuildParityComposite(specs);
        std::unique_ptr<forevertas::CompositeInputMutator> reference =
                BuildParityComposite(specs);
        const std::int64_t mutableFromTimeMs =
                recorder->EarliestMutationTimeMs();
        std::size_t changedSegments = 0u;
        for (std::uint64_t iteration = 0u; iteration < 64u; ++iteration) {
            std::vector<forevertas::MutationAnchor> anchors;
            const MutationResult recorded = recorder->Mutate(
                    {baseline, iteration, 0u, 10u, mutableFromTimeMs,
                     false, 0u, false, &anchors});
            const MutationResult plain = reference->Mutate(
                    {baseline, iteration, 0u, 10u, mutableFromTimeMs,
                     false, 0u});
            okay &= Check(SameEvents(recorded.inputs, plain.inputs),
                          "recording anchors changed an ordinary draw");
            for (const forevertas::MutationAnchor &anchor : anchors) {
                okay &= Check(anchor.timeMs >= 100 && anchor.timeMs <= 1700 &&
                                      anchor.passIndex == 0u &&
                                      anchor.slot < 3u,
                              "a modifier anchor left its window");
            }
            const std::optional<std::int64_t> earliest =
                    EarliestDifference(baseline, recorded.inputs);
            if (earliest) {
                const auto first = std::min_element(
                        anchors.begin(), anchors.end(),
                        [](const auto &left, const auto &right) {
                            return left.timeMs < right.timeMs;
                        });
                okay &= Check(first != anchors.end() &&
                                      *earliest >= first->timeMs,
                              "a modifier changed inputs before its "
                              "earliest anchor");
            }

            const MutationResult drawn = recorder->Mutate(
                    {baseline, iteration, 0u, 10u, range.minimumTimeMs, true,
                     2u * iteration + 1u, false, nullptr, &segment});
            const MutationResult repeated = reference->Mutate(
                    {baseline, iteration, 0u, 10u, range.minimumTimeMs, true,
                     2u * iteration + 2u, false, nullptr, &segment});
            if (!drawn.windowPatch || !repeated.windowPatch) {
                okay &= Check(false, "a segment draw returned no patch");
                continue;
            }
            const std::vector<SandboxInputEvent> materialized =
                    forevertas::ApplyInputWindowPatch(
                            baseline, *drawn.windowPatch);
            okay &= Check(SameEvents(materialized,
                                     forevertas::ApplyInputWindowPatch(
                                             baseline,
                                             *repeated.windowPatch)),
                          "segment draws were not deterministic");
            const std::optional<std::int64_t> segmentEarliest =
                    EarliestDifference(baseline, materialized);
            okay &= Check(!segmentEarliest ||
                                  (*segmentEarliest >= range.minimumTimeMs &&
                                   *segmentEarliest <= range.maximumTimeMs),
                          "a segment draw changed inputs outside its "
                          "segment anchors");
            changedSegments += segmentEarliest ? 1u : 0u;
            if (std::string(ids[index]) ==
                forevertas::kInputDeletionModifierId) {
                okay &= Check(
                        CountEvents(baseline, SandboxInputAction::Steer,
                                    range.minimumTimeMs,
                                    range.maximumTimeMs) ==
                                CountEvents(materialized,
                                            SandboxInputAction::Steer,
                                            range.minimumTimeMs,
                                            range.maximumTimeMs) + 2u,
                        "segment deletion ignored its allocated count");
            }
        }
        okay &= Check(changedSegments > 32u,
                      "segment draws rarely changed their segment");
    }
    return okay;
}

bool TestTreeSearchConfiguration() {
    forevertas::GpuSegmentEscalation gpuEscalation(5u, 4u, 2u);
    bool gpuOkay = Check(gpuEscalation.ChangedSegmentCount() == 1u,
                         "GPU escalation must start at one segment");
    gpuEscalation.RecordBatch(false);
    gpuOkay &= Check(gpuEscalation.ChangedSegmentCount() == 1u,
                     "GPU escalation advanced before the stalled batch limit");
    gpuEscalation.RecordBatch(false);
    gpuOkay &= Check(gpuEscalation.ChangedSegmentCount() == 2u,
                     "GPU escalation did not double after stalled batches");
    for (int batch = 0; batch < 8; ++batch) gpuEscalation.RecordBatch(false);
    gpuOkay &= Check(gpuEscalation.ChangedSegmentCount() == 5u,
                     "GPU escalation must cap at the actual segment count");
    gpuEscalation.RecordBatch(true);
    gpuEscalation.RecordBatch(false);
    gpuOkay &= Check(gpuEscalation.ChangedSegmentCount() == 1u,
                     "GPU improvement must reset both intensity and stalls");
    forevertas::GpuSegmentEscalation gpuTree(4u, 2u, 0u);
    gpuTree.RecordBatch(true);
    gpuTree.RecordBatch(false);
    gpuOkay &= Check(gpuTree.ChangedSegmentCount() == 2u,
                     "ordinary GPU tree search must keep its configured count");
    const OptionSettings defaults =
            forevertas::DefaultTreeSearchOptionSettings();
    bool okay = gpuOkay && Check(!forevertas::ValidateTreeSearchOptionSettings(
                              defaults, 10u),
                      "tree search defaults are invalid");
    okay &= Check(defaults.at("segmentCount") == "4" &&
                          defaults.at("autoPromoteBest") == "false",
                  "unexpected tree search defaults");
    for (const char *invalid : {"0", "21", "", "ten", "-1"}) {
        OptionSettings settings = defaults;
        settings["segmentCount"] = invalid;
        okay &= Check(forevertas::ValidateTreeSearchOptionSettings(
                              settings, 10u).has_value(),
                      "an invalid tree segment count was accepted");
    }
    OptionSettings promote = defaults;
    promote["autoPromoteBest"] = "maybe";
    okay &= Check(forevertas::ValidateTreeSearchOptionSettings(
                          promote, 10u).has_value(),
                  "an invalid tree promotion flag was accepted");
    OptionSettings extra = defaults;
    extra["unknown"] = "1";
    okay &= Check(forevertas::ValidateTreeSearchOptionSettings(
                          extra, 10u).has_value(),
                  "an unknown tree search key was accepted");
    // The defaults are the winning local search with islands.
    okay &= Check(defaults.at("leafCount") == "0" &&
                          defaults.at("branchedSegmentCount") == "1" &&
                          defaults.at("flatWorkerCount") == "0" &&
                          defaults.at("unbranchedSegments") == "keep" &&
                          defaults.at("varyBranchedSegmentCount") == "false" &&
                          defaults.at("migrationSeconds") == "5" &&
                          defaults.count("pruneHopeless") == 0u &&
                          defaults.count("escalateAfterTrees") == 0u,
                  "tree search defaults are not the local search");
    const auto parsedDefaults = forevertas::ParseTreeSearchSettings(defaults);
    okay &= Check(parsedDefaults && parsedDefaults->segmentCount == 4u &&
                          parsedDefaults->branchedSegmentCount == 1u &&
                          parsedDefaults->keepUnbranchedSegments &&
                          parsedDefaults->migrationSeconds == 5u &&
                          parsedDefaults->escalateAfterTrees == 0u,
                  "tree search defaults did not parse as the local search");
    const std::vector<std::pair<const char *, const char *>> invalidShapes{
            {"leafCount", "1048577"},
            {"leafCount", "-1"},
            {"leafCount", "many"},
            {"branchedSegmentCount", "11"},
            {"branchedSegmentCount", ""},
            {"flatWorkerCount", "257"},
            {"unbranchedSegments", "drop"},
            {"varyBranchedSegmentCount", "sometimes"},
            {"flatWorkerCount", "x"},
            {"branchedSegmentDistribution", "normal"},
            {"itemKeepPercent", "0"},
            {"itemKeepPercent", "101"},
            {"segmentChoice", "first"},
            {"migrationSeconds", "soon"}};
    for (const auto &[key, invalid] : invalidShapes) {
        OptionSettings settings = defaults;
        settings[key] = invalid;
        okay &= Check(forevertas::ValidateTreeSearchOptionSettings(
                              settings, 10u).has_value() &&
                              !forevertas::ParseTreeSearchSettings(settings),
                      "an invalid tree shape setting was accepted");
    }
    OptionSettings shape = defaults;
    shape["segmentCount"] = "6";
    shape["leafCount"] = "64";
    shape["branchedSegmentCount"] = "6";
    shape["flatWorkerCount"] = "3";
    shape["unbranchedSegments"] = "keep";
    shape["varyBranchedSegmentCount"] = "true";
    const auto parsedShape = forevertas::ParseTreeSearchSettings(shape);
    okay &= Check(!forevertas::ValidateTreeSearchOptionSettings(shape, 10u) &&
                          parsedShape && parsedShape->segmentCount == 6u &&
                          parsedShape->leafCount == 64u &&
                          parsedShape->branchedSegmentCount == 6u &&
                          parsedShape->keepUnbranchedSegments &&
                          parsedShape->varyBranchedSegmentCount &&
                          parsedShape->flatWorkerCount == 3u &&
                          !parsedShape->autoPromoteBest,
                  "a valid tree shape was not parsed");
    okay &= Check(defaults.at("branchedSegmentDistribution") == "uniform" &&
                          defaults.at("itemKeepPercent") == "100" &&
                          defaults.at("segmentChoice") == "random" &&
                          defaults.at("repeatImprovedSegments") == "0",
                  "tree strategy defaults changed");
    OptionSettings strategy = defaults;
    strategy["branchedSegmentDistribution"] = "geometric";
    strategy["itemKeepPercent"] = "40";
    strategy["segmentChoice"] = "bandit";
    strategy["migrationSeconds"] = "15";
    strategy["repeatImprovedSegments"] = "8";
    const auto parsedStrategy = forevertas::ParseTreeSearchSettings(strategy);
    okay &= Check(!forevertas::ValidateTreeSearchOptionSettings(strategy,
                                                                10u) &&
                          parsedStrategy &&
                          parsedStrategy->geometricBranchedSegmentCount &&
                          parsedStrategy->itemKeepPercent == 40u &&
                          parsedStrategy->segmentChoice ==
                                  forevertas::TreeSegmentChoice::Bandit &&
                          parsedStrategy->migrationSeconds == 15u &&
                          parsedStrategy->repeatImprovedSegments == 8u,
                  "valid tree strategy settings were not parsed");

    // Adaptive escalation reuses the tree engine with kept segments.
    const OptionSettings escalation =
            forevertas::DefaultAdaptiveEscalationOptionSettings();
    const auto parsedEscalation =
            forevertas::ParseAdaptiveEscalationSettings(escalation);
    okay &= Check(!forevertas::ValidateAdaptiveEscalationOptionSettings(
                          escalation, 10u) &&
                          parsedEscalation &&
                          parsedEscalation->segmentCount == 8u &&
                          parsedEscalation->escalateAfterTrees == 8u &&
                          parsedEscalation->keepUnbranchedSegments &&
                          parsedEscalation->migrationSeconds == 0u &&
                          !parsedEscalation->autoPromoteBest &&
                          forevertas::CreateAdaptiveEscalationSearch(
                                  escalation, 10u) != nullptr,
                  "adaptive escalation defaults are wrong");
    const std::vector<std::pair<const char *, const char *>>
            invalidEscalations{{"segmentCount", "21"},
                               {"segmentCount", "0"},
                               {"escalateAfterTrees", "0"},
                               {"escalateAfterTrees", "1000001"},
                               {"escalateAfterTrees", "often"},
                               {"migrationSeconds", "-1"},
                               {"autoPromoteBest", "sometimes"},
                               {"collectAttempts", "2000000001"},
                               {"unbranchedSegments", "keep"}};
    for (const auto &[key, invalid] : invalidEscalations) {
        OptionSettings settings = escalation;
        settings[key] = invalid;
        okay &= Check(forevertas::ValidateAdaptiveEscalationOptionSettings(
                              settings, 10u).has_value() &&
                              !forevertas::ParseAdaptiveEscalationSettings(
                                      settings),
                      "an invalid adaptive escalation setting was accepted");
    }

    // Targets whose samples only get worse with time expose the latest
    // improving time; the engine stops attempts after it.
    const EvaluationSample incumbent{1.0, 5731.25, "incumbent"};
    for (const char *id : {forevertas::kPreciseFinishTimeEvaluationId,
                           forevertas::kVolumeEntryEvaluationId,
                           forevertas::kCustomVolumeEntryEvaluationId,
                           forevertas::kCheckpointTimeEvaluationId,
                           forevertas::kTimeEvaluationId}) {
        const auto evaluator = Evaluator(id);
        okay &= Check(evaluator &&
                              evaluator->LatestImprovingTimeMs(incumbent) ==
                                      std::optional<double>(5731.25),
                      "a time target did not expose its latest improving "
                      "time");
    }
    for (const char *id : {forevertas::kVelocityEvaluationId,
                           forevertas::kPointTargetEvaluationId,
                           forevertas::kPoseTargetEvaluationId,
                           forevertas::kStuntPointsEvaluationId,
                           forevertas::kScriptedTargetEvaluationId}) {
        const auto evaluator = Evaluator(id);
        okay &= Check(evaluator &&
                              !evaluator->LatestImprovingTimeMs(incumbent),
                      "a target without a time bound exposed one");
    }
    {
        OptionSettings latest = forevertas::FindEvaluationTarget(
                forevertas::kTimeEvaluationId)->defaultSettings;
        latest["goal"] = "latest";
        const auto evaluator =
                Evaluator(forevertas::kTimeEvaluationId, &latest);
        okay &= Check(evaluator &&
                              !evaluator->LatestImprovingTimeMs(incumbent),
                      "the latest time goal exposed a time bound");
    }

    const auto ranges = forevertas::TreeSegmentRanges(1010, 5990, 10u, 10u);
    okay &= Check(ranges.size() == 10u &&
                          ranges.front().minimumTimeMs == 1010 &&
                          ranges.back().maximumTimeMs == 5990,
                  "tree segments did not cover the mutation window");
    std::int64_t shortest = std::numeric_limits<std::int64_t>::max();
    std::int64_t longest = 0;
    for (std::size_t index = 0u; index < ranges.size(); ++index) {
        const std::int64_t ticks =
                (ranges[index].maximumTimeMs - ranges[index].minimumTimeMs) /
                        10 + 1;
        shortest = std::min(shortest, ticks);
        longest = std::max(longest, ticks);
        if (index + 1u < ranges.size()) {
            okay &= Check(ranges[index + 1u].minimumTimeMs ==
                                  ranges[index].maximumTimeMs + 10,
                          "tree segments are not contiguous");
        }
    }
    okay &= Check(longest - shortest <= 1,
                  "tree segment lengths differ by more than one tick");
    okay &= Check(forevertas::TreeSegmentRanges(1000, 1030, 10u, 10u)
                                  .size() == 4u &&
                          forevertas::TreeSegmentRanges(1000, 990, 10u, 10u)
                                  .empty(),
                  "short tree windows were not split per tick");

    const auto product = [](const std::vector<std::uint64_t> &counts) {
        std::uint64_t value = 1u;
        for (const std::uint64_t count : counts) value *= count;
        return value;
    };
    okay &= Check(forevertas::TreeBranchCounts(10u, 1024u) ==
                          std::vector<std::uint64_t>(10u, 2u),
                  "a full binary tree did not branch in two");
    okay &= Check(forevertas::TreeBranchCounts(1u, 1024u) ==
                          std::vector<std::uint64_t>{1024u},
                  "a single active segment did not take every branch");
    okay &= Check(forevertas::TreeBranchCounts(3u, 1024u) ==
                          std::vector<std::uint64_t>{10u, 10u, 10u},
                  "three active segments did not branch evenly");
    okay &= Check(forevertas::TreeBranchCounts(7u, 1024u) ==
                          std::vector<std::uint64_t>{2u, 2u, 3u, 3u, 3u, 3u,
                                                     3u},
                  "extra branches did not go to the latest segments");
    okay &= Check(forevertas::TreeBranchCounts(0u, 1024u).empty(),
                  "an empty tree reported branches");
    for (std::size_t active = 1u; active <= 20u; ++active) {
        const auto counts =
                forevertas::TreeBranchCounts(active, std::uint64_t{1} << 20u);
        okay &= Check(counts.size() == active &&
                              product(counts) <= (std::uint64_t{1} << 20u) &&
                              product(counts) * 2u >
                                      (std::uint64_t{1} << 20u) / 2u,
                      "tree branch counts strayed from the leaf target");
    }
    return okay;
}

bool SameSample(const std::optional<EvaluationSample> &left,
                const std::optional<EvaluationSample> &right) {
    if (left.has_value() != right.has_value()) return false;
    if (!left) return true;
    return left->score == right->score && left->timeMs == right->timeMs &&
            left->description == right->description &&
            left->objectiveScores == right->objectiveScores &&
            left->metricValues == right->metricValues;
}

bool TestEvaluationSessionClones() {
    const auto stateAt = [](std::uint32_t tick) {
        PhysicsSandboxStateView state;
        state.tick = tick;
        state.timeMs = tick * 10u;
        const float t = static_cast<float>(tick);
        state.car.position = {t * 1.5f - 20.0f, 2.0f + std::sin(t * 0.3f),
                              t * 0.7f - 10.0f};
        state.car.linearSpeed = {std::cos(t * 0.2f) * 30.0f, 1.0f,
                                 t * 0.9f};
        const float angle = t * 0.05f;
        state.car.rotationY = std::sin(angle);
        state.car.rotationW = std::cos(angle);
        state.steering = std::sin(t * 0.4f);
        state.checkpointsCollected = tick / 10u;
        state.checkpointsTotal = 4u;
        state.stuntsScore = tick * 3u;
        if (tick >= 35u) {
            state.raceCompleted = true;
            state.finishTimeMs = 350u;
        }
        return state;
    };
    bool okay = true;
    for (const auto &registration : forevertas::EvaluationTargetRegistry()) {
        std::unique_ptr<forevertas::IterationEvaluator> evaluator =
                registration.create(registration.defaultSettings, 10u);
        std::unique_ptr<forevertas::IterationEvaluationSession> session =
                evaluator->CreateSession();
        std::optional<PhysicsSandboxStateView> previous;
        for (std::uint32_t tick = 1u; tick <= 20u; ++tick) {
            const PhysicsSandboxStateView state = stateAt(tick);
            static_cast<void>(session->Observe(previous, state));
            previous = state;
        }
        std::unique_ptr<forevertas::IterationEvaluationSession> clone =
                session->Clone();
        for (std::uint32_t tick = 21u; tick <= 40u; ++tick) {
            const PhysicsSandboxStateView state = stateAt(tick);
            okay &= Check(SameSample(session->Observe(previous, state),
                                     clone->Observe(previous, state)),
                          ("a cloned session diverged: " +
                           registration.id).c_str());
            previous = state;
        }
    }
    return okay;
}

// Every setting has the window's name, so a refused one can be named.
bool TestSettingLabels() {
    using namespace forevertas;
    bool okay = true;
    const auto check = [&okay](const std::string &id, const OptionSettings &defaults) {
        for (const auto &[key, value] : defaults) {
            static_cast<void>(value);
            if (SettingLabel(id, key).empty()) {
                std::cerr << id << ": setting " << key << " has no label (src/searches/setting_labels.cpp)\n";
                okay = false;
            }
        }
    };
    for (const auto &registration : SearchAlgorithmRegistry()) check(registration.id, registration.defaultSettings);
    for (const auto &registration : ModifierRegistry()) check(registration.id, registration.defaultSettings);
    for (const auto &registration : EvaluationTargetRegistry()) check(registration.id, registration.defaultSettings);
    // a count that is not whole, named with its value
    OptionSettings settings = DefaultInputInsertionSettings();
    settings["steerMinCount"] = "3.5";
    const auto problem = ValidateInputInsertionSettings(settings, 10u);
    const std::string explained = problem ? ExplainSettingsProblem(
            kInputInsertionModifierId, settings, DefaultInputInsertionSettings(), *problem,
            [](const OptionSettings &candidate) { return ValidateInputInsertionSettings(candidate, 10u); }) : "";
    if (explained != "\"Steering added per attempt (lowest)\" can't be \"3.5\": it takes a whole number, 0 or more") {
        std::cerr << "a refused count was explained as: " << explained << '\n';
        okay = false;
    }
    return okay;
}

// A distance's metres and a missed gate's penalty are compared by themselves,
// not beside the large numbers they are added to.
bool TestParityScores() {
    using namespace forevertas;
    const double far = 1e12 + 1e6;   // one checkpoint before it
    return Check(DistanceParityAgrees(far + 12.5, far + 12.5) && DistanceParityAgrees(13640.0, 13640.0) &&
                         DistanceParityAgrees(far + 400.0, far + 400.0 + 1e-3),
                 "the same distances were told apart") &&
            Check(!DistanceParityAgrees(1e12 + 1.33683, 1e12 + 1.46703) && !DistanceParityAgrees(far + 12.5, 1e12 + 12.5) &&
                          !DistanceParityAgrees(1e12 + 1.0, 13640.0) && !DistanceParityAgrees(13640.0, 13650.0) &&
                          !DistanceParityAgrees(std::nan(""), 1e12),
                  "other distances were taken for the same") &&
            Check(GateParityAgrees(1e7 + 1e6 + 502283.5, 1e7 + 1e6 + 502283.5) && !GateParityAgrees(1e7 + 1e6 + 283.5, 1e7 + 1e6 + 290.0) &&
                          !GateParityAgrees(1e7 + 2e6 + 283.5, 1e7 + 1e6 + 283.5) && !GateParityAgrees(1e7 + 1.0, 13640.0),
                  "a missed gate's penalty was not compared by itself") &&
            Check(ParityAgrees(100.0, 100.0005) && !ParityAgrees(100.0, 100.01), "the plain comparison changed");
}

int main(int argc, char **argv) {
    if (argc == 2 && std::string(argv[1]) == "--steering-hold-only") {
        return TestSteeringInsertionHoldRange() ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--gpu-targets-only") {
        return TestEvaluationTargets() && TestCudaConfigurationCoverage() ? 0 : 1;
    }
    const bool okay = TestSettingLabels() &&
            TestInputOnlyTimelineTimeOrigin() &&
            TestHumanDurationFormatting() &&
            TestDenseNormalization() &&
            TestSteeringInsertionHoldRange() &&
            TestRedundantSteeringInsertion() &&
            TestMutableSuffixNormalization() &&
            TestEvaluationTargets() &&
            TestModifierComposition() &&
            TestModifierDeterminism() &&
            TestSteeringChangeAcrossFullLock() &&
            TestExistingEventWindowPatchParity() &&
            TestSmoothIndexedParity() &&
            TestAllModifierWindowPatchParity() &&
            TestEveryOrderedModifierPairWindowPatchParity() &&
            TestMultiPassModifierWindowPatchParity() &&
            TestNonCanonicalModifierWindowFallback() &&
            TestModifierWindowBaselineGeneration() &&
            TestInputScriptFormatting() &&
            TestScriptKeysAreCommands() &&
            TestReleasedFinishMarkerDoesNotEndExport() &&
            TestKeyReleaseScriptForTmi() &&
            TestInputAdmissionLimit() &&
            TestFinishedResultInputExport() &&
            TestInputScriptParsingAndBaseline() &&
            TestAnalogInputRepresentation() &&
            TestKeyboardSteeringConversion() &&
            TestInputEventMerge() &&
            TestAllModifierAnalogInvariants() &&
            TestRegistries() &&
            TestModifierAnchorsAndSegments() &&
            TestTreeSearchConfiguration() &&
            TestEvaluationSessionClones() &&
            TestKeywordsUnderTurkishLocale() &&
            TestLocaleIndependentFloatingPointSettings() &&
            TestSearchControl() &&
            TestRollingThroughput() &&
            TestCudaBatchCalibrationStrategy() &&
            TestCudaCalibrationSafety() &&
            TestParityScores() &&
            TestCudaConfigurationCoverage() &&
            TestConditionLanguageParity() &&
            TestBooleanConditions() &&
            TestTriggerConditions() &&
            TestTurnedBoxes() &&
            TestScriptedTarget() &&
            TestReplayPathRobustness();
    return okay ? 0 : 1;
}
