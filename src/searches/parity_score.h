// Whether a graphics card's score is the CPU's. Two targets add a large number
// to what they measure (a distance to a trigger: 1e12, and 1e6 for each
// checkpoint before it; a missed gate: 1e7, and 1e6 for each gate not passed),
// next to which any difference in metres looks small: what they measure is
// compared by itself.
#pragma once

#include <algorithm>
#include <cmath>

namespace forevertas {

inline bool ParityAgrees(double cpu, double gpu) {
    return std::isfinite(cpu) && std::isfinite(gpu) &&
            std::abs(cpu - gpu) <= std::max(1e-5, std::abs(gpu) * 1e-5);
}

// base: where the target's added numbers begin (0: it adds none).
// resolution: the smallest difference that counts, at least a step or two of a
// double of that size.
inline bool ParityScoreAgrees(double cpu, double gpu, double base, double resolution) {
    if (base == 0.0 || (cpu < base && gpu < base)) return ParityAgrees(cpu, gpu);
    if (!std::isfinite(cpu) || !std::isfinite(gpu) || cpu < base || gpu < base) return false;
    constexpr double kStep = 1e6;
    const double cpuSteps = std::floor((cpu - base) / kStep), gpuSteps = std::floor((gpu - base) / kStep);
    const double cpuRest = (cpu - base) - cpuSteps * kStep, gpuRest = (gpu - base) - gpuSteps * kStep;
    return cpuSteps == gpuSteps &&
            std::abs(cpuRest - gpuRest) <= std::max(resolution, std::abs(gpuRest) * 1e-5);
}

inline bool DistanceParityAgrees(double cpu, double gpu) { return ParityScoreAgrees(cpu, gpu, 1e12, 2.5e-4); }
inline bool GateParityAgrees(double cpu, double gpu) { return ParityScoreAgrees(cpu, gpu, 1e7, 1e-3); }

}  // namespace forevertas
