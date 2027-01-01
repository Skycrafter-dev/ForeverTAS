#include "searches/window_clock_evidence.h"
#include "app/remote/remote_hub.h"

#include "app/network_ready.h"
#include "app/remote/keep_alive.h"
#include "app/remote/remote_codec.h"
#include "app/remote/ordered_wire.h"
#include "app/remote/search_capabilities.h"
#include "app/remote/remote_worker.h"
#include "app/remote/stop_drain.h"
#include "app/remote/window_share_ledger.h"
#include "diagnostics/diagnostics_log.h"
#include "mutations/input_event_formatter.h"
#include "searches/exact_replay_inputs.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QTimer>
#include <QWebSocket>
#include <QWebSocketServer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <optional>
#include <stdexcept>
#include <thread>

namespace forevertas::app::remote {

QUrl RelayUrl() {
    const QString relay = qEnvironmentVariable("FOREVERTAS_RELAY");
    return QUrl(relay.isEmpty() ? QStringLiteral("https://forevertas.tmtas.exchange") : relay);
}

namespace {

// The computers that search compare their map with this one's.
SearchRequest WithMapFingerprint(SearchRequest request) {
    if (!request.mapFingerprint) request.mapFingerprint = ReadMapFingerprint(request);
    return request;
}

// What a group's search hears when the connection to the relay is gone (never sent by the relay).
constexpr QLatin1String kRelayAway("relay-away");

// Bests machines report, each checked here before it counts: one at a time, on a thread of its own (the caller
// never waits for one). One that is not what it says never hides the others, and a machine that keeps making them up
// never hides the other machines'.
class BestChecks {
public:
    using Better = std::function<bool(const SearchLiveUpdate &, const SearchLiveUpdate &)>;
    // check: whether a best scores here what it says (none: taken as reported, checked later). accepted: it counts.
    // most: how many bests of one machine may wait.
    BestChecks(Better better, std::function<bool(const SearchLiveUpdate &)> check,
               std::function<void(const SearchLiveUpdate &)> accepted, std::size_t most)
        : better_(std::move(better)), check_(std::move(check)), accepted_(std::move(accepted)), most_(most) {}

    std::optional<SearchLiveUpdate> shown;   // the best that counts

    // A machine's bests wait apart from the others': however many it claims, theirs stay.
    void consider(const QString &machine, SearchLiveUpdate &&item) {
        if (shown && !better_(item, *shown)) return;
        Machine &from = machines_[machine];
        if (from.isRejected(item)) return;
        const auto at = std::find_if(from.waiting.begin(), from.waiting.end(),
                                     [&](const SearchLiveUpdate &other) { return better_(item, other); });
        from.waiting.insert(at, std::move(item));
        if (from.waiting.size() > most_) from.waiting.pop_back();
    }
    void advance() {
        if (checking_ && running_.valid() &&
            running_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            if (running_.get()) {
                if (!shown || better_(*checking_, *shown)) accept(std::move(*checking_));
            } else {
                diagnostics::Log("remote: a machine's best (%.17g) does not re-simulate here", checking_->bestScore);
                Machine &from = machines_[checkingFrom_];
                ++from.rejections;
                from.rejected = std::move(checking_);
            }
            checking_.reset();
        }
        if (checking_) return;
        const auto from = nextMachine();
        if (from == machines_.end()) return;
        SearchLiveUpdate next = std::move(from->second.waiting.front());
        from->second.waiting.pop_front();
        if (from->second.isRejected(next)) return;   // (the same one, sent again before it was checked)
        if (!check_) {
            accept(std::move(next));
            return;
        }
        checking_ = std::move(next);
        checkingFrom_ = from->first;
        running_ = std::async(std::launch::async, [check = check_, best = *checking_] {
            try {
                return check(best);
            } catch (const SearchCancelled &) {
                return false;
            } catch (const std::exception &error) {   // (inputs the simulation refuses)
                diagnostics::Log("remote: a machine's best could not be simulated here: %s", error.what());
                return false;
            }
        });
    }
    // A check still running ends first, then those waiting that beat what counts.
    void settle() {
        while (checking_ || nextMachine() != machines_.end()) {
            if (running_.valid()) running_.wait();
            advance();
        }
    }

private:
    struct Machine {
        std::deque<SearchLiveUpdate> waiting;       // best first, each better than what counts
        std::optional<SearchLiveUpdate> rejected;   // its last one that was not what it said
        std::size_t rejections = 0u;
        bool isRejected(const SearchLiveUpdate &item) const {
            return rejected && item.bestScore == rejected->bestScore &&
                    EncodeEvents(item.bestInputs) == EncodeEvents(rejected->bestInputs);
        }
    };
    // Whose best is checked next (end: none waits): the machine whose claims failed least often, then the best claim.
    // One that makes them up is only listened to while no other waits.
    std::map<QString, Machine>::iterator nextMachine() {
        auto next = machines_.end();
        for (auto at = machines_.begin(); at != machines_.end(); ++at) {
            Machine &machine = at->second;
            dropBeaten(machine);   // (this window's own finds raise what counts too)
            if (machine.waiting.empty()) continue;
            if (next == machines_.end() || machine.rejections < next->second.rejections ||
                (machine.rejections == next->second.rejections &&
                 better_(machine.waiting.front(), next->second.waiting.front())))
                next = at;
        }
        return next;
    }
    void dropBeaten(Machine &machine) {
        if (!shown) return;
        machine.waiting.erase(std::remove_if(machine.waiting.begin(), machine.waiting.end(),
                                             [&](const SearchLiveUpdate &other) { return !better_(other, *shown); }),
                              machine.waiting.end());
    }
    void accept(SearchLiveUpdate &&live) {
        shown = std::move(live);
        for (auto &[id, machine] : machines_) dropBeaten(machine);
        accepted_(*shown);
    }
    Better better_;
    std::function<bool(const SearchLiveUpdate &)> check_;
    std::function<void(const SearchLiveUpdate &)> accepted_;
    std::size_t most_;
    std::map<QString, Machine> machines_;
    std::optional<SearchLiveUpdate> checking_;
    QString checkingFrom_;
    std::future<bool> running_;
};

// A machine's count of attempts, within what one could be (its word: a made-up one must not overflow the sums).
// The relay bounds one machine's the same way.
constexpr double kMostPerMachineSecond = 1e7, kMostPerSecond = 1e11;
double Bounded(const QJsonValue &value, double most) {
    const double number = value.toDouble();
    return number > 0.0 ? std::min(number, most) : 0.0;   // (NaN: 0)
}

}  // namespace

RemoteHub::RemoteHub(QObject *parent) : QObject(parent) {}

RemoteHub::~RemoteHub() {
    std::lock_guard<std::mutex> guard(lock_);
    for (auto &[id, mailbox] : jobs_) {
        std::lock_guard<std::mutex> closing(mailbox->lock);
        mailbox->closed = true;
        mailbox->arrived.notify_all();
    }
}

quint16 RemoteHub::listen(quint16 port) {
    if (server_ == nullptr) {
        server_ = new QWebSocketServer(QStringLiteral("ForeverTAS"), QWebSocketServer::NonSecureMode, this);
        connect(server_, &QWebSocketServer::newConnection, this, &RemoteHub::accept);
    }
    if (!server_->isListening() && !server_->listen(QHostAddress::LocalHost, port)) {
        diagnostics::Log("remote: cannot listen for workers: %s", qUtf8Printable(server_->errorString()));
        return 0;
    }
    diagnostics::Log("remote: listening for workers on port %u", server_->serverPort());
    return server_->serverPort();
}

void RemoteHub::openRoom(const QUrl &relay) {
    closeRoom();
    if (network_ == nullptr) network_ = new QNetworkAccessManager(this);
    QNetworkRequest request(relay.resolved(QUrl(QStringLiteral("/rooms"))));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    QNetworkReply *reply = network_->post(request, QByteArray("{}"));
    opening_ = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, relay] {
        reply->deleteLater();
        opening_ = nullptr;
        const QJsonObject answer = QJsonDocument::fromJson(reply->readAll()).object();
        if (reply->error() != QNetworkReply::NoError || answer.value("code").toString().isEmpty()) {
            const QString why = reply->error() != QNetworkReply::NoError ? reply->errorString()
                                                                         : QStringLiteral("the relay gave no room");
            diagnostics::Log("remote: no room: %s", qUtf8Printable(why));
            emit roomFailed(why);
            return;
        }
        const QString code = answer.value("code").toString();
        QUrl url = relay.resolved(QUrl(QStringLiteral("/rooms/%1/client").arg(code)));
        url.setScheme(relay.scheme() == QLatin1String("http") ? QStringLiteral("ws") : QStringLiteral("wss"));
        roomSecret_ = answer.value("secret").toString();
        url.setQuery(QStringLiteral("secret=") + roomSecret_);
        connectRelay(url, code);
    });
}

