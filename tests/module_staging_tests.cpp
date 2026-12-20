#include "app/module_staging.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <iostream>

using forevertas::app::RunModuleStaging;
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir root;
    if (!root.isValid()) return 1;
    bool started = false, delivered = false;
    RunModuleStaging(&app, QStringLiteral("download rejected"), [&] {
        started = true; return QString();
    }, [&](const QString &err) {
        delivered = err == QStringLiteral("download rejected") && QThread::currentThread()==app.thread();
    });
    if (started || !delivered) return 2;
    std::atomic_int beats{0};
    std::atomic_bool staging{false}, offUi{false};
    int status = 3;
    QTimer heartbeat;
    heartbeat.setInterval(5);
    QObject::connect(&heartbeat, &QTimer::timeout, &app, [&]{ if (staging.load()) ++beats; });
    heartbeat.start();
    QTimer::singleShot(0, &app, [&] {
        RunModuleStaging(&app, {}, [&] {
            offUi = QThread::currentThread() != app.thread(); staging = true;
            QElapsedTimer clock; clock.start();
            while (beats < 3 && clock.elapsed() < 500) QThread::msleep(2);
            QSaveFile f(root.filePath(QStringLiteral("benign-fixture.txt")));
            const bool ok = f.open(QIODevice::WriteOnly) && f.write("fixture") == 7 && f.commit();
            staging = false;
            return ok ? QString{} : QStringLiteral("fixture write failed");
        }, [&](const QString &err) {
            QFile f(root.filePath(QStringLiteral("benign-fixture.txt")));
            status = err.isEmpty() && offUi && beats >= 3 && f.open(QIODevice::ReadOnly) &&
                     f.readAll() == QByteArray("fixture") && QThread::currentThread() == app.thread() ? 0 : 4;
            if (status) std::cerr << "staging blocked UI: offUI="<<offUi<<", heartbeats="<<beats<<"\n";
            app.quit();
        });
    });
    QTimer::singleShot(7000,&app,[&] { app.quit(); });
    app.exec();
    return status;
}
