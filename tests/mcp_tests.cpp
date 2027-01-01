// The MCP bridge and relay, in process, on a socket of their own
// (FOREVERTAS_MCP_SOCKET): off by default and costing nothing; the protocol,
// tools and their argument checks; simulations, batches and cancelling one;
// never taking another window's socket, reclaiming a crashed one's; turning
// off and on with a client connected; the relay with no window, a window with
// MCP off, and one it cannot start. With PACKS REPLAY, also on a map.
#include "app/app_settings.h"
#include "app/app_preferences.h"
#include "app/mcp_bridge.h"
#include "app/mcp_protocol.h"
#include "app/mcp_relay.h"
#include "app/search_controller.h"
#include "app/script_editor.h"
#include "test_tabs.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QKeyEvent>
#include <QProcess>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <functional>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <string>

namespace {

using forevertas::app::McpBridge;
using forevertas::app::McpRelay;

void Check(bool value, const std::string &message) {
    if (!value) throw std::runtime_error(message);
}

bool WaitFor(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer clock;
    clock.start();
    while (!done()) {
        if (clock.elapsed() > timeoutMs) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return true;
}

// A client of the bridge: one request, its answer (the event loop runs while
// it waits: the bridge is on this thread).
class Client {
public:
    bool connect() {
        socket_.connectToServer(forevertas::app::McpSocketName());
        return WaitFor([this] { return socket_.state() == QLocalSocket::ConnectedState; }, 2000);
    }
    QJsonObject call(const QJsonObject &request, int timeoutMs = 20000) {
        send(request);
        const QJsonValue id = request.value(QStringLiteral("id"));
        QJsonObject answer;
        Check(WaitFor([&] {
                  while (socket_.canReadLine()) {
                      const QJsonObject message = QJsonDocument::fromJson(socket_.readLine()).object();
                      if (message.value(QStringLiteral("id")) == id) {
                          answer = message;
                          return true;
                      }
                  }
                  return false;
              }, timeoutMs),
              "no answer to " + request.value(QStringLiteral("method")).toString().toStdString());
        return answer;
    }
    void send(const QJsonObject &message) {
        socket_.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
        socket_.flush();
    }
    void sendRaw(const QByteArray &line) {
        socket_.write(line + '\n');
        socket_.flush();
    }
    QJsonObject readAny(int timeoutMs = 5000) {
        QJsonObject answer;
        WaitFor([&] {
            if (!socket_.canReadLine()) return false;
            answer = QJsonDocument::fromJson(socket_.readLine()).object();
            return true;
        }, timeoutMs);
        return answer;
    }
    QLocalSocket socket_;
};

int nextId = 1;

QJsonObject Request(const QString &method, const QJsonObject &params = {}) {
    return {{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), nextId++},
            {QStringLiteral("method"), method}, {QStringLiteral("params"), params}};
}

QJsonObject Tool(const QString &name, const QJsonObject &arguments = {}) {
    return Request(QStringLiteral("tools/call"),
                   {{QStringLiteral("name"), name}, {QStringLiteral("arguments"), arguments}});
}

// A tool's answer: its JSON payload, and whether it failed.
std::pair<QJsonObject, bool> Payload(const QJsonObject &answer) {
    const QJsonObject result = answer.value(QStringLiteral("result")).toObject();
    const QString text = result.value(QStringLiteral("content")).toArray().at(0).toObject()
                                 .value(QStringLiteral("text")).toString();
    return {QJsonDocument::fromJson(text.toUtf8()).object(), result.value(QStringLiteral("isError")).toBool()};
}

// If File > Open replaces a tab's document during a load_scenario, the first client
// must not get a successful answer describing the replacement file.
void CheckSamePathReload(const QString &packs, const QString &a, const QString &b) {
    QTemporaryDir files;
    const auto path = files.filePath(QStringLiteral("current.Replay.Gbx"));
    Check(QFile::copy(a, path), "could not stage initial local replay");
    forevertas::tests::TestTabs tabs;
    forevertas::app::AppPreferences::Instance().setPacksDirectory(packs);
    QVariantMap plan;
    bool prepared = false;
    tabs.tabs().planFileOpen(path, [&](const QVariantMap &p, const QString &) {plan=p; prepared=true;}, false);
    Check(WaitFor([&] { return prepared; }, 10000) && !plan.isEmpty() &&
          tabs.tabs().openPreparedIn(0,plan,QStringLiteral("new")) >= 0, "could not open stored TAS fixture");
    auto *viewer = tabs.tabs().current()->viewer();
    viewer->loadMap(packs, path);
    Check(WaitFor([&]{return viewer->isMapLoaded(packs,path);}, 20000), "could not load viewer baseline");
    QQmlApplicationEngine engine;
    McpBridge bridge(tabs.tabs(), &engine, true);
    Client client; Check(client.connect(), "could not connect to local test socket");
    const auto call = [&](const char *name, const QJsonObject &args) {
        const auto [v,failed] = Payload(client.call(Tool(QString::fromLatin1(name),args),60000));
        Check(!failed, std::string(name) + ": " + QJsonDocument(v).toJson().toStdString());
        return v;
    };
    const auto mapName = QStringLiteral("map_name"), blocks = QStringLiteral("block_count");
    const auto first = call("get_map_layout", {});
    Check(QFile::remove(path) && QFile::copy(b,path), "could not replace private replay copy");
    const auto response = call("load_scenario", {{QStringLiteral("path"),path}});
    const auto replacement = call("get_map_layout", {});
    Check(!response.value(mapName).toString().isEmpty() && first.value(mapName)!=response.value(mapName),
          "same path reload returned the old visible scenario");
    Check(response.value(mapName)==replacement.value(mapName) && first.value(blocks)!=replacement.value(blocks),
          "same path reload returned the old simulated layout");
    Check(viewer->loadedMapName()==response.value(mapName).toString(),
          "viewer and fresh simulation disagree about the loaded map");
}

void CheckSupersededScenario(const QString &packs, const QString &first) {
    // An absolute path with a redundant segment is valid and also exercises the
    // fallback which previously reread the switched tab.
    const QFileInfo replay(first);
    const QString requested = replay.absolutePath() + QStringLiteral("/./") + replay.fileName();
    QTemporaryDir files;
    const QString second = files.filePath(QStringLiteral("replacement.Replay.Gbx"));
    Check(QFile::copy(first, second), "cannot make the second scenario fixture");
    forevertas::tests::TestTabs tabs;
    forevertas::app::AppPreferences::Instance().setPacksDirectory(packs);
    QVariantMap plan;
    QString planError;
    bool prepared = false;
    tabs.tabs().planFileOpen(second, [&](const QVariantMap &out, const QString &error) {
        planError = error;
        plan = out;
        prepared = true;
    }, false);
    Check(WaitFor([&] { return prepared; }, 10000) && !plan.isEmpty(), "cannot prepare File > Open: " + planError.toStdString());
    QQmlApplicationEngine engine;
    McpBridge bridge(tabs.tabs(), &engine, true);
    Client client;
    Check(client.connect(), "cannot connect for overlapping load test");
    bool scheduled = false, switched = false;
    QObject::connect(&tabs.controller(), &forevertas::app::SearchController::replayPathChanged, &bridge, [&] {
        if (scheduled || tabs.controller().replayPath() != requested) return;
        scheduled = true;
        QTimer::singleShot(0, &bridge, [&] {
            switched = tabs.tabs().openPreparedIn(0, plan, QStringLiteral("new")) >= 0;
        });
    });
    const auto request = Tool(QStringLiteral("load_scenario"),
                              {{QStringLiteral("path"), requested}, {QStringLiteral("packs_directory"), packs}});
    const auto [response, error] = Payload(client.call(request, 30000));
    Check(switched && tabs.controller().replayPath() == second, "test did not replace the first scenario");
    Check(error && response.value("error").toString().contains("changed", Qt::CaseInsensitive),
          "superseded load_scenario answered for the wrong document or failed ambiguously: " +
          QJsonDocument(response).toJson(QJsonDocument::Compact).toStdString());
}

// The editor deliberately keeps a draft until blur/commit. A local client must
// see the focused tab's current draft without clicking away or sleeping.
void CheckFocusedEditorRead() {
    forevertas::tests::TestTabs tabs;
    const QString first = tabs.tabs().current()->id();
    const QString otherText = QStringLiteral("0.00 press up");
    tabs.controller().setBaseInputScript(otherText);
    tabs.tabs().newTab();
    const QString second = tabs.tabs().current()->id();
    Check(first != second, "need two distinct test tabs");
    auto &shown = tabs.controller();
    const QString initial = QStringLiteral("0.10 press up");
    const QString edited = QStringLiteral("0.20 press up");
    shown.setBaseInputScript(initial);
    QQmlApplicationEngine engine;
    engine.loadData("import QtQuick\nWindow { width: 320; height: 160; visible: true }");
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
    Check(window != nullptr, "no editor test window");
    forevertas::app::ScriptEditor editor(window->contentItem());
    editor.setObjectName(QStringLiteral("baseInputScriptTextArea"));
    editor.setSize(QSizeF(300, 130));
    editor.setText(initial);
    window->requestActivate();
    editor.forceActiveFocus();
    Check(WaitFor([&]{return editor.hasActiveFocus();}, 3000), "native Base editor did not get focus");
    editor.selectAll();
    for (const QChar c : edited) {
        QKeyEvent key(QEvent::KeyPress, 0, Qt::NoModifier, QString(c));
        QCoreApplication::sendEvent(&editor, &key);
    }
    Check(editor.text() == edited && shown.baseInputScript() == initial, "need a real, still uncommitted keyboard edit");
    McpBridge bridge(tabs.tabs(), &engine, true);
    Client client;
    Check(client.connect(), "cannot connect to focused editor test");
    const auto read = [&](const QString &id) {
        const auto [value, failed] = Payload(client.call(Tool(QStringLiteral("get_input_script"), {{QStringLiteral("tab"), id}})));
        Check(!failed, "script read failed");
        return value;
    };
    Check(read(first).value("script").toString() == otherText && shown.baseInputScript() == initial,
          "reading a background tab committed or leaked the foreground draft");
    const auto value = read(second);
    Check(value.value("script").toString() == edited && value.value("parse_error").toString().isEmpty() &&
          shown.baseInputScript() == edited && editor.hasActiveFocus(),
          "MCP did not commit and read the current editor draft while focus stayed put");
    editor.selectAll();
    editor.insert(QStringLiteral("0.30 not-an-input up"));
    const auto invalid = read(second);
    Check(invalid.value("script").toString() == editor.text() && !invalid.value("parse_error").toString().isEmpty(),
          "MCP mixed draft text with a stale parse result");
    Check(tabs.tabs().tabAt(tabs.tabs().indexOf(first))->controller()->baseInputScript() == otherText,
          "reading the foreground editor modified the other tab");
    std::cout << "focused native editor: current input, matching parse result and named-tab isolation hold\n";
}

// The relay and the window name the same socket and lock, also when the MCP
// client gave the relay an environment without some variables.
void CheckNamesWithoutEnvironment() {
    std::vector<const char *> names{"FOREVERTAS_MCP_SOCKET", "USERNAME", "USERDOMAIN", "USER", "LOGNAME"};
#if defined(Q_OS_WIN)
    names.push_back("TMP");
    names.push_back("TEMP");
#endif
    std::vector<QByteArray> values;
    for (const char *name : names) values.push_back(qgetenv(name));
    qunsetenv("FOREVERTAS_MCP_SOCKET");
    const QString socket = forevertas::app::McpSocketName();
    const QString lock = forevertas::app::McpPresenceLockPath();
    for (const char *name : names) qunsetenv(name);
    const bool same = forevertas::app::McpSocketName() == socket && forevertas::app::McpPresenceLockPath() == lock;
    for (std::size_t at = 0; at < names.size(); ++at) {
        if (!values[at].isNull()) qputenv(names[at], values[at]);
    }
    Check(same, "a relay with a short environment looks for another window");
    std::cout << "the same names with a short environment\n";
}

}  // namespace

