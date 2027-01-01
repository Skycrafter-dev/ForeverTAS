#ifndef FOREVERTAS_APP_TAB_MANAGER_H
#define FOREVERTAS_APP_TAB_MANAGER_H

#include "app/history_model.h"
#include "app/saved_tabs.h"
#include "app/tab_session.h"
#include "app/tas_library.h"

#include <QAbstractListModel>
#include <QStringList>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace forevertas::app {

namespace remote {
class RemoteSearch;
}

// The open tabs (docs/TABS.md), in their order, and the TASes they show: a
// list model for the tab bar (roles session, tabId, name, tasName, mapName),
// the active tab the window follows, and what makes, branches, opens,
// renames and deletes TASes. The tabs are saved in the results folder
// (tabs.json) and reopen as they were, their searches stopped.
class TabManager final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int currentIndex READ currentIndex WRITE setCurrentIndex NOTIFY currentChanged)
    Q_PROPERTY(forevertas::app::TabSession *current READ current NOTIFY currentChanged)
    // How many tabs are searching now.
    Q_PROPERTY(int searchingCount READ searchingCount NOTIFY searchingChanged)
    // The shown tab's map's History: every TAS's restarts, the running ones,
    // other sources' rows (HistoryModel; the History and TASes panels).
    Q_PROPERTY(forevertas::app::HistoryModel *history READ history CONSTANT)
    // Run codes and settings codes (app::ShareCodes): copy, paste, built-in
    // setups.
    Q_PROPERTY(QObject *shareCodes READ shareCodes CONSTANT)
    // Yours and the built-in setups (app::SetupLibrary), the Setups window's.
    Q_PROPERTY(QObject *setups READ setups CONSTANT)
    // What the shown settings' search would try (app::AttemptPreview).
    Q_PROPERTY(QObject *attemptPreview READ attemptPreview CONSTANT)
    // The maps the open tabs show (their keys, each once): the views keep
    // them loaded, so switching tabs loads nothing.
    Q_PROPERTY(QStringList mapKeys READ mapKeys NOTIFY mapKeysChanged)
    // and what they look like (RaceViewerController::loadedLookKey)
    Q_PROPERTY(QStringList mapLookKeys READ mapLookKeys NOTIFY mapKeysChanged)