void RemoteHub::openGroup(const QUrl &clientUrl) {
    closeRoom();
    groupMode_ = true;
    groupSearchProtocol_ = 0;
    groupOrderedWire_ = false;
    connectRelay(clientUrl, QString());
}

// The socket to a room (code: its pairing code) or to a group (code empty).
void RemoteHub::connectRelay(const QUrl &url, const QString &code) {
    releaseRelay();
    room_ = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    connect(room_, &QWebSocket::connected, this, [this, code] {
        if (code.isEmpty()) {
            groupOpen_ = true;
            diagnostics::Log("remote: group connected");
            // connected again while a search runs: it carries on (the relay keeps it a while)
            QString search;
            {
                std::lock_guard<std::mutex> guard(lock_);
                if (!groupSearchRequiresCapabilities_) search = groupSearch_;
            }
            if (!search.isEmpty())
                room_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                        {"type", "search"}, {"id", search}, {"resume", true}}).toJson(QJsonDocument::Compact)));
            emit groupChanged(true);
            return;
        }
        roomCode_ = code;
        diagnostics::Log("remote: room %s open", qUtf8Printable(code));
        emit roomChanged(code);
    });
    connect(room_, &QWebSocket::textMessageReceived, this, &RemoteHub::roomMessage);
    KeepAlive(room_, code.isEmpty());
    QWebSocket *const socket = room_;
    connect(room_, &QWebSocket::disconnected, this, [this, socket, code] {
        if (room_ != socket) return;
        diagnostics::Log("remote: %s closed (%s)", code.isEmpty() ? "group" : "room",
                         qUtf8Printable(socket->closeReason()));
        socket->deleteLater();
        room_ = nullptr;
        relayGone(true);
    });
    WhenNetworkReady(room_, [room = room_, url] { room->open(url); });
}

// The connection to the relay is over: its machines have left, a group's search hears of it. Told (roomChanged,
// groupChanged) if it had been open, or always.
void RemoteHub::relayGone(bool alwaysTell) {
    QStringList through;
    {
        std::lock_guard<std::mutex> guard(lock_);
        for (const auto &[id, worker] : workers_)
            if (worker.socket == nullptr) through << id;
    }
    for (const QString &id : through) left(id);
    if (!groupMode_) {
        const bool open = !roomCode_.isEmpty();
        roomCode_.clear();
        if (open || alwaysTell) emit roomChanged(QString());
        return;
    }
    const bool open = groupOpen_;
    groupOpen_ = false;
    groupSearchProtocol_ = 0;
    groupOrderedWire_ = false;
    groupMachines_ = 0;
    std::shared_ptr<Mailbox> mailbox;
    bool ends;
    {
        std::lock_guard<std::mutex> guard(lock_);
        mailbox = groupMailbox_;
        ends = groupSearchRequiresCapabilities_;
    }
    if (mailbox) {
        // (a negotiated search ends with its connection; another waits for it, no machine counted meanwhile)
        std::lock_guard<std::mutex> guard(mailbox->lock);
        if (ends) mailbox->closed = true;
        else mailbox->messages.push_back(QJsonObject{{"event", kRelayAway}});
        mailbox->arrived.notify_all();
    }
    if (open || alwaysTell) emit groupChanged(false);
}

// Lets go of the socket to the relay, whatever it is doing: nothing of it is heard any more, and it closes by itself.
void RemoteHub::releaseRelay() {
    QWebSocket *const socket = room_;
    if (socket == nullptr) return;
    room_ = nullptr;
    socket->disconnect(this);
    if (socket->state() == QAbstractSocket::ConnectedState) {
        connect(socket, &QWebSocket::disconnected, socket, &QObject::deleteLater);
        socket->close();
        QTimer::singleShot(5000, socket, [socket] {   // (a relay that does not answer the closing)
            socket->abort();
            socket->deleteLater();
        });
    } else {
        socket->abort();
        socket->deleteLater();
    }
    relayGone(false);
}

