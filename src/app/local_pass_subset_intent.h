#ifndef FOREVERTAS_APP_LOCAL_PASS_SUBSET_INTENT_H
#define FOREVERTAS_APP_LOCAL_PASS_SUBSET_INTENT_H

#include "app/local_pass_subset.h"

#include <QStringList>

namespace forevertas::app {

// The first vertical slice is intentionally narrow. It binds a configured
// Brake writer exclusion, not arbitrary modifier names or guessed ordinals.
// The caller normalizes and checks the existing single-command text budget.
enum class BrakeWriterExclusion { Absent, Unspecified, MatchingOrder, SetupOrder };
std::optional<BrakeWriterExclusion> ParseBrakeWriterExclusion(const QString &normalized);
std::optional<LocalPassSubsetQuery> BrakeWriterExclusionQuery(BrakeWriterExclusion);
QStringList BrakeWriterExclusionSpeechHints();

} // namespace forevertas::app
#endif
