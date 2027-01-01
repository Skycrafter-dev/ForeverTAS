#ifndef FOREVERTAS_TESTS_CALIBRATION_RUNS_H
#define FOREVERTAS_TESTS_CALIBRATION_RUNS_H

// GPU batch calibration as the CUDA and HIP parity tests check it, one rule for both: a search's calibration
// starts at the device's resident threads (a power of two from 1024 to 65536), whatever batch size it was
// configured with, and completes. Whether it then grows depends on the card's memory and speed.
//
// The configured sizes are compared each in a process of its own (the test runs itself with
// --calibration-run N PACKS REPLAY): a search started again on the same device and setup in a process starts
// at the size calibrated before, without measuring (basic_brute_force_search.cpp RememberedBatchSize, keyed by
// search_runner.cpp CalibrationKey, which leaves the configured size out).

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace forevertas_tests {

struct CalibrationRun {
    std::vector<std::uint32_t> updates;
    bool completed = false;
    bool searched = false;
};

inline std::string FormatCalibrationRun(const CalibrationRun &run) {
    std::ostringstream text;
    text << "calibration_run complete=" << run.completed << " searched=" << run.searched << " updates=";
    for (const auto update : run.updates) text << update << ',';
    return text.str();
}

inline std::optional<CalibrationRun> ParseCalibrationRun(const std::string &line) {
    std::istringstream in(line);
    std::string word;
    CalibrationRun run;
    if (!(in >> word) || word != "calibration_run") return std::nullopt;
    while (in >> word) {
        if (word == "complete=1") run.completed = true;
        else if (word == "searched=1") run.searched = true;
        else if (word.rfind("updates=", 0) == 0) {
            std::istringstream values(word.substr(8));
            std::string value;
            while (std::getline(values, value, ','))
                if (!value.empty()) run.updates.push_back(static_cast<std::uint32_t>(std::stoul(value)));
        }
    }
    return run;
}

// The calibration of a search configured with this batch size, in a fresh process (this test again).
inline std::optional<CalibrationRun> CalibrateInFreshProcess(const char *self, std::uint32_t configured,
                                                            const char *packs, const char *replay) {
    const std::string command = std::string("\"") + self + "\" --calibration-run " + std::to_string(configured) +
            " \"" + packs + "\" \"" + replay + "\"";
#if defined(_WIN32)
    FILE *pipe = _popen(("\"" + command + "\"").c_str(), "r");
#else
    FILE *pipe = popen(command.c_str(), "r");
#endif
    if (pipe == nullptr) return std::nullopt;
    std::string output;
    char buffer[512];
    while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) output += buffer;
#if defined(_WIN32)
    const int status = _pclose(pipe);
#else
    const int status = pclose(pipe);
#endif
    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
        if (const auto run = ParseCalibrationRun(line); run && status == 0) return run;
    }
    std::cerr << "calibration run with " << configured << " configured gave no result (status " << status
              << "): " << output << '\n';
    return std::nullopt;
}

// first: this process's first search (64 configured); fresh64 / fresh16384: each in a process of its own;
// later: the same setup searched again in this process (16384 configured): it starts at first's size.
inline bool CheckCalibrationRule(const char *vendor, const CalibrationRun &first,
                                 const std::optional<CalibrationRun> &fresh64,
                                 const std::optional<CalibrationRun> &fresh16384, const CalibrationRun &later) {
    const auto residentStart = [](const CalibrationRun &run) {
        if (run.updates.empty()) return false;
        const std::uint32_t value = run.updates.front();
        return value >= 1024u && value <= 65536u && (value & (value - 1u)) == 0u;
    };
    const auto good = [&](const std::optional<CalibrationRun> &run) {
        return run && run->completed && run->searched && residentStart(*run);
    };
    const bool okay = good(first) && good(fresh64) && good(fresh16384) &&
            fresh64->updates.front() == first.updates.front() &&
            fresh16384->updates.front() == first.updates.front() &&
            later.completed && later.updates.size() == 1u && later.updates.front() == first.updates.back();
    std::cout << vendor << " calibration, first search: " << FormatCalibrationRun(first) << '\n';
    if (fresh64) std::cout << vendor << " calibration, 64 configured, own process: " << FormatCalibrationRun(*fresh64) << '\n';
    if (fresh16384)
        std::cout << vendor << " calibration, 16384 configured, own process: " << FormatCalibrationRun(*fresh16384) << '\n';
    std::cout << vendor << " calibration, the same setup again in this process (the size calibrated before): "
              << FormatCalibrationRun(later) << '\n';
    if (!okay) {
        std::cerr << vendor << " calibration did not start at the device's resident threads, depended on the "
                               "configured batch size, did not complete, or a search started again did not "
                               "take the size calibrated before (see the runs above)\n";
    }
    return okay;
}

}  // namespace forevertas_tests

#endif