void RemoteHub::closeRoom() {
    if (QNetworkReply *const reply = opening_) {
        // (a room asked for and not there yet: whatever the relay answers is not opened; it forgets the room)
        opening_ = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    releaseRelay();
}

QString RemoteHub::roomCode() const {
    return roomCode_;
}

QStringList RemoteHub::workers() const {
    std::lock_guard<std::mutex> guard(lock_);
    QStringList ids;
    for (const auto &[id, worker] : workers_)
        if (!worker.hello.isEmpty()) ids << id;
    return ids;
}

QJsonObject RemoteHub::workerHello(const QString &id) const {
    std::lock_guard<std::mutex> guard(lock_);
    const auto found = workers_.find(id);
    return found == workers_.end() ? QJsonObject{} : found->second.hello;
}

void RemoteHub::accept() {
    while (QWebSocket *socket = server_->nextPendingConnection()) {
        const QString id = QStringLiteral("local-%1").arg(nextLocal_++);
        joined(id, socket);
        connect(socket, &QWebSocket::textMessageReceived, this, [this, id](const QString &text) {
            received(id, QJsonDocument::fromJson(text.toUtf8()).object());
        });
        connect(socket, &QWebSocket::disconnected, this, [this, id, socket] {
            left(id);
            socket->deleteLater();
        });
    }
}

void RemoteHub::joined(const QString &workerId, QWebSocket *socket) {
    std::lock_guard<std::mutex> guard(lock_);
    workers_[workerId] = Worker{socket, {}};
}

void RemoteHub::roomMessage(const QString &text) {
    if (text == QLatin1String("pong")) return;
    const QJsonObject envelope = QJsonDocument::fromJson(text.toUtf8()).object();
    const QString event = envelope.value("event").toString();
    if (groupMode_) {
        if (event == QLatin1String("searchCapabilities") ||
            envelope.value("type") == QLatin1String("searchCapabilities")) {
            groupOrderedWire_ = envelope.value("orderedWire").toBool();
            groupSearchProtocol_ = envelope.value("protocol").toInt();
            return;
        }
        if (event == QLatin1String("ordered-worker") || event == QLatin1String("ordered-event") ||
            event == QLatin1String("ordered-left")) {
            const QString search = envelope.value("search").toString();
            const QString worker = envelope.value("worker").toString();
            if (worker.isEmpty() || search.isEmpty()) return;
            {
                std::lock_guard<std::mutex> guard(lock_);
                if (!groupOrderedSearch_ || search != groupSearch_) return;
                if (event == QLatin1String("ordered-worker")) {
                    const auto hello = envelope.value("hello").toObject();
                    if (hello.value("version").toString() != QCoreApplication::applicationVersion()) return;
                    workers_.try_emplace(worker, Worker{nullptr, hello, search});
                } else {
                    const auto it = workers_.find(worker);
                    if (it == workers_.end() || it->second.brokerSearch != search) return;
                }
            }
            if (event == QLatin1String("ordered-event")) {
                received(worker, envelope.value("message").toObject());
                return;
            }
            if (event == QLatin1String("ordered-left")) left(worker);
        }
        // a group's events, for the search running on it
        if (event == QLatin1String("machines")) groupMachines_ = envelope.value("count").toInt();
        std::shared_ptr<Mailbox> mailbox;
        {
            std::lock_guard<std::mutex> guard(lock_);
            // (what is still said of a search before this one, its end above all, is not this one's)
            if (const QJsonValue of = envelope.value("search"); of.isString() && of.toString() != groupSearch_) return;
            mailbox = groupMailbox_;
        }
        if (mailbox && event != kRelayAway) {
            std::lock_guard<std::mutex> guard(mailbox->lock);
            mailbox->messages.push_back(envelope);
            mailbox->arrived.notify_all();
        }
        return;
    }
    const QString worker = envelope.value(event.isEmpty() ? "from" : "worker").toString();
    if (worker.isEmpty()) return;
    if (event == QLatin1String("joined")) {
        joined(worker, nullptr);
    } else if (event == QLatin1String("left")) {
        left(worker);
    } else if (event.isEmpty()) {
        received(worker, envelope.value("message").toObject());
    }
}

void RemoteHub::received(const QString &workerId, const QJsonObject &message) {
    const QString type = message.value("type").toString();
    if (type == QLatin1String("hello")) {
        // the same ForeverTAS on both sides: a search must run the same everywhere
        const QString version = QCoreApplication::applicationVersion();
        if (message.value("version").toString() != version) {
            send(workerId, QJsonObject{{"type", "error"},
                                       {"message", QStringLiteral("this machine runs ForeverTAS %1; the client runs %2")
                                                           .arg(message.value("version").toString(), version)}});
            diagnostics::Log("remote: %s refused: ForeverTAS %s", qUtf8Printable(workerId),
                             qUtf8Printable(message.value("version").toString()));
            return;
        }
        {
            std::lock_guard<std::mutex> guard(lock_);
            const auto found = workers_.find(workerId);
            if (found == workers_.end()) return;
            found->second.hello = message;
        }
        diagnostics::Log("remote: %s joined (%s)", qUtf8Printable(workerId),
                         qUtf8Printable(QString::fromUtf8(QJsonDocument(message.value("gpus").toArray()).toJson(
                                 QJsonDocument::Compact))));
        emit workersChanged();
        return;
    }
    std::shared_ptr<Mailbox> mailbox;
    {
        std::lock_guard<std::mutex> guard(lock_);
        const QString job = message.value("job").toString();
        const auto found = jobs_.find(job);
        const auto assigned = jobWorkers_.find(job);
        if (found == jobs_.end() || assigned == jobWorkers_.end() || assigned->second != workerId) return;
        mailbox = found->second;
    }
    std::lock_guard<std::mutex> guard(mailbox->lock);
    mailbox->messages.push_back(message);
    mailbox->arrived.notify_all();
}

void RemoteHub::left(const QString &workerId) {
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (workers_.erase(workerId) == 0) return;
        for (const auto &[job, worker] : jobWorkers_) {
            if (worker != workerId) continue;
            const auto mailbox = jobs_.find(job);
            if (mailbox == jobs_.end()) continue;
            std::lock_guard<std::mutex> closing(mailbox->second->lock);
            mailbox->second->closed = true;
            mailbox->second->arrived.notify_all();
        }
    }
    diagnostics::Log("remote: %s left", qUtf8Printable(workerId));
    emit workersChanged();
}

void RemoteHub::send(const QString &workerId, const QJsonObject &message) {
    QMetaObject::invokeMethod(this, [this, workerId, message] {
        QWebSocket *direct = nullptr;
        QString brokerSearch;
        {
            std::lock_guard<std::mutex> guard(lock_);
            const auto found = workers_.find(workerId);
            if (found == workers_.end()) return;
            direct = found->second.socket;
            brokerSearch = found->second.brokerSearch;
        }
        if (!brokerSearch.isEmpty() && room_ != nullptr) {
            room_->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
                    {"type", "ordered-command"}, {"search", brokerSearch}, {"worker", workerId},
                    {"message", message}}).toJson(QJsonDocument::Compact)));
        } else if (direct != nullptr) {
            direct->sendTextMessage(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
        } else if (room_ != nullptr) {
            room_->sendTextMessage(QString::fromUtf8(
                    QJsonDocument(QJsonObject{{"to", workerId}, {"message", message}}).toJson(QJsonDocument::Compact)));
        }
    }, Qt::QueuedConnection);
}

