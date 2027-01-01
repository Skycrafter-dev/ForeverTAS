#include "searches/cuda_calibration_safety.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace forevertas {
namespace {

constexpr std::uint64_t kMinimumMemoryHeadroomBytes =
        512ull * 1024ull * 1024ull;
// Where others hold most of the card.
constexpr std::uint64_t kLeastMemoryHeadroomBytes = 64ull * 1024ull * 1024ull;
// What stays free beside what the card already holds for others (the
// desktop, other programs): growth room for them and the driver.
constexpr double kMemoryHeadroomFraction = 0.06;
constexpr double kAllocationEstimateMargin = 1.15;
constexpr double kGridLimitFraction = 0.90;
constexpr double kKernelPredictionMargin = 1.25;

std::uint64_t SaturatingCeil(double value) {
    if (!std::isfinite(value) || value <= 0.0) {
        return 0u;
    }
    if (value >= static_cast<double>(
                         std::numeric_limits<std::uint64_t>::max())) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return static_cast<std::uint64_t>(std::ceil(value));
}

CudaCalibrationSafetyDecision Unsafe(std::string reason) {
    CudaCalibrationSafetyDecision result;
    result.reason = std::move(reason);
    return result;
}

std::uint64_t SaturatingAdd(std::uint64_t left, std::uint64_t right) {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return left + right;
}

}  // namespace

void CudaCalibrationSafetyPlanner::Observe(
        const CudaCalibrationBatchProfile &profile) {
    if (profile.batchSize == 0u || profile.batchCapacity == 0u ||
        profile.residentDeviceBytes == 0u) {
        return;
    }
    const auto existing = std::find_if(
            profiles_.begin(),
            profiles_.end(),
            [&profile](const CudaCalibrationBatchProfile &candidate) {
                return candidate.batchCapacity ==
                               profile.batchCapacity &&
                       candidate.batchSize == profile.batchSize;
            });
    if (existing == profiles_.end()) {
        profiles_.push_back(profile);
        return;
    }
    existing->residentDeviceBytes = std::max(
            existing->residentDeviceBytes,
            profile.residentDeviceBytes);
    existing->reservationBytesPerCandidate = std::max(
            existing->reservationBytesPerCandidate, profile.reservationBytesPerCandidate);
    existing->bytesPerCandidate = std::max(existing->bytesPerCandidate, profile.bytesPerCandidate);
    existing->bytesPerLane = std::max(existing->bytesPerLane, profile.bytesPerLane);
    existing->sessionBytes = profile.sessionBytes;
    existing->lanes = profile.lanes;
    existing->mostLanes = profile.mostLanes;
    existing->kernelMilliseconds = std::max(
            existing->kernelMilliseconds,
            profile.kernelMilliseconds);
    existing->simulationThreadsPerBlock =
            profile.simulationThreadsPerBlock;
    existing->simulationRegistersPerThread =
            profile.simulationRegistersPerThread;
    existing->simulationLocalBytesPerThread =
            profile.simulationLocalBytesPerThread;
    existing->simulationActiveBlocksPerMultiprocessor =
            profile.simulationActiveBlocksPerMultiprocessor;
    existing->simulationTheoreticalOccupancy =
            profile.simulationTheoreticalOccupancy;
}

std::uint64_t GpuMemoryKeptFree(std::uint64_t totalBytes, std::uint64_t ours) {
    return std::max(kLeastMemoryHeadroomBytes, std::min(totalBytes / 100u * 15u, ours / 4u));
}

