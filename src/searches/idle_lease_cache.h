#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace forevertas {

// Mutable simulations cannot be lent to two searches at once. Keep several copies
// of one key when necessary but never more than 'kept' idle objects. Destroy large
// objects outside the cache mutex, including when a device is explicitly dropped.
template<class Key, class Value>
class IdleLeaseCache final {
    struct Slot { std::shared_ptr<Value> value; std::uint64_t used = 0; };
    struct State {
        explicit State(std::size_t n) : kept(n) {}
        std::mutex mutex;
        std::map<std::pair<Key, std::size_t>, Slot> slots;
        std::size_t kept;
        std::uint64_t uses = 0;
        void trim() {
            for (;;) {
                // Node extraction needs no allocations in a lease destructor. The last
                // owner of a heavyweight simulation is destroyed after unlocking.
                typename decltype(slots)::node_type victim;
                {
                    std::lock_guard lock(mutex);
                    std::size_t idle = 0;
                    auto oldest = slots.end();
                    for (auto it = slots.begin(); it != slots.end(); ++it) {
                        if (it->second.value.use_count() != 1) continue;
                        ++idle;
                        if (oldest == slots.end() || it->second.used < oldest->second.used) oldest = it;
                    }
                    if (idle <= kept) return;
                    victim = slots.extract(oldest);
                }
            }
        }
    };
public:
    class Lease final {
    public:
        Lease(Lease &&) = default;
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Value *operator->() const { return value_.get(); }
        Value &operator*() const { return *value_; }
        ~Lease() {
            if (!state_) return;
            value_.reset();
            state_->trim();
        }
    private:
        friend class IdleLeaseCache;
        Lease(std::shared_ptr<State> state, std::shared_ptr<Value> value)
            : state_(std::move(state)), value_(std::move(value)) {}
        std::shared_ptr<State> state_;
        std::shared_ptr<Value> value_;
    };

    explicit IdleLeaseCache(std::size_t kept) : state_(std::make_shared<State>(kept)) {}
    Lease acquire(const Key &key) {
        std::lock_guard lock(state_->mutex);
        for (std::size_t copy = 0;; ++copy) {
            auto &slot = state_->slots[{key, copy}];
            if (slot.value && slot.value.use_count() > 1) continue;
            if (!slot.value) slot.value = std::make_shared<Value>();
            slot.used = ++state_->uses;
            return Lease(state_, slot.value);
        }
    }
    template<class Predicate> void dropIf(Predicate match) {
        decltype(state_->slots) retire;
        std::lock_guard lock(state_->mutex);
        for (auto it = state_->slots.begin(); it != state_->slots.end();) {
            if (!match(it->first.first)) { ++it; continue; }
            retire.insert(state_->slots.extract(it++));
        }
    }
private:
    std::shared_ptr<State> state_;
};

} // namespace forevertas
