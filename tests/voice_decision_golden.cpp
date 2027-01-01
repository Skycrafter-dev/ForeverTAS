// forevertas-voice-decision-golden TEXTS... > golden.jsonl
// forevertas-voice-decision-golden --module FILE.wasm [--every N] [TEXTS...]
//   loads the module as the app does and requires its answer to equal this app's reference on every
//   request (texts x modes, or the module's own self-test requests when no texts are given); prints
//   the first differences and exits 1 if any.
// Records what this ForeverTAS decides for each text (the "text" of JSONL rows, or lines of other
// files), in every input mode, as voice-module requests and their reference answers. A voice module
// that claims "the same understanding" must give the same answer bytes to each request; the app
// executes answers through one path, so equal answers mean equal actions. Exit 1 if an answer
// does not decode back to exactly what was encoded (the arguments must be lossless).
#include "app/local_voice_codec.h"
#include "app/local_voice_decision.h"
#include "app/voice_module_check.h"
#include "app/voice_wasm_host.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>
#include <cstdio>
#include <map>

using namespace forevertas::app;

namespace {

struct Mode {
    const char *name;
    LocalVoiceInput input;  // text filled per row
    bool final = true;
};

std::vector<Mode> modes()
{
    LocalVoiceInput typed;
    LocalVoiceInput calibrated;
    calibrated.speech = true;
    calibrated.confidence = 0.95;
    LocalVoiceInput stable;
    stable.speech = true;
    stable.confidence = -1;
    stable.nativeFinal = true;
    stable.stable = true;
    LocalVoiceInput unstable = stable;
    unstable.stable = false;
    LocalVoiceInput preview = stable;
    preview.previewStaged = true;
    LocalVoiceInput partial;
    partial.speech = true;
    return {{"typed", typed}, {"speech-calibrated", calibrated}, {"speech-final-stable", stable},
            {"speech-final-unstable", unstable}, {"speech-final-preview", preview}, {"speech-partial", partial, false}};
}

QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }

// The answer decoded and encoded again must be the same bytes (lossless arguments).
QString roundTrip(const QJsonObject &answer, bool final)
{
    QString why;
    if (!final) {
        const auto prefix = DecodeLocalVoicePrefix(answer, &why);
        if (!why.isEmpty()) return why;
        const QJsonValue again = prefix ? QJsonValue(EncodeLocalSearchPrefix(*prefix)) : QJsonValue();
        return again == answer.value(QLatin1String("prefix")) ? QString() : QStringLiteral("prefix differs after decoding");
    }
    const auto d = DecodeLocalVoiceDecision(answer, &why);
    if (!d) return why;
    const QJsonArray steps = answer.value(QLatin1String("steps")).toArray();
    QJsonArray again;
    if (d->intent) again.append(QJsonObject{{"capability", VoiceCapabilityName(d->intent->action)}, {"args", EncodeLocalIntent(*d->intent)}});
    if (d->plan) again.append(QJsonObject{{"capability", d->plan->keepBasicStrategy ?
        QStringLiteral("search.apply_plan_if_basic_v1") : QStringLiteral("search.apply_plan")}, {"args", EncodeLocalSearchPlan(*d->plan)}});
    if (d->program)
        for (const LocalProgramStep &s : d->program->steps) again.append(EncodeLocalProgramStep(s));
    if (again != steps) return QStringLiteral("steps differ after decoding");
    return {};
}

}  // namespace

// The answer bytes compared: everything but the module's own presentation fields.
QJsonObject comparable(QJsonObject a)
{
    for (const char *k : {"module", "say", "repaired", "debug"}) a.remove(QLatin1String(k));
    return a;
}

int compareModule(const QString &path, const std::vector<QJsonObject> &requests)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { std::fprintf(stderr, "cannot read %s\n", qPrintable(path)); return 2; }
    VoiceModule::LoadResult r;
    const auto module = LoadVoiceModuleForApp(f.readAll(), QStringLiteral("0.5.0"), &r);
    if (!module) { std::fprintf(stderr, "module refused: %s\n", qPrintable(r.reason)); return 1; }
    std::vector<QJsonObject> all = requests;
    if (all.empty()) {  // the module's own self-test requests
        QFile again(path);
        again.open(QIODevice::ReadOnly);
        QString error;
        auto instance = VoiceWasmInstance::create(again.readAll(), &error);
        const VoiceWasmCall list = instance ? instance->selftest() : VoiceWasmCall{};
        for (const QJsonValue &c : QJsonDocument::fromJson(list.out).object().value(QLatin1String("cases")).toArray())
            all.push_back(c.toObject().value(QLatin1String("request")).toObject());
    }
    int same = 0, different = 0, faults = 0;
    std::int64_t maxFuel = 0;
    for (const QJsonObject &request : all) {
        const QJsonObject reference = comparable(AnswerLocalVoiceRequest(request));
        const VoiceAnswer answer = module->understand(compact(request));
        maxFuel = std::max(maxFuel, answer.fuel);
        if (!answer.ok()) {
            if (++faults <= 10) std::fprintf(stderr, "FAULT %s: %s\n", compact(request).constData(), qPrintable(answer.error));
            continue;
        }
        if (comparable(answer.response) == reference) { ++same; continue; }
        if (++different <= 10)
            std::fprintf(stderr, "DIFFERENT %s\n  app    %s\n  module %s\n", compact(request).constData(),
                         compact(reference).constData(), compact(comparable(answer.response)).constData());
    }
    std::printf("module %s %s: %zu requests, %d equal, %d different, %d faults, max fuel %lld\n", qPrintable(r.info.version),
                r.sha256.left(16).constData(), all.size(), same, different, faults, static_cast<long long>(maxFuel));
    return different || faults ? 1 : 0;
}

