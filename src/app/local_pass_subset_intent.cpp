#include "app/local_pass_subset_intent.h"

#include <QRegularExpression>
#include <QStringList>

namespace forevertas::app {

std::optional<BrakeWriterExclusion> ParseBrakeWriterExclusion(const QString &normalized) {
    // Match the entire command. This branch cannot silently drop unrelated
    // prefixes/suffixes, convert "except first enabled", or widen to all.
    static const QRegularExpression clause(QStringLiteral(
        R"(^(?:disable|turn off) (?:all )?(?:brake[- ]writing (?:modifier )?passes|(?:modifier )?passes (?:that |which )?(?:write(?: to)?|modify|change) (?:the )?brake inputs?) except (?:the )?first(?:( matching(?: one| pass)?| in the (?:passes|setup) list| one| pass))?$)"));
    const auto match=clause.match(normalized);
    if (!match.hasMatch()) return std::nullopt;
    const auto tail=match.captured(1);
    if (tail.startsWith(QStringLiteral(" matching"))) return BrakeWriterExclusion::MatchingOrder;
    if (tail.startsWith(QStringLiteral(" in the "))) return BrakeWriterExclusion::SetupOrder;
    return BrakeWriterExclusion::Unspecified;
}

std::optional<LocalPassSubsetQuery> BrakeWriterExclusionQuery(BrakeWriterExclusion selector) {
    using D=LocalPassOrdinalDomain;
    auto ordinal=D::Unspecified;
    switch (selector) {
    case BrakeWriterExclusion::Unspecified: break;
    case BrakeWriterExclusion::MatchingOrder: ordinal=D::CapabilityOrder; break;
    case BrakeWriterExclusion::SetupOrder: ordinal=D::SetupOrder; break;
    default: return std::nullopt;
    }
    LocalPassSubsetQuery query;
    query.allExplicit=true; // Explicit predicate group minus the required exception.
    query.capability=LocalPassCapability{ModifierChannel::Brake,ModifierAccess::Writes};
    query.exclude={{ordinal,1,1}};
    return query;
}

QStringList BrakeWriterExclusionSpeechHints() {
    // Unambiguous and ambiguous phrases are distinct graph paths. These
    // are suggestions, not additional actions or parser aliases.
    return {QStringLiteral("disable brake writing passes except the first matching one"),
            QStringLiteral("disable brake writing passes except the first"),
            QStringLiteral("disable brake writing passes except the first one"),
            QStringLiteral("disable all passes that modify brake inputs except the first matching one"),
            QStringLiteral("disable all passes that modify brake inputs except the first"),
            QStringLiteral("disable all passes that modify brake inputs except the first one"),
            QStringLiteral("do not disable brake writing passes except the first matching one"),
            QStringLiteral("disable brake writing passes except the first enabled one")};
}

} // namespace forevertas::app
