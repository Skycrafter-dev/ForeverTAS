#include "mutations/input_event_formatter.h"
#include <forevervalidator/experimental/search_limits.h>

#include "ascii_case.h"
#include "input_timeline_time.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forevertas {
namespace {

using forevervalidator::experimental::PhysicsSandboxInputValueKind;
using forevervalidator::experimental::PhysicsSandboxSwitchState;

constexpr std::int64_t kInputScriptTickMs =
        static_cast<std::int64_t>(kInputTimelineTickDurationMs);

std::string_view Trim(std::string_view value) {
    while (!value.empty() &&
           std::isspace(static_cast<unsigned char>(value.front())) != 0) {
        value.remove_prefix(1u);
    }
    while (!value.empty() &&
           std::isspace(static_cast<unsigned char>(value.back())) != 0) {
        value.remove_suffix(1u);
    }
    return value;
}

std::string Lower(std::string_view value) { return AsciiLower(value); }

std::vector<std::string_view> Tokens(std::string_view line) {
    std::vector<std::string_view> result;
    while (true) {
        line = Trim(line);
        if (line.empty()) return result;
        const std::size_t end = line.find_first_of(" \t\r\n");
        result.push_back(line.substr(0u, end));
        if (end == std::string_view::npos) return result;
        line.remove_prefix(end);
    }
}

std::optional<std::int64_t> ParseScriptTime(std::string_view token) {
    if (token.empty() || token.front() == '-' || token.front() == '+') {
        return std::nullopt;
    }
    const std::size_t decimal = token.find('.');
    if (decimal != std::string_view::npos &&
        token.find('.', decimal + 1u) != std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view wholeToken = token.substr(0u, decimal);
    const std::string_view fractionToken =
            decimal == std::string_view::npos
            ? std::string_view{}
            : token.substr(decimal + 1u);
    if (wholeToken.empty() ||
        (decimal != std::string_view::npos && fractionToken.empty()) ||
        fractionToken.size() > 3u) {
        return std::nullopt;
    }
    const auto allDigits = [](std::string_view value) {
        return std::all_of(value.begin(), value.end(), [](char character) {
            return std::isdigit(static_cast<unsigned char>(character)) != 0;
        });
    };
    if (!allDigits(fractionToken)) {
        return std::nullopt;
    }

    std::int64_t seconds = 0;
    std::string_view remaining = wholeToken;
    for (std::size_t componentIndex = 0u; ; ++componentIndex) {
        const std::size_t colon = remaining.find(':');
        const std::string_view part = remaining.substr(0u, colon);
        if (componentIndex >= 3u || part.empty() || !allDigits(part)) {
            return std::nullopt;
        }
        std::int64_t component = 0;
        const auto parsed = std::from_chars(
                part.data(), part.data() + part.size(), component);
        constexpr auto limit = std::numeric_limits<std::int64_t>::max() / 1000;
        if (parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size() ||
            component > limit || (componentIndex > 0u && component >= 60) ||
            seconds > (limit - component) / 60) {
            return std::nullopt;
        }
        seconds = seconds * 60 + component;
        if (colon == std::string_view::npos) break;
        remaining.remove_prefix(colon + 1u);
    }
    std::int64_t milliseconds = 0;
    if (!fractionToken.empty()) {
        const auto fractionParsed = std::from_chars(
                fractionToken.data(),
                fractionToken.data() + fractionToken.size(),
                milliseconds);
        if (fractionParsed.ec != std::errc{} ||
            fractionParsed.ptr != fractionToken.data() +
                    fractionToken.size()) {
            return std::nullopt;
        }
        for (std::size_t index = fractionToken.size(); index < 3u; ++index) {
            milliseconds *= 10;
        }
    }
    if (seconds > (std::numeric_limits<std::int64_t>::max() - milliseconds) / 1000) {
        return std::nullopt;
    }
    // a whole number alone is milliseconds, as TMInterface writes them
    // ("78130 steer 65536")
    const bool wholeMilliseconds = decimal == std::string_view::npos &&
                                   wholeToken.find(':') == std::string_view::npos;
    const std::int64_t result = wholeMilliseconds ? seconds : seconds * 1000 + milliseconds;
    if (result % kInputScriptTickMs != 0) return std::nullopt;
    return result;
}

std::optional<AnalogInputState> ParseAnalog(std::string_view token) {
    std::int64_t parsedValue = 0;
    const auto parsed = std::from_chars(
            token.data(), token.data() + token.size(), parsedValue);
    if (token.empty() || parsed.ec != std::errc{} ||
        parsed.ptr != token.data() + token.size() ||
        parsedValue < kAnalogInputMinimum ||
        parsedValue > kAnalogInputMaximum) {
        return std::nullopt;
    }
    return static_cast<AnalogInputState>(parsedValue);
}

std::optional<SandboxInputAction> SwitchAction(std::string_view token) {
    const std::string action = Lower(token);
    if (action == "up") return SandboxInputAction::Accelerate;
    if (action == "down") return SandboxInputAction::Brake;
    if (action == "left") return SandboxInputAction::SteerLeft;
    if (action == "right") return SandboxInputAction::SteerRight;
    if (action == "enter") return SandboxInputAction::Respawn;
    // Read by the scripts of TMUnlimiter maps only.
    if (action == "horn") return SandboxInputAction::Horn;
    if (action == "key1") return SandboxInputAction::TMUnlimiterKey1;
    if (action == "key2") return SandboxInputAction::TMUnlimiterKey2;
    return std::nullopt;
}

std::string LineError(std::size_t line, std::string message) {
    return "Line " + std::to_string(line) + ": " + std::move(message);
}

std::string FormatMilliseconds(std::int64_t timeMs) {
    const bool negative = timeMs < 0;
    const std::uint64_t magnitude = negative
            ? static_cast<std::uint64_t>(-(timeMs + 1)) + 1u
            : static_cast<std::uint64_t>(timeMs);
    const std::uint64_t hundredths = magnitude / 10u;
    std::ostringstream output;
    output.imbue(std::locale::classic());
    if (negative) output << '-';
    output << hundredths / 100u << '.' << std::setfill('0')
           << std::setw(2) << hundredths % 100u << " s";
    return output.str();
}

bool IsStructuralAction(SandboxInputAction action) {
    return action == SandboxInputAction::RaceRunning ||
            action == SandboxInputAction::FinishLine ||
            action == SandboxInputAction::Unmapped;
}

std::int64_t ScriptTimeMs(std::int32_t timeMs, std::int32_t startTimeMs) {
    const std::int64_t userTimeMs = UserTimelineTimeFromSimulationTime(
            timeMs, static_cast<std::uint32_t>(kInputScriptTickMs), startTimeMs);
    return ((userTimeMs + kInputScriptTickMs - 1) / kInputScriptTickMs) * kInputScriptTickMs;
}

std::string FormatTime(std::int32_t timeMs, std::int32_t startTimeMs) {
    const std::int64_t hundredths = ScriptTimeMs(timeMs, startTimeMs) / 10;
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << hundredths / 100 << '.' << std::setfill('0')
           << std::setw(2) << hundredths % 100;
    return output.str();
}

std::string_view SwitchCommand(
        forevervalidator::experimental::PhysicsSandboxInputAction action) {
    switch (action) {
    case SandboxInputAction::Accelerate:
        return "up";
    case SandboxInputAction::Brake:
        return "down";
    case SandboxInputAction::SteerLeft:
        return "left";
    case SandboxInputAction::SteerRight:
        return "right";
    case SandboxInputAction::Respawn:
        return "enter";
    case SandboxInputAction::Horn:
        return "horn";
    case SandboxInputAction::TMUnlimiterKey1:
        return "key1";
    case SandboxInputAction::TMUnlimiterKey2:
        return "key2";
    case SandboxInputAction::Unmapped:
    case SandboxInputAction::Gas:
    case SandboxInputAction::Steer:
    case SandboxInputAction::RaceRunning:
    case SandboxInputAction::FinishLine:
        return {};
    }
    return {};
}

bool Steers(SandboxInputAction action) {
    return action == SandboxInputAction::Steer ||
           action == SandboxInputAction::SteerLeft || action == SandboxInputAction::SteerRight;
}

bool Drives(SandboxInputAction action) {
    return action == SandboxInputAction::Gas ||
           action == SandboxInputAction::Accelerate || action == SandboxInputAction::Brake;
}

// Match the race engine's held controls and timestamp arbitration. Keep both
// the raw timestamps and the timestamps a text import would commit; only a
// difference in the effective controls justifies rewriting either channel.
struct ScriptControls {
    bool left = false, right = false, up = false, down = false;
    AnalogInputState steer = 0, gas = 0;
    std::int64_t leftTime = 0, rightTime = 0, upTime = 0, downTime = 0;
    std::int64_t steerTime = 0, gasTime = 0;

    void Apply(const SandboxInputEvent &event, std::int64_t time) {
        const bool held = event.value.switchState != PhysicsSandboxSwitchState::Released;
        switch (event.action) {
        case SandboxInputAction::SteerLeft: left = held; leftTime = time; break;
        case SandboxInputAction::SteerRight: right = held; rightTime = time; break;
        case SandboxInputAction::Accelerate: up = held; upTime = time; break;
        case SandboxInputAction::Brake: down = held; downTime = time; break;
        case SandboxInputAction::Steer: steer = event.value.analog; steerTime = time; break;
        case SandboxInputAction::Gas: gas = event.value.analog; gasTime = time; break;
        default: break;
        }
    }

    AnalogInputState Steering() const {
        const auto digital = std::max(leftTime, rightTime);
        if (steerTime > digital || (steerTime == digital && !left && !right &&
                                    (steer > 655 || steer < -655))) return steer;
        return left ? -kAnalogInputMaximum : right ? kAnalogInputMaximum : 0;
    }

    std::array<bool, 2> Pedals() const {
        const auto digital = std::max(upTime, downTime);
        if (gasTime > digital || (gasTime == digital && !up && !down))
            return {gas <= -19661, gas >= 19661};
        return {up, down};
    }
};

struct RaceExportAdjustments {
    bool steer = false, pedals = false;
    std::vector<SandboxInputEvent> effective;
};

RaceExportAdjustments FindRaceExportAdjustments(
        const std::vector<const SandboxInputEvent *> &ordered, std::size_t end,
        std::int32_t origin) {
    RaceExportAdjustments result;
    bool offGrid = false;
    for (std::size_t i = 0; i < end; ++i) {
        const SandboxInputEvent &e = *ordered[i];
        if (e.timeMs >= origin && (Steers(e.action) || Drives(e.action)) &&
            (static_cast<std::int64_t>(e.timeMs) - origin) % kInputScriptTickMs != 0) {
            offGrid = true;
            break;
        }
    }
    if (!offGrid) return result;

    ScriptControls raw, reimported;
    std::size_t index = 0;
    // The text replaces driving inputs at/after the origin. On reimport the
    // replay still supplies its original pre-start inputs.
    while (index < end && ordered[index]->timeMs < origin) {
        raw.Apply(*ordered[index], ordered[index]->timeMs);
        ++index;
    }
    reimported = raw;
    auto lastSteer = raw.Steering();
    auto lastPedals = raw.Pedals();
    bool emittedPedals = false;
    while (index < end) {
        const std::int32_t representative = ordered[index]->timeMs;
        const auto scriptMs = ScriptTimeMs(representative, origin);
        const auto importedMs = static_cast<std::int64_t>(origin) + kInputScriptTickMs + scriptMs;
        do {
            const SandboxInputEvent &e = *ordered[index++];
            raw.Apply(e, e.timeMs);
            reimported.Apply(e, importedMs);
        } while (index < end && ScriptTimeMs(ordered[index]->timeMs, origin) == scriptMs);

        const auto steer = raw.Steering();
        const auto pedals = raw.Pedals();
        result.steer |= steer != reimported.Steering();
        result.pedals |= pedals != reimported.Pedals();

        if (steer != lastSteer) {
            SandboxInputEvent event{representative, SandboxInputAction::Steer, {}};
            event.value.kind = PhysicsSandboxInputValueKind::Analog;
            event.value.analog = steer;
            result.effective.push_back(event);
            lastSteer = steer;
        }
        if (pedals != lastPedals) {
            for (std::size_t pedal = 0; pedal < pedals.size(); ++pedal) {
                // Establish both digital states on the first write: an
                // inherited analog pedal may have masked a held key.
                if (emittedPedals && pedals[pedal] == lastPedals[pedal]) continue;
                SandboxInputEvent event{representative,
                    pedal == 0 ? SandboxInputAction::Accelerate : SandboxInputAction::Brake, {}};
                event.value.kind = PhysicsSandboxInputValueKind::Switch;
                event.value.switchState = pedals[pedal] ? PhysicsSandboxSwitchState::Pressed
                                                        : PhysicsSandboxSwitchState::Released;
                result.effective.push_back(event);
            }
            emittedPedals = true;
            lastPedals = pedals;
        }
    }
    return result;
}

}  // namespace

InputScriptParseResult ParseInputScript(std::string_view script) {
    constexpr std::size_t maximumScriptBytes =
            forevervalidator::experimental::kMaximumSearchInputEvents * 128u;
    if (script.size() > maximumScriptBytes)
        return {{}, "Input script exceeds the 128 MiB limit; reduce input density or comments."};
    InputScriptParseResult result;
    std::size_t lineNumber = 1u;
    while (true) {
        const std::size_t newline = script.find('\n');
        std::string_view line = script.substr(0u, newline);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);

        const std::size_t hashComment = line.find('#');
        const std::size_t slashComment = line.find("//");
        const std::size_t comment = std::min(hashComment, slashComment);
        if (comment != std::string_view::npos) line = line.substr(0u, comment);
        const std::vector<std::string_view> tokens = Tokens(line);
        if (!tokens.empty()) {
            if (tokens.size() != 3u) {
                result.error = LineError(
                        lineNumber,
                        "expected '<time> <command> <value>'.");
                return result;
            }
            // A time or, as TMInterface writes them, a range
            // '<start>-<end>': the command at start, undone at end.
            const std::size_t dash = tokens[0].find('-');
            const bool range = dash != std::string_view::npos && dash != 0u;
            const std::optional<std::int64_t> time = ParseScriptTime(
                    range ? tokens[0].substr(0u, dash) : tokens[0]);
            const std::optional<std::int64_t> endTime = range
                    ? ParseScriptTime(tokens[0].substr(dash + 1u))
                    : std::nullopt;
            if (!time || (range && !endTime)) {
                result.error = LineError(
                        lineNumber,
                        "time must be non-negative and 10 ms-aligned: "
                        "seconds, mm:ss.mmm or hh:mm:ss.mmm, or a range "
                        "<start>-<end>.");
                return result;
            }
            // a plain value: GCC 11 takes a later *endTime for a maybe-uninitialized read
            const std::int64_t endTimeMs = range ? *endTime : 0;
            if (range && endTimeMs <= *time) {
                result.error = LineError(
                        lineNumber, "a range must end after it starts.");
                return result;
            }

            ParsedInputCommand command;
            command.userTimeMs = *time;
            command.sourceLine = lineNumber;
            const std::string verb = Lower(tokens[1]);
            if (verb == "steer" || verb == "gas") {
                const std::optional<AnalogInputState> analog =
                        ParseAnalog(tokens[2]);
                if (!analog) {
                    result.error = LineError(
                            lineNumber,
                            "analog value must be an integer in "
                            "[-65536, 65536].");
                    return result;
                }
                command.action = verb == "steer"
                        ? SandboxInputAction::Steer
                        : SandboxInputAction::Gas;
                command.value.kind = PhysicsSandboxInputValueKind::Analog;
                command.value.analog = *analog;
            } else if (verb == "press" || verb == "rel" ||
                       verb == "release") {
                const std::optional<SandboxInputAction> action =
                        SwitchAction(tokens[2]);
                if (!action) {
                    result.error = LineError(
                            lineNumber,
                            "switch must be up, down, left, right, enter, horn, key1, or key2.");
                    return result;
                }
                const bool pressed = verb == "press";
                if (*action == SandboxInputAction::Respawn && !pressed) {
                    result.error = LineError(
                            lineNumber,
                            "enter only supports the press command.");
                    return result;
                }
                command.action = *action;
                command.value.kind = PhysicsSandboxInputValueKind::Switch;
                command.value.switchState = pressed
                        ? PhysicsSandboxSwitchState::Pressed
                        : PhysicsSandboxSwitchState::Released;
            } else {
                result.error = LineError(
                        lineNumber,
                        "command must be press, rel, release, steer, or gas.");
                return result;
            }
            if (range && command.value.kind == PhysicsSandboxInputValueKind::Switch &&
                (command.action == SandboxInputAction::Respawn ||
                 command.value.switchState != PhysicsSandboxSwitchState::Pressed)) {
                result.error = LineError(
                        lineNumber, "a range needs press, steer, or gas.");
                return result;
            }
            if (result.commands.size() + (range ? 2u : 1u) >
                forevervalidator::experimental::kMaximumSearchInputEvents)
                return {{}, LineError(lineNumber,
                        "input script exceeds the 1048576-command limit; reduce input density.")};
            result.commands.push_back(command);
            if (range) {
                // Released, or the analog value back to 0, at the end.
                ParsedInputCommand undo = command;
                undo.userTimeMs = endTimeMs;
                if (undo.value.kind == PhysicsSandboxInputValueKind::Switch) {
                    undo.value.switchState = PhysicsSandboxSwitchState::Released;
                } else {
                    undo.value.analog = 0;
                }
                result.commands.push_back(undo);
            }
        }

        if (newline == std::string_view::npos) break;
        script.remove_prefix(newline + 1u);
        ++lineNumber;
    }
    return result;
}

