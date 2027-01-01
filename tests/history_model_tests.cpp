// History (HistoryModel, docs/TABS.md): nothing read until a panel shows
// it; a map's searches of every TAS (not another map's), their summaries
// (restarts, gains, best) kept and brought up to date, filtered by TAS and
// words, search numbers, sorting; a search opened: its restarts, the gain on
// the base each searched from, kept rows; searches of other sources (TAS
// together) and when the owner shows; and what the TASes panel does through
// the tabs (rename, branch, new from the start, open, delete). The History
// panel itself (HistoryPanel.qml): a search opened and back, a restart
// chosen by a search does not change the race view, a row chosen does; Keep,
// the TAS choice, keys, the owner column, what it says with nothing to show. The
// open dialog (OpenRunDialog.qml): one Open makes one TAS in one tab. What a
// row's search started with: its setup (with the restart's pass seeds) used in
// a tab, saved as a setup, and the base it searched from (the session's copy,
// else its TAS's revision) made the base. No game needed: the sessions are
// written as a search writes them.
//
//   forevertas-history-tests
#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/history_model.h"
#include "app/result_table.h"
#include "app/search_controller.h"
#include "app/search_session_store.h"
#include "app/setup_library.h"
#include "app/tab_manager.h"
#include "app/tas.h"
#include "app/tas_library.h"
#include "history_fixture.h"
#include "searches/algorithm_registry.h"
#include "share/share_code.h"

#include "viewer/race_timeline_item.h"

#include <QAbstractItemModelTester>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QThread>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QJSValue>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QEventLoop>
#include <QApplication>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <functional>
#include <random>

using namespace forevertas::app;
using forevertas::tests::FixtureRestart;
using forevertas::tests::FixtureSession;
using forevertas::tests::WriteSession;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

void Settle(int ms = 20) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

const QString kMap = QStringLiteral("00112233445566778899aabbccddeeff");

Tas *MakeTas(TasLibrary &library, const QString &name, const QString &script) {
    TasLibrary::NewTas values;
    values.mapKey = kMap;
    values.mapName = QStringLiteral("Test map");
    values.scenarioPath = QStringLiteral("/maps/test.Challenge.Gbx");
    values.name = name;
    values.baseScript = script;
    return library.create(values);
}

int RowOf(const HistoryModel &model, const QString &session, qint64 restart) {
    return model.indexOf(session, restart);
}

QVariant Role(const HistoryModel &model, int row, const char *role) {
    return model.get(row).value(QString::fromLatin1(role));
}

// Settles until History has read what it was asked to: its searches, the
// restarts of the search opened.
void WaitRead(const HistoryModel &model) {
    QElapsedTimer waited;
    waited.start();
    do Settle(10);
    while ((model.loading() || model.readingRows()) && waited.elapsed() < 5000);
    Settle();
}

// A restart more in a session already written: restart `from`'s, with another number and result.
void AddRestart(const QString &directory, qint64 from, qint64 restart, double result) {
    const auto path = [&directory](qint64 number) {
        return directory + QStringLiteral("/restart-%1.json").arg(number, 6, 10, QLatin1Char('0'));
    };
    QFile file(path(from));
    if (!file.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "Cannot read %s: %s\n", qPrintable(file.fileName()), qPrintable(file.errorString()));
        Check(false, "read the restart to copy");
        return;
    }
    QJsonObject cycle = QJsonDocument::fromJson(file.readAll()).object();
    QJsonArray metrics = cycle.value(QStringLiteral("metrics")).toArray();
    metrics.replace(0, result);
    cycle.insert(QStringLiteral("metrics"), metrics);
    cycle.insert(QStringLiteral("score"), result);
    cycle.insert(QStringLiteral("restart"), restart);
    forevertas::tests::WriteJson(path(restart), cycle);
}

void TestDistanceMissHistory() {
    using namespace forevertas;
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const tas = MakeTas(library, QStringLiteral("Distance checks"), QStringLiteral("0.00 press up\\n"));
    tabs.openTas(tas->id(), false);
    auto &model = *tabs.history();
    FixtureSession fixture;
    fixture.mapKey = kMap;
    fixture.tasId = tas->id();
    fixture.tasName = tas->name();
    fixture.tabId = tabs.current()->id();
    fixture.restarts = {{0}, {1}, {2}};
    const QString missDir = WriteSession(fixture);
    const QString reachDir = WriteSession(fixture);
    SearchRequest request{"", ""};
    request.evaluationTarget = {kDistanceTargetEvaluationId,
                                FindEvaluationTarget(kDistanceTargetEvaluationId)->defaultSettings};
    const QJsonArray cols = QJsonArray::fromVariantList(SearchSessionStore::TargetColumns(
            request.evaluationTarget.id, request.evaluationTarget.settings));
    const auto replace = [](const QString &path, const QJsonObject &patch) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) qFatal("Could not read Distance History fixture");
        auto object = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        for (auto it = patch.begin(); it != patch.end(); ++it) object.insert(it.key(), it.value());
        forevertas::tests::WriteJson(path, object);
    };
    const auto distance = [](int checkpoints, double metres) {
        return QJsonArray{QJsonValue(), checkpoints, metres, 4600};
    };
    for (const QString &dir : {missDir, reachDir}) {
        replace(dir + QStringLiteral("/session.json"),
                {{"targetId", kDistanceTargetEvaluationId}, {"targetLabel", "Distance"}});
        const QJsonObject common{{"targetId", kDistanceTargetEvaluationId}, {"columns", cols}};
        for (int i = 0; i != 3; ++i)
            replace(dir + QStringLiteral("/restart-00000%1.json").arg(i), common);
        replace(dir + QStringLiteral("/restart-000000.json"),
                {{"metrics", distance(0, 8.25)}, {"score", 1e12 + 1e6 + 8.25},
                 {"base", QJsonObject{{"metrics", distance(0, 12.25)}}}});
        replace(dir + QStringLiteral("/restart-000001.json"),
                {{"metrics", distance(1, 1.0)}, {"score", 1e12 + 2e6 + 1.0},
                 {"base", QJsonObject{{"metrics", distance(0, 3.0)}}}});
        replace(dir + QStringLiteral("/restart-000002.json"),
                {{"metrics", dir == missDir ? QJsonArray{QJsonValue(), QJsonValue(), QJsonValue(), QJsonValue()}
                                            : QJsonArray{4321, 0, 0, 4330}},
                 {"score", dir == missDir ? QJsonValue() : QJsonValue(4321)}});
    }
    // A summary written by a previously installed version skipped the misses.
    SearchSessionStore::SaveSummary(missDir,
                                    {{"upTo", 2}, {"restarts", 3}, {"resultLabel", "Reached at"},
                                     {"resultKind", "time"}, {"better", "lower"}});
    model.setHistoryShown(true);
    WaitRead(model);
    const auto search = [&model](const QString &key) {
        auto &searches = *model.searches();
        return searches.get(searches.indexOfKey(key));
    };
    Check(search(missDir).value(QStringLiteral("best")).toDouble() == 8.25 &&
                  search(missDir).value(QStringLiteral("bestRestart")).toInt() == 0,
          "miss-only History summary uses ranked remaining distance from existing records");
    Check(search(reachDir).value(QStringLiteral("best")).toDouble() == 4321.0 &&
                  search(reachDir).value(QStringLiteral("resultLabel")).toString() == QLatin1String("Reached at"),
          "when a later restart reaches the target, show its reach time, not the miss distance");
    Check(model.bestOfTas(tas->id()).value(QStringLiteral("session")).toString() == reachDir,
          "a smaller distance miss never outranks a successful reach in the TAS overview");
    model.setSearch(missDir);
    WaitRead(model);
    const int miss = RowOf(model, missDir, 0);
    const int fromAnotherCheckpoint = RowOf(model, missDir, 1);
    const int unscored = RowOf(model, missDir, 2);
    Check(miss >= 0 && Role(model, miss, "resultLabel").toString() == QLatin1String("Distance remaining") &&
                  Role(model, miss, "resultKind").toString() == QLatin1String("distance") &&
                  Role(model, miss, "result").toDouble() == 8.25 &&
                  Role(model, miss, "resultCellUnit").toString().contains(QLatin1String("m")) &&
                  Role(model, miss, "gain").toDouble() == 4.0,
          "History renders a miss in metres and compares it to its base at the same progress level");
    Check(fromAnotherCheckpoint >= 0 && !Role(model, fromAnotherCheckpoint, "gain").isValid() &&
                  unscored >= 0 && !Role(model, unscored, "result").isValid(),
          "do not compare metres across checkpoint counts or turn an unscored run into zero distance");
    model.reload();
    WaitRead(model);
    Check(search(missDir).value(QStringLiteral("best")).toDouble() == 8.25 &&
                  SearchSessionStore::Summary(missDir).value(QStringLiteral("distanceDisplayV1")).toBool(),
          "result survives a reload of the new summary cache");
}

