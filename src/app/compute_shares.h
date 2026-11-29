#ifndef FOREVERTAS_APP_COMPUTE_SHARES_H
#define FOREVERTAS_APP_COMPUTE_SHARES_H

#include "searches/search_runner.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace forevertas::app {

// This computer shared between the searches running at once, one a tab
// (docs/TABS.md). Each resource (the processor's threads, each graphics
// card) is split equally between the searches using it:
// - CPU threads that run attempts one at a time (the CPU backends) are
//   shared out: with N threads and k searches each runs about N / k (a
//   search with fewer threads leaves the rest to the others), the odd
//   threads going round so that over time each gets the same. Which of a
//   search's threads run goes round too: each of them runs its own
//   candidates (and its share of an attempt limit), so each gets the same
//   time;
// - a batch (a GPU's, or Approximate physics on the CPU's threads) holds its
//   device until it ends: the searches take turns, the one that has had the
//   least device time so far going next.
// A search alone uses everything, as without tabs.
class ComputeShares {
public:
    enum class Resource { Cpu, Cuda, Hip };

    static ComputeShares &Instance();
    ComputeShares();
    ~ComputeShares();
    ComputeShares(const ComputeShares &) = delete;
    ComputeShares &operator=(const ComputeShares &) = delete;

    // The CPU threads shared (the CPU worker threads preference).
    void setCpuCapacity(std::uint32_t threads);
    std::uint32_t cpuCapacity() const;

    // A search taking part, while the returned object lives. cpuThreads: its
    // threads that run attempts one at a time (0: none); cpuBatchThreads:
    // the threads its CPU batches take (Approximate physics on the CPU, 0:
    // none); devices: the graphics cards it runs batches on.
    class Participant;
    std::shared_ptr<Participant> join(std::uint64_t searchId, std::uint32_t cpuThreads,
                                      std::uint32_t cpuBatchThreads, std::vector<Resource> devices);
    // The hooks a search's run control takes (cpuTurn, deviceTurn,
    // deviceTurnDone) for a participant.
    static void Install(const std::shared_ptr<Participant> &participant, SearchRunControl &control);
    // Which participants a request makes: what it runs on (its backend and
    // devices).
    std::shared_ptr<Participant> join(std::uint64_t searchId, const SearchRequest &request,
                                      const std::vector<SearchDevice> &devices);

    // The share of a resource each participant has now (tests, logs):
    // searchId -> slots (threads for the CPU, 1 or 0 for a device).
    std::map<std::uint64_t, std::uint32_t> allowances(Resource resource) const;

private:
    struct Consumer {
        std::uint64_t searchId = 0u;
        std::uint32_t demand = 0u;
        bool rigid = false;
        // rigid: waiting for, or holding, its slots
        bool waiting = false;
        bool holding = false;
        double account = 0.0;   // slot-seconds used so far
        // rigid: when its last batch ended, when it last asked for one
        // (none yet: the epoch)
        std::chrono::steady_clock::time_point lastBatch{};
        std::chrono::steady_clock::time_point lastAsked{};
        std::atomic<std::uint32_t> allowance{0u};
        // not rigid, with fewer slots than threads: the first of the threads
        // that run (then the next allowance - 1, round), moved on now and then
        std::atomic<std::uint32_t> windowStart{0u};
        std::chrono::steady_clock::time_point windowMoved{};
    };
    struct Pool {
        std::uint32_t capacity = 1u;
        std::vector<std::shared_ptr<Consumer>> consumers;
        std::chrono::steady_clock::time_point accrued = std::chrono::steady_clock::now();
        std::uint64_t rotation = 0u;
        // A batch that ended while its search was behind the others: its
        // next batch, asked for at once, goes before them (else turns would
        // only alternate, whatever their lengths).
        std::shared_ptr<Consumer> reservedFor;
        std::chrono::steady_clock::time_point reservedUntil{};
    };

    Pool &pool(Resource resource) { return pools_[static_cast<int>(resource)]; }
    const Pool &pool(Resource resource) const { return pools_[static_cast<int>(resource)]; }
    std::shared_ptr<Consumer> add(Resource resource, std::uint64_t searchId, std::uint32_t demand,
                                  bool rigid);
    void remove(Resource resource, const std::shared_ptr<Consumer> &consumer);
    // Under lock_: time used so far, then who gets what now.
    void rebalance(Resource resource);
    void accrue(Pool &pool);
    static bool mayRun(const Consumer &consumer, std::uint32_t worker);
    bool cpuTurn(Consumer &consumer, std::uint32_t worker, std::chrono::milliseconds wait);
    bool batchTurn(Resource resource, const std::shared_ptr<Consumer> &consumer,
                   std::chrono::milliseconds wait);
    void batchDone(Resource resource, const std::shared_ptr<Consumer> &consumer);

    mutable std::mutex lock_;
    std::condition_variable changed_;
    Pool pools_[3];
    std::atomic<std::int64_t> nextRebalanceNs_{0};
    std::atomic<int> sharing_{0};   // CPU consumers beyond the first
};

}  // namespace forevertas::app

#endif
