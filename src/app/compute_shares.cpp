#include "app/compute_shares.h"

#include <algorithm>
#include <limits>

namespace forevertas::app {
namespace {

constexpr auto kRebalanceInterval = std::chrono::milliseconds(50);
// How long a device waits for the next batch of a search that is behind.
constexpr auto kBehindGrace = std::chrono::milliseconds(3);
// A search that used its device less than the others because it did not ask
// for it (loading, between restarts) gets no time back: after this long
// without a batch, it asks level with the least served of the others.
constexpr auto kIdleBeforeLevel = std::chrono::milliseconds(50);

std::int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
}

}  // namespace

class ComputeShares::Participant {
public:
    Participant(ComputeShares &shares) : shares(shares) {}
    ~Participant() {
        if (cpu) shares.remove(Resource::Cpu, cpu);
        if (cpuBatch) shares.remove(Resource::Cpu, cpuBatch);
        for (auto &[resource, consumer] : devices) shares.remove(resource, consumer);
    }
    ComputeShares &shares;
    std::shared_ptr<Consumer> cpu;
    std::shared_ptr<Consumer> cpuBatch;
    std::map<Resource, std::shared_ptr<Consumer>> devices;
};

ComputeShares &ComputeShares::Instance() {
    static ComputeShares *const instance = new ComputeShares;
    return *instance;
}

ComputeShares::ComputeShares() {
    pool(Resource::Cpu).capacity = DefaultCpuWorkerCount();
}

ComputeShares::~ComputeShares() = default;

void ComputeShares::setCpuCapacity(std::uint32_t threads) {
    const std::lock_guard<std::mutex> hold(lock_);
    Pool &cpu = pool(Resource::Cpu);
    const std::uint32_t capacity = std::max(1u, threads);
    if (cpu.capacity == capacity) return;
    accrue(cpu);
    cpu.capacity = capacity;
    rebalance(Resource::Cpu);
    changed_.notify_all();
}

std::uint32_t ComputeShares::cpuCapacity() const {
    const std::lock_guard<std::mutex> hold(lock_);
    return pool(Resource::Cpu).capacity;
}

std::shared_ptr<ComputeShares::Consumer> ComputeShares::add(Resource resource, std::uint64_t searchId,
                                                             std::uint32_t demand, bool rigid) {
    auto consumer = std::make_shared<Consumer>();
    consumer->searchId = searchId;
    consumer->demand = demand;
    consumer->rigid = rigid;
    const std::lock_guard<std::mutex> hold(lock_);
    Pool &target = pool(resource);
    accrue(target);
    // A newcomer starts level with the least served: it has no time to
    // catch up on.
    double least = std::numeric_limits<double>::max();
    for (const auto &other : target.consumers) least = std::min(least, other->account);
    consumer->account = target.consumers.empty() ? 0.0 : least;
    target.consumers.push_back(consumer);
    if (resource == Resource::Cpu) sharing_.store(static_cast<int>(target.consumers.size()) - 1);
    rebalance(resource);
    changed_.notify_all();
    return consumer;
}

void ComputeShares::remove(Resource resource, const std::shared_ptr<Consumer> &consumer) {
    const std::lock_guard<std::mutex> hold(lock_);
    Pool &target = pool(resource);
    accrue(target);
    target.consumers.erase(std::remove(target.consumers.begin(), target.consumers.end(), consumer),
                           target.consumers.end());
    if (target.reservedFor == consumer) target.reservedFor.reset();
    if (resource == Resource::Cpu) sharing_.store(std::max(0, static_cast<int>(target.consumers.size()) - 1));
    rebalance(resource);
    changed_.notify_all();
}

void ComputeShares::accrue(Pool &target) {
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - target.accrued).count();
    target.accrued = now;
    if (seconds <= 0.0) return;
    for (const auto &consumer : target.consumers) {
        const std::uint32_t used = consumer->rigid
                ? (consumer->holding ? std::min(consumer->demand, target.capacity) : 0u)
                : std::min(consumer->allowance.load(std::memory_order_relaxed), consumer->demand);
        consumer->account += used * seconds;
    }
}

