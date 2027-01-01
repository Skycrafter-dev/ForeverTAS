#include "app/search_configuration_model.h"
#include "searches/setting_labels.h"
#include "app/setup_store.h"

#include "input_timeline_time.h"
#include "searches/algorithm_registry.h"
#include "searches/release_search_features.h"
#include "searches/search_runner.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <limits>
#include <memory>
#include <random>
#include <utility>

namespace forevertas::app {
namespace {

constexpr char kSearchAlgorithmKey[] = "selection/searchAlgorithm";
constexpr char kModifierPassesKey[] = "composition/modifiers";
constexpr char kEvaluationTargetKey[] = "selection/evaluationTarget";

QString StoredValue(const SetupStore &store, const char *key, const QString &fallback) {
    return store.value(QLatin1String(key), fallback).toString();
}

QString OptionSettingPath(const QString &category,
                          const QString &optionId,
                          const QString &key) {
    return QStringLiteral("configuration/%1/%2/%3")
            .arg(category, optionId, key);
}

OptionSettings ToOptionSettings(const QVariantMap &values) {
    OptionSettings settings;
    for (auto iterator = values.constBegin(); iterator != values.constEnd();
         ++iterator) {
        settings.emplace(iterator.key().toStdString(),
                         iterator.value().toString().toStdString());
    }
    return settings;
}

QVariantMap ToVariantMap(const OptionSettings &settings) {
    QVariantMap values;
    for (const auto &[key, value] : settings) {
        values.insert(QString::fromStdString(key),
                      QString::fromStdString(value));
    }
    if (settings.count("maxTimeMs")) values.insert(QStringLiteral("maxTimeMode"), QStringLiteral("fixed"));
    return values;
}

bool AcceptsOptionKey(const OptionSettings &defaults, const QString &key) {
    return defaults.count(key.toStdString()) != 0 ||
            (key == QLatin1String("maxTimeMode") && defaults.count("maxTimeMs") != 0);
}

QVariantMap ModifierPassValue(const ModifierRegistration &registration,
                              const QVariantMap &settings,
                              bool enabled = true) {
    return QVariantMap{
            {QStringLiteral("id"), QString::fromStdString(registration.id)},
            {QStringLiteral("enabled"), enabled},
            {QStringLiteral("settings"), settings}};
}

template<typename Registration>
QVariantMap LoadOptionSettings(const SetupStore &storage, const QString &category,
                               const Registration &registration) {
    QVariantMap values;
    for (const auto &[key, defaultValue] : registration.defaultSettings) {
        const QString qKey = QString::fromStdString(key);
        const QString path = OptionSettingPath(
                category, QString::fromStdString(registration.id), qKey);
        values.insert(qKey, storage.value(path, QString::fromStdString(defaultValue)).toString());
    }
    if (registration.defaultSettings.count("maxTimeMs")) {
        values.insert(QStringLiteral("maxTimeMode"), storage.value(OptionSettingPath(
                category, QString::fromStdString(registration.id), QStringLiteral("maxTimeMode")),
                QStringLiteral("fixed")).toString());
    }
    return values;
}

template<typename Registration>
QVariantList OptionList(const std::vector<Registration> &registrations) {
    QVariantList options;
    options.reserve(static_cast<qsizetype>(registrations.size()));
    for (const Registration &registration : registrations) {
        options.push_back(QVariantMap{
                {QStringLiteral("id"),
                 QString::fromStdString(registration.id)},
                {QStringLiteral("label"),
                 QString::fromStdString(registration.displayName)},
                {QStringLiteral("settingsComponent"),
                 QString::fromStdString(registration.settingsComponent)}});
    }
    return options;
}

}  // namespace

SearchConfigurationModel::SearchConfigurationModel(SetupStore &store) : store_(store) {
    reload();
}

void SearchConfigurationModel::reload() {
    reloadVoiceSelections(true);
    loadModifierPasses();
}

void SearchConfigurationModel::reloadVoiceSelections(bool includeTarget, bool restorePasses) {
    const OptionConfiguration defaultSearch = DefaultSearchAlgorithmConfiguration();
    searchAlgorithmId_ = StoredValue(store_,
            kSearchAlgorithmKey, QString::fromStdString(defaultSearch.id));

    if (const SearchAlgorithmRegistration *const registration =
                FindSearchAlgorithm(searchAlgorithmId_.toStdString())) {
        const QString canonical = QString::fromStdString(registration->id);
        if (searchAlgorithmId_ != canonical) {
            searchAlgorithmId_ = canonical;
            store_.setValue(
                    QLatin1String(kSearchAlgorithmKey), canonical);
        }
    } else {
        searchAlgorithmId_ = QString::fromStdString(defaultSearch.id);
    }

    loadSearchAlgorithmSettings();
    if (restorePasses) loadModifierPasses();
    if (!includeTarget) return;
    const OptionConfiguration defaultEvaluation = DefaultEvaluationTargetConfiguration();
    evaluationTargetId_ = StoredValue(store_,
            kEvaluationTargetKey, QString::fromStdString(defaultEvaluation.id));
    if (const EvaluationTargetRegistration *const registration =
                FindEvaluationTarget(evaluationTargetId_.toStdString())) {
        const QString canonical = QString::fromStdString(registration->id);
        if (evaluationTargetId_ != canonical) {
            evaluationTargetId_ = canonical;
            store_.setValue(
                    QLatin1String(kEvaluationTargetKey), canonical);
        }
    } else {
        evaluationTargetId_ = QString::fromStdString(defaultEvaluation.id);
    }

    loadSearchAlgorithmSettings();
    loadModifierPasses();
    loadEvaluationTargetSettings();
}

QVariantList SearchConfigurationModel::searchAlgorithmOptions() const {
    return OptionList(SearchAlgorithmRegistry());
}

QVariantList SearchConfigurationModel::modifierOptions() const {
    return OptionList(ModifierRegistry());
}

QVariantList SearchConfigurationModel::evaluationTargetOptions() const {
    return OptionList(EvaluationTargetRegistry());
}

QString SearchConfigurationModel::releaseHoldNotice(const QString &conditionScript) const {
    if (const auto *reason = release_search::HeldScriptFeature(conditionScript.toStdString()))
        return QString::fromLatin1(reason);
    if (evaluationTargetId_ == QLatin1String(kScriptedTargetEvaluationId))
        if (const auto *reason = release_search::HeldScriptFeature(
                    evaluationTargetSettings_.value(QStringLiteral("script")).toString().toStdString()))
            return QString::fromLatin1(reason);
    return {};
}

QString SearchConfigurationModel::searchAlgorithmId() const {
    return searchAlgorithmId_;
}

QString SearchConfigurationModel::evaluationTargetId() const {
    return evaluationTargetId_;
}

QVariantMap SearchConfigurationModel::searchAlgorithmSettings() const {
    return searchAlgorithmSettings_;
}

QVariantList SearchConfigurationModel::modifierPasses() const {
    return modifierPasses_;
}

QVariantMap SearchConfigurationModel::evaluationTargetSettings() const {
    return evaluationTargetSettings_;
}

QVariantMap SearchConfigurationModel::evaluationTargetSettingsFor(
        const QString &id) const {
    const EvaluationTargetRegistration *const registration =
            FindEvaluationTarget(id.toStdString());
    if (registration == nullptr) return {};
    return LoadOptionSettings(store_, QStringLiteral("evaluation"), *registration);
}

bool SearchConfigurationModel::setSearchAlgorithmId(const QString &value) {
    const SearchAlgorithmRegistration *const registration =
            FindSearchAlgorithm(value.toStdString());
    const QString canonical = registration == nullptr
            ? value
            : QString::fromStdString(registration->id);
    if (searchAlgorithmId_ == canonical) return false;
    searchAlgorithmId_ = canonical;
    store_.setValue(QLatin1String(kSearchAlgorithmKey), canonical);
    loadSearchAlgorithmSettings();
    return true;
}

bool SearchConfigurationModel::setEvaluationTargetId(const QString &value) {
    const EvaluationTargetRegistration *const registration =
            FindEvaluationTarget(value.toStdString());
    const QString canonical = registration == nullptr
            ? value
            : QString::fromStdString(registration->id);
    if (evaluationTargetId_ == canonical) return false;
    evaluationTargetId_ = canonical;
    store_.setValue(QLatin1String(kEvaluationTargetKey), canonical);
    loadEvaluationTargetSettings();
    return true;
}

bool SearchConfigurationModel::setSearchAlgorithmSetting(
        const QString &key,
        const QString &value) {
    const SearchAlgorithmRegistration *const registration =
            FindSearchAlgorithm(searchAlgorithmId_.toStdString());
    if (registration == nullptr ||
        registration->defaultSettings.find(key.toStdString()) ==
                registration->defaultSettings.end() ||
        searchAlgorithmSettings_.value(key).toString() == value) {
        return false;
    }
    searchAlgorithmSettings_.insert(key, value);
    persistOptionSetting(
            QStringLiteral("search"), searchAlgorithmId_, key, value);
    return true;
}

std::optional<BasicBuildOnBestState> SearchConfigurationModel::basicBuildOnBest() const {
    if (searchAlgorithmId_ != QLatin1String(kBasicBruteForceSearchId)) return std::nullopt;
    const auto *const registration = FindSearchAlgorithm(searchAlgorithmId_.toStdString());
    if (!registration) return std::nullopt;
    const auto factory = registration->defaultSettings.find("autoPromoteBest");
    if (factory == registration->defaultSettings.end() || (factory->second != "true" && factory->second != "false"))
        return std::nullopt;
    const auto key = QStringLiteral("autoPromoteBest");
    const auto literal = searchAlgorithmSettings_.value(key);
    if (literal.typeId() != QMetaType::QString || (literal != "true" && literal != "false")) return std::nullopt;
    const auto path = OptionSettingPath(QStringLiteral("search"), searchAlgorithmId_, key);
    const auto stored = store_.value(path);
    if (store_.contains(path)) {
        if ((stored.typeId() != QMetaType::QString && stored.typeId() != QMetaType::Bool) ||
            stored.toString() != literal.toString()) return std::nullopt;
    } else if (literal.toString() != QString::fromStdString(factory->second)) return std::nullopt;
    return BasicBuildOnBestState{literal.toString() == QLatin1String("true"), stored};
}

bool SearchConfigurationModel::setBasicBuildOnBest(const BasicBuildOnBestState &expected,
                                                    const BasicBuildOnBestState &wanted) {
    if (expected == wanted || basicBuildOnBest() != expected) return false;
    const auto key = QStringLiteral("autoPromoteBest");
    const auto literal = wanted.enabled ? QStringLiteral("true") : QStringLiteral("false");
    if (wanted.stored.isValid()) {
        if ((wanted.stored.typeId() != QMetaType::QString && wanted.stored.typeId() != QMetaType::Bool) ||
            wanted.stored.toString() != literal) return false;
    } else {
        const auto *const registration = FindSearchAlgorithm(searchAlgorithmId_.toStdString());
        if (!registration || registration->defaultSettings.at("autoPromoteBest") != literal.toStdString()) return false;
    }
    const auto path = OptionSettingPath(QStringLiteral("search"), searchAlgorithmId_, key);
    auto next = store_.values();
    if (wanted.stored.isValid()) next.insert(path, wanted.stored);
    else next.remove(path);  // exact key only, including when restoring an absent override
    const auto revision = store_.revision();
    searchAlgorithmSettings_.insert(key, literal);
    store_.replace(next);
    return store_.revision() == revision + 1 && store_.values() == next && basicBuildOnBest() == wanted;
}

bool SearchConfigurationModel::setEvaluationTargetSetting(
        const QString &key,
        const QString &value,
        bool persist) {
    const EvaluationTargetRegistration *const registration =
            FindEvaluationTarget(evaluationTargetId_.toStdString());
    if (registration == nullptr ||
        !AcceptsOptionKey(registration->defaultSettings, key) ||
        evaluationTargetSettings_.value(key).toString() == value) {
        return false;
    }
    evaluationTargetSettings_.insert(key, value);
    if (persist) {
        persistOptionSetting(
                QStringLiteral("evaluation"), evaluationTargetId_, key, value);
    }
    return true;
}

void SearchConfigurationModel::reloadLocalFeatureEvaluationSelection() {
    const auto option = StoredValue(store_, kEvaluationTargetKey,
            QString::fromStdString(DefaultEvaluationTargetConfiguration().id));
    const auto *const registered = FindEvaluationTarget(option.toStdString());
    evaluationTargetId_ = QString::fromStdString(registered ? registered->id : DefaultEvaluationTargetConfiguration().id);
    loadEvaluationTargetSettings();
}

void SearchConfigurationModel::reloadLocalFeatureTargetFields(const QStringList &keys) {
    const auto *const registration = FindEvaluationTarget(evaluationTargetId_.toStdString());
    if (!registration) return;
    const auto stored = LoadOptionSettings(store_, QStringLiteral("evaluation"), *registration);
    // Geometry belongs to the selected trigger; don't reload it (or the
    // strategy) when rewriting a few independent evaluation options.
    for (const auto &key : keys)
        if (stored.contains(key)) evaluationTargetSettings_.insert(key, stored.value(key));
}

bool SearchConfigurationModel::addModifierPass(const QString &id) {
    const ModifierRegistration *const registration =
            FindModifier(id.toStdString());
    if (registration == nullptr) return false;
    modifierPasses_.push_back(ModifierPassValue(
            *registration, ToVariantMap(registration->defaultSettings)));
    persistModifierPasses();
    return true;
}

bool SearchConfigurationModel::removeModifierPass(int index) {
    if (index < 0 || index >= modifierPasses_.size()) return false;
    modifierPasses_.removeAt(index);
    persistModifierPasses();
    return true;
}

bool SearchConfigurationModel::moveModifierPass(int fromIndex, int toIndex) {
    if (fromIndex < 0 || fromIndex >= modifierPasses_.size() ||
        toIndex < 0 || toIndex >= modifierPasses_.size() ||
        fromIndex == toIndex) {
        return false;
    }
    modifierPasses_.move(fromIndex, toIndex);
    persistModifierPasses();
    return true;
}

bool SearchConfigurationModel::setModifierPassId(int index,
                                                 const QString &id) {
    if (index < 0 || index >= modifierPasses_.size()) return false;
    const ModifierRegistration *const registration =
            FindModifier(id.toStdString());
    if (registration == nullptr) return false;
    const QVariantMap existing = modifierPasses_.at(index).toMap();
    if (existing.value(QStringLiteral("id")).toString() ==
        QString::fromStdString(registration->id)) {
        return false;
    }
    // each type's settings stay with the pass: back to a type, back to them
    // (not in settings codes: those carry the pass as it is)
    QVariantMap remembered = existing.value(QStringLiteral("remembered")).toMap();
    remembered.insert(existing.value(QStringLiteral("id")).toString(), existing.value(QStringLiteral("settings")));
    QVariantMap settings = ToVariantMap(registration->defaultSettings);
    const QVariantMap before = remembered.value(QString::fromStdString(registration->id)).toMap();
    for (auto value = before.cbegin(); value != before.cend(); ++value) {
        if (settings.contains(value.key())) settings.insert(value.key(), value.value());
    }
    QVariantMap replaced = ModifierPassValue(
            *registration, settings,
            existing.value(QStringLiteral("enabled"), true).toBool());
    replaced.insert(QStringLiteral("remembered"), remembered);
    if (existing.contains(QStringLiteral("chain"))) {
        replaced.insert(QStringLiteral("chain"),
                        existing.value(QStringLiteral("chain")));
    }
    modifierPasses_[index] = replaced;
    persistModifierPasses();
    return true;
}

QVariantMap SearchConfigurationModel::modifierPassChain(int index) const {
    if (index < 0 || index >= modifierPasses_.size()) return {};
    return modifierPasses_.at(index).toMap().value(QStringLiteral("chain")).toMap();
}

bool SearchConfigurationModel::setModifierPassChain(int index,
                                                    const QVariantMap &chain) {
    if (index < 0 || index >= modifierPasses_.size()) return false;
    QVariantMap pass = modifierPasses_.at(index).toMap();
    if (pass.value(QStringLiteral("chain")).toMap() == chain) return false;
    pass.insert(QStringLiteral("chain"), chain);
    modifierPasses_[index] = pass;
    persistModifierPasses();
    return true;
}

bool SearchConfigurationModel::setModifierPassEnabled(int index, bool enabled) {
    if (index < 0 || index >= modifierPasses_.size()) return false;
    QVariantMap pass = modifierPasses_.at(index).toMap();
    if (pass.value(QStringLiteral("enabled"), true).toBool() == enabled)
        return false;
    pass.insert(QStringLiteral("enabled"), enabled);
    modifierPasses_[index] = pass;
    persistModifierPasses();
    return true;
}

bool SearchConfigurationModel::setModifierPassFlags(const QVariantList &expected, const QList<bool> &enabled) {
    if (expected != modifierPasses_ || enabled.size() != expected.size()) return false;
    QVariantList next = expected;
    bool changed = false;
    for (qsizetype i = 0; i < next.size(); ++i) {
        QVariantMap pass = expected.at(i).toMap();
        if (pass.value(QStringLiteral("enabled"), true).toBool() == enabled.at(i)) continue;
        pass.insert(QStringLiteral("enabled"), enabled.at(i));
        next[i] = pass;
        changed = true;
    }
    if (!changed) return false;
    modifierPasses_.swap(next);
    persistModifierPasses();  // one store change; no partially enabled configuration
    return true;
}

std::optional<QVariantList> SearchConfigurationModel::setEnabledModifierWindows(
        int startMs, int endMs, QString &problem, const std::optional<QList<int>> &onlyOrdinals) {
    problem.clear();
    auto fail = [&](QString why) -> std::optional<QVariantList> {
        problem = std::move(why);
        return std::nullopt;
    };
    if (startMs < 0 || endMs <= startMs)
        return fail(QObject::tr("The pass window must end after it starts."));
    if (modifierPasses_.size() > 1024)
        return fail(QObject::tr("Too many passes for one command."));
    QList<bool> selected(modifierPasses_.size(), !onlyOrdinals.has_value());
    if (onlyOrdinals) {
        int previous = 0;
        for (const int ordinal : *onlyOrdinals) {
            if (ordinal <= previous || ordinal > selected.size())
                return fail(QObject::tr("The pass selection no longer matches the ordered setup."));
            selected[ordinal - 1] = true;
            previous = ordinal;
        }
    }
    const auto start = QString::number(startMs);
    const auto end = QString::number(endMs);
    const auto mode = QStringLiteral("fixed");
    const auto minKey = QStringLiteral("minTimeMs");
    const auto maxKey = QStringLiteral("maxTimeMs");
    const auto modeKey = QStringLiteral("maxTimeMode");
    QVariantList next = modifierPasses_;
    QVariantList changed;
    for (qsizetype i = 0; i < next.size(); ++i) {
        auto pass = next.at(i).toMap();
        if (!selected.at(i) || !pass.value(QStringLiteral("enabled"), true).toBool()) continue;
        auto settings = pass.value(QStringLiteral("settings")).toMap();
        const auto id = pass.value(QStringLiteral("id")).toString();
        const auto *const registered = FindModifier(id.toStdString());
        if (!registered || !AcceptsOptionKey(registered->defaultSettings, minKey) ||
            !AcceptsOptionKey(registered->defaultSettings, maxKey) ||
            !settings.contains(minKey) || !settings.contains(maxKey))
            return fail(QObject::tr("An enabled pass does not have a supported time window."));
        if (settings.value(minKey).toString() == start && settings.value(maxKey).toString() == end &&
            settings.value(modeKey).toString() == mode) continue;
        // A linked window would also affect objects the user did not name.
        if (modifierPassChain(static_cast<int>(i)).value(QStringLiteral("linked")).toBool())
            return fail(QObject::tr("An enabled pass has a linked window. Unlink it before setting a separate end."));
        settings.insert(minKey, start);
        settings.insert(maxKey, end);
        settings.insert(modeKey, mode);
        pass.insert(QStringLiteral("settings"), settings);
        next[i] = pass;
        changed.append(QVariantMap{{QStringLiteral("number"), static_cast<int>(i + 1)}, {QStringLiteral("id"), id}});
    }
    if (changed.size() > 12)
        return fail(QObject::tr("One voice window can change at most twelve passes."));
    if (!changed.isEmpty()) {
        modifierPasses_.swap(next);
        persistModifierPasses();
    }
    return changed;
}

bool SearchConfigurationModel::restoreModifierWindows(const QVariantList &wanted) {
    if (wanted.size() != modifierPasses_.size() || wanted.size() > 1024) return false;
    const auto settingsKey = QStringLiteral("settings");
    const auto idKey = QStringLiteral("id");
    const auto enabledKey = QStringLiteral("enabled");
    static const QStringList timing{QStringLiteral("minTimeMs"), QStringLiteral("maxTimeMs"),
                                    QStringLiteral("maxTimeMode")};
    QVariantList next = modifierPasses_;
    bool changed = false;
    for (qsizetype i = 0; i < next.size(); ++i) {
        auto row = next.at(i).toMap();
        const auto desired = wanted.at(i).toMap();
        const bool enabled = row.value(enabledKey, true).toBool();
        if (row.value(idKey) != desired.value(idKey) || enabled != desired.value(enabledKey).toBool())
            return false;
        const auto currentOptions = row.value(settingsKey).toMap();
        const auto oldOptions = desired.value(settingsKey).toMap();
        if (currentOptions == oldOptions) continue;
        if (!enabled || modifierPassChain(static_cast<int>(i)).value(QStringLiteral("linked")).toBool()) return false;
        auto scoped = currentOptions;
        for (const auto &key : timing) {
            if (oldOptions.contains(key)) scoped.insert(key, oldOptions.value(key));
            else scoped.remove(key);
        }
        // Never restore other option fields, row identities or flags.
        if (scoped != oldOptions) return false;
        row.insert(settingsKey, scoped);
        next[i] = row;
        changed = true;
    }
    if (!changed) return false;
    modifierPasses_.swap(next);
    persistModifierPasses();
    return true;
}

bool SearchConfigurationModel::restoreModifierPasses(const QVariantList &recorded) {
    if (recorded.isEmpty() || recorded == modifierPasses_) return false;
    modifierPasses_ = recorded;
    persistModifierPasses();
    return true;
}

bool SearchConfigurationModel::setModifierPassSetting(
        int index,
        const QString &key,
        const QString &value) {
    if (index < 0 || index >= modifierPasses_.size()) return false;
    QVariantMap pass = modifierPasses_.at(index).toMap();
    const ModifierRegistration *const registration = FindModifier(
            pass.value(QStringLiteral("id")).toString().toStdString());
    if (registration == nullptr ||
        !AcceptsOptionKey(registration->defaultSettings, key)) {
        return false;
    }
    QVariantMap settings =
            pass.value(QStringLiteral("settings")).toMap();
    if (settings.value(key).toString() == value) return false;
    settings.insert(key, value);
    pass.insert(QStringLiteral("settings"), settings);
    modifierPasses_[index] = pass;
    persistModifierPasses();
    return true;
}

bool SearchConfigurationModel::randomizeModifierSeeds(
        std::uint32_t entropy) {
    std::mt19937 random(entropy);
    bool changed = false;
    for (QVariant &passValue : modifierPasses_) {
        QVariantMap pass = passValue.toMap();
        if (!pass.value(QStringLiteral("enabled"), true).toBool()) continue;
        QVariantMap settings =
                pass.value(QStringLiteral("settings")).toMap();
        const auto seed = settings.find(QStringLiteral("seed"));
        if (seed == settings.end()) continue;

        std::uint32_t generated = random();
        if (QString::number(generated) == seed->toString()) {
            ++generated;
        }
        *seed = QString::number(generated);
        pass.insert(QStringLiteral("settings"), settings);
        passValue = pass;
        changed = true;
    }
    if (changed) {
        persistModifierPasses();
    }
    return changed;
}

namespace {

// "Where: why." as one plain sentence, the setting at fault named.
template<typename Registration>
QString SettingsProblem(const QString &where, const Registration &registration,
                        const OptionSettings &settings, const std::string &problem,
                        std::uint32_t tickDurationMs) {
    QString text = QString::fromStdString(ExplainSettingsProblem(
            registration.id, settings, registration.defaultSettings, problem,
            [&registration, tickDurationMs](const OptionSettings &candidate) {
                return registration.validateSettings(candidate, tickDurationMs);
            }));
    if (!text.isEmpty()) text[0] = text[0].toUpper();
    if (!text.endsWith(QLatin1Char('.'))) text += QLatin1Char('.');
    return QStringLiteral("%1 (%2): %3").arg(where, QString::fromStdString(registration.displayName), text);
}

}  // namespace

SearchConfigurationValidation SearchConfigurationModel::validate(
        std::uint32_t tickDurationMs,
        std::uint32_t simulationHorizonMs, bool baselineOnly,
        const SearchConfigurationModel *strategyPreview) const {
    const auto &strategy = strategyPreview ? *strategyPreview : *this;
    const SearchAlgorithmRegistration *const searchRegistration =
            FindSearchAlgorithm(baselineOnly ? DefaultSearchAlgorithmConfiguration().id : strategy.searchAlgorithmId_.toStdString());
    if (searchRegistration == nullptr) {
        return {{}, QStringLiteral("Choose a search.")};
    }
    const EvaluationTargetRegistration *const evaluationRegistration =
            FindEvaluationTarget(evaluationTargetId_.toStdString());
    if (evaluationRegistration == nullptr) {
        return {{}, QStringLiteral("Choose a target.")};
    }

    const OptionSettings searchSettings =
            baselineOnly ? DefaultSearchAlgorithmConfiguration().settings : ToOptionSettings(strategy.searchAlgorithmSettings_);
    const auto resolvedEvaluation = ResolveHorizonWindowSettings(
            ToOptionSettings(evaluationTargetSettings_), tickDurationMs, simulationHorizonMs, false);
    if (!resolvedEvaluation) return {{}, QStringLiteral("Target: choose when it ends.")};
    OptionSettings evaluationSettings = *resolvedEvaluation;
    // a custom target's lines may name the map's triggers: they go with it
    if (evaluationTargetId_ == QLatin1String(kScriptedTargetEvaluationId) && !conditionTriggers_.empty())
        evaluationSettings["triggers"] = EncodeConditionTriggers(conditionTriggers_);
    if (const auto error = searchRegistration->validateSettings(
                searchSettings, tickDurationMs)) {
        return {{}, SettingsProblem(QStringLiteral("Search"), *searchRegistration, searchSettings, *error,
                                    tickDurationMs)};
    }
    if (const auto error = evaluationRegistration->validateSettings(
                evaluationSettings, tickDurationMs)) {
        return {{}, SettingsProblem(QStringLiteral("Target"), *evaluationRegistration, evaluationSettings,
                                    *error, tickDurationMs)};
    }
    if (!baselineOnly && modifierPasses_.isEmpty()) {
        return {{}, QStringLiteral("Add a pass: a search needs at least one to change the inputs.")};
    }

    std::vector<OptionConfiguration> modifiers;
    std::int64_t earliestMutationTimeMs =
            baselineOnly ? tickDurationMs : std::numeric_limits<std::int64_t>::max();
    modifiers.reserve(static_cast<std::size_t>(modifierPasses_.size()));
    for (qsizetype index = 0; index < modifierPasses_.size(); ++index) {
        if (baselineOnly) break;
        const QVariantMap pass = modifierPasses_.at(index).toMap();
        if (!pass.value(QStringLiteral("enabled"), true).toBool()) continue;
        const QString id = pass.value(QStringLiteral("id")).toString();
        const ModifierRegistration *const registration =
                FindModifier(id.toStdString());
        if (registration == nullptr) {
            return {{}, QStringLiteral("Pass %1 is of a kind this version doesn't know: remove it.")
                                .arg(index + 1)};
        }
        const auto resolved = ResolveHorizonWindowSettings(ToOptionSettings(
                pass.value(QStringLiteral("settings")).toMap()),
                tickDurationMs, simulationHorizonMs, true);
        if (!resolved) return {{}, QStringLiteral("Pass %1: choose when it ends.").arg(index + 1)};
        const OptionSettings &settings = *resolved;
        if (const auto error = registration->validateSettings(
                    settings, tickDurationMs)) {
            return {{}, SettingsProblem(QStringLiteral("Pass %1").arg(index + 1), *registration, settings,
                                        *error, tickDurationMs)};
        }
        const OptionSettings executionSettings =
                ClampInputWindowToSimulationHorizon(
                        settings, tickDurationMs, simulationHorizonMs);
        const std::unique_ptr<InputMutator> mutator =
                registration->create(executionSettings, tickDurationMs);
        earliestMutationTimeMs = std::min(
                earliestMutationTimeMs,
                mutator->EarliestMutationTimeMs());
        modifiers.push_back({registration->id, settings});
    }
    if (!baselineOnly && modifiers.empty()) {
        return {{}, QStringLiteral("Turn on at least one pass.")};
    }
    const std::unique_ptr<IterationEvaluator> evaluator =
            evaluationRegistration->create(
                    evaluationSettings, tickDurationMs);
    const EvaluationPlan plan = evaluator->Plan(
            simulationHorizonMs,
            earliestMutationTimeMs,
            tickDurationMs);
    if (evaluationRegistration->id != kScriptedTargetEvaluationId &&
        evaluationRegistration->id != kCheckpointTimeEvaluationId &&
        evaluationRegistration->id != kTimeEvaluationId &&
        plan.startTimeMs < earliestMutationTimeMs) {
        return {{},
                QStringLiteral(
                        "The target starts at %1 ms, before any pass changes an input (the "
                        "earliest at %2 ms). Start the target later or a pass earlier.")
                        .arg(plan.startTimeMs)
                        .arg(earliestMutationTimeMs)};
    }
    if (plan.endTimeMs < plan.startTimeMs) {
        return {{}, QStringLiteral(
                            "The target's time window ends before it starts.")};
    }
    if (plan.endTimeMs > simulationHorizonMs) {
        const std::int64_t tick = tickDurationMs;
        const std::int64_t fixingHorizonMs = (plan.endTimeMs + tick - 1) / tick * tick;
        return {{},
                QStringLiteral(
                        "The target goes on until %1 ms, past the search end (%2 ms). "
                        "Extend the search end or end the target earlier.")
                        .arg(plan.endTimeMs)
                        .arg(simulationHorizonMs),
                fixingHorizonMs <= kMaximumSimulationHorizonMs ? fixingHorizonMs : 0};
    }

    return {SearchComponentConfiguration{
                    {searchRegistration->id, searchSettings},
                    std::move(modifiers),
                    {evaluationRegistration->id, std::move(evaluationSettings)}},
            {}};
}

void SearchConfigurationModel::loadSearchAlgorithmSettings() {
    const SearchAlgorithmRegistration *const registration =
            FindSearchAlgorithm(searchAlgorithmId_.toStdString());
    searchAlgorithmSettings_ = registration == nullptr
            ? QVariantMap{}
            : LoadOptionSettings(store_, QStringLiteral("search"), *registration);
}

void SearchConfigurationModel::loadModifierPasses() {
    modifierPasses_.clear();
    const QJsonDocument document = QJsonDocument::fromJson(
            store_.value(QLatin1String(kModifierPassesKey)).toByteArray());
    if (document.isArray()) {
        for (const QJsonValue &value : document.array()) {
            if (!value.isObject()) continue;
            const QJsonObject object = value.toObject();
            const ModifierRegistration *const registration = FindModifier(
                    object.value(QStringLiteral("id"))
                            .toString()
                            .toStdString());
            if (registration == nullptr) continue;
            QVariantMap settings = ToVariantMap(registration->defaultSettings);
            const QJsonObject storedSettings =
                    object.value(QStringLiteral("settings")).toObject();
            for (auto iterator = storedSettings.constBegin();
                 iterator != storedSettings.constEnd();
                 ++iterator) {
                if (!AcceptsOptionKey(registration->defaultSettings, iterator.key())) {
                    continue;
                }
                settings.insert(iterator.key(), iterator.value().toString());
            }
            QVariantMap pass = ModifierPassValue(
                    *registration, settings,
                    object.value(QStringLiteral("enabled")).toBool(true));
            const QJsonObject chain =
                    object.value(QStringLiteral("chain")).toObject();
            if (!chain.isEmpty()) {
                pass.insert(QStringLiteral("chain"), chain.toVariantMap());
            }
            const QJsonObject remembered = object.value(QStringLiteral("remembered")).toObject();
            if (!remembered.isEmpty()) pass.insert(QStringLiteral("remembered"), remembered.toVariantMap());
            modifierPasses_.push_back(pass);
        }
    }
    if (!modifierPasses_.isEmpty()) return;

    const ModifierRegistration &fallback = ModifierRegistry().front();
    modifierPasses_.push_back(ModifierPassValue(fallback, ToVariantMap(fallback.defaultSettings)));
    persistModifierPasses();
}

void SearchConfigurationModel::persistModifierPasses() const {
    QJsonArray array;
    for (const QVariant &value : modifierPasses_) {
        const QVariantMap pass = value.toMap();
        QJsonObject settings;
        const QVariantMap values =
                pass.value(QStringLiteral("settings")).toMap();
        for (auto iterator = values.constBegin(); iterator != values.constEnd();
             ++iterator) {
            settings.insert(iterator.key(), iterator.value().toString());
        }
        QJsonObject stored{
                {QStringLiteral("enabled"),
                 pass.value(QStringLiteral("enabled"), true).toBool()},
                {QStringLiteral("id"),
                 pass.value(QStringLiteral("id")).toString()},
                {QStringLiteral("settings"), settings}};
        const QVariantMap chain = pass.value(QStringLiteral("chain")).toMap();
        if (!chain.isEmpty()) {
            stored.insert(QStringLiteral("chain"),
                          QJsonObject::fromVariantMap(chain));
        }
        const QVariantMap remembered = pass.value(QStringLiteral("remembered")).toMap();
        if (!remembered.isEmpty()) stored.insert(QStringLiteral("remembered"), QJsonObject::fromVariantMap(remembered));
        array.push_back(stored);
    }
    store_.setValue(
            QLatin1String(kModifierPassesKey),
            QJsonDocument(array).toJson(QJsonDocument::Compact));
}

void SearchConfigurationModel::loadEvaluationTargetSettings() {
    const EvaluationTargetRegistration *const registration =
            FindEvaluationTarget(evaluationTargetId_.toStdString());
    evaluationTargetSettings_ = registration == nullptr
            ? QVariantMap{}
            : LoadOptionSettings(store_, QStringLiteral("evaluation"), *registration);
}

void SearchConfigurationModel::persistOptionSetting(
        const QString &category,
        const QString &optionId,
        const QString &key,
        const QString &value) const {
    store_.setValue(OptionSettingPath(category, optionId, key), value);
}

}  // namespace forevertas::app
