#include "evaluators/distance_target_evaluator.h"

#include "evaluators/around_walls_distance.h"
#include "evaluators/evaluator_utils.h"
#include "searches/option_settings_utils.h"
#include "time_format.h"

#include <forevervalidator/experimental/car_trigger_distance.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <future>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace forevertas {
namespace {

namespace sandbox = forevervalidator::experimental;

// Runs that never reach the target score this plus their closest
// distance; reached ones score their reach time, so any reach wins.
constexpr double kNotReached = 1e12;
// Each checkpoint still to come before the target outweighs any distance.
constexpr double kPerEvent = 1e6;
// Around walls: walls count up to this many metres from the trigger.
constexpr std::uint32_t kMaximumReach = 256u;
// Beyond this gap between the car's bounding sphere and a trigger's box,
// the box distance stands in for the exact one.
constexpr double kExactRange = 4.0;

struct Vec {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec Cross(Vec a, Vec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
Vec Scale(Vec a, Vec b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }

struct Quat {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double w = 1.0;
};

Quat operator*(Quat a, Quat b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

Vec Rotate(Quat q, Vec v) {
    const Vec axis{q.x, q.y, q.z};
    const Vec t = Cross(axis, v) * 2.0;
    return v + t * q.w + Cross(axis, t);
}

Vec InverseRotate(Quat q, Vec v) { return Rotate({-q.x, -q.y, -q.z, q.w}, v); }

Vec Of(const forevervalidator::Vector3 &v) { return {v.x, v.y, v.z}; }


constexpr double kFarthest = std::numeric_limits<double>::max();
// Far more than rounding makes of any distance measured here, in metres: the
// car's axes come in single precision.
constexpr double kRounding = 1e-3;

struct Triangle {
    Vec a;
    Vec b;
    Vec c;
};

struct Box {
    Vec minimum{std::numeric_limits<double>::max(),
                std::numeric_limits<double>::max(),
                std::numeric_limits<double>::max()};
    Vec maximum{std::numeric_limits<double>::lowest(),
                std::numeric_limits<double>::lowest(),
                std::numeric_limits<double>::lowest()};

    void Add(Vec v) {
        minimum = {std::min(minimum.x, v.x), std::min(minimum.y, v.y),
                   std::min(minimum.z, v.z)};
        maximum = {std::max(maximum.x, v.x), std::max(maximum.y, v.y),
                   std::max(maximum.z, v.z)};
    }

    double DistanceTo(Vec p) const {
        const double dx = std::max({minimum.x - p.x, 0.0, p.x - maximum.x});
        const double dy = std::max({minimum.y - p.y, 0.0, p.y - maximum.y});
        const double dz = std::max({minimum.z - p.z, 0.0, p.z - maximum.z});
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }
};

// A trigger where the map places it, and what moves it when it moves.
struct Surface {
    std::vector<Triangle> triangles;
    // Number by number, those of all triangles together: the lowest x of its
    // box, the highest, then y and z; the direction (of length 1) in which its
    // corners turn clockwise, and how far out that way its plane lies. No
    // direction where it is too thin to tell.
    std::vector<double> sides;
    Box box;
    std::optional<sandbox::PhysicsSandboxBlockMotion> motion;

    // How near each triangle may come to a point (at rest): the square of the
    // distance to its box, or to its plane where that is farther. Seen from
    // behind it counts for nothing, so then it is infinitely far; not with
    // eitherSide.
    void LeastSquares(Vec p, bool eitherSide, std::vector<double> &squares) const {
        const std::size_t count = triangles.size();
        squares.resize(count);
        const double *const lowX = sides.data(), *const highX = lowX + count;
        const double *const lowY = highX + count, *const highY = lowY + count;
        const double *const lowZ = highY + count, *const highZ = lowZ + count;
        const double *const backX = highZ + count, *const backY = backX + count;
        const double *const backZ = backY + count, *const plane = backZ + count;
        const double behind = eitherSide ? kFarthest : kRounding;
        double *const out = squares.data();
        const auto beyond = [](double low, double high, double at) {
            const double before = low - at, after = at - high;
            const double farther = before > after ? before : after;
            return farther > 0.0 ? farther : 0.0;
        };
        for (std::size_t i = 0; i < count; ++i) {
            const double x = beyond(lowX[i], highX[i], p.x);
            const double y = beyond(lowY[i], highY[i], p.y);
            const double z = beyond(lowZ[i], highZ[i], p.z);
            const double box = x * x + y * y + z * z;
            const double toBack = plane[i] - (backX[i] * p.x + backY[i] * p.y + backZ[i] * p.z);
            const double toPlane = toBack * toBack;
            const double least = toPlane > box ? toPlane : box;
            out[i] = toBack > behind ? std::numeric_limits<double>::infinity() : least;
        }
    }
};

// A trigger where it is when the moving blocks' clock shows this time.
class PlacedSurface {
public:
    PlacedSurface(const Surface &surface, std::uint32_t blockClockMs) : surface_(surface) {
        if (!surface.motion) return;
        const sandbox::PhysicsSandboxTransform now = sandbox::BlockMotionTransform(*surface.motion, blockClockMs);
        const auto vec = [](const forevervalidator::Vector3 &v) {
            return sandbox::car_trigger_distance::Vec{v.x, v.y, v.z};
        };
        placed_ = {vec(now.basisX), vec(now.basisY), vec(now.basisZ), vec(now.translation), true};
    }

    bool Empty() const { return surface_.triangles.empty(); }
    double BoxDistanceTo(Vec point) const {
        const auto p = placed_.AtRest({point.x, point.y, point.z});
        return surface_.box.DistanceTo({p.x, p.y, p.z});
    }
    // Whether some triangle clearly turns its front to the point.
    bool ShowsFrontTo(Vec point) const {
        const auto p = placed_.AtRest({point.x, point.y, point.z});
        const std::size_t count = surface_.triangles.size();
        const double *const back = surface_.sides.data() + 6u * count;
        for (std::size_t i = 0u; i < count; ++i) {
            if (back[3u * count + i] - (back[i] * p.x + back[count + i] * p.y + back[2u * count + i] * p.z) < -kRounding)
                return true;
        }
        return false;
    }
    // The corners, where they are, of each triangle that may come this near to
    // the point and shows it its front (of all with eitherSide). Those tried
    // before can lower it, so the one that may be the nearest comes first.
    template <class Visit>
    void ForEachTriangleWithin(const double &metres, Vec point, bool eitherSide, const Visit &visit) const {
        const auto p = placed_.AtRest({point.x, point.y, point.z});
        thread_local std::vector<double> squares;
        surface_.LeastSquares({p.x, p.y, p.z}, eitherSide, squares);
        const std::size_t count = squares.size();
        std::size_t first = 0u;
        for (std::size_t i = 1u; i < count; ++i) {
            if (squares[i] < squares[first]) first = i;
        }
        const auto look = [&](std::size_t i) {
            const double within = metres + kRounding;
            if (within < 0.0 || squares[i] > within * within) return;
            const Triangle &t = surface_.triangles[i];
            visit(Moved(t.a), Moved(t.b), Moved(t.c));
        };
        if (count != 0u) look(first);
        for (std::size_t i = 0; i < count; ++i) {
            if (i != first) look(i);
        }
    }

private:
    Vec Moved(Vec rest) const {
        const auto p = placed_.Moved({rest.x, rest.y, rest.z});
        return {p.x, p.y, p.z};
    }

    const Surface &surface_;
    sandbox::car_trigger_distance::Placement placed_;
};

struct Shape {
    Vec center;
    Quat rotation;
    Vec radii;
    Vec inverseRadii;
    std::size_t index = 0u;   // in the scene's carEllipsoids (a contact check's shapes)
    bool sphere = false;
};

struct CarShape {
    std::vector<Shape> shapes;
    // Bounding sphere around the car origin.
    double radius = 0.0;
    // Around walls, the car is a sphere at the centre of its shapes' box,
    // as wide as the box's smallest half size: it never closes a gap the
    // car fits through.
    Vec bodyCenter;
    double bodyRadius = 0.0;
    // Reach is never more than this.
    double farthestReach = 0.0;
};

double FarthestReach(const CarShape &car) {
    double farthest = 0.0;
    for (const Shape &shape : car.shapes) {
        const Vec offset = shape.center - car.bodyCenter;
        farthest = std::max(farthest, std::sqrt(Dot(offset, offset)) +
                                              std::max({std::fabs(shape.radii.x), std::fabs(shape.radii.y),
                                                        std::fabs(shape.radii.z)}));
    }
    // (rotations are not quite of length 1)
    return farthest * 1.01 + 0.01;
}

CarShape MakeCarShape(const std::vector<sandbox::PhysicsSandboxEllipsoid> &ellipsoids) {
    CarShape car;
    for (const sandbox::PhysicsSandboxEllipsoid &ellipsoid : ellipsoids) {
        Shape shape;
        shape.center = Of(ellipsoid.position);
        shape.rotation = {ellipsoid.rotationX, ellipsoid.rotationY,
                          ellipsoid.rotationZ, ellipsoid.rotationW};
        shape.radii = Of(ellipsoid.radii);
        if (shape.radii.x <= 0.0 || shape.radii.y <= 0.0 ||
            shape.radii.z <= 0.0) {
            continue;
        }
        shape.inverseRadii = {1.0 / shape.radii.x, 1.0 / shape.radii.y,
                              1.0 / shape.radii.z};
        shape.index = static_cast<std::size_t>(&ellipsoid - ellipsoids.data());
        shape.sphere = ellipsoid.sphere;
        car.radius = std::max(
                car.radius,
                std::sqrt(Dot(shape.center, shape.center)) +
                        std::max({shape.radii.x, shape.radii.y,
                                  shape.radii.z}));
        car.shapes.push_back(shape);
    }
    Vec low{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
            std::numeric_limits<double>::max()};
    Vec high = low * -1.0;
    for (const Shape &shape : car.shapes) {
        // Half extents of a rotated ellipsoid's box along each axis.
        const Vec ex = Rotate(shape.rotation, {shape.radii.x, 0.0, 0.0});
        const Vec ey = Rotate(shape.rotation, {0.0, shape.radii.y, 0.0});
        const Vec ez = Rotate(shape.rotation, {0.0, 0.0, shape.radii.z});
        const Vec half{std::sqrt(ex.x * ex.x + ey.x * ey.x + ez.x * ez.x),
                       std::sqrt(ex.y * ex.y + ey.y * ey.y + ez.y * ez.y),
                       std::sqrt(ex.z * ex.z + ey.z * ey.z + ez.z * ez.z)};
        low = {std::min(low.x, shape.center.x - half.x),
               std::min(low.y, shape.center.y - half.y),
               std::min(low.z, shape.center.z - half.z)};
        high = {std::max(high.x, shape.center.x + half.x),
                std::max(high.y, shape.center.y + half.y),
                std::max(high.z, shape.center.z + half.z)};
    }
    if (!car.shapes.empty()) {
        car.bodyCenter = (low + high) * 0.5;
        const Vec half = (high - low) * 0.5;
        car.bodyRadius = std::min({half.x, half.y, half.z});
    }
    car.farthestReach = FarthestReach(car);
    return car;
}

// On a TMUnlimiter map that changed the car's size. The physics multiplies the
// shapes in single precision. The sphere of Around walls keeps its radius: the
// ways through the map are found once, for the race's own car. A sphere stays
// one, and a script can turn a size negative, which mirrors the car.
Shape ScaledShape(Shape shape, const forevervalidator::Vector3 &scale) {
    const auto scaled = [](Vec v, float x, float y, float z) {
        return Vec{static_cast<double>(static_cast<float>(v.x) * x),
                   static_cast<double>(static_cast<float>(v.y) * y),
                   static_cast<double>(static_cast<float>(v.z) * z)};
    };
    shape.center = scaled(shape.center, scale.x, scale.y, scale.z);
    const float largest = std::fabs(std::max({scale.x, scale.y, scale.z}));
    shape.radii = shape.sphere
            ? scaled(shape.radii, largest, largest, largest)
            : scaled(shape.radii, std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z));
    shape.inverseRadii = {1.0 / shape.radii.x, 1.0 / shape.radii.y, 1.0 / shape.radii.z};
    return shape;
}

CarShape ScaledCar(CarShape car, const forevervalidator::Vector3 &scale) {
    for (Shape &shape : car.shapes) shape = ScaledShape(shape, scale);
    car.radius *= std::max({std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)});
    car.bodyCenter = {car.bodyCenter.x * static_cast<double>(scale.x),
                      car.bodyCenter.y * static_cast<double>(scale.y),
                      car.bodyCenter.z * static_cast<double>(scale.z)};
    car.farthestReach = FarthestReach(car);
    return car;
}

bool SameSize(const forevervalidator::Vector3 &a, const forevervalidator::Vector3 &b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool UsualSize(const forevervalidator::Vector3 &scale) {
    return SameSize(scale, {1.0f, 1.0f, 1.0f});
}

// The race's own car and those a TMUnlimiter map can put in its place, by
// PhysicsSandboxStateView::carNumber.
std::vector<CarShape> CarsOf(const sandbox::PhysicsSandboxSceneView &scene) {
    std::vector<CarShape> cars{MakeCarShape(scene.carEllipsoids)};
    for (const sandbox::PhysicsSandboxOtherCar &other : scene.otherCars) {
        cars.push_back(MakeCarShape(other.carEllipsoids));
    }
    return cars;
}

// The cars in the sizes that one run needed so far.
class CarSizes {
public:
    const CarShape &Get(const std::vector<CarShape> &cars, std::uint32_t number,
                        const forevervalidator::Vector3 &scale) {
        const CarShape &usual = cars.at(number);
        if (UsualSize(scale)) return usual;
        for (const Sized &sized : cars_) {
            if (sized.number == number && SameSize(sized.scale, scale)) return sized.car;
        }
        return cars_.emplace_back(Sized{number, scale, ScaledCar(usual, scale)}).car;
    }

private:
    struct Sized {
        std::uint32_t number;
        forevervalidator::Vector3 scale;
        CarShape car;
    };
    std::deque<Sized> cars_;   // (references stay valid)
};

Surface MakeSurface(const std::vector<sandbox::PhysicsSandboxCollisionTriangle> &triangles) {
    Surface surface;
    surface.triangles.reserve(triangles.size());
    std::vector<Box> boxes;
    boxes.reserve(triangles.size());
    for (const auto &triangle : triangles) {
        const Triangle t{Of(triangle.a), Of(triangle.b), Of(triangle.c)};
        Box box;
        for (const Vec corner : {t.a, t.b, t.c}) {
            surface.box.Add(corner);
            box.Add(corner);
        }
        surface.triangles.push_back(t);
        boxes.push_back(box);
    }
    surface.sides.reserve(surface.triangles.size() * 10u);
    for (double Vec::*axis : {&Vec::x, &Vec::y, &Vec::z}) {
        for (const Box &box : boxes) surface.sides.push_back(box.minimum.*axis);
        for (const Box &box : boxes) surface.sides.push_back(box.maximum.*axis);
    }
    std::vector<Vec> backs;
    for (const Triangle &t : surface.triangles) {
        const Vec ab = t.b - t.a, ac = t.c - t.a, normal = Cross(ab, ac);
        const double length = std::sqrt(Dot(normal, normal));
        const bool isThin = !(length > 1e-4 * std::sqrt(Dot(ab, ab) * Dot(ac, ac)));
        backs.push_back(isThin ? Vec{0.0, 0.0, 0.0} : normal * (1.0 / length));
    }
    for (double Vec::*axis : {&Vec::x, &Vec::y, &Vec::z}) {
        for (const Vec &back : backs) surface.sides.push_back(back.*axis);
    }
    for (std::size_t i = 0; i < backs.size(); ++i) surface.sides.push_back(Dot(backs[i], surface.triangles[i].a));
    return surface;
}

Surface MakeSurface(const sandbox::PhysicsSandboxSceneView &scene,
                    const sandbox::PhysicsSandboxCheckpointTrigger &trigger) {
    Surface surface = MakeSurface(trigger.triangles);
    if (trigger.blockMotion >= 0) {
        surface.motion = scene.blockMotions.at(static_cast<std::size_t>(trigger.blockMotion));
    }
    return surface;
}

// Whether these axes make a mirror image, or nearly none.
bool Mirrors(Vec x, Vec y, Vec z) { return !(Dot(Cross(x, y), z) > 0.5); }

// Use the same signed unit-shape test on CPU and on the device.
double UnitTriangleDistance(Vec a, Vec b, Vec c, Vec radii) {
    return sandbox::car_trigger_distance::UnitTriangleDistance(
            {a.x, a.y, a.z}, {b.x, b.y, b.z}, {c.x, c.y, c.z},
            {radii.x, radii.y, radii.z});
}

// Finds the least distance from shapes to a surface that is below a limit.
// UnitTriangleDistance measures from a point of the shape to one of the
// triangle, or how deep that one is in the shape: never less than from the
// shape's centre to the triangle's box, less the shape's largest radius. So
// only triangles nearer than that count.
class NearestDistance {
public:
    explicit NearestDistance(double limit) : limit_(limit) {}

    // toUnit: a point into the shape's unit sphere space. mirrors: whether that
    // turns a triangle's front to its back.
    template <class ToUnit>
    void Add(Vec centre, Vec radii, const PlacedSurface &surface, bool mirrors, const ToUnit &toUnit) {
        const double radius = std::max({radii.x, radii.y, radii.z});
        double metres = limit_ + radius;
        if (surface.BoxDistanceTo(centre) > metres + kRounding) return;
        surface.ForEachTriangleWithin(metres, centre, mirrors, [&](Vec a, Vec b, Vec c) {
            const double distance = UnitTriangleDistance(toUnit(a), toUnit(b), toUnit(c), radii);
            nearest_ = std::min(nearest_, distance);
            limit_ = std::min(limit_, distance);
            metres = limit_ + radius;
        });
    }

    // Anything above the limit where there is none below it.
    double Metres() const { return nearest_; }

private:
    double limit_;
    double nearest_ = kFarthest;
};

double ExactDistance(const CarShape &car, const PlacedSurface &surface,
                     Vec position, Quat rotation, double limit) {
    NearestDistance nearest(limit);
    for (const Shape &shape : car.shapes) {
        const Vec center = position + Rotate(rotation, shape.center);
        const Quat orientation = rotation * shape.rotation;
        nearest.Add(center, shape.radii, surface, false, [&](Vec v) {
            return Scale(InverseRotate(orientation, v - center), shape.inverseRadii);
        });
    }
    return nearest.Metres();
}

// How far the car's shapes reach from its body centre along a unit
// direction (support function of the ellipsoids).
double Reach(const CarShape &car, Quat rotation, Vec direction) {
    const Vec local = InverseRotate(rotation, direction);
    double farthest = 0.0;
    for (const Shape &shape : car.shapes) {
        const Vec inShape = InverseRotate(shape.rotation, local);
        const Vec scaled = Scale(inShape, shape.radii);
        farthest = std::max(farthest, Dot(shape.center - car.bodyCenter, local) +
                                              std::sqrt(Dot(scaled, scaled)));
    }
    return farthest;
}

// A distance above the limit is only told to be above it.
double DistanceToSurface(const CarShape &car, const PlacedSurface &surface,
                         Vec position, Quat rotation, double limit = kFarthest) {
    if (surface.Empty()) return std::numeric_limits<double>::max();
    const double coarse = surface.BoxDistanceTo(position) - car.radius;
    if (coarse > kExactRange) return coarse;
    return ExactDistance(car, surface, position, rotation, limit);
}

// How far from its position a contact check looked for the car.
double AroundCheck(const CarShape &car, const sandbox::PhysicsSandboxContactCheck &check) {
    double farthest = 0.0;
    for (const Shape &shape : car.shapes) {
        if (shape.index >= check.shapes.size()) continue;
        const Vec offset = Of(check.shapes[shape.index].translation) - Of(check.position);
        farthest = std::max(farthest, std::sqrt(Dot(offset, offset)) +
                                              std::max({shape.radii.x, shape.radii.y, shape.radii.z}));
    }
    return farthest;
}

// At a contact check: each shape where the game looked for it (the wheels
// moved by their suspension and steering), as the GPU measures it.
double DistanceAtCheck(const CarShape &car, const PlacedSurface &surface,
                       const sandbox::PhysicsSandboxContactCheck &check, double around, double limit) {
    if (surface.Empty()) return std::numeric_limits<double>::max();
    // Nothing of the car is nearer to the trigger than this.
    const double least = surface.BoxDistanceTo(Of(check.position)) - around - kRounding;
    if (least > limit) return least;
    double coarse = std::numeric_limits<double>::max();
    for (const Shape &shape : car.shapes) {
        if (shape.index >= check.shapes.size()) continue;
        coarse = std::min(coarse, surface.BoxDistanceTo(Of(check.shapes[shape.index].translation)) -
                                          std::max({shape.radii.x, shape.radii.y, shape.radii.z}));
    }
    if (coarse > kExactRange) return coarse;
    NearestDistance nearest(limit);
    for (const Shape &shape : car.shapes) {
        if (shape.index >= check.shapes.size()) continue;
        const sandbox::PhysicsSandboxTransform &placed = check.shapes[shape.index];
        const Vec axisX = Of(placed.basisX);
        const Vec axisY = Of(placed.basisY);
        const Vec axisZ = Of(placed.basisZ);
        const Vec centre = Of(placed.translation);
        nearest.Add(centre, shape.radii, surface, Mirrors(axisX, axisY, axisZ), [&](Vec v) {
            const Vec d = v - centre;
            return Vec{Dot(axisX, d) * shape.inverseRadii.x, Dot(axisY, d) * shape.inverseRadii.y,
                       Dot(axisZ, d) * shape.inverseRadii.z};
        });
    }
    return nearest.Metres();
}

// A trigger the target may be measured to: a checkpoint's map slot, or
// none for a finish line.
struct TargetSurface {
    std::optional<std::uint32_t> slot;
    Surface surface;
    std::vector<sandbox::PhysicsSandboxCollisionTriangle> triangles;
    // Around walls: built the first time a run needs it.
    std::shared_ptr<std::once_flag> routeBuilt = std::make_shared<std::once_flag>();
    std::shared_ptr<std::shared_ptr<const AroundWallsDistance>> route =
            std::make_shared<std::shared_ptr<const AroundWallsDistance>>();
};

struct Geometry {
    std::vector<CarShape> cars;   // CarsOf
    std::vector<TargetSurface> targets;
    // Around walls only: the map's walls, and every trigger (not walls).
    double reach = 0.0;
    std::vector<sandbox::PhysicsSandboxCollisionTriangle> walls;
    std::vector<sandbox::PhysicsSandboxCollisionTriangle> triggers;

    const AroundWallsDistance &Route(const TargetSurface &target, unsigned threads = 0u) const {
        std::call_once(*target.routeBuilt, [&] {
            *target.route = AroundWallsDistance::Shared(
                    walls, target.triangles, triggers, cars.front().bodyRadius, reach, threads);
        });
        return **target.route;
    }

    // Every trigger's, side by side: the threads of one that is built have little to do for much of the time.
    void BuildRoutes() const {
        std::vector<const TargetSurface *> still;
        for (const TargetSurface &target : targets) {
            if (!target.surface.motion) still.push_back(&target);
        }
        const std::size_t cores = std::max(1u, std::thread::hardware_concurrency());
        const std::size_t count = std::min(still.size(), cores);
        if (count < 2u) return;
        std::atomic<std::size_t> next{0u};
        const auto build = [&] {
            for (std::size_t i; (i = next.fetch_add(1u)) < still.size();) {
                static_cast<void>(Route(*still[i], static_cast<unsigned>((cores + count - 1u) / count)));
            }
        };
        std::vector<std::future<void>> others;
        for (std::size_t i = 1u; i < count; ++i) others.push_back(std::async(std::launch::async, build));
        build();
        for (auto &other : others) other.get();
    }
};

// The same selectors as the Checkpoint time target.
struct DistanceSettings {
    std::int64_t minimumTimeMs = 0;
    std::int64_t maximumTimeMs = 0;
    bool finish = false;
    std::uint32_t checkpointIndex = 0u;  // zero-based within the lap
    std::uint32_t lap = 1u;
    std::optional<std::uint32_t> checkpointSlot;
    std::uint64_t eventIndex = 0u;
    // Around walls within this many metres of the trigger; 0 = straight.
    std::uint32_t reach = 0u;
};

// What a target is called by.
struct TargetEvent {
    bool finish = false;
    std::uint32_t checkpointIndex = 0u;
    std::uint32_t lap = 1u;
    std::optional<std::uint32_t> checkpointSlot;
    bool aroundWalls = false;
};

TargetEvent EventOf(const DistanceSettings &settings) {
    return {settings.finish, settings.checkpointIndex, settings.lap, settings.checkpointSlot, settings.reach != 0u};
}

std::string TargetName(const TargetEvent &settings) {
    std::string name = settings.finish
            ? std::string("the finish")
            : "checkpoint " + std::to_string(std::uint64_t{settings.checkpointIndex} + 1u);
    name += " of lap " + std::to_string(settings.lap);
    if (settings.checkpointSlot) {
        name += " (map slot " + std::to_string(*settings.checkpointSlot) + ")";
    }
    return name;
}

std::string TargetName(const DistanceSettings &settings) { return TargetName(EventOf(settings)); }

std::string DescribeDistance(const TargetEvent &target, double distance, std::uint32_t before, double timeMs) {
    std::ostringstream description;
    description.precision(6);
    if (distance < 0.0) {
        description << "Touches " << TargetName(target) << " without the game counting it ("
                    << -distance * 1000.0 << " mm in)";
    } else {
        description << (target.aroundWalls ? "Distance around walls to " : "Distance to ")
                    << TargetName(target) << ": "
                    << distance << " m";
    }
    description << CheckpointsBeforeText(before);
    description << " at " << FormatRaceTimeMilliseconds(timeMs);
    return description.str();
}

bool SlotPassed(const sandbox::PhysicsSandboxStateView &state,
                std::uint32_t slot) {
    return slot / 32u < state.passedCheckpointSlots.size() &&
           (state.passedCheckpointSlots[slot / 32u] >> (slot % 32u) & 1u) != 0u;
}

// Checkpoints (and finishes) still to come before the target can be
// reached: a run nearer in the race ranks first, then by distance.
std::uint32_t EventsBeforeTarget(const DistanceSettings &settings,
                                 const sandbox::PhysicsSandboxStateView &state) {
    const std::uint64_t perLap = std::uint64_t{state.checkpointsTotal} + 1u;
    const std::uint64_t target = (std::uint64_t{settings.lap} - 1u) * perLap +
            (settings.finish ? state.checkpointsTotal : settings.checkpointIndex);
    const std::uint64_t done = std::uint64_t{state.completedLaps} * perLap +
            state.currentLapCheckpoints;
    return target > done ? static_cast<std::uint32_t>(target - done) : 0u;
}

// Of a best like that: only a run that reaches the target too can be as good.
bool HasReached(const EvaluationSample &incumbent) { return incumbent.score < kNotReached * 0.5; }

class DistanceSession final : public IterationEvaluationSession {
public:
    DistanceSession(DistanceSettings settings,
                    std::shared_ptr<const Geometry> geometry)
        : settings_(settings), geometry_(std::move(geometry)) {}

    std::unique_ptr<IterationEvaluationSession> Clone() const override {
        return std::make_unique<DistanceSession>(*this);
    }

    bool IsComplete() const override { return reached_; }

    std::optional<EvaluationSample> Observe(
            const std::optional<sandbox::PhysicsSandboxStateView> &previous,
            const sandbox::PhysicsSandboxStateView &current) override {
        isUnsure_ = false;
        if (reached_) return std::nullopt;
        if (const auto reachMs = ReachTime(current)) {
            reached_ = true;
            return EvaluationSample{
                    *reachMs, *reachMs,
                    "Reached " + TargetName(settings_) + " at " +
                            FormatRaceTimeMilliseconds(*reachMs)};
        }
        if (!geometry_) return std::nullopt;
        const Vec position = Of(current.car.position);
        const Quat rotation{current.car.rotationX, current.car.rotationY,
                            current.car.rotationZ, current.car.rotationW};
        // Any map slot: the nearest checkpoint not taken yet this lap (all of
        // them once every one is taken).
        bool anyOpen = false;
        for (const TargetSurface &target : geometry_->targets) {
            anyOpen |= !target.slot || !SlotPassed(current, *target.slot);
        }
        const std::uint32_t before = EventsBeforeTarget(settings_, current);
        // Straight distances above this cannot be the candidate's sample
        // (scores are as coarse as 0.1 mm).
        const double sought = std::min(best_, incumbentScore_);
        double limit = settings_.reach == 0u
                ? sought - (kNotReached + before * kPerEvent) + 1e-3 : kFarthest;
        // The nearest trigger for the car in its size of then, its straight
        // distance from straightOf, around walls from the car's body at
        // position.
        const auto nearestFrom = [&](const CarShape &car, Vec position, Quat rotation, const auto &straightOf) {
            // Straight distances first: the way around walls is never
            // shorter, so only targets straight-nearer than the best way so
            // far are measured around walls (and have their graph built).
            thread_local std::vector<std::pair<double, std::size_t>> straight;
            straight.clear();
            for (std::size_t i = 0; i < geometry_->targets.size(); ++i) {
                const TargetSurface &target = geometry_->targets[i];
                if (anyOpen && target.slot && !settings_.checkpointSlot &&
                    SlotPassed(current, *target.slot)) {
                    continue;
                }
                straight.push_back({straightOf(target), i});
                if (settings_.reach == 0u) limit = std::min(limit, straight.back().first);
            }
            double distance = std::numeric_limits<double>::max();
            if (settings_.reach == 0u) {
                for (const auto &[length, index] : straight) distance = std::min(distance, length);
                return distance;
            }
            std::sort(straight.begin(), straight.end());
            const Vec body = position + Rotate(rotation, car.bodyCenter);
            memories_.resize(geometry_->targets.size());
            // The path starts at the sphere; the car's body reaches farther
            // towards where it first bends (or the trigger).
            const auto fromCar = [&](double length, const AroundWallsDistance::Path &path) {
                const Vec toward = Of(path.via) - body;
                const double span = std::sqrt(Dot(toward, toward));
                const double reach = span > 1e-9
                        ? Reach(car, rotation, toward * (1.0 / span))
                        : car.bodyRadius;
                const double around = path.length -
                        std::min(span, std::max(0.0, reach - car.bodyRadius));
                return std::max(length, around);
            };
            // How far is not worked out of a way that is too long however
            // far: only that it is at least so much, until it matters.
            const double mostReach = std::max(0.0, car.farthestReach - car.bodyRadius);
            double openLength = 0.0;
            AroundWallsDistance::Path openPath;
            double openLeast = kFarthest;   // (none open)
            const auto settle = [&] {
                if (openLeast != kFarthest) distance = std::min(distance, fromCar(openLength, openPath));
                openLeast = kFarthest;
            };
            for (const auto &[length, index] : straight) {
                if (openLeast != kFarthest) {
                    if (length >= std::max(openLength, openPath.length)) break;
                    if (length >= openLeast) settle();
                }
                if (length >= distance) break;
                // The ways around walls are found once, so not to a trigger
                // that moves.
                if (geometry_->targets[index].surface.motion) {
                    distance = length;
                    continue;
                }
                const auto path = geometry_->Route(geometry_->targets[index])
                                          .PathTo({static_cast<float>(body.x),
                                                   static_cast<float>(body.y),
                                                   static_cast<float>(body.z)},
                                                  memories_[index]);
                // Near a trigger in plain sight, the exact distance.
                if (path.inSight && length <= kExactRange) {
                    distance = std::min(distance, length);
                    continue;
                }
                settle();
                const double least = std::max(length, path.length - mostReach);
                if (ScoreAt(before, least) > sought) {
                    openLength = length;
                    openPath = path;
                    openLeast = least;
                } else {
                    distance = std::min(distance, fromCar(length, path));
                }
            }
            distance = std::min(distance, openLeast);
            return distance;
        };
        // Measured where the game looked for the car's contacts this tick
        // (each substep's, before its bounce, with the wheels where the
        // suspension and steering had them): at the tick's end, a touch can
        // show that the game never saw. At the end when the simulation does
        // not list them, or when the tick takes a checkpoint (which triggers
        // count changed within it), as the GPU does.
        const bool slotsKept = !previous || previous->passedCheckpointSlots == current.passedCheckpointSlots;
        double distance = std::numeric_limits<double>::max();
        if (!current.contactChecks.empty() && slotsKept) {
            for (const sandbox::PhysicsSandboxContactCheck &check : current.contactChecks) {
                const CarShape &car = sizes_.Get(geometry_->cars, check.carNumber, check.carScale);
                const double around = AroundCheck(car, check);
                distance = std::min(distance, nearestFrom(
                        car, Of(check.position), {check.rotationX, check.rotationY, check.rotationZ, check.rotationW},
                        [&](const TargetSurface &target) {
                            return DistanceAtCheck(car, {target.surface, check.blockClockMs}, check, around, limit);
                        }));
            }
        } else {
            const CarShape &car = sizes_.Get(geometry_->cars, current.carNumber, current.carScale);
            distance = nearestFrom(car, position, rotation, [&](const TargetSurface &target) {
                return DistanceToSurface(car, {target.surface, current.blockClockMs}, position, rotation, limit);
            });
        }
        isUnsure_ = std::any_of(memories_.begin(), memories_.end(), [](const auto &memory) { return memory.isUnsure; });
        if (isUnsure_) {
            ForgetMemory();
            return std::nullopt;
        }
        // (no trigger face the car could meet from here: inside one)
        if (distance == std::numeric_limits<double>::max()) return std::nullopt;
        // (below 0: overlapping without the game counting it, deeper better)
        const double score = ScoreAt(before, distance);
        // Only the best moment can be the candidate's sample.
        if (score >= best_ || score > incumbentScore_) return std::nullopt;
        best_ = score;
        const double time = static_cast<double>(current.timeMs);
        return EvaluationSample{score, time, EvaluationDescription::Later(
                [target = EventOf(settings_), distance, before, time] {
                    return DescribeDistance(target, distance, before, time);
                })};
    }

    std::optional<EvaluationSample> ObserveForImprovement(
            const std::optional<sandbox::PhysicsSandboxStateView> &previous,
            const sandbox::PhysicsSandboxStateView &current,
            const EvaluationSample &incumbent) override {
        isUnsure_ = false;
        if (HasReached(incumbent) && !ReachTime(current)) return std::nullopt;
        incumbentScore_ = incumbent.score;
        std::optional<EvaluationSample> sample = Observe(previous, current);
        incumbentScore_ = std::numeric_limits<double>::infinity();
        return sample;
    }

    // Around walls, a way remembers the node of the one before.
    bool MissesTicks() const override { return settings_.reach != 0u; }
    void KeepMemory() override { keptMemories_ = memories_; }
    void RecallMemory() override { memories_ = keptMemories_; }
    void ForgetMemory() override {
        AroundWallsDistance::Memory unknown;
        unknown.isUnknown = true;
        memories_.assign(geometry_ ? geometry_->targets.size() : 0u, unknown);
    }
    bool IsUnsure() const override { return isUnsure_; }
    bool IsMemoryUnknown() const override {
        return std::any_of(memories_.begin(), memories_.end(), [](const auto &memory) { return memory.isUnknown; });
    }

    bool MayImproveNext(const sandbox::PhysicsSandboxStateView &state,
                        const EvaluationSample &incumbent) const override {
        if (settings_.reach != 0u) {
            const double sought = MetresOf(state, incumbent);
            const std::optional<double> nearest = NearestAround(state, BodyCenter(state), TickReach(state), sought);
            return !nearest || *nearest <= sought;
        }
        const std::uint32_t before = EventsBeforeTarget(settings_, state);
        const auto isTooFar = [&](const std::optional<double> &nearest) {
            return nearest && ScoreAt(before, *nearest) > incumbent.score;
        };
        // (most ticks are far off: seen from the place measured last)
        const double metres = TickReach(state);
        return !isTooFar(NearestWithin(state, metres, true)) && !isTooFar(NearestWithin(state, metres));
    }

    std::size_t TicksWithoutImprovement(const sandbox::PhysicsSandboxStateView &state,
                                        const EvaluationSample &incumbent) const override {
        const double sought = MetresOf(state, incumbent);
        const std::optional<double> nearest = settings_.reach != 0u
                ? NearestAround(state, BodyCenter(state), kBodyRoom, sought)
                : NearestWithin(state, TickReach(state) + kBodyRoom);   // (too many would run again)
        if (!nearest) return 0u;
        const double metres = *nearest - sought;
        const Vec speed = Of(state.car.linearSpeed);
        const double perTick = 0.02 + 0.0101 * std::sqrt(Dot(speed, speed));
        return metres > 0.0 ? static_cast<std::size_t>(std::min(metres / perTick, 1e6)) : 0u;
    }

    bool MissedImprovement(const sandbox::PhysicsSandboxStateView &previous,
                           const sandbox::PhysicsSandboxStateView &current,
                           const EvaluationSample &incumbent) const override {
        const Vec moved = Of(current.car.position) - Of(previous.car.position);
        if (Dot(moved, moved) > Square(TickReach(previous)) || current.respawnCount != previous.respawnCount ||
            current.carNumber != previous.carNumber || !SameSize(current.carScale, previous.carScale) ||
            ReachTime(current)) {
            return true;
        }
        if (settings_.reach != 0u) {
            if (!current.acceptedCheckpointEvents.empty()) return true;
            // The body went no farther than this between the two states, so
            // it was never farther than half of it from the middle.
            const double halfWay = 0.5 * (std::max(TickReach(previous), TickReach(current)) - kBodyRoom);
            const Vec from = BodyCenter(previous);
            const Vec to = BodyCenter(current);
            const Vec way = to - from;
            if (Dot(way, way) > Square(2.0 * halfWay + kBodyRoom)) return true;
            const double sought = MetresOf(current, incumbent);
            const std::optional<double> nearest = NearestAround(current, (from + to) * 0.5, halfWay + kBodyRoom, sought);
            return !nearest || *nearest <= sought;
        }
        if (current.acceptedCheckpointEvents.empty()) return false;
        // A tick that takes a checkpoint changes what counts, and can be
        // measured at its end.
        const std::optional<double> before = NearestWithin(previous, TickReach(previous));
        const std::optional<double> after = NearestWithin(current, kRounding);
        return !before || !after ||
               ScoreAt(EventsBeforeTarget(settings_, current), std::min(*before, *after)) <= incumbent.score;
    }

private:
    static double Square(double value) { return value * value; }

    static double ScoreAt(std::uint32_t before, double distance) {
        return kNotReached + before * kPerEvent + distance;
    }

    // More than the car turning and the wheels' travel come to in a tick.
    static constexpr double kBodyRoom = 1.0;

    // Farther than the car's shapes get in the next tick (10 ms): its way at
    // this speed, or 5 m/s more, and that room.
    static double TickReach(const sandbox::PhysicsSandboxStateView &state) {
        const Vec speed = Of(state.car.linearSpeed);
        return kBodyRoom + 0.0101 * (std::sqrt(Dot(speed, speed)) + 5.0);
    }

    // The distance that is as good as the incumbent from this state on.
    double MetresOf(const sandbox::PhysicsSandboxStateView &state, const EvaluationSample &incumbent) const {
        return incumbent.score - ScoreAt(EventsBeforeTarget(settings_, state), 0.0);
    }

    Vec BodyCenter(const sandbox::PhysicsSandboxStateView &state) const {
        return Of(state.car.position) +
               Rotate({state.car.rotationX, state.car.rotationY, state.car.rotationZ, state.car.rotationW},
                      geometry_->cars.at(state.carNumber).bodyCenter);
    }

    // Around walls, no trigger is nearer than this to the car while its body
    // centre is so near the point. Where it is more than the metres sought,
    // how much more may be left open.
    std::optional<double> NearestAround(const sandbox::PhysicsSandboxStateView &state, Vec body, double metres,
                                        double sought) const {
        if (!geometry_ || !UsualSize(state.carScale)) return std::nullopt;
        const CarShape &car = geometry_->cars.at(state.carNumber);
        double nearest = std::numeric_limits<double>::max();
        for (const TargetSurface &target : geometry_->targets) {
            if (target.surface.motion) return std::nullopt;
            double least = target.surface.box.DistanceTo(body) - car.farthestReach - metres;
            if (least <= sought) {
                least = std::max(least, geometry_->Route(target).LeastLength(body.x, body.y, body.z) -
                                                std::max(0.0, car.farthestReach - car.bodyRadius) - metres);
            }
            nearest = std::min(nearest, least);
        }
        // (a distance below 0 is how deep the car is in the trigger, which no way around walls bounds)
        return nearest > 0.1 ? std::optional<double>(nearest) : std::nullopt;
    }

    // No trigger is nearer than this to the car within so many metres of the
    // state's place (0 at least). None: its ways around walls, its own
    // movement or the car's size would count, or the car could touch it.
    // Roughly: from the place measured last, which gives less.
    std::optional<double> NearestWithin(const sandbox::PhysicsSandboxStateView &state, double metres,
                                        bool roughly = false) const {
        if (settings_.reach != 0u || !geometry_ || !UsualSize(state.carScale)) return std::nullopt;
        const Vec position = Of(state.car.position);
        double nearest = std::numeric_limits<double>::max();
        if (roughly) {
            if (!measured_) return std::nullopt;
            const Vec moved = position - measured_->position;
            nearest = measured_->nearest - std::sqrt(Dot(moved, moved)) - kRounding;
        } else {
            for (const TargetSurface &target : geometry_->targets) {
                if (target.surface.motion) return std::nullopt;
                nearest = std::min(nearest, target.surface.box.DistanceTo(position));
            }
            measured_ = Measured{position, nearest};
        }
        nearest -= geometry_->cars.at(state.carNumber).radius + metres;
        // (a distance below 0 is how deep the car is in the trigger)
        return nearest > 0.1 ? std::optional<double>(nearest) : std::nullopt;
    }

    // As the Checkpoint time target selects and times events: the tick of the
    // event, the finish's too (as GPUs time it; Precise finish time is the
    // target that times a finish within its tick).
    std::optional<double> ReachTime(
            const sandbox::PhysicsSandboxStateView &current) const {
        for (const auto &event : current.acceptedCheckpointEvents) {
            if (event.tick != current.tick || event.timeMs != current.timeMs ||
                event.finish != settings_.finish || event.lap != settings_.lap ||
                (!settings_.finish &&
                 event.checkpointIndex != settings_.checkpointIndex) ||
                (settings_.checkpointSlot &&
                 event.checkpointSlot != *settings_.checkpointSlot) ||
                (settings_.eventIndex != 0u &&
                 event.eventIndex != settings_.eventIndex)) {
                continue;
            }
            return static_cast<double>(event.timeMs);
        }
        return std::nullopt;
    }

    DistanceSettings settings_;
    std::shared_ptr<const Geometry> geometry_;
    // Around walls: what each target's last query leaves the next.
    std::vector<AroundWallsDistance::Memory> memories_;
    std::vector<AroundWallsDistance::Memory> keptMemories_;
    CarSizes sizes_;
    // How near the triggers' boxes were to a place.
    struct Measured {
        Vec position;
        double nearest;
    };
    mutable std::optional<Measured> measured_;
    bool isUnsure_ = false;
    double best_ = std::numeric_limits<double>::infinity();
    // Of ObserveForImprovement: worse ones need not be told.
    double incumbentScore_ = std::numeric_limits<double>::infinity();
    bool reached_ = false;
};

class DistanceEvaluator final : public IterationEvaluator {
public:
    explicit DistanceEvaluator(DistanceSettings settings)
        : settings_(settings) {}

    void BindScene(const sandbox::PhysicsSandbox &scene) override {
        auto view = scene.ReadScene();
        if (!view) {
            throw std::runtime_error("the map's triggers could not be read");
        }
        auto geometry = std::make_shared<Geometry>();
        geometry->cars = CarsOf(view.Value());
        for (const auto &trigger : view.Value().checkpointTriggers) {
            const bool finishLine =
                    trigger.role !=
                    sandbox::PhysicsSandboxCheckpointTriggerRole::Checkpoint;
            if (settings_.finish != finishLine ||
                (settings_.checkpointSlot &&
                 trigger.checkpointSlot != *settings_.checkpointSlot)) {
                continue;
            }
            TargetSurface target;
            target.slot = finishLine ? std::nullopt
                                     : std::optional<std::uint32_t>(trigger.checkpointSlot);
            target.surface = MakeSurface(view.Value(), trigger);
            if (settings_.reach != 0u) target.triangles = trigger.triangles;
            geometry->targets.push_back(std::move(target));
        }
        if (settings_.reach != 0u) {
            geometry->reach = settings_.reach;
            // What moves is no wall: the ways are found once.
            std::copy_if(view.Value().collisionTriangles.begin(), view.Value().collisionTriangles.end(),
                         std::back_inserter(geometry->walls),
                         [](const auto &triangle) { return triangle.blockMotion < 0; });
            for (const auto &trigger : view.Value().checkpointTriggers) {
                if (trigger.blockMotion >= 0) continue;
                geometry->triggers.insert(geometry->triggers.end(),
                                          trigger.triangles.begin(),
                                          trigger.triangles.end());
            }
        }
        if (geometry->targets.empty()) {
            throw std::invalid_argument(
                    "this map has no " + TargetName(settings_));
        }
        geometry_ = std::move(geometry);
    }

    void CompleteGpuEvaluator(sandbox::PhysicsSandboxCudaEvaluator &gpu) const override {
        auto *distance = std::get_if<sandbox::PhysicsSandboxCudaDistanceEvaluator>(&gpu);
        if (distance == nullptr || settings_.reach == 0u || !geometry_) return;
        // One table per target trigger, in the map's order, as the GPU
        // lists them.
        distance->aroundWalls.clear();
        geometry_->BuildRoutes();
        for (const TargetSurface &target : geometry_->targets) {
            distance->aroundWalls.push_back(target.surface.motion ? nullptr : geometry_->Route(target).GpuTable());
        }
    }

    EvaluationPlan Plan(std::int64_t simulationHorizonMs,
                        std::int64_t earliestMutationTimeMs,
                        std::uint32_t tickDurationMs) const override {
        static_cast<void>(tickDurationMs);
        static_cast<void>(simulationHorizonMs);
        return {std::max(settings_.minimumTimeMs, earliestMutationTimeMs),
                settings_.maximumTimeMs};
    }

    std::unique_ptr<IterationEvaluationSession> CreateSession()
            const override {
        return std::make_unique<DistanceSession>(settings_, geometry_);
    }

    bool ReadsContactChecks() const override { return true; }
    bool PassesOnDriveOnly() const override { return true; }
    bool ReadsDriveOnlyAgainst(const EvaluationSample &incumbent) const override { return HasReached(incumbent); }

    bool IsBetter(const EvaluationSample &iteration,
                  const EvaluationSample &incumbent) const override {
        return iteration.score < incumbent.score;
    }

    // Once a run reaches the target, later reaches cannot beat it.
    std::optional<double> LatestImprovingTimeMs(
            const EvaluationSample &incumbent) const override {
        if (!HasReached(incumbent)) return std::nullopt;
        return incumbent.timeMs;
    }

private:
    DistanceSettings settings_;
    std::shared_ptr<const Geometry> geometry_;
};

std::optional<DistanceSettings> ParseSettings(const OptionSettings &settings) {
    const auto minimum = ReadTimeSetting(settings, "minTimeMs");
    const auto maximum = ReadTimeSetting(settings, "maxTimeMs");
    const std::string &type = settings.at("eventType");
    const auto ordinal = ParseUnsignedDecimal32(settings.at("checkpointIndex"));
    const auto lap = ParseUnsignedDecimal32(settings.at("lap"));
    const std::string &slotText = settings.at("checkpointSlot");
    const auto slot = slotText == "-1" ? std::optional<std::uint32_t>()
                                       : ParseUnsignedDecimal32(slotText);
    const auto eventIndex = ParseUnsignedDecimal64(settings.at("eventIndex"));
    const std::string &route = settings.at("route");
    const auto reach = ParseUnsignedDecimal32(settings.at("reach"));
    if (!minimum || !maximum || !ordinal || *ordinal == 0u || !lap ||
        *lap == 0u || (slotText != "-1" && !slot) || !eventIndex ||
        (type != "finish" && type != "checkpoint") ||
        (route != "straight" && route != "around") || !reach ||
        *reach == 0u || *reach > kMaximumReach) {
        return std::nullopt;
    }
    return DistanceSettings{*minimum, *maximum, type == "finish",
                            *ordinal - 1u, *lap, slot, *eventIndex,
                            route == "around" ? *reach : 0u};
}

}  // namespace

struct CarTriggerDistances::Data {
    struct Gate {
        int slot = kFinish;
        Surface surface;
    };
    std::vector<CarShape> cars;   // CarsOf, and each one's wheels
    std::vector<std::array<std::int32_t, 4>> wheels;
    std::vector<Gate> gates;

