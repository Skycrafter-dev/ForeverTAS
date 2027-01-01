// Remote searching when the other side is wrong, silent or gone (docs/REMOTE.md): a relay made here (no node, no
// internet), machines and windows that send what makes no sense, connections that end at the wrong moment.
//
//   forevertas-remote-fault-tests silent | room | lender | session
//   forevertas-remote-fault-tests machine | group | ordered | link | lives | pool | stop PACKS REPLAY
//
// silent: a relay that no longer answers is given up, one that never did is not. room: closed while it opens.
// lender: the lending process ends with the window, and says why it cannot start. session: TAS together (rows asked
// for, lending over a lost connection, large bests, what others look at). machine: a lent machine's messages and its
// desk. group: a window's search on a group. ordered: one the group's machines share attempt by attempt. link: TAS
// together's window side (a session's large map, closing while others' cars are simulated). lives: bests a lent machine shows. pool: a machine that drops out.
// stop: a machine that no longer answers when the search is stopped.
#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/background_threads.h"
#include "app/remote/peer_text.h"
#include "app/remote/remote_codec.h"
#include "app/remote/remote_groups.h"
#include "app/remote/remote_hub.h"
#include "app/remote/remote_search.h"
#include "app/remote/remote_worker.h"
#include "app/remote/together_session.h"
#include "app/tab_manager.h"
#include "app/tas_library.h"
#include "app/together_link.h"
#include "diagnostics/diagnostics_log.h"
#include "remote_parity_fixtures.h"
#include "searches/algorithm_registry.h"
#include "share/share_code.h"
#include "share/share_run.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QWebSocket>
#include <QWebSocketServer>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using namespace forevertas;
using namespace forevertas::app::remote;

int failures = 0;

void Expect(const std::string &what, bool ok) {
    std::cout << (ok ? "ok   " : "FAIL ") << what << std::endl;
    if (!ok) ++failures;
}

// (what is waited for comes as soon as it can; the time only ends a wait for what never comes: under load a map
// alone may take half a minute to load)
bool WaitFor(const std::function<bool()> &done, int milliseconds = 120000) {
    QElapsedTimer clock;
    clock.start();
    while (!done()) {
        if (clock.elapsed() > milliseconds) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return true;
}

void Process(int milliseconds) {
    WaitFor([] { return false; }, milliseconds);
}

QJsonObject Json(const QString &text) {
    return QJsonDocument::fromJson(text.toUtf8()).object();
}

QString Text(const QJsonObject &object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

// The relay's place, played by the test: rooms are made when `answerRooms` lets it, every WebSocket is taken.
class FakeRelay {
public:
    struct Side {
        QWebSocket *socket = nullptr;
        QString path;
        QStringList received;
    };

    FakeRelay() : web_(QStringLiteral("relay"), QWebSocketServer::NonSecureMode) {
        QObject::connect(&server_, &QTcpServer::newConnection, &server_, [this] {
            while (QTcpSocket *const socket = server_.nextPendingConnection()) take(socket);
        });
        QObject::connect(&web_, &QWebSocketServer::newConnection, &web_, [this] {
            while (QWebSocket *const socket = web_.nextPendingConnection()) {
                auto side = std::make_shared<Side>();
                side->socket = socket;
                side->path = socket->requestUrl().toString(QUrl::RemoveScheme | QUrl::RemoveAuthority);
                sides.push_back(side);
                QObject::connect(socket, &QWebSocket::textMessageReceived, socket, [this, side](const QString &text) {
                    if (text == QLatin1String("ping")) {
                        ++pings;
                        if (answerPings) side->socket->sendTextMessage(QStringLiteral("pong"));
                        return;
                    }
                    side->received << text;
                });
                if (greet) greet(*side);
            }
        });
        server_.listen(QHostAddress::LocalHost, 0);
        qputenv("FOREVERTAS_RELAY", url().toUtf8());
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1").arg(server_.serverPort()); }
    QUrl socketUrl(const QString &path) const {
        return QUrl(QStringLiteral("ws://127.0.0.1:%1%2").arg(server_.serverPort()).arg(path));
    }
    Side &last() { return *sides.back(); }
    void answerRoom() {
        if (asking_) {
            asking_->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 38\r\n"
                           "Connection: close\r\n\r\n{\"code\":\"ABCD2345\",\"secret\":\"s123456\"}");
            asking_->flush();
        }
        asking_ = nullptr;
    }
    static int count(const Side &side, const QString &type) {
        int found = 0;
        for (const QString &text : side.received) found += Json(text).value("type").toString() == type;
        return found;
    }

    std::vector<std::shared_ptr<Side>> sides;
    std::function<void(Side &)> greet;
    std::atomic<bool> answerPings{true};
    int pings = 0, roomsAsked = 0;
    bool answerRooms = true;

private:
    void take(QTcpSocket *socket) {
        const auto look = [this, socket] {
            const QByteArray start = socket->peek(8);
            if (start.size() < 4) return;
            QObject::disconnect(socket, &QTcpSocket::readyRead, &server_, nullptr);
            if (start.startsWith("GET ")) {
                web_.handleConnection(socket);
                emit socket->readyRead();
                return;
            }
            ++roomsAsked;
            asking_ = socket;
            if (answerRooms) answerRoom();
        };
        QObject::connect(socket, &QTcpSocket::readyRead, &server_, look);
        look();
    }
    QTcpServer server_;
    QWebSocketServer web_;
    QPointer<QTcpSocket> asking_;
};

QJsonObject Lends() {
    return QJsonObject{{"cpu", QJsonObject{{"name", "fixture"}, {"threads", 1}}}};
}

// ---- silent ----

void Silent() {
    qputenv("FOREVERTAS_RELAY_PING_MS", "100");
    FakeRelay relay;
    RemoteWorker worker(QString(), {}, Lends());
    worker.setGroup(true);
    bool finished = false;
    QObject::connect(&worker, &RemoteWorker::finished, [&] { finished = true; });
    worker.connectTo(relay.socketUrl(QStringLiteral("/groups/ABCD2345/worker")));
    Expect("a lent machine connects", WaitFor([&] { return !relay.sides.empty() && !relay.last().received.isEmpty(); }));
    RemoteHub hub;
    int opened = 0, closed = 0;
    QObject::connect(&hub, &RemoteHub::groupChanged, [&](bool open) { ++(open ? opened : closed); });
    hub.openGroup(relay.socketUrl(QStringLiteral("/groups/ABCD2345/client")));
    Expect("a window connects to the group", WaitFor([&] { return hub.groupOpen(); }));
    Process(700);
    Expect("a relay that answers is kept", !finished && hub.groupOpen() && relay.pings >= 6);
    relay.answerPings = false;
    Expect("a silent relay is given up by the machine", WaitFor([&] { return finished; }, 3000));
    Expect("a silent relay is given up by the window", WaitFor([&] { return !hub.groupOpen(); }, 3000));
    Expect("the window is told once", opened == 1 && closed == 1);

    // a room on an older relay, which never answers a ping
    RemoteHub room;
    room.openRoom();
    Expect("a room opens", WaitFor([&] { return !room.roomCode().isEmpty(); }));
    Process(700);
    Expect("a relay that never answered a ping is not given up", room.roomCode() == QLatin1String("ABCD2345"));
    relay.answerPings = true;
    Process(300);
    relay.answerPings = false;
    Expect("a room whose relay fell silent closes", WaitFor([&] { return room.roomCode().isEmpty(); }, 3000));
}

// ---- room ----

void Room() {
    FakeRelay relay;
    RemoteHub hub;
    QStringList told;
    QObject::connect(&hub, &RemoteHub::roomChanged, [&](const QString &code) { told << (code.isEmpty() ? "closed" : code); });
    QObject::connect(&hub, &RemoteHub::roomFailed, [&](const QString &) { told << "failed"; });
    // closed before the relay has made it
    relay.answerRooms = false;
    hub.openRoom();
    Expect("a room is asked for", WaitFor([&] { return relay.roomsAsked == 1; }));
    hub.closeRoom();
    Expect("closing a room asked for ends it at once", !hub.roomActive());
    relay.answerRoom();
    Process(400);
    Expect("a room answered too late is not opened", relay.sides.empty() && told.isEmpty());
    // closed while it connects
    relay.answerRooms = true;
    hub.openRoom();
    WaitFor([&] { return hub.roomActive() && relay.roomsAsked == 2; });
    WaitFor([&] { return !relay.sides.empty(); });
    hub.closeRoom();
    Process(300);
    Expect("closing a room that connects leaves none", !hub.roomActive() && hub.roomCode().isEmpty());
    told.clear();
    // closed and opened again at once
    hub.openRoom();
    Expect("a room opens", WaitFor([&] { return !hub.roomCode().isEmpty(); }));
    hub.closeRoom();
    Expect("closing an open room is told once, at once", told == QStringList({"ABCD2345", "closed"}));
    hub.openRoom();
    Expect("another opens right after", WaitFor([&] { return !hub.roomCode().isEmpty(); }));
    Process(300);
    Expect("the old connection's end does not close the new room",
           !hub.roomCode().isEmpty() && told == QStringList({"ABCD2345", "closed", "ABCD2345"}));

    // the window: a room turned off and on again
    RemoteSearch window;
    relay.answerRooms = false;
    const int before = relay.roomsAsked;
    window.setOpen(true);
    WaitFor([&] { return relay.roomsAsked == before + 1; });
    window.setOpen(false);
    relay.answerRoom();
    Process(400);
    Expect("a room turned off while it opens stays off", !window.open() && window.code().isEmpty());
    relay.answerRooms = true;
    window.setOpen(true);
    Expect("it opens again", WaitFor([&] { return !window.code().isEmpty(); }) && window.open());
    window.setSessionRoomOpen(true);
    Expect("the room for lenders opens", WaitFor([&] { return !window.sessionRoomCode().isEmpty(); }));
    // (whoever lends chose their computer's name)
    const auto fromLender = [&](const QJsonObject &message) { relay.last().socket->sendTextMessage(Text(message)); };
    fromLender({{"event", "joined"}, {"worker", "m1"}});
    fromLender({{"from", "m1"}, {"message", QJsonObject{{"type", "hello"}, {"version", QCoreApplication::applicationVersion()},
                                                        {"machine", "<img src=\"http://x/y.png\">Ann's"},
                                                        {"cpu", QJsonObject{{"threads", 2}}}}}});
    window.setSessionMapKey(QStringLiteral("map"));
    Expect("a lent computer is a device", WaitFor([&] { return window.devices(QStringLiteral("map")).size() == 1; }));
    const QString named = window.deviceMachineName(RemoteSearch::SessionDevice(QStringLiteral("m1")));
    Expect("its name is shown as text", named.endsWith(QLatin1String("Ann's")) && !named.contains(QLatin1Char('<')));
    const int asked = relay.roomsAsked;
    window.setSessionRoomOpen(false);
    window.setSessionRoomOpen(true);
    Expect("closed and opened again, it is a new one",
           WaitFor([&] { return relay.roomsAsked == asked + 1 && !window.sessionRoomCode().isEmpty(); }) &&
                   window.sessionRoomOpen());
    window.setSessionRoomOpen(false);
    window.setOpen(false);
}

// ---- lender ----

#if defined(Q_OS_LINUX)
bool Runs(const QString &pid) {
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly)) return false;
    const QByteArray line = stat.readAll();
    const qsizetype state = line.lastIndexOf(')') + 2;
    return line.size() > state && line[state] != 'Z';
}

