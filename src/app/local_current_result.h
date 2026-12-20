#ifndef FOREVERTAS_APP_LOCAL_CURRENT_RESULT_H
#define FOREVERTAS_APP_LOCAL_CURRENT_RESULT_H

#include <QString>
#include <QVariantMap>
#include <QtTypes>

namespace forevertas::app {
class TabManager;
struct LocalResultSnapshot;

// The caller already owns a valid ordinary local command ticket. None of
// these fields is a file path/selector or authorizes another operation.
struct LocalCurrentResultScope {
    QString tabId, tasId, mapKey, runId;
    quint64 setupRevision = 0, searchSerial = 0;
    int baseRevision = 0;
};

QVariantMap DescribeLocalCurrentResult(const LocalResultSnapshot &, const LocalCurrentResultScope &);
QVariantMap InspectLocalCurrentResult(const TabManager &, const LocalCurrentResultScope &);
}  // namespace forevertas::app
#endif
