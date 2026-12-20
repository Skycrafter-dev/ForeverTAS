#include "app/voice_understanding.h"

#include "app/local_voice_codec.h"
#include "app/voice_module_check.h"
#include "app/voice_wasm_host.h"

#include <QFile>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QJsonArray>
#include <QMutex>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace forevertas::app {

namespace {
Q_LOGGING_CATEGORY(voiceModules, "forevertas.voice.modules")

QMutex &guard()
{
    static QMutex mutex;
    return mutex;
}
VoiceUnderstanding &installed()
{
    static VoiceUnderstanding understanding;
    return understanding;
}
std::atomic<quint64> requests{0};
// Why nothing answers (no module installed, or none passed its checks); guarded by guard().
QString &offReason()
{
    static QString reason = QStringLiteral("Voice control is not ready yet. Nothing changed.");
    return reason;
}
const QString kNoModule = QStringLiteral(
    "Voice control is off: the voice module that comes with ForeverTAS failed its checks. "
    "Reinstall ForeverTAS or pick another voice version. Nothing changed.");
}  // namespace

namespace { thread_local QString answeredVoiceVersion; }
void ResetAnsweredVoiceVersion(){ answeredVoiceVersion.clear(); }
QString AnsweredVoiceVersion(){ return answeredVoiceVersion; }

void SetVoiceUnderstanding(VoiceUnderstanding understanding)
{
    QMutexLocker lock(&guard());
    installed() = std::move(understanding);
}

namespace {
QJsonObject newRequest(QJsonObject request, bool final)
{
    const quint64 n = ++requests;
    request.insert(QStringLiteral("interface"), 1);
    request.insert(QStringLiteral("id"), QStringLiteral("r-%1").arg(n));
    request.insert(QStringLiteral("context_revision"), qint64(n));
    request.insert(QStringLiteral("final"), final);
    if (!request.contains(QLatin1String("context"))) request.insert(QStringLiteral("context"), QJsonObject{});
    return request;
}

VoiceRequestObserver &observer()
{
    static VoiceRequestObserver o;
    return o;
}

QJsonObject ask(const QJsonObject &request)
{
    VoiceUnderstanding understanding;
    VoiceRequestObserver watch;
    {
        QMutexLocker lock(&guard());
        understanding = installed();
        watch = observer();
    }
    // Nothing installed = voice is off: the in-app reference never answers the shipped path.
    ResetAnsweredVoiceVersion();
    const QJsonObject answer = understanding ? understanding(request) : QJsonObject{};
    if (watch && answer.value(QLatin1String("kind")).toString() != QLatin1String("bind")) watch(request, answer);
    return answer;
}
}  // namespace

void SetVoiceRequestObserver(VoiceRequestObserver o)
{
    QMutexLocker lock(&guard());
    observer() = std::move(o);
}

QJsonObject AskVoiceUnderstanding(QJsonObject fields, bool final) { return ask(newRequest(std::move(fields), final)); }

QString VoiceUnderstandingProblem()
{
    QMutexLocker lock(&guard());
    return offReason();
}

void UseReferenceVoiceUnderstanding()
{
    SetVoiceUnderstanding([](const QJsonObject &request) { return AnswerLocalVoiceRequest(request); });
}

QJsonObject AskVoiceUnderstandingBound(QJsonObject fields, const VoiceBinder &bind, QString *error)
{
    QJsonObject request = newRequest(std::move(fields), true);
    QJsonArray bindings;
    for (int round = 0;; ++round) {
        const QJsonObject answer = ask(request);
        if (answer.value(QLatin1String("kind")).toString() != QLatin1String("bind")) {
            if (answer.isEmpty()) *error = VoiceUnderstandingProblem();
            return answer;
        }
        if (round == 4) {
            qCWarning(voiceModules) << "voice request" << request.value(QLatin1String("id")).toString()
                                    << "still asks to bind after 4 rounds: no answer";
            *error = QStringLiteral("The voice module did not settle. Nothing changed.");
            return {};
        }
        for (const QJsonValue &v : answer.value(QLatin1String("intents")).toArray()) {
            QString why;
            const auto intent = DecodeLocalIntent(v.toObject(), &why);
            if (!intent) {
                *error = QStringLiteral("The voice module asked to bind something this ForeverTAS cannot read (%1). Nothing changed.").arg(why);
                return {};
            }
            const auto bound = bind(*intent);
            bindings.append(QJsonObject{{"intent", v}, {"bound", bound ? QJsonValue(EncodeLocalIntent(*bound)) : QJsonValue()}});
        }
        request.insert(QStringLiteral("bindings"), bindings);
    }
}