InputScriptBaselineResult BuildInputScriptBaseline(
        const std::vector<SandboxInputEvent> &fixedInputs,
        const std::vector<ParsedInputCommand> &commands,
        std::uint32_t tickDurationMs) {
    InputScriptBaselineResult result;
    const auto structuralCount = static_cast<std::size_t>(std::count_if(
            fixedInputs.begin(), fixedInputs.end(), [](const SandboxInputEvent &event) {
                return IsStructuralAction(event.action);
            }));
    constexpr auto limit = forevervalidator::experimental::kMaximumSearchInputEvents;
    if (structuralCount > limit || commands.size() > limit - structuralCount)
        return {{}, "Baseline exceeds the 1048576-event limit; reduce input density."};
    std::int64_t originMs = 0;
    for (const SandboxInputEvent &event : fixedInputs) {
        if (event.action == SandboxInputAction::RaceRunning) {
            originMs = event.timeMs;
            break;
        }
    }

    struct MaterializedCommand {
        SandboxInputEvent event;
        std::size_t sourceLine = 0u;
    };
    std::vector<MaterializedCommand> materialized;
    materialized.reserve(commands.size());
    for (const ParsedInputCommand &command : commands) {
        const std::optional<std::int64_t> translated =
                SimulationTimelineTimeFromUserTime(
                        command.userTimeMs, tickDurationMs, originMs);
        if (!translated ||
            *translated > std::numeric_limits<std::int32_t>::max()) {
            result.error = LineError(
                    command.sourceLine,
                    "input time " + FormatMilliseconds(command.userTimeMs) +
                            " cannot be represented on the simulation "
                            "timeline.");
            return result;
        }
        materialized.push_back({
                {static_cast<std::int32_t>(*translated),
                 command.action,
                 command.value},
                command.sourceLine});
    }
    std::stable_sort(
            materialized.begin(),
            materialized.end(),
            [](const MaterializedCommand &left,
               const MaterializedCommand &right) {
                return left.event.timeMs < right.event.timeMs;
            });

    std::vector<SandboxInputEvent> controls;
    controls.reserve(materialized.size());
    std::size_t groupStart = 0u;
    for (const MaterializedCommand &command : materialized) {
        if (controls.empty() || controls.back().timeMs != command.event.timeMs) {
            groupStart = controls.size();
        }
        auto duplicate = std::find_if(
                controls.begin() + groupStart,
                controls.end(),
                [&command](const SandboxInputEvent &existing) {
                    return existing.timeMs == command.event.timeMs &&
                            existing.action == command.event.action;
                });
        if (duplicate != controls.end()) {
            *duplicate = command.event;
        } else {
            controls.push_back(command.event);
        }
    }

    result.events.reserve(fixedInputs.size() + controls.size());
    for (const SandboxInputEvent &event : fixedInputs) {
        if (event.timeMs < originMs || IsStructuralAction(event.action)) {
            result.events.push_back(event);
        }
    }
    result.events.insert(
            result.events.end(), controls.begin(), controls.end());
    std::stable_sort(
            result.events.begin(),
            result.events.end(),
            [](const SandboxInputEvent &left,
               const SandboxInputEvent &right) {
                return left.timeMs < right.timeMs;
            });
    return result;
}

