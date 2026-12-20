// Share codes in the app's Qt shapes, and the run's validation seed carried
// by a remote search request.

#include "app/remote/remote_codec.h"
#include "app/share_variant.h"
#include "conditions/condition_program.h"
#include "searches/algorithm_registry.h"

#include <cstdio>
#include <string>

namespace {

using namespace forevertas;
using namespace forevertas::share;
using namespace forevertas::app;

int failures = 0;

void Check(bool condition, const char *what) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

}  // namespace

int main() {
    ShareSettings settings;
    settings.search = OptionConfiguration{kTreeSearchId, FindSearchAlgorithm(kTreeSearchId)->defaultSettings};
    settings.passes.emplace();
    settings.passes->push_back({{kRandomSteeringModifierId, {{"seed", "42"}, {"minTimeMs", "1230"}}},
                                false,
                                ShareWindowChain{"orange", true}});
    settings.passes->push_back({{kInputInsertionModifierId, {}}, true, std::nullopt});
    settings.target = OptionConfiguration{kPoseTargetEvaluationId, {{"x", "1.5"}, {"yawDegrees", "-90"}}};
    settings.targetShapeName = "Pose 2";
    settings.conditionScript = "car.speed > 100\n";
    settings.simulationHorizonMs = 45000u;
    Check(ShareSettingsFromVariant(ShareSettingsToVariant(settings)) == settings, "settings variant round trip");
    Check(ShareSettingsFromVariant(ShareSettingsToVariant(ShareSettings{})) == ShareSettings{},
          "empty settings variant round trip");

    const QVariantMap preview = ShareTextPreview(ParseShareText(EncodeSettingsCode(settings).text));
    Check(preview.value("ok").toBool() && preview.value("kind").toString() == "settings" &&
                  preview.value("lines").toStringList().size() == 5 &&
                  ShareSettingsFromVariant(preview.value("settings").toMap()) == settings,
          "settings preview");
    const QVariantMap bad = ShareTextPreview(ParseShareText("not a code"));
    Check(!bad.value("ok").toBool() && !bad.value("error").toString().isEmpty(), "error preview");

    SearchRequest request("packs", "map.Challenge.Gbx");
    request.validationSeed = 4000000123u;
    Check(app::remote::DecodeRequest(app::remote::EncodeRequest(request), "p", "r").validationSeed ==
                  request.validationSeed,
          "a remote request carries the seed");
    request.validationSeed.reset();
    Check(!app::remote::DecodeRequest(app::remote::EncodeRequest(request), "p", "r").validationSeed,
          "a remote request without a seed");
    request.condition = CompileConditionScript("kmh(car.speed) > 100\nonce 2-4.5: car.y > 10").program;
    const SearchRequest carried = app::remote::DecodeRequest(app::remote::EncodeRequest(request), "p", "r");
    Check(carried.condition && carried.condition->cuda.instructions.size() == request.condition->cuda.instructions.size() &&
                  carried.condition->cuda.windows.size() == 1u && carried.condition->cuda.windows[0].once &&
                  carried.condition->cuda.windows[0].fromMs == 2000 && carried.condition->cuda.windows[0].toMs == 4500 &&
                  carried.condition->cuda.windows[0].instructions.size() ==
                          request.condition->cuda.windows[0].instructions.size(),
          "a remote request carries the conditions' once/always rules");

    if (failures != 0) return 1;
    std::printf("share variant tests passed\n");
    return 0;
}
