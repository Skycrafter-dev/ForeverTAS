#include "mutations/modifier_random.h"

#include <algorithm>

namespace forevertas {
namespace {

constexpr std::size_t kWords = ModifierRandomEngine::kWords;
constexpr std::size_t kTogether = 8u;
using SeedWords = std::array<std::uint32_t, 4>;

// As std::seed_seq::generate for 624 words, for several seeds side by side.
template <std::size_t Count>
void Generate(const SeedWords (&seeds)[Count], ModifierRandomEngine::Words *(&into)[Count]) {
    constexpr std::size_t p = 306u;   // (624 - 11) / 2
    constexpr std::size_t q = 317u;   // p + 11
    using Row = std::array<std::uint32_t, Count>;
    std::array<Row, kWords> words;
    for (Row &row : words) row.fill(0x8b8b8b8bu);
    const auto after = [](std::size_t index, std::size_t by) {
        return index + by < kWords ? index + by : index + by - kWords;
    };
    Row last;
    last.fill(0x8b8b8b8bu);
    const auto mixStep = [&](std::size_t k, const Row &add) {
        Row &current = words[k], &plusP = words[after(k, p)], &plusQ = words[after(k, q)];
        Row word, atP = plusP, atQ = plusQ;
        for (std::size_t i = 0u; i < Count; ++i) word[i] = current[i] ^ atP[i] ^ last[i];
        for (std::size_t i = 0u; i < Count; ++i) word[i] = 1664525u * (word[i] ^ (word[i] >> 27u));
        for (std::size_t i = 0u; i < Count; ++i) atP[i] += word[i];
        for (std::size_t i = 0u; i < Count; ++i) word[i] += add[i];
        for (std::size_t i = 0u; i < Count; ++i) atQ[i] += word[i];
        plusP = atP;
        plusQ = atQ;
        current = last = word;
    };
    Row add;
    add.fill(4u);
    mixStep(0u, add);
    for (std::size_t k = 1u; k <= 4u; ++k) {
        for (std::size_t i = 0u; i < Count; ++i) add[i] = static_cast<std::uint32_t>(k) + seeds[i][k - 1u];
        mixStep(k, add);
    }
    for (std::size_t k = 5u; k < kWords; ++k) {
        add.fill(static_cast<std::uint32_t>(k));
        mixStep(k, add);
    }
    for (std::size_t k = 0u; k < kWords; ++k) {
        Row &current = words[k], &plusP = words[after(k, p)], &plusQ = words[after(k, q)];
        Row word, atP = plusP, atQ = plusQ;
        for (std::size_t i = 0u; i < Count; ++i) word[i] = current[i] + atP[i] + last[i];
        for (std::size_t i = 0u; i < Count; ++i) word[i] = 1566083941u * (word[i] ^ (word[i] >> 27u));
        for (std::size_t i = 0u; i < Count; ++i) atP[i] ^= word[i];
        for (std::size_t i = 0u; i < Count; ++i) word[i] -= static_cast<std::uint32_t>(k);
        for (std::size_t i = 0u; i < Count; ++i) atQ[i] ^= word[i];
        plusP = atP;
        plusQ = atQ;
        current = last = word;
    }
    for (std::size_t k = 0u; k < kWords; ++k) {
        for (std::size_t i = 0u; i < Count; ++i) (*into[i])[k] = words[k][i];
    }
    // As the engine takes them: never all zero.
    for (ModifierRandomEngine::Words *const state : into) {
        if (((*state)[0] & 0x80000000u) == 0u &&
            std::all_of(state->begin() + 1, state->end(), [](std::uint32_t word) { return word == 0u; })) {
            (*state)[0] = 0x80000000u;
        }
    }
}

// The attempts of one pass that were worked out last.
struct Lately {
    std::uint32_t seed = 0u;
    std::uint32_t passIndex = 0u;
    bool isUsed = false;
    std::size_t ready = 0u;
    std::uint64_t attempts[kTogether] = {};
    ModifierRandomEngine::Words states[kTogether];
    std::uint64_t lastAttempt = 0u;
    std::uint64_t distance = 0u;
};

SeedWords Seeds(std::uint32_t seed, std::uint64_t iterationIndex, std::uint32_t passIndex) {
    return {seed, static_cast<std::uint32_t>(iterationIndex), static_cast<std::uint32_t>(iterationIndex >> 32u),
            passIndex};
}

}  // namespace

ModifierRandomEngine ModifierRandom(std::uint32_t seed, std::uint64_t iterationIndex, std::uint32_t passIndex) {
    thread_local std::array<Lately, 8> passes;
    Lately &pass = passes[passIndex % passes.size()];
    if (!pass.isUsed || pass.seed != seed || pass.passIndex != passIndex) {
        pass.isUsed = true;
        pass.seed = seed;
        pass.passIndex = passIndex;
        pass.ready = 0u;
        pass.distance = 0u;
        pass.lastAttempt = iterationIndex;
    }
    const std::uint64_t distance = iterationIndex - pass.lastAttempt;
    const bool isEven = distance != 0u && distance == pass.distance;
    pass.distance = distance;
    pass.lastAttempt = iterationIndex;
    for (std::size_t i = 0u; i < pass.ready; ++i) {
        if (pass.attempts[i] == iterationIndex) return ModifierRandomEngine(pass.states[i]);
    }
    pass.ready = isEven ? kTogether : 1u;
    if (isEven) {
        SeedWords seeds[kTogether];
        ModifierRandomEngine::Words *states[kTogether];
        for (std::size_t i = 0u; i < kTogether; ++i) {
            pass.attempts[i] = iterationIndex + i * distance;
            seeds[i] = Seeds(seed, pass.attempts[i], passIndex);
            states[i] = &pass.states[i];
        }
        Generate(seeds, states);
    } else {
        pass.attempts[0] = iterationIndex;
        const SeedWords seeds[1] = {Seeds(seed, iterationIndex, passIndex)};
        ModifierRandomEngine::Words *states[1] = {&pass.states[0]};
        Generate(seeds, states);
    }
    return ModifierRandomEngine(pass.states[0]);
}

}  // namespace forevertas
