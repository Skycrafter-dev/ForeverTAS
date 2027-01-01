#include "app/finish_saves.h"

#include "app/app_settings.h"
#include "app/file_writer.h"
#include "app/tab_manager.h"

namespace forevertas::app {

void FinishSaves(TabManager &tabs) {
    tabs.flush();
    AppSettings::Instance().shutDown();
    FileWriter::Instance().shutDown();
}

}  // namespace forevertas::app
