#include "app/script_bank.h"

#include "app/app_settings.h"
#include "app/numeric_expression.h"
#include "conditions/condition_program.h"
#include "evaluators/built_in_targets.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

namespace forevertas::app {

namespace {

constexpr char kBankKey[] = "scripts/saved";
const QString kMark = QStringLiteral("#:");

// `#: Name` (a block's start, or a saved target's first line): its name, ""
// for the end of a block, nullopt for another line.
std::optional<QString> MarkOf(const QString &line) {
    const QString text = line.trimmed();
    if (!text.startsWith(kMark)) return std::nullopt;
    return text.mid(kMark.size()).trimmed();
}

QVariantMap Find(const QVariantList &list, const QVariant &name, const QString &key = QStringLiteral("name")) {
    for (const QVariant &entry : list) {
        const QVariantMap map = entry.toMap();
        if (map.value(key).toString().compare(name.toString(), Qt::CaseInsensitive) == 0) return map;
    }
    return {};
}

// Do not publish a transient deletion while replacing a definition. All
// open editors must observe either the previous record or the new one.
bool Erase(QVariantList &items, const QString &kind, const QString &name) {
    const auto before = items.size();
    items.erase(std::remove_if(items.begin(), items.end(),
                                [&](const QVariant &entry) {
                                    const QVariantMap map = entry.toMap();
                                    return map.value(QStringLiteral("kind")).toString() == kind &&
                                           map.value(QStringLiteral("name")).toString().compare(
                                                   name, Qt::CaseInsensitive) == 0;
                                }),
                 items.end());
    return items.size() != before;
}

QVariantList KindsOf(const BuiltInTarget &target) {
    QVariantList kinds;
    for (const BuiltInTargetKind &kind : target.kinds)
        kinds.append(QVariantMap{{QStringLiteral("label"), QString::fromStdString(kind.label)},
                                 {QStringLiteral("value"), QString::fromStdString(kind.name)}});
    return kinds;
}

QVariantList InputsOf(const BuiltInTarget &target) {
    QVariantList inputs;
    for (const BuiltInTargetInput &input : target.inputs)
        inputs.append(QVariantMap{{QStringLiteral("name"), QString::fromStdString(input.let)},
                                  {QStringLiteral("label"), QString::fromStdString(input.label)},
                                  {QStringLiteral("as"), QString::fromStdString(input.as)},
                                  {QStringLiteral("min"), QString::fromStdString(input.minimum)},
                                  {QStringLiteral("max"), QString::fromStdString(input.maximum)},
                                  {QStringLiteral("unit"), QString::fromStdString(input.unit)}});
    return inputs;
}

}  // namespace

ScriptBank &ScriptBank::Instance() {
    static ScriptBank *bank = new ScriptBank();
    return *bank;
}

ScriptBank::ScriptBank() {
    const QByteArray stored = AppSettings::Instance().value(QLatin1String(kBankKey)).toString().toUtf8();
    items_ = QJsonDocument::fromJson(stored).array().toVariantList();
}

void ScriptBank::store() {
    AppSettings::Instance().setShared(QLatin1String(kBankKey),
                                      QString::fromUtf8(QJsonDocument(QJsonArray::fromVariantList(items_))
                                                               .toJson(QJsonDocument::Compact)));
    emit changed();
}

QVariantList ScriptBank::items(const QString &kind) const {
    QVariantList result;
    for (const QVariant &entry : items_) {
        if (entry.toMap().value(QStringLiteral("kind")).toString() == kind) result.append(entry);
    }
    std::sort(result.begin(), result.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value(QStringLiteral("name")).toString().compare(
                       b.toMap().value(QStringLiteral("name")).toString(), Qt::CaseInsensitive) < 0;
    });
    return result;
}

