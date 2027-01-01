#include "viewer/visual_layers.h"

#include "app/app_preferences.h"
#include "app/cuboid_target_model.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/search_controller.h"
#include "viewer/race_viewer_controller.h"

#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace forevertas::viewer {
namespace {

constexpr std::array kCarColors{"#ff8a3d", "#3d8dff", "#63c77b", "#c57aeb", "#e7c24f", "#54c7c1",
                                "#f56f70", "#7186f1", "#a8ca4d", "#e881bb", "#4eb1e8", "#b7a45b",
                                "#d95f57", "#936ddb", "#43a98b", "#cf6daf"};
constexpr std::array kPassColors{"#b782df", "#f09d6c", "#69bde7", "#cf7db2", "#8bc46f", "#e4c15d",
                                 "#8e9fe5", "#da7b78", "#60c6b2", "#c793e6", "#d7ad70", "#9cc96a"};

// A setting as its text reads (missing: NaN).
double Number(const QVariant &value) {
    if (!value.isValid()) return std::numeric_limits<double>::quiet_NaN();
    const QString text = value.toString().trimmed();
    if (text.isEmpty()) return 0.0;
    bool ok = false;
    const double number = text.toDouble(&ok);
    return ok ? number : std::numeric_limits<double>::quiet_NaN();
}

QVariantMap Group(const QString &name) { return {{QStringLiteral("group"), true}, {QStringLiteral("name"), name}}; }

QVariantMap Layer(const QString &id, const QString &name, const QString &kind, const QString &color, double width,
                  bool through, double minimum = -1.0, double maximum = -1.0, const QString &runId = {},
                  const QVariant &opacity = {}) {
    return {{QStringLiteral("group"), false},
            {QStringLiteral("id"), id},
            {QStringLiteral("name"), name},
            {QStringLiteral("kind"), kind},
            {QStringLiteral("color"), color},
            {QStringLiteral("width"), width},
            {QStringLiteral("opacity"), opacity.isValid() ? opacity.toDouble()
                                        : id == QStringLiteral("evaluation:window") ? 0.55 : 1.0},
            {QStringLiteral("through"), through},
            {QStringLiteral("minimum"), minimum},
            {QStringLiteral("maximum"), maximum},
            {QStringLiteral("runId"), runId}};
}

// Rows showing the same: what a row looks like, not its window's times.
bool SameStructure(const QVariantList &left, const QVariantList &right) {
    if (left.size() != right.size()) return false;
    static const std::array keys{"group", "name", "id", "kind", "color", "width", "opacity", "through", "runId"};
    for (qsizetype index = 0; index < left.size(); ++index) {
        const QVariantMap a = left.at(index).toMap();
        const QVariantMap b = right.at(index).toMap();
        for (const char *key : keys) {
            if (a.value(QString::fromLatin1(key)) != b.value(QString::fromLatin1(key))) return false;
        }
    }
    return true;
}

}  // namespace

VisualLayers::VisualLayers(QObject *parent) : QObject(parent) {}

QObject *VisualLayers::viewer() const { return viewer_.data(); }

void VisualLayers::setViewer(QObject *viewer) {
    auto *const race = qobject_cast<RaceViewerController *>(viewer);
    if (race == viewer_) return;
    viewer_ = race;
    connectSources();
    emit sourcesChanged();
}

QObject *VisualLayers::controller() const { return controller_.data(); }

void VisualLayers::setController(QObject *controller) {
    auto *const search = qobject_cast<app::SearchController *>(controller);
    if (search == controller_) return;
    controller_ = search;
    connectSources();
    emit sourcesChanged();
}

void VisualLayers::setTab(int tab) {
    if (tab == tab_) return;
    tab_ = tab;
    scheduleRefresh();
}

void VisualLayers::setSelectedLayerId(const QString &id) {
    if (id == selectedLayerId_) return;
    selectedLayerId_ = id;
    emit selectionChanged();
}

void VisualLayers::toggleGroup(const QString &group) {
    if (!collapsed_.remove(group)) collapsed_.insert(group);
    emit rowsChanged();
}

