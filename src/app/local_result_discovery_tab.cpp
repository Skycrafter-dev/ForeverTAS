#include "app/local_result_discovery.h"

#include "app/tab_manager.h"
#include "app/tab_session.h"

#include <QCryptographicHash>
#include <QThread>

namespace forevertas::app {
namespace {
QByteArray Token(const QString &nativeSession) {
    return nativeSession.isEmpty()?QByteArray():
           QCryptographicHash::hash(nativeSession.toUtf8(),QCryptographicHash::Sha256);
}
LocalResultOwnerTag CachedOwner(const QVariantList &sessions,const QString &directory) {
    if (directory.isEmpty() || sessions.size()>2048) return {};
    std::optional<LocalResultOwnerTag> result;
    for (const auto &entry:sessions) {
        const auto session=entry.toMap();
        if (session.value(QStringLiteral("directory")).toString()!=directory) continue;
        if (result) return {}; // No uniqueness proof in the cached rows.
        bool okay=false;
        const auto serial=session.value(QStringLiteral("searchId")).toULongLong(&okay);
        result=LocalResultOwnerTag{session.value(QStringLiteral("tasId")).toString(),
                                  session.value(QStringLiteral("mapKey")).toString(),
                                  session.value(QStringLiteral("tabId")).toString(),
                                  okay && serial?std::optional<quint64>(serial):std::nullopt};
    }
    return result.value_or(LocalResultOwnerTag{});
}

std::optional<LocalResultSnapshot> ReadActiveResults(const TabManager &tabs, bool includeHistory) {
    if (QThread::currentThread()!=tabs.thread()) return std::nullopt;
    const auto *tab=tabs.current();
    if (!tab || !tab->controller() || !tab->setup() || !tab->tas() || !tab->viewer()) return std::nullopt;
    const auto &search=*tab->controller();
    LocalResultContext scope{tab->id(),tab->tas()->id(),tab->tas()->mapKey(),
                             tab->viewer()->selectedRunId(),tab->setup()->revision(),
                             search.searchSerial(),tab->tas()->baseRevision(),
                             Token(search.searchSessionDirectory()),
                             includeHistory ? Token(search.selectedSessionDirectory()) : QByteArray{},
                             search.running(),search.stopping(),{},{}};
    const auto sessions=search.sessionOptions();
    scope.currentOwner=CachedOwner(sessions,search.searchSessionDirectory());
    if (!includeHistory)
        return ReadLocalCachedResults(scope,search.liveRow(),{},-1,false,false);
    scope.historyOwner=CachedOwner(sessions,search.selectedSessionDirectory());
    return ReadLocalCachedResults(scope,search.liveRow(),search.cycleRows(),
                                  search.selectedCycleRestart(),search.historyHasOlder(),search.historyHasNewer());
}
} // namespace

std::optional<LocalResultSnapshot> ReadActiveLocalResults(const TabManager &tabs) {
    return ReadActiveResults(tabs, true);
}

std::optional<LocalResultSnapshot> ReadActiveLocalCurrentResult(const TabManager &tabs) {
    return ReadActiveResults(tabs, false);
}
} // namespace forevertas::app