// (this program again: starts a process that would run for a minute, says which, and ends without a word)
int EndSuddenly() {
    auto *const process = new QProcess;
    EndWithThisProcess(process);
    process->start(QStringLiteral("sleep"), {QStringLiteral("60")});
    if (!process->waitForStarted(5000)) return 1;
    std::cout << process->processId() << std::endl;
    std::_Exit(0);
}
#endif

void Lender() {
#if defined(Q_OS_LINUX)
    QProcess window;
    window.start(QCoreApplication::applicationFilePath(), {QStringLiteral("end-suddenly")});
    window.waitForFinished(10000);
    const QString pid = QString::fromLatin1(window.readAllStandardOutput()).trimmed();
    Expect("the window started a lending process", !pid.isEmpty());
    Expect("it ends with a window that ends without a word", WaitFor([&] { return !Runs(pid); }, 3000));
#endif
    FakeRelay relay;
    QTemporaryDir packs;
    RemoteSearch remote;
    remote.setLendGpu(false);
    remote.setLendCpuThreads(1);
    remote.setPacksDirectory(packs.path());
    remote.setLenderApp(packs.filePath(QStringLiteral("nothing-here/ForeverTAS")));
    remote.setRoomLending({QStringLiteral("ABCD2345")});
    Expect("lending that cannot start says so", WaitFor([&] { return !remote.lenderProblem().isEmpty(); }));
    std::cout << "     (" << remote.lenderProblem().toStdString() << ")\n";
    Expect("and nothing is shown as lending", !remote.lenderRunning());
    remote.endLending();
    remote.setRoomLending({QStringLiteral("ABCD2346")});
    Process(200);
    Expect("nothing is lent once the window closes", !remote.lenderRunning());
}

// ---- session ----

QString Invite() {
    QString invite = QStringLiteral("ABCD2345EFGH6789JKMN234");
    invite += TogetherSession::InviteCheck(invite);
    return invite.left(8) + QLatin1Char('-') + invite.mid(8);
}

