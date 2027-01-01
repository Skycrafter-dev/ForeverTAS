// One window per results folder: a second start shows the first window, waits
// for one that is closing, says when one does not answer, and opens on
// another folder.

#include "app/window_instance.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QThread>
#include <QWindow>

#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>

namespace {

using forevertas::app::WindowInstance;
using Start = WindowInstance::Start;

int failures = 0;

void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// Another start of the app, while this thread's events go on (or not).
Start Second(const QString &folder, const QString &root, bool events = true, int answerMs = 3000, int closingMs = 3000,
             const std::function<void(qint64)> &meanwhile = {}) {
    std::atomic<int> result{-1};
    const std::unique_ptr<QThread> thread(QThread::create([&] {
        WindowInstance second(folder);
        result = static_cast<int>(second.start(root, answerMs, closingMs));
    }));
    QElapsedTimer clock;
    clock.start();
    thread->start();
    while (!thread->isFinished()) {
        if (events) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (meanwhile) meanwhile(clock.elapsed());
        QThread::msleep(2);
    }
    thread->wait();
    return static_cast<Start>(result.load());
}

}  // namespace

int main(int argc, char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication application(argc, argv);
    QTemporaryDir place;
    const QString folder = place.path();
    const QString root = place.filePath(QStringLiteral("Results"));
    const QString other = place.filePath(QStringLiteral("Other"));
    QDir().mkpath(root);
    QDir().mkpath(other);
    qputenv("XDG_ACTIVATION_TOKEN", "token-1");

    auto first = std::make_unique<WindowInstance>(folder);
    int shown = 0;
    QByteArray token;
    const auto listen = [&](WindowInstance &window) {
        QObject::connect(&window, &WindowInstance::showRequested, &application, [&](const QByteArray &given) {
            ++shown;
            token = given;
        });
    };
    listen(*first);
    Check(first->start(root) == Start::Go, "the first window opens");
    Check(Second(folder, root) == Start::Shown && shown == 1 && token == "token-1", "a second start shows it and ends");
    Check(Second(folder, root + QStringLiteral("/../Results/")) == Start::Shown && shown == 2,
          "the folder written another way is the same");
    Check(Second(folder, other) == Start::Go && shown == 2, "another results folder: a window of its own");
    Check(Second(folder, root, false, 300) == Start::NoAnswer, "a window that does not answer is said");
    QCoreApplication::processEvents();
    shown = 0;

    // closing: never shown, waited for
    bool closing = true;
    first->setClosing([&closing] { return closing; });
    Check(Second(folder, root, true, 100, 600) == Start::Closing && shown == 0, "a window that is closing is not shown");
    Check(Second(folder, root, true, 100, 5000, [&first](qint64 ms) {
              if (ms > 700) first.reset();
          }) == Start::Go,
          "its end lets the next start go on");

    // the results folder changed in Preferences
    first = std::make_unique<WindowInstance>(folder);
    listen(*first);
    Check(first->start(root) == Start::Go && first->follow(other), "the window goes on in another folder");
    Check(Second(folder, other) == Start::Shown && Second(folder, root) == Start::Go,
          "it is found by its new folder, its old one is free");
    WindowInstance taken(folder);
    Check(taken.start(root) == Start::Go && !first->follow(root) && Second(folder, other) == Start::Shown,
          "a folder another window has is not taken from it");

    // the window shown again stays as large as it was
    const auto front = [](Qt::WindowStates before) {
        QWindow window;
        window.setWindowStates(before);
        window.setVisible(true);
        QCoreApplication::processEvents();
        forevertas::app::BringToFront(window, {});
        QCoreApplication::processEvents();
        return window.isVisible() ? int(window.windowStates()) : -1;
    };
    Check(front(Qt::WindowMaximized) == int(Qt::WindowMaximized), "a maximized window stays maximized");
    Check(front(Qt::WindowFullScreen) == int(Qt::WindowFullScreen), "a full-screen window stays full screen");
    Check(front(Qt::WindowMinimized | Qt::WindowMaximized) == int(Qt::WindowMaximized),
          "a minimized one comes back maximized as it was");
    Check(front(Qt::WindowMinimized) == int(Qt::WindowNoState), "a minimized one comes back");

    // no place for a lock
    WindowInstance nowhere(place.filePath(QStringLiteral("missing/folder")));
    Check(nowhere.start(root) == Start::Go, "without a place for the lock the window opens all the same");
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