QVariantMap ScriptBank::item(const QString &kind, const QString &name) const {
    // (one saved before the app had its own of that name stays the user's)
    if (const QVariantMap saved = Find(items(kind), name); !saved.isEmpty() || kind != QStringLiteral("target")) return saved;
    std::size_t index = 0u;
    const BuiltInTarget *const target = FindBuiltInTarget(name.trimmed().toStdString(), &index);
    if (target == nullptr) return {};
    return {{QStringLiteral("kind"), kind},
            {QStringLiteral("name"), QString::fromStdString(target->kinds[index].name)},
            {QStringLiteral("script"), QString::fromStdString(target->kinds[index].script)},
            {QStringLiteral("inputs"), InputsOf(*target)},
            {QStringLiteral("builtIn"), QString::fromStdString(target->name)},
            {QStringLiteral("description"), QString::fromStdString(target->description)},
            {QStringLiteral("kinds"), KindsOf(*target)}};
}

QVariantList ScriptBank::builtInTargets() const {
    QVariantList result;
    for (const BuiltInTarget &target : BuiltInTargets())
        result.append(QVariantMap{{QStringLiteral("name"), QString::fromStdString(target.name)},
                                  {QStringLiteral("description"), QString::fromStdString(target.description)},
                                  {QStringLiteral("icon"), QString::fromStdString(target.icon)},
                                  {QStringLiteral("script"), QString::fromStdString(target.kinds.front().script)},
                                  {QStringLiteral("kinds"), KindsOf(target)}});
    return result;
}

QString ScriptBank::builtInKindId(const QString &script, const QString &target) const {
    const QString name = headerName(script);
    if (name.isEmpty() || item(QStringLiteral("target"), name).value(QStringLiteral("builtIn")).toString() != target) return {};
    std::size_t index = 0u;
    const BuiltInTarget *const found = FindBuiltInTarget(name.toStdString(), &index);
    return found == nullptr ? QString() : QString::fromStdString(found->kinds[index].id);
}

QString ScriptBank::withBuiltInKind(const QString &script, const QString &name) const {
    std::size_t index = 0u;
    const BuiltInTarget *const target = FindBuiltInTarget(name.trimmed().toStdString(), &index);
    if (target == nullptr) return script;
    QString result = QString::fromStdString(target->kinds[index].script);
    for (const QVariant &entry : inputValues(script, InputsOf(*target))) {
        const QVariantMap input = entry.toMap();
        result = setLet(result, input.value(QStringLiteral("name")).toString(), input.value(QStringLiteral("value")).toString());
    }
    return result;
}

void ScriptBank::save(const QString &kind, const QString &name, const QString &script, const QVariantList &inputs) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) return;
    if (kind == QStringLiteral("target") && FindBuiltInTarget(trimmed.toStdString()) != nullptr &&
        Find(items(kind), trimmed).isEmpty()) return;
    Erase(items_,kind,trimmed);
    items_.append(QVariantMap{{QStringLiteral("kind"), kind},
                              {QStringLiteral("name"), trimmed},
                              {QStringLiteral("script"), script},
                              {QStringLiteral("inputs"), inputs}});
    store();
}

void ScriptBank::remove(const QString &kind, const QString &name) {
    if (Erase(items_,kind,name.trimmed())) store();
}

QVariantList ScriptBank::lets(const QString &script) const {
    QVariantList result;
    for (const ScriptLet &let : ExpandScriptLets(script.toStdString()).lets) {
        result.append(QVariantMap{{QStringLiteral("name"), QString::fromStdString(let.name)},
                                  {QStringLiteral("value"), QString::fromStdString(let.value)},
                                  {QStringLiteral("line"), static_cast<int>(let.line)}});
    }
    return result;
}

