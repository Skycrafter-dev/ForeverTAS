#ifndef FOREVERTAS_APP_BACKGROUND_THREADS_H
#define FOREVERTAS_APP_BACKGROUND_THREADS_H

#include <QStringList>
#include <QThread>

#include <functional>
#include <utility>

namespace forevertas::app {

// Threads that answer whoever asked if they are still there, and that no
// object waits for: the app's close does (TabManager::shutdownReady, and main
// before its teardown), so none still runs while the process is taken down.
// All of it is called on the window's thread, except BackgroundThreadPoint.

// Names the thread for the closing notice and starts nothing: the caller
// sets it up and starts it. It deletes itself once finished.
void AddBackgroundThread(QThread *thread, const char *what);
QStringList RunningBackgroundThreads();
// Asks them to stop: those that look at isInterruptionRequested end early.
void InterruptBackgroundThreads();
void WaitForBackgroundThreads();

// Where a thread's work begins (`what` as the closing notice names it). A
// test holds it there (nothing is set in the app).
void BackgroundThreadPoint(const char *what);
void SetBackgroundThreadPointForTesting(std::function<void(const char *)> reached);

template <typename Work>
QThread *NewBackgroundThread(const char *what, Work &&work) {
    QThread *const thread = QThread::create([what, work = std::forward<Work>(work)]() mutable {
        BackgroundThreadPoint(what);
        work();
    });
    AddBackgroundThread(thread, what);
    return thread;
}

}  // namespace forevertas::app

#endif
