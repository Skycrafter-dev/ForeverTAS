#include "app/search_cli.h"
#include "app/search_cli_triggers.h"

#include "app/compute_modules.h"
#include "mutations/replay_input_script.h"
#include "searches/option_settings_utils.h"
#include "searches/search_runner.h"
#include "searches/result_input_script.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryFile>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <iostream>
#include <stdexcept>

#if defined(_WIN32)
#include <cstdio>
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX  // std::min / std::max below, not the windows.h macros
#endif
#include <windows.h>
#endif

namespace forevertas::app {
namespace {

constexpr qint64 kSettingsLimit = 1024 * 1024;
constexpr std::uint64_t kMaxAttempts = 1000000000;
static_assert(std::atomic<int>::is_always_lock_free);
std::atomic<int> gSignal{0};

void RecordSignal(int signal) { gSignal.store(signal, std::memory_order_relaxed); }

class SearchSignals {
public:
    SearchSignals() {
        gSignal.store(0, std::memory_order_relaxed);
        interrupt_ = std::signal(SIGINT, RecordSignal);
        terminate_ = std::signal(SIGTERM, RecordSignal);
    }
    ~SearchSignals() {
        if (interrupt_ != SIG_ERR) std::signal(SIGINT, interrupt_);
        if (terminate_ != SIG_ERR) std::signal(SIGTERM, terminate_);
    }
private:
    using Handler = void (*)(int);
    Handler interrupt_ = SIG_DFL;
    Handler terminate_ = SIG_DFL;
};

[[noreturn]] void Invalid(const QString &message) {
    throw std::invalid_argument(message.toStdString());
}

void Keys(const QJsonObject &object, const QStringList &allowed, const QString &where) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!allowed.contains(it.key())) Invalid(where + QStringLiteral(": unknown key ") + it.key());
    }
}

QJsonObject ReadSettings(const QString &path) {
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly))
        Invalid(QStringLiteral("Cannot read settings: ") + path);
    const QByteArray text = file.read(kSettingsLimit + 1);
    if (text.size() > kSettingsLimit) Invalid(QStringLiteral("Settings exceed 1 MiB."));
    QJsonParseError error{};
    const auto json = QJsonDocument::fromJson(text, &error);
    if (error.error != QJsonParseError::NoError || !json.isObject())
        Invalid(QStringLiteral("Settings need a JSON object at byte %1 (%2).")
                        .arg(error.offset).arg(error.errorString()));
    return json.object();
}

QString Text(const QJsonObject &object, const QString &key, const QString &fallback = {}) {
    if (!object.contains(key)) return fallback;
    const auto value = object.value(key);
    if (!value.isString()) Invalid(key + QStringLiteral(" must be text."));
    return value.toString();
}

bool Boolean(const QJsonObject &object, const QString &key) {
    if (!object.contains(key)) return false;
    const auto value = object.value(key);
    if (!value.isBool()) Invalid(key + QStringLiteral(" must be true or false."));
    return value.toBool();
}

std::uint64_t Number(const QJsonObject &object, const QString &key, std::uint64_t fallback,
                     std::uint64_t maximum, std::uint64_t minimum = 0u) {
    if (!object.contains(key)) return fallback;
    const double value = object.value(key).toDouble(-1.0);
    if (!std::isfinite(value) || value < static_cast<double>(minimum) ||
        value > static_cast<double>(maximum) || std::floor(value) != value)
        Invalid(key + QStringLiteral(" must be an integer from %1 to %2.").arg(minimum).arg(maximum));
    return static_cast<std::uint64_t>(value);
}

unsigned ArgumentNumber(const QCommandLineParser &parser, const QCommandLineOption &option,
                        unsigned fallback, unsigned maximum) {
    if (!parser.isSet(option)) return fallback;
    const auto input = parser.value(option);
    bool ok = false;
    const unsigned value = input.toUInt(&ok);
    if (!ok || value < 1u || value > maximum || input != QString::number(value))
        Invalid(QStringLiteral("--%1 must be an integer from 1 to %2.").arg(option.names().front()).arg(maximum));
    return value;
}

template <class Find>
OptionConfiguration Option(const QJsonValue &value, Find find, const QString &where) {
    if (!value.isObject()) Invalid(where + QStringLiteral(" must be an object."));
    const auto object = value.toObject();
    Keys(object, {QStringLiteral("id"), QStringLiteral("settings")}, where);
    const auto id = Text(object, QStringLiteral("id"));
    const auto *registration = find(id.toStdString());
    if (!registration) Invalid(where + QStringLiteral(": unknown id ") + id);
    OptionConfiguration configuration{registration->id, registration->defaultSettings};
    if (!object.contains(QStringLiteral("settings"))) return configuration;
    const auto overrides = object.value(QStringLiteral("settings"));
    if (!overrides.isObject()) Invalid(where + QStringLiteral(".settings must be an object."));
    const auto settings = overrides.toObject();
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        const auto key = it.key().toStdString();
        // Keep the existing app validators authoritative for values and
        // new types; this format is the app's plain string settings map.
        if (!it.value().isString())
            Invalid(where + QStringLiteral(".settings.") + it.key() + QStringLiteral(" must be text."));
        configuration.settings[key] = it.value().toString().toStdString();
    }
    return configuration;
}

