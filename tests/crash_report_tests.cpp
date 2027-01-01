// A crash leaves its report in the log, also a stack overflow, on whatever
// thread it happens. Each case crashes this same program, started again with
// kCrashAs set: such a child never starts another.
#include "app/diagnostics_startup.h"
#include "diagnostics/diagnostics_log.h"

#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QThread>

#include <cstdio>
#include <iostream>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace {

constexpr char kCrashAs[] = "FOREVERTAS_CRASH_REPORT_TEST_CHILD";

volatile int deepest = 2000000000;

// (volatile, and used after the call: no compiler makes this a loop)
int Overflow(int depth) {
    if (depth == deepest) return 0;
    volatile char frame[4096];
    frame[0] = static_cast<char>(depth);
    return Overflow(depth + 1) + frame[0];
}

void ReadNothing() {
    int *volatile nothing = nullptr;
    *nothing = 1;
}

int CrashAs(const QString &how) {
#if defined(_WIN32)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#else
    const rlimit none{0, 0};
    setrlimit(RLIMIT_CORE, &none);
#endif
    if (!forevertas::app::StartDiagnostics(QStringLiteral("CrashTest"))) return 2;
    std::cout << forevertas::diagnostics::LogPath() << std::endl;
    if (how == QLatin1String("fault")) {
        ReadNothing();
    } else if (how == QLatin1String("overflow")) {
        return Overflow(0) == 0 ? 3 : 4;
    } else if (how == QLatin1String("std-thread-overflow")) {
        std::thread([] { std::printf("%d\n", Overflow(0)); }).join();
    } else if (how == QLatin1String("qt-thread-overflow")) {
        QThread *const thread = QThread::create([] { std::printf("%d\n", Overflow(0)); });
        thread->start();
        thread->wait();
    }
    return 4;
}

bool Reported(const QString &how) {
    QProcess child;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(kCrashAs), how);
    child.setProcessEnvironment(environment);
    child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    child.start(QCoreApplication::applicationFilePath(), QStringList());
    if (!child.waitForFinished(120000)) {
        child.kill();
        child.waitForFinished();
        std::cerr << "FAILED: " << how.toStdString() << ": it did not end\n";
        return false;
    }
    const QString path = QString::fromUtf8(child.readAllStandardOutput()).split(QLatin1Char('\n')).first().trimmed();
    QFile log(path);
    const QByteArray text = log.open(QIODevice::ReadOnly) ? log.readAll() : QByteArray();
    bool okay = child.exitStatus() == QProcess::CrashExit && text.contains("=== CRASH");
#if defined(_WIN32)
    QString dump = path;
    dump.replace(dump.size() - 3, 3, QStringLiteral("dmp"));
    okay = okay && (how == QLatin1String("fault") || text.contains("stack overflow (0xc00000fd)")) &&
            text.contains("\n  #02 ") && text.contains("\n  module ") && text.contains("crash dump written: ") &&
            QFile(dump).size() > 0;
    QFile::remove(dump);
#endif
    log.close();
    if (okay) QFile::remove(path);
    else std::cerr << "FAILED: " << how.toStdString() << ": no whole crash report in " << path.toStdString() << '\n';
    return okay;
}

}  // namespace

int main(int argc, char **argv) {
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("CrashReportTests"));
    QStandardPaths::setTestModeEnabled(true);
    if (qEnvironmentVariableIsSet(kCrashAs)) return CrashAs(qEnvironmentVariable(kCrashAs));
    bool okay = true;
    for (const char *how : {"fault", "overflow", "std-thread-overflow", "qt-thread-overflow"})
        okay = Reported(QString::fromLatin1(how)) && okay;
    std::cout << (okay ? "crash report tests passed\n" : "crash report tests FAILED\n");
    return okay ? 0 : 1;
}
