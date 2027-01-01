#ifndef FOREVERTAS_EVALUATORS_BOX_AXES_H
#define FOREVERTAS_EVALUATORS_BOX_AXES_H

#include <array>
#include <cmath>

namespace forevertas {

// The directions of a turned box's own x, y and z on the map (unit vectors).
using BoxAxes = std::array<std::array<double, 3>, 3>;

// Angles in degrees, as a car pose's: the roll about z, then the pitch about
// x, then the yaw about y. Quarter turns are exact.
inline BoxAxes BoxAxesFromDegrees(double yaw, double pitch, double roll) {
    struct Turn {
        double sine;
        double cosine;
        explicit Turn(double degrees) {
            const double radians = degrees * (3.14159265358979323846 / 180.0);
            const auto exact = [](double value) { return std::abs(value) < 1e-15 ? 0.0 : value; };
            sine = exact(std::sin(radians));
            cosine = exact(std::cos(radians));
        }
    };
    const Turn y(yaw), p(pitch), r(roll);
    return {{{y.cosine * r.cosine + y.sine * p.sine * r.sine,
              p.cosine * r.sine,
              y.cosine * p.sine * r.sine - y.sine * r.cosine},
             {y.sine * p.sine * r.cosine - y.cosine * r.sine,
              p.cosine * r.cosine,
              y.sine * r.sine + y.cosine * p.sine * r.cosine},
             {y.sine * p.cosine, -p.sine, y.cosine * p.cosine}}};
}

inline double AlongAxis(const std::array<double, 3> &axis, double x, double y, double z) {
    return axis[0] * x + axis[1] * y + axis[2] * z;
}

}  // namespace forevertas

#endif
