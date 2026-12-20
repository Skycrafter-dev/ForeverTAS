// Edge cases of the registry commands' pure helpers (docs/LOCAL_REGISTRY_COMMANDS.md).
#include "app/local_registry_edits.h"
#include "mutations/input_event_formatter.h"

#include <iostream>
#include <stdexcept>

using namespace forevertas::app;

namespace {
int checks = 0;
void Check(bool ok, const char *why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
QStringList Times(const QString &script) {
    QStringList out;
    for (const auto &c : forevertas::ParseInputScript(script.toStdString()).commands) out << QString::number(c.userTimeMs);
    out.sort();
    return out;
}
}  // namespace

int main() {
    try {
        const auto base = QStringLiteral("0.00 press up\n0.50 press left\n0.80 rel left\n1.00-2.00 press right\n");
        QString out;
        int n = 0;
        // Cuts: whole lines only; a held range across the time is refused.
        Check(!InputsUpTo(base, 1500, out, n).isEmpty(), "cut through a held range accepted");
        Check(InputsUpTo(base, 2000, out, n).isEmpty() && n == 0 && out == base, "nothing after the end");
        Check(InputsUpTo(base, 600, out, n).isEmpty() && n == 2 && out == "0.00 press up\n0.50 press left\n",
              "cut before a held range removes it whole");
        Check(InputsOutside(base, 400, 800, out, n).isEmpty() && n == 2 && out == "0.00 press up\n1.00-2.00 press right\n",
              "range delete");
        Check(!InputsOutside(base, 1500, 2500, out, n).isEmpty(), "range delete through a held range accepted");
        Check(!InputsUpTo(QStringLiteral("0.00 press nowhere"), 0, out, n).isEmpty(), "broken script edited");
        // Shifts: later lines move, read back to the same inputs.
        Check(ShiftInputsAfter(base, 900, 100, out, n).isEmpty() && n == 1, "shift of the range line");
        Check(Times(out) == QStringList({"0", "1100", "2100", "500", "800"}), "shift moved the wrong inputs");
        Check(!ShiftInputsAfter(base, 600, -200, out, n).isEmpty(), "shift to before the time accepted");
        Check(!ShiftInputsAfter(QStringLiteral("0.50 press left\n0.60 press left\n"), 550, -100, out, n).isEmpty(),
              "shift onto another input of the same control accepted");
        // Analog change: only the single steer line at that time; its time text kept.
        const auto analog = QStringLiteral("1.20 steer 30000\n1.2 gas 100\n1.50 steer 0\n2.00-3.00 steer 5\n");
        QString before;
        Check(ChangeAnalogAt(analog, 1200, "steer", -4000, out, before).isEmpty() && before == "1.20 steer 30000" &&
              out.startsWith("1.20 steer -4000\n"), "analog change");
        Check(ChangeAnalogAt(analog, 1200, "gas", 9, out, before).isEmpty() && out.contains("\n1.2 gas 9\n"), "gas keeps its time text");
        Check(!ChangeAnalogAt(analog, 2000, "steer", 1, out, before).isEmpty(), "a range line was changed in place");
        Check(!ChangeAnalogAt(analog, 1300, "steer", 1, out, before).isEmpty(), "no line at that time but a change");
        // Option names: spaces and parenthetical notes do not count; ambiguity refuses.
        const QVariantList options{QVariantMap{{"id", "basic-brute-force"}, {"label", "Basic bruteforce"}},
                                   QVariantMap{{"id", "tree-search"}, {"label", "Tree search"}}};
        QStringList labels;
        Check(ResolveOption(options, "basic brute force", labels).value_or(QVariantMap{}).value("id") == "basic-brute-force",
              "split compound name");
        Check(!ResolveOption(options, "search", labels), "a partial name resolved");
        const QVariantList twice{QVariantMap{{"id", "a"}, {"label", "Same"}}, QVariantMap{{"id", "b"}, {"label", "same"}}};
        Check(!ResolveOption(twice, "same", labels), "an ambiguous name resolved");
        // Option values by field kind.
        LocalOptionValue flag;
        flag.label = "Flag";
        flag.kind = LocalOptionValueKind::Boolean;
        QString problem;
        Check(TypedOptionValue(flag, "true", problem) == QStringLiteral("true") && !TypedOptionValue(flag, "3", problem), "boolean");
        LocalOptionValue ms;
        ms.label = "Window";
        ms.kind = LocalOptionValueKind::TargetClockMs;
        Check(TypedOptionValue(ms, "1.5 s", problem) == QStringLiteral("1500") && !TypedOptionValue(ms, "-5", problem) &&
              !TypedOptionValue(ms, "0.0005 s", problem), "time field");
        LocalOptionValue whole;
        whole.label = "Count";
        whole.nativeDefault = QStringLiteral("8");
        Check(TypedOptionValue(whole, "12", problem) == QStringLiteral("12") && !TypedOptionValue(whole, "1.5", problem) &&
              !TypedOptionValue(whole, "3 s", problem), "whole-number field");
        LocalOptionValue mode;
        mode.label = "Mode";
        mode.nativeDefault = QStringLiteral("total");
        Check(!TypedOptionValue(mode, "2", problem), "a mode field took a number");
        std::cout << "PASS: " << checks << " checks\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL after " << checks << " checks: " << error.what() << '\n';
        return 1;
    }
}
