#include "app/local_registry_edits.h"

#include "mutations/input_event_formatter.h"
#include "searches/search_runner.h"

#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <vector>

namespace forevertas::app {

QString OptionKey(QString text) {
    text = text.toLower();
    text.replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral(" "));
    return text.simplified();
}

// A spoken name picks one entry of the live option list, by its label or id.
std::optional<QVariantMap> ResolveOption(const QVariantList &options, const QString &spoken, QStringList &labels, bool uniqueWords) {
    const auto wanted=OptionKey(spoken);
    const auto words=wanted.split(u' ',Qt::SkipEmptyParts);
    QList<QVariantMap> exact, partial;
    const auto compact=[](QString key){return key.remove(u' ');};
    for(const auto &value:options){
        const auto option=value.toMap(); const auto label=option.value(QStringLiteral("label")).toString();
        labels.append(label);
        const auto whole=OptionKey(label), id=OptionKey(option.value(QStringLiteral("id")).toString());
        if (!wanted.isEmpty() && (compact(whole)==compact(wanted)||compact(id)==compact(wanted))) {
            exact.append(option);continue;
        }
        // Only a contiguous sequence of entire words, and only for registry
        // labels. "pose" may match "Car pose", never "exposure".
        if(uniqueWords&&!words.isEmpty()&&wanted.size()>=3 &&
           ((" "+whole+" ").contains(" "+wanted+" ")||(" "+id+" ").contains(" "+wanted+" ")))
            partial.append(option);
    }
    const auto &matches=exact.isEmpty()?partial:exact;
    return matches.size()==1?std::optional<QVariantMap>{matches[0]}:std::nullopt;
}

QString OptionLabel(const QVariantList &options, const QString &id) {
    for (const auto &value : options)
        if (value.toMap().value(QStringLiteral("id")).toString() == id)
            return value.toMap().value(QStringLiteral("label")).toString();
    return id;
}

// Drops whole script lines whose every input comes after `afterMs`. A line
// that straddles the time (a held range) is refused rather than split.
QString InputsUpTo(const QString &base, qint64 afterMs, QString &candidate, int &removed) {
    removed = 0;
    if (base.size() > 64 * 1024) return QStringLiteral("This script is too large for a quick edit. Use the Inputs panel.");
    if (!ParseInputScript(base.toStdString())) return QStringLiteral("Resolve the script errors in Inputs first.");
    QStringList kept;
    for (const QString &line : base.split(u'\n')) {
        const auto parsed = ParseInputScript(line.toStdString());
        if (!parsed || parsed.commands.empty()) { kept.append(line); continue; }
        bool before = false, after = false;
        for (const auto &command : parsed.commands)
            (command.userTimeMs > afterMs ? after : before) = true;
        if (before && after)
            return QStringLiteral("“%1” crosses %2 s. Edit it in Inputs.").arg(line.trimmed()).arg(afterMs / 1000.0, 0, 'f', 2);
        if (after) ++removed; else kept.append(line);
    }
    candidate = kept.join(u'\n');
    return {};
}

// Drops whole lines whose every input is in (fromMs, toMs]; a line with
// inputs on both sides of either bound is refused rather than split.
QString InputsOutside(const QString &base, qint64 fromMs, qint64 toMs, QString &candidate, int &removed) {
    removed = 0;
    if (base.size() > 64 * 1024) return QStringLiteral("This script is too large for a quick edit. Use the Inputs panel.");
    if (!ParseInputScript(base.toStdString())) return QStringLiteral("Resolve the script errors in Inputs first.");
    QStringList kept;
    for (const QString &line : base.split(u'\n')) {
        const auto parsed = ParseInputScript(line.toStdString());
        if (!parsed || parsed.commands.empty()) { kept.append(line); continue; }
        bool inside = false, outside = false;
        for (const auto &command : parsed.commands)
            (command.userTimeMs > fromMs && command.userTimeMs <= toMs ? inside : outside) = true;
        if (inside && outside)
            return QStringLiteral("“%1” crosses the range. Edit it in Inputs.").arg(line.trimmed());
        if (inside) ++removed; else kept.append(line);
    }
    candidate = kept.join(u'\n');
    return {};
}