void VisualLayers::connectSources() {
    for (const QMetaObject::Connection &connection : std::as_const(connections_)) disconnect(connection);
    connections_.clear();
    if (viewer_ == nullptr || controller_ == nullptr) return;
    const auto refreshOn = [this](const auto *source, auto signal) {
        connections_.push_back(connect(source, signal, this, &VisualLayers::scheduleRefresh));
    };
    refreshOn(viewer_.data(), &RaceViewerController::runsChanged);
    refreshOn(viewer_.data(), &RaceViewerController::trajectoriesChanged);
    refreshOn(viewer_.data(), &RaceViewerController::selectedRunChanged);
    refreshOn(controller_.data(), &app::SearchController::evaluationTargetIdChanged);
    refreshOn(controller_.data(), &app::SearchController::evaluationTargetSettingsChanged);
    refreshOn(controller_.data(), &app::SearchController::modifierPassesChanged);
    refreshOn(controller_.data(), &app::SearchController::simulationHorizonMsChanged);
    refreshOn(&app::AppPreferences::Instance(), &app::AppPreferences::drawTargetsThroughBlocksChanged);
    // targets: only a new one, one gone or renamed lists anew
    const auto targetsOn = [this](const auto *source, auto signal) {
        connections_.push_back(connect(source, signal, this, &VisualLayers::noteTargets));
    };
    targetsOn(controller_->cuboidTargets(), &app::CuboidTargetModel::targetsChanged);
    targetsOn(controller_->customVolumeTargets(), &app::CustomVolumeTargetModel::targetsChanged);
    targetsOn(controller_->poseTargets(), &app::PoseTargetModel::targetsChanged);
    connections_.push_back(connect(viewer_.data(), &RaceViewerController::visualStylesChanged, this,
                                   &VisualLayers::selectionChanged));
    // what may draw through blocks
    const auto throughOn = [this](const auto *source, auto signal) {
        connections_.push_back(connect(source, signal, this, &VisualLayers::throughBlocksChanged));
    };
    throughOn(viewer_.data(), &RaceViewerController::visualStylesChanged);
    throughOn(viewer_.data(), &RaceViewerController::trajectoriesChanged);
    throughOn(viewer_.data(), &RaceViewerController::runsChanged);
    throughOn(&app::AppPreferences::Instance(), &app::AppPreferences::drawTargetsThroughBlocksChanged);
    throughOn(controller_->cuboidTargets(), &app::CuboidTargetModel::targetsChanged);
    throughOn(controller_->customVolumeTargets(), &app::CustomVolumeTargetModel::targetsChanged);
    throughOn(controller_->poseTargets(), &app::PoseTargetModel::targetsChanged);
    noteTargets();
    scheduleRefresh();
}

void VisualLayers::noteTargets() {
    if (controller_ == nullptr) return;
    QString signature;
    for (const QVariantList &targets : {controller_->cuboidTargets()->targets(),
                                        controller_->customVolumeTargets()->targets(),
                                        controller_->poseTargets()->targets()}) {
        for (const QVariant &target : targets) {
            const QVariantMap map = target.toMap();
            signature += map.value(QStringLiteral("id")).toString() + QLatin1Char(':') +
                         map.value(QStringLiteral("name")).toString() + QLatin1Char('|');
        }
        signature += QLatin1Char('/');
    }
    if (signature == targetSignature_) return;
    targetSignature_ = signature;
    scheduleRefresh();
}

void VisualLayers::scheduleRefresh() {
    if (refreshScheduled_) return;
    refreshScheduled_ = true;
    QTimer::singleShot(0, this, [this] {
        refreshScheduled_ = false;
        refresh();
    });
}

void VisualLayers::refresh() {
    const QVariantList windows = build(1);
    if (!SameStructure(windowRows_, windows)) {
        windowRows_ = windows;
        emit timeWindowsChanged();
    }
    const QVariantList next = tab_ == 1 ? windowRows_ : build(tab_);
    if (!SameStructure(rows_, next)) {
        rows_ = next;
        emit rowsChanged();
        emit selectionChanged();
    }
}

