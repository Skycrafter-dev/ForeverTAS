#include "app/local_option_discovery.h"

#include "app/tab_manager.h"
#include "app/tab_session.h"

#include <QThread>

namespace forevertas::app {
std::optional<LocalOptionSnapshot> ReadActiveLocalOptionSnapshot(const TabManager &tabs) {
    if (QThread::currentThread() != tabs.thread()) return std::nullopt;
    const auto *tab=tabs.current();
    if (!tab || !tab->controller() || !tab->tas() || !tab->setup() || !tab->viewer()) return std::nullopt;
    const auto &search=*tab->controller();
    const auto &view=*tab->viewer();
    LocalOptionSnapshot snapshot;
    snapshot.context.scope={tab->id(),tab->tas()->id(),tab->tas()->mapKey(),view.selectedRunId(),
                            tab->setup()->revision(),tab->tas()->baseRevision()};
    snapshot.context.searchRunning=search.running();
    snapshot.context.replay=view.loading()?OptionReplayState::Loading:
                              view.loaded()?OptionReplayState::Loaded:OptionReplayState::NoReplay;
    if (snapshot.context.replay==OptionReplayState::Loaded)
        snapshot.context.cursorSimulationMs=view.timeMs();
    bool okay=false;
    const auto horizon=search.simulationHorizonMs().toLongLong(&okay);
    if (okay && horizon>0) snapshot.context.horizonSimulationMs=horizon;
    snapshot.strategyId=search.searchAlgorithmId();
    snapshot.targetId=search.evaluationTargetId();
    snapshot.strategySettings=search.searchAlgorithmSettings();
    snapshot.targetSettings=search.evaluationTargetSettings();
    snapshot.passes=search.modifierPasses();
    return snapshot;
}
} // namespace forevertas::app
