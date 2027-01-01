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
#include "app/finish_saves.h"
#include "app/gbx_file.h"
#include "app/search_session_store.h"
#include "app/setup_store.h"
#include "app/history_model.h"
#include "app/search_controller.h"
#include "app/tab_session.h"
#include "app/tab_manager.h"
#include "app/tas.h"
#include "app/tas_library.h"
#include "app/together_link.h"
#include "app/voice_understanding.h"
#include "viewer/map_identity.h"
#include "viewer/race_viewer_controller.h"
#include "thread_latch.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QSemaphore>
#include <QSet>
#include <QSettings>
#include <atomic>
#include <chrono>
#include <thread>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <QVector3D>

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
    Check(CutInputScript(QStringLiteral("0.50-1.50\tpress left\n"), 1000) == QStringLiteral("0.50\tpress left\n") &&
                  CutInputScript(QStringLiteral("0.50-1.50\tsteer\t-200\n"), 1000) ==
                          QStringLiteral("0.50\tsteer\t-200\n") &&
                  CutInputScript(QStringLiteral("\t0.50-1.50 \t press\tleft\n"), 1000) ==
                          QStringLiteral("0.50 \t press\tleft\n"),
          "a range written with tabs keeps its start and its command");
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

// A new map's folder is named after it, though its TASes are looked for (by its key alone) before the first is made.
void TestMapFolderNamed(const QString &root) {
    TasLibrary library;
    TasLibrary::NewTas values;
    values.mapKey = QStringLiteral("b0b1b2b3b4b5b6b7b8b9babbbcbdbebf");
    values.mapName = QStringLiteral("Orange Map");
    values.name = QStringLiteral("First");
    values.baseScript = QStringLiteral("0.00 press up\n");
    Check(library.tasesForMap(values.mapKey).isEmpty(), "a new map has no TASes");
    Tas *const tas = library.create(values);
    library.flush();
    const QString folder = SearchSessionStore::MapDirectory(values.mapKey, values.mapName);
    Check(QFileInfo(folder).fileName().startsWith(QStringLiteral("Orange")) &&
                  library.directory(tas).startsWith(folder + '/') && QFile::exists(library.directory(tas) + QStringLiteral("/tas.json")),
          "a new map's folder is named after the map");
    // a folder made without its name stays the map's: never two folders for one map
    const QString unnamedKey = QStringLiteral("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf");
    const QString unnamed = SearchSessionStore::MapDirectory(unnamedKey, {});
    Check(unnamed.startsWith(root) && QDir().mkpath(unnamed) &&
                  SearchSessionStore::MapDirectory(unnamedKey, QStringLiteral("Late Name")) == unnamed,
          "a map's folder already on the disk is used whatever its name");
}

