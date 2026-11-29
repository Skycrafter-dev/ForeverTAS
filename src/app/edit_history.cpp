#include "app/edit_history.h"

#include "app/app_preferences.h"
#include "app/cuboid_target_model.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/search_controller.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/whiteboard_model.h"

#include <QDateTime>

#include <array>

namespace forevertas::app {
namespace {

// The tab's (its search's) and the app's (Preferences)
constexpr std::array kScalarNames{"replayPath", "baseInputScript", "simulationBackendId", "simulationHorizonMs",
                                  "conditionScript", "approximatePhysics", "randomizeSeedsOnStart"};
constexpr std::array kPreferenceNames{"packsDirectory", "cpuWorkerCount", "cudaParallelSampleCount",
                                      "cudaCalibrationEnabled", "hipParallelSampleCount", "hipCalibrationEnabled",
                                      "drawTargetsThroughBlocks"};
constexpr std::array kCuboidKeys{"id", "name", "centerX", "centerY", "centerZ", "sizeX", "sizeY", "sizeZ", "selected"};
constexpr std::array kVolumeKeys{"id", "name", "plane", "originX", "originY", "originZ", "depth", "polygon",
                                 "selected"};
constexpr std::array kPoseKeys{"id", "name", "x", "y", "z", "yawDegrees", "pitchDegrees", "rollDegrees", "selected"};

// at most this many steps (and the one now)
constexpr std::size_t kSteps = 501;

template<std::size_t Count>
QVariantList PlainTargets(const QVariantList &targets, const std::array<const char *, Count> &keys) {
    QVariantList result;
    for (const QVariant &target : targets) {
        const QVariantMap source = target.toMap();
        QVariantMap plain;
        for (const char *key : keys) plain.insert(QString::fromLatin1(key), source.value(QString::fromLatin1(key)));
        result.push_back(plain);
    }
    return result;
}

}  // namespace

bool EditHistory::Snapshot::operator==(const Snapshot &other) const {
    return scalars == other.scalars && algorithmId == other.algorithmId &&
           algorithmSettings == other.algorithmSettings && evaluationId == other.evaluationId &&
           evaluationSettings == other.evaluationSettings && passes == other.passes && cuboids == other.cuboids &&
           volumes == other.volumes && poses == other.poses && whiteboard == other.whiteboard &&
           telemetryScript == other.telemetryScript && styles == other.styles && renderMode == other.renderMode;
}

EditHistory::EditHistory(QObject *parent) : QObject(parent) {
    settleTimer_.setSingleShot(true);
    settleTimer_.setInterval(180);
    connect(&settleTimer_, &QTimer::timeout, this, &EditHistory::settle);
}

QObject *EditHistory::controller() const { return controller_.data(); }

void EditHistory::setController(QObject *controller) {
    auto *const search = qobject_cast<SearchController *>(controller);
    if (search == controller_) return;
    controller_ = search;
    connectSources();
    emit sourcesChanged();
}

QObject *EditHistory::viewer() const { return viewer_.data(); }

void EditHistory::setViewer(QObject *viewer) {
    auto *const race = qobject_cast<viewer::RaceViewerController *>(viewer);
    if (race == viewer_) return;
    viewer_ = race;
    connectSources();
    emit sourcesChanged();
}

void EditHistory::setRenderMode(const QString &mode) {
    if (mode == renderMode_) return;
    renderMode_ = mode;
    emit renderModeChanged();
    noteChange();
}

void EditHistory::connectSources() {
    for (const QMetaObject::Connection &connection : std::as_const(connections_)) disconnect(connection);
    connections_.clear();
    if (controller_ == nullptr || viewer_ == nullptr) return;
    const auto note = [this](const auto *source, auto signal) {
        connections_.push_back(connect(source, signal, this, &EditHistory::noteChange));
    };
    SearchController *const search = controller_.data();
    note(search, &SearchController::replayPathChanged);
    note(search, &SearchController::baseInputScriptChanged);
    note(search, &SearchController::simulationBackendIdChanged);
    note(search, &SearchController::simulationHorizonMsChanged);
    note(search, &SearchController::conditionScriptChanged);
    note(search, &SearchController::approximatePhysicsChanged);
    note(search, &SearchController::randomizeSeedsOnStartChanged);
    note(search, &SearchController::searchAlgorithmIdChanged);
    note(search, &SearchController::searchAlgorithmSettingsChanged);
    note(search, &SearchController::modifierPassesChanged);
    note(search, &SearchController::evaluationTargetIdChanged);
    note(search, &SearchController::evaluationTargetSettingsChanged);
    const AppPreferences *const preferences = &AppPreferences::Instance();
    note(preferences, &AppPreferences::packsDirectoryChanged);
    note(preferences, &AppPreferences::cpuWorkerCountChanged);
    note(preferences, &AppPreferences::cudaParallelSampleCountChanged);
    note(preferences, &AppPreferences::cudaCalibrationEnabledChanged);
    note(preferences, &AppPreferences::hipParallelSampleCountChanged);
    note(preferences, &AppPreferences::hipCalibrationEnabledChanged);
    note(preferences, &AppPreferences::drawTargetsThroughBlocksChanged);
    note(search->cuboidTargets(), &CuboidTargetModel::targetsChanged);
    note(search->cuboidTargets(), &CuboidTargetModel::selectedTargetChanged);
    note(search->customVolumeTargets(), &CustomVolumeTargetModel::targetsChanged);
    note(search->customVolumeTargets(), &CustomVolumeTargetModel::selectedTargetChanged);
    note(search->poseTargets(), &PoseTargetModel::targetsChanged);
    note(search->poseTargets(), &PoseTargetModel::selectedTargetChanged);
    viewer::RaceViewerController *const race = viewer_.data();
    note(race, &viewer::RaceViewerController::visualStylesChanged);
    note(race, &viewer::RaceViewerController::telemetryScriptChanged);
    viewer::WhiteboardModel *const whiteboard = race->whiteboard();
    note(whiteboard, &viewer::WhiteboardModel::itemsChanged);
    note(whiteboard, &viewer::WhiteboardModel::boardsChanged);
    note(whiteboard, &viewer::WhiteboardModel::selectionChanged);
    note(whiteboard, &viewer::WhiteboardModel::boardSelectionChanged);
    note(whiteboard, &viewer::WhiteboardModel::activeChanged);
    note(whiteboard, &viewer::WhiteboardModel::toolChanged);
    note(whiteboard, &viewer::WhiteboardModel::colorChanged);
    note(whiteboard, &viewer::WhiteboardModel::sizeChanged);
    // another map: its own history
    connections_.push_back(connect(whiteboard, &viewer::WhiteboardModel::mapKeyChanged, this, &EditHistory::reset));
    QTimer::singleShot(0, this, &EditHistory::reset);
}

QVariantList EditHistory::passes() const {
    QVariantList result;
    for (const QVariant &value : controller_->modifierPasses()) {
        const QVariantMap pass = value.toMap();
        result.push_back(QVariantMap{
                {QStringLiteral("id"), pass.value(QStringLiteral("id"))},
                {QStringLiteral("enabled"), pass.value(QStringLiteral("enabled"), true).toBool()},
                {QStringLiteral("settings"), pass.value(QStringLiteral("settings")).toMap()}});
    }
    return result;
}

EditHistory::Snapshot EditHistory::capture() const {
    Snapshot snapshot;
    for (const char *name : kScalarNames) snapshot.scalars.insert(QString::fromLatin1(name), controller_->property(name));
    const AppPreferences &preferences = AppPreferences::Instance();
    for (const char *name : kPreferenceNames) {
        snapshot.scalars.insert(QString::fromLatin1(name), preferences.property(name));
    }
    snapshot.algorithmId = controller_->property("searchAlgorithmId").toString();
    snapshot.algorithmSettings = controller_->property("searchAlgorithmSettings").toMap();
    snapshot.evaluationId = controller_->property("evaluationTargetId").toString();
    snapshot.evaluationSettings = controller_->property("evaluationTargetSettings").toMap();
    snapshot.passes = passes();
    snapshot.cuboids = PlainTargets(controller_->cuboidTargets()->targets(), kCuboidKeys);
    snapshot.volumes = PlainTargets(controller_->customVolumeTargets()->targets(), kVolumeKeys);
    snapshot.poses = PlainTargets(controller_->poseTargets()->targets(), kPoseKeys);
    snapshot.whiteboard = viewer_->whiteboard()->captureHistorySnapshot();
    snapshot.telemetryScript = viewer_->property("telemetryScript").toString();
    snapshot.styles = viewer_->visualStylesSnapshot();
    snapshot.renderMode = renderMode_;
    return snapshot;
}

void EditHistory::pruneWhiteboard() {
    QVariantList kept;
    for (const Snapshot &state : states_) kept.push_back(state.whiteboard);
    viewer_->whiteboard()->pruneHistorySnapshots(kept);
}

void EditHistory::reset() {
    if (controller_ == nullptr || viewer_ == nullptr) return;
    pending_ = false;
    gestureDepth_ = 0;
    settleTimer_.stop();
    states_.assign(1, capture());
    position_ = 0;
    pruneWhiteboard();
    emit stateChanged();
}

void EditHistory::noteChange() {
    if (controller_ == nullptr || viewer_ == nullptr || restoring_ || controller_->running() ||
        viewer_->manualDriving()) {
        return;
    }
    if (states_.empty()) {
        reset();
        return;
    }
    if (gestureDepth_ > 0) {
        pending_ = true;
        emit stateChanged();
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!pending_ || now - lastSignal_ >= 50) {
        pending_ = true;
        lastSignal_ = now;
        settleTimer_.start();
        emit stateChanged();
    }
}

void EditHistory::beginGesture() {
    if (gestureDepth_ == 0 && pending_) {
        settleTimer_.stop();
        settle();
    }
    ++gestureDepth_;
    emit stateChanged();
}

void EditHistory::endGesture() {
    if (gestureDepth_ <= 0) return;
    --gestureDepth_;
    if (gestureDepth_ == 0) {
        settleTimer_.stop();
        settle();
    }
    emit stateChanged();
}

void EditHistory::settle() {
    if (!pending_ || restoring_ || controller_ == nullptr || viewer_ == nullptr) return;
    pending_ = false;
    Snapshot next = capture();
    if (!states_.empty() && next == states_[static_cast<std::size_t>(position_)]) {
        pruneWhiteboard();
        emit stateChanged();
        return;
    }
    states_.resize(static_cast<std::size_t>(position_) + 1);
    states_.push_back(std::move(next));
    if (states_.size() > kSteps) states_.erase(states_.begin());
    position_ = static_cast<int>(states_.size()) - 1;
    pruneWhiteboard();
    emit stateChanged();
}

void EditHistory::restore(const Snapshot &snapshot) {
    restoring_ = true;
    emit stateChanged();
    SearchController &search = *controller_;
    if (PlainTargets(search.cuboidTargets()->targets(), kCuboidKeys) != snapshot.cuboids) {
        search.cuboidTargets()->restoreTargets(snapshot.cuboids);
    }
    if (PlainTargets(search.customVolumeTargets()->targets(), kVolumeKeys) != snapshot.volumes) {
        search.customVolumeTargets()->restoreTargets(snapshot.volumes);
    }
    if (PlainTargets(search.poseTargets()->targets(), kPoseKeys) != snapshot.poses) {
        search.poseTargets()->restoreTargets(snapshot.poses);
    }
    viewer_->whiteboard()->restoreHistorySnapshot(snapshot.whiteboard);
    for (const char *name : kScalarNames) search.setProperty(name, snapshot.scalars.value(QString::fromLatin1(name)));
    AppPreferences &preferences = AppPreferences::Instance();
    for (const char *name : kPreferenceNames) {
        preferences.setProperty(name, snapshot.scalars.value(QString::fromLatin1(name)));
    }
    search.setProperty("searchAlgorithmId", snapshot.algorithmId);
    for (auto setting = snapshot.algorithmSettings.cbegin(); setting != snapshot.algorithmSettings.cend(); ++setting) {
        search.setSearchAlgorithmSetting(setting.key(), setting.value().toString());
    }
    if (passes() != snapshot.passes) {
        for (int index = static_cast<int>(search.modifierPasses().size()) - 1; index >= 0; --index) {
            search.removeModifierPass(index);
        }
        for (const QVariant &value : snapshot.passes) {
            const QVariantMap pass = value.toMap();
            const int index = static_cast<int>(search.modifierPasses().size());
            search.addModifierPass(pass.value(QStringLiteral("id")).toString());
            search.setModifierPassEnabled(index, pass.value(QStringLiteral("enabled")).toBool());
            const QVariantMap settings = pass.value(QStringLiteral("settings")).toMap();
            for (auto setting = settings.cbegin(); setting != settings.cend(); ++setting) {
                search.setModifierPassSetting(index, setting.key(), setting.value().toString());
            }
        }
    }
    search.setProperty("evaluationTargetId", snapshot.evaluationId);
    for (auto setting = snapshot.evaluationSettings.cbegin(); setting != snapshot.evaluationSettings.cend();
         ++setting) {
        search.setEvaluationTargetSetting(setting.key(), setting.value().toString());
    }
    viewer_->restoreVisualStyles(snapshot.styles);
    viewer_->setProperty("telemetryScript", snapshot.telemetryScript);
    emit renderModeRequested(snapshot.renderMode);
    restoring_ = false;
    emit stateChanged();
}

bool EditHistory::undo() {
    settleTimer_.stop();
    settle();
    if (position_ <= 0) return false;
    --position_;
    restore(states_[static_cast<std::size_t>(position_)]);
    return true;
}

bool EditHistory::redo() {
    settleTimer_.stop();
    settle();
    if (position_ + 1 >= static_cast<int>(states_.size())) return false;
    ++position_;
    restore(states_[static_cast<std::size_t>(position_)]);
    return true;
}

}  // namespace forevertas::app
