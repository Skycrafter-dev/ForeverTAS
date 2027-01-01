// The map a search keeps loaded for the next one: always the file as it is
// now, scored as the search asks, and never what a failed load left.
#include "evaluators/distance_target_evaluator.h"
#include "evaluators/scripted_target_evaluator.h"
#include "searches/loaded_maps.h"
#include "searches/search_runner.h"

#include <forevervalidator/native.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

namespace {

void Check(bool value, const std::string &message) {
    if (!value) throw std::runtime_error(message);
}

template<typename Result>
auto Require(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result.Value());
}

AssetBytes ReadBytes(const std::string &path) {
    std::ifstream file(path, std::ios::binary);
    AssetBytes bytes;
    for (std::istreambuf_iterator<char> at(file), end; at != end; ++at)
        bytes.push_back(static_cast<AssetBytes::value_type>(*at));
    return bytes;
}

void WriteBytes(const std::string &path, const AssetBytes &bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    for (const auto byte : bytes) file.put(static_cast<char>(byte));
    file.close();
    Check(!file.fail(), "could not write " + path);
}

SearchRequest Request(const std::string &packs, const std::string &path) {
    SearchRequest request{packs, path};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.simulationHorizonMs = 1500u;
    request.evaluationTarget = {kScriptedTargetEvaluationId, DefaultScriptedTargetOptionSettings()};
    request.evaluationTarget.settings["minTimeMs"] = "0";
    request.evaluationTarget.settings["maxTimeMs"] = "1500";
    request.evaluationTarget.settings["script"] = "max car.position.x + 3 * car.position.z";
    return request;
}

// The distance to the closest checkpoint, before the car is at one.
SearchRequest DistanceRequest(const std::string &packs, const std::string &path) {
    SearchRequest request = Request(packs, path);
    request.evaluationTarget = {kDistanceTargetEvaluationId, DefaultDistanceTargetOptionSettings()};
    request.evaluationTarget.settings["minTimeMs"] = "0";
    request.evaluationTarget.settings["maxTimeMs"] = "1500";
    return request;
}

double Score(const SearchRequest &request, bool kept) {
    SearchRunControl control;
    control.reuseLoadedSandbox = kept;
    const auto result = EvaluateBaseline(request, &control);
    Check(result.has_value(), "the base run has no score");
    return result->bestScore;
}

void TestFileChanges(const std::string &packs, const std::string &path, const AssetBytes &first,
                     const AssetBytes &second) {
    WriteBytes(path, first);
    const double firstScore = Score(Request(packs, path), false);
    WriteBytes(path, second);
    const double secondScore = Score(Request(packs, path), false);
    Check(firstScore != secondScore, "the fixtures do not differ");

    // a file that can't be loaded, then the good one at the same path
    AssetBytes broken = first;
    broken.resize(broken.size() / 3u);
    WriteBytes(path, broken);
    for (int i = 0; i < 2; ++i) {
        bool refused = false;
        try {
            Score(Request(packs, path), true);
        } catch (const std::exception &) {
            refused = true;
        }
        Check(refused, "half a file was searched");
    }
    WriteBytes(path, first);
    Check(Score(Request(packs, path), true) == firstScore, "a failed load stayed for the next search");
    Check(Score(Request(packs, path), true) == firstScore, "the kept map scores differently");

    // saved again with another run
    WriteBytes(path, second);
    Check(Score(Request(packs, path), true) == secondScore, "a file saved again was not loaded again");

    // no file any more: the loaded map stays
    std::filesystem::remove(path);
    Check(Score(Request(packs, path), true) == secondScore, "the loaded map went with its file");
}