// A window (p1) in a session with Ann (p2), played by the test.
struct Joined {
    explicit Joined(FakeRelay &relay, RemoteSearch *remote = nullptr) : relay(relay) {
        relay.greet = [this](FakeRelay::Side &side) { welcome(side); };
        session.setMember({QStringLiteral("0123456789abcdef"), QStringLiteral("0123456789abcdef0123"), QStringLiteral("Bob")});
        if (remote != nullptr) session.setRemoteSearch(remote);
        QObject::connect(&session, &TogetherSession::inputsReceived,
                         [this](const QString &person, const QString &row, const QString &inputs, qint64, const QString &error) {
                             answers << person + '/' + row + ':' + (error.isEmpty() ? inputs : QStringLiteral("!") + error);
                         });
        QObject::connect(&session, &TogetherSession::shownTasChanged, [this](const QString &person) { looked << person; });
        session.join(Invite());
        WaitFor([this] { return connected(); });
    }
    ~Joined() { relay.greet = {}; }
    void welcome(FakeRelay::Side &side) {
        side.socket->sendTextMessage(Text({{"event", "welcome"}, {"you", "p1"}, {"host", false},
                                           {"session", QJsonObject{{"name", "<b>Night</b>"}, {"runCode", "x"},
                                                                   {"map", QJsonObject{{"uid", "u"}, {"name", "A"}}}}},
                                           {"people", QJsonArray{QJsonObject{{"id", "p2"}, {"name", "Ann"}, {"host", true}}}}}));
    }
    bool connected() const { return session.status() == TogetherSession::Status::Connected; }
    void tell(const QJsonObject &message) { relay.last().socket->sendTextMessage(Text(message)); }
    void fromAnn(QJsonObject message) {
        message.insert("from", "p2");
        tell(message);
    }
    void drop() {
        const std::size_t before = relay.sides.size();
        relay.last().socket->abort();
        WaitFor([&] { return relay.sides.size() > before && connected(); });
    }
    QList<QJsonObject> sent(const QString &type) const {
        QList<QJsonObject> found;
        for (const QString &text : relay.last().received)
            if (Json(text).value("type").toString() == type) found << Json(text);
        return found;
    }
    QVariantMap ann() { return static_cast<TogetherListModel *>(session.people())->row(QStringLiteral("p2")); }
    FakeRelay &relay;
    TogetherSession session;
    QStringList answers, looked;
};

void Session() {
    // rows asked for and never answered
    {
        FakeRelay relay;
        Joined bob(relay);
        Expect("a session is joined", bob.connected());
        Expect("a name with markup is shown as text",
               !bob.session.name().contains(QLatin1Char('<')) &&
                       PeerText(QStringLiteral("<img src=\"http://x/y\">")).indexOf(QLatin1Char('<')) < 0 &&
                       PeerText(QStringLiteral("a\u202eb\nc"), 2) == QLatin1String("ab"));
        bob.session.askInputs(QStringLiteral("p2"), QStringLiteral("row1"));
        Expect("a row is asked for", WaitFor([&] { return bob.sent("ask").size() == 1; }));
        bob.drop();
        Expect("a row asked before the connection dropped fails", bob.answers.size() == 1 && bob.answers[0].startsWith("p2/row1:!"));
        bob.session.askInputs(QStringLiteral("p2"), QStringLiteral("row1"));
        Expect("and can be asked for again", WaitFor([&] { return bob.sent("ask").size() == 1; }));
        bob.tell({{"event", "away"}, {"person", QJsonObject{{"id", "p2"}}}});
        Expect("it fails when its owner goes away", WaitFor([&] { return bob.answers.size() == 2; }));
        bob.tell({{"event", "joined"}, {"person", QJsonObject{{"id", "p2"}, {"name", "Ann"}}}, {"back", true}});
        bob.session.askInputs(QStringLiteral("p2"), QStringLiteral("row1"));
        Expect("it fails when no answer comes", WaitFor([&] { return bob.answers.size() == 3; }, 17000));
        bob.session.askInputs(QStringLiteral("p2"), QStringLiteral("row2"));
        bob.fromAnn({{"type", "inputs"}, {"row", "row2"}, {"inputs", TogetherSession::PackInputs(QStringLiteral("0 press up"))}});
        Expect("an answer still arrives", WaitFor([&] { return bob.answers.size() == 4; }) &&
                                                  bob.answers[3] == QLatin1String("p2/row2:0 press up"));

        // what Ann looks at
        bob.fromAnn({{"type", "state"}, {"tases", QJsonArray{QJsonObject{{"id", "t1"}, {"name", "one"}},
                                                             QJsonObject{{"id", "t2"}, {"name", "two"}}}}});
        WaitFor([&] { return !bob.looked.isEmpty(); });
        bob.looked.clear();
        bob.fromAnn({{"type", "update"}, {"position", QJsonObject{{"tas", "t2"}, {"time", 10}}}});
        Expect("looking at another TAS is told", WaitFor([&] { return bob.looked.size() == 1; }));
        bob.fromAnn({{"type", "update"}, {"position", QJsonObject{{"tas", "t2"}, {"time", 20}}}});
        Process(100);
        Expect("moving on the same TAS is not", bob.looked.size() == 1);
        bob.fromAnn({{"type", "update"}, {"tases", QJsonArray{QJsonObject{{"id", "t1"}, {"name", "one"}}}}});
        Expect("a TAS that goes is told", WaitFor([&] { return bob.looked.size() == 2; }));
    }
    // lending over lost connections, and when the session ends
    {
        FakeRelay relay;
        RemoteSearch remote;
        Joined bob(relay, &remote);
        bob.session.lendTo(QStringLiteral("p2"), true);
        Expect("lending is told", WaitFor([&] { return bob.sent("lend").size() == 1; }));
        // Ann's connection drops, Bob stops lending meanwhile, Ann is back
        bob.tell({{"event", "away"}, {"person", QJsonObject{{"id", "p2"}}}});
        WaitFor([&] { return bob.ann().value("away").toBool(); });
        bob.session.lendTo(QStringLiteral("p2"), false);
        Process(100);
        bob.tell({{"event", "joined"}, {"person", QJsonObject{{"id", "p2"}, {"name", "Ann"}}}, {"back", true}});
        Expect("whoever comes back learns that the lending stopped",
               WaitFor([&] { return bob.sent("lend").size() == 2 && !bob.sent("lend").last().value("on").toBool(true); }));
        // the same with Bob's own connection down
        bob.session.lendTo(QStringLiteral("p2"), true);
        WaitFor([&] { return bob.sent("lend").size() == 3; });
        const std::size_t before = relay.sides.size();
        relay.last().socket->abort();
        WaitFor([&] { return !bob.connected(); });
        bob.session.lendTo(QStringLiteral("p2"), false);
        WaitFor([&] { return relay.sides.size() > before && bob.connected(); });
        Expect("they learn it too when the lender was the one away",
               WaitFor([&] { return bob.sent("lend").size() == 1 && !bob.sent("lend").last().value("on").toBool(true); }));

        bob.fromAnn({{"type", "lend"}, {"on", true}});
        Expect("a room opens for whoever lends", WaitFor([&] { return remote.sessionRoomOpen(); }));
        bob.session.lendTo(QStringLiteral("p2"), true);
        bob.session.askInputs(QStringLiteral("p2"), QStringLiteral("row9"));
        for (const auto &side : relay.sides)
            if (side->path.startsWith(QLatin1String("/together/")) && side->socket->isValid())
                side->socket->sendTextMessage(Text({{"event", "closed"}, {"reason", "host"}}));
        Expect("the session ends", WaitFor([&] { return bob.session.status() == TogetherSession::Status::Ended; }));
        Expect("lending ends with it, both ways", !bob.session.lendingTo(QStringLiteral("p2")) &&
                                                          bob.session.lendRooms().empty() && !remote.sessionRoomOpen());
        Expect("so do the rows asked for", bob.answers.size() == 1 && bob.answers[0].startsWith("p2/row9:!"));
    }
    // several bests, together larger than one message may be
    {
        FakeRelay relay;
        Joined bob(relay);
        std::vector<TogetherTas> tases;
        QRandomGenerator random(7);
        for (int index = 0; index < 6; ++index) {
            TogetherTas tas;
            tas.id = QStringLiteral("t%1").arg(index);
            tas.name = tas.id;
            tas.result = QStringLiteral("1.%1").arg(index);
            while (tas.inputs.size() < 210 * 1024)
                tas.inputs += QString::number(random.generate64(), 36) + QLatin1Char('\n');
            tases.push_back(tas);
        }
        bob.session.setTases(tases);
        std::map<QString, qsizetype> arrived;
        qsizetype largest = 0;
        const auto read = [&] {
            arrived.clear();
            for (const QString &text : relay.last().received) {
                if (Json(text).value("type").toString() != QLatin1String("update")) continue;
                largest = std::max(largest, text.toUtf8().size());
                for (const QJsonValue &best : Json(text).value("bests").toArray())
                    arrived[best.toObject().value("tas").toString()] =
                            TogetherSession::UnpackInputs(best.toObject().value("inputs").toString()).size();
            }
            return arrived.size() == tases.size();
        };
        Expect("every large best is sent", WaitFor(read, 12000));
        bool whole = arrived.size() == tases.size();
        for (const TogetherTas &tas : tases) whole = whole && arrived[tas.id] == tas.inputs.size();
        Expect("with its inputs", whole);
        Expect("in messages the relay takes (" + std::to_string(largest) + " bytes at most)", largest <= 512 * 1024);
    }
}

