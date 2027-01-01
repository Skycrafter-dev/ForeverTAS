#ifndef FOREVERTAS_SEARCHES_CUDA_CALIBRATION_SAFETY_H
#define FOREVERTAS_SEARCHES_CUDA_CALIBRATION_SAFETY_H

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace forevertas {

struct CudaCalibrationDeviceLimits {
    std::uint64_t totalMemoryBytes = 0u;
    std::uint64_t freeMemoryBytes = 0u;
    std::uint32_t maximumThreadsPerBlock = 0u;
    std::uint32_t maximumGridDimensionX = 0u;
    std::uint32_t registersPerBlock = 0u;
    std::uint32_t registersPerMultiprocessor = 0u;
    std::uint32_t maximumThreadsPerMultiprocessor = 0u;
    std::uint32_t maximumBlocksPerMultiprocessor = 0u;
    std::uint32_t multiprocessorCount = 0u;
    // The driver ends a GPU run that takes too long (Windows: ~2 s on a card
    // that shows the desktop; the whole driver resets, the screens go black).
    bool kernelWatchdog = false;
    // What this search holds of the card already (counted in the memory that is its own to use).
    std::uint64_t heldMemoryBytes = 0u;
    // Strict CUDA launch validation; HIP supplies memory limits only.
    bool requireCudaExecutionLimits = true;
};

struct CudaCalibrationBatchProfile {
    std::uint32_t batchSize = 0u;
    std::uint32_t batchCapacity = 0u;
    std::uint64_t residentDeviceBytes = 0u;
    double kernelMilliseconds = 0.0;
    std::uint32_t simulationThreadsPerBlock = 0u;
    std::uint32_t simulationRegistersPerThread = 0u;
    std::uint64_t simulationLocalBytesPerThread = 0u;
    std::uint32_t simulationActiveBlocksPerMultiprocessor = 0u;
    double simulationTheoreticalOccupancy = 0.0;
    std::uint64_t reservationBytesPerCandidate = 0u;
    // How residentDeviceBytes grows with the capacity, where FV says it (0:
    // it does not, and the profiles' differences tell): so much for each
    // candidate, and scratch memory for each lane, of which a session has as
    // many as candidates but no more than mostLanes.
    std::uint64_t bytesPerCandidate = 0u;
    std::uint64_t bytesPerLane = 0u;
    // What the session holds with a capacity of 1, 2, 4 ... candidates (0: not
    // told); it grows in place, so that only the difference is needed.
    std::array<std::uint64_t, 24> sessionBytes{};
    std::uint32_t lanes = 0u;
    std::uint32_t mostLanes = 0u;
};

struct CudaCalibrationSafetyDecision {
    bool safe = false;
    std::string reason;
    std::uint64_t requiredTransientBytes = 0u;
    std::uint64_t reservedMemoryHeadroomBytes = 0u;
    double predictedKernelMilliseconds = 0.0;
};

// What FV leaves free of a card when it allocates (its gpu_memory_budget.h): 15% of it; where others hold most of it, at least 64 MiB and a
// quarter of `ours`, what is free now and what the search holds.
std::uint64_t GpuMemoryKeptFree(std::uint64_t totalBytes, std::uint64_t ours);

class CudaCalibrationSafetyPlanner final {
  public:
    void Observe(const CudaCalibrationBatchProfile &profile);
    CudaCalibrationSafetyDecision Evaluate(
            std::uint32_t candidateBatchSize,
            std::uint32_t currentBatchCapacity,
            const CudaCalibrationDeviceLimits &limits) const;
    // The largest batch, up to `upTo`, whose session (made anew) fits in
    // `usableBytes`, from the batches measured so far; 0 when none fits,
    // nothing when none was measured. `cautious`: 15% more for each session
    // (FV adds that to the allocation where the memory runs out). `growth`:
    // a session grown in place (what it keeps is held already).
    std::optional<std::uint32_t> LargestFittingBatch(
            std::uint32_t upTo, std::uint64_t usableBytes, bool cautious = true, bool growth = false) const;
    // The free memory that a search needs before it starts, for so many attempts at once beside 'stackBytes', what the kernels' stacks take
    // of it: in steps of 64 MiB. 0: not known.
    std::uint64_t BytesToStart(std::uint32_t attempts, std::uint64_t stackBytes, std::uint64_t totalBytes) const;

  private:
    const CudaCalibrationBatchProfile &
    ProfileForBatchSize(std::uint32_t candidateBatchSize) const;
    std::uint64_t EstimateTransientReservationBytes(
            std::uint32_t candidateBatchSize, std::uint32_t currentBatchCapacity) const;
    // What sessions of this capacity hold by FV's own figures, the most of
    // the profiles that have them (nothing when one has none). grownFrom:
    // only what growing in place from that capacity takes beside it (the old
    // buffers go once the new ones are there; the lanes' stay if as many do).
    std::optional<double> StatedBytes(std::uint32_t capacity, std::uint32_t grownFrom) const;
    std::uint64_t
    EstimateResidentBytes(std::uint32_t candidateBatchSize) const;
    double
    PredictKernelMilliseconds(std::uint32_t candidateBatchSize) const;

    std::vector<CudaCalibrationBatchProfile> profiles_;
};

}  // namespace forevertas

#endif
