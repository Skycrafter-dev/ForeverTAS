#pragma once

#include <QObject>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QString>
#include <functional>
#include <utility>

namespace forevertas::app {

// Called only from VerifiedDownload's completion. The installer remains busy
// until done. The staging closure owns its paths and must not reference the UI.
inline void RunModuleStaging(QObject *owner, const QString &downloadError,
                             std::function<QString()> stage, std::function<void(QString)> done) {
    if (!downloadError.isEmpty()) { done(downloadError); return; }
    auto *watcher = new QFutureWatcher<QString>(owner);
    QObject::connect(watcher, &QFutureWatcher<QString>::finished, owner,
                     [watcher, done = std::move(done)]() mutable {
        const auto error = watcher->result();
        watcher->deleteLater();
        done(error);
    });
    watcher->setFuture(QtConcurrent::run([stage = std::move(stage)]() mutable {
        try {
            return stage();
        } catch (...) {
            return QObject::tr("The module could not be staged.");
        }
    }));
}

} // namespace forevertas::app
