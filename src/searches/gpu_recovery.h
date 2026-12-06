#ifndef FOREVERTAS_SEARCHES_GPU_RECOVERY_H
#define FOREVERTAS_SEARCHES_GPU_RECOVERY_H

#include "physics_backend.h"

#include <optional>
#include <string>

namespace forevertas {

// A GPU error that leaves the device unusable for the rest of the process
// (a kernel that touched memory it should not, ran too long...): every later
// call fails with it. What it was, or nothing when the device is fine.
std::optional<std::string> GpuStickyError(PhysicsBackend backend);
// Clears a passing error a failed call left behind (out of memory): else the
// next launch on the thread reports it again as its own.
void ClearPassingGpuError(PhysicsBackend backend);
// The start of the message for a search on such a device (the app says to
// start ForeverTAS again).
inline constexpr char kGpuNeedsRestart[] = "the graphics card is unusable until ForeverTAS starts again";
// FV's batch failure when the GPU's answer is garbage: its driver reset it
// (Windows does after ~2 s of one GPU launch). The device answers calls after
// that, but not with its work: unusable as after a sticky error.
inline constexpr char kGpuDriverReset[] = "its driver probably reset it";
// An environment variable's value, or nothing when it is not set.
std::optional<std::string> EnvironmentValue(const char *name);
// FOREVERTAS_GPU_FAULT=1 (for testing): the first search on a CUDA device
// starts with a kernel that writes where it may not, as a driver or kernel
// bug would, to try the recovery.
void InjectGpuFaultOnce(PhysicsBackend backend);

}  // namespace forevertas

#endif