namespace {
struct ChainState {
    std::mutex mutex;
    std::condition_variable loaded;
    bool ready = false;
    VoiceModuleChain chain;
};
}  // namespace

void InstallVoiceModuleChain(const QStringList &paths, const QString &appVersion, std::function<void(bool)> ready)
{
    if (paths.isEmpty()) {
        // No module passed its checks: voice is off, it never falls back to the in-app reference.
        qCWarning(voiceModules) << "no voice module passed its checks: voice control is off";
        { QMutexLocker lock(&guard()); offReason() = kNoModule; installed() = {}; }
        if (ready) ready(false);
        return;
    }
    {
        QMutexLocker lock(&guard());
        offReason() = QStringLiteral("Voice control is not ready yet. Nothing changed.");
    }
    auto state = std::make_shared<ChainState>();
    std::thread([state, paths, appVersion, ready=std::move(ready)] {
        RegisterLocalVoiceCodec();
        std::vector<VoiceModuleChain::Entry> entries;
        for (const QString &path : paths) {
            QFile f(path);
            const QByteArray wasm = f.open(QIODevice::ReadOnly) ? f.read(voice_wasm::kMaxModuleBytes + 1) : QByteArray();
            VoiceModule::LoadResult r;
            // The store ran the self-test on exactly these bytes (its verdict is per SHA-256).
            std::unique_ptr<VoiceModule> m =
                VoiceModule::load(wasm, VoiceCapabilitiesBytes(appVersion), {}, &r, /*runSelftest=*/false);
            if (!m) {
                qCWarning(voiceModules).noquote() << "voice module" << path << "not used:" << r.reason;
                continue;
            }
            qCInfo(voiceModules).noquote() << "voice module" << r.info.version << "ready, sha256" << QString::fromLatin1(r.sha256)
                                           << "init fuel" << r.selftest.initFuel;
            entries.push_back({r.info.version, std::shared_ptr<VoiceModule>(m.release())});
        }
        {
            QMutexLocker lock(&guard());
            if (entries.empty()) qCWarning(voiceModules) << "no voice module could be loaded: voice control is off";
            offReason() = entries.empty() ? kNoModule
                                          : QStringLiteral("The voice module could not answer. Nothing changed.");
        }
        const bool usable=!entries.empty();
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->chain.setEntries(std::move(entries));
            state->ready = true;
        }
        state->loaded.notify_all();
        if (ready) ready(usable);
    }).detach();
    SetVoiceUnderstanding([state](const QJsonObject &request) -> QJsonObject {
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->loaded.wait(lock, [&] { return state->ready; });
        }
        const VoiceAnswer answer = state->chain.understand(QJsonDocument(request).toJson(QJsonDocument::Compact));
        if (!answer.error.isEmpty())
            qCWarning(voiceModules).noquote() << "voice request" << request.value(QLatin1String("id")).toString()
                                              << (answer.ok() ? "answered by " + answer.module + " after:" : QStringLiteral("not answered:"))
                                              << answer.error;
        if(answer.ok()) answeredVoiceVersion=answer.module;
        return answer.ok() ? answer.response : QJsonObject{};
    });
}

std::optional<LocalVoiceDecision> UnderstandVoiceText(const LocalVoiceInput &input, QString *error, const QJsonObject &context)
{
    QJsonObject fields = LocalVoiceRequestFields(input);
    if (!context.isEmpty()) fields.insert(QStringLiteral("context"), context);
    const QJsonObject answer = AskVoiceUnderstanding(fields, true);
    if (answer.isEmpty()) {
        *error = VoiceUnderstandingProblem();
        return std::nullopt;
    }
    QString why;
    auto decision = DecodeLocalVoiceDecision(answer, &why);
    if (!decision)
        *error = QStringLiteral("The voice module answered something this ForeverTAS cannot use (%1). Nothing changed.").arg(why);
    return decision;
}

std::optional<LocalSearchPrefix> UnderstandVoicePrefix(const QString &partial)
{
    const QJsonObject answer =
        AskVoiceUnderstanding(QJsonObject{{"transcript", partial}, {"mode", "speech"}}, false);
    QString why;
    return DecodeLocalVoicePrefix(answer, &why);
}

}  // namespace forevertas::app
