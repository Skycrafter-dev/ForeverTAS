#ifndef FOREVERTAS_EVALUATORS_BUILT_IN_TARGETS_H
#define FOREVERTAS_EVALUATORS_BUILT_IN_TARGETS_H

// Custom targets that come with the app, each a tile beside the other targets.
// A search runs their script as any Custom target's, on every engine and in
// rooms: they are written only with what the scripts can read.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace forevertas {

// A value of the script (one of its `let`s) shown as an input: a number box
// ("field"), a slider, or the list of the map's boxes and shapes ("trigger").
struct BuiltInTargetInput {
    std::string let;
    std::string label;
    std::string unit;
    std::string as = "field";
    std::string minimum = "0";
    std::string maximum = "1000";
};

// One way of doing it: its own script, whose first line `#: Name` says which
// it is. `id` is its name in voice modules' requests.
struct BuiltInTargetKind {
    std::string id;
    std::string name;
    std::string label;
    std::string script;
};

struct BuiltInTarget {
    std::string name;
    // One plain line: what it finds, and what to set first.
    std::string description;
    std::string icon;   // its tile's (assets/icons)
    std::vector<BuiltInTargetInput> inputs;
    std::vector<BuiltInTargetKind> kinds;   // the first is the usual one
};

const std::vector<BuiltInTarget> &BuiltInTargets();
// The target a script name (`#: Name`, any case) belongs to, and which of its
// kinds; nullptr for a name that isn't built in.
const BuiltInTarget *FindBuiltInTarget(std::string_view name, std::size_t *kind = nullptr);

}  // namespace forevertas

#endif
