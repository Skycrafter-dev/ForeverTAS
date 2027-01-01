// The Gates target on states made up for it: the crossing instant and what
// is checked there are interpolated; a crossing outside the limits is a
// miss; earlier gates are waypoints taken in order; soft scoring ranks a
// closer miss higher; and the gate list's mistakes are named.
#include "evaluators/gate_entry_evaluator.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace forevertas;
using forevervalidator::experimental::PhysicsSandboxStateView;

void Check(bool value, const std::string &message) {
    if (!value) throw std::runtime_error(message);
}

// A car at (x, y, z) at timeMs, heading +Z at `speed` m/s, four wheels down.
PhysicsSandboxStateView State(std::int64_t timeMs, double x, double y, double z, double speed = 20.0) {
    PhysicsSandboxStateView state;
    state.timeMs = static_cast<std::uint64_t>(timeMs);
    state.car.position = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    state.car.linearSpeed = {0.0f, 0.0f, static_cast<float>(speed)};
    state.car.rotationW = 1.0f;
    state.car.wheelContact = {true, true, true, true};
    return state;
}

// The best sample a gate list gives a run along +Z through `zs` (one state
// per 10 ms tick).
std::optional<EvaluationSample> Run(const std::string &gates, const std::vector<double> &zs, double x = 0.0,
                                    double speed = 20.0, const std::string &soft = "true") {
    OptionSettings settings = DefaultGateEntryOptionSettings();
    settings["gates"] = gates;
    settings["soft"] = soft;
    const auto evaluator = CreateGateEntryEvaluator(settings, 10u);
    auto session = evaluator->CreateSession();
    std::optional<PhysicsSandboxStateView> previous;
    std::optional<EvaluationSample> best;
    for (std::size_t index = 0; index < zs.size() && !session->IsComplete(); ++index) {
        const PhysicsSandboxStateView current = State(static_cast<std::int64_t>(index) * 10, x, 1.0, zs[index], speed);
        if (auto sample = session->Observe(previous, current)) {
            if (!best || evaluator->IsBetter(*sample, *best)) best = sample;
        }
        previous = current;
    }
    return best;
}

// The engine's gates (graphics cards) judge a run as the target does, tick by tick.
void SameAsEngine() {
    namespace engine = forevervalidator::experimental::gate_entry;
    std::uint32_t seed = 20261230u;
    const auto draw = [&seed](double low, double high) {
        seed = seed * 1664525u + 1013904223u;
        return low + (high - low) * static_cast<double>(seed >> 8u) / 16777216.0;
    };
    std::size_t scored = 0u, crossings = 0u, misses = 0u;
    for (int round = 0; round < 4000; ++round) {
        OptionSettings settings = DefaultGateEntryOptionSettings();
        settings["soft"] = round % 4 == 0 ? "false" : "true";
        std::string gates;
        const int count = 1 + round % 4;
        for (int gate = 0; gate < count; ++gate) {
            gates += (gate == 0 ? "" : "|") + std::string("x=") + std::to_string(draw(-3.0, 3.0)) + ",y=0,z=" +
                     std::to_string(10.0 * (gate + 1)) + ",dir=" + std::to_string(draw(-20.0, 20.0)) + ",hw=9";
            if (round % 3 == 1) gates += ",yawmin=" + std::to_string(draw(-60.0, 0.0)) + ",yawmax=" + std::to_string(draw(0.0, 60.0));
            if (round % 3 == 2) gates += ",vmin=20,vmax=200,wheels=" + std::to_string(round % 5);
        }
        settings["gates"] = gates;
        const auto session = CreateGateEntryEvaluator(settings, 10u)->CreateSession();
        const auto configured = BuildCudaGateEntryEvaluator(settings);
        const engine::Settings own{configured.gates.data(), static_cast<std::uint32_t>(configured.gates.size()),
                                   configured.soft, configured.yawWeight, configured.speedWeight};
        engine::State state;
        std::optional<PhysicsSandboxStateView> previous;
        double z = draw(-5.0, 5.0), x = draw(-6.0, 6.0);
        for (int tick = 0; tick < 60; ++tick) {
            PhysicsSandboxStateView current = State(tick * 10, x += draw(-0.4, 0.4), draw(-1.0, 1.0), z += draw(-0.2, 1.8),
                                                    draw(1.0, 70.0));
            const double yaw = draw(-0.6, 0.6);
            current.car.rotationY = static_cast<float>(std::sin(yaw)), current.car.rotationW = static_cast<float>(std::cos(yaw));
            current.car.wheelContact = {draw(0.0, 1.0) > 0.2, true, draw(0.0, 1.0) > 0.2, true};
            current.raceCompleted = tick == 55 && round % 7 == 0;
            const auto car = [](const PhysicsSandboxStateView &from) {
                engine::Car made;
                made.timeMs = static_cast<double>(from.timeMs);
                made.x = from.car.position.x, made.y = from.car.position.y, made.z = from.car.position.z;
                made.velocity[0] = from.car.linearSpeed.x, made.velocity[1] = from.car.linearSpeed.y, made.velocity[2] = from.car.linearSpeed.z;
                made.rotation[0] = from.car.rotationX, made.rotation[1] = from.car.rotationY;
                made.rotation[2] = from.car.rotationZ, made.rotation[3] = from.car.rotationW;
                for (const bool contact : from.car.wheelContact) made.wheels += contact ? 1u : 0u;
                return made;
            };
            // (a tick the conditions refuse: neither sees it)
            const bool refused = previous && draw(0.0, 1.0) < 0.1;
            if (previous && !refused) {
                double score = 0.0, timeMs = 0.0;
                const bool given = engine::Observe(own, car(*previous), car(current), current.raceCompleted, state, score, timeMs);
                const auto sample = session->Observe(previous, current);
                Check(given == sample.has_value() && (state.complete != 0u) == session->IsComplete(),
                      "the engine's gates end or score another tick than the target's");
                if (sample) {
                    Check(score == sample->score && timeMs == sample->timeMs, "the engine's gates give another score");
                    ++scored;
                    if (score < kGateMissScoreBase) ++crossings;
                    else if (state.complete != 0u && !current.raceCompleted) ++misses;
                }
            }
            previous = current;
        }
    }
    Check(scored > 10000u && crossings > 100u && misses > 100u, "the made-up runs do not reach every kind of score");
}

}  // namespace

