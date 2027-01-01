#ifndef FOREVERTAS_SEARCHES_UNCHANGED_RUN_H
#define FOREVERTAS_SEARCHES_UNCHANGED_RUN_H

#include <forevervalidator/experimental/physics_sandbox.h>

#include <cstdint>
#include <optional>
#include <vector>

namespace forevertas {

struct SearchRunControl;

// The run of the inputs that a thread's attempts change. An attempt drives as
// it does up to its first changed input, so it starts at the last state kept
// before that, and what a target or a condition reads of the ticks it skips
// is here too.
class UnchangedRun final {
public:
    using Sandbox = forevervalidator::experimental::PhysicsSandbox;
    using State = forevervalidator::experimental::PhysicsSandboxState;
    using View = forevervalidator::experimental::PhysicsSandboxStateView;
    using Inputs = std::vector<forevervalidator::experimental::PhysicsSandboxInputEvent>;

    // The run starts at the branch, and a state is kept every few ticks until
    // no attempt changes anything any more (lastTimeMs). Views are kept from
    // firstViewMs.
    UnchangedRun(const State &branch,
                 std::uint64_t branchTimeMs,
                 std::uint64_t firstViewMs,
                 std::uint64_t lastTimeMs,
                 std::uint32_t tickDurationMs,
                 bool recordsContactChecks);

    // The attempts change these inputs from here on.
    void SetInputs(const Inputs &inputs);

    // Brings the sandbox to where an attempt whose inputs change first at
    // changedMs starts, and returns that time. The sandbox then has these
    // inputs if HoldsInputs(), else the branch's.
    std::uint64_t Start(Sandbox &sandbox, std::int64_t changedMs, const SearchRunControl *control);

    bool HoldsInputs() const { return !states_.empty(); }

    // The state at a time from firstViewMs through the last Start()'s.
    const std::optional<View> &At(std::uint64_t timeMs) const {
        return views_[static_cast<std::size_t>((timeMs - firstViewMs_) / tickDurationMs_)];
    }

private:
    void DriveTo(Sandbox &sandbox, std::size_t step, const SearchRunControl *control);

    const State &branch_;
    std::uint64_t branchTimeMs_ = 0u;
    std::uint64_t firstViewMs_ = 0u;
    std::uint32_t tickDurationMs_ = 0u;
    bool recordsContactChecks_ = false;
    std::uint64_t stepMs_ = 0u;
    std::size_t lastStep_ = 0u;
    Inputs inputs_;
    std::uint32_t attempts_ = 0u;
    // The state after so many steps of stepMs_ from the branch on.
    std::vector<State> states_;
    // The race ends in the step after these.
    bool ended_ = false;
    std::vector<std::optional<View>> views_;
};

}  // namespace forevertas

#endif