// Copied from the race view's loaded map, whose simulation records no
// contact checks.
void TestCopiedMap(const std::string &packs, const std::string &path, const AssetBytes &first,
                   const AssetBytes &second) {
    WriteBytes(path, first);
    const SearchRequest request = DistanceRequest(packs, path);
    const double loaded = Score(request, false);

    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 600000u;
    auto shown = std::make_shared<PhysicsSandbox>(
            Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options)));
    Require(shown->LoadScenario({first.data(), first.size()}, ReplayIdentity{path}));
    int copies = 0;
    SetLoadedMapCopier([shown, &copies, file = std::make_shared<const AssetBytes>(first)](
                               const std::string &, const std::string &, std::optional<std::uint32_t>)
                               -> std::optional<LoadedMapCopy> {
        ++copies;
        return LoadedMapCopy{Require(ClonePhysicsSandbox(*shown)), file};
    });
    const double copied = Score(request, true);
    Check(copies == 1, "the shown map was not copied");
    const double again = Score(request, true);
    std::cerr << std::setprecision(17) << "distance scores: loaded " << loaded << ", copied " << copied
              << ", again " << again << '\n';
    Check(copied == loaded && again == loaded, "a copied map measures the distance elsewhere");

    // the file changed since the race view loaded it
    Check(CopyLoadedMap(packs, path, std::nullopt, first).has_value(), "the same file's map was not copied");
    Check(!CopyLoadedMap(packs, path, std::nullopt, second), "another file's map was copied");
    WriteBytes(path, second);
    const double stale = Score(Request(packs, path), true);
    SetLoadedMapCopier({});
    Check(stale == Score(Request(packs, path), false), "a search ran on the race view's old map");
}

// A computer that builds another map than the one that sends the search does
// not search, with a map it loads as with one it kept.
void TestOtherMap(const std::string &packs, const std::string &path, const AssetBytes &first) {
    WriteBytes(path, first);
    SearchRequest request = Request(packs, path);
    request.mapFingerprint = ReadMapFingerprint(request);
    Check(request.mapFingerprint.has_value(), "the map has no fingerprint");
    const double score = Score(request, false);
    Check(Score(request, true) == score && Score(request, true) == score, "the same map was refused");
    request.mapFingerprint = *request.mapFingerprint + 1u;
    for (const bool kept : {false, true}) {
        std::string refusal;
        try {
            Score(request, kept);
        } catch (const std::exception &error) {
            refusal = error.what();
        }
        Check(refusal.find("builds another map") != std::string::npos, "another map was searched: " + refusal);
    }
}

// The runtime that measures distances stays from one
// search to the next, whatever the target.
void TestTargetChanges(const std::string &packs, const std::string &path, const AssetBytes &first) {
    WriteBytes(path, first);
    const auto run = [&](SearchRequest request, bool kept) {
        request.backend = PhysicsBackend::MultiThreadedCpu;
        request.parallelSampleCount = 2u;
        request.modifiers = {{kInputInsertionModifierId, FindModifier(kInputInsertionModifierId)->defaultSettings}};
        request.modifiers.front().settings["minTimeMs"] = "100";
        request.modifiers.front().settings["maxTimeMs"] = "1000";
        SearchRunControl control;
        control.iterationLimit = 64u;
        control.reuseLoadedSandbox = kept;
        control.sampleImprovementTimelines = false;
        return RunSearch(request, &control).bestScore;
    };
    const double fresh = run(DistanceRequest(packs, path), false);
    run(Request(packs, path), true);
    const double kept = run(DistanceRequest(packs, path), true);
    std::cerr << std::setprecision(17) << "distance: fresh " << fresh << ", after another target "
              << kept << '\n';
    Check(fresh == kept, "another target's kept runtime measures the distance elsewhere");
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const auto folder = std::filesystem::temp_directory_path() / "forevertas-search-map-cache";
    int status = 0;
    try {
        std::filesystem::create_directories(folder);
        const AssetBytes first = ReadBytes(argv[2]), second = ReadBytes(argv[3]);
        Check(!first.empty() && !second.empty(), "no fixtures");
        TestFileChanges(argv[1], (folder / "changes.Replay.Gbx").string(), first, second);
        TestCopiedMap(argv[1], (folder / "copied.Replay.Gbx").string(), first, second);
        TestOtherMap(argv[1], (folder / "other.Replay.Gbx").string(), first);
        TestTargetChanges(argv[1], (folder / "targets.Replay.Gbx").string(), first);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        status = 1;
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
    return status;
}
