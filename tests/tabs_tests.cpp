#include "mutations/input_event_formatter.h"
#include "searches/search_algorithm.h"
// Tabs, TASes and maps (docs/TABS.md): the model (a TAS's base and lineage,
// a tab's setup), saving and reopening them, two tabs on one TAS sharing
// its base, switching tabs, branching a TAS. With a Packs folder and a
// replay: opening it as a TAS, a tab's search tagging its history with its
// TAS and tab, and a search taking the TAS's new base at its next restart.
//
//   forevertas-tabs-tests [PACKS REPLAY]
#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/file_writer.h"
#include "app/gbx_file.h"
#include "app/search_session_store.h"
#include "app/setup_store.h"
#include "app/history_model.h"
#include "app/search_controller.h"
#include "app/tab_session.h"
#include "app/tab_manager.h"
#include "app/tas.h"
#include "app/tas_library.h"
#include "viewer/map_identity.h"
#include "viewer/race_viewer_controller.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QSemaphore>
#include <atomic>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <memory>
#include <iostream>

using namespace forevertas::app;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

bool WaitFor(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) return false;
        QEventLoop loop;
        QTimer::singleShot(5, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

void Settle(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

void TestReplayClasses() {
    // Synthetic headers only. A map and an unrelated class must not
    // suddenly be treated as replay scripts because of a filename.
    QTemporaryDir directory;
    const auto kind = [&](const char *littleEndianId) {
        QFile file(directory.filePath(QStringLiteral("sample.Replay.Gbx")));
        const auto header = QByteArray::fromHex("474258060042554352") + QByteArray::fromHex(littleEndianId);
        if (!directory.isValid() || !file.open(QIODevice::WriteOnly) || file.write(header) != header.size())
            return GbxFileKind::NotGbx;
        file.close();
        return ReadGbxFileKind(file.fileName());
    };
    Check(kind("00300903") == GbxFileKind::Replay && kind("00e00724") == GbxFileKind::Replay &&
          kind("00f00324") == GbxFileKind::Replay, "current and legacy replay class IDs keep replay inputs");
    Check(kind("00300403") == GbxFileKind::Challenge && kind("00000000") == GbxFileKind::Other &&
          kind("00e007") == GbxFileKind::Other, "map, other and truncated GBX headers are not replays");
}

void TestSetupStore() {
    SetupStore store;
    int changes = 0;
    QObject::connect(&store, &SetupStore::changed, [&changes] { ++changes; });
    store.setValue(QStringLiteral("composition/modifiers"), QByteArray("[1,2]"));
    Check(store.value(QStringLiteral("composition/modifiers")).typeId() == QMetaType::QString &&
                  store.value(QStringLiteral("composition/modifiers")).toByteArray() == "[1,2]",
          "setup: byte arrays are kept as text (plain JSON)");
    store.setValue(QStringLiteral("composition/modifiers"), QStringLiteral("[1,2]"));
    Check(changes == 1, "setup: the same value again changes nothing");
    store.setValue(QStringLiteral("configuration/search/a/x"), 1);
    store.setValue(QStringLiteral("configuration/search/b/x"), 2);
    store.remove(QStringLiteral("configuration/search/a"));
    Check(!store.contains(QStringLiteral("configuration/search/a/x")) &&
                  store.contains(QStringLiteral("configuration/search/b/x")),
          "setup: remove takes a key and the keys under it only");
}

void TestTasLineage() {
    Tas tas(Tas::NewId());
    tas.setBase(QStringLiteral("0.00 press up\n"), {QStringLiteral("replay"), QStringLiteral("t1"), {}, {}, {}});
    tas.setBase(QStringLiteral("0.00 press up\n0.50 press left\n"), {QStringLiteral("edit"), QStringLiteral("t1"), {}, {}, {}});
    tas.setBase(QStringLiteral("0.00 press up\n0.60 press left\n"), {QStringLiteral("edit"), QStringLiteral("t1"), {}, {}, {}});
    Check(tas.baseRevision() == 3 && tas.lineage().size() == 2,
          "lineage: an edit right after an edit from the same tab replaces it");
    tas.noteSearched(3);
    tas.setBase(QStringLiteral("0.00 press up\n0.70 press left\n"), {QStringLiteral("edit"), QStringLiteral("t1"), {}, {}, {}});
    Check(tas.lineage().size() == 3, "lineage: an edit after a search from the base is kept apart");
    tas.setBase(QStringLiteral("0.00 press up\n0.80 press left\n"), {QStringLiteral("edit"), QStringLiteral("t2"), {}, {}, {}});
    Check(tas.lineage().size() == 4, "lineage: another tab's edit is its own entry");
    tas.setBase(QStringLiteral("0.00 press up\n0.90 press left\n"),
                {QStringLiteral("keep"), QStringLiteral("t2"), QStringLiteral("Tab 2"),
                 {{QStringLiteral("session"), QStringLiteral("/s")}, {QStringLiteral("restart"), 4}}, {}});
    const QVariantMap kept = tas.lineage().last().toMap();
    Check(kept.value(QStringLiteral("kind")) == QStringLiteral("keep") &&
                  kept.value(QStringLiteral("tabName")) == QStringLiteral("Tab 2") &&
                  kept.value(QStringLiteral("source")).toMap().value(QStringLiteral("restart")).toInt() == 4,
          "lineage: a kept result says which tab kept it and where it came from");
    const TasBaseFeed::Base fed = tas.feed()->current();
    Check(fed.revision == tas.baseRevision() && fed.script == tas.baseScript(),
          "the searches' feed has the latest base");
    Tas copy(tas.id());
    copy.restore(tas.record(), tas.baseScript());
    Check(copy.record() == tas.record() && copy.baseScript() == tas.baseScript(),
          "a TAS's record restores it as it was");
}

void TestCutInputScript() {
    const QString script = QStringLiteral(
            "# comment\n0.00 press up\n0.50-1.50 press left\n1.00 steer 2000\n2.00 rel up\n");
    const QString cut = CutInputScript(script, 1000);
    Check(cut == QStringLiteral("# comment\n0.00 press up\n0.50 press left\n"),
          "branching at a moment keeps the inputs before it (a range: its start)");
    Check(CutInputScript(script, 0) == QStringLiteral("# comment\n"), "branching at the start keeps no input");
}

void TestDebouncedSaveNeverJoins() {
    TasLibrary library;
    TasLibrary::NewTas v;
    v.name=QStringLiteral("Slow disk fixture"); v.mapKey=QStringLiteral("slow-writer-fixture");
    v.mapName=QStringLiteral("Slow fixture"); v.baseScript=QStringLiteral("0.00 press up\n");
    auto *tas=library.create(v); library.flush();
    QSemaphore started, release;
    std::atomic_bool diskBlocked{true};
    FileWriter::Instance().run([&]{
        started.release(); release.tryAcquire(1,1100); diskBlocked.store(false);
    });
    if (!started.tryAcquire(1,2000)) { release.release(); library.flush(); Check(false,"slow writer started"); return; }
    tas->setName(QStringLiteral("Pending rename"));   // normal 300 ms debounced autosave
    bool heartbeat=false, ranWhileBusy=false;
    QTimer::singleShot(500,&library,[&]{
        ranWhileBusy=diskBlocked.load(); heartbeat=true; release.release();
    });
    Check(WaitFor([&]{return heartbeat;},2500) && ranWhileBusy,
          "debounced autosave does not join the background file queue on the UI thread");
    library.flush();
    TasLibrary reopened;
    auto *saved = reopened.load(v.mapKey,tas->id());
    Check(saved && saved->name()==QStringLiteral("Pending rename"),"explicit flush still durably saves the edit");
}

void TestLazyLibraryBases() {
    TasLibrary::NewTas v;
    v.mapKey = QStringLiteral("deferred-fixture"); v.mapName = QStringLiteral("Deferred map");
    v.name = QStringLiteral("Deferred TAS"); v.baseScript = QStringLiteral("0.00 press up\n");
    QString id, file;
    { TasLibrary first; auto *t = first.create(v); id=t->id();
      file = first.directory(t) + QStringLiteral("/base-000001.txt"); first.flush(); }
    const auto writeFixture = [&](const char *bytes) {
        QFile f(file); Check(f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes)==static_cast<qint64>(qstrlen(bytes)),
                             "can update the private lazy-Base fixture");
    };
    TasLibrary fresh;
    const auto rows = fresh.tasesForMap(v.mapKey);
    Check(rows.size()==1 && rows.first()->id()==id, "listing indexes a stored TAS");
    const auto selected = QStringLiteral("0.40 press left\n"), afterClose = QStringLiteral("0.80 press right\n");
    writeFixture("0.40 press left\n"); // proves listing did not already read any Base bytes
    auto *t = fresh.load(v.mapKey,id);
    {
        SearchController first, second;
        Check(first.setTas(t) && second.setTas(t), "two independent open tabs use the same Base");
        Check(first.baseInputScript()==selected && second.baseInputScript()==selected,
              "listing did not eagerly read every saved Base");
        writeFixture("0.80 press right\n");
        Check(second.baseInputScript()==selected, "an open tab retains its chosen Base");
    }
    Check(t->baseScript()==afterClose, "last tab close releases clean Base payload without deleting its file");
    auto feed = t->feed();
    Check(feed->current().script == afterClose, "search feed is initialized from the hydrated Base");
    t->setBase(selected, {QStringLiteral("edit"),QStringLiteral("edit"),{},{},{}});
    Check(feed->current().script == selected && t->baseScript()==selected,
          "live search feed still receives edits and dirty Bases stay resident");
}

void TestFailedBaseSave() {
    // All files live below main()'s isolated results root. A directory at a regular-file
    // destination reliably refuses QSaveFile on Linux and Windows, even as administrator.
    TasLibrary library;
    TasLibrary::NewTas v;
    v.name = QStringLiteral("Autosave rollback"); v.mapKey = QStringLiteral("rollback-fixture");
    v.mapName = QStringLiteral("Safe fixture"); v.baseScript = QStringLiteral("0.00 press up\n");
    auto *tas = library.create(v);
    const Tas::BaseChange edit{QStringLiteral("edit"), QStringLiteral("t"), {}, {}, {}};
    const QString old = QStringLiteral("0.10 press left\n"), next = QStringLiteral("0.20 press right\n");
    tas->setBase(old, edit);
    library.flush();
    const QDir folder(library.directory(tas));
    const auto revision = [&](int n) {
        return folder.filePath(QStringLiteral("base-%1.txt").arg(n, 6, 10, QLatin1Char('0')));
    };
    const auto read = [](const QString &p) {
        QFile f(p); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{};
    };
    const auto meta = folder.filePath(QStringLiteral("tas.json"));
    const auto lastGood = read(meta);
    const auto reopen = [&] {
        TasLibrary fresh; auto *item = fresh.load(v.mapKey, tas->id());
        return item ? item->baseScript() : QString{};
    };
    Check(!lastGood.isEmpty() && QDir().mkdir(revision(3)), "autosave: isolated write-failure fixture");
    tas->setBase(next, edit);
    library.flush();
    QCoreApplication::processEvents();
    Check(read(meta) == lastGood && read(revision(2)) == old.toUtf8() && reopen() == old,
          "failed Base write leaves last committed metadata and Base reopenable");
    Check(QDir().rmdir(revision(3)), "autosave: clear only the synthetic blocker");
    library.flush(); QCoreApplication::processEvents();
    Check(reopen() == next && !QFileInfo::exists(revision(2)),
          "once writable, retry the same dirty snapshot and only then prune superseded Base");
    const auto backup = meta + QStringLiteral(".fixture");
    tas->setBase(old, edit); // a real accepted edit; block only the following disk commit
    Check(QFile::rename(meta, backup) && QDir().mkdir(meta), "autosave: isolate metadata write failure");
    library.flush(); QCoreApplication::processEvents();
    Check(read(revision(3)) == next.toUtf8(), "failed metadata commit never prunes the last committed Base");
    Check(QDir().rmdir(meta) && QFile::rename(backup, meta), "autosave: restore fixture metadata");
    library.flush(); QCoreApplication::processEvents();
    Check(reopen() == old, "retry after a metadata failure does not need another user edit");
}

void TestLibraryPersistence(const QString &root) {
    QString id;
    {
        TasLibrary library;
        TasLibrary::NewTas values;
        values.mapKey = QStringLiteral("0123456789abcdef0123456789abcdef");
        values.mapName = QStringLiteral("$o$f00Red Map");
        values.scenarioPath = QStringLiteral("/maps/red.Replay.Gbx");
        values.name = QStringLiteral("Main line");
        values.baseScript = QStringLiteral("0.00 press up\n");
        values.kind = QStringLiteral("replay");
        values.defaultSetup = {{QStringLiteral("search/conditionScript"), QStringLiteral("speed > 10")}};
        values.validationSeed = 1234u;
        Tas *const tas = library.create(values);
        id = tas->id();
        Check(tas->mapName() == QStringLiteral("Red Map"), "a TAS shows its map's name without formatting codes");
        tas->setBase(QStringLiteral("0.00 press up\n1.00 press left\n"),
                     {QStringLiteral("keep"), QStringLiteral("tab"), {}, {}, {}});
        tas->setName(QStringLiteral("Main"));
        Tas *const second = library.create(values);
        Check(second->name() == QStringLiteral("Main line"), "names are unique on a map (the free one)");
        Tas *const third = library.create(values);
        Check(third->name() == QStringLiteral("Main line 2"), "a taken name gets a number");
        library.flush();
    }
    const QString folder = SearchSessionStore::MapDirectory(QStringLiteral("0123456789abcdef0123456789abcdef"),
                                                            QStringLiteral("Red Map"), root);
    Check(QFile::exists(folder + QStringLiteral("/tases/") + id + QStringLiteral("/tas.json")) &&
                  QFile::exists(folder + QStringLiteral("/tases/") + id + QStringLiteral("/base-000002.txt")),
          "TASes are saved next to their map's results (tas.json, base revisions)");
    TasLibrary reopened;
    const QList<Tas *> tases = reopened.tasesForMap(QStringLiteral("0123456789abcdef0123456789abcdef"));
    Tas *const tas = reopened.find(id);
    Check(tases.size() == 3 && tas != nullptr && tas->name() == QStringLiteral("Main") &&
                  tas->baseRevision() == 2 &&
                  tas->baseScript() == QStringLiteral("0.00 press up\n1.00 press left\n") &&
                  tas->lineage().size() == 2 && tas->validationSeed() == std::optional<std::uint32_t>(1234u) &&
                  tas->defaultSetup().value(QStringLiteral("search/conditionScript")) ==
                          QStringLiteral("speed > 10"),
          "a reopened library has the TASes as they were");
    Check(reopened.baseAt(tas, 1) == QStringLiteral("0.00 press up\n"), "an older revision's inputs can be read");
    Tas *const branch = reopened.branch(tas, 1000, QStringLiteral("Late brake"));
    Check(branch != nullptr && branch->baseScript() == QStringLiteral("0.00 press up\n") &&
                  branch->origin().value(QStringLiteral("tasId")).toString() == id &&
                  branch->origin().value(QStringLiteral("atMs")).toLongLong() == 1000 &&
                  branch->lineage().first().toMap().value(QStringLiteral("kind")) == QStringLiteral("branch") &&
                  branch->scenarioPath() == tas->scenarioPath() && branch->validationSeed() == tas->validationSeed(),
          "a branch keeps its source's inputs up to the moment, its map and where it came from");
    const QString removedFolder = reopened.directory(branch);
    const bool removed = reopened.remove(branch->id());
    FileWriter::Instance().flush();   // (files go on the writer's thread, in order)
    Check(removed && !QDir(removedFolder).exists(), "a deleted TAS's files go");
}

// Every base revision a TAS's lineage names can be read back: also two
// made at once (before the TAS is saved), and in another results folder.
void TestBaseRevisionsKept(const QString &root) {
    const QString mapKey = QStringLiteral("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
    QTemporaryDir otherRoot;
    QString id;
    {
        TasLibrary library;
        TasLibrary::NewTas values;
        values.mapKey = mapKey;
        values.mapName = QStringLiteral("Green Map");
        values.scenarioPath = QStringLiteral("/maps/green.Replay.Gbx");
        values.name = QStringLiteral("Revisions");
        values.baseScript = QStringLiteral("0.00 press up\n");
        values.kind = QStringLiteral("replay");
        Tas *const tas = library.create(values);
        id = tas->id();
        tas->setBase(QStringLiteral("0.00 press up\n1.00 press left\n"), {QStringLiteral("keep"), QStringLiteral("a"), {}, {}, {}});
        tas->setBase(QStringLiteral("0.00 press up\n1.10 press left\n"), {QStringLiteral("keep"), QStringLiteral("b"), {}, {}, {}});
        const QString folder = library.directory(tas);
        // written as made (queued for the writer's thread at once, not on a timer)
        FileWriter::Instance().flush();
        bool files = true;
        for (int revision = 1; revision <= 3; ++revision)
            files &= QFile::exists(folder + QStringLiteral("/base-%1.txt").arg(revision, 6, 10, QLatin1Char('0')));
        Check(files && library.baseAt(tas, 2) == QStringLiteral("0.00 press up\n1.00 press left\n"),
              "two base revisions made at once each have their file at once");
        // two edits in a row from one tab: one revision, the replaced one's file goes
        tas->setBase(QStringLiteral("0.00 press up\n1.20 press left\n"), {QStringLiteral("edit"), QStringLiteral("a"), {}, {}, {}});
        tas->setBase(QStringLiteral("0.00 press up\n1.30 press left\n"), {QStringLiteral("edit"), QStringLiteral("a"), {}, {}, {}});
        library.flush();
        Check(!QFile::exists(folder + QStringLiteral("/base-000004.txt")) &&
                      QFile::exists(folder + QStringLiteral("/base-000005.txt")) && tas->lineage().size() == 4,
              "an edit replaced by the next one leaves no file");
        // another results folder: the TAS is saved there with every revision
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", otherRoot.path().toUtf8());
        AppPreferences::Instance().setResultsFolder(otherRoot.path());
        Check(library.directory(tas).startsWith(otherRoot.path()), "another results folder: the TAS's files go there");
    }
    {
        TasLibrary library;
        library.tasesForMap(mapKey);
        Tas *const tas = library.find(id);
        Check(tas != nullptr && tas->baseRevision() == 5 && library.baseAt(tas, 1) == QStringLiteral("0.00 press up\n") &&
                      library.baseAt(tas, 2) == QStringLiteral("0.00 press up\n1.00 press left\n") &&
                      library.baseAt(tas, 3) == QStringLiteral("0.00 press up\n1.10 press left\n") &&
                      library.baseAt(tas, 5) == QStringLiteral("0.00 press up\n1.30 press left\n"),
              "in the other results folder, every revision of its lineage reads back");
    }
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.toUtf8());
    AppPreferences::Instance().setResultsFolder({});
}

void TestTabs(const QString &root) {
    QString firstId;
    QString sharedTasId;
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        Check(tabs.count() == 1 && tabs.current() != nullptr && !tabs.current()->tas()->stored(),
              "the first start has one tab, with no map");
        firstId = tabs.current()->id();
        {
            // a tab's own TAS saved once it has a map: the tab, and what its searches record, go by its name
            auto *const own = new Tas(Tas::NewId());
            {
                TabSession tab(QStringLiteral("scratch-tab"), {}, own);
                const bool before = tab.controller()->tabName() == QStringLiteral("New tab");
                own->setMap(QStringLiteral("/maps/red.Challenge.Gbx"), QStringLiteral("0123456789abcdef0123456789abcdef"),
                            QStringLiteral("Red Map"));
                own->setName(QStringLiteral("Red line"));
                library.adopt(own);
                Check(before && own->stored() && tab.name() == own->name() && tab.controller()->tabName() == own->name(),
                      "a new tab's TAS saved: the tab and its searches go by its name, not \"New tab\"");
            }
            library.remove(own->id());
        }
        // a TAS of the map, opened in the tab
        TasLibrary::NewTas values;
        values.mapKey = QStringLiteral("fedcba9876543210fedcba9876543210");
        values.mapName = QStringLiteral("Blue Map");
        values.scenarioPath = QStringLiteral("/maps/blue.Challenge.Gbx");
        values.name = QStringLiteral("Shared");
        values.baseScript = QStringLiteral("0.00 press up\n");
        Tas *const shared = library.create(values);
        sharedTasId = shared->id();
        Check(tabs.openTas(sharedTasId, false) == 0 && tabs.current()->tas() == shared &&
                      tabs.current()->name() == QStringLiteral("Shared"),
              "an empty tab takes the TAS opened in it (and its name)");
        tabs.current()->controller()->setConditionScript(QStringLiteral("speed > 5"));
        const int second = tabs.openTas(sharedTasId, true);
        TabSession *const a = tabs.tabAt(0);
        TabSession *const b = tabs.tabAt(second);
        Check(tabs.count() == 2 && b->tas() == shared && b->controller()->conditionScript() == QStringLiteral("speed > 5") &&
                      tabs.currentIndex() == second && b->active() && !a->active(),
              "a second tab on the TAS shows it with a copy of the setup, and is shown");
        Check(a->name() == QStringLiteral("Shared") && b->name() == QStringLiteral("Shared (2)") &&
                      b->copyNumber() == 2,
              "a second tab on a TAS is named apart: \"Shared (2)\"");
        Check(tabs.freeTasName(values.mapKey, QStringLiteral("Shared")) == QStringLiteral("Shared 2") &&
                      tabs.freeTasName(values.mapKey, QStringLiteral("Other")) == QStringLiteral("Other"),
              "the name a new TAS gets is said before it is made");
        b->controller()->setConditionScript(QStringLiteral("speed > 7"));
        Check(a->controller()->conditionScript() == QStringLiteral("speed > 5"),
              "each tab has its own setup");
        // a result kept in one tab is the base of both
        b->controller()->keepInputs(QStringLiteral("0.00 press up\n0.40 press right\n"),
                                    {{QStringLiteral("search"), QStringLiteral("best")}});
        Check(a->controller()->baseInputScript() == QStringLiteral("0.00 press up\n0.40 press right\n") &&
                      shared->lineage().last().toMap().value(QStringLiteral("tabId")).toString() == b->id(),
              "a result kept in one tab is the base of every tab on its TAS");
        Check(a->controller()->canUndoBaseInputScript() == false && b->controller()->canUndoBaseInputScript(),
              "undo stays with the tab that changed the base");
        Check(tabs.saveSetupToTas(second) &&
                      shared->defaultSetup().value(QStringLiteral("search/conditionScript")) == QStringLiteral("speed > 7") &&
                      !b->setupDiffersFromTas() && a->setupDiffersFromTas(),
              "Save to TAS makes the tab's setup the TAS's default");
        const int third = tabs.newTab();
        Check(tabs.count() == 3 && third == 2 && !tabs.current()->tas()->stored() &&
                      tabs.current()->controller()->conditionScript() == QStringLiteral("speed > 7"),
              "a new tab has no map and starts from the shown tab's setup");
        tabs.openTas(sharedTasId, true);
        Check(tabs.count() == 4 && tabs.current()->controller()->conditionScript() == QStringLiteral("speed > 7"),
              "a TAS opened in a new tab starts from the TAS's default setup");
        Check(tabs.current()->name() == QStringLiteral("Shared (3)"), "a third tab on the TAS is \"Shared (3)\"");
        tabs.renameTab(0, QStringLiteral("Slow corner"));
        tabs.moveTab(0, 3);
        Check(tabs.tabAt(3)->name() == QStringLiteral("Slow corner") && tabs.current() == tabs.tabAt(2),
              "renamed and moved, the shown tab stays shown");
        tabs.setCurrentIndex(3);
        Check(tabs.current()->name() == QStringLiteral("Slow corner") && tabs.current()->viewer()->active() &&
                      !tabs.tabAt(2)->viewer()->active(),
              "switching tabs shows the other tab's search and viewer");
        tabs.current()->setViewState({{QStringLiteral("orbitYaw"), 12.5}});
        tabs.closeTab(1);   // the empty tab
        Check(tabs.count() == 3, "a tab closes");
        // Duplicate: a TAS of its own, branched from the tab's base, with a copy of its setup
        const int copy = tabs.duplicateTab(tabs.currentIndex());
        TabSession *const branched = tabs.tabAt(copy);
        Check(tabs.count() == 4 && branched->tas() != nullptr && branched->tas()->stored() &&
                      branched->tas()->id() != sharedTasId && branched->tas()->baseScript() == shared->baseScript() &&
                      branched->tas()->name() == QStringLiteral("Shared 2") &&
                      branched->controller()->conditionScript() == tabs.tabAt(copy - 1)->controller()->conditionScript() &&
                      tabs.tabsOfTas(sharedTasId).size() == 3,
              "a duplicated tab is a TAS of its own, branched from the tab's base, with a copy of its setup");
        const QString branchId = branched->tas()->id();
        tabs.closeTab(copy);
        Check(tabs.count() == 3 && tabs.deleteTas(branchId), "the duplicate's TAS goes");
        tabs.flush();
        Check(QFile::exists(root + QStringLiteral("/tabs.json")), "the tabs are saved in the results folder");
    }
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    Check(tabs.count() == 3 && tabs.tabAt(2)->id() == firstId &&
                  tabs.current()->name() == QStringLiteral("Slow corner") && tabs.currentIndex() == 2 &&
                  tabs.current()->viewState().value(QStringLiteral("orbitYaw")).toDouble() == 12.5,
          "the tabs reopen as they were: order, names, the tab shown, its view");
    Check(tabs.tabAt(0)->name() == QStringLiteral("Shared (2)") && tabs.tabAt(1)->name() == QStringLiteral("Shared (3)"),
          "reopened tabs keep their numbers");
    bool sameTas = true;
    bool stopped = true;
    for (int index = 0; index < tabs.count(); ++index) {
        sameTas &= tabs.tabAt(index)->tas() != nullptr && tabs.tabAt(index)->tas()->id() == sharedTasId;
        stopped &= !tabs.tabAt(index)->controller()->running();
    }
    Check(sameTas && tabs.tabAt(0)->tas() == tabs.tabAt(1)->tas(),
          "reopened tabs on one TAS share it again");
    Check(stopped, "reopened tabs are not searching");
    Check(tabs.tabAt(0)->controller()->conditionScript() == QStringLiteral("speed > 7") &&
                  tabs.tabAt(2)->controller()->conditionScript() == QStringLiteral("speed > 5"),
          "each reopened tab has its own setup");
    // deleting a TAS closes its tabs
    Check(tabs.deleteTas(sharedTasId) && tabs.count() == 1 && !tabs.current()->tas()->stored(),
          "deleting a TAS closes its tabs (a new tab is left)");
}

