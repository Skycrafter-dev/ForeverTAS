#include "evaluators/volume_entry_evaluator.h"

#include "evaluators/box_axes.h"
#include "evaluators/evaluator_utils.h"
#include "searches/option_settings_utils.h"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace forevertas {
namespace {

// A turned box is straight in its own axes, from its center: the car's place
// goes there (PlaceIn). One that isn't turned stays in the map's.
struct Box {
    EvaluationVector3 minimum;
    EvaluationVector3 maximum;
    bool turned = false;
    EvaluationVector3 center{};
    BoxAxes axes{};
};

EvaluationVector3 PlaceIn(const Box &box, const EvaluationVector3 &point) {
    if (!box.turned) return point;
    const double x = point.x - box.center.x;
    const double y = point.y - box.center.y;
    const double z = point.z - box.center.z;
    return {AlongAxis(box.axes[0], x, y, z),
            AlongAxis(box.axes[1], x, y, z),
            AlongAxis(box.axes[2], x, y, z)};
}

// The map's box around a turned one (a little larger: its edges are rounded); one that isn't turned is its own.
Box OuterBox(const Box &box) {
    if (!box.turned) return box;
    const auto edge = [&](std::size_t axis, double center) {
        const double reach = std::abs(box.axes[0][axis]) * box.maximum.x + std::abs(box.axes[1][axis]) * box.maximum.y +
                             std::abs(box.axes[2][axis]) * box.maximum.z;
        return reach + (reach + std::abs(center)) * 1e-9;
    };
    const EvaluationVector3 reach{edge(0u, box.center.x), edge(1u, box.center.y), edge(2u, box.center.z)};
    return Box{{box.center.x - reach.x, box.center.y - reach.y, box.center.z - reach.z},
               {box.center.x + reach.x, box.center.y + reach.y, box.center.z + reach.z}};
}

bool Contains(const Box &box, const EvaluationVector3 &point) {
    return point.x >= box.minimum.x && point.x <= box.maximum.x &&
           point.y >= box.minimum.y && point.y <= box.maximum.y &&
           point.z >= box.minimum.z && point.z <= box.maximum.z;
}

std::optional<double> SegmentEntryFraction(const Box &box,
                                           const EvaluationVector3 &from,
                                           const EvaluationVector3 &to) {
    const std::array<double, 3> a{from.x, from.y, from.z};
    const std::array<double, 3> b{to.x, to.y, to.z};
    const std::array<double, 3> minimum{
            box.minimum.x, box.minimum.y, box.minimum.z};
    const std::array<double, 3> maximum{
            box.maximum.x, box.maximum.y, box.maximum.z};
    for (std::size_t axis = 0u; axis < 3u; ++axis) {
        if (std::max(a[axis], b[axis]) < minimum[axis] ||
            std::min(a[axis], b[axis]) > maximum[axis]) {
            return std::nullopt;
        }
    }

    double enter = 0.0;
    double leave = 1.0;
    for (std::size_t axis = 0u; axis < 3u; ++axis) {
        const double delta = b[axis] - a[axis];
        if (std::abs(delta) <= 1e-12) {
            if (a[axis] < minimum[axis] || a[axis] > maximum[axis]) {
                return std::nullopt;
            }
            continue;
        }
        double near = (minimum[axis] - a[axis]) / delta;
        double far = (maximum[axis] - a[axis]) / delta;
        if (near > far) std::swap(near, far);
        enter = std::max(enter, near);
        leave = std::min(leave, far);
        if (enter > leave) return std::nullopt;
    }
    return enter >= 0.0 && enter <= 1.0
            ? std::optional<double>(enter)
            : std::nullopt;
}

class VolumeEntrySession final : public IterationEvaluationSession {
public:
    std::unique_ptr<IterationEvaluationSession> Clone() const override {
        return std::make_unique<VolumeEntrySession>(*this);
    }

    VolumeEntrySession(Box box, bool entrySpeed)
        : box_(box), entrySpeed_(entrySpeed), outer_(OuterBox(box)) {}
    bool IsComplete() const override { return reported_; }

    std::optional<EvaluationSample> Observe(
            const std::optional<
                    forevervalidator::experimental::PhysicsSandboxStateView>
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current) override {
        if (reported_) return std::nullopt;
        const EvaluationVector3 currentPosition =
                PlaceIn(box_, PositionOf(current));
        if (!previous) {
            // Entry speed needs the car seen entering: one already inside
            // when the window starts (a restored state) has not entered.
            if (entrySpeed_ || !Contains(box_, currentPosition)) {
                return std::nullopt;
            }
            reported_ = true;
            const double time = static_cast<double>(current.timeMs);
            return EvaluationSample{
                    time,
                    time,
                    TimeMetricDescription("Volume entry time", time)};
        }

        const EvaluationVector3 previousPosition =
                PlaceIn(box_, PositionOf(*previous));
        if (Contains(box_, previousPosition)) return std::nullopt;
        const auto fraction = SegmentEntryFraction(
                box_, previousPosition, currentPosition);
        if (!fraction) return std::nullopt;
        reported_ = true;
        const double time = static_cast<double>(previous->timeMs) +
                *fraction * static_cast<double>(
                        current.timeMs - previous->timeMs);
        if (entrySpeed_) {
            const double speed =
                    InterpolatedSpeed(*previous, current, *fraction);
            return EvaluationSample{
                    speed, time,
                    MetricDescription("Volume entry speed", speed, "m/s",
                                      time)};
        }
        return EvaluationSample{
                time,
                time,
                TimeMetricDescription("Volume entry time", time)};
    }

