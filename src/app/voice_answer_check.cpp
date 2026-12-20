#include "app/voice_answer_check.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <cmath>

namespace forevertas::app {
namespace {

bool Integral(const QJsonValue &v) {
    return v.isDouble() && std::isfinite(v.toDouble()) && v.toDouble() == std::floor(v.toDouble()) &&
           std::fabs(v.toDouble()) <= 9007199254740992.0;
}

QString CheckArg(const VoiceAnswerRules::Arg &a, const QJsonValue &v, const QJsonObject &context) {
    const auto bad = [&](const QString &why) { return a.name + QStringLiteral(": ") + why; };
    const auto range = [&](double x) -> QString {
        if (a.min && x < *a.min) return bad(QStringLiteral("below %1").arg(*a.min));
        if (a.max && x > *a.max) return bad(QStringLiteral("above %1").arg(*a.max));
        return {};
    };
    const auto &t = a.type;
    if (t == QLatin1String("string") || t == QLatin1String("name") || t == QLatin1String("expr")) {
        if (!v.isString()) return bad(QStringLiteral("not text"));
        const auto s = v.toString();
        const qsizetype limit = t == QLatin1String("name") ? 40 : (t == QLatin1String("expr") ? 2000 : 200);
        if (s.isEmpty() || s.size() > limit) return bad(QStringLiteral("empty or longer than %1").arg(limit));
        if (t == QLatin1String("name") && s.trimmed() != s) return bad(QStringLiteral("not trimmed"));
        for (const QChar ch : s)
            if (ch.category() == QChar::Other_Control) return bad(QStringLiteral("control character"));
        return {};
    }
    if (t == QLatin1String("integer") || t == QLatin1String("time_ms") || t == QLatin1String("ticks")) {
        if (!Integral(v)) return bad(QStringLiteral("not a whole number"));
        if (t != QLatin1String("integer") && v.toDouble() < 0) return bad(QStringLiteral("negative"));
        return range(v.toDouble());
    }
    if (t == QLatin1String("number") || t == QLatin1String("percent") || t == QLatin1String("rate")) {
        if (!v.isDouble() || !std::isfinite(v.toDouble())) return bad(QStringLiteral("not a number"));
        const double x = v.toDouble();
        if (t == QLatin1String("percent") && !a.min && !a.max && (x < 0 || x > 100)) return bad(QStringLiteral("not 0-100"));
        if (t == QLatin1String("rate") && x <= 0) return bad(QStringLiteral("not above 0"));
        return range(x);
    }
    if (t == QLatin1String("bool")) return v.isBool() ? QString() : bad(QStringLiteral("not true/false"));
    if (t == QLatin1String("enum"))
        return v.isString() && a.values.contains(v.toString()) ? QString() : bad(QStringLiteral("not one of its values"));
    if (t == QLatin1String("ref")) {
        if (!v.isString()) return bad(QStringLiteral("not an id"));
        for (const auto &item : context.value(a.of).toArray())
            if (item.toObject().value(QStringLiteral("id")).toString() == v.toString()) return {};
        return bad(QStringLiteral("no such item in %1").arg(a.of));
    }
    return bad(QStringLiteral("unknown type ") + t);
}

QHash<QString, VoiceArgsDecoder> &Decoders() {
    static QHash<QString, VoiceArgsDecoder> decoders;
    return decoders;
}

}  // namespace

void SetVoiceArgsDecoder(const QString &encoding, VoiceArgsDecoder decoder) { Decoders().insert(encoding, decoder); }

VoiceAnswerRules::VoiceAnswerRules(const QJsonObject &doc) {
    interfaceVersion_ = doc.value(QStringLiteral("interface")).toInt(1);
    for (const auto &value : doc.value(QStringLiteral("capabilities")).toArray()) {
        const auto o = value.toObject();
        Capability c;
        c.name = o.value(QStringLiteral("name")).toString();
        c.kind = o.value(QStringLiteral("kind")).toString();
        if (c.kind.isEmpty() && c.name.startsWith(QLatin1String("setup."))) c.kind = QStringLiteral("setup");
        c.safety = o.value(QStringLiteral("safety")).toString();
        c.argsPending = o.value(QStringLiteral("args_pending")).toBool();
        c.argsEncoding = o.value(QStringLiteral("args_encoding")).toString();
        for (const auto &av : o.value(QStringLiteral("args")).toArray()) {
            const auto ao = av.toObject();
            Arg a;
            a.name = ao.value(QStringLiteral("name")).toString();
            a.type = ao.value(QStringLiteral("type")).toString();
            a.of = ao.value(QStringLiteral("of")).toString();
            a.required = ao.value(QStringLiteral("required")).toBool(true);
            if (ao.value(QStringLiteral("min")).isDouble()) a.min = ao.value(QStringLiteral("min")).toDouble();
            if (ao.value(QStringLiteral("max")).isDouble()) a.max = ao.value(QStringLiteral("max")).toDouble();
            for (const auto &e : ao.value(QStringLiteral("values")).toArray()) a.values.append(e.toString());
            c.args.append(a);
        }
        if (!c.name.isEmpty()) capabilities_.insert(c.name, c);
    }
}

const VoiceAnswerRules::Capability *VoiceAnswerRules::find(const QString &name) const {
    const auto it = capabilities_.constFind(name);
    return it == capabilities_.cend() ? nullptr : &it.value();
}

QString CheckVoiceSteps(const QJsonValue &value, const QJsonObject &context, const VoiceAnswerRules &rules) {
    if (!value.isArray()) return QStringLiteral("steps is not a list");
    const auto steps = value.toArray();
    if (steps.isEmpty() || steps.size() > 16) return QStringLiteral("a program has 1 to 16 steps");
    int changing = 0;
    for (qsizetype i = 0; i < steps.size(); ++i) {
        const auto at = QStringLiteral("step %1: ").arg(i + 1);
        if (!steps[i].isObject()) return at + QStringLiteral("not an object");
        const auto step = steps[i].toObject();
        const auto *c = rules.find(step.value(QStringLiteral("capability")).toString());
        if (!c) return at + QStringLiteral("no capability ") + step.value(QStringLiteral("capability")).toString();
        if (c->argsPending) return at + c->name + QStringLiteral(" cannot run from a program yet");
        const auto argsValue = step.value(QStringLiteral("args"));
        if (!argsValue.isUndefined() && !argsValue.isObject()) return at + QStringLiteral("args is not an object");
        const auto args = argsValue.toObject();
        if (!c->argsEncoding.isEmpty()) {
            if (!argsValue.isObject()) return at + c->name + QStringLiteral(": args must be one object");
            if (QJsonDocument(args).toJson(QJsonDocument::Compact).size() > 16 * 1024)
                return at + c->name + QStringLiteral(": args over 16 KiB");
            if (const auto decoder = Decoders().value(c->argsEncoding))
                if (const auto problem = decoder(c->name, args); !problem.isEmpty())
                    return at + c->name + QStringLiteral(": ") + problem;
            if (c->changes() && ++changing > 1)
                return at + QStringLiteral("a request makes at most one change besides its setup steps");
            continue;
        }
        QSet<QString> known;
        for (const auto &a : c->args) {
            known.insert(a.name);
            if (!args.contains(a.name)) {
                if (a.required) return at + c->name + QStringLiteral(": missing ") + a.name;
                continue;
            }
            if (const auto problem = CheckArg(a, args.value(a.name), context); !problem.isEmpty())
                return at + c->name + QStringLiteral(" ") + problem;
        }
        for (auto it = args.begin(); it != args.end(); ++it)
            if (!known.contains(it.key())) return at + c->name + QStringLiteral(": unknown argument ") + it.key();
        // Setup steps: their types here; where the box may go and how a window
        // is formed are the program runner's rules (today's messages).
        if (!c->setup() && c->changes() && ++changing > 1) {
            return at + QStringLiteral("a request makes at most one change besides its setup steps");
        }
    }
    return {};
}

VoiceAnswerCheck CheckVoiceAnswer(const QJsonObject &answer, const QJsonObject &request, qint64 currentRevision,
                                  const VoiceAnswerRules &rules) {
    VoiceAnswerCheck out;
    out.kind = answer.value(QStringLiteral("kind")).toString();
    const auto fail = [&](const QString &why) {
        out.ok = false;
        out.problem = why;
        return out;
    };
    if (rules.empty()) return fail(QStringLiteral("no capabilities to check against"));
    if (answer.value(QStringLiteral("interface")).toInt() != rules.interfaceVersion()) return fail(QStringLiteral("wrong interface"));
    if (answer.value(QStringLiteral("id")) != request.value(QStringLiteral("id")) ||
        answer.value(QStringLiteral("context_revision")) != request.value(QStringLiteral("context_revision")))
        return fail(QStringLiteral("the answer is for another request"));
    const auto context = request.value(QStringLiteral("context")).toObject();
    const auto stale = request.value(QStringLiteral("context_revision")).toInteger() != currentRevision;
    const auto anyChange = [&](const QJsonArray &steps) {
        for (const auto &s : steps)
            if (const auto *c = rules.find(s.toObject().value(QStringLiteral("capability")).toString()); c && c->changes())
                return true;
        return false;
    };
    if (out.kind == QLatin1String("program")) {
        if (const auto problem = CheckVoiceSteps(answer.value(QStringLiteral("steps")), context, rules); !problem.isEmpty())
            return fail(problem);
        if (stale && anyChange(answer.value(QStringLiteral("steps")).toArray()))
            return fail(QStringLiteral("the app changed since the request; nothing is run"));
    } else if (out.kind == QLatin1String("clarify")) {
        const auto options = answer.value(QStringLiteral("options"));
        if (!answer.value(QStringLiteral("question")).isString() || !answer.value(QStringLiteral("question_id")).isString())
            return fail(QStringLiteral("a clarify needs question and question_id"));
        if (!options.isArray() || options.toArray().size() > 8) return fail(QStringLiteral("a clarify has 0 to 8 options"));
        for (const auto &o : options.toArray()) {
            if (!o.toObject().value(QStringLiteral("label")).isString()) return fail(QStringLiteral("an option has no label"));
            if (const auto problem = CheckVoiceSteps(o.toObject().value(QStringLiteral("steps")), context, rules);
                !problem.isEmpty())
                return fail(QStringLiteral("option ") + o.toObject().value(QStringLiteral("label")).toString() +
                            QStringLiteral(": ") + problem);
        }
    } else if (out.kind == QLatin1String("bind")) {
        // The module asks whether readings bind to the run now (interface
        // change 3): nothing runs; the app decodes each intent strictly and
        // answers in the next request's bindings.
        const auto intents = answer.value(QStringLiteral("intents"));
        if (!intents.isArray() || intents.toArray().isEmpty() || intents.toArray().size() > 16)
            return fail(QStringLiteral("a bind asks about 1 to 16 intents"));
        for (const auto &intent : intents.toArray()) {
            if (!intent.isObject()) return fail(QStringLiteral("a bind intent is not an object"));
            if (QJsonDocument(intent.toObject()).toJson(QJsonDocument::Compact).size() > 16 * 1024)
                return fail(QStringLiteral("a bind intent over 16 KiB"));
        }
    } else if (out.kind != QLatin1String("refuse") && out.kind != QLatin1String("none")) {
        return fail(QStringLiteral("unknown kind"));
    }
    out.ok = true;
    return out;
}

}  // namespace forevertas::app
