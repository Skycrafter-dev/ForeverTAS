#include "app/local_pass_subset.h"

#include "app/tab_manager.h"
#include "app/tab_session.h"

#include <QThread>

namespace forevertas::app {
std::optional<LocalPassSnapshot> ReadActiveLocalPassSnapshot(const TabManager &tabs) {
    if (QThread::currentThread()!=tabs.thread()) return std::nullopt;
    const auto *tab=tabs.current();
    if (!tab || !tab->controller() || !tab->tas() || !tab->setup() || !tab->viewer()) return std::nullopt;
    const auto &search=*tab->controller();
    const LocalPassScope scope{tab->id(),tab->tas()->id(),tab->tas()->mapKey(),
                               tab->viewer()->selectedRunId(),tab->setup()->revision(),
                               search.searchSerial(),tab->tas()->baseRevision()};
    return ReadLocalPassSnapshot(scope,search.modifierPasses());
}
} // namespace forevertas::app
