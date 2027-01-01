#include "viewer/return_freed_memory.h"

#include "app/background_threads.h"
#include "diagnostics/diagnostics_log.h"
#include "viewer/viewer_shutdown.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>

#include <atomic>
#include <cstdlib>

// (known once a header of the C library is included)
#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace forevertas::viewer {
namespace {

std::atomic<int> gReturns{0};

#if defined(__GLIBC__)
constexpr int kQuietMs = 1000;

void ReturnNow() {
    app::NewBackgroundThread("giving back freed memory", [] {
        QElapsedTimer timer;
        timer.start();
        malloc_trim(0);
        ++gReturns;
        diagnostics::Log("map loads: freed memory given back in %lld ms", static_cast<long long>(timer.elapsed()));
    })->start(QThread::LowPriority);
}
#endif

}  // namespace

void ReturnFreedMemoryAfterLoads() {
#if defined(__GLIBC__)
    static QPointer<QTimer> timer;
    if (timer.isNull()) {
        if (QCoreApplication::instance() == nullptr) return;
        timer = new QTimer(QCoreApplication::instance());
        timer->setSingleShot(true);
        timer->setInterval(kQuietMs);
        QObject::connect(timer, &QTimer::timeout, timer, [] {
            if (ViewerClosing()) return;
            if (ViewerMapLoads() > 0) timer->start();   // (once they are done)
            else ReturnNow();
        });
    }
    timer->start();
#endif
}

int FreedMemoryReturns() { return gReturns; }

}  // namespace forevertas::viewer