    // The car on the same outer side of the box, or of the one around a turned box, before and after a tick.
    std::size_t WorseTicks(const forevervalidator::experimental::PhysicsSandboxTicks &ticks,
                           std::size_t first, std::size_t last,
                           const EvaluationSample &) const override {
        return CountTicksBeyondBox(ticks, first, last, outer_.minimum, outer_.maximum);
    }

private:
    Box box_;
    bool entrySpeed_ = false;
    Box outer_;
    bool reported_ = false;
};

class VolumeEntryEvaluator final : public IterationEvaluator {
public:
    VolumeEntryEvaluator(Box box, bool entrySpeed)
        : box_(box), entrySpeed_(entrySpeed) {}

    EvaluationPlan Plan(std::int64_t simulationHorizonMs,
                        std::int64_t earliestMutationTimeMs,
                        std::uint32_t tickDurationMs) const override {
        static_cast<void>(tickDurationMs);
        return {earliestMutationTimeMs, simulationHorizonMs};
    }

    bool ReadsDriveOnly() const override { return true; }

    std::unique_ptr<IterationEvaluationSession> CreateSession()
            const override {
        return std::make_unique<VolumeEntrySession>(box_, entrySpeed_);
    }

    bool IsBetter(const EvaluationSample &iteration,
                  const EvaluationSample &incumbent) const override {
        return entrySpeed_ ? iteration.score > incumbent.score
                           : iteration.score < incumbent.score;
    }

    // Entry times: later attempts lose. Entry speeds: any entry may win.
    std::optional<double> LatestImprovingTimeMs(
            const EvaluationSample &incumbent) const override {
        if (entrySpeed_) return std::nullopt;
        return incumbent.timeMs;
    }

private:
    Box box_;
    bool entrySpeed_ = false;
};

std::optional<Box> ParseBox(const OptionSettings &settings) {
    const auto center = ReadVector3Settings(
            settings, "centerX", "centerY", "centerZ");
    const auto size = ReadVector3Settings(
            settings, "sizeX", "sizeY", "sizeZ");
    const auto angles = ReadBoxAngles(settings);
    if (!center || !size || !angles || size->x <= 0.0 || size->y <= 0.0 ||
        size->z <= 0.0) {
        return std::nullopt;
    }
    const EvaluationVector3 half{size->x * 0.5,
                                 size->y * 0.5,
                                 size->z * 0.5};
    if (angles->turned()) {
        return Box{{-half.x, -half.y, -half.z},
                   half,
                   true,
                   *center,
                   BoxAxesFromDegrees(angles->yaw, angles->pitch, angles->roll)};
    }
    return Box{{center->x - half.x,
                center->y - half.y,
                center->z - half.z},
               {center->x + half.x,
                center->y + half.y,
                center->z + half.z}};
}

}  // namespace

OptionSettings DefaultVolumeEntryOptionSettings() {
    return {{"centerX", "0"},
            {"centerY", "0"},
            {"centerZ", "0"},
            {"sizeX", "10"},
            {"sizeY", "10"},
            {"sizeZ", "10"},
            {"yawDegrees", "0"},
            {"pitchDegrees", "0"},
            {"rollDegrees", "0"},
            {"measure", "time"}};
}

std::optional<BoxAngles> ReadBoxAngles(const OptionSettings &settings) {
    BoxAngles angles;
    for (const auto &[key, angle] : {std::pair{"yawDegrees", &angles.yaw},
                                     std::pair{"pitchDegrees", &angles.pitch},
                                     std::pair{"rollDegrees", &angles.roll}}) {
        if (settings.find(key) == settings.end()) continue;
        const auto value = ReadDoubleSetting(settings, key);
        if (!value) return std::nullopt;
        *angle = *value;
    }
    return angles;
}

std::optional<std::string> ValidateVolumeEntryOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    static_cast<void>(tickDurationMs);
    OptionSettings known = DefaultVolumeEntryOptionSettings();
    for (const char *const angle : {"yawDegrees", "pitchDegrees", "rollDegrees"}) {
        if (settings.find(angle) == settings.end()) known.erase(angle);
    }
    if (const auto error = ValidateOptionSettingKeys(settings, known)) {
        return error;
    }
    if (!ReadBoxAngles(settings)) return "the box's angles must be numbers, in degrees";
    if (!ParseBox(settings)) {
        return "the box needs a center and sizes above 0";
    }
    if (const std::string &measure = settings.at("measure");
        measure != "time" && measure != "speed") {
        return "choose time or speed to measure";
    }
    return std::nullopt;
}

std::unique_ptr<IterationEvaluator> CreateVolumeEntryEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error =
                ValidateVolumeEntryOptionSettings(settings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return std::make_unique<VolumeEntryEvaluator>(
            *ParseBox(settings), settings.at("measure") == "speed");
}

}  // namespace forevertas