// Typing the result files' name pattern saves no TAS again (each key rewrote them all, the window waiting).
void TestResultFileNameSavesNoTas() {
    TasLibrary library;
    TasLibrary::NewTas values;
    values.mapKey = QStringLiteral("d0d1d2d3d4d5d6d7d8d9dadbdcdddedf");
    values.mapName = QStringLiteral("Typing Map");
    values.name = QStringLiteral("Untouched");
    values.baseScript = QStringLiteral("0.00 press up\n");
    Tas *const tas = library.create(values);
    library.flush();
    QCoreApplication::processEvents();
    // (blank lines at its end: a TAS saved again is written without them)
    const QString record = library.directory(tas) + QStringLiteral("/tas.json");
    const auto marked = [&record] {
        QFile file(record);
        return file.open(QIODevice::ReadOnly) && file.readAll().endsWith("\n\n\n\n");
    };
    {
        QFile file(record);
        Check(file.open(QIODevice::Append) && file.write("\n\n\n\n") == 4, "the TAS was saved");
    }
    int announced = 0;
    QObject context;
    QObject::connect(&AppPreferences::Instance(), &AppPreferences::resultFileNameChanged, &context, [&announced] { ++announced; });
    AppPreferences::Instance().setResultFileName(QStringLiteral("{map}-{restart}"));
    AppPreferences::Instance().setResultFileName({});
    library.flush();   // (a save asked waits a moment for others)
    Check(announced == 2 && marked(), "typing the result file name saves no TAS again");
    // the marks do tell: an edit is saved
    tas->setName(QStringLiteral("Touched"));
    library.flush();
    Check(!marked(), "a TAS changed is saved again");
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

// The drive of the results folder connected after the start: the tabs saved on it stay, and the user is told.
void TestLateResultsFolder() {
    QTemporaryDir place;
    const QByteArray environmentRoot = qgetenv("FOREVERTAS_AUTORESTARTS_ROOT");
    qunsetenv("FOREVERTAS_AUTORESTARTS_ROOT");
    const QString folder = place.filePath(QStringLiteral("drive/Results"));
    AppPreferences::Instance().setResultsFolder(folder);
    const QString file = folder + QStringLiteral("/tabs.json");
    const auto savedIds = [&file] {
        QStringList ids;
        QFile saved(file);
        if (!saved.open(QIODevice::ReadOnly)) return ids;
        const QJsonObject tabs = QJsonDocument::fromJson(saved.readAll()).object();
        for (const QJsonValue &tab : tabs.value(QStringLiteral("tabs")).toArray())
            ids << tab.toObject().value(QStringLiteral("id")).toString();
        ids << tabs.value(QStringLiteral("activeTab")).toString();
        return ids;
    };
    QStringList old;
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        tabs.renameTab(0, QStringLiteral("Saved before"));
        tabs.newTab();
        tabs.renameTab(1, QStringLiteral("Saved before too"));
        tabs.setCurrentIndex(0);
        tabs.flush();
        old = savedIds();
        Check(old.size() == 3 && old.at(2) == old.at(0), "the fixture's tabs are saved in the chosen folder");
    }
    // the drive is away at the start
    Check(QDir(place.path()).rename(QStringLiteral("drive"), QStringLiteral("away")), "the drive goes");
    // (a plain file in its place: nothing can be saved there)
    QFile blocker(place.filePath(QStringLiteral("drive")));
    Check(blocker.open(QIODevice::WriteOnly), "nothing can be saved there");
    blocker.close();
    QString own;
    {
        TasLibrary library;
        TabManager tabs(library);
        QStringList told;
        QObject::connect(&tabs, &TabManager::refused, &tabs, [&told](const QString &reason) { told << reason; });
        tabs.restore();
        tabs.tellStartNotice();
        tabs.tellStartNotice();
        Check(tabs.count() == 1 && told.size() == 1 && told.first().contains(QStringLiteral("was not found")),
              "a results folder that is not there is said, once");
        tabs.flush();
        // and comes back
        Check(blocker.remove() && QDir(place.path()).rename(QStringLiteral("away"), QStringLiteral("drive")), "the drive is back");
        tabs.flush();
        Check(savedIds() == old, "one untouched new tab changes nothing of the tabs found on the drive");
        tabs.renameTab(0, QStringLiteral("Made meanwhile"));
        own = tabs.tabAt(0)->id();
        tabs.flush();
        Check(savedIds() == QStringList({own, old.at(0), old.at(1), own}),
              "the tabs found on the drive are saved after the window's own");
        tabs.flush();
        Check(savedIds().size() == 4, "and once only");
    }
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        Check(tabs.count() == 3 && tabs.tabAt(1)->name() == QStringLiteral("Saved before") && tabs.currentIndex() == 0,
              "the next start opens them all");
        tabs.closeTab(1);
        tabs.flush();
        Check(savedIds() == QStringList({own, old.at(1), own}), "a tab closed is gone: only tabs never shown are kept");
    }
    // a file that is not readable as tabs is kept beside
    {
        QFile broken(file);
        Check(broken.open(QIODevice::WriteOnly) && broken.write("{\"tabs\": [{\"id") > 0, "a broken file");
        broken.close();
        TasLibrary library;
        TabManager tabs(library);
        QStringList told;
        QObject::connect(&tabs, &TabManager::refused, &tabs, [&told](const QString &reason) { told << reason; });
        tabs.restore();
        tabs.tellStartNotice();
        tabs.flush();
        const QStringList kept = QDir(folder).entryList({QStringLiteral("tabs.json.unreadable-*")});
        Check(tabs.count() == 1 && told.size() == 1 && kept.size() == 1 && told.first().contains(kept.first()) &&
                      savedIds().size() == 2,
              "tabs that cannot be read are kept beside, and said");
    }
    AppPreferences::Instance().setResultsFolder({});
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", environmentRoot);
}