void TestModel() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const wall = MakeTas(library, QStringLiteral("Wall line"), QStringLiteral("0.00 press up\n"));
    Tas *const late = MakeTas(library, QStringLiteral("Late brake"), QStringLiteral("0.00 press up\n2.00 press down\n"));
    tabs.openTas(wall->id(), false);
    const QString tabId = tabs.current()->id();
    HistoryModel &model = *tabs.history();
    HistorySearchesModel &searches = *model.searches();
    Check(model.mapKey() == kMap, "History follows the shown tab's map");

    // Wall line: two searches; Late brake: one, on another target
    FixtureSession first;
    first.mapKey = kMap;
    first.tasId = wall->id();
    first.tasName = wall->name();
    first.tabId = tabId;
    first.tabName = QStringLiteral("Main");
    first.createdMsAgo = 3600000;
    first.restarts = {{0, 105.0, 100.0, 1, 5000, 20000, QStringLiteral("0.00 press up\n0.50 press left\n"), 3000000},
                      {1, 100.0, 100.0, 1, 6000, 20000, QStringLiteral("0.00 press up\n"), 2900000}};
    const QString firstDirectory = WriteSession(first);
    FixtureSession second = first;
    second.createdMsAgo = 1800000;
    second.passes = {QStringLiteral("Input perturbation"), QStringLiteral("Steering")};
    second.restarts = {{0, 110.0, 104.0, 2, 9000, 30000, QStringLiteral("0.00 press up\n0.40 press left\n"), 1000000}};
    const QString secondDirectory = WriteSession(second);
    FixtureSession other;
    other.mapKey = kMap;
    other.tasId = late->id();
    other.tasName = late->name();
    other.tabId = QStringLiteral("closed-tab");
    other.tabName = QStringLiteral("Old tab");
    other.target = QStringLiteral("finish");
    other.createdMsAgo = 600000;
    // finish times in ns: 59.990 s from 60.000 s (better by 10 ms)
    other.restarts = {{0, 59.99e9, 60.0e9, 1, 2000, 5000, QStringLiteral("0.00 press up\n1.90 press down\n"), 100000},
                      {1, 60.1e9, std::nan(""), 1, 2000, 5000, QStringLiteral("0.00 press up\n"), 50000}};
    const QString otherDirectory = WriteSession(other);
    // a search of another map, in another map's folder
    FixtureSession elsewhere = first;
    elsewhere.mapKey = QStringLiteral("ffeeddccbbaa99887766554433221100");
    WriteSession(elsewhere);

    model.reload();
    Settle(50);
    Check(model.searchCount() == 0 && !model.loading() && searches.count() == 0,
          "nothing is read while no panel shows History");
    model.setHistoryShown(true);
    WaitRead(model);
    Check(model.searchCount() == 3 && searches.count() == 3 && model.count() == 0,
          "shown: every TAS's searches of the map (not another map's), no restart until one is opened");
    Check(QFileInfo::exists(firstDirectory + QStringLiteral("/summary.json")) &&
                  SearchSessionStore::Summary(firstDirectory).value(QStringLiteral("upTo")).toLongLong() == 1,
          "each search's summary is saved, up to its last restart");
    model.setTasFilter(wall->id());
    Settle();
    Check(searches.count() == 2 && model.tasSearchCount() == 2 && !model.severalTases(),
          "filtered on a TAS: its searches only");
    model.setTasFilter({});
    Settle();
    Check(searches.count() == 3 && model.severalTases(), "every TAS: several TASes shown");

    const auto search = [&searches](const QString &key) { return searches.get(searches.indexOfKey(key)); };
    Check(search(firstDirectory).value(QStringLiteral("restarts")).toInt() == 2 &&
                  search(firstDirectory).value(QStringLiteral("gains")).toInt() == 1 &&
                  search(firstDirectory).value(QStringLiteral("best")).toDouble() == 105.0 &&
                  search(firstDirectory).value(QStringLiteral("bestRestart")).toLongLong() == 0,
          "a search: its restarts, its gains and its best");
    Check(search(otherDirectory).value(QStringLiteral("best")).toDouble() == 59.99e9 &&
                  search(otherDirectory).value(QStringLiteral("gains")).toInt() == 1,
          "a search's best: lower is better for a time");
    Check(search(secondDirectory).value(QStringLiteral("searchNumber")).toInt() == 2 &&
                  search(firstDirectory).value(QStringLiteral("searchNumber")).toInt() == 1 &&
                  search(otherDirectory).value(QStringLiteral("searchNumber")).toInt() == 1,
          "searches are counted per TAS, oldest first");
    Check(search(firstDirectory).value(QStringLiteral("tabOpen")).toBool() &&
                  search(firstDirectory).value(QStringLiteral("tabName")).toString() == tabs.current()->name() &&
                  !search(otherDirectory).value(QStringLiteral("tabOpen")).toBool() &&
                  search(otherDirectory).value(QStringLiteral("tabName")).toString() == QStringLiteral("Old tab"),
          "a search's tab: the open tab's name, else the saved one");
    Check(search(firstDirectory).value(QStringLiteral("settings")).toString() == QStringLiteral("Brute force · 1 pass · CPU") &&
                  search(secondDirectory).value(QStringLiteral("passes")).toStringList().size() == 2,
          "what searched, in words, and its passes");
    Check(search(secondDirectory).value(QStringLiteral("tasBest")).toBool() &&
                  !search(firstDirectory).value(QStringLiteral("tasBest")).toBool() &&
                  search(otherDirectory).value(QStringLiteral("tasBest")).toBool(),
          "each TAS's best search is marked");

    // the searches' order
    searches.setSortKey(QStringLiteral("best"));
    searches.setSortAscending(false);
    Settle();
    Check(searches.get(0).value(QStringLiteral("resultLabel")).toString() == QStringLiteral("Finish time") &&
                  searches.get(1).value(QStringLiteral("best")).toDouble() == 110.0 &&
                  searches.get(2).value(QStringLiteral("best")).toDouble() == 105.0,
          "searches by best: grouped by result column, best first");
    searches.setSortKey(QStringLiteral("when"));
    Settle();
    Check(searches.get(0).value(QStringLiteral("key")).toString() == otherDirectory, "searches by when: newest first");
    model.setTextFilter(QStringLiteral("finish"));
    Settle();
    Check(searches.count() == 1, "words: the target");
    model.setTextFilter(QStringLiteral("wall steering"));
    Settle();
    Check(searches.count() == 1 && searches.get(0).value(QStringLiteral("key")).toString() == secondDirectory,
          "words: every word, TAS and passes");
    model.setTextFilter({});
    Settle();

    // a search opened: its restarts
    model.setSearch(firstDirectory);
    WaitRead(model);
    Check(model.count() == 2 && model.totalCount() == 2 &&
                  model.openedSearch().value(QStringLiteral("key")).toString() == firstDirectory,
          "a search opened: its restarts, and only its");
    const int gained = RowOf(model, firstDirectory, 0);
    const int same = RowOf(model, firstDirectory, 1);
    Check(gained >= 0 && std::abs(Role(model, gained, "gain").toDouble() - 5.0) < 1e-9 &&
                  std::abs(Role(model, gained, "change").toDouble() - 5.0) < 1e-9,
          "gain: the result less the base's own result (higher better)");
    Check(same >= 0 && Role(model, same, "gain").toDouble() == 0.0, "no gain when the base stayed the best");
    Check(Role(model, gained, "searchNumber").toInt() == 1 && Role(model, gained, "tabOpen").toBool(),
          "a restart says its search and tab");
    model.setSortKey(QStringLiteral("result"));
    model.setSortAscending(false);
    Settle();
    Check(Role(model, 0, "result").toDouble() == 105.0, "restarts by result: best first");
    model.setSortAscending(true);
    Settle();
    Check(Role(model, 0, "result").toDouble() == 100.0, "by result, ascending: worst first");
    model.setSortAscending(false);
    model.setImprovedOnly(true);
    Settle();
    Check(model.count() == 1, "gains only: the restarts better than their base");
    model.setImprovedOnly(false);
    model.setSearch(otherDirectory);
    WaitRead(model);
    const int finish = RowOf(model, otherDirectory, 0);
    const int unknown = RowOf(model, otherDirectory, 1);
    Check(finish >= 0 && std::abs(Role(model, finish, "gain").toDouble() - 0.01e9) < 1 &&
                  Role(model, finish, "change").toDouble() < 0,
          "gain: a time 10 ms lower is a gain (lower better), its change negative");
    Check(unknown >= 0 && !Role(model, unknown, "gain").isValid(), "no gain when the base's result is unknown");
    Check(Role(model, finish, "best").toBool() && !Role(model, unknown, "best").toBool(), "the TAS's best restart is marked");

    // a row chosen and kept
    model.setSearch(firstDirectory);
    WaitRead(model);
    SearchController *const controller = tabs.current()->controller();
    const int keptRow = RowOf(model, firstDirectory, 0);
    Check(controller->selectHistoryRow(firstDirectory, 0) &&
                  controller->selectedInputsText() == QStringLiteral("0.00 press up\n0.50 press left\n") &&
                  model.inputsOf(keptRow) == controller->selectedInputsText(),
          "a row chosen: its inputs");
    controller->keepInputs(controller->selectedInputsText(),
                           {{QStringLiteral("session"), firstDirectory}, {QStringLiteral("restart"), 0}});
    Settle();
    const QVariantList kept = Role(model, RowOf(model, firstDirectory, 0), "kept").toList();
    Check(kept.size() == 1 && kept.first().toMap().value(QStringLiteral("revision")).toInt() == 2 &&
                  kept.first().toMap().value(QStringLiteral("tasId")).toString() == wall->id(),
          "a kept row says which TAS and revision it became");
    Check(Role(model, RowOf(model, firstDirectory, 0), "tasRevision").toInt() == 2 &&
                  Role(model, RowOf(model, firstDirectory, 0), "baseRevision").toInt() == 1,
          "a row says the base revision it searched from and the TAS's now");
    const QVariantMap best = model.bestOfTas(wall->id());
    Check(best.value(QStringLiteral("result")).toDouble() == 110.0 &&
                  best.value(QStringLiteral("searchNumber")).toInt() == 2 &&
                  best.value(QStringLiteral("key")).toString() == secondDirectory + QStringLiteral("#0"),
          "a TAS's best (for the TASes panel)");
    Check(model.rowsOfTas(late->id()) == 2 && model.searchOf(secondDirectory).value(QStringLiteral("searchNumber")) == 2,
          "restarts of a TAS, a session's search number");
    wall->setName(QStringLiteral("Wall"));
    Settle();
    Check(Role(model, RowOf(model, firstDirectory, 0), "tasName").toString() == QStringLiteral("Wall") &&
                  search(firstDirectory).value(QStringLiteral("tasName")).toString() == QStringLiteral("Wall"),
          "a renamed TAS's searches and rows show its name now");

    // a restart saved after the summary: counted when History reads it again
    AddRestart(firstDirectory, 0, 2, 130.0);
    model.reload();
    WaitRead(model);
    Check(search(firstDirectory).value(QStringLiteral("restarts")).toInt() == 3 &&
                  search(firstDirectory).value(QStringLiteral("best")).toDouble() == 130.0 &&
                  SearchSessionStore::Summary(firstDirectory).value(QStringLiteral("upTo")).toLongLong() == 2 &&
                  model.count() == 3,
          "a restart saved after the summary: counted, the summary saved again, the opened search read again");
    model.setSearch({});
    Settle();
    Check(model.count() == 0, "no search opened: no restart");

    // other people's rows (TAS together): their own role names, as a search of theirs
    Check(!model.ownerShown(), "one owner: no owner shown");
    QStandardItemModel together;
    together.setItemRoleNames({{Qt::UserRole + 1, "personName"}, {Qt::UserRole + 2, "tasName"},
                               {Qt::UserRole + 3, "result"}, {Qt::UserRole + 4, "gain"},
                               {Qt::UserRole + 5, "source"}, {Qt::UserRole + 6, "at"},
                               {Qt::UserRole + 7, "person"}, {Qt::UserRole + 8, "rowId"}});
    auto *item = new QStandardItem;
    item->setData(QStringLiteral("Rio"), Qt::UserRole + 1);
    item->setData(QStringLiteral("Nosebug"), Qt::UserRole + 2);
    item->setData(QStringLiteral("512.31 km/h"), Qt::UserRole + 3);
    item->setData(QStringLiteral("+0.12"), Qt::UserRole + 4);
    item->setData(QStringLiteral("tab Main, restart 3"), Qt::UserRole + 5);
    item->setData(QDateTime::currentMSecsSinceEpoch(), Qt::UserRole + 6);
    item->setData(QStringLiteral("p7"), Qt::UserRole + 7);
    item->setData(QStringLiteral("r12"), Qt::UserRole + 8);
    together.appendRow(item);
    const QVariantMap theirRoles{{QStringLiteral("owner"), QStringLiteral("personName")},
                                 {QStringLiteral("ownerId"), QStringLiteral("person")},
                                 {QStringLiteral("resultText"), QStringLiteral("result")},
                                 {QStringLiteral("changeText"), QStringLiteral("gain")}};
    model.addSource(&together, theirRoles, QStringLiteral("another map"));
    Settle();
    Check(!model.ownerShown() && searches.count() == 3, "a source on another map: its searches don't show here");
    model.addSource(&together, theirRoles, kMap);
    Settle();
    int theirs = -1;
    for (int row = 0; row < searches.count(); ++row)
        if (!searches.get(row).value(QStringLiteral("local")).toBool()) theirs = row;
    const QVariantMap theirSearch = searches.get(theirs);
    Check(model.ownerShown() && searches.count() == 4 && model.othersCount() == 1 && theirs >= 0 &&
                  theirSearch.value(QStringLiteral("owner")).toString() == QStringLiteral("Rio") &&
                  theirSearch.value(QStringLiteral("bestText")).toString() == QStringLiteral("512.31 km/h") &&
                  theirSearch.value(QStringLiteral("restarts")).toInt() == 1,
          "another source's rows make a search of theirs; the owner shows");
    model.setSearch(theirSearch.value(QStringLiteral("key")).toString());
    Settle();
    Check(model.count() == 1 && Role(model, 0, "owner").toString() == QStringLiteral("Rio") &&
                  Role(model, 0, "resultText").toString() == QStringLiteral("512.31 km/h") &&
                  Role(model, 0, "changeText").toString() == QStringLiteral("+0.12") &&
                  Role(model, 0, "tasName").toString() == QStringLiteral("Nosebug") &&
                  Role(model, 0, "ownerId").toString() == QStringLiteral("p7") &&
                  Role(model, 0, "rowId").toString() == QStringLiteral("r12") && model.inputsOf(0).isEmpty(),
          "their search opened: their rows, mapped from their role names");
    together.item(0)->setData(QStringLiteral("513.00 km/h"), Qt::UserRole + 3);
    Settle();
    Check(Role(model, 0, "resultText").toString() == QStringLiteral("513.00 km/h"), "a source's change shows");
    model.setTasFilter(wall->id());
    Settle();
    Check(searches.count() == 2, "others' searches are not this TAS's");
    model.setTasFilter({});
    model.removeSource(&together);
    Settle();
    Check(!model.ownerShown() && searches.count() == 3 && model.count() == 0,
          "a source removed: its searches and rows go, the owner hides");
    model.setSearch({});
    // a map where only someone else has rows: the owner shows (else theirs would look like yours)
    HistoryModel only(nullptr, nullptr);
    const QString emptyMap = QStringLiteral("0123456789abcdef0123456789abcdef");
    only.setMapKey(emptyMap);
    only.setHistoryShown(true);
    only.addSource(&together, theirRoles, emptyMap);
    WaitRead(only);
    Check(only.ownerShown() && only.searches()->count() == 1 && only.searchCount() == 1 && only.othersCount() == 1,
          "only someone else's search: the owner still shows");
    only.removeSource(&together);

    // searches coming and moving: never a reset (a view would jump back to
    // its top on every live update of a search)
    int resets = 0, inserted = 0, moved = 0;
    QObject::connect(&searches, &QAbstractItemModel::modelAboutToBeReset, [&resets] { ++resets; });
    QObject::connect(&searches, &QAbstractItemModel::rowsInserted, [&inserted] { ++inserted; });
    QObject::connect(&searches, &QAbstractItemModel::layoutChanged, [&moved] { ++moved; });
    QObject::connect(&searches, &QAbstractItemModel::rowsMoved, [&moved] { ++moved; });
    const int before = searches.count();
    FixtureSession third = first;
    third.createdMsAgo = 1000;
    third.restarts = {{0, 120.0, 100.0, 1, 1000, 2000, QStringLiteral("0.00 press up\n"), 1000}};
    WriteSession(third);
    model.reload();
    WaitRead(model);
    Check(searches.count() == before + 1 && inserted >= 1 && resets == 0, "a new search: inserted, no reset");
    searches.setSortKey(QStringLiteral("best"));
    Settle();
    Check(moved >= 1 && resets == 0 && searches.count() == before + 1, "a new order: searches moved, no reset");
    model.setHistoryShown(false);
}