void RemoteHub::sendRelay(const QJsonObject &message) {
    QMetaObject::invokeMethod(this, [this, message] {
        const bool required = message.value("job").toObject().contains("requiresSearch");
        const bool ordered = message.value("job").toObject().value("orderedWire").toBool();
        if (required && (room_ == nullptr || groupSearchProtocol_ != kSearchProtocol || (ordered && !groupOrderedWire_))) {
            std::shared_ptr<Mailbox> mailbox;
            {
                std::lock_guard<std::mutex> guard(lock_);
                mailbox = groupMailbox_;
            }
            if (mailbox) {
                std::lock_guard<std::mutex> guard(mailbox->lock);
                mailbox->closed = true;
                mailbox->arrived.notify_all();
            }
            return;
        }
        if (room_ != nullptr) room_->sendTextMessage(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    }, Qt::QueuedConnection);
}

namespace {

// A remote best, simulated here on exact physics: its state, snapshot and
// timeline, and proof of the worker's score (nullopt: it does not score so).
std::optional<SearchResult> Rebuilt(const SearchRequest &request, const std::vector<SandboxInputEvent> &inputs,
                                    double score, const RemoteOutcome *extended = nullptr,
                                    const SearchRunControl *searchControl = nullptr) {
    SearchRunControl loaded;
    loaded.reuseLoadedSandbox = true;   // (the map stays loaded from one check to the next)
    std::optional<SearchResult> rebuilt;
    if (extended != nullptr) {
        // Keep the original passes for their scoring-window/geometry setup.
        // This is a replay of the concrete inputs, not another mutation.
        loaded.sampleBestTimeline = !searchControl || searchControl->sampleBestTimeline;
        loaded.sampleImprovementTimelines = false;
        if (searchControl) {
            loaded.cancellationRequested = searchControl->cancellationRequested;
            loaded.evaluationEndTimeLimitMs = searchControl->evaluationEndTimeLimitMs;
        }
        if (request.condition && request.condition->WindowsUseAttemptContext() &&
            !request.condition->UsesLastImprovementState()) {
            const bool mutation = extended->winnerSource == SearchWinnerSource::Mutation;
            if (mutation != extended->winningIterationIndex.has_value()) return std::nullopt;
            if (mutation && *extended->winningIterationIndex == UINT64_MAX) return std::nullopt;
            loaded.verifyWindowOrdinal = mutation ? *extended->winningIterationIndex + 1u : 0u;
            if (AttemptWindowNeedsClock(request)) {
                const auto &w=extended->windowClock;
                if (!w || w->ordinal!=*loaded.verifyWindowOrdinal || w->batch!=IsGpuBackend(request.backend))
                    throw std::runtime_error("remote: no original clock receipt for this attempt and device");
                loaded.verifyWindowClock=w;
            }
        }
        try {
            rebuilt = ReplayExactSearchInputs(request, inputs, loaded);
        } catch (const NoEligibleEvaluation &) {
            return std::nullopt;
        }
    } else {
        const InputScriptParseResult parsed = ParseInputScript(FormatInputScript(inputs));
        if (!parsed) return std::nullopt;
        SearchRequest check = request;
        check.remoteDevice.clear();
        check.baseInputCommands = parsed.commands;
        rebuilt = EvaluateBaseline(check, &loaded);
    }
    if (!rebuilt || rebuilt->bestScore != score) return std::nullopt;
    if (extended != nullptr && (!extended->hasScoringMetadata ||
        rebuilt->bestEvaluationTimeMs != extended->bestEvaluationTimeMs ||
        rebuilt->objectiveScores != extended->objectiveScores ||
        rebuilt->metricValues != extended->metricValues)) return std::nullopt;
    rebuilt->bestInputs = inputs;
    return rebuilt;
}

}  // namespace

SearchResult RemoteHub::runOnWorker(const QString &id, const SearchRequest &request, const SearchRunControl *control) {
    const bool needsExtended = RequestNeedsExtendedSearch(request);
    const bool ordered = request.condition && request.condition->UsesLastImprovementState();
    const bool createCoordinator = ordered && (!control || !control->leaseOrderedCpuAttempt);
    auto mailbox = std::make_shared<Mailbox>();
    QString job;
    {
        std::lock_guard<std::mutex> guard(lock_);
        const auto worker = workers_.find(id);
        if (worker == workers_.end())
            throw std::runtime_error("remote: worker " + id.toStdString() + " is not connected");
        if (needsExtended) {
            const auto missing = MissingSearchCapabilities(worker->second.hello.value("searchCapabilities").toObject(),
                                                           SearchRequirements(request));
            if (!worker->second.hello.value(kExtendedSearchFeature).toBool() || !missing.isEmpty())
                throw std::runtime_error("remote: this worker needs the updated search-families protocol for " +
                                         missing.join(QStringLiteral(", ")).toStdString());
        }
        if (!createCoordinator) {
            job = QStringLiteral("job-%1").arg(nextJob_++);
            jobs_[job] = mailbox;
            jobWorkers_[job] = id;
        }
    }
    if (createCoordinator) {
        const SearchDevice device{request.backend, 1u, false, id.toStdString()};
        return RunSearchOnDevices(request, {device}, [this, &id](const SearchRequest &work, const SearchRunControl *share) {
            return runOnWorker(id, work, share);
        }, control);
    }
    struct Forget {
        RemoteHub *hub;
        QString worker;
        QString job;
        bool sent = false;
        bool finished = false;
        ~Forget() {
            if (sent && !finished)
                hub->send(worker, QJsonObject{{"type", "cancel"}, {"job", job}});
            std::lock_guard<std::mutex> guard(hub->lock_);
            hub->jobs_.erase(job);
            hub->jobWorkers_.erase(job);
        }
    } forget{this, id, job};

    QFile replay(QString::fromStdString(request.replayPath));
    if (!replay.open(QIODevice::ReadOnly)) throw std::runtime_error("remote: cannot read the replay to send");
    const QByteArray replayBytes = replay.readAll();
    const bool claimBlocks = !needsExtended || (control && control->claimIterations);
    std::optional<WindowShareLedger> windowLedger;
    if (!ordered && request.condition && request.condition->WindowsUseAttemptContext())
        windowLedger.emplace(control ? control->iterationLimit : std::nullopt,
                             control ? control->iterationIndexOffset : 0u,
                             control ? control->iterationIndexStride : 1u, claimBlocks);
    if (ordered && (claimBlocks || !control->attemptCompleted))
        throw std::invalid_argument("remote: no authoritative ordered coordinator");
    QJsonObject work{{"type", "job"},
                     {"job", job},
                     {"request", EncodeRequest(WithMapFingerprint(request))},
                     {"share", EncodeShare(control != nullptr ? *control : SearchRunControl{})},
                     {"packs", RemoteWorker::PackHashes(QString::fromStdString(request.packDirectory))},
                     {"replayName", QFileInfo(replay).fileName()},
                     {"replay", QString::fromLatin1(replayBytes.toBase64())}};
    if (needsExtended) {
        if (!ordered && request.condition && request.condition->WindowsUseAttemptContext()) work.insert("windowShare", true);
        work.insert("ordered", ordered);
        work.insert("claimBlocks", claimBlocks);
    }
    send(id, work);
    forget.sent = true;

    RemoteStopDrain drain;
    std::optional<OrderedCpuAttempt> activeLease;
    std::optional<SearchLiveUpdate> orderedSeed;
    bool gotSeed = false;
    // Someone else's machine: a best it shows while it searches is simulated here before it counts (its result is in
    // any case). Not when the score hangs on the moment the machine tried it (it sends that with its result only).
    std::optional<BestChecks> liveChecks;
    if (checksLiveBests_ && control != nullptr && control->liveChanged && !ordered &&
        !(request.condition && AttemptWindowNeedsClock(request)))
        liveChecks.emplace(
                [control](const SearchLiveUpdate &candidate, const SearchLiveUpdate &incumbent) {
                    return control->preferLive ? control->preferLive(candidate, incumbent)
                                               : candidate.bestScore > incumbent.bestScore;
                },
                [&request, control, needsExtended](const SearchLiveUpdate &live) {
                    RemoteOutcome evidence;
                    evidence.winnerSource = live.winnerSource;
                    evidence.winningIterationIndex = live.winningIterationIndex;
                    evidence.bestEvaluationTimeMs = live.bestEvaluationTimeMs;
                    evidence.objectiveScores = live.objectiveScores;
                    evidence.metricValues = live.metricValues;
                    evidence.hasScoringMetadata = true;
                    SearchRunControl checking;
                    checking.sampleBestTimeline = false;
                    checking.cancellationRequested = control->cancellationRequested;
                    checking.evaluationEndTimeLimitMs = control->evaluationEndTimeLimitMs;
                    return Rebuilt(request, live.bestInputs, live.bestScore, needsExtended ? &evidence : nullptr,
                                   &checking).has_value();
                },
                control->liveChanged, 16u);
    const auto requestStop = [&] {
        if (control == nullptr) return;
        const bool cancel = control->cancellationRequested && control->cancellationRequested();
        const bool stop = control->stopRequested && control->stopRequested();
        switch (drain.Poll(RemoteStopDrain::Clock::now(), stop, cancel)) {
        case RemoteStopDrain::Action::SendStop:
            send(id, QJsonObject{{"type", "stop"}, {"job", job}});
            break;
        case RemoteStopDrain::Action::SendCancel:
            send(id, QJsonObject{{"type", "cancel"}, {"job", job}});
            forget.finished = true; // cancellation is already in flight
            break;
        case RemoteStopDrain::Action::StopExpired:
            // We won't answer further claims after removing this mailbox.
            // Wake the lender if it is waiting for one of those grants.
            send(id, QJsonObject{{"type", "cancel"}, {"job", job}});
            forget.finished = true;
            if (liveChecks) liveChecks->settle();   // (its result comes too late: its best so far still counts)
            throw std::runtime_error("remote: the worker did not finish in time after stopping");
        case RemoteStopDrain::Action::CancelExpired:
            // Same end as a prompt cancellation: the local worker keeps its
            // latest completed result; a late job reply is no longer needed.
            throw SearchCancelled();
        case RemoteStopDrain::Action::None:
            break;
        }
    };
    std::optional<std::vector<SandboxInputEvent>> offered;
    auto lastOffer = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    while (true) {
        if (liveChecks) liveChecks->advance();
        requestStop();
        std::deque<QJsonObject> messages;
        bool disconnected;
        {
            std::unique_lock<std::mutex> guard(mailbox->lock);
            mailbox->arrived.wait_for(guard, std::chrono::milliseconds(20),
                                      [&] { return mailbox->closed || !mailbox->messages.empty(); });
            messages.swap(mailbox->messages);
            disconnected = messages.empty() && mailbox->closed;
        }
        if (disconnected) {
            requestStop();
            if (drain.cancelling()) throw SearchCancelled();
            if (liveChecks) liveChecks->settle();
            throw std::runtime_error("remote: the worker left");
        }
        for (const QJsonObject &message : messages) {
            requestStop();
            const QString type = message.value("type").toString();
            if (type == QLatin1String("ordered-seed") || type == QLatin1String("ordered-attempt")) {
                if (!ordered) throw std::runtime_error("remote: unexpected ordered scoring row");
                const bool seed = type == QLatin1String("ordered-seed");
                const auto value = message.value("row");
                std::optional<SearchLiveUpdate> row;
                if (!value.isNull()) row = DecodeOrderedSample(value, request);
                if (seed) {
                    if (gotSeed || (row && row->winnerSource != SearchWinnerSource::Baseline))
                        throw std::runtime_error("remote: invalid ordered seed");
                    gotSeed = true;
                    orderedSeed = row;
                    control->attemptCompleted(std::nullopt, std::move(row));
                } else {
                    if (!activeLease || activeLease->id != OrderedInteger(message.value("id")) ||
                        activeLease->epoch != OrderedInteger(message.value("epoch")) ||
                        (row && (row->winnerSource != SearchWinnerSource::Mutation ||
                                 row->winningIterationIndex != activeLease->id)))
                        throw std::runtime_error("remote: ordered scoring row does not match the outstanding lease");
                    control->attemptCompleted(activeLease->id, std::move(row));
                    activeLease.reset();
                }
            } else if (type == QLatin1String("ordered-claim")) {
                if (!ordered || !gotSeed || activeLease) throw std::runtime_error("remote: invalid ordered claim");
                if (!drain.cancelling()) activeLease = control->leaseOrderedCpuAttempt();
                send(id, QJsonObject{{"type", "ordered-lease"}, {"job", job},
                                     {"lease", activeLease ? QJsonValue(EncodeOrderedLease(*activeLease)) : QJsonValue()}});
            } else if (type == QLatin1String("claim")) {
                const double amount = OrderedNumber(message.value("count"));
                if (!claimBlocks || amount < 1.0 || amount > std::numeric_limits<std::uint32_t>::max() ||
                    amount != std::trunc(amount)) throw std::runtime_error("remote: invalid candidate claim");
                const auto count = static_cast<std::uint32_t>(amount);
                const std::uint64_t first =
                        control != nullptr && control->claimIterations ? control->claimIterations(count) : 0u;
                if (windowLedger) windowLedger->Granted(first,count);
                send(id, QJsonObject{{"type", "claimed"}, {"job", job}, {"count", static_cast<double>(count)},
                                     {"first", QString::number(first)}});
            } else if (type == QLatin1String("live")) {
                if (control == nullptr || !control->liveChanged) continue;
                std::optional<SearchLiveUpdate> live;
                try {
                    live = DecodeLive(message.value("live").toObject());
                } catch (const std::exception &error) {
                    diagnostics::Log("remote: %s sent a best that makes no sense: %s", qUtf8Printable(id), error.what());
                    continue;
                }
                if (liveChecks) liveChecks->consider(QString(), std::move(*live));
                else control->liveChanged(*live);
            } else if (type == QLatin1String("progress")) {
                // the worker's own stages (loading the map, calibrating): the same app, the same stages
                const int stage = message.value("stage").toInt(-1);
                if (control != nullptr && control->progressChanged && stage >= 0 &&
                    (stage <= static_cast<int>(SearchProgressStage::ExactRebuild) ||
                     stage == static_cast<int>(SearchProgressStage::WaitingForGpuMemory))) {
                    control->progressChanged({static_cast<SearchProgressStage>(stage),
                                              message.value("completed").toString().toULongLong(),
                                              message.value("total").toString().toULongLong()});
                }
            } else if (type == QLatin1String("statistics")) {
                if (control != nullptr && control->statisticsChanged) {
                    SearchStatisticsUpdate statistics;
                    statistics.iterations = message.value("iterations").toString().toULongLong();
                    statistics.elapsed = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                            std::chrono::nanoseconds(message.value("elapsed").toString().toLongLong()));
                    control->statisticsChanged(statistics);
                }
            } else if (type == QLatin1String("error")) {
                forget.finished = true;
                if (drain.cancelling()) throw SearchCancelled();
                const QString kind = message.value("kind").toString();
                if (kind == QLatin1String("no-eligible")) {
                    if (windowLedger) {
                        const auto a=message.value("attemptWindowCounts").toArray();
                        if(a.size()!=3) throw std::runtime_error("remote: missing attempt-window counts");
                        std::uint64_t counts[3]{};
                        for(int i=0;i<3;++i) {
                            bool ok=false; counts[i]=a[i].toString().toULongLong(&ok);
                            if(!ok) throw std::runtime_error("remote: invalid attempt-window count");
                        }
                        windowLedger->Finish(counts[0],std::nullopt,drain.stopping());
                        throw NoEligibleEvaluation(AttemptWindowCounts{counts[0],counts[1],counts[2]});
                    }
                    throw NoEligibleEvaluation();
                }
                if (kind == QLatin1String("cancelled")) throw SearchCancelled();
                throw std::runtime_error("remote worker: " + message.value("message").toString().toStdString());
            } else if (type == QLatin1String("result")) {
                forget.finished = true;
                if (drain.cancelling()) throw SearchCancelled();
                const RemoteOutcome outcome = DecodeResult(message.value("result").toObject(), needsExtended);
                if (windowLedger)
                    windowLedger->Finish(outcome.iterations,outcome.winningIterationIndex,drain.stopping());
                std::optional<SearchResult> rebuilt;
                if (ordered) {
                    if (!orderedSeed || (activeLease && !(control->stopRequested && control->stopRequested())))
                        throw std::runtime_error("remote: ordered worker finished an incomplete job");
                    // A worker's private best is not the pool's winner. Keep a
                    // real seeded snapshot with its accounting; the coordinator
                    // replays the admitted winner under its original lease.
                    RemoteOutcome seed;
                    seed.bestEvaluationTimeMs = orderedSeed->bestEvaluationTimeMs;
                    seed.objectiveScores = orderedSeed->objectiveScores;
                    seed.metricValues = orderedSeed->metricValues;
                    seed.hasScoringMetadata = true;
                    rebuilt = Rebuilt(request, orderedSeed->bestInputs, orderedSeed->bestScore, &seed, control);
                } else {
                    rebuilt = Rebuilt(request, outcome.bestInputs, outcome.bestScore,
                                      needsExtended ? &outcome : nullptr, control);
                }
                if (!rebuilt) {
                    throw std::runtime_error(needsExtended
                            ? "remote: exact replay disagrees with the worker's score, scoring time, or metrics"
                            : "remote: the worker's best does not score " + std::to_string(outcome.bestScore) + " here");
                }
                SearchResult result = std::move(*rebuilt);
                if (!ordered) {
                    result.winnerSource = outcome.winnerSource;
                    result.winningIterationIndex = outcome.winningIterationIndex;
                    result.winningMutationCount = outcome.winningMutationCount;
                    result.bestInputs = outcome.bestInputs;
                }
                result.iterations = outcome.iterations;
                result.evaluatorCalls = outcome.evaluatorCalls;
                result.mutationImprovementCount = outcome.mutationImprovementCount;
                result.totalMutationCount = outcome.totalMutationCount;
                result.elapsed = outcome.elapsed;
                result.lastImprovementElapsed = outcome.lastImprovementElapsed;
                result.windowClock = outcome.windowClock;
                return result;
            }
        }
        // A shared best to start from (pushed: the worker never waits for it).
        // A stopping worker does not need another baseline.
        if (control != nullptr && !drain.stopping()) {
            const auto now = std::chrono::steady_clock::now();
            if (control->promotedBaselineInputs && now - lastOffer > std::chrono::milliseconds(100)) {
                lastOffer = now;
                std::optional<std::vector<SandboxInputEvent>> offer = control->promotedBaselineInputs();
                const bool changed = offer.has_value() != offered.has_value() ||
                                     (offer && EncodeEvents(*offer) != EncodeEvents(*offered));
                if (changed) {
                    QJsonObject message{{"type", "baseline"}, {"job", job}};
                    if (offer) message.insert("inputs", EncodeEvents(*offer));
                    send(id, message);
                    offered = std::move(offer);
                }
            }
        }
    }
}


