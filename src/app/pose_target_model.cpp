#include "app/pose_target_model.h"
#include "app/setup_store.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <limits>

namespace forevertas::app {
namespace {

constexpr char kPoseTargetsKey[] = "targets/poses";
constexpr int kVersion = 2;
constexpr qsizetype kMaximumTargets = 256;
constexpr double kMaximumCoordinate = 10000000.0;

QString Number(double value) {
    return QString::number(value, 'g', 15);
}

bool FinitePosition(const QVector3D &position) {
    return std::isfinite(position.x()) &&
            std::isfinite(position.y()) &&
            std::isfinite(position.z()) &&
            std::abs(position.x()) <= kMaximumCoordinate &&
            std::abs(position.y()) <= kMaximumCoordinate &&
            std::abs(position.z()) <= kMaximumCoordinate;
}

bool FiniteRotation(const QQuaternion &rotation) {
    const float lengthSquared = rotation.lengthSquared();
    return std::isfinite(rotation.scalar()) &&
            std::isfinite(rotation.x()) &&
            std::isfinite(rotation.y()) &&
            std::isfinite(rotation.z()) &&
            std::isfinite(lengthSquared) &&
            lengthSquared > 1e-12F;
}

// Decompose the saved Y-up Y-X-Z pose convention without Qt's broad
// gimbal-lock cutoff. Near vertical (but not at the pole), yaw and roll are
// still independent: snapping a copied pose to 90° makes it score as a miss.
QVector3D StoredPoseEuler(const QQuaternion &rotation) {
    const double w = rotation.scalar(), x = rotation.x();
    const double y = rotation.y(), z = rotation.z();
    const double normSquared = w * w + x * x + y * y + z * z;
    // Matrix entries below are scaled by normSquared. atan2 cancels that
    // factor and keeps pitch accurate as the cosine approaches zero.
    const double m02 = 2.0 * (x * z + w * y);
    const double m22 = w * w - x * x - y * y + z * z;
    const double cosPitch = std::hypot(m02, m22);
    const double sinPitch = 2.0 * (w * x - y * z);
    const double pitch = std::atan2(sinPitch, cosPitch);
    double yaw = 0.0, roll = 0.0;
    if (cosPitch > 1e-6 * normSquared) {
        yaw = std::atan2(m02, m22);
        roll = std::atan2(2.0 * (x * y + w * z),
                          w * w - x * x + y * y - z * z);
    } else {
        // At the pole only the combined yaw/roll is observable. Preserve it
        // in yaw, with roll zero, rather than deriving angles from noise.
        yaw = std::atan2(2.0 * (w * y - x * z),
                         w * w + x * x - y * y - z * z);
    }
    constexpr double toDegrees = 180.0 / 3.14159265358979323846;
    return {static_cast<float>(pitch * toDegrees),
            static_cast<float>(yaw * toDegrees),
            static_cast<float>(roll * toDegrees)};
}

}  // namespace

PoseTargetModel::PoseTargetModel(SetupStore &store, const QVariantMap &legacySettings,
                                 QObject *parent)
    : QObject(parent), store_(store) {
    legacySettings_ = legacySettings;
    // another tab on the map changed the list
    connect(&store_, &TriggerListStore::changedElsewhere, this, [this] { reload(legacySettings_); });
    load(legacySettings);
}

QVariantList PoseTargetModel::targets() const {
    QVariantList result;
    result.reserve(count());
    for (int index = 0; index < count(); ++index) {
        result.push_back(ToVariantMap(
                targets_[static_cast<std::size_t>(index)],
                index == selectedIndex_));
    }
    return result;
}

int PoseTargetModel::count() const {
    return static_cast<int>(targets_.size());
}

int PoseTargetModel::maximumCount() const {
    return static_cast<int>(kMaximumTargets);
}

int PoseTargetModel::selectedIndex() const {
    return selectedIndex_;
}

QVariantMap PoseTargetModel::selectedTarget() const {
    if (selectedIndex_ < 0 || selectedIndex_ >= count()) return {};
    return ToVariantMap(
            targets_[static_cast<std::size_t>(selectedIndex_)], true);
}

int PoseTargetModel::editedIndex() const {
    return editedIndex_;
}

QVariantMap PoseTargetModel::editedTarget() const {
    if (editedIndex_ < 0 || editedIndex_ >= count()) return {};
    return ToVariantMap(targets_[static_cast<std::size_t>(editedIndex_)], editedIndex_ == selectedIndex_);
}

bool PoseTargetModel::editTarget(int index) {
    if (index < 0 || index >= count() || editedIndex_ == index) return false;
    editedIndex_ = index;
    emit editedTargetChanged();
    return true;
}

bool PoseTargetModel::restoreTargets(const QVariantList &snapshot) {
    if (!editingEnabled_ || snapshot.isEmpty() ||
        snapshot.size() > static_cast<qsizetype>(kMaximumTargets))
        return false;
    std::vector<Target> restored;
    restored.reserve(static_cast<std::size_t>(snapshot.size()));
    int selected = 0;
    for (const QVariant &entry : snapshot) {
        const QVariantMap item = entry.toMap();
        const QString id = item.value(QStringLiteral("id")).toString();
        const QString name = item.value(QStringLiteral("name")).toString();
        const QVector3D position(
                item.value(QStringLiteral("x")).toFloat(),
                item.value(QStringLiteral("y")).toFloat(),
                item.value(QStringLiteral("z")).toFloat());
        const double yaw = item.value(QStringLiteral("yawDegrees")).toDouble();
        const double pitch = item.value(QStringLiteral("pitchDegrees")).toDouble();
        const double roll = item.value(QStringLiteral("rollDegrees")).toDouble();
        if (id.isEmpty() || name.isEmpty() || !FinitePosition(position) ||
            !std::isfinite(yaw) || !std::isfinite(pitch) ||
            !std::isfinite(roll)) return false;
        if (item.value(QStringLiteral("selected")).toBool())
            selected = static_cast<int>(restored.size());
        restored.push_back(Target{id, name, position,
                                  NormalizeDegrees(yaw),
                                  NormalizeDegrees(pitch),
                                  NormalizeDegrees(roll), -1, {}});
        const int wheel = item.value(QStringLiteral("wheel"), -1).toInt();
        const QVector3D point(item.value(QStringLiteral("wheelX")).toFloat(),
                              item.value(QStringLiteral("wheelY")).toFloat(),
                              item.value(QStringLiteral("wheelZ")).toFloat());
        if (wheel >= 0 && wheel <= 3 && FinitePosition(point)) {
            restored.back().wheel = wheel;
            restored.back().wheelPoint = point;
        }
    }
    std::vector<std::pair<QString, QString>> kept;
    if (!KeepUsedTriggers(targets_, restored, static_cast<std::size_t>(maximumCount()), usedElsewhere_, kept))
        return false;
    targets_ = std::move(restored);
    selectedIndex_ = selected;
    editedIndex_ = selectedIndex_;
    persist();
    emit targetsChanged();
    emit selectedTargetChanged();
    emit editedTargetChanged();
    for (const auto &entry : kept) emit removalRefused(entry.first, entry.second);
    return true;
}

bool PoseTargetModel::editingEnabled() const {
    return editingEnabled_;
}

int PoseTargetModel::addTarget(double x,
                               double y,
                               double z,
                               const QQuaternion &rotation) {
    const QVector3D position(
            static_cast<float>(x),
            static_cast<float>(y),
            static_cast<float>(z));
    if (!editingEnabled_ || !FinitePosition(position) ||
        !FiniteRotation(rotation) ||
        targets_.size() >= static_cast<std::size_t>(kMaximumTargets)) {
        return -1;
    }
    const QVector3D euler = StoredPoseEuler(rotation);
    targets_.push_back(Target{
            QUuid::createUuid().toString(QUuid::WithoutBraces),
            nextDefaultName(),
            position,
            NormalizeDegrees(euler.y()),
            NormalizeDegrees(euler.x()),
            NormalizeDegrees(euler.z()), -1, {}});
    editedIndex_ = count() - 1;
    persist();
    emit targetsChanged();
    emit editedTargetChanged();
    return editedIndex_;
}

int PoseTargetModel::duplicateSelected() {
    if (!editingEnabled_ || editedIndex_ < 0 ||
        editedIndex_ >= count() ||
        targets_.size() >= static_cast<std::size_t>(kMaximumTargets)) {
        return -1;
    }
    Target target =
            targets_[static_cast<std::size_t>(editedIndex_)];
    target.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    target.name = nextDefaultName();
    target.position.setX(
            target.position.x() + 1.0F <= kMaximumCoordinate
                    ? target.position.x() + 1.0F
                    : target.position.x() - 1.0F);
    target.position.setZ(
            target.position.z() + 1.0F <= kMaximumCoordinate
                    ? target.position.z() + 1.0F
                    : target.position.z() - 1.0F);
    targets_.push_back(std::move(target));
    editedIndex_ = count() - 1;
    persist();
    emit targetsChanged();
    emit editedTargetChanged();
    return editedIndex_;
}

bool PoseTargetModel::removeTarget(int index) {
    if (!editingEnabled_ || index < 0 || index >= count() ||
        count() <= 1) {
        return false;
    }
    if (const Target &target = targets_[static_cast<std::size_t>(index)]; usedElsewhere_) {
        if (const QString tab = usedElsewhere_(target.id); !tab.isEmpty()) {
            const QString name = target.name;
            emit removalRefused(name, tab);
            return false;
        }
    }
    const int previous = selectedIndex_;
    targets_.erase(targets_.begin() + index);
    if (selectedIndex_ > index) --selectedIndex_;
    else if (selectedIndex_ == index) {
        selectedIndex_ = std::min(index, count() - 1);
    }
    // (before any signal: a listener may make another one the edited one)
    if (editedIndex_ > index) {
        --editedIndex_;
    } else if (editedIndex_ == index) {
        editedIndex_ = std::min(index, count() - 1);
    }
    persist();
    emit targetsChanged();
    if (previous != selectedIndex_ || previous == index) {
        emit selectedTargetChanged();
    }
    emit editedTargetChanged();
    return true;
}

bool PoseTargetModel::selectTarget(int index) {
    if (!editingEnabled_ || index < 0 || index >= count() ||
        selectedIndex_ == index) {
        return false;
    }
    selectedIndex_ = index;
    persist();
    emit targetsChanged();
    emit selectedTargetChanged();
    return true;
}

bool PoseTargetModel::setName(int index, const QString &name) {
    if (!editingEnabled_ || index < 0 || index >= count()) return false;
    const QString normalized = name.trimmed().left(80);
    Target &target = targets_[static_cast<std::size_t>(index)];
    if (normalized.isEmpty() || target.name == normalized) return false;
    target.name = normalized;
    persist();
    notifyTargetChanged(index);
    return true;
}

bool PoseTargetModel::setPositionComponent(
        int index,
        const QString &axis,
        const QString &value) {
    const int component = PositionAxisIndex(axis);
    double parsed = 0.0;
    if (!editingEnabled_ || index < 0 || index >= count() ||
        component < 0 || !ParseFinite(value, &parsed)) {
        return false;
    }
    Target &target = targets_[static_cast<std::size_t>(index)];
    if (qFuzzyCompare(
                static_cast<double>(target.position[component]) + 1.0,
                parsed + 1.0)) {
        return false;
    }
    target.position[component] = static_cast<float>(parsed);
    persist();
    notifyTargetChanged(index);
    return true;
}

bool PoseTargetModel::setRotationComponent(
        int index,
        const QString &axis,
        const QString &value) {
    double parsed = 0.0;
    if (!editingEnabled_ || index < 0 || index >= count() ||
        !ParseFinite(value, &parsed)) {
        return false;
    }
    Target &target = targets_[static_cast<std::size_t>(index)];
    float *component = nullptr;
    if (axis == QStringLiteral("yaw")) component = &target.yawDegrees;
    else if (axis == QStringLiteral("pitch")) {
        component = &target.pitchDegrees;
    } else if (axis == QStringLiteral("roll")) {
        component = &target.rollDegrees;
    } else {
        return false;
    }
    const float normalized = NormalizeDegrees(parsed);
    if (qFuzzyCompare(
                static_cast<double>(*component) + 1.0,
                static_cast<double>(normalized) + 1.0)) {
        return false;
    }
    *component = normalized;
    placeOnWheel(target);
    persist();
    notifyTargetChanged(index);
    return true;
}

bool PoseTargetModel::translateSelected(double x, double y, double z) {
    if (!editingEnabled_ || editedIndex_ < 0 ||
        editedIndex_ >= count()) {
        return false;
    }
    const QVector3D delta(
            static_cast<float>(x),
            static_cast<float>(y),
            static_cast<float>(z));
    Target &target =
            targets_[static_cast<std::size_t>(editedIndex_)];
    const QVector3D proposed = target.position + delta;
    if (!FinitePosition(delta) || delta.isNull() ||
        !FinitePosition(proposed)) {
        return false;
    }
    target.position = proposed;
    // (a kept wheel's point goes with it)
    target.wheelPoint += delta;
    persist();
    notifyTargetChanged(editedIndex_);
    return true;
}

bool PoseTargetModel::moveSelectedTo(
        double x,
        double y,
        double z,
        const QQuaternion &rotation) {
    const QVector3D position(
            static_cast<float>(x),
            static_cast<float>(y),
            static_cast<float>(z));
    if (!editingEnabled_ || editedIndex_ < 0 ||
        editedIndex_ >= count() || !FinitePosition(position) ||
        !FiniteRotation(rotation)) {
        return false;
    }
    const QVector3D euler = StoredPoseEuler(rotation);
    Target &target = targets_[static_cast<std::size_t>(editedIndex_)];
    const float yaw = NormalizeDegrees(euler.y());
    const float pitch = NormalizeDegrees(euler.x());
    const float roll = NormalizeDegrees(euler.z());
    if (target.position == position &&
        qFuzzyCompare(target.yawDegrees + 1.0F, yaw + 1.0F) &&
        qFuzzyCompare(target.pitchDegrees + 1.0F, pitch + 1.0F) &&
        qFuzzyCompare(target.rollDegrees + 1.0F, roll + 1.0F)) {
        return false;
    }
    target.position = position;
    target.yawDegrees = yaw;
    target.pitchDegrees = pitch;
    target.rollDegrees = roll;
    placeOnWheel(target);
    persist();
    notifyTargetChanged(editedIndex_);
    return true;
}

bool PoseTargetModel::moveSelectedPositionTo(double x, double y, double z) {
    const QVector3D position(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    if (!editingEnabled_ || editedIndex_ < 0 || editedIndex_ >= count() ||
        !FinitePosition(position)) {
        return false;
    }
    auto &target = targets_[static_cast<std::size_t>(editedIndex_)];
    if (target.position == position) return false;
    // A position-only edit must not choose a new Euler representation.
    target.position = position;
    placeOnWheel(target);
    persist();
    notifyTargetChanged(editedIndex_);
    return true;
}

bool PoseTargetModel::turnSelectedTo(const QQuaternion &rotation) {
    if (editedIndex_ < 0 || editedIndex_ >= count()) {
        return false;
    }
    const QVector3D position = targets_[static_cast<std::size_t>(editedIndex_)].position;
    return moveSelectedTo(position.x(), position.y(), position.z(), rotation);
}

bool PoseTargetModel::rotateSelected(const QString &axis,
                                     double degrees) {
    if (!editingEnabled_ || editedIndex_ < 0 ||
        editedIndex_ >= count() || !std::isfinite(degrees)) {
        return false;
    }
    Target &target =
            targets_[static_cast<std::size_t>(editedIndex_)];
    float *component = nullptr;
    if (axis == QStringLiteral("yaw")) component = &target.yawDegrees;
    else if (axis == QStringLiteral("pitch")) {
        component = &target.pitchDegrees;
    } else if (axis == QStringLiteral("roll")) {
        component = &target.rollDegrees;
    } else {
        return false;
    }
    const float proposed = NormalizeDegrees(
            static_cast<double>(*component) + degrees);
    if (qFuzzyCompare(
                static_cast<double>(*component) + 1.0,
                static_cast<double>(proposed) + 1.0)) {
        return false;
    }
    *component = proposed;
    placeOnWheel(target);
    persist();
    notifyTargetChanged(editedIndex_);
    return true;
}

bool PoseTargetModel::keepWheelOnPoint(int wheel) {
    if (!editingEnabled_ || editedIndex_ < 0 || editedIndex_ >= count() || wheel < -1 || wheel > 3) return false;
    Target &target = targets_[static_cast<std::size_t>(editedIndex_)];
    if (wheel == target.wheel) return false;
    if (wheel >= 0) {
        const std::optional<QVector3D> offset = WheelOffset(wheel, Rotation(target));
        if (!offset) return false;
        target.wheelPoint = target.position + *offset;
    }
    target.wheel = wheel;
    persist();
    notifyTargetChanged(editedIndex_);
    return true;
}

bool PoseTargetModel::placeLockedWheelOnVertex(const QString &targetId, int wheel, const QVector3D &point) {
    if (!editingEnabled_ || editedIndex_ < 0 || editedIndex_ >= count() || wheel < 0 || wheel > 3 ||
        !std::isfinite(point.x()) || !std::isfinite(point.y()) || !std::isfinite(point.z()) ||
        std::max({std::abs(point.x()), std::abs(point.y()), std::abs(point.z())}) > 10000000.0f)
        return false;
    Target &target = targets_[static_cast<std::size_t>(editedIndex_)];
    if (target.id != targetId || target.wheel != wheel || !WheelOffset(wheel, Rotation(target))) return false;
    if (target.wheelPoint == point) return true;
    target.wheelPoint = point;
    placeOnWheel(target);
    persist();
    notifyTargetChanged(editedIndex_);
    return true;
}

bool PoseTargetModel::setWheelPointComponent(int index, const QString &axis, const QString &value) {
    // (x, y, z, or the editor's wheelX, wheelY, wheelZ)
    const int component = PositionAxisIndex(axis.startsWith(QStringLiteral("wheel")) ? axis.mid(5).toLower() : axis);
    double parsed = 0.0;
    if (!editingEnabled_ || index < 0 || index >= count() || component < 0 || !ParseFinite(value, &parsed)) {
        return false;
    }
    Target &target = targets_[static_cast<std::size_t>(index)];
    if (target.wheel < 0 || qFuzzyCompare(static_cast<double>(target.wheelPoint[component]) + 1.0, parsed + 1.0)) {
        return false;
    }
    target.wheelPoint[component] = static_cast<float>(parsed);
    placeOnWheel(target);
    persist();
    notifyTargetChanged(index);
    return true;
}

void PoseTargetModel::setCarShapes(const QVariantList &shapes) {
    if (shapes == carShapes_) return;
    carShapes_ = shapes;
    emit carShapesChanged();
}

bool PoseTargetModel::wheelsKnown() const {
    return WheelOffset(0, QQuaternion()).has_value();
}

std::optional<QVector3D> PoseTargetModel::WheelOffset(int wheel, const QQuaternion &rotation) const {
    for (const QVariant &item : carShapes_) {
        const QVariantMap shape = item.toMap();
        if (shape.value(QStringLiteral("wheel"), -1).toInt() != wheel) continue;
        const QVector3D radii = shape.value(QStringLiteral("radii")).value<QVector3D>();
        const QQuaternion world = rotation * shape.value(QStringLiteral("rotation")).value<QQuaternion>();
        // the ellipsoid's point furthest down: down in its own axes, scaled
        const QVector3D down = world.inverted().rotatedVector(QVector3D(0.0F, -1.0F, 0.0F));
        const QVector3D scaled = radii * down;
        const float length = scaled.length();
        if (!(length > 0.0F)) return std::nullopt;
        return rotation.rotatedVector(shape.value(QStringLiteral("position")).value<QVector3D>()) +
               world.rotatedVector(radii * scaled / length);
    }
    return std::nullopt;
}

void PoseTargetModel::placeOnWheel(Target &target) const {
    if (target.wheel < 0) return;
    if (const std::optional<QVector3D> offset = WheelOffset(target.wheel, Rotation(target)))
        target.position = target.wheelPoint - *offset;
}

void PoseTargetModel::setEditingEnabled(bool enabled) {
    if (editingEnabled_ == enabled) return;
    editingEnabled_ = enabled;
    emit editingEnabledChanged();
}

QVariantMap PoseTargetModel::ToVariantMap(
        const Target &target,
        bool selected) {
    return QVariantMap{
            {QStringLiteral("id"), target.id},
            {QStringLiteral("name"), target.name},
            {QStringLiteral("kind"), QStringLiteral("pose")},
            {QStringLiteral("position"), target.position},
            {QStringLiteral("rotation"), Rotation(target)},
            {QStringLiteral("x"), Number(target.position.x())},
            {QStringLiteral("y"), Number(target.position.y())},
            {QStringLiteral("z"), Number(target.position.z())},
            {QStringLiteral("yawDegrees"), Number(target.yawDegrees)},
            {QStringLiteral("pitchDegrees"), Number(target.pitchDegrees)},
            {QStringLiteral("rollDegrees"), Number(target.rollDegrees)},
            {QStringLiteral("wheel"), target.wheel},
            {QStringLiteral("wheelX"), Number(target.wheelPoint.x())},
            {QStringLiteral("wheelY"), Number(target.wheelPoint.y())},
            {QStringLiteral("wheelZ"), Number(target.wheelPoint.z())},
            {QStringLiteral("selected"), selected}};
}

bool PoseTargetModel::ParseFinite(
        const QString &value,
        double *result) {
    bool okay = false;
    const double parsed = value.toDouble(&okay);
    if (!okay || !std::isfinite(parsed) ||
        std::abs(parsed) > kMaximumCoordinate) {
        return false;
    }
    *result = parsed;
    return true;
}

int PoseTargetModel::PositionAxisIndex(const QString &axis) {
    if (axis == QStringLiteral("x")) return 0;
    if (axis == QStringLiteral("y")) return 1;
    if (axis == QStringLiteral("z")) return 2;
    return -1;
}

float PoseTargetModel::NormalizeDegrees(double degrees) {
    double normalized = std::fmod(degrees + 180.0, 360.0);
    if (normalized < 0.0) normalized += 360.0;
    return static_cast<float>(normalized - 180.0);
}

QQuaternion PoseTargetModel::Rotation(const Target &target) {
    return QQuaternion::fromEulerAngles(
                   target.pitchDegrees,
                   target.yawDegrees,
                   target.rollDegrees)
            .normalized();
}

QString PoseTargetModel::nextDefaultName() const {
    int suffix = 1;
    for (;;) {
        const QString candidate =
                QStringLiteral("Pose %1").arg(suffix++);
        const bool exists = std::any_of(
                targets_.cbegin(),
                targets_.cend(),
                [&candidate](const Target &target) {
                    return target.name.compare(
                                   candidate, Qt::CaseInsensitive) == 0;
                });
        if (!exists) return candidate;
    }
}

void PoseTargetModel::load(const QVariantMap &legacySettings) {
    const QJsonDocument document = QJsonDocument::fromJson(
            store_.value(QLatin1String(kPoseTargetsKey)).toByteArray());
    QString selectedId;
    QSet<QString> loadedIds;
    if (document.isObject()) {
        const QJsonObject root = document.object();
        if (root.value(QStringLiteral("version")).toInt() == kVersion) {
            selectedId = root.value(QStringLiteral("selectedId")).toString();
            const QJsonArray array =
                    root.value(QStringLiteral("targets")).toArray();
            const qsizetype limit =
                    std::min(array.size(), kMaximumTargets);
            for (qsizetype index = 0; index < limit; ++index) {
                const QJsonObject object = array.at(index).toObject();
                const QJsonArray positionArray =
                        object.value(QStringLiteral("position")).toArray();
                const QJsonArray rotationArray =
                        object.value(QStringLiteral("rotation")).toArray();
                const QString id = object.value(QStringLiteral("id"))
                                           .toString()
                                           .trimmed();
                const QString name = object.value(QStringLiteral("name"))
                                             .toString()
                                             .trimmed()
                                             .left(80);
                if (id.isEmpty() || loadedIds.contains(id) ||
                    name.isEmpty() || positionArray.size() != 3 ||
                    rotationArray.size() != 3) {
                    continue;
                }
                const QVector3D position(
                        static_cast<float>(positionArray[0].toDouble(
                                std::numeric_limits<double>::quiet_NaN())),
                        static_cast<float>(positionArray[1].toDouble(
                                std::numeric_limits<double>::quiet_NaN())),
                        static_cast<float>(positionArray[2].toDouble(
                                std::numeric_limits<double>::quiet_NaN())));
                const double yaw = rotationArray[0].toDouble(
                        std::numeric_limits<double>::quiet_NaN());
                const double pitch = rotationArray[1].toDouble(
                        std::numeric_limits<double>::quiet_NaN());
                const double roll = rotationArray[2].toDouble(
                        std::numeric_limits<double>::quiet_NaN());
                if (!FinitePosition(position) || !std::isfinite(yaw) ||
                    !std::isfinite(pitch) || !std::isfinite(roll) ||
                    std::abs(yaw) > kMaximumCoordinate ||
                    std::abs(pitch) > kMaximumCoordinate ||
                    std::abs(roll) > kMaximumCoordinate) {
                    continue;
                }
                targets_.push_back(Target{
                        id,
                        name,
                        position,
                        NormalizeDegrees(yaw),
                        NormalizeDegrees(pitch),
                        NormalizeDegrees(roll), -1, {}});
                // a wheel kept on a point
                const QJsonArray pointArray = object.value(QStringLiteral("wheelPoint")).toArray();
                const int wheel = object.value(QStringLiteral("wheel")).toInt(-1);
                if (wheel >= 0 && wheel <= 3 && pointArray.size() == 3) {
                    const QVector3D point(static_cast<float>(pointArray[0].toDouble()),
                                          static_cast<float>(pointArray[1].toDouble()),
                                          static_cast<float>(pointArray[2].toDouble()));
                    if (FinitePosition(point)) {
                        targets_.back().wheel = wheel;
                        targets_.back().wheelPoint = point;
                    }
                }
                loadedIds.insert(id);
            }
        }
    }
    if (targets_.empty()) {
        const auto number = [&legacySettings](
                                    const QString &key,
                                    double fallback) {
            double value = 0.0;
            return ParseFinite(
                           legacySettings.value(key).toString(), &value)
                    ? value
                    : fallback;
        };
        targets_.push_back(Target{
                QUuid::createUuid().toString(QUuid::WithoutBraces),
                QStringLiteral("Pose 1"),
                QVector3D(
                        static_cast<float>(number(
                                QStringLiteral("x"), 0.0)),
                        static_cast<float>(number(
                                QStringLiteral("y"), 0.0)),
                        static_cast<float>(number(
                                QStringLiteral("z"), 0.0))),
                NormalizeDegrees(number(
                        QStringLiteral("yawDegrees"), 0.0)),
                NormalizeDegrees(number(
                        QStringLiteral("pitchDegrees"), 0.0)),
                NormalizeDegrees(number(
                        QStringLiteral("rollDegrees"), 0.0)), -1, {}});
    }
    const auto selected = std::find_if(
            targets_.cbegin(),
            targets_.cend(),
            [&selectedId](const Target &target) {
                return target.id == selectedId;
            });
    selectedIndex_ = selected == targets_.cend()
            ? 0
            : static_cast<int>(selected - targets_.cbegin());
    editedIndex_ = selectedIndex_;
    persist();
}

void PoseTargetModel::persist() const {
    QJsonArray values;
    for (const Target &target : targets_) {
        QJsonObject value{
                {QStringLiteral("id"), target.id},
                {QStringLiteral("name"), target.name},
                {QStringLiteral("position"),
                 QJsonArray{
                         target.position.x(),
                         target.position.y(),
                         target.position.z()}},
                {QStringLiteral("rotation"),
                 QJsonArray{
                         target.yawDegrees,
                         target.pitchDegrees,
                         target.rollDegrees}}};
        if (target.wheel >= 0) {
            value.insert(QStringLiteral("wheel"), target.wheel);
            value.insert(QStringLiteral("wheelPoint"),
                         QJsonArray{target.wheelPoint.x(), target.wheelPoint.y(), target.wheelPoint.z()});
        }
        values.push_back(value);
    }
    store_.setValue(
            QLatin1String(kPoseTargetsKey),
            QJsonDocument(QJsonObject{
                    {QStringLiteral("version"), kVersion},
                    {QStringLiteral("selectedId"),
                     targets_[static_cast<std::size_t>(selectedIndex_)].id},
                    {QStringLiteral("targets"), values}})
                    .toJson(QJsonDocument::Compact));
}

void PoseTargetModel::notifyTargetChanged(int index) {
    emit targetsChanged();
    if (index == selectedIndex_) emit selectedTargetChanged();
    if (index == editedIndex_) emit editedTargetChanged();
}

void PoseTargetModel::useMap(SetupStore &map, const QVariantMap &legacySettings) {
    store_.useMap(map);
    reload(legacySettings);
}

void PoseTargetModel::reload(const QVariantMap &legacySettings) {
    legacySettings_ = legacySettings;
    const QString editedId = editedIndex_ >= 0 && editedIndex_ < count()
            ? targets_[static_cast<std::size_t>(editedIndex_)].id : QString();
    targets_.clear();
    load(legacySettings);
    emit targetsChanged();
    emit selectedTargetChanged();
    editedIndex_ = selectedIndex_;
    for (int index = 0; index < count(); ++index) {
        if (targets_[static_cast<std::size_t>(index)].id == editedId) editedIndex_ = index;
    }
    emit editedTargetChanged();
}

}  // namespace forevertas::app
