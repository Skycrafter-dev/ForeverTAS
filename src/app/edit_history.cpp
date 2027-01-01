#include "app/edit_history.h"
#include "app/tab_session.h"

#include "app/app_preferences.h"
#include "app/cuboid_target_model.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/search_controller.h"
#include "searches/algorithm_registry.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/whiteboard_model.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <array>

namespace forevertas::app {
namespace {

// The tab's (its search's) and the app's (Preferences)
constexpr std::array kScalarNames{"replayPath", "baseInputScript", "cpuReference",
                                  "simulationHorizonMs",
                                  "conditionScript", "randomizeSeedsOnStart",
                                  // automatic restarts: the values first, then the switches (a restore never
                                  // switches a limit on with a stale value)
                                  "autoRestartDuration", "autoRestartAttempts", "autoRestartStall",
                                  "autoRestartGoalColumn", "autoRestartGoal", "autoRestartFromFirstValid",
                                  "autoRestartTimeEnabled", "autoRestartAttemptsEnabled", "autoRestartStallEnabled",
                                  "autoRestartGoalEnabled"};
constexpr std::array kPreferenceNames{"packsDirectory", "cpuWorkerCount", "cudaParallelSampleCount",
                                      "cudaCalibrationEnabled", "hipParallelSampleCount", "hipCalibrationEnabled",
                                      "drawTargetsThroughBlocks"};
constexpr std::array kCuboidKeys{"id", "name", "centerX", "centerY", "centerZ", "sizeX", "sizeY", "sizeZ",
                                 "yawDegrees", "pitchDegrees", "rollDegrees", "selected"};
constexpr std::array kVolumeKeys{"id", "name", "plane", "originX", "originY", "originZ", "depth", "polygon",
                                 "selected"};
constexpr std::array kPoseKeys{"id", "name", "x", "y", "z", "yawDegrees", "pitchDegrees", "rollDegrees", "selected"};

// at most this many steps (and the one now)
constexpr std::size_t kSteps = 501;
// The devices as chosen (none when they never were): undo leaves an automatic choice automatic.
const auto kDeviceChoice = QStringLiteral("searchDeviceChoice");
const auto kPassWindowHistory = QStringLiteral("local.passWindowHistory");
const auto kBuildOnBestHistory = QStringLiteral("local.buildOnBestHistory");

QVariantMap BasicOptionRecord(const BasicBuildOnBestState &state) {
    return {{QStringLiteral("enabled"), state.enabled}, {QStringLiteral("stored"), state.stored}};
}

BasicBuildOnBestState BasicOptionFromRecord(const QVariant &variant) {
    const auto record = variant.toMap();
    return {record.value(QStringLiteral("enabled")).toBool(), record.value(QStringLiteral("stored"))};
}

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

// Gives the passes of a remembered list the seeds Start drew for them. A pass that had another seed in that list
// keeps it: an edit of the seed itself stays undoable.
void FoldSeeds(QVariantList &passes, const QVariantList &before, const QVariantList &after) {
    const auto kSeed = QStringLiteral("seed");
    const auto seed = [&](const QVariantMap &pass) {
        return pass.value(QStringLiteral("settings")).toMap().value(kSeed).toString();
    };
    const auto same = [&](qsizetype place, const QVariant &pass) {
        const auto there = passes.at(place).toMap();
        const auto wanted = pass.toMap();
        return there.value(QStringLiteral("id")) == wanted.value(QStringLiteral("id")) && seed(there) == seed(wanted);
    };
    QList<bool> taken(passes.size(), false);
    const auto give = [&](qsizetype place, qsizetype index) {
        taken[place] = true;
        auto pass = passes.at(place).toMap();
        auto settings = pass.value(QStringLiteral("settings")).toMap();
        if (!settings.contains(kSeed)) return;
        settings.insert(kSeed, seed(after.at(index).toMap()));
        pass.insert(QStringLiteral("settings"), settings);
        passes[place] = pass;
    };
    const auto count = std::min(before.size(), after.size());
    QList<qsizetype> elsewhere;  // (the list had passes added, removed or moved since)
    for (qsizetype i = 0; i < count; ++i) {
        if (i < passes.size() && (same(i, before.at(i)) || same(i, after.at(i)))) give(i, i);
        else elsewhere.append(i);
    }
    for (const auto i : std::as_const(elsewhere))
        for (qsizetype place = 0; place < passes.size(); ++place)
            if (!taken.at(place) && same(place, before.at(i))) { give(place, i); break; }
}

// The same in the stored form of the pass list (SearchConfigurationModel::persistModifierPasses).
void FoldStoredSeeds(QVariantMap &values, const QVariantList &before, const QVariantList &after) {
    const auto it = values.find(QStringLiteral("composition/modifiers"));
    if (it == values.end()) return;
    const auto stored = QJsonDocument::fromJson(it->toByteArray());
    if (!stored.isArray()) return;
    auto passes = stored.array().toVariantList();
    FoldSeeds(passes, before, after);
    const auto bytes = QJsonDocument(QJsonArray::fromVariantList(passes)).toJson(QJsonDocument::Compact);
    *it = it->typeId() == QMetaType::QString ? QVariant(QString::fromUtf8(bytes)) : QVariant(bytes);
}

}  // namespace

bool EditHistory::Snapshot::operator==(const Snapshot &other) const {
    auto a = scalars;
    auto b = other.scalars;
    a.remove(kPassWindowHistory);
    b.remove(kPassWindowHistory);
    a.remove(kBuildOnBestHistory);
    b.remove(kBuildOnBestHistory);
    return a == b && algorithmId == other.algorithmId &&
           algorithmSettings == other.algorithmSettings && evaluationId == other.evaluationId &&
           evaluationSettings == other.evaluationSettings && storedOptions == other.storedOptions &&
           passes == other.passes && cuboids == other.cuboids &&
           volumes == other.volumes && poses == other.poses && whiteboard == other.whiteboard &&
           telemetryScript == other.telemetryScript;
}

namespace {
bool StoredOptionKey(const QString &key) {
    return key.startsWith(QLatin1String("configuration/search/")) ||
           key.startsWith(QLatin1String("configuration/evaluation/"));
}
QVariantMap StoredOptions(const SetupStore &setup) {
    QVariantMap stored;
    const auto values = setup.values();
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        if (StoredOptionKey(it.key())) stored.insert(it.key(), it.value());
    return stored;
}
}  // namespace

EditHistory::EditHistory(QObject *parent) : QObject(parent) {
    settleTimer_.setSingleShot(true);
    settleTimer_.setInterval(180);
    connect(&settleTimer_, &QTimer::timeout, this, &EditHistory::settle);
}

QObject *EditHistory::controller() const { return controller_.data(); }

void EditHistory::setTabSources(QObject *object) {
    auto *tab=qobject_cast<TabSession*>(object);
    auto *next=tab?tab->controller():nullptr;
    auto *view=tab?tab->viewer():nullptr;
    if(next==controller_ && view==viewer_)return;
    if(controller_ && viewer_ && !restoring_ && !gestureDepth_){
        flush();
        auto *key=controller_.data();
        auto [it,inserted]=parked_.try_emplace(key);
        if(inserted){
            connect(key,&QObject::destroyed,this,[this,key]{parked_.erase(key);});
            connect(key,&SearchController::modifierSeedsDrawn,this,[this,key](const QVariantList &before,const QVariantList &after){
                if(const auto slot=parked_.find(key);slot!=parked_.end())foldSeeds(slot->second.states,before,after);
            });
        }
        auto &slot=it->second;
        slot.states=std::move(states_);slot.position=position_;
        slot.viewer=viewer_;slot.mapKey=viewer_->whiteboard()->mapKey();
    }
    states_.clear();position_=0;pending_=false;gestureDepth_=0;settleTimer_.stop();
    controller_=next;viewer_=view;connectSources(false);
    if(next && view){
        auto it=parked_.find(next);
        if(it!=parked_.end()){
            auto &slot=it->second;
            if(slot.viewer==view && slot.mapKey==view->whiteboard()->mapKey() &&
               slot.position>=0 && slot.position<int(slot.states.size()) &&
               slot.states[std::size_t(slot.position)]==capture()){
                states_=std::move(slot.states);position_=slot.position;
            }
            slot.states.clear();
        }
        // Never allow an inactive document changed by an external/native edit to
        // inherit an old Undo receipt. A new baseline is safer than reverting it.
        if(states_.empty())reset();
        notePasses();
    }
    emit sourcesChanged();emit stateChanged();
}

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

void EditHistory::connectSources(bool resetLater) {
    const auto generation=++sourceGeneration_;
    for (const QMetaObject::Connection &connection : std::as_const(connections_)) disconnect(connection);
    connections_.clear();
    if (controller_ == nullptr || viewer_ == nullptr) return;
    const auto note = [this](const auto *source, auto signal) {
        connections_.push_back(connect(source, signal, this, &EditHistory::noteChange));
    };
    SearchController *const search = controller_.data();
    note(search, &SearchController::replayPathChanged);
    note(search, &SearchController::baseInputScriptChanged);
    note(search, &SearchController::searchDevicesChanged);
    note(search, &SearchController::simulationHorizonMsChanged);
    note(search, &SearchController::conditionScriptChanged);
    note(search, &SearchController::randomizeSeedsOnStartChanged);
    note(search, &SearchController::autoRestartChanged);
    note(search, &SearchController::searchAlgorithmIdChanged);
    note(search, &SearchController::searchAlgorithmSettingsChanged);
    note(search, &SearchController::modifierPassesChanged);
    connections_.push_back(connect(search, &SearchController::modifierSeedsDrawn, this,
                                   [this](const QVariantList &before, const QVariantList &after) {
        flush();  // an edit not recorded yet is a step of its own
        foldSeeds(states_, before, after);
        FoldSeeds(knownPasses_, before, after);
    }));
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
    if(resetLater)QTimer::singleShot(0,this,[this,generation]{if(generation==sourceGeneration_)reset();});
}

// New random seeds at Start are no edit: every state takes them in place, so Undo goes to the last real edit and
// leaves the seeds as they are.
void EditHistory::foldSeeds(std::vector<Snapshot> &states, const QVariantList &before, const QVariantList &after) {
    for (auto &state : states) {
        FoldSeeds(state.passes, before, after);
        FoldSeeds(state.passesBefore, before, after);   // (the step's passes in full: PassesFor matches them)
        FoldSeeds(state.passesAfter, before, after);
        if (state.featureEdit) {
            FoldStoredSeeds(state.featureEdit->before, before, after);
            FoldStoredSeeds(state.featureEdit->after, before, after);
        }
    }
}

QVariantList EditHistory::PlainPasses(const QVariantList &records) {
    QVariantList result;
    for (const QVariant &value : records) {
        const QVariantMap pass = value.toMap();
        result.push_back(QVariantMap{
                {QStringLiteral("id"), pass.value(QStringLiteral("id"))},
                {QStringLiteral("enabled"), pass.value(QStringLiteral("enabled"), true).toBool()},
                {QStringLiteral("settings"), pass.value(QStringLiteral("settings")).toMap()}});
    }
    return result;
}

QVariantList EditHistory::PassesFor(const QVariantList &current, const QVariantList &from, const QVariantList &to) {
    // each pass of `to`: where it is in another list (-1: not there); the
    // same pass in its place, else the same one elsewhere (moved), else the
    // one in its place when none was added or removed (edited)
    const auto places = [&to](const QVariantList &other) {
        const QVariantList wanted = PlainPasses(to);
        const QVariantList there = PlainPasses(other);
        QList<qsizetype> result(wanted.size(), -1);
        QList<bool> used(there.size(), false);
        const auto take = [&](qsizetype index, qsizetype place) {
            result[index] = place;
            used[place] = true;
        };
        for (qsizetype index = 0; index < wanted.size() && index < there.size(); ++index) {
            if (wanted.at(index) == there.at(index)) take(index, index);
        }
        for (qsizetype index = 0; index < wanted.size(); ++index) {
            for (qsizetype place = 0; result.at(index) < 0 && place < there.size(); ++place) {
                if (!used.at(place) && wanted.at(index) == there.at(place)) take(index, place);
            }
        }
        if (wanted.size() != there.size()) return result;
        for (qsizetype index = 0; index < wanted.size(); ++index) {
            if (result.at(index) < 0 && !used.at(index)) take(index, index);
        }
        return result;
    };
    const QList<qsizetype> inFrom = places(from);
    const QList<qsizetype> inCurrent = places(current);
    QVariantList result;
    for (qsizetype index = 0; index < to.size(); ++index) {
        QVariantMap pass = to.at(index).toMap();
        if (inFrom.at(index) >= 0 && inCurrent.at(index) >= 0) {
            const QVariantMap source = from.at(inFrom.at(index)).toMap();
            const QVariantMap now = current.at(inCurrent.at(index)).toMap();
            for (const QString &key : {QStringLiteral("chain"), QStringLiteral("remembered")}) {
                const bool changedByStep = pass.value(key) != source.value(key);
                if (changedByStep && now.value(key) == source.value(key)) continue;
                if (now.contains(key)) pass.insert(key, now.value(key));
                else pass.remove(key);
            }
        }
        result.push_back(pass);
    }
    return result;
}

void EditHistory::notePasses() {
    knownPasses_ = controller_ != nullptr ? controller_->modifierPasses() : QVariantList();
}

EditHistory::Snapshot EditHistory::capture() const {
    Snapshot snapshot;
    for (const char *name : kScalarNames) snapshot.scalars.insert(QString::fromLatin1(name), controller_->property(name));
    snapshot.scalars.insert(kDeviceChoice, controller_->searchDeviceChoice());
    const AppPreferences &preferences = AppPreferences::Instance();
    for (const char *name : kPreferenceNames) {
        snapshot.scalars.insert(QString::fromLatin1(name), preferences.property(name));
    }
    snapshot.algorithmId = controller_->property("searchAlgorithmId").toString();
    snapshot.algorithmSettings = controller_->property("searchAlgorithmSettings").toMap();
    snapshot.evaluationId = controller_->property("evaluationTargetId").toString();
    snapshot.evaluationSettings = controller_->property("evaluationTargetSettings").toMap();
    if (const SetupStore *setup = controller_->setup()) snapshot.storedOptions = StoredOptions(*setup);
    snapshot.passes = PlainPasses(controller_->modifierPasses());
    snapshot.cuboids = PlainTargets(controller_->cuboidTargets()->targets(), kCuboidKeys);
    snapshot.volumes = PlainTargets(controller_->customVolumeTargets()->targets(), kVolumeKeys);
    snapshot.poses = PlainTargets(controller_->poseTargets()->targets(), kPoseKeys);
    snapshot.whiteboard = viewer_->whiteboard()->captureHistorySnapshot();
    snapshot.telemetryScript = viewer_->property("telemetryScript").toString();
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
    notePasses();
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

void EditHistory::endGesture() { endGestureWithKind(false); }

void EditHistory::endPassWindowGesture() { endGestureWithKind(true); }

void EditHistory::endBasicBuildOnBestGesture(const BasicBuildOnBestState &before, const BasicBuildOnBestState &after) {
    if (!controller_ || !controller_->tas() || controller_->localBasicBuildOnBest() != after) {
        endGesture();
        return;
    }
    const auto *const tas = controller_->tas();
    endGestureWithKind(false, {{QStringLiteral("before"), BasicOptionRecord(before)},
                               {QStringLiteral("after"), BasicOptionRecord(after)},
                               {QStringLiteral("tas"), tas->id()},
                               {QStringLiteral("base"), tas->baseRevision()},
                               {QStringLiteral("scenario"), tas->scenarioPath()}});
}

void EditHistory::endLocalFeatureGesture(const std::optional<LocalFeatureEdit> &edit) {
    // Voice changes to the view get an explicit incoming edge; ordinary
    // visual edits still do not enter this tab's search edit history.
    if (edit && edit->changed() && gestureDepth_ == 1) pending_ = true;
    endGestureWithKind(false, {}, edit && edit->changed() ? edit : std::nullopt);
}

void EditHistory::endGestureWithKind(bool passWindows, const QVariantMap &buildOnBest,
                                    const std::optional<LocalFeatureEdit> &featureEdit) {
    if (gestureDepth_ <= 0) return;
    --gestureDepth_;
    if (gestureDepth_ == 0) {
        settleTimer_.stop();
        settleWithKind(passWindows, buildOnBest, featureEdit);
    }
    emit stateChanged();
}

void EditHistory::settle() { settleWithKind(false); }

void EditHistory::flush() {
    if (gestureDepth_ > 0 || !pending_) return;
    settleTimer_.stop();
    settle();
}

void EditHistory::markVoiceStep(quint64 stepsBefore, const QString &tabId, const QString &caption) {
    if (pending_ || restoring_ || gestureDepth_ || position_ <= 0 ||
        position_ + 1 != static_cast<int>(states_.size()) || recordedSteps_ != stepsBefore + 1 ||
        tabId.isEmpty() || caption.isEmpty()) return;
    auto &entry = states_.back();
    // A canceled/rolled-back program cannot claim an older step. A reviewed
    // command keeps its more specific caption if the speech wrapper also sees it.
    if (entry.stepSerial != recordedSteps_ || !entry.voiceTab.isEmpty()) return;
    entry.voiceTab = tabId;
    entry.voiceCaption = caption;
}

QString EditHistory::voiceStep(const QString &tabId, bool undo) const {
    const int target = undo ? position_ : position_ + 1;
    if (pending_ || restoring_ || gestureDepth_ || tabId.isEmpty() ||
        target <= 0 || target >= static_cast<int>(states_.size())) return {};
    const auto &entry = states_[static_cast<std::size_t>(target)];
    return entry.voiceTab == tabId ? entry.voiceCaption : QString{};
}

void EditHistory::settleWithKind(bool passWindows, const QVariantMap &buildOnBest,
                                const std::optional<LocalFeatureEdit> &featureEdit) {
    if (!pending_ || restoring_ || controller_ == nullptr || viewer_ == nullptr) return;
    pending_ = false;
    Snapshot next = capture();
    if (!featureEdit && !states_.empty() && next == states_[static_cast<std::size_t>(position_)]) {
        notePasses();   // (a chain linked is no step)
        pruneWhiteboard();
        emit stateChanged();
        return;
    }
    states_.resize(static_cast<std::size_t>(position_) + 1);
    if (passWindows) next.scalars.insert(kPassWindowHistory, true);
    if (!buildOnBest.isEmpty()) next.scalars.insert(kBuildOnBestHistory, buildOnBest);
    next.featureEdit = featureEdit;
    next.passesBefore = knownPasses_;
    notePasses();
    next.passesAfter = knownPasses_;
    next.stepSerial = ++recordedSteps_;
    states_.push_back(std::move(next));
    if (states_.size() > kSteps) states_.erase(states_.begin());
    position_ = static_cast<int>(states_.size()) - 1;
    pruneWhiteboard();
    emit stateChanged();
}

bool EditHistory::restore(const Snapshot &snapshot, bool passWindows, const QVariantList &from,
                          const QVariantList &to) {
    restoring_ = true;
    emit stateChanged();
    SearchController &search = *controller_;
    if (passWindows) {
        Snapshot comparable = capture();
        comparable.passes = snapshot.passes;
        const bool restored = comparable == snapshot && search.restoreModifierPassWindows(snapshot.passes);
        notePasses();
        restoring_ = false;
        emit stateChanged();
        return restored;
    }
    // A pure flag edit must not recreate every pass (that would lose its
    // chain and per-type remembered settings). Restore the flags in one swap.
    const auto current = PlainPasses(search.modifierPasses());
    if (current != snapshot.passes && current.size() == snapshot.passes.size()) {
        QList<bool> enabled;
        bool flagsOnly = true;
        for (qsizetype i = 0; i < current.size(); ++i) {
            auto now = current.at(i).toMap();
            auto before = snapshot.passes.at(i).toMap();
            enabled.append(before.take(QStringLiteral("enabled")).toBool());
            now.remove(QStringLiteral("enabled"));
            if (now != before) { flagsOnly = false; break; }
        }
        if (flagsOnly) {
            // Do not reapply unrelated scalar setters.
            Snapshot comparable = capture();
            comparable.passes = snapshot.passes;
            if (comparable == snapshot && search.setModifierPassFlags(search.modifierPasses(), enabled)) {
                notePasses();
                restoring_ = false;
                emit stateChanged();
                return true;
            }
        }
    }
    // Every window comes back as it was: none moves the others of its chain
    search.beginWindowRestore();
    // The stored settings of the strategies and targets that are not chosen; the chosen ones are set again below
    // through the controller, which also refreshes what it shows.
    if (SetupStore *setup = search.setup(); setup && StoredOptions(*setup) != snapshot.storedOptions) {
        for (const auto &[key, value] : StoredOptions(*setup).asKeyValueRange())
            if (!snapshot.storedOptions.contains(key)) setup->remove(key);
        for (const auto &[key, value] : snapshot.storedOptions.asKeyValueRange())
            if (setup->value(key) != value) setup->setValue(key, value);
    }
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
    search.setSearchDeviceChoice(snapshot.scalars.value(kDeviceChoice));
    AppPreferences &preferences = AppPreferences::Instance();
    for (const char *name : kPreferenceNames) {
        preferences.setProperty(name, snapshot.scalars.value(QString::fromLatin1(name)));
    }
    search.setProperty("searchAlgorithmId", snapshot.algorithmId);
    for (auto setting = snapshot.algorithmSettings.cbegin(); setting != snapshot.algorithmSettings.cend(); ++setting) {
        search.setSearchAlgorithmSetting(setting.key(), setting.value().toString());
    }
    if (current != snapshot.passes) {
        // (a list that is not this step's: the passes, without chains)
        const bool known = PlainPasses(to) == snapshot.passes;
        search.restoreModifierPasses(known ? PassesFor(search.modifierPasses(), from, to) : snapshot.passes);
    }
    search.setProperty("evaluationTargetId", snapshot.evaluationId);
    for (auto setting = snapshot.evaluationSettings.cbegin(); setting != snapshot.evaluationSettings.cend();
         ++setting) {
        search.setEvaluationTargetSetting(setting.key(), setting.value().toString());
    }
    search.endWindowRestore();
    viewer_->setProperty("telemetryScript", snapshot.telemetryScript);
    notePasses();
    restoring_ = false;
    emit stateChanged();
    return true;
}

bool EditHistory::restoreBasicBuildOnBest(Snapshot snapshot, const QVariantMap &record, bool undo) {
    if (!controller_ || !viewer_ || gestureDepth_ || restoring_) return false;
    const auto before = BasicOptionFromRecord(record.value(QStringLiteral("before")));
    const auto after = BasicOptionFromRecord(record.value(QStringLiteral("after")));
    const auto expected = undo ? after : before;
    const auto wanted = undo ? before : after;
    const QPointer<SearchController> search = controller_;
    const QPointer<viewer::RaceViewerController> view = viewer_;
    const auto revision = search->setup()->revision();
    const auto historyPosition = position_;
    const auto destination = historyPosition + (undo ? -1 : 1);
    const auto steps = states_.size();
    const auto serial = search->searchSerial();
    const auto sameTarget = [&] {
        if (!search || controller_ != search || !view || viewer_ != view || view->manualDriving() ||
            view->rewinding() || view->loading() || search->running() || search->stopping() ||
            search->evaluatingBase() || search->extractingReplayInputs() ||
            position_ != historyPosition || states_.size() != steps || gestureDepth_ ||
            destination < 0 || static_cast<std::size_t>(destination) >= states_.size()) return false;
        const auto *const tas = search->tas();
        return tas && tas->id() == record.value(QStringLiteral("tas")).toString() &&
               tas->baseRevision() == record.value(QStringLiteral("base")).toInt() &&
               tas->scenarioPath() == record.value(QStringLiteral("scenario")).toString() &&
               search->searchSerial() == serial;  // (no search started meanwhile)
    };
    const auto stillOwns = [&] {
        if (!sameTarget() || search->setup()->revision() != revision ||
            search->localBasicBuildOnBest() != expected) return false;
        auto comparable = capture();
        if (comparable.algorithmId != QLatin1String(kBasicBruteForceSearchId)) return false;
        comparable.algorithmSettings.insert(QStringLiteral("autoPromoteBest"),
            wanted.enabled ? QStringLiteral("true") : QStringLiteral("false"));
        // The switch's own stored key is what this step writes (or removes): compare everything else.
        const auto storedKey = QStringLiteral("configuration/search/%1/autoPromoteBest")
                                       .arg(QLatin1String(kBasicBruteForceSearchId));
        comparable.storedOptions.remove(storedKey);
        auto other = snapshot;
        other.storedOptions.remove(storedKey);
        return comparable == other;
    };
    if (!stillOwns()) return false;
    restoring_ = true;
    emit stateChanged(); // can synchronously hand control back to the human
    const bool applied = stillOwns() && search->setLocalBasicBuildOnBest(revision, expected, wanted) &&
                         sameTarget() && search->setup()->revision() == revision + 1 &&
                         search->localBasicBuildOnBest() == wanted;
    if (applied) position_ = destination;
    notePasses();
    restoring_ = false;
    emit stateChanged();
    return applied;
}

bool EditHistory::restoreLocalFeature(LocalFeatureEdit edit, bool undo) {
    if (!controller_ || !viewer_ || gestureDepth_ || restoring_) return false;
    const auto search = controller_;
    const auto view = viewer_;
    const auto pos = position_;
    const auto entries = states_.size();
    const auto generation = sourceGeneration_;
    const auto revision = search->setup()->revision();
    const auto stillHere = [&] {
        return search && view && controller_ == search && viewer_ == view && sourceGeneration_ == generation &&
               (edit.searchIndependent() || search->localVoiceSearchSetupEditable()) && !view->loading() && !view->manualDriving() &&
               !view->rewinding() && position_ == pos && states_.size() == entries && !gestureDepth_;
    };
    if (!stillHere()) return false;
    restoring_ = true;
    emit stateChanged(); // a slot can move focus; recheck after it
    const bool ok = stillHere() && search->setup()->revision() == revision &&
        (!edit.scenarioLoadSerial || view->localScenarioLoadSerial() == *edit.scenarioLoadSerial) &&
        (!edit.comparisonSerial || view->localSettledComparisonSerial() == edit.comparisonSerial) &&
        (edit.isView() ? ApplyLocalFeatureViewEdit(*view, edit, undo) : search->applyLocalFeatureEdit(edit, undo));
    const bool committed = ok && stillHere();
    if (committed) position_ += undo ? -1 : 1;
    notePasses();
    restoring_ = false;
    emit stateChanged();
    return committed;
}

bool EditHistory::undo() {
    if (restoring_) return false;
    settleTimer_.stop();
    settle();
    if (position_ <= 0) return false;
    if (const auto &edit = states_[static_cast<std::size_t>(position_)].featureEdit)
        return restoreLocalFeature(*edit, true);
    const auto buildOnBest = states_[static_cast<std::size_t>(position_)].scalars.value(kBuildOnBestHistory).toMap();
    if (!buildOnBest.isEmpty())
        return restoreBasicBuildOnBest(states_[static_cast<std::size_t>(position_ - 1)], buildOnBest, true);
    const Snapshot &step = states_[static_cast<std::size_t>(position_)];
    const bool passWindows = step.scalars.value(kPassWindowHistory).toBool();
    --position_;
    if (restore(states_[static_cast<std::size_t>(position_)], passWindows, step.passesAfter, step.passesBefore)) return true;
    ++position_;
    emit stateChanged();
    return false;
}

bool EditHistory::redo() {
    if (restoring_) return false;
    settleTimer_.stop();
    settle();
    if (position_ + 1 >= static_cast<int>(states_.size())) return false;
    const auto &next = states_[static_cast<std::size_t>(position_ + 1)];
    if (next.featureEdit) return restoreLocalFeature(*next.featureEdit, false);
    const auto buildOnBest = next.scalars.value(kBuildOnBestHistory).toMap();
    if (!buildOnBest.isEmpty()) return restoreBasicBuildOnBest(next, buildOnBest, false);
    ++position_;
    const auto &wanted = states_[static_cast<std::size_t>(position_)];
    if (restore(wanted, wanted.scalars.value(kPassWindowHistory).toBool(), wanted.passesBefore, wanted.passesAfter)) return true;
    --position_;
    emit stateChanged();
    return false;
}

}  // namespace forevertas::app
