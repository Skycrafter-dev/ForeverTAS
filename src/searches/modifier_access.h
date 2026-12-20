#ifndef FOREVERTAS_SEARCHES_MODIFIER_ACCESS_H
#define FOREVERTAS_SEARCHES_MODIFIER_ACCESS_H

#include <cstdint>

namespace forevertas {

// Logical *event* channels, not a guess about downstream vehicle motion.
// Gas can make a car brake but is not a digital Brake event. Mutators
// treat it as an acceleration-family event where declared in the registry.
enum class ModifierChannel : std::uint8_t { Steering, Accelerate, Brake, Gas };
enum class ModifierAccess : std::uint8_t { Reads, Writes };

struct ModifierRule {
    ModifierChannel channel;
    const char *enabledKey = nullptr;  // unconditional if absent
    const char *maximumKey = nullptr;  // can draw at least one event
    const char *minimumKey = nullptr;
    bool reads = true;
    bool writes = true;
};

}  // namespace forevertas
#endif
