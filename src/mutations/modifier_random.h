#ifndef FOREVERTAS_MUTATIONS_MODIFIER_RANDOM_H
#define FOREVERTAS_MUTATIONS_MODIFIER_RANDOM_H

#include <array>
#include <cstddef>
#include <cstdint>

namespace forevertas {

// The numbers std::mt19937 gives when it is seeded by std::seed_seq with four
// words; the standard fixes both. Every pass of every attempt seeds one and
// draws a few numbers, so its state is not all made anew before the first of
// them, and the states of several attempts are worked out together.
class ModifierRandomEngine {
public:
    using result_type = std::uint32_t;
    static constexpr std::size_t kWords = 624u;
    using Words = std::array<std::uint32_t, kWords>;

    explicit ModifierRandomEngine(const Words &seeded) : words_(seeded) {}

    static constexpr result_type min() { return 0u; }
    static constexpr result_type max() { return UINT32_MAX; }

    result_type operator()() {
        const std::size_t at = next_;
        const std::size_t after = at + 1u == kWords ? 0u : at + 1u;
        const std::size_t far = at < kWords - kShift ? at + kShift : at + kShift - kWords;
        const std::uint32_t joined = (words_[at] & 0x80000000u) | (words_[after] & 0x7fffffffu);
        std::uint32_t word = words_[far] ^ (joined >> 1u) ^ ((joined & 1u) != 0u ? 0x9908b0dfu : 0u);
        words_[at] = word;
        next_ = after;
        word ^= word >> 11u;
        word ^= (word << 7u) & 0x9d2c5680u;
        word ^= (word << 15u) & 0xefc60000u;
        return word ^ (word >> 18u);
    }

private:
    static constexpr std::size_t kShift = 397u;
    Words words_;
    std::size_t next_ = 0u;
};

// The one of an attempt's pass. A thread's attempts come at even distances
// (each next one, or each sixth on six threads).
ModifierRandomEngine ModifierRandom(std::uint32_t seed, std::uint64_t iterationIndex, std::uint32_t passIndex);

}  // namespace forevertas

#endif