void ComputeShares::rebalance(Resource resource) {
    Pool &target = pool(resource);
    accrue(target);
    const std::uint32_t capacity = target.capacity;
    std::uint32_t free = capacity;
    for (const auto &consumer : target.consumers) {
        if (consumer->rigid && consumer->holding) free -= std::min(free, std::min(consumer->demand, capacity));
    }
    double leastDivisible = std::numeric_limits<double>::max();
    for (const auto &consumer : target.consumers) {
        if (!consumer->rigid && consumer->demand > 0u) leastDivisible = std::min(leastDivisible, consumer->account);
    }
    // Batches waiting: the least served first, when no thread that runs
    // attempts one at a time has had less (it then catches up first).
    std::vector<std::shared_ptr<Consumer>> waiting;
    for (const auto &consumer : target.consumers) {
        if (consumer->rigid && consumer->waiting && !consumer->holding) waiting.push_back(consumer);
    }
    std::sort(waiting.begin(), waiting.end(), [](const auto &left, const auto &right) {
        return left->account < right->account;
    });
    if (target.reservedFor != nullptr && std::chrono::steady_clock::now() >= target.reservedUntil)
        target.reservedFor.reset();
    for (const auto &consumer : waiting) {
        // kept a moment for the search that is behind
        if (target.reservedFor != nullptr && target.reservedFor != consumer) break;
        const std::uint32_t need = std::min(std::max(1u, consumer->demand), capacity);
        if (need > free || consumer->account > leastDivisible) break;
        consumer->holding = true;
        consumer->waiting = false;
        consumer->allowance.store(need, std::memory_order_relaxed);
        if (target.reservedFor == consumer) target.reservedFor.reset();
        free -= need;
    }
    // The free threads shared out equally between the searches that run
    // attempts one at a time, each no more than it has.
    std::vector<std::shared_ptr<Consumer>> divisible;
    for (const auto &consumer : target.consumers) {
        if (!consumer->rigid) divisible.push_back(consumer);
    }
    std::map<Consumer *, std::uint32_t> granted;
    std::vector<std::shared_ptr<Consumer>> open = divisible;
    std::uint32_t left = free;
    while (!open.empty() && left >= open.size()) {
        const std::uint32_t each = left / static_cast<std::uint32_t>(open.size());
        std::vector<std::shared_ptr<Consumer>> still;
        for (const auto &consumer : open) {
            std::uint32_t &mine = granted[consumer.get()];
            const std::uint32_t give = std::min(each, consumer->demand - mine);
            mine += give;
            left -= give;
            if (mine < consumer->demand) still.push_back(consumer);
        }
        if (still.size() == open.size() && each == 0u) break;
        open = std::move(still);
    }
    // The odd threads: to the least served, in turn.
    std::sort(open.begin(), open.end(), [](const auto &l, const auto &r) { return l->account < r->account; });
    for (const auto &consumer : open) {
        if (left == 0u) break;
        ++granted[consumer.get()];
        --left;
    }
    // Which of each search's threads run: a window of its slots that moves
    // on round its threads, so that none waits for as long as others share.
    const auto now = std::chrono::steady_clock::now();
    for (const auto &consumer : divisible) {
        const std::uint32_t slots = granted[consumer.get()];
        consumer->allowance.store(slots, std::memory_order_relaxed);
        if (slots == 0u || slots >= consumer->demand || now - consumer->windowMoved < kRebalanceInterval) continue;
        consumer->windowStart.store((consumer->windowStart.load(std::memory_order_relaxed) + slots) % consumer->demand,
                                    std::memory_order_relaxed);
        consumer->windowMoved = now;
    }
    ++target.rotation;
    nextRebalanceNs_.store(NowNs() + std::chrono::duration_cast<std::chrono::nanoseconds>(kRebalanceInterval).count(),
                           std::memory_order_relaxed);
}