// A spoken option value typed by the field's registered kind and default.
// Opaque, mode and free-text fields are left to the app's own controls.
std::optional<QString> TypedOptionValue(const LocalOptionValue &field, const QString &spoken, QString &problem) {
    const auto fallback = field.nativeDefault.value_or(QString());
    const bool boolean = field.kind == LocalOptionValueKind::Boolean ||
                         fallback == QLatin1String("true") || fallback == QLatin1String("false");
    if (boolean) {
        if (spoken == QLatin1String("true") || spoken == QLatin1String("false")) return spoken;
        problem = QStringLiteral("%1 is on or off.").arg(field.label);
        return {};
    }
    if (spoken == QLatin1String("true") || spoken == QLatin1String("false")) {
        problem = QStringLiteral("%1 needs a number.").arg(field.label);
        return {};
    }
    static const QRegularExpression form(QStringLiteral(R"(^(-?[0-9]{1,9}(?:\.[0-9]{1,6})?)(?: (ms|s))?$)"));
    const auto m = form.match(spoken);
    if (!m.hasMatch()) { problem = QStringLiteral("Say a number for %1.").arg(field.label); return {}; }
    double value = m.captured(1).toDouble();
    const auto unit = m.captured(2);
    switch (field.kind) {
    case LocalOptionValueKind::MillisecondDuration: case LocalOptionValueKind::InputClockMs:
    case LocalOptionValueKind::TargetClockMs:
        if (unit == QLatin1String("s")) value *= 1000.0;
        if (std::abs(value - std::round(value)) > 1e-9 || value < 0) {
            problem = QStringLiteral("%1 is a whole number of milliseconds, 0 or more.").arg(field.label);
            return {};
        }
        return QString::number(static_cast<qint64>(std::llround(value)));
    case LocalOptionValueKind::SecondDuration:
        if (unit == QLatin1String("ms")) value /= 1000.0;
        if (value < 0) { problem = QStringLiteral("%1 cannot be negative.").arg(field.label); return {}; }
        return QString::number(value, 'g', 12);
    case LocalOptionValueKind::NativeScalar: {
        if (!unit.isEmpty()) { problem = QStringLiteral("%1 has no unit.").arg(field.label); return {}; }
        bool numeric = false;
        fallback.toDouble(&numeric);
        if (!numeric) {
            problem = QStringLiteral("Change %1 in the app; it is not a number.").arg(field.label);
            return {};
        }
        bool whole = false;
        fallback.toLongLong(&whole);
        if (whole && std::abs(value - std::round(value)) > 1e-9) {
            problem = QStringLiteral("%1 is a whole number.").arg(field.label);
            return {};
        }
        return whole ? QString::number(static_cast<qint64>(std::llround(value))) : QString::number(value, 'g', 12);
    }
    default:
        problem = QStringLiteral("Change %1 in the app.").arg(field.label.isEmpty() ? field.key : field.label);
        return {};
    }
}