QObject *Find(QObject *root, const QString &name) {
    if (root->objectName() == name) return root;
    if (auto *item = qobject_cast<QQuickItem *>(root)) {
        for (QQuickItem *child : item->childItems())
            if (QObject *found = Find(child, name)) return found;
    }
    for (QObject *child : root->children())
        if (QObject *found = Find(child, name)) return found;
    return nullptr;
}

// The panel on the rows of a map, with a search and a race view of its own.
void TestPanel() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const wall = MakeTas(library, QStringLiteral("Wall line"), QStringLiteral("base\n"));
    Tas *const late = MakeTas(library, QStringLiteral("Late brake"), QStringLiteral("base\n"));
    tabs.openTas(wall->id(), false);
    FixtureSession first;
    first.mapKey = kMap;
    first.tasId = wall->id();
    first.tasName = wall->name();
    first.restarts = {{0, 105.0, 100.0, 1, 5000, 20000, QStringLiteral("winner0\n"), 3000},
                      {1, 101.0, 100.0, 1, 5000, 20000, QStringLiteral("winner1\n"), 2000}};
    const QString directory = WriteSession(first);
    FixtureSession other = first;
    other.tasId = late->id();
    other.tasName = late->name();
    other.restarts = {{0, 99.0, 98.0, 1, 5000, 20000, QStringLiteral("other\n"), 1000}};
    WriteSession(other);

    auto &prefs = AppPreferences::Instance();
    const QString searchSortKey = QStringLiteral("historySort/v1/searches");
    const QString restartSortKey = QStringLiteral("historySort/v1/restarts");
    const QVariant previousSearchSort = prefs.uiSetting(searchSortKey, QStringLiteral("{}"));
    const QVariant previousRestartSort = prefs.uiSetting(restartSortKey, QStringLiteral("{}"));
    prefs.setUiSetting(searchSortKey, QStringLiteral(R"({"key":"raceAt","ascending":false})"));
    prefs.setUiSetting(restartSortKey, QStringLiteral("{"));
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theTabs"), &tabs);
    QQmlComponent component(&engine);
    component.setData(R"QML(
        import QtQuick
        import "."
        Window {
            width: 900
            height: 500
            visible: true
            property QtObject c: QtObject {
                signal historyChanged()
                property bool running: false
                property string baseInputScript: "base\n"
                property string selectedInputsText: ""
                property string selectedSessionDirectory: ""
                property double selectedCycleRestart: -1
                property string replayPath: ""
                property var tas: null
                property string kept: ""
                property bool basePreviewed: false
                function selectHistoryRow(directory, restart) {
                    selectedSessionDirectory = directory
                    selectedCycleRestart = restart
                    selectedInputsText = "winner" + restart + "\n"
                    historyChanged()
                    return true
                }
                function previewBaseInputs() { basePreviewed = true }
                function keepInputs(script, source) { kept = script + "@" + source.restart }
            }
            property QtObject v: QtObject {
                signal inputsOutlined(string key, var points)
                signal sceneChanged()
                property string previewInputScript: "base\n"
                property bool previewingHistory: false
                property bool loaded: true
                function isMapLoaded(packs, replay) { return true }
                function refreshInputPreview() {}
                function loadMap(packs, replay) {}
                function outlineInputs(key, script, points) {}
            }
            HistoryPanel { objectName: "probe"; anchors.fill: parent; tabs: theTabs; controller: c; viewer: v }
        }
    )QML", QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/HistoryPanelProbe.qml")));
    std::unique_ptr<QObject> window(component.create());
    if (!window) {
        std::printf("FAIL the History panel: %s\n", qPrintable(component.errorString()));
        ++failures;
        return;
    }
    Settle(100);
    QObject *const panel = Find(window.get(), QStringLiteral("probe"));
    QObject *const c = window->property("c").value<QObject *>();
    QObject *const v = window->property("v").value<QObject *>();
    HistoryModel &model = *tabs.history();
    HistorySearchesModel &searches = *model.searches();
    WaitRead(model);
    Check(model.historyShown() && searches.count() == 1 && model.tasFilter() == wall->id() && model.count() == 0,
          "the panel shows: this TAS's searches first, no restart until one is opened");
    QMetaObject::invokeMethod(panel, "openSearch", Q_ARG(QVariant, 0));
    WaitRead(model);
    Check(model.search() == directory && model.count() == 2 && panel->property("opened").toBool(),
          "a search clicked: its restarts");
    const auto columns = [&](const char *which) {
        QStringList ids;
        for (const QVariant &column : panel->property(which).toList())
            ids.append(column.toMap().value(QStringLiteral("id")).toString());
        return ids;
    };
    Check(columns("layoutColumns").value(1) == QStringLiteral("when") &&
                  model.sortKey() == QStringLiteral("when") && !model.sortAscending() &&
                  searches.sortKey() == QStringLiteral("when") && !searches.sortAscending() &&
                  Role(model, 0, "restart").toLongLong() == 1,
          "invalid saved preferences: When is the first data column, latest restart first (not best result)");
    // refreshes of the rows (a restart saved, a filter, a reading again) keep
    // the columns: the rows' cells are not made again each time
    QQmlExpression keepColumns(QQmlEngine::contextForObject(panel), panel,
                        QStringLiteral("(function () { const rows = layoutColumns, listed = searchLayoutColumns;"
                                       " return function () { return rows === layoutColumns"
                                       " && listed === searchLayoutColumns } })()"));
    QJSValue columnsKept = keepColumns.evaluate().value<QJSValue>();
    model.setImprovedOnly(true);
    model.setImprovedOnly(false);
    model.reload();
    WaitRead(model);
    Check(columnsKept.isCallable() && columnsKept.call().toBool() && model.count() == 2,
          "refreshes of the rows keep the columns (the cells are not made again)");
    // a search picks its newest restart: the race view stays as it is
    c->setProperty("selectedSessionDirectory", directory);
    c->setProperty("selectedCycleRestart", 1);
    QMetaObject::invokeMethod(c, "historyChanged");
    Settle();
    Check(panel->property("selectedKey").toString() == directory + QStringLiteral("#1") &&
                  v->property("previewInputScript").toString() == QStringLiteral("base\n") &&
                  !v->property("previewingHistory").toBool(),
          "a restart a search chose is marked, the race view is left alone");
    // a row chosen: its run in the race view, Keep makes it the base
    const int row = model.indexOf(directory, 0);
    QMetaObject::invokeMethod(panel, "choose", Q_ARG(QVariant, row), Q_ARG(QVariant, true));
    Settle();
    auto *const showBase = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("previewBaseInputsButton")));
    Check(v->property("previewInputScript").toString() == QStringLiteral("winner0\n") &&
                  v->property("previewingHistory").toBool() && showBase != nullptr && showBase->isVisible(),
          "a row chosen: its inputs in the race view, Show base offered");
    auto *const keep = Find(window.get(), QStringLiteral("historyKeepButton"));
    Check(keep != nullptr && keep->property("enabled").toBool(), "Keep is offered for a row of this TAS");
    QMetaObject::invokeMethod(keep, "clicked");
    Check(c->property("kept").toString() == QStringLiteral("winner0\n@0"), "Keep: the row's inputs, from that row");
    // what its search started with: the base its restart searched from (the TAS's revision 1)
    QObject *const setupButton = Find(window.get(), QStringLiteral("historySetupButton"));
    QObject *const baseButton = Find(window.get(), QStringLiteral("historyBaseButton"));
    Check(setupButton != nullptr && setupButton->property("visible").toBool() && baseButton != nullptr &&
                  baseButton->property("visible").toBool(),
          "a row chosen: Setup it searched with and Base it searched from offered");
    QMetaObject::invokeMethod(baseButton, "clicked");
    Settle();
    QObject *const showSearchBase = Find(baseButton, QStringLiteral("historyShowSearchBase"));
    Check(showSearchBase != nullptr && showSearchBase->property("enabled").toBool(),
          "Base it searched from: its TAS's revision is there");
    if (showSearchBase != nullptr) QMetaObject::invokeMethod(showSearchBase, "triggered");
    Settle();
    Check(v->property("previewInputScript").toString() == QStringLiteral("base\n") &&
                  v->property("previewingHistory").toBool(),
          "Base it searched from: its run in the race view");
    // Keys move in the current visible order; the earlier #0 is second.
    auto *const table = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyTable")));
    qobject_cast<QQuickWindow *>(window.get())->requestActivate();
    if (table) table->forceActiveFocus();
    QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
    QCoreApplication::sendEvent(qobject_cast<QQuickWindow *>(window.get()), &up);
    Settle();
    Check(panel->property("selectedKey").toString() == directory + QStringLiteral("#1") &&
                  v->property("previewInputScript").toString() == QStringLiteral("winner1\n"),
          "Up chooses the newer restart in the visible order");
    auto *const quickWindow = qobject_cast<QQuickWindow *>(window.get());
    const QString layoutKey = QStringLiteral("resultColumns/v1/history-restarts");
    const QVariant previousLayout = prefs.uiSetting(layoutKey, QStringLiteral("{}"));
    prefs.setUiSetting(layoutKey, QStringLiteral("{}"));
    quickWindow->setWidth(330);
    Settle();
    auto *const scrollbar = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyRestartHorizontalScrollBar")));
    auto *const copy = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyCopyButton")));
    Check(columns("layoutColumns").contains(QStringLiteral("result")) &&
                  columns("layoutColumns").contains(QStringLiteral("gain")) &&
                  columns("layoutColumns").contains(QStringLiteral("elapsed")) &&
                  columns("layoutColumns").contains(QStringLiteral("raceAt")) &&
                  scrollbar && scrollbar->isVisible() && scrollbar->property("active").toBool(),
          "narrow, a search's restarts: retain every chosen column and show a scrollbar without hover");
    const auto centre = [](QQuickItem *item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
    };
    if (table && copy) {
        const QPointF copyPosition = centre(copy);
        table->setProperty("contentX", table->property("contentWidth").toDouble() - table->width());
        Settle();
        Check(table->property("contentX").toDouble() > 0 && copy->isEnabled() && centre(copy) == copyPosition,
              "Copy stays reachable at the same position while the restart table scrolls");
        table->setProperty("contentX", 0);
    }
    quickWindow->setWidth(410);
    Settle();
    const auto mouse = [&](QEvent::Type type, QPointF at, Qt::MouseButton changed, Qt::MouseButtons buttons) {
        QMouseEvent event(type, at, at, quickWindow->mapToGlobal(at), changed, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(quickWindow, &event);
    };
    const auto click = [&](QQuickItem *item) {
        if (!item) return;
        const QPointF p = centre(item);
        mouse(QEvent::MouseButtonPress, p, Qt::LeftButton, Qt::LeftButton);
        mouse(QEvent::MouseButtonRelease, p, Qt::LeftButton, Qt::NoButton);
        Settle();
    };
    auto *const when = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyHeader_when")));
    auto *const at = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyHeader_raceAt")));
    auto *const result = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyHeader_result")));
    Check(when && at && result, "History has distinct recorded time, race time and score headers");
    click(when);
    Check(model.sortKey() == QStringLiteral("when") && model.sortAscending() &&
                  Role(model, 0, "restart").toLongLong() == 0,
          "click When: oldest first using recorded time");
    click(result);
    const auto savedSort = [&](const QString &key) {
        return QJsonDocument::fromJson(prefs.uiSetting(key, QString()).toString().toUtf8()).object();
    };
    const auto restartSort = savedSort(restartSortKey);
    Check(model.sortKey() == QStringLiteral("result") && !model.sortAscending() &&
                  Role(model, 0, "restart").toLongLong() == 0 &&
                  restartSort.value(QStringLiteral("key")).toString() == QStringLiteral("result") &&
                  restartSort.value(QStringLiteral("ascending")) == QJsonValue(false) &&
                  searches.sortKey() == QStringLiteral("when"),
          "click Result: best first; preference is persisted independently of searches");
    if (at && when) {
        const QString sort = model.sortKey();
        const bool ascending = model.sortAscending();
        const auto from = centre(at);
        const auto to = when->mapToScene(QPointF(5, when->height() / 2));
        mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        for (int step = 1; step <= 8; ++step) {
            mouse(QEvent::MouseMove, from + (to - from) * (step / 8.0), Qt::NoButton, Qt::LeftButton);
            Settle(5);
        }
        mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
        Settle();
        Check(columns("layoutColumns").value(1) == QStringLiteral("raceAt") &&
                      model.sortKey() == sort && model.sortAscending() == ascending,
              "dragging History's At header moves the column without changing the order of the rows");
        auto *const firstHeader = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyHeader_raceAt")));
        if (firstHeader) {
            const auto click = centre(firstHeader);
            mouse(QEvent::MouseButtonPress, click, Qt::RightButton, Qt::RightButton);
            mouse(QEvent::MouseButtonRelease, click, Qt::RightButton, Qt::NoButton);
            Settle(75);
        }
        auto *const columnMenu = Find(window.get(), QStringLiteral("historyRestartColumnMenu"));
        auto *const elapsed = columnMenu ? qobject_cast<QQuickItem *>(
                Find(columnMenu, QStringLiteral("toggleResultColumn_elapsed"))) : nullptr;
        Check(columnMenu && columnMenu->property("opened").toBool() && elapsed,
              "right-clicking History's header exposes the shared column menu");
        if (elapsed) {
            QMetaObject::invokeMethod(elapsed, "triggered");
            QMetaObject::invokeMethod(columnMenu, "close");
            Settle();
            const auto saved = QJsonDocument::fromJson(prefs.uiSetting(layoutKey, QString()).toString().toUtf8()).object();
            Check(!columns("layoutColumns").contains(QStringLiteral("elapsed")) &&
                          saved.value(QStringLiteral("hidden")).toArray().contains(QStringLiteral("elapsed")) &&
                          saved.value(QStringLiteral("order")).toArray().at(0).toString() == QStringLiteral("raceAt"),
                  "History saves the visibility and its order independently of Current Best");
        }
    }
    quickWindow->setWidth(900);
    Settle();
    Check(scrollbar && !scrollbar->isVisible(), "no scrollbar at all once the selected columns fit");
    prefs.setUiSetting(layoutKey, previousLayout);
    Settle();
    // back to the searches
    QKeyEvent backspace(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    QCoreApplication::sendEvent(qobject_cast<QQuickWindow *>(window.get()), &backspace);
    Settle();
    Check(model.search().isEmpty() && !panel->property("opened").toBool() && model.count() == 0 &&
                  panel->property("selectedSearchKey").toString() == directory,
          "Backspace: back to the searches, the one opened still chosen");
    auto *const searchIndex = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyHeader_search")));
    click(searchIndex);
    click(searchIndex);
    const auto searchSort = savedSort(searchSortKey);
    Check(searchIndex && searches.sortKey() == QStringLiteral("search") && searches.sortAscending() &&
                  searchSort.value(QStringLiteral("key")).toString() == QStringLiteral("search") &&
                  searchSort.value(QStringLiteral("ascending")) == QJsonValue(true) &&
                  model.sortKey() == QStringLiteral("result"),
          "searches retain their own clicked sort and direction without overwriting restart order");
    // every TAS, one click away; the TAS column then
    auto *const all = Find(window.get(), QStringLiteral("historyAllTases"));
    QMetaObject::invokeMethod(all, "clicked");
    Settle();
    Check(searches.count() == 2 && columns("searchLayoutColumns").contains(QStringLiteral("tas")) &&
                  !columns("searchLayoutColumns").contains(QStringLiteral("owner")),
          "All TASes: every TAS's searches, with their TAS; no owner while all are yours");
    QStandardItemModel together;
    together.setItemRoleNames({{Qt::UserRole + 1, "owner"}, {Qt::UserRole + 2, "tasName"},
                               {Qt::UserRole + 3, "resultText"}});
    auto *item = new QStandardItem;
    item->setData(QStringLiteral("Rio"), Qt::UserRole + 1);
    item->setData(QStringLiteral("Nosebug"), Qt::UserRole + 2);
    item->setData(QStringLiteral("101.00"), Qt::UserRole + 3);
    together.appendRow(item);
    model.addSource(&together);
    Settle();
    Check(columns("searchLayoutColumns").contains(QStringLiteral("owner")) && searches.count() == 3,
          "someone else's search: the owner shows");
    // a TAS of this map with no search yet, beside someone else's: the panel says where the searches are
    Tas *const fresh = MakeTas(library, QStringLiteral("Fresh line"), QStringLiteral("base\n"));
    QMetaObject::invokeMethod(panel, "showTas", Q_ARG(QVariant, fresh->id()));
    Settle();
    auto *const emptyText = Find(window.get(), QStringLiteral("historyEmptyText"));
    auto *const showAll = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyShowAll")));
    Check(searches.count() == 0 && emptyText != nullptr && emptyText->property("text").toString().contains(QStringLiteral("3 searches")) &&
                  emptyText->property("text").toString().contains(QStringLiteral("someone else's")) &&
                  showAll != nullptr && showAll->isVisible(),
          "a TAS with no search: says how many other TASes have (someone else's too), and shows them in a click");
    QMetaObject::invokeMethod(showAll, "clicked");
    Settle();
    Check(searches.count() == 3 && panel->property("scope").toString() == QStringLiteral("all"), "Show all TASes: every search");
    model.removeSource(&together);
    Settle();
    // narrow: the least needed columns go first; the number, best and TAS stay
    qobject_cast<QQuickWindow *>(window.get())->setWidth(330);
    Settle();
    Check(columns("searchLayoutColumns").contains(QStringLiteral("best")) &&
                  columns("searchLayoutColumns").contains(QStringLiteral("tas")) &&
                  !columns("searchLayoutColumns").contains(QStringLiteral("when")),
          "narrow, every TAS: best and TAS stay");
    QMetaObject::invokeMethod(Find(window.get(), QStringLiteral("historyThisTas")), "clicked");
    Settle();
    Check(columns("searchLayoutColumns").contains(QStringLiteral("best")) &&
                  columns("searchLayoutColumns").contains(QStringLiteral("when")) &&
                  !columns("searchLayoutColumns").contains(QStringLiteral("tas")),
          "narrow, this TAS: best and when");
    // hidden (another tab of its dock group shown): History no longer shown
    panel->setProperty("visible", false);
    Settle();
    Check(!model.historyShown(), "the panel hidden: History is not shown");
    model.setSortOrder(QStringLiteral("base"), true);
    searches.setSortOrder(QStringLiteral("best"), false);
    std::unique_ptr<QObject> reopened(component.create());
    Settle();
    Check(reopened && model.sortKey() == QStringLiteral("result") && !model.sortAscending() &&
                  searches.sortKey() == QStringLiteral("search") && searches.sortAscending(),
          "re-created History restores both sorts, independent of temporary model state");
    reopened.reset();
    prefs.setUiSetting(searchSortKey, previousSearchSort);
    prefs.setUiSetting(restartSortKey, previousRestartSort);
}

// A view reads the rows shown at any time: also between a change of the
// rows (a restart saved, a source's rows read again or removed, another map)
// and the refresh it schedules, in the same call (a search's restart saved:
// the History panel follows the controller's row at once). Each row read
// must still be the one shown (under AddressSanitizer: no freed row read).
// The open dialog: one click on Open opens once (one TAS, one tab), whatever
// the dialog's button box does with the click.
void TestOpenOnce() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const wall = MakeTas(library, QStringLiteral("Wall line"), QStringLiteral("base\n"));
    tabs.openTas(wall->id(), false);
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theTabs"), &tabs);
    QQmlComponent component(&engine);
    component.setData(R"QML(
        import QtQuick
        import "."
        Window {
            width: 700
            height: 500
            visible: true
            OpenRunDialog { objectName: "dialog"; tabs: theTabs; width: 440 }
        }
    )QML", QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/OpenRunDialogProbe.qml")));
    std::unique_ptr<QObject> window(component.create());
    if (!window) {
        std::printf("FAIL the open dialog: %s\n", qPrintable(component.errorString()));
        ++failures;
        return;
    }
    QObject *const dialog = Find(window.get(), QStringLiteral("dialog"));
    const auto open = [&](const QVariantMap &plan) {
        QMetaObject::invokeMethod(dialog, "show", Q_ARG(QVariant, plan));
        Settle(100);
        QObject *const confirm = Find(window.get(), QStringLiteral("openRunConfirm"));
        if (confirm != nullptr) QMetaObject::invokeMethod(confirm, "clicked");
        Settle(200);
    };
    const QVariantMap base{{QStringLiteral("path"), QStringLiteral("/maps/test.Challenge.Gbx")},
                           {QStringLiteral("mapKey"), kMap},
                           {QStringLiteral("mapName"), QStringLiteral("Test map")},
                           {QStringLiteral("activeTabEmpty"), false},
                           {QStringLiteral("activeTabSearching"), false},
                           {QStringLiteral("together"), true}};
    // someone's best, branched: a new TAS in a new tab
    QVariantMap branch = base;
    branch.insert(QStringLiteral("name"), QStringLiteral("Nosebug from Alice"));
    branch.insert(QStringLiteral("hasInputs"), true);
    branch.insert(QStringLiteral("inputs"), QStringLiteral("0.00 press up\n"));
    branch.insert(QStringLiteral("runLabel"), QStringLiteral("Alice's best"));
    branch.insert(QStringLiteral("tases"), tabs.tasChoices(kMap, QStringLiteral("/maps/test.Challenge.Gbx"), std::nullopt, true));
    const int tabsBefore = tabs.count();
    const int tasesBefore = static_cast<int>(library.tasesForMap(kMap).size());
    open(branch);
    Check(tabs.count() == tabsBefore + 1 && static_cast<int>(library.tasesForMap(kMap).size()) == tasesBefore + 1 &&
                  !dialog->property("opened").toBool(),
          "one Open: one new TAS in one new tab");
    // the map of a session where you have TASes: the newest is chosen, nothing new made
    QVariantMap map = base;
    map.insert(QStringLiteral("name"), QStringLiteral("Test map"));
    map.insert(QStringLiteral("hasInputs"), false);
    map.insert(QStringLiteral("tases"), tabs.tasChoices(kMap, QStringLiteral("/maps/test.Challenge.Gbx"), std::nullopt, false));
    map.insert(QStringLiteral("defaultTas"), wall->id());
    QMetaObject::invokeMethod(dialog, "show", Q_ARG(QVariant, map));
    Settle(100);
    Check(dialog->property("tasChoice").toString() == wall->id(), "opening the map: your TAS of it is chosen first");
    QMetaObject::invokeMethod(dialog, "close");
    Settle(100);
}