CudaCalibrationSafetyDecision CudaCalibrationSafetyPlanner::Evaluate(
        std::uint32_t candidateBatchSize,
        std::uint32_t currentBatchCapacity,
        const CudaCalibrationDeviceLimits &limits) const {
    if (candidateBatchSize == 0u) {
        return Unsafe("CUDA batch size is zero");
    }
    if (profiles_.empty()) {
        return Unsafe(
                "CUDA calibration has no measured device profile");
    }
    // A size that ran in a session as large as this one takes nothing more
    // from the card: safe however little other programs leave free.
    const bool alreadyHeld =
            candidateBatchSize <= currentBatchCapacity &&
            std::any_of(profiles_.begin(), profiles_.end(),
                        [&](const CudaCalibrationBatchProfile &profile) {
                            return profile.batchSize >= candidateBatchSize;
                        });
    if (limits.totalMemoryBytes == 0u ||
        (limits.freeMemoryBytes == 0u && !alreadyHeld)) {
        return Unsafe("GPU memory limits are incomplete");
    }
    if (limits.requireCudaExecutionLimits) {
        if (limits.maximumThreadsPerBlock == 0u ||
            limits.maximumGridDimensionX == 0u ||
            limits.registersPerBlock == 0u ||
            limits.registersPerMultiprocessor == 0u ||
            limits.maximumThreadsPerMultiprocessor == 0u ||
            limits.maximumBlocksPerMultiprocessor == 0u ||
            limits.multiprocessorCount == 0u) {
            return Unsafe("CUDA device limits are incomplete");
        }

        const CudaCalibrationBatchProfile &profile =
                ProfileForBatchSize(candidateBatchSize);
        const std::uint32_t threads = profile.simulationThreadsPerBlock;
        const std::uint32_t registers =
                profile.simulationRegistersPerThread;
        const std::uint32_t activeBlocks =
                profile.simulationActiveBlocksPerMultiprocessor;
        const double occupancy = profile.simulationTheoreticalOccupancy;
        if (threads == 0u || threads > limits.maximumThreadsPerBlock) {
            return Unsafe(
                    "CUDA simulation block size exceeds the device limit");
        }
        if (registers == 0u ||
            static_cast<std::uint64_t>(registers) * threads >
                    limits.registersPerBlock) {
            return Unsafe(
                    "CUDA simulation register use exceeds the block limit");
        }
        if (activeBlocks == 0u ||
            activeBlocks > limits.maximumBlocksPerMultiprocessor ||
            static_cast<std::uint64_t>(activeBlocks) * threads >
                    limits.maximumThreadsPerMultiprocessor ||
            static_cast<std::uint64_t>(activeBlocks) * threads * registers >
                    limits.registersPerMultiprocessor) {
            return Unsafe(
                    "CUDA simulation occupancy exceeds multiprocessor "
                    "limits");
        }
        if (!std::isfinite(occupancy) || occupancy <= 0.0 ||
            occupancy > 1.0 + 1e-9) {
            return Unsafe("CUDA simulation occupancy is invalid");
        }

        const std::uint64_t blocks =
                (static_cast<std::uint64_t>(candidateBatchSize) + threads -
                 1u) /
                threads;
        const std::uint64_t safeGridLimit = static_cast<std::uint64_t>(
                static_cast<double>(limits.maximumGridDimensionX) *
                kGridLimitFraction);
        if (blocks == 0u || blocks > safeGridLimit) {
            return Unsafe(
                    "CUDA batch launch is too close to the grid dimension "
                    "limit");
        }
    }

    CudaCalibrationSafetyDecision result;
    // (never more than FV leaves: a card whose others leave little is searched with what there is)
    result.reservedMemoryHeadroomBytes = std::min(
            std::max(
                    kMinimumMemoryHeadroomBytes,
                    SaturatingCeil(
                            static_cast<double>(limits.totalMemoryBytes) *
                            kMemoryHeadroomFraction)),
            GpuMemoryKeptFree(limits.totalMemoryBytes, SaturatingAdd(limits.freeMemoryBytes, limits.heldMemoryBytes)));
    if (alreadyHeld) {
        result.predictedKernelMilliseconds =
                PredictKernelMilliseconds(candidateBatchSize);
        result.safe = true;
        return result;
    }
    if (limits.freeMemoryBytes <= result.reservedMemoryHeadroomBytes) {
        return Unsafe(
                "CUDA free memory is already inside the required "
                "headroom");
    }
    const std::uint64_t reservationBytes =
            candidateBatchSize > currentBatchCapacity
                    ? (currentBatchCapacity == 0u
                               ? EstimateResidentBytes(
                                         candidateBatchSize)
                               : EstimateTransientReservationBytes(
                                         candidateBatchSize, currentBatchCapacity))
                    : 0u;
    // (Not the kernels' stacks: the driver takes them for all threads that the card can run when a kernel is launched for the first time,
    // be it for one attempt, and keeps them. What is free now is free beside them.)
    result.requiredTransientBytes = reservationBytes;
    const std::uint64_t usableMemory =
            limits.freeMemoryBytes - result.reservedMemoryHeadroomBytes;
    if ((candidateBatchSize > currentBatchCapacity &&
         reservationBytes == 0u) ||
        result.requiredTransientBytes > usableMemory) {
        CudaCalibrationSafetyDecision unsafe = Unsafe(
                "CUDA batch execution or reservation would consume "
                "memory headroom");
        unsafe.requiredTransientBytes = result.requiredTransientBytes;
        unsafe.reservedMemoryHeadroomBytes =
                result.reservedMemoryHeadroomBytes;
        return unsafe;
    }

    result.predictedKernelMilliseconds =
            PredictKernelMilliseconds(candidateBatchSize);

    result.safe = true;
    return result;
}