int main(int argc, char **argv) {
    // A real, launchable process that returns before opening a window. Using
    // this same test executable keeps the timeout test meaningful on Windows,
    // where /bin/true does not exist and exercises a different error path.
    if (argc == 2 && QString::fromLatin1(argv[1]) == QStringLiteral("--exit-without-window"))
        return 0;
    qputenv("FOREVERTAS_MCP_SOCKET", QByteArrayLiteral("forevertas-mcp-tests-") +
                                             QByteArray::number(QCoreApplication::applicationPid()));
    if (argc == 2 && QString::fromLatin1(argv[1]) == QStringLiteral("--focused-editor"))
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("McpTests"));
    QStandardPaths::setTestModeEnabled(true);
    forevertas::app::AppSettings::Instance().clear();
    const bool withMap = argc == 3;
    try {
        CheckNamesWithoutEnvironment();
        // the window's tabs: the tools work on the shown one
        if (argc == 5 && QString::fromLatin1(argv[1]) == QStringLiteral("--same-path-reload")) {
            CheckSamePathReload(QString::fromLocal8Bit(argv[2]),QString::fromLocal8Bit(argv[3]),QString::fromLocal8Bit(argv[4]));
            return 0;
        }
        if (argc == 4 && QString::fromLatin1(argv[1]) == QStringLiteral("--superseded-scenario")) {
            CheckSupersededScenario(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
            return 0;
        }
        if (argc == 2 && QString::fromLatin1(argv[1]) == QStringLiteral("--focused-editor")) {
            CheckFocusedEditorRead();
            return 0;
        }
        forevertas::tests::TestTabs testTabs;
        forevertas::app::SearchController &controller = testTabs.controller();
        QQmlApplicationEngine engine;

        // Off by default: nothing listens.
        {
            McpBridge bridge(testTabs.tabs(), &engine, false);
            Check(!bridge.enabled() && !bridge.listening(), "MCP was on by default");
            Client client;
            Check(!client.connect(), "a client reached MCP while it was off");
        }
        std::cout << "off by default: nothing listens\n";

        // A socket left by a crashed window is reclaimed.
#if !defined(Q_OS_WIN)
        {
            QFile stale(QDir(QDir::tempPath()).filePath(forevertas::app::McpSocketName()));
            Check(stale.open(QIODevice::WriteOnly), "could not leave a stale socket");
            stale.close();
        }
#endif
        McpBridge bridge(testTabs.tabs(), &engine, true);
        Check(bridge.listening(), "MCP did not listen once on (a stale socket in the way?)");
        Client client;
        Check(client.connect(), "a client could not connect");

        // Whether a window is open: by its lock, and by what runs under the number in it.
#if defined(Q_OS_LINUX)
        {
            QTemporaryDir locks;
            const QByteArray before = qgetenv("TMPDIR");
            qputenv("TMPDIR", locks.path().toUtf8());
            QProcess other;
            other.start(QStringLiteral("sleep"), {QStringLiteral("30")});
            Check(other.waitForStarted(5000), "the fixture's process did not start");
            // (the program is running once /proc says so)
            const QString exe = QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(other.processId()));
            const auto lock = [&](const QString &program) {
                QFile file(forevertas::app::McpPresenceLockPath());
                Check(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "could not write a lock");
                file.write(QStringLiteral("%1\n%2\n%3\n").arg(other.processId()).arg(program, QSysInfo::machineHostName()).toUtf8());
            };
            lock(QFileInfo(exe).fileName());
            Check(forevertas::app::McpAppRunning(), "an open window was not seen");
            lock(QStringLiteral("forevertas-that-crashed"));
            Check(!forevertas::app::McpAppRunning(), "another program with a closed window's number passed for it");
            other.kill();
            other.waitForFinished(5000);
            if (before.isNull()) qunsetenv("TMPDIR");
            else qputenv("TMPDIR", before);
        }
#endif

        // The protocol.
        const QJsonObject initialize = client.call(Request(QStringLiteral("initialize"),
                                                           {{QStringLiteral("protocolVersion"), QStringLiteral("2025-06-18")}}));
        Check(initialize.value(QStringLiteral("result")).toObject().value(QStringLiteral("protocolVersion")).toString() ==
                      QStringLiteral("2025-06-18"),
              "initialize did not agree on the protocol version");
        const QJsonArray tools =
                client.call(Request(QStringLiteral("tools/list"))).value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray();
        Check(tools.size() == 20, "tools/list has " + std::to_string(tools.size()) + " tools");
        {
            // The action surface, the same document as --export-capabilities (docs/VOICE_MODULES.md).
            const QJsonObject surface = client.call(Request(QStringLiteral("tools/call"),
                    {{QStringLiteral("name"), QStringLiteral("list_capabilities")},
                     {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("prefix"), QStringLiteral("search.")}}}}));
            const QString text = surface.value(QStringLiteral("result")).toObject().value(QStringLiteral("content")).toArray()
                                         .at(0).toObject().value(QStringLiteral("text")).toString();
            const QJsonObject doc = QJsonDocument::fromJson(text.toUtf8()).object();
            Check(doc.value(QStringLiteral("schema")).toString() == QStringLiteral("forevertas.capabilities/1"),
                  "list_capabilities did not return the capabilities document");
            bool onlySearch = !doc.value(QStringLiteral("capabilities")).toArray().isEmpty();
            for (const auto &c : doc.value(QStringLiteral("capabilities")).toArray())
                onlySearch = onlySearch && c.toObject().value(QStringLiteral("name")).toString().startsWith(QStringLiteral("search."));
            Check(onlySearch, "list_capabilities prefix did not filter");
        }
        client.sendRaw("{this is not json");
        Check(client.readAny().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32700,
              "a malformed line got no parse error");
        Check(client.call(Request(QStringLiteral("no/such/method"))).value(QStringLiteral("error")).toObject()
                              .value(QStringLiteral("code")).toInt() == -32601,
              "an unknown method got no error");
        {
            QJsonObject bad = Request(QStringLiteral("tools/call"),
                                      {{QStringLiteral("name"), QStringLiteral("get_status")},
                                       {QStringLiteral("arguments"), QStringLiteral("nope")}});
            Check(client.call(bad).value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt() == -32602,
                  "arguments that are not an object were accepted");
        }
        Check(Payload(client.call(Tool(QStringLiteral("no_such_tool")))).second, "an unknown tool did not fail");
        const auto [status, statusFailed] = Payload(client.call(Tool(QStringLiteral("get_status"))));
        Check(!statusFailed && status.contains(QStringLiteral("configuration")), "get_status failed");
        // A script that does not parse is refused and the base is kept.
        const QString base = controller.baseInputScript();
        Check(Payload(client.call(Tool(QStringLiteral("set_input_script"),
                                       {{QStringLiteral("script"), QStringLiteral("0.00 frobnicate up")}}))).second &&
                      controller.baseInputScript() == base,
              "a broken script was applied");
        Check(Payload(client.call(Tool(QStringLiteral("set_input_script"), {{QStringLiteral("script"), 42}}))).second,
              "a number was taken for a script");
        Check(Payload(client.call(Tool(QStringLiteral("simulate"), {{QStringLiteral("scripts"), QJsonArray{1, 2}}}))).second,
              "numbers were taken for scripts");
        // documentation: bundled with the app, so this test gets a clean refusal
        {
            const auto [docs, docsFailed] = Payload(client.call(Tool(QStringLiteral("get_documentation"),
                                                                     {{QStringLiteral("topic"), QStringLiteral("mcp")}})));
            Check(docsFailed ? docs.value(QStringLiteral("error")).toString().contains(QStringLiteral("bundled"))
                             : docs.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("MCP")),
                  "get_documentation gave neither the page nor a clear refusal");
        }
        // A client written for 0.5.1 may still ask for approximate physics: no error, and it is told.
        for (const bool approximate : {true, false}) {
            const auto [configured, configureFailed] = Payload(client.call(
                    Tool(QStringLiteral("configure_search"), {{QStringLiteral("approximate_physics"), approximate}})));
            Check(!configureFailed && QString::fromUtf8(QJsonDocument(configured).toJson())
                                                      .contains(QStringLiteral("Approximate search is gone")) == approximate,
                  "configure_search with approximate_physics did not say that approximate search is gone");
        }
        // tabs: listed; a tool works on the one named, an unknown one is refused
        {
            const auto [listed, listFailed] = Payload(client.call(Tool(QStringLiteral("list_tabs"))));
            const QJsonArray tabs = listed.value(QStringLiteral("tabs")).toArray();
            Check(!listFailed && tabs.size() == 1 && tabs.at(0).toObject().value(QStringLiteral("shown")).toBool(),
                  "list_tabs did not list the one tab shown");
            const QString id = tabs.at(0).toObject().value(QStringLiteral("id")).toString();
            Check(!Payload(client.call(Tool(QStringLiteral("get_status"), {{QStringLiteral("tab"), id}}))).second,
                  "a tool refused the tab named by its id");
            Check(Payload(client.call(Tool(QStringLiteral("get_status"), {{QStringLiteral("tab"), QStringLiteral("no such tab")}})))
                          .second,
                  "a tool took a tab that is not there");
        }
        std::cout << "protocol, tools and argument checks hold\n";

        // A second window of the same user never takes the socket.
        {
            McpBridge second(testTabs.tabs(), &engine, true);
            Check(!second.listening() && second.status().contains(QStringLiteral("Another")),
                  "a second window took the socket");
            Check(Payload(client.call(Tool(QStringLiteral("get_status")))).first.contains(QStringLiteral("version")),
                  "the first window stopped answering");
        }
        std::cout << "a second window leaves the socket to the first\n";

        if (withMap) {
            // Without input extraction the answer comes from the map the window loads: no second simulation
            // sandbox until a tool simulates, and the same fields as the simulation cache gives.
            const int cacheLoadsBefore = forevertas::app::McpSimulationCacheLoads();
            const QFileInfo replay(QString::fromLocal8Bit(argv[2]));
            const QString alternateSpelling = replay.absolutePath() + QStringLiteral("/./") + replay.fileName();
            const auto [light, lightFailed] = Payload(client.call(
                    Tool(QStringLiteral("load_scenario"),
                         {{QStringLiteral("path"), alternateSpelling},
                          {QStringLiteral("packs_directory"), QString::fromLocal8Bit(argv[1])}}),
                    60000));
            Check(!lightFailed, "load_scenario without extraction failed: " + QJsonDocument(light).toJson().toStdString());
            Check(forevertas::app::McpSimulationCacheLoads() == cacheLoadsBefore,
                  "load_scenario without extraction loaded a simulation cache");
            // The ordinary spelling of the same scenario: the same answer, still no simulation cache.
            const auto [plain, plainFailed] = Payload(client.call(
                    Tool(QStringLiteral("load_scenario"),
                         {{QStringLiteral("path"), QString::fromLocal8Bit(argv[2])},
                          {QStringLiteral("packs_directory"), QString::fromLocal8Bit(argv[1])}}),
                    60000));
            Check(!plainFailed && forevertas::app::McpSimulationCacheLoads() == cacheLoadsBefore,
                  "an ordinary load_scenario without extraction failed or loaded a simulation cache");
            const auto [loaded, loadFailed] = Payload(client.call(
                    Tool(QStringLiteral("load_scenario"),
                         {{QStringLiteral("path"), QString::fromLocal8Bit(argv[2])},
                          {QStringLiteral("packs_directory"), QString::fromLocal8Bit(argv[1])},
                          {QStringLiteral("extract_inputs"), true}}),
                    60000));
            Check(!loadFailed, "load_scenario failed: " + QJsonDocument(loaded).toJson().toStdString());
            for (const char *field : {"map_name", "checkpoints", "laps", "environment", "vehicle", "start_position",
                                      "start_yaw_degrees", "packs_directory", "scenario_path"})
                // (scenario_path echoes the request's spelling: the /./ one is the same file)
                Check((std::string_view(field) == "scenario_path"
                               ? QFileInfo(light.value(QLatin1String(field)).toString()).canonicalFilePath() ==
                                         QFileInfo(loaded.value(QLatin1String(field)).toString()).canonicalFilePath()
                               : light.value(QLatin1String(field)) == loaded.value(QLatin1String(field))) &&
                              plain.value(QLatin1String(field)) == loaded.value(QLatin1String(field)),
                      std::string("load_scenario without extraction answers another ") + field + ": " +
                              QJsonDocument(QJsonArray{light.value(QLatin1String(field)), loaded.value(QLatin1String(field))})
                                      .toJson(QJsonDocument::Compact).toStdString());
            std::cout << "load_scenario without extraction: the window's map answers, no simulation cache\n";
            // The native panel and MCP read the same search from the map,
            // even if the replay was opened into a scratch TAS, without File > Open.
            {
                auto &tabs = testTabs.tabs();
                auto &history = *tabs.history();
                const QString originalId = tabs.current()->id();
                history.setHistoryShown(true);
                Check(WaitFor([&] { return !history.mapKey().isEmpty() &&
                                           history.mapKey() == controller.tas()->mapKey(); }, 15000),
                      "native History did not follow the identified map in the fresh MCP tab");
                controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
                const auto [started, startFailed] = Payload(client.call(Tool(QStringLiteral("start_search"))));
                Check(!startFailed && started.value(QStringLiteral("started")).toBool() &&
                              WaitFor([&] { return controller.attemptCount() > 0 && !controller.bestInputsText().isEmpty(); }, 20000),
                      // (History keeps a search from its first result on: one stopped before it leaves nothing on disk)
                      "fresh replay search found no result");
                const auto [stopped, stopFailed] = Payload(client.call(Tool(QStringLiteral("stop_search")), 30000));
                Check(!stopFailed && stopped.value(QStringLiteral("stopped")).toBool(), "search did not stop");
                const auto [sessions, historyFailed] = Payload(client.call(Tool(QStringLiteral("get_search_history"))));
                const QString saved = sessions.value(QStringLiteral("selected_session")).toString();
                const auto hasSearch = [&] { return history.searches()->indexOfKey(saved) >= 0; };
                Check(!historyFailed && !saved.isEmpty() && WaitFor(hasSearch, 5000),
                      "MCP's completed search is missing in native History");
                const int blank = tabs.newTab();
                Check(history.mapKey().isEmpty() && !hasSearch(), "blank tab shows another map's History");
                tabs.setCurrentIndex(tabs.indexOf(originalId));
                Check(WaitFor(hasSearch, 5000), "returning to the replay lost its native History");
                tabs.closeTab(blank);
                history.setHistoryShown(false);
                std::cout << "fresh MCP replay and native History agree on the completed search and tab switches"
                          << std::endl;
            }
            const QJsonObject baseResult = loaded.value(QStringLiteral("base_script_result")).toObject();
            Check(baseResult.value(QStringLiteral("checkpoints_collected")).toInt() > 0,
                  "the replay's own inputs collected no checkpoint");
            const QString script = loaded.value(QStringLiteral("base_script")).toString();
            const auto [one, oneFailed] = Payload(client.call(Tool(QStringLiteral("simulate"),
                                                                   {{QStringLiteral("script"), script},
                                                                    {QStringLiteral("horizon_ms"), 5000}})));
            Check(!oneFailed && one.value(QStringLiteral("samples")).toArray().size() > 5, "simulate gave no telemetry");
            const auto [batch, batchFailed] = Payload(client.call(Tool(
                    QStringLiteral("simulate"),
                    {{QStringLiteral("scripts"), QJsonArray{script, QString(), script}},
                     {QStringLiteral("horizon_ms"), 3000},
                     {QStringLiteral("threads"), 3}})));
            const QJsonArray results = batch.value(QStringLiteral("results")).toArray();
            Check(!batchFailed && results.size() == 3 &&
                          results[0].toObject().value(QStringLiteral("end_position")) ==
                                  results[2].toObject().value(QStringLiteral("end_position")),
                  "a batch's identical scripts gave different results");
            // A cancelled request stops at the next tick.
            QJsonArray many;
            for (int index = 0; index < 256; ++index) many.append(script);
            const QJsonObject heavy = Tool(QStringLiteral("simulate"),
                                           {{QStringLiteral("scripts"), many}, {QStringLiteral("threads"), 1}});
            client.send(heavy);
            WaitFor([] { return false; }, 300);
            client.send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                         {QStringLiteral("method"), QStringLiteral("notifications/cancelled")},
                         {QStringLiteral("params"), QJsonObject{{QStringLiteral("requestId"), heavy.value(QStringLiteral("id"))}}}});
            QElapsedTimer cancelling;
            cancelling.start();
            QJsonObject cancelled;
            Check(WaitFor([&] {
                      const QJsonObject answer = client.readAny(50);
                      if (answer.value(QStringLiteral("id")) == heavy.value(QStringLiteral("id"))) cancelled = answer;
                      return !cancelled.isEmpty();
                  }, 20000),
                  "the cancelled batch never answered");
            const QJsonArray partial = Payload(cancelled).first.value(QStringLiteral("results")).toArray();
            bool anyCancelled = Payload(cancelled).second;
            for (const QJsonValue &entry : partial)
                anyCancelled |= entry.toObject().value(QStringLiteral("error")).toString() == QStringLiteral("Cancelled");
            Check(anyCancelled, "a cancelled batch ran to its end");
            std::cout << "simulate, batches and cancelling work on the map (cancelled in "
                      << cancelling.elapsed() << " ms)\n";

            // Two clients number their requests alike: each gets its own answer, and gives up only on its own.
            {
                Client other;
                Check(other.connect(), "a second client could not connect");
                const auto numbered = [&](int runs) {
                    QJsonArray scripts;
                    for (int index = 0; index < runs; ++index) scripts.append(script);
                    QJsonObject request = Tool(QStringLiteral("simulate"), {{QStringLiteral("scripts"), scripts},
                                                                            {QStringLiteral("horizon_ms"), 5000},
                                                                            {QStringLiteral("threads"), 1}});
                    request.insert(QStringLiteral("id"), 7);
                    return request;
                };
                client.send(numbered(40));
                WaitFor([] { return false; }, 50);
                other.send(numbered(2));
                WaitFor([] { return false; }, 20);
                other.send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                            {QStringLiteral("method"), QStringLiteral("notifications/cancelled")},
                            {QStringLiteral("params"), QJsonObject{{QStringLiteral("requestId"), 7}}}});
                const QJsonObject mine = client.readAny(20000), theirs = other.readAny(20000);
                Check(!mine.isEmpty() && !theirs.isEmpty(), "a request numbered as another client's was never answered");
                const auto cancelledRuns = [](const QJsonObject &answer) {
                    int count = Payload(answer).second ? 1 : 0;
                    for (const QJsonValue &entry : Payload(answer).first.value(QStringLiteral("results")).toArray())
                        count += entry.toObject().value(QStringLiteral("error")).toString() == QStringLiteral("Cancelled");
                    return count;
                };
                Check(Payload(mine).first.value(QStringLiteral("results")).toArray().size() == 40 && cancelledRuns(mine) == 0,
                      "one client's request ended with another's");
                Check(cancelledRuns(theirs) > 0, "a client's own request was not cancelled");
                std::cout << "two clients with the same request number each get their answer\n";
            }

            // load_scenario on a tab named, while the tab shown searches: the
            // named tab takes the file, the shown tab stays shown and as it was
            forevertas::app::TabManager &tabs = testTabs.tabs();
            const QString namedId = tabs.current()->id();
            const QString original = tabs.current()->controller()->replayPath();
            const int shown = tabs.duplicateTab(tabs.currentIndex());
            forevertas::app::SearchController *const searching = tabs.tabAt(shown)->controller();
            searching->setSimulationBackendId(QStringLiteral("optimized-cpu"));
            Check(searching->canStart(), "the shown tab cannot search: " + searching->validationMessage().toStdString());
            searching->startSearch();
            Check(WaitFor([&] { return searching->running(); }, 5000), "the shown tab did not search");
            QTemporaryDir copies;
            const QString copy = copies.filePath(QFileInfo(original).fileName());
            Check(QFile::copy(original, copy), "could not copy the replay");
            const auto [named, namedFailed] = Payload(client.call(
                    Tool(QStringLiteral("load_scenario"), {{QStringLiteral("path"), copy}, {QStringLiteral("tab"), namedId}}),
                    60000));
            const forevertas::app::TabSession *const namedTab = tabs.tabAt(tabs.indexOf(namedId));
            Check(!namedFailed, "load_scenario on a tab named failed: " + QJsonDocument(named).toJson().toStdString());
            Check(tabs.currentIndex() == shown && QFileInfo(searching->replayPath()) == QFileInfo(original) &&
                          namedTab != nullptr && QFileInfo(namedTab->controller()->replayPath()) == QFileInfo(copy) &&
                          QFileInfo(named.value(QStringLiteral("scenario_path")).toString()) == QFileInfo(copy),
                  "load_scenario on a tab named did not open the file in that tab (and only there)");
            searching->stopSearch();
            Check(WaitFor([&] { return !searching->running(); }, 20000), "the shown tab's search did not stop");
            std::cout << "load_scenario opens a file in the tab named, not in the one shown\n";
        }

        // The Gates target is taken with a GPU backend.
        {
            const auto [configured, configureFailed] = Payload(client.call(Tool(
                    QStringLiteral("configure_search"),
                    {{QStringLiteral("backend"), QStringLiteral("cuda")},
                     {QStringLiteral("target"), QJsonObject{{QStringLiteral("id"), QStringLiteral("gate-entry")},
                                                            {QStringLiteral("settings"),
                                                             QJsonObject{{QStringLiteral("gates"),
                                                                          QJsonArray{QJsonObject{{QStringLiteral("x"), 0},
                                                                                                 {QStringLiteral("y"), 0},
                                                                                                 {QStringLiteral("z"), 0},
                                                                                                 {QStringLiteral("dir"), 0}}}}}}}}})));
            Check(!configureFailed && !configured.value(QStringLiteral("validation_message")).toString()
                                               .contains(QStringLiteral("Gates")),
                  "the Gates target was refused on a GPU backend");
            std::cout << "the Gates target is not refused on a GPU backend\n";
            client.call(Tool(QStringLiteral("configure_search"), {{QStringLiteral("backend"), QStringLiteral("optimized-cpu")}}));
        }

        // Off with a client connected: it is disconnected and nothing listens;
        // on again, it listens.
        bridge.setEnabled(false);
        Check(WaitFor([&] { return client.socket_.state() == QLocalSocket::UnconnectedState; }, 3000) &&
                      !bridge.listening(),
              "turning MCP off left a client connected or a socket open");
        bridge.setEnabled(true);
        Client again;
        Check(bridge.listening() && again.connect(), "MCP did not come back on");
        std::cout << "off and on again with a client connected\n";

        // The relay.
        const auto relayCall = [](McpRelay::Options options, const QJsonObject &request, int timeoutMs) {
            QJsonObject answer;
            McpRelay relay(std::move(options), [&](const QByteArray &line) {
                const QJsonObject message = QJsonDocument::fromJson(line).object();
                if (message.value(QStringLiteral("id")) == request.value(QStringLiteral("id"))) answer = message;
            });
            relay.handleLine(QJsonDocument(request).toJson(QJsonDocument::Compact));
            WaitFor([&] { return !answer.isEmpty(); }, timeoutMs);
            return answer;
        };
        McpRelay::Options options;
        options.socketName = forevertas::app::McpSocketName();
        options.appRunning = [] { return true; };
        // tools/list without a window at all
        Check(relayCall(options, Request(QStringLiteral("tools/list")), 1000).value(QStringLiteral("result")).toObject()
                              .value(QStringLiteral("tools")).toArray().size() == 20,
              "the relay did not list the tools itself");
        Check(Payload(relayCall(options, Tool(QStringLiteral("get_status")), 5000)).first.contains(QStringLiteral("version")),
              "the relay did not reach the window");
        bridge.setEnabled(false);
        options.openWindowGraceMs = 500;
        const auto [off, offFailed] = Payload(relayCall(options, Tool(QStringLiteral("get_status")), 5000));
        Check(offFailed && off.value(QStringLiteral("error")).toString().contains(QStringLiteral("MCP off")),
              "the relay did not say the open window has MCP off");
        options.appRunning = [] { return false; };
        options.appProgram = {};
        Check(Payload(relayCall(options, Tool(QStringLiteral("get_status")), 3000)).first.value(QStringLiteral("error"))
                      .toString().contains(QStringLiteral("not open")),
              "the relay did not say ForeverTAS is not open");
        // A missing executable should fail immediately, rather than report a
        // timeout. This also distinguishes the two errors in regression output.
        options.appProgram = QDir(QCoreApplication::applicationDirPath()).filePath(
                QStringLiteral("forevertas-mcp-intentionally-absent-fixture"));
        Check(!QFileInfo::exists(options.appProgram), "missing-binary fixture unexpectedly exists");
        Check(Payload(relayCall(options, Tool(QStringLiteral("get_status")), 3000)).first.value(QStringLiteral("error"))
                      .toString().contains(QStringLiteral("Could not start")),
              "the relay did not distinguish a missing executable from a window timeout");
        options.updating = [] { return true; };
        Check(Payload(relayCall(options, Tool(QStringLiteral("get_status")), 3000)).first.value(QStringLiteral("error"))
                      .toString().contains(QStringLiteral("being updated")),
              "the relay started a window while ForeverTAS was being updated");
        options.updating = [] { return false; };
        options.appProgram = QCoreApplication::applicationFilePath();
        options.appArguments = QStringList{QStringLiteral("--exit-without-window")};
        options.launchTimeoutMs = 1500;
        Check(Payload(relayCall(options, Tool(QStringLiteral("get_status")), 6000)).first.value(QStringLiteral("error"))
                      .toString().contains(QStringLiteral("did not open")),
              "the relay did not give up on a window that never opened");
        std::cout << "the relay: answers itself, reaches the window, says when MCP is off or nothing opens\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        forevertas::app::AppSettings::Instance().clear();
        return 1;
    }
    forevertas::app::AppSettings::Instance().clear();
    return 0;
}
