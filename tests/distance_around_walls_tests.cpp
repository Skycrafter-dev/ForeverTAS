#include "evaluators/around_walls_distance.h"
#include "evaluators/distance_target_evaluator.h"
#include "mutations/input_event_formatter.h"
#include "mutations/replay_input_script.h"
#include "replay_file_io.h"

#include <forevervalidator/experimental/around_walls_fill.h>
#include <forevervalidator/experimental/around_walls_table.h>
#include <forevervalidator/native.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

void Check(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}

template<typename Result>
auto Require(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result.Value());
}

double Seconds(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}

OptionSettings Settings(const std::string &route, std::uint32_t slot) {
    return {{"minTimeMs", "0"}, {"maxTimeMs", "600000"}, {"eventType", "checkpoint"},
            {"checkpointIndex", "2"}, {"lap", "1"}, {"checkpointSlot", std::to_string(slot)},
            {"eventIndex", "0"}, {"route", route}, {"reach", "32"}};
}

// The distance a fresh session reports for one state: its first sample is
// always its best so far.
double DistanceAt(const IterationEvaluator &evaluator, const PhysicsSandboxStateView &state) {
    const auto sample = evaluator.CreateSession()->Observe(std::nullopt, state);
    Check(sample.has_value(), "a fresh distance session reported nothing");
    return std::fmod(sample->score - 1e12, 1e6);
}

// Each part is a test of its own: together they would take too long.
enum class Part {
    Race,        // the distance along the run
    EvenCorners, // the GPU table's fill of every other corner
    OddCorners,
    Queries,     // the GPU table's answers
};

// The Distance target around walls, on a real replay, measured to the
// second checkpoint the run takes: it reaches it exactly when the run does,
// is never shorter than the straight line, and changes smoothly as the car
// moves, also where a wall starts or stops hiding the trigger and where the
// walls stop counting.
void TestRace(PhysicsSandbox &sandbox, const std::vector<PhysicsSandboxStateView> &history,
              const PhysicsSandboxAcceptedCheckpointEvent &second) {
    auto straight = CreateDistanceTargetEvaluator(Settings("straight", second.checkpointSlot), 10);
    auto around = CreateDistanceTargetEvaluator(Settings("around", second.checkpointSlot), 10);
    straight->BindScene(sandbox);
    around->BindScene(sandbox);

    // One session over the run, as a search runs it: the first state builds
    // the graph.
    auto session = around->CreateSession();
    auto started = std::chrono::steady_clock::now();
    session->Observe(std::nullopt, history.front());
    const double buildSeconds = Seconds(started);
    started = std::chrono::steady_clock::now();
    std::optional<double> reachedMs;
    for (std::size_t i = 1; i < history.size() && !reachedMs; ++i) {
        if (const auto sample = session->Observe(std::nullopt, history[i]);
            sample && sample->score < 1e12) {
            reachedMs = sample->timeMs;
        }
    }
    const double tickNs = Seconds(started) * 1e9 / static_cast<double>(history.size() - 1u);
    Check(reachedMs && *reachedMs == static_cast<double>(second.timeMs),
          "around walls did not reach the checkpoint when the run took it");

    // Every state before the checkpoint, each measured on its own.
    std::vector<double> straightDistances;
    std::vector<double> aroundDistances;
    for (std::size_t i = 0; i + 1 < history.size(); ++i) {
        straightDistances.push_back(DistanceAt(*straight, history[i]));
        aroundDistances.push_back(DistanceAt(*around, history[i]));
    }
    // A rise beyond the car's move would hold searches back (the trap of
    // a score that grows as the car gets nearer); a drop is a new shortcut
    // coming into sight, no more abrupt than the nodes are apart.
    double largestRise = 0.0;
    double largestDrop = 0.0;
    for (std::size_t i = 0; i < aroundDistances.size(); ++i) {
        Check(aroundDistances[i] >= straightDistances[i] - 1e-9,
              "around walls was shorter than the straight line");
        if (i == 0u) continue;
        const auto &from = history[i - 1u].car.position;
        const auto &to = history[i].car.position;
        const double moved = std::sqrt((to.x - from.x) * (to.x - from.x) +
                                       (to.y - from.y) * (to.y - from.y) +
                                       (to.z - from.z) * (to.z - from.z));
        // Beyond the car's own move, only its turning and the graph's nodes
        // being points may change the distance.
        const double change = aroundDistances[i] - aroundDistances[i - 1u];
        largestRise = std::max(largestRise, change - moved);
        largestDrop = std::max(largestDrop, -change - moved);
        if (std::fabs(change) - moved > 0.5) {
            std::cerr << "jump at " << history[i].timeMs << " ms: " << aroundDistances[i - 1u]
                      << " -> " << aroundDistances[i] << " m (straight " << straightDistances[i - 1u]
                      << " -> " << straightDistances[i] << ", moved " << moved << " m)\n";
        }
    }
    std::cerr << "around walls to checkpoint slot " << second.checkpointSlot << ": graph built in "
              << buildSeconds << " s, " << tickNs << " ns per tick over " << history.size() - 1u
              << " ticks; beyond the car's move, largest rise " << largestRise
              << " m, largest drop " << largestDrop << " m\n";
    Check(largestRise < 1.0, "around walls rose faster than the car moved");
    Check(largestDrop < 2.5, "around walls dropped faster than the car moved");
}

