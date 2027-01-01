// Several tabs searching at once share this computer equally (docs/TABS.md).
//
//   forevertas-compute-shares-tests                      the share rules alone
//   forevertas-compute-shares-tests PACKS REPLAY cpu|cuda two tabs measured
//   forevertas-compute-shares-tests PACKS REPLAY restarts a restart limited in
//                                   attempts beside another tab's search
//
// Measured: one tab searching alone, then two tabs on the same TAS with the
// same setup searching at once; each tab's attempts per second over the same
// seconds. They must be within 15% of each other.
#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/compute_shares.h"
#include "app/restart_timeline_sample.h"
#include "app/tab_manager.h"
#include "app/tas_library.h"
#include "diagnostics/diagnostics_log.h"
#include "mutations/input_event_formatter.h"
#include "mutations/replay_input_script.h"
#include "searches/algorithm_registry.h"
#include "forevervalidator/validation.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>

using namespace forevertas;
using namespace forevertas::app;

namespace {

int failures = 0;

void Check(bool ok, const std::string &what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

void TestRestartTimelineOwnership() {
    RestartTimelineSample cache;
    const SearchBaseGeneration first{0, 3}, second{1, 4};
    SearchLiveUpdate a, b;
    a.bestTimeline.resize(1); a.bestTimeline.front().positionX = 12.5f;
    b.bestTimeline.resize(1); b.bestTimeline.front().positionX = 93.5f;
    // Both are baseline winners: all of their old cache identity fields coincide.
    cache.begin(first); cache.remember(first, a); cache.begin(second);
    SearchLiveUpdate stopped;
    Check(!cache.restore(second, stopped) && stopped.bestTimeline.empty(),
          "restart with identical counters cannot adopt preceding restart frames");
    Check(!cache.remember(first, a) && !cache.restore(second, stopped),
          "late GPU callback cannot repopulate current preview cache");
    Check(cache.remember(second, b) && !cache.remember(first, a) &&
          !cache.restore({1, 3}, stopped) && cache.restore(second, stopped) &&
          stopped.bestTimeline.size() == 1 && stopped.bestTimeline[0].positionX == 93.5f,
          "only frames from the exact restart and Base revision restore");
}

void Spin(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

bool WaitFor(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) return false;
        Spin(20);
    }
    return true;
}

// Threads that each run "attempts" of a fixed cost while their turn holds:
// what each participant got, in attempts, and in threads granted over time
// (thread-seconds). Attempts also depend on how busy the computer is; the
// threads granted are the shares themselves.
struct CpuRun {
    std::vector<std::uint64_t> attempts;
    std::vector<double> threadSeconds;
};

CpuRun RunCpuThreads(ComputeShares &shares, const std::vector<std::uint32_t> &threads,
                     std::chrono::milliseconds duration) {
    std::vector<std::shared_ptr<ComputeShares::Participant>> participants;
    std::vector<SearchRunControl> controls(threads.size());
    for (std::size_t index = 0; index < threads.size(); ++index) {
        participants.push_back(shares.join(index + 1, threads[index], {}));
        ComputeShares::Install(participants.back(), controls[index]);
    }
    std::vector<std::atomic<std::uint64_t>> attempts(threads.size());
    std::atomic_bool stop{false};
    std::vector<std::thread> workers;
    for (std::size_t index = 0; index < threads.size(); ++index) {
        for (std::uint32_t worker = 0; worker < threads[index]; ++worker) {
            workers.emplace_back([&, index, worker] {
                while (!stop.load()) {
                    if (!controls[index].cpuTurn(worker, std::chrono::milliseconds(20))) continue;
                    // an attempt: a little work
                    const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(200);
                    while (std::chrono::steady_clock::now() < until) {
                    }
                    ++attempts[index];
                }
            });
        }
    }
    CpuRun result;
    result.threadSeconds.assign(threads.size(), 0.0);
    const auto start = std::chrono::steady_clock::now();
    auto last = start;
    while (last - start < duration) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - last).count();
        const auto granted = shares.allowances(ComputeShares::Resource::Cpu);
        for (std::size_t index = 0; index < threads.size(); ++index) {
            const auto found = granted.find(index + 1);
            if (found != granted.end()) result.threadSeconds[index] += found->second * elapsed;
        }
        last = now;
    }
    stop.store(true);
    for (std::thread &worker : workers) worker.join();
    for (const auto &count : attempts) result.attempts.push_back(count.load());
    return result;
}

