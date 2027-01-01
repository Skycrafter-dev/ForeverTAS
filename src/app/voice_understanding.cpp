#include "app/voice_understanding.h"

#include "app/background_threads.h"
#include "app/local_voice_codec.h"
#include "app/voice_module_check.h"
#include "app/voice_wasm_host.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QJsonArray>
#include <QMutex>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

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
// Counts what was installed (guarded by guard()): a chain that finishes loading after something newer was
// installed is dropped.
quint64 &installation()
{
    static quint64 n = 0;
    return n;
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
    // (the previous one is destroyed after the lock: it may own whole modules)
    QMutexLocker lock(&guard());
    ++installation();
    installed().swap(understanding);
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

VoiceUnderstanding answersFrom(std::shared_ptr<ChainState> state)
{
    return [state = std::move(state)](const QJsonObject &request) -> QJsonObject {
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
        // A finished request that is too much for every module: told to the user like a module's own refusal
        // (a card's reply keeps the card). A live partial just has no preview.
        if (answer.tooMuch() && request.value(QLatin1String("final")).toBool()) {
            const bool reply = request.value(QLatin1String("pending")).isObject();
            return QJsonObject{{"kind", "refuse"}, {"status_hint", reply ? "unrelated" : "blocked"}, {"restore_preview", true},
                               {"reason", answer.status == VoiceWasmCall::Status::Fuel
                                    ? QCoreApplication::translate("forevertas::app::LocalControl",
                                          "That request was too complex. Please say it in shorter steps. Nothing changed.")
                                    : QCoreApplication::translate("forevertas::app::LocalControl",
                                          "That was too much at once. Please say it in shorter steps. Nothing changed.")}};
        }
        return answer.ok() ? answer.response : QJsonObject{};
    };
}
}  // namespace

void InstallVoiceModuleChain(const QList<VoiceModuleFile> &files, const QString &appVersion, std::function<void(bool)> ready)
{
    if (files.isEmpty()) {
        // No module passed its checks: voice is off, it never falls back to the in-app reference.
        qCWarning(voiceModules) << "no voice module passed its checks: voice control is off";
        VoiceUnderstanding before;
        { QMutexLocker lock(&guard()); ++installation(); offReason() = kNoModule; installed().swap(before); }
        if (ready) ready(false);
        return;
    }
    auto state = std::make_shared<ChainState>();
    quint64 mine = 0;
    {
        // The window asks on its own thread: it must not wait for modules to load while others can answer.
        QMutexLocker lock(&guard());
        mine = ++installation();
        if (!installed()) {
            offReason() = QStringLiteral("Voice control is not ready yet. Nothing changed.");
            installed() = answersFrom(state);
        }
    }
    QThread *const loader = NewBackgroundThread("loading the voice module", [state, files, appVersion, mine, ready=std::move(ready)] {
        RegisterLocalVoiceCodec();
        std::vector<VoiceModuleChain::Entry> entries;
        for (const VoiceModuleFile &file : files) {
            const QString &path = file.path;
            QFile f(path);
            if (QThread::currentThread()->isInterruptionRequested()) break;   // (the app closes)
            const QByteArray wasm = f.open(QIODevice::ReadOnly) ? f.read(voice_wasm::kMaxModuleBytes + 1) : QByteArray();
            if (QString::fromLatin1(sha256Hex(wasm)).compare(file.sha256, Qt::CaseInsensitive) != 0) {
                qCWarning(voiceModules).noquote() << "voice module" << path << "not used: the file is missing or changed";
                continue;
            }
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
        const bool usable=!entries.empty();
        if (!usable) qCWarning(voiceModules) << "no voice module could be loaded: voice control is off";
        state->chain.setEntries(std::move(entries));
        VoiceUnderstanding before = answersFrom(state);  // destroyed after the lock, with the modules it owned
        {
            QMutexLocker lock(&guard());
            if (mine == installation()) {
                offReason() = usable ? QStringLiteral("The voice module could not answer. Nothing changed.") : kNoModule;
                installed().swap(before);
            }
        }
        {
            std::lock_guard<std::mutex> lock(state->mutex);  // (after the reason above: who waited reads it)
            state->ready = true;
        }
        state->loaded.notify_all();
        if (ready) ready(usable);
    });
    loader->start();
}

QString VoiceTextTooLong()
{
    return QCoreApplication::translate("forevertas::app::LocalControl", "Command too long (at most %1 characters). Nothing ran.")
        .arg(kMaxVoiceText);
}

std::optional<LocalVoiceDecision> UnderstandVoiceText(const LocalVoiceInput &input, QString *error, const QJsonObject &context,
                                                     const QJsonArray &alternatives)
{
    if (input.text.size() > kMaxVoiceText) {
        *error = VoiceTextTooLong();
        return std::nullopt;
    }
    QJsonObject fields = LocalVoiceRequestFields(input);
    if (!context.isEmpty()) fields.insert(QStringLiteral("context"), context);
    if (!alternatives.isEmpty()) fields.insert(QStringLiteral("alternatives"), alternatives);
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
    if (partial.size() > kMaxVoiceText) return std::nullopt;
    const QJsonObject answer =
        AskVoiceUnderstanding(QJsonObject{{"transcript", partial}, {"mode", "speech"}}, false);
    QString why;
    return DecodeLocalVoicePrefix(answer, &why);
}

}  // namespace forevertas::app
