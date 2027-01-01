#ifndef FOREVERTAS_EVALUATORS_DISTANCE_TARGET_EVALUATOR_H
#define FOREVERTAS_EVALUATORS_DISTANCE_TARGET_EVALUATOR_H

#include "evaluators/iteration_evaluator.h"
#include "searches/option_configuration.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace forevertas {

OptionSettings DefaultDistanceTargetOptionSettings();
std::optional<std::string> ValidateDistanceTargetOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);
std::unique_ptr<IterationEvaluator> CreateDistanceTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);

// The score of a run that did not reach the target: how many checkpoints (and
// laps' finishes) it still had to take before it, and how near it came then.
struct DistanceTargetMiss {
    std::uint32_t before = 0u;
    double metres = 0.0;   // below 0: overlapping without the game counting it
};
// None: the score is the time the target was reached.
std::optional<DistanceTargetMiss> DistanceTargetMissOf(double score);
// " (2 checkpoints before it)"; nothing for none.
std::string CheckpointsBeforeText(std::uint32_t before);

// A compiled real-track distance expression. Negative indices identify
// Finish or any checkpoint; nonnegative indices are physical map slots.
class CarTriggerDistances {
public:
    static constexpr int kFinish = -2;
    static constexpr int kAnyCheckpoint = -1;

    static std::shared_ptr<const CarTriggerDistances> Prepare(
            const forevervalidator::experimental::PhysicsSandboxSceneView &scene);
    bool Has(int slot) const noexcept;
    // Of the state it reads what PhysicsSandboxTicks::Read gives with
    // KeepWheelShapes. A distance above enough may only be told to be above it.
    std::optional<double> Measure(
            int slot, const forevervalidator::experimental::PhysicsSandboxStateView &state,
            double enough = std::numeric_limits<double>::infinity()) const;

private:
    struct Data;
    explicit CarTriggerDistances(std::shared_ptr<const Data> data);
    std::shared_ptr<const Data> data_;
};

// Shortest distance between the car's collision shapes (car-local
// ellipsoids, placed with the car's pose) and a trigger surface, for a car
// near it; 0 when they touch. carScale: how many times its usual size it is.
double CarDistanceToTriangles(
        const std::vector<forevervalidator::experimental::PhysicsSandboxEllipsoid>
                &carEllipsoids,
        const std::vector<
                forevervalidator::experimental::PhysicsSandboxCollisionTriangle>
                &triangles,
        const forevervalidator::experimental::PhysicsSandboxCarState &car,
        const forevervalidator::Vector3 &carScale = {1.0f, 1.0f, 1.0f});

}  // namespace forevertas

#endif
