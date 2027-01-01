#include "conditions/anti_trigger_rules.h"

#include "conditions/condition_program.h"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace forevertas {
namespace {

constexpr std::string_view kMark = " # anti-trigger";
constexpr std::string_view kToEnd = " to the search end";
constexpr std::string_view kOff = "# off: ";
// Closes a comment left open in the rules, so that it does not swallow the
// anti-triggers after it.
constexpr std::string_view kCloser = "*/ # anti-trigger";

std::string Seconds(std::int64_t ms) {
    const std::int64_t hundredths = ms / 10;
    std::string text = std::to_string(hundredths / 100) + '.';
    const std::int64_t rest = hundredths % 100;
    if (rest < 10) text += '0';
    return text + std::to_string(rest);
}

std::optional<std::int64_t> TakeSeconds(std::string_view &text) {
    const auto digits = [&text](std::size_t least, std::size_t most) -> std::optional<std::int64_t> {
        std::size_t count = 0u;
        while (count < text.size() && count < most && text[count] >= '0' && text[count] <= '9') ++count;
        std::int64_t value = 0;
        if (count < least || std::from_chars(text.data(), text.data() + count, value).ec != std::errc{}) return {};
        text.remove_prefix(count);
        return value;
    };
    const auto whole = digits(1u, 12u);
    if (!whole || text.empty() || text.front() != '.') return {};
    text.remove_prefix(1u);
    const auto part = digits(2u, 2u);
    if (!part) return {};
    return *whole * 1000 + *part * 10;
}

std::string Quoted(std::string_view name) {
    std::string text = "\"";
    for (const char c : name) {
        if (c == '"' || c == '\\') text += '\\';
        text += c;
    }
    return text + '"';
}

bool TakePrefix(std::string_view &text, std::string_view prefix) {
    if (text.substr(0u, prefix.size()) != prefix) return false;
    text.remove_prefix(prefix.size());
    return true;
}

bool TakeSuffix(std::string_view &text, std::string_view suffix) {
    if (text.size() < suffix.size() || text.substr(text.size() - suffix.size()) != suffix) return false;
    text.remove_suffix(suffix.size());
    return true;
}

std::string_view Trimmed(std::string_view text) {
    const auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    while (!text.empty() && space(text.front())) text.remove_prefix(1u);
    while (!text.empty() && space(text.back())) text.remove_suffix(1u);
    return text;
}

std::vector<std::string_view> Lines(std::string_view text) {
    std::vector<std::string_view> lines;
    for (std::size_t start = 0u;;) {
        const std::size_t end = text.find('\n', start);
        lines.push_back(text.substr(start, end == std::string_view::npos ? end : end - start));
        if (end == std::string_view::npos) return lines;
        start = end + 1u;
    }
}

bool LeavesCommentOpen(const std::string &rules) {
    return BlankBlockComments(rules + "\nx").back() != 'x';
}

}  // namespace

bool operator==(const AntiTriggerRule &a, const AntiTriggerRule &b) {
    return a.trigger == b.trigger && a.fromMs == b.fromMs && a.toMs == b.toMs && a.toSearchEnd == b.toSearchEnd &&
           a.enabled == b.enabled;
}

std::string AntiTriggerCondition(const AntiTriggerRule &rule) {
    const std::string name = Quoted(rule.trigger);
    const std::string start = Seconds(rule.fromMs);
    // At a first tick after 0 only the position counts: the car's step to it
    // was made before the window.
    const std::string avoided = rule.fromMs == 0
            ? "avoids(" + name + ")"
            : "(race.time <= " + start + " and outside(" + name + ")) or (race.time > " + start + " and avoids(" + name +
                      "))";
    return "always " + start + "-" + Seconds(rule.toMs) + ": " + avoided;
}

std::string WriteAntiTriggerRule(const AntiTriggerRule &rule) {
    std::string line = AntiTriggerCondition(rule);
    if (!rule.enabled) line.insert(0u, kOff);
    line += kMark;
    if (rule.toSearchEnd) line += kToEnd;
    return line;
}

