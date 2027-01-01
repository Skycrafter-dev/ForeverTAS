#ifndef FOREVERTAS_APP_SEARCH_CLI_TRIGGERS_H
#define FOREVERTAS_APP_SEARCH_CLI_TRIGGERS_H

#include "app/map_trigger_polygon.h"
#include "ascii_case.h"
#include "conditions/condition_program.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

#include <array>
#include <cctype>
#include <cmath>
#include <set>
#include <stdexcept>
#include <utility>

namespace forevertas::app::search_cli_triggers {

// Decode only request-local JSON. Never consult desktop settings, the file
// system, or any map profile. Both the condition and target use this value.
inline ConditionTriggers Parse(const QJsonValue &value) {
    constexpr qsizetype maxTriggers = 256, maxCornersPerShape = 256, maxTotalCorners = 4096;
    constexpr double maxCoordinate = 10000000., minDimension = .001;
    const auto fail = [](const QString &where, const QString &why) -> void {
        throw std::invalid_argument((where + QStringLiteral(": ") + why).toStdString());
    };
    const QString root = QStringLiteral("condition_triggers");
    if (!value.isArray() || value.toArray().size() > maxTriggers)
        fail(root, QStringLiteral("expected an array with at most 256 entries"));
    const auto entries = value.toArray();
    ConditionTriggers out;
    out.reserve(std::size_t(entries.size()));
    std::set<std::string> seen;
    qsizetype totalCorners = 0;
    for (qsizetype index = 0; index < entries.size(); ++index) {
        const auto row = entries.at(index);
        const auto where = root + QStringLiteral("[%1]").arg(index);
        if (!row.isObject()) fail(where, QStringLiteral("expected an object"));
        const auto obj = row.toObject();
        const auto kind = obj.value(QStringLiteral("kind")).toString();
        QStringList keys{QStringLiteral("kind"), QStringLiteral("name")};
        if (kind == QStringLiteral("box")) keys << QStringLiteral("center") << QStringLiteral("size");
        else if (kind == QStringLiteral("shape"))
            keys << QStringLiteral("origin") << QStringLiteral("plane") << QStringLiteral("depth") << QStringLiteral("vertices");
        else if (kind == QStringLiteral("pose")) keys << QStringLiteral("position");
        else fail(where, QStringLiteral("kind must be box, shape or pose"));
        for (auto it = obj.begin(); it != obj.end(); ++it)
            if (!keys.contains(it.key()) && !(kind == QStringLiteral("box") && it.key() == QStringLiteral("angles"))) fail(where, QStringLiteral("unknown key ") + it.key());
        for (const auto &key : keys)
            if (!obj.contains(key)) fail(where, QStringLiteral("missing ") + key);

        ConditionTrigger t;
        const auto name = obj.value(QStringLiteral("name"));
        if (!name.isString() || name.toString().trimmed().isEmpty())
            fail(where, QStringLiteral("name must be nonempty text"));
        t.name = name.toString().toStdString();
        if (t.name.size() > 256u) fail(where, QStringLiteral("name exceeds 256 UTF-8 bytes"));
        std::string canonical;
        for (const unsigned char ch : t.name) {
            if (ch < 32u || ch == 127u) fail(where, QStringLiteral("name contains a control character"));
            if (!std::isspace(ch)) canonical.push_back(AsciiToLower(static_cast<char>(ch)));
        }
        // The native condition resolver compares case/space-insensitive IDs.
        // Never allow array order to quietly pick between colliding entries.
        if (!seen.insert(canonical).second) fail(where, QStringLiteral("ambiguous trigger name"));
        const auto number = [&](QJsonValue v, const QString &field, bool dimension) {
            const double n = v.toDouble();
            if (!v.isDouble() || !std::isfinite(n) || std::abs(n) > maxCoordinate || (dimension && n < minDimension))
                fail(where, field + QStringLiteral(" must be a bounded finite JSON number") +
                            (dimension ? QStringLiteral(" (dimension >= 0.001)") : QString()));
            return n;
        };
        const auto three = [&](const QString &field, bool dimension) {
            const auto v = obj.value(field);
            if (!v.isArray() || v.toArray().size() != 3) fail(where, field + QStringLiteral(" must be [x,y,z]"));
            const auto a = v.toArray();
            return std::array<double,3>{number(a.at(0), field, dimension), number(a.at(1), field, dimension),
                                        number(a.at(2), field, dimension)};
        };
        const auto pos = three(kind == QStringLiteral("box") ? QStringLiteral("center")
                             : kind == QStringLiteral("shape") ? QStringLiteral("origin") : QStringLiteral("position"), false);
        t.x = pos[0]; t.y = pos[1]; t.z = pos[2];
        if (kind == QStringLiteral("box")) {
            t.kind = ConditionTrigger::Kind::Box;
            const auto size = three(QStringLiteral("size"), true);
            t.sizeX = size[0]; t.sizeY = size[1]; t.sizeZ = size[2];
            // (optional: yaw, pitch and roll in degrees)
            if (obj.contains(QStringLiteral("angles"))) {
                const auto angles = three(QStringLiteral("angles"), false);
                t.yawDegrees = angles[0]; t.pitchDegrees = angles[1]; t.rollDegrees = angles[2];
            }
        } else if (kind == QStringLiteral("pose")) {
            t.kind = ConditionTrigger::Kind::Pose;
        } else {
            t.kind = ConditionTrigger::Kind::Shape;
            const auto plane = obj.value(QStringLiteral("plane")).toString();
            if (plane != QStringLiteral("xy") && plane != QStringLiteral("xz") && plane != QStringLiteral("yz"))
                fail(where, QStringLiteral("plane must be xy, xz or yz"));
            t.plane = plane == QStringLiteral("xy") ? 0 : plane == QStringLiteral("xz") ? 1 : 2;
            t.depth = number(obj.value(QStringLiteral("depth")), QStringLiteral("depth"), true);
            const auto v = obj.value(QStringLiteral("vertices"));
            if (!v.isArray() || v.toArray().size() < 3 || v.toArray().size() > maxCornersPerShape)
                fail(where, QStringLiteral("vertices must contain 3 to 256 corners"));
            const auto corners = v.toArray();
            totalCorners += corners.size();
            if (totalCorners > maxTotalCorners) fail(where, QStringLiteral("snapshot exceeds 4096 polygon corners"));
            std::vector<QPointF> polygon;
            polygon.reserve(std::size_t(corners.size()));
            t.polygon.reserve(std::size_t(corners.size()));
            for (const auto &corner : corners) {
                if (!corner.isArray() || corner.toArray().size() != 2)
                    fail(where, QStringLiteral("each polygon corner must be [u,v]"));
                const auto pair = corner.toArray();
                const auto u = number(pair.at(0), QStringLiteral("vertex u"), false);
                const auto w = number(pair.at(1), QStringLiteral("vertex v"), false);
                polygon.emplace_back(u,w);
                t.polygon.emplace_back(u,w);
            }
            if (!IsValidMapTriggerPolygon(polygon))
                fail(where, QStringLiteral("polygon must be simple and nondegenerate"));
        }
        out.push_back(std::move(t));
    }
    return out;
}

} // namespace forevertas::app::search_cli_triggers
#endif
