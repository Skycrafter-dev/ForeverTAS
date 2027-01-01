#ifndef FOREVERTAS_ORDERED_CPU_ADMISSION_H
#define FOREVERTAS_ORDERED_CPU_ADMISSION_H

#include "searches/attempt_collections.h"
#include "searches/search_algorithm.h"

#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <utility>

namespace forevertas {

// The pool's state lock protects this ledger. A lease is immutable and
// may outlive its epoch while a worker finishes a now-speculative attempt.
class OrderedCpuAdmission {
public:
    OrderedCpuAdmission(std::uint64_t first, std::uint32_t width,
                        std::optional<std::uint64_t> limit, AttemptCollections collections = {})
        : first_(first), width_(width), limit_(limit), collections_(collections), collection_(collections.Of(first)) {
        if (width_ == 0u) throw std::invalid_argument("ordered CPU admission needs a positive window");
    }

    void Seed(std::optional<SearchLiveUpdate> baseline, double acceptedAt) {
        if (seeded_) return;
        seeded_ = true;
        acceptedAt_ = acceptedAt;
        if (baseline) accepted_ = std::make_shared<const SearchLiveUpdate>(std::move(*baseline));
    }

    bool Finished() const noexcept {
        return seeded_ && (!accepted_ || (limit_ && admitted_ >= *limit_) ||
                           admitted_ >= std::numeric_limits<std::uint64_t>::max() - first_);
    }

    std::optional<OrderedCpuAttempt> TryLease() {
        // issued_ and admitted_ are ordinals within this worker pool.
        if (!seeded_ || Finished() || issued_ - admitted_ >= width_ ||
            (limit_ && issued_ >= *limit_) ||
            issued_ >= std::numeric_limits<std::uint64_t>::max() - first_)
            return std::nullopt;
        if (const auto next = collections_.Of(first_ + issued_); next != collection_) {
            if (issued_ != admitted_) return std::nullopt;   // the attempts before it decide its base
            collection_ = next;
            base_.reset();
            baseEpoch_ = epoch_;
        }
        return OrderedCpuAttempt{first_ + issued_++, epoch_, accepted_, acceptedAt_, base_, baseEpoch_};
    }

    template <class Better>
    bool Complete(const OrderedCpuAttempt &lease, std::optional<SearchLiveUpdate> attempt,
                  Better better, double publishedAt) {
        if (lease.epoch != epoch_ || lease.id < first_) return false;
        const auto ordinal = lease.id - first_;
        if (ordinal < admitted_ || ordinal >= issued_) return false;
        if (!ready_.emplace(ordinal, std::move(attempt)).second) return false;
        for (;;) {
            auto next = ready_.find(admitted_);
            if (next == ready_.end()) return false;
            auto sample = std::move(next->second);
            ready_.erase(next);
            ++admitted_;
            if (sample && accepted_ && better(*sample, *accepted_)) {
                if (epoch_ == std::numeric_limits<std::uint64_t>::max())
                    throw std::overflow_error("ordered CPU admission epochs exhausted");
                acceptedUnder_ = OrderedCpuAttempt{first_ + admitted_ - 1u, epoch_, accepted_, acceptedAt_, base_, baseEpoch_};
                if (collections_.On() && !base_)
                    base_ = std::make_shared<const std::vector<SandboxInputEvent>>(accepted_->bestInputs);
                accepted_ = std::make_shared<const SearchLiveUpdate>(std::move(*sample));
                acceptedAt_ = publishedAt;
                ++epoch_;
                ++improvements_;
                // Both complete and in-flight later IDs are stale. New
                // leases use the same IDs and the newly accepted state.
                issued_ = admitted_;
                ready_.clear();
                return true;
            }
        }
    }

    std::uint64_t Admitted() const noexcept { return admitted_; }
    std::uint64_t Improvements() const noexcept { return improvements_; }
    const std::shared_ptr<const SearchLiveUpdate> &Accepted() const noexcept { return accepted_; }
    const std::optional<OrderedCpuAttempt> &AcceptedUnder() const noexcept { return acceptedUnder_; }

private:
    std::uint64_t first_ = 0u;
    std::uint32_t width_ = 0u;
    std::optional<std::uint64_t> limit_;
    AttemptCollections collections_;
    std::uint64_t collection_ = 0u, baseEpoch_ = 0u;
    std::shared_ptr<const std::vector<SandboxInputEvent>> base_;   // null: the accepted run
    bool seeded_ = false;
    std::uint64_t issued_ = 0u, admitted_ = 0u, epoch_ = 0u, improvements_ = 0u;
    double acceptedAt_ = 0.0;
    std::shared_ptr<const SearchLiveUpdate> accepted_;
    std::optional<OrderedCpuAttempt> acceptedUnder_;
    std::map<std::uint64_t, std::optional<SearchLiveUpdate>> ready_;
};

}  // namespace forevertas

#endif