SearchResult RemoteHub::runOnOrderedGroup(const SearchRequest &request, const SearchRunControl *control) {
    if (const char *why = LastImprovementSearchRestriction(request, true)) throw std::invalid_argument(why);
    const bool independent = request.condition && request.condition->WindowsUseAttemptContext() &&
                             !request.condition->UsesLastImprovementState();
    const SearchRunControl defaults{};
    if (independent && !control) control = &defaults;
    if (!independent && (!control || !control->leaseOrderedCpuAttempt)) {
        const SearchDevice virtualGroup{PhysicsBackend::OptimizedCpu, 1u, false, "ordered-broker"};
        return RunSearchOnDevices(request, {virtualGroup}, [this](const SearchRequest &work, const SearchRunControl *share) {
            return runOnOrderedGroup(work, share);
        }, control);
    }
    const auto stopped = [control] { return control->stopRequested && control->stopRequested(); };
    const auto cancelled = [control] { return control->cancellationRequested && control->cancellationRequested(); };
    const auto negotiates = [this] { return groupSearchProtocol_ == kSearchProtocol && groupOrderedWire_; };
    const auto negotiationDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!negotiates() && !stopped() && !cancelled() && std::chrono::steady_clock::now() < negotiationDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (cancelled() || stopped()) throw SearchCancelled();
    if (!negotiates())
        throw std::runtime_error("remote: the broker must negotiate protocol 2 orderedWire for lastImprovementCar");

    QFile replay(QString::fromStdString(request.replayPath));
    if (!replay.open(QIODevice::ReadOnly)) throw std::runtime_error("remote: cannot read the replay to send");
    const auto requirements = SearchRequirements(request);
    const QString search = QString::fromLatin1(
            QByteArray::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0') +
            QByteArray::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0'));
    const auto mailbox = std::make_shared<Mailbox>();
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (groupMailbox_) throw std::runtime_error("remote: this broker connection already has a search");
        groupMailbox_ = mailbox;
        groupSearch_ = search;
        groupSearchRequiresCapabilities_ = groupOrderedSearch_ = true;
    }
    struct ReleaseReservation {
        RemoteHub *hub;
        QString search;
        ~ReleaseReservation() {
            hub->sendRelay(QJsonObject{{"type", "stop"}, {"search", search}});
            std::lock_guard<std::mutex> guard(hub->lock_);
            for (auto it = hub->workers_.begin(); it != hub->workers_.end();) {
                if (it->second.brokerSearch == search) it = hub->workers_.erase(it);
                else ++it;
            }
            hub->groupMailbox_.reset();
            hub->groupSearch_.clear();
            hub->groupSearchRequiresCapabilities_ = hub->groupOrderedSearch_ = false;
        }
    } release{this, search};
    SearchRequest shared = WithMapFingerprint(request);
    shared.remoteDevice.clear();
    const QJsonObject brokerJob{{"version", QCoreApplication::applicationVersion()},
                                {"requiresSearch", requirements}, {"orderedWire", true},
                                {"packs", RemoteWorker::PackHashes(QString::fromStdString(request.packDirectory))},
                                {"request", EncodeRequest(shared)}, {"replayName", QFileInfo(replay).fileName()},
                                {"replay", QString::fromLatin1(replay.readAll().toBase64())}};
    sendRelay(QJsonObject{{"type", "search"}, {"id", search}, {"job", brokerJob}});
    if (control->progressChanged) control->progressChanged({SearchProgressStage::WaitingForGroupMachines, 0u, 0u});
    std::map<QString, SearchDevice> assignments;
    const auto reservationDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    std::optional<std::chrono::steady_clock::time_point> firstAssignment;
    do {
        if (cancelled() || stopped()) throw SearchCancelled();
        std::deque<QJsonObject> events;
        {
            std::unique_lock<std::mutex> guard(mailbox->lock);
            mailbox->arrived.wait_for(guard, std::chrono::milliseconds(30),
                                      [&] { return mailbox->closed || !mailbox->messages.empty(); });
            if (mailbox->closed) throw std::runtime_error("remote: the ordered broker connection closed");
            events.swap(mailbox->messages);
        }
        for (const auto &event : events) {
            const auto kind = event.value("event").toString();
            if (kind == QLatin1String("error") || kind == QLatin1String("ended") ||
                (kind == QLatin1String("capability-wait") && event.value("compatiblePresent") == QJsonValue(false)))
                throw std::runtime_error("remote: " + event.value("message").toString("ordered broker reservation ended").toStdString());
            const auto worker = event.value("worker").toString();
            if (kind == QLatin1String("ordered-left")) assignments.erase(worker);
            if (kind != QLatin1String("ordered-worker") || worker.isEmpty() || assignments.size() >= 2u) continue;
            const auto hello = workerHello(worker);
            if (!MissingSearchCapabilities(hello.value("searchCapabilities").toObject(), requirements).isEmpty()) continue;
            std::optional<PhysicsBackend> backend;
            for (const auto &device : hello.value("gpus").toArray()) {
                const auto type = ParsePhysicsBackend(device.toObject().value("backend").toString().toStdString());
                if (type && IsGpuBackend(*type)) { backend = type; break; }
            }
            if (!backend && hello.value("cpu").toObject().value("threads").toInt() > 0)
                backend = PhysicsBackend::OptimizedCpu;
            if (!backend) continue;
            assignments.emplace(worker, SearchDevice{*backend, 1u, false, worker.toStdString()});
            if (!firstAssignment) firstAssignment = std::chrono::steady_clock::now();
        }
    } while (assignments.size() < 2u && std::chrono::steady_clock::now() < reservationDeadline &&
             (!firstAssignment || assignments.empty() ||
              std::chrono::steady_clock::now() - *firstAssignment < std::chrono::milliseconds(350)));
    if (assignments.empty())
        throw std::runtime_error("remote: no group worker offers the required search feature");
    if (control->progressChanged)
        control->progressChanged({SearchProgressStage::SearchingOnGroup, assignments.size(), 0u});

    // The broker is one participant in the application's outer pool, including
    // local devices. Fan that participant out across the reserved machines
    // without replacing its ordered callback or inventing a second epoch.
    std::mutex muxLock;
    std::condition_variable muxChanged;
    std::atomic_bool failed{false};
    bool exhausted = false;
    std::size_t ready = 0u, completed = 0u;
    std::optional<std::size_t> holder;
    std::optional<SearchLiveUpdate> seed;
    std::optional<QJsonObject> seedSignature;
    std::vector<std::uint64_t> counts(assignments.size(), 0u);
    std::vector<std::future<SearchResult>> machines;
    const auto groupStarted = std::chrono::steady_clock::now();
    std::exception_ptr failure;
    try {
        if (independent) {
            // Reserve capable lenders as before; dispatch their disjoint native shares
            // under the outer bounds. Never reinterpret a Tree leaf as a causal lease.
            std::vector<SearchDevice> devices;
            for (const auto &entry : assignments) devices.push_back(entry.second);
            machines.push_back(std::async(std::launch::async, [&, devices] {
                auto bounds=*control;
                bounds.cancellationRequested=[&] { return failed.load() || cancelled(); };
                return RunSearchOnDevices(request, devices, [this](const SearchRequest &work,const SearchRunControl *share) {
                    return runOnWorker(QString::fromStdString(work.remoteDevice),work,share);
                },&bounds);
            }));
        } else for (const auto &assignment : assignments) {
            const auto lane = machines.size();
            machines.push_back(std::async(std::launch::async,
                                          [&, id = assignment.first, device = assignment.second, lane] {
                try {
                    auto workerRequest = request;
                    workerRequest.backend = device.backend;
                    workerRequest.parallelSampleCount =
                            device.backend == PhysicsBackend::MultiThreadedCpu ? 2u : 1u;
                    workerRequest.calibrateCudaParallelSampleCount = false;
                    workerRequest.remoteDevice = device.remote;
                    SearchRunControl share = *control;
                    share.progressChanged = {};
                    share.claimIterations = {};
                    share.promotedBaselineInputs = {};
                    share.liveChanged = {};
                    share.cancellationRequested = [&] { return failed.load() || cancelled(); };
                    share.statisticsChanged = [&, lane](const SearchStatisticsUpdate &stats) {
                        std::lock_guard<std::mutex> lock(muxLock);
                        counts[lane] = stats.iterations;
                        if (control->statisticsChanged) {
                            std::uint64_t total = 0u;
                            for (const auto n : counts) total += n;
                            control->statisticsChanged({total, std::chrono::steady_clock::now() - groupStarted});
                        }
                    };
                    share.attemptCompleted = [&, lane](auto ordinal, auto row) {
                        std::lock_guard<std::mutex> lock(muxLock);
                        if (!ordinal) {
                            if (!row) throw std::runtime_error("remote: a broker worker has no exact base reference");
                            auto signature = EncodeOrderedSample(*row);
                            // The localized description isn't scoring evidence.
                            signature.remove("description");
                            if (seedSignature && *seedSignature != signature)
                                throw std::runtime_error("remote: ordered broker workers disagree on the base reference");
                            if (!seed) {
                                seed = row;
                                seedSignature = std::move(signature);
                            }
                            if (++ready == assignments.size()) control->attemptCompleted(std::nullopt, std::move(seed));
                        } else {
                            if (holder != lane)
                                throw std::logic_error("remote: broker completed a candidate without holding its lease");
                            control->attemptCompleted(ordinal, std::move(row));
                            holder.reset();
                            ++completed;
                        }
                        muxChanged.notify_all();
                    };
                    share.leaseOrderedCpuAttempt = [&, lane]() -> std::optional<OrderedCpuAttempt> {
                        std::unique_lock<std::mutex> lock(muxLock);
                        while (!failed && !cancelled() && !stopped() && !exhausted) {
                            if (!holder && ready == assignments.size() && (completed >= assignments.size() || completed == lane)) {
                                holder = lane;
                                lock.unlock();
                                auto lease = control->leaseOrderedCpuAttempt();
                                if (!lease) {
                                    lock.lock();
                                    holder.reset();
                                    exhausted = true;
                                    muxChanged.notify_all();
                                }
                                return lease;
                            }
                            muxChanged.wait_for(lock, std::chrono::milliseconds(25));
                        }
                        return std::nullopt;
                    };
                    return runOnWorker(id, workerRequest, &share);
                } catch (...) {
                    failed = true;
                    muxChanged.notify_all();
                    throw;
                }
            }));
        }
    } catch (...) {
        failed = true;
        muxChanged.notify_all();
        failure = std::current_exception();
    }
    std::string brokerFailure;
    while (std::any_of(machines.begin(), machines.end(), [](auto &task) {
               return task.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
           })) {
        std::deque<QJsonObject> events;
        {
            std::unique_lock<std::mutex> guard(mailbox->lock);
            mailbox->arrived.wait_for(guard, std::chrono::milliseconds(40),
                                      [&] { return mailbox->closed || !mailbox->messages.empty(); });
            if (mailbox->closed) brokerFailure = "the negotiated broker connection closed";
            events.swap(mailbox->messages);
        }
        for (const auto &event : events) {
            const auto kind = event.value("event").toString();
            if (kind == QLatin1String("error") || kind == QLatin1String("gone") ||
                kind == QLatin1String("ended"))
                brokerFailure = event.value("message").toString("the ordered broker reservation ended").toStdString();
        }
        if (!brokerFailure.empty()) {
            failed = true;
            muxChanged.notify_all();
            break;
        }
    }
    std::optional<SearchResult> result;
    std::uint64_t totalAttempts = 0u, evaluatorCalls = 0u, mutations = 0u;
    for (auto &machine : machines) {
        try {
            auto done = machine.get();
            totalAttempts += done.iterations;
            evaluatorCalls += done.evaluatorCalls;
            mutations += done.totalMutationCount;
            if (!result) result = std::move(done);
        } catch (const SearchCancelled &) {
            if (!failure) failure = std::current_exception();
        } catch (...) {
            failure = std::current_exception();
        }
    }
    if (!brokerFailure.empty()) throw std::runtime_error("remote: " + brokerFailure);
    if (failure) std::rethrow_exception(failure);
    if (!result) throw NoEligibleEvaluation();
    result->iterations = totalAttempts;
    result->evaluatorCalls = evaluatorCalls;
    result->totalMutationCount = mutations;
    return std::move(*result);
}