// A run's map still being read when the tabs go (the window closed at once): nothing comes back to them.
void TestClosedWhileARunIsRead() {
    QThreadPool *const pool = QThreadPool::globalInstance();
    QSemaphore release;
    const int threads = pool->maxThreadCount();
    // every worker busy: the read cannot be over before the tabs are gone
    for (int index = 0; index < threads; ++index) pool->start([&release] { release.acquire(); });
    std::atomic_bool answered{false};
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        tabs.planRun({QStringLiteral("/nowhere/run.Challenge.Gbx"), {}, std::nullopt, {}},
                     [&answered](const QVariantMap &, const QString &) { answered = true; });
        Settle(20);
        Check(!answered && pool->activeThreadCount() >= threads,
              "closing waits for a run being read (a background task)");
    }
    release.release(threads);
    Check(pool->waitForDone(10000), "the read ends by itself");
    Settle(50);
    Check(!answered, "a run read after the tabs are gone answers nobody");
}

// A base revision that is gone (deleted by hand, left on a drive that went
// away) never stops the TAS's later saves.
void TestMissingRevisions(const QString &root) {
    const QString mapKey = QStringLiteral("b0b1b2b3b4b5b6b7b8b9babbbcbdbebf");
    QTemporaryDir places;
    const QString first = places.filePath(QStringLiteral("first"));
    const QString second = places.filePath(QStringLiteral("second"));
    QDir().mkpath(first);
    QDir().mkpath(second);
    const auto choose = [](const QString &folder) {
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", folder.toUtf8());
        AppPreferences::Instance().setResultsFolder(folder);
    };
    const auto baseFile = [](const QString &folder, int revision) {
        return folder + QStringLiteral("/base-%1.txt").arg(revision, 6, 10, QLatin1Char('0'));
    };
    choose(first);
    const Tas::BaseChange keep{QStringLiteral("keep"), QStringLiteral("a"), {}, {}, {}};
    QString id;
    {
        TasLibrary library;
        QStringList problems;
        QObject::connect(&library, &TasLibrary::saveFailed, &library, [&](const QString &text) { problems.append(text); });
        TasLibrary::NewTas values;
        values.mapKey = mapKey;
        values.mapName = QStringLiteral("Grey Map");
        values.name = QStringLiteral("Gone");
        values.baseScript = QStringLiteral("0.00 press up\n");
        Tas *const tas = library.create(values);
        id = tas->id();
        SearchController tab;   // (open in a tab: its base stays in memory)
        tab.setTas(tas);
        tas->setBase(QStringLiteral("0.10 press up\n"), keep);
        tas->setBase(QStringLiteral("0.20 press up\n"), keep);
        library.flush();
        Settle(20);
        Check(problems.isEmpty() && QFile::remove(baseFile(library.directory(tas), 1)), "a revision deleted by hand");
        tas->setBase(QStringLiteral("0.30 press up\n"), keep);
        library.flush();
        Settle(20);
        TasLibrary fresh;
        const Tas *const read = fresh.load(mapKey, id);
        Check(problems.isEmpty() && read != nullptr && read->baseScript() == QStringLiteral("0.30 press up\n"),
              "with an older revision's file gone, the TAS is still saved");

        // the drive goes away, another folder is chosen
        Check(QDir().rename(first, first + QStringLiteral("-away")), "the first results folder goes away");
        choose(second);
        Settle(20);
        Check(problems.size() == 1 && problems.first().contains(QStringLiteral("Gone")),
              "the revisions that could not come along are told once");
        tas->setBase(QStringLiteral("0.40 press up\n"), keep);
        library.flush();
        Settle(20);
        Check(problems.size() == 1 && library.directory(tas).startsWith(second), "and later edits are saved");
    }
    {
        TasLibrary library;
        const Tas *const tas = library.load(mapKey, id);
        Check(tas != nullptr && tas->baseScript() == QStringLiteral("0.40 press up\n") && tas->lineage().size() == 5,
              "in the new results folder the TAS reads back with its last edit");
    }
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.toUtf8());
    AppPreferences::Instance().setResultsFolder({});
}

