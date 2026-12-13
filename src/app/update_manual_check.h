#pragma once

// Help > Check for updates: the latest release's updates.json, fetched on a
// connection of its own made for this one check (nothing shared with the
// check at start, the GPU modules or a download: a request on a shared
// connection is lost when another one closes it), read with the same
// parser. Keep it this simple; change it only when the way releases publish
// their updates.json changes.

#include "app/update_release.h"

#include <QObject>
#include <QString>

#include <functional>
#include <optional>

namespace forevertas::app {

struct ManualUpdateCheck {
    // the latest release, when it was read
    std::optional<UpdateCatalog> catalog;
    // why not, otherwise
    QString failure;
};

// Calls done once, on context's thread (not at all once context is gone).
void CheckLatestRelease(QObject *context, std::function<void(ManualUpdateCheck)> done);

} // namespace forevertas::app
