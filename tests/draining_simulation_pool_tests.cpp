#include "app/draining_simulation_pool.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QPointer>
#include <QSemaphore>
#include <QThread>
#include <atomic>
#include <iostream>

using forevertas::app::DrainingSimulationPool;

int main(int argc, char **argv) {
    QCoreApplication app(argc,argv);
    DrainingSimulationPool lane;
    QSemaphore began, finish;
    std::atomic_int queued{0};
    lane.enable(); QPointer<QThreadPool> original = lane.get();
    original->start([&]{ began.release(); finish.tryAcquire(1,600); });
    if (!began.tryAcquire(1,1000)) return 1;
    QElapsedTimer clock; clock.start();
    lane.disable();
    const auto took=clock.elapsed();
    if (took>200) {std::cerr<<"disable blocked the owner for "<<took<<" ms\n"; return 2;}
    lane.enable();
    if (original.isNull() || original!=lane.get()) return 3;
    lane.get()->start([&]{++queued;});
    lane.disable(); finish.release();
    clock.restart();
    while (lane.get() && clock.elapsed()<2000) {app.processEvents(); QThread::msleep(2);}
    if (lane.get() || !original.isNull() || queued) return 4;
    QSemaphore start2, end2; QPointer<QThreadPool> retiring;
    clock.restart();
    {
        DrainingSimulationPool other; other.enable(); retiring=other.get();
        other.get()->start([&]{start2.release();end2.tryAcquire(1,600);});
        if (!start2.tryAcquire(1,1000)) return 5;
    }
    if (clock.elapsed()>200) return 6;
    end2.release(); QThreadPool::globalInstance()->waitForDone(2000);
    if (!retiring.isNull()) return 7;
    std::cout<<"slow disable, immediate re-enable, canceled queued work, and eventual ownership release passed\n";
}
