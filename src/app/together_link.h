#ifndef FOREVERTAS_APP_TOGETHER_LINK_H
#define FOREVERTAS_APP_TOGETHER_LINK_H

// TAS together in the window (docs/REMOTE.md, "TAS together"; docs/TABS.md):
// the session (remote::TogetherSession) tied to the tabs and TASes.
//
// - Starting a session puts the shown tab's map in a run code (the map, no
//   inputs) for the others; joining rebuilds the map from it, checks it, and
//   asks which TAS and tab open it (openPlan).
// - Every TAS of this window on the session's map is shared: its name, its
//   best (its tabs' search's latest best, else its base inputs) as inputs
//   against the session's map, its setup as a settings code (from a tab on
//   it), whether its tabs search and their attempts; History rows as they are
//   saved (their inputs given when someone asks); where this window is (the
//   window calls setPosition as it likes: only changes are sent, at most 3 a
//   second).
// - Branching someone's TAS (their best, or one of their History rows) opens
//   their inputs on the session's map as a TAS of yours (openPlan).
// - Others' cars: each person's run (the TAS they look at) simulated here on
//   the session's map, shown as cars in the race view (Graphics option).
#include "app/remote/together_session.h"
#include "viewer/race_viewer_controller.h"

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantMap>

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace forevertas::app {

class SearchController;
class Tas;
class TabManager;

namespace remote {
class RemoteSearch;
}

class TogetherLink final : public QObject {
    Q_OBJECT
    Q_PROPERTY(forevertas::app::remote::TogetherSession *session READ session CONSTANT)
    // The session's map here (its key, as TASes have it), once it is known: started from it, or rebuilt.
    Q_PROPERTY(QString mapKey READ mapKey NOTIFY mapChanged)
    Q_PROPERTY(bool mapReady READ mapReady NOTIFY mapChanged)
    // What it is doing ("" when nothing), and the last thing that failed, in plain words.
    Q_PROPERTY(QString busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY busyChanged)
    // What building the session's map would cost, when that is much: it is built once asked (buildMap). "" else.
    Q_PROPERTY(QString mapQuestion READ mapQuestion NOTIFY mapQuestionChanged)
    // How many of this window's TASes the others see.
    Q_PROPERTY(int sharedCount READ sharedCount NOTIFY sharedChanged)
    // The person whose place the race view follows ("" none), and their name.
    Q_PROPERTY(QString following READ following WRITE setFollowing NOTIFY followingChanged)
    Q_PROPERTY(QString followingName READ followingName NOTIFY followingChanged)
    // The last session this window was in and left while it may still go on: {invite, name, mapName} ({} none).
    Q_PROPERTY(QVariantMap lastSession READ lastSession NOTIFY lastSessionChanged)

public:
    TogetherLink(TabManager &tabs, remote::RemoteSearch *remote, QObject *parent = nullptr);
    ~TogetherLink() override;

    remote::TogetherSession *session() { return &session_; }
    QString mapKey() const { return mapReady_ ? mapKey_ : QString(); }
    bool mapReady() const { return mapReady_; }
    QString busy() const { return busy_; }
    QString problem() const { return problem_; }
    QString mapQuestion() const { return mapQuestion_; }
    int sharedCount() const { return sharedCount_; }
    QString following() const { return following_; }
    void setFollowing(const QString &person);
    QString followingName() const;
    QVariantMap lastSession() const { return lastSession_; }

    // A session on the shown tab's map (name: "" for the map's; group: shown to that group's members, or "").
    Q_INVOKABLE void start(const QString &name, const QString &group);
    // Joins by invite; the session's map is rebuilt here and openPlan asks where it opens.
    Q_INVOKABLE void join(const QString &invite);
    // Builds the session's map although it is large (mapQuestion says what that takes).
    Q_INVOKABLE void buildMap();
    Q_INVOKABLE void leave();
    Q_INVOKABLE void closeForEveryone();
    // The session's map opened again (openPlan), after the first time was cancelled.
    Q_INVOKABLE void openMap();

    // Someone's TAS into a TAS of yours (openPlan asks which, and which tab): their best; one of their
    // History rows (its inputs asked of them first).
    Q_INVOKABLE void branchBest(const QString &person, const QString &tas);
    Q_INVOKABLE void branchHistory(const QString &person, const QString &rowId);
    // Their TAS's settings code on the clipboard (copied says so); false when it has none.
    Q_INVOKABLE bool copySettings(const QString &person, const QString &tas);
    // Their TAS's settings code read like a pasted one: the settings code window shows what it changes in the
    // shown tab and applies it once confirmed (ShareCodes). False when it has none.
    Q_INVOKABLE bool useSettings(const QString &person, const QString &tas);
    // The invite on the clipboard (copied says so).
    Q_INVOKABLE void copyInvite();
    Q_INVOKABLE void copyText(const QString &text);
    // What a settings code holds, a line per part ("Search: Tree search"...).
    Q_INVOKABLE QStringList settingsLines(const QString &code) const;
    // Their TAS's run seen from above, when it is the one simulated here for their car: x, z, x, z... ([] else).
    Q_INVOKABLE QVariantList runOutline(const QString &person, const QString &tas, int maxPoints) const;

    // Where this window is: the TAS it shows (its id), its timeline time and camera.
    Q_INVOKABLE void setPosition(const QString &tas, qint64 timeMs, const QVariantMap &camera);
    // Where someone is: {tas, time, camera} ({} if unknown).
    Q_INVOKABLE QVariantMap positionOf(const QString &person) const;

    // Tests: publishes now (instead of within half a second); the session's map file here.
    Q_INVOKABLE void publishNow() { publish(); }
    QString mapFile() const { return scenario_; }

signals:
    void mapChanged();
    void busyChanged();
    void mapQuestionChanged();
    void sharedChanged();
    // A run to open in a TAS and tab of yours: TabManager::openPrepared(plan, ...) after asking (OpenRunDialog).
    // The plan has together: true (a window that is no longer in the session drops it).
    void openPlan(const QVariantMap &plan);
    void refused(const QString &reason);
    // Something was put on the clipboard: {message, overLimit} (ShareCodeNotice).
    void copied(const QVariantMap &notice);
    void followingChanged();
    void lastSessionChanged();

private:
    void setBusy(const QString &busy, const QString &problem = QString());
    void setMapQuestion(const QString &question);
    // The app closes: no map is built and no car simulated any more (the close waits for the one that runs).
    void requestShutdown();
    void sessionStatusChanged();
    // The session's map from its run code, on a thread; a large one is asked about first, unless `large`.
    void rebuildMap(bool large);
    void mapRebuilt(const QString &scenario, std::uint32_t seed, const QString &mapKey, const QString &mapName,
                    const QString &error);
    QVariantMap planOf(const QString &name, const QString &label, const QString &inputs,
                       std::optional<std::uint32_t> seed, const QVariantMap &source = {}) const;
    void reset();
    void watchTabs();
    void publish();
    void historyRowSaved(SearchController *controller, const QString &directory, quint64 restart);
    bool rowInputs(const QString &rowId, QString *inputs, qint64 *seed);
    qint64 seedOf(const Tas *tas);
    void openRun(const QString &name, const QString &label, const QString &inputs, qint64 seed,
                 const QVariantMap &source);
    void updateCars();
    void showCars();

    void rememberSession();
    void updateLent();

    TabManager &tabs_;
    QString following_;
    QVariantMap lastSession_;
    QPointer<remote::RemoteSearch> remote_;
    remote::TogetherSession session_;
    QTimer publishTimer_, carsTimer_;
    QString busy_, problem_, mapQuestion_;
    bool closing_ = false;
    bool joining_ = false;    // joined: the session's map is built once the session gives it
    bool starting_ = false;   // started here: the map is this window's once connected
    bool mapReady_ = false;
    QString mapKey_, mapName_, scenario_;   // the session's map: its key, name, its file here (a rebuilt map)
    std::uint32_t mapSeed_ = 0u;
    quint64 generation_ = 0;
    std::shared_ptr<std::atomic<bool>> mapCheckOver_;   // set: nobody waits for the session's map any more
    int sharedCount_ = 0;
    std::map<QString, qint64> seeds_;   // scenario file -> its seed
    QSet<SearchController *> watched_;
    struct RowSource {
        QString directory;
        quint64 restart = 0;
        QString tas;
    };
    std::map<QString, RowSource> rows_;
    std::map<QString, double> lastMetric_;   // TAS -> its last History row's first value
    struct Car {
        QString tas, name;
        QString inputs;
        qint64 seed = -1;
        std::vector<viewer::RaceViewerFrame> frames;
    };
    std::map<QString, Car> cars_;   // person -> their car
    QString simulating_;            // the person whose car is being simulated ("" none)
};

}  // namespace forevertas::app

#endif
