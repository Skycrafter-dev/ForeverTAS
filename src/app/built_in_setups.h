#ifndef FOREVERTAS_APP_BUILT_IN_SETUPS_H
#define FOREVERTAS_APP_BUILT_IN_SETUPS_H

// Ready setups that come with the app, applied like a pasted settings code
// (Search > Built-in setups). Each holds only what fits any map: a setup
// anchored at the start of the race holds its windows and target; the
// others leave the place of the target, its window and the passes as the
// tab has them, and hold only what makes the trick.

#include "share/share_code.h"

#include <string>
#include <vector>

namespace forevertas::app {

struct BuiltInSetup {
    std::string id;
    std::string name;
    // One plain line: what it searches for, and what to set first.
    std::string description;
    share::ShareSettings settings;
};

const std::vector<BuiltInSetup> &BuiltInSetups();

}  // namespace forevertas::app

#endif