// Tabs that cannot be saved: told once, and saved when they can be.
void TestFailedTabsSave() {
    QTemporaryDir place;
    const QByteArray before = qgetenv("FOREVERTAS_AUTORESTARTS_ROOT");
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", place.path().toUtf8());
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        tabs.flush();
        Settle(20);
        const QString file = place.filePath(QStringLiteral("tabs.json"));
        Check(QFileInfo(file).isFile(), "the open tabs are saved");
        QStringList problems;
        QObject::connect(&tabs, &TabManager::refused, &tabs, [&](const QString &text) { problems.append(text); });
        // (a folder in the file's place refuses it everywhere)
        Check(QFile::remove(file) && QDir().mkpath(file + QStringLiteral("/in the way")), "the tabs' file cannot be written");
        tabs.flush();
        Settle(20);
        tabs.flush();
        Settle(20);
        Check(problems.size() == 1, "tabs that cannot be saved are told, once");
        Check(QDir(file).removeRecursively(), "the tabs' file can be written again");
        Check(WaitFor([&] { return QFileInfo(file).isFile(); }, 9000), "and they are saved without another change");
    }
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", before);
}

// A save that a killed process left unfinished is deleted at the next start;
// nothing else beside the tabs' file is.
void TestUnfinishedTabsSaves() {
    QTemporaryDir place;
    const QByteArray before = qgetenv("FOREVERTAS_AUTORESTARTS_ROOT");
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", place.path().toUtf8());
    const auto put = [&](const char *name, const QByteArray &bytes, int secondsOld) {
        QFile file(place.filePath(QString::fromLatin1(name)));
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush() &&
                file.setFileTime(QDateTime::currentDateTime().addSecs(-secondsOld), QFileDevice::FileModificationTime);
    };
    Check(put("tabs.json.YlvNhl", "{}", 60) && put("tabs.json.aBcdef", {}, 60) && put("tabs.json.QwErTy", "{}", 0) &&
          put("tabs.json.backup", "{}", 60) && put("tabs.json.Broken", "{}", 60) && put("tabs.json.BEFORE", "{}", 60) &&
          put("tabs.json.unreadable-20261224-073349", "{}", 60) && put("other.json.YlvNhl", "{}", 60),
          "the files beside the tabs' one are there");
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        tabs.flush();
        const QStringList left = QDir(place.path()).entryList(QDir::Files, QDir::Name);
        const QSet<QString> names(left.begin(), left.end());
        Check(!names.contains(QStringLiteral("tabs.json.YlvNhl")) && !names.contains(QStringLiteral("tabs.json.aBcdef")),
              "saves an earlier session did not finish are deleted");
        Check(names.contains(QStringLiteral("tabs.json.QwErTy")), "a save that can be under way stays");
        Check(names.contains(QStringLiteral("tabs.json.backup")) && names.contains(QStringLiteral("tabs.json.Broken")) &&
              names.contains(QStringLiteral("tabs.json.BEFORE")) &&
              names.contains(QStringLiteral("tabs.json.unreadable-20261224-073349")) &&
              names.contains(QStringLiteral("other.json.YlvNhl")) && names.contains(QStringLiteral("tabs.json")),
              "copies and other files stay");
    }
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", before);
}

