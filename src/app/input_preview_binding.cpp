#include "app/input_preview_binding.h"

#include "app/search_controller.h"
#include "viewer/race_viewer_controller.h"

namespace forevertas::app {

QMetaObject::Connection BindInputPreview(
        SearchController &controller,
        viewer::RaceViewerController &viewer) {
    viewer.setPreviewInputScript(controller.baseInputScript());
    QObject::connect(
            &controller, &SearchController::searchSessionReset,
            &viewer, [&controller, &viewer]() {
                viewer.setPreviewingHistory(false);
                viewer.clearSearchResults();
                viewer.setPreviewInputScript(controller.baseInputScript());
            });
    // The preview extent is the user's own (after the base's last input, or
    // a time), independent of the search end and of any session's horizon.
    // An invalid entry keeps the last valid extent while the field shows the
    // error.
    // "After the last input": every run to its own last input plus that
    // time (the viewer works it out run by run).
    const auto updatePreviewHorizon = [&controller, &viewer]() {
        const qint64 extent = controller.previewEndMs();
        if (extent < 10 || extent > kMaximumSimulationHorizonMs || extent % 10 != 0) return;
        bool ok = false;
        const qint64 after = controller.previewExtentAfterMs().toLongLong(&ok);
        viewer.setPreviewAfterInputsMs(controller.previewExtentAfterInputs() && ok ? after : -1);
        viewer.setSimulationHorizonMs(extent);
    };
    updatePreviewHorizon();
    QObject::connect(&controller, &SearchController::previewExtentMsChanged,
                     &viewer, updatePreviewHorizon);
    QObject::connect(&controller, &SearchController::basePreviewRequested,
                     &viewer, [&controller, &viewer, updatePreviewHorizon]() {
        viewer.setPreviewingHistory(false);
        updatePreviewHorizon();
        viewer.setPreviewInputScript(controller.baseInputScript());
        const bool hasPaths = !controller.packsDirectory().isEmpty() &&
                              !controller.replayPath().isEmpty();
        viewer.setValidationSeed(controller.validationSeed());
        if (hasPaths && !viewer.isMapLoaded(controller.packsDirectory(),
                                            controller.replayPath())) {
            viewer.loadMap(controller.packsDirectory(), controller.replayPath());
        } else {
            viewer.refreshInputPreview();
        }
        viewer.focusInputPreview();
    });
    return QObject::connect(
            &controller,
            &SearchController::baseInputScriptChanged,
            &viewer,
            [&controller, &viewer]() {
                // An edit of the base inputs (typed, pasted, the current
                // race copied) shows them, also over a session's inputs
                // being previewed (a history row chosen or copied) and
                // whatever run was watched (an attempt, the best, a drive).
                viewer.setPreviewingHistory(false);
                viewer.showInputPreview();
                viewer.setPreviewInputScript(controller.baseInputScript());
            });
}

}  // namespace forevertas::app
