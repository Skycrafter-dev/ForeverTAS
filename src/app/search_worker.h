#ifndef FOREVERTAS_APP_SEARCH_WORKER_H
#define FOREVERTAS_APP_SEARCH_WORKER_H

#include "app/autorestart_options.h"
#include "app/search_completion.h"
#include "app/local_search_plan.h"
#include "app/local_search_watch_spec.h"
#include "app/search_session_store.h"
#include "app/tas.h"
#include "searches/search_runner.h"

#include <QObject>
#include <QVector>
#include <QVariantMap>
#include <QString>

#include <atomic>
#include <functional>
#include <chrono>
#include <memory>
#include <string_view>
#include <vector>

namespace forevertas::app {

// Each limit set ends a restart, and the first one reached starts the next;
// none set: one search, until it is stopped.
struct AutoRestartPolicy {
    std::optional<std::chrono::seconds> duration;
    std::optional<std::uint64_t> attempts;
    // As soon as the restart's best reaches this.
    std::optional<RestartGoal> goal;
    // This long without a better run (counted from the restart's start, then
    // from each improvement).
    std::optional<std::chrono::seconds> withoutImprovement;
    bool randomizeSeeds = false;
    // The clocks start at the restart's first valid run, not its start.
    bool fromFirstValid = false;

    bool restarts() const { return duration || attempts || goal || withoutImprovement; }
};

QString SearchStageStatus(SearchProgressStage stage,
                          std::string_view backendId);
bool TryBeginSearchIteration(
        const std::shared_ptr<std::atomic<SearchIterationPhase>> &phase);
bool TryCancelBeforeSearchIteration(
        const std::shared_ptr<std::atomic<SearchIterationPhase>> &phase);

class SearchWorker final : public QObject {
    Q_OBJECT

public:
    SearchWorker(SearchRequest request,
                 std::uint64_t searchId,
                 std::shared_ptr<std::atomic_bool> stopRequested,
                 std::shared_ptr<std::atomic_bool> cancellationRequested,
                 std::shared_ptr<std::atomic<SearchIterationPhase>>
                         iterationPhase,
                 AutoRestartPolicy restartPolicy = {},
                 std::vector<SearchDevice> devices = {});

    // Whose search it is (saved with its session).
    void watchLocalSearch(LocalSearchWatchSpec watch) { watch_ = std::move(watch); }
    void setTags(SearchTags tags) { tags_ = std::move(tags); }
    // The TAS's base: each restart after the first searches from its
    // latest revision (docs/TABS.md); baseRevision and baseScript: the
    // request's. The session keeps each base it searches from.
    void followBase(std::shared_ptr<TasBaseFeed> feed, int baseRevision, QString baseScript) {
        baseFeed_ = std::move(feed);
        baseRevision_ = baseRevision;
        baseScript_ = std::move(baseScript);
    }
    // Several searches at once (docs/TABS.md): the turns this one takes on
    // the processor's threads and the graphics cards.
    void setControlHooks(std::function<void(SearchRunControl &)> hooks) { hooks_ = std::move(hooks); }

public slots:
    void run();

signals:
    void stageChanged(const QString &status, bool indeterminate);
    void progressChanged(double value, const QString &status);
    void localWatchBaseline(const QVariantMap &report);
    void localWatchTriggered(const QVariantMap &report);
    void metricsChanged(const QString &iterationCountText,
                        const QString &throughputText,
                        const QString &elapsedText);
    void iterationCountChanged(qulonglong count);
    // A search on several devices: each one's attempts so far, in its devices' order.
    void deviceIterationsChanged(const QVector<qulonglong> &counts);
    // Attempts per second, as the metrics show it.
    void throughputChanged(double attemptsPerSecond);
    // A restart searches from this revision of the TAS's base.
    void baseRevisionChanged(int revision);
    void cudaBatchSizeChanged(std::uint32_t batchSize);
    void bestChanged(const QString &summary, const QString &inputsText);
    // The running restart's best as a History row (SearchSessionStore::LiveRow).
    void liveRowChanged(const QVariantMap &row);
    void improvementFound(
            forevertas::app::SearchImprovementPtr improvement);
    void cycleSaved(const QString &mapKey, const QString &directory,
                    std::uint64_t restartNumber);
    // Results that cannot be saved, for the user to know: the search goes on.
    void saveProblem(const QString &message);
    void sessionCreated(const QString &mapKey, const QString &directory);
    void succeeded(forevertas::app::SearchCompletionPtr completion);
    void cancelled();
    // Stopped after it had a best: that best as the result.
    void stopped(forevertas::app::SearchCompletionPtr completion);
    void failed(const QString &message);
    void finished();

private:
    SearchRequest request_;
    std::uint64_t searchId_ = 0u;
    std::shared_ptr<std::atomic_bool> stopRequested_;
    std::shared_ptr<std::atomic_bool> cancellationRequested_;
    std::shared_ptr<std::atomic<SearchIterationPhase>> iterationPhase_;
    AutoRestartPolicy restartPolicy_;
    std::optional<LocalSearchWatchSpec> watch_;
    // several GPUs on the search (two or more), or none: the request's backend
    std::vector<SearchDevice> devices_;
    SearchTags tags_;
    std::shared_ptr<TasBaseFeed> baseFeed_;
    int baseRevision_ = -1;
    QString baseScript_;
    std::function<void(SearchRunControl &)> hooks_;
    // The latest base when it changed since the restart before; false when
    // it did not (or its inputs do not parse: the restart keeps the last).
    bool adoptLatestBase();
};

}  // namespace forevertas::app

#endif