// What the close saves last is on the disk when FinishSaves returns: Windows
// ends the process right after. (Run last: it ends the writers.)
void TestSavesFinishedBeforeTheExit() {
    QTemporaryDir place;
    const QByteArray before = qgetenv("FOREVERTAS_AUTORESTARTS_ROOT");
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", place.path().toUtf8());
    const QString file = place.filePath(QStringLiteral("tabs.json"));
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        // as ShutdownController::requestClose: save and wait, then begin the close
        tabs.flush();
        // (so that the file found below is the one the close saved)
        Check(QFile::remove(file), "the tabs were saved before the close");
        FileWriter::Instance().run([] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); });   // a slow disk
        tabs.requestShutdown();
        AppSettings::Instance().setValue(QStringLiteral("tests/lastSetting"), 13);
        FinishSaves(tabs);
        Check(QFileInfo(file).isFile(), "the tabs saved as the close began are written before the exit");
        Check(QDir(place.path()).entryList({QStringLiteral("tabs.json.*")}, QDir::Files | QDir::Hidden).isEmpty(),
              "no unfinished save is left");
        Check(QSettings().value(QStringLiteral("tests/lastSetting")).toInt() == 13, "the last setting is saved too");
        AppSettings::Instance().remove(QStringLiteral("tests/lastSetting"));
    }
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", before);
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
        const QString draftId = tabs.current()->id();
        const QString tabsPath = TabManager::TabsFile();
        const auto savedDraft = [tabsPath, draftId] {
            QFile file(tabsPath);
            if (!file.open(QIODevice::ReadOnly)) return QVariantMap();
            const auto records = QJsonDocument::fromJson(file.readAll()).object()
                    .value(QStringLiteral("tabs")).toArray();
            for (const auto &row : records) {
                const auto record = row.toObject();
                if (record.value(QStringLiteral("id")).toString() == draftId)
                    return record.value(QStringLiteral("draft")).toObject().toVariantMap();
            }
            return QVariantMap();
        };
        const auto waitForDraft = [&](const QString &field, const QString &value) {
            // Observe the actual autosave, without forcing a save or opening
            // the file during the writer's atomic replacement on Windows.
            // At most one read is queued at once, behind earlier writes.
            struct Observation {
                std::atomic_bool reading{false};
                std::atomic_bool matched{false};
            };
            const auto observation = std::make_shared<Observation>();
            QElapsedTimer sinceProbe;
            return WaitFor([&] {
                if (observation->matched.load()) return true;
                if ((!sinceProbe.isValid() || sinceProbe.elapsed() >= 25) &&
                    !observation->reading.exchange(true)) {
                    sinceProbe.start();
                    FileWriter::Instance().run([observation, savedDraft, field, value] {
                        if (savedDraft().value(field).toString() == value)
                            observation->matched.store(true);
                        observation->reading.store(false);
                    });
                }
                return observation->matched.load();
            }, 15000);  // Watchdog, not a latency requirement for a loaded CI worker.
        };
        tabs.flush();  // Leave no other pending edit to mask a missing autosave.
        const QString draftScript = QStringLiteral("0.00 press up\n0.10 press left\n");
        tabs.current()->controller()->setBaseInputScript(draftScript);
        Check(waitForDraft(QStringLiteral("baseScript"), draftScript),
              "a draft Base edit reaches the tab autosave without closing");
        const QString draftPath = QStringLiteral("/maps/not-yet-identified.Challenge.Gbx");
        tabs.current()->controller()->setReplayPath(draftPath);
        Check(waitForDraft(QStringLiteral("scenarioPath"), draftPath),
              "a draft scenario path reaches the tab autosave before map identification");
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
        // a replay cut short: in plain words too
        QFile whole(replay);
        QFile broken(folder.filePath(QStringLiteral("broken.Replay.Gbx")));
        Check(whole.open(QIODevice::ReadOnly) && broken.open(QIODevice::WriteOnly) && broken.write(whole.read(2000)) == 2000,
              "write broken.Replay.Gbx");
        broken.close();
        failed.clear();
        tabs.prepareOpen(broken.fileName());
        Check(WaitFor([&] { return !failed.isEmpty(); }, 30000) &&
                      failed.startsWith(QStringLiteral("The replay or map file could not be read.")),
              ("opening a broken replay says so plainly: " + failed).toStdString().c_str());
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

