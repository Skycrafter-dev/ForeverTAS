#include "app/local_voice_codec.h"

#include <QHash>

#include "app/voice_answer_check.h"
#include <QJsonArray>

#include <climits>
#include <cmath>
#include <limits>
#include <memory>

namespace forevertas::app {

namespace {

constexpr int kActionCount = int(LocalAction::UndoExport) + 1;

QJsonValue number(double v) { return std::isfinite(v) ? QJsonValue(v) : QJsonValue(); }

QJsonValue reference(const std::optional<ReplayEventReference> &r)
{
    if (!r) return QJsonValue();
    return QJsonObject{{"kind", int(r->kind)}, {"number", r->number}, {"offset_ms", qint64(r->offsetMs)}};
}

// Reads fields with checks; the first problem wins.
class Reader {
public:
    Reader(const QJsonObject &o, QString *error) : o_(o), error_(error) {}
    bool ok() const { return error_->isEmpty(); }
    bool has(const char *key) const { return o_.contains(QLatin1String(key)); }
    QJsonValue value(const char *key)
    {
        if (!has(key)) fail(QStringLiteral("missing %1").arg(QLatin1String(key)));
        return o_.value(QLatin1String(key));
    }
    QString string(const char *key)
    {
        const QJsonValue v = value(key);
        if (!v.isString()) fail(QStringLiteral("%1 is not a string").arg(QLatin1String(key)));
        return v.toString();
    }
    bool boolean(const char *key)
    {
        const QJsonValue v = value(key);
        if (!v.isBool()) fail(QStringLiteral("%1 is not true/false").arg(QLatin1String(key)));
        return v.toBool();
    }
    double real(const char *key)
    {
        const QJsonValue v = value(key);
        if (!v.isDouble()) fail(QStringLiteral("%1 is not a number").arg(QLatin1String(key)));
        return v.toDouble();
    }
    qint64 integer(const char *key, qint64 lo, qint64 hi)
    {
        const QJsonValue v = value(key);
        const double d = v.toDouble();
        if (!v.isDouble() || d != std::floor(d) || d < double(lo) || d > double(hi))
            fail(QStringLiteral("%1 is not an integer in %2..%3").arg(QLatin1String(key)).arg(lo).arg(hi));
        return v.toInteger();
    }
    std::optional<ReplayEventReference> event(const char *key)
    {
        const QJsonValue v = value(key);
        if (v.isNull()) return std::nullopt;
        if (!v.isObject()) { fail(QStringLiteral("%1 is not an event").arg(QLatin1String(key))); return std::nullopt; }
        Reader r(v.toObject(), error_);
        ReplayEventReference e;
        e.kind = ReplayEventKind(r.integer("kind", 0, int(ReplayEventKind::Ordinal)));
        e.number = int(r.integer("number", INT_MIN, INT_MAX));
        e.offsetMs = r.integer("offset_ms", -(qint64(1) << 52), qint64(1) << 52);
        r.exact(3);
        return e;
    }
    // The object has exactly `n` keys (nothing unknown).
    void exact(int n)
    {
        if (o_.size() != n) fail(QStringLiteral("unexpected fields"));
    }
    void fail(const QString &why)
    {
        if (error_->isEmpty()) *error_ = why;
    }

private:
    QJsonObject o_;
    QString *error_;
};

}  // namespace

std::optional<LocalAction> LocalActionFromId(const QString &id)
{
    static const QHash<QString, LocalAction> byId = [] {
        QHash<QString, LocalAction> map;
        for (int i = 0; i < kActionCount; ++i) map.insert(QString::fromLatin1(LocalActionId(LocalAction(i))), LocalAction(i));
        return map;
    }();
    const auto it = byId.find(id);
    if (it == byId.end()) return std::nullopt;
    return *it;
}

QJsonObject EncodeLocalIntent(const LocalIntent &v)
{
    QJsonValue window;
    if (v.passWindow) {
        const LocalPassWindowPlan &w = *v.passWindow;
        window = QJsonObject{
            {"capability", w.capability ? QJsonValue(QJsonObject{{"channel", int(w.capability->channel)},
                                                                 {"access", int(w.capability->access)}})
                                        : QJsonValue()},
            {"preserve_first_match", w.preserveFirstMatch},
            {"start_ms", w.startMs},
            {"start_event", reference(w.startEvent)},
            {"end_event", reference(w.endEvent)},
            {"end_at_start_event", w.endAtStartEvent},
            {"navigation", int(w.navigation)}};
    }
    return QJsonObject{
        {"action", QString::fromLatin1(LocalActionId(v.action))},
        {"argument", v.argument},
        {"integer", v.integer},
        {"rate", number(v.rate)},
        {"predicate", QJsonArray{int(v.predicate.channel), int(v.predicate.access)}},
        {"replay_event", reference(v.replayEvent)},
        {"replay_choice", v.replayChoice ? QJsonValue(*v.replayChoice) : QJsonValue()},
        {"pass_window", window},
        {"opened_replay_seek", reference(v.openedReplaySeek)},
        {"pickup_reference", int(v.pickupReference)},
        {"replay_followup", int(v.replayFollowup)},
        {"option_value", v.optionValue}};
}

std::optional<LocalIntent> DecodeLocalIntent(const QJsonObject &json, QString *error)
{
    QString local;
    QString &why = error ? *error : local;
    why.clear();
    Reader r(json, &why);
    const auto action = LocalActionFromId(r.string("action"));
    if (!action) r.fail(QStringLiteral("unknown action"));
    LocalIntent v{};
    v.action = action.value_or(LocalAction::Help);
    v.argument = r.string("argument");
    v.integer = int(r.integer("integer", INT_MIN, INT_MAX));
    v.rate = r.real("rate");
    const QJsonArray predicate = r.value("predicate").toArray();
    if (predicate.size() != 2 || !predicate[0].isDouble() || !predicate[1].isDouble()
        || predicate[0].toInt(-1) < 0 || predicate[0].toInt(-1) > int(ModifierChannel::Gas)
        || predicate[1].toInt(-1) < 0 || predicate[1].toInt(-1) > int(ModifierAccess::Writes))
        r.fail(QStringLiteral("bad predicate"));
    else
        v.predicate = PassPredicate{ModifierChannel(predicate[0].toInt()), ModifierAccess(predicate[1].toInt())};
    v.replayEvent = r.event("replay_event");
    const QJsonValue choice = r.value("replay_choice");
    if (!choice.isNull()) {
        if (!choice.isDouble() || choice.toDouble() != std::floor(choice.toDouble())) r.fail(QStringLiteral("bad replay_choice"));
        else v.replayChoice = choice.toInt();
    }
    const QJsonValue window = r.value("pass_window");
    if (!window.isNull()) {
        if (!window.isObject()) {
            r.fail(QStringLiteral("bad pass_window"));
        } else {
            Reader w(window.toObject(), &why);
            auto plan = std::make_shared<LocalPassWindowPlan>();
            const QJsonValue cap = w.value("capability");
            if (!cap.isNull()) {
                Reader c(cap.toObject(), &why);
                if (!cap.isObject()) c.fail(QStringLiteral("bad capability"));
                plan->capability = LocalPassCapability{ModifierChannel(c.integer("channel", 0, int(ModifierChannel::Gas))),
                                                       ModifierAccess(c.integer("access", 0, int(ModifierAccess::Writes)))};
                c.exact(2);
            }
            plan->preserveFirstMatch = w.boolean("preserve_first_match");
            plan->startMs = int(w.integer("start_ms", INT_MIN, INT_MAX));
            plan->startEvent = w.event("start_event");
            plan->endEvent = w.event("end_event");
            plan->endAtStartEvent = w.boolean("end_at_start_event");
            plan->navigation = LocalWindowNavigation(w.integer("navigation", 0, int(LocalWindowNavigation::End)));
            w.exact(7);
            v.passWindow = plan;
        }
    }
    v.openedReplaySeek = r.event("opened_replay_seek");
    v.pickupReference = LocalPickupReference(r.integer("pickup_reference", 0, int(LocalPickupReference::ClarificationReply)));
    v.replayFollowup = LocalReplayFollowup(r.integer("replay_followup", 0, int(LocalReplayFollowup::PlayFromResolvedEvent)));
    v.optionValue = r.string("option_value");
    r.exact(12);
    // The guided cursor, still highlights or no cues: the app names the mode by this number.
    if (v.action == LocalAction::CueMode && (v.integer < 0 || v.integer > 2)) r.fail(QStringLiteral("bad cue mode"));
    if (!r.ok()) return std::nullopt;
    return v;
}

QJsonObject EncodeLocalSearchPlan(const LocalSearchPlan &p)
{
    return QJsonObject{
        {"checkpoint", QJsonObject{{"kind", int(p.checkpoint.kind)}, {"number", p.checkpoint.number}}},
        {"modification_start_ms", p.modificationStartMs},
        {"minimum_world_y", p.minimumWorldY ? number(*p.minimumWorldY) : QJsonValue()},
        {"improvement_kph", number(p.improvementKph)},
        {"attempts_limit", QString::number(p.attemptsLimit)}};
}

std::optional<LocalSearchPlan> DecodeLocalSearchPlan(const QJsonObject &json, QString *error)
{
    QString local;
    QString &why = error ? *error : local;
    why.clear();
    Reader r(json, &why);
    LocalSearchPlan p;
    const QJsonValue cp = r.value("checkpoint");
    Reader c(cp.toObject(), &why);
    if (!cp.isObject()) c.fail(QStringLiteral("bad checkpoint"));
    p.checkpoint.kind = PlanCheckpointKind(c.integer("kind", 0, int(PlanCheckpointKind::Ordinal)));
    p.checkpoint.number = int(c.integer("number", INT_MIN, INT_MAX));
    c.exact(2);
    p.modificationStartMs = int(r.integer("modification_start_ms", INT_MIN, INT_MAX));
    const QJsonValue y = r.value("minimum_world_y");
    if (!y.isNull()) {
        if (!y.isDouble()) r.fail(QStringLiteral("bad minimum_world_y"));
        else p.minimumWorldY = y.toDouble();
    }
    p.improvementKph = r.real("improvement_kph");
    bool ok = false;
    p.attemptsLimit = r.string("attempts_limit").toULongLong(&ok);
    if (!ok) r.fail(QStringLiteral("bad attempts_limit"));
    r.exact(5);
    if (!r.ok()) return std::nullopt;
    return p;
}

QJsonObject EncodeLocalSearchPrefix(const LocalSearchPrefix &p)
{
    return QJsonObject{
        {"checkpoint", QJsonObject{{"kind", int(p.checkpoint.kind)}, {"number", p.checkpoint.number}}},
        {"modification_start_ms", p.modificationStartMs ? QJsonValue(*p.modificationStartMs) : QJsonValue()},
        {"maximum_speed", p.maximumSpeed},
        {"minimum_world_y", p.minimumWorldY ? number(*p.minimumWorldY) : QJsonValue()},
        {"optimized_cpu", p.optimizedCpu}};
}

std::optional<LocalSearchPrefix> DecodeLocalSearchPrefix(const QJsonObject &json, QString *error)
{
    QString local;
    QString &why = error ? *error : local;
    why.clear();
    Reader r(json, &why);
    LocalSearchPrefix p;
    const QJsonValue cp = r.value("checkpoint");
    Reader c(cp.toObject(), &why);
    if (!cp.isObject()) c.fail(QStringLiteral("bad checkpoint"));
    p.checkpoint.kind = PlanCheckpointKind(c.integer("kind", 0, int(PlanCheckpointKind::Ordinal)));
    p.checkpoint.number = int(c.integer("number", INT_MIN, INT_MAX));
    c.exact(2);
    if (!r.value("modification_start_ms").isNull())
        p.modificationStartMs = int(r.integer("modification_start_ms", INT_MIN, INT_MAX));
    p.maximumSpeed = r.boolean("maximum_speed");
    const QJsonValue y = r.value("minimum_world_y");
    if (!y.isNull()) {
        if (!y.isDouble()) r.fail(QStringLiteral("bad minimum_world_y"));
        else p.minimumWorldY = y.toDouble();
    }
    p.optimizedCpu = r.boolean("optimized_cpu");
    r.exact(5);
    if (!r.ok()) return std::nullopt;
    return p;
}

QString VoiceCapabilityName(LocalAction action) { return QString::fromLatin1(LocalActionId(action)); }

std::optional<LocalAction> VoiceCapabilityAction(const QString &capability) { return LocalActionFromId(capability); }

namespace {
QString decodeArgs(const QString &capability, const QJsonObject &args)
{
    QString why;
    if (capability == QLatin1String("search.apply_plan") ||
        capability == QLatin1String("search.apply_plan_if_basic_v1")) {
        if (!DecodeLocalSearchPlan(args, &why)) return why.isEmpty() ? QStringLiteral("not a search plan") : why;
        return {};
    }
    const auto intent = DecodeLocalIntent(args, &why);
    if (!intent) return why.isEmpty() ? QStringLiteral("not a command") : why;
    if (VoiceCapabilityName(intent->action) != capability) return QStringLiteral("the arguments are for %1").arg(VoiceCapabilityName(intent->action));
    return {};
}
}  // namespace

void RegisterLocalVoiceCodec() { SetVoiceArgsDecoder(QStringLiteral("local_voice_codec/1"), &decodeArgs); }

namespace {
struct SetupName { const char *kind; const char *capability; };
constexpr SetupName kSetupNames[] = {{"target", "setup.box_target"}, {"box_place", "setup.box_place"},
                                     {"box_size", "setup.box_size"}, {"window", "setup.input_window"},
                                     {"condition", "setup.condition"}};
// The program runner's rounding of a window bound (seconds -> ms).
QJsonValue windowMs(const QJsonValue &seconds) { return number(std::round(seconds.toDouble() * 1000)); }
}  // namespace

QJsonObject EncodeLocalProgramStep(const LocalProgramStep &step)
{
    if (step.kind == QLatin1String("command") && step.command)
        return QJsonObject{{"capability", VoiceCapabilityName(step.command->action)}, {"args", EncodeLocalIntent(*step.command)}};
    QString capability = QStringLiteral("setup.") + step.kind;
    for (const SetupName &n : kSetupNames)
        if (step.kind == QLatin1String(n.kind)) capability = QLatin1String(n.capability);
    QJsonObject args = step.fields;
    if (step.kind == QLatin1String("target")) args = QJsonObject{};  // the program runner reads nothing from it
    if (step.kind == QLatin1String("box_size") && !args.value(QLatin1String("height_m")).isDouble())
        args.remove(QStringLiteral("height_m"));  // no height: the runner keeps the box's own
    if (step.kind == QLatin1String("window")) {
        args = QJsonObject{{"from_ms", windowMs(step.fields.value(QLatin1String("from_s")))},
                           {"to_ms", windowMs(step.fields.value(QLatin1String("to_s")))}};
    }
    return QJsonObject{{"capability", capability}, {"args", args}};
}

std::optional<LocalProgramStep> DecodeLocalProgramStep(const QJsonObject &json, QString *error)
{
    QString local;
    QString &why = error ? *error : local;
    why.clear();
    const QString capability = json.value(QLatin1String("capability")).toString();
    const QJsonValue argsValue = json.value(QLatin1String("args"));
    if (json.size() != 2 || !argsValue.isObject()) { why = QStringLiteral("a step is not {capability, args}"); return std::nullopt; }
    const QJsonObject args = argsValue.toObject();
    LocalProgramStep step;
    if (VoiceCapabilityAction(capability)) {
        auto intent = DecodeLocalIntent(args, &why);
        if (!intent) return std::nullopt;
        if (VoiceCapabilityName(intent->action) != capability) { why = QStringLiteral("args are for another action"); return std::nullopt; }
        step.kind = QStringLiteral("command");
        step.command = std::move(intent);
        return step;
    }
    if (!capability.startsWith(QLatin1String("setup."))) { why = QStringLiteral("unknown capability %1").arg(capability); return std::nullopt; }
    step.kind = capability.mid(6);
    for (const SetupName &n : kSetupNames)
        if (capability == QLatin1String(n.capability)) step.kind = QLatin1String(n.kind);
    step.fields = args;
    if (step.kind == QLatin1String("window")) {
        Reader r(args, &why);
        const QJsonValue from = r.value("from_ms"), to = r.value("to_ms");
        r.exact(2);
        if (!r.ok() || !(from.isDouble() || from.isNull()) || !(to.isDouble() || to.isNull())) {
            if (why.isEmpty()) why = QStringLiteral("bad window");
            return std::nullopt;
        }
        const double nan = std::numeric_limits<double>::quiet_NaN();
        step.fields = QJsonObject{{"from_s", from.isNull() ? nan : from.toDouble() / 1000},
                                  {"to_s", to.isNull() ? nan : to.toDouble() / 1000}};
    }
    return step;
}

}  // namespace forevertas::app