void TestShareRules() {
    ComputeShares shares;
    shares.setCpuCapacity(6);
    {
        const auto alone = shares.join(1, 6u, {});
        Check(shares.allowances(ComputeShares::Resource::Cpu).at(1) == 6, "a search alone has every thread");
        const auto other = shares.join(2, 6u, {});
        const auto split = shares.allowances(ComputeShares::Resource::Cpu);
        Check(split.at(1) == 3 && split.at(2) == 3, "two searches: three threads each");
        const auto small = shares.join(3, 1u, {});
        const auto three = shares.allowances(ComputeShares::Resource::Cpu);
        Check(three.at(3) == 1 && three.at(1) + three.at(2) == 5 && std::max(three.at(1), three.at(2)) == 3,
              "a search with one thread leaves the rest to the others");
    }
    Check(shares.allowances(ComputeShares::Resource::Cpu).empty(), "searches that end leave");

    // 5 threads, 2 searches: the odd thread goes round, the attempts even out
    shares.setCpuCapacity(5);
    if (std::thread::hardware_concurrency() >= 5u) {
        const CpuRun run = RunCpuThreads(shares, {5u, 5u}, std::chrono::milliseconds(1500));
        const auto &attempts = run.attempts;
        const double ratio = static_cast<double>(std::min(attempts[0], attempts[1])) /
                static_cast<double>(std::max<std::uint64_t>(1u, std::max(attempts[0], attempts[1])));
        const double granted = std::min(run.threadSeconds[0], run.threadSeconds[1]) /
                std::max(1e-9, std::max(run.threadSeconds[0], run.threadSeconds[1]));
        std::printf("odd thread: %llu and %llu attempts (ratio %.3f), %.2f and %.2f thread-seconds (ratio %.3f)\n",
                    static_cast<unsigned long long>(attempts[0]), static_cast<unsigned long long>(attempts[1]),
                    ratio, run.threadSeconds[0], run.threadSeconds[1], granted);
        Check(granted > 0.95, "5 threads for 2 searches: the same threads over time");
        // the attempts follow, give or take what else the computer runs
        Check(ratio > 0.6, "5 threads for 2 searches: attempts close to each other");
    }

    // a device: batches take turns, the least served first
    {
        const auto first = shares.join(11, 0u, {ComputeShares::Resource::Cuda});
        const auto second = shares.join(12, 0u, {ComputeShares::Resource::Cuda});
        SearchRunControl a, b;
        ComputeShares::Install(first, a);
        ComputeShares::Install(second, b);
        std::atomic_bool stop{false};
        std::atomic<int> holders{0};
        std::atomic_bool overlapped{false};
        std::atomic<std::uint64_t> batches[2]{{0u}, {0u}};
        // Each thread writes its own counter, read only after both joins.
        using Clock = std::chrono::steady_clock;
        Clock::duration occupied[2]{};
        // The first's batches take 4 ms, the second's 1 ms: the same time each.
        const auto run = [&](SearchRunControl &control, int index, int batchMs) {
            while (!stop.load()) {
                if (!control.deviceTurn(forevervalidator::SimulationBackend::Cuda, std::chrono::milliseconds(20)))
                    continue;
                if (++holders > 1) overlapped = true;
                // Windows can round sleep_for(1 ms) and sleep_for(4 ms)
                // to the very same 15.6 ms tick. Use distinct workloads,
                // and compare time actually held, as the scheduler does.
                const auto started = Clock::now();
                const auto until = started + std::chrono::milliseconds(batchMs);
                while (Clock::now() < until) std::this_thread::yield();
                occupied[index] += Clock::now() - started;
                --holders;
                control.deviceTurnDone(forevervalidator::SimulationBackend::Cuda);
                ++batches[index];
            }
        };
        std::thread one(run, std::ref(a), 0, 4);
        std::thread two(run, std::ref(b), 1, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        stop.store(true);
        one.join();
        two.join();
        const double timeA = std::chrono::duration<double>(occupied[0]).count();
        const double timeB = std::chrono::duration<double>(occupied[1]).count();
        Check(batches[1].load() > batches[0].load(), "the shorter batches get more turns");
        std::printf("device: %llu batches of 4 ms, %llu of 1 ms (time ratio %.3f)\n",
                    static_cast<unsigned long long>(batches[0].load()),
                    static_cast<unsigned long long>(batches[1].load()), std::min(timeA, timeB) / std::max(timeA, timeB));
        Check(!overlapped.load(), "one batch on the device at a time");
        Check(std::min(timeA, timeB) / std::max(timeA, timeB) > 0.8,
              "a device: the same time each, whatever the batch sizes");
    }
}

// 16 threads, a search on all of them and one on a single thread: each of
// the first's threads runs its own candidates (its share of an attempt
// limit), so every one of them must get turns while the other searches, and
// a restart limited in attempts (each thread its share) must end.
void TestEveryThreadRuns() {
    ComputeShares shares;
    shares.setCpuCapacity(16);
    const auto wide = shares.join(21, 16u, {});
    const auto single = shares.join(22, 1u, {});
    SearchRunControl wideControl, singleControl;
    ComputeShares::Install(wide, wideControl);
    ComputeShares::Install(single, singleControl);
    Check(shares.allowances(ComputeShares::Resource::Cpu).at(21) == 15, "16 threads, a search of one: 15 for the other");
    constexpr std::uint64_t kShare = 40u;   // each thread's share of a restart's attempts
    std::atomic_bool stop{false};
    std::atomic<std::uint64_t> singleTurns{0u};
    std::vector<std::atomic<std::uint64_t>> turns(16);
    std::thread other([&] {
        while (!stop.load()) {
            if (!singleControl.cpuTurn(0u, std::chrono::milliseconds(20))) continue;
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            ++singleTurns;
        }
    });
    const auto started = std::chrono::steady_clock::now();
    const auto deadline = started + std::chrono::seconds(10);
    std::vector<std::thread> workers;
    for (std::uint32_t worker = 0; worker < 16u; ++worker) {
        workers.emplace_back([&, worker] {
            while (turns[worker].load() < kShare && std::chrono::steady_clock::now() < deadline) {
                if (!wideControl.cpuTurn(worker, std::chrono::milliseconds(20))) continue;
                std::this_thread::sleep_for(std::chrono::microseconds(500));
                ++turns[worker];
            }
        });
    }
    for (std::thread &worker : workers) worker.join();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    stop.store(true);
    other.join();
    std::uint64_t least = kShare;
    std::uint32_t leastWorker = 0u;
    for (std::uint32_t worker = 0; worker < 16u; ++worker) {
        if (turns[worker].load() < least) {
            least = turns[worker].load();
            leastWorker = worker;
        }
    }
    std::printf("16 threads shared with a search of one: the restart of %llu attempts a thread took %.2f s; fewest "
                "turns %llu (thread %u); the other search %llu turns\n",
                static_cast<unsigned long long>(kShare), seconds, static_cast<unsigned long long>(least), leastWorker,
                static_cast<unsigned long long>(singleTurns.load()));
    Check(least == kShare, "every thread of a search gets turns while another searches");
    Check(seconds < 5.0, "a restart limited in attempts ends while another search runs");
    Check(singleTurns.load() > 0u, "the other search runs meanwhile");
}

// Each tab's attempts per second over the same seconds.
std::vector<double> Rates(const std::vector<SearchController *> &searches, int seconds) {
    std::vector<double> before;
    for (const SearchController *search : searches) before.push_back(search->attemptCount());
    QElapsedTimer clock;
    clock.start();
    Spin(seconds * 1000);
    const double elapsed = static_cast<double>(clock.elapsed()) / 1000.0;
    std::vector<double> rates;
    for (std::size_t index = 0; index < searches.size(); ++index)
        rates.push_back((searches[index]->attemptCount() - before[index]) / elapsed);
    return rates;
}

bool Searching(const std::vector<SearchController *> &searches) {
    return std::all_of(searches.begin(), searches.end(), [](const SearchController *search) {
        return search->running() && search->attemptCount() > 0.0;
    });
}

// Alone: a tab's attempts per second by itself, and the names on the device rows
// once another tab searches too. Together: both tabs' attempts per second.
enum class MeasuredPart { All, Alone, Together };

void Measure(const QString &packs, const QString &replay, const QString &backend, MeasuredPart part) {
    AppPreferences &preferences = AppPreferences::Instance();
    preferences.setPacksDirectory(packs);
    preferences.setCudaCalibrationEnabled(false);
    preferences.setCudaParallelSampleCount(QStringLiteral("2048"));
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &value) { plan = value; });
    tabs.prepareOpen(replay);
    if (!WaitFor([&] { return !plan.isEmpty(); }, 30000)) {
        Check(false, "the replay did not open");
        return;
    }
    tabs.openPrepared(plan, QStringLiteral("new"), false);
    SearchController *const first = tabs.current()->controller();
    first->setSimulationBackendId(backend == QLatin1String("cuda") ? QStringLiteral("cuda")
                                                                   : QStringLiteral("multi-threaded-cpu"));
    first->setAutoRestartAttemptsEnabled(false);
    // short runs: batches of a fraction of a second, many turns in the
    // seconds measured
    first->setSimulationHorizonMs(QStringLiteral("2000"));
    first->setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("horizon"));
    for (int pass = 0; pass < first->modifierPasses().size(); ++pass)
        first->setModifierPassSetting(pass, QStringLiteral("maxTimeMode"), QStringLiteral("horizon"));
    if (!first->canStart()) {
        Check(false, "cannot search: " + first->validationMessage().toStdString());
        return;
    }
    double alone = 0.0;
    if (part != MeasuredPart::Together) {
        std::printf("%s: one tab searching...\n", qPrintable(backend));
        std::fflush(stdout);
        first->startSearch();
        WaitFor([&] { return Searching({first}); }, 30000);
        Spin(1500);
        alone = Rates({first}, 5).front();
        first->stopSearch();
        if (!WaitFor([&] { return !first->running(); }, 20000)) {
            Check(false, "the search did not stop");
            return;
        }
        std::printf("%s: alone %.0f attempts/s\n", qPrintable(backend), alone);
    }
    // two tabs on the TAS, the same setup
    std::printf("%s: two tabs searching...\n", qPrintable(backend));
    std::fflush(stdout);
    const int other = tabs.duplicateTab(tabs.currentIndex());
    SearchController *const second = tabs.tabAt(other)->controller();
    first->startSearch();
    second->startSearch();
    if (!WaitFor([&] { return Searching({first, second}); }, 30000)) {
        Check(false, "the two tabs did not both search");
        return;
    }
    Spin(1500);
    // each tab's row of the device says the other tab searches on it too
    const QString device = backend == QLatin1String("cuda") ? QStringLiteral("cuda") : QStringLiteral("cpu");
    const auto sharedWith = [&device](const SearchController *controller) {
        for (const QVariant &row : controller->searchDevices())
            if (row.toMap().value(QStringLiteral("id")).toString() == device)
                return row.toMap().value(QStringLiteral("sharedWith")).toString();
        return QString();
    };
    QString firstName;
    for (int index = 0; index < tabs.count(); ++index)
        if (tabs.tabAt(index)->controller() == first) firstName = tabs.tabAt(index)->name();
    Check(sharedWith(first) == tabs.tabAt(other)->name() && sharedWith(second) == firstName,
          "a device row did not name the other tab searching on it");
    const std::vector<double> both = part == MeasuredPart::Alone ? std::vector<double>{} : Rates({first, second}, 10);
    first->stopSearch();
    second->stopSearch();
    Check(WaitFor([&] { return !first->running() && !second->running(); }, 20000), "both searches stop");
    Check(sharedWith(first).isEmpty() && sharedWith(second).isEmpty(), "a stopped tab was still named on a device row");
    if (both.empty()) return;
    const double ratio = std::min(both[0], both[1]) / std::max(both[0], both[1]);
    std::printf("%s: together %.0f and %.0f attempts/s (ratio %.3f, total %.0f", qPrintable(backend), both[0], both[1],
                ratio, both[0] + both[1]);
    if (alone > 0.0) std::printf(" = %.0f%% of alone", 100.0 * (both[0] + both[1]) / alone);
    std::printf(")\n");
    Check(ratio >= 0.85, backend.toStdString() + ": two tabs searching at once get the same attempts per second");
}

