#include "app/share_codes.h"
#include "app/gbx_file.h"

#include "app/app_preferences.h"
#include "app/autorestart_options.h"
#include "app/background_threads.h"
#include "app/built_in_setups.h"
#include "app/search_session_store.h"
#include "app/share_variant.h"
#include "app/tab_manager.h"
#include "conditions/anti_trigger_rules.h"
#include "diagnostics/diagnostics_log.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"
#include "searches/setting_labels.h"
#include "share/share_run.h"
#include "viewer/map_identity.h"

#include <forevervalidator/experimental/challenge_content.h>

#include <QClipboard>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMetaObject>
#include <QThreadPool>

#include <algorithm>
#include <functional>

namespace forevertas::app {
namespace {

namespace fvx = forevervalidator::experimental;

// A race time as the game's timer shows it: 0:24.53, 1:02.35.
QString RaceTime(qint64 ms) {
    const qint64 centiseconds = ms / 10;
    const qint64 minutes = centiseconds / 6000;
    const qint64 seconds = (centiseconds / 100) % 60;
    const QString fraction = QStringLiteral("%1").arg(centiseconds % 100, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2.%3").arg(minutes).arg(seconds, 2, 10, QLatin1Char('0')).arg(fraction);
}

QString Number(qint64 value) { return QLocale(QLocale::English).toString(value); }

// A TAS made from a run code: its map, and its finish time when it finishes.
QString RunName(const QString &mapName, const share::RunCode &run) {
    return run.result.finished ? QStringLiteral("%1 %2").arg(mapName, RaceTime(run.result.timeMs)) : mapName;
}

QJsonObject ReadJsonObject(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

std::uint32_t HorizonOf(const QString &text, std::uint32_t fallback) {
    bool ok = false;
    const uint value = text.trimmed().toUInt(&ok);
    return ok && value >= kSearchTickDurationMs ? value : fallback;
}

QString Plain(const std::string &text) { return QString::fromStdString(text); }

// ---- differences between two setups, as the confirmation lists them ----

QString SearchName(const std::string &id) {
    const SearchAlgorithmRegistration *const found = FindSearchAlgorithm(id);
    return found != nullptr ? Plain(found->displayName) : Plain(id);
}
QString PassName(const std::string &id) {
    const ModifierRegistration *const found = FindModifier(id);
    return found != nullptr ? Plain(found->displayName) : Plain(id);
}
QString TargetName(const std::string &id) {
    const EvaluationTargetRegistration *const found = FindEvaluationTarget(id);
    return found != nullptr ? Plain(found->displayName) : Plain(id);
}

QString ValueText(const std::string &value) {
    if (value == "true") return QStringLiteral("on");
    if (value == "false") return QStringLiteral("off");
    if (value.empty()) return QStringLiteral("(empty)");
    QString text = Plain(value);
    if (text.size() > 40) text = text.left(37) + QStringLiteral("...");
    return text;
}

void AddRow(QVariantList &rows, const QString &part, const QString &from, const QString &to) {
    rows.append(QVariantMap{{QStringLiteral("part"), part}, {QStringLiteral("from"), from}, {QStringLiteral("to"), to}});
}

// A time setting's row also carries its values in ms (fromMs, toMs; -1 when
// not set), for the window to show in the time unit chosen.
void AddTimeRow(QVariantList &rows, const QString &part, std::optional<qint64> from, qint64 to) {
    rows.append(QVariantMap{{QStringLiteral("part"), part},
                            {QStringLiteral("from"), from ? QStringLiteral("%1 ms").arg(*from) : QStringLiteral("(not set)")},
                            {QStringLiteral("to"), QStringLiteral("%1 ms").arg(to)},
                            {QStringLiteral("fromMs"), from ? *from : qint64(-1)},
                            {QStringLiteral("toMs"), to}});
}

// Settings in ms are named so: minTimeMs, maxTimeShiftMs...
std::optional<qint64> Milliseconds(const std::string &key, const std::string &value) {
    if (key.size() < 3 || key.compare(key.size() - 2, 2, "Ms") != 0) return std::nullopt;
    bool ok = false;
    const qint64 ms = QString::fromStdString(value).toLongLong(&ok);
    return ok ? std::optional<qint64>(ms) : std::nullopt;
}

// The settings of one component that the code changes (keys it leaves out
// stay as they are).
void AddSettingRows(QVariantList &rows, const QString &part, const std::string &component,
                    const OptionSettings &now, const OptionSettings &code) {
    for (const auto &[key, value] : code) {
        const auto current = now.find(key);
        const std::string before = current != now.end() ? current->second : std::string();
        if (before == value) continue;
        std::string label = SettingLabel(component, key);
        if (label.empty()) label = key;
        if (const auto to = Milliseconds(key, value); to && (before.empty() || Milliseconds(key, before))) {
            AddTimeRow(rows, part + QStringLiteral(", ") + Plain(label),
                       before.empty() ? std::nullopt : Milliseconds(key, before), *to);
            continue;
        }
        AddRow(rows, part + QStringLiteral(", ") + Plain(label), ValueText(before), ValueText(value));
    }
}

QString PassesText(const std::vector<share::SharePass> &passes) {
    QStringList names;
    for (const share::SharePass &pass : passes)
        names << PassName(pass.pass.id) + (pass.enabled ? QString() : QStringLiteral(" (off)"));
    return names.isEmpty() ? QStringLiteral("none") : names.join(QStringLiteral(", "));
}

QString ConditionsText(const std::string &script) {
    return QString::fromStdString(DescribeConditionScript(script));
}

OptionSettings SearchDefaults(const std::string &id) {
    const SearchAlgorithmRegistration *const found = FindSearchAlgorithm(id);
    return found != nullptr ? found->defaultSettings : OptionSettings{};
}
OptionSettings PassDefaults(const std::string &id) {
    const ModifierRegistration *const found = FindModifier(id);
    return found != nullptr ? found->defaultSettings : OptionSettings{};
}

// targetSettings: the tab's own settings of a target it does not use now
QVariantList Differences(const share::ShareSettings &now, const share::ShareSettings &code,
                         const std::function<OptionSettings(const std::string &)> &targetSettings) {
    QVariantList rows;
    if (code.search) {
        if (now.search->id != code.search->id)
            AddRow(rows, QStringLiteral("Search"), SearchName(now.search->id), SearchName(code.search->id));
        AddSettingRows(rows, SearchName(code.search->id), code.search->id,
                       now.search->id == code.search->id ? now.search->settings : SearchDefaults(code.search->id),
                       code.search->settings);
    }
    if (code.passes) {
        const std::vector<share::SharePass> &before = *now.passes;
        const std::vector<share::SharePass> &after = *code.passes;
        bool sameIds = before.size() == after.size();
        for (std::size_t index = 0u; sameIds && index < after.size(); ++index)
            sameIds = before[index].pass.id == after[index].pass.id;
        if (!sameIds) {
            AddRow(rows, QStringLiteral("Passes"), PassesText(before), PassesText(after));
        } else {
            for (std::size_t index = 0u; index < after.size(); ++index) {
                const QString part = QStringLiteral("Pass %1 (%2)").arg(index + 1).arg(PassName(after[index].pass.id));
                if (before[index].enabled != after[index].enabled)
                    AddRow(rows, part, before[index].enabled ? QStringLiteral("on") : QStringLiteral("off"),
                           after[index].enabled ? QStringLiteral("on") : QStringLiteral("off"));
                AddSettingRows(rows, part, after[index].pass.id, before[index].pass.settings,
                               after[index].pass.settings);
            }
        }
        if (!sameIds) {
            for (std::size_t index = 0u; index < after.size(); ++index)
                AddSettingRows(rows, QStringLiteral("Pass %1 (%2)").arg(index + 1).arg(PassName(after[index].pass.id)),
                               after[index].pass.id, PassDefaults(after[index].pass.id), after[index].pass.settings);
        }
    }
    if (code.target) {
        if (now.target->id != code.target->id)
            AddRow(rows, QStringLiteral("Target"), TargetName(now.target->id), TargetName(code.target->id));
        if (!code.targetShapeName.empty() && code.targetShapeName != now.targetShapeName)
            AddRow(rows, QStringLiteral("Target shape"),
                   now.targetShapeName.empty() ? QStringLiteral("none") : Plain(now.targetShapeName),
                   Plain(code.targetShapeName));
        AddSettingRows(rows, TargetName(code.target->id), code.target->id,
                       now.target->id == code.target->id ? now.target->settings : targetSettings(code.target->id),
                       code.target->settings);
    }
    if (code.conditionScript && *code.conditionScript != now.conditionScript.value_or(std::string()))
        AddRow(rows, QStringLiteral("Conditions"), ConditionsText(now.conditionScript.value_or(std::string())),
               ConditionsText(*code.conditionScript));
    if (code.simulationHorizonMs && code.simulationHorizonMs != now.simulationHorizonMs)
        AddTimeRow(rows, QStringLiteral("Search end"),
                   now.simulationHorizonMs ? std::optional<qint64>(*now.simulationHorizonMs) : std::nullopt,
                   *code.simulationHorizonMs);
    return rows;
}

}  // namespace

ShareCodes::ShareCodes(TabManager &tabs, QObject *parent) : QObject(parent), tabs_(tabs) {
    checkProgress_.setInterval(80);
    connect(&checkProgress_, &QTimer::timeout, this, [this] {
        if (!checkReachedMs_ || !pendingCode_ || !pendingCode_->run) return;
        const double end = std::max(1u, pendingCode_->run->result.timeMs);
        QVariantMap check = pending_.value(QStringLiteral("check")).toMap();
        check.insert(QStringLiteral("progress"), std::min(1.0, checkReachedMs_->load() / end));
        setCheck(check);
    });
}

ShareCodes::~ShareCodes() {
    requestShutdown();
}

void ShareCodes::requestShutdown() {
    closing_ = true;
    makeCancelled_->store(true);
    if (checkCancelled_) checkCancelled_->store(true);
}

QString ShareCodes::CopiedMessage(const QString &what, int characters) {
    QString message = QStringLiteral("%1 copied: %2 characters.").arg(what, Number(characters));
    if (characters > kChatMessageLimit)
        message += QStringLiteral(" That is longer than a Discord message (%1): Discord sends it as a "
                                  "message.txt file, which can be dropped on ForeverTAS.")
                           .arg(Number(kChatMessageLimit));
    return message;
}

void ShareCodes::copyText(const QString &what, const QString &text) {
    if (QClipboard *const clipboard = QGuiApplication::clipboard()) clipboard->setText(text);
    const int characters = static_cast<int>(share::ShareTextCharacterCount(text.toStdString()));
    emit copied({{QStringLiteral("what"), what},
                 {QStringLiteral("characters"), characters},
                 {QStringLiteral("overLimit"), characters > kChatMessageLimit},
                 {QStringLiteral("message"), CopiedMessage(what, characters)}});
}

// ---- run sources ----

bool ShareCodes::runSourceOfTas(const QString &tasId, RunSource *source, QString *error) const {
    const Tas *const tas = tabs_.findTas(tasId);
    if (tas == nullptr || tas->scenarioPath().isEmpty()) {
        *error = QStringLiteral("This TAS has no map yet.");
        return false;
    }
    source->scenarioPath = tas->scenarioPath();
    source->validationSeed = tas->validationSeed();
    source->inputs = tas->baseScript();
    // the search end of a tab on it (the shown one first), else its default setup's
    source->horizonMs = HorizonOf(tas->defaultSetup().value(QStringLiteral("search/simulationHorizonMs")).toString(),
                                  kDefaultSimulationHorizonMs);
    for (int index = -1; index < tabs_.count(); ++index) {
        const TabSession *const session = index < 0 ? tabs_.current() : tabs_.tabAt(index);
        if (session != nullptr && session->tas() == tas) {
            source->horizonMs = HorizonOf(session->controller()->simulationHorizonMs(), source->horizonMs);
            break;
        }
    }
    source->what = QStringLiteral("Run code of %1").arg(tas->name());
    return true;
}

bool ShareCodes::runSourceOfHistory(const QString &sessionDirectory, qint64 restart, RunSource *source,
                                    QString *error) const {
    const QJsonObject session = ReadJsonObject(sessionDirectory + QStringLiteral("/session.json"));
    const QVariantMap row = SearchSessionStore::Cycle(sessionDirectory, static_cast<std::uint64_t>(restart));
    const QString inputs = row.isEmpty() ? QString()
            : SearchSessionStore::Inputs(sessionDirectory, row.value(QStringLiteral("inputFile")).toString());
    if (session.isEmpty() || inputs.trimmed().isEmpty()) {
        *error = QStringLiteral("This History row's inputs can't be read.");
        return false;
    }
    const Tas *const tas = tabs_.findTas(session.value(QStringLiteral("tasId")).toString());
    source->scenarioPath = tas != nullptr ? tas->scenarioPath() : session.value(QStringLiteral("replayPath")).toString();
    if (session.contains(QStringLiteral("validationSeed")))
        source->validationSeed = static_cast<std::uint32_t>(session.value(QStringLiteral("validationSeed")).toInteger());
    else if (tas != nullptr)
        source->validationSeed = tas->validationSeed();
    source->inputs = inputs;
    source->horizonMs = static_cast<std::uint32_t>(session.value(QStringLiteral("horizonMs")).toInteger());
    if (source->horizonMs < kSearchTickDurationMs) source->horizonMs = kDefaultSimulationHorizonMs;
    source->what = QStringLiteral("Run code of restart %1").arg(restart);
    if (!QFileInfo(source->scenarioPath).isFile()) {
        *error = QStringLiteral("This History row's map file is gone.");
        return false;
    }
    return true;
}

bool ShareCodes::runSourceOfBest(int tabIndex, RunSource *source, QString *error) const {
    const TabSession *const session = tabs_.tabAt(tabIndex);
    if (session == nullptr || session->tas() == nullptr || session->tas()->scenarioPath().isEmpty()) {
        *error = QStringLiteral("This tab has no map yet.");
        return false;
    }
    const SearchController *const controller = session->controller();
    if (controller->bestInputsText().trimmed().isEmpty()) {
        *error = QStringLiteral("This tab's search has no best yet.");
        return false;
    }
    source->scenarioPath = session->tas()->scenarioPath();
    source->validationSeed = session->tas()->validationSeed();
    source->inputs = controller->bestInputsText();
    source->horizonMs = HorizonOf(controller->simulationHorizonMs(), kDefaultSimulationHorizonMs);
    source->what = QStringLiteral("Run code of %1's best").arg(session->name());
    return true;
}

int ShareCodes::makeRunCode(const RunSource &source, bool copy) {
    const int request = nextRequest_++;
    const QString packs = AppPreferences::Instance().packsDirectory();
    if (packs.isEmpty()) {
        const QString reason = QStringLiteral("Set the packs folder first (File > Set packs folder).");
        if (copy) emit copyFailed(reason);
        QMetaObject::invokeMethod(this, [this, request, reason] { emit runCodeReady(request, {}, reason); },
                                  Qt::QueuedConnection);
        return request;
    }
    // the run to its finish: past the search end up to its last input and
    // well after it (an hour at most)
    std::uint32_t horizon = source.horizonMs;
    if (const auto inputs = share::ShareInputsFromScript(source.inputs.toStdString()); inputs && !inputs->empty()) {
        std::int64_t last = 0;
        for (const share::ShareInput &input : *inputs) last = std::max(last, input.timeMs);
        horizon = std::max<std::uint32_t>(horizon, static_cast<std::uint32_t>(std::min<std::int64_t>(last + 30000, 3600000)));
    }
    horizon = (horizon + kSearchTickDurationMs - 1u) / kSearchTickDurationMs * kSearchTickDurationMs;
    RunSource run = source;
    run.horizonMs = horizon;
    ++making_;
    emit makingChanged();
    QPointer<ShareCodes> self(this);
    QThreadPool::globalInstance()->start([self, request, copy, packs, source = run, cancelled = makeCancelled_] {
        BackgroundThreadPoint("making a run code");
        const share::MadeRunCode made = share::MakeRunCode(
                {packs.toStdString(), source.scenarioPath.toStdString(), source.validationSeed},
                source.inputs.toStdString(), source.horizonMs, cancelled.get());
        BackgroundThreadPoint(made.canceled ? "a run code canceled" : "a run code made");
        QMetaObject::invokeMethod(self.data(), [self, request, copy, made, what = source.what] {
            if (!self) return;
            --self->making_;
            emit self->makingChanged();
            const QString text = Plain(made.text);
            const QString error = Plain(made.error);
            emit self->runCodeReady(request, text, error);
            if (!copy || made.canceled) return;
            if (!error.isEmpty()) {
                diagnostics::Log("run code: %s", qUtf8Printable(error));
                emit self->copyFailed(error);
            } else {
                self->copyText(what, text);
            }
        }, Qt::QueuedConnection);
    });
    return request;
}

int ShareCodes::copyRunCodeOfTas(const QString &tasId) {
    RunSource source;
    QString error;
    if (!runSourceOfTas(tasId, &source, &error)) {
        emit copyFailed(error);
        return -1;
    }
    return makeRunCode(source, true);
}

int ShareCodes::copyRunCodeOfHistory(const QString &sessionDirectory, qint64 restart) {
    RunSource source;
    QString error;
    if (!runSourceOfHistory(sessionDirectory, restart, &source, &error)) {
        emit copyFailed(error);
        return -1;
    }
    return makeRunCode(source, true);
}

int ShareCodes::copyRunCodeOfBest(int tabIndex) {
    RunSource source;
    QString error;
    if (!runSourceOfBest(tabIndex, &source, &error)) {
        emit copyFailed(error);
        return -1;
    }
    return makeRunCode(source, true);
}

int ShareCodes::runCodeOfTas(const QString &tasId) {
    RunSource source;
    QString error;
    return runSourceOfTas(tasId, &source, &error) ? makeRunCode(source, false) : -1;
}

int ShareCodes::runCodeOfHistory(const QString &sessionDirectory, qint64 restart) {
    RunSource source;
    QString error;
    return runSourceOfHistory(sessionDirectory, restart, &source, &error) ? makeRunCode(source, false) : -1;
}

int ShareCodes::runCodeOfBest(int tabIndex) {
    RunSource source;
    QString error;
    return runSourceOfBest(tabIndex, &source, &error) ? makeRunCode(source, false) : -1;
}

QString ShareCodes::settingsCodeOfTab(int tabIndex) const {
    const TabSession *const session = tabs_.tabAt(tabIndex);
    if (session == nullptr) return {};
    const share::ShareEncodeResult encoded = share::EncodeSettingsCode(session->controller()->shareSettings());
    return encoded.problem ? QString() : Plain(encoded.text);
}

bool ShareCodes::copySettingsCodeOfTab(int tabIndex) {
    const TabSession *const session = tabs_.tabAt(tabIndex);
    if (session == nullptr) {
        emit copyFailed(QStringLiteral("There is no such tab."));
        return false;
    }
    const share::ShareEncodeResult encoded = share::EncodeSettingsCode(session->controller()->shareSettings());
    if (encoded.problem) {
        emit copyFailed(QStringLiteral("This setup can't be put in a settings code: %1")
                                .arg(Plain(share::ShareCodeErrorMessage(encoded.problem))));
        return false;
    }
    copyText(QStringLiteral("Settings code of %1").arg(session->name()), Plain(encoded.text));
    return true;
}

// ---- pasting ----

bool ShareCodes::pasteClipboard() {
    const QClipboard *const clipboard = QGuiApplication::clipboard();
    const QString text = clipboard != nullptr ? clipboard->text() : QString();
    if (text.trimmed().isEmpty()) {
        emit pasteRefused(QStringLiteral("The clipboard has no text to paste."));
        return false;
    }
    return readText(text, QStringLiteral("clipboard"));
}

bool ShareCodes::readText(const QString &text, const QString &source) {
    return startRead(text, source, {});
}

bool ShareCodes::startRead(const QString &text, const QString &source, const QVariantMap &extra) {
    cancelPaste();
    const QString from = source == QLatin1String("clipboard") ? QStringLiteral("The clipboard")
            : source == QLatin1String("drop")                ? QStringLiteral("The dropped text")
            : source.isEmpty() ? QStringLiteral("This text") : source;
    // no code is longer than the largest file one is read from
    if (static_cast<std::size_t>(text.size()) > share::kMaximumShareFileBytes) {
        emit pasteRefused(QStringLiteral("%1 can't be used. %2")
                                  .arg(from, Plain(share::ShareCodeErrorMessage({share::ShareCodeError::TooLong, {}}))));
        return false;
    }
    const QString trimmed = text.trimmed();
    const bool looksLikeCode = trimmed.startsWith(QLatin1Char('`'))
            ? trimmed.mid(1).trimmed().startsWith(QStringLiteral("FT")) : trimmed.startsWith(QStringLiteral("FT"));
    const std::uint64_t generation = readGeneration_;
    setReading(true);
    QPointer<ShareCodes> self(this);
    QThreadPool::globalInstance()->start([self, generation, text, source, from, looksLikeCode, extra] {
        auto parsed = std::make_shared<share::ParsedShareText>();
        int characters = 0;
        try {
            const std::string utf8 = text.toStdString();
            characters = static_cast<int>(share::ShareTextCharacterCount(utf8));
            *parsed = share::ParseShareText(utf8);
        } catch (...) {
            // the codec's limits keep a decoded code small: anything else is no code
            *parsed = {};
            parsed->problem = {share::ShareCodeError::Malformed, {}};
        }
        QMetaObject::invokeMethod(self.data(), [self, generation, parsed, source, from, characters, looksLikeCode,
                                                extra] {
            if (self) self->finishRead(generation, parsed, source, from, characters, looksLikeCode, extra);
        }, Qt::QueuedConnection);
    });
    return true;
}

void ShareCodes::setReading(bool reading) {
    if (reading_ == reading) return;
    reading_ = reading;
    emit readingChanged();
}

void ShareCodes::finishRead(std::uint64_t generation, const std::shared_ptr<share::ParsedShareText> &parsed,
                            const QString &source, const QString &from, int characters, bool looksLikeCode,
                            const QVariantMap &extra) {
    // a newer read, or the paste dropped
    if (generation != readGeneration_) return;
    setReading(false);
    if (parsed->problem) {
        const QString code = source == QLatin1String("clipboard") ? QStringLiteral("The code on the clipboard")
                : source == QLatin1String("drop")                ? QStringLiteral("The dropped code")
                : source.isEmpty() ? QStringLiteral("This code") : QStringLiteral("The code in %1").arg(source);
        // what is wrong, said once: "... can't be read: "Q" at character 41 is not part of any code."
        const QString problem = parsed->problem.error == share::ShareCodeError::BadCharacter
                ? QStringLiteral("%1 can't be read: %2 is not part of any code. Copy it again.")
                          .arg(code, Plain(parsed->problem.detail))
                : QStringLiteral("%1 can't be used. %2").arg(code, Plain(share::ShareCodeErrorMessage(parsed->problem)));
        // text that is no code at all, said plainly
        emit pasteRefused(looksLikeCode || parsed->problem.error != share::ShareCodeError::NotACode
                                  ? problem
                                  : QStringLiteral("%1 holds no run code or settings code (they start with FT).")
                                            .arg(from));
        return;
    }
    pending_ = ShareTextPreview(*parsed);
    pending_.insert(QStringLiteral("source"), source);
    pending_.insert(QStringLiteral("characters"), characters);
    for (auto entry = extra.cbegin(); entry != extra.cend(); ++entry) pending_.insert(entry.key(), entry.value());
    if (parsed->kind == share::ShareCodeKind::Run) {
        pending_.insert(QStringLiteral("mapName"), PlainMapName(Plain(parsed->run.mapName)));
        pending_.insert(QStringLiteral("mapAuthor"), PlainMapName(Plain(parsed->run.mapAuthor)));
        pending_.insert(QStringLiteral("timeText"), RaceTime(parsed->run.result.timeMs));
        const bool large = parsed->run.blockCount > share::kLargeShareMapBlocks;
        pending_.insert(QStringLiteral("check"),
                        large ? QVariantMap{{QStringLiteral("state"), QStringLiteral("large")},
                                            {QStringLiteral("message"),
                                             QStringLiteral("This map has %1 blocks: checking the run builds it, "
                                                            "which takes up to a minute and a few gigabytes of "
                                                            "memory.").arg(Number(static_cast<qint64>(
                                                                    parsed->run.blockCount)))}}
                              : QVariantMap{{QStringLiteral("state"), QStringLiteral("checking")},
                                            {QStringLiteral("progress"), 0.0}});
    } else if (parsed->code.settings) {
        const share::ShareSettings &settings = *parsed->code.settings;
        if (settings.target) pending_.insert(QStringLiteral("targetId"), Plain(settings.target->id));
        // its search end, for the window to show in the time unit chosen
        if (settings.simulationHorizonMs)
            pending_.insert(QStringLiteral("horizonMs"), static_cast<qint64>(*settings.simulationHorizonMs));
        if (!settings.mapKey.empty()) {
            pending_.insert(QStringLiteral("madeOnMapKey"), Plain(settings.mapKey));
            pending_.insert(QStringLiteral("madeOnMapName"), PlainMapName(Plain(settings.mapName)));
        }
    }
    pendingCode_ = std::make_shared<const share::DecodedShareCode>(std::move(parsed->code));
    emit pendingChanged();
    emit pasted(pending_);
    if (pendingCode_->kind == share::ShareCodeKind::Run &&
        pending_.value(QStringLiteral("check")).toMap().value(QStringLiteral("state")) == QLatin1String("checking"))
        startRunCheck();
}

bool ShareCodes::checkRun() {
    if (!pendingCode_ || !pendingCode_->run ||
        pending_.value(QStringLiteral("check")).toMap().value(QStringLiteral("state")) != QLatin1String("large"))
        return false;
    setCheck({{QStringLiteral("state"), QStringLiteral("checking")}, {QStringLiteral("progress"), 0.0}});
    startRunCheck();
    return true;
}

bool ShareCodes::readFile(const QUrl &file) {
    if (!file.isLocalFile()) {
        emit pasteRefused(QStringLiteral("Only a file from this computer can be dropped here."));
        return false;
    }
    const QString path = file.toLocalFile();
    // a replay or a map opens as from File > Open, whatever its name (its
    // header says what it holds)
    switch (ReadGbxFileKind(path)) {
    case GbxFileKind::Replay:
    case GbxFileKind::Challenge:
        emit openRequested(path);
        return true;
    case GbxFileKind::Other:
        emit pasteRefused(QStringLiteral("%1 is a TrackMania file but neither a replay nor a map.")
                                  .arg(QFileInfo(path).fileName()));
        return false;
    case GbxFileKind::NotGbx:
        break;
    }
    if (const QString script = InputScriptFileMessage(path); !script.isEmpty()) {
        emit pasteRefused(script);
        return false;
    }
    const share::ShareTextFile read = share::ReadShareTextFile(path.toStdString());
    const QString name = QFileInfo(path).fileName();
    if (read.problem) {
        emit pasteRefused(QStringLiteral("%1 can't be read as a code: %2")
                                  .arg(name, Plain(share::ShareCodeErrorMessage(read.problem))));
        return false;
    }
    return readText(QString::fromStdString(read.text), name);
}

void ShareCodes::cancelPaste() {
    ++readGeneration_;
    setReading(false);
    if (checkCancelled_) checkCancelled_->store(true);
    checkCancelled_.reset();
    checkReachedMs_.reset();
    checkProgress_.stop();
    ++checkGeneration_;
    pendingCode_.reset();
    if (pending_.isEmpty()) return;
    pending_.clear();
    emit pendingChanged();
}

void ShareCodes::setCheck(const QVariantMap &check) {
    pending_.insert(QStringLiteral("check"), check);
    emit pendingChanged();
}

void ShareCodes::startRunCheck() {
    if (closing_) return;
    const QString packs = AppPreferences::Instance().packsDirectory();
    if (packs.isEmpty()) {
        setCheck({{QStringLiteral("state"), QStringLiteral("failed")},
                  {QStringLiteral("message"), QStringLiteral("Set the packs folder first (File > Set packs folder).")}});
        return;
    }
    const std::uint64_t generation = ++checkGeneration_;
    checkCancelled_ = std::make_shared<std::atomic<bool>>(false);
    checkReachedMs_ = std::make_shared<std::atomic<std::uint32_t>>(0u);
    checkProgress_.start();
    QPointer<ShareCodes> self(this);
    QThreadPool::globalInstance()->start([self, generation, packs, code = pendingCode_,
                                          cancelled = checkCancelled_, reached = checkReachedMs_] {
        BackgroundThreadPoint("checking a run code");
        const share::RunCode &run = *code->run;
        QString mapKey;
        QString mapName;
        share::RunCheckControl control;
        control.cancelled = cancelled.get();
        control.reachedMs = reached.get();
        control.loaded = [&](fvx::PhysicsSandbox &sandbox) {
            if (auto scene = sandbox.ReadScene()) mapKey = viewer::MapKey(scene.Value());
            if (auto name = sandbox.ReadMapName()) mapName = PlainMapName(QString::fromStdString(name.Value()));
        };
        const share::RunCheck check = share::CheckRun(run, packs.toStdString(), control);
        BackgroundThreadPoint(check.canceled ? "a run code's check canceled" : "a run code checked");
        QMetaObject::invokeMethod(self.data(), [self, generation, check, mapKey, mapName] {
            if (self)
                self->finishRunCheck(generation, static_cast<int>(check.status), Plain(check.message), check.canceled,
                                     mapKey, mapName);
        }, Qt::QueuedConnection);
    });
}

std::optional<std::uint32_t> ShareCodes::effectiveSeed(const QString &scenarioPath,
                                                        std::optional<std::uint32_t> seed) const {
    if (seed) return seed;
    const auto known = fileSeeds_.constFind(scenarioPath);
    if (known != fileSeeds_.cend()) return *known;
    const std::string path = scenarioPath.toStdString();
    auto bytes = ReadReplayFileUtf8(path, forevervalidator::ReplayIdentity{path});
    if (!bytes) return std::nullopt;
    auto content = fvx::ReadScenarioContent({bytes.Value().data(), bytes.Value().size()});
    if (!content) return std::nullopt;
    const std::uint32_t value = content.Value().replay ? content.Value().validationSeed : 0u;
    fileSeeds_.insert(scenarioPath, value);
    return value;
}

void ShareCodes::finishRunCheck(std::uint64_t generation, int status, const QString &message, bool canceled,
                                const QString &mapKey, const QString &mapName) {
    if (generation != checkGeneration_ || !pendingCode_ || !pendingCode_->run) return;
    checkProgress_.stop();
    checkCancelled_.reset();
    checkReachedMs_.reset();
    if (canceled) {
        setCheck({{QStringLiteral("state"), QStringLiteral("canceled")}, {QStringLiteral("message"), message}});
        return;
    }
    if (static_cast<share::RunApplyStatus>(status) != share::RunApplyStatus::Ready) {
        diagnostics::Log("run code refused: %s", qUtf8Printable(message));
        setCheck({{QStringLiteral("state"), QStringLiteral("failed")},
                  {QStringLiteral("message"),
                   message + (static_cast<share::RunApplyStatus>(status) == share::RunApplyStatus::Differs
                                      ? QStringLiteral(" It can't be opened.") : QString())}});
        return;
    }
    const std::uint32_t seed = pendingCode_->run->validationSeed;
    QVariantList tases;
    for (const Tas *tas : tabs_.library().tasesForMap(mapKey)) {
        const bool same = effectiveSeed(tas->scenarioPath(), tas->validationSeed()) == std::optional<std::uint32_t>(seed);
        tases.append(QVariantMap{{QStringLiteral("id"), tas->id()},
                                 {QStringLiteral("name"), tas->name()},
                                 {QStringLiteral("sameStart"), same}});
    }
    const TabSession *const active = tabs_.current();
    const Tas *const activeTas = active != nullptr ? active->tas() : nullptr;
    const bool activeEmpty = activeTas == nullptr || !activeTas->stored();
    pending_.insert(QStringLiteral("mapKey"), mapKey);
    pending_.insert(QStringLiteral("mapName"), mapName);
    pending_.insert(QStringLiteral("knownMap"), !tases.isEmpty());
    pending_.insert(QStringLiteral("tases"), tases);
    pending_.insert(QStringLiteral("activeTabEmpty"), activeEmpty);
    pending_.insert(QStringLiteral("activeTabSearching"), active != nullptr && active->controller()->running());
    pending_.insert(QStringLiteral("activeTasId"), activeEmpty ? QString() : activeTas->id());
    pending_.insert(QStringLiteral("activeMapKey"), activeEmpty ? QString() : activeTas->mapKey());
    pending_.insert(QStringLiteral("activeMapName"), activeEmpty ? QString() : PlainMapName(activeTas->mapName()));
    const share::RunResult &result = pendingCode_->run->result;
    setCheck({{QStringLiteral("state"), QStringLiteral("ready")},
              {QStringLiteral("progress"), 1.0},
              {QStringLiteral("message"),
               result.finished ? QStringLiteral("Replayed here: it finishes in %1, as shared.").arg(RaceTime(result.timeMs))
                               : QStringLiteral("Replayed here: it reaches the same state at %1, as shared.")
                                         .arg(RaceTime(result.timeMs))}});
}

int ShareCodes::openRun(const QString &tasChoice, bool newTab) {
    if (!pendingCode_ || !pendingCode_->run ||
        pending_.value(QStringLiteral("check")).toMap().value(QStringLiteral("state")) != QLatin1String("ready")) {
        emit pasteRefused(QStringLiteral("The run code isn't checked yet."));
        return -1;
    }
    const QString mapKey = pending_.value(QStringLiteral("mapKey")).toString();
    if (tasChoice != QLatin1String("new") && !tasChoice.isEmpty()) {
        bool same = false;
        for (const QVariant &entry : pending_.value(QStringLiteral("tases")).toList()) {
            const QVariantMap tas = entry.toMap();
            if (tas.value(QStringLiteral("id")).toString() == tasChoice) same = tas.value(QStringLiteral("sameStart")).toBool();
        }
        if (!same) {
            emit pasteRefused(QStringLiteral("That TAS starts with another validation seed: this run would not "
                                             "finish the same in it. Open it as a new TAS."));
            return -1;
        }
    }
    // held here: cancelPaste below drops the pending code
    const std::shared_ptr<const share::DecodedShareCode> code = pendingCode_;
    const share::RunCode &run = *code->run;
    const share::RebuiltMap rebuilt = share::RebuildRunMap(run, ShareMapsDirectory().toStdString());
    if (!rebuilt.error.empty()) {
        emit pasteRefused(Plain(rebuilt.error));
        return -1;
    }
    QVariantList tases;
    for (const QVariant &entry : pending_.value(QStringLiteral("tases")).toList()) tases.append(entry);
    const QString path = Plain(rebuilt.path);
    const QVariantMap plan{{QStringLiteral("path"), path},
                           {QStringLiteral("mapKey"), mapKey},
                           {QStringLiteral("mapName"), pending_.value(QStringLiteral("mapName"))},
                           {QStringLiteral("name"), RunName(pending_.value(QStringLiteral("mapName")).toString(), run)},
                           {QStringLiteral("hasInputs"), true},
                           {QStringLiteral("inputs"), Plain(share::ShareInputsToScript(run.inputs))},
                           {QStringLiteral("tases"), tases},
                           {QStringLiteral("validationSeed"), static_cast<qint64>(run.validationSeed)},
                           {QStringLiteral("kind"), QStringLiteral("code")},
                           {QStringLiteral("source"), QVariantMap{{QStringLiteral("runCode"), path}}}};
    const int index = tabs_.openPrepared(plan, tasChoice.isEmpty() ? QStringLiteral("new") : tasChoice, newTab);
    if (index < 0) return -1;
    diagnostics::Log("run code opened: %s", qUtf8Printable(path));
    const TabSession *const opened = tabs_.tabAt(index);
    const QString tasName = opened != nullptr && opened->tas() != nullptr ? opened->tas()->name() : QString();
    const QString message = tasChoice == QLatin1String("new") || tasChoice.isEmpty()
            ? QStringLiteral("Run code opened as the new TAS %1.").arg(tasName)
            : QStringLiteral("Run code opened: it is the base of %1 now.").arg(tasName);
    cancelPaste();
    emit used(message);
    return index;
}

QVariantList ShareCodes::settingsDifferences(int tabIndex) const {
    const TabSession *const session = tabs_.tabAt(tabIndex);
    if (session == nullptr || !pendingCode_ || !pendingCode_->settings) return {};
    const SearchController *const controller = session->controller();
    return Differences(controller->shareSettings(), *pendingCode_->settings, [controller](const std::string &id) {
        OptionSettings settings;
        const QVariantMap values = controller->targetSettingsFor(QString::fromStdString(id));
        for (auto entry = values.cbegin(); entry != values.cend(); ++entry)
            settings[entry.key().toStdString()] = entry.value().toString().toStdString();
        return settings;
    });
}

bool ShareCodes::applySettings(int tabIndex, bool saveToTas) {
    TabSession *const session = tabs_.tabAt(tabIndex);
    if (session == nullptr || !pendingCode_ || !pendingCode_->settings) return false;
    if (session->controller()->running()) {
        emit pasteRefused(QStringLiteral("This tab is searching: stop it first."));
        return false;
    }
    if (!session->controller()->applyShareSettings(*pendingCode_->settings)) {
        emit pasteRefused(QStringLiteral("This tab's setup can't change now."));
        return false;
    }
    bool saved = false;
    if (saveToTas && session->tas() != nullptr && session->tas()->stored()) saved = tabs_.saveSetupToTas(tabIndex);
    diagnostics::Log("settings code applied to tab %s%s", qUtf8Printable(session->name()),
                     saved ? " and saved to its TAS" : "");
    cancelPaste();
    emit used(saved ? QStringLiteral("Settings applied to this tab and saved to its TAS.")
                    : QStringLiteral("Settings applied to this tab."));
    return true;
}

// ---- built-in setups ----

QVariantList ShareCodes::builtInSetups() const {
    QVariantList list;
    for (const BuiltInSetup &setup : BuiltInSetups()) {
        const share::ShareEncodeResult encoded = share::EncodeSettingsCode(setup.settings);
        if (encoded.problem) continue;
        list.append(QVariantMap{{QStringLiteral("id"), Plain(setup.id)},
                                {QStringLiteral("name"), Plain(setup.name)},
                                {QStringLiteral("description"), Plain(setup.description)},
                                {QStringLiteral("code"), Plain(encoded.text)}});
    }
    return list;
}

bool ShareCodes::useBuiltInSetup(const QString &id) {
    for (const QVariant &entry : builtInSetups()) {
        const QVariantMap setup = entry.toMap();
        if (setup.value(QStringLiteral("id")).toString() != id) continue;
        return startRead(setup.value(QStringLiteral("code")).toString(),
                         QStringLiteral("Built-in setup: %1").arg(setup.value(QStringLiteral("name")).toString()),
                         {{QStringLiteral("builtIn"), setup.value(QStringLiteral("description"))}});
    }
    return false;
}

}  // namespace forevertas::app