std::optional<AntiTriggerRule> ReadAntiTriggerRule(std::string_view line) {
    line = Trimmed(line);
    const std::string_view written = line;
    AntiTriggerRule rule;
    rule.toSearchEnd = TakeSuffix(line, kToEnd);
    if (!TakeSuffix(line, kMark)) return {};
    rule.enabled = !TakePrefix(line, kOff);
    if (!TakePrefix(line, "always ")) return {};
    const auto from = TakeSeconds(line);
    if (!from || !TakePrefix(line, "-")) return {};
    const auto to = TakeSeconds(line);
    if (!to) return {};
    rule.fromMs = *from;
    rule.toMs = *to;
    std::size_t at = line.find('"');
    if (at == std::string_view::npos) return {};
    for (++at; at < line.size() && line[at] != '"'; ++at) {
        if (line[at] == '\\' && ++at == line.size()) return {};
        rule.trigger += line[at];
    }
    // (only exactly what the app writes: anything else is the user's)
    if (WriteAntiTriggerRule(rule) != written) return {};
    return rule;
}

ConditionScriptParts SplitConditionScript(std::string_view script) {
    ConditionScriptParts parts;
    bool first = true;
    for (const std::string_view line : Lines(script)) {
        if (Trimmed(line) == kCloser) continue;
        if (auto rule = ReadAntiTriggerRule(line)) {
            parts.antiTriggers.push_back(std::move(*rule));
            continue;
        }
        if (!first) parts.rules += '\n';
        parts.rules += line;
        first = false;
    }
    return parts;
}

std::string JoinConditionScript(const ConditionScriptParts &parts) {
    std::string script = parts.rules;
    if (parts.antiTriggers.empty()) return script;
    const auto add = [&script](std::string_view line) {
        if (!script.empty()) script += '\n';
        script += line;
    };
    if (LeavesCommentOpen(parts.rules)) add(kCloser);
    for (const AntiTriggerRule &rule : parts.antiTriggers) add(WriteAntiTriggerRule(rule));
    return script;
}

ConditionScriptCount CountConditionScript(std::string_view script) {
    const ConditionScriptParts parts = SplitConditionScript(script);
    ConditionScriptCount count;
    const std::string rules = BlankBlockComments(parts.rules);
    for (const std::string_view line : Lines(rules))
        if (!Trimmed(StripScriptComment(line)).empty()) ++count.rules;
    count.antiTriggers = static_cast<int>(std::count_if(parts.antiTriggers.begin(), parts.antiTriggers.end(),
                                                        [](const AntiTriggerRule &rule) { return rule.enabled; }));
    return count;
}

std::string DescribeConditionScript(std::string_view script) {
    const ConditionScriptCount count = CountConditionScript(script);
    std::string text;
    if (count.rules != 0) text = std::to_string(count.rules) + (count.rules == 1 ? " line" : " lines");
    if (count.antiTriggers != 0) {
        if (!text.empty()) text += ", ";
        text += std::to_string(count.antiTriggers) + (count.antiTriggers == 1 ? " anti-trigger" : " anti-triggers");
    }
    return text.empty() ? "none" : text;
}

std::string ConditionErrorInPanel(std::string_view script, const std::string &error) {
    constexpr std::string_view kLine = "Condition line ";
    std::string_view rest = error;
    if (!TakePrefix(rest, kLine)) return error;
    std::size_t number = 0u;
    const auto parsed = std::from_chars(rest.data(), rest.data() + rest.size(), number);
    if (parsed.ec != std::errc{} || number == 0u) return error;
    rest.remove_prefix(static_cast<std::size_t>(parsed.ptr - rest.data()));
    const std::vector<std::string_view> lines = Lines(script);
    if (number > lines.size()) return error;
    if (const auto rule = ReadAntiTriggerRule(lines[number - 1u])) {
        // (no column: its text is not shown)
        return "Anti-trigger " + rule->trigger + std::string(rest.substr(0u, rest.rfind(" at column ")));
    }
    std::size_t shown = 0u;
    for (std::size_t i = 0u; i < number; ++i)
        if (!ReadAntiTriggerRule(lines[i]) && Trimmed(lines[i]) != kCloser) ++shown;
    return std::string(kLine) + std::to_string(shown) + std::string(rest);
}

}  // namespace forevertas
