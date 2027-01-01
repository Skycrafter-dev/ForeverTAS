// TAS together (docs/REMOTE.md, "TAS together"): windows in a session on a relay started here (`wrangler dev` in
// the relay's folder, with short waits), or on FOREVERTAS_RELAY.
//
//   forevertas-together-tests RELAY_DIR MODE [PACKS APP]
//
// MODE: fanout (create, join by invite and from a group's list, what each shares reaching the others, renames,
// leaving, closing), throttle (the messages a window sends while it scrubs, sits still, searches and renames: the
// rates the relay is billed for, and a monthly estimate), reconnect (a dropped connection: away, back, nothing
// lost), limits (bad invites, a full session, sizes, floods, a window the relay closed for too many messages
// coming back, an empty session ending), lending (offering a computer: the borrower's room for lenders opened and its code reaching the lender;
// its machines used only on the session's map; a new code when someone stops; nobody pointing a lender at a room
// not theirs; with PACKS and APP, the lent machine joins the room), rows (a best's inputs and seed; a History row's
// inputs asked of its owner), resume (lending carries on after the borrower's room ends and after the lender's
// connection drops), untrusted (what someone in a session can do to the others: pass a message off as the
// relay's, send inputs that unpack without end and texts without end, flood someone with asks).
//
//   forevertas-together-tests RELAY_DIR link PACKS REPLAY
//
// link: the window's side (TogetherLink) with the tabs, on the game: Alice starts a session on her tab's map and
// searches; Bob, another ForeverTAS (this program again, with its own results folder), joins by invite, gets the
// map rebuilt from its run code and opens it as a TAS of his, sees Alice's TAS, branches her best and one of her
// History rows into TASes of his, sees her car, lends her his computer, and leaves.
#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/search_session_store.h"
#include "app/tab_manager.h"
#include "app/tas_library.h"
#include "app/history_model.h"
#include "app/together_link.h"
#include "app/remote/remote_groups.h"
#include "app/remote/remote_search.h"
#include "app/remote/together_session.h"
#include "diagnostics/diagnostics_log.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QGuiApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QWebSocket>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>

#if defined(Q_OS_UNIX)
#include <csignal>
#include <unistd.h>
#endif

namespace {

using namespace forevertas::app::remote;
using Status = TogetherSession::Status;

int failures = 0;

void Expect(const std::string &what, bool ok) {
    std::cout << (ok ? "ok   " : "FAIL ") << what << std::endl;
    if (!ok) ++failures;
}

void Process(int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

bool WaitFor(const std::function<bool()> &condition, int milliseconds = 8000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > milliseconds) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(2);
    }
    return true;
}

QString Hex(int bytes) {
    QByteArray data(bytes, Qt::Uninitialized);
    for (char &byte : data) byte = static_cast<char>(QRandomGenerator::global()->bounded(256));
    return QString::fromLatin1(data.toHex());
}

Member NewMember(const QString &name) {
    return Member{Hex(16), Hex(24), name};
}

// A window in a session.
struct Window {
    explicit Window(const QString &name) : member(NewMember(name)) { session.setMember(member); }
    Member member;
    TogetherSession session;
    bool connected() const { return session.status() == Status::Connected; }
    int sent(const char *type) const {
        const auto counts = session.sentCounts();
        const auto found = counts.find(QString::fromLatin1(type));
        return found == counts.end() ? 0 : found->second;
    }
    // messages the relay is billed for (pings apart)
    int sentTotal() const {
        int total = 0;
        for (const auto &[type, count] : session.sentCounts())
            if (!type.contains(QLatin1Char('/')) && type != QLatin1String("ping")) total += count;
        return total;
    }
    // a row of one of its models where `role` is `value`
    static QVariantMap find(QAbstractItemModel *model, const QString &role, const QVariant &value) {
        auto *list = static_cast<TogetherListModel *>(model);
        for (int row = 0; row < list->count(); ++row)
            if (list->get(row).value(role) == value) return list->get(row);
        return {};
    }
    QVariantMap tas(const QString &id) { return find(session.tases(), QStringLiteral("id"), id); }
    // a TAS's best's inputs as received
    QString inputs(const QString &id) {
        for (const TogetherTas &tas : session.tasesOf(this->tas(id).value(QStringLiteral("person")).toString()))
            if (tas.id == id) return tas.inputs;
        return {};
    }
    QVariantMap person(const QString &id) { return find(session.people(), QStringLiteral("id"), id); }
    int rows(QAbstractItemModel *model) const { return model->rowCount(); }
};

// An input script of `lines` steering changes, ending with a comment that names it.
QString Script(int lines, const QString &salt) {
    QString script;
    for (int line = 0; line < lines; ++line)
        script += QStringLiteral("%1 steer %2\n").arg(line * 130).arg((line * 7919) % 131072 - 65536);
    return script + QStringLiteral("# ") + salt + QLatin1Char('\n');
}

TogetherTas Tas(const QString &id, const QString &name, const QString &result = {}) {
    TogetherTas tas;
    tas.id = id;
    tas.name = name;
    tas.result = result;
    tas.inputs = result.isEmpty() ? QString() : Script(40, result);
    tas.settingsCode = QStringLiteral("FS") + QString(10, QChar(0x8A2D));
    return tas;
}

const QString kMapRunCode = QStringLiteral("FT") + QString(3000, QChar(0x5730));

// A machine joining a room as ForeverTAS --worker does (its hello only: a CPU of 2 threads).
struct RoomMachine {
    QWebSocket socket;
    bool closed = false;
    // lender: whose machine it says it is (a lent machine's, in TAS together)
    explicit RoomMachine(const QString &code, const QString &lender = QString()) {
        QObject::connect(&socket, &QWebSocket::connected, &socket, [this, lender] {
            QJsonObject hello{{"type", "hello"}, {"version", QCoreApplication::applicationVersion()}, {"machine", "Lent"},
                              {"gpus", QJsonArray()}, {"cpu", QJsonObject{{"name", "CPU"}, {"threads", 2}}}};
            if (!lender.isEmpty()) hello.insert(QStringLiteral("lender"), lender);
            socket.sendTextMessage(QString::fromUtf8(QJsonDocument(hello).toJson(QJsonDocument::Compact)));
        });
        QObject::connect(&socket, &QWebSocket::disconnected, &socket, [this] { closed = true; });
        QObject::connect(&socket, &QWebSocket::errorOccurred, &socket, [this] { closed = true; });
        QUrl url(qEnvironmentVariable("FOREVERTAS_RELAY"));
        url.setScheme(url.scheme() == QLatin1String("http") ? QStringLiteral("ws") : QStringLiteral("wss"));
        url.setPath(QStringLiteral("/rooms/%1/worker").arg(code));
        socket.open(url);
    }
};

bool HasSessionDevice(const std::vector<forevertas::SearchDevice> &devices) {
    return std::any_of(devices.begin(), devices.end(),
                       [](const forevertas::SearchDevice &device) { return device.remote.rfind("session:", 0) == 0; });
}

// A group with these members (the first owns it): its id.
QString NewGroup(const std::vector<Member> &members) {
    QNetworkAccessManager network;
    QString id, invite;
    bool done = false;
    GroupRequest(&network, QString(), QStringLiteral("create"), members[0], QJsonObject{{"name", "Route 43"}},
                 [&](const QJsonObject &answer, const QString &) {
                     id = answer.value("id").toString();
                     invite = answer.value("invite").toString();
                     done = true;
                 });
    WaitFor([&] { return done; });
    for (std::size_t index = 1; index < members.size(); ++index) {
        done = false;
        GroupRequest(&network, id, QStringLiteral("join"), members[index], QJsonObject{{"invite", invite}},
                     [&](const QJsonObject &, const QString &) { done = true; });
        WaitFor([&] { return done; });
    }
    return id;
}

// ---- modes ----