// Lines whose every input is after `afterMs` move by `deltaMs`, rewritten in
// the script's canonical form; everything else is kept as typed. Refuses a
// line across the time, a move to or before it, and a collision with an
// input of the same control at the same time.
QString ShiftInputsAfter(const QString &base, qint64 afterMs, qint64 deltaMs, QString &candidate, int &moved) {
    moved = 0;
    if (base.size() > 64 * 1024) return QStringLiteral("This script is too large for a quick edit. Use the Inputs panel.");
    const auto whole = ParseInputScript(base.toStdString());
    if (!whole) return QStringLiteral("Resolve the script errors in Inputs first.");
    QStringList out;
    std::vector<ParsedInputCommand> kept;
    std::vector<ParsedInputCommand> shifted;
    for (const QString &line : base.split(u'\n')) {
        auto parsed = ParseInputScript(line.toStdString());
        if (!parsed || parsed.commands.empty()) { out.append(line); continue; }
        bool before = false, after = false;
        for (const auto &command : parsed.commands) (command.userTimeMs > afterMs ? after : before) = true;
        if (before && after)
            return QStringLiteral("“%1” crosses %2 s. Edit it in Inputs.").arg(line.trimmed()).arg(afterMs / 1000.0, 0, 'f', 2);
        if (!after) {
            out.append(line);
            kept.insert(kept.end(), parsed.commands.begin(), parsed.commands.end());
            continue;
        }
        for (auto &command : parsed.commands) {
            command.userTimeMs += deltaMs;
            if (command.userTimeMs <= afterMs || command.userTimeMs > kMaximumSimulationHorizonMs)
                return QStringLiteral("That shift would move an input to or before %1 s, or past the clock.")
                        .arg(afterMs / 1000.0, 0, 'f', 2);
        }
        const auto events = BuildInputScriptBaseline({}, parsed.commands, 10);
        if (!events) return QStringLiteral("Could not rewrite “%1”. Edit it in Inputs.").arg(line.trimmed());
        auto text = QString::fromStdString(FormatInputScript(events.events)).trimmed();
        if (text.isEmpty()) return QStringLiteral("Could not rewrite “%1”. Edit it in Inputs.").arg(line.trimmed());
        out.append(text);
        shifted.insert(shifted.end(), parsed.commands.begin(), parsed.commands.end());
        ++moved;
    }
    for (const auto &a : shifted)
        for (const auto &b : kept)
            if (a.action == b.action && a.userTimeMs == b.userTimeMs)
                return QStringLiteral("A shifted input would land on another at %1 ms.").arg(a.userTimeMs);
    candidate = out.join(u'\n');
    // The result must read back as the same inputs, moved.
    const auto check = ParseInputScript(candidate.toStdString());
    if (!check || check.commands.size() != whole.commands.size())
        return QStringLiteral("The shifted script did not read back the same. Edit it in Inputs.");
    return {};
}

// The one line holding a single steer/gas input at `atMs` gets `value`; its
// own time text is kept. Anything else (none, several, a range) is refused.
QString ChangeAnalogAt(const QString &base, qint64 atMs, const QString &verb, int value, QString &candidate, QString &before) {
    if (!ParseInputScript(base.toStdString())) return QStringLiteral("Resolve the script errors in Inputs first.");
    const auto wanted = verb == QLatin1String("gas") ? SandboxInputAction::Gas : SandboxInputAction::Steer;
    auto lines = base.split(u'\n');
    int found = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const auto parsed = ParseInputScript(lines.at(i).toStdString());
        if (!parsed || parsed.commands.size() != 1) continue;
        const auto &c = parsed.commands.front();
        if (c.action != wanted || c.userTimeMs != atMs) continue;
        if (found >= 0) return QStringLiteral("Several %1 lines at %2 s. Edit them in Inputs.").arg(verb).arg(atMs / 1000.0, 0, 'f', 2);
        found = i;
    }
    if (found < 0) return QStringLiteral("No single %1 input at %2 s.").arg(verb).arg(atMs / 1000.0, 0, 'f', 2);
    const auto tokens = lines.at(found).trimmed().split(QRegularExpression(QStringLiteral(R"(\s+)")));
    if (tokens.size() != 3 || tokens.at(0).contains(u'-')) return QStringLiteral("That line is a range. Edit it in Inputs.");
    before = lines.at(found).trimmed();
    lines[found] = QStringLiteral("%1 %2 %3").arg(tokens.at(0), tokens.at(1)).arg(value);
    candidate = lines.join(u'\n');
    const auto check = ParseInputScript(lines.at(found).toStdString());
    if (!check || check.commands.size() != 1 || check.commands.front().userTimeMs != atMs ||
        check.commands.front().value.analog != value)
        return QStringLiteral("The changed line did not read back. Edit it in Inputs.");
    return {};
}

}  // namespace forevertas::app
