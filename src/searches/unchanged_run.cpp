#include "searches/unchanged_run.h"

#include "searches/search_runner.h"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

namespace forevertas {
namespace {

// More states save fewer ticks each and take memory.
constexpr std::uint64_t kKeptStates = 64u;
// Of the ticks that targets and conditions read, about 13 MB.
constexpr std::uint64_t kKeptViews = 16384u;
// Inputs that are replaced again at once are not worth a run of their own.
constexpr std::uint32_t kAttemptsBeforeRun = 2u;

template<typename Result>
auto Require(Result result, const char *operation) {
    if (!result) {
        throw std::runtime_error(std::string(operation) + " failed: " + result.Error().diagnostic);
    }
    return std::move(result).Value();
}

void CheckCancellation(const SearchRunControl *control) {
    if (control != nullptr && control->cancellationRequested && control->cancellationRequested()) {
        throw SearchCancelled();
    }
}

}  // namespace

UnchangedRun::UnchangedRun(const State &branch,
                           std::uint64_t branchTimeMs,
                           std::uint64_t firstViewMs,
                           std::uint64_t lastTimeMs,
                           std::uint32_t tickDurationMs,
                           bool recordsContactChecks)
    : branch_(branch), branchTimeMs_(branchTimeMs), firstViewMs_(firstViewMs), tickDurationMs_(tickDurationMs),
      recordsContactChecks_(recordsContactChecks) {
    lastTimeMs = std::min(lastTimeMs, firstViewMs + kKeptViews * tickDurationMs);
    const std::uint64_t ticks = lastTimeMs > branchTimeMs ? (lastTimeMs - branchTimeMs) / tickDurationMs : 0u;
    const std::uint64_t ticksPerStep = std::max<std::uint64_t>(1u, (ticks + kKeptStates - 1u) / kKeptStates);
    stepMs_ = ticksPerStep * tickDurationMs;
    lastStep_ = static_cast<std::size_t>(ticks / ticksPerStep);
}

void UnchangedRun::SetInputs(const Inputs &inputs) {
    inputs_ = inputs;
    attempts_ = 0u;
    states_.clear();
    views_.clear();
    ended_ = false;
}

std::uint64_t UnchangedRun::Start(Sandbox &sandbox, std::int64_t changedMs, const SearchRunControl *control) {
    // An input counts from the tick at its time on.
    const std::int64_t unchangedMs = changedMs - 1 - static_cast<std::int64_t>(branchTimeMs_);
    std::size_t step = unchangedMs <= 0
            ? 0u
            : std::min(lastStep_, static_cast<std::size_t>(static_cast<std::uint64_t>(unchangedMs) / stepMs_));
    if (step >= states_.size() && !ended_) {
        if (attempts_ < kAttemptsBeforeRun) {
            ++attempts_;
        } else {
            DriveTo(sandbox, step, control);
        }
    }
    step = states_.empty() ? 0u : std::min(step, states_.size() - 1u);
    Require(sandbox.RestoreState(states_.empty() ? branch_ : states_[step]), "restoring an attempt's start");
    return branchTimeMs_ + step * stepMs_;
}

void UnchangedRun::DriveTo(Sandbox &sandbox, std::size_t step, const SearchRunControl *control) {
    if (states_.empty()) {
        Require(sandbox.RestoreState(branch_), "restoring the unchanged run");
        Require(sandbox.ReplaceInputs(inputs_), "applying the unchanged inputs");
        if (branchTimeMs_ == firstViewMs_) {
            views_.emplace_back(Require(sandbox.ReadState(), "reading the branch"));
        }
        states_.push_back(Require(sandbox.CaptureState(), "keeping a state of the unchanged run"));
        if (step == 0u) return;
    } else {
        Require(sandbox.RestoreState(states_.back()), "restoring the unchanged run");
    }
    std::uint64_t timeMs = branchTimeMs_ + (states_.size() - 1u) * stepMs_;
    while (states_.size() <= step) {
        CheckCancellation(control);
        const std::uint64_t endMs = timeMs + stepMs_;
        bool ended = false;
        while (timeMs < endMs && !ended) {
            const bool isSeen = timeMs + tickDurationMs_ >= firstViewMs_;
            const std::uint64_t untilMs = isSeen ? timeMs + tickDurationMs_
                                                 : std::min(endMs, firstViewMs_ - tickDurationMs_);
            if (recordsContactChecks_) sandbox.SetRecordContactChecks(isSeen);
            std::optional<View> view(std::in_place);
            Require(sandbox.AdvanceTicks(static_cast<std::uint32_t>((untilMs - timeMs) / tickDurationMs_), *view),
                    "advancing the unchanged run");
            ended = view->raceCompleted || view->raceGivenUp;
            if (isSeen) views_.push_back(std::move(view));
            timeMs = untilMs;
        }
        if (ended) {
            // (views past the last state are never asked for)
            ended_ = true;
            return;
        }
        states_.push_back(Require(sandbox.CaptureState(), "keeping a state of the unchanged run"));
    }
}

}  // namespace forevertas