QJsonArray Doubles(const std::vector<double> &values) {
    QJsonArray array;
    for (const double value : values) array.append(value);
    return array;
}

void Save(const QString &destination, const SearchResult &result, const SearchRequest &request,
          const QString &stopReason) {
    const QString output = QDir(destination).filePath(QStringLiteral("result.json"));
    const auto winner = result.winnerSource == SearchWinnerSource::Mutation
            ? QStringLiteral("mutation") : QStringLiteral("baseline");
    QJsonObject object{
        {QStringLiteral("schema"), 1},
        {QStringLiteral("version"), QCoreApplication::applicationVersion()},
        {QStringLiteral("backend"), QString::fromStdString(std::string(PhysicsBackendId(request.backend)))},
        {QStringLiteral("stop_reason"), stopReason},
        {QStringLiteral("attempts"), QString::number(result.iterations)},
        {QStringLiteral("winner"), winner},
        {QStringLiteral("score"), result.bestScore},
        {QStringLiteral("time_ms"), result.bestEvaluationTimeMs},
        {QStringLiteral("description"), QString::fromStdString(result.bestEvaluationDescription)},
        {QStringLiteral("metrics"), Doubles(result.metricValues)},
        {QStringLiteral("objective_scores"), Doubles(result.objectiveScores)},
        {QStringLiteral("inputs"), QString::fromStdString(FormatResultInputScript(
                result.bestInputs, request.evaluationTarget.id, result.bestState))}
    };
    if (request.validationSeed)
        object.insert(QStringLiteral("validation_seed"), static_cast<qint64>(*request.validationSeed));
    if (result.winningIterationIndex)
        object.insert(QStringLiteral("winning_iteration"), QString::number(*result.winningIterationIndex));
    // Same-directory temporary file, publish by rename with no replacement.
    // QFile explicitly refuses rename on an existing destination, including
    // a result arriving after the preflight from a concurrent invocation.
    QTemporaryFile temp(QDir(destination).filePath(QStringLiteral(".result-XXXXXX")));
    if (!temp.open()) throw std::runtime_error("Cannot create the temporary result in --out.");
    const auto data = QJsonDocument(std::move(object)).toJson();
    if (temp.write(data) != data.size() || !temp.flush())
        throw std::runtime_error("Cannot write the result in --out.");
    temp.close();
    if (!temp.rename(output))
        throw std::runtime_error("Cannot publish result.json (it may already exist; nothing was overwritten).");
    temp.setAutoRemove(false);
    std::cout << output.toStdString() << '\n';
}

}  // namespace

int RunSearchCli() {
#if defined(_WIN32)
    // The application is a GUI executable on Windows. Do not disturb
    // redirected handles, but restore console output for ordinary callers.
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::FILE *stream = nullptr;
        if (_fileno(stdout) < 0) freopen_s(&stream, "CONOUT$", "w", stdout);
        if (_fileno(stderr) < 0) freopen_s(&stream, "CONOUT$", "w", stderr);
    }
