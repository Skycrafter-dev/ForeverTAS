#ifndef FOREVERTAS_APP_MAP_TRIGGER_POLYGON_H
#define FOREVERTAS_APP_MAP_TRIGGER_POLYGON_H

#include <QPointF>

#include <vector>

namespace forevertas::app {
// Same pure geometric validation as the desktop trigger editor: finite,
// bounded simple planar rings. Does not construct a model or load settings.
bool IsValidMapTriggerPolygon(const std::vector<QPointF> &vertices);
}

#endif