std::optional<std::uint32_t> CudaCalibrationSafetyPlanner::LargestFittingBatch(
        std::uint32_t upTo, std::uint64_t usableBytes, bool cautious, bool growth) const {
    if (profiles_.empty()) return std::nullopt;
    // A session's memory along the line through the smallest and the largest
    // measured (the most each held): small sessions' steps (buffers rounded
    // up) would make every attempt look dearer than it is in a large one.
    const CudaCalibrationBatchProfile *smallest = &profiles_.front();
    const CudaCalibrationBatchProfile *largest = &profiles_.front();
    for (const CudaCalibrationBatchProfile &profile : profiles_) {
        const auto pick = [&profile](const CudaCalibrationBatchProfile *&kept, bool smaller) {
            if (profile.batchCapacity == kept->batchCapacity
                        ? profile.residentDeviceBytes > kept->residentDeviceBytes
                        : (profile.batchCapacity < kept->batchCapacity) == smaller)
                kept = &profile;
        };
        pick(smallest, true);
        pick(largest, false);
    }
    double perAttempt = static_cast<double>(largest->residentDeviceBytes) / largest->batchCapacity;
    double kept = 0.0;
    if (largest->batchCapacity > smallest->batchCapacity) {
        perAttempt = std::max(0.0, (static_cast<double>(largest->residentDeviceBytes) -
                                    static_cast<double>(smallest->residentDeviceBytes)) /
                                           (largest->batchCapacity - smallest->batchCapacity));
        kept = std::max(0.0, static_cast<double>(largest->residentDeviceBytes) - perAttempt * largest->batchCapacity);
    }
    const bool stated = StatedBytes(largest->batchCapacity, 0u).has_value();
    const auto sessionBytes = [&](std::uint32_t batch) {
        if (stated)
            return SaturatingCeil(*StatedBytes(batch, growth ? largest->batchCapacity : 0u) *
                                  (cautious ? kAllocationEstimateMargin : 1.0));
        return SaturatingCeil(((growth ? 0.0 : kept) + perAttempt * batch) *
                              (cautious ? kAllocationEstimateMargin : 1.0));
    };
    std::uint32_t fits = 0u;
    std::uint32_t over = upTo + 1u;
    if (upTo == std::numeric_limits<std::uint32_t>::max()) {
        if (sessionBytes(upTo) <= usableBytes) return upTo;
        over = upTo;
    }
    while (over - fits > 1u) {
        const std::uint32_t middle = fits + (over - fits) / 2u;
        if (sessionBytes(middle) <= usableBytes)
            fits = middle;
        else
            over = middle;
    }
    return fits;
}