using forevertas::tests::ThreadLatch;

// A thread no tab owns (History being read, a voice module being loaded):
// closing the app names it and waits for it.
template <typename Modules>
void InstallNoModule(void (*install)(const Modules &, const QString &, std::function<void(bool)>)) {
    Modules modules;
    modules.resize(1);   // (a file that is not there)
    install(modules, QStringLiteral("0.5.2"), {});
}

void TestCloseWaitsForBackgroundThreads() {
    const auto held = [](const char *what, const std::function<void(TabManager &)> &begin) {
        QTemporaryDir root;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
        ThreadLatch latch({what});
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        begin(tabs);
        const bool reached = WaitFor([&] { return latch.reached(what); }, 10000);
        tabs.requestShutdown();
        Check(reached && !tabs.shutdownReady() && tabs.shutdownPending().contains(QLatin1String(what)), what);
        latch.release();
        Check(WaitFor([&] { return tabs.shutdownReady(); }, 10000) && !latch.gaveUp(), "and closing is ready after it");
    };
    held("reading History", [](TabManager &tabs) {
        tabs.history()->setMapKey(QStringLiteral("no-such-map"));
        tabs.history()->prepareLocalListing();
    });
    held("loading the voice module", [](TabManager &) { InstallNoModule(&InstallVoiceModuleChain); });
    SetVoiceUnderstanding({});
}

