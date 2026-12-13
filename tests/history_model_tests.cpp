// The History panel's rows (HistoryModel, docs/TABS.md): a map's sessions of
// every TAS, filtered by TAS, search and words, the gain on the base each
// restart searched from, kept rows, search numbers, sorting, rows of other
// sources (TAS together) and when the owner shows; and what the TASes panel
// does through the tabs (rename, branch, new from the start, open, delete).
// The History panel itself (HistoryPanel.qml) on those rows: a restart chosen
// by a search does not change the race view, a row chosen does; Keep, the
// TAS choice, keys, the owner column, what it says with nothing to show. The
// open dialog (OpenRunDialog.qml): one Open makes one TAS in one tab. What a
// row's search started with: its setup (with the restart's pass seeds) used in
// a tab, saved as a setup, and the base it searched from (the session's copy,
// else its TAS's revision) made the base. No game needed: the sessions are
// written as a search writes them.
//
//   forevertas-history-tests
#include "app/app_settings.h"
#include "app/history_model.h"
#include "app/search_controller.h"
#include "app/setup_library.h"
#include "app/tab_manager.h"
#include "app/tas.h"
#include "app/tas_library.h"
#include "history_fixture.h"
#include "searches/algorithm_registry.h"
#include "share/share_code.h"

#include "viewer/race_timeline_item.h"

#include <QElapsedTimer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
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