void UseFixtureRoot(const QTemporaryDir &root) {
    if (!root.isValid() || !qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8()) ||
        SearchSessionStore::Root({}) != root.path())
        qFatal("Cannot isolate the History test directory: %s", qPrintable(root.errorString()));
}

void TestLivePageLimit() {
    TasLibrary library; TabManager tabs(library); tabs.restore();
    auto *tas=MakeTas(library,QStringLiteral("Page limit"),QStringLiteral("0.00 press up\n"));
    tabs.openTas(tas->id(),false);
    auto &model=*tabs.history();
    FixtureSession data; data.mapKey=kMap;data.tasId=tas->id();data.tasName=tas->name();data.tabId=tabs.current()->id();
    data.restarts={{0,100.0,100.0,1,5000,20000,QStringLiteral("0.00 press up\n"),1000}};
    auto directory=WriteSession(data);
    model.setHistoryShown(true);WaitRead(model);model.setSearch(directory);
    // Deliberately do not deliver the page-read completion until the live burst ends.
    constexpr int last=300;
    for(int r=1;r<=last;++r) {AddRestart(directory,0,r,100.0+r);emit tabs.historyRowSaved(kMap,directory,r);}
    WaitRead(model);
    QSet<int> seen; for(int row=0;row<model.count();++row) seen.insert(model.get(row).value(QStringLiteral("restart")).toInt());
    Check(model.truncated() && model.count()==int(SearchSessionStore::kCyclePageSize) &&
          seen.contains(last) && !seen.contains(last-int(SearchSessionStore::kCyclePageSize)),
          "live saves during page read retain only the newest 256 restart rows");
    for(int r=last+1;r<=last+5;++r) {AddRestart(directory,0,r,100.0+r);emit tabs.historyRowSaved(kMap,directory,r);}
    WaitRead(model);
    Check(model.truncated() && model.count()==int(SearchSessionStore::kCyclePageSize),
          "live saves after page read remain capped");
    model.setAllRestarts(true); WaitRead(model);
    Check(model.count()==last+6 && !model.truncated(),"All restarts reloads every retained on-disk row");
}