void Fanout() {
    Window alice(QStringLiteral("Alice")), bob(QStringLiteral("Bob")), carol(QStringLiteral("Carol"));
    const QString group = NewGroup({alice.member, carol.member});
    Expect("a group to show the session to", !group.isEmpty());
    alice.session.setTases({Tas("t1", "Nosebug line", "1:02.34")});
    TogetherHistoryRow row{QStringLiteral("s1:1"), QStringLiteral("t1"), QStringLiteral("1:02.34"), QStringLiteral("-0.12"),
                           QStringLiteral("search"), 1763000000000};
    alice.session.addHistory(row);
    alice.session.setPosition(TogetherPosition{QStringLiteral("t1"), 4200, QJsonObject{{"slot", 2}}});
    alice.session.create(QStringLiteral("kTfHUsjBzLEYhYAeyHjPxvTCNM3"), QStringLiteral("A01-Race"), kMapRunCode,
                         QStringLiteral("Saturday TAS"), group);
    Expect("Alice starts a session on her map", WaitFor([&] { return alice.connected(); }));
    Expect("she is its host, with an invite (" + alice.session.invite().toStdString() + ")",
           alice.session.host() && !TogetherSession::SessionOfInvite(alice.session.invite()).isEmpty());

    bob.session.join(alice.session.invite());
    Expect("Bob joins by invite", WaitFor([&] { return bob.connected(); }));
    Expect("and gets the map's run code from the session", bob.session.mapRunCode() == kMapRunCode &&
                                                                bob.session.mapName() == QLatin1String("A01-Race"));
    Expect("he sees Alice's TAS, its best, settings code, searching state",
           WaitFor([&] { return bob.tas("t1").value("result") == QLatin1String("1:02.34"); }) &&
           bob.inputs("t1").contains(QLatin1String("# 1:02.34")) && bob.tas("t1").value("hasRun").toBool() &&
           bob.tas("t1").value("settingsCode").toString().startsWith(QLatin1String("FS")) &&
           bob.tas("t1").value("personName") == QLatin1String("Alice"));
    Expect("her history and where she is", bob.rows(bob.session.history()) == 1 &&
                                               bob.session.positionOf(alice.session.you())->timeMs == 4200 &&
                                               bob.person(alice.session.you()).value("positionTasName") ==
                                                       QLatin1String("Nosebug line"));
    Expect("Alice sees Bob", WaitFor([&] { return !alice.person(bob.session.you()).isEmpty(); }));
    Expect("everyone knows which group the session is shown to", alice.session.group() == group && bob.session.group() == group);
    alice.session.setYourName(QStringLiteral("Alice B"));
    Expect("a new name reaches the others, on her TASes and History rows too", WaitFor([&] {
               const auto *history = static_cast<TogetherListModel *>(bob.session.history());
               return bob.person(alice.session.you()).value("name") == QLatin1String("Alice B") &&
                      bob.tas("t1").value("personName") == QLatin1String("Alice B") && history->count() == 1 &&
                      history->get(0).value("personName") == QLatin1String("Alice B");
           }) && alice.session.yourName() == QLatin1String("Alice B"));

    QVariantList listed;
    carol.session.listGroupSessions(group);
    QObject::connect(&carol.session, &TogetherSession::groupSessionsListed, &carol.session,
                     [&](const QString &, const QVariantList &sessions, const QString &) { listed = sessions; });
    Expect("Carol, in the group, sees the session in its list", WaitFor([&] { return !listed.isEmpty(); }) &&
                                                                    listed[0].toMap().value("invite") == alice.session.invite() &&
                                                                    listed[0].toMap().value("people").toList().size() == 2);
    carol.session.join(listed[0].toMap().value("invite").toString());
    Expect("and joins from it", WaitFor([&] { return carol.connected(); }));
    Expect("she gets everyone's state", WaitFor([&] { return !carol.tas("t1").isEmpty(); }) &&
                                            carol.rows(carol.session.people()) == 3);

    // what changes reaches the others
    TogetherTas renamed = Tas("t1", "Nosebug line, wide", "1:02.34");
    alice.session.setTas(renamed);
    Expect("a rename reaches both", WaitFor([&] {
               return bob.tas("t1").value("name") == QLatin1String("Nosebug line, wide") &&
                      carol.tas("t1").value("name") == QLatin1String("Nosebug line, wide");
           }));
    bob.session.setTases({Tas("b1", "Bob's base")});
    alice.session.setTas(Tas("t2", "Speedslide", "1:03.00"));
    Expect("new TASes: each person's stay together in the list", WaitFor([&] {
               auto *list = static_cast<TogetherListModel *>(carol.session.tases());
               return list->count() == 3 && list->get(0).value("person") == list->get(1).value("person");
           }));
    renamed.result = QStringLiteral("1:01.99");
    renamed.inputs = Script(40, renamed.result);
    renamed.searching = true;
    renamed.attempts = 120000;
    renamed.attemptsPerSecond = 40000;
    alice.session.setTas(renamed);
    alice.session.addHistory({QStringLiteral("s1:2"), QStringLiteral("t1"), QStringLiteral("1:01.99"), QStringLiteral("-0.35"),
                              QStringLiteral("search"), 1763000060000});
    Expect("a new best, its search and history row reach both", WaitFor([&] {
               return bob.inputs("t1") == renamed.inputs && carol.tas("t1").value("searching").toBool() &&
                      carol.tas("t1").value("attempts").toLongLong() == 120000 && carol.rows(carol.session.history()) == 2;
           }, 4000));
    alice.session.removeTas(QStringLiteral("t2"));
    Expect("a TAS removed goes", WaitFor([&] { return bob.tas("t2").isEmpty() && carol.tas("t2").isEmpty(); }));

    const QString bobId = bob.session.you();
    bob.session.leave();
    Expect("Bob leaves: gone from the others' lists, his TASes too",
           WaitFor([&] { return alice.person(bobId).isEmpty() && carol.tas("b1").isEmpty(); }) &&
           bob.session.status() == Status::Idle);
    carol.session.close();
    Process(300);
    Expect("only the host closes the session", carol.connected());
    alice.session.close();
    Expect("Alice closes it: Carol's ends, saying so", WaitFor([&] { return carol.session.status() == Status::Ended; }) &&
                                                           carol.session.message().contains(QLatin1String("its host ended it")));
    listed.clear();
    bool answered = false;
    QObject::connect(&carol.session, &TogetherSession::groupSessionsListed, &carol.session,
                     [&](const QString &, const QVariantList &, const QString &) { answered = true; });
    carol.session.listGroupSessions(group);
    Expect("and the group's list no longer shows it", WaitFor([&] { return answered; }) && listed.isEmpty());
}

