#ifndef FOREVERTAS_SEARCHES_HIP_CALIBRATION_LIMITS_H
#define FOREVERTAS_SEARCHES_HIP_CALIBRATION_LIMITS_H

#include "searches/cuda_calibration_safety.h"

#include <optional>
#include <string>

namespace forevertas {

CudaCalibrationDeviceLimits QueryHipCalibrationDeviceLimits();
// As GpuStickyError (searches/gpu_recovery.h), for HIP.
std::optional<std::string> HipStickyError();
void ClearHipError();

}  // namespace forevertas

#endif
