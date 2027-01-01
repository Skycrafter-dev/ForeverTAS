#include "evaluators/trigger_entry_events.h"

#include "evaluators/custom_volume_entry_evaluator.h"
#include "evaluators/volume_entry_evaluator.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace forevertas {
namespace {

std::string SettingNumber(double value) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return stream.str();
}

std::unique_ptr<IterationEvaluator> EntryTarget(const ConditionTrigger &trigger,
                                                std::uint32_t tickDurationMs) {
    if (trigger.kind == ConditionTrigger::Kind::Box) {
        auto settings = DefaultVolumeEntryOptionSettings();
        settings["centerX"] = SettingNumber(trigger.x);
        settings["centerY"] = SettingNumber(trigger.y);
        settings["centerZ"] = SettingNumber(trigger.z);
        settings["sizeX"] = SettingNumber(trigger.sizeX);
        settings["sizeY"] = SettingNumber(trigger.sizeY);
        settings["sizeZ"] = SettingNumber(trigger.sizeZ);
        settings["yawDegrees"] = SettingNumber(trigger.yawDegrees);
        settings["pitchDegrees"] = SettingNumber(trigger.pitchDegrees);
        settings["rollDegrees"] = SettingNumber(trigger.rollDegrees);
        settings["measure"] = "time";
        return CreateVolumeEntryEvaluator(settings, tickDurationMs);
    }
    if (trigger.kind == ConditionTrigger::Kind::Shape && trigger.plane >= 0 && trigger.plane < 3) {
        auto settings = DefaultCustomVolumeEntryOptionSettings();
        settings["originX"] = SettingNumber(trigger.x);
        settings["originY"] = SettingNumber(trigger.y);
        settings["originZ"] = SettingNumber(trigger.z);
        constexpr const char *planes[] = {"xy", "xz", "yz"};
        settings["plane"] = planes[trigger.plane];
        settings["depth"] = SettingNumber(trigger.depth);
        settings["measure"] = "time";
        std::string polygon;
        for (const auto &[a, b] : trigger.polygon) {
            if (!polygon.empty()) polygon += ';';
            polygon += SettingNumber(a) + ',' + SettingNumber(b);
        }
        settings["polygon"] = std::move(polygon);
        return CreateCustomVolumeEntryEvaluator(settings, tickDurationMs);
    }
    return {};
}

}  // namespace

std::vector<TriggerEntryEvent> TriggerEntryEvents(
        const ConditionTriggers &triggers,
        const std::vector<TriggerTraceFrame> &frames,
        std::uint32_t tickDurationMs,
        const std::atomic_bool *cancel) {
    using forevervalidator::experimental::PhysicsSandboxStateView;
    std::vector<TriggerEntryEvent> events;
    if (frames.size() < 2u || tickDurationMs == 0u) return events;
    std::optional<PhysicsSandboxStateView> previous{std::in_place};
    PhysicsSandboxStateView current;
    const auto finite = [](const TriggerTraceFrame &frame) {
        return std::isfinite(frame.x) && std::isfinite(frame.y) && std::isfinite(frame.z);
    };
    for (std::size_t trigger = 0u; trigger < triggers.size(); ++trigger) {
        if (cancel && cancel->load(std::memory_order_relaxed)) return {};
        std::unique_ptr<IterationEvaluator> evaluator;
        try {
            evaluator = EntryTarget(triggers[trigger], tickDurationMs);
        } catch (const std::invalid_argument &) {
            continue;  // e.g. a polygon while the editor is still shaping it
        }
        if (!evaluator) continue;
        auto session = evaluator->CreateSession();
        std::size_t occurrence = 0u;
        for (std::size_t i = 1u; i < frames.size(); ++i) {
            if ((i & 255u) == 0u && cancel && cancel->load(std::memory_order_relaxed)) return {};
            const auto &a = frames[i - 1u];
            const auto &b = frames[i];
            if (a.timeMs < 0 || b.timeMs <= a.timeMs || b.timeMs - a.timeMs != tickDurationMs ||
                !finite(a) || !finite(b)) continue;
            previous->timeMs = static_cast<std::uint64_t>(a.timeMs);
            previous->car.position = {a.x, a.y, a.z};
            current.timeMs = static_cast<std::uint64_t>(b.timeMs);
            current.car.position = {b.x, b.y, b.z};
            if (const auto entry = session->Observe(previous, current)) {
                events.push_back({trigger, occurrence++, entry->timeMs});
                session = evaluator->CreateSession();
            }
        }
    }
    std::stable_sort(events.begin(), events.end(), [](const auto &left, const auto &right) {
        return left.timeMs < right.timeMs;
    });
    return events;
}

}  // namespace forevertas