void TestAroundWalls(const char *packs, const char *path, Part part) {
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 600000;
    auto sandbox = Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options));
    ReplayIdentity identity{path};
    const auto bytes = Require(ReadReplayFileUtf8(path, identity));
    Require(sandbox.LoadReplay({bytes.data(), bytes.size()}, identity));
    const auto parsed = ParseInputScript(ExtractReplayInputScript(packs, path));
    Check(!parsed.error, "replay script failed to parse");
    const auto baseline = BuildInputScriptBaseline(Require(sandbox.ReadInputs()), parsed.commands, 10);
    Check(!baseline.error, "replay input conversion failed");
    Require(sandbox.ReplaceInputs(baseline.events));

    std::vector<PhysicsSandboxStateView> history;
    std::optional<PhysicsSandboxAcceptedCheckpointEvent> second;
    std::size_t checkpoints = 0u;
    for (int tick = 0; tick < 60000 && !second; ++tick) {
        history.push_back(Require(sandbox.AdvanceTicks(1)));
        for (const auto &event : history.back().acceptedCheckpointEvents) {
            if (!event.finish && ++checkpoints == 2u) second = event;
        }
        if (history.back().raceCompleted) break;
    }
    Check(second.has_value(), "the replay took no second checkpoint");

    if (part == Part::Race) TestRace(sandbox, history, *second);

    // The fast way (candidates precomputed around the point) against the
    // search through every node, one radius over the car on every tick of
    // the run: the same answer, give or take where the nodes are. The fast
    // way looks for the trigger in plain sight only when a point around it
    // sees it there, so it may miss a narrow line of sight that none of
    // them has (checked below, once every corner is filled); it then goes
    // round, never shorter than the line.
    const auto scene = Require(sandbox.ReadScene());
    std::vector<PhysicsSandboxCollisionTriangle> triggers;
    const PhysicsSandboxCheckpointTrigger *target = nullptr;
    for (const auto &trigger : scene.checkpointTriggers) {
        triggers.insert(triggers.end(), trigger.triangles.begin(), trigger.triangles.end());
        if (trigger.role == PhysicsSandboxCheckpointTriggerRole::Checkpoint &&
            trigger.checkpointSlot == second->checkpointSlot) {
            target = &trigger;
        }
    }
    Check(target != nullptr, "the second checkpoint's trigger was not read");
    constexpr double kRadius = 0.59;
    const AroundWallsDistance graph(scene.collisionTriangles, target->triangles, triggers,
                                    kRadius, 32.0);
    AroundWallsDistance::Memory memory;
    double worse = 0.0;
    std::vector<Vector3> missedSight;
    std::chrono::steady_clock::time_point started;
    double fastSeconds = 0.0;
    double searchSeconds = 0.0;
    for (const auto &state : history) {
        const Vector3 point{state.car.position.x,
                            state.car.position.y + static_cast<float>(kRadius),
                            state.car.position.z};
        started = std::chrono::steady_clock::now();
        const auto fast = graph.PathTo(point, memory);
        fastSeconds += Seconds(started);
        started = std::chrono::steady_clock::now();
        const auto search = graph.SearchPathTo(point);
        searchSeconds += Seconds(started);
        if (fast.inSight != search.inSight) {
            Check(!fast.inSight, "the fast way saw the trigger where the search did not");
            missedSight.push_back(point);
        }
        Check(fast.length >= search.length - 1e-9, "the fast way was shorter than the shortest");
        worse = std::max(worse, fast.length - search.length);
    }
    std::cerr << "fast way at most " << worse << " m longer than the search through all "
              << graph.stats().nodes << " nodes, " << missedSight.size()
              << " lines of sight missed; " << fastSeconds * 1e9 / history.size()
              << " ns against " << searchSeconds * 1e9 / history.size()
              << " ns per point (first visits fill the candidates)\n";
    Check(worse < 1.0, "the fast way was much longer than the shortest");
    if (part == Part::Race) return;

    // The GPU's table and query: PathTo's answers (without the memory of
    // earlier queries) on every tick of the run and at points all around
    // the trigger, near and far.
    // It comes with the corners PathTo filled so far; the table's own fill
    // (run on demand by GPU searches, here on every thread for the rest)
    // must give the CPU's corners byte for byte.
    started = std::chrono::steady_clock::now();
    const std::vector<std::uint8_t> packed = graph.GpuTable()->bytes;
    const double tableSeconds = Seconds(started);
    Check(around_walls::Valid(packed.data(), packed.size()), "the GPU table is not readable");
    const auto &header = *reinterpret_cast<const around_walls::Header *>(packed.data());
    const auto unfilled = [&header](const std::vector<std::uint8_t> &bytes, std::uint64_t c) {
        return reinterpret_cast<const around_walls::Corner *>(bytes.data() + header.corners)[c]
                       .direct == around_walls::kCornerUnfilled;
    };
    started = std::chrono::steady_clock::now();
    const std::vector<std::uint8_t> filledHere = graph.GpuTableFilledHere();
    const double cpuFillSeconds = Seconds(started);
    if (part != Part::Queries) {
        // The other corners are as the CPU filled them.
        const std::uint64_t first = part == Part::OddCorners ? 1u : 0u;
        std::vector<std::uint8_t> table = filledHere;
        const auto corner = [&header](auto &bytes, std::uint64_t c) {
            return bytes.data() + header.corners + c * sizeof(around_walls::Corner);
        };
        for (std::uint64_t c = first; c < header.cornerCount; c += 2u) {
            std::copy_n(corner(packed, c), sizeof(around_walls::Corner), corner(table, c));
        }
        started = std::chrono::steady_clock::now();
        std::atomic<std::uint64_t> next{first};
        std::atomic<std::uint64_t> filled{0u};
        std::vector<std::thread> fillers;
        for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t) {
            fillers.emplace_back([&] {
                for (std::uint64_t c; (c = next.fetch_add(2u)) < header.cornerCount;) {
                    if (!unfilled(table, c)) continue;
                    around_walls::FillCorner(table.data(), c);
                    ++filled;
                }
            });
        }
        for (auto &filler : fillers) filler.join();
        std::cerr << "GPU table " << table.size() / 1024 << " KiB, packed in " << tableSeconds << " s; "
                  << filled << " of " << header.cornerCount << " corners filled by the table's code in "
                  << Seconds(started) << " s (all by the CPU's: " << cpuFillSeconds << " s)\n";
        Check(filled > header.cornerCount / 3u, "the table came with most corners filled already");
        Check(filledHere == table, "the table's corner fill differs from the CPU's");
        return;
    }
    const std::vector<std::uint8_t> &table = filledHere;
    // A line of sight the fast way missed: none of the corners and floor
    // points around the point sees the trigger.
    {
        const around_walls::detail::Table filled(filledHere.data());
        const auto *corners = reinterpret_cast<const around_walls::Corner *>(
                filledHere.data() + header.corners);
        for (const Vector3 &point : missedSight) {
            const around_walls::detail::V at{point.x, point.y, point.z};
            std::uint64_t around[8];
            filled.CornersAround(at, around);
            std::uint64_t floors[around_walls::kFloorPoints];
            const int floorCount = filled.FloorPointsAround(at, floors);
            bool seen = false;
            for (const std::uint64_t corner : around) seen |= corners[corner].direct == 1u;
            for (int i = 0; i < floorCount; ++i) seen |= corners[floors[i]].direct == 1u;
            Check(!seen, "the fast way missed the trigger in plain sight where a point around saw it");
        }
    }
    std::vector<Vector3> points;
    for (const auto &state : history) {
        points.push_back({state.car.position.x, state.car.position.y + static_cast<float>(kRadius),
                          state.car.position.z});
    }
    std::uint32_t random = 12345u;
    const auto next = [&random] {
        random = random * 1664525u + 1013904223u;
        return static_cast<double>(random >> 8) / static_cast<double>(1u << 24);
    };
    const Vector3 anchor = target->triangles.front().a;
    for (int i = 0; i < 3000; ++i) {
        const double spread = i < 2000 ? 48.0 : 400.0;
        points.push_back({static_cast<float>(anchor.x + (next() * 2.0 - 1.0) * spread),
                          static_cast<float>(anchor.y + (next() * 2.0 - 1.0) * spread * 0.25),
                          static_cast<float>(anchor.z + (next() * 2.0 - 1.0) * spread)});
    }
    // On demand, as a GPU search asks: a query that needed corners not
    // filled yet marks them; they are filled and it asks again.
    std::vector<std::uint8_t> onDemand = packed;
    std::size_t onDemandRounds = 0u, onDemandAsked = 0u, onDemandFilled = 0u;
    std::size_t onDemandDiffer = 0u;
    const auto askFilling = [&](const Vector3 &point) {
        auto *words = reinterpret_cast<std::uint32_t *>(onDemand.data() + header.missed);
        for (;;) {
            const auto path = around_walls::PathTo(onDemand.data(), point.x, point.y, point.z);
            if (words[0] == 0u) return path;
            ++onDemandRounds;
            std::vector<std::uint64_t> missed;
            for (std::uint64_t c = 0; c < header.cornerCount; ++c) {
                if ((words[1u + c / 32u] >> (c % 32u) & 1u) != 0u && unfilled(onDemand, c)) missed.push_back(c);
            }
            const std::size_t asked = missed.size();
            for (const std::uint64_t c : around_walls::MissedAndNear(onDemand.data(), std::move(missed), 64u)) {
                Check(unfilled(onDemand, c), "a corner is filled twice");
                around_walls::FillCorner(onDemand.data(), c);
                ++onDemandFilled;
            }
            onDemandAsked += asked;
            std::fill(words, words + around_walls::MissedBytes(header.cornerCount) / 4u, 0u);
        }
    };
    std::size_t differ = 0u;
    for (const Vector3 &point : points) {
        AroundWallsDistance::Memory fresh;
        const auto cpu = graph.PathTo(point, fresh);
        const auto gpu = around_walls::PathTo(table.data(), point.x, point.y, point.z);
        const auto later = askFilling(point);
        onDemandDiffer += later.length != gpu.length || later.inSight != gpu.inSight ||
                later.via[0] != gpu.via[0] || later.via[1] != gpu.via[1] ||
                later.via[2] != gpu.via[2];
        const bool same = cpu.inSight == gpu.inSight &&
                std::fabs(cpu.length - gpu.length) <= 1e-9 &&
                std::fabs(cpu.via.x - gpu.via[0]) <= 1e-3 &&
                std::fabs(cpu.via.y - gpu.via[1]) <= 1e-3 &&
                std::fabs(cpu.via.z - gpu.via[2]) <= 1e-3;
        if (!same && differ++ < 5u) {
            std::cerr << "table query differs at " << point.x << ' ' << point.y << ' ' << point.z
                      << ": " << cpu.length << (cpu.inSight ? " in sight" : "") << " vs "
                      << gpu.length << (gpu.inSight ? " in sight" : "") << '\n';
        }
    }
    std::cerr << "GPU table: " << points.size() - differ << "/" << points.size()
              << " points as PathTo; on demand " << onDemandRounds << " fills (" << onDemandAsked
              << " corners asked for, " << onDemandFilled << " filled), " << onDemandDiffer
              << " answers differ\n";
    Check(differ == 0u, "the GPU table's query differs from PathTo");
    Check(onDemandDiffer == 0u, "the table filled on demand answers differently");
}

