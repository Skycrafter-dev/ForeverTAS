#ifndef FOREVERTAS_SEARCHES_BASIC_BRUTE_FORCE_SEARCH_H
#define FOREVERTAS_SEARCHES_BASIC_BRUTE_FORCE_SEARCH_H

#include "searches/option_configuration.h"
#include "searches/search_algorithm.h"
#include "searches/tree_search.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace forevertas {

OptionSettings DefaultBasicBruteForceOptionSettings();
std::optional<std::string> ValidateBasicBruteForceOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);
std::unique_ptr<SearchAlgorithm> CreateBasicBruteForceSearch(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);

class BasicBruteForceSearch final : public SearchAlgorithm {
public:
    explicit BasicBruteForceSearch(bool autoPromoteBest, std::uint64_t collectAttempts = 0u);
    // Tree and Adaptive without trees: attempts that change a few segments.
    // Every search on a graphics card, and every engine when the conditions
    // read the last improvement's car.
    explicit BasicBruteForceSearch(TreeSearchSettings treeSettings);

    SearchResult Run(const SearchExecutionContext &context) const override;

private:
    bool autoPromoteBest_ = false;
    std::uint64_t collectAttempts_ = 0u;
    std::optional<TreeSearchSettings> treeSettings_;
};

}  // namespace forevertas

#endif