QVariantList VisualLayers::build(int tab) const {
    QVariantList result;
    if (viewer_ == nullptr || controller_ == nullptr) return result;
    const QString selectedRun = viewer_->selectedRunId();
    if (tab == 0) {
        result.push_back(Group(tr("Cars")));
        const QVariantList runs = viewer_->runOptions();
        for (qsizetype index = 0; index < runs.size(); ++index) {
            const QVariantMap run = runs.at(index).toMap();
            const qsizetype color = run.value(QStringLiteral("colorIndex"), index).toLongLong();
            result.push_back(Layer(QStringLiteral("car:") + run.value(QStringLiteral("id")).toString(),
                                   run.value(QStringLiteral("name")).toString() + tr(" car"), QStringLiteral("car"),
                                   QString::fromLatin1(kCarColors[static_cast<std::size_t>(color) % kCarColors.size()]),
                                   2.0, false));
        }
        if (viewer_->improvementCarCount() > 0) {
            result.push_back(Layer(QStringLiteral("car:improvements"), tr("Improvement cars"), QStringLiteral("car"),
                                   QStringLiteral("#ffffff"), 2.0, false));
        }
        result.push_back(Group(tr("Trajectories")));
        const QVariantList paths = viewer_->trajectoryPaths();
        for (qsizetype index = 0; index < paths.size(); ++index) {
            const QVariantMap path = paths.at(index).toMap();
            const QString id = path.contains(QStringLiteral("visualId"))
                    ? path.value(QStringLiteral("visualId")).toString()
                    : QStringLiteral("trajectory:") +
                              (path.contains(QStringLiteral("runId"))
                                       ? path.value(QStringLiteral("runId")).toString()
                                       : QStringLiteral("improvement:%1").arg(index));
            result.push_back(Layer(id, path.value(QStringLiteral("name")).toString(), QStringLiteral("trajectory"),
                                   path.value(QStringLiteral("color")).toString(), 3.0, false, -1.0, -1.0, QString(),
                                   path.value(QStringLiteral("opacity"))));
        }
    } else if (tab == 1) {
        const double horizon = Number(controller_->property("simulationHorizonMs"));
        result.push_back(Group(tr("Evaluation")));
        const QVariantMap evaluation = controller_->property("evaluationTargetSettings").toMap();
        const QString targetId = controller_->property("evaluationTargetId").toString();
        // (the scripted target's end of 0 is the search's end)
        const double end = Number(evaluation.value(QStringLiteral("maxTimeMs")));
        const bool toHorizon = evaluation.value(QStringLiteral("maxTimeMode")).toString() == QStringLiteral("horizon") ||
                               (targetId == QStringLiteral("scripted-target") && end == 0.0);
        result.push_back(Layer(QStringLiteral("evaluation:window"), tr("Evaluation window"), QStringLiteral("window"),
                               QStringLiteral("#80e0b4"), 4.0, true,
                               Number(evaluation.value(QStringLiteral("minTimeMs"))), toHorizon ? horizon : end,
                               selectedRun));
        const bool finish = targetId == QStringLiteral("precise-finish-time");
        const bool stunts = targetId == QStringLiteral("stunt-points");
        result.push_back(Layer(finish ? QStringLiteral("target:finish")
                               : stunts ? QStringLiteral("evaluation:stunt-deadline") : QStringLiteral("evaluation:event"),
                               finish ? tr("Finish event") : stunts ? tr("Stunt event") : tr("Evaluation event"),
                               QStringLiteral("marker"), QStringLiteral("#fff276"), 2.0, true));
        result.push_back(Group(tr("Modifiers")));
        const QVariantList passes = controller_->modifierPasses();
        for (qsizetype index = 0; index < passes.size(); ++index) {
            const QVariantMap pass = passes.at(index).toMap();
            if (pass.contains(QStringLiteral("enabled")) && !pass.value(QStringLiteral("enabled")).toBool()) continue;
            const QVariantMap settings = pass.value(QStringLiteral("settings")).toMap();
            result.push_back(Layer(
                    QStringLiteral("modifier:%1").arg(index), tr("Pass %1").arg(index + 1), QStringLiteral("window"),
                    QString::fromLatin1(kPassColors[static_cast<std::size_t>(index) % kPassColors.size()]), 2.0, true,
                    Number(settings.value(QStringLiteral("minTimeMs"))),
                    settings.value(QStringLiteral("maxTimeMode")).toString() == QStringLiteral("horizon")
                            ? std::max(0.0, horizon - viewer_->tickDurationMs())
                            : Number(settings.value(QStringLiteral("maxTimeMs"))),
                    selectedRun));
        }
        result.push_back(Group(tr("Simulation")));
        result.push_back(Layer(QStringLiteral("simulation:horizon"), tr("Simulation horizon"), QStringLiteral("marker"),
                               QStringLiteral("#e8b959"), 2.0, true));
        result.push_back(Layer(QStringLiteral("evaluation:stunt-deadline"), tr("Stunt deadline"),
                               QStringLiteral("marker"), QStringLiteral("#fff276"), 2.0, true));
        result.push_back(Group(tr("Conditions")));
        result.push_back(Layer(QStringLiteral("condition:threshold"), tr("Condition threshold"),
                               QStringLiteral("condition"), QStringLiteral("#e47a77"), 1.5, true));
    } else {
        const bool through = app::AppPreferences::Instance().drawTargetsThroughBlocks();
        const auto named = [](const QVariantMap &target, const QString &fallback) {
            const QVariant name = target.value(QStringLiteral("name"));
            return name.isValid() && !name.isNull() ? name.toString() : fallback;
        };
        result.push_back(Group(tr("Volumes")));
        for (const QVariant &value : controller_->cuboidTargets()->targets()) {
            const QVariantMap target = value.toMap();
            result.push_back(Layer(QStringLiteral("target:cuboid:") + target.value(QStringLiteral("id")).toString(),
                                   target.value(QStringLiteral("name")).toString(), QStringLiteral("target"),
                                   QStringLiteral("#55a7d8"), 2.0, through, -1.0, -1.0, QString(), 0.3));
        }
        const QVariantList volumes = controller_->customVolumeTargets()->targets();
        for (qsizetype index = 0; index < volumes.size(); ++index) {
            const QVariantMap target = volumes.at(index).toMap();
            result.push_back(Layer(QStringLiteral("target:custom:") + target.value(QStringLiteral("id")).toString(),
                                   named(target, tr("Custom volume %1").arg(index + 1)), QStringLiteral("target"),
                                   QStringLiteral("#ca7ccc"), 2.0, through, -1.0, -1.0, QString(), 0.14));
        }
        result.push_back(Group(tr("Pose cars")));
        const QVariantList poses = controller_->poseTargets()->targets();
        for (qsizetype index = 0; index < poses.size(); ++index) {
            const QVariantMap target = poses.at(index).toMap();
            result.push_back(Layer(QStringLiteral("target:pose:") + target.value(QStringLiteral("id")).toString(),
                                   named(target, tr("Pose car %1").arg(index + 1)), QStringLiteral("target"),
                                   QStringLiteral("#65a7d8"), 2.0, through, -1.0, -1.0, QString(), 0.36));
        }
        result.push_back(Group(tr("Other targets")));
        result.push_back(Layer(QStringLiteral("target:point"), tr("Point target"), QStringLiteral("target"),
                               QStringLiteral("#f6a45a"), 2.0, true));
        result.push_back(Layer(QStringLiteral("target:velocity"), tr("Velocity direction"), QStringLiteral("target"),
                               QStringLiteral("#65d0e2"), 3.0, true));
        result.push_back(Layer(QStringLiteral("target:finish"), tr("Finish event"), QStringLiteral("target"),
                               QStringLiteral("#fff276"), 2.0, true));
    }
    return result;
}