void Throttle() {
    Window alice(QStringLiteral("Alice")), bob(QStringLiteral("Bob"));
    alice.session.create(QStringLiteral("uid"), QStringLiteral("A01-Race"), kMapRunCode);
    WaitFor([&] { return alice.connected(); });
    bob.session.join(alice.session.invite());
    WaitFor([&] { return bob.connected(); });
    Process(500);
    const auto measure = [&](const char *what, int milliseconds, const std::function<void(qint64)> &frame) {
        const int before = alice.sentTotal();
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < milliseconds) {
            frame(timer.elapsed());
            Process(16);   // (about 60 frames a second)
        }
        const double seconds = timer.elapsed() / 1000.0;
        const double rate = (alice.sentTotal() - before) / seconds;
        std::cout << "     " << what << ": " << (alice.sentTotal() - before) << " messages in " << seconds << " s = "
                  << rate << " a second" << std::endl;
        return rate;
    };

    // scrubbing the timeline: every frame a new time
    TogetherPosition position{QStringLiteral("t1"), 0, QJsonObject{{"slot", 1}}};
    const double scrubbing = measure("scrubbing the timeline (a new time every frame)", 6000, [&](qint64 now) {
        position.timeMs = now * 3;
        alice.session.setPosition(position);
    });
    Expect("positions: at most 3 a second while they change", scrubbing <= 3.2 && scrubbing >= 2.5);
    Expect("the last one always arrives", WaitFor([&] {
               const auto there = bob.session.positionOf(alice.session.you());
               return there && there->timeMs == position.timeMs;
           }, 1500));
    const double still = measure("sitting still (the same position every frame)", 3000, [&](qint64) {
        alice.session.setPosition(position);
    });
    Expect("nothing while nothing changes", still == 0.0);

    // searching on two TASes: improvements every 20 ms at first, attempts every frame at an even speed
    TogetherTas one = Tas("t1", "Nosebug line"), two = Tas("t2", "Speedslide");
    alice.session.setTases({one, two});
    Process(600);
    one.searching = two.searching = true;
    int improvements = 0;
    const double searching = measure("searching on two TASes (a new best every 20 ms, attempts every frame)", 8000,
                                     [&](qint64 now) {
        for (TogetherTas *tas : {&one, &two}) {
            tas->attemptsPerSecond = 50000.0 * (1.0 + 0.05 * std::sin(now / 300.0));   // (an even speed, give or take)
            tas->attempts = now * 50;
            if (now % 20 < 16) {
                tas->result = QString::number(60000 - now / 10);
                tas->inputs = Script(200, tas->result);
                ++improvements;
            }
        }
        alice.session.setTases({one, two});
    });
    std::cout << "     (" << improvements << " improvements; bests sent " << alice.sent("update/best")
              << ", search states " << alice.sent("update/search") << ")" << std::endl;
    Expect("bests: at most one a TAS every 2 s", alice.sent("update/best") <= 2 * (8 / 2 + 1));
    Expect("search states: when a search starts, and when its speed changes by a quarter", alice.sent("update/search") <= 4);
    Expect("at most 3 updates a second", searching <= 3.2);
    Expect("the latest best always arrives", WaitFor([&] {
               return bob.inputs("t1") == one.inputs && bob.inputs("t2") == two.inputs;
           }, 2600));
    one.searching = false;
    alice.session.setTas(one);
    Expect("a search that stops says so at once, with its count", WaitFor([&] {
               return !bob.tas("t1").value("searching").toBool() && bob.tas("t1").value("attempts").toLongLong() == one.attempts;
           }, 1000));
    two.searching = false;
    alice.session.setTas(two);

    // renaming (typing a name, a letter at a time)
    const int listBefore = alice.sent("update/list");
    QString name;
    const double renaming = measure("renaming a TAS (a letter every 50 ms)", 1000, [&](qint64 now) {
        name = QStringLiteral("Nosebug ") + QString(static_cast<int>(now / 50), QLatin1Char('x'));
        one.name = name;
        alice.session.setTas(one);
    });
    Expect("renames: at most 2 lists a second", alice.sent("update/list") - listBefore <= 3);
    Expect("the final name arrives", WaitFor([&] { return bob.tas("t1").value("name") == name; }, 1500));
    Q_UNUSED(renaming);

    // everything at once, the busiest a window gets: scrubbing while two TASes search and improve, their restarts
    // making History rows (one every 100 ms), the camera moving, someone asking for a row's inputs every 2 s
    one.searching = two.searching = true;
    alice.session.setInputsProvider([](const QString &, QString *inputs, qint64 *seed) {
        *inputs = Script(300, QStringLiteral("row"));
        *seed = 1;
        return true;
    });
    qint64 lastRow = 0, lastAsk = 0;
    int asked = 0;
    const double busiest = measure("busiest: scrubbing, the camera moving, two TASes searching and improving, "
                                   "History rows every 100 ms, asked for a row every 2 s", 6000, [&](qint64 now) {
        position.timeMs = 20000 + now * 3;
        position.camera = QJsonObject{{"orbitYaw", now / 100.0}, {"orbitPitch", 20}, {"orbitDistance", 30}};
        alice.session.setPosition(position);
        if (now - lastRow >= 100) {
            lastRow = now;
            alice.session.addHistory({QStringLiteral("s2:%1").arg(now), QStringLiteral("t1"), QString::number(now),
                                      QStringLiteral("-0.01"), QStringLiteral("Tab 1, restart"), now, 1});
        }
        if (now - lastAsk >= 2000) {
            lastAsk = now;
            bob.session.askInputs(alice.session.you(), QStringLiteral("s2:%1").arg(lastRow));
            ++asked;
        }
        for (TogetherTas *tas : {&one, &two}) {
            tas->attemptsPerSecond = 50000.0;
            tas->attempts = now * 50;
            tas->result = QString::number(50000 - now / 10);
            tas->inputs = Script(200, tas->result);
        }
        alice.session.setTases({one, two});
    });
    Expect("the busiest: still at most 3 updates a second (everything due goes in one), and an answer an ask",
           busiest <= 3.2 + asked / 6.0);
    const double ping = 1.0 / 30.0;   // (one "ping" every 30 s, if the relay is billed for them)
    std::cout << "     messages and bytes sent in all: " << alice.sentTotal() << ", " << alice.session.sentBytes() << std::endl;

    // a month: 100 people, 4 hours a day, 30 days, always in a session
    const double personSeconds = 100.0 * 4 * 3600 * 30;
    const auto cost = [&](const char *mix, double perSecond) {
        const double messages = personSeconds * perSecond;
        const double requests = messages / 20.0;   // (20 incoming WebSocket messages are billed as one request)
        const double over = std::max(0.0, requests - 1e6);
        const double dollars = over / 1e6 * 0.15;
        // duration: only while a handler runs (hibernation), at 128 MB; counted at a generous 5 ms a message
        const double gbSeconds = messages * 0.005 * 0.128;
        std::cout << "     " << mix << ": " << perSecond << " messages a second a person -> " << messages / 1e6
                  << " M messages = " << requests / 1e6 << " M requests a month, $" << dollars << " over the 1 M included; "
                  << gbSeconds << " GB-s (400 000 included)" << std::endl;
        return dollars;
    };
    std::cout << "     monthly estimate, 100 people x 4 h x 30 days:" << std::endl;
    const double worst = cost("everyone at the busiest all the time", busiest + ping);
    cost("half the time scrubbing, half searching", 0.5 * scrubbing + 0.5 * searching + ping);
    cost("a quarter of the time scrubbing, searching otherwise", 0.25 * scrubbing + 0.75 * searching + ping);
    Expect("even at the busiest all month: under 1 EUR", worst < 1.0);
}

void Reconnect() {
    Window alice(QStringLiteral("Alice")), bob(QStringLiteral("Bob"));
    alice.session.create(QStringLiteral("uid"), QStringLiteral("A01-Race"), kMapRunCode);
    WaitFor([&] { return alice.connected(); });
    bob.session.join(alice.session.invite());
    WaitFor([&] { return bob.connected(); });
    bob.session.setTases({Tas("b1", "Bob's base", "1:05.00")});
    TogetherTas searching = Tas("a0", "Alice's search", "1:04.90");
    searching.searching = true;
    searching.attempts = 5000;
    searching.attemptsPerSecond = 1000;
    alice.session.setTases({searching});
    WaitFor([&] { return !alice.tas("b1").isEmpty() && bob.tas("a0").value("searching").toBool(); });
    const QString aliceId = alice.session.you();

    alice.session.dropConnection();
    Expect("a dropped connection: connecting again", WaitFor([&] { return alice.session.status() == Status::Reconnecting; }, 2000));
    Expect("the others see her away", WaitFor([&] { return bob.person(aliceId).value("away").toBool(); }, 3000));
    Expect("her TASes as last heard: marked away (their searches no longer count on)",
           bob.tas("a0").value("away").toBool() && bob.tas("a0").value("searching").toBool() &&
           bob.tas("a0").value("attempts").toLongLong() == 5000);
    Expect("she still sees the others while away", !alice.tas("b1").isEmpty() && alice.rows(alice.session.people()) == 2);
    // meanwhile both change things
    alice.session.setTases({searching, Tas("a1", "Alice's line", "1:04.50")});
    bob.session.setTas(Tas("b1", "Bob's base", "1:04.80"));
    Expect("she is back by herself", WaitFor([&] { return alice.connected(); }, 8000) && alice.session.you() == aliceId);
    Expect("the others see her back, her TASes live again", WaitFor([&] {
               return !bob.person(aliceId).value("away").toBool() && !bob.tas("a0").value("away").toBool();
           }));
    Expect("what she changed while away reaches them",
           WaitFor([&] { return bob.tas("a1").value("result") == QLatin1String("1:04.50"); }));
    Expect("what they changed reaches her", WaitFor([&] { return alice.tas("b1").value("result") == QLatin1String("1:04.80"); }));
    Expect("nobody is there twice", alice.rows(alice.session.people()) == 2 && bob.rows(bob.session.people()) == 2);

    // a second window of the same member replaces the first
    TogetherSession again;
    again.setMember(alice.member);
    again.join(alice.session.invite());
    Expect("the same member joining again from another window takes over",
           WaitFor([&] { return again.status() == Status::Connected; }) &&
           WaitFor([&] { return alice.session.status() == Status::Ended; }) &&
           alice.session.message().contains(QLatin1String("another window")));
    Expect("as the same person", again.you() == aliceId);
}

