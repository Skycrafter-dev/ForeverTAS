#pragma once

namespace forevertas::app {

struct UpdateHardware {
    int nvidiaComputeCapability = 0;
    bool amdHipCard = false;
};

UpdateHardware DetectUpdateHardware();

} // namespace forevertas::app
