#ifndef FOREVERTAS_CONDITIONS_ANTI_TRIGGER_RULES_H
#define FOREVERTAS_CONDITIONS_ANTI_TRIGGER_RULES_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace forevertas {

// An anti-trigger: a box or shape of the map that rejects every attempt whose
// car center touches or crosses it between two race times.
//
// It is one line of the condition script, an `always` rule over avoids(), so
// every engine, room, setup and settings code carries it as they carry any
// condition. The mark at its end ("# anti-trigger") tells it from the rules
// typed by hand: the Conditions panel lists the marked lines instead of
// showing their text. One that is off is the same line as a comment.
struct AntiTriggerRule {
    std::string trigger;         // the box's or shape's name, as it is written
    std::int64_t fromMs = 0;     // both included, on whole ticks
    std::int64_t toMs = 0;
    bool toSearchEnd = false;    // toMs follows the search's end
    bool enabled = true;
};

bool operator==(const AntiTriggerRule &a, const AntiTriggerRule &b);
inline bool operator!=(const AntiTriggerRule &a, const AntiTriggerRule &b) { return !(a == b); }

// The condition alone, without its mark: `always 0.50-3.00: ...`.
std::string AntiTriggerCondition(const AntiTriggerRule &rule);
// The line of the script.
std::string WriteAntiTriggerRule(const AntiTriggerRule &rule);
// Nothing for any other line (one typed by hand, or a marked line changed by
// hand into something else: it stays a rule).
std::optional<AntiTriggerRule> ReadAntiTriggerRule(std::string_view line);

// A condition script as the Conditions panel shows it: the rules' text, and
// the anti-triggers in their order.
struct ConditionScriptParts {
    std::string rules;
    std::vector<AntiTriggerRule> antiTriggers;
};
ConditionScriptParts SplitConditionScript(std::string_view script);
// The script with the anti-triggers after the rules. The rules come back from
// SplitConditionScript exactly as given, a last line break included, and an
// open /* in them never reaches the anti-triggers.
std::string JoinConditionScript(const ConditionScriptParts &parts);

// How many lines of rules (comments left out) and anti-triggers that are on.
struct ConditionScriptCount {
    int rules = 0;
    int antiTriggers = 0;
};
ConditionScriptCount CountConditionScript(std::string_view script);
// "none", "2 lines", "1 anti-trigger", "1 line, 2 anti-triggers"
std::string DescribeConditionScript(std::string_view script);

// "Condition line 3: ..." of the whole script in the panel's words: the line
// of the rules' text, or the anti-trigger's name.
std::string ConditionErrorInPanel(std::string_view script, const std::string &error);

}  // namespace forevertas

#endif  // FOREVERTAS_CONDITIONS_ANTI_TRIGGER_RULES_H