void Limits() {
    Window alice(QStringLiteral("Alice")), bob(QStringLiteral("Bob")), carol(QStringLiteral("Carol"));
    alice.session.join(QStringLiteral("not an invite"));
    Expect("something that is not an invite ends at once", alice.session.status() == Status::Ended);
    alice.session.create(QStringLiteral("uid"), QStringLiteral("A01-Race"), kMapRunCode);
    WaitFor([&] { return alice.connected(); });
    const QString invite = alice.session.invite();
    Expect("an invite's last letter checks the rest", TogetherSession::InviteChecks(invite));
    // a letter mistyped: told at once, without asking the relay
    QString typo = invite;
    typo[3] = typo[3] == QLatin1Char('A') ? QLatin1Char('B') : QLatin1Char('A');
    QString swapped = invite;
    std::swap(swapped[10], swapped[11]);
    bob.session.join(typo);
    Expect("a mistyped invite says so (not that the session ended)",
           bob.session.status() == Status::Ended && bob.session.message().contains(QLatin1String("typo")) &&
           (swapped == invite || !TogetherSession::InviteChecks(swapped)));
    // a key that checks out but is not the session's (made, not mistyped)
    const QString random = QStringLiteral("AAAAAAAAAAAAAAA");
    const QString forged = invite.left(9) + random + TogetherSession::InviteCheck(invite.left(8) + random);
    bob.session.join(forged);
    Expect("a wrong key is refused, saying so", WaitFor([&] { return bob.session.status() == Status::Ended; }) &&
                                                    bob.session.message().contains(QLatin1String("not the session's")));
    bob.session.join(invite);
    carol.session.join(invite);
    WaitFor([&] { return bob.connected() && carol.connected(); });
    Window dave(QStringLiteral("Dave"));
    dave.session.join(invite);
    Expect("a full session refuses (3 people here)", WaitFor([&] { return dave.session.status() == Status::Ended; }) &&
                                                         dave.session.message().contains(QLatin1String("full")));

    QStringList errors;
    QObject::connect(&alice.session, &TogetherSession::relayError, &alice.session,
                     [&](const QString &message) { errors << message; });
    alice.session.sendRaw(QStringLiteral(R"({"type":"update","position":{"tas":"t1","time":1,"camera":{"pad":"%1"}}})")
                                  .arg(QString(600 * 1024, QLatin1Char('x'))));
    Expect("a message too large is refused", WaitFor([&] { return errors.join(' ').contains(QLatin1String("too large")); }));
    alice.session.setPosition(TogetherPosition{QStringLiteral("t1"), 7, QJsonObject{{"pad", QString(4000, QLatin1Char('x'))}}});
    Expect("a position with a camera too large goes without it", WaitFor([&] {
               const auto there = bob.session.positionOf(alice.session.you());
               return there && there->timeMs == 7 && there->camera.isEmpty();
           }));
    TogetherTas huge = Tas("t1", "Huge");
    huge.result = QStringLiteral("1:00.00");
    huge.inputs = Hex(250000);   // (does not compress below the limit)
    alice.session.setTases({huge});
    Expect("a best whose inputs are too large goes with its result only", WaitFor([&] {
               return bob.tas("t1").value("result") == QLatin1String("1:00.00") && bob.inputs("t1").isEmpty();
           }));
    for (int index = 0; index < 150; ++index)
        alice.session.sendRaw(QStringLiteral(R"({"type":"update","position":{"tas":"t1","time":%1,"camera":{}}})").arg(index));
    Expect("a flood is cut short, the window told", WaitFor([&] { return errors.join(' ').contains(QLatin1String("too many")); }));
    Expect("and the session goes on", alice.connected() && bob.connected());
    // a window the relay closes for too many messages (sent as is: the window itself keeps within the limit)
    // comes back after a while, as the same person
    const QString carolId = carol.session.you();
    for (int index = 0; index < 400; ++index)
        carol.session.sendRaw(QStringLiteral(R"({"type":"update","position":{"tas":"t1","time":%1,"camera":{}}})").arg(index));
    Expect("closed by the relay for too many messages: connecting again, not gone for good",
           WaitFor([&] { return carol.session.status() == Status::Reconnecting; }, 5000));
    Expect("back after a while, as the same person",
           WaitFor([&] { return carol.connected(); }, TogetherSession::kTooFastWaitMs + 8000) && carol.session.you() == carolId);

    // everyone leaves (Alice right after her flood): the session ends (after the relay's wait: 2.5 s here)
    bob.session.leave();
    carol.session.leave();
    alice.session.leave();
    Process(3500);
    Window erin(QStringLiteral("Erin"));
    erin.session.join(invite);
    Expect("an empty session ends: its invite no longer works, and says it has ended",
           WaitFor([&] { return erin.session.status() == Status::Ended; }) &&
           erin.session.message().startsWith(QLatin1String("This session has ended")));
}

void Lending(const QString &packs, const QString &app) {
    QStandardPaths::setTestModeEnabled(true);   // (its own settings)
    forevertas::app::AppSettings::Instance().clear();
    Window alice(QStringLiteral("Alice")), bob(QStringLiteral("Bob")), carol(QStringLiteral("Carol"));
    RemoteSearch aliceRemote, bobRemote, carolRemote;
    alice.session.setRemoteSearch(&aliceRemote);
    bob.session.setRemoteSearch(&bobRemote);
    carol.session.setRemoteSearch(&carolRemote);
    aliceRemote.setSessionMapKey(QStringLiteral("uid"));   // (TogetherLink: the session's map, once ready here)
    if (!app.isEmpty()) {
        bobRemote.setLenderApp(app);
        bobRemote.setPacksDirectory(packs);
        bobRemote.setLendGpu(false);
        bobRemote.setLendCpuThreads(2);
    }
    alice.session.create(QStringLiteral("uid"), QStringLiteral("A01-Race"), kMapRunCode);
    WaitFor([&] { return alice.connected(); });
    bob.session.join(alice.session.invite());
    carol.session.join(alice.session.invite());
    WaitFor([&] { return bob.connected() && carol.connected() && !bob.person(alice.session.you()).isEmpty() &&
                         !carol.person(alice.session.you()).isEmpty() && !alice.person(carol.session.you()).isEmpty(); });
    const QString aliceId = alice.session.you(), bobId = bob.session.you(), carolId = carol.session.you();
    Expect("nobody lends until asked", !aliceRemote.sessionRoomOpen() && bobRemote.roomLending().isEmpty());
    bob.session.lendTo(aliceId, true);
    if (app.isEmpty())
        Expect("without a Packs folder Bob's computer lends nothing, and his list says why",
               WaitFor([&] {
                   return bob.person(aliceId).value("lendState") == QLatin1String("paused") &&
                          bob.person(aliceId).value("lendPause").toString().contains(QLatin1String("Packs"));
               }));
    Expect("Bob lends to Alice: a room of her own for the people lending to her opens (not her machines' room)",
           WaitFor([&] { return !aliceRemote.sessionRoomCode().isEmpty(); }) && !aliceRemote.open());
    const QString first = aliceRemote.sessionRoomCode();
    Expect("its code reaches Bob's computer, which lends to it",
           WaitFor([&] { return bobRemote.roomLending() == QStringList{first}; }));
    Expect("both lists say who lends to whom", WaitFor([&] {
               return alice.person(bobId).value("lendingToYou").toBool() && bob.person(aliceId).value("lendingToThem").toBool();
           }));
    // a machine in that room searches for Alice's searches on the session's map, and for none of her others
    RoomMachine machine(first, bobId);
    Expect("a machine lent to it searches on the session's map only (not for her searches on other maps)",
           WaitFor([&] { return HasSessionDevice(aliceRemote.devices(QStringLiteral("uid"))); }) &&
           !HasSessionDevice(aliceRemote.devices(QStringLiteral("another map"))) &&
           !HasSessionDevice(aliceRemote.devices()));
    if (!app.isEmpty()) {
        Expect("the lent machine starts", WaitFor([&] { return bobRemote.lenderRunning(); }, 5000));
        Expect("Bob's list says his computer is joining Alice's room",
               bob.person(aliceId).value("lendState") == QLatin1String("connecting"));
        Expect("and joins Alice's room for lenders",
               WaitFor([&] { return aliceRemote.sessionHub().workers().size() >= 2; }, 30000));
    }
    // whose machines they are: the borrower counts them per lender, and tells each lender
    Expect("the machines in her room say whose they are", WaitFor([&] {
               const auto machines = aliceRemote.sessionMachines();
               return !machines.empty() && std::all_of(machines.begin(), machines.end(), [&](const auto &entry) {
                          return entry.second == bobId;
                      });
           }));
    alice.session.setLentMachines({{bobId, {static_cast<int>(aliceRemote.sessionMachines().size()), false}}});
    Expect("Alice's list counts Bob's machines", alice.person(bobId).value("theirMachines").toInt() >= 1 &&
                                                     !alice.person(bobId).value("theirMachinesUsed").toBool());
    Expect("Bob learns how many are connected and that no search uses them yet", WaitFor([&] {
               return bob.person(aliceId).value("myMachines").toInt() >= 1 &&
                      !bob.person(aliceId).value("myMachinesUsed").toBool();
           }));
    alice.session.setLentMachines({{bobId, {static_cast<int>(aliceRemote.sessionMachines().size()), true}}});
    Expect("and when her search uses them", WaitFor([&] { return bob.person(aliceId).value("myMachinesUsed").toBool(); }));
    if (!app.isEmpty())
        Expect("Bob's list then says connected", bob.person(aliceId).value("lendState") == QLatin1String("connected"));

    // a borrower can point a lender only at a room of their own: Alice gives Carol the code of Bob's own room
    carol.session.lendTo(aliceId, true);
    Expect("Carol lends to Alice too: the same room", WaitFor([&] { return carolRemote.roomLending() == QStringList{first}; }));
    bobRemote.setOpen(true);
    WaitFor([&] { return !bobRemote.code().isEmpty(); });
    QStringList errors;
    QObject::connect(&alice.session, &TogetherSession::relayError, &alice.session,
                     [&](const QString &message) { errors << message; });
    for (const QString &secret : {QString(), QStringLiteral("0").repeated(48)})
        alice.session.sendRaw(QString::fromUtf8(QJsonDocument(QJsonObject{
                {"type", "room"}, {"to", carolId}, {"code", bobRemote.code()}, {"secret", secret}}).toJson(QJsonDocument::Compact)));
    Expect("a room that is not hers never reaches Carol (the relay refuses it)",
           WaitFor([&] { return errors.size() >= 2; }) && carolRemote.roomLending() == QStringList{first});
    bobRemote.setOpen(false);

    // Bob stops: the code he knows no longer works; Carol gets the new one
    bob.session.lendTo(aliceId, false);
    Expect("Bob stops: his list no longer says he lends", bob.person(aliceId).value("lendState").toString().isEmpty() &&
                                                           bob.person(aliceId).value("myMachines").toInt() == 0);
    Expect("Bob stops: his computer lends to no room", WaitFor([&] { return bobRemote.roomLending().isEmpty(); }));
    Expect("Alice's room for lenders closes (its machines leave) and another opens, its code given to Carol alone",
           WaitFor([&] {
               return machine.closed && !aliceRemote.sessionRoomCode().isEmpty() && aliceRemote.sessionRoomCode() != first &&
                      carolRemote.roomLending() == QStringList{aliceRemote.sessionRoomCode()};
           }, 12000) && bobRemote.roomLending().isEmpty());
    RoomMachine late(first);
    Expect("the old code no longer works", WaitFor([&] { return late.closed; }) &&
                                               !HasSessionDevice(aliceRemote.devices(QStringLiteral("uid"))));
    if (!app.isEmpty()) Expect("the lent machine stops", WaitFor([&] { return !bobRemote.lenderRunning(); }, 5000));
    carol.session.lendTo(aliceId, false);
    Expect("nobody lends: her room for lenders closes", WaitFor([&] {
               return carolRemote.roomLending().isEmpty() && !aliceRemote.sessionRoomOpen() &&
                      aliceRemote.sessionRoomCode().isEmpty();
           }));
    forevertas::app::AppSettings::Instance().clear();
}