// A tab closed while its work is held in flight: the window's thread goes on,
// and the tab is destroyed once the work is over.
void TestCloseWhileLoading(const QString &packs, const QString &replay) {
    QTemporaryDir root;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
    AppPreferences::Instance().setPacksDirectory(packs);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &v) { plan = v; });
    tabs.prepareOpen(replay);
    if (!WaitFor([&] { return !plan.isEmpty(); }, 30000)) {
        Check(false, "the replay opens");
        return;
    }
    const auto closed = [&](const char *point, const char *pending, const std::function<bool(TabSession &)> &begin) {
        ThreadLatch latch({point});
        const int target = tabs.openPrepared(plan, QStringLiteral("new"), true);
        QPointer<TabSession> closing = tabs.tabAt(target);
        const bool began = closing && begin(*closing) && WaitFor([&] { return latch.reached(point); }, 30000);
        Check(began, point);
        if (!began) return;
        tabs.closeTab(target);
        Settle(100);   // (a session deleted now would wait here for what is held)
        Check(!latch.gaveUp() && closing, "closing the tab does not wait for it on the window's thread");
        Check(!tabs.shutdownReady() && tabs.shutdownPending().contains(QLatin1String(pending)),
              "closing the app then still waits for it");
        latch.release();
        Check(WaitFor([&] { return closing.isNull(); }, 60000), "the tab goes once it is over");
    };
    const auto loaded = [](TabSession &session) {
        return WaitFor([&] { return session.viewer()->loaded() && !session.viewer()->loading(); }, 60000);
    };
    closed("loading the map", "loading the map", [](TabSession &) { return true; });
    closed("extracting inputs", "extracting inputs", [&](TabSession &session) {
        if (!loaded(session)) return false;
        session.controller()->extractReplayInputs();
        return session.controller()->extractingReplayInputs();
    });
    closed("evaluating the base", "evaluating the base", [&](TabSession &session) {
        if (!loaded(session) || !session.controller()->canEvaluateBase()) return false;
        session.controller()->evaluateBase();
        return session.controller()->evaluatingBase();
    });

    // The TAS deleted with the tab that still loads its map: the tab uses it
    // until it is gone itself, and nothing brings its files back.
    {
        ThreadLatch latch({"loading the map"});
        const int target = tabs.openPrepared(plan, QStringLiteral("new"), true);
        const QPointer<TabSession> closing = tabs.tabAt(target);
        const QPointer<Tas> tas = closing ? closing->tas() : nullptr;
        const bool began = tas && WaitFor([&] { return latch.reached("loading the map"); }, 30000);
        Check(began, "the deleted TAS's tab is loading its map");
        if (began) {
            library.flush();
            const QString folder = library.directory(tas);
            const QString id = tas->id();
            Check(QFileInfo::exists(folder) && tabs.deleteTas(id) && library.find(id) == nullptr,
                  "a TAS whose tab still loads its map can be deleted");
            Settle(100);
            Check(closing && tas, "the TAS stays as long as the closing tab uses it");
            if (tas) tas->setName(QStringLiteral("Changed by the closing tab"));
            latch.release();
            Check(WaitFor([&] { return closing.isNull() && tas.isNull(); }, 60000) && !latch.gaveUp(),
                  "both go once the load is over");
            library.flush();
            Check(!QFileInfo::exists(folder), "the deleted TAS does not come back");
        }
    }

    // A closed tab whose work goes on keeps no trigger from being removed.
    {
        ThreadLatch latch({"evaluating the base"});
        const int target = tabs.openPrepared(plan, QStringLiteral("new"), true);
        const QPointer<TabSession> closing = tabs.tabAt(target);
        const bool closingLoaded = closing && loaded(*closing);
        const int other = tabs.openPrepared(plan, QStringLiteral("new"), true);
        TabSession *const stays = tabs.tabAt(other);
        Check(closingLoaded && stays != nullptr && loaded(*stays), "two tabs on the map");
        if (closingLoaded && stays != nullptr) {
            SearchController &controller = *closing->controller();
            const int box = controller.addTrigger(QStringLiteral("box"), QVector3D(1.0F, 2.0F, 3.0F));
            controller.setEvaluationTargetId(QString::fromLatin1(forevertas::kVolumeEntryEvaluationId));
            controller.cuboidTargets()->selectTarget(box);
            const QString id = controller.cuboidTargets()->selectedTarget().value(QStringLiteral("id")).toString();
            const auto there = [&] {
                const QVariantList boxes = stays->controller()->cuboidTargets()->targets();
                for (int index = 0; index < boxes.size(); ++index)
                    if (boxes.at(index).toMap().value(QStringLiteral("id")).toString() == id) return index;
                return -1;
            };
            Check(box >= 0 && WaitFor([&] { return there() >= 0; }, 5000), "the box is in both tabs");
            Check(!stays->controller()->removeTrigger(QStringLiteral("box"), there()), "the open tab's target keeps it");
            const bool can = WaitFor([&] { return controller.canEvaluateBase(); }, 10000);
            if (can) controller.evaluateBase();
            Check(can && WaitFor([&] { return latch.reached("evaluating the base"); }, 30000), "its base is evaluated");
            tabs.closeTab(tabs.indexOf(closing->id()));
            Check(closing && stays->controller()->removeTrigger(QStringLiteral("box"), there()),
                  "closed, it keeps it no more");
            latch.release();
            Check(WaitFor([&] { return closing.isNull(); }, 60000), "the closed tab goes once it is over");
        }
    }

    // A TAS together session left, and its owner gone, while its map's code is
    // made: the thread answers nobody, and the app's close waits for it.
    const int shown = tabs.openPrepared(plan, QStringLiteral("new"), true);
    tabs.setCurrentIndex(shown);
    ThreadLatch latch({"making the session's map code"});
    auto link = std::make_unique<TogetherLink>(tabs, nullptr);
    link->start(QStringLiteral("Closing"), QString());
    Check(WaitFor([&] { return latch.reached("making the session's map code"); }, 30000), "a session's map code is being made");
    link.reset();
    tabs.requestShutdown();
    WaitFor([&] { return tabs.shutdownPending() == QLatin1String("making the session's map code"); }, 60000);
    Check(!tabs.shutdownReady() && tabs.shutdownPending() == QLatin1String("making the session's map code"),
          "the app's close waits for it, its owner gone");
    latch.release();
    Check(WaitFor([&] { return tabs.shutdownReady(); }, 60000) && !latch.gaveUp(), "and is ready after it");
}

}  // namespace

