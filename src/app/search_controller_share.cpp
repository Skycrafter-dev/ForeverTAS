// A tab's setup as a settings code holds it, and a settings code applied to
// the tab (docs/TABS.md, "Run codes and settings codes").
#include "app/search_controller.h"

#include "searches/algorithm_registry.h"

#include <QQuaternion>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <vector>

namespace forevertas::app {
namespace {

OptionSettings ToOptionSettings(const QVariantMap &values) {
    OptionSettings settings;
    for (auto entry = values.cbegin(); entry != values.cend(); ++entry)
        settings[entry.key().toStdString()] = entry.value().toString().toStdString();
    return settings;
}

// The same numbers, as text ("1.5" is "1.50"; "1,2;3,4" a polygon's).
bool SameGeometry(const QString &left, const QString &right) {
    static const QRegularExpression separators(QStringLiteral("[,;\\s]+"));
    const QStringList a = left.split(separators, Qt::SkipEmptyParts);
    const QStringList b = right.split(separators, Qt::SkipEmptyParts);
    if (a.size() != b.size()) return false;
    for (qsizetype index = 0; index < a.size(); ++index) {
        bool numberA = false, numberB = false;
        const double x = a[index].toDouble(&numberA), y = b[index].toDouble(&numberB);
        if (numberA != numberB || (numberA ? std::abs(x - y) > 1e-6 : a[index] != b[index])) return false;
    }
    return true;
}

// Picks the shape the settings go to; false when there is none for them (the map is full: its own stay as they are).
template <typename Model, typename Add>
bool ChooseShape(Model &model, const QString &name, const OptionSettings &settings,
                 const std::vector<const char *> &geometry, Add add) {
    // the map's one of that name when it is the same; else the code's own,
    // under the next free name (a map's trigger is never changed by a paste);
    // without a name, any of the map's that is the same (the selected one
    // first), else a new one named as any new one
    if (std::none_of(geometry.begin(), geometry.end(), [&](const char *key) { return settings.count(key) != 0; }))
        return true;   // (no place in the settings: the tab keeps its own)
    const QVariantList shapes = model.targets();
    const auto named = [&shapes](const QString &wanted) {
        for (int row = 0; row < shapes.size(); ++row) {
            if (shapes[row].toMap().value(QStringLiteral("name")).toString().compare(wanted, Qt::CaseInsensitive) == 0)
                return row;
        }
        return -1;
    };
    // ("Box 1", or "Box 1 2" when it came in beside the map's own before)
    const QRegularExpression copy(QStringLiteral("^%1( \\d+)?$").arg(QRegularExpression::escape(name)),
                                  QRegularExpression::CaseInsensitiveOption);
    const auto same = [&](int row) {
        const QVariantMap shape = shapes[row].toMap();
        if (!name.isEmpty() && !copy.match(shape.value(QStringLiteral("name")).toString()).hasMatch()) return false;
        return std::all_of(geometry.begin(), geometry.end(), [&](const char *key) {
            const auto value = settings.find(key);
            return value == settings.end() ||
                   SameGeometry(shape.value(QLatin1String(key)).toString(), QString::fromStdString(value->second));
        });
    };
    int index = -1;
    const int selected = model.selectedIndex();
    if (name.isEmpty() && selected >= 0 && selected < shapes.size() && same(selected)) index = selected;
    for (int row = 0; row < shapes.size() && index < 0; ++row)
        if (same(row)) index = row;
    if (index < 0) {
        QString free = name;
        for (int number = 2; named(free) >= 0; ++number) free = name + QStringLiteral(" %1").arg(number);
        index = add();
        if (index < 0) return false;
        if (!name.isEmpty()) model.setName(index, free);
    }
    model.selectTarget(index);
    return true;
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
        OptionSettings targetSettings = settings.target->settings;
        // a box from before boxes could turn: a straight one
        if (target == QLatin1String(kVolumeEntryEvaluationId) && targetSettings.count("centerX") != 0u) {
            for (const char *const angle : {"yawDegrees", "pitchDegrees", "rollDegrees"}) targetSettings.emplace(angle, "0");
        }
        std::vector<const char *> geometry;   // the target's settings that are a shape of the map's
        bool placed = true;
        if (target == QLatin1String(kVolumeEntryEvaluationId)) {
            geometry = {"centerX", "centerY", "centerZ", "sizeX", "sizeY", "sizeZ",
                        "yawDegrees", "pitchDegrees", "rollDegrees"};
            placed = ChooseShape(cuboidTargets_, shape, targetSettings, geometry,
                                 [this] { return cuboidTargets_.addTarget(0.0, 0.0, 0.0); });
        } else if (target == QLatin1String(kCustomVolumeEntryEvaluationId)) {
            geometry = {"plane", "originX", "originY", "originZ", "depth", "polygon"};
            const auto plane = settings.target->settings.find("plane");
            const QString planeName = plane != settings.target->settings.end()
                    ? QString::fromStdString(plane->second) : QStringLiteral("xz");
            placed = ChooseShape(customVolumeTargets_, shape, targetSettings, geometry, [this, planeName] {
                return customVolumeTargets_.addTarget(planeName, 0.0, 0.0, 0.0);
            });
        } else if (target == QLatin1String(kPoseTargetEvaluationId)) {
            geometry = {"x", "y", "z", "yawDegrees", "pitchDegrees", "rollDegrees"};
            placed = ChooseShape(poseTargets_, shape, targetSettings, geometry,
                                 [this] { return poseTargets_.addTarget(0.0, 0.0, 0.0, QQuaternion()); });
        }
        for (const auto &[key, value] : targetSettings) {
            if (!placed && std::find(geometry.begin(), geometry.end(), key) != geometry.end()) continue;
            setEvaluationTargetSetting(QString::fromStdString(key), QString::fromStdString(value));
        }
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