void Rows() {
    Window alice(QStringLiteral("Alice")), bob(QStringLiteral("Bob"));
    TogetherTas tas = Tas("t1", "Nosebug line", "1:02.34");
    tas.seed = 12345;
    alice.session.setTases({tas});
    const QString rowInputs = Script(300, QStringLiteral("restart 3"));
    alice.session.setInputsProvider([&](const QString &row, QString *inputs, qint64 *seed) {
        if (row != QLatin1String("s1:3")) return false;
        *inputs = rowInputs;
        *seed = 777;
        return true;
    });
    alice.session.addHistory({QStringLiteral("s1:3"), QStringLiteral("t1"), QStringLiteral("1:02.34"), {},
                              QStringLiteral("Tab 1, restart 3"), 1763000000000, 2});
    alice.session.create(QStringLiteral("uid"), QStringLiteral("A01-Race"), kMapRunCode);
    WaitFor([&] { return alice.connected(); });
    bob.session.join(alice.session.invite());
    Expect("Bob joins", WaitFor([&] { return bob.connected(); }));
    const QString aliceId = alice.session.you();
    Expect("her best arrives as inputs, with its seed (no map in it)", WaitFor([&] {
               const auto theirs = bob.session.tasesOf(aliceId);
               return !theirs.empty() && theirs[0].inputs == tas.inputs && theirs[0].seed == 12345;
           }));
    Expect("her History row arrives complete (row id, TAS, result, source, base revision), without inputs",
           WaitFor([&] { return bob.rows(bob.session.history()) == 1; }) &&
           static_cast<TogetherListModel *>(bob.session.history())->get(0).value("rowId") == QLatin1String("s1:3") &&
           static_cast<TogetherListModel *>(bob.session.history())->get(0).value("baseRevision").toInt() == 2 &&
           static_cast<TogetherListModel *>(bob.session.history())->get(0).value("tasName") == QLatin1String("Nosebug line"));
    QString got, error;
    qint64 seed = -1;
    int answers = 0;
    QObject::connect(&bob.session, &TogetherSession::inputsReceived, &bob.session,
                     [&](const QString &, const QString &, const QString &inputs, qint64 value, const QString &why) {
                         got = inputs;
                         seed = value;
                         error = why;
                         ++answers;
                     });
    const int before = alice.sentTotal();
    bob.session.askInputs(aliceId, QStringLiteral("s1:3"));
    Expect("asked, its owner sends its inputs and seed", WaitFor([&] { return answers == 1; }) && got == rowInputs &&
                                                             seed == 777 && error.isEmpty());
    Expect("in one message", alice.sentTotal() - before == 1);
    bob.session.askInputs(aliceId, QStringLiteral("s9:1"));
    Expect("a row she no longer has: she says so", WaitFor([&] { return answers == 2; }) && got.isEmpty() &&
                                                       !error.isEmpty());
    alice.session.leave();
    WaitFor([&] { return bob.person(aliceId).isEmpty(); });
    bob.session.askInputs(aliceId, QStringLiteral("s1:3"));
    Expect("someone gone: the ask fails at once", answers == 3 && !error.isEmpty());
}

void Resume(const QString &packs, const QString &app) {
    QStandardPaths::setTestModeEnabled(true);
    forevertas::app::AppSettings::Instance().clear();
    Window alice(QStringLiteral("Alice")), bob(QStringLiteral("Bob"));
    RemoteSearch aliceRemote, bobRemote;
    alice.session.setRemoteSearch(&aliceRemote);
    bob.session.setRemoteSearch(&bobRemote);
    if (!app.isEmpty()) {
        bobRemote.setLenderApp(app);
        bobRemote.setPacksDirectory(packs);
        bobRemote.setLendGpu(false);
        bobRemote.setLendCpuThreads(2);
    }
    alice.session.create(QStringLiteral("uid"), QStringLiteral("A01-Race"), kMapRunCode);
    WaitFor([&] { return alice.connected(); });
    bob.session.join(alice.session.invite());
    WaitFor([&] { return bob.connected() && !bob.person(alice.session.you()).isEmpty(); });
    const QString aliceId = alice.session.you();
    bob.session.lendTo(aliceId, true);
    Expect("Bob lends to Alice's room", WaitFor([&] {
               return !aliceRemote.sessionRoomCode().isEmpty() && bobRemote.roomLending() == QStringList{aliceRemote.sessionRoomCode()};
           }));
    const QString first = aliceRemote.sessionRoomCode();
    if (!app.isEmpty())
        Expect("his lent machine joins her room", WaitFor([&] { return !aliceRemote.sessionHub().workers().isEmpty(); }, 30000));
    // her room ends (its connection to the relay closes): she opens another, and Bob lends to it
    aliceRemote.sessionHub().closeRoom();
    Expect("her room ends: she opens a new one by herself (after a few seconds), and Bob's computer lends to it",
           WaitFor([&] {
               return !aliceRemote.sessionRoomCode().isEmpty() && aliceRemote.sessionRoomCode() != first &&
                      bobRemote.roomLending() == QStringList{aliceRemote.sessionRoomCode()};
           }, 12000));
    if (!app.isEmpty())
        Expect("his lent machine (which ended with her first room) joins her new room",
               WaitFor([&] { return bobRemote.lenderRunning() && !aliceRemote.sessionHub().workers().isEmpty(); }, 30000));
    // his computer stops lending to it (its own connection to the room dropped) while her room lives on, and his
    // window drops out and comes back: he is given the same code again, and lends to it again
    bobRemote.setRoomLending({});
    bob.session.dropConnection();
    Expect("Bob back: given her room's code again (the same), he lends to it again", WaitFor([&] {
               return bob.connected() && bobRemote.roomLending() == QStringList{aliceRemote.sessionRoomCode()};
           }, 12000));
    bob.session.leave();
    Expect("Bob leaves: his computer lends to no room, her room closes",
           WaitFor([&] { return bobRemote.roomLending().isEmpty() && !aliceRemote.sessionRoomOpen(); }));
    forevertas::app::AppSettings::Instance().clear();
}