[[maybe_unused]] forevertas::OptionConfiguration Defaults(const std::string &id, bool evaluator) {
    if (evaluator) {
        const auto *registration = FindEvaluationTarget(id);
        if (registration == nullptr) throw std::runtime_error("missing target " + id);
        return {registration->id, registration->defaultSettings};
    }
    const auto *registration = FindModifier(id);
    if (registration == nullptr) throw std::runtime_error("missing modifier " + id);
    return {registration->id, registration->defaultSettings};
}

// A search on 16 CPU threads limited in attempts while another search takes
// a thread all along: it ends, and with the result of the same attempts on
// one thread (each thread runs its own candidates, whichever runs when).
void CheckSearchesUnderShares(const QString &packs, const QString &replay) {
    const InputScriptParseResult parsed =
            ParseInputScript(ExtractReplayInputScript(packs.toStdString(), replay.toStdString()));
    if (!parsed) {
        Check(false, "the replay's inputs: " + *parsed.error);
        return;
    }
    SearchRequest serialRequest{packs.toStdString(), replay.toStdString()};
    serialRequest.backend = PhysicsBackend::OptimizedCpu;
    serialRequest.baseInputCommands = parsed.commands;
    SearchRunControl serialControl;
    serialControl.iterationLimit = 64u;
    serialControl.evaluationEndTimeLimitMs = 1020;
    serialControl.sampleBestTimeline = false;
    const SearchResult serial = RunSearch(serialRequest, &serialControl);

    ComputeShares &shares = ComputeShares::Instance();
    shares.setCpuCapacity(16);
    const auto other = shares.join(901, 1u, {});
    SearchRunControl otherControl;
    ComputeShares::Install(other, otherControl);
    std::atomic_bool stop{false};
    std::thread hog([&] {
        while (!stop.load()) {
            if (otherControl.cpuTurn(0u, std::chrono::milliseconds(20)))
                std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });
    SearchRequest parallelRequest = serialRequest;
    parallelRequest.backend = PhysicsBackend::MultiThreadedCpu;
    parallelRequest.parallelSampleCount = 16u;
    SearchRunControl parallelControl = serialControl;
    const auto participant = shares.join(902, parallelRequest, {});
    ComputeShares::Install(participant, parallelControl);
    const auto started = std::chrono::steady_clock::now();
    // (only a guard against a search that never ends: how long the 64
    // attempts take depends on how busy the computer is)
    parallelControl.stopRequested = [started] {
        return std::chrono::steady_clock::now() - started > std::chrono::seconds(120);
    };
    const SearchResult parallel = RunSearch(parallelRequest, &parallelControl);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("64 attempts on 16 threads beside another search: %llu attempts in %.2f s\n",
                static_cast<unsigned long long>(parallel.iterations), seconds);
    Check(parallel.iterations == 64u,
          "a search limited in attempts on 16 threads ends while another search takes a thread (" +
                  std::to_string(parallel.iterations) + " of 64 attempts when stopped after " +
                  std::to_string(static_cast<int>(seconds)) + " s)");
    Check(parallel.bestScore == serial.bestScore && parallel.winnerSource == serial.winnerSource &&
                  parallel.winningIterationIndex == serial.winningIterationIndex &&
                  FormatInputScript(parallel.bestInputs) == FormatInputScript(serial.bestInputs),
          "shared with another search, the same attempts give the same result as on one thread");

    stop.store(true);
    hog.join();
}

// The same with real searches: 16 worker threads, one tab on the
// multi-threaded CPU restarting every 1000 attempts, another on the
// optimized CPU; the first's restarts must end while the second searches.
void MeasureRestarts(const QString &packs, const QString &replay) {
    CheckSearchesUnderShares(packs, replay);
    AppPreferences &preferences = AppPreferences::Instance();
    preferences.setPacksDirectory(packs);
    preferences.setCpuWorkerCount(QStringLiteral("16"));
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &value) { plan = value; });
    tabs.prepareOpen(replay);
    if (!WaitFor([&] { return !plan.isEmpty(); }, 30000)) {
        Check(false, "the replay did not open");
        return;
    }
    tabs.openPrepared(plan, QStringLiteral("new"), false);
    SearchController *const first = tabs.current()->controller();
    first->setSimulationHorizonMs(QStringLiteral("2000"));
    first->setEvaluationTargetSetting(QStringLiteral("maxTimeMode"), QStringLiteral("horizon"));
    for (int pass = 0; pass < first->modifierPasses().size(); ++pass)
        first->setModifierPassSetting(pass, QStringLiteral("maxTimeMode"), QStringLiteral("horizon"));
    first->setAutoRestartAttemptsEnabled(false);
    SearchController *const second = tabs.tabAt(tabs.duplicateTab(tabs.currentIndex()))->controller();
    first->setSimulationBackendId(QStringLiteral("multi-threaded-cpu"));
    first->setAutoRestartAttemptsEnabled(true);
    first->setAutoRestartAttempts(QStringLiteral("1000"));
    second->setSimulationBackendId(QStringLiteral("optimized-cpu"));
    if (!first->canStart() || !second->canStart()) {
        Check(false, "cannot search: " + first->validationMessage().toStdString() +
                             second->validationMessage().toStdString());
        return;
    }
    int restarts = 0;
    QObject::connect(first, &SearchController::historyRowSaved, [&restarts] { ++restarts; });
    second->startSearch();
    if (!WaitFor([&] { return Searching({second}); }, 30000)) {
        Check(false, "the optimized CPU tab did not search");
        return;
    }
    first->startSearch();
    // Two restarts of 1000 attempts must end while the other tab searches.
    // How long they take depends on how busy the computer is (16 threads,
    // other programs beside them): waited for as long as attempts keep
    // coming; a restart that no longer moves (no attempt for 20 s) fails.
    constexpr int kStalledMs = 20000;
    constexpr int kGuardMs = 240000;
    QElapsedTimer clock;
    clock.start();
    QElapsedTimer sinceProgress;
    sinceProgress.start();
    const double otherBefore = second->attemptCount();
    double lastSeen = -1.0;
    int lastRestarts = -1;
    bool stalled = false;
    WaitFor([&] {
        const double seen = first->attemptCount();
        if (seen != lastSeen || restarts != lastRestarts) {
            lastSeen = seen;
            lastRestarts = restarts;
            sinceProgress.restart();
        }
        stalled = sinceProgress.elapsed() > kStalledMs;
        return restarts >= 2 || stalled;
    }, kGuardMs);
    const double seconds = static_cast<double>(clock.elapsed()) / 1000.0;
    const double firstAttempts = 1000.0 * restarts + first->attemptCount();
    const double otherAttempts = second->attemptCount() - otherBefore;
    std::printf("restarts of 1000 attempts on 16 threads beside an optimized CPU search: %d in %.1f s (%.0f attempts "
                "in the current one); attempts per second meanwhile: this tab %.0f, the other tab %.0f\n",
                restarts, seconds, first->attemptCount(), firstAttempts / seconds, otherAttempts / seconds);
    Check(restarts >= 2,
          "restarts limited in attempts end while another tab searches (" + std::to_string(restarts) +
                  " of 2 after " + std::to_string(static_cast<int>(seconds)) + " s, " +
                  (stalled ? "no attempt for 20 s: stalled" : "attempts still coming") + ")");
    Check(second->running(), "the other tab searches meanwhile");
    first->stopSearch();
    second->stopSearch();
    Check(WaitFor([&] { return !first->running() && !second->running(); }, 20000), "both searches stop");
    // each search its own number, whatever its tab
    QSet<qint64> numbers;
    const QVariantList sessions = tabs.historySessions(tabs.current()->tas()->mapKey(), {});
    for (const QVariant &session : sessions) numbers.insert(session.toMap().value(QStringLiteral("searchId")).toLongLong());
    Check(sessions.size() == 2 && numbers.size() == 2 && !numbers.contains(0),
          "two tabs' searches have numbers of their own");
}

}  // namespace

