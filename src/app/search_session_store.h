#ifndef FOREVERTAS_APP_SEARCH_SESSION_STORE_H
#define FOREVERTAS_APP_SEARCH_SESSION_STORE_H

#include "searches/search_runner.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace forevertas::app {

// Whose a search is, saved with its session (docs/TABS.md): the TAS it
// searched for and the tab it ran in.
struct SearchTags {
    QString tasId;
    QString tasName;
    QString tabId;
    QString tabName;
    std::uint64_t searchId = 0u;
    // the map, when already known (Create then does not load it again to tell)
    QString mapKey;
    QString mapName;
    // the tab's setup as the search started, as one of your setups is kept:
    // {code (a settings code), autorestart}
    QVariantMap setup;
};

struct SearchSessionLocation {
    QString mapKey;
    QString mapName;
    QString directory;
};

// A restart's result as it goes to its session's folder: small, so that one
// that cannot be saved yet can wait.
struct PreparedCycle {
    std::uint64_t restart = 0u;
    double score = 0.0;
    QString inputStem;       // the inputs' file name, without ".txt"
    QByteArray inputs;
    QJsonObject metadata;    // all but the inputs' file name
};

// The restart has a saved result already, which is never overwritten.
class CycleExists final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// One bounded, atomically written live best for an active session. Disk I/O
// is off the UI and search threads; the owner lock prevents History from
// presenting a live checkpoint as a stopped search.
class SearchRecoveryJournal {
public:
    explicit SearchRecoveryJournal(const SearchSessionLocation &session);
    ~SearchRecoveryJournal();
    void Publish(std::uint64_t restart, const QVariantMap &liveRow, const QString &inputs);
    void MarkCommitted(std::uint64_t restart);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class SearchSessionStore {
public:
    static constexpr std::size_t kCyclePageSize = 256;
    struct CyclePage {
        QVariantList rows;
        bool hasOlder = false;
        bool hasNewer = false;
    };
    static QVariantMap Session(const QString &directory);
    // The same from session.json already read.
    static QVariantMap SessionOf(const QString &directory, const QJsonObject &metadata);
    static QVariantMap Cycle(const QString &directory, std::uint64_t restart);
    // The running restart's best as a table row (Cycle's keys, plus running,
    // improvements and lastImprovementMs).
    static QVariantMap LiveRow(const SearchRequest &request, std::uint64_t restart,
                               const SearchLiveUpdate &live, int baseRevision = -1,
                               const SearchLiveUpdate *base = nullptr);
    static CyclePage ReadCyclePage(const QString &directory,
                                  std::optional<std::uint64_t> anchor = {}, bool older = true);
    static SearchSessionLocation Create(const SearchRequest &request,
                                        const SearchTags &tags = {},
                                        const QString &root = {});
    // The folder of a map's results and TASes under the results folder:
    // the one already there for mapKey, else a new one named after the map.
    static QString MapDirectory(const QString &mapKey, const QString &mapName,
                                const QString &root = {});
    static SearchSessionLocation Identify(const SearchRequest &request);
    // A map's sessions' folders, oldest first: those in its folder and in
    // its 0.3 key's. Only folder names are read.
    static QStringList SessionDirectories(const QString &mapKey, const QString &root = {});
    // A map's sessions that saved a restart, oldest first (Session's).
    static QVariantList SessionsForMap(const QString &mapKey,
                                       const QString &root = {});
    // The restarts a session saved, lowest first, from its files' names
    // (none is read).
    static std::vector<std::uint64_t> RestartNumbers(const QString &directory);
    // History calls this while listing sessions on its background thread.
    // Repeated reads and concurrent readers must not create duplicates.
    static void RecoverInterrupted(const QString &directory);
    // What History made of a session's restarts (summary.json), {} when it
    // has none; SaveSummary writes it, quietly when it cannot (History reads
    // the restarts again next time).
    static QVariantMap Summary(const QString &directory);
    static void SaveSummary(const QString &directory, const QVariantMap &summary);
    static QVariantList Cycles(const QString &directory);
    static QString Inputs(const QString &directory,
                          const QString &fileName);
    // The base inputs a restart searched from, by the TAS's base revision:
    // the session keeps each one it searched from (SaveBase writes it once).
    // Base is "" for a revision it does not have (older searches kept none).
    static void SaveBase(const QString &directory, int revision, const QString &script);
    static QString Base(const QString &directory, int revision);
    // The setup the search started with (SearchTags::setup), empty when it
    // was not saved (older searches). seeds: a restart's modifierSeeds, put
    // on the passes it searched with (autorestarts can change them).
    static QVariantMap Setup(const QString &directory, const QVariantList &seeds = {});
    // baseRevision: the TAS's base revision the restart searched from (-1:
    // not known); base: the base inputs' own result in that restart (saved
    // as "base": {score, metrics, objectiveScores}, what History's gain is
    // from), nullptr when the base had none.
    static PreparedCycle PrepareCycle(const SearchSessionLocation &session, const SearchRequest &request,
                                      std::uint64_t restartNumber, const SearchResult &result,
                                      int baseRevision = -1, const SearchLiveUpdate *base = nullptr);
    static PreparedCycle PrepareAbortedCycle(const SearchSessionLocation &session, const SearchRequest &request,
                                             std::uint64_t restartNumber, const SearchLiveUpdate &result,
                                             int baseRevision = -1, const SearchLiveUpdate *base = nullptr);
    // Throws when it cannot be saved; it can then be tried again.
    static void SavePrepared(const QString &directory, const PreparedCycle &cycle);
    static void SaveCycle(const SearchSessionLocation &session,
                          const SearchRequest &request,
                          std::uint64_t restartNumber,
                          const SearchResult &result,
                          int baseRevision = -1,
                          const SearchLiveUpdate *base = nullptr);
    static void SaveAbortedCycle(const SearchSessionLocation &session,
                                 const SearchRequest &request,
                                 std::uint64_t restartNumber,
                                 const SearchLiveUpdate &result,
                                 int baseRevision = -1,
                                 const SearchLiveUpdate *base = nullptr);
    // Where results are saved: the given root, else FOREVERTAS_AUTORESTARTS_ROOT,
    // else the chosen folder (kResultsFolderKey), else Documents.
    static QString Root(const QString &overrideRoot = {});
    static QString DefaultRoot();
    static constexpr char kResultsFolderKey[] = "search/resultsFolder";
    static constexpr char kResultFileNameKey[] = "search/resultFileName";
    // A target's result columns (label, kind, better), as saved with each restart.
    static QVariantList TargetColumns(const std::string &targetId, const OptionSettings &settings);
};

}  // namespace forevertas::app

#endif
