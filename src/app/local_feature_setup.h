#ifndef FOREVERTAS_APP_LOCAL_FEATURE_SETUP_H
#define FOREVERTAS_APP_LOCAL_FEATURE_SETUP_H

#include "app/app_preferences.h"
#include "searches/release_search_features.h"

#include <QJsonObject>
#include <QPointer>
#include <QStringView>
#include <QVariantMap>
#include <optional>
#include <memory>

namespace forevertas::viewer { class RaceViewerController; struct LocalComparisonHistoryEdge; }

namespace forevertas::app {

class DockLayoutModel;
struct LocalFeaturePanelEdit {
    QPointer<DockLayoutModel> layout;
    QString before;
    QString after;
};

// Only QML's active render view supplies availability. A retained history
// edge cannot keep a closed window alive or write while its renderer is unavailable.
struct LocalFeatureGraphicsView {
    bool ingameWireframeReady = false;
    bool simplifiedRealCarReady = false;
    quint64 revision = 0;
    bool ready(GraphicsViewOption option) const {
        return option == GraphicsViewOption::InGameWireframe
                ? ingameWireframeReady && !simplifiedRealCarReady
                : simplifiedRealCarReady && !ingameWireframeReady;
    }
};

struct LocalFeatureGraphicsEdit {
    std::weak_ptr<const LocalFeatureGraphicsView> view;
    GraphicsViewOption option;
    quint64 externalRevision;
};

enum class LocalFeatureSetup {
    VelocityHold, SteeringHold, TriggerWeight, AntiTrigger, PoseSecondary, LastImprovementCondition,
    TrajectoryTail, ComparisonOffset, ComparisonShift, CheckpointCollisionDistance, RaceGoal, SearchControlsPanel, ComparisonInputs, InGameWireframe, SimplifiedRealCar, SearchConditionWindow
};

inline std::optional<LocalFeatureSetup> LocalFeatureSetupKind(QStringView kind, const QJsonObject &fields) {
    using F = LocalFeatureSetup;
    if (kind == u"velocity_hold_v1") return F::VelocityHold;
    if (kind == u"steering_hold_v1") return F::SteeringHold;
    if (kind == u"trigger_weight_v1") return F::TriggerWeight;
    if (kind == u"anti_trigger_v1") return F::AntiTrigger;
    if (kind == u"pose_secondary_v1") return F::PoseSecondary;
    if (release_search::kLastImprovementCar && kind == u"last_improvement_condition_v1") return F::LastImprovementCondition;
    if (kind == u"trajectory_tail_v1") return F::TrajectoryTail;
    if (kind == u"comparison_offset_v1") return F::ComparisonOffset;
    if (kind == u"comparison_inputs_v1") return F::ComparisonInputs;
    if (kind == u"comparison_shift_v1") return F::ComparisonShift;
    if (kind == u"checkpoint_collision_distance_v1") return F::CheckpointCollisionDistance;
    if (kind == u"race_goal_v1") return F::RaceGoal;
    if (kind == u"search_controls_panel_v1") return F::SearchControlsPanel;
    if (kind == u"ingame_wireframe_v1") return F::InGameWireframe;
    if (kind == u"simplified_real_car_v1") return F::SimplifiedRealCar;
    // Keep the existing Conditions ABI. Clock/ordinal windows need the
    // narrower staged append so the merged script is validated before editing.
    if (kind == u"condition") {
        const auto text = fields.value(QStringLiteral("expr")).toString().trimmed().toLower();
        if ((text.startsWith(QLatin1String("always ")) || text.startsWith(QLatin1String("once "))) &&
            (text.contains(QLatin1String("iterations")) || text.contains(QLatin1String("time_since"))))
            return F::SearchConditionWindow;
    }
    return {};
}

// Exact incoming history edge: the affected SetupStore keys (an invalid
// QVariant means absent), or one view value. Never restores an entire tab
// setup, replaces a pass, or applies an old offset to a new comparison.
struct LocalFeatureEdit {
    enum class Scope { Target, Modifier, Conditions, TrajectoryTail, ComparisonOffset, EvaluationSelection, SearchControlsPanel, ComparisonInputs, GraphicsView, CustomTarget };
    Scope scope;
    QVariantMap before, after;
    QString targetId;
    QString speech;
    qint64 viewBefore = 0, viewAfter = 0;
    std::optional<quint64> comparisonSerial;
    std::optional<quint64> scenarioLoadSerial{};
    std::shared_ptr<LocalFeaturePanelEdit> panel{};
    std::shared_ptr<viewer::LocalComparisonHistoryEdge> comparisonEdge{};
    std::shared_ptr<LocalFeatureGraphicsEdit> graphicsView{};
    bool searchIndependent() const { return panel || graphicsView; }
    bool isView() const {
        return scope == Scope::TrajectoryTail || scope == Scope::ComparisonOffset || scope == Scope::SearchControlsPanel || scope == Scope::ComparisonInputs || scope == Scope::GraphicsView;
    }
    bool changed() const {
        if (scope == Scope::SearchControlsPanel) return panel && panel->before != panel->after;
        if (scope == Scope::ComparisonInputs) return bool(comparisonEdge);
        return scope == Scope::TrajectoryTail || scope == Scope::ComparisonOffset || scope == Scope::GraphicsView
                ? viewBefore != viewAfter : before != after;
    }
};

bool ApplyLocalFeatureViewEdit(viewer::RaceViewerController &race, const LocalFeatureEdit &edit, bool undo);

inline std::optional<qint64> LocalFeatureInteger(const QJsonValue &value, int min, int max) {
    if (!value.isDouble()) return {};
    const auto n = value.toInteger(qint64(min) - 1);
    return n >= min && n <= max ? std::optional<qint64>(n) : std::nullopt;
}

}  // namespace forevertas::app

#endif
