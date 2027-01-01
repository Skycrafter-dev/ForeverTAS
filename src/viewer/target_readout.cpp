#include "viewer/target_readout.h"

#include "app/app_preferences.h"
#include "app/unit_display.h"
#include "viewer/race_viewer_controller.h"

#include <QPointF>
#include <QVariantList>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace forevertas::viewer {
namespace {

const double kNaN = std::numeric_limits<double>::quiet_NaN();

// A setting as the target's text reads (missing: NaN; empty: 0).
double Number(const QVariantMap &map, const QString &key) {
    if (!map.contains(key)) return kNaN;
    const QVariant value = map.value(key);
    if (value.typeId() == QMetaType::Double || value.typeId() == QMetaType::Int ||
        value.typeId() == QMetaType::LongLong || value.typeId() == QMetaType::Float) {
        return value.toDouble();
    }
    const QString text = value.toString().trimmed();
    if (text.isEmpty()) return 0.0;
    bool ok = false;
    const double number = text.toDouble(&ok);
    return ok ? number : kNaN;
}

QString Text(const QVariantMap &map, const QString &key, const QString &fallback = {}) {
    return map.contains(key) ? map.value(key).toString() : fallback;
}

QString Fixed(double value, int decimals) { return QString::number(value, 'f', decimals); }

QString Time(double milliseconds) { return app::DurationDisplay::Instance().text(milliseconds); }

QString Speed(double metersPerSecond) { return app::AppPreferences::Instance().formatSpeed(metersPerSecond); }

float Dot(const QVector3D &a, const QVector3D &b) { return QVector3D::dotProduct(a, b); }

double Distance(const QVector3D &a, const QVector3D &b) {
    return std::hypot(static_cast<double>(a.x() - b.x()), static_cast<double>(a.y() - b.y()),
                      static_cast<double>(a.z() - b.z()));
}

QVector3D FixedDirection(const QVariantMap &settings) {
    const double x = Number(settings, QStringLiteral("directionX"));
    const double y = Number(settings, QStringLiteral("directionY"));
    const double z = Number(settings, QStringLiteral("directionZ"));
    const double length = std::hypot(x, y, z);
    return length > 0.0 ? QVector3D(static_cast<float>(x / length), static_cast<float>(y / length),
                                    static_cast<float>(z / length))
                        : QVector3D(1.0f, 0.0f, 0.0f);
}

struct PoseError {
    double score = 0.0;
    double position = 0.0;
    double rotation = 0.0;
};

// As pose_target_evaluator.cpp scores it: distance and angle, each axis
// weighted.
PoseError PoseErrorOf(const QVariantMap &settings, const QVariantMap &pose, const QVector3D &position,
                      const QQuaternion &rotation) {
    const auto weight = [&](const char *key) {
        const double value = Number(settings, QString::fromLatin1(key));
        return std::isfinite(value) ? value / 100.0 : 1.0;
    };
    const QVector3D target = pose.value(QStringLiteral("position")).value<QVector3D>();
    const QQuaternion t = pose.value(QStringLiteral("rotation")).value<QQuaternion>();
    const double dx = position.x() - target.x();
    const double dy = position.y() - target.y();
    const double dz = position.z() - target.z();
    PoseError error;
    error.position = std::sqrt(weight("weightX") * dx * dx + weight("weightY") * dy * dy + weight("weightZ") * dz * dz);
    // conjugate(target) * car, as a rotation vector in the target's axes
    const double ax = -t.x(), ay = -t.y(), az = -t.z(), aw = t.scalar();
    const QQuaternion &c = rotation;
    double x = aw * c.x() + ax * c.scalar() + ay * c.z() - az * c.y();
    double y = aw * c.y() - ax * c.z() + ay * c.scalar() + az * c.x();
    double z = aw * c.z() + ax * c.y() - ay * c.x() + az * c.scalar();
    const double w = aw * c.scalar() - ax * c.x() - ay * c.y() - az * c.z();
    if (w < 0.0) {
        x = -x;
        y = -y;
        z = -z;
    }
    const double sine = std::hypot(x, y, z);
    const double angle = sine > 1e-12 ? 2.0 * std::atan2(sine, std::abs(w)) : 0.0;
    const double scale = sine > 1e-12 ? angle / sine : 0.0;
    error.rotation = std::sqrt(weight("weightPitch") * (x * scale) * (x * scale) +
                               weight("weightYaw") * (y * scale) * (y * scale) +
                               weight("weightRoll") * (z * scale) * (z * scale));
    const double balance = Number(settings, QStringLiteral("rotationWeightPercent")) / 100.0;
    error.score = (1.0 - balance) * error.position + balance * error.rotation;
    return error;
}

// Where along from -> to the car enters a box (0 to 1; -1: it does not).
double CuboidEntry(const QVector3D &from, const QVector3D &to, const QVariantMap &box) {
    if (!box.contains(QStringLiteral("center")) || !box.contains(QStringLiteral("size"))) return -1.0;
    const QVector3D center = box.value(QStringLiteral("center")).value<QVector3D>();
    // a turned box's own axes
    const QQuaternion turn = box.value(QStringLiteral("rotation"), QQuaternion()).value<QQuaternion>().conjugated();
    const bool turned = !turn.isIdentity();
    const QVector3D a = turned ? center + turn.rotatedVector(from - center) : from;
    const QVector3D b = turned ? center + turn.rotatedVector(to - center) : to;
    const QVector3D size = box.value(QStringLiteral("size")).value<QVector3D>();
    double enter = 0.0;
    double leave = 1.0;
    for (int axis = 0; axis < 3; ++axis) {
        const double minimum = center[axis] - size[axis] / 2.0;
        const double maximum = center[axis] + size[axis] / 2.0;
        const double delta = b[axis] - a[axis];
        if (std::abs(delta) <= 1e-12) {
            if (a[axis] < minimum || a[axis] > maximum) return -1.0;
            continue;
        }
        double nearFraction = (minimum - a[axis]) / delta;
        double farFraction = (maximum - a[axis]) / delta;
        if (nearFraction > farFraction) std::swap(nearFraction, farFraction);
        enter = std::max(enter, nearFraction);
        leave = std::min(leave, farFraction);
        if (enter > leave) return -1.0;
    }
    return enter;
}

// A custom volume: a polygon on a plane, extruded `depth` along its normal.
struct CustomVolume {
    bool valid = false;
    QString plane;
    QVector3D origin;
    double depth = 0.0;
    std::vector<QPointF> vertices;

