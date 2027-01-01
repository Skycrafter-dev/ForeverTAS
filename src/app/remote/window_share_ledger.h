#ifndef FOREVERTAS_APP_REMOTE_WINDOW_SHARE_LEDGER_H
#define FOREVERTAS_APP_REMOTE_WINDOW_SHARE_LEDGER_H

#include <algorithm>
#include <cstdint>
#include <limits>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace forevertas::app::remote {
// Private per-job ledger on the scheduling host, not a worker-supplied list.
// Native dynamic allocators hand out monotonically increasing, disjoint
// blocks. Keep disjoint intervals; adjacent blocks need only one entry.
class WindowShareLedger {
public:
    WindowShareLedger(std::optional<std::uint64_t> limit, std::uint64_t first,
                      std::uint64_t stride, bool dynamic)
        : limit_(limit), first_(first), stride_(std::max<std::uint64_t>(1, stride)), dynamic_(dynamic) {}

    void Granted(std::uint64_t first, std::uint32_t count) {
        const auto max=std::numeric_limits<std::uint64_t>::max();
        if (!dynamic_ || !count || count > max-first || count > max-granted_ ||
            (!blocks_.empty() && first < blocks_.back().second))
            throw std::runtime_error("remote: invalid attempt-window allocation");
        const auto end=first+count;
        if (!blocks_.empty() && first==blocks_.back().second) blocks_.back().second=end;
        else {
            // Long, highly fragmented searches must fail explicitly rather
            // than silently stop checking previous grants or consume all RAM.
            if (blocks_.size()==(1u<<20))
                throw std::runtime_error("remote: attempt-window allocation receipt limit reached");
            blocks_.emplace_back(first,end);
        }
        granted_+=count;
    }

    void Finish(std::uint64_t completed, std::optional<std::uint64_t> winner, bool stopSent) const {
        if (limit_ && (completed>*limit_ || (!stopSent && completed!=*limit_)))
            throw std::runtime_error("remote: incomplete or excessive attempt-window share");
        if (dynamic_ && completed>granted_)
            throw std::runtime_error("remote: attempt count exceeds this job's grants");
        if (!winner) return;
        const auto id=*winner;
        if (!completed) throw std::runtime_error("remote: winner without a completed attempt");
        if (dynamic_) {
            const auto upper=std::upper_bound(blocks_.begin(),blocks_.end(),id,
                    [](std::uint64_t v,const auto &range){return v<range.first;});
            if (upper==blocks_.begin() || id >= std::prev(upper)->second)
                throw std::runtime_error("remote: winner ordinal not granted to this job");
        } else {
            // On a genuine stop, nested native threads can complete an ID
            // from the far end of this fixed share before an earlier one.
            const auto extent=(stopSent && limit_) ? *limit_ : completed;
            if (id<first_ || (id-first_)%stride_ || (id-first_)/stride_>=extent)
                throw std::runtime_error("remote: winner ordinal outside its assigned share");
        }
    }

private:
    std::optional<std::uint64_t> limit_;
    std::uint64_t first_,stride_;
    bool dynamic_;
    std::uint64_t granted_{};
    std::vector<std::pair<std::uint64_t,std::uint64_t>> blocks_;
};
}  // namespace forevertas::app::remote
#endif
