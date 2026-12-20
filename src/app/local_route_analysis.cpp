#include "app/local_route_analysis.h"
#include "viewer/race_viewer_controller.h"

#include <algorithm>
#include <cmath>

namespace forevertas::app {
namespace {
QString Lead(qint64 ms) {
    if (!ms) return QStringLiteral("level");
    return QStringLiteral("%1 ms %2").arg(std::abs(ms)).arg(ms > 0 ? QStringLiteral("ahead") : QStringLiteral("behind"));
}

QString Metres(double value) {
    return QStringLiteral("%1 m").arg(value, 0, 'f', 1);
}
}  // namespace

std::optional<LocalRouteProfile> ObserveLocalRoute(const std::vector<viewer::RaceViewerFrame> &frames) {
    // Stay on the window thread only for bounded, in-memory reads. The
    // counter can reset between laps. Do not mix clocks from different laps.
    if (frames.size() < 2 || frames.size() > 360001) return {};
    const auto &start = frames.front();
    if (start.timeMs != 0 || start.checkpointsCollected || start.completedLaps ||
        start.raceCompleted || start.totalLaps != 1) return {};
    LocalRouteProfile result;
    result.checkpointsTotal = start.checkpointsTotal;
    result.lowY = result.highY = start.position.y();
    if (!std::isfinite(start.position.lengthSquared())) return {};
    for (std::size_t i = 1; i < frames.size(); ++i) {
        const auto &prev = frames[i - 1];
        const auto &frame = frames[i];
        if (frame.timeMs != prev.timeMs + 10 || frame.totalLaps != 1 ||
            frame.checkpointsTotal != result.checkpointsTotal ||
            frame.checkpointsCollected < prev.checkpointsCollected ||
            frame.checkpointsCollected > result.checkpointsTotal ||
            frame.checkpointsCollected - prev.checkpointsCollected > 1 ||
            (!frame.raceCompleted && frame.completedLaps != 0)) return {};
        const double step = (frame.position - prev.position).length();
        if (!std::isfinite(step)) return {};
        result.lowY = std::min(result.lowY, double(frame.position.y()));
        result.highY = std::max(result.highY, double(frame.position.y()));
        const bool pickup = frame.checkpointsCollected > prev.checkpointsCollected;
        if (frame.raceCompleted) {
            // A finish clock can fall between simulation ticks. The car's
            // distance to that clock is an interpolation, not a road metric.
            if (pickup || frame.checkpointsCollected != result.checkpointsTotal) return {};
            const qint64 clock = frame.finishTimeMs ? qint64(*frame.finishTimeMs) : frame.timeMs;
            if (clock < prev.timeMs || clock > frame.timeMs) return {};
            result.travelledM += step * double(clock - prev.timeMs) / 10.0;
            result.points.push_back({clock, result.travelledM, true, !frame.finishTimeMs.has_value()});
            result.finished = true;
            return result;
        }
        result.travelledM += step;
        if (pickup) result.points.push_back({frame.timeMs, result.travelledM, false, true});
    }
    return result;
}

LocalRouteReading DescribeLocalRoute(const LocalRouteProfile &path, int checkpointTriggers, int finishTriggers) {
    QVariantList marks;
    QStringList names;
    int ordinal = 0;
    for (const auto &point : path.points) {
        const auto name = point.finish ? QStringLiteral("Finish") : QStringLiteral("Pickup %1").arg(++ordinal);
        marks << QVariantMap{{"name",name},{"time_ms",point.timeMs},{"travelled_m",point.travelledM},
                             {"sampled",point.sampledClock}};
        names << QStringLiteral("%1 at %2").arg(name, Metres(point.travelledM));
    }
    const auto brief = QStringLiteral("%1 of %2 pickups · %3 %4")
            .arg(ordinal).arg(path.checkpointsTotal).arg(Metres(path.travelledM),
                path.finished ? QStringLiteral("to finish") : QStringLiteral("so far"));
    const auto text = QStringLiteral("%1. Shown path, not road length. Elevation %2 to %3. "
                                     "Map triggers: %4 checkpoint, %5 finish.")
            .arg(brief, Metres(path.lowY), Metres(path.highY)).arg(checkpointTriggers).arg(finishTriggers);
    return {names.isEmpty() ? text : text + QStringLiteral("\n") + names.join(QStringLiteral(" · ")), brief,
            {{"points",marks},{"travelled_m",path.travelledM},{"finished",path.finished},
             {"checkpoints",path.checkpointsTotal},{"low_y",path.lowY},{"high_y",path.highY},
             {"checkpoint_triggers",checkpointTriggers},{"finish_triggers",finishTriggers}}};
}

std::optional<LocalRouteReading> CompareLocalRoutes(const LocalRouteProfile &shown,
                                                    const LocalRouteProfile &comparison) {
    if (shown.checkpointsTotal != comparison.checkpointsTotal) return {};
    const auto n = std::min(shown.points.size(), comparison.points.size());
    if (!n) return {};
    QVariantList marks;
    QStringList names;
    qint64 previous = 0;
    QString brief;
    for (std::size_t i = 0; i < n; ++i) {
        const auto &a = shown.points[i], &b = comparison.points[i];
        if (a.finish != b.finish) return {};
        const bool sampled = a.sampledClock || b.sampledClock;
        // Never mix a recorded finish with a sampled one.
        if (a.finish && a.sampledClock != b.sampledClock) break;
        const qint64 lead = b.timeMs - a.timeMs;
        const auto name = a.finish ? QStringLiteral("Finish") : QStringLiteral("Pickup %1").arg(i + 1);
        marks << QVariantMap{{"name",name},{"shown_ms",a.timeMs},{"comparison_ms",b.timeMs},
                             {"lead_ms",lead},{"gain_ms",lead-previous},{"sampled",sampled},
                             {"path_difference_m",a.travelledM-b.travelledM}};
        previous = lead;
        brief = QStringLiteral("%1: %2").arg(name, Lead(lead));
        const auto length = a.travelledM - b.travelledM;
        names << QStringLiteral("%1 · %2%3 vs car%4")
                     .arg(brief, length > 0 ? QStringLiteral("+") : QString(), Metres(length),
                          sampled ? QStringLiteral(" (10 ms ticks)") : QString());
    }
    if (marks.isEmpty()) return {};
    return LocalRouteReading{
        QStringLiteral("Shown run vs Comparison · pickup order, not physical gate IDs.\n") + names.join(u'\n'),
        brief, {{"points",marks},{"count",marks.size()},{"lead_ms",previous},
                {"includes_finish",shown.finished && comparison.finished && marks.size()==qsizetype(shown.points.size())}}};
}
}  // namespace forevertas::app
