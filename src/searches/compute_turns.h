#ifndef FOREVERTAS_SEARCHES_COMPUTE_TURNS_H
#define FOREVERTAS_SEARCHES_COMPUTE_TURNS_H

#include "searches/search_algorithm.h"

#include <chrono>

namespace forevertas {

// Waits for this CPU thread's turn (SearchRunControl::cpuTurn): true when it
// may run its attempt, false when the search stops meanwhile. Throws
// SearchCancelled when it is cancelled.
inline bool WaitForCpuTurn(const SearchRunControl *control) {
    if (control == nullptr || !control->cpuTurn) return true;
    while (!control->cpuTurn(control->cpuWorkerIndex, std::chrono::milliseconds(20))) {
        if (control->cancellationRequested && control->cancellationRequested()) throw SearchCancelled();
        if (control->stopRequested && control->stopRequested()) return false;
    }
    return true;
}

// A batch's turn on its device (SearchRunControl::deviceTurn), held while it
// lives. taken() is false when the search stopped while it waited, unless
// the work cannot be left out (the baseline a search reports, a measurement
// it needs): untilTaken waits for the turn through a stop.
class DeviceTurn {
public:
    DeviceTurn(const SearchRunControl *control, forevervalidator::SimulationBackend device,
               bool untilTaken = false)
        : control_(control), device_(device) {
        if (control_ == nullptr || !control_->deviceTurn) return;
        while (!control_->deviceTurn(device_, std::chrono::milliseconds(20))) {
            if (control_->cancellationRequested && control_->cancellationRequested()) throw SearchCancelled();
            if (!untilTaken && control_->stopRequested && control_->stopRequested()) {
                taken_ = false;
                return;
            }
        }
        held_ = true;
    }
    ~DeviceTurn() { release(); }
    DeviceTurn(const DeviceTurn &) = delete;
    DeviceTurn &operator=(const DeviceTurn &) = delete;
    bool taken() const { return taken_; }
    void release() {
        if (!held_) return;
        held_ = false;
        if (control_->deviceTurnDone) control_->deviceTurnDone(device_);
    }

private:
    const SearchRunControl *control_;
    forevervalidator::SimulationBackend device_;
    bool held_ = false;
    bool taken_ = true;
};

}  // namespace forevertas

#endif
