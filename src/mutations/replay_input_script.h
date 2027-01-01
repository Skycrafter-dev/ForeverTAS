#ifndef FOREVERTAS_MUTATIONS_REPLAY_INPUT_SCRIPT_H
#define FOREVERTAS_MUTATIONS_REPLAY_INPUT_SCRIPT_H

#include "mutations/input_event_utils.h"

#include <string>
#include <vector>

namespace forevertas {

// The script that drives as a replay's recorded inputs do. The script's times
// are whole ticks: where rounding a key and an analog input of one tick would
// change which of them counts, the controls they result in are written.
std::string FormatReplayInputScript(const std::vector<SandboxInputEvent> &recordedInputs);

std::string ExtractReplayInputScript(
        const std::string &packsDirectory,
        const std::string &replayPath);

}  // namespace forevertas

#endif
