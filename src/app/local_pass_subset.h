#ifndef FOREVERTAS_APP_LOCAL_PASS_SUBSET_H
#define FOREVERTAS_APP_LOCAL_PASS_SUBSET_H

#include "searches/modifier_access.h"
#include "searches/option_configuration.h"

#include <QByteArray>
#include <QString>
#include <QVariantList>
#include <QtTypes>

#include <optional>
#include <vector>

namespace forevertas::app {

class TabManager;

struct LocalPassScope {
    QString tabId, tasId, mapKey, runId;
    quint64 setupRevision=0, searchSerial=0;
    int baseRevision=0;
    bool operator==(const LocalPassScope &other) const;
};

struct LocalPassRow {
    QString nativeTypeId;
    OptionSettings settings;
    bool enabled=false;
};

class LocalPassSnapshot {
public:
    const LocalPassScope &scope() const { return scope_; }
    const QByteArray &listToken() const { return listToken_; }
    const std::vector<LocalPassRow> &rows() const { return rows_; }

private:
    LocalPassScope scope_;
    QByteArray listToken_;
    std::vector<LocalPassRow> rows_;
    friend std::optional<LocalPassSnapshot> ReadLocalPassSnapshot(
        const LocalPassScope &,const QVariantList &);
};

std::optional<LocalPassSnapshot> ReadLocalPassSnapshot(const LocalPassScope &,
                                                      const QVariantList &orderedNativeRows);
std::optional<LocalPassSnapshot> ReadActiveLocalPassSnapshot(const TabManager &);

// No raw widget index, viewport or automation lookup. This is the ordered
// list of real pass entries in the actual dropdown's declared model, supplied
// by its owner. An entry references the complete setup's 1-based row.
struct LocalPassDropdownRow {
    int setupOrdinal=0;
    QString nativeTypeId;
};
struct LocalPassDropdown {
    LocalPassScope scope;
    QByteArray setupListToken;
    std::vector<LocalPassDropdownRow> orderedEntries;
};

enum class LocalPassOrdinalDomain {
    Unspecified, SetupOrder, CapabilityOrder, DropdownOrder, IncludedOrder
};

struct LocalPassRange {
    LocalPassOrdinalDomain domain=LocalPassOrdinalDomain::Unspecified;
    int first=0, last=0; // 1-based, inclusive
};
struct LocalPassCapability {
    ModifierChannel channel=ModifierChannel::Brake;
    ModifierAccess access=ModifierAccess::Writes;
};

struct LocalPassSubsetQuery {
    std::optional<LocalPassScope> expected;
    std::optional<LocalPassCapability> capability;
    bool allExplicit=false;
    std::optional<LocalPassRange> include;
    // All exclusions resolve against immutable pre-exclusion domains.
    std::vector<LocalPassRange> exclude;
};

struct LocalPassTarget {
    int setupOrdinal=0;
    QString nativeTypeId, label;
    bool enabledBefore=false;
    std::optional<int> dropdownOrdinal;
    bool operator==(const LocalPassTarget &other) const;
};

struct PreparedLocalPassSubset {
    LocalPassScope scope;
    QByteArray setupListToken, dropdownToken, queryToken;
    std::vector<LocalPassTarget> targets; // Original setup order.
    int matchedBeforeExclusions=0, excluded=0;
    bool operator==(const PreparedLocalPassSubset &other) const;
};

enum class LocalPassSubsetStatus {
    Prepared, Empty, Ambiguous, Invalid, Missing, Unavailable, Stale
};
struct LocalPassSubsetReply {
    LocalPassSubsetStatus status=LocalPassSubsetStatus::Unavailable;
    QString detail;
    std::vector<LocalPassOrdinalDomain> clarificationDomains;
    std::optional<PreparedLocalPassSubset> prepared;
};

// Read-only typed planning. Never changes selection, flags, options, linked
// windows, inputs, history or a running search. The receipt is not authority.
LocalPassSubsetReply PlanLocalPassSubset(
    const LocalPassSnapshot &,const LocalPassSubsetQuery &,
    const LocalPassDropdown *dropdown=nullptr);

// Intended for a future transaction adapter: require a fresh exact receipt
// and re-plan the same original interpreted query. Check real owner-thread,
// UI presentation and app mutation guards in that adapter separately.
LocalPassSubsetReply RevalidateLocalPassSubset(
    const LocalPassSnapshot &,const LocalPassSubsetQuery &,
    const PreparedLocalPassSubset &,const LocalPassDropdown *dropdown=nullptr);

} // namespace forevertas::app
#endif
