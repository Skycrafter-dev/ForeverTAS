#include "app/search_worker.h"
#include "diagnostics/diagnostics_log.h"

#include "app/compact_number_format.h"
#include "app/compute_modules.h"
#include "app/rolling_throughput.h"
#include "app/search_session_store.h"
#include "mutations/input_event_formatter.h"
#include "searches/result_input_script.h"
#include "time_format.h"

#include <chrono>
#include <exception>
#include <mutex>
#include <optional>
#include <QRandomGenerator>
#include <random>
#include <utility>

namespace forevertas::app {
namespace {

QString IterationLabel(
        SearchWinnerSource source,
        const std::optional<std::uint64_t> &iterationIndex) {
    if (source == SearchWinnerSource::Baseline) {
        return QStringLiteral("Baseline");
    }
    return iterationIndex
            ? QStringLiteral("Attempt #%1")
                      .arg(FormatCompactNumber(
                              static_cast<double>(*iterationIndex + 1u)))
            : QStringLiteral("Mutation");
}

QString IterationsPerSecond(double rate) {
    return FormatCompactNumber(rate);
}

QString RoundedDuration(
        std::chrono::steady_clock::duration duration) {
    return QString::fromStdString(FormatHumanDuration(
            std::chrono::round<std::chrono::seconds>(duration)));
}

QString LastImprovementText(const SearchLiveUpdate &live) {
    if (!live.lastImprovementElapsed) {
        return QStringLiteral("none");
    }
    const auto age = live.elapsed > *live.lastImprovementElapsed
            ? live.elapsed - *live.lastImprovementElapsed
            : std::chrono::steady_clock::duration::zero();
    return RoundedDuration(age) + QStringLiteral(" ago");
}

QString FormatLive(const SearchLiveUpdate &live, const QString &heading) {
    QString text = QStringLiteral(
                   "%1: %2\n"
                   "%3\n"
                   "Improvements: %4\n"
                   "Last improvement: %5")
            .arg(heading)
            .arg(IterationLabel(live.winnerSource,
                                live.winningIterationIndex))
            .arg(QString::fromStdString(live.bestEvaluationDescription))
            .arg(FormatCompactNumber(static_cast<double>(
                    live.mutationImprovementCount)))
            .arg(LastImprovementText(live));
    if (live.approximate) {
        text += QStringLiteral("\nApproximate: %1")
                        .arg(QString::fromStdString(
                                live.approximate->description));
        if (live.approximate->driftMeters) {
            text += QStringLiteral("\nDrift: %1 mm")
                            .arg(*live.approximate->driftMeters * 1000.0,
                                 0, 'f', 3);
        }
    }
    return text;
}

SearchLiveUpdate ToLiveUpdate(const SearchResult &result) {
    return {
            result.winnerSource,
            result.winningIterationIndex,
            result.winningMutationCount,
            result.bestScore,
            result.bestEvaluationTimeMs,
            result.bestEvaluationDescription,
            result.bestState,
            result.bestInputs,
            result.iterations,
            result.evaluatorCalls,
            result.mutationImprovementCount,
            result.totalMutationCount,
            result.elapsed,
            result.lastImprovementElapsed,
            {},
            result.objectiveScores,
            result.metricValues,
            result.approximate};
}

QString FormatResult(const SearchResult &result) {
    return FormatLive(ToLiveUpdate(result), QStringLiteral("Best"));
}

SearchLiveUpdate RetainedResult(const SearchLiveUpdate &live) {
    SearchLiveUpdate result;
    result.winnerSource = live.winnerSource;
    result.winningIterationIndex = live.winningIterationIndex;
    result.winningMutationCount = live.winningMutationCount;
    result.bestScore = live.bestScore;
    result.bestEvaluationTimeMs = live.bestEvaluationTimeMs;
    result.bestEvaluationDescription = live.bestEvaluationDescription;
    result.bestState = live.bestState;
    result.bestInputs = live.bestInputs;
    result.iterations = live.iterations;
    result.evaluatorCalls = live.evaluatorCalls;
    result.mutationImprovementCount = live.mutationImprovementCount;
    result.totalMutationCount = live.totalMutationCount;
    result.elapsed = live.elapsed;
    result.lastImprovementElapsed = live.lastImprovementElapsed;
    result.objectiveScores = live.objectiveScores;
    result.metricValues = live.metricValues;
    result.approximate = live.approximate;
    return result;
}

QString FilePathFromUtf8(const std::string &path) {
    return QString::fromUtf8(
            path.data(), static_cast<qsizetype>(path.size()));
}

}  // namespace

QString SearchStageStatus(SearchProgressStage stage,
                          std::string_view backendId) {
    const bool cuda = backendId == "cuda";
    const bool multiThreadedCpu =
            backendId == "multi-threaded-cpu";
    switch (stage) {
    case SearchProgressStage::OpeningPacksDirectory:
        return QStringLiteral("Opening Packs directory...");
    case SearchProgressStage::ReadingScenario:
        return QStringLiteral("Reading scenario file...");
    case SearchProgressStage::CreatingSimulation:
        if (cuda) {
            return QStringLiteral(
                    "Initializing CUDA simulation...");
        }
        if (backendId == "optimized-cpu") {
            return QStringLiteral("Initializing optimized CPU simulation...");
        }
        return QStringLiteral("Initializing reference simulation...");
    case SearchProgressStage::LoadingScenario:
        if (cuda) {
            return QStringLiteral("Loading the map onto CUDA...");
        }
        return QStringLiteral("Loading the map into the simulation...");
    case SearchProgressStage::RestoringSimulation:
        if (cuda) {
            return QStringLiteral(
                    "Restoring the prepared CUDA simulation...");
        }
        return QStringLiteral("Restoring the prepared simulation...");
    case SearchProgressStage::ApplyingBaselineInputs:
        if (cuda) {
            return QStringLiteral(
                    "Applying baseline inputs to CUDA...");
        }
        return QStringLiteral("Applying the baseline input sequence...");
    case SearchProgressStage::PreparingSearch:
        if (cuda) {
            return QStringLiteral("Preparing CUDA search...");
        }
        if (multiThreadedCpu) {
            return QStringLiteral(
                    "Starting independent optimized CPU workers...");
        }
        return QStringLiteral("Preparing search components...");
    case SearchProgressStage::Baseline:
        return cuda
                ? QStringLiteral("Evaluating CUDA baseline...")
                : QStringLiteral("Evaluating baseline...");
    case SearchProgressStage::Calibration:
        return QStringLiteral("Calibrating CUDA throughput...");
    case SearchProgressStage::Mutations:
        if (cuda) {
            return QStringLiteral("Searching on CUDA...");
        }
        return multiThreadedCpu
                ? QStringLiteral(
                          "Searching across optimized CPU workers...")
                : QStringLiteral("Searching...");
    case SearchProgressStage::FinalSamplingSetup:
        return cuda
                ? QStringLiteral("Preparing final best-run sampling...")
                : QStringLiteral("Preparing final best-run sampling...");
    case SearchProgressStage::FinalSampling:
        return QStringLiteral("Sampling best run...");
    case SearchProgressStage::ExactRebuild:
        return QStringLiteral("Rebuilding the best on exact physics...");
    case SearchProgressStage::WaitingForGroupMachines:
        return QStringLiteral("Waiting for a computer of the group: none searches for you yet. A lent computer "
                              "joins when it runs the same ForeverTAS version as yours and isn't busy.");
    case SearchProgressStage::SearchingOnGroup:
        return QStringLiteral("Searching on the group's computers...");
    }
    return QStringLiteral("Preparing search...");
}

bool TryBeginSearchIteration(
        const std::shared_ptr<std::atomic<SearchIterationPhase>> &phase) {
    SearchIterationPhase expected = SearchIterationPhase::Pending;
    if (phase->compare_exchange_strong(
                expected,
                SearchIterationPhase::Started,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
        return true;
    }
    return expected == SearchIterationPhase::Started;
}

bool TryCancelBeforeSearchIteration(
        const std::shared_ptr<std::atomic<SearchIterationPhase>> &phase) {
    SearchIterationPhase expected = SearchIterationPhase::Pending;
    return phase->compare_exchange_strong(
            expected,
            SearchIterationPhase::Cancelled,
            std::memory_order_acq_rel,
            std::memory_order_acquire);
}

SearchWorker::SearchWorker(
        SearchRequest request,
        std::uint64_t searchId,
        std::shared_ptr<std::atomic_bool> stopRequested,
        std::shared_ptr<std::atomic_bool> cancellationRequested,
        std::shared_ptr<std::atomic<SearchIterationPhase>> iterationPhase,
        AutoRestartPolicy restartPolicy,
        std::vector<SearchDevice> devices)
    : request_(std::move(request)),
      searchId_(searchId),
      stopRequested_(std::move(stopRequested)),
      cancellationRequested_(std::move(cancellationRequested)),
      iterationPhase_(std::move(iterationPhase)),
      restartPolicy_(restartPolicy),
      devices_(std::move(devices)) {}

bool SearchWorker::adoptLatestBase() {
    if (!baseFeed_) return false;
    const TasBaseFeed::Base base = baseFeed_->current();
    if (base.revision == baseRevision_) return false;
    InputScriptParseResult parsed = ParseInputScript(base.script.toStdString());
    if (parsed.error) {
        diagnostics::Log("search %llu: the TAS's base revision %d does not parse; the last one stays",
                         static_cast<unsigned long long>(searchId_), base.revision);
        return false;
    }
    request_.baseInputCommands = std::move(parsed.commands);
    baseRevision_ = base.revision;
    baseScript_ = base.script;
    return true;
}

void SearchWorker::run() {
    emit stageChanged(QStringLiteral("Preparing search..."), true);

    SearchRunControl control;
    control.reuseLoadedSandbox = true;
    control.stopRequested = [flag = stopRequested_]() {
        return flag->load(std::memory_order_relaxed);
    };
    control.cancellationRequested = [flag = cancellationRequested_]() {
        return flag->load(std::memory_order_relaxed);
    };
    // each stage in the log, with how long the one before took (after the
    // first few, as autorestarts repeat them: only the slow ones)
    struct StageClock {
        std::mutex lock;
        std::optional<SearchProgressStage> stage;
        std::chrono::steady_clock::time_point since;
        std::uint32_t logged = 0u;
    };
    const auto stageClock = std::make_shared<StageClock>();
    control.progressChanged = [this, stageClock](const SearchProgress &progress) {
        {
            const std::lock_guard<std::mutex> hold(stageClock->lock);
            if (stageClock->stage != progress.stage) {
                const auto now = std::chrono::steady_clock::now();
                const long long previousMs = stageClock->stage
                        ? static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                  now - stageClock->since).count())
                        : 0;
                if (stageClock->logged < 32u || previousMs >= 1000) {
                    ++stageClock->logged;
                    diagnostics::Log("search %llu stage: %s (the stage before took %lld ms)",
                                     static_cast<unsigned long long>(searchId_),
                                     qUtf8Printable(SearchStageStatus(progress.stage,
                                                                      PhysicsBackendId(request_.backend))),
                                     previousMs);
                }
                stageClock->stage = progress.stage;
                stageClock->since = now;
            }
        }
        if (progress.stage == SearchProgressStage::FinalSampling) {
            const double value = progress.totalWork == 0u
                    ? 1.0
                    : static_cast<double>(progress.completedWork) /
                              static_cast<double>(progress.totalWork);
            const QString status = QStringLiteral(
                    "Sampling best run on optimized CPU: %1 of %2 ticks");
            emit progressChanged(
                    value,
                    status
                            .arg(static_cast<qulonglong>(
                                    progress.completedWork))
                            .arg(static_cast<qulonglong>(
                                    progress.totalWork)));
            return;
        }
        emit stageChanged(
                SearchStageStatus(
                        progress.stage,
                        PhysicsBackendId(request_.backend)),
                true);
    };
    control.cudaBatchSizeChanged = [this](std::uint32_t batchSize) {
        emit cudaBatchSizeChanged(batchSize);
    };
    control.deviceIterationsChanged = [this](const std::vector<std::uint64_t> &counts) {
        emit deviceIterationsChanged(QVector<qulonglong>(counts.begin(), counts.end()));
    };
    control.statisticsChanged =
            [this, throughput = RollingThroughput()](
                    const SearchStatisticsUpdate &statistics) mutable {
                emit iterationCountChanged(statistics.iterations);
                const double rate = throughput.Observe(statistics.iterations, statistics.elapsed);
                emit throughputChanged(rate);
                emit metricsChanged(
                        FormatCompactNumber(
                                static_cast<double>(statistics.iterations)),
                        IterationsPerSecond(rate),
                        RoundedDuration(statistics.elapsed));
            };
    const auto publishedTrajectoryNumber =
            std::make_shared<std::atomic_uint64_t>(0u);
    const auto currentRestart = std::make_shared<std::atomic_uint64_t>(0u);
    const auto publishImprovement =
            [this, publishedTrajectoryNumber, currentRestart](
                    const SearchLiveUpdate &live,
                    std::string_view backendId) {
                if (live.bestTimeline.empty()) {
                    return;
                }
                auto improvement = std::make_shared<SearchImprovement>();
                improvement->searchId = searchId_;
                improvement->improvementNumber =
                        publishedTrajectoryNumber->fetch_add(
                                1u, std::memory_order_relaxed) +
                        1u;
                improvement->restartNumber =
                        currentRestart->load(std::memory_order_relaxed);
                improvement->packsDirectory =
                        FilePathFromUtf8(request_.packDirectory);
                improvement->replayPath =
                        FilePathFromUtf8(request_.replayPath);
                improvement->simulationBackendId = QString::fromLatin1(
                        backendId.data(),
                        static_cast<qsizetype>(backendId.size()));
                improvement->timeline = live.bestTimeline;
                emit improvementFound(std::move(improvement));
            };
    std::optional<SearchLiveUpdate> retainedResult;
    // The base inputs' own result in the running restart (its first
    // baseline report): what History's gain is from.
    std::optional<SearchLiveUpdate> restartBase;
    // The running restart's clock (its first attempt, or its first valid run),
    // its last better run and whether its best reached the restart goal.
    const auto attemptStartedNs = std::make_shared<std::atomic<std::int64_t>>(0);
    const auto improvedNs = std::make_shared<std::atomic<std::int64_t>>(0);
    const auto goalReached = std::make_shared<std::atomic_bool>(false);
    const auto steadyNowNs = []() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    control.liveChanged = [this, &retainedResult, &restartBase, attemptStartedNs, improvedNs, goalReached, steadyNowNs,
                           latestInputsText = QString(),
                           latestSource = SearchWinnerSource::Baseline,
                           latestIteration =
                                   std::optional<std::uint64_t>{},
                           publishImprovement, currentRestart](
                                  const SearchLiveUpdate &live) mutable {
        if (!restartBase && live.winnerSource == SearchWinnerSource::Baseline) {
            restartBase.emplace();
            restartBase->bestScore = live.bestScore;
            restartBase->bestEvaluationTimeMs = live.bestEvaluationTimeMs;
            restartBase->metricValues = live.metricValues;
            restartBase->objectiveScores = live.objectiveScores;
        }
        if (!retainedResult || latestInputsText.isEmpty() ||
            latestSource != live.winnerSource ||
            latestIteration != live.winningIterationIndex) {
            if (live.winnerSource != SearchWinnerSource::Baseline) improvedNs->store(steadyNowNs());
            latestInputsText = QString::fromStdString(
                    FormatResultInputScript(live.bestInputs, request_.evaluationTarget.id,
                                            live.bestState));
            latestSource = live.winnerSource;
            latestIteration = live.winningIterationIndex;
            retainedResult = RetainedResult(live);
            retainedResult->bestTimeline = live.bestTimeline;   // the result's preview when the search is stopped
        } else {
            retainedResult->iterations = live.iterations;
            retainedResult->elapsed = live.elapsed;
        }
        publishImprovement(
                live, PhysicsBackendId(kAuxiliarySimulationBackend));
        emit bestChanged(
                FormatLive(live, QStringLiteral("Current best")),
                latestInputsText);
        const QVariantMap row = SearchSessionStore::LiveRow(
                request_, currentRestart->load(std::memory_order_relaxed), live, baseRevision_,
                restartBase ? &*restartBase : nullptr);
        if (restartPolicy_.fromFirstValid) {
            std::int64_t unset = 0;
            attemptStartedNs->compare_exchange_strong(unset, steadyNowNs());
        }
        // a run found in this restart (the base inputs reaching it would
        // restart at once, again and again)
        if (restartPolicy_.goal && live.winnerSource != SearchWinnerSource::Baseline &&
            RestartGoalReached(*restartPolicy_.goal, row))
            goalReached->store(true, std::memory_order_relaxed);
        emit liveRowChanged(row);
    };
    // A GPU search's bests get their frames later, on the CPU: the last one
    // sampled, for the result when the search is stopped.
    struct SampledBest {
        std::mutex lock;
        std::optional<SearchLiveUpdate> live;
    };
    const auto sampledBest = std::make_shared<SampledBest>();
    if (IsGpuBackend(request_.backend)) {
        control.improvementTimelineSampled =
                [publishImprovement, sampledBest](const SearchLiveUpdate &live) {
                    publishImprovement(
                            live,
                            PhysicsBackendId(kAuxiliarySimulationBackend));
                    const std::lock_guard<std::mutex> hold(sampledBest->lock);
                    sampledBest->live = live;
                };
    }

