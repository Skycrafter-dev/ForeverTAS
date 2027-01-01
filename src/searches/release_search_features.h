#ifndef FOREVERTAS_SEARCHES_RELEASE_SEARCH_FEATURES_H
#define FOREVERTAS_SEARCHES_RELEASE_SEARCH_FEATURES_H

#include <cstdint>
#include <string_view>

namespace forevertas::release_search {

// Enable one family only alongside its tested implementation on all
// CPU, CUDA and HIP routes. Keep saved data and parsing
// intact while disabled: this controls discovery and execution, not storage.
inline constexpr bool kStuntExpressions = true;
inline constexpr bool kCarTriggerDistance = true;
inline constexpr bool kLastImprovementCar = true;
inline constexpr bool kTemporalTickPredicates = true;

inline constexpr char kStuntNotice[] =
        "Not available in this version: Stunts points in Conditions or Custom targets.";
inline constexpr char kCarTriggerNotice[] =
        "Not available in this version: car-to-checkpoint or car-to-finish collision distance.";
inline constexpr char kLastCarNotice[] =
        "Not available in this version: the last improvement's car fields.";
inline constexpr char kTemporalTickNotice[] =
        "Not available in this version: ticks_at_least, ticks_ago, sum_ticks and max_ticks in Conditions or Custom targets.";

// Authoring cue before a map or geometry is loaded. Ignores comments and
// quoted names; execution also checks the compiled instructions separately.
const char *HeldScriptFeature(std::string_view source);
// Give a useful error when an older peer sends a known held opcode. Never
// admit that opcode to the remote evaluator.
const char *HeldConditionOpcode(std::uint32_t opcode);

}  // namespace forevertas::release_search

#endif
