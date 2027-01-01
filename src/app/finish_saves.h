#pragma once

namespace forevertas::app {

class TabManager;

// Returns once the tabs, the TASes and the settings are on the disk, and ends
// the threads that write them: for an end of the process that destroys
// nothing. (A save cut off there left its temporary file beside tabs.json.)
void FinishSaves(TabManager &tabs);

}  // namespace forevertas::app