// Tabs share a loaded map. One whose blocks were not all found is read again when its file is opened again (the
// player may have added them), in the same tab and in a new one; another map is not.
void TestMapWithMissingBlocks(const QString &packs, const QString &lacking, const QString &whole) {
    AppPreferences::Instance().setPacksDirectory(packs);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    const auto open = [&tabs](const QString &path, bool newTab) {
        QVariantMap plan;
        QString problem;
        tabs.planFileOpen(path, [&](const QVariantMap &value, const QString &reason) {
            plan = value;
            problem = reason;
        });
        Check(WaitFor([&] { return !plan.isEmpty() || !problem.isEmpty(); }, 30000) && problem.isEmpty(),
              ("the replay opens: " + problem).toStdString().c_str());
        return tabs.tabAt(tabs.openPrepared(plan, QStringLiteral("new"), newTab));
    };
    const auto loaded = [&packs](TabSession *tab, const QString &path) {
        return tab != nullptr && WaitFor([&] { return tab->viewer()->isMapLoaded(packs, path); }, 30000);
    };
    const QString note = QStringLiteral("did not find these blocks of the map");
    TabSession *const first = open(lacking, false);
    Check(loaded(first, lacking) && first->viewer()->mapNote().contains(note), "the race view names the missing block");
    Check(open(lacking, false) == first && !first->viewer()->isMapLoaded(packs, lacking),
          "opened again in its tab, a map with missing blocks is read again");
    Check(loaded(first, lacking), "the map is loaded again");
    TabSession *const second = open(lacking, true);
    Check(second != first && !first->viewer()->isMapLoaded(packs, lacking),
          "opened in a new tab, the map is not the first tab's copy");
    Check(loaded(second, lacking), "the new tab loads it");

    TabSession *const ordinary = open(whole, true);
    Check(loaded(ordinary, whole) && !ordinary->viewer()->mapNote().contains(note), "an ordinary map loads");
    Check(open(whole, false) == ordinary && ordinary->viewer()->isMapLoaded(packs, whole),
          "opened again, an ordinary map stays loaded");
}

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
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--close-loading")) {
        TestCloseWhileLoading(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
        return failures == 0 ? 0 : 1;
    }
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--downloaded-inputs")) {
        TestDownloadedReplayInputs(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
        return failures == 0 ? 0 : 1;
    }
    if (argc == 5 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--missing-blocks")) {
        TestMapWithMissingBlocks(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]),
                                 QString::fromLocal8Bit(argv[4]));
        Settle(50);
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
    TestMapFolderNamed(root.path());
    TestResultFileNameSavesNoTas();
    TestBaseRevisionsKept(root.path());
    TestLateResultsFolder();
    TestClosedWhileARunIsRead();
    TestCloseWaitsForBackgroundThreads();
    TestMissingRevisions(root.path());
    TestFailedTabsSave();
    TestUnfinishedTabsSaves();
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
    TestTabs(root.path());
    if (argc == 3) {
        QTemporaryDir mapRoot;
        qputenv("FOREVERTAS_AUTORESTARTS_ROOT", mapRoot.path().toUtf8());
        TestWithMap(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    }
    Settle(50);
    TestSavesFinishedBeforeTheExit();
    std::printf("%s\n", failures == 0 ? "PASS" : "FAILED");
    return failures == 0 ? 0 : 1;
}