QVariantList VisualLayers::visibleRows() const {
    QVariantList result;
    bool folded = false;
    for (const QVariant &value : rows_) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("group")).toBool()) {
            folded = collapsed_.contains(row.value(QStringLiteral("name")).toString());
            result.push_back(value);
        } else if (!folded) {
            result.push_back(value);
        }
    }
    return result;
}

QVariantList VisualLayers::timeWindows() const {
    QVariantList result;
    for (const QVariant &value : windowRows_) {
        const QVariantMap row = value.toMap();
        if (!row.value(QStringLiteral("group")).toBool() && row.value(QStringLiteral("kind")) == QStringLiteral("window")) {
            result.push_back(value);
        }
    }
    return result;
}

QVariant VisualLayers::selectedLayer() const {
    QVariant first;
    for (const QVariant &value : rows_) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("group")).toBool()) continue;
        if (row.value(QStringLiteral("id")).toString() == selectedLayerId_) return value;
        if (!first.isValid()) first = value;
    }
    return first.isValid() ? first : QVariant::fromValue(nullptr);
}

QVariantMap VisualLayers::collapsedGroups() const {
    QVariantMap groups;
    for (const QString &group : collapsed_) groups.insert(group, true);
    return groups;
}

QVariantMap VisualLayers::styleFor(const QVariant &value, quint64) const {
    const QVariantMap row = value.toMap();
    if (row.isEmpty() || row.value(QStringLiteral("group")).toBool() || viewer_ == nullptr) {
        return {{QStringLiteral("visible"), false}, {QStringLiteral("throughBlocks"), false},
                {QStringLiteral("color"), QStringLiteral("#ffffff")}, {QStringLiteral("width"), 2.0},
                {QStringLiteral("opacity"), 1.0}, {QStringLiteral("linePattern"), QStringLiteral("solid")}};
    }
    const QVariantMap saved = viewer_->visualStyle(row.value(QStringLiteral("id")).toString());
    const auto either = [&](const char *key, const QVariant &fallback) {
        const QVariant value = saved.value(QString::fromLatin1(key));
        return value.isValid() && !value.isNull() ? value : fallback;
    };
    return {{QStringLiteral("visible"), either("visible", true)},
            {QStringLiteral("throughBlocks"), either("throughBlocks", row.value(QStringLiteral("through")))},
            {QStringLiteral("color"), either("color", row.value(QStringLiteral("color")))},
            {QStringLiteral("width"), either("width", row.value(QStringLiteral("width")))},
            {QStringLiteral("opacity"), either("opacity", row.value(QStringLiteral("opacity")))},
            {QStringLiteral("linePattern"),
             either("linePattern", row.value(QStringLiteral("kind")) == QStringLiteral("condition")
                                           ? QStringLiteral("dash") : QStringLiteral("solid"))}};
}

