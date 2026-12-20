#pragma once

#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <memory>

namespace forevertas::app {

// One serial lane even when MCP is toggled during lengthy scenario preparation.
// Caller cancels its job flags before disable. Never join a busy lane on the UI.
class DrainingSimulationPool final {
public:
    DrainingSimulationPool() {
        reap_.setInterval(50);
        QObject::connect(&reap_, &QTimer::timeout, &reap_, [this] {
            if (!pool_ || !pool_->waitForDone(0)) return;
            reap_.stop(); pool_.reset();
        });
    }
    void enable() {
        reap_.stop();
        if (!pool_) {
            pool_ = std::make_unique<QThreadPool>();
            pool_->setMaxThreadCount(1); pool_->setExpiryTimeout(30000);
        }
    }
    void disable() {
        if (!pool_) return;
        pool_->clear();
        if (pool_->waitForDone(0)) { reap_.stop(); pool_.reset(); }
        else reap_.start();
    }
    QThreadPool *get() const { return pool_.get(); }
    ~DrainingSimulationPool() {
        reap_.stop();
        if (!pool_) return;
        pool_->clear();
        if (pool_->waitForDone(0)) return;
        // The bridge itself is leaving. Transfer the draining QObject to a
        // managed Qt worker, so deletion occurs on its final affinity thread.
        std::shared_ptr<QThreadPool> retiring(std::move(pool_));
        retiring->moveToThread(nullptr);
        QThreadPool::globalInstance()->start([retiring = std::move(retiring)]() mutable {
            retiring->moveToThread(QThread::currentThread());
            retiring->waitForDone();
            retiring.reset();
        });
    }
private:
    std::unique_ptr<QThreadPool> pool_;
    QTimer reap_;
};

} // namespace forevertas::app
