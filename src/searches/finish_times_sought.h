#ifndef FOREVERTAS_SEARCHES_FINISH_TIMES_SOUGHT_H
#define FOREVERTAS_SEARCHES_FINISH_TIMES_SOUGHT_H

#include "evaluators/iteration_evaluator.h"

#include <forevervalidator/experimental/physics_sandbox.h>

#include <cstdint>
#include <optional>

namespace forevertas {

// While a search looks only for improvements, and simulates each it finds
// again: only finish times that could be one are worked out.
class FinishTimesSought {
public:
    explicit FinishTimesSought(forevervalidator::experimental::PhysicsSandbox &sandbox) : sandbox_(sandbox) {}
    ~FinishTimesSought() { SeekAll(); }
    FinishTimesSought(const FinishTimesSought &) = delete;
    FinishTimesSought &operator=(const FinishTimesSought &) = delete;

    // comparesHere: a sample no better than the incumbent is of no use to
    // anyone else.
    void SeekBetter(const IterationEvaluator &evaluator, const EvaluationSample &incumbent, bool comparesHere) {
        const std::uint64_t latestNs = evaluator.LatestFinishTimeNs(incumbent);
        if (latestNs != 0u && !comparesHere) {
            SeekAll();
            return;
        }
        sandbox_.SetLatestFinishTimeNs(latestNs);
        isLimited_ = true;
    }

    void SeekAll() {
        if (isLimited_) sandbox_.SetLatestFinishTimeNs(std::nullopt);
        isLimited_ = false;
    }

private:
    forevervalidator::experimental::PhysicsSandbox &sandbox_;
    bool isLimited_ = false;
};

}  // namespace forevertas

#endif
