#include "viewer/viewer_shutdown.h"

#include "diagnostics/diagnostics_log.h"
#include "viewer/race_drawing_check.h"
#include "viewer/video_export_controller.h"

#include <QProcess>

#include <atomic>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(Q_OS_LINUX)
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>
#endif

namespace forevertas::viewer {
namespace {

std::atomic<bool> gClosing{false};
std::atomic<int> gMapLoads{0};

#if defined(Q_OS_WIN)
// Windows ends the job's processes when its last handle closes: with this
// process. Never closed.
HANDLE BoundJob() {
    static const HANDLE job = [] {
        const HANDLE made = CreateJobObjectW(nullptr, nullptr);
        if (made == nullptr) return made;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(made, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
            CloseHandle(made);
            return HANDLE{nullptr};
        }
        return made;
    }();
    return job;
}
#endif

}  // namespace

void BeginViewerShutdown() {
    gClosing = true;
    CancelRaceDrawingChecks();
    VideoExportController::StopAllForClose();
}

bool ViewerClosing() { return gClosing; }

bool ViewerIdle() { return ViewerPending().isEmpty(); }

QString ViewerPending() {
    if (VideoExportController::AnyRunning()) return QStringLiteral("the video export");
    if (RaceDrawingCheckRunning()) return QStringLiteral("the race drawing check");
#if !defined(Q_OS_WIN)
    // (Windows ends the process without teardown: nothing waits for them there)
    if (const int loads = ViewerMapLoads(); loads > 0) return QStringLiteral("%1 map load(s)").arg(loads);
#endif
    return {};
}

int ViewerMapLoads() { return gMapLoads; }

void EndViewerProcesses() { VideoExportController::KillAll(); }

ViewerMapLoad::ViewerMapLoad() { ++gMapLoads; }

ViewerMapLoad::~ViewerMapLoad() { --gMapLoads; }

void StartBoundProcess(QProcess &process, const QString &program, const QStringList &arguments) {
#if defined(Q_OS_LINUX)
    const pid_t parent = getpid();
    // (between fork and exec: system calls only)
    process.setChildProcessModifier([parent] {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(127);
    });
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // (what the modifier does is safe in it; a plain fork would copy this process's page tables)
    process.setUnixProcessParameters(QProcess::UnixProcessFlag::UseVFork);
#endif
#endif
    process.start(program, arguments);
#if defined(Q_OS_WIN)
    // (started already: QProcess makes the process in start())
    const qint64 id = process.processId();
    if (id == 0) return;
    const HANDLE handle = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(id));
    if (handle == nullptr || BoundJob() == nullptr || !AssignProcessToJobObject(BoundJob(), handle)) {
        diagnostics::Log("process %lld is not tied to this one (%lu)", static_cast<long long>(id), GetLastError());
    }
    if (handle != nullptr) CloseHandle(handle);
#endif
}

}  // namespace forevertas::viewer