public:
    enum Role { SessionRole = Qt::UserRole + 1, TabIdRole, NameRole, TasNameRole, MapNameRole };

    explicit TabManager(TasLibrary &library, QObject *parent = nullptr);
    QStringList mapKeys() const { return mapKeys_; }
    QStringList mapLookKeys() const { return mapLookKeys_; }
    ~TabManager() override;

    // The tabs saved last time, else one new tab.
    void restore();
    // What the user should know of this start (the tabs' folder is not there,
    // their file cannot be read, an update failed), said once the window
    // can show it.
    void addStartNotice(const QString &notice);
    void tellStartNotice();
    TasLibrary &library() { return library_; }
    HistoryModel *history() const { return history_; }
    QObject *shareCodes() const { return shareCodes_; }
    QObject *setups() const { return setups_; }
    QObject *attemptPreview() const { return attemptPreview_; }

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return static_cast<int>(tabs_.size()); }
    int currentIndex() const { return current_; }
    void setCurrentIndex(int index);
    TabSession *current() const;
    int searchingCount() const;
    Q_INVOKABLE forevertas::app::TabSession *tabAt(int index) const;
    Q_INVOKABLE int indexOf(const QString &tabId) const;

    // ---- tabs ----
    // A new tab after the active one, with no map; it becomes active.
    Q_INVOKABLE int newTab();
    // A copy of a tab: the same TAS, a copy of its setup.
    Q_INVOKABLE int duplicateTab(int index);
    // Closes a tab (its search stops). The last tab closed leaves a new one.
    Q_INVOKABLE void closeTab(int index);
    Q_INVOKABLE void moveTab(int from, int to);
    // "" goes back to the TAS's name.
    Q_INVOKABLE void renameTab(int index, const QString &name);
    Q_INVOKABLE void nextTab();
    Q_INVOKABLE void previousTab();
    // "Save to TAS": the tab's setup becomes its TAS's default setup.
    Q_INVOKABLE bool saveSetupToTas(int index);

    // ---- TASes (the TASes and History panels) ----
    // A list model of a map's TASes (TasListModel), owned by the caller.
    Q_INVOKABLE QObject *tasList(const QString &mapKey);
    Q_INVOKABLE forevertas::app::Tas *findTas(const QString &tasId) const;
    // A TAS in a tab: the active tab (newTab false) or a new one. Returns
    // the tab's index, -1 when it cannot (the active tab is searching, or
    // the TAS is unknown).
    Q_INVOKABLE int openTas(const QString &tasId, bool newTab);
    // A new TAS on the map of tasId from the start of the map (no inputs).
    Q_INVOKABLE QString newTasFromStart(const QString &tasId, const QString &name, bool newTab);
    // A new TAS with tasId's inputs up to atMs (all of them when atMs < 0).
    Q_INVOKABLE QString branchTas(const QString &tasId, qint64 atMs, const QString &name, bool newTab);
    // A new TAS from a History row (a session's restart). A new tab opens in
    // the background when show is false (the tab shown stays).
    Q_INVOKABLE QString newTasFromHistory(const QString &sessionDirectory, qint64 restart,
                                          const QString &name, bool newTab, bool show = true);
    // Already validated immutable native History data. Always creates a
    // separate TAS and new tab; never replaces an existing tab or base.
    TabSession *openHistoryCopy(const TasLibrary::NewTas &checked);
    Q_INVOKABLE bool renameTas(const QString &tasId, const QString &name);
    // The name a new TAS on mapKey wanting name gets ("name 2" when taken).
    Q_INVOKABLE QString freeTasName(const QString &mapKey, const QString &name);
    // Deletes a TAS and closes its tabs; refused while one of them searches.
    Q_INVOKABLE bool deleteTas(const QString &tasId);
    // The tabs showing a TAS: [{tabId, name, index, searching}].
    Q_INVOKABLE QVariantList tabsOfTas(const QString &tasId) const;
    // History: a map's sessions, newest last, each with its TAS and tab
    // (tasId "" for all TASes); a session's restarts (SearchSessionStore rows).
    Q_INVOKABLE QVariantList historySessions(const QString &mapKey, const QString &tasId) const;
    Q_INVOKABLE QVariantList historyRows(const QString &sessionDirectory) const;
    // The inputs a TAS's base had at a revision of its lineage.
    Q_INVOKABLE QString tasBaseAt(const QString &tasId, int revision) const;
    // That revision's inputs made the TAS's base again: a new revision
    // ("restore"), the later ones kept in its lineage. False when it has none.
    Q_INVOKABLE bool restoreTasRevision(const QString &tasId, int revision);

    // ---- opening a replay or a map ----
    // Reads a replay or challenge (its map, its inputs) off this thread;
    // openReady(plan) or openFailed(path, reason) follows. plan: {path,
    // mapKey, mapName, name, hasInputs, inputs, tases: [{id, name}],
    // activeTabEmpty, activeTabSearching, activeTasId}.
    Q_INVOKABLE void prepareOpen(const QString &path);
    // Internal per-request version: never emits the file picker's shared
    // notifications. The built-in guide does not offer alternative TASes.
    using FilePlanReady = std::function<void(const QVariantMap &, const QString &)>;
    void planFileOpen(const QString &path, FilePlanReady ready, bool offerExisting = true);
    // Open a verified plan as a fresh TAS and tab even from an unsaved draft.
    int openPreparedNewTab(const QVariantMap &plan);
    // What prepareOpen read, opened: tasChoice "new" (a new TAS) or a TAS's
    // id (its base replaced by the replay's inputs, or just opened when
    // there are none); in a new tab or the active one. The tab's index, -1
    // when it cannot. A plan may also carry validationSeed (a new TAS's),
    // kind and source (the lineage entry's; "replay" and {replay: path}
    // otherwise).
    Q_INVOKABLE int openPrepared(const QVariantMap &plan, const QString &tasChoice, bool newTab);
    // Opened as Preferences' remembered answer says (question "openRun"),
    // without asking: false when it says to ask.
    Q_INVOKABLE bool openAsRemembered(const QVariantMap &plan);
    // The open dialog's choice, remembered: a new TAS or the one the plan
    // suggests (another TAS cannot be), in a new tab or this one.
    Q_INVOKABLE void rememberOpenChoice(const QVariantMap &plan, const QString &tasChoice, bool newTab);
    // The same into the tab at tabIndex, which need not be the one shown (an
    // MCP tool's tab): the shown tab stays shown. -1 when that tab cannot
    // take it (it searches).
    int openPreparedIn(int tabIndex, const QVariantMap &plan, const QString &tasChoice);
    // A run from elsewhere (a run code): its map file, inputs, seed and name,
    // opened like a replay.
    struct RunToOpen {
        QString scenarioPath;
        QString inputScript;
        std::optional<std::uint32_t> validationSeed;
        QString name;
    };
    // The plan prepareOpen would give, read off this thread (it loads the
    // map): ready(plan, error) follows on this thread, the plan empty when
    // it cannot.
    void planRun(const RunToOpen &run, std::function<void(const QVariantMap &, const QString &)> ready);
    // A map's TASes for a plan: [{id, name, sameStart}]. sameStart: inputs
    // run from the map file at `path` with `seed` start as on the TAS (the
    // same validation seed), so they can become its base; always true when
    // there are no inputs.
    QVariantList tasChoices(const QString &mapKey, const QString &path, std::optional<std::uint32_t> seed,
                            bool hasInputs) const;

    // Same-map tabs as ghost cars: the other tabs on the active tab's map,
    // [{tabId, name, colorIndex}].
    Q_INVOKABLE QVariantList sameMapTabs() const;
    // More cars for the tabs on one map (TAS together: the others' runs),
    // shown beside the same-map tabs' ghosts; none: no more.
    void setExtraGhosts(const QString &mapKey, std::vector<viewer::RaceViewerGhost> ghosts);

    // Room and group machines (docs/REMOTE.md): they search for one tab at
    // a time (the active tab, or the tab still searching with them).
    void setRemoteSearch(remote::RemoteSearch *remote);

    void requestShutdown();
    bool shutdownReady() const;
    // what shutdownReady waits for, in words (for the log when closing takes long)
    QString shutdownPending() const;
    // Saves the tabs and TASes now (closing).
    void flush();
    static QString TabsFile();
    // The tab active when the tabs were saved last (tools that search as
    // the window would): its setup, its TAS's map file and base inputs.
    struct SavedTab {
        QVariantMap setup;
        QString scenarioPath;
        QString baseScript;
    };
    static SavedTab ReadSavedActiveTab();