QVariantMap VisualLayers::selectedStyle() const { return styleFor(selectedLayer()); }

bool VisualLayers::anyThroughBlocks() const {
    if (viewer_ == nullptr || controller_ == nullptr) return false;
    const auto through = [this](const QString &id, const QVariantMap &defaults) {
        const QVariantMap style = viewer_->visualStyleOr(id, defaults);
        return style.value(QStringLiteral("visible")).toBool() && style.value(QStringLiteral("throughBlocks")).toBool();
    };
    for (const QVariant &value : viewer_->trajectoryPaths()) {
        const QVariantMap path = value.toMap();
        if (path.value(QStringLiteral("visible"), true).toBool() &&
            through(path.value(QStringLiteral("visualId")).toString(),
                    {{QStringLiteral("color"), path.value(QStringLiteral("color"))}})) {
            return true;
        }
    }
    for (const QVariant &value : viewer_->runOptions()) {
        if (through(QStringLiteral("car:") + value.toMap().value(QStringLiteral("id")).toString(), {})) return true;
    }
    if (viewer_->improvementCarCount() > 0 && through(QStringLiteral("car:improvements"), {})) return true;
    const QVariantMap targetDefaults{
            {QStringLiteral("throughBlocks"), app::AppPreferences::Instance().drawTargetsThroughBlocks()}};
    const std::array<std::pair<QString, QVariantList>, 3> targets{
            std::pair{QStringLiteral("cuboid"), controller_->cuboidTargets()->targets()},
            std::pair{QStringLiteral("custom"), controller_->customVolumeTargets()->targets()},
            std::pair{QStringLiteral("pose"), controller_->poseTargets()->targets()}};
    for (const auto &[kind, entries] : targets) {
        for (const QVariant &entry : entries) {
            if (through(QStringLiteral("target:") + kind + QLatin1Char(':') +
                                entry.toMap().value(QStringLiteral("id")).toString(),
                        targetDefaults)) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace forevertas::viewer
