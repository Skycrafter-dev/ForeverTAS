#include "app/network_ready.h"

#include <QFuture>
#include <QFutureWatcher>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QtConcurrent/QtConcurrentRun>

#include <optional>

namespace forevertas::app {
namespace {

std::optional<QFuture<void>> &WarmUp() {
    static std::optional<QFuture<void>> future;
    return future;
}

}  // namespace

void StartNetworkWarmUp() {
    if (WarmUp()) return;
    WarmUp() = QtConcurrent::run([] {
        if (QSslSocket::supportsSsl()) QSslConfiguration::defaultConfiguration();
    });
}

void WhenNetworkReady(QObject *context, std::function<void()> then) {
    StartNetworkWarmUp();
    if (WarmUp()->isFinished()) {
        then();
        return;
    }
    auto *watcher = new QFutureWatcher<void>(context);
    QObject::connect(watcher, &QFutureWatcherBase::finished, context, [watcher, then = std::move(then)] {
        watcher->deleteLater();
        then();
    });
    watcher->setFuture(*WarmUp());
}

}  // namespace forevertas::app
