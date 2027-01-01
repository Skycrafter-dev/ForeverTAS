// The threads the app's close waits for (app/background_threads.h): listed by
// name while they run, asked to stop, waited for, and forgotten once over.
#include "app/background_threads.h"
#include "app/shutdown_controller.h"
#include "thread_latch.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QPointer>
#include <QThread>

#include <atomic>
#include <cstdio>
#include <functional>

using namespace forevertas::app;
using forevertas::tests::ThreadLatch;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

bool WaitFor(const std::function<bool()> &done) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return done();
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    {
        ThreadLatch latch({"held"});
        std::atomic_bool worked{false};
        QPointer<QThread> thread = NewBackgroundThread("held", [&worked] { worked = true; });
        Check(RunningBackgroundThreads().isEmpty(), "a thread not started is not waited for");
        thread->start();
        Check(WaitFor([&] { return latch.reached("held"); }) &&
                      RunningBackgroundThreads() == QStringList{QStringLiteral("held")},
              "a running one is listed by name");
        int ready = 0;
        ShutdownController shutdown([] { InterruptBackgroundThreads(); },
                                    [] { return RunningBackgroundThreads().isEmpty(); }, [] {}, [] {});
        QObject::connect(&shutdown, &ShutdownController::readyToClose, &application, [&ready] { ++ready; });
        Check(!shutdown.requestClose() && thread && thread->isInterruptionRequested(),
              "closing asks it to stop and is not ready while it runs");
        for (int turn = 0; turn < 5; ++turn) QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        Check(ready == 0 && !worked, "and goes on waiting");
        latch.release();
        Check(WaitFor([&] { return ready == 1; }) && worked, "closing is ready once it is over");
        Check(WaitFor([&] { return thread.isNull(); }) && RunningBackgroundThreads().isEmpty(), "it deletes itself");
        Check(!latch.gaveUp(), "nothing waited for it on this thread");
    }
    {
        std::atomic_int worked{0};
        for (int index = 0; index < 8; ++index) {
            NewBackgroundThread("short", [&worked] {
                QThread::msleep(5);
                ++worked;
            })->start();
        }
        WaitForBackgroundThreads();   // (no event loop turns: as after the application's)
        Check(worked == 8 && RunningBackgroundThreads().isEmpty(), "all of them are over after waiting for them");
    }
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
