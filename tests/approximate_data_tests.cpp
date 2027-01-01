// What the last version with approximate search (tests/data/approximate) saved and sent, opened by this one:
// tabs, TASes' default setups, your setups, History's searches and a room's jobs load as exact, say once that
// approximate search is gone, and never fail. No game needed.
//
//   forevertas-approximate-data-tests DATA
#include "app/app_settings.h"
#include "app/file_writer.h"
#include "app/history_model.h"
#include "app/remote/remote_codec.h"
#include "app/remote/remote_worker.h"
#include "app/search_controller.h"
#include "app/search_session_store.h"
#include "app/setup_library.h"
#include "app/tab_manager.h"
#include "app/tas.h"
#include "app/tas_library.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QWebSocket>
#include <QWebSocketServer>

#include <atomic>
#include <cstdio>
#include <functional>

namespace forevervalidator::experimental::runtime_test {
// (a result needs a state; no test here reads it)
struct PhysicsSandboxRuntimeTestAccess {
    static PhysicsSandboxState NoState() { return PhysicsSandboxState(std::shared_ptr<const PhysicsSandboxState::Impl>()); }
};
}  // namespace forevervalidator::experimental::runtime_test

using namespace forevertas;
using namespace forevertas::app;

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

bool Until(const std::function<bool()> &done, int milliseconds = 5000) {
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < milliseconds) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

QJsonObject ReadObject(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) qFatal("cannot read %s", qPrintable(path));
    return QJsonDocument::fromJson(file.readAll()).object();
}

void CopyFolder(const QString &from, const QString &to) {
    QDir().mkpath(to);
    QDirIterator files(from, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        const QString copy = to + path.mid(from.size());
        QDir().mkpath(QFileInfo(copy).path());
        if (!QFile::copy(path, copy)) qFatal("cannot copy %s", qPrintable(path));
        QFile::setPermissions(copy, QFile::ReadOwner | QFile::WriteOwner);
    }
}

bool Gone(const QString &text) { return text.contains(SearchController::ApproximateGoneText()); }

bool Asks(const QVariantMap &setup) {
    for (auto it = setup.cbegin(); it != setup.cend(); ++it)
        if (it.key().contains(QStringLiteral("approximate"), Qt::CaseInsensitive)) return true;
    return false;
}

constexpr double kExactScore = 58.13123335116216;  // (52.6 on approximate physics)

SearchResult Result(double score, double timeMs, std::uint64_t iterations) {
    return {SearchWinnerSource::Baseline, {}, 0u, score, timeMs, {}, {}, {}, {}, iterations, iterations, 0u, 0u, {}, {},
            forevervalidator::experimental::runtime_test::PhysicsSandboxRuntimeTestAccess::NoState(), {}, {}};
}

const QString kMap = QStringLiteral("00112233445566778899aabbccddeeff");

