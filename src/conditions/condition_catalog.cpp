#include "conditions/condition_catalog.h"

#include <array>
#include <utility>

namespace forevertas {
using Value = forevervalidator::experimental::PhysicsSandboxCudaConditionValue;

const std::vector<ConditionSymbol> &ConditionSymbols() {
    static const auto symbols = []() {
        std::vector<ConditionSymbol> result;
        const auto add = [&](std::string name, std::vector<std::string> aliases,
                             std::string type, std::string units, std::string description,
                             Value value, int component = 0, bool conditionsOnly = false) {
            result.push_back({std::move(name), std::move(aliases), std::move(type),
                              std::move(units), std::move(description), value, component, conditionsOnly});
        };
        const auto telemetry = [&](std::string name, std::string type, std::string units,
                                   std::string description, int component = 0) {
            ConditionSymbol symbol{std::move(name), {}, std::move(type), std::move(units),
                                   std::move(description), Value::Speed, component};
            symbol.telemetryOnly = true;
            result.push_back(std::move(symbol));
        };
        for (bool previous : {false, true}) {
            const std::string p = previous ? "car.prev." : "car.";
            const std::string at = previous ? "Previous tick: " : "Current tick: ";
            const Value position = previous ? Value::PreviousPosition : Value::Position;
            const Value velocity = previous ? Value::PreviousVelocity : Value::Velocity;
            const Value local = previous ? Value::PreviousLocalVelocity : Value::LocalVelocity;
            const Value angular = previous ? Value::PreviousAngularVelocity : Value::AngularVelocity;
            add(p + "position", {p + "pos"}, "vector", "m", at + "world position", position);
            add(p + "velocity", {p + "vel"}, "vector", "m/s", at + "world velocity", velocity);
            add(p + "localvelocity", {p + "localvel"}, "vector", "m/s", at + "car-local velocity", local);
            const std::array<std::string, 3> axes{"x", "y", "z"};
            const std::array<std::string, 3> angles{"pitch", "yaw", "roll"};
            for (std::size_t i = 0; i < axes.size(); ++i) {
                const int component = static_cast<int>(i + 1);
                add(p + "position." + axes[i], {p + axes[i]}, "scalar", "m", at + "world position component", position, component);
                add(p + "velocity." + axes[i], {p + "vel." + axes[i]}, "scalar", "m/s", at + "world velocity component", velocity, component);
                add(p + "localvelocity." + axes[i], {p + "localvel." + axes[i]}, "scalar", "m/s", at + "car-local velocity component", local, component);
                add(p + "velocity." + angles[i], {p + "vel." + angles[i]}, "scalar", "rad/s", at + "world angular velocity component", angular, component);
            }
            add(p + "speed", {}, "scalar", "m/s", at + "world velocity magnitude", previous ? Value::PreviousSpeed : Value::Speed);
            add(p + "localspeed", {}, "scalar", "m/s", at + "car-local velocity magnitude", previous ? Value::PreviousLocalSpeed : Value::LocalSpeed);
            add(p + "yaw", {p + "rotation.yaw"}, "scalar", "rad", at + "yaw angle, -180 to 180 degrees", previous ? Value::PreviousYaw : Value::Yaw);
            add(p + "pitch", {p + "rotation.pitch"}, "scalar", "rad", at + "pitch angle, -180 to 180 degrees: past vertical it goes on", previous ? Value::PreviousPitch : Value::Pitch);
            add(p + "roll", {p + "rotation.roll"}, "scalar", "rad", at + "roll angle, -90 to 90 degrees; upside down, the pitch is past 90 or -90", previous ? Value::PreviousRoll : Value::Roll);
        }
        add("car.freewheel", {}, "boolean", "0 or 1", "Free-wheeling flag", Value::FreeWheeling);
        add("car.lateralcontact", {}, "boolean", "0 or 1", "Lateral-contact flag", Value::LateralContact);
        add("car.sliding", {"car.is_sliding", "car.is"}, "boolean", "0 or 1", "Car sliding flag", Value::Sliding);
        add("car.gear", {}, "integer", "gear index", "Current gear", Value::Gear);
        add("car.rpm", {}, "scalar", "native engine value", "Engine RPM telemetry", Value::Rpm);
        add("car.turning_rate", {"car.tr"}, "scalar", "native engine value", "Turning-rate telemetry", Value::TurningRate);
        add("car.turbo_type", {"car.tt"}, "integer", "engine enum",
            "Boost: 0 none, 1 a booster, 2 a roulette booster (its strength drawn at contact); 0 again when the boost ends",
            Value::TurboType);
        add("car.turbo_boost_factor", {"car.tbf"}, "scalar", "factor",
            "The boost's multiplier: the booster's strength, or the roulette's draw; it keeps its last value once the boost ends, so read it while car.turbo_type is not 0",
            Value::TurboBoostFactor);
        add("car.burnout", {}, "boolean", "0 or 1", "Burnout flag: spinning, donut or fading out", Value::Burnout);
        add("car.burnout_phase", {}, "integer", "0..3", "Burnout phase: 0 none, 1 spinning, 2 donut, 3 fading out", Value::BurnoutPhase);
        add("car.cps", {}, "integer", "checkpoints", "Checkpoints taken, over all laps; every pass of the lap line and the finish counts as one (with 2 checkpoints a lap, 3 is the first lap or the finish)", Value::CheckpointCount);
        add("car.completed_laps", {"car.laps"}, "integer", "laps", "Completed laps, the finish included", Value::CompletedLaps);
        add("input.steer", {}, "scalar", "-65536..65536", "The tick's steering as the car takes it, in script units (left negative)", Value::InputSteer);
        add("input.accelerate", {}, "scalar", "0..1", "The tick's acceleration as the car takes it", Value::InputAccelerate);
        add("input.brake", {}, "scalar", "0..1", "The tick's braking as the car takes it", Value::InputBrake);
        add("race.time", {}, "scalar", "s", "Race time of the tick (0.01 is the first tick)", Value::RaceTime);
        add("map.cps", {}, "integer", "checkpoints", "Checkpoints in one lap of the map, not counting the finish", Value::MapCheckpoints);
        add("map.laps", {}, "integer", "laps", "Laps the race needs to finish", Value::MapLaps);
        add("iterations", {}, "integer", "attempts", "Search iteration counter", Value::Iterations, 0, true);
        add("last_improvement.time", {}, "scalar", "wall-clock s", "Search clock at last improvement; use time_since for elapsed time", Value::LastImprovementTime, 0, true);
        add("last_restart.time", {}, "scalar", "wall-clock s", "Search clock at last restart; not simulation time", Value::LastRestartTime, 0, true);
        const std::array<std::string, 4> wheels{"frontleft", "frontright", "backleft", "backright"};
        for (std::size_t i = 0; i < wheels.size(); ++i) {
            const auto offset = static_cast<unsigned int>(i);
            const std::string p = "car.wheels." + wheels[i];
            add(p + ".groundcontact", {}, "boolean", "0 or 1", "Wheel ground contact", static_cast<Value>(static_cast<unsigned int>(Value::WheelGroundContact0) + offset));
            add(p + ".is_sliding", {p + ".is"}, "boolean", "0 or 1", "Wheel sliding flag", static_cast<Value>(static_cast<unsigned int>(Value::WheelSliding0) + offset));
            add(p + ".surface", {}, "integer", "surface", "The surface the wheel touches, one of the surface. names; 65535 without contact", static_cast<Value>(static_cast<unsigned int>(Value::WheelSurface0) + offset));
            add(p + ".geometry", {}, "geometry", "m", "Wheel collision shape: distance(" + p + ".geometry, (x, y, z)) measures to its surface (below 0 inside)", static_cast<Value>(static_cast<unsigned int>(Value::WheelShape0) + offset));
        }
        // car.prev. for the car's and wheels' other values (the body's are above)
        const std::size_t current = result.size();
        for (std::size_t i = 0; i < current; ++i) {
            ConditionSymbol symbol = result[i];
            if (symbol.name.rfind("car.", 0) != 0 || symbol.name.rfind("car.prev.", 0) == 0 ||
                symbol.type == "vector" || symbol.type == "geometry" ||
                symbol.value < Value::FreeWheeling)
                continue;
            symbol.name = "car.prev." + symbol.name.substr(4);
            for (std::string &alias : symbol.aliases) alias = "car.prev." + alias.substr(4);
            symbol.description = "Previous tick: " + symbol.description;
            symbol.previous = true;
            result.push_back(std::move(symbol));
        }
        // A body's signed spin, not the world XYZ components above. The
        // previous tick uses its own orientation as well as its own spin.
        for (const bool prev : {false, true}) {
            const std::string p = prev ? "car.prev.velocity.local" : "car.velocity.local";
            const std::string at = prev ? "Previous tick: " : "Current tick: ";
            const Value source = prev ? Value::PreviousBodyAngularVelocity : Value::BodyAngularVelocity;
            const std::array<std::string, 3> names{"pitch", "yaw", "roll"};
            for (std::size_t i = 0; i < names.size(); ++i)
                add(p + names[i], {}, "scalar", "rad/s", at + "signed spin about car-local " +
                    std::string(1, "XYZ"[i]) + " axis", source, static_cast<int>(i + 1));
        }
        // Reuse every current scalar/vector car field and its aliases. The
        // previous tick and live collision geometry aren't car values in
        // the saved scoring snapshot.
        const auto carFields = result.size();
        for (std::size_t i = 0; i < carFields; ++i) {
            ConditionSymbol symbol = result[i];
            if (symbol.name.rfind("car.", 0) != 0 || symbol.name.rfind("car.prev.", 0) == 0 ||
                symbol.previous || symbol.type == "geometry") continue;
            symbol.name.replace(0, 4, "last_improvement.");
            for (auto &alias : symbol.aliases) alias.replace(0, 4, "last_improvement.");
            const std::string prefix = "Current tick: ";
            if (symbol.description.rfind(prefix, 0) == 0) symbol.description.erase(0, prefix.size());
            symbol.description = "Last accepted score (base score first): " + symbol.description;
            symbol.conditionsOnly = true;
            symbol.lastImprovement = true;
            result.push_back(std::move(symbol));
        }
        // (the engine's EPlugSurfaceMaterialId, in its order)
        const std::array<std::pair<const char *, const char *>, 31> surfaces{{
            {"concrete", "Concrete"}, {"pavement", "Pavement"}, {"grass", "Grass"}, {"ice", "Ice"},
            {"metal", "Metal"}, {"sand", "Sand"}, {"dirt", "Dirt"}, {"turbo", "Turbo"},
            {"dirt_road", "Dirt road"}, {"rubber", "Rubber"}, {"sliding_rubber", "Sliding rubber"}, {"test", "Test"},
            {"rock", "Rock"}, {"water", "Water"}, {"wood", "Wood"}, {"danger", "Danger"},
            {"asphalt", "Asphalt"}, {"wet_dirt_road", "Wet dirt road"}, {"wet_asphalt", "Wet asphalt"}, {"wet_pavement", "Wet pavement"},
            {"wet_grass", "Wet grass"}, {"snow", "Snow"}, {"resonant_metal", "Resonant metal"}, {"golf_ball", "Golf ball"},
            {"golf_wall", "Golf wall"}, {"golf_ground", "Golf ground"}, {"turbo2", "Turbo 2"}, {"bumper", "Bumper"},
            {"not_collidable", "Not collidable"}, {"free_wheeling", "Free wheeling"}, {"turbo_roulette", "Turbo roulette"}}};
        for (std::size_t i = 0; i < surfaces.size(); ++i) {
            add(std::string("surface.") + surfaces[i].first, {}, "integer", "surface",
                std::string(surfaces[i].second) + ", the number " + std::to_string(i) + ": car.wheels.frontleft.surface = surface." + surfaces[i].first,
                Value::Speed);
            result.back().constant = static_cast<double>(i);
        }
        telemetry("camera.position", "vector", "m", "The race view's camera position");
        const std::array<std::string, 3> cameraAxes{"x", "y", "z"};
        for (std::size_t i = 0; i < cameraAxes.size(); ++i)
            telemetry("camera." + cameraAxes[i], "scalar", "m", "The race view's camera position component", static_cast<int>(i + 1));
        add("race.stunts", {"car.points"}, "integer", "points",
            "The current total after this tick (Stunts maps)", Value::Speed);
        result.back().stuntPoints = true;
        telemetry("target.score", "scalar", "the target's unit", "The target's score of the shown run, as the target ranks it");
        telemetry("target.deadline", "scalar", "s", "The Stunts target's deadline");
        telemetry("run.name", "text", "", "The shown run's name");
        telemetry("target.name", "text", "", "The target's name");
        telemetry("target.summary", "text", "", "The target's result for the shown run");
        telemetry("target.now", "text", "", "How the target scores the shown run at this time");
        telemetry("target.readout", "text", "", "Target name, result and the score now, one per line");
        telemetry("conditions.acceptance", "text", "", "Whether the Conditions hold at this time, in colour");
        return result;
    }();
    return symbols;
}

const std::vector<ConditionFunction> &ConditionFunctions() {
    static const std::vector<ConditionFunction> functions{
        {"kmh", {}, "scalar", "km/h", "Convert m/s to km/h", "kmh(car.speed)"},
        {"deg", {}, "scalar", "degrees", "Convert radians to degrees", "deg(car.yaw)"},
        {"distance", {}, "scalar", "input vector units", "Euclidean distance between two vectors, from a point to one of the map's triggers in metres (see Triggers), or from a wheel's collision shape to a point (below 0 inside it)", "distance(car.position, (0,0,0))"},
        {"inside", {}, "boolean", "holds or not", "The car's position is in that box or shape of the map (see Triggers)", "inside(box1)", false, false, true},
        {"abs", {}, "scalar", "its argument's", "Absolute value", "abs(car.vel.x)"},
        {"sqrt", {}, "scalar", "", "Square root (a negative gives no value)", "sqrt(car.vel.x * car.vel.x + car.vel.z * car.vel.z)"},
        {"round", {}, "scalar", "its argument's", "Nearest whole number, halves away from zero", "round(kmh(car.speed))"},
        {"min", {}, "scalar", "its arguments'", "The smaller of two values", "min(car.y, 100)"},
        {"max", {}, "scalar", "its arguments'", "The larger of two values", "max(car.y, 100)"},
        {"ticks_at_least", {}, "scalar", "0 or 1", "Whether a condition held on at least that many of the last ticks, this one included (see The latest ticks); alone on a line it is a condition", "ticks_at_least(7, 8, car.y > 10)", false, false, false, true},
        {"ticks_ago", {}, "scalar", "its value's", "A value that many ticks ago, 0 to 31 (see The latest ticks)", "ticks_ago(10, car.speed)", false, false, false, true},
        {"sum_ticks", {}, "scalar", "its value's", "The sum of a value over the last ticks, this one included, 1 to 32 (see The latest ticks)", "sum_ticks(8, car.velocity.localpitch)", false, false, false, true},
        {"max_ticks", {}, "scalar", "its value's", "The largest of a value over the last ticks, this one included, 1 to 32 (see The latest ticks)", "max_ticks(20, car.y)", false, false, false, true},
        {"first", {}, "scalar", "0 or 1", "1 on the first tick of the target's time window where a condition holds, 0 on every other tick (see First entry into a box or shape)", "first(kmh(car.speed) > 300)", false, false, false, true, true},
        {"entry_time", {}, "scalar", "s", "The race time at which the car's position enters a box or shape of the map, worked out within the tick; 0 on a tick where it doesn't (see First entry into a box or shape)", "entry_time(box1)", false, false, false, true, true},
        {"entry_speed", {}, "scalar", "m/s", "The car's speed as its position enters a box or shape of the map, worked out within the tick; 0 on a tick where it doesn't (see First entry into a box or shape)", "entry_speed(box1)", false, false, false, true, true},
        {"time_since", {}, "scalar", "wall-clock s", "Elapsed search time since a search timestamp; not simulation time", "time_since(last_improvement.time)", true},
        {"variable", {"var"}, "vector", "m", "Active point-target position; unavailable for other targets", "variable(\"bf_target_point\")", true, true}
    };
    return functions;
}

}  // namespace forevertas