std::uint64_t CudaCalibrationSafetyPlanner::BytesToStart(
        std::uint32_t attempts, std::uint64_t stackBytes, std::uint64_t totalBytes) const {
    constexpr std::uint64_t step = 64ull << 20u;
    for (std::uint64_t left = step; left <= totalBytes; left += step) {
        const std::uint64_t kept = GpuMemoryKeptFree(totalBytes, left);
        const std::optional<std::uint32_t> fits = left > kept ? LargestFittingBatch(attempts, left - kept) : 0u;
        if (!fits) return 0u;
        if (*fits >= attempts) return (left + stackBytes + step - 1u) / step * step;
    }
    return 0u;
}

std::optional<double> CudaCalibrationSafetyPlanner::StatedBytes(
        std::uint32_t capacity, std::uint32_t grownFrom) const {
    double most = 0.0;
    for (const CudaCalibrationBatchProfile &profile : profiles_) {
        if (profile.sessionBytes[0] != 0u) {
            // (between two of the sizes told on the line through them, beyond the last on its own)
            const auto held = [&profile](std::uint32_t size) {
                const std::size_t last = profile.sessionBytes.size() - 1u;
                std::size_t at = 0u;
                while (at + 1u < last && (std::uint64_t{2} << at) <= size) ++at;
                const double from = static_cast<double>(profile.sessionBytes[at]), to = static_cast<double>(profile.sessionBytes[at + 1u]);
                const double width = static_cast<double>(std::uint64_t{1} << at);
                return from + (to - from) * (static_cast<double>(size) - width) / width;
            };
            most = std::max(most, grownFrom == 0u ? held(capacity) : std::max(1.0, held(capacity) - held(grownFrom)));
            continue;
        }
        if (profile.bytesPerCandidate == 0u) return std::nullopt;
        const double perCandidate = static_cast<double>(profile.bytesPerCandidate);
        const double perLane = static_cast<double>(profile.bytesPerLane);
        const double lanes = std::min(capacity, profile.mostLanes);
        double bytes = 0.0;
        if (grownFrom != 0u) {
            bytes = perCandidate * capacity;
            if (lanes != static_cast<double>(std::min(grownFrom, profile.mostLanes))) bytes += perLane * lanes;
        } else {
            // (never less than its candidates and lanes alone)
            bytes = std::max(static_cast<double>(profile.residentDeviceBytes) +
                                     perCandidate * (static_cast<double>(capacity) - profile.batchCapacity) +
                                     perLane * (lanes - profile.lanes),
                             perCandidate * capacity + perLane * lanes);
        }
        most = std::max(most, bytes);
    }
    if (profiles_.empty()) return std::nullopt;
    return most;
}

const CudaCalibrationBatchProfile &
CudaCalibrationSafetyPlanner::ProfileForBatchSize(
        std::uint32_t candidateBatchSize) const {
    const CudaCalibrationBatchProfile *closest = &profiles_.front();
    std::uint64_t closestDistance =
            candidateBatchSize > closest->batchSize
                    ? static_cast<std::uint64_t>(
                              candidateBatchSize - closest->batchSize)
                    : static_cast<std::uint64_t>(
                              closest->batchSize - candidateBatchSize);
    for (const CudaCalibrationBatchProfile &profile : profiles_) {
        const std::uint64_t distance =
                candidateBatchSize > profile.batchSize
                        ? static_cast<std::uint64_t>(
                                  candidateBatchSize -
                                  profile.batchSize)
                        : static_cast<std::uint64_t>(
                                  profile.batchSize -
                                  candidateBatchSize);
        if (distance < closestDistance ||
            (distance == closestDistance &&
             profile.batchSize > closest->batchSize)) {
            closest = &profile;
            closestDistance = distance;
        }
    }
    return *closest;
}

