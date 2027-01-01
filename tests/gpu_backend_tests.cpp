#include "physics_backend.h"
#include "searches/cuda_calibration_safety.h"

#include <iostream>

int main() {
    static_assert(forevertas::kAuxiliarySimulationBackend ==
                  forevertas::PhysicsBackend::OptimizedCpu,
                  "winner verification and previews must remain optimized CPU");
    using namespace forevertas;
    using forevervalidator::SimulationBackend;
    bool okay = true;
    const auto check = [&](bool condition, const char *message) {
        if (!condition) {
            std::cerr << message << '\n';
            okay = false;
        }
    };
    check(!IsGpuBackend(PhysicsBackend::Reference) &&
                  !IsGpuBackend(PhysicsBackend::OptimizedCpu) &&
                  !IsGpuBackend(PhysicsBackend::MultiThreadedCpu),
          "CPU backends must not use GPU search dispatch");
    // GPU backends exist in every build; whether one runs is the GPU module's
    // question (app/compute_modules)
    check(ParsePhysicsBackend("cuda") == PhysicsBackend::Cuda &&
                  IsGpuBackend(PhysicsBackend::Cuda) &&
                  ToForeverValidatorBackend(PhysicsBackend::Cuda) ==
                          SimulationBackend::Cuda,
          "CUDA must resolve to CUDA");
    check(!ParsePhysicsBackend("vulkan"), "the removed Vulkan backend is selectable");
    check(ParsePhysicsBackend("hip") == PhysicsBackend::Hip &&
                  IsGpuBackend(PhysicsBackend::Hip) &&
                  ToForeverValidatorBackend(PhysicsBackend::Hip) ==
                          SimulationBackend::Hip,
          "HIP must resolve to HIP, not CUDA or CPU");

    CudaCalibrationSafetyPlanner planner;
    CudaCalibrationBatchProfile profile;
    profile.batchSize = 1u;
    profile.batchCapacity = 1u;
    profile.residentDeviceBytes = 64ull * 1024 * 1024;
    profile.kernelMilliseconds = 1.0;
    planner.Observe(profile);
    CudaCalibrationDeviceLimits limits;
    limits.totalMemoryBytes = 8ull * 1024 * 1024 * 1024;
    limits.freeMemoryBytes = limits.totalMemoryBytes;
    check(!planner.Evaluate(2u, 1u, limits).safe,
          "CUDA must still reject missing execution/occupancy limits");
    limits.requireCudaExecutionLimits = false;
    check(planner.Evaluate(2u, 1u, limits).safe,
          "HIP memory calibration incorrectly required CUDA counters");
    limits.freeMemoryBytes = 0;
    check(!planner.Evaluate(2u, 1u, limits).safe,
          "HIP calibration bypassed memory safety");
    limits.freeMemoryBytes = limits.totalMemoryBytes;
    check(!planner.Evaluate(UINT32_MAX, 1, limits).safe, "huge manual capacity passed the shared planner");
    CudaCalibrationSafetyPlanner cachedWorkspace;
    auto cached = profile;
    cached.reservationBytesPerCandidate = 1024 * 1024;
    cachedWorkspace.Observe(cached);
    cached.batchCapacity = cached.batchSize = 2;
    cachedWorkspace.Observe(cached);
    check(cachedWorkspace.Evaluate(256, 1, limits).safe &&
          !cachedWorkspace.Evaluate(UINT32_MAX, 1, limits).safe,
          "cached workspace yielded a zero slope or scaled fixed scene bytes");
    profile.kernelMilliseconds = 60000;
    planner.Observe(profile);
    check(planner.Evaluate(1, 1, limits).safe &&
          planner.Evaluate(8, 1, limits).safe,
          "slow GPU work was rejected by an application time limit");

    // what fits in the card's memory: 10 MiB kept and 1 MiB per attempt,
    // measured at 1 and 101 attempts
    CudaCalibrationSafetyPlanner sizing;
    check(!sizing.LargestFittingBatch(1000u, 1ull << 30), "a batch fit before any was measured");
    CudaCalibrationBatchProfile small;
    small.batchSize = small.batchCapacity = 1u;
    small.residentDeviceBytes = 11ull << 20;
    sizing.Observe(small);
    CudaCalibrationBatchProfile large = small;
    large.batchSize = large.batchCapacity = 101u;
    large.residentDeviceBytes = 111ull << 20;
    sizing.Observe(large);
    // ((10 + n) MiB, 15% more) in 300 MiB: 250; without the 15%, 290
    check(sizing.LargestFittingBatch(1000u, 300ull << 20) == 250u &&
                  sizing.LargestFittingBatch(100u, 300ull << 20) == 100u &&
                  sizing.LargestFittingBatch(1000u, 1ull << 20) == 0u &&
                  sizing.LargestFittingBatch(UINT32_MAX, 300ull << 20) == 250u &&
                  sizing.LargestFittingBatch(1000u, 300ull << 20, false) == 290u,
          "the largest batch that fits was not the one the memory holds");
    // a step between the smallest sessions (buffers rounded up) does not
    // make every attempt of a large one look dearer: 2 MiB at 1, 3 at 2, 102
    // at 1001 is 0.1 MiB per attempt
    CudaCalibrationSafetyPlanner stepped;
    CudaCalibrationBatchProfile one;
    one.batchSize = one.batchCapacity = 1u;
    one.residentDeviceBytes = 2ull << 20;
    stepped.Observe(one);
    CudaCalibrationBatchProfile two = one;
    two.batchSize = two.batchCapacity = 2u;
    two.residentDeviceBytes = 3ull << 20;
    stepped.Observe(two);
    CudaCalibrationBatchProfile many = one;
    many.batchSize = many.batchCapacity = 1001u;
    many.residentDeviceBytes = 102ull << 20;
    stepped.Observe(many);
    check(stepped.LargestFittingBatch(100000u, 200ull << 20) == 1720u,
          "small sessions' steps made a large session's attempts look dearer");
    // where FV says what a candidate and a lane take: 10 MiB kept, 0.1 MiB a
    // candidate, 1 MiB a lane of at most 100, measured at one candidate
    CudaCalibrationSafetyPlanner stated;
    CudaCalibrationBatchProfile base;
    base.batchSize = base.batchCapacity = base.lanes = 1u;
    base.mostLanes = 100u;
    base.bytesPerCandidate = (1u << 20) / 10u;
    base.bytesPerLane = 1u << 20;
    base.residentDeviceBytes = (11ull << 20) + base.bytesPerCandidate;
    base.kernelMilliseconds = 1.0;
    stated.Observe(base);
    // 10 + 100 + 0.1 n MiB in 210 MiB: 1000 (one more for the rounding), and
    // with 15% on all of it 726; below the lanes' most, 1.1 MiB each
    check(stated.LargestFittingBatch(100000u, 210ull << 20, false) == 1000u &&
                  stated.LargestFittingBatch(100000u, 210ull << 20, true) == 726u &&
                  stated.LargestFittingBatch(100000u, 65ull << 20, false) == 50u,
          "the lanes' scratch memory was counted for every candidate");
    base.batchSize = base.batchCapacity = 1000u;
    base.lanes = 100u;
    base.residentDeviceBytes = (110ull << 20) + 1000u * std::uint64_t{base.bytesPerCandidate};
    stated.Observe(base);
    // grown in place: the old candidates' buffers stay until the new ones are
    // there, the lanes' are kept: 0.1 MiB each and 15%
    CudaCalibrationDeviceLimits grown;
    grown.requireCudaExecutionLimits = false;
    grown.totalMemoryBytes = 2ull << 30;
    grown.freeMemoryBytes = 308ull << 20;   // (a quarter of it stays free)
    check(stated.Evaluate(2000u, 1000u, grown).safe && !stated.Evaluate(2020u, 1000u, grown).safe &&
                  stated.LargestFittingBatch(100000u, 200ull << 20, false, true) == 2000u,
          "a session's growth was not told from a new session");
    return okay ? 0 : 1;
}