// Walls counted from far away: a bigger box, not gigabytes of corners.
void TestFarReach() {
    const auto triangle = [](Vector3 a, Vector3 b, Vector3 c) {
        PhysicsSandboxCollisionTriangle t{};
        t.a = a, t.b = b, t.c = c;
        return t;
    };
    // a gate standing at the origin, and a wall 40 m wide 20 m before it
    const std::vector<PhysicsSandboxCollisionTriangle> trigger{
            triangle({-8, 0, 0}, {8, 0, 0}, {8, 8, 0}), triangle({-8, 0, 0}, {8, 8, 0}, {-8, 8, 0})};
    const std::vector<PhysicsSandboxCollisionTriangle> map{
            triangle({-20, -40, 20}, {20, -40, 20}, {20, 40, 20}),
            triangle({-20, -40, 20}, {20, 40, 20}, {-20, 40, 20})};
    constexpr double kRadius = 0.59;
    const AroundWallsDistance ordinary(map, trigger, {}, kRadius, 32.0);
    Check(ordinary.stats().gridCell == 2.0, "the ordinary distance's grid changed");
    const AroundWallsDistance wide(map, trigger, {}, kRadius, 256.0);
    std::cerr << "reach 256 m: " << wide.stats().corners << " corners " << wide.stats().gridCell << " m apart, "
              << (wide.stats().bytes >> 20) << " MiB, " << wide.stats().nodes << " nodes, built in "
              << wide.stats().buildSeconds << " s\n";
    Check(wide.stats().bytes < (std::size_t{64} << 20), "a far reach takes too much memory");
    std::vector<std::uint8_t> table = wide.GpuTable()->bytes;
    Check(table.size() < (std::size_t{32} << 20), "a far reach's GPU table is too big");
    const auto &header = *reinterpret_cast<const around_walls::Header *>(table.data());
    auto *words = reinterpret_cast<std::uint32_t *>(table.data() + header.missed);
    std::uint32_t random = 4321u;
    const auto next = [&random] {
        random = random * 1664525u + 1013904223u;
        return static_cast<double>(random >> 8) / static_cast<double>(1u << 24) * 2.0 - 1.0;
    };
    // In mid-air, away from floors, the few nodes kept near a point may miss
    // the shortest way, by many metres (at any distance and grid): that must
    // stay rare, about as rare as at the ordinary distance.
    constexpr int kPoints = 2000;
    int longer = 0;
    double extra = 0.0;
    for (int i = 0; i < kPoints; ++i) {
        const double spread = i % 2 == 0 ? 60.0 : 300.0;
        const Vector3 point{static_cast<float>(next() * spread), static_cast<float>(next() * 30.0),
                            static_cast<float>(next() * spread)};
        AroundWallsDistance::Memory fresh;
        const auto cpu = wide.PathTo(point, fresh);
        const double more = cpu.length - wide.SearchPathTo(point).length;
        Check(more >= -1e-9, "a far reach's fast way was shorter than the shortest");
        extra += more;
        longer += more > 1.0;
        if (i >= 400) continue;   // (enough for the GPU's table)
        around_walls::Path gpu;
        for (;;) {
            gpu = around_walls::PathTo(table.data(), point.x, point.y, point.z);
            if (words[0] == 0u) break;
            for (std::uint64_t c = 0; c < header.cornerCount; ++c) {
                if ((words[1u + c / 32u] >> (c % 32u) & 1u) != 0u) around_walls::FillCorner(table.data(), c);
            }
            std::fill(words, words + around_walls::MissedBytes(header.cornerCount) / 4u, 0u);
        }
        Check(cpu.inSight == gpu.inSight && std::fabs(cpu.length - gpu.length) <= 1e-9,
              "a far reach's GPU table answers differently");
    }
    std::cerr << "reach 256 m: " << longer << " of " << kPoints << " points over 1 m longer than the search "
              << "through all nodes, " << extra / kPoints << " m on average\n";
    Check(longer < kPoints / 33 && extra / kPoints < 0.5, "a far reach's fast way is often longer than the shortest");

    // the graphs kept for later searches go by their size too
    std::weak_ptr<const AroundWallsDistance> first;
    std::size_t bytes = 0u;
    for (int i = 0; bytes <= AroundWallsDistance::kSharedBytes; ++i) {
        const auto graph = AroundWallsDistance::Shared(map, trigger, {}, kRadius, 256.0 - i);
        Check(graph == AroundWallsDistance::Shared(map, trigger, {}, kRadius, 256.0 - i), "a graph is built twice");
        if (i == 0) first = graph;
        bytes += graph->stats().bytes;
        Check(i < static_cast<int>(AroundWallsDistance::kSharedGraphs), "the fixture's graphs are too small");
    }
    Check(first.expired(), "the kept graphs take more than their share of memory");
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const std::string name = argv[3];
    const Part part = name == "race"           ? Part::Race
                      : name == "even-corners" ? Part::EvenCorners
                      : name == "odd-corners"  ? Part::OddCorners
                                               : Part::Queries;
    if (part == Part::Queries && name != "queries") return 2;
    try {
        if (part == Part::Race) TestFarReach();
        TestAroundWalls(argv[1], argv[2], part);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