void TestSavedByTheApp(const QString &data) {
    QTemporaryDir root;
    CopyFolder(data + QStringLiteral("/results"), root.path());
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
    AppSettings &settings = AppSettings::Instance();
    settings.clear();
    const QJsonObject saved = ReadObject(data + QStringLiteral("/settings.json"));
    for (auto it = saved.begin(); it != saved.end(); ++it) settings.setValue(it.key(), it.value().toString());

    QString tasId;
    {
        TasLibrary library;
        TabManager tabs(library);
        tabs.restore();
        SearchController *controller = nullptr;
        for (int index = 0; index < tabs.count(); ++index)
            if (tabs.tabAt(index)->controller()->simulationHorizonMs() == QStringLiteral("7000"))
                controller = tabs.tabAt(index)->controller();
        Check(controller != nullptr && controller->modifierPasses().size() == 1, "a tab set to approximate search opens with its settings");
        if (controller == nullptr) return;
        Check(Gone(controller->setupNote()), "the tab says that approximate search is gone");
        Check(!Asks(tabs.current()->setup()->values()), "the tab's setup keeps nothing of it");
        controller->clearSetupNote();
        Check(controller->setupNote().isEmpty(), "said once");

        // the TAS's default setup, in a new tab
        Tas *const tas = tabs.current()->tas();
        tasId = tas->id();
        const int opened = tabs.openTas(tasId, true);
        SearchController *const fresh = tabs.tabAt(opened)->controller();
        Check(fresh != controller && fresh->simulationHorizonMs() == QStringLiteral("7000") && Gone(fresh->setupNote()) &&
                      !Asks(tabs.tabAt(opened)->setup()->values()),
              "a TAS's default setup of approximate search opens as exact and says so");
        fresh->clearSetupNote();

        // one of your setups
        auto *const setups = qobject_cast<SetupLibrary *>(tabs.setups());
        QString said, refused;
        QObject::connect(setups, &SetupLibrary::used, [&](const QString &text) { said = text; });
        QObject::connect(setups, &SetupLibrary::refused, [&](const QString &text) { refused = text; });
        const QVariantList own = setups->own();
        Check(own.size() == 1 && own.first().toMap().value(QStringLiteral("name")).toString() == QStringLiteral("Fast try") &&
                      !own.first().toMap().value(QStringLiteral("parts")).toStringList().contains(QStringLiteral("physics")) &&
                      own.first().toMap().value(QStringLiteral("parts")).toStringList().contains(QStringLiteral("passes")),
              "your setup saved with approximate physics is listed, without that part");
        const QString id = own.isEmpty() ? QString() : own.first().toMap().value(QStringLiteral("id")).toString();
        setups->setDescription(id, QStringLiteral("Saved again before it was used"));
        controller->setSimulationHorizonMs(QStringLiteral("9000"));
        Check(setups->use(id, tabs.currentIndex()) && refused.isEmpty() &&
                      tabs.current()->controller()->simulationHorizonMs() == QStringLiteral("7000") && Gone(said),
              "using it sets the tab and says that approximate search is gone");
        Check(setups->use(id, tabs.currentIndex()) && !Gone(said), "said once for a setup");

        // the setup a search of History started with
        HistoryModel &model = *tabs.history();
        model.setHistoryShown(true);
        const auto read = [&] { return !model.loading() && !model.readingRows(); };
        Until([&] { return read() && !SearchSessionStore::SessionsForMap(kMap).isEmpty(); });
        const QVariantList sessions = SearchSessionStore::SessionsForMap(kMap);
        Check(sessions.size() == 1 && sessions.first().toMap().value(QStringLiteral("label")).toString().contains(
                                              QStringLiteral("Approximate")),
              "History lists the approximate search, and says that it was one");
        if (sessions.isEmpty()) return;
        const QString session = sessions.first().toMap().value(QStringLiteral("directory")).toString();
        const QVariantList rows = SearchSessionStore::Cycles(session);
        Check(rows.size() == 1 && rows.first().toMap().value(QStringLiteral("score")).toDouble() == kExactScore,
              "its result is there, with the score of exact physics");
        const QVariantMap setup = SearchSessionStore::Setup(session);
        said.clear();
        Check(!setup.isEmpty() && setups->useSearchSetup(setup, tabs.currentIndex()) && Gone(said),
              "using the setup it searched with says that approximate search is gone");
        const QString kept = setups->saveSearchSetup(setup);
        Check(!kept.isEmpty() && setups->own().size() == 2, "that setup can be kept as yours");
        tabs.flush();
        library.flush();
        FileWriter::Instance().flush();
    }
    // opened again: nothing left to say in the tabs
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    bool quiet = tabs.count() >= 2;
    for (int index = 0; index < tabs.count(); ++index) quiet = quiet && tabs.tabAt(index)->controller()->setupNote().isEmpty();
    Check(quiet, "the tabs saved by this version say nothing when they open again");
}

