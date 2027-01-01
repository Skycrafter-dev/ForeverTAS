#ifndef FOREVERTAS_SEARCHES_WINDOW_CLOCK_EVIDENCE_H
#define FOREVERTAS_SEARCHES_WINDOW_CLOCK_EVIDENCE_H
#include "conditions/condition_program.h"
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>
namespace forevertas {
// The native scoring judge's clock, NOT replay race time. Exact CPU can see
// a different clock value every tick. A native GPU batch has one value.
struct WindowClockEvidence {
    static constexpr std::size_t kMaxSamples=32768;
    std::uint64_t ordinal{};
    double restart{}, improvement{};
    bool batch = false, tooLong = false;
    std::vector<std::pair<std::uint32_t,double>> observations;
    void record(std::uint32_t tick, const ConditionExecutionContext& c) {
        if (tooLong) return;
        if (observations.empty()) {
            ordinal=c.iterations; restart=c.lastRestartTimeSeconds; improvement=c.lastImprovementTimeSeconds;
        } else if (ordinal!=c.iterations || restart!=c.lastRestartTimeSeconds || improvement!=c.lastImprovementTimeSeconds ||
                   tick<=observations.back().first) throw std::runtime_error("inconsistent attempt-clock sequence");
        if (observations.size()==kMaxSamples) { tooLong=true; return; }
        observations.emplace_back(tick,c.currentTimeSeconds);
    }
    void apply(std::uint32_t tick, ConditionExecutionContext& c) const {
        if (tooLong || observations.empty() || c.iterations!=ordinal)
            throw std::runtime_error("missing or mismatched attempt-clock evidence");
        auto i=observations.begin();
        if (!batch) {
            i=std::lower_bound(i,observations.end(),tick,
                [](const auto& pair,std::uint32_t t){return pair.first<t;});
            if (i==observations.end() || i->first!=tick)
                throw std::runtime_error("attempt clock has no observation at the replay tick");
        }
        c.currentTimeSeconds=i->second; c.lastRestartTimeSeconds=restart; c.lastImprovementTimeSeconds=improvement;
    }
};
}
#endif