// What someone in a session can do to the others: Mallory's window sends what she likes (sendRaw).
void Untrusted() {
    Window alice(QStringLiteral("Alice")), bob(QStringLiteral("Bob")), mallory(QStringLiteral("Mallory")),
            mallory2(QStringLiteral("Mallory again"));
    TogetherTas tas = Tas("t1", "Nosebug line", "1:02.34");
    bob.session.setTases({tas});
    bob.session.setInputsProvider([](const QString &, QString *inputs, qint64 *seed) {
        *inputs = Script(300, QStringLiteral("row"));
        *seed = 1;
        return true;
    });
    alice.session.create(QStringLiteral("uid"), QStringLiteral("A01-Race"), kMapRunCode);
    WaitFor([&] { return alice.connected(); });
    for (Window *window : {&bob, &mallory, &mallory2}) window->session.join(alice.session.invite());
    Expect("four people in", WaitFor([&] {
               return bob.connected() && mallory.connected() && mallory2.connected() && alice.rows(alice.session.people()) == 4 &&
                      bob.rows(bob.session.people()) == 4 && mallory.rows(mallory.session.people()) == 4 &&
                      !alice.tas("t1").isEmpty() && !mallory.tas("t1").isEmpty();
           }));
    Process(500);
    const QString aliceId = alice.session.you(), bobId = bob.session.you(), malloryId = mallory.session.you();
    const auto raw = [](Window &window, const QJsonObject &message) {
        window.session.sendRaw(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    };

    // 1. passing a message off as the relay's: ending the session, renaming, removing, re-numbering people
    const int bobStates = bob.sent("state"), aliceStates = alice.sent("state");
    for (const QString &to : {QString(), bobId}) {
        const auto forged = [&](QJsonObject message) {
            message.insert(QStringLiteral("type"), to.isEmpty() ? QStringLiteral("update") : QStringLiteral("state"));
            if (!to.isEmpty()) message.insert(QStringLiteral("to"), to);
            raw(mallory, message);
        };
        forged({{"event", "joined"}, {"person", QJsonObject{{"id", aliceId}, {"name", "Mallory"}, {"host", false}}}});
        forged({{"event", "joined"}, {"person", QJsonObject{{"id", "p9"}, {"name", "Nobody"}}}});
        forged({{"event", "left"}, {"person", QJsonObject{{"id", aliceId}, {"name", "Alice"}}}});
        forged({{"event", "welcome"}, {"you", "p9"}, {"people", QJsonArray()}});
        forged({{"event", "closed"}, {"message", "forged"}});
    }
    Process(1500);
    Expect("nobody passes a message off as the relay's: the session goes on, nobody renamed, removed, added or "
           "re-numbered, nobody made to send its state again",
           alice.connected() && bob.connected() && bob.session.you() == bobId &&
           bob.person(aliceId).value("name") == QLatin1String("Alice") && bob.rows(bob.session.people()) == 4 &&
           alice.rows(alice.session.people()) == 4 && bob.sent("state") == bobStates && alice.sent("state") == aliceStates);

    // 2. what unpacks without end, and texts without end
    QByteArray huge(128 * 1024 * 1024, 'a');
    const QByteArray bomb = qCompress(huge, 9);
    huge = QByteArray();
    QByteArray lying = bomb;   // (its size says 1000 bytes; the stream holds 128 MB)
    lying[0] = 0;
    lying[1] = 0;
    lying[2] = 0x03;
    lying[3] = static_cast<char>(0xE8);
    const QString packedBomb = QString::fromLatin1(bomb.toBase64()), packedLying = QString::fromLatin1(lying.toBase64());
    const QString script = Script(2000, QStringLiteral("fine"));
    Expect("inputs that unpack to 128 MB unpack to nothing (" + std::to_string(packedBomb.size() / 1024) + " KB packed); "
           "a script as it is",
           TogetherSession::UnpackInputs(packedBomb).isEmpty() && TogetherSession::UnpackInputs(packedLying).isEmpty() &&
           TogetherSession::UnpackInputs(TogetherSession::PackInputs(script)) == script);
    QElapsedTimer took;
    took.start();
    raw(mallory, QJsonObject{{"type", "update"},
                             {"tases", QJsonArray{QJsonObject{{"id", "m1"}, {"name", "Bomb"}},
                                                  QJsonObject{{"id", "m2"}, {"name", "Liar"}}}},
                             {"bests", QJsonArray{QJsonObject{{"tas", "m1"}, {"result", "0:01.00"}, {"inputs", packedBomb}},
                                                  QJsonObject{{"tas", "m2"}, {"result", "0:01.00"}, {"inputs", packedLying}}}}});
    Expect("her bests that unpack without end arrive without inputs", WaitFor([&] {
               return bob.tas("m1").value("result") == QLatin1String("0:01.00") &&
                      bob.tas("m2").value("result") == QLatin1String("0:01.00");
           }) && !bob.tas("m1").value("hasRun").toBool() && !bob.tas("m2").value("hasRun").toBool() &&
           bob.inputs("m1").isEmpty());
    std::cout << "     (received in " << took.elapsed() << " ms)" << std::endl;
    QJsonArray many, rows;
    for (int index = 0; index < 100; ++index) many.append(QJsonObject{{"id", QStringLiteral("x%1").arg(index)}, {"name", "x"}});
    many.replace(0, QJsonObject{{"id", QString(200, QLatin1Char('i'))}, {"name", "long id"}});
    many.replace(1, QJsonObject{{"id", "x1"}, {"name", QString(10000, QLatin1Char('n'))}});
    for (int index = 0; index < 300; ++index)
        rows.append(QJsonObject{{"id", QStringLiteral("r%1").arg(index)}, {"tas", "x1"}, {"result", QString(100, QLatin1Char('r'))},
                                {"source", QString(300, QLatin1Char('s'))}});
    QJsonArray settings;
    settings.append(QJsonObject{{"tas", "x1"}, {"code", QString(20000, QChar(0x8A2D))}});
    raw(mallory, QJsonObject{{"type", "update"}, {"tases", many}, {"settings", settings}, {"history", rows},
                             {"position", QJsonObject{{"tas", "x1"}, {"time", 5},
                                                      {"camera", QJsonObject{{"pad", QString(4000, QLatin1Char('c'))}}}}}});
    const auto *bobTases = static_cast<TogetherListModel *>(bob.session.tases());
    const auto *bobHistory = static_cast<TogetherListModel *>(bob.session.history());
    Expect("and every text, list and row count is bounded: 64 TASes at most, an id too long dropped, a name cut, a "
           "settings code too long dropped, 100 rows a message, results and sources cut, a camera too large dropped",
           WaitFor([&] { return bob.tas("x1").value("name").toString().size() == TogetherSession::kNameChars; }) &&
           static_cast<int>(bob.session.tasesOf(malloryId).size()) == 64 && bob.tas(QString(200, QLatin1Char('i'))).isEmpty() &&
           bob.tas("x1").value("settingsCode").toString().isEmpty() && bobHistory->count() == 100 &&
           bobHistory->get(0).value("source").toString().size() == TogetherSession::kSourceChars &&
           bobHistory->get(0).value("result").toString().size() == TogetherSession::kResultChars &&
           bob.session.positionOf(malloryId)->timeMs == 5 && bob.session.positionOf(malloryId)->camera.isEmpty());
    Q_UNUSED(bobTases);

    // 4. asks without end, from two people: answered within this window's budget, never over the relay's limit
    QStringList bobErrors;
    QObject::connect(&bob.session, &TogetherSession::relayError, &bob.session,
                     [&](const QString &message) { bobErrors << message; });
    Process(1000);
    const int bobBefore = bob.sentTotal();
    QElapsedTimer flood;
    flood.start();
    int asks = 0;
    while (flood.elapsed() < 8000) {
        for (Window *window : {&mallory, &mallory2})
            raw(*window, QJsonObject{{"type", "ask"}, {"to", bobId}, {"row", QStringLiteral("s1:%1").arg(asks)}});
        ++asks;
        Process(50);   // (40 asks a second; the relay passes 20)
    }
    const double seconds = flood.elapsed() / 1000.0;
    const int answered = bob.sentTotal() - bobBefore;
    std::cout << "     " << 2 * asks << " asks in " << seconds << " s: Bob sent " << answered << " messages (budget "
              << TogetherSession::kAnswerBurst << " + " << TogetherSession::kAnswerPerSecond << " a second), "
              << bob.sent("dropped/inputs") << " asks dropped" << std::endl;
    Expect("someone flooded with asks answers within its budget, and the relay never closes it",
           answered <= TogetherSession::kAnswerBurst + TogetherSession::kAnswerPerSecond * seconds + 2 &&
           bob.connected() && !bobErrors.join(' ').contains(QLatin1String("too many")));
    QString got;
    QObject::connect(&alice.session, &TogetherSession::inputsReceived, &alice.session,
                     [&](const QString &, const QString &, const QString &inputs, qint64, const QString &) { got = inputs; });
    alice.session.askInputs(bobId, QStringLiteral("s7:1"));
    Expect("and still answers the others (after the asks waiting)", WaitFor([&] { return !got.isEmpty(); }, 15000));

}

QString Md5(const QString &text) {
    return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Md5).toHex());
}

void OpenNext(forevertas::app::TabManager &tabs, const QVariantMap &plan) {
    tabs.openPrepared(plan, QStringLiteral("new"), !plan.value(QStringLiteral("activeTabEmpty")).toBool());
}