    explicit CustomVolume(const QVariantMap &shape) {
        plane = shape.value(QStringLiteral("plane")).toString();
        origin = shape.value(QStringLiteral("origin")).value<QVector3D>();
        depth = Number(shape, QStringLiteral("depth"));
        for (const QVariant &entry : shape.value(QStringLiteral("vertices")).toList()) {
            const QVariantMap vertex = entry.toMap();
            vertices.emplace_back(Number(vertex, QStringLiteral("u")), Number(vertex, QStringLiteral("v")));
        }
        valid = shape.value(QStringLiteral("valid")).toBool() && vertices.size() >= 3;
    }

    // (u, v) on the plane, n along its normal
    QVector3D project(const QVector3D &position) const {
        const QVector3D p = position - origin;
        if (plane == QStringLiteral("xy")) return {p.x(), p.y(), p.z()};
        if (plane == QStringLiteral("yz")) return {p.y(), p.z(), p.x()};
        return {p.x(), p.z(), p.y()};
    }

    bool polygonContains(double u, double v) const {
        bool inside = false;
        for (std::size_t i = 0, j = vertices.size() - 1; i < vertices.size(); j = i++) {
            const double ax = vertices[j].x(), ay = vertices[j].y();
            const double bx = vertices[i].x(), by = vertices[i].y();
            const double cross = (u - ax) * (by - ay) - (v - ay) * (bx - ax);
            if (std::abs(cross) <= 1e-9 && u >= std::min(ax, bx) - 1e-9 && u <= std::max(ax, bx) + 1e-9 &&
                v >= std::min(ay, by) - 1e-9 && v <= std::max(ay, by) + 1e-9) {
                return true;
            }
            if ((ay > v) != (by > v) && u < (bx - ax) * (v - ay) / (by - ay) + ax) inside = !inside;
        }
        return inside;
    }

