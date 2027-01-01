#pragma once

#include <chrono>
#include <cstddef>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

// Every test stays under a minute on every computer: a long one is cut into
// parts, each a test of its own.
namespace forevertas::tests {

struct TestPart {
    std::size_t index = 0u;
    std::size_t count = 1u;

    bool Has(std::size_t check) const { return check % count == index; }
};

// "part=N/M": every M-th check from the N-th.
inline std::optional<TestPart> ParsePart(const std::string &text) {
    const std::size_t slash = text.find('/');
    if (text.rfind("part=", 0) != 0 || slash == std::string::npos) return std::nullopt;
    try {
        const std::size_t number = std::stoul(text.substr(5)), count = std::stoul(text.substr(slash + 1u));
        if (number == 0u || number > count) return std::nullopt;
        return TestPart{number - 1u, count};
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

// Runs the part's checks up to the first that fails, and says how long each took.
template <typename Check, typename Run>
bool RunPart(const TestPart &part, std::initializer_list<Check> checks, const Run &run) {
    std::size_t index = 0u;
    for (const Check &check : checks) {
        const std::size_t number = index++;
        if (!part.Has(number)) continue;
        const auto start = std::chrono::steady_clock::now();
        const bool okay = run(check);
        std::cout << "check " << number << ": "
                  << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s\n";
        if (!okay) return false;
    }
    return true;
}

}  // namespace forevertas::tests