// Bob, in a process of his own (link): prints what he did for Alice's side to check.
int LinkGuest(const QString &packs, const QString &invite) {
    using namespace forevertas::app;
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setTogetherCars(true);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    RemoteSearch remote;
    remote.setMemberName(QStringLiteral("Bob"));
    tabs.setRemoteSearch(&remote);
    TogetherLink link(tabs, &remote);
    QVariantMap plan;
    QStringList refused;
    QObject::connect(&link, &TogetherLink::openPlan, [&](const QVariantMap &value) { plan = value; });
    QObject::connect(&link, &TogetherLink::refused, [&](const QString &why) { refused << why; });
    TogetherSession &session = *link.session();
    link.join(invite);
    const bool joined = WaitFor([&] { return !plan.isEmpty(); }, 30000) && link.mapReady() && QFileInfo::exists(link.mapFile());
    Expect("Bob joins by invite; the session's map is rebuilt here from its run code and checked", joined);
    if (!joined) {
        std::cout << "     " << link.problem().toStdString() << std::endl;
        return 1;
    }
    Expect("it opens as a new TAS of his, from the start of the map",
           !plan.value(QStringLiteral("hasInputs")).toBool() && plan.value(QStringLiteral("mapKey")) == link.mapKey());
    OpenNext(tabs, plan);
    Expect("in his tab, on the session's map", tabs.current()->tas()->stored() &&
                                                   tabs.current()->tas()->mapKey() == link.mapKey() &&
                                                   tabs.current()->tas()->scenarioPath() == link.mapFile());
    std::cout << "MAPKEY " << link.mapKey().toStdString() << std::endl;
    // Alice's TAS
    QString alice, aliceTas;
    const auto findAlice = [&] {
        auto *people = static_cast<TogetherListModel *>(session.people());
        for (int row = 0; row < people->count(); ++row)
            if (!people->get(row).value("isYou").toBool()) alice = people->get(row).value("id").toString();
        const auto theirs = session.tasesOf(alice);
        if (theirs.empty()) return false;
        aliceTas = theirs[0].id;
        return !theirs[0].inputs.isEmpty() && !theirs[0].settingsCode.isEmpty();
    };
    Expect("he sees Alice's TAS, its run and settings code", WaitFor(findAlice, 15000));
    const auto bestNow = [&] {
        for (const TogetherTas &tas : session.tasesOf(alice))
            if (tas.id == aliceTas) return tas;
        return TogetherTas{};
    };
    const bool live = WaitFor([&] { return !bestNow().result.isEmpty() && bestNow().searching; }, 20000);
    Expect("and her search's live best (" + bestNow().result.toStdString() + ", searching)", live);
    // branching her best
    plan.clear();
    const TogetherTas best = bestNow();
    link.branchBest(alice, aliceTas);
    Expect("Branch on her best asks which TAS and tab", !plan.isEmpty() && plan.value(QStringLiteral("hasInputs")).toBool());
    OpenNext(tabs, plan);
    Expect("a new TAS of his whose base is her best's inputs, on the session's map, with her seed",
           tabs.current()->tas()->baseScript() == best.inputs && tabs.current()->tas()->mapKey() == link.mapKey() &&
           tabs.current()->tas()->validationSeedValue() == best.seed);
    const QVariantMap began = tabs.current()->tas()->lineage().value(0).toMap();
    Expect("it is named as his, from hers (" + tabs.current()->tas()->name().toStdString() + ")",
           tabs.current()->tas()->name() == best.name + QStringLiteral(" from Alice"));
    Expect("its lineage says it is a branch of hers",
           began.value(QStringLiteral("kind")) == QLatin1String("branch") &&
           began.value(QStringLiteral("source")).toMap().value(QStringLiteral("person")) == QLatin1String("Alice"));
    // branching one of her History rows (its inputs asked of her)
    Expect("her History rows arrive", WaitFor([&] { return session.history()->rowCount() > 0; }, 20000));
    const QVariantMap row = static_cast<TogetherListModel *>(session.history())->get(0);
    Expect("a History row says its tab by name and its restart (" + row.value("source").toString().toStdString() + ")",
           row.value("source").toString().startsWith(QLatin1String("tab ")) &&
           !row.value("source").toString().contains(QLatin1String("New tab")) &&
           row.value("source").toString().contains(QLatin1String("restart")));
    // the History panel's rows: hers among his, with whose they are and what branches them
    const auto inHistory = [&] {
        // (as the panel does: shown, her search opened)
        HistoryModel *const history = tabs.history();
        history->setHistoryShown(true);
        for (int index = 0; index < history->searches()->count() && history->search().isEmpty(); ++index) {
            const QVariantMap search = history->searches()->get(index);
            if (!search.value(QStringLiteral("local")).toBool()) history->setSearch(search.value(QStringLiteral("key")).toString());
        }
        for (int index = 0; index < history->count(); ++index) {
            const QVariantMap shown = history->get(index);
            if (shown.value(QStringLiteral("rowId")) == row.value("rowId"))
                return !shown.value(QStringLiteral("local")).toBool() &&
                       shown.value(QStringLiteral("owner")) == QLatin1String("Alice") &&
                       shown.value(QStringLiteral("ownerId")) == alice;
        }
        return false;
    };
    Expect("her History rows show in his History panel, hers, with what branches them", WaitFor(inHistory, 5000));
    plan.clear();
    link.branchHistory(alice, row.value("rowId").toString());
    Expect("Branch on her History row: its inputs come from her", WaitFor([&] { return !plan.isEmpty(); }, 8000));
    OpenNext(tabs, plan);
    std::cout << "ROW " << row.value("rowId").toString().toStdString() << ' '
              << Md5(tabs.current()->tas()->baseScript()).toStdString() << std::endl;
    Expect("a new TAS of his from it (" + row.value("result").toString().toStdString() + ")",
           !tabs.current()->tas()->baseScript().isEmpty() && tabs.count() == 3);
    // her car, simulated here
    const auto hasCar = [&] {
        for (const QVariant &run : tabs.current()->viewer()->runOptions())
            if (run.toMap().value(QStringLiteral("id")).toString().startsWith(QLatin1String("ghost:together:")))
                return true;
        return false;
    };
    Expect("her car shows in his race view (simulated here)", WaitFor(hasCar, 20000));
    // lending
    session.lendTo(alice, true);
    Expect("he lends her his computer: her room's code reaches it",
           WaitFor([&] { return remote.roomLending().size() == 1; }, 10000));
    std::cout << "LEND " << remote.roomLending().value(0).toStdString() << std::endl;
    Process(500);
    Expect("nothing refused (" + refused.join(QStringLiteral("; ")).toStdString() + ")", refused.isEmpty());
    link.leave();
    Expect("he leaves: lending stops with it", remote.roomLending().isEmpty());
    // back: the session he left is offered again, and his TASes there are as he left them
    const QString invite2 = link.lastSession().value(QStringLiteral("invite")).toString();
    Expect("the session he left can be joined again", invite2 == invite);
    const QString mapKey = tabs.current()->tas()->mapKey();
    const int tasesBefore = static_cast<int>(tabs.library().tasesForMap(mapKey).size());
    const int tabsBefore = tabs.count();
    plan.clear();
    link.join(invite2);
    Expect("rejoining: the map is ready again", WaitFor([&] { return link.mapReady(); }, 20000));
    Process(500);
    Expect("and his tab on one of his TASes stays: no new TAS, nothing to choose",
           plan.isEmpty() && tabs.count() == tabsBefore &&
           static_cast<int>(tabs.library().tasesForMap(mapKey).size()) == tasesBefore &&
           link.lastSession().isEmpty());
    link.leave();
    Process(300);
    return failures == 0 ? 0 : 1;
}