QVariantList ScriptBank::inputValues(const QString &script, const QVariantList &inputs, int fromLine,
                                     int toLine) const {
    QVariantList inRange;
    for (const QVariant &entry : lets(script)) {
        const int line = entry.toMap().value(QStringLiteral("line")).toInt();
        if (line >= fromLine && (toLine <= 0 || line <= toLine)) inRange.append(entry);
    }
    QVariantList result;
    for (const QVariant &entry : inputs) {
        QVariantMap input = entry.toMap();
        // the last let of its name rules what follows it
        for (auto let = inRange.crbegin(); let != inRange.crend(); ++let) {
            const QVariantMap found = let->toMap();
            if (found.value(QStringLiteral("name")).toString().compare(input.value(QStringLiteral("name")).toString(),
                                                                          Qt::CaseInsensitive) == 0) {
                input.insert(QStringLiteral("value"), found.value(QStringLiteral("value")));
                break;
            }
        }
        if (input.contains(QStringLiteral("value"))) result.append(input);
    }
    return result;
}

QString ScriptBank::setLet(const QString &script, const QString &name, const QString &value, int fromLine,
                           int toLine) const {
    return QString::fromStdString(SetScriptLet(script.toStdString(), name.toStdString(), value.trimmed().toStdString(),
                                               static_cast<std::size_t>(std::max(1, fromLine)),
                                               static_cast<std::size_t>(std::max(0, toLine))));
}