bool ComputeShares::mayRun(const Consumer &consumer, std::uint32_t worker) {
    const std::uint32_t slots = consumer.allowance.load(std::memory_order_relaxed);
    const std::uint32_t threads = consumer.demand;
    if (slots >= threads) return worker < threads;
    const std::uint32_t start = consumer.windowStart.load(std::memory_order_relaxed);
    return (worker % threads + threads - start) % threads < slots;
}

bool ComputeShares::cpuTurn(Consumer &consumer, std::uint32_t worker, std::chrono::milliseconds wait) {
    if (mayRun(consumer, worker)) {
        // others share the CPU: now and then the odd threads move on
        if (sharing_.load(std::memory_order_relaxed) > 0 &&
            NowNs() >= nextRebalanceNs_.load(std::memory_order_relaxed)) {
            std::unique_lock<std::mutex> hold(lock_, std::try_to_lock);
            if (hold.owns_lock()) {
                rebalance(Resource::Cpu);
                changed_.notify_all();
            }
        }
        return mayRun(consumer, worker);
    }
    std::unique_lock<std::mutex> hold(lock_);
    rebalance(Resource::Cpu);
    changed_.notify_all();
    return changed_.wait_for(hold, wait, [&] { return mayRun(consumer, worker); });
}

bool ComputeShares::batchTurn(Resource resource, const std::shared_ptr<Consumer> &consumer,
                              std::chrono::milliseconds wait) {
    std::unique_lock<std::mutex> hold(lock_);
    if (consumer->holding) return true;
    const auto now = std::chrono::steady_clock::now();
    if (!consumer->waiting && now - std::max(consumer->lastBatch, consumer->lastAsked) > kIdleBeforeLevel) {
        accrue(pool(resource));
        double least = std::numeric_limits<double>::max();
        for (const auto &other : pool(resource).consumers) {
            if (other != consumer && other->rigid && (other->holding || other->waiting))
                least = std::min(least, other->account);
        }
        if (least != std::numeric_limits<double>::max()) consumer->account = std::max(consumer->account, least);
    }
    consumer->lastAsked = now;
    consumer->waiting = true;
    const auto deadline = std::chrono::steady_clock::now() + wait;
    for (;;) {
        rebalance(resource);
        changed_.notify_all();
        if (consumer->holding) break;
        const Pool &target = pool(resource);
        // woken when the device is kept for another no longer
        const auto until = target.reservedFor != nullptr && target.reservedFor != consumer
                ? std::min(deadline, target.reservedUntil) : deadline;
        changed_.wait_until(hold, until, [&] { return consumer->holding; });
        if (consumer->holding || std::chrono::steady_clock::now() >= deadline) break;
    }
    const bool granted = consumer->holding;
    if (!granted) {
        // asked again after the caller checks for a stop
        consumer->waiting = false;
        rebalance(resource);
        changed_.notify_all();
    }
    return granted;
}

void ComputeShares::batchDone(Resource resource, const std::shared_ptr<Consumer> &consumer) {
    const std::lock_guard<std::mutex> hold(lock_);
    if (!consumer->holding) return;
    Pool &target = pool(resource);
    accrue(target);
    consumer->holding = false;
    consumer->lastBatch = std::chrono::steady_clock::now();
    consumer->allowance.store(0u, std::memory_order_relaxed);
    // behind every search waiting: its next batch goes first
    bool behind = false;
    for (const auto &other : target.consumers) {
        if (other == consumer || !other->rigid || !other->waiting) continue;
        behind = true;
        if (other->account <= consumer->account) {
            behind = false;
            break;
        }
    }
    if (behind) {
        target.reservedFor = consumer;
        target.reservedUntil = std::chrono::steady_clock::now() + kBehindGrace;
    }
    rebalance(resource);
    changed_.notify_all();
}