signals:
    void countChanged();
    // Before the shown tab changes, takes another TAS or lends its settings to a new tab: what is typed in the
    // window but not stored yet is still this tab's (the window stores it now).
    void leavingCurrent();
    void currentChanged();
    void searchingChanged();
    void mapKeysChanged();
    void openReady(const QVariantMap &plan);
    void openFailed(const QString &path, const QString &reason);
    // A tab could not do what was asked (the reason, in plain words).
    void refused(const QString &reason);
    // A tab's search started a History session, saved a restart.
    void historySessionCreated(const QString &mapKey, const QString &directory);
    void historyRowSaved(const QString &mapKey, const QString &directory, qint64 restart);
    // The app closes: what starts background threads starts no more (the close waits for those that run).
    void shutdownRequested();

private:
    TabSession *addTab(int position, const QString &id, const QVariantMap &setup, Tas *tas,
                       const QString &name = {}, const QVariantMap &view = {},
                       const QVariantMap &draft = {});
    // A TAS for a tab with no map yet (draft: its base and file so far).
    static Tas *scratchTas(const QString &tabId, const QVariantMap &draft);
    void adoptIfMapped(TabSession *session);
    // A TAS into a tab (into: the active tab when null) or a new one beside
    // it (its default setup, else that tab's); a new tab is shown unless
    // show is false.
    int showTas(Tas *tas, bool newTab, TabSession *into = nullptr, bool show = true);
    int openPlan(const QVariantMap &plan, const QString &tasChoice, bool newTab, TabSession *into,
                 bool reuseEmptyTab = true);
    // A tab whose name another tab has: "<name> (2)", the first number free.
    void distinguish(TabSession *session);
    void refreshRow(TabSession *session);
    void retireClosedTabs();
    void scheduleSave();
    void save();
    // The outcome of a save, back on this thread.
    void saved(bool ok, const QString &path);
    void updateRemote();
    void updateSharedDevices();
    void updateCpuCapacity();
    // Same-map tabs as ghost cars in the active tab (Preferences.tabGhosts).
    void updateGhosts();
    void updateMapKeys();
    void importSearchSetupOf03();
    // History follows the shown tab's map.
    void updateHistoryMap();

    TasLibrary &library_;
    QObject *shareCodes_ = nullptr;
    QObject *setups_ = nullptr;
    QObject *attemptPreview_ = nullptr;
    std::vector<TabSession *> tabs_;
    QStringList mapKeys_;
    QStringList mapLookKeys_;
    int current_ = -1;
    QTimer saveTimer_;
    // (shared with the saves asked: they end after this object)
    std::shared_ptr<SavedTabs> savedTabs_ = std::make_shared<SavedTabs>();
    QString startNotice_;
    // The last save of the tabs failed: it is asked again on this timer.
    QTimer saveRetryTimer_;
    bool saveFailing_ = false;
    QTimer ghostTimer_;
    QPointer<TabSession> ghostsShownIn_;
    QString extraGhostsMap_;
    std::vector<viewer::RaceViewerGhost> extraGhosts_;
    bool restoring_ = false;
    bool shuttingDown_ = false;
    QPointer<remote::RemoteSearch> remote_;
    QPointer<TabSession> remoteOwner_;
    std::vector<QPointer<TabSession>> closing_;
    HistoryModel *history_ = nullptr;
};

}  // namespace forevertas::app

#endif
