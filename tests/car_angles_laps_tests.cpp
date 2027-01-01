// car.pitch past vertical and car.cps over laps, on whole recorded drives.
// PACKS REPLAY PITCH CPS: the exact engine for the processor drives the replay
// once. Its steepest pitch (whole degrees) and its last car.cps are what they
// were recorded to be, and car.cps rises by one at every checkpoint, lap line
// and finish. search PACKS REPLAY: a search
// finds the car past vertical and at the lap line (the C14-Endurance of
// condition_value_search_cases.h). scan PACKS REPLAY...: prints them.
#include "condition_value_search_cases.h"
#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "mutations/input_event_formatter.h"
#include "replay_file_io.h"

#include <forevervalidator/native.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

template <typename Result>
auto Require(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

struct Drive {
    double steepest = 0.0;
    int steepestMs = 0;
    double cps = 0.0;
    unsigned laps = 0u;
    unsigned checkpoints = 0u;
    int endMs = 0;
    bool counted = true;
    bool continuous = true;
    // Ticks run back to back, which the searches read, give the same.
    bool togetherSame = true;
    unsigned togetherTicks = 0u;
};

Drive Read(const char *packs, const char *path, bool print) {
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 180000;
    auto sandbox = Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options));
    ReplayIdentity identity{path};
    const auto bytes = Require(ReadReplayFileUtf8(path, identity));
    Require(sandbox.LoadReplay({bytes.data(), bytes.size()}, identity));
    const auto script = ParseInputScript(ExtractReplayInputScript(packs, path));
    if (script.error) throw std::runtime_error(*script.error);
    const auto inputs = BuildInputScriptBaseline(Require(sandbox.ReadInputs()), script.commands, 10);
    if (inputs.error) throw std::runtime_error(*inputs.error);
    Require(sandbox.ReplaceInputs(inputs.events));
    const auto pitch = CompileScalarExpression("deg(car.pitch)"), roll = CompileScalarExpression("deg(car.roll)"),
               cps = CompileScalarExpression("car.cps");
    if (!pitch.program || !roll.program || !cps.program) throw std::runtime_error("the expressions do not compile");
    Drive drive;
    PhysicsSandboxStateView last = Require(sandbox.ReadState());
    auto together = Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options));
    Require(together.LoadReplay({bytes.data(), bytes.size()}, identity));
    Require(together.ReplaceInputs(inputs.events));
    PhysicsSandboxTicks ticks;
    std::size_t nextTogether = 0u;
    PhysicsSandboxStateView togetherLast = Require(together.ReadState());
    double before = 0.0;
    bool over = false;
    for (int tick = 0; tick < 18000 && !last.raceCompleted; ++tick) {
        const auto advanced = sandbox.AdvanceTicks(1);
        if (!advanced) break;
        const PhysicsSandboxStateView &view = advanced.Value();
        const double angle = pitch.program->Evaluate(last, view, {}).value(), count = cps.program->Evaluate(last, view, {}).value();
        if (nextTogether == ticks.Size()) {
            Require(together.AdvanceTicks(100, ticks));
            nextTogether = 0u;
        }
        if (nextTogether < ticks.Size()) {
            PhysicsSandboxStateView driven = togetherLast;
            ticks.Read(nextTogether++, driven);
            drive.togetherSame &= driven.timeMs == view.timeMs &&
                                  cps.program->Evaluate(togetherLast, driven, {}) == cps.program->Evaluate(last, view, {}) &&
                                  pitch.program->Evaluate(togetherLast, driven, {}) == pitch.program->Evaluate(last, view, {});
            togetherLast = driven;
            ++drive.togetherTicks;
        } else {
            drive.togetherSame = false;
        }
        if (std::abs(angle) > std::abs(drive.steepest)) { drive.steepest = angle; drive.steepestMs = static_cast<int>(view.timeMs); }
        drive.counted &= count - before == static_cast<double>(view.acceptedCheckpointEvents.size());
        drive.continuous &= std::abs(roll.program->Evaluate(last, view, {}).value()) <= 90.0 + 1e-9;
        if (print && count != before) std::cout << "  car.cps " << count << " at " << view.timeMs << " ms\n";
        if (print && (std::abs(angle) > 100.0) != over) {
            over = !over;
            std::cout << "  pitch " << angle << " at " << view.timeMs << " ms\n";
        }
        before = count;
        last = view;
    }
    drive.cps = before;
    drive.laps = last.completedLaps;
    drive.checkpoints = last.checkpointsCollected;
    drive.endMs = static_cast<int>(last.timeMs);
    return drive;
}
}  // namespace

int main(int argc, char **argv) {
    const bool scan = argc >= 4 && std::string(argv[1]) == "scan";
    if (argc == 4 && std::string(argv[1]) == "search") {
        try {
            return forevertas_tests::CheckAnglesAndLaps(argv[2], argv[3], forevertas::PhysicsBackend::OptimizedCpu) ? 0 : 1;
        } catch (const std::exception &error) {
            std::cerr << error.what() << "\n";
            return 1;
        }
    }
    if (!scan && argc != 5) {
        std::cerr << "usage: PACKS REPLAY PITCH CPS | search PACKS REPLAY | scan PACKS REPLAY...\n";
        return 2;
    }
    int failures = 0;
    for (int i = scan ? 3 : 2; i < (scan ? argc : 3); ++i) {
        try {
            const Drive drive = Read(argv[scan ? 2 : 1], argv[i], scan);
            std::cout << argv[i] << ": pitch " << drive.steepest << " at " << drive.steepestMs << " ms, car.cps " << drive.cps
                      << " (" << drive.checkpoints << " checkpoints, " << drive.laps << " laps), "
                      << drive.endMs << " ms" << std::endl;
            const auto check = [&](bool value, const char *what) {
                if (!value) { std::cerr << "FAILED: " << what << "\n"; ++failures; }
            };
            check(drive.counted, "car.cps does not rise by one at each checkpoint, lap line and finish");
            check(drive.continuous, "a roll past 90 degrees");
            check(drive.togetherSame, "ticks run back to back give another car.cps or pitch");
            std::cout << "  the same in " << drive.togetherTicks << " ticks run back to back" << std::endl;
            if (scan) continue;
            check(std::lround(drive.steepest) == std::atol(argv[3]), "another steepest pitch");
            check(drive.cps == std::atof(argv[4]), "another car.cps at the end");
        } catch (const std::exception &error) {
            std::cerr << argv[i] << ": " << error.what() << "\n";
            ++failures;
        }
    }
    return failures == 0 ? 0 : 1;
}