// ---- searches ----

SearchRequest Request(const char *packs, const char *replay) {
    SearchRequest request{packs, replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.parallelSampleCount = 1u;
    OptionConfiguration velocity{kVelocityEvaluationId, FindEvaluationTarget(kVelocityEvaluationId)->defaultSettings};
    velocity.settings["minTimeMs"] = velocity.settings["maxTimeMs"] = "1000";
    request.evaluationTarget = velocity;
    request.modifiers.clear();
    for (const char *id : {kInputDeletionModifierId, kSmoothSteeringModifierId}) {
        OptionConfiguration modifier{id, FindModifier(id)->defaultSettings};
        modifier.settings["minTimeMs"] = "10";
        modifier.settings["maxTimeMs"] = "990";
        request.modifiers.push_back(modifier);
    }
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    request.simulationHorizonMs = 5000u;
    return request;
}

QJsonObject Job(const SearchRequest &request) {
    QFile replay(QString::fromStdString(request.replayPath));
    static_cast<void>(replay.open(QIODevice::ReadOnly));
    return QJsonObject{{"request", EncodeRequest(request)}, {"replayName", "map.Replay.Gbx"},
                       {"replay", QString::fromLatin1(replay.readAll().toBase64())}, {"packs", QJsonObject()}};
}

SearchLiveUpdate LiveOf(const SearchResult &result) {
    SearchLiveUpdate live;
    live.bestInputs = result.bestInputs;
    live.bestScore = result.bestScore;
    live.bestEvaluationTimeMs = result.bestEvaluationTimeMs;
    live.objectiveScores = result.objectiveScores;
    live.metricValues = result.metricValues;
    live.winnerSource = SearchWinnerSource::Mutation;
    live.winningIterationIndex = result.winningIterationIndex.value_or(3u);
    return live;
}

SearchResult Baseline(SearchRequest request) {
    request.remoteDevice.clear();
    std::optional<SearchResult> result = EvaluateBaseline(request, nullptr);
    if (!result) throw std::runtime_error("the fixture's baseline is not judged");
    result->iterations = 1u;
    return std::move(*result);
}

// A real improvement of the baseline, found here.
SearchResult Better(const SearchRequest &request) {
    SearchRunControl control;
    control.iterationLimit = 400u;
    return RunSearch(request, &control);
}

void Machine(const char *packs, const char *replay) {
    QTemporaryDir temporary;
    qputenv("TMPDIR", temporary.path().toUtf8());
    const SearchRequest request = Request(packs, replay);
    FakeRelay relay;
    std::atomic<int> runs{0}, running{0};
    const RemoteWorker::SearchRunner runner = [&](const SearchRequest &, const SearchRunControl *control) -> SearchResult {
        ++runs;
        ++running;
        while (!control->cancellationRequested() && !(control->stopRequested && control->stopRequested()))
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        --running;
        throw SearchCancelled();
    };
    // a room's machine
    {
        RemoteWorker worker(QString::fromLocal8Bit(packs), runner, Lends());
        worker.connectTo(relay.socketUrl(QStringLiteral("/rooms/ABCD2345/worker")));
        WaitFor([&] { return !relay.sides.empty() && !relay.last().received.isEmpty(); });
        const auto tell = [&](const QJsonObject &message) { relay.last().socket->sendTextMessage(Text(message)); };
        QJsonObject job = Job(request);
        job.insert("type", "job");
        job.insert("claimBlocks", true);
        job.insert("share", EncodeShare(SearchRunControl{}));
        tell(job);   // (no id)
        job.insert("job", "one");
        tell(job);
        Expect("a job runs", WaitFor([&] { return runs == 1; }));
        if (runs != 1) std::cout << relay.last().received.join(QLatin1Char('\n')).toStdString() << '\n';
        tell(job);   // (the same id again)
        tell({{"type", "claimed"}, {"job", "one"}, {"count", -5}, {"first", "1"}});
        tell({{"type", "claimed"}, {"job", "one"}, {"count", 1e300}, {"first", "1"}});
        tell({{"type", "baseline"}, {"job", "one"}, {"inputs", QJsonArray{QJsonArray{1, 2}, "x"}}});
        tell({{"type", "baseline"}, {"job", "one"}, {"inputs", QJsonArray{QJsonArray{0, 99, 0, 0, 0}}}});
        relay.last().socket->sendTextMessage(QStringLiteral("[1,2"));
        Process(500);
        Expect("a second job under its id and one without an id do not run", runs == 1 && running == 1);
        Expect("and do not end the one that runs", FakeRelay::count(relay.last(), QStringLiteral("error")) == 0);
        tell({{"type", "cancel"}, {"job", "one"}});
        Expect("it is still reached by its id",
               WaitFor([&] { return running == 0 && FakeRelay::count(relay.last(), QStringLiteral("error")) == 1; }));
    }
    // two connections of one machine, sharing it
    {
        const std::size_t before = relay.sides.size();
        MachineDesk desk;
        RemoteWorker first(QString::fromLocal8Bit(packs), runner, Lends()), second(QString::fromLocal8Bit(packs), runner, Lends());
        for (RemoteWorker *const worker : {&first, &second}) {
            worker->setGroup(true);
            worker->setDesk(&desk);
            desk.add(worker);
            const std::size_t count = relay.sides.size();
            worker->connectTo(relay.socketUrl(QStringLiteral("/groups/ABCD2345/worker")));
            WaitFor([&] { return relay.sides.size() > count && !relay.last().received.isEmpty(); });
        }
        FakeRelay::Side &a = *relay.sides[before], &b = *relay.sides[before + 1];
        // a job it cannot take leaves no folder behind
        QJsonObject broken = Job(request);
        broken.insert("request", QJsonObject{{"backend", "nothing"}});
        a.socket->sendTextMessage(Text({{"type", "job"}, {"search", "s0"}, {"slot", 0}, {"job", broken}}));
        Expect("a job that makes no sense is refused", WaitFor([&] { return FakeRelay::count(a, QStringLiteral("error")) == 1; }));
        Expect("and leaves nothing on the disk",
               QDir(temporary.path()).entryList({QStringLiteral("ForeverTAS-group-*")}, QDir::Dirs).isEmpty());
        runs = 0;
        Process(200);
        const int busy = FakeRelay::count(b, QStringLiteral("busy")), freed = FakeRelay::count(b, QStringLiteral("free"));
        a.socket->sendTextMessage(Text({{"type", "job"}, {"search", "s1"}, {"slot", 0}, {"job", Job(request)}}));
        Expect("a group's job runs", WaitFor([&] { return runs == 1; }));
        a.socket->sendTextMessage(Text({{"type", "overall"}, {"search", "s1"}, {"best", QJsonObject{{"sample", 5}}}}));
        Expect("the other connection is busy meanwhile", WaitFor([&] { return FakeRelay::count(b, QStringLiteral("busy")) == busy + 1; }));
        a.socket->abort();
        Expect("the search of a connection that dropped frees the machine",
               WaitFor([&] { return FakeRelay::count(b, QStringLiteral("free")) == freed + 1; }));
        b.socket->sendTextMessage(Text({{"type", "job"}, {"search", "s2"}, {"slot", 0}, {"job", Job(request)}}));
        Expect("the other connection's search runs", WaitFor([&] { return runs == 2 && running == 1; }));
    }
    Expect("every search ended with its connection", running == 0);
}

void Group(const char *packs, const char *replay) {
    const SearchRequest request = Request(packs, replay);
    const SearchResult baseline = Baseline(request), better = Better(request);
    FakeRelay relay;
    RemoteHub hub;
    const auto open = [&] {
        const std::size_t count = relay.sides.size();
        hub.openGroup(relay.socketUrl(QStringLiteral("/groups/ABCD2345/client")));
        return WaitFor([&] { return relay.sides.size() > count && hub.groupOpen(); });
    };
    Expect("the group opens", open());
    std::mutex lock;
    std::vector<std::uint64_t> machines;
    std::uint64_t attempts = 0;
    std::vector<double> bests;
    std::atomic<bool> stop{false}, ended{false};
    std::string failure;
    std::optional<SearchResult> result;
    QElapsedTimer clock;
    clock.start();
    std::thread search([&] {
        SearchRunControl control;
        control.stopRequested = [&] { return stop.load(); };
        control.progressChanged = [&](const SearchProgress &progress) {
            std::lock_guard<std::mutex> guard(lock);
            machines.push_back(progress.stage == SearchProgressStage::WaitingForGroupMachines ? 0u : progress.completedWork);
        };
        control.statisticsChanged = [&](const SearchStatisticsUpdate &statistics) {
            std::lock_guard<std::mutex> guard(lock);
            attempts = statistics.iterations;
        };
        control.liveChanged = [&](const SearchLiveUpdate &live) {
            std::lock_guard<std::mutex> guard(lock);
            bests.push_back(live.bestScore);
        };
        try {
            result = hub.runOnGroup(request, &control);
        } catch (const std::exception &error) {
            failure = error.what();
        }
        ended = true;
    });
    const auto shown = [&] {
        std::lock_guard<std::mutex> guard(lock);
        return machines.empty() ? std::uint64_t{0u} : machines.back();
    };
    const auto idOf = [&](const char *type, const char *field) {
        QString id;
        for (const QString &text : relay.last().received)
            if (Json(text).value("type").toString() == QLatin1String(type)) id = Json(text).value(QLatin1String(field)).toString();
        return id;
    };
    const auto tell = [&](const QJsonObject &message) { relay.last().socket->sendTextMessage(Text(message)); };
    Expect("the search is asked for", WaitFor([&] { return !idOf("search", "id").isEmpty(); }));
    const QString id = idOf("search", "id");
    tell({{"event", "machines"}, {"search", id}, {"count", 2}, {"perSecond", 1000}});
    Expect("its machines are shown", WaitFor([&] { return shown() == 2u; }));
    tell({{"event", "machines"}, {"search", "another"}, {"count", 9}, {"perSecond", 1000}});
    Process(300);
    Expect("another search's machines are not", shown() == 2u);
    // what makes no sense costs only itself: a real best in the same message counts
    QJsonObject lie = EncodeLive(LiveOf(better));
    lie.insert("score", better.bestScore + 1000.0);
    // (nor does a machine that claims many, each better than the last)
    QJsonArray claims{QJsonObject{{"machine", "m2"}, {"live", EncodeLive(LiveOf(better))}}};
    for (int index = 0; index < 60; ++index) {
        QJsonObject another = lie;
        another.insert("score", better.bestScore + 2000.0 + index);
        claims.append(QJsonObject{{"machine", "liar"}, {"live", another}});
    }
    claims.append(QJsonObject{{"machine", "m1"}, {"live", QJsonObject{{"inputs", QJsonArray{QJsonArray{1, 2}}}}}});
    claims.append(QJsonObject{{"machine", "m1"}, {"live", 7}});
    claims.append(QJsonObject{{"machine", "m1"}, {"live", lie}});
    tell({{"event", "batch"},
          {"bests", claims},
          {"finals", QJsonArray{QJsonObject{{"iterations", -5}, {"live", "x"}}, QJsonObject{{"iterations", 1e300}}, 3}}});
    Process(1500);
    Expect("broken bests and counts do not end the search", !ended);
    {
        std::lock_guard<std::mutex> guard(lock);
        const double most = 1e7 * (1.0 + static_cast<double>(clock.elapsed()) / 1000.0);
        Expect("a made-up count stays within what a machine could do (" + std::to_string(attempts) + ")",
               static_cast<double>(attempts) <= most);
    }
    Expect("a real best counts", WaitFor([&] {
               std::lock_guard<std::mutex> guard(lock);
               return !bests.empty();
           }));
    {
        std::lock_guard<std::mutex> guard(lock);
        Expect("and only that one", bests == std::vector<double>{better.bestScore});
    }
    // the connection drops: no machines, no attempts counted on
    tell({{"event", "machines"}, {"search", id}, {"count", 2}, {"perSecond", 1000000}});
    WaitFor([&] { return shown() == 2u; });
    relay.last().socket->abort();
    Expect("without its connection a search shows no machine", WaitFor([&] { return shown() == 0u && !hub.groupOpen(); }));
    Process(600);
    std::uint64_t then = 0u;
    {
        std::lock_guard<std::mutex> guard(lock);
        then = attempts;
    }
    Process(800);
    {
        std::lock_guard<std::mutex> guard(lock);
        Expect("and counts no attempts", attempts == then);
    }
    Expect("the group opens again", open());
    Expect("the search is resumed", WaitFor([&] { return idOf("search", "id") == id; }));
    tell({{"event", "gone"}, {"search", id}});
    Expect("one the relay ended starts again under a new id",
           WaitFor([&] { return !idOf("search", "id").isEmpty() && idOf("search", "id") != id; }));
    const QString again = idOf("search", "id");
    stop = true;
    Expect("it is told to stop", WaitFor([&] { return FakeRelay::count(relay.last(), QStringLiteral("stop")) >= 1; }));
    tell({{"event", "ended"}, {"search", again}});
    Expect("the search ends", WaitFor([&] { return ended.load(); }));
    search.join();
    WaitFor([&] { return idOf("stop", "search") == again; });
    Expect("the relay is told to stop the search it has now", idOf("stop", "search") == again);
    Expect("its result is the real best" + (failure.empty() ? std::string() : ": " + failure),
           result && result->bestScore == better.bestScore && better.bestScore > baseline.bestScore);
}

// A search the group's machines share attempt by attempt, right after another one on the same connection.
// Nothing here depends on how fast this computer is: the search is asked for once its map is loaded, and what ends
// it is told by its message (the events of a connection keep their order).
void Ordered(const char *packs, const char *replay) {
    const SearchRequest request = room_parity::Last(packs, replay);
    FakeRelay relay;
    RemoteHub hub;
    hub.openGroup(relay.socketUrl(QStringLiteral("/groups/ABCD2345/client")));
    Expect("the group opens", WaitFor([&] { return !relay.sides.empty() && hub.groupOpen(); }));
    const auto tell = [&](const QJsonObject &message) { relay.last().socket->sendTextMessage(Text(message)); };
    tell({{"event", "searchCapabilities"}, {"protocol", 2}, {"orderedWire", true}});
    const QString before(32, QLatin1Char('a'));
    const std::string own = "remote: its own end";
    std::string failure;
    // The search gives up by itself 15 s after it asked for machines. Its end is told at once, but a starved computer
    // may still be later than that: such a try says nothing, and another is made.
    for (int attempt = 1; attempt <= 3; ++attempt) {
        QElapsedTimer clock;
        clock.start();
        std::mutex lock;
        std::string stages;   // (what the search did until then, for a failure)
        SearchRunControl control;
        control.progressChanged = [&](const SearchProgress &progress) {
            std::lock_guard<std::mutex> guard(lock);
            stages += " " + std::to_string(static_cast<int>(progress.stage)) + "@" + std::to_string(clock.elapsed());
        };
        std::atomic<bool> ended{false};
        failure.clear();
        std::thread search([&] {
            try {
                hub.runOnGroup(request, &control);
                failure = "a result";
            } catch (const std::exception &error) {
                failure = error.what();
            }
            ended = true;
        });
        const int received = static_cast<int>(relay.last().received.size());
        QString id;
        const bool settled = WaitFor([&] {
            for (qsizetype at = received; at < relay.last().received.size(); ++at) {
                const QJsonObject message = Json(relay.last().received[at]);
                if (message.value("type") == QLatin1String("search")) id = message.value("id").toString();
            }
            return !id.isEmpty() || ended;
        }, 240000);
        const qint64 asked = clock.elapsed();
        if (!id.isEmpty()) {
            tell({{"event", "ended"}, {"search", before}});
            tell({{"event", "gone"}, {"search", before}});
            tell({{"event", "error"}, {"search", before}, {"message", "of the one before"}});
            tell({{"event", "ended"}, {"search", id}, {"message", "its own end"}});
        }
        const bool over = WaitFor([&] { return ended.load(); });
        const qint64 endedAt = clock.elapsed();
        if (!over) relay.last().socket->close();   // (so that the search ends and can be joined)
        WaitFor([&] { return ended.load(); });
        search.join();
        const bool late = failure == "remote: no group worker offers the required search feature";
        std::cout << "     (try " << attempt << ": asked for after " << asked << " ms, over after " << endedAt << " ms: "
                  << failure << "; stage@ms" << stages << ")" << std::endl;
        if (late && attempt < 3) continue;
        std::string context;
        if (id.isEmpty() || !over || failure != own) {
            context = " (group open " + std::to_string(hub.groupOpen()) + ", the relay heard";
            for (qsizetype at = received; at < relay.last().received.size(); ++at)
                context += " " + Json(relay.last().received[at]).value("type").toString().toStdString();
            context += ", it ended with: " + failure + ")";
        }
        Expect("the search is asked for" + (id.isEmpty() ? context : std::string()), settled && !id.isEmpty());
        Expect("its own end ends it, not that of the search before it" + context, over && failure == own);
        break;
    }
}

// The window's side of a session whose host's run code is this, with two others in it.
void LinkTests(const char *packs, const char *replay) {
    using namespace forevertas::app;
    AppPreferences::Instance().setPacksDirectory(QString::fromLocal8Bit(packs));
    AppPreferences::Instance().setTogetherCars(true);
    share::MadeRunCode made = share::MakeRunCode({packs, replay, std::nullopt}, std::string_view(), 1000u);
    Expect("the map's code is made", made.error.empty());
    if (!made.error.empty()) return;
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    RemoteSearch remote;
    tabs.setRemoteSearch(&remote);
    FakeRelay relay;
    QString runCode;
    relay.greet = [&](FakeRelay::Side &side) {
        const auto person = [](const char *id, const char *name) {
            return QJsonObject{{"id", id}, {"name", name}, {"host", std::strcmp(id, "p2") == 0}};
        };
        side.socket->sendTextMessage(Text({{"event", "welcome"}, {"you", "p1"}, {"host", false},
                                           {"session", QJsonObject{{"name", "Night"}, {"runCode", runCode},
                                                                   {"map", QJsonObject{{"uid", "u"}, {"name", "A"}}}}},
                                           {"people", QJsonArray{person("p2", "Ann"), person("p3", "Cid")}}}));
    };
    TogetherLink link(tabs, &remote);
    link.session()->setMember({QStringLiteral("0123456789abcdef"), QStringLiteral("0123456789abcdef0123"), QStringLiteral("Bob")});
    const auto tell = [&](const QJsonObject &message) { relay.last().socket->sendTextMessage(Text(message)); };

    // a large map is asked about first
    share::RunCode large = made.run;
    while (large.map.blocks.size() <= share::kLargeShareMapBlocks) large.map.blocks.push_back(large.map.blocks.front());
    const share::ShareEncodeResult encoded = share::EncodeRunCode(large);
    Expect("a large map's code is made", !encoded.problem);
    runCode = QString::fromStdString(encoded.text);
    link.join(Invite());
    Expect("a session's large map is asked about", WaitFor([&] { return !link.mapQuestion().isEmpty(); }));
    Expect("and not built meanwhile", !link.mapReady() && link.busy().isEmpty() && link.problem().isEmpty() &&
                                              RunningBackgroundThreads().isEmpty());
    std::cout << "     (" << link.mapQuestion().toStdString() << ")\n";
    tell({{"event", "closed"}, {"reason", "host"}});
    Expect("the question goes with the session",
           WaitFor([&] { return link.session()->status() == TogetherSession::Status::Ended; }) && link.mapQuestion().isEmpty());
    link.join(Invite());
    WaitFor([&] { return !link.mapQuestion().isEmpty(); });
    link.buildMap();
    Expect("it is built when asked", link.mapQuestion().isEmpty() && !link.busy().isEmpty() &&
                                             !RunningBackgroundThreads().isEmpty());
    link.leave();
    Expect("leaving ends that", WaitFor([] { return RunningBackgroundThreads().isEmpty(); }) && !link.mapReady());

    // any other is built at once
    runCode = QString::fromStdString(made.text);
    link.join(Invite());
    Expect("another session's map is built without a question",
           WaitFor([&] { return link.mapReady() || !link.problem().isEmpty(); }) && link.mapReady() &&
                   link.mapQuestion().isEmpty());

    // the app closes while a person's car is simulated: no other is started
    std::atomic<int> cars{0};
    std::atomic<bool> held{true};
    SetBackgroundThreadPointForTesting([&](const char *what) {
        if (std::strcmp(what, "simulating a person's car") != 0) return;
        ++cars;
        for (int waited = 0; held && waited < 2000; ++waited) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    });
    const auto drives = [&](const char *who, const char *inputs) {
        tell({{"type", "state"}, {"from", who},
              {"tases", QJsonArray{QJsonObject{{"id", "t1"}, {"name", "one"}, {"seed", 0},
                                               {"inputs", TogetherSession::PackInputs(QString::fromLatin1(inputs))}}}}});
    };
    drives("p2", "0.10 press up");
    drives("p3", "0.20 press up");
    Expect("the others' cars are simulated, one at a time", WaitFor([&] { return cars == 1; }));
    tabs.requestShutdown();
    held = false;
    Expect("closing waits for the one that runs", WaitFor([] { return RunningBackgroundThreads().isEmpty(); }));
    drives("p3", "0.30 press up");   // (a new best meanwhile)
    Process(1500);
    Expect("and starts no other (" + std::to_string(cars) + ")", cars == 1 && RunningBackgroundThreads().isEmpty());
    SetBackgroundThreadPointForTesting({});
    WaitForBackgroundThreads();
}

void Lives(const char *packs, const char *replay) {
    const SearchRequest request = Request(packs, replay);
    const SearchResult baseline = Baseline(request), better = Better(request);
    Expect("the fixture has a better run", better.bestScore > baseline.bestScore);
    SearchLiveUpdate lie = LiveOf(better);
    lie.bestScore += 1000.0;
    for (const bool checked : {false, true}) {
        RemoteHub hub;
        hub.setChecksLiveBests(checked);
        const quint16 port = hub.listen();
        RemoteWorker worker(QString::fromLocal8Bit(packs),
                            [&](const SearchRequest &, const SearchRunControl *control) -> SearchResult {
                                control->liveChanged(lie);
                                std::this_thread::sleep_for(std::chrono::milliseconds(1200));
                                control->liveChanged(LiveOf(better));
                                std::this_thread::sleep_for(std::chrono::milliseconds(1200));
                                return baseline;
                            },
                            Lends());
        worker.connectTo(QUrl(QStringLiteral("ws://127.0.0.1:%1").arg(port)));
        WaitFor([&] { return !hub.workers().isEmpty(); });
        std::mutex lock;
        std::vector<double> scores;
        SearchRunControl control;
        control.liveChanged = [&](const SearchLiveUpdate &live) {
            std::lock_guard<std::mutex> guard(lock);
            scores.push_back(live.bestScore);
        };
        std::atomic<bool> ended{false};
        std::string failure;
        const QString id = hub.workers().value(0);
        std::thread search([&] {
            try {
                hub.runOnWorker(id, request, &control);
            } catch (const std::exception &error) {
                failure = error.what();
            }
            ended = true;
        });
        Expect("the search ends", WaitFor([&] { return ended.load(); }));
        search.join();
        const bool lied = std::count(scores.begin(), scores.end(), lie.bestScore) > 0;
        const bool real = std::count(scores.begin(), scores.end(), better.bestScore) > 0;
        if (checked) Expect("someone else's machine: a best that is not true is not shown, a true one is", !lied && real);
        else Expect("one's own machine: its bests are shown as they come", lied && real);
    }
}

void Pool(const char *packs, const char *replay) {
    const SearchRequest request = Request(packs, replay);
    const SearchResult baseline = Baseline(request), better = Better(request);
    SearchDevice here{PhysicsBackend::OptimizedCpu, 1u, false, {}}, there{PhysicsBackend::OptimizedCpu, 1u, false, "gone"};
    // othersFindNone: no run of the device that stays meets the conditions
    const auto run = [&](const SearchLiveUpdate &shown, bool othersFindNone = false) {
        std::atomic<bool> dropped{false};
        SearchRunControl control;
        control.iterationLimit = 2u;
        control.liveChanged = [](const SearchLiveUpdate &) {};
        return RunSearchOnDevices(
                request, {here, there},
                [&](const SearchRequest &device, const SearchRunControl *share) -> SearchResult {
                    if (device.remoteDevice.empty()) {
                        for (int waited = 0; !dropped && waited < 400; ++waited)
                            std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        std::this_thread::sleep_for(std::chrono::milliseconds(300));
                        if (othersFindNone) throw NoEligibleEvaluation();
                        return baseline;
                    }
                    if (share->liveChanged) share->liveChanged(shown);
                    std::this_thread::sleep_for(std::chrono::milliseconds(300));
                    dropped = true;
                    throw std::runtime_error("remote: the worker left");
                },
                &control);
    };
    const SearchResult kept = run(LiveOf(better));
    Expect("the best of a machine that dropped out is the search's",
           kept.bestScore == better.bestScore && kept.winnerSource == SearchWinnerSource::Mutation &&
                   EncodeEvents(kept.bestInputs) == EncodeEvents(better.bestInputs));
    try {
        const SearchResult only = run(LiveOf(better), true);
        Expect("and when the others found none", only.bestScore == better.bestScore &&
                                                         only.winnerSource == SearchWinnerSource::Mutation &&
                                                         EncodeEvents(only.bestInputs) == EncodeEvents(better.bestInputs));
    } catch (const std::exception &error) {
        Expect(std::string("and when the others found none: ") + error.what(), false);
    }
    SearchLiveUpdate lie = LiveOf(better);
    lie.bestScore += 1000.0;
    Expect("as it scores here, whatever it said", run(lie).bestScore == better.bestScore);
    SearchLiveUpdate broken = lie;
    broken.bestInputs.assign(1u, broken.bestInputs.front());
    broken.bestInputs.front().timeMs = -2000000000;
    std::string failure;
    try {
        const SearchResult other = run(broken);
        Expect("one that cannot be simulated leaves the others' result", other.bestScore >= baseline.bestScore &&
                                                                                 other.bestScore < lie.bestScore);
    } catch (const std::exception &error) {
        Expect(std::string("one that cannot be simulated leaves the others' result: ") + error.what(), false);
    }
    bool none = false;
    try {
        run(broken, true);
    } catch (const NoEligibleEvaluation &) {
        none = true;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
    }
    Expect("one that cannot be simulated, and none of the others': the search found none", none);
}

// A lent computer that takes a search and then says nothing more, its connection still open: Stop ends the search.
void Stop(const char *packs, const char *replay) {
    const SearchRequest request = Request(packs, replay);
    FakeRelay relay;
    RemoteHub hub;
    hub.openRoom();
    Expect("a room opens", WaitFor([&] { return !hub.roomCode().isEmpty(); }));
    const auto tell = [&](const QJsonObject &message) {
        relay.last().socket->sendTextMessage(Text({{"from", "m1"}, {"message", message}}));
    };
    relay.last().socket->sendTextMessage(Text({{"event", "joined"}, {"worker", "m1"}}));
    tell({{"type", "hello"}, {"version", QCoreApplication::applicationVersion()}, {"machine", "silent"},
          {"cpu", QJsonObject{{"threads", 1}}}});
    const auto got = [&](const char *type) {
        QJsonObject found;
        for (const QString &text : relay.last().received) {
            const QJsonObject message = Json(text).value("message").toObject();
            if (message.value("type").toString() == QLatin1String(type)) found = message;
        }
        return found;
    };
    // alone (the search's only device), then beside this computer
    for (const bool alone : {true, false}) {
        const std::string which = alone ? "alone: " : "with this computer: ";
        std::atomic<bool> stop{false}, ended{false}, cancelled{false};
        std::atomic<int> stage{-1};
        std::string failure;
        const QString before = got("job").value("job").toString();
        std::thread search([&] {
            SearchRunControl control;
            control.stopRequested = control.cancellationRequested = [&] { return stop.load(); };
            control.progressChanged = [&](const SearchProgress &progress) { stage = static_cast<int>(progress.stage); };
            const SearchDevice silent{PhysicsBackend::OptimizedCpu, 1u, false, "m1"}, here{PhysicsBackend::OptimizedCpu, 1u, false, {}};
            try {
                RunSearchOnDevices(request, alone ? std::vector<SearchDevice>{silent} : std::vector<SearchDevice>{silent, here},
                                   [&](const SearchRequest &device, const SearchRunControl *share) {
                                       return device.remoteDevice.empty() ? RunSearch(device, share)
                                                                          : hub.runOnWorker(QStringLiteral("m1"), device, share);
                                   }, &control);
            } catch (const SearchCancelled &) {
                cancelled = true;
            } catch (const std::exception &error) {
                failure = error.what();
            }
            ended = true;
        });
        const auto job = [&] { return got("job").value("job").toString(); };
        Expect(which + "it is given the search", WaitFor([&] { return ended || (!job().isEmpty() && job() != before); }));
        tell({{"type", "progress"}, {"job", job()}, {"completed", "0"}, {"total", "0"},
              {"stage", static_cast<int>(SearchProgressStage::ApplyingBaselineInputs)}});
        Process(300);
        // (this computer's own attempts take the stage further)
        Expect(which + "the search runs",
               !ended && (!alone || stage == static_cast<int>(SearchProgressStage::ApplyingBaselineInputs)));
        QElapsedTimer clock;
        clock.start();
        stop = true;
        const bool inTime = WaitFor([&] { return ended.load(); }, 10000);
        Expect(which + "Stop ends it (" + std::to_string(clock.elapsed()) + " ms)", inTime);
        Expect(which + "the computer was told", got("cancel").value("job").toString() == job());
        if (!inTime) {   // (its connection ends: the search does too)
            relay.last().socket->abort();
            WaitFor([&] { return ended.load(); });
        }
        search.join();
        Expect(which + "as a stopped search" + (failure.empty() ? "" : ": " + failure), cancelled);
        if (!inTime) return;
    }
}

}  // namespace