    std::optional<SearchSessionLocation> activeSession;
    std::uint64_t restartNumber = 0;
    bool cyclePersisted = false;
    try {
        if (cancellationRequested_->load(std::memory_order_relaxed)) {
            throw SearchCancelled();
        }
        emit stageChanged(QStringLiteral("Creating search history..."), true);
        SearchTags tags = tags_;
        tags.searchId = searchId_;
        activeSession = SearchSessionStore::Create(request_, tags);
        const SearchSessionLocation &session = *activeSession;
        emit sessionCreated(session.mapKey, session.directory);
        // stopped before anything was searched: nothing more to do
        if (cancellationRequested_->load(std::memory_order_relaxed) ||
            stopRequested_->load(std::memory_order_relaxed)) {
            throw SearchCancelled();
        }
        std::optional<SearchResult> result;
        // Each RunSearch call restores the original baseline and owns a fresh
        // best result; only modifier seeds may change between cycles.
        for (;;) {
            result.reset();
            retainedResult.reset();
            restartBase.reset();
            cyclePersisted = false;
            attemptStartedNs->store(0);
            improvedNs->store(0);
            goalReached->store(false);
            control.beginIteration = [phase = iterationPhase_,
                                      attemptStartedNs, steadyNowNs,
                                      fromFirstValid = restartPolicy_.fromFirstValid]() {
                if (!TryBeginSearchIteration(phase)) return false;
                std::int64_t expected = 0;
                if (!fromFirstValid)
                    attemptStartedNs->compare_exchange_strong(expected, steadyNowNs());
                return true;
            };
            control.stopRequested = [flag = stopRequested_, policy = restartPolicy_, attemptStartedNs, improvedNs,
                                     goalReached, steadyNowNs]() {
                if (flag->load(std::memory_order_relaxed)) return true;
                if (goalReached->load(std::memory_order_relaxed)) return true;
                if (!policy.duration && !policy.withoutImprovement) return false;
                const std::int64_t started = attemptStartedNs->load();
                if (started == 0) return false;
                const std::int64_t now = steadyNowNs();
                const auto passed = [now](std::int64_t since, std::chrono::seconds limit) {
                    return now - since >= std::chrono::duration_cast<std::chrono::nanoseconds>(limit).count();
                };
                if (policy.duration && passed(started, *policy.duration)) return true;
                return policy.withoutImprovement &&
                       passed(std::max(started, improvedNs->load()), *policy.withoutImprovement);
            };
            control.iterationLimit = restartPolicy_.attempts;
            if (restartNumber > 0 && restartPolicy_.randomizeSeeds) {
                std::mt19937 random(QRandomGenerator::system()->generate());
                for (OptionConfiguration &modifier : request_.modifiers) {
                    auto seed = modifier.settings.find("seed");
                    if (seed == modifier.settings.end()) continue;
                    std::uint32_t next = random();
                    if (seed->second == std::to_string(next)) ++next;
                    seed->second = std::to_string(next);
                }
            }
            if (restartNumber > 0 && adoptLatestBase()) {
                diagnostics::Log("search %llu (restart %llu): searches from the TAS's base revision %d",
                                 static_cast<unsigned long long>(searchId_),
                                 static_cast<unsigned long long>(restartNumber), baseRevision_);
            }
            emit baseRevisionChanged(baseRevision_);
            if (baseFeed_) {
                try {
                    SearchSessionStore::SaveBase(session.directory, baseRevision_, baseScript_);
                } catch (const std::exception &error) {
                    diagnostics::Log("search %llu: the base it searches from could not be saved: %s",
                                     static_cast<unsigned long long>(searchId_), error.what());
                }
            }
            if (hooks_) hooks_(control);
            currentRestart->store(restartNumber, std::memory_order_relaxed);
            if (diagnostics::LogOpen()) {
                std::string modifiers;
                for (const OptionConfiguration &modifier : request_.modifiers) {
                    modifiers += (modifiers.empty() ? "" : ", ") + modifier.id;
                }
                std::string backend(PhysicsBackendId(request_.backend));
                if (devices_.size() >= 2u) {
                    backend.clear();
                    for (const SearchDevice &device : devices_) {
                        backend += (backend.empty() ? "" : "+") + std::string(PhysicsBackendId(device.backend));
                    }
                }
                diagnostics::Log("search %llu (restart %llu): %.*s%s, %s, target %s, modifiers %s, "
                                 "horizon %u ms, batch %u%s, replay %s",
                                 static_cast<unsigned long long>(searchId_),
                                 static_cast<unsigned long long>(restartNumber),
                                 static_cast<int>(backend.size()), backend.data(),
                                 request_.approximatePhysics ? " approximate" : "",
                                 request_.searchAlgorithm.id.c_str(),
                                 request_.evaluationTarget.id.c_str(), modifiers.c_str(),
                                 static_cast<unsigned>(request_.simulationHorizonMs),
                                 static_cast<unsigned>(request_.parallelSampleCount),
                                 request_.calibrateCudaParallelSampleCount ? " (calibrated)" : "",
                                 request_.replayPath.c_str());
            }
            try {
                result.emplace(ComputeModules::Instance().RunSearch(request_, devices_, &control));
            } catch (const NoEligibleEvaluation &) {
                if (cancellationRequested_->load(std::memory_order_relaxed))
                    throw SearchCancelled();
                if (!restartPolicy_.restarts()) throw;
            }
            if (result) {
                emit stageChanged(QStringLiteral("Saving search result..."), true);
                SearchSessionStore::SaveCycle(
                        session, request_, restartNumber, *result, baseRevision_,
                        restartBase ? &*restartBase : nullptr);
                cyclePersisted = true;
                emit cycleSaved(session.mapKey, session.directory,
                                restartNumber);
            }
            if (!restartPolicy_.restarts() || stopRequested_->load(std::memory_order_relaxed)) break;
            ++restartNumber;
            // The new restart has no best yet: not the last one's.
            emit bestChanged(QString(), QString());
            emit liveRowChanged(QVariantMap());
            emit stageChanged(
                    QStringLiteral("Starting restart %1...")
                            .arg(static_cast<qulonglong>(restartNumber)),
                    true);
        }
        if (!result) {
            emit stageChanged(QStringLiteral(
                    "Search stopped: no iteration satisfied the selected evaluation target"), false);
            emit finished();
            return;
        }
        auto completion = std::make_shared<SearchCompletion>();
        completion->searchId = searchId_;
        completion->summary = FormatResult(*result);
        completion->inputsText = QString::fromStdString(
                FormatResultInputScript(result->bestInputs, request_.evaluationTarget.id,
                                        result->bestState));
        completion->packsDirectory =
                FilePathFromUtf8(request_.packDirectory);
        completion->replayPath = FilePathFromUtf8(request_.replayPath);
        const std::string_view backendId =
                PhysicsBackendId(kAuxiliarySimulationBackend);
        completion->simulationBackendId = QString::fromLatin1(
                backendId.data(), static_cast<qsizetype>(backendId.size()));
        completion->bestInputs = std::move(result->bestInputs);
        completion->bestTimeline = std::move(result->bestTimeline);
        completion->improvements = result->mutationImprovementCount;
        emit succeeded(std::move(completion));
    } catch (const SearchCancelled &) {
        // Only completed, published evaluations are durable. Never promote a
        // partially simulated candidate or trigger another final sampling run.
        if (activeSession && retainedResult && !cyclePersisted) {
            try {
                SearchSessionStore::SaveAbortedCycle(
                        *activeSession, request_, restartNumber, *retainedResult, baseRevision_,
                        restartBase ? &*restartBase : nullptr);
                emit this->cycleSaved(activeSession->mapKey, activeSession->directory,
                                      restartNumber);
            } catch (const std::exception &error) {
                emit failed(QStringLiteral("Search aborted; could not save the retained best: %1")
                                    .arg(QString::fromUtf8(error.what())));
                emit finished();
                return;
            }
        }
        if (retainedResult) {   // stopped: the best found so far is the result
            if (retainedResult->bestTimeline.empty()) {
                const std::lock_guard<std::mutex> hold(sampledBest->lock);
                if (sampledBest->live && sampledBest->live->winnerSource == retainedResult->winnerSource &&
                    sampledBest->live->winningIterationIndex == retainedResult->winningIterationIndex &&
                    sampledBest->live->mutationImprovementCount == retainedResult->mutationImprovementCount) {
                    retainedResult->bestTimeline = std::move(sampledBest->live->bestTimeline);
                }
            }
            auto completion = std::make_shared<SearchCompletion>();
            completion->searchId = searchId_;
            completion->summary = FormatLive(*retainedResult, QStringLiteral("Search stopped. Best"));
            completion->inputsText = QString::fromStdString(FormatResultInputScript(
                    retainedResult->bestInputs, request_.evaluationTarget.id, retainedResult->bestState));
            completion->packsDirectory = FilePathFromUtf8(request_.packDirectory);
            completion->replayPath = FilePathFromUtf8(request_.replayPath);
            const std::string_view backendId = PhysicsBackendId(kAuxiliarySimulationBackend);
            completion->simulationBackendId =
                    QString::fromLatin1(backendId.data(), static_cast<qsizetype>(backendId.size()));
            completion->bestInputs = std::move(retainedResult->bestInputs);
            completion->bestTimeline = std::move(retainedResult->bestTimeline);
            completion->improvements = retainedResult->mutationImprovementCount;
            emit stopped(std::move(completion));
        } else {
            emit cancelled();
        }
    } catch (const std::exception &error) {
        diagnostics::Log("search %llu failed: %s", static_cast<unsigned long long>(searchId_),
                         error.what());
        emit failed(QString::fromUtf8(error.what()));
    } catch (...) {
        diagnostics::Log("search %llu failed: unknown exception",
                         static_cast<unsigned long long>(searchId_));
        emit failed(QStringLiteral("Unexpected search failure"));
    }
    diagnostics::Log("search %llu finished", static_cast<unsigned long long>(searchId_));
    emit finished();
}

}  // namespace forevertas::app