    bool contains(const QVector3D &position) const {
        if (!valid) return false;
        const QVector3D point = project(position);
        return point.z() >= 0.0f && point.z() <= depth && polygonContains(point.x(), point.y());
    }

    // Where along a -> b the car enters it (0 to 1; -1: it does not).
    double entry(const QVector3D &a, const QVector3D &b) const {
        if (!valid) return -1.0;
        const QVector3D first = project(a);
        const QVector3D last = project(b);
        std::vector<double> candidates{0.0, 1.0};
        const double dn = last.z() - first.z();
        if (std::abs(dn) > 1e-12) {
            candidates.push_back(-first.z() / dn);
            candidates.push_back((depth - first.z()) / dn);
        }
        const double pu = last.x() - first.x(), pv = last.y() - first.y();
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            const QPointF &from = vertices[i];
            const QPointF &to = vertices[(i + 1) % vertices.size()];
            const double eu = to.x() - from.x(), ev = to.y() - from.y();
            const double denominator = pu * ev - pv * eu;
            if (std::abs(denominator) <= 1e-12) continue;
            const double ou = from.x() - first.x(), ov = from.y() - first.y();
            const double fraction = (ou * ev - ov * eu) / denominator;
            const double edgeFraction = (ou * pv - ov * pu) / denominator;
            if (edgeFraction >= -1e-9 && edgeFraction <= 1.0 + 1e-9) candidates.push_back(fraction);
        }
        std::vector<double> sorted;
        for (const double t : candidates) {
            if (t >= -1e-9 && t <= 1.0 + 1e-9) sorted.push_back(std::clamp(t, 0.0, 1.0));
        }
        std::sort(sorted.begin(), sorted.end());
        const auto at = [&](double fraction) { return a + (b - a) * static_cast<float>(fraction); };
        for (std::size_t i = 0; i < sorted.size(); ++i) {
            if (contains(at(sorted[i])) ||
                (i + 1 < sorted.size() && contains(at((sorted[i] + sorted[i + 1]) / 2.0)))) {
                return sorted[i];
            }
        }
        return -1.0;
    }
};

}  // namespace

TargetReadout::TargetReadout(QObject *parent) : QObject(parent) {}

QObject *TargetReadout::viewer() const { return viewer_; }

void TargetReadout::setViewer(QObject *viewer) {
    auto *const controller = qobject_cast<RaceViewerController *>(viewer);
    if (controller == viewer_) return;
    viewer_ = controller;
    emit viewerChanged();
}

QVector3D TargetReadout::point(const QVariantMap &settings) const {
    return {static_cast<float>(Number(settings, QStringLiteral("x"))),
            static_cast<float>(Number(settings, QStringLiteral("y"))),
            static_cast<float>(Number(settings, QStringLiteral("z")))};
}

QVector3D TargetReadout::direction(const QVariantMap &settings, const QVector3D &from) const {
    if (Text(settings, QStringLiteral("directionMode"), QStringLiteral("fixed")) != QStringLiteral("point")) {
        return FixedDirection(settings);
    }
    const QVector3D toward = point(settings) - from;
    const double length = std::hypot(static_cast<double>(toward.x()), static_cast<double>(toward.y()),
                                     static_cast<double>(toward.z()));
    return length > 1e-9 ? toward / static_cast<float>(length) : QVector3D();
}