// Compare the two real input-import entry points using only an ordinary replay fixture.
void TestDownloadedReplayInputs(const QString &packs, const QString &original) {
    QTemporaryDir directory;
    AppPreferences::Instance().setPacksDirectory(packs);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    // Real downloaded bytes, under both the normal compound suffix and
    // the short .gbx or extensionless names an ordinary Save As can produce.
    QString canonical;
    for (const auto &name : {QStringLiteral("race.Replay.Gbx"), QStringLiteral("record.gbx"),
                             QStringLiteral("record")}) {
        const auto path = directory.filePath(name);
        if (!QFile::copy(original, path)) { Check(false, "copy the ordinary replay fixture"); return; }
        QVariantMap plan;
        QString error;
        bool answered = false;
        tabs.planFileOpen(path, [&](const QVariantMap &value, const QString &reason) {
            plan = value; error = reason; answered = true;
        }, false);
        if (!WaitFor([&] { return answered; }, 30000) || !error.isEmpty()) {
            std::fprintf(stderr,"File > Open: %s\n",qPrintable(error));
            Check(false,"open ordinary replay by its contents"); return;
        }
        const auto script = plan.value(QStringLiteral("inputs")).toString();
        if (canonical.isEmpty()) canonical = script;
        Check(!canonical.isEmpty() && script == canonical, "File > Open extracts the original inputs");
        SearchController search;
        search.setReplayPath(path);
        search.setBaseInputScript(QStringLiteral("0.00 press up\n"));
        if (!search.canExtractReplayInputs()) {
            std::fprintf(stderr, "Extract Inputs unavailable: %s\n",qPrintable(name));
            Check(false, "a normal replay is eligible regardless of its download filename"); continue;
        }
        search.extractReplayInputs();
        Check(WaitFor([&] { return !search.extractingReplayInputs(); },30000) &&
              search.baseInputScript()==canonical,"explicit Extract Inputs matches File > Open byte for byte");
    }
    const auto invalid = directory.filePath(QStringLiteral("not-a-replay.Replay.Gbx"));
    QFile text(invalid);
    if (!text.open(QIODevice::WriteOnly)) std::cerr << "cannot write the text fixture " << invalid.toStdString() << "\n";
    text.write("ordinary text"); text.close();
    SearchController other;
    other.setReplayPath(invalid);
    Check(!other.canExtractReplayInputs(), "a replay-looking suffix alone does not enable Extract Inputs");
    std::printf("distinct import paths checked; canonical commands: %d\n", int(canonical.split(QLatin1Char('\n'), Qt::SkipEmptyParts).size()));
}

