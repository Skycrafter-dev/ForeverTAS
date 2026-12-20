#include "app/voice_module_check.h"

#include "app/action_surface.h"
#include "app/local_voice_codec.h"
#include "app/voice_answer_check.h"

#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QMutex>

#include <cstdio>

namespace forevertas::app {

QByteArray VoiceCapabilitiesBytes(const QString &appVersion)
{
    static QMutex mutex;
    static QHash<QString, QByteArray> documents;
    QMutexLocker lock(&mutex);
    auto it = documents.find(appVersion);
    if (it == documents.end())
        it = documents.insert(appVersion, QJsonDocument(CapabilitiesDocument(appVersion)).toJson(QJsonDocument::Compact));
    return *it;
}

QString CheckVoiceModuleAnswer(const QJsonObject &response, const QJsonObject &request)
{
    RegisterLocalVoiceCodec();
    const VoiceAnswerCheck check =
        CheckVoiceAnswer(response, request, request.value(QLatin1String("context_revision")).toInteger(), AppAnswerRules());
    return check.ok ? QString() : (check.problem.isEmpty() ? QStringLiteral("refused") : check.problem);
}

std::unique_ptr<VoiceModule> LoadVoiceModuleForApp(const QByteArray &wasm, const QString &appVersion,
                                                   VoiceModule::LoadResult *result)
{
    // The host checks every self-test answer with the rules of this capabilities document.
    RegisterLocalVoiceCodec();
    return VoiceModule::load(wasm, VoiceCapabilitiesBytes(appVersion), {}, result);
}

namespace {

QByteArray readAll(const QString &path, bool *ok)
{
    QFile f;
    if (path == QLatin1String("-")) *ok = f.open(stdin, QIODevice::ReadOnly);
    else {
        f.setFileName(path);
        *ok = f.open(QIODevice::ReadOnly);
    }
    return *ok ? f.readAll() : QByteArray();
}

}  // namespace

int RunVoiceModuleCheck(const QStringList &arguments, const QString &appVersion)
{
    if (arguments.isEmpty() || arguments.size() > 2) {
        std::fprintf(stderr, "usage: ForeverTAS --check-voice-module MODULE.wasm [REQUESTS.jsonl|-]\n");
        return 2;
    }
    if (const int scale = qEnvironmentVariableIntValue("FV_CHECK_FUEL_SCALE"); scale > 1) {
        voice_wasm::setFuelScaleForChecks(scale);
        std::printf("FUEL BUDGETS x%d (FV_CHECK_FUEL_SCALE, measurement only: the app never does this)\n", scale);
    }
    bool ok = false;
    const QByteArray wasm = readAll(arguments[0], &ok);
    if (!ok) { std::fprintf(stderr, "cannot read %s\n", qPrintable(arguments[0])); return 2; }
    VoiceModule::LoadResult r;
    std::unique_ptr<VoiceModule> module = LoadVoiceModuleForApp(wasm, appVersion, &r);
    const VoiceSelftestSummary &st = r.selftest;
    std::printf("ForeverTAS %s, host %s, surface %s\n", qPrintable(appVersion), qPrintable(voice_wasm::hostVersion()),
                qPrintable(SurfaceHash().left(16)));
    std::printf("module sha256 %s, %lld bytes\n", r.sha256.constData(), static_cast<long long>(wasm.size()));
    std::printf("%s %s %s: %s\n", module ? "LOADED" : "REJECTED", qPrintable(r.info.name), qPrintable(r.info.version),
                module ? "all checks passed" : qPrintable(r.reason));
    std::printf("self-test: %d cases, %d ran, %d skipped, %d passed; init fuel %lld / %lld, max case fuel %lld / %lld; %lld ms\n",
                st.cases, st.ran, st.skipped, st.passed, static_cast<long long>(st.initFuel),
                static_cast<long long>(voice_wasm::fuelBudget(voice_wasm::kFuelInit)), static_cast<long long>(st.maxFuel),
                static_cast<long long>(voice_wasm::fuelBudget(voice_wasm::kFuelUnderstand)), static_cast<long long>(st.elapsedMs));
    if (!module) return 1;
    if (arguments.size() < 2) return 0;
    const QByteArray requests = readAll(arguments[1], &ok);
    if (!ok) { std::fprintf(stderr, "cannot read %s\n", qPrintable(arguments[1])); return 2; }
    int n = 0, failed = 0;
    for (QByteArray line : requests.split('\n')) {
        line = line.trimmed();
        if (line.isEmpty()) continue;
        ++n;
        if (!line.startsWith('{'))
            line = QJsonDocument(QJsonObject{{"interface", voice_wasm::kInterface}, {"id", QStringLiteral("r-%1").arg(n)},
                                             {"context_revision", n}, {"transcript", QString::fromUtf8(line)},
                                             {"final", true}, {"mode", "typed"}, {"context", QJsonObject{}}})
                       .toJson(QJsonDocument::Compact);
        const VoiceAnswer a = module->understand(line);
        if (!a.ok()) {
            ++failed;
            std::printf("FAULT %s\tfuel %lld\t%lld us\n", qPrintable(a.error), static_cast<long long>(a.fuel),
                        static_cast<long long>(a.elapsedUs));
            continue;
        }
        const QString refused = CheckVoiceModuleAnswer(a.response, QJsonDocument::fromJson(line).object());
        if (!refused.isEmpty()) ++failed;
        std::printf("%s\t%s\tfuel %lld\t%lld us\n", QJsonDocument(a.response).toJson(QJsonDocument::Compact).constData(),
                    refused.isEmpty() ? "accepted" : qPrintable(QStringLiteral("REFUSED: ") + refused),
                    static_cast<long long>(a.fuel), static_cast<long long>(a.elapsedUs));
    }
    return failed ? 1 : 0;
}

}  // namespace forevertas::app