void TestListingSaveRace() {
    TasLibrary library; TabManager tabs(library); tabs.restore();
    auto *tas=MakeTas(library,QStringLiteral("Listing race"),QStringLiteral("0.00 press up\n"));
    tabs.openTas(tas->id(),false);
    auto &model=*tabs.history();
    FixtureSession data; data.mapKey=kMap;data.tasId=tas->id();data.tasName=tas->name();data.tabId=tabs.current()->id();
    data.restarts={{0,100.0,100.0,1,5000,20000,QStringLiteral("0.00 press up\n"),1000}};
    auto first=WriteSession(data);
    const auto summary=first+QStringLiteral("/summary.json");
    QFile::remove(summary); // our temporary fixture: serializer writes this after enumerating directories
    model.setHistoryShown(true);
    model.reload(); // starts the worker synchronously; do not deliver its queued reply yet
    QElapsedTimer clock; clock.start();
    while(!QFileInfo::exists(summary) && clock.elapsed()<5000) QThread::msleep(3);
    Check(QFileInfo::exists(summary) && model.loading(),"fixture listing has captured its directory snapshot");
    auto late=WriteSession(data);
    emit tabs.historySessionCreated(kMap,late); emit tabs.historyRowSaved(kMap,late,0);
    WaitRead(model);
    bool present=false;
    for(int r=0;r<model.searches()->count();++r)
        present |= model.searches()->get(r).value(QStringLiteral("key")).toString()==late;
    Check(present,"a completed session notified during listing still appears without reopening History");
}