QVariantMap TargetReadout::summary(const QVariantMap &request) const {
    const auto result = [](const QString &label, const QVariant &event = {}) {
        return QVariantMap{{QStringLiteral("label"), label}, {QStringLiteral("event"), event}};
    };
    if (viewer_ == nullptr || viewer_->selectedRunFrames().empty()) return result(tr("No run sampled yet"));
    const std::vector<RaceViewerFrame> &frames = viewer_->selectedRunFrames();
    const QString id = request.value(QStringLiteral("targetId")).toString();
    const QVariantMap settings = request.value(QStringLiteral("settings")).toMap();
    const double minimum = Number(settings, QStringLiteral("minTimeMs"));
    const double maximum = request.value(QStringLiteral("evaluationMaximum")).toDouble();
    const auto sampleAt = [&](double time) { return viewer_->selectedRunSampleAt(time); };
    const auto event = [&](const RaceViewerFrame &frame) {
        return QVariant(QVariantMap{{QStringLiteral("timeMs"), static_cast<double>(frame.timeMs)},
                                    {QStringLiteral("position"), frame.position}});
    };
    // the frames in the target's window
    const auto inWindow = [&](auto visit) {
        auto frame = std::lower_bound(frames.begin(), frames.end(), minimum,
                                      [](const RaceViewerFrame &entry, double time) {
                                          return static_cast<double>(entry.timeMs) < time;
                                      });
        if (std::isnan(minimum)) return;
        for (; frame != frames.end() && static_cast<double>(frame->timeMs) <= maximum; ++frame) {
            if (!visit(*frame)) return;
        }
    };

    if (id == QStringLiteral("point-target") || id == QStringLiteral("velocity") ||
        id == QStringLiteral("pose-target")) {
        const bool velocity = id == QStringLiteral("velocity");
        const QVariantMap pose = request.value(QStringLiteral("pose")).toMap();
        const QVector3D target = id == QStringLiteral("point-target") ? point(settings) : QVector3D();
        const QString mode = Text(settings, QStringLiteral("mode"));
        const bool aligned =
                Text(settings, QStringLiteral("alignmentEnabled")) == QStringLiteral("true");
        const double minimumAlignment = Number(settings, QStringLiteral("minAlignmentPercent")) / 100.0;
        const RaceViewerFrame *best = nullptr;
        double score = velocity ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
        inWindow([&](const RaceViewerFrame &frame) {
            double value = 0.0;
            if (id == QStringLiteral("point-target")) {
                value = Distance(frame.position, target);
            } else if (velocity) {
                const QVector3D axis = direction(settings, frame.position);
                const double speed = frame.linearSpeed.length();
                const double alignment = speed > 1e-12 ? Dot(frame.linearSpeed, axis) / speed : 0.0;
                if (aligned && alignment < minimumAlignment) return true;
                value = mode == QStringLiteral("projected") ? Dot(frame.linearSpeed, axis) : speed;
            } else {
                value = PoseErrorOf(settings, pose, frame.position, frame.rotation).score;
            }
            if (velocity ? value > score : value < score) {
                score = value;
                best = &frame;
            }
            return true;
        });
        if (best == nullptr) return result(tr("No eligible sample"));
        const QString valueText = velocity ? Speed(score)
                : Fixed(score, 2) + (id == QStringLiteral("point-target") ? QStringLiteral(" m") : QString());
        QVariantMap found = result(tr("Best: %1 at %2").arg(valueText, Time(static_cast<double>(best->timeMs))),
                                   event(*best));
        found.insert(QStringLiteral("score"), score);
        return found;
    }
    if (id == QStringLiteral("stunt-points")) {
        const double deadline = Number(settings, QStringLiteral("targetTimeMs"));
        const QVariant at = sampleAt(deadline);
        const QVariant stunts = at.toMap().value(QStringLiteral("stuntsScore"));
        return result(stunts.isValid() ? tr("Deadline: %1 points at %2").arg(stunts.toString(), Time(deadline))
                                       : tr("Stunt score unavailable for this run"),
                      at);
    }
    if (id == QStringLiteral("precise-finish-time")) {
        const double time = viewer_->selectedRunFinishTime();
        return time >= 0.0 ? result(tr("Finish: %1").arg(Time(time)), sampleAt(time))
                           : result(tr("Finish not reached"));
    }
    if (id == QStringLiteral("distance-target")) {
        const QString kind = Text(settings, QStringLiteral("eventType"), QStringLiteral("checkpoint")) ==
                                     QStringLiteral("finish")
                ? QStringLiteral("finish") : QStringLiteral("checkpoint");
        const double slot = settings.contains(QStringLiteral("checkpointSlot"))
                ? Number(settings, QStringLiteral("checkpointSlot")) : -1.0;
        // As the search judges it: the run is at the target once it has taken every checkpoint (and finished every
        // lap) before it; until then, the fewer are missing the better, and then the nearer.
        const auto whole = [&](const char *key, std::uint64_t otherwise) {
            bool okay = false;
            const qulonglong value = Text(settings, QString::fromLatin1(key)).toULongLong(&okay);
            return okay ? static_cast<std::uint64_t>(value) : otherwise;
        };
        const bool finish = kind == QStringLiteral("finish");
        const std::uint64_t index = whole("checkpointIndex", 1u), lap = whole("lap", 1u), passage = whole("eventIndex", 0u);
        const RaceViewerFrame *closest = nullptr;
        double gap = std::numeric_limits<double>::infinity();
        std::uint64_t missing = std::numeric_limits<std::uint64_t>::max();
        std::vector<std::uint32_t> taken;   // this lap's
        std::uint64_t doneBefore = 0u;
        std::uint32_t collected = 0u, laps = 0u;
        for (const RaceViewerFrame &frame : frames) {
            if (static_cast<double>(frame.timeMs) > maximum) break;
            const std::uint64_t perLap = std::uint64_t{frame.checkpointsTotal} + 1u;
            const std::uint64_t target = (std::max<std::uint64_t>(lap, 1u) - 1u) * perLap +
                    (finish ? frame.checkpointsTotal : std::max<std::uint64_t>(index, 1u) - 1u);
            const std::uint64_t ofLaps = std::uint64_t{frame.completedLaps} * frame.checkpointsTotal;
            const std::uint64_t done = std::uint64_t{frame.completedLaps} * perLap +
                    (frame.checkpointsCollected > ofLaps ? frame.checkpointsCollected - ofLaps : 0u);
            bool slotTaken = slot < 0.0;
            for (; collected < frame.checkpointsCollected; ++collected) {
                std::uint32_t nearest = 0u;
                if (!std::isfinite(viewer_->distanceToTrigger(QStringLiteral("checkpoint"), -1, frame, taken, &nearest))) continue;
                taken.push_back(nearest);
                slotTaken |= static_cast<double>(nearest) == slot;
            }
            if (frame.completedLaps > laps) {
                laps = frame.completedLaps;
                if (!frame.raceCompleted) taken.clear();
            }
            const bool reached = doneBefore <= target && done > target && (finish || slotTaken) &&
                    (passage == 0u || passage == target + 1u);
            doneBefore = done;
            if (!(static_cast<double>(frame.timeMs) >= minimum)) continue;
            if (reached) return result(tr("Reached at %1").arg(Time(static_cast<double>(frame.timeMs))), event(frame));
            const std::uint64_t before = target > done ? target - done : 0u;
            if (before > missing) continue;
            const double distance = viewer_->distanceToTrigger(kind, static_cast<int>(slot), frame, taken);
            if (before < missing || distance < gap) {
                gap = distance;
                missing = before;
                closest = &frame;
            }
        }
        if (closest == nullptr || !std::isfinite(gap)) return result(tr("No eligible sample"));
        const QString at = Time(static_cast<double>(closest->timeMs)), metres = Fixed(gap, 2);
        QVariantMap found = result(missing == 0u ? tr("Closest: %1 m at %2").arg(metres, at)
                                   : missing == 1u ? tr("Closest: %1 m at %2 (1 checkpoint before it)").arg(metres, at)
                                   : tr("Closest: %1 m at %2 (%3 checkpoints before it)").arg(metres, at, QString::number(missing)),
                                   event(*closest));
        found.insert(QStringLiteral("score"), gap);
        return found;
    }
    if (id == QStringLiteral("volume-entry-time") || id == QStringLiteral("custom-volume-entry-time")) {
        const bool custom = id == QStringLiteral("custom-volume-entry-time");
        const QVariantMap box = request.value(QStringLiteral("cuboid")).toMap();
        const CustomVolume volume(request.value(QStringLiteral("custom")).toMap());
        const auto contains = [&](const QVector3D &position) {
            return custom ? volume.contains(position) : CuboidEntry(position, position, box) >= 0.0;
        };
        // As the search judges it: from the earliest input a pass may change
        // (on a multilap, the lap being worked on), to the horizon.
        const double start = std::max(0.0, request.value(QStringLiteral("evaluationStartMs")).toDouble());
        const double end = request.value(QStringLiteral("horizonMs")).toDouble();
        auto first = std::lower_bound(frames.begin(), frames.end(), start,
                                      [](const RaceViewerFrame &entry, double time) {
                                          return static_cast<double>(entry.timeMs) < time;
                                      });
        if (first == frames.end()) return result(tr("Target not entered"));
        // Fastest entry needs the car seen entering.
        const bool bySpeed = Text(settings, QStringLiteral("measure"), QStringLiteral("time")) == QStringLiteral("speed");
        if (!bySpeed && contains(first->position)) {
            return result(tr("Entry: %1").arg(Time(static_cast<double>(first->timeMs))), event(*first));
        }
        for (auto after = first + 1; after != frames.end(); ++after) {
            const RaceViewerFrame &before = *(after - 1);
            if (static_cast<double>(before.timeMs) >= end) break;
            if (contains(before.position)) continue;
            const double fraction = custom ? volume.entry(before.position, after->position)
                                           : CuboidEntry(before.position, after->position, box);
            if (fraction < 0.0) continue;
            const double time = static_cast<double>(before.timeMs) +
                                fraction * static_cast<double>(after->timeMs - before.timeMs);
            if (bySpeed) {
                const QVector3D speed = before.linearSpeed +
                                        (after->linearSpeed - before.linearSpeed) * static_cast<float>(fraction);
                return result(tr("Entry: %1 at %2").arg(Speed(speed.length()), Time(time)), sampleAt(time));
            }
            return result(tr("Entry: %1").arg(Time(time)), sampleAt(time));
        }
        return result(tr("Target not entered"));
    }
    return result(QString());
}

