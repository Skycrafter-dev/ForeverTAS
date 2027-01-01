#ifndef FOREVERTAS_VIEWER_TRACK_WIRE_H
#define FOREVERTAS_VIEWER_TRACK_WIRE_H

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <vector>

namespace forevertas::viewer {

// The map's wire as the Wireframe view draws it (RaceViewerController), for
// the In-game view: the map it belongs to (its packs, look key and file, as
// the In-game view names maps), the still part once made, then each moving
// block's (motion: 1 + its index among the map's motions); x, y, z, r, g, b,
// a a point, two indices a line.
struct TrackWire {
    struct Part {
        std::uint32_t motion = 0u;
        QByteArray points, lines;
    };
    QString packsDirectory, lookKey, mapFile;
    std::vector<Part> parts;
};

}  // namespace forevertas::viewer

#endif