std::string FormatInputScript(
        const std::vector<SandboxInputEvent> &events,
        std::optional<std::uint64_t> lastSimulationInputTimeMs,
        InputScriptFormat format) {
    std::vector<const SandboxInputEvent *> sortedEvents;
    sortedEvents.reserve(events.size());
    for (const SandboxInputEvent &event : events) {
        sortedEvents.push_back(&event);
    }
    std::stable_sort(
            sortedEvents.begin(),
            sortedEvents.end(),
            [](const SandboxInputEvent *left,
               const SandboxInputEvent *right) {
                return left->timeMs < right->timeMs;
            });

    std::int32_t startTimeMs = 0;
    for (const SandboxInputEvent *const event : sortedEvents) {
        if (event->action == SandboxInputAction::RaceRunning) {
            startTimeMs = event->timeMs;
            break;
        }
    }

    RaceExportAdjustments adjustments;
    if (format == InputScriptFormat::RaceRoundTrip) {
        const auto end = std::find_if(sortedEvents.begin(), sortedEvents.end(), [&](const auto *event) {
            if (event->timeMs < startTimeMs) return false;
            if (lastSimulationInputTimeMs)
                return static_cast<std::uint64_t>(event->timeMs) > *lastSimulationInputTimeMs;
            return event->action == SandboxInputAction::FinishLine &&
                   event->value.kind == PhysicsSandboxInputValueKind::Switch &&
                   event->value.switchState == PhysicsSandboxSwitchState::Pressed;
        });
        adjustments = FindRaceExportAdjustments(sortedEvents,
                static_cast<std::size_t>(end - sortedEvents.begin()), startTimeMs);
        if (adjustments.steer || adjustments.pedals) {
            sortedEvents.erase(end, sortedEvents.end());
            sortedEvents.erase(std::remove_if(sortedEvents.begin(), sortedEvents.end(),
                    [&](const auto *event) {
                        return event->timeMs >= startTimeMs &&
                               ((adjustments.steer && Steers(event->action)) ||
                                (adjustments.pedals && Drives(event->action)));
                    }), sortedEvents.end());
            for (const auto &event : adjustments.effective) {
                if ((adjustments.steer && Steers(event.action)) ||
                    (adjustments.pedals && Drives(event.action))) sortedEvents.push_back(&event);
            }
            std::stable_sort(sortedEvents.begin(), sortedEvents.end(),
                    [](const auto *a, const auto *b) { return a->timeMs < b->timeMs; });
        }
    }

    std::ostringstream output;
    output.imbue(std::locale::classic());
    bool firstLine = true;
    // Keys released with none left held steer 0 here (the newest input wins),
    // but TMI goes back to the last "steer" value: those ticks get "steer 0".
    struct {
        bool left = false;
        bool right = false;
        std::int32_t steer = 0;
        bool released = false;  // in this tick's lines
        bool steered = false;   // in this tick's lines
        std::int32_t timeMs = 0;
    } steering;
    const auto endTick = [&] {
        if (steering.released && !steering.steered && !steering.left &&
            !steering.right && steering.steer != 0) {
            output << '\n' << FormatTime(steering.timeMs, startTimeMs) << " steer 0";
            steering.steer = 0;
        }
        steering.released = false;
        steering.steered = false;
    };
    for (const SandboxInputEvent *const eventPointer : sortedEvents) {
        const SandboxInputEvent &event = *eventPointer;
        if (event.timeMs < startTimeMs) {
            continue;
        }
        if (lastSimulationInputTimeMs &&
            static_cast<std::uint64_t>(event.timeMs) > *lastSimulationInputTimeMs) break;
        if (event.action == SandboxInputAction::FinishLine) {
            // The archive can store an inactive finish marker before the
            // actual finish, including at the start. Only the canonical
            // press ends the race in the recorded playback engine.
            if (!lastSimulationInputTimeMs &&
                event.value.kind == PhysicsSandboxInputValueKind::Switch &&
                event.value.switchState == PhysicsSandboxSwitchState::Pressed) break;
            continue;
        }
        std::string command;
        if ((event.action == SandboxInputAction::Steer ||
             event.action == SandboxInputAction::Gas) &&
            event.value.kind == PhysicsSandboxInputValueKind::Analog) {
            if (!forevervalidator::IsAnalogInputStateValid(
                        event.value.analog)) {
                throw std::invalid_argument(
                        "analog input state is outside [-65536, 65536]");
            }
            command = event.action == SandboxInputAction::Steer
                    ? "steer "
                    : "gas ";
            command += std::to_string(event.value.analog);
        } else if (event.value.kind ==
                   PhysicsSandboxInputValueKind::Switch) {
            const std::string_view action = SwitchCommand(event.action);
            if (action.empty()) {
                continue;
            }
            const bool pressed = event.value.switchState !=
                    PhysicsSandboxSwitchState::Released;
            if (event.action == SandboxInputAction::Respawn && !pressed) {
                continue;
            }
            command = pressed ? "press " : "rel ";
            command.append(action);
        } else {
            continue;
        }

        if (!firstLine) {
            if (event.timeMs != steering.timeMs) endTick();
            output << '\n';
        }
        firstLine = false;
        steering.timeMs = event.timeMs;
        if (event.action == SandboxInputAction::Steer) {
            steering.steer = event.value.analog;
            steering.steered = true;
        } else if (event.action == SandboxInputAction::SteerLeft ||
                   event.action == SandboxInputAction::SteerRight) {
            const bool pressed = event.value.switchState !=
                    PhysicsSandboxSwitchState::Released;
            (event.action == SandboxInputAction::SteerLeft ? steering.left : steering.right) = pressed;
            steering.released = steering.released || !pressed;
        }
        output << FormatTime(event.timeMs, startTimeMs) << ' ' << command;
    }
    if (!firstLine) endTick();
    return output.str();
}

}  // namespace forevertas