// What the list tells of its changes, done to a copy, gives the list: restarts come, change their result and are sorted
// at random. Those few changes are never told as a whole new order (a view goes back to its top then).
void TestChangesTold() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const tas = MakeTas(library, QStringLiteral("Wall line"), QStringLiteral("0.00 press up\n"));
    tabs.openTas(tas->id(), false);
    HistoryModel &model = *tabs.history();
    FixtureSession session;
    session.mapKey = kMap;
    session.tasId = tas->id();
    session.tasName = tas->name();
    session.tabId = tabs.current()->id();
    for (int i = 0; i < 12; ++i) session.restarts.push_back({i, 100.0 + i, 90.0, 1, 5000, 20000, QStringLiteral("0.00 press up\n"), 60000 - i * 1000});
    const QString directory = WriteSession(session);
    model.setHistoryShown(true);
    WaitRead(model);
    model.setSearch(directory);
    WaitRead(model);
    const QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    const auto line = [&model](int row) {
        return Role(model, row, "key").toString() + u' ' + Role(model, row, "resultText").toString();
    };
    const auto list = [&] {
        QStringList lines;
        for (int row = 0; row < model.count(); ++row) lines.push_back(line(row));
        return lines;
    };
    QStringList copy = list();
    int orders = 0, moves = 0, inserts = 0;
    QObject context;
    QObject::connect(&model, &QAbstractItemModel::rowsInserted, &context, [&](const QModelIndex &, int first, int last) {
        ++inserts;
        for (int row = first; row <= last; ++row) copy.insert(row, line(row));
    });
    QObject::connect(&model, &QAbstractItemModel::rowsRemoved, &context, [&](const QModelIndex &, int first, int last) {
        copy.remove(first, last - first + 1);
    });
    QObject::connect(&model, &QAbstractItemModel::rowsMoved, &context, [&](const QModelIndex &, int from, int, const QModelIndex &, int to) {
        ++moves;
        copy.move(from, to > from ? to - 1 : to);
    });
    QObject::connect(&model, &QAbstractItemModel::layoutChanged, &context, [&] { ++orders; copy = list(); });
    QObject::connect(&model, &QAbstractItemModel::modelReset, &context, [&] { ++orders; copy = list(); });
    QObject::connect(&model, &QAbstractItemModel::dataChanged, &context, [&](const QModelIndex &first, const QModelIndex &last) {
        for (int row = first.row(); row <= last.row(); ++row) copy[row] = line(row);
    });
    std::mt19937 random(7);
    const auto below = [&random](unsigned n) { return static_cast<int>(random() % n); };
    qint64 next = 12;
    bool same = true;
    int unexpected = 0;
    for (int step = 0; step < 150; ++step) {
        const bool sort = step % 15 == 14;
        orders = 0;
        if (sort) {
            const QStringList keys{QStringLiteral("when"), QStringLiteral("result"), QStringLiteral("restart")};
            model.setSortOrder(keys.at(below(3)), below(2) == 0);
        } else {
            // up to four at once: new ones, or a changed result
            for (int changes = 1 + below(4); changes > 0; --changes) {
                const qint64 restart = below(2) == 0 ? next++ : 1 + below(static_cast<unsigned>(next - 1));
                AddRestart(directory, 0, restart, 50.0 + below(1000) / 7.0);
            }
            model.reload();
        }
        WaitRead(model);
        if (copy != list() || model.count() != next) same = false;
        if (!sort) unexpected += orders;
    }
    Check(same, "changes told, done to a copy, give the list");
    Check(unexpected == 0 && moves > 20 && inserts > 50, "a restart that comes or changes is not told as a new order");
    std::printf("     %d moves, %d inserts, %d new orders\n", moves, inserts, unexpected);
}