int main(int argc, char **argv) {
#if defined(Q_OS_LINUX)
    if (argc == 2 && QByteArray(argv[1]) == "end-suddenly") {
        QCoreApplication window(argc, argv);
        return EndSuddenly();
    }
#endif
    const QByteArray mode = argc > 1 ? argv[1] : "";
    if (mode == "link" && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    const std::unique_ptr<QCoreApplication> application = mode == "link" ? std::make_unique<QGuiApplication>(argc, argv)
                                                                         : std::make_unique<QCoreApplication>(argc, argv);
    QTemporaryDir results;
    if (mode == "link") qputenv("FOREVERTAS_AUTORESTARTS_ROOT", results.path().toUtf8());
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("RemoteFaults"));
    QCoreApplication::setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));
    QStandardPaths::setTestModeEnabled(true);
    app::AppSettings::Instance().clear();
    if (qEnvironmentVariableIsSet("FTAS_REMOTE_LOG")) diagnostics::UseLogFile(stderr);
    try {
        if (mode == "silent") Silent();
        else if (mode == "room") Room();
        else if (mode == "lender") Lender();
        else if (mode == "session") Session();
        else if (mode == "machine" && argc == 4) Machine(argv[2], argv[3]);
        else if (mode == "group" && argc == 4) Group(argv[2], argv[3]);
        else if (mode == "ordered" && argc == 4) Ordered(argv[2], argv[3]);
        else if (mode == "link" && argc == 4) LinkTests(argv[2], argv[3]);
        else if (mode == "lives" && argc == 4) Lives(argv[2], argv[3]);
        else if (mode == "pool" && argc == 4) Pool(argv[2], argv[3]);
        else if (mode == "stop" && argc == 4) Stop(argv[2], argv[3]);
        else {
            std::cerr << "usage: forevertas-remote-fault-tests silent|room|lender|session\n"
                         "       forevertas-remote-fault-tests machine|group|ordered|link|lives|pool|stop PACKS REPLAY\n";
            return 2;
        }
    } catch (const std::exception &error) {
        Expect(error.what(), false);
    }
    std::cout << (failures == 0 ? "all passed" : std::to_string(failures) + " failed") << '\n';
    return failures == 0 ? 0 : 1;
}