int main() {
    try {
        // Crossing z = 10 between z 9.5 (t 0) and 10.5 (t 10): at 5 ms.
        auto crossed = Run("x=0,y=0,z=10,dir=0,hw=4", {9.5, 10.5});
        Check(crossed && std::fabs(crossed->score - 5.0) < 1e-9 && crossed->score < kGateMissScoreBase,
              "the crossing was not at 5 ms");
        // The same, 6 m to the side of a 4 m half width: a miss, past its limits.
        auto wide = Run("x=0,y=0,z=10,dir=0,hw=4", {9.5, 10.5}, 6.0);
        Check(wide && wide->score > kGateMissScoreBase &&
                      wide->description.Text().find("outside its limits") != std::string::npos,
              "a crossing outside the gate counted");
        // Too fast for vmax: a miss.
        auto fast = Run("x=0,y=0,z=10,dir=0,hw=4,vmax=50", {9.5, 10.5}, 0.0, 30.0);
        Check(fast && fast->score > kGateMissScoreBase, "a crossing over vmax counted");
        // Waypoint at z 5 then the scored gate at z 10: the score is the second crossing.
        auto both = Run("x=0,y=0,z=5,dir=0|x=0,y=0,z=10,dir=0", {4.5, 5.5, 7.0, 9.0, 9.5, 10.5});
        Check(both && std::fabs(both->score - 45.0) < 1e-9, "the scored gate after a waypoint was not at 45 ms");
        // Reaching the scored gate without the waypoint (passed beside it): a miss.
        auto skipped = Run("x=40,y=0,z=5,dir=0|x=0,y=0,z=10,dir=0", {4.5, 5.5, 9.5, 10.5});
        Check(skipped && skipped->score > kGateMissScoreBase, "the waypoint could be skipped");
        // Soft scoring: closer misses rank higher; without it, no sample at all.
        auto near = Run("x=0,y=0,z=100,dir=0", {0.0, 50.0, 90.0});
        auto far = Run("x=0,y=0,z=100,dir=0", {0.0, 10.0, 20.0});
        Check(near && far && near->score < far->score, "a closer miss did not rank higher");
        Check(!Run("x=0,y=0,z=100,dir=0", {0.0, 50.0}, 0.0, 20.0, "false"), "a hard miss gave a score");
        // The gate list's mistakes are named.
        std::string error;
        Check(!ParseGateList("x=0,y=0,z=0", &error) && error.find("dir") != std::string::npos,
              "a gate without dir was taken");
        Check(!ParseGateList("x=0,y=0,z=0,dir=0,wheels=5", &error) && error.find("wheels") != std::string::npos,
              "wheels=5 was taken");
        Check(!ParseGateList("x=0,y=0,z=0,dir=0,colour=3", &error) && error.find("colour") != std::string::npos,
              "an unknown field was taken");
        Check(ValidateGateEntryOptionSettings({{"gates", "x=0,y=0,z=0,dir=0"}, {"soft", "maybe"}}, 10u).has_value(),
              "soft=maybe was taken");
        SameAsEngine();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "gate crossings, limits, waypoints, soft scoring and gate list errors hold\n";
    return 0;
}