    static bool Selects(int request, int slot) noexcept {
        return request == slot || (request == kAnyCheckpoint && slot >= 0);
    }
};

CarTriggerDistances::CarTriggerDistances(std::shared_ptr<const Data> data)
    : data_(std::move(data)) {}

std::shared_ptr<const CarTriggerDistances> CarTriggerDistances::Prepare(
        const sandbox::PhysicsSandboxSceneView &scene) {
    auto data = std::make_shared<Data>();
    data->cars = CarsOf(scene);
    data->wheels.push_back(scene.carWheelShapes);
    for (const auto &other : scene.otherCars) data->wheels.push_back(other.carWheelShapes);
    for (const auto &trigger : scene.checkpointTriggers) {
        if (trigger.triangles.empty()) continue;
        int slot = kFinish;
        if (trigger.role == sandbox::PhysicsSandboxCheckpointTriggerRole::Checkpoint) {
            if (trigger.checkpointSlot > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) continue;
            slot = static_cast<int>(trigger.checkpointSlot);
        }
        data->gates.push_back({slot, MakeSurface(scene, trigger)});
    }
    return std::shared_ptr<const CarTriggerDistances>(new CarTriggerDistances(std::move(data)));
}

bool CarTriggerDistances::Has(int slot) const noexcept {
    return !data_->cars.front().shapes.empty() &&
           std::any_of(data_->gates.begin(), data_->gates.end(), [slot](const Data::Gate &gate) {
               return Data::Selects(slot, gate.slot);
           });
}

std::optional<double> CarTriggerDistances::Measure(
        int slot, const sandbox::PhysicsSandboxStateView &state, double enough) const {
    const Vec position = Of(state.car.position);
    const Quat rotation{state.car.rotationX, state.car.rotationY,
                        state.car.rotationZ, state.car.rotationW};
    const CarShape &car = data_->cars.at(state.carNumber);
    const auto &wheels = data_->wheels.at(state.carNumber);
    // The shapes where they are. A wheel's transform is the tick's actual
    // suspension/steer pose in body space, not the shape at rest.
    struct Placed {
        Vec centre;
        Vec radii;
        double radius = 0.0;
        // Of a wheel its axes, of the others the orientation.
        bool isWheel = false;
        Vec ax, ay, az;
        Quat back;
        Vec inverseRadii;
        double least = 0.0;   // no triangle of the gate is nearer
    };
    thread_local std::vector<Placed> placed;
    placed.clear();
    for (const Shape &usual : car.shapes) {
        const Shape shape = UsualSize(state.carScale) ? usual : ScaledShape(usual, state.carScale);
        const auto wheel = std::find(wheels.begin(), wheels.end(), static_cast<std::int32_t>(shape.index));
        Placed &at = placed.emplace_back();
        if (wheel == wheels.end()) {
            const Quat orientation = rotation * shape.rotation;
            at.centre = position + Rotate(rotation, shape.center);
            at.radii = shape.radii;
            at.inverseRadii = shape.inverseRadii;
            at.back = {-orientation.x, -orientation.y, -orientation.z, orientation.w};
        } else {
            const auto &moving = state.wheelShapes[static_cast<std::size_t>(wheel - wheels.begin())];
            at.radii = {std::fabs(moving.radii.x), std::fabs(moving.radii.y), std::fabs(moving.radii.z)};
            at.isWheel = true;
            at.centre = position + Rotate(rotation, Of(moving.onBody.translation));
            at.ax = Rotate(rotation, Of(moving.onBody.basisX));
            at.ay = Rotate(rotation, Of(moving.onBody.basisY));
            at.az = Rotate(rotation, Of(moving.onBody.basisZ));
        }
        at.radius = std::max({at.radii.x, at.radii.y, at.radii.z});
    }
    double best = std::numeric_limits<double>::max();
    // Which shape is the nearest does not depend on the order, but the sooner
    // it comes the fewer triangles the others are measured to. (A wheel without
    // a size ends it all, unless the car was found in the trigger before.)
    const bool hasAllWheels = std::none_of(placed.begin(), placed.end(), [](const Placed &at) {
        return at.isWheel && !(at.radii.x > 0.0 && at.radii.y > 0.0 && at.radii.z > 0.0);
    });
    // The nearest trigger first: a map may have a hundred finishes, and all but
    // one or two are then too far away as a whole.
    double carReach = 0.0;
    for (const Placed &at : placed) {
        const Vec from = at.centre - position;
        carReach = std::max(carReach, std::sqrt(Dot(from, from)) + at.radius);
    }
    thread_local std::vector<double> gateLeast;
    gateLeast.assign(std::max<std::size_t>(data_->gates.size(), 1u), 0.0);
    std::size_t nearestGate = 0u;
    if (hasAllWheels) {
        double nearest = kFarthest;
        for (std::size_t index = 0u; index < data_->gates.size(); ++index) {
            const auto &gate = data_->gates[index];
            if (!Data::Selects(slot, gate.slot)) continue;
            gateLeast[index] = PlacedSurface(gate.surface, state.blockClockMs).BoxDistanceTo(position) - carReach - kRounding;
            if (gateLeast[index] < nearest) {
                nearest = gateLeast[index];
                nearestGate = index;
            }
        }
    }
    const auto gateAt = [&](std::size_t turn) {
        return turn == 0u ? nearestGate : turn <= nearestGate ? turn - 1u : turn;
    };
    if (hasAllWheels && enough < gateLeast[nearestGate]) {
        // Mostly the car is far from it. Only that it sees a trigger's front
        // has to be sure then, or there is no distance.
        for (std::size_t turn = 0u; turn < data_->gates.size(); ++turn) {
            const auto &gate = data_->gates[gateAt(turn)];
            if (!Data::Selects(slot, gate.slot)) continue;
            const PlacedSurface surface(gate.surface, state.blockClockMs);
            for (const Placed &at : placed) {
                if (!(at.isWheel && Mirrors(at.ax, at.ay, at.az)) && surface.ShowsFrontTo(at.centre))
                    return gateLeast[nearestGate];
            }
        }
    }
    for (std::size_t turn = 0u; turn < data_->gates.size(); ++turn) {
        const std::size_t index = gateAt(turn);
        const auto &gate = data_->gates[index];
        if (!Data::Selects(slot, gate.slot) || (hasAllWheels && gateLeast[index] >= best)) continue;
        const PlacedSurface surface(gate.surface, state.blockClockMs);
        for (Placed &at : placed) at.least = surface.BoxDistanceTo(at.centre) - at.radius;
        if (hasAllWheels) {
            for (std::size_t i = 1u; i < placed.size(); ++i) {
                for (std::size_t k = i; k != 0u && placed[k].least < placed[k - 1u].least; --k)
                    std::swap(placed[k], placed[k - 1u]);
            }
        }
        for (const Placed &at : placed) {
            if (at.isWheel && !(at.radii.x > 0.0 && at.radii.y > 0.0 && at.radii.z > 0.0)) return std::nullopt;
            if (at.least >= best) continue;
            double metres = best + at.radius;
            const bool mirrors = at.isWheel && Mirrors(at.ax, at.ay, at.az);
            const auto measure = [&](const auto &toUnit) {
                surface.ForEachTriangleWithin(metres, at.centre, mirrors, [&](Vec a, Vec b, Vec c) {
                    best = std::min(best, UnitTriangleDistance(toUnit(a), toUnit(b), toUnit(c), at.radii));
                    metres = best + at.radius;
                });
            };
            if (at.isWheel) {
                measure([&](Vec v) {
                    const Vec offset = v - at.centre;
                    return Vec{Dot(at.ax, offset) / at.radii.x, Dot(at.ay, offset) / at.radii.y,
                               Dot(at.az, offset) / at.radii.z};
                });
            } else {
                measure([&](Vec v) { return Scale(Rotate(at.back, v - at.centre), at.inverseRadii); });
            }
            if (best <= 0.0) return 0.0;
        }
    }
    // A one-sided trigger only measures the side the game's shape meets.
    return best < std::numeric_limits<double>::max() ? std::optional<double>(best) : std::nullopt;
}

double CarDistanceToTriangles(
        const std::vector<sandbox::PhysicsSandboxEllipsoid> &carEllipsoids,
        const std::vector<sandbox::PhysicsSandboxCollisionTriangle> &triangles,
        const sandbox::PhysicsSandboxCarState &car, const forevervalidator::Vector3 &carScale) {
    const Surface surface = MakeSurface(triangles);
    const CarShape usual = MakeCarShape(carEllipsoids);
    return std::max(0.0, DistanceToSurface(UsualSize(carScale) ? usual : ScaledCar(usual, carScale),
                                           {surface, 0u},
                                           Of(car.position),
                                           {car.rotationX, car.rotationY,
                                            car.rotationZ, car.rotationW}));
}

std::optional<DistanceTargetMiss> DistanceTargetMissOf(double score) {
    if (!(score >= kNotReached * 0.5)) return std::nullopt;
    const double rest = score - kNotReached;
    const double before = std::max(0.0, std::floor((rest + 1000.0) / kPerEvent));
    return DistanceTargetMiss{static_cast<std::uint32_t>(std::min(before, 4294967295.0)), rest - before * kPerEvent};
}

std::string CheckpointsBeforeText(std::uint32_t before) {
    if (before == 0u) return {};
    return " (" + std::to_string(before) + (before == 1u ? " checkpoint before it)" : " checkpoints before it)");
}

OptionSettings DefaultDistanceTargetOptionSettings() {
    return {{"minTimeMs", "1000"},
            {"maxTimeMs", "6000"},
            {"eventType", "checkpoint"},
            {"checkpointIndex", "1"},
            {"lap", "1"},
            {"checkpointSlot", "-1"},
            {"eventIndex", "0"},
            {"route", "straight"},
            {"reach", "32"}};
}

std::optional<std::string> ValidateDistanceTargetOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto keyError = ValidateOptionSettingKeys(
                settings, DefaultDistanceTargetOptionSettings())) {
        return keyError;
    }
    const auto parsed = ParseSettings(settings);
    if (!parsed) {
        return kUnreadableSetting;
    }
    return ValidateTimeWindow(parsed->minimumTimeMs,
                              parsed->maximumTimeMs,
                              tickDurationMs,
                              "the minimum time",
                              true);
}

std::unique_ptr<IterationEvaluator> CreateDistanceTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error = ValidateDistanceTargetOptionSettings(
                settings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return std::make_unique<DistanceEvaluator>(*ParseSettings(settings));
}

}  // namespace forevertas