// Needs the game: a replay opened as a TAS, its search tagging the history,
// a new base taken at the next restart.
void TestWithMap(const QString &packs, const QString &replay) {
    AppPreferences::Instance().setPacksDirectory(packs);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &value) { plan = value; });
    tabs.prepareOpen(replay);
    Check(WaitFor([&] { return !plan.isEmpty(); }, 30000) && plan.value(QStringLiteral("hasInputs")).toBool() &&
                  !plan.value(QStringLiteral("inputs")).toString().isEmpty() &&
                  plan.value(QStringLiteral("activeTabEmpty")).toBool(),
          "opening a replay reads its map and inputs");
    {
        // File > Open of an input script: said plainly, not a decoding error
        QTemporaryDir folder;
        const QString inputs = folder.filePath(QStringLiteral("inputs.txt"));
        QFile file(inputs);
        Check(file.open(QIODevice::WriteOnly) && file.write("0.00 press up\n1.00 steer 32768\n") > 0, "write inputs.txt");
        file.close();
        QString failed;
        const auto connection = QObject::connect(&tabs, &TabManager::openFailed,
                                                 [&failed](const QString &, const QString &reason) { failed = reason; });
        tabs.prepareOpen(inputs);
        Check(WaitFor([&] { return !failed.isEmpty(); }, 5000) && failed.contains(QStringLiteral("is an input script")),
              ("opening an input script says what it is: " + failed).toStdString().c_str());
        QObject::disconnect(connection);
    }
    const int index = tabs.openPrepared(plan, QStringLiteral("new"), true);
    TabSession *const tab = tabs.tabAt(index);
    Check(index == 0 && tabs.count() == 1 && tab->tas()->stored() &&
                  tab->tas()->baseScript() == plan.value(QStringLiteral("inputs")).toString() &&
                  tab->tas()->lineage().first().toMap().value(QStringLiteral("kind")) == QStringLiteral("replay"),
          "into an empty tab, as a new TAS whose base is the replay's inputs");
    // a second open of the same map lists its TAS
    plan.clear();
    tabs.prepareOpen(replay);
    WaitFor([&] { return !plan.isEmpty(); }, 30000);
    Check(plan.value(QStringLiteral("tases")).toList().size() == 1 && !plan.value(QStringLiteral("activeTabEmpty")).toBool(),
          "opening the map again offers its TAS");
    const QString tasId = tab->tas()->id();
    const int sameTab = tabs.openPrepared(plan, tasId, false);
    Check(sameTab == 0 && tab->tas()->lineage().size() == 1,
          "opening the same inputs in the same TAS changes nothing");

    // History samples live rows at 500 ms intervals. On short replays a
    // 40-attempt restart can finish and save before the first sample.
    // Leave a real observation window, independent of CPU throughput.
    AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    SearchController *const search = tab->controller();
    search->setSimulationBackendId(QStringLiteral("optimized-cpu"));
    search->setRandomizeSeedsOnStart(true);
    search->setAutoRestartAttemptsEnabled(false);
    search->setAutoRestartTimeEnabled(true);
    search->setAutoRestartDuration(QStringLiteral("00:00:02"));
    if (!search->canStart()) {
        std::printf("FAIL the search cannot start: %s\n", qPrintable(search->validationMessage()));
        ++failures;
        return;
    }
    search->startSearch();
    Check(WaitFor([&] { return search->searchBaseRevision() == 1; }, 20000), "the search starts from base revision 1");
    // History shows the running search, and in it its restart running; a TAS searching cannot be deleted
    tabs.history()->setHistoryShown(true);
    const auto runningRow = [&] {
        HistoryModel *const history = tabs.history();
        const HistorySearchesModel *const searches = history->searches();
        for (int row = 0; row < searches->count(); ++row) {
            if (searches->get(row).value(QStringLiteral("running")).toBool())
                history->setSearch(searches->get(row).value(QStringLiteral("key")).toString());
        }
        for (int row = 0; row < history->count(); ++row) {
            if (history->get(row).value(QStringLiteral("running")).toBool()) return true;
        }
        return false;
    };
    Check(WaitFor(runningRow, 20000), "History shows the restart running, before it is saved");
    QString refusal;
    const auto refusedConnection = QObject::connect(&tabs, &TabManager::refused,
                                                    [&refusal](const QString &reason) { refusal = reason; });
    Check(!tabs.deleteTas(tasId) && !refusal.isEmpty() && tabs.findTas(tasId) != nullptr,
          "a TAS whose tab searches is not deleted, and says why");
    QObject::disconnect(refusedConnection);
    // another tab on the TAS keeps a result: the base changes under the search
    const int other = tabs.openTas(tasId, true);
    Check(tabs.tabAt(other)->controller()->tasRestartingInOtherTabs() == QStringList{tab->name()},
          "the other tab on the TAS does not say the search restarts from its base");
    const QString firstBase = tab->tas()->baseScript();
    const QString keptBase = firstBase + QStringLiteral("# kept\n");
    tabs.tabAt(other)->controller()->keepInputs(keptBase, {{QStringLiteral("search"), QStringLiteral("best")}});
    Check(tab->tas()->baseRevision() == 2 && (search->searchBaseBehind() || search->searchBaseRevision() == 2),
          "the other tab's kept result is the TAS's base (the search is told)");
    Check(WaitFor([&] { return search->searchBaseRevision() == 2; }, 40000),
          "the search takes the new base at its next restart");
    // that restart saved
    const auto savedFromRevision2 = [&] {
        for (const QVariant &session : tabs.historySessions(tab->tas()->mapKey(), tasId)) {
            for (const QVariant &row : tabs.historyRows(session.toMap().value(QStringLiteral("directory")).toString())) {
                if (row.toMap().value(QStringLiteral("baseRevision")).toInt() == 2) return true;
            }
        }
        return false;
    };
    WaitFor(savedFromRevision2, 20000);
    search->stopSearch();
    WaitFor([&] { return !search->running(); }, 20000);
    // its session kept its setup and each base it searched from
    bool keptBoth = false;
    for (const QVariant &session : tabs.historySessions(tab->tas()->mapKey(), tasId)) {
        const QString directory = session.toMap().value(QStringLiteral("directory")).toString();
        keptBoth = keptBoth || (SearchSessionStore::Base(directory, 1) == firstBase &&
                                SearchSessionStore::Base(directory, 2) == keptBase &&
                                !SearchSessionStore::Setup(directory).isEmpty());
    }
    Check(keptBoth, "the search's session keeps its setup and both bases it searched from");
    // the other tab on the map as a ghost in the tab shown, gone when it closes
    AppPreferences::Instance().setTabGhosts(true);
    tabs.setCurrentIndex(0);
    const QString otherId = tabs.tabAt(other)->id();
    const auto ghostShown = [&] {
        for (const QVariant &run : tabs.current()->viewer()->runOptions())
            if (run.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("ghost:") + otherId) return true;
        return false;
    };
    Check(WaitFor(ghostShown, 20000), "another tab on the map shows as a ghost in the tab shown");
    tabs.closeTab(other);
    Check(!ghostShown(), "a closed tab's ghost leaves the tab shown");
    AppPreferences::Instance().setTabGhosts(false);
    const QVariantList sessions = tabs.historySessions(tab->tas()->mapKey(), tasId);
    const QVariantMap session = sessions.isEmpty() ? QVariantMap{} : sessions.last().toMap();
    Check(sessions.size() == 1 && session.value(QStringLiteral("tasId")).toString() == tasId &&
                  session.value(QStringLiteral("tabId")).toString() == tab->id() &&
                  session.value(QStringLiteral("searchId")).toLongLong() > 0,
          "the search's history is tagged with its TAS, tab and search");
    bool revisions = false;
    for (const QVariant &row : tabs.historyRows(session.value(QStringLiteral("directory")).toString())) {
        revisions |= row.toMap().value(QStringLiteral("baseRevision")).toInt() == 2;
    }
    Check(revisions, "each restart says which base revision it searched from");
    bool based = false;
    for (const QVariant &row : tabs.historyRows(session.value(QStringLiteral("directory")).toString())) {
        const QVariantMap map = row.toMap();
        based |= !map.value(QStringLiteral("base")).toMap().value(QStringLiteral("metrics")).toList().isEmpty() &&
                !map.value(QStringLiteral("savedUtc")).toString().isEmpty();
    }
    Check(based, "each restart saves the base's own result (the gain is from it) and when it was saved");
    tabs.history()->reload();
    tabs.history()->setSearch(session.value(QStringLiteral("directory")).toString());
    WaitFor([&] { return !tabs.history()->loading() && !tabs.history()->readingRows() && tabs.history()->count() > 0; },
            5000);
    bool gained = false;
    for (int row = 0; row < tabs.history()->count(); ++row)
        gained |= tabs.history()->get(row).value(QStringLiteral("gain")).isValid();
    Check(gained, "History rows have their gain");
    // History saved by 0.3: filed under the map's old key (its collision triangles' positions)
    {
        const QString directory = session.value(QStringLiteral("directory")).toString();
        const QString copy = directory + QStringLiteral("-saved-by-0.3");
        QDir().mkpath(copy);
        for (const QFileInfo &file : QDir(directory).entryInfoList(QDir::Files))
            QFile::copy(file.absoluteFilePath(), copy + QLatin1Char('/') + file.fileName());
        QFile metadataFile(copy + QStringLiteral("/session.json"));
        if (!metadataFile.open(QIODevice::ReadOnly)) {
            Check(false, "read the legacy session fixture");
            return;
        }
        QJsonObject metadata = QJsonDocument::fromJson(metadataFile.readAll()).object();
        metadataFile.close();
        const QString legacyKey = forevertas::viewer::LegacyMapKey(tab->tas()->mapKey());
        metadata.insert(QStringLiteral("mapKey"), legacyKey);
        if (!metadataFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            Check(false, "rewrite the legacy session fixture");
            return;
        }
        metadataFile.write(QJsonDocument(metadata).toJson());
        metadataFile.close();
        Check(legacyKey.startsWith(QStringLiteral("collision-sha256:")) &&
                      SearchSessionStore::SessionsForMap(tab->tas()->mapKey()).size() == 2,
              "History saved by 0.3 under the map's old key is found");
        QDir(copy).removeRecursively();
    }
    // a TAS from a History row
    const QVariantList rows = tabs.historyRows(session.value(QStringLiteral("directory")).toString());
    const QString fromRow = rows.isEmpty() ? QString()
            : tabs.newTasFromHistory(session.value(QStringLiteral("directory")).toString(),
                                     rows.first().toMap().value(QStringLiteral("restart")).toLongLong(), {}, true);
    Tas *const branched = tabs.findTas(fromRow);
    Check(branched != nullptr && branched->mapKey() == tab->tas()->mapKey() && !branched->baseScript().isEmpty() &&
                  branched->origin().value(QStringLiteral("tasId")).toString() == tasId &&
                  tabs.current()->tas() == branched,
          "a History row starts a TAS of its own, in a new tab");
    // from History, in the background: the tab shown stays shown
    const int shownBefore = tabs.currentIndex();
    const int countBefore = tabs.count();
    const QString inBackground = rows.isEmpty() ? QString()
            : tabs.newTasFromHistory(session.value(QStringLiteral("directory")).toString(),
                                     rows.first().toMap().value(QStringLiteral("restart")).toLongLong(),
                                     QStringLiteral("Row, search 1, restart 0"), true, false);
    Check(!inBackground.isEmpty() && tabs.count() == countBefore + 1 && tabs.currentIndex() == shownBefore &&
                  tabs.findTas(inBackground)->name() == QStringLiteral("Row, search 1, restart 0") &&
                  tabs.tabsOfTas(inBackground).size() == 1,
          "a TAS from a History row can open in a tab in the background, named as asked");

    // Remember my choice: opening the map again opens as remembered, without asking
    plan.clear();
    tabs.prepareOpen(replay);
    WaitFor([&] { return !plan.isEmpty(); }, 30000);
    Check(!tabs.openAsRemembered(plan), "with no answer remembered, opening asks");
    tabs.rememberOpenChoice(plan, QStringLiteral("new"), true);
    const int countAsked = tabs.count();
    Check(AppPreferences::Instance().answer(QStringLiteral("openRun")) == QStringLiteral("newTas-newTab") &&
                  tabs.openAsRemembered(plan) && tabs.count() == countAsked + 1,
          "a remembered choice (a new TAS in a new tab) opens without asking");
    tabs.rememberOpenChoice(plan, QStringLiteral("some other TAS"), false);
    Check(AppPreferences::Instance().answer(QStringLiteral("openRun")) == QStringLiteral("newTas-newTab"),
          "a TAS other than a new one or the suggested one is not remembered");
    AppPreferences::Instance().setAnswer(QStringLiteral("openRun"), QStringLiteral("ask"));

    // Make it the base: an older revision's inputs, a new revision
    Tas *const restored = tabs.findTas(tasId);
    const int revisionsBefore = restored->baseRevision();
    const QString firstInputs = tabs.tasBaseAt(tasId, 1);
    Check(revisionsBefore > 1 && !firstInputs.isEmpty() && tabs.restoreTasRevision(tasId, 1) &&
                  restored->baseRevision() == revisionsBefore + 1 && restored->baseScript() == firstInputs &&
                  restored->lineage().last().toMap().value(QStringLiteral("kind")) == QStringLiteral("restore"),
          "an older revision made the base again is a new revision with its inputs");
    Check(!tabs.restoreTasRevision(tasId, restored->baseRevision()), "the base's own revision is not restored");
}

