#pragma once

#include <QObject>

#include <functional>

namespace forevertas::app {

// The first secure connection loads the TLS library and every certificate
// the system trusts, seconds on some systems; started on the window's thread
// (the update check, a group, TAS together), it froze the window. That is
// done on a thread of its own from the start instead.
void StartNetworkWarmUp();
// Runs then once that is done (at once after that) on context's thread,
// unless context is gone by then.
void WhenNetworkReady(QObject *context, std::function<void()> then);

}  // namespace forevertas::app
