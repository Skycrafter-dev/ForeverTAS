#ifndef FOREVERTAS_APP_LOCAL_ROUTE_ANALYSIS_H
#define FOREVERTAS_APP_LOCAL_ROUTE_ANALYSIS_H

#include <QString>
#include <QVariantMap>
#include <optional>
#include <vector>

namespace forevertas::viewer { struct RaceViewerFrame; }
namespace forevertas::app {

// The viewer records a pickup count, not the physical trigger crossed.
// Keep order and time explicit. Never infer a checkpoint ID from proximity.
struct LocalRoutePoint {
    qint64 timeMs = 0;
    double travelledM = 0;
    bool finish = false;
    bool sampledClock = true;
};

struct LocalRouteProfile {
    std::vector<LocalRoutePoint> points;
    quint32 checkpointsTotal = 0;
    double travelledM = 0;
    double lowY = 0;
    double highY = 0;
    bool finished = false;
};

std::optional<LocalRouteProfile> ObserveLocalRoute(const std::vector<viewer::RaceViewerFrame> &frames);

struct LocalRouteReading {
    QString text;
    QString brief;
    QVariantMap data;
};

LocalRouteReading DescribeLocalRoute(const LocalRouteProfile &path, int checkpointTriggers, int finishTriggers);
std::optional<LocalRouteReading> CompareLocalRoutes(const LocalRouteProfile &shown,
                                                    const LocalRouteProfile &comparison);

}  // namespace forevertas::app
#endif