void TestMessages(const QString &data) {
    using namespace remote;
    const QJsonObject old = ReadObject(data + QStringLiteral("/remote-request.json"));
    Check(old.value(QStringLiteral("approximate")).toBool(), "the saved request asks for approximate search");
    const SearchRequest request = DecodeRequest(old, "/packs", "/replay");
    const QJsonObject now = EncodeRequest(request);
    Check(request.simulationHorizonMs == 7000u && request.modifiers.size() == 1u, "a request for approximate search is read");
    // (a build that still had it needs both fields)
    Check(now.value(QStringLiteral("approximate")) == QJsonValue(false) && now.value(QStringLiteral("approximateTolerance")).isDouble(),
          "requests of this version say that they are exact");
    const RemoteOutcome outcome = DecodeResult(ReadObject(data + QStringLiteral("/remote-result.json")));
    Check(outcome.bestScore == kExactScore && outcome.iterations == 60u, "a result with an approximate score beside it is read");
    Check(!EncodeResult(Result(52.5, 6380.0, 12u)).contains(QStringLiteral("approximate")), "results of this version have none");
}

// A computer of a build with approximate search has this one as its worker.
void TestWorkerIsAsked(const QString &data) {
    using namespace remote;
    QTemporaryDir packs;
    QWebSocketServer room(QStringLiteral("room"), QWebSocketServer::NonSecureMode);
    if (!room.listen(QHostAddress::LocalHost)) qFatal("no loopback room");
    std::atomic_int searches{0};
    std::atomic_bool exact{false};
    RemoteWorker worker(packs.path(), [&](const SearchRequest &request, const SearchRunControl *) {
        ++searches;
        exact = request.simulationHorizonMs == 7000u && request.backend == PhysicsBackend::MultiThreadedCpu;
        return Result(52.5, 6380.0, 12u);
    }, QJsonObject{{"machine", "newer"}, {"gpus", QJsonArray{}}, {"cpu", QJsonObject{{"name", "CPU"}, {"threads", 4}}}});
    std::vector<QJsonObject> heard;
    std::unique_ptr<QWebSocket> socket;
    QObject::connect(&room, &QWebSocketServer::newConnection, [&] {
        socket.reset(room.nextPendingConnection());
        QObject::connect(socket.get(), &QWebSocket::textMessageReceived, [&](const QString &text) {
            heard.push_back(QJsonDocument::fromJson(text.toUtf8()).object());
        });
    });
    worker.connectTo(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(room.serverPort())));
    const auto of = [&](const char *type) {
        for (const QJsonObject &message : heard)
            if (message.value("type").toString() == QLatin1String(type)) return message;
        return QJsonObject{};
    };
    Check(Until([&] { return !of("hello").isEmpty(); }), "the worker joins the room");
    if (!socket) return;
    const QByteArray offers = QJsonDocument(of("hello")).toJson();
    Check(!offers.contains("approximate"), "it does not offer approximate search");
    socket->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
            {"type", "job"}, {"job", "1"}, {"packs", QJsonObject{}}, {"replayName", "map.Replay.Gbx"},
            {"replay", QString::fromLatin1(QByteArray("replay").toBase64())},
            {"request", ReadObject(data + QStringLiteral("/remote-request.json"))},
            {"share", EncodeShare(SearchRunControl{})}, {"ordered", false}, {"claimBlocks", false},
            {"windowShare", false}}).toJson(QJsonDocument::Compact)));
    Check(Until([&] { return !of("result").isEmpty() || !of("error").isEmpty(); }) && of("error").isEmpty() &&
                  searches == 1 && exact,
          "asked for approximate search, it runs the same search on exact physics");
    if (!of("error").isEmpty()) std::printf("     %s\n", qPrintable(of("error").value("message").toString()));
    Check(DecodeResult(of("result").value("result").toObject()).bestScore == 52.5, "and answers with its result");
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("ApproximateDataTests"));
    QStandardPaths::setTestModeEnabled(true);
    const QString data = QDir(QString::fromLocal8Bit(argv[1])).absolutePath();
    try {
        TestSavedByTheApp(data);
        TestMessages(data);
        TestWorkerIsAsked(data);
    } catch (const std::exception &error) {
        std::printf("FAIL %s\n", error.what());
        ++failures;
    }
    AppSettings::Instance().clear();
    return failures == 0 ? 0 : 1;
}