// Closing a tab must neither strand its saved history nor join the viewer's
// stored-run rebuild from the window thread. Use the real replay, real input
// script, real optimized-CPU search and the usual rebuild entry point.
void TestCloseDuringPreview(const QString &packs, const QString &replay) {
    QTemporaryDir root;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &v) { plan = v; });
    tabs.prepareOpen(replay);
    if (!WaitFor([&] { return !plan.isEmpty(); }, 30000)) {
        Check(false,"busy-tab close fixture opened"); return;
    }
    const int target = tabs.openPrepared(plan, QStringLiteral("new"), true);
    QPointer<TabSession> closing = tabs.tabAt(target);
    if (!closing) { Check(false,"busy-tab close fixture retained tab"); return; }
    TabSession *const survivor = tabs.tabAt(tabs.newTab());
    tabs.setCurrentIndex(target);
    auto *viewer = closing->viewer();
    if (!WaitFor([&] { return viewer->loaded() && !viewer->loading() && viewer->shutdownReady(); },30000)) {
        Check(false,"busy-tab real viewer settled"); return;
    }
    auto *search = closing->controller();
    const auto parsed = forevertas::ParseInputScript(search->baseInputScript().toStdString());
    const auto input = forevertas::BuildInputScriptBaseline({}, parsed.commands, 10u);
    if (!parsed || !input || input.events.empty()) {Check(false,"busy-tab fixture input present"); return;}
    search->setSimulationBackendId(QStringLiteral("optimized-cpu"));
    search->setAutoRestartAttemptsEnabled(false);
    search->setAutoRestartTimeEnabled(false);
    if (!search->canStart()) { Check(false, "busy-tab close fixture can start"); return; }
    search->startSearch();
    if (!WaitFor([&] { return search->running() && search->attemptCount() >= 5; }, 25000)) {
        Check(false,"busy-tab fixture completed real attempts"); return;
    }
    const QString tasId = closing->tas()->id(), mapKey = closing->tas()->mapKey();
    // A best can be delivered before the stored-run preview is ready. This
    // immediately requests that normal background work, using the real inputs.
    std::vector<forevertas::SearchTimelineFrame> frames(2u);
    frames[1].timeMs = 10;
    viewer->addSearchRun(packs, replay, frames, input.events, QStringLiteral("optimized-cpu"));
    const bool liveWorker = viewer->shutdownPending().contains(QStringLiteral("a stored run"));
    Check(liveWorker, "busy tab has a real stored-run worker at confirmation");
    if (!liveWorker) return;
    QElapsedTimer clock; clock.start();
    qint64 last = 0, longest = 0; int beats = 0;
    QTimer heartbeat;
    heartbeat.setTimerType(Qt::PreciseTimer); heartbeat.setInterval(10);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] {
        const qint64 now = clock.elapsed(); longest = std::max(longest, now-last); last=now; ++beats;
    });
    heartbeat.start();
    tabs.closeTab(target);
    const qint64 removalMs = clock.elapsed();
    Check(tabs.count()==1 && tabs.current()==survivor, "confirmed close immediately selects only the surviving tab");
    const bool viewerBusy = closing && !closing->viewer()->shutdownReady();
    Check(!viewerBusy || (!tabs.shutdownReady() && tabs.shutdownPending().contains(QStringLiteral("a stored run"))),
          "shutdown still accounts for the closed tab's pending stored-run worker");
    const bool released = WaitFor([&] { return closing.isNull(); }, 30000);
    heartbeat.stop(); longest=std::max(longest,clock.elapsed()-last);
    std::printf("close timing: removed=%lld ms, released=%lld ms, heartbeat=%d, max gap=%lld ms\n",
                static_cast<long long>(removalMs),static_cast<long long>(clock.elapsed()),beats,
                static_cast<long long>(longest));
    Check(released && !survivor->controller()->running(), "closing tab drained; surviving tab remains idle");
    Check(!tabs.historySessions(mapKey, tasId).isEmpty(), "search history survives confirmed tab close");
}

}  // namespace

int main(int argc, char **argv) {
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("TabsTests"));
    QStandardPaths::setTestModeEnabled(true);
    AppSettings::Instance().clear();
    QTemporaryDir root;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());

    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--close-worker")) {
        TestCloseDuringPreview(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
        return failures == 0 ? 0 : 1;
    }
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--downloaded-inputs")) {
        TestDownloadedReplayInputs(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
        return failures == 0 ? 0 : 1;
    }
    TestReplayClasses();
    TestSetupStore();
    TestTasLineage();
    TestCutInputScript();
    TestDebouncedSaveNeverJoins();
    TestLazyLibraryBases();
    TestFailedBaseSave();
    TestLibraryPersistence(root.path());
    TestBaseRevisionsKept(root.path());
    TestTabs(root.path());
    if (argc == 3) {
        QTemporaryDir mapRoot;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", mapRoot.path().toUtf8());
        TestWithMap(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    }
    Settle(50);
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
