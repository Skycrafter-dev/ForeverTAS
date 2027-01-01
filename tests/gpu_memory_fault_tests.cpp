// The GPU search loop on a pretend card: its memory as ForeverValidator takes
// it (gpu_memory_budget.h before each buffer, old and new buffers side by side
// while a session grows, a map's script memory freed before twice as much is
// taken), other programs that come and go. No GPU: this file replaces FV's
// search session and CUDA's memory count. Whatever happens to the memory, a
// search must end with every attempt run once and the best of them, and never
// run a session that lost a buffer.
#include "searches/basic_brute_force_search.h"
#include "searches/cuda_calibration_safety.h"
#include "searches/search_algorithm.h"
#include "searches/search_runner.h"
#include "mutations/input_mutator.h"
#include "replay_file_io.h"
#include "simulation/backends/gpu_memory_budget.h"

#include <cuda_runtime_api.h>
#include <forevervalidator/native.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace {
constexpr std::uint64_t kMiB = 1024ull * 1024ull;

struct Card {
    std::uint64_t total = 8192u * kMiB;
    std::uint64_t others = 600u * kMiB;    // the desktop, other programs
    std::uint64_t idleMaps = 0u;           // kept loaded for later searches
    std::uint64_t held = 0u;               // the sessions'
    std::uint64_t fixedBytes = 40u * kMiB;
    std::uint64_t stacks = 0u;             // the kernels', which the driver takes at the first launch and keeps
    bool launched = false;
    std::uint64_t perAttempt = 60000u;
    std::uint64_t perLane = 0u;            // scratch of those that run at once, and how many do
    std::uint32_t mostLanes = 4096u;
    bool stated = false;                   // the session says what a candidate and a lane take
    std::uint64_t scriptBytes = 0u;        // of an attempt, of a map with scripts
    bool inPlace = false;                  // it says what it holds with any capacity, and grows without the old buffers beside the new
    bool table = false;                    // a session has a table of the map, which gives way to a larger batch
    std::uint64_t scriptGrowsAt = ~0ull;   // the attempt whose script needs twice that
    std::function<void(std::uint64_t)> beforeBatch;   // told how many batches ran

    std::uint64_t batches = 0u, sessions = 0u, faults = 0u, next = 0u, gaps = 0u;
    std::uint32_t largest = 0u, last = 0u;
    double bestScore = 0.0;

    // another program holds `others` until then, 600 MiB after it
    std::chrono::steady_clock::time_point shortUntil = std::chrono::steady_clock::time_point::max();

    bool Short() const { return std::chrono::steady_clock::now() < shortUntil; }
    std::uint64_t Free() const {
        const std::uint64_t used = (Short() ? others : 600u * kMiB) + idleMaps + held + (launched ? stacks : 0u);
        return used >= total ? 0u : total - used;
    }
    bool Take(std::uint64_t bytes) {
        if (!forevervalidator::simulation::GpuAllocationFitsBudget(bytes, Free(), total, Free() + held)) return false;
        held += bytes;
        return true;
    }
} card;

// A session's buffers for so many attempts, one after the other: all or none.
bool TakeBuffers(std::uint32_t attempts, std::uint64_t *taken) {
    const std::uint64_t bytes = card.perAttempt * attempts + card.perLane * std::min(attempts, card.mostLanes);
    *taken = 0u;
    for (const unsigned percent : {35u, 20u, 15u, 10u, 10u, 5u, 5u}) {
        const std::uint64_t part = bytes / 100u * percent + 4u;
        if (!card.Take(part)) return card.held -= *taken, *taken = 0u, false;
        *taken += part;
    }
    return true;
}

double Score(std::uint64_t id) {   // any order of the attempts, no two alike
    std::uint64_t x = id + 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30u)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27u)) * 0x94d049bb133111ebull;
    return 1.0 + static_cast<double>((x ^ (x >> 31u)) >> 12u);
}
}  // namespace

cudaError_t cudaMemGetInfo(std::size_t *free, std::size_t *total) {
    *free = card.Free();
    *total = card.total;
    return cudaSuccess;
}

namespace forevertas {
void DropCachedGpuSandboxes(PhysicsBackend) { card.idleMaps = 0u; }
}  // namespace forevertas

