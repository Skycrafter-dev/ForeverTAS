#ifndef FOREVERTAS_APP_SEARCH_CONFIGURATION_MODEL_H
#define FOREVERTAS_APP_SEARCH_CONFIGURATION_MODEL_H

#include "conditions/condition_program.h"
#include "searches/search_runner.h"

#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <cstdint>
#include <optional>
#include <vector>

namespace forevertas::app {

struct SearchComponentConfiguration {
    OptionConfiguration searchAlgorithm;
    std::vector<OptionConfiguration> modifiers;
    OptionConfiguration evaluationTarget;
};

struct SearchConfigurationValidation {
    std::optional<SearchComponentConfiguration> configuration;
    QString error;
    // the search end that fixes the error (the target ends past it), else 0
    std::int64_t fixingHorizonMs = 0;
};

class SetupStore;

// The official Basic strategy's one native boolean. An invalid storage
// value represents an absent override, not an ill-typed option.
struct BasicBuildOnBestState {
    bool enabled = false;
    QVariant stored;
    bool operator==(const BasicBuildOnBestState &other) const {
        return enabled == other.enabled && stored.typeId() == other.stored.typeId() && stored == other.stored;
    }
    bool operator!=(const BasicBuildOnBestState &other) const { return !(*this == other); }
};

// The search, passes and target of a tab, read from and saved to its setup.
class SearchConfigurationModel final {
public:
    explicit SearchConfigurationModel(SetupStore &store);
    // Reads everything again from the setup (after it was replaced).
    void reload();
    // Load only the selections just replaced by a voice transaction. Other
    // passes and a live geometry target's in-memory settings are untouched.
    void reloadVoiceSelections(bool includeTarget, bool restorePasses = false);
    void reloadLocalFeaturePasses() { loadModifierPasses(); }
    void reloadLocalFeatureTargetFields(const QStringList &keys);
    void reloadLocalFeatureEvaluationSelection();

    QVariantList searchAlgorithmOptions() const;
    QVariantList modifierOptions() const;
    QVariantList evaluationTargetOptions() const;
    QString releaseHoldNotice(const QString &conditionScript) const;

    QString searchAlgorithmId() const;
    QString evaluationTargetId() const;
    QVariantMap searchAlgorithmSettings() const;
    QVariantList modifierPasses() const;
    QVariantMap evaluationTargetSettings() const;
    QVariantMap evaluationTargetSettingsFor(const QString &id) const;

    bool setSearchAlgorithmId(const QString &value);
    bool setEvaluationTargetId(const QString &value);
    bool setSearchAlgorithmSetting(const QString &key, const QString &value);
    std::optional<BasicBuildOnBestState> basicBuildOnBest() const;
    bool setBasicBuildOnBest(const BasicBuildOnBestState &expected, const BasicBuildOnBestState &wanted);
    bool setEvaluationTargetSetting(const QString &key,
                                    const QString &value,
                                    bool persist = true);

    bool addModifierPass(const QString &id);
    bool removeModifierPass(int index);
    bool moveModifierPass(int fromIndex, int toIndex);
    bool setModifierPassId(int index, const QString &id);
    bool setModifierPassEnabled(int index, bool enabled);
    bool setModifierPassFlags(const QVariantList &expected, const QList<bool> &enabled);
    // One atomic store write for the common window of enabled unlinked
    // passes. Safe on a detached store for a preview; no unrelated keys.
    // nullopt means the entire edit was refused; an empty list is a no-op.
    std::optional<QVariantList> setEnabledModifierWindows(int startMs, int endMs, QString &problem,
            const std::optional<QList<int>> &onlyOrdinals = std::nullopt);
    bool restoreModifierWindows(const QVariantList &wanted);
    // Undo: the whole list as recorded (modifierPasses(), chains and
    // remembered settings included).
    bool restoreModifierPasses(const QVariantList &recorded);
    // A pass's window chain: {color, linked}; empty when never chained.
    QVariantMap modifierPassChain(int index) const;
    bool setModifierPassChain(int index, const QVariantMap &chain);
    bool setModifierPassSetting(int index,
                                const QString &key,
                                const QString &value);
    bool randomizeModifierSeeds(std::uint32_t entropy);

    SearchConfigurationValidation validate(
            std::uint32_t tickDurationMs,
            std::uint32_t simulationHorizonMs, bool baselineOnly = false,
            const SearchConfigurationModel *strategyPreview = nullptr) const;
    // The map's triggers a custom target's lines may name (inside(box1)).
    // (read fresh by each check: not part of the setup)
    void setConditionTriggers(ConditionTriggers triggers) const { conditionTriggers_ = std::move(triggers); }

private:
    void loadSearchAlgorithmSettings();
    void loadModifierPasses();
    void persistModifierPasses() const;
    void loadEvaluationTargetSettings();
    void persistOptionSetting(const QString &category,
                              const QString &optionId,
                              const QString &key,
                              const QString &value) const;

    SetupStore &store_;
    QString searchAlgorithmId_;
    QString evaluationTargetId_;
    QVariantMap searchAlgorithmSettings_;
    QVariantList modifierPasses_;
    QVariantMap evaluationTargetSettings_;
    mutable ConditionTriggers conditionTriggers_;
};

}  // namespace forevertas::app

#endif