std::uint64_t
CudaCalibrationSafetyPlanner::EstimateTransientReservationBytes(
        std::uint32_t candidateBatchSize, std::uint32_t currentBatchCapacity) const {
    if (const std::optional<double> stated = StatedBytes(candidateBatchSize, currentBatchCapacity))
        return SaturatingCeil(*stated * kAllocationEstimateMargin);
    double maximumBytesPerCandidate = 0.0;
    std::uint64_t fixedAllowance = 0;
    for (const auto &profile : profiles_)
    {
        maximumBytesPerCandidate = std::max(maximumBytesPerCandidate,
                static_cast<double>(profile.reservationBytesPerCandidate));
        fixedAllowance = std::max(fixedAllowance, profile.residentDeviceBytes);
    }
    if (maximumBytesPerCandidate > 0.0)
        return SaturatingAdd(SaturatingAdd(fixedAllowance, fixedAllowance),
                SaturatingCeil(maximumBytesPerCandidate * candidateBatchSize * kAllocationEstimateMargin));
    if (profiles_.size() == 1u) {
        maximumBytesPerCandidate =
                static_cast<double>(
                        profiles_.front().residentDeviceBytes) /
                profiles_.front().batchCapacity;
    }
    for (const CudaCalibrationBatchProfile &left : profiles_) {
        for (const CudaCalibrationBatchProfile &right : profiles_) {
            if (left.batchCapacity >= right.batchCapacity ||
                left.residentDeviceBytes > right.residentDeviceBytes) {
                continue;
            }
            maximumBytesPerCandidate = std::max(
                    maximumBytesPerCandidate,
                    static_cast<double>(
                            right.residentDeviceBytes -
                            left.residentDeviceBytes) /
                            (right.batchCapacity - left.batchCapacity));
        }
    }
    return SaturatingCeil(
            maximumBytesPerCandidate *
            static_cast<double>(candidateBatchSize) *
            kAllocationEstimateMargin);
}

std::uint64_t CudaCalibrationSafetyPlanner::EstimateResidentBytes(
        std::uint32_t candidateBatchSize) const {
    if (profiles_.empty()) {
        return 0u;
    }
    if (const std::optional<double> stated = StatedBytes(candidateBatchSize, 0u))
        return SaturatingCeil(*stated * kAllocationEstimateMargin);
    std::uint64_t reservationBound = 0;
    std::uint64_t retainedBytes = 0;
    for (const auto &profile : profiles_) {
        reservationBound = std::max(reservationBound, profile.reservationBytesPerCandidate);
        retainedBytes = std::max(retainedBytes, profile.residentDeviceBytes);
    }
    if (reservationBound != 0)
        return SaturatingAdd(retainedBytes, SaturatingCeil(
                static_cast<double>(reservationBound) * candidateBatchSize * kAllocationEstimateMargin));
    if (profiles_.size() == 1u) {
        const CudaCalibrationBatchProfile &profile = profiles_.front();
        return SaturatingCeil(
                static_cast<double>(profile.residentDeviceBytes) /
                profile.batchCapacity * candidateBatchSize *
                kAllocationEstimateMargin);
    }

    double maximumBytesPerCandidate = 0.0;
    for (const CudaCalibrationBatchProfile &left : profiles_) {
        for (const CudaCalibrationBatchProfile &right : profiles_) {
            if (left.batchCapacity >= right.batchCapacity ||
                left.residentDeviceBytes > right.residentDeviceBytes) {
                continue;
            }
            maximumBytesPerCandidate = std::max(
                    maximumBytesPerCandidate,
                    static_cast<double>(
                            right.residentDeviceBytes -
                            left.residentDeviceBytes) /
                            (right.batchCapacity - left.batchCapacity));
        }
    }
    double maximumFixedBytes = 0.0;
    for (const CudaCalibrationBatchProfile &profile : profiles_) {
        maximumFixedBytes = std::max(
                maximumFixedBytes,
                std::max(
                        0.0,
                        static_cast<double>(
                                profile.residentDeviceBytes) -
                                maximumBytesPerCandidate *
                                        profile.batchCapacity));
    }
    return SaturatingCeil(
            (maximumFixedBytes +
             maximumBytesPerCandidate * candidateBatchSize) *
            kAllocationEstimateMargin);
}

