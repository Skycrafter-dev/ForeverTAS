#ifndef FOREVERTAS_APP_EDIT_HISTORY_H
#define FOREVERTAS_APP_EDIT_HISTORY_H

#include "app/local_feature_setup.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <vector>
#include <unordered_map>

namespace forevertas::viewer {
class RaceViewerController;
}

namespace forevertas::app {

class SearchController;
struct BasicBuildOnBestState;

// Undo and redo for a tab's edits (QML: EditHistory): its search settings,
// targets, the app's preferences that shape a search, the whiteboard and the
// telemetry script. Not how the race view looks (layers, render mode): those
// are views of the work, and undoing an edit never hides a car. Changes close together make one step
// (180 ms after the last; a drag, between beginGesture and endGesture, one
// step); at most 500 steps back. The snapshots share their text with the
// settings (a long run's base script is not copied).
class EditHistory : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *controller READ controller WRITE setController NOTIFY sourcesChanged)
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY sourcesChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY stateChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY stateChanged)
    // Restoring a step (its changes are not new steps)
    Q_PROPERTY(bool restoring READ restoring NOTIFY stateChanged)
    Q_PROPERTY(int gestureDepth READ gestureDepth NOTIFY stateChanged)

public:
    explicit EditHistory(QObject *parent = nullptr);

    QObject *controller() const;
    void setController(QObject *controller);
    QObject *viewer() const;
    void setViewer(QObject *viewer);
    Q_INVOKABLE void setTabSources(QObject *tab);
    bool canUndo() const { return position_ > 0 || pending_; }
    bool canRedo() const { return position_ + 1 < static_cast<int>(states_.size()); }
    bool restoring() const { return restoring_; }
    int gestureDepth() const { return gestureDepth_; }
    // Counts every undo step ever recorded: tells a caller whether its gesture added one.
    quint64 recordedSteps() const { return recordedSteps_; }
    // Ownership belongs to the incoming edge of a history entry, not to the
    // last Undo/Redo command. A manual entry has no voice owner.
    void markVoiceStep(quint64 stepsBefore, const QString &tabId, const QString &caption);
    QString voiceStep(const QString &tabId, bool undo) const;


    // Something changed: a step soon.
    Q_INVOKABLE void noteChange();
    // Starts over from how things are now.
    Q_INVOKABLE void reset();
    Q_INVOKABLE void beginGesture();
    Q_INVOKABLE void endGesture();
    // Records a pending change as its step now (outside a gesture), instead of after the settle delay.
    void flush();
    // A native pass-window transaction records a scoped inverse, not the
    // generic history reconstruction that can alter unrelated setup keys.
    void endPassWindowGesture();
    void endBasicBuildOnBestGesture(const BasicBuildOnBestState &before, const BasicBuildOnBestState &after);
    void endLocalFeatureGesture(const std::optional<LocalFeatureEdit> &edit);
    // Whether there was a step to go to.
    Q_INVOKABLE bool undo();
    Q_INVOKABLE bool redo();

signals:
    void sourcesChanged();
    void stateChanged();
    // A step restored a render mode (the window's to set).

private:
    struct Snapshot {
        QVariantMap scalars;
        QString algorithmId;
        QVariantMap algorithmSettings;
        QString evaluationId;
        QVariantMap evaluationSettings;
        // Every strategy's and target's stored settings (configuration/search/..., configuration/evaluation/...),
        // not only the chosen one's: undo restores them exactly, absent keys included.
        QVariantMap storedOptions;
        QVariantList passes;
        // Not part of state equality: the step's passes in full (window
        // chains, each type's remembered settings), before it and after it.
        QVariantList passesBefore;
        QVariantList passesAfter;
        QVariantList cuboids;
        QVariantList volumes;
        QVariantList poses;
        quint64 whiteboard = 0;
        QString telemetryScript;
        // Not part of state equality or restoration.
        quint64 stepSerial = 0;
        QString voiceTab;
        QString voiceCaption;
        std::optional<LocalFeatureEdit> featureEdit;
        bool operator==(const Snapshot &other) const;
    };

    struct ParkedTab {
        std::vector<Snapshot> states;
        int position=0;
        QString mapKey;
        QPointer<viewer::RaceViewerController> viewer;
    };
    std::unordered_map<SearchController*,ParkedTab> parked_;
    quint64 sourceGeneration_=0;
    void connectSources(bool resetLater=true);
    void foldSeeds(std::vector<Snapshot> &states, const QVariantList &before, const QVariantList &after);
    Snapshot capture() const;
    static QVariantList PlainPasses(const QVariantList &records);
    // The passes in full for undoing a step (from: after it, to: before
    // it) or doing it again (the other way round). What the step did not
    // change is kept as it is now: a chain linked since stays linked.
    static QVariantList PassesFor(const QVariantList &current, const QVariantList &from, const QVariantList &to);
    void notePasses();
    void settle();
    void endGestureWithKind(bool passWindows, const QVariantMap &buildOnBest = {},
                            const std::optional<LocalFeatureEdit> &featureEdit = {});
    void settleWithKind(bool passWindows, const QVariantMap &buildOnBest = {},
                        const std::optional<LocalFeatureEdit> &featureEdit = {});
    bool restore(const Snapshot &snapshot, bool passWindows, const QVariantList &from, const QVariantList &to);
    bool restoreBasicBuildOnBest(Snapshot snapshot, const QVariantMap &record, bool undo);
    bool restoreLocalFeature(LocalFeatureEdit edit, bool undo);
    void pruneWhiteboard();

    QPointer<SearchController> controller_;
    QPointer<viewer::RaceViewerController> viewer_;
    std::vector<Snapshot> states_;
    int position_ = 0;
    // the passes in full at states_[position_], as last seen
    QVariantList knownPasses_;
    quint64 recordedSteps_ = 0;
    bool restoring_ = false;
    bool pending_ = false;
    qint64 lastSignal_ = 0;
    int gestureDepth_ = 0;
    QTimer settleTimer_;
    QList<QMetaObject::Connection> connections_;
};

}  // namespace forevertas::app

#endif
