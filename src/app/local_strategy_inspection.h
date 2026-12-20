#ifndef FOREVERTAS_APP_LOCAL_STRATEGY_INSPECTION_H
#define FOREVERTAS_APP_LOCAL_STRATEGY_INSPECTION_H

#include <QVariantMap>
#include <QtTypes>

namespace forevertas::app {
class TabManager;
struct LocalOptionScope;

// One owner-thread read of the user's selected setup. Running search
// requests are independently frozen; this does not inspect or reconfigure one.
QVariantMap InspectLocalStrategySettings(const TabManager &tabs, const LocalOptionScope &expected,
                                         quint64 expectedSearchSerial);
}  // namespace forevertas::app

#endif