void TestRowsReadBeforeRefresh() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const tas = MakeTas(library, QStringLiteral("Wall line"), QStringLiteral("0.00 press up\n"));
    tabs.openTas(tas->id(), false);
    HistoryModel &model = *tabs.history();
    FixtureSession first;
    first.mapKey = kMap;
    first.tasId = tas->id();
    first.tasName = tas->name();
    first.tabId = tabs.current()->id();
    first.tabName = QStringLiteral("Main");
    first.restarts = {{0, 100.0, 100.0, 1, 5000, 20000, QStringLiteral("0.00 press up\n"), 1000}};
    const QString directory = WriteSession(first);
    model.setHistoryShown(true);
    WaitRead(model);
    model.setSearch(directory);
    WaitRead(model);
    Check(model.count() == 1, "rows read before a refresh: one row to start with");

    int reads = 0;
    bool consistent = true;
    const auto readShown = [&] {
        for (int row = 0; row < model.count(); ++row) {
            const QVariantMap values = model.get(row);
            ++reads;
            if (model.indexOfKey(values.value(QStringLiteral("key")).toString()) != row ||
                values.value(QStringLiteral("tasName")).toString().isEmpty())
                consistent = false;
        }
    };
    // restarts saved one after another, each read at once (the list of
    // saved rows grows, and moves, before the refresh)
    for (qint64 restart = 1; restart < 40; ++restart)
        AddRestart(directory, 0, restart, 100.0 + static_cast<double>(restart));
    const QMetaObject::Connection saved = QObject::connect(&tabs, &TabManager::historyRowSaved, readShown);
    for (qint64 restart = 1; restart < 40; ++restart) emit tabs.historyRowSaved(kMap, directory, restart);
    QObject::disconnect(saved);
    Settle();
    Check(consistent && model.count() == 40 &&
                  model.searches()->get(0).value(QStringLiteral("restarts")).toInt() == 40,
          "restarts saved: the rows shown read right until the refresh, the search counts them");

    // another source's rows read again, then removed, each read at once
    QStandardItemModel together;
    together.setItemRoleNames({{Qt::UserRole + 1, "owner"}, {Qt::UserRole + 2, "tasName"},
                               {Qt::UserRole + 3, "resultText"}});
    for (int index = 0; index < 3; ++index) {
        auto *item = new QStandardItem;
        item->setData(QStringLiteral("Rio"), Qt::UserRole + 1);
        item->setData(QStringLiteral("Nosebug"), Qt::UserRole + 2);
        item->setData(QStringLiteral("51%1.00 km/h").arg(index), Qt::UserRole + 3);
        together.appendRow(item);
    }
    model.addSource(&together, {}, kMap);
    Settle();
    HistorySearchesModel &searches = *model.searches();
    for (int row = 0; row < searches.count(); ++row)
        if (!searches.get(row).value(QStringLiteral("local")).toBool())
            model.setSearch(searches.get(row).value(QStringLiteral("key")).toString());
    Settle();
    Check(model.count() == 3, "rows read before a refresh: a source's rows, as one search of theirs");
    const QMetaObject::Connection changed = QObject::connect(&together, &QAbstractItemModel::dataChanged, readShown);
    together.item(1)->setData(QStringLiteral("520.00 km/h"), Qt::UserRole + 3);
    QObject::disconnect(changed);
    model.removeSource(&together);
    readShown();
    Settle();
    Check(consistent && model.count() == 0, "a source's rows read again or removed: the rows shown read right");

    // another map: the rows shown until the refresh are the old map's
    model.setSearch(directory);
    WaitRead(model);
    const QMetaObject::Connection moved = QObject::connect(&model, &HistoryModel::mapKeyChanged, readShown);
    model.setMapKey(QStringLiteral("another map"));
    QObject::disconnect(moved);
    Check(consistent && model.count() == 0 && model.search().isEmpty() && reads >= 39 + 3 + 3 + 40,
          "another map: the rows shown read right until it shows");
}

// What the TASes panel does, through the tabs.
// A TAS no tab shows: its kept restarts are read from its file once, not at each refresh (twice a second in a search).
void TestKeptRowsReadOnce() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const shown = MakeTas(library, QStringLiteral("Shown"), QStringLiteral("0.00 press up\n"));
    Tas *const closed = MakeTas(library, QStringLiteral("Closed"), QStringLiteral("0.00 press up\n"));
    tabs.openTas(shown->id(), false);
    HistoryModel &model = *tabs.history();
    FixtureSession session;
    session.mapKey = kMap;
    session.tasId = shown->id();
    session.tasName = shown->name();
    session.restarts = {{0, 105.0, 100.0, 1, 5000, 20000, QStringLiteral("0.00 press up\n0.50 press left\n"), 3000000}};
    const QString directory = WriteSession(session);
    closed->setBase(QStringLiteral("0.00 press up\n0.50 press left\n"),
                    {QStringLiteral("keep"), {}, {}, {{QStringLiteral("session"), directory}, {QStringLiteral("restart"), 0}}, {}});
    library.flush();
    model.setHistoryShown(true);
    model.reload();
    WaitRead(model);
    model.setSearch(directory);
    WaitRead(model);
    const auto keptBy = [&] {
        const QVariantList kept = Role(model, RowOf(model, directory, 0), "kept").toList();
        return kept.isEmpty() ? QString() : kept.first().toMap().value(QStringLiteral("tasName")).toString();
    };
    Check(keptBy() == QStringLiteral("Closed"), "a row kept by a TAS no tab shows says so");
    const QString record = library.directory(closed) + QStringLiteral("/tas.json");
    Check(QFile::rename(record, record + QStringLiteral(".away")), "the TAS was saved");
    shown->setName(QStringLiteral("Shown again"));   // a refresh
    Settle();
    Check(keptBy() == QStringLiteral("Closed"), "a refresh reads no TAS's file again");
    Check(QFile::rename(record + QStringLiteral(".away"), record), "the fixture's TAS is back");
    closed->setName(QStringLiteral("Renamed"));
    Settle();
    Check(keptBy() == QStringLiteral("Renamed"), "a TAS changed is read again");
}

void TestTasesActions() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const tas = MakeTas(library, QStringLiteral("Main"), QStringLiteral("0.00 press up\n1.00 press left\n3.00 press right\n"));
    tabs.openTas(tas->id(), false);
    Check(tabs.renameTas(tas->id(), QStringLiteral("Wall")) && tas->name() == QStringLiteral("Wall") &&
                  !tabs.renameTas(tas->id(), QStringLiteral("  ")),
          "rename (an empty name is refused)");
    const QString branched = tabs.branchTas(tas->id(), 2000, QStringLiteral("Wall from 2.00"), true);
    Tas *const branch = tabs.findTas(branched);
    Check(branch != nullptr && branch->baseScript() == QStringLiteral("0.00 press up\n1.00 press left\n") &&
                  tabs.count() == 2 && tabs.current()->tas() == branch,
          "branch at a race time: the inputs up to it, in a new tab");
    const QString all = tabs.branchTas(tas->id(), -1, {}, false);
    Check(tabs.findTas(all) != nullptr && tabs.findTas(all)->baseScript() == tas->baseScript() && tabs.count() == 2,
          "branch with all the inputs, in this tab");
    const QString fresh = tabs.newTasFromStart(tas->id(), QStringLiteral("Cut"), true);
    Check(tabs.findTas(fresh) != nullptr && tabs.findTas(fresh)->baseScript().isEmpty() &&
                  tabs.findTas(fresh)->mapKey() == kMap && tabs.count() == 3,
          "new TAS from the start of the map");
    tabs.openTas(tas->id(), true);
    const QVariantList shown = tabs.tabsOfTas(tas->id());
    Check(shown.size() == 2 && shown.first().toMap().contains(QStringLiteral("searching")) &&
                  !shown.first().toMap().value(QStringLiteral("searching")).toBool(),
          "the tabs showing a TAS, and whether they search");
    const int before = tabs.count();
    Check(tabs.deleteTas(tas->id()) && tabs.count() == before - 2 && tabs.findTas(tas->id()) == nullptr,
          "delete: the TAS goes, its tabs close");
    auto *const list = qobject_cast<TasListModel *>(tabs.tasList(kMap));
    Check(list != nullptr && list->rowCount() == 3, "the TASes list of the map");
    delete list;
}