QString TargetReadout::now(const QVariantMap &request, const QVector3D &position, const QQuaternion &rotation,
                           const QVector3D &velocity) const {
    const QString id = request.value(QStringLiteral("targetId")).toString();
    const QVariantMap settings = request.value(QStringLiteral("settings")).toMap();
    if (id == QStringLiteral("point-target")) {
        return tr("Now: %1 m from target").arg(Fixed(Distance(position, point(settings)), 2));
    }
    if (id == QStringLiteral("velocity")) {
        const double speed = velocity.length();
        const double projected = Dot(velocity, direction(settings, position));
        const double alignment = speed > 1e-12 ? 100.0 * projected / speed : 0.0;
        const QString mode = Text(settings, QStringLiteral("mode"));
        const bool projectedMode = mode == QStringLiteral("projected");
        const bool below =
                Text(settings, QStringLiteral("alignmentEnabled")) == QStringLiteral("true") &&
                alignment < Number(settings, QStringLiteral("minAlignmentPercent"));
        return tr("Now: %1%2 · %3% aligned%4")
                .arg(Speed(projectedMode ? projected : speed),
                     projectedMode ? tr(" projected") : QString(), Fixed(alignment, 0),
                     below ? tr(" · below threshold") : QString());
    }
    if (id == QStringLiteral("distance-target")) {
        if (viewer_ == nullptr) return {};
        const bool finish = Text(settings, QStringLiteral("eventType"), QStringLiteral("checkpoint")) ==
                            QStringLiteral("finish");
        const double slot = settings.contains(QStringLiteral("checkpointSlot"))
                ? Number(settings, QStringLiteral("checkpointSlot")) : -1.0;
        const double distance = viewer_->distanceToTrigger(
                finish ? QStringLiteral("finish") : QStringLiteral("checkpoint"), static_cast<int>(slot), position,
                rotation);
        return std::isfinite(distance) ? tr("Now: %1 m from the target").arg(Fixed(distance, 2))
                                       : tr("This map has no such target");
    }
    const QVariantMap pose = request.value(QStringLiteral("pose")).toMap();
    if (id == QStringLiteral("pose-target") && pose.contains(QStringLiteral("position"))) {
        const PoseError error = PoseErrorOf(settings, pose, position, rotation);
        return tr("Now: %1 m · %2° · score %3")
                .arg(Fixed(error.position, 2), Fixed(error.rotation * 180.0 / M_PI, 1), Fixed(error.score, 2));
    }
    if (id == QStringLiteral("stunt-points") && viewer_ != nullptr) {
        const QVariant stunts = viewer_->selectedRunSampleAt(viewer_->property("timeMs").toDouble())
                                        .toMap()
                                        .value(QStringLiteral("stuntsScore"));
        return stunts.isValid() ? tr("Now: %1 points").arg(stunts.toString()) : QString();
    }
    return {};
}

}  // namespace forevertas::viewer