#endif
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Run a local ForeverTAS search without a window or network service."));
    parser.addHelpOption();
    const QCommandLineOption search(QStringLiteral("search"), QStringLiteral("Plain JSON settings file."), QStringLiteral("file"));
    const QCommandLineOption packs(QStringLiteral("packs"), QStringLiteral("Installed TrackMania Packs directory."), QStringLiteral("dir"));
    const QCommandLineOption replay(QStringLiteral("replay"), QStringLiteral("Replay or Challenge supplying the map."), QStringLiteral("file"));
    const QCommandLineOption out(QStringLiteral("out"), QStringLiteral("Existing output directory; result.json must not exist."), QStringLiteral("dir"));
    const QCommandLineOption threads(QStringLiteral("threads"), QStringLiteral("Exact CPU worker count."), QStringLiteral("n"));
    const QCommandLineOption time(QStringLiteral("time-limit"), QStringLiteral("Finish at the next search boundary after this many seconds."), QStringLiteral("s"));
    parser.addOptions({search, packs, replay, out, threads, time});
    const auto args = QCoreApplication::arguments();
    if (args.contains(QStringLiteral("--help")) || args.contains(QStringLiteral("-h"))) {
        std::cout << parser.helpText().toStdString();
        return 0;
    }
    if (!parser.parse(args)) {
        std::cerr << parser.errorText().toStdString() << '\n';
        return 2;
    }
    try {
        for (const auto &option : {search, packs, replay, out, threads, time}) {
            if (parser.values(option).size() > 1)
                Invalid(QStringLiteral("--%1 may only be specified once.").arg(option.names().front()));
        }
        if (!parser.positionalArguments().isEmpty() || !parser.isSet(search) || !parser.isSet(packs) ||
            !parser.isSet(replay) || !parser.isSet(out))
            Invalid(QStringLiteral("Use --search settings.json --packs DIR --replay FILE --out DIR."));
        const auto source = QFileInfo(parser.value(replay));
        const auto packsDir = QFileInfo(parser.value(packs));
        const auto destination = QFileInfo(parser.value(out));
        if (!source.isFile() || !source.isReadable()) Invalid(QStringLiteral("--replay is not a readable file."));
        if (!packsDir.isDir() || !packsDir.isReadable()) Invalid(QStringLiteral("--packs is not a readable directory."));
        if (!destination.isDir() || !destination.isWritable()) Invalid(QStringLiteral("--out is not a writable directory."));
        const auto resultPath = QFileInfo(QDir(destination.absoluteFilePath()).filePath(QStringLiteral("result.json")));
        if (resultPath.exists() || resultPath.isSymLink())
            Invalid(QStringLiteral("--out already contains result.json. Choose a new directory."));
        const auto config = ReadSettings(parser.value(search));
        Keys(config, {"schema", "backend", "attempts", "horizon_ms", "validation_seed", "algorithm", "target",
                      "modifiers", "base_inputs", "extract_replay_inputs", "condition", "condition_triggers", "gpu_batch_size",
                      "approximate", "approximate_tolerance_percent"},
             QStringLiteral("settings"));
        Number(config, QStringLiteral("schema"), 1u, 1u, 1u);
        SearchRequest request(packsDir.absoluteFilePath().toUtf8().toStdString(),
                              source.absoluteFilePath().toUtf8().toStdString());
        const auto backend = ParsePhysicsBackend(Text(config, QStringLiteral("backend"),
                                                      QStringLiteral("optimized-cpu")).toStdString());
        if (!backend) Invalid(QStringLiteral("Unknown backend; use reference, optimized-cpu, multi-threaded-cpu, cuda or hip."));
        request.backend = *backend;
        const unsigned workers = ArgumentNumber(parser, threads, 1u, kMaximumCpuWorkerCount);
        if (IsGpuBackend(request.backend)) {
            if (parser.isSet(threads)) Invalid(QStringLiteral("--threads is for CPU searches."));
            request.parallelSampleCount = static_cast<std::uint32_t>(Number(
                    config, QStringLiteral("gpu_batch_size"), kDefaultCudaParallelSampleCount, 65536u, 1u));
            // none given: as the window, the size the card runs fastest
            request.calibrateCudaParallelSampleCount = !config.contains(QStringLiteral("gpu_batch_size"));
        } else {
            if (config.contains(QStringLiteral("gpu_batch_size"))) Invalid(QStringLiteral("gpu_batch_size requires cuda or hip."));
            if (request.backend == PhysicsBackend::Reference && workers > 1u)
                Invalid(QStringLiteral("Reference search supports one thread."));
            if (request.backend == PhysicsBackend::MultiThreadedCpu && !parser.isSet(threads))
                request.parallelSampleCount = std::min(DefaultCpuWorkerCount(), 8u);
            else
                request.parallelSampleCount = workers;
            if (request.backend == PhysicsBackend::OptimizedCpu && workers > 1u) request.backend = PhysicsBackend::MultiThreadedCpu;
        }
        // (settings of an older version: approximate search is gone, the same search runs on exact physics)
        if (Boolean(config, QStringLiteral("approximate")))
            std::cerr << "note: approximate search is gone; this search runs on exact physics\n";
        request.simulationHorizonMs = static_cast<std::uint32_t>(
                Number(config, QStringLiteral("horizon_ms"), kDefaultSimulationHorizonMs, kMaximumSimulationHorizonMs, 10u));
        if (config.contains(QStringLiteral("validation_seed")))
            request.validationSeed = static_cast<std::uint32_t>(
                    Number(config, QStringLiteral("validation_seed"), 0u, UINT32_MAX));
        if (config.contains(QStringLiteral("algorithm")))
            request.searchAlgorithm = Option(config.value(QStringLiteral("algorithm")), FindSearchAlgorithm, QStringLiteral("algorithm"));
        if (config.contains(QStringLiteral("target")))
            request.evaluationTarget = Option(config.value(QStringLiteral("target")), FindEvaluationTarget, QStringLiteral("target"));
        ConditionTriggers conditionTriggers;
        if (config.contains(QStringLiteral("condition_triggers"))) {
            const auto explicitSettings = config.value(QStringLiteral("target")).toObject()
                    .value(QStringLiteral("settings")).toObject();
            if (explicitSettings.contains(QStringLiteral("triggers")))
                Invalid(QStringLiteral("Choose either condition_triggers or target.settings.triggers, not both."));
            conditionTriggers = search_cli_triggers::Parse(config.value(QStringLiteral("condition_triggers")));
            if (request.evaluationTarget.id == kScriptedTargetEvaluationId)
                request.evaluationTarget.settings["triggers"] = EncodeConditionTriggers(conditionTriggers);
        }
        if (config.contains(QStringLiteral("modifiers"))) {
            const auto passes = config.value(QStringLiteral("modifiers"));
            if (!passes.isArray() || passes.toArray().isEmpty() || passes.toArray().size() > 128)
                Invalid(QStringLiteral("modifiers must be an array of 1 to 128 passes."));
            request.modifiers.clear();
            const auto entries = passes.toArray();
            for (qsizetype i = 0; i < entries.size(); ++i)
                request.modifiers.push_back(Option(entries.at(i), FindModifier, QStringLiteral("modifiers[%1]").arg(i)));
        }
        auto inputs = Text(config, QStringLiteral("base_inputs")).toStdString();
        if (Boolean(config, QStringLiteral("extract_replay_inputs"))) {
            if (config.contains(QStringLiteral("base_inputs")))
                Invalid(QStringLiteral("Choose either base_inputs or extract_replay_inputs, not both."));
            inputs = ExtractReplayInputScript(request.packDirectory, request.replayPath);
        }
        const auto parsed = ParseInputScript(inputs);
        if (!parsed) throw std::invalid_argument(*parsed.error);
        request.baseInputCommands = parsed.commands;
        ConditionVariables variables;
        if (request.evaluationTarget.id == kPointTargetEvaluationId) {
            const auto &settings = request.evaluationTarget.settings;
            const auto x = ParseFiniteDouble(settings.at("x"));
            const auto y = ParseFiniteDouble(settings.at("y"));
            const auto z = ParseFiniteDouble(settings.at("z"));
            if (x && y && z) variables.emplace("bf_target_point", ConditionVariable{*x, *y, *z, true});
        }
        auto condition = CompileConditionScript(Text(config, QStringLiteral("condition")).toStdString(), variables, conditionTriggers);
        if (condition.error) throw std::invalid_argument(*condition.error);
        request.condition = std::move(condition.program);
        if (request.evaluationTarget.id == kTimeEvaluationId && !request.condition)
            Invalid(QStringLiteral("The time target needs a condition."));
        SearchRunControl control;
        control.iterationLimit = Number(config, QStringLiteral("attempts"), 10000u, kMaxAttempts, 1u);
        control.sampleBestTimeline = false;
        control.sampleImprovementTimelines = false;
        const auto seconds = std::chrono::seconds(ArgumentNumber(parser, time, 0u, 86400u));
        const auto start = std::chrono::steady_clock::now();
        std::atomic<bool> limitedByTime{false};
        const SearchSignals signalHandlers;
        control.cancellationRequested = [] { return gSignal.load(std::memory_order_relaxed) != 0; };
        control.stopRequested = [&] {
            if (seconds.count() == 0 || std::chrono::steady_clock::now() - start < seconds) return false;
            limitedByTime.store(true, std::memory_order_relaxed);
            return true;
        };
        const ComputeModules *const modules = IsGpuBackend(request.backend) ? &ComputeModules::Instance() : nullptr;
        if (modules != nullptr) {
            QString why = modules->UnavailableText(request.backend);
            if (!modules->Has(request.backend) && modules->LoadError(request.backend).isEmpty())
                why += QStringLiteral("\n--search does not install it: open the ForeverTAS window once on this computer, "
                                      "with an internet connection.");
            if (!why.isEmpty()) throw std::runtime_error(why.toStdString());
        }
        const auto result = modules != nullptr
                ? modules->RunSearch(request, &control) : RunSearch(request, &control);
        if (gSignal.load(std::memory_order_relaxed) != 0) throw SearchCancelled();
        const QString stopReason = limitedByTime.load(std::memory_order_relaxed)
                ? QStringLiteral("time-limit")
                : result.iterations >= *control.iterationLimit ? QStringLiteral("attempt-limit")
                                                              : QStringLiteral("completed");
        Save(destination.absoluteFilePath(), result, request, stopReason);
        return 0;
    } catch (const SearchCancelled &) {
        std::cerr << "Search cancelled; no result was written.\n";
        return gSignal.load(std::memory_order_relaxed) == SIGTERM ? 143 : 130;
    } catch (const NoEligibleEvaluation &error) {
        std::cerr << error.what() << '\n';
        return 3;
    } catch (const std::invalid_argument &error) {
        std::cerr << error.what() << '\n';
        return 2;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

}  // namespace forevertas::app
