#ifndef FOREVERTAS_APP_LOCAL_OPTION_DISCOVERY_H
#define FOREVERTAS_APP_LOCAL_OPTION_DISCOVERY_H

#include "searches/modifier_access.h"

#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtTypes>

#include <optional>
#include <vector>

namespace forevertas::app {

class TabManager;
class SearchConfigurationModel;

// Only identity, not a permission token. Cursor movement is deliberately
// outside the equality check; replacing a run, TAS or setup is not.
struct LocalOptionScope {
    QString tabId, tasId, mapKey, runId;
    quint64 setupRevision = 0;
    int baseRevision = 0;
    bool operator==(const LocalOptionScope &other) const;
};

enum class OptionReplayState { NoReplay, Loading, Loaded };
struct LocalOptionContext {
    LocalOptionScope scope;
    OptionReplayState replay = OptionReplayState::NoReplay;
    std::optional<qint64> cursorSimulationMs, horizonSimulationMs;
    bool searchRunning = false;
};

struct LocalOptionSnapshot {
    LocalOptionContext context;
    QString strategyId, targetId;
    QVariantMap strategySettings, targetSettings;
    QVariantList passes;  // Ordered native active setup, including disabled rows.
};

// Both capture only native getters. Production can read the live active
// tab; deterministic tests can exercise the exact setup model headlessly.
std::optional<LocalOptionSnapshot> ReadActiveLocalOptionSnapshot(const TabManager &tabs);
LocalOptionSnapshot ReadLocalOptionsFromModel(const SearchConfigurationModel &config,
                                              const LocalOptionContext &context);

enum class LocalOptionOwner { Strategy, Target, ModifierPass };
enum class LocalOptionField { All, Named, WindowStart, WindowEnd, WindowEndMode };
enum class LocalOptionStatus { Ok, Missing, Ambiguous, Stale, Invalid, Unavailable };

struct OptionAccessPredicate {
    ModifierChannel channel = ModifierChannel::Brake;
    ModifierAccess access = ModifierAccess::Writes;
};

struct LocalOptionQuery {
    LocalOptionOwner owner = LocalOptionOwner::Target;
    LocalOptionField field = LocalOptionField::All;
    // Native key or exact normalised native UI label, not a regex, script
    // or method address. Explicit qualifiers intersect; none are dropped.
    QString fieldName;
    QString ownerIdOrLabel;
    std::optional<int> oneBasedPass;
    std::optional<OptionAccessPredicate> passEffect;
    std::optional<LocalOptionScope> expected;
};

struct LocalOptionOwnerRef {
    LocalOptionOwner kind = LocalOptionOwner::Target;
    QString id, label;
    // Present only for a modifier, deliberately revision-local and not a
    // unique modifier type ID. A disabled owner can still be described.
    std::optional<int> oneBasedPass;
    std::optional<bool> enabled;
    bool linkedWindow = false;
};

enum class LocalOptionValueKind {
    Boolean, MillisecondDuration, SecondDuration, InputClockMs,
    TargetClockMs, HorizonMode, NativeScalar, Opaque
};
enum class LocalOptionWindowState { NotWindow, Resolved, MissingHorizon, Invalid };
struct LocalOptionValue {
    QString key, label;
    LocalOptionValueKind kind = LocalOptionValueKind::NativeScalar;
    std::optional<QString> configured, nativeDefault;
    bool configuredPresent=false, configuredWithheld=false;
    // This is a safe small scalar/boolean when its native encoding is
    // known, not a generic stringify-the-world facility.
    std::optional<bool> configuredBool;
    // Projections only. A window value is not proof a search is valid or
    // that a conditional QML control is currently visible.
    std::optional<qint64> resolvedOwnerMs, projectedSimulationMs;
    LocalOptionWindowState windowState = LocalOptionWindowState::NotWindow;
    bool clampedToHorizon = false;
};

struct LocalOptionReply {
    LocalOptionStatus status = LocalOptionStatus::Unavailable;
    LocalOptionContext context;
    QString message;
    std::optional<LocalOptionOwnerRef> owner;
    std::vector<LocalOptionOwnerRef> choices;
    std::vector<QString> matchingKeys;
    int choiceCount = 0;
    std::vector<LocalOptionValue> fields;
};

// Native read interface, not a parser, invocation registry, or review bypass.
// The result's stable option reference is {scope, owner kind/id/row, key}.
LocalOptionReply DiscoverLocalOptions(const LocalOptionSnapshot &snapshot,
                                      const LocalOptionQuery &query);

} // namespace forevertas::app
#endif
