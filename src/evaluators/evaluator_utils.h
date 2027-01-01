#ifndef FOREVERTAS_EVALUATORS_EVALUATOR_UTILS_H
#define FOREVERTAS_EVALUATORS_EVALUATOR_UTILS_H
#include "speed_format.h"

#include "searches/option_configuration.h"
#include "searches/option_settings_utils.h"
#include "time_format.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>

#include <forevervalidator/experimental/physics_sandbox.h>

namespace forevertas {

struct EvaluationVector3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

inline std::optional<double> ReadDoubleSetting(
        const OptionSettings &settings,
        const char *key) {
    const auto found = settings.find(key);
    return found == settings.end()
            ? std::nullopt
            : ParseFiniteDouble(found->second);
}

inline std::optional<std::int64_t> ReadTimeSetting(
        const OptionSettings &settings,
        const char *key) {
    const auto found = settings.find(key);
    return found == settings.end()
            ? std::nullopt
            : ParseSignedDecimal(found->second);
}

inline std::optional<EvaluationVector3> ReadVector3Settings(
        const OptionSettings &settings,
        const char *xKey,
        const char *yKey,
        const char *zKey) {
    const auto x = ReadDoubleSetting(settings, xKey);
    const auto y = ReadDoubleSetting(settings, yKey);
    const auto z = ReadDoubleSetting(settings, zKey);
    if (!x || !y || !z) return std::nullopt;
    return EvaluationVector3{*x, *y, *z};
}

inline EvaluationVector3 PositionOf(
        const forevervalidator::experimental::PhysicsSandboxStateView &state) {
    return {state.car.position.x, state.car.position.y, state.car.position.z};
}

inline EvaluationVector3 VelocityOf(
        const forevervalidator::experimental::PhysicsSandboxStateView &state) {
    return {state.car.linearSpeed.x,
            state.car.linearSpeed.y,
            state.car.linearSpeed.z};
}

// For WorseTicks: isWorse(position, velocity) of each tick.
template<class IsWorse>
std::size_t CountWorseTicks(const forevervalidator::experimental::PhysicsSandboxTicks &ticks,
                            std::size_t first, std::size_t last, IsWorse isWorse) {
    forevervalidator::Vector3 position, speed;
    std::size_t index = first;
    while (index < last && ticks.ReadCar(index, position, speed) &&
           isWorse(EvaluationVector3{position.x, position.y, position.z},
                   EvaluationVector3{speed.x, speed.y, speed.z})) {
        ++index;
    }
    return index - first;
}

// For WorseTicks: ticks that keep the car on the same outer side of a box.
inline std::size_t CountTicksBeyondBox(
        const forevervalidator::experimental::PhysicsSandboxTicks &ticks,
        std::size_t first, std::size_t last,
        const EvaluationVector3 &minimum, const EvaluationVector3 &maximum) {
    const auto isBeyond = [](double from, double to, double low, double high) {
        return (from < low && to < low) || (from > high && to > high);
    };
    forevervalidator::Vector3 from, speed;
    if (first == 0u || !ticks.ReadCar(first - 1u, from, speed)) return 0u;
    EvaluationVector3 before{from.x, from.y, from.z};
    return CountWorseTicks(
            ticks, first, last,
            [&](const EvaluationVector3 &position, const EvaluationVector3 &) {
                const bool isOutside =
                        isBeyond(before.x, position.x, minimum.x, maximum.x) ||
                        isBeyond(before.y, position.y, minimum.y, maximum.y) ||
                        isBeyond(before.z, position.z, minimum.z, maximum.z);
                before = position;
                return isOutside;
            });
}

inline double Dot(const EvaluationVector3 &left,
                  const EvaluationVector3 &right) {
    return left.x * right.x + left.y * right.y + left.z * right.z;
}

inline double Length(const EvaluationVector3 &value) {
    return std::sqrt(Dot(value, value));
}

// Speed at a fraction of the tick from previous to current, as an
// interpolated entry time is.
inline double InterpolatedSpeed(
        const forevervalidator::experimental::PhysicsSandboxStateView &previous,
        const forevervalidator::experimental::PhysicsSandboxStateView &current,
        double fraction) {
    const EvaluationVector3 from = VelocityOf(previous);
    const EvaluationVector3 to = VelocityOf(current);
    return Length({from.x + (to.x - from.x) * fraction,
                   from.y + (to.y - from.y) * fraction,
                   from.z + (to.z - from.z) * fraction});
}

inline EvaluationVector3 Difference(const EvaluationVector3 &left,
                                    const EvaluationVector3 &right) {
    return {left.x - right.x, left.y - right.y, left.z - right.z};
}

inline double Distance(const EvaluationVector3 &left,
                       const EvaluationVector3 &right) {
    return Length({left.x - right.x, left.y - right.y, left.z - right.z});
}

inline EvaluationVector3 Normalize(const EvaluationVector3 &value) {
    const double length = Length(value);
    return length <= 1e-12
            ? EvaluationVector3{}
            : EvaluationVector3{value.x / length,
                                value.y / length,
                                value.z / length};
}

inline std::string MetricDescription(const char *name,
                                     double value,
                                     const char *unit,
                                     double timeMs) {
    std::ostringstream stream;
    stream.precision(9);
    stream << name << ": ";
    if (unit != nullptr && std::string(unit) == "m/s") {
        stream << FormatDisplaySpeed(value);
    } else {
        stream << value;
        if (unit != nullptr && *unit != '\0') stream << ' ' << unit;
    }
    stream << " at " << FormatRaceTimeMilliseconds(timeMs);
    return stream.str();
}

inline std::string TimeMetricDescription(const char *name, double timeMs) {
    return std::string(name) + ": " +
            FormatInterpolatedTimeMilliseconds(timeMs);
}

}  // namespace forevertas

#endif