QJsonObject goldenRequest(const QString &text, int index, const Mode &m)
{
    LocalVoiceInput in = m.input;
    in.text = text;
    QJsonObject request = LocalVoiceRequestFields(in);
    if (!m.final) request = QJsonObject{{"transcript", in.text}, {"mode", "speech"}};
    request.insert(QStringLiteral("interface"), 1);
    request.insert(QStringLiteral("id"), QStringLiteral("g%1-%2").arg(index).arg(QLatin1String(m.name)));
    request.insert(QStringLiteral("context_revision"), index);
    request.insert(QStringLiteral("final"), m.final);
    request.insert(QStringLiteral("context"), QJsonObject{});
    return request;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    RegisterLocalVoiceCodec();
    QStringList args = app.arguments().mid(1);
    QString module;
    int every = 1;
    while (!args.isEmpty() && args.first().startsWith(QLatin1String("--"))) {
        const QString flag = args.takeFirst();
        if (flag == QLatin1String("--module") && !args.isEmpty()) module = args.takeFirst();
        else if (flag == QLatin1String("--every") && !args.isEmpty()) every = std::max(1, args.takeFirst().toInt());
        else { std::fprintf(stderr, "unknown option %s\n", qPrintable(flag)); return 2; }
    }
    QStringList texts;
    QSet<QString> seen;
    for (const QString &path : args) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) { std::fprintf(stderr, "cannot read %s\n", qPrintable(path)); return 2; }
        for (const QByteArray &line : f.readAll().split('\n')) {
            if (line.trimmed().isEmpty()) continue;
            const QString text = path.endsWith(QLatin1String(".jsonl"))
                                     ? QJsonDocument::fromJson(line).object().value(QLatin1String("text")).toString()
                                     : QString::fromUtf8(line);
            if (!text.isEmpty() && !seen.contains(text)) { seen.insert(text); texts << text; }
        }
    }
    std::sort(texts.begin(), texts.end());
    const auto all = modes();
    if (!module.isEmpty()) {
        std::vector<QJsonObject> requests;
        int row = 0;
        for (int i = 0; i < texts.size(); ++i)
            for (const Mode &m : all)
                if (row++ % every == 0) requests.push_back(goldenRequest(texts[i], i, m));
        return compareModule(module, requests);
    }
    QFile out;
    if (!out.open(stdout, QIODevice::WriteOnly)) return 2;
    int rows = 0, bad = 0;
    std::map<QString, int> kinds;
    for (int i = 0; i < texts.size(); ++i) {
        for (const Mode &m : all) {
            const QJsonObject request = goldenRequest(texts[i], i, m);
            const QJsonObject answer = AnswerLocalVoiceRequest(request);
            if (const QString why = roundTrip(answer, m.final); !why.isEmpty()) {
                ++bad;
                std::fprintf(stderr, "NOT LOSSLESS (%s) %s: %s\n", m.name, qPrintable(texts[i]), qPrintable(why));
            }
            ++kinds[QStringLiteral("%1 %2%3").arg(QLatin1String(m.name), answer.value(QLatin1String("kind")).toString(),
                                                  answer.contains(QLatin1String("status_hint"))
                                                      ? QLatin1Char('/') + answer.value(QLatin1String("status_hint")).toString()
                                                      : QString())];
            out.write(compact(QJsonObject{{"mode", QLatin1String(m.name)}, {"request", request}, {"answer", answer}}));
            out.write("\n");
            ++rows;
        }
    }
    out.flush();
    std::fprintf(stderr, "texts %lld, rows %d, not lossless %d\n", static_cast<long long>(texts.size()), rows, bad);
    for (const auto &[k, n] : kinds) std::fprintf(stderr, "  %-40s %d\n", qPrintable(k), n);
    return bad ? 1 : 0;
}