void TestSearchSetupAndBase() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    const QString first = QStringLiteral("0.00 press up\n");
    const QString second = QStringLiteral("0.00 press up\n1.00 press left\n");
    Tas *const tas = MakeTas(library, QStringLiteral("Main"), first);
    tabs.openTas(tas->id(), false);
    const int firstRevision = tas->baseRevision();
    tas->setBase(second, {QStringLiteral("keep"), {}, {}, {}, {}});
    const int secondRevision = tas->baseRevision();
    SearchController *const controller = tabs.current()->controller();
    auto *const setups = qobject_cast<SetupLibrary *>(tabs.setups());
    while (!controller->modifierPasses().isEmpty()) controller->removeModifierPass(0);
    controller->addModifierPass(QString::fromLatin1(forevertas::kInputDeletionModifierId));
    controller->setModifierPassSetting(0, QStringLiteral("seed"), QStringLiteral("111"));
    controller->setSimulationHorizonMs(QStringLiteral("7000"));
    const QVariantMap started = SetupLibrary::SearchSetup(*controller);
    Check(!started.value(QStringLiteral("code")).toString().isEmpty() && started.contains(QStringLiteral("autorestart")),
          "a search's setup: its settings code and autorestart");

    // restart 0 searched from the first revision (only the TAS has it),
    // restart 1 from the second (the session's copy) with other seeds
    FixtureSession fixture;
    fixture.mapKey = kMap;
    fixture.tasId = tas->id();
    fixture.tasName = tas->name();
    fixture.restarts = {{0, 10.0, 5.0, firstRevision}, {1, 12.0, 5.0, secondRevision}};
    const QString session = WriteSession(fixture);
    QFile file(session + QStringLiteral("/session.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        Check(false, "read the session setup fixture");
        return;
    }
    QJsonObject metadata = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    metadata.insert(QStringLiteral("setup"), QJsonObject::fromVariantMap(started));
    forevertas::tests::WriteJson(session + QStringLiteral("/session.json"), metadata);
    const QString restartPath = session + QStringLiteral("/restart-000001.json");
    file.setFileName(restartPath);
    if (!file.open(QIODevice::ReadOnly)) {
        Check(false, "read the restarted search fixture");
        return;
    }
    QJsonObject restart = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    restart.insert(QStringLiteral("modifierSeeds"), QJsonArray{QStringLiteral("222")});
    forevertas::tests::WriteJson(restartPath, restart);
    const QString copied = QStringLiteral("0.00 press up\n2.00 press right\n");
    SearchSessionStore::SaveBase(session, secondRevision, copied);
    SearchSessionStore::SaveBase(session, secondRevision, QStringLiteral("not written twice"));

    HistoryModel &model = *tabs.history();
    model.setHistoryShown(true);
    WaitRead(model);
    model.setSearch(session);
    WaitRead(model);
    const int row0 = RowOf(model, session, 0);
    const int row1 = RowOf(model, session, 1);
    Check(row0 >= 0 && row1 >= 0, "the session's two restarts are rows");
    Check(model.baseOf(row1) == copied, "base it searched from: the session's copy, written once");
    Check(model.baseOf(row0) == first, "base it searched from, without a copy: the TAS's revision");
    const QVariantMap setup = model.setupOf(row1);
    const forevertas::share::DecodedShareCode decoded =
            forevertas::share::DecodeShareCode(setup.value(QStringLiteral("code")).toString().toStdString());
    Check(decoded.settings && decoded.settings->passes && decoded.settings->passes->size() == 1u &&
                  decoded.settings->passes->front().pass.settings.at("seed") == "222",
          "setup it searched with: the restart's pass seed");
    Check(setup.value(QStringLiteral("name")).toString().startsWith(QStringLiteral("Main, ")) &&
                  setup.value(QStringLiteral("name")).toString().endsWith(QStringLiteral("restart 1")),
          "setup it searched with: named after its TAS, search and restart");

    controller->setSimulationHorizonMs(QStringLiteral("9000"));
    controller->setModifierPassSetting(0, QStringLiteral("seed"), QStringLiteral("333"));
    Check(setups->useSearchSetup(setup, tabs.currentIndex()) && controller->simulationHorizonMs() == QStringLiteral("7000") &&
                  controller->modifierPasses().first().toMap().value(QStringLiteral("settings")).toMap()
                                  .value(QStringLiteral("seed")).toString() == QStringLiteral("222"),
          "use in this tab: its end and the restart's seed");
    const QString id = setups->saveSearchSetup(setup);
    bool listed = false;
    for (const QVariant &own : setups->own())
        listed = listed || (own.toMap().value(QStringLiteral("id")).toString() == id &&
                            own.toMap().value(QStringLiteral("name")).toString() == setup.value(QStringLiteral("name")).toString());
    Check(!id.isEmpty() && listed, "save as a setup: one of yours, named after the row");

    controller->keepInputs(model.baseOf(row0), {{QStringLiteral("session"), session},
                                                {QStringLiteral("restart"), 0},
                                                {QStringLiteral("base"), true}});
    const QVariantMap last = tas->lineage().last().toMap();
    Check(tas->baseScript() == first && last.value(QStringLiteral("kind")).toString() == QStringLiteral("keep") &&
                  last.value(QStringLiteral("source")).toMap().value(QStringLiteral("base")).toBool(),
          "make it the base: a keep in the lineage that says it was a search's base");

    // a session from before: no setup saved
    FixtureSession older = fixture;
    older.restarts = {{0, 10.0, 5.0, -1}};
    const QString olderSession = WriteSession(older);
    model.reload();
    WaitRead(model);
    model.setSearch(olderSession);
    WaitRead(model);
    const int olderRow = RowOf(model, olderSession, 0);
    Check(olderRow >= 0 && model.setupOf(olderRow).isEmpty() && model.baseOf(olderRow).isEmpty(),
          "an older search: no setup, no base");
}

void TestScoringTickSpeed() {
    using namespace forevertas;
    QTemporaryDir root;
    Check(root.isValid(), "temporary scoring-speed history store");
    if (!root.isValid()) return;

    SearchRequest request("Packs", "lap.Replay.Gbx");
    SearchLiveUpdate live;
    live.bestScore = 1233.5;
    live.bestEvaluationTimeMs = 1233.5;
    live.bestState.timeMs = 1240u;
    live.bestState.car.linearSpeed = {3.0f, 4.0f, 12.0f};
    live.bestEvaluationDescription = "A real winner's scored tick";
    const auto columnsOf = [](const QVariantMap &row) {
        return row.value(QStringLiteral("columns")).toList();
    };
    const auto metricsOf = [](const QVariantMap &row) {
        return row.value(QStringLiteral("metrics")).toList();
    };
    const auto showsSpeed = [&](const QVariantMap &row) {
        const auto columns = columnsOf(row);
        const auto metrics = metricsOf(row);
        if (columns.size() < 2 || columns.size() != metrics.size()) return false;
        const auto speed = columns.last().toMap();
        return speed.value(QStringLiteral("scoringTickSpeed")).toBool() &&
               speed.value(QStringLiteral("kind")).toString() == QStringLiteral("speed") &&
               speed.value(QStringLiteral("better")).toString().isEmpty() &&
               metrics.first().toDouble() == live.bestScore &&
               metrics.last().toDouble() == 13.0 &&
               ResultFormat::format(QStringLiteral("speed"), metrics.last(), 1) == QStringLiteral("46.8") &&
               ResultFormat::unit(QStringLiteral("speed")) == QStringLiteral("km/h");
    };
    for (const char *id : {kPointTargetEvaluationId, kPoseTargetEvaluationId,
                           kVolumeEntryEvaluationId, kCustomVolumeEntryEvaluationId}) {
        request.evaluationTarget = {id, FindEvaluationTarget(id)->defaultSettings};
        const auto restarted = SearchSessionStore::LiveRow(request, 5u, live);
        Check(showsSpeed(restarted), "live point/pose/entry row shows the scored snapshot speed in km/h");
        Check(SearchSessionStore::TargetColumns(id, request.evaluationTarget.settings).size() + 1 ==
                      columnsOf(restarted).size(),
              "informational speed is not an auto-restart objective");
        const QString path = root.path() + QLatin1Char('/') + QString::fromLatin1(id);
        QDir().mkpath(path);
        SearchSessionStore::SaveAbortedCycle({{}, {}, path}, request, 5u, live);
        const auto restored = SearchSessionStore::Cycle(path, 5u);
        Check(showsSpeed(restored) && !restored.value(QStringLiteral("running")).toBool(),
              "persisted History keeps the same scoring speed and primary result");
    }

    request.evaluationTarget = {kPointTargetEvaluationId,
                                FindEvaluationTarget(kPointTargetEvaluationId)->defaultSettings};
    const auto unscored = metricsOf(SearchSessionStore::LiveRow(request, 0u, SearchLiveUpdate{}));
    Check(!unscored.isEmpty() && unscored.last().isNull(), "no score does not pretend the car was stationary");
    live.bestState.car.linearSpeed = {0.0f, 0.0f, 0.0f};
    const auto stopped = metricsOf(SearchSessionStore::LiveRow(request, 0u, live));
    Check(!stopped.isEmpty() && !stopped.last().isNull() && stopped.last().toDouble() == 0.0,
          "genuine stopped scoring speed remains zero");

    request.evaluationTarget = {kVolumeEntryEvaluationId,
                                FindEvaluationTarget(kVolumeEntryEvaluationId)->defaultSettings};
    request.evaluationTarget.settings["measure"] = "speed";
    Check(columnsOf(SearchSessionStore::LiveRow(request, 5u, live)).size() == 2,
          "fastest-entry target does not get a duplicate speed column");
    request.evaluationTarget = {kVelocityEvaluationId, FindEvaluationTarget(kVelocityEvaluationId)->defaultSettings};
    Check(columnsOf(SearchSessionStore::LiveRow(request, 5u, live)).size() == 2,
          "primary Speed target is unchanged");
}

}  // namespace

int main(int argc, char **argv) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication application(argc, argv);
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("HistoryTests"));
    QStandardPaths::setTestModeEnabled(true);
    AppSettings::Instance().clear();
    if (argc==2) {
        QTemporaryDir root; UseFixtureRoot(root);
        const auto mode=QString::fromLocal8Bit(argv[1]);
        if (mode==QStringLiteral("--live-page")) { TestLivePageLimit(); return failures==0?0:1; }
        if (mode==QStringLiteral("--listing-save")) { TestListingSaveRace(); return failures==0?0:1; }
        if (mode==QStringLiteral("--scoring-tick-speed")) { TestScoringTickSpeed(); return failures==0?0:1; }
        if (mode==QStringLiteral("--changes")) { TestChangesTold(); return failures==0?0:1; }
        if (mode==QStringLiteral("--distance-miss")) { TestDistanceMissHistory(); return failures==0?0:1; }
    }
    {
        QTemporaryDir root;
        UseFixtureRoot(root);
        TestModel();
    }
    {
        QTemporaryDir root;
        UseFixtureRoot(root);
        TestKeptRowsReadOnce();
    }
    {
        QTemporaryDir root;
        UseFixtureRoot(root);
        TestTasesActions();
    }
    {
        QTemporaryDir root;
        UseFixtureRoot(root);
        TestRowsReadBeforeRefresh();
    }
    {
        QTemporaryDir root;
        UseFixtureRoot(root);
        TestSearchSetupAndBase();
    }
    {
        QTemporaryDir root;
        UseFixtureRoot(root);
        TestPanel();
    }
    {
        QTemporaryDir root;
        UseFixtureRoot(root);
        TestOpenOnce();
    }
    Settle(50);
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
