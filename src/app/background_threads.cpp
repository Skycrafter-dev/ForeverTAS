#include "app/background_threads.h"

#include <QPointer>

#include <algorithm>
#include <memory>
#include <mutex>
#include <vector>

namespace forevertas::app {
namespace {

struct BackgroundThread {
    QPointer<QThread> thread;
    const char *what;
};

// (never destroyed: threads may be asked about until the process ends)
std::vector<BackgroundThread> &Threads() {
    static auto *const threads = new std::vector<BackgroundThread>;
    return *threads;
}

using Reached = std::function<void(const char *)>;

struct Point {
    std::mutex lock;
    std::shared_ptr<const Reached> reached;
};

Point &TestPoint() {
    static auto *const point = new Point;
    return *point;
}

}  // namespace

void AddBackgroundThread(QThread *thread, const char *what) {
    std::vector<BackgroundThread> &threads = Threads();
    threads.erase(std::remove_if(threads.begin(), threads.end(),
                                 [](const BackgroundThread &entry) { return entry.thread.isNull(); }),
                  threads.end());
    threads.push_back({thread, what});
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
}

QStringList RunningBackgroundThreads() {
    QStringList running;
    for (const BackgroundThread &entry : Threads())
        if (entry.thread && entry.thread->isRunning()) running << QString::fromLatin1(entry.what);
    return running;
}

void InterruptBackgroundThreads() {
    for (const BackgroundThread &entry : Threads())
        if (entry.thread) entry.thread->requestInterruption();
}

void WaitForBackgroundThreads() {
    for (const BackgroundThread &entry : Threads())
        if (entry.thread) entry.thread->wait();
}

void BackgroundThreadPoint(const char *what) {
    std::shared_ptr<const Reached> reached;
    {
        Point &point = TestPoint();
        const std::lock_guard<std::mutex> hold(point.lock);
        reached = point.reached;
    }
    if (reached) (*reached)(what);
}

void SetBackgroundThreadPointForTesting(std::function<void(const char *)> reached) {
    Point &point = TestPoint();
    const std::lock_guard<std::mutex> hold(point.lock);
    point.reached = reached ? std::make_shared<const Reached>(std::move(reached)) : nullptr;
}

}  // namespace forevertas::app