std::shared_ptr<ComputeShares::Participant> ComputeShares::join(std::uint64_t searchId,
                                                                std::uint32_t cpuThreads,
                                                                std::uint32_t cpuBatchThreads,
                                                                std::vector<Resource> devices) {
    auto participant = std::make_shared<Participant>(*this);
    if (cpuThreads > 0u) participant->cpu = add(Resource::Cpu, searchId, cpuThreads, false);
    if (cpuBatchThreads > 0u) participant->cpuBatch = add(Resource::Cpu, searchId, cpuBatchThreads, true);
    for (const Resource device : devices) {
        if (device == Resource::Cpu || participant->devices.count(device) != 0u) continue;
        participant->devices.emplace(device, add(device, searchId, 1u, true));
    }
    return participant;
}

std::shared_ptr<ComputeShares::Participant> ComputeShares::join(std::uint64_t searchId,
                                                                const SearchRequest &request,
                                                                const std::vector<SearchDevice> &devices) {
    std::uint32_t cpuThreads = 0u;
    std::uint32_t cpuBatchThreads = 0u;
    std::vector<Resource> gpus;
    const auto addDevice = [&](PhysicsBackend backend) {
        if (backend == PhysicsBackend::Cuda) gpus.push_back(Resource::Cuda);
        else if (backend == PhysicsBackend::Hip) gpus.push_back(Resource::Hip);
        else if (backend == PhysicsBackend::MultiThreadedCpu) {
            if (request.approximatePhysics && request.parallelSampleCount >= 2u)
                cpuBatchThreads = request.parallelSampleCount - 1u;
            else
                cpuThreads = std::max(cpuThreads, request.parallelSampleCount);
        } else {
            cpuThreads = std::max(cpuThreads, 1u);
        }
    };
    if (devices.empty()) {
        addDevice(request.backend);
    } else {
        for (const SearchDevice &device : devices) {
            if (!device.remote.empty()) continue;   // another computer's
            if (device.backend == PhysicsBackend::MultiThreadedCpu) {
                cpuThreads = std::max(cpuThreads, device.parallelSampleCount);
            } else {
                addDevice(device.backend);
            }
        }
    }
    return join(searchId, cpuThreads, cpuBatchThreads, std::move(gpus));
}

void ComputeShares::Install(const std::shared_ptr<Participant> &participant, SearchRunControl &control) {
    if (participant == nullptr) return;
    ComputeShares *const shares = &participant->shares;
    if (participant->cpu) {
        control.cpuTurn = [participant, shares](std::uint32_t worker, std::chrono::milliseconds wait) {
            return shares->cpuTurn(*participant->cpu, worker, wait);
        };
    }
    const auto resourceOf = [](forevervalidator::SimulationBackend backend) {
        switch (backend) {
        case forevervalidator::SimulationBackend::Cuda: return Resource::Cuda;
        case forevervalidator::SimulationBackend::Hip: return Resource::Hip;
        default: return Resource::Cpu;
        }
    };
    const auto consumerOf = [participant, resourceOf](forevervalidator::SimulationBackend backend)
            -> std::shared_ptr<Consumer> {
        const Resource resource = resourceOf(backend);
        if (resource == Resource::Cpu) return participant->cpuBatch;
        const auto found = participant->devices.find(resource);
        return found == participant->devices.end() ? nullptr : found->second;
    };
    control.deviceTurn = [shares, consumerOf, resourceOf](forevervalidator::SimulationBackend backend,
                                                         std::chrono::milliseconds wait) {
        const std::shared_ptr<Consumer> consumer = consumerOf(backend);
        return consumer == nullptr || shares->batchTurn(resourceOf(backend), consumer, wait);
    };
    control.deviceTurnDone = [shares, consumerOf, resourceOf](forevervalidator::SimulationBackend backend) {
        if (const std::shared_ptr<Consumer> consumer = consumerOf(backend))
            shares->batchDone(resourceOf(backend), consumer);
    };
}

std::map<std::uint64_t, std::uint32_t> ComputeShares::allowances(Resource resource) const {
    const std::lock_guard<std::mutex> hold(lock_);
    std::map<std::uint64_t, std::uint32_t> result;
    for (const auto &consumer : pool(resource).consumers)
        result[consumer->searchId] += consumer->rigid ? (consumer->holding ? consumer->allowance.load() : 0u)
                                                      : consumer->allowance.load();
    return result;
}

}  // namespace forevertas::app