SearchResult RemoteHub::runOnGroup(const SearchRequest &request, const SearchRunControl *control) {
    const auto required = SearchRequirements(request);
    if (request.condition && (request.condition->UsesLastImprovementState() ||
                              request.condition->WindowsUseAttemptContext()))
        return runOnOrderedGroup(request, control);
    const auto prefer = [control](const SearchLiveUpdate &candidate, const SearchLiveUpdate &incumbent) {
        return control != nullptr && control->preferLive ? control->preferLive(candidate, incumbent)
                                                         : candidate.bestScore > incumbent.bestScore;
    };
    const auto ended = [control] {
        return control != nullptr && ((control->stopRequested && control->stopRequested()) ||
                                      (control->cancellationRequested && control->cancellationRequested()));
    };
    if (!required.isEmpty()) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (groupSearchProtocol_ != kSearchProtocol && !ended() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (ended()) throw SearchCancelled();
        if (groupSearchProtocol_ != kSearchProtocol)
            throw std::runtime_error("remote: the group broker needs protocol 2 for " +
                    MissingSearchCapabilities({}, required).join(QStringLiteral(", ")).toStdString());
    }
    // The job is stored once. The broker constrains all assignments, including late arrivals.
    QFile replay(QString::fromStdString(request.replayPath));
    if (!replay.open(QIODevice::ReadOnly)) throw std::runtime_error("remote: cannot read the replay to send");
    SearchRequest shared = WithMapFingerprint(request);
    shared.remoteDevice.clear();
    QJsonObject job{{"version", QCoreApplication::applicationVersion()},
                     {"packs", RemoteWorker::PackHashes(QString::fromStdString(request.packDirectory))},
                     {"request", EncodeRequest(shared)},
                     {"replayName", QFileInfo(replay).fileName()},
                     {"replay", QString::fromLatin1(replay.readAll().toBase64())}};
    if (!required.isEmpty()) job.insert("requiresSearch", required);
    const auto newId = [] {
        return QString::fromLatin1(QByteArray::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0') +
                                   QByteArray::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0'));
    };
    auto mailbox = std::make_shared<Mailbox>();
    QString id = newId();
    {
        std::lock_guard<std::mutex> guard(lock_);
        groupMailbox_ = mailbox;
        groupSearch_ = id;
        groupSearchRequiresCapabilities_ = !required.isEmpty();
    }
    struct Forget {
        RemoteHub *hub;
        const QString &id;
        ~Forget() {
            // (however it ends: a search the relay was not told to stop would keep its machines)
            hub->sendRelay(QJsonObject{{"type", "stop"}, {"search", id}});
            std::lock_guard<std::mutex> guard(hub->lock_);
            hub->groupMailbox_.reset();
            hub->groupSearch_.clear();
            hub->groupSearchRequiresCapabilities_ = false;
        }
    } forget{this, id};
    sendRelay(QJsonObject{{"type", "search"}, {"id", id}, {"job", job}});
    // (until the relay gives it a machine, the search says it waits for one)
    const auto showMachines = [control](int count) {
        if (control == nullptr || !control->progressChanged) return;
        control->progressChanged({count > 0 ? SearchProgressStage::SearchingOnGroup
                                            : SearchProgressStage::WaitingForGroupMachines,
                                  static_cast<std::uint64_t>(std::max(0, count)), 0u});
    };
    showMachines(0);

    const auto started = std::chrono::steady_clock::now();
    auto lastTick = started, lastStatistics = started;
    double estimate = 0.0;          // attempts: the machines' speeds x time, until their counts come
    double perSecond = 0.0;
    std::uint64_t counted = 0u;     // the final counts handed in
    bool stopping = false, over = false;
    std::optional<std::chrono::steady_clock::time_point> stopSent;
    // A candidate is checked here (re-simulated with its score) and, if it is the search's new best, sent down.
    const auto workerScoring = [](const SearchLiveUpdate &live) {
        RemoteOutcome score;
        score.bestEvaluationTimeMs = live.bestEvaluationTimeMs;
        score.objectiveScores = live.objectiveScores;
        score.metricValues = live.metricValues;
        score.hasScoringMetadata = true;
        return score;
    };
    const std::function<bool(const SearchLiveUpdate &)> check =
            [&request, control, workerScoring, versioned = !required.isEmpty()](const SearchLiveUpdate &live) {
            const auto evidence = workerScoring(live);
            SearchRunControl checkingControl;
            checkingControl.sampleBestTimeline = false;
            if (control) {
                checkingControl.cancellationRequested = control->cancellationRequested;
                checkingControl.evaluationEndTimeLimitMs = control->evaluationEndTimeLimitMs;
            }
            return Rebuilt(request, live.bestInputs, live.bestScore, versioned ? &evidence : nullptr, &checkingControl)
                    .has_value();
        };
    BestChecks checks(prefer, std::move(check), [&](const SearchLiveUpdate &best) {
        if (control != nullptr && control->liveChanged) control->liveChanged(best);
        sendRelay(QJsonObject{{"type", "best"}, {"sample", EncodeLive(best)}});
    }, 4u);
    std::optional<SearchLiveUpdate> &shown = checks.shown;     // the search's best the group knows (sent down)
    // (a machine's best that makes no sense costs that best, not the group)
    const auto take = [&](const QJsonObject &from) {
        try {
            checks.consider(from.value("machine").toString(), DecodeLive(from.value("live").toObject()));
        } catch (const std::exception &error) {
            diagnostics::Log("remote: a group machine sent a best that makes no sense: %s", error.what());
        }
    };
    while (!over) {
        std::deque<QJsonObject> messages;
        {
            std::unique_lock<std::mutex> guard(mailbox->lock);
            mailbox->arrived.wait_for(guard, std::chrono::milliseconds(50), [&] {
                return mailbox->closed || !mailbox->messages.empty();
            });
            if (mailbox->closed || (!required.isEmpty() && groupSearchProtocol_ != kSearchProtocol))
                throw std::runtime_error("remote: the negotiated group connection closed");
            messages.swap(mailbox->messages);
        }
        const double mostNow = kMostPerMachineSecond *
                (1.0 + std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
        for (const QJsonObject &message : messages) {
            const QString event = message.value("event").toString();
            // (what waited here of the search before this one, when it started again under a new id)
            if (const QJsonValue of = message.value("search"); of.isString() && of.toString() != id) continue;
            if (event == kRelayAway) {
                // nothing is known of its machines until the relay tells again (it stops them if that takes long)
                perSecond = 0.0;
                if (!stopping) showMachines(0);
            } else if (event == QLatin1String("machines")) {
                perSecond = stopping ? 0.0 : Bounded(message.value("perSecond"), kMostPerSecond);
                diagnostics::Log("remote: the group search has %d machine(s), %.0f attempts a second",
                                 message.value("count").toInt(), perSecond);
                if (!stopping) showMachines(message.value("count").toInt());
            } else if (event == QLatin1String("batch")) {
                for (const QJsonValue &best : message.value("bests").toArray())
                    take(best.toObject());
                for (const QJsonValue &value : message.value("finals").toArray()) {
                    const QJsonObject final = value.toObject();
                    counted += static_cast<std::uint64_t>(Bounded(final.value("iterations"), mostNow));
                    if (final.contains("live")) take(final);
                }
                for (const QJsonValue &value : message.value("failed").toArray())
                    diagnostics::Log("remote: a group machine failed: %s",
                                     qUtf8Printable(value.toObject().value("message").toString()));
            } else if (event == QLatin1String("error") ||
                       (event == QLatin1String("capability-wait") &&
                        message.value("compatiblePresent") == QJsonValue(false))) {
                throw std::runtime_error("remote: " + message.value("message").toString().toStdString());
            } else if (event == QLatin1String("gone")) {
                if (!required.isEmpty()) {
                    if (stopping) { over = true; continue; }
                    throw std::runtime_error("remote: the negotiated group job ended; start a new search");
                }
                // the relay ended it while this computer was away: it starts again (machines given anew)
                perSecond = 0.0;
                id = newId();
                {
                    std::lock_guard<std::mutex> guard(lock_);
                    groupSearch_ = id;
                }
                if (!stopping) sendRelay(QJsonObject{{"type", "search"}, {"id", id}, {"job", job}});
                else over = true;
            } else if (event == QLatin1String("ended")) {
                over = true;
            }
        }
        checks.advance();
        // this computer's own devices' finds go down too (the group's machines adopt or beat them)
        if (!stopping && control != nullptr && control->searchBest) {
            if (std::optional<SearchLiveUpdate> best = control->searchBest(); best && (!shown || prefer(*best, *shown))) {
                shown = std::move(best);
                sendRelay(QJsonObject{{"type", "best"}, {"sample", EncodeLive(*shown)}});
            }
        }
        const auto now = std::chrono::steady_clock::now();
        estimate += perSecond * std::chrono::duration<double>(now - lastTick).count();
        lastTick = now;
        if (control != nullptr && control->statisticsChanged && now - lastStatistics >= std::chrono::milliseconds(250)) {
            lastStatistics = now;
            control->statisticsChanged({static_cast<std::uint64_t>(std::max(estimate, static_cast<double>(counted))),
                                        now - started});
        }
        const bool limitReached = control != nullptr && control->iterationLimit &&
                                  std::max(estimate, static_cast<double>(counted)) >= *control->iterationLimit;
        if (!stopping && (ended() || limitReached)) {
            diagnostics::Log("remote: the group search stops (%.0f attempts, %.0f a second)", estimate, perSecond);
            stopping = true;
            perSecond = 0.0;
            stopSent = now;
            sendRelay(QJsonObject{{"type", "stop"}, {"search", id}});
        }
        // The relay frees a machine that has not answered by its own grace.
        if (stopping && stopSent && now - *stopSent > kRemoteStopGrace) over = true;
    }
    checks.settle();
    if (control != nullptr && control->cancellationRequested && control->cancellationRequested()) throw SearchCancelled();

    // the device's best: the search's best the group found, re-simulated here
    SearchRequest exact = request;
    exact.remoteDevice.clear();
    std::optional<SearchResult> best;
    if (shown) {
        if (!required.isEmpty()) {
            const auto evidence = workerScoring(*shown);
            best = Rebuilt(exact, shown->bestInputs, shown->bestScore, &evidence, control);
            if (!best) throw std::runtime_error("remote: versioned group winner failed the exact scoring check");
        } else {
            const InputScriptParseResult parsed = ParseInputScript(FormatInputScript(shown->bestInputs));
            if (parsed) {
                exact.baseInputCommands = parsed.commands;
                best = EvaluateBaseline(exact, nullptr);
            }
        }
        if (best) {
            best->bestInputs = shown->bestInputs;
            best->winnerSource = shown->winnerSource;
            best->winningIterationIndex = shown->winningIterationIndex;
        }
    }
    if (!best) {
        // no machine found anything: the baseline, as a device that found nothing
        exact.baseInputCommands = request.baseInputCommands;
        best = EvaluateBaseline(exact, nullptr);
        if (!best) throw NoEligibleEvaluation();
    }
    best->iterations = static_cast<std::uint64_t>(std::max(estimate, static_cast<double>(counted)));
    best->elapsed = std::chrono::steady_clock::now() - started;
    return std::move(*best);
}

}  // namespace forevertas::app::remote
