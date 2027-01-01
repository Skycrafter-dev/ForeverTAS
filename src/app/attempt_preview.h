#ifndef FOREVERTAS_APP_ATTEMPT_PREVIEW_H
#define FOREVERTAS_APP_ATTEMPT_PREVIEW_H

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <atomic>
#include <cstdint>
#include <memory>

class QThread;

namespace forevertas::viewer {
class RaceViewerController;
}

namespace forevertas::app {

class SearchController;

// What a search would try, while its settings are edited (a tab's, or a
// setup's in the Setups window): the base run's score, and a few attempts the
// passes make from it, each scored as the search scores them. Worked out on a
// thread of its own a moment after each change (a change drops the one being
// worked out), not while the tab searches; the race view draws the attempts
// faintly, greener the better.
class AttemptPreview final : public QObject {
    Q_OBJECT
    // The settings previewed (a SearchController) and the race view drawing them.
    Q_PROPERTY(QObject *controller READ controller WRITE setController NOTIFY controllerChanged)
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY controllerChanged)
    // Previews on (kept in the app's settings).
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(bool working READ working NOTIFY resultChanged)
    // The base run's score and the best attempt's, as the target describes
    // them ("" without one); how many of the attempts scored.
    Q_PROPERTY(QString baseText READ baseText NOTIFY resultChanged)
    Q_PROPERTY(QString bestText READ bestText NOTIFY resultChanged)
    Q_PROPERTY(int attempts READ attempts NOTIFY resultChanged)
    Q_PROPERTY(int scoredAttempts READ scoredAttempts NOTIFY resultChanged)
    // Why there is no preview (the settings can't search), "" when there is.
    Q_PROPERTY(QString problem READ problem NOTIFY resultChanged)

public:
    // the attempts drawn
    static constexpr std::size_t kAttempts = 16u;

    explicit AttemptPreview(QObject *parent = nullptr);
    ~AttemptPreview() override;

    QObject *controller() const;
    void setController(QObject *controller);
    QObject *viewer() const;
    void setViewer(QObject *viewer);
    bool enabled() const { return enabled_; }
    void setEnabled(bool enabled);
    bool working() const { return working_; }
    QString baseText() const { return baseText_; }
    QString bestText() const { return bestText_; }
    int attempts() const { return attempts_; }
    int scoredAttempts() const { return scoredAttempts_; }
    QString problem() const { return problem_; }
    // The app closes: the preview being worked out ends, no other starts.
    void requestShutdown();

signals:
    void controllerChanged();
    void enabledChanged();
    void resultChanged();

private:
    void schedule();
    void start();
    void clear(const QString &problem);

    QPointer<SearchController> controller_;
    QPointer<viewer::RaceViewerController> viewer_;
    bool enabled_ = true;
    bool working_ = false;
    bool shuttingDown_ = false;
    QString baseText_;
    QString bestText_;
    int attempts_ = 0;
    int scoredAttempts_ = 0;
    QString problem_;
    QTimer delay_;
    // the preview being worked out: its number, and its cancellation
    std::uint64_t generation_ = 0;
    std::shared_ptr<std::atomic_bool> cancelled_;
    // its threads, waited for when it goes
    QList<QPointer<QThread>> threads_;
};

}  // namespace forevertas::app

#endif