void TestModel() {
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Tas *const wall = MakeTas(library, QStringLiteral("Wall line"), QStringLiteral("0.00 press up\n"));
    Tas *const late = MakeTas(library, QStringLiteral("Late brake"), QStringLiteral("0.00 press up\n2.00 press down\n"));
    tabs.openTas(wall->id(), false);
    const QString tabId = tabs.current()->id();
    HistoryModel &model = *tabs.history();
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
    model.reload();

    Check(model.totalCount() == 5 && model.count() == 5, "every TAS's restarts of the map are rows");
    model.setTasFilter(wall->id());
    Settle();
    Check(model.count() == 3 && model.tasCount() == 3 && !model.severalTases(), "filtered on a TAS: its rows only");
    model.setTasFilter({});
    Settle();
    Check(model.count() == 5 && model.severalTases(), "every TAS: several TASes shown");

    const int gained = RowOf(model, firstDirectory, 0);
    const int same = RowOf(model, firstDirectory, 1);
    const int finish = RowOf(model, otherDirectory, 0);
    const int unknown = RowOf(model, otherDirectory, 1);
    Check(gained >= 0 && std::abs(Role(model, gained, "gain").toDouble() - 5.0) < 1e-9 &&
                  std::abs(Role(model, gained, "change").toDouble() - 5.0) < 1e-9,
          "gain: the result less the base's own result (higher better)");
    Check(same >= 0 && Role(model, same, "gain").toDouble() == 0.0, "no gain when the base stayed the best");
    Check(finish >= 0 && std::abs(Role(model, finish, "gain").toDouble() - 0.01e9) < 1 &&
                  Role(model, finish, "change").toDouble() < 0,
          "gain: a time 10 ms lower is a gain (lower better), its change negative");
    Check(unknown >= 0 && !Role(model, unknown, "gain").isValid(), "no gain when the base's result is unknown");
    Check(Role(model, RowOf(model, secondDirectory, 0), "searchNumber").toInt() == 2 &&
                  Role(model, gained, "searchNumber").toInt() == 1 &&
                  Role(model, finish, "searchNumber").toInt() == 1,
          "searches are counted per TAS, oldest first");
    Check(Role(model, gained, "tabOpen").toBool() && Role(model, gained, "tabName").toString() == tabs.current()->name() &&
                  !Role(model, finish, "tabOpen").toBool() &&
                  Role(model, finish, "tabName").toString() == QStringLiteral("Old tab"),
          "a row's tab: the open tab's name, else the saved one");
    Check(Role(model, gained, "settings").toString() == QStringLiteral("Brute force · 1 pass · CPU") &&
                  Role(model, RowOf(model, secondDirectory, 0), "passes").toStringList().size() == 2,
          "what searched, in words, and its passes");

    // best first, by result column; the best of each TAS marked
    model.setSortKey(QStringLiteral("result"));
    model.setSortAscending(false);
    Settle();
    Check(Role(model, 0, "resultLabel").toString() == QStringLiteral("Finish time") &&
                  Role(model, 0, "restart").toLongLong() == 0 &&
                  Role(model, 2, "result").toDouble() == 110.0 && Role(model, 4, "result").toDouble() == 100.0,
          "by result: grouped by result column, best first (lower or higher)");
    Check(Role(model, 2, "best").toBool() && !Role(model, 3, "best").toBool() && Role(model, 0, "best").toBool(),
          "each TAS's best row is marked");
    model.setSortAscending(true);
    Settle();
    Check(Role(model, 2, "result").toDouble() == 100.0, "by result, ascending: worst first");
    model.setSortKey(QStringLiteral("when"));
    model.setSortAscending(false);
    Settle();
    Check(Role(model, 0, "session").toString() == otherDirectory && Role(model, 0, "restart").toLongLong() == 1,
          "by when: newest first");
    model.setSortKey(QStringLiteral("gain"));
    Settle();
    Check(std::abs(Role(model, 0, "gain").toDouble() - 0.01e9) < 1 && !Role(model, 4, "gain").isValid(),
          "by gain: biggest first, unknown last");

    model.setImprovedOnly(true);
    Settle();
    Check(model.count() == 3, "gains only: the rows better than their base");
    model.setImprovedOnly(false);
    model.setTextFilter(QStringLiteral("finish"));
    Settle();
    Check(model.count() == 2, "words: the target");
    model.setTextFilter(QStringLiteral("wall steering"));
    Settle();
    Check(model.count() == 1, "words: every word, TAS and passes");
    model.setTextFilter({});
    model.setSessionFilter(firstDirectory);
    Settle();
    Check(model.count() == 2, "one search's rows");
    model.setSessionFilter({});
    Settle();

    // a row chosen and kept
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
                  best.value(QStringLiteral("searchNumber")).toInt() == 2,
          "a TAS's best (for the TASes panel)");
    Check(model.rowsOfTas(late->id()) == 2 && model.searchOf(secondDirectory).value(QStringLiteral("searchNumber")) == 2,
          "rows of a TAS, a session's search number");
    wall->setName(QStringLiteral("Wall"));
    Settle();
    Check(Role(model, RowOf(model, firstDirectory, 0), "tasName").toString() == QStringLiteral("Wall"),
          "a renamed TAS's rows show its name now");

    // other people's rows (TAS together): their own role names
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
    Check(!model.ownerShown() && model.count() == 5, "a source on another map: its rows don't show here");
    model.addSource(&together, theirRoles, kMap);
    Settle();
    int theirs = -1;
    for (int row = 0; row < model.count(); ++row)
        if (!Role(model, row, "local").toBool()) theirs = row;
    Check(model.ownerShown() && model.count() == 6 && theirs >= 0 &&
                  Role(model, theirs, "owner").toString() == QStringLiteral("Rio") &&
                  Role(model, theirs, "resultText").toString() == QStringLiteral("512.31 km/h") &&
                  Role(model, theirs, "changeText").toString() == QStringLiteral("+0.12") &&
                  Role(model, theirs, "tasName").toString() == QStringLiteral("Nosebug") &&
                  Role(model, theirs, "ownerId").toString() == QStringLiteral("p7") &&
                  Role(model, theirs, "rowId").toString() == QStringLiteral("r12") &&
                  model.inputsOf(theirs).isEmpty(),
          "another source's rows join, mapped from their role names; the owner shows");
    model.setTasFilter(wall->id());
    Settle();
    Check(model.count() == 3, "others' rows are not this TAS's");
    model.setTasFilter({});
    together.item(0)->setData(QStringLiteral("513.00 km/h"), Qt::UserRole + 3);
    Settle();
    Check(Role(model, model.indexOfKey(Role(model, theirs, "key").toString()), "resultText").toString() ==
                  QStringLiteral("513.00 km/h"),
          "a source's change shows");
    model.removeSource(&together);
    Settle();
    Check(!model.ownerShown() && model.count() == 5, "a source removed: its rows go, the owner hides");
    // a map where only someone else has rows: the owner shows (else their rows would look like yours)
    HistoryModel only(nullptr, nullptr);
    const QString emptyMap = QStringLiteral("ffeeddccbbaa99887766554433221100");
    only.setMapKey(emptyMap);
    only.addSource(&together, theirRoles, emptyMap);
    Settle();
    Check(only.ownerShown() && only.count() == 1 && only.totalCount() == 1 && only.othersCount() == 1,
          "only someone else's rows: the owner still shows");
    only.removeSource(&together);

    // rows coming, going and moving: never a reset (a view would jump back
    // to its top on every live update of a search)
    int resets = 0, inserted = 0, moved = 0;
    QObject::connect(&model, &QAbstractItemModel::modelAboutToBeReset, [&resets] { ++resets; });
    QObject::connect(&model, &QAbstractItemModel::rowsInserted, [&inserted] { ++inserted; });
    QObject::connect(&model, &QAbstractItemModel::layoutChanged, [&moved] { ++moved; });
    const int before = model.count();
    FixtureSession third = first;
    third.createdMsAgo = 1000;
    third.restarts = {{0, 120.0, 100.0, 1, 1000, 2000, QStringLiteral("0.00 press up\n"), 1000}};
    WriteSession(third);
    model.reload();
    Settle();
    Check(model.count() == before + 1 && inserted >= 1 && resets == 0, "a new row: inserted, no reset");
    model.setSortKey(QStringLiteral("result"));
    Settle();
    Check(moved >= 1 && resets == 0 && model.count() == before + 1, "a new order: rows moved, no reset");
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
    tabs.history()->reload();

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
    Check(model.count() == 2 && model.tasFilter() == wall->id(), "the panel shows this TAS's rows first");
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
    // keys: the next row
    auto *const table = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyTable")));
    qobject_cast<QQuickWindow *>(window.get())->requestActivate();
    if (table) table->forceActiveFocus();
    QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QCoreApplication::sendEvent(qobject_cast<QQuickWindow *>(window.get()), &down);
    Settle();
    Check(panel->property("selectedKey").toString() != directory + QStringLiteral("#0") &&
                  v->property("previewInputScript").toString().startsWith(QStringLiteral("winner")),
          "Down chooses the next row");
    // every TAS, one click away; the TAS column then
    auto *const all = Find(window.get(), QStringLiteral("historyAllTases"));
    QMetaObject::invokeMethod(all, "clicked");
    Settle();
    const auto columns = [&] {
        QStringList ids;
        for (const QVariant &column : panel->property("layoutColumns").toList())
            ids.append(column.toMap().value(QStringLiteral("id")).toString());
        return ids;
    };
    Check(model.count() == 3 && columns().contains(QStringLiteral("tas")) && !columns().contains(QStringLiteral("owner")),
          "All TASes: every TAS's rows, with their TAS; no owner while all rows are yours");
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
    Check(columns().contains(QStringLiteral("owner")) && model.count() == 4, "someone else's rows: the owner shows");
    // a TAS of this map with no row yet, beside someone else's: the panel says where the rows are
    Tas *const fresh = MakeTas(library, QStringLiteral("Fresh line"), QStringLiteral("base\n"));
    QMetaObject::invokeMethod(panel, "showTas", Q_ARG(QVariant, fresh->id()));
    Settle();
    auto *const emptyText = Find(window.get(), QStringLiteral("historyEmptyText"));
    auto *const showAll = qobject_cast<QQuickItem *>(Find(window.get(), QStringLiteral("historyShowAll")));
    Check(model.count() == 0 && emptyText != nullptr && emptyText->property("text").toString().contains(QStringLiteral("4 rows")) &&
                  emptyText->property("text").toString().contains(QStringLiteral("someone else's")) &&
                  showAll != nullptr && showAll->isVisible(),
          "a TAS with no row: says how many rows other TASes have (someone else's too), and shows them in a click");
    QMetaObject::invokeMethod(showAll, "clicked");
    Settle();
    Check(model.count() == 4 && panel->property("scope").toString() == QStringLiteral("all"), "Show all TASes: every row");
    model.removeSource(&together);
    Settle();
    // narrow: the least needed columns go first; the result, gain and TAS stay
    qobject_cast<QQuickWindow *>(window.get())->setWidth(330);
    Settle();
    Check(columns().contains(QStringLiteral("result")) && columns().contains(QStringLiteral("gain")) &&
                  columns().contains(QStringLiteral("tas")) && !columns().contains(QStringLiteral("when")),
          "narrow, every TAS: result, gain and TAS stay");
    QMetaObject::invokeMethod(Find(window.get(), QStringLiteral("historyThisTas")), "clicked");
    Settle();
    Check(columns().contains(QStringLiteral("result")) && columns().contains(QStringLiteral("gain")) &&
                  columns().contains(QStringLiteral("when")) && !columns().contains(QStringLiteral("tas")),
          "narrow, this TAS: result, gain and when");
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
    WriteSession(first);
    model.reload();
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
    FixtureSession second = first;
    second.restarts.clear();
    for (qint64 restart = 0; restart < 40; ++restart)
        second.restarts.push_back({restart, 100.0 + static_cast<double>(restart), 100.0, 1, 5000, 20000,
                                   QStringLiteral("0.00 press up\n"), 0});
    const QString secondDirectory = WriteSession(second);
    const QMetaObject::Connection saved = QObject::connect(&tabs, &TabManager::historyRowSaved, readShown);
    for (qint64 restart = 0; restart < 40; ++restart) emit tabs.historyRowSaved(kMap, secondDirectory, restart);
    QObject::disconnect(saved);
    Settle();
    Check(consistent && model.count() == 41, "restarts saved: the rows shown read right until the refresh");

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
    Check(model.count() == 44, "rows read before a refresh: a source's rows");
    const QMetaObject::Connection changed = QObject::connect(&together, &QAbstractItemModel::dataChanged, readShown);
    together.item(1)->setData(QStringLiteral("520.00 km/h"), Qt::UserRole + 3);
    QObject::disconnect(changed);
    model.removeSource(&together);
    readShown();
    Settle();
    Check(consistent && model.count() == 41, "a source's rows read again or removed: the rows shown read right");

    // another map: the rows shown until the refresh are the old map's
    const QMetaObject::Connection moved = QObject::connect(&model, &HistoryModel::mapKeyChanged, readShown);
    model.setMapKey(QStringLiteral("another map"));
    QObject::disconnect(moved);
    Check(consistent && model.count() == 0 && reads >= 40 + 44 + 44 + 41,
          "another map: the rows shown read right until it shows");
}

