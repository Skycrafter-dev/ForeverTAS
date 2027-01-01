#include "evaluators/built_in_targets.h"

#include <algorithm>
#include <cctype>

namespace forevertas {
namespace {

// Every line of it is worked out on each tick; `max` keeps the best tick. Only
// the tick of the first entry can score more than 1.
constexpr const char *kEntryTimeSpeedScript =
        "#: Entry time + speed\n"
        "# The first time the car's position goes into the box or shape from outside, worked out within the tick.\n"
        "# From 1 to 2: a run that gets in, more for an earlier entry and more for a faster one.\n"
        "# Under 1: a run that doesn't, more for a closer one.\n"
        "let trigger = box1\n"
        "# 0: only how early counts. 1: only how fast.\n"
        "let speed_weight = 0.5\n"
        "let entered = first(entry_time(trigger) > 0)\n"
        "let sooner = 1 / (1 + entry_time(trigger))\n"
        "# (the speed / (10 + the speed), in m/s)\n"
        "let faster = 1 - 10 / (10 + entry_speed(trigger))\n"
        "let closer = 1 / (1 + distance(car.position, trigger))\n"
        "max max(closer, entered * (1 + (1 - speed_weight) * sooner + speed_weight * faster))\n";


std::vector<BuiltInTarget> Targets() {
    std::vector<BuiltInTarget> targets;
    BuiltInTarget entry;
    entry.name = "Entry time + speed";
    entry.description = "The first time the car enters a box or a shape. The slider says how much getting there early and going in "
                        "fast each count. While no run gets in, the closest one wins.";
    entry.icon = "arrow-down-to-line";
    entry.inputs = {{"trigger", "Box or shape", "", "trigger"},
                    {"speed_weight", "Speed weight (0: earliest, 1: fastest)", "", "slider", "0", "1"}};
    entry.kinds = {{"entry_time_speed", entry.name, entry.name, kEntryTimeSpeedScript}};
    targets.push_back(std::move(entry));
    return targets;
}

bool SameName(std::string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}

}  // namespace

const std::vector<BuiltInTarget> &BuiltInTargets() {
    static const std::vector<BuiltInTarget> targets = Targets();
    return targets;
}

const BuiltInTarget *FindBuiltInTarget(std::string_view name, std::size_t *kind) {
    for (const BuiltInTarget &target : BuiltInTargets()) {
        for (std::size_t index = 0; index < target.kinds.size(); ++index) {
            if (!SameName(target.kinds[index].name, name)) continue;
            if (kind != nullptr) *kind = index;
            return &target;
        }
    }
    return nullptr;
}

}  // namespace forevertas