// Alice (link): her tab on the replay's map, a session on it, her search; Bob in another process.
void Link(const QString &relayDir, const QString &packs, const QString &replay) {
    using namespace forevertas::app;
    AppPreferences::Instance().setPacksDirectory(packs);
    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    RemoteSearch remote;
    remote.setMemberName(QStringLiteral("Alice"));
    tabs.setRemoteSearch(&remote);
    TogetherLink link(tabs, &remote);
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &value) { plan = value; });
    tabs.prepareOpen(replay);
    WaitFor([&] { return !plan.isEmpty(); }, 30000);
    TabSession *const tab = tabs.tabAt(tabs.openPrepared(plan, QStringLiteral("new"), true));
    Expect("Alice's tab on the replay's map", tab != nullptr && tab->tas()->stored());
    if (tab == nullptr) return;
    link.start(QStringLiteral("Link test"), QString());
    TogetherSession &session = *link.session();
    const bool started = WaitFor([&] { return link.mapReady() && session.status() == Status::Connected; }, 20000);
    if (!started) std::cout << "     problem: " << link.problem().toStdString() << " / busy: " << link.busy().toStdString() << " / status " << static_cast<int>(session.status()) << " " << session.message().toStdString() << std::endl;
    if (!started) return;
    Expect("she starts a session on her tab's map (its run code made, the map rebuilt here too)", started &&
           QFileInfo::exists(link.mapFile()) && link.mapKey() == tab->tas()->mapKey());
    Expect("the others see her TAS", link.sharedCount() == 1);

    // Bob
    QTemporaryDir bobRoot;
    QProcess bob;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("FOREVERTAS_AUTORESTARTS_ROOT"), bobRoot.path());
    bob.setProcessEnvironment(environment);
    bob.setProcessChannelMode(QProcess::MergedChannels);
    QString bobMapKey, bobRow, bobRowHash, bobLend;
    QObject::connect(&bob, &QProcess::readyRead, [&] {
        while (bob.canReadLine()) {
            const QString line = QString::fromUtf8(bob.readLine()).trimmed();
            if (line.startsWith(QLatin1String("MAPKEY "))) bobMapKey = line.mid(7);
            else if (line.startsWith(QLatin1String("ROW "))) {
                bobRow = line.section(QLatin1Char(' '), 1, 1);
                bobRowHash = line.section(QLatin1Char(' '), 2, 2);
            } else if (line.startsWith(QLatin1String("LEND "))) bobLend = line.mid(5);
            else if (line.startsWith(QLatin1String("FAIL"))) ++failures;
            if (!line.startsWith(QLatin1String("QObject::")) && !line.isEmpty()) std::cout << "  bob| " << line.toStdString() << std::endl;
        }
    });
    bob.start(QCoreApplication::applicationFilePath(),
              {relayDir, QStringLiteral("link-guest"), packs, session.invite()});
    Expect("Bob joins", WaitFor([&] { return session.people()->rowCount() == 2; }, 15000));
    Expect("the map is the same map at his end (" + bobMapKey.toStdString() + ")",
           WaitFor([&] { return !bobMapKey.isEmpty(); }, 30000) && bobMapKey == link.mapKey());
    Expect("his TAS on it shows here", WaitFor([&] { return session.tases()->rowCount() >= 1; }, 10000));

    // her search: restarts of 40 attempts, each a History row
    SearchController *const search = tab->controller();
    search->setSimulationBackendId(QStringLiteral("optimized-cpu"));
    search->setRandomizeSeedsOnStart(true);
    search->setAutoRestartAttemptsEnabled(true);
    search->setAutoRestartAttempts(QStringLiteral("40"));
    search->startSearch();
    Expect("her search runs", WaitFor([&] { return search->running(); }, 20000));
    Expect("Bob lends to her: her room for lenders opens, its code is what his computer lends to, its machines "
           "for the session's map",
           WaitFor([&] { return !bobLend.isEmpty(); }, 50000) && remote.sessionRoomCode() == bobLend && !remote.open() &&
           remote.sessionMapKey() == link.mapKey() && !link.mapKey().isEmpty());
    // the row he branched is hers, inputs for inputs
    QString mine;
    for (const QVariant &value : tabs.historySessions(link.mapKey(), tab->tas()->id())) {
        const QString directory = value.toMap().value(QStringLiteral("directory")).toString();
        if (QFileInfo(directory).fileName() != bobRow.section(QLatin1Char(':'), 0, 0)) continue;
        const QVariantMap row = SearchSessionStore::Cycle(directory, bobRow.section(QLatin1Char(':'), 1).toULongLong());
        mine = SearchSessionStore::Inputs(directory, row.value(QStringLiteral("inputFile")).toString());
    }
    Expect("the History row Bob branched has her row's inputs", !mine.isEmpty() && Md5(mine) == bobRowHash);
    Expect("Bob leaves: gone from her session, her room closed", WaitFor([&] {
               return bob.state() == QProcess::NotRunning && session.people()->rowCount() == 1 && !remote.sessionRoomOpen();
           }, 15000));
    bob.waitForFinished(5000);
    Expect("Bob's checks passed", bob.state() == QProcess::NotRunning && bob.exitCode() == 0);
    if (bob.state() != QProcess::NotRunning) bob.kill();
    search->stopSearch();
    WaitFor([&] { return !search->running(); }, 20000);
    link.leave();
    Process(200);
}

// `wrangler dev` in the relay's folder, on a free port, with short waits (stopped with its children at the end).
struct LocalRelay {
    QProcess process;
    QTemporaryDir state;
    QString url;
    bool start(const QString &relative, int maxPeople) {
        const QString folder = QDir(relative).absolutePath();
        const QString wrangler = folder + QStringLiteral("/node_modules/wrangler/bin/wrangler.js");
        if (!QFileInfo::exists(wrangler)) return false;
        QTcpServer probe;
        probe.listen(QHostAddress::LocalHost, 0);
        const quint16 port = probe.serverPort();
        probe.close();
        process.setWorkingDirectory(folder);
        process.setProcessChannelMode(QProcess::MergedChannels);
#if defined(Q_OS_UNIX)
        process.setChildProcessModifier([] { setsid(); });   // (its own process group: stopped as one)
#endif
        process.start(QStringLiteral("node"),
                      {wrangler, QStringLiteral("dev"), QStringLiteral("--port"), QString::number(port),
                       QStringLiteral("--ip"), QStringLiteral("127.0.0.1"), QStringLiteral("--persist-to"), state.path(),
                       QStringLiteral("--var"), QStringLiteral("TOGETHER_AWAY_MS:1500"),
                       QStringLiteral("--var"), QStringLiteral("TOGETHER_EMPTY_MS:2500"),
                       QStringLiteral("--var"), QStringLiteral("TOGETHER_MAX_PEOPLE:%1").arg(maxPeople)});
        url = QStringLiteral("http://127.0.0.1:%1").arg(port);
        QNetworkAccessManager network;
        return WaitFor([&] {
            if (process.state() == QProcess::NotRunning) return true;
            QNetworkReply *reply = network.get(QNetworkRequest(QUrl(url)));
            WaitFor([&] { return reply->isFinished(); }, 2000);
            const bool up = reply->error() == QNetworkReply::NoError;
            reply->deleteLater();
            if (!up) Process(300);
            return up;
        }, 40000) && process.state() != QProcess::NotRunning;
    }
    ~LocalRelay() {
        if (process.state() == QProcess::NotRunning) return;
#if defined(Q_OS_UNIX)
        ::kill(-static_cast<pid_t>(process.processId()), SIGTERM);
#endif
        if (!process.waitForFinished(3000)) {
#if defined(Q_OS_UNIX)
            ::kill(-static_cast<pid_t>(process.processId()), SIGKILL);
#endif
            process.kill();
            process.waitForFinished(2000);
        }
    }
};

}  // namespace

int main(int argc, char **argv) {
    const bool linked = argc >= 3 && QByteArray(argv[2]).startsWith("link");
    if (linked && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    std::unique_ptr<QCoreApplication> application = linked ? std::make_unique<QGuiApplication>(argc, argv)
                                                           : std::make_unique<QCoreApplication>(argc, argv);
    if (linked) {
        // (each side its own settings and results)
        QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
        QCoreApplication::setApplicationName(QByteArray(argv[2]) == "link-guest" ? QStringLiteral("TogetherGuest")
                                                                                  : QStringLiteral("TogetherHost"));
        QStandardPaths::setTestModeEnabled(true);
        forevertas::app::AppSettings::Instance().clear();
    }
    if (argc >= 5 && QByteArray(argv[2]) == "link-guest")
        return LinkGuest(QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]));
    QTemporaryDir linkRoot;
    if (linked) qputenv("FOREVERTAS_AUTORESTARTS_ROOT", linkRoot.path().toUtf8());
    QCoreApplication::setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));   // (a lent machine runs the same)
    if (argc < 3) {
        std::cerr << "usage: forevertas-together-tests RELAY_DIR fanout|throttle|reconnect|limits|lending|rows|resume|untrusted "
                     "[PACKS APP]\n       forevertas-together-tests RELAY_DIR link PACKS REPLAY\n";
        return 2;
    }
    const QString mode = QString::fromLocal8Bit(argv[2]);
    if (qEnvironmentVariableIsSet("FTAS_TOGETHER_LOG")) forevertas::diagnostics::UseLogFile(stderr);
    QElapsedTimer total;
    total.start();
    std::unique_ptr<LocalRelay> relay;
    if (qEnvironmentVariableIsEmpty("FOREVERTAS_RELAY")) {
        relay = std::make_unique<LocalRelay>();
        if (!relay->start(QString::fromLocal8Bit(argv[1]), mode == QLatin1String("limits") ? 3 : 16)) {
            std::cout << relay->process.readAll().toStdString()
                      << "no local relay (the relay's folder needs `npm install`, and node): skipped\n";
            return 77;
        }
        qputenv("FOREVERTAS_RELAY", relay->url.toUtf8());
        std::cout << "relay: wrangler dev at " << relay->url.toStdString() << " (up in " << total.elapsed() << " ms)\n";
    }
    if (mode == QLatin1String("fanout")) Fanout();
    else if (mode == QLatin1String("throttle")) Throttle();
    else if (mode == QLatin1String("reconnect")) Reconnect();
    else if (mode == QLatin1String("limits")) Limits();
    else if (mode == QLatin1String("rows")) Rows();
    else if (mode == QLatin1String("untrusted")) Untrusted();
    else if (mode == QLatin1String("resume"))
        Resume(argc > 4 ? QString::fromLocal8Bit(argv[3]) : QString(), argc > 4 ? QString::fromLocal8Bit(argv[4]) : QString());
    else if (mode == QLatin1String("link") && argc > 4)
        Link(QDir(QString::fromLocal8Bit(argv[1])).absolutePath(), QString::fromLocal8Bit(argv[3]),
             QString::fromLocal8Bit(argv[4]));
    else if (mode == QLatin1String("lending"))
        Lending(argc > 4 ? QString::fromLocal8Bit(argv[3]) : QString(), argc > 4 ? QString::fromLocal8Bit(argv[4]) : QString());
    else {
        std::cerr << "no such mode\n";
        return 2;
    }
    std::cout << (failures == 0 ? "all passed" : std::to_string(failures) + " failed") << " ("
              << total.elapsed() / 1000.0 << " s)\n";
    return failures == 0 ? 0 : 1;
}