QVariantList ScriptBank::draftInputs(const QString &script, const QVariantList &inputs) const {
    QVariantList result;
    QStringList seen;
    for (const QVariant &entry : lets(script)) {
        const QVariantMap let = entry.toMap();
        const QString name = let.value(QStringLiteral("name")).toString();
        if (seen.contains(name, Qt::CaseInsensitive)) continue;
        seen.append(name);
        const QVariantMap saved = Find(inputs, name);
        bool number = false;
        const double value = let.value(QStringLiteral("value")).toString().toDouble(&number);
        // (a name alone, box1 or "Départ 1", can be one of the map's triggers)
        static const QRegularExpression alone(QStringLiteral(R"re(^(?:"[^"]*"|[^\s"().,+*/<>=-]+)$)re"));
        result.append(QVariantMap{
                {QStringLiteral("name"), name},
                {QStringLiteral("named"), !number && alone.match(let.value(QStringLiteral("value")).toString()).hasMatch()},
                {QStringLiteral("value"), let.value(QStringLiteral("value"))},
                {QStringLiteral("as"), saved.value(QStringLiteral("as"), QStringLiteral("script"))},
                {QStringLiteral("min"), saved.value(QStringLiteral("min"), QString::number(std::min(0.0, value)))},
                {QStringLiteral("max"), saved.value(QStringLiteral("max"), QString::number(std::max(1.0, value * 2)))},
                {QStringLiteral("unit"), saved.value(QStringLiteral("unit"))}});
    }
    return result;
}

QVariantList ScriptBank::withDraft(const QVariantList &draft, int index, const QString &key,
                                   const QVariant &value) const {
    QVariantList result = draft;
    if (index < 0 || index >= result.size()) return result;
    QVariantMap row = result.at(index).toMap();
    if (key == QStringLiteral("min") || key == QStringLiteral("max")) {
        // a typed limit: a decimal comma counts as the point; what is no
        // number leaves the limit as it was
        const QString limit = WithDecimalPoint(value.toString().trimmed());
        bool number = false;
        limit.toDouble(&number);
        if (!number) return result;
        row.insert(key, limit);
    } else {
        row.insert(key, value);
    }
    result[index] = row;
    return result;
}

QVariantList ScriptBank::inputsOf(const QVariantList &draft) const {
    QVariantList result;
    for (const QVariant &entry : draft) {
        const QVariantMap row = entry.toMap();
        const QString as = row.value(QStringLiteral("as")).toString();
        if (as != QStringLiteral("field") && as != QStringLiteral("slider") && as != QStringLiteral("trigger")) continue;
        result.append(QVariantMap{{QStringLiteral("name"), row.value(QStringLiteral("name"))},
                                  {QStringLiteral("as"), as},
                                  {QStringLiteral("min"), row.value(QStringLiteral("min"))},
                                  {QStringLiteral("max"), row.value(QStringLiteral("max"))},
                                  {QStringLiteral("unit"), row.value(QStringLiteral("unit"))}});
    }
    return result;
}

QString ScriptBank::headerName(const QString &script) const {
    const std::optional<QString> mark = MarkOf(script.section(QLatin1Char('\n'), 0, 0));
    return mark.value_or(QString());
}

QString ScriptBank::withHeader(const QString &script, const QString &name) const {
    QString body = script;
    if (MarkOf(body.section(QLatin1Char('\n'), 0, 0))) body = body.section(QLatin1Char('\n'), 1);
    return name.trimmed().isEmpty() ? body : kMark + QLatin1Char(' ') + name.trimmed() + QLatin1Char('\n') + body;
}

QVariantList ScriptBank::blocks(const QString &script) const {
    QVariantList result;
    const QStringList lines = script.split(QLatin1Char('\n'));
    QString open;
    int from = 0;
    for (int index = 0; index < lines.size(); ++index) {
        const std::optional<QString> mark = MarkOf(lines.at(index));
        if (!mark) continue;
        const int line = index + 1;
        if (!open.isEmpty()) {
            result.append(QVariantMap{{QStringLiteral("name"), open},
                                      {QStringLiteral("fromLine"), from},
                                      {QStringLiteral("toLine"), line - 1}});
            open.clear();
        }
        if (!mark->isEmpty()) {
            open = *mark;
            from = line + 1;
        }
    }
    if (!open.isEmpty()) {
        result.append(QVariantMap{{QStringLiteral("name"), open},
                                  {QStringLiteral("fromLine"), from},
                                  {QStringLiteral("toLine"), static_cast<int>(lines.size())}});
    }
    return result;
}

QString ScriptBank::withBlock(const QString &script, const QString &name, const QString &body) const {
    QString result = script;
    if (!result.isEmpty() && !result.endsWith(QLatin1Char('\n'))) result += QLatin1Char('\n');
    QString text = conditionBody(body);
    while (text.endsWith(QLatin1Char('\n'))) text.chop(1);
    return result + kMark + QLatin1Char(' ') + name.trimmed() + QLatin1Char('\n') + text + QLatin1Char('\n') + kMark +
           QLatin1Char('\n');
}

QString ScriptBank::withoutBlock(const QString &script, int fromLine, int toLine) const {
    QStringList lines = script.split(QLatin1Char('\n'));
    // the block's own lines and its two marks
    const int first = std::max(0, fromLine - 2);
    int last = std::min(static_cast<int>(lines.size()) - 1, toLine);
    if (last < lines.size() && !(last >= 0 && MarkOf(lines.at(last)).value_or(QStringLiteral("x")).isEmpty())) {
        last = toLine - 1;   // (a block left open at the end has no end mark)
    }
    if (first > last) return script;
    lines.erase(lines.begin() + first, lines.begin() + last + 1);
    return lines.join(QLatin1Char('\n'));
}

QString ScriptBank::detachBlocks(const QString &script, const QString &name) const {
    if (name.trimmed().isEmpty()) return script;
    QStringList kept;
    bool detaching = false;
    for (const QString &line : script.split(QLatin1Char('\n'))) {
        const auto mark = MarkOf(line);
        if (mark) {
            if (mark->isEmpty()) {
                const bool closing = detaching;
                detaching = false;
                if (closing) continue;
            } else {
                detaching = mark->compare(name.trimmed(), Qt::CaseInsensitive) == 0;
                if (detaching) continue;
            }
        }
        kept.append(line);
    }
    return kept.join(QLatin1Char('\n'));
}

QString ScriptBank::conditionBody(const QString &script) const {
    QStringList kept;
    for (const QString &line : script.split(QLatin1Char('\n')))
        if (!MarkOf(line)) kept.append(line);
    return kept.join(QLatin1Char('\n'));
}

}  // namespace forevertas::app