// What the TASes panel does, through the tabs.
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
    controller->setApproximatePhysics(true);
    const QVariantMap started = SetupLibrary::SearchSetup(*controller);
    Check(!started.value(QStringLiteral("code")).toString().isEmpty() &&
                  started.value(QStringLiteral("physics")).toMap().value(QStringLiteral("approximate")).toBool(),
          "a search's setup: its settings code, autorestart and physics");

    // restart 0 searched from the first revision (only the TAS has it),
    // restart 1 from the second (the session's copy) with other seeds
    FixtureSession fixture;
    fixture.mapKey = kMap;
    fixture.tasId = tas->id();
    fixture.tasName = tas->name();
    fixture.restarts = {{0, 10.0, 5.0, firstRevision}, {1, 12.0, 5.0, secondRevision}};
    const QString session = WriteSession(fixture);
    QFile file(session + QStringLiteral("/session.json"));
    file.open(QIODevice::ReadOnly);
    QJsonObject metadata = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    metadata.insert(QStringLiteral("setup"), QJsonObject::fromVariantMap(started));
    forevertas::tests::WriteJson(session + QStringLiteral("/session.json"), metadata);
    const QString restartPath = session + QStringLiteral("/restart-000001.json");
    file.setFileName(restartPath);
    file.open(QIODevice::ReadOnly);
    QJsonObject restart = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    restart.insert(QStringLiteral("modifierSeeds"), QJsonArray{QStringLiteral("222")});
    forevertas::tests::WriteJson(restartPath, restart);
    const QString copied = QStringLiteral("0.00 press up\n2.00 press right\n");
    SearchSessionStore::SaveBase(session, secondRevision, copied);
    SearchSessionStore::SaveBase(session, secondRevision, QStringLiteral("not written twice"));

    HistoryModel &model = *tabs.history();
    model.reload();
    Settle();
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
    controller->setApproximatePhysics(false);
    controller->setModifierPassSetting(0, QStringLiteral("seed"), QStringLiteral("333"));
    Check(setups->useSearchSetup(setup, tabs.currentIndex()) && controller->simulationHorizonMs() == QStringLiteral("7000") &&
                  controller->approximatePhysics() &&
                  controller->modifierPasses().first().toMap().value(QStringLiteral("settings")).toMap()
                                  .value(QStringLiteral("seed")).toString() == QStringLiteral("222"),
          "use in this tab: its end, physics and the restart's seed");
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
    Settle();
    const int olderRow = RowOf(model, olderSession, 0);
    Check(olderRow >= 0 && model.setupOf(olderRow).isEmpty() && model.baseOf(olderRow).isEmpty(),
          "an older search: no setup, no base");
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
    {
        QTemporaryDir root;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        TestModel();
    }
    {
        QTemporaryDir root;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        TestTasesActions();
    }
    {
        QTemporaryDir root;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        TestRowsReadBeforeRefresh();
    }
    {
        QTemporaryDir root;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        TestSearchSetupAndBase();
    }
    {
        QTemporaryDir root;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        TestPanel();
    }
    {
        QTemporaryDir root;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        TestOpenOnce();
    }
    Settle(50);
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
