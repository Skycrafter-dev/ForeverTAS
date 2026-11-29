// A tab's setup as a settings code holds it, and a settings code applied to
// the tab (docs/TABS.md, "Run codes and settings codes").
#include "app/search_controller.h"

#include "searches/algorithm_registry.h"

#include <QQuaternion>

namespace forevertas::app {
namespace {

OptionSettings ToOptionSettings(const QVariantMap &values) {
    OptionSettings settings;
    for (auto entry = values.cbegin(); entry != values.cend(); ++entry)
        settings[entry.key().toStdString()] = entry.value().toString().toStdString();
    return settings;
}

// The shape a target judges against, by its name in the target's list: the
// one of that name, else a new one (else the one selected when the list is
// full). Its place comes with the target's settings.
template <typename Model, typename Add>
void ChooseShape(Model &model, const QString &name, Add add) {
    const QVariantList shapes = model.targets();
    int index = -1;
    for (int row = 0; row < shapes.size(); ++row) {
        if (shapes[row].toMap().value(QStringLiteral("name")).toString().compare(name, Qt::CaseInsensitive) == 0) {
            index = row;
            break;
        }
    }
    if (index < 0) {
        index = add();
        if (index >= 0) model.setName(index, name);
    }
    if (index < 0) index = model.selectedIndex();
    if (index >= 0) model.selectTarget(index);
}

}  // namespace

share::ShareSettings SearchController::shareSettings() const {
    share::ShareSettings settings;
    settings.search = OptionConfiguration{configuration_.searchAlgorithmId().toStdString(),
                                          ToOptionSettings(configuration_.searchAlgorithmSettings())};
    std::vector<share::SharePass> passes;
    const QVariantList configured = configuration_.modifierPasses();
    for (int index = 0; index < configured.size(); ++index) {
        const QVariantMap pass = configured[index].toMap();
        share::SharePass shared{{pass.value(QStringLiteral("id")).toString().toStdString(),
                                 ToOptionSettings(pass.value(QStringLiteral("settings")).toMap())},
                                pass.value(QStringLiteral("enabled"), true).toBool(),
                                std::nullopt};
        const QVariantMap chain = configuration_.modifierPassChain(index);
        if (!chain.isEmpty()) {
            shared.chain = share::ShareWindowChain{chain.value(QStringLiteral("color")).toString().toStdString(),
                                                   chain.value(QStringLiteral("linked")).toBool()};
        }
        passes.push_back(std::move(shared));
    }
    settings.passes = std::move(passes);
    const QString target = configuration_.evaluationTargetId();
    settings.target = OptionConfiguration{target.toStdString(),
                                          ToOptionSettings(configuration_.evaluationTargetSettings())};
    QVariantMap shape;
    if (target == QLatin1String(kVolumeEntryEvaluationId)) shape = cuboidTargets_.selectedTarget();
    if (target == QLatin1String(kCustomVolumeEntryEvaluationId)) shape = customVolumeTargets_.selectedTarget();
    if (target == QLatin1String(kPoseTargetEvaluationId)) shape = poseTargets_.selectedTarget();
    settings.targetShapeName = shape.value(QStringLiteral("name")).toString().toStdString();
    settings.conditionScript = conditionScript_.toStdString();
    bool parsed = false;
    const uint horizon = simulationHorizonMs_.trimmed().toUInt(&parsed);
    if (parsed) settings.simulationHorizonMs = horizon;
    if (tas_ != nullptr) {
        settings.mapKey = tas_->mapKey().toStdString();
        settings.mapName = tas_->mapName().toStdString();
    }
    return settings;
}

bool SearchController::applyShareSettings(const share::ShareSettings &settings) {
    if (running_ || stopping_) return false;
    // all or nothing: a search, pass or target this version lacks changes nothing
    if (settings.search && FindSearchAlgorithm(settings.search->id) == nullptr) return false;
    if (settings.target && FindEvaluationTarget(settings.target->id) == nullptr) return false;
    if (settings.passes) {
        for (const share::SharePass &pass : *settings.passes)
            if (FindModifier(pass.pass.id) == nullptr) return false;
    }
    // the code's windows as they are: no chain moves one while they are set
    propagatingWindowChain_ = true;
    if (settings.search) {
        setSearchAlgorithmId(QString::fromStdString(settings.search->id));
        for (const auto &[key, value] : settings.search->settings)
            setSearchAlgorithmSetting(QString::fromStdString(key), QString::fromStdString(value));
    }
    if (settings.passes) {
        while (!configuration_.modifierPasses().isEmpty())
            configuration_.removeModifierPass(static_cast<int>(configuration_.modifierPasses().size()) - 1);
        for (const share::SharePass &pass : *settings.passes) {
            if (!configuration_.addModifierPass(QString::fromStdString(pass.pass.id))) continue;
            const int index = static_cast<int>(configuration_.modifierPasses().size()) - 1;
            for (const auto &[key, value] : pass.pass.settings)
                configuration_.setModifierPassSetting(index, QString::fromStdString(key), QString::fromStdString(value));
            configuration_.setModifierPassEnabled(index, pass.enabled);
            configuration_.setModifierPassChain(
                    index, pass.chain ? QVariantMap{{QStringLiteral("color"), QString::fromStdString(pass.chain->color)},
                                                    {QStringLiteral("linked"), pass.chain->linked}}
                                      : QVariantMap{});
        }
        emit modifierPassesChanged();
    }
    if (settings.target) {
        const QString target = QString::fromStdString(settings.target->id);
        setEvaluationTargetId(target);
        const QString shape = QString::fromStdString(settings.targetShapeName);
        if (!shape.isEmpty()) {
            if (target == QLatin1String(kVolumeEntryEvaluationId)) {
                ChooseShape(cuboidTargets_, shape, [this] { return cuboidTargets_.addTarget(0.0, 0.0, 0.0); });
            } else if (target == QLatin1String(kCustomVolumeEntryEvaluationId)) {
                const auto plane = settings.target->settings.find("plane");
                const QString planeName = plane != settings.target->settings.end()
                        ? QString::fromStdString(plane->second) : QStringLiteral("xz");
                ChooseShape(customVolumeTargets_, shape, [this, planeName] {
                    return customVolumeTargets_.addTarget(planeName, 0.0, 0.0, 0.0);
                });
            } else if (target == QLatin1String(kPoseTargetEvaluationId)) {
                ChooseShape(poseTargets_, shape, [this] { return poseTargets_.addTarget(0.0, 0.0, 0.0, QQuaternion()); });
            }
        }
        for (const auto &[key, value] : settings.target->settings)
            setEvaluationTargetSetting(QString::fromStdString(key), QString::fromStdString(value));
    }
    if (settings.conditionScript) setConditionScript(QString::fromStdString(*settings.conditionScript));
    if (settings.simulationHorizonMs) setSimulationHorizonMs(QString::number(*settings.simulationHorizonMs));
    propagatingWindowChain_ = false;
    ++windowChainRevision_;
    emit windowChainsChanged();
    refreshValidation();
    return true;
}

}  // namespace forevertas::app
