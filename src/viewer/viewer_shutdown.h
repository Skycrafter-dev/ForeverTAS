#ifndef FOREVERTAS_VIEWER_VIEWER_SHUTDOWN_H
#define FOREVERTAS_VIEWER_VIEWER_SHUTDOWN_H

#include <QString>
#include <QStringList>

class QProcess;

namespace forevertas::viewer {

// What the race view runs beside the tabs, for the app's close
// (app/shutdown_controller.h): the video exporter, the race drawing check
// (processes of their own) and the threads loading a map for a view.

// Asks all of it to stop; nothing new starts afterwards. GUI thread.
void BeginViewerShutdown();
// After it: true from any thread.
bool ViewerClosing();
// Nothing left that the end of the process would cut off or wait for.
bool ViewerIdle();
// What is left, in words ("" when idle).
QString ViewerPending();
// The threads loading a map for a view now. Not part of the two above on
// Windows, where the process ends without waiting for them.
int ViewerMapLoads();
// Before the process ends without teardown: the exporter killed and its
// unfinished files removed. GUI thread.
void EndViewerProcesses();

// Held by a thread while it loads a map for a view.
class ViewerMapLoad {
public:
    ViewerMapLoad();
    ~ViewerMapLoad();
    ViewerMapLoad(const ViewerMapLoad &) = delete;
    ViewerMapLoad &operator=(const ViewerMapLoad &) = delete;
};

// Starts a process that ends when this one does, however this one ends
// (closed by force, or crashed). The calling thread must outlive it.
void StartBoundProcess(QProcess &process, const QString &program, const QStringList &arguments);

}  // namespace forevertas::viewer

#endif