int main(int argc, char **argv) {
    // (unbuffered: a test stopped by its time limit still shows how far it got)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("ComputeSharesTests"));
    QStandardPaths::setTestModeEnabled(true);
    AppSettings::Instance().clear();
    AppPreferences::Instance().reload();
    QTemporaryDir root;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
    if (argc == 1) {
        TestRestartTimelineOwnership();
        TestShareRules();
        TestEveryThreadRuns();
    } else if (argc == 4 && QString::fromLocal8Bit(argv[3]) == QLatin1String("restarts")) {
        MeasureRestarts(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    } else if (argc == 4 || (argc == 5 && (QLatin1String(argv[4]) == QLatin1String("alone") ||
                                           QLatin1String(argv[4]) == QLatin1String("together")))) {
        // FOREVERTAS_TEST_LOG: the searches' log there
        if (const QString log = qEnvironmentVariable("FOREVERTAS_TEST_LOG"); !log.isEmpty())
            diagnostics::OpenLog(log.toStdString());
        Measure(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]),
                argc == 4 ? MeasuredPart::All
                          : QLatin1String(argv[4]) == QLatin1String("alone") ? MeasuredPart::Alone : MeasuredPart::Together);
    } else {
        std::fprintf(stderr, "usage: forevertas-compute-shares-tests [PACKS REPLAY cpu|cuda [alone|together] | PACKS REPLAY restarts]\n");
        return 2;
    }
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