namespace forevervalidator::experimental {

SimulationBackend PhysicsSandbox::Backend() const noexcept { return SimulationBackend::Cuda; }

struct PhysicsSandboxCudaSearchSession::Impl {
    std::uint64_t fixed = 0u, buffers = 0u, scripts = 0u, scriptFactor = 1u, table = 0u;
    std::uint32_t capacity = 0u;
    bool judged = false, broken = false, best = false;
    double score = 0.0;
    std::vector<PhysicsSandboxInputEvent> inputs;
    ~Impl() { card.held -= fixed + buffers + scripts + table; }

    void TakeTable() {   // half of what may be taken (FV's CoreMap::Limit)
        const std::uint64_t kept = forevervalidator::simulation::GpuMemoryKeptFree(card.total, card.Free() + card.held);
        if (!card.table || card.Free() <= kept) return;
        table = std::min(768u * kMiB, (card.Free() - kept) / 2u);
        card.held += table;
    }
    bool GiveTable() {
        if (table == 0u) return false;
        card.held -= table, table = 0u;
        return true;
    }

    bool TakeScripts(std::uint64_t factor) {
        card.held -= scripts;
        scripts = 0u;
        const std::uint64_t bytes = card.scriptBytes * capacity * factor;
        if (!card.Take(bytes)) return bytes == 0u;
        scripts = bytes;
        scriptFactor = factor;
        return true;
    }
    PhysicsSandboxCudaSearchBatch Batch(std::uint64_t first, std::uint32_t count) const {
        PhysicsSandboxCudaSearchBatch batch;
        batch.firstCandidateId = first;
        batch.candidateCount = batch.admittedCandidateCount = batch.evaluatedCandidateCount = count;
        batch.metrics.residentDeviceBytes = fixed + buffers + scripts;
        batch.metrics.releasableBytes = table;
        if (card.stated) {
            batch.metrics.bytesPerCandidate = card.perAttempt + scripts / capacity;
            batch.metrics.bytesPerLane = card.perLane;
            batch.metrics.lanes = std::min(capacity, card.mostLanes);
            batch.metrics.mostLanes = card.mostLanes;
            if (card.inPlace)
                for (std::size_t k = 0u; k < batch.metrics.sessionBytes.size(); ++k)
                    batch.metrics.sessionBytes[k] = fixed + scripts + card.perAttempt * (std::uint64_t{1} << k) +
                                                    card.perLane * std::min<std::uint64_t>(std::uint64_t{1} << k, card.mostLanes);
        }
        batch.metrics.simulationThreadsPerBlock = 32u;
        batch.metrics.simulationRegistersPerThread = 64u;
        batch.metrics.simulationActiveBlocksPerMultiprocessor = 16u;
        batch.metrics.simulationTheoreticalOccupancy = 0.25;
        batch.metrics.simulationLaunches = 1u;
        batch.metrics.longestLaunchMilliseconds = batch.metrics.kernelMilliseconds = 1.0;
        return batch;
    }
};

namespace {
template <typename T>
PhysicsSandboxResult<T> Failed(PhysicsSandboxErrorCode code, const char *text) {
    PhysicsSandboxError error;
    error.code = code;
    error.diagnostic = text;
    return PhysicsSandboxResult<T>::Failure(std::move(error));
}
}  // namespace

PhysicsSandboxCudaSearchSession::PhysicsSandboxCudaSearchSession(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
PhysicsSandboxCudaSearchSession::PhysicsSandboxCudaSearchSession(PhysicsSandboxCudaSearchSession &&) noexcept = default;
PhysicsSandboxCudaSearchSession &PhysicsSandboxCudaSearchSession::operator=(PhysicsSandboxCudaSearchSession &&) noexcept = default;
PhysicsSandboxCudaSearchSession::~PhysicsSandboxCudaSearchSession() = default;

PhysicsSandboxResult<PhysicsSandboxCudaSearchSession> CreatePhysicsSandboxCudaSearchSession(
        PhysicsSandbox &sandbox, const PhysicsSandboxCudaSearchConfiguration &configuration) noexcept {
    auto impl = std::make_unique<PhysicsSandboxCudaSearchSession::Impl>();
    impl->capacity = configuration.maximumBatchSize;
    if (auto inputs = sandbox.ReadInputs()) impl->inputs = std::move(inputs).Value();
    bool fits = card.Take(card.fixedBytes);
    if (fits) impl->fixed = card.fixedBytes;
    fits = fits && TakeBuffers(impl->capacity, &impl->buffers) && impl->TakeScripts(1u);
    if (!fits)
        return Failed<PhysicsSandboxCudaSearchSession>(PhysicsSandboxErrorCode::AllocationFailed,
                                                       "not enough GPU memory: pretend");
    if (configuration.incumbent) {
        impl->judged = impl->best = true;
        impl->score = configuration.incumbent->score;
    }
    impl->TakeTable();
    ++card.sessions;
    return PhysicsSandboxResult<PhysicsSandboxCudaSearchSession>::Success(PhysicsSandboxCudaSearchSession(std::move(impl)));
}
PhysicsSandboxResult<PhysicsSandboxCudaSearchSession> PromotePhysicsSandboxCudaSearchSession(
        PhysicsSandbox &sandbox, PhysicsSandboxCudaSearchSession &&previous, const PhysicsSandboxCudaSearchConfiguration &configuration) noexcept {
    {   // (its memory is the new one's, and what that does not need is freed)
        const PhysicsSandboxCudaSearchSession old = std::move(previous);
    }
    return CreatePhysicsSandboxCudaSearchSession(sandbox, configuration);
}

PhysicsSandboxResult<PhysicsSandboxCudaSearchBatch> PhysicsSandboxCudaSearchSession::EvaluateBaseline(
        const std::function<bool()> &) noexcept {
    if (impl_->judged) return Failed<PhysicsSandboxCudaSearchBatch>(PhysicsSandboxErrorCode::InvalidRequest, "baseline judged twice");
    if (!card.launched && card.Free() < card.stacks)
        return Failed<PhysicsSandboxCudaSearchBatch>(PhysicsSandboxErrorCode::AllocationFailed, "not enough GPU memory: pretend stacks");
    card.launched = true;
    PhysicsSandboxCudaSearchBatch batch = impl_->Batch(0u, 1u);
    impl_->judged = impl_->best = true;
    batch.bestChanged = batch.bestValid = true;
    batch.bestInputs = impl_->inputs;
    batch.bestScore = card.bestScore = impl_->score = 0.5;
    return PhysicsSandboxResult<PhysicsSandboxCudaSearchBatch>::Success(std::move(batch));
}

PhysicsSandboxResult<PhysicsSandboxCudaSearchBatch> PhysicsSandboxCudaSearchSession::RunBatch(
        std::uint64_t first, std::uint32_t count, const std::function<bool()> &) noexcept {
    if (impl_->broken) {   // (the kernels would write through a null pointer)
        ++card.faults;
        return Failed<PhysicsSandboxCudaSearchBatch>(PhysicsSandboxErrorCode::SimulationFailed, "a session without its buffers ran");
    }
    if (!impl_->judged || count == 0u || count > impl_->capacity)
        return Failed<PhysicsSandboxCudaSearchBatch>(PhysicsSandboxErrorCode::InvalidRequest, "invalid batch");
    const bool probe = impl_->capacity == 2u && count == 2u && card.next == 0u && card.batches == 0u;
    if (!probe && card.beforeBatch) card.beforeBatch(card.batches);
    if (card.scriptBytes != 0u && first <= card.scriptGrowsAt && card.scriptGrowsAt < first + count &&
        impl_->scripts < 2u * card.scriptBytes * impl_->capacity && !impl_->TakeScripts(2u)) {
        impl_->broken = true;
        return Failed<PhysicsSandboxCudaSearchBatch>(
                PhysicsSandboxErrorCode::AllocationFailed,
                "GPU search batch failed: CUDA search device allocation failed: the map's scripts need more memory");
    }
    std::this_thread::sleep_for(std::chrono::nanoseconds(400000u + 50u * count));
    PhysicsSandboxCudaSearchBatch batch = impl_->Batch(first, count);
    if (!probe) {
        if (first != card.next) ++card.gaps;
        card.next = first + count;
        ++card.batches;
        card.largest = std::max(card.largest, count);
        card.last = count;
    }
    batch.totalMutationCount = count;
    batch.bestValid = true;
    for (std::uint64_t id = first; id < first + count; ++id) {
        if (Score(id) <= impl_->score) continue;
        impl_->score = Score(id);
        ++batch.mutationImprovementCount;
        batch.bestChanged = batch.bestIsMutation = true;
        batch.bestCandidateId = id;
        batch.bestMutationCount = 1u;
        batch.bestInputs = impl_->inputs;
    }
    batch.bestScore = impl_->score;
    if (!probe) card.bestScore = impl_->score;
    return PhysicsSandboxResult<PhysicsSandboxCudaSearchBatch>::Success(std::move(batch));
}

PhysicsSandboxResult<std::uint32_t> PhysicsSandboxCudaSearchSession::ReserveBatchCapacity(std::uint32_t count) noexcept {
    if (count > impl_->capacity) {
        // (the new buffers beside the old ones: refused, the session stays as it was)
        std::uint64_t grown = 0u;
        const std::uint64_t scripts = card.scriptBytes * count * impl_->scriptFactor;
        bool fits = TakeBuffers(count, &grown) || (impl_->GiveTable() && TakeBuffers(count, &grown));
        if (fits && scripts != 0u && !card.Take(scripts)) card.held -= grown, fits = false;
        if (!fits && card.inPlace) {
            card.held -= impl_->buffers;
            impl_->buffers = 0u;
            fits = TakeBuffers(count, &grown);
            if (!fits && !TakeBuffers(impl_->capacity, &impl_->buffers)) impl_->broken = true;
        }
        if (!fits)
            return Failed<std::uint32_t>(PhysicsSandboxErrorCode::AllocationFailed, "CUDA could not reserve a larger batch (pretend)");
        card.held -= impl_->buffers + impl_->scripts;
        impl_->buffers = grown;
        impl_->scripts = scripts;
        impl_->capacity = count;
    }
    return PhysicsSandboxResult<std::uint32_t>::Success(impl_->capacity);
}
PhysicsSandboxResult<bool> PhysicsSandboxCudaSearchSession::UpdateConditionConstants(
        const std::vector<PhysicsSandboxCudaConditionConstantUpdate> &) noexcept { return PhysicsSandboxResult<bool>::Success(true); }
PhysicsSandboxResult<bool> PhysicsSandboxCudaSearchSession::UpdateConditionTimes(double, double) noexcept {
    return PhysicsSandboxResult<bool>::Success(true);
}
PhysicsSandboxResult<bool> PhysicsSandboxCudaSearchSession::UpdateChangedSegmentCount(std::uint32_t) noexcept {
    return PhysicsSandboxResult<bool>::Success(true);
}

}  // namespace forevervalidator::experimental

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

template <typename Result>
auto Take(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

struct NoChange final : InputMutator {
    MutationResult Mutate(const MutationRequest &request) const override { return {request.baselineInputs, 0u}; }
    std::int64_t EarliestMutationTimeMs() const override { return 100; }
    MutationTimeRange AffectedTimeRange() const override { return {100, 200}; }
};
struct Highest final : IterationEvaluator {
    EvaluationPlan Plan(std::int64_t, std::int64_t, std::uint32_t) const override { return {200, 300}; }
    std::unique_ptr<IterationEvaluationSession> CreateSession() const override { return nullptr; }
    bool IsBetter(const EvaluationSample &a, const EvaluationSample &b) const override { return a.score > b.score; }
};

struct Outcome {
    std::string error;
    Card after;
    double seconds = 0.0;
    bool waited = false;   // for memory, and said so
};

struct Bench {
    PhysicsSandbox sandbox;
    PhysicsSandboxState start;

    Outcome Run(Card setup, std::uint64_t attempts, std::optional<std::uint32_t> manual, bool promote,
                bool stopWhenWaiting = false) {
        card = std::move(setup);
        Take(sandbox.RestoreState(start));
        const NoChange mutator;
        const Highest evaluator;
        const std::vector<PhysicsSandboxCudaModifier> modifiers;
        const PhysicsSandboxCudaEvaluator target = PhysicsSandboxCudaVelocityEvaluator{};
        SearchRunControl control;
        control.iterationLimit = attempts;
        bool waited = false;
        control.progressChanged = [&](const SearchProgress &progress) {
            if (progress.stage == SearchProgressStage::WaitingForGpuMemory) waited = true;
        };
        control.stopRequested = [&]() { return waited && stopWhenWaiting; };
        SearchExecutionContext context{sandbox, 10u, mutator, evaluator, &control};
        context.cudaBatchSize = manual.value_or(1u);
        context.calibrateCudaBatchSize = !manual;
        context.cudaModifiers = &modifiers;
        context.cudaEvaluator = &target;
        context.simulationHorizonMs = 400u;
        context.resolveCudaWinner = [&](const auto &, std::int64_t, std::uint32_t, const auto &) {
            PhysicsSandboxState state = Take(sandbox.CaptureState());
            PhysicsSandboxStateView view = state.View();
            return SearchExecutionContext::ResolvedCudaWinner{std::move(view), std::move(state),
                                                              EvaluationSample(card.bestScore, 0.0, "pretend")};
        };
        Outcome outcome;
        const auto started = std::chrono::steady_clock::now();
        try {
            const SearchResult result = BasicBruteForceSearch(promote).Run(context);
            outcome.waited = waited;
            if (stopWhenWaiting && waited) attempts = result.iterations;
            double best = 0.5;
            for (std::uint64_t id = 0u; id < attempts; ++id) best = std::max(best, Score(id));
            if (result.iterations != attempts || card.next != attempts || card.gaps != 0u)
                outcome.error = "attempts lost or run twice: " + std::to_string(result.iterations) + " counted, " +
                                std::to_string(card.gaps) + " gaps";
            else if (result.bestScore != best)
                outcome.error = "not the best attempt";
        } catch (const std::exception &error) {
            outcome.error = error.what();
        }
        if (card.faults != 0u) outcome.error = "GPU fault (a session without its buffers ran); " + outcome.error;
        if (card.held != 0u) outcome.error += " memory not given back";
        outcome.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        outcome.after = card;
        return outcome;
    }
};

int failures = 0;
void Report(const std::string &name, const Outcome &o, bool okay = true) {
    const bool passed = o.error.empty() && okay;
    failures += passed ? 0 : 1;
    std::printf("%s %-58s batches %5llu, largest %7u, last %7u, sessions %3llu, %.1f s%s%s\n", passed ? "PASS" : "FAIL",
                name.c_str(), static_cast<unsigned long long>(o.after.batches), o.after.largest, o.after.last,
                static_cast<unsigned long long>(o.after.sessions), o.seconds, o.error.empty() ? "" : ": ", o.error.c_str());
    std::fflush(stdout);
}

// The most attempts a session made anew holds on the card as it is.
std::uint32_t MostAttempts(Card as) {
    card = std::move(as);
    std::uint32_t fits = 0u, over = 1u << 24u;
    while (over - fits > 1u) {
        const std::uint32_t middle = fits + (over - fits) / 2u;
        std::uint64_t taken = 0u;
        const std::uint64_t before = card.held;
        const bool okay = card.Take(card.fixedBytes) && TakeBuffers(middle, &taken);
        card.held = before;
        (okay ? fits : over) = middle;
    }
    return fits;
}
}  // namespace

int main(int argc, char **argv) {
    if (argc < 3) return std::fprintf(stderr, "usage: %s PACKS REPLAY\n", argv[0]), 2;
    try {
        PhysicsSandboxOptions options;
        options.backend = SimulationBackend::OptimizedCpu;
        options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
        options.tickDurationMs = 10u;
        options.simulationHorizonMs = 400u;
        PhysicsSandbox sandbox = Take(CreatePhysicsSandbox(Take(OpenInstalledPackDirectory(argv[1])), options));
        const ReplayIdentity identity{argv[2]};
        const AssetBytes replay = Take(ReadReplayFileUtf8(argv[2], identity));
        Take(sandbox.LoadScenario({replay.data(), replay.size()}, identity));
        PhysicsSandboxState start = Take(sandbox.CaptureState());
        Bench bench{std::move(sandbox), std::move(start)};
        const auto mib = [](std::uint64_t n) { return n * kMiB; };
        const std::uint32_t everything = 4'000'000u;

        // the largest batch each card holds, asked for by hand and calibrated
        for (const std::uint64_t gib : {4u, 6u, 8u, 12u, 16u, 24u}) {
            Card as;
            as.total = gib * 1024u * kMiB;
            const std::uint32_t most = MostAttempts(as);
            const std::string name = std::to_string(gib) + " GB";
            const Outcome byHand = bench.Run(as, 2'000'000u, everything, false);
            Report(name + ", more attempts at once than fit (most " + std::to_string(most) + ")", byHand,
                   byHand.after.largest <= most && byHand.after.largest >= most / 100u * 85u);
            Report(name + ", calibrated", bench.Run(as, 400'000u, std::nullopt, true));

            // scratch memory for those that run at once only, and FV says so
            as.stated = true;
            as.perAttempt = 9'000u;
            as.perLane = 180'000u;
            const std::uint32_t mostStated = MostAttempts(as);
            // (grown in place: as many as a session made anew holds)
            Card grows = as;
            grows.inPlace = true;
            const Outcome inPlace = bench.Run(grows, 6'000'000u, std::nullopt, false);
            Report(name + ", calibrated, grown in place", inPlace, inPlace.after.largest <= mostStated);
            // (a session's table of the map takes half of the rest, and must not keep the batches small)
            Card with = as;
            with.table = true;
            const Outcome tabled = bench.Run(with, 6'000'000u, everything, true);
            Report(name + ", a table of the map gives way", tabled,
                   tabled.after.largest <= mostStated && tabled.after.largest >= std::min(mostStated / 100u * 80u, 900'000u));
            for (const bool promote : {false, true}) {
                const Outcome stated = bench.Run(as, 6'000'000u, everything, promote);
                Report(name + ", stated bytes (most " + std::to_string(mostStated) + ")" + (promote ? ", promoting" : ""), stated,
                       stated.after.largest <= mostStated && stated.after.largest >= std::min(mostStated / 100u * 80u, 900'000u));
            }
        }

        // another program takes what is free for a while, once 40 batches ran
        for (const std::uint64_t left : {400u, 60u, 0u}) {
            for (const bool promote : {false, true}) {
                for (const std::optional<std::uint32_t> manual : {std::optional<std::uint32_t>(256u),
                                                                 std::optional<std::uint32_t>(40'000u),
                                                                 std::optional<std::uint32_t>()}) {
                    Card as;
                    as.beforeBatch = [left](std::uint64_t ran) {
                        if (ran == 40u) card.shortUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
                        if (ran >= 40u && card.Short()) card.others = card.total - card.held - left * kMiB;
                    };
                    const std::string size = manual ? std::to_string(*manual) + " at once" : "calibrated";
                    Report("others leave " + std::to_string(left) + " MiB, " + size + (promote ? ", promoting" : ""),
                           bench.Run(as, manual == 256u ? 60'000u : 6'000'000u, manual, promote));
                }
            }
        }

        // the same for good: the search says that it waits, and Stop ends it with its best
        {
            Card as;
            as.beforeBatch = [](std::uint64_t ran) {
                if (ran >= 40u) card.others = card.total - card.held - 30u * kMiB;
            };
            const Outcome outcome = bench.Run(as, 60'000u, 256u, true, true);
            Report("others leave 30 MiB for good, stopped while it waits", outcome, outcome.waited && outcome.seconds < 2.0);
        }

        // the scripts of a map ask for more than the card has, in the middle
        for (const bool promote : {false, true}) {
            Card as;
            as.scriptBytes = 30'000u;
            as.scriptGrowsAt = 700'001u;
            const Outcome outcome = bench.Run(as, 2'000'000u, everything, promote);
            Report(std::string("scripts grow past the card's memory") + (promote ? ", promoting" : ""), outcome,
                   outcome.after.largest >= 10'000u);
        }
        {
            Card as;   // (room only once the maps kept for later went)
            as.idleMaps = mib(3000u);
            as.scriptBytes = 30'000u;
            as.scriptGrowsAt = 20'001u;
            const Outcome outcome = bench.Run(as, 1'000'000u, 30'000u, false);
            Report("scripts grow, maps kept for later make room", outcome, outcome.after.largest == 30'000u);
        }

        // little free when the search starts, held by maps kept for later
        for (const std::optional<std::uint32_t> manual : {std::optional<std::uint32_t>(1u), std::optional<std::uint32_t>(256u),
                                                         std::optional<std::uint32_t>()}) {
            Card as;
            as.idleMaps = as.total - as.others - as.total / 10u;
            Report("start with 10% free, maps kept for later, " + (manual ? std::to_string(*manual) + " at once" : "calibrated"),
                   bench.Run(as, manual == 1u ? 100u : 200'000u, manual, false));
        }

        // others hold nearly all while the size is calibrated, and then no more
        for (const std::uint64_t left : {2200u, 1800u, 1500u}) {
            Card as;
            as.inPlace = as.stated = true;
            as.others = as.total - mib(left);
            as.beforeBatch = [](std::uint64_t ran) {
                if (ran == 40u) card.shortUntil = std::chrono::steady_clock::now();
            };
            const Outcome outcome = bench.Run(as, 60'000'000u, std::nullopt, false);
            Report("calibrated with " + std::to_string(left) + " MiB free, the rest of the card later", outcome,
                   outcome.after.largest >= 32'768u);
        }

        // others hold most of the card for good, and the kernels' stacks half of what they leave
        for (const std::uint64_t left : {3000u, 2500u, 2050u}) {
            Card as;
            as.inPlace = as.stated = true;
            as.perAttempt = 18'000u;
            as.stacks = mib(850u);
            as.others = as.total - mib(left);
            const Outcome outcome = bench.Run(as, 400'000u, std::nullopt, true);
            Report("calibrated with " + std::to_string(left) + " MiB free for good, 850 of them for the stacks", outcome,
                   outcome.after.last >= 8'192u || outcome.after.batches < 60u);
        }

        // less still: stacks of 850 MiB (a plain search on an RTX 5060) and 1,250 (a condition), the best promoted again and again
        for (const auto &[left, stacks, least] : {std::array<std::uint32_t, 3>{1536u, 850u, 8'192u}, {1536u, 1250u, 2'048u}, {1250u, 850u, 4'096u}, {1008u, 850u, 512u}}) {
            Card as;
            as.inPlace = as.stated = true;
            as.fixedBytes = mib(22u);
            as.perAttempt = 20'000u;
            as.perLane = 100'000u;
            as.mostLanes = 128u;
            as.stacks = mib(stacks);
            as.others = as.total - mib(left);
            const Outcome outcome = bench.Run(as, 200'000u, std::nullopt, true);
            Report("calibrated with " + std::to_string(left) + " MiB free for good, " + std::to_string(stacks) + " of them for the stacks", outcome,
                   outcome.after.largest >= least && !outcome.waited);
        }
        // and too little for a search: it says so when it starts, with what it needs
        for (const auto &[left, stacks] : {std::array<std::uint32_t, 2>{920u, 850u}, {900u, 850u}, {800u, 850u}}) {
            Card as;
            as.inPlace = as.stated = true;
            as.fixedBytes = mib(22u);
            as.perAttempt = 20'000u;
            as.perLane = 100'000u;
            as.mostLanes = 128u;
            as.stacks = mib(stacks);
            as.others = as.total - mib(left);
            Outcome outcome = bench.Run(as, 200'000u, std::nullopt, true);
            const bool said = outcome.error.find("too little free memory") != std::string::npos && outcome.error.find("fault") == std::string::npos &&
                              (left < stacks || outcome.error.find("have to be free when it starts") != std::string::npos);
            std::printf("     %s\n", outcome.error.c_str());
            if (said) outcome.error.clear();
            Report("started with " + std::to_string(left) + " MiB free, " + std::to_string(stacks) + " of them for the stacks", outcome, said && outcome.after.batches == 0u && outcome.seconds < 2.0);
        }

        // the other program goes again: the batches grow back
        {
            Card as;
            as.beforeBatch = [&](std::uint64_t ran) {
                if (ran == 5u) card.others = card.total - card.held - mib(100u);
                if (ran == 1500u) card.others = mib(600u);
            };
            const Outcome outcome = bench.Run(as, 30'000'000u, 40'000u, true);
            Report("others take the memory, then give it back", outcome, outcome.after.largest == 40'000u);
        }
    } catch (const std::exception &error) {
        std::fprintf(stderr, "FAIL %s\n", error.what());
        return 1;
    }
    std::printf("%s: %d failed\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