double CudaCalibrationSafetyPlanner::PredictKernelMilliseconds(
        std::uint32_t candidateBatchSize) const {
    if (profiles_.empty()) {
        return 0.0;
    }
    if (profiles_.size() == 1u) {
        const CudaCalibrationBatchProfile &profile = profiles_.front();
        return profile.batchSize == 0u
                       ? 0.0
                       : profile.kernelMilliseconds *
                                 static_cast<double>(
                                         candidateBatchSize) /
                                 profile.batchSize *
                                 kKernelPredictionMargin;
    }

    std::vector<const CudaCalibrationBatchProfile *> ordered;
    ordered.reserve(profiles_.size());
    for (const CudaCalibrationBatchProfile &profile : profiles_) {
        const auto duplicate = std::find_if(
                ordered.begin(),
                ordered.end(),
                [&profile](
                        const CudaCalibrationBatchProfile *candidate) {
                    return candidate->batchSize == profile.batchSize;
                });
        if (duplicate == ordered.end()) {
            ordered.push_back(&profile);
        } else if (
                profile.kernelMilliseconds >
                (*duplicate)->kernelMilliseconds) {
            *duplicate = &profile;
        }
    }
    std::sort(
            ordered.begin(),
            ordered.end(),
            [](const CudaCalibrationBatchProfile *left,
               const CudaCalibrationBatchProfile *right) {
                return left->batchSize < right->batchSize;
            });
    if (ordered.size() == 1u) {
        const CudaCalibrationBatchProfile &profile =
                *ordered.front();
        return profile.kernelMilliseconds *
                static_cast<double>(candidateBatchSize) /
                profile.batchSize *
                kKernelPredictionMargin;
    }
    const auto upper = std::lower_bound(
            ordered.begin(),
            ordered.end(),
            candidateBatchSize,
            [](const CudaCalibrationBatchProfile *profile,
               std::uint32_t size) {
                return profile->batchSize < size;
            });
    if (upper != ordered.end()) {
        if (upper == ordered.begin() ||
            (*upper)->batchSize == candidateBatchSize) {
            return (*upper)->kernelMilliseconds *
                   kKernelPredictionMargin;
        }
        const CudaCalibrationBatchProfile &high = **upper;
        const CudaCalibrationBatchProfile &low = **(upper - 1);
        return std::max(
                       low.kernelMilliseconds,
                       high.kernelMilliseconds) *
                kKernelPredictionMargin;
    }
    const std::size_t firstTrendIndex =
            ordered.size() > 3u ? ordered.size() - 3u : 0u;
    double maximumMeasuredMilliseconds = 0.0;
    for (const CudaCalibrationBatchProfile *profile : ordered) {
        maximumMeasuredMilliseconds = std::max(
                maximumMeasuredMilliseconds,
                profile->kernelMilliseconds);
    }
    const std::uint32_t largestMeasuredBatch =
            ordered.back()->batchSize;
    double maximumSlope = 0.0;
    const CudaCalibrationBatchProfile &previous =
            *ordered[ordered.size() - 2u];
    const CudaCalibrationBatchProfile &latest = *ordered.back();
    if (latest.kernelMilliseconds > previous.kernelMilliseconds) {
        maximumSlope = (latest.kernelMilliseconds -
                        previous.kernelMilliseconds) /
                       (latest.batchSize - previous.batchSize);
    }
    const CudaCalibrationBatchProfile &trendStart =
            *ordered[firstTrendIndex];
    if (latest.kernelMilliseconds > trendStart.kernelMilliseconds) {
        maximumSlope = std::max(
                maximumSlope,
                (latest.kernelMilliseconds -
                 trendStart.kernelMilliseconds) /
                        (latest.batchSize - trendStart.batchSize));
    }
    const std::uint32_t additionalCandidates =
            candidateBatchSize > largestMeasuredBatch
                    ? candidateBatchSize - largestMeasuredBatch
                    : 0u;
    return (maximumMeasuredMilliseconds +
            maximumSlope * additionalCandidates) *
           kKernelPredictionMargin;
}

}  // namespace forevertas
