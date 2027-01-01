#include "app/remote/together_session.h"

#include "app/network_ready.h"
#include "app/remote/peer_text.h"
#include "app/remote/remote_hub.h"
#include "app/remote/remote_search.h"
#include "diagnostics/diagnostics_log.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QWebSocket>

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace forevertas::app::remote {

namespace {

constexpr int kStateBytes = 900 * 1024;   // (the relay takes a state of 1 MB, an update of 512 KB)
constexpr int kUpdateBytes = 500 * 1024;
constexpr int kBestBytes = 250 * 1024;    // a best's inputs, packed, at most
constexpr int kCameraBytes = 1500;        // (a position of 2 KB)
constexpr int kStateHistoryRows = 100;    // rows a newcomer is sent of this window's history
constexpr int kHistoryKept = 500;         // rows kept of each person's history
constexpr int kHistoryPerMessage = 100;    // rows in one message (sent, and taken)
constexpr std::size_t kMaxTases = 64;     // TASes shared by one window
constexpr int kPingMs = 30000;            // (the relay answers "ping" without waking up)
constexpr int kSilentMs = 45000;          // nothing heard for this long: the connection is dead
constexpr int kMaxReconnectMs = 15000;
constexpr int kAskMs = 15000;             // a row asked for and not come by then does not come
// the relay's close codes
constexpr int kEnded = 4001, kReplaced = 4000, kRefused = 4004, kTooFast = 4008;

qint64 Now() {
    return QDateTime::currentMSecsSinceEpoch();
}

QString Compact(const QJsonObject &object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

QJsonObject RowJson(const TogetherHistoryRow &row) {
    QJsonObject json{{"id", row.id}, {"tas", row.tas}, {"result", row.result}, {"gain", row.gain},
                     {"source", row.source}, {"at", row.at}};
    if (row.baseRevision >= 0) json.insert(QStringLiteral("rev"), row.baseRevision);
    return json;
}

QJsonObject PositionJson(const TogetherPosition &position) {
    return QJsonObject{{"tas", position.tas}, {"time", position.timeMs}, {"camera", position.camera}};
}

// What the others send, bounded: a text (PeerText) cut to `length` characters; an id ("" if longer than ids are).
QString Text(const QJsonValue &value, int length) {
    return PeerText(value.toString(), length);
}

QString Id(const QJsonValue &value) {
    const QString id = value.toString();
    return id.size() > TogetherSession::kIdChars ? QString() : id;
}

QString SettingsCode(const QJsonValue &value) {
    const QString code = value.toString();
    return code.size() > TogetherSession::kSettingsCodeChars ? QString() : code;
}

QJsonObject Camera(const QJsonValue &value) {
    const QJsonObject camera = value.toObject();
    return QJsonDocument(camera).toJson(QJsonDocument::Compact).size() > kCameraBytes ? QJsonObject() : camera;
}

int IntervalOf(const QString &key) {
    if (key == QLatin1String("position")) return TogetherSession::kPositionMs;
    if (key == QLatin1String("list")) return TogetherSession::kListMs;
    if (key == QLatin1String("history")) return TogetherSession::kHistoryMs;
    if (key.startsWith(QLatin1String("best:"))) return TogetherSession::kBestMs;
    if (key.startsWith(QLatin1String("settings:"))) return TogetherSession::kSettingsMs;
    return TogetherSession::kSearchMs;
}

}  // namespace

// ---- the list model ----

TogetherListModel::TogetherListModel(QStringList roles, QObject *parent)
    : QAbstractListModel(parent), roles_(std::move(roles)) {}

int TogetherListModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : count();
}

QVariant TogetherListModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= count()) return {};
    const QVariantMap &values = rows_[static_cast<std::size_t>(index.row())].second;
    if (role == Qt::DisplayRole) return values.value(QStringLiteral("name"));
    const int at = role - Qt::UserRole - 1;
    return at >= 0 && at < roles_.size() ? values.value(roles_[at]) : QVariant();
}

QHash<int, QByteArray> TogetherListModel::roleNames() const {
    QHash<int, QByteArray> names;
    for (int index = 0; index < roles_.size(); ++index) names.insert(Qt::UserRole + 1 + index, roles_[index].toUtf8());
    return names;
}

int TogetherListModel::indexOf(const QString &key) const {
    for (std::size_t index = 0; index < rows_.size(); ++index)
        if (rows_[index].first == key) return static_cast<int>(index);
    return -1;
}

QVariantMap TogetherListModel::row(const QString &key) const {
    const int index = indexOf(key);
    return index < 0 ? QVariantMap() : rows_[static_cast<std::size_t>(index)].second;
}

QVariantMap TogetherListModel::get(int row) const {
    return row < 0 || row >= count() ? QVariantMap() : rows_[static_cast<std::size_t>(row)].second;
}

void TogetherListModel::set(const QString &key, const QVariantMap &values, const QString &group, bool first) {
    const int index = indexOf(key);
    if (index >= 0) {
        QVariantMap &row = rows_[static_cast<std::size_t>(index)].second;
        QList<int> changed;
        for (auto value = values.begin(); value != values.end(); ++value) {
            const auto current = row.constFind(value.key());
            if (current != row.constEnd() && *current == *value) continue;
            row.insert(value.key(), *value);
            const int role = static_cast<int>(roles_.indexOf(value.key()));
            if (role >= 0) changed << Qt::UserRole + 1 + role;
        }
        if (!changed.isEmpty()) emit dataChanged(this->index(index), this->index(index), changed);
        return;
    }
    int position = first ? 0 : count();
    if (!first && !group.isEmpty()) {
        for (int at = count() - 1; at >= 0; --at) {
            if (rows_[static_cast<std::size_t>(at)].first.startsWith(group)) {
                position = at + 1;
                break;
            }
        }
    }
    beginInsertRows(QModelIndex(), position, position);
    rows_.insert(rows_.begin() + position, {key, values});
    endInsertRows();
    emit countChanged();
}

void TogetherListModel::remove(const QString &key) {
    const int index = indexOf(key);
    if (index < 0) return;
    beginRemoveRows(QModelIndex(), index, index);
    rows_.erase(rows_.begin() + index);
    endRemoveRows();
    emit countChanged();
}

void TogetherListModel::removeGroup(const QString &group) {
    // (a group's rows are next to each other, but history rows of several people interleave: one range at a time)
    for (int end = count() - 1; end >= 0; --end) {
        if (!rows_[static_cast<std::size_t>(end)].first.startsWith(group)) continue;
        int begin = end;
        while (begin > 0 && rows_[static_cast<std::size_t>(begin - 1)].first.startsWith(group)) --begin;
        beginRemoveRows(QModelIndex(), begin, end);
        rows_.erase(rows_.begin() + begin, rows_.begin() + end + 1);
        endRemoveRows();
        end = begin;
    }
    emit countChanged();
}

// ---- the session ----

bool TogetherSession::InputsFit(qint64 bytes, qint64 packedChars) {
    return bytes <= kInputsBytes && bytes <= std::max<qint64>(kInputsFloor, kInputsRatio * packedChars);
}

QString TogetherSession::PackInputs(const QString &script) {
    if (script.isEmpty()) return {};
    const QByteArray bytes = script.toUtf8();
    const QString packed = QString::fromLatin1(qCompress(bytes, 9).toBase64());
    return InputsFit(bytes.size(), packed.size()) ? packed : QString();
}

// qCompress's form (the size, 4 bytes big-endian, then a zlib stream), unpacked into no more than the size it
// says, itself no more than InputsFit allows: whatever the stream would give beyond is never made.
QString TogetherSession::UnpackInputs(const QString &packed, qint64 maxBytes) {
    if (packed.isEmpty() || packed.size() > 2 * 1024 * 1024) return {};
    const auto decoded = QByteArray::fromBase64Encoding(packed.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || decoded.decoded.size() < 5) return {};
    const QByteArray &data = decoded.decoded;
    const auto byte = [&](int at) { return static_cast<quint32>(static_cast<unsigned char>(data[at])); };
    const qint64 size = (byte(0) << 24) | (byte(1) << 16) | (byte(2) << 8) | byte(3);
    if (size <= 0 || size > maxBytes || !InputsFit(size, packed.size())) return {};
    QByteArray bytes(size, Qt::Uninitialized);
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) return {};
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.constData() + 4));
    stream.avail_in = static_cast<uInt>(data.size() - 4);
    stream.next_out = reinterpret_cast<Bytef *>(bytes.data());
    stream.avail_out = static_cast<uInt>(size);
    const int result = inflate(&stream, Z_FINISH);
    const qint64 made = static_cast<qint64>(stream.total_out);
    inflateEnd(&stream);
    if (result != Z_STREAM_END || made != size) return {};
    return QString::fromUtf8(bytes);
}

void TogetherSession::Budget::refill(qint64 now) {
    tokens = std::min(size, tokens + static_cast<double>(now - at) * perSecond / 1000.0);
    at = now;
}

qint64 TogetherSession::Budget::waitMs(qint64 now, double reserve) {
    refill(now);
    const double missing = 1.0 + reserve - tokens;
    return missing <= 0.0 ? 0 : static_cast<qint64>(std::ceil(missing * 1000.0 / perSecond));
}

TogetherSession::TogetherSession(QObject *parent) : QObject(parent) {
    clock_.start();
    sincePong_.start();
    reopenTimer_.setSingleShot(true);
    connect(&reopenTimer_, &QTimer::timeout, this, &TogetherSession::answerLenders);
    updateTimer_.setSingleShot(true);
    connect(&updateTimer_, &QTimer::timeout, this, &TogetherSession::sendUpdate);
    answerTimer_.setSingleShot(true);
    connect(&answerTimer_, &QTimer::timeout, this, &TogetherSession::sendAnswers);
    reconnectTimer_.setSingleShot(true);
    connect(&reconnectTimer_, &QTimer::timeout, this, &TogetherSession::connectSocket);
    pingTimer_.setInterval(kPingMs);
    connect(&pingTimer_, &QTimer::timeout, this, [this] {
        if (socket_ == nullptr || !welcomed_) return;
        if (sincePong_.elapsed() > kSilentMs) {
            diagnostics::Log("together: the relay is silent: connecting again");
            socket_->abort();
            return;
        }
        socket_->sendTextMessage(QStringLiteral("ping"));
        ++sent_[QStringLiteral("ping")];
    });
}

TogetherSession::~TogetherSession() {
    wanted_ = false;
    if (remote_ != nullptr) {
        disconnect(remote_, nullptr, this, nullptr);
        remote_->setRoomLending({});
        remote_->setSessionRoomOpen(false);
    }
}

void TogetherSession::setMember(const Member &member) {
    member_ = member;
    memberSet_ = true;
}

QString TogetherSession::SessionOfInvite(const QString &invite) {
    static const QRegularExpression pattern(QStringLiteral("^([A-Za-z2-9]{8})-([A-Za-z2-9]{16})$"));
    const QRegularExpressionMatch match = pattern.match(invite.trimmed());
    return match.hasMatch() ? match.captured(1).toUpper() : QString();
}

// (the relay's inviteCheck: each letter of the alphabet weighted by its place, modulo 31)
QChar TogetherSession::InviteCheck(const QString &text) {
    static const QString alphabet = QStringLiteral("ABCDEFGHJKMNPQRSTUVWXYZ23456789");
    qint64 sum = 0;
    for (qsizetype index = 0; index < text.size(); ++index)
        sum += (index + 1) * std::max<qsizetype>(0, alphabet.indexOf(text[index].toUpper()));
    return alphabet[static_cast<qsizetype>(sum % alphabet.size())];
}

bool TogetherSession::InviteChecks(const QString &invite) {
    if (SessionOfInvite(invite).isEmpty()) return false;
    const QString letters = invite.trimmed().toUpper().remove(QLatin1Char('-'));
    return InviteCheck(letters.chopped(1)) == letters.back();
}

QString TogetherSession::yourName() const {
    return (memberSet_ ? member_ : CurrentMember()).name;
}

void TogetherSession::setYourName(const QString &name) {
    const QString trimmed = name.simplified().left(40);
    if (trimmed.isEmpty() || trimmed == yourName()) return;
    if (memberSet_) member_.name = trimmed;
    else SetMemberName(trimmed);
    if (!you_.isEmpty()) peopleModel_.set(you_, QVariantMap{{"name", trimmed}});
    // (the relay passes it to everyone; a window that connects later says it as it connects)
    if (welcomed_) send(QJsonObject{{"type", "name"}, {"name", trimmed}});
    emit yourNameChanged();
}

void TogetherSession::setStatus(Status status, const QString &message) {
    if (status == Status::Ended) endTies();
    if (status == status_ && message == message_) return;
    status_ = status;
    message_ = message;
    emit statusChanged();
}

// The session is over: nothing is lent in it any more, either way, and nothing asked is answered.
void TogetherSession::endTies() {
    answers_.clear();
    answerTimer_.stop();
    reopenTimer_.stop();
    toldLend_.clear();
    lendRooms_.clear();
    if (!lendingTo_.empty() || !lentBy_.empty()) {
        lendingTo_.clear();
        lentBy_.clear();
        for (auto &[id, person] : persons_) person.theirs = person.mine = Lent{};
        updateLending();
        answerLenders();
    }
    failAsks(QString(), tr("The session has ended."));
}

// The rows asked of someone ("": of anyone) do not come: whoever asked hears why, and can ask again.
void TogetherSession::failAsks(const QString &person, const QString &why) {
    std::vector<std::pair<QString, QString>> failed;
    for (auto ask = asked_.begin(); ask != asked_.end();) {
        if (!person.isEmpty() && ask->first.first != person) {
            ++ask;
            continue;
        }
        failed.push_back(ask->first);
        ask = asked_.erase(ask);
    }
    for (const auto &[from, row] : failed) emit inputsReceived(from, row, {}, -1, why);
}

void TogetherSession::resetSession() {
    ++generation_;
    wanted_ = false;
    welcomed_ = false;
    reconnectTimer_.stop();
    pingTimer_.stop();
    reconnects_ = 0;
    sessionId_.clear();
    key_.clear();
    invite_.clear();
    name_.clear();
    mapUid_.clear();
    mapName_.clear();
    mapRunCode_.clear();
    you_.clear();
    group_.clear();
    host_ = false;
    persons_.clear();
    peopleModel_.removeGroup(QString());
    tases_.removeGroup(QString());
    history_.removeGroup(QString());
    sentList_ = QJsonArray();
    sentTas_.clear();
    sentPosition_.reset();
    lastSent_.clear();
    pending_.clear();
    updateTimer_.stop();
    unsentHistory_.clear();
    lendingTo_.clear();
    lentBy_.clear();
    lendRooms_.clear();
    toldLend_.clear();
    answeredRoom_.clear();
    askedAgain_.clear();
    asked_.clear();
    answers_.clear();
    answerTimer_.stop();
    reopenTimer_.stop();
    updateLending();
    answerLenders();
    emit sessionChanged();
}

void TogetherSession::create(const QString &mapUid, const QString &mapName, const QString &mapRunCode,
                             const QString &name, const QString &group) {
    if (status_ != Status::Idle && status_ != Status::Ended) leave();
    resetSession();
    mapUid_ = mapUid;
    mapName_ = mapName;
    mapRunCode_ = mapRunCode;
    setStatus(Status::Connecting);
    if (network_ == nullptr) network_ = new QNetworkAccessManager(this);
    const Member member = memberSet_ ? member_ : CurrentMember();
    QJsonObject body{{"member", member.id}, {"secret", member.secret}, {"memberName", member.name}, {"name", name},
                     {"map", QJsonObject{{"uid", mapUid}, {"name", mapName}}}, {"runCode", mapRunCode}};
    if (!group.isEmpty()) body.insert(QStringLiteral("group"), group);
    QNetworkRequest request(RelayUrl().resolved(QUrl(QStringLiteral("/together"))));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    QNetworkReply *const reply = network_->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    const quint64 generation = generation_;
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation] {
        reply->deleteLater();
        if (generation != generation_) return;   // (left or joined another meanwhile)
        const QJsonObject answer = QJsonDocument::fromJson(reply->readAll()).object();
        const QString invite = answer.value("invite").toString();
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 || SessionOfInvite(invite).isEmpty()) {
            const QString why = answer.value("error").toString();
            setStatus(Status::Ended, tr("No session: %1").arg(why.isEmpty() ? reply->errorString() : why));
            return;
        }
        invite_ = invite;
        sessionId_ = SessionOfInvite(invite);
        key_ = invite.section(QLatin1Char('-'), 1).toUpper();
        name_ = answer.value("name").toString();
        wanted_ = true;
        emit sessionChanged();
        connectSocket();
    });
}

void TogetherSession::join(const QString &invite) {
    const QString session = SessionOfInvite(invite);
    if (status_ != Status::Idle && status_ != Status::Ended) leave();
    resetSession();
    if (session.isEmpty()) {
        setStatus(Status::Ended, tr("This is not an invite to a session."));
        return;
    }
    if (!InviteChecks(invite)) {
        setStatus(Status::Ended, tr("This invite has a typo: a letter is wrong, missing or swapped. Copy it again "
                                    "from the person who sent it."));
        return;
    }
    sessionId_ = session;
    key_ = invite.trimmed().section(QLatin1Char('-'), 1).toUpper();
    invite_ = sessionId_ + QLatin1Char('-') + key_;
    wanted_ = true;
    setStatus(Status::Connecting);
    connectSocket();
}

void TogetherSession::connectSocket() {
    if (!wanted_) return;
    closeSocket();
    const QUrl relay = RelayUrl();
    QUrl url = relay.resolved(QUrl(QStringLiteral("/together/") + sessionId_));
    url.setScheme(relay.scheme() == QLatin1String("http") ? QStringLiteral("ws") : QStringLiteral("wss"));
    const Member member = memberSet_ ? member_ : CurrentMember();
    const auto encoded = [](const QString &text) { return QString::fromLatin1(QUrl::toPercentEncoding(text)); };
    QString query = QStringLiteral("key=%1&member=%2&secret=%3&name=%4")
                            .arg(encoded(key_), encoded(member.id), encoded(member.secret), encoded(member.name));
    if (!mapRunCode_.isEmpty()) query += QStringLiteral("&known=1");   // (the map is not sent again)
    url.setQuery(query, QUrl::StrictMode);
    socket_ = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    QWebSocket *const socket = socket_;
    connect(socket, &QWebSocket::textMessageReceived, this, [this, socket](const QString &text) {
        if (socket == socket_) received(text);
    });
    connect(socket, &QWebSocket::disconnected, this, [this, socket] {
        socket->deleteLater();
        if (socket != socket_) return;
        socket_ = nullptr;
        welcomed_ = false;
        pingTimer_.stop();
        failAsks(QString(), tr("Not connected to the session."));
        if (!wanted_) return;
        const int code = socket->closeCode();
        if (code == kEnded || code == kRefused || code == kReplaced) {
            wanted_ = false;
            QString why = message_;
            if (code == kReplaced) why = tr("You joined this session again from another window: this one left it.");
            else if (why.isEmpty()) why = code == kEnded ? tr("The session has ended.") : tr("The session refused to let you in.");
            setStatus(Status::Ended, why);
            return;
        }
        if (code == kTooFast) {
            // (this window keeps within the relay's limit: it should not happen; back after a while)
            diagnostics::Log("together: the relay closed the connection for too many messages: back in %d s",
                             kTooFastWaitMs / 1000);
            setStatus(Status::Reconnecting);
            reconnectTimer_.start(kTooFastWaitMs);
            return;
        }
        diagnostics::Log("together: connection lost (%d %s): connecting again", code, qUtf8Printable(socket->closeReason()));
        reconnectLater();
    });
    WhenNetworkReady(socket, [socket, url] { socket->open(url); });
}

void TogetherSession::closeSocket() {
    if (socket_ == nullptr) return;
    QWebSocket *const socket = socket_;
    socket_ = nullptr;
    welcomed_ = false;
    socket->abort();
    failAsks(QString(), tr("Not connected to the session."));
}

void TogetherSession::reconnectLater() {
    setStatus(Status::Reconnecting);
    const int wait = std::min(kMaxReconnectMs, 1000 << std::min(reconnects_, 4));
    ++reconnects_;
    reconnectTimer_.start(wait);
}

void TogetherSession::dropConnection() {
    if (socket_ != nullptr) socket_->abort();
}

void TogetherSession::sendRaw(const QString &text) {
    if (socket_ == nullptr) return;
    socket_->sendTextMessage(text);
    ++sent_[QStringLiteral("raw")];
}

void TogetherSession::leave() {
    if (socket_ != nullptr) {
        if (welcomed_) send(QJsonObject{{"type", "leave"}});
        // (closed once the relay has the message: it closes the connection itself)
        QWebSocket *const socket = socket_;
        socket_ = nullptr;
        QTimer::singleShot(3000, socket, [socket] { socket->abort(); });
    }
    resetSession();
    setStatus(Status::Idle);
}

void TogetherSession::close() {
    if (host_ && welcomed_) send(QJsonObject{{"type", "close"}});
}

void TogetherSession::listGroupSessions(const QString &group) {
    if (network_ == nullptr) network_ = new QNetworkAccessManager(this);
    GroupRequest(network_, group, QStringLiteral("sessions"), memberSet_ ? member_ : CurrentMember(), {},
                 [this, group](const QJsonObject &answer, const QString &error) {
                     QJsonArray sessions = answer.value("sessions").toArray();
                     for (qsizetype index = 0; index < sessions.size(); ++index) {
                         QJsonObject session = sessions.at(index).toObject();
                         QJsonObject map = session.value("map").toObject();
                         QJsonArray people = session.value("people").toArray();
                         map.insert(QStringLiteral("name"), Text(map.value("name"), kSourceChars));
                         for (qsizetype person = 0; person < people.size(); ++person) {
                             QJsonObject who = people.at(person).toObject();
                             who.insert(QStringLiteral("name"), Text(who.value("name"), kNameChars));
                             people[person] = who;
                         }
                         session.insert(QStringLiteral("name"), Text(session.value("name"), kNameChars));
                         session.insert(QStringLiteral("map"), map);
                         session.insert(QStringLiteral("people"), people);
                         sessions[index] = session;
                     }
                     emit groupSessionsListed(group, sessions.toVariantList(), error);
                 });
}

bool TogetherSession::send(const QJsonObject &message) {
    if (socket_ == nullptr || !welcomed_) return false;
    const QString type = message.value("type").toString();
    if (type != QLatin1String("leave") && type != QLatin1String("close")) {
        // (never more than the relay takes: what is not sent now is sent later, or dropped by whoever sends it)
        if (sendBudget_.waitMs(clock_.elapsed()) > 0) {
            ++sent_[QStringLiteral("held/") + type];
            return false;
        }
        sendBudget_.tokens -= 1.0;
    }
    const QString text = Compact(message);
    socket_->sendTextMessage(text);
    ++sent_[message.value("type").toString()];
    sentBytes_ += text.toUtf8().size();
    return true;
}

// ---- what comes in ----

void TogetherSession::received(const QString &text) {
    sincePong_.restart();
    if (text == QLatin1String("pong")) return;
    const QJsonObject message = QJsonDocument::fromJson(text.toUtf8()).object();
    // a person's message (the relay says whose: `from`); never one of the relay's events, whatever it holds
    if (message.contains(QLatin1String("from"))) {
        const QString from = message.value("from").toString();
        if (welcomed_ && from != you_ && persons_.count(from) != 0) fromPerson(from, message);
        return;
    }
    const QString event = message.value("event").toString();
    const QJsonObject who = message.value("person").toObject();
    const QString id = Id(who.value("id"));
    if (event == QLatin1String("welcome")) {
        welcome(message);
    } else if (event == QLatin1String("joined")) {
        if (id.isEmpty() || id == you_) return;
        Person &person = this->person(id);
        person.name = Text(who.value("name"), kNameChars);
        person.host = who.value("host").toBool();
        person.away = false;
        updatePersonRow(person);
        for (const QString &tas : person.tasOrder) updateTasRow(person, person.tases[tas]);
        emit personJoined(id);
        // a newcomer (or someone back) learns this window's state; and whom it lends to, and its room if they lend
        queueAnswer(QStringLiteral("state"), id);
        // (also that it lends no more, if they were last told it does)
        if (lendingTo_.count(id) + toldLend_.count(id) != 0) queueAnswer(QStringLiteral("lend"), id);
        if (lentBy_.count(id) != 0) queueAnswer(QStringLiteral("room"), id);
    } else if (event == QLatin1String("away")) {
        if (persons_.count(id) != 0) {
            Person &person = persons_[id];
            person.away = true;
            // what they share stays as last heard: their searches no longer count on
            for (const QString &tas : person.tasOrder) updateTasRow(person, person.tases[tas]);
            updatePersonRow(person);
            failAsks(id, tr("%1 is away.").arg(person.name));
        }
    } else if (event == QLatin1String("renamed")) {
        const auto found = persons_.find(id);
        if (found == persons_.end()) return;
        Person &person = found->second;
        person.name = Text(who.value("name"), kNameChars);
        updatePersonRow(person);
        for (const QString &tas : person.tasOrder) updateTasRow(person, person.tases[tas]);
        for (const QString &key : person.historyKeys) history_.set(key, QVariantMap{{"personName", person.name}});
    } else if (event == QLatin1String("left")) {
        removePerson(id);
        emit personLeft(id);
    } else if (event == QLatin1String("closed")) {
        wanted_ = false;
        const QString reason = message.value("reason").toString();
        setStatus(Status::Ended, reason == QLatin1String("host") ? tr("The session has ended: its host ended it.")
                                 : reason == QLatin1String("empty") ? tr("The session has ended: everyone had left.")
                                                                    : tr("The session has ended."));
    } else if (event == QLatin1String("refused")) {
        wanted_ = false;
        const QString reason = message.value("reason").toString();
        // (an invite that checks out but whose session the relay does not know: one that has ended)
        setStatus(Status::Ended,
                  reason == QLatin1String("ended")  ? tr("This session has ended: its invite no longer works.")
                  : reason == QLatin1String("key")  ? tr("This invite is not the session's: ask for the invite again.")
                  : reason == QLatin1String("full") ? tr("This session is full.")
                                                    : tr("The session refused to let you in: %1.")
                                                              .arg(Text(message.value("message"), kSourceChars)));
    } else if (event == QLatin1String("error")) {
        const QString why = message.value("message").toString();
        diagnostics::Log("together: the relay says: %s", qUtf8Printable(why));
        emit relayError(why);
    }
}

void TogetherSession::welcome(const QJsonObject &message) {
    welcomed_ = true;
    reconnects_ = 0;
    pingTimer_.start();
    you_ = message.value("you").toString();
    host_ = message.value("host").toBool();
    const QJsonObject session = message.value("session").toObject();
    name_ = Text(session.value("name"), kNameChars);
    group_ = session.value("group").toString();
    invite_ = session.value("invite").toString(invite_);
    const QJsonObject map = session.value("map").toObject();
    mapUid_ = map.value("uid").toString();
    mapName_ = Text(map.value("name"), kSourceChars);
    if (session.contains("runCode")) mapRunCode_ = session.value("runCode").toString();
    // who is in (people who went while this window was away are gone)
    std::set<QString> listed;
    for (const QJsonValue &value : message.value("people").toArray()) {
        const QJsonObject who = value.toObject();
        const QString id = Id(who.value("id"));
        if (id.isEmpty() || id == you_) continue;
        Person &person = this->person(id);
        person.name = Text(who.value("name"), kNameChars);
        person.host = who.value("host").toBool();
        person.away = who.value("away").toBool();
        listed.insert(person.id);
        updatePersonRow(person);
        for (const QString &tas : person.tasOrder) updateTasRow(person, person.tases[tas]);
    }
    std::vector<QString> gone;
    for (const auto &[id, person] : persons_)
        if (listed.count(id) == 0) gone.push_back(id);
    for (const QString &id : gone) removePerson(id);
    const Member member = memberSet_ ? member_ : CurrentMember();
    peopleModel_.set(you_, QVariantMap{{"id", you_}, {"name", member.name}, {"isYou", true}, {"isHost", host_},
                                       {"away", false}, {"tases", static_cast<int>(local_.size())},
                                       {"lendingToThem", false}, {"lendingToYou", false}},
                     QString(), true);
    setStatus(Status::Connected);
    emit sessionChanged();
    // everyone learns this window's state (after a drop: what changed meanwhile), and whom it lends to
    answers_.erase(std::remove_if(answers_.begin(), answers_.end(),
                                  [](const Answer &answer) { return answer.kind == QLatin1String("state"); }),
                   answers_.end());
    sendState(QString());
    for (const auto &[id, person] : persons_)
        if (lendingTo_.count(id) + toldLend_.count(id) != 0) queueAnswer(QStringLiteral("lend"), id);
    sendAnswers();
}

TogetherSession::Person &TogetherSession::person(const QString &id) {
    Person &person = persons_[id];
    person.id = id;
    return person;
}

void TogetherSession::fromPerson(const QString &from, const QJsonObject &message) {
    Person &person = this->person(from);
    const QString type = message.value("type").toString();
    // what this message may still unpack (inputs), whatever it holds
    qint64 inflateLeft = kInputsPerPerson;
    // one of its TASes (one not in its list yet is added, up to kMaxTases)
    const auto tas = [&](const QJsonValue &value) -> TogetherTas * {
        const QString id = Id(value);
        if (id.isEmpty() || (person.tases.count(id) == 0 && person.tases.size() >= kMaxTases)) return nullptr;
        TogetherTas &tas = person.tases[id];
        if (tas.id.isEmpty()) {
            tas.id = id;
            person.tasOrder.push_back(id);
        }
        return &tas;
    };
    // a list of parts, no longer than a person has TASes
    const auto parts = [&](const char *field) {
        QJsonArray list = message.value(QLatin1String(field)).toArray();
        while (list.size() > static_cast<qsizetype>(kMaxTases)) list.removeLast();
        return list;
    };
    if (type == QLatin1String("update")) {
        // (in the order they were made: the list first, then what is new of its TASes)
        if (message.contains("tases")) setTasList(person, message.value("tases").toArray(), false, &inflateLeft);
        for (const QJsonValue &value : parts("bests")) {
            const QJsonObject part = value.toObject();
            TogetherTas *const best = tas(part.value("tas"));
            if (best == nullptr) continue;
            best->result = Text(part.value("result"), kResultChars);
            best->inputs = inputsFrom(person, best->id, part.value("inputs").toString(), &inflateLeft);
            best->seed = part.value("seed").toInteger(-1);
            updateTasRow(person, *best);
            tases_.set(from + QLatin1Char('/') + best->id, QVariantMap{{"bestAt", Now()}});
            emit bestReceived(from, best->id);
        }
        for (const QJsonValue &value : parts("settings")) {
            const QJsonObject part = value.toObject();
            TogetherTas *const settings = tas(part.value("tas"));
            if (settings == nullptr) continue;
            settings->settingsCode = SettingsCode(part.value("code"));
            updateTasRow(person, *settings);
        }
        for (const QJsonValue &value : parts("searches")) {
            const QJsonObject part = value.toObject();
            TogetherTas *const search = tas(part.value("tas"));
            if (search == nullptr) continue;
            search->searching = part.value("searching").toBool();
            search->attempts = part.value("attempts").toInteger();
            search->attemptsPerSecond = part.value("perSecond").toDouble();
            updateTasRow(person, *search);
            tases_.set(from + QLatin1Char('/') + search->id, QVariantMap{{"attemptsAt", Now()}});
        }
        if (message.contains("history")) addHistoryRows(person, message.value("history").toArray());
        if (message.contains("position")) setPositionOf(person, message.value("position").toObject());
        updatePersonRow(person);
    } else if (type == QLatin1String("state")) {
        setTasList(person, message.value("tases").toArray(), true, &inflateLeft);
        history_.removeGroup(from + QLatin1Char('/'));
        person.historyKeys.clear();
        addHistoryRows(person, message.value("history").toArray());
        if (message.contains("position")) setPositionOf(person, message.value("position").toObject());
        updatePersonRow(person);
    } else if (type == QLatin1String("lend")) {
        personLending(from, message.value("on").toBool());
    } else if (type == QLatin1String("ask")) {
        const QString row = Id(message.value("row"));
        if (!row.isEmpty()) queueAnswer(QStringLiteral("inputs"), from, row);
    } else if (type == QLatin1String("inputs")) {
        const QString row = Id(message.value("row"));
        if (asked_.erase({from, row}) == 0) return;   // (not asked, or answered already)
        const QString inputs = UnpackInputs(message.value("inputs").toString());
        QString error = Text(message.value("error"), kSourceChars);
        if (error.isEmpty() && inputs.isEmpty()) error = tr("Its inputs did not arrive.");
        emit inputsReceived(from, row, inputs, message.value("seed").toInteger(-1), error);
    } else if (type == QLatin1String("lent")) {
        // how many of this computer's machines the person this window lends to has, and whether a search uses them
        if (lendingTo_.count(from) == 0) return;
        person.mine = Lent{std::clamp(static_cast<int>(message.value("machines").toInt()), 0, 64),
                           message.value("used").toBool()};
        updatePersonRow(person);
        emit lendingChanged();
    } else if (type == QLatin1String("room")) {
        static const QRegularExpression code(QStringLiteral("^[A-Z2-9]{8}$"));
        const QString room = message.value("code").toString();
        // (a room the relay checked is theirs; given again, the same code too: this computer may have stopped
        // lending to it meanwhile)
        if (lendingTo_.count(from) != 0 && code.match(room).hasMatch()) {
            lendRooms_[from] = room;
            updateLending();
        }
    }
}

QString TogetherSession::inputsFrom(const Person &person, const QString &tas, const QString &packed,
                                    qint64 *inflateLeft) const {
    if (packed.isEmpty()) return {};
    qint64 others = 0;
    for (const auto &[id, theirs] : person.tases)
        if (id != tas) others += theirs.inputs.size();
    const qint64 room = std::min({static_cast<qint64>(kInputsBytes), kInputsPerPerson - others, *inflateLeft});
    if (room <= 0) return {};
    const QString inputs = UnpackInputs(packed, room);
    *inflateLeft -= inputs.isEmpty() ? room : inputs.size();   // (a refused one may have cost that much)
    return inputs;
}

void TogetherSession::setTasList(Person &person, const QJsonArray &list, bool full, qint64 *inflateLeft) {
    std::vector<QString> order;
    const qint64 now = Now();
    if (full)
        for (auto &[id, tas] : person.tases) tas.inputs.clear();   // (everything comes again)
    for (const QJsonValue &value : list) {
        if (order.size() >= kMaxTases) break;
        const QJsonObject entry = value.toObject();
        const QString id = Id(entry.value("id"));
        if (id.isEmpty() || std::find(order.begin(), order.end(), id) != order.end()) continue;
        order.push_back(id);
        TogetherTas &tas = person.tases[id];
        tas.id = id;
        tas.name = Text(entry.value("name"), kNameChars);
        if (full) {
            tas.result = Text(entry.value("result"), kResultChars);
            tas.inputs = inputsFrom(person, id, entry.value("inputs").toString(), inflateLeft);
            tas.seed = entry.value("seed").toInteger(-1);
            tas.settingsCode = SettingsCode(entry.value("settingsCode"));
            tas.searching = entry.value("searching").toBool();
            tas.attempts = entry.value("attempts").toInteger();
            tas.attemptsPerSecond = entry.value("perSecond").toDouble();
        }
    }
    for (auto tas = person.tases.begin(); tas != person.tases.end();) {
        if (std::find(order.begin(), order.end(), tas->first) == order.end()) {
            tases_.remove(person.id + QLatin1Char('/') + tas->first);
            tas = person.tases.erase(tas);
        } else {
            ++tas;
        }
    }
    const bool others = order != person.tasOrder;
    person.tasOrder = order;
    if (others) emit shownTasChanged(person.id);
    for (const QString &id : order) {
        updateTasRow(person, person.tases[id]);
        if (full) {
            tases_.set(person.id + QLatin1Char('/') + id, QVariantMap{{"attemptsAt", now}, {"bestAt", now}});
            emit bestReceived(person.id, id);
        }
    }
    updatePersonRow(person);
}

void TogetherSession::addHistoryRows(Person &person, const QJsonArray &rows) {
    for (qsizetype index = 0; index < std::min<qsizetype>(rows.size(), kHistoryPerMessage); ++index) {
        const QJsonObject row = rows.at(index).toObject();
        const QString rowId = Id(row.value("id"));
        if (rowId.isEmpty()) continue;
        const QString key = person.id + QLatin1Char('/') + QString::number(++historySerial_);
        const QString tas = Id(row.value("tas"));
        const auto named = person.tases.find(tas);
        history_.set(key,
                     QVariantMap{{"person", person.id}, {"personName", person.name},
                                 {"rowId", rowId}, {"tas", tas},
                                 {"tasName", named == person.tases.end() ? QString() : named->second.name},
                                 {"result", Text(row.value("result"), kResultChars)},
                                 {"gain", Text(row.value("gain"), kResultChars)},
                                 {"source", Text(row.value("source"), kSourceChars)}, {"at", row.value("at").toInteger()},
                                 {"baseRevision", row.value("rev").toInt(-1)}},
                     QString(), true);
        person.historyKeys.push_back(key);
        while (person.historyKeys.size() > static_cast<std::size_t>(kHistoryKept)) {
            history_.remove(person.historyKeys.front());
            person.historyKeys.pop_front();
        }
    }
}

void TogetherSession::setPositionOf(Person &person, const QJsonObject &position) {
    const QString before = person.position ? person.position->tas : QString();
    person.position = TogetherPosition{Id(position.value("tas")), position.value("time").toInteger(),
                                       Camera(position.value("camera"))};
    if (person.position->tas != before) emit shownTasChanged(person.id);
}

// Why this computer lends nothing now, though someone is lent to ("" when it lends).
QString TogetherSession::lendPause() const {
    return remote_ != nullptr ? remote_->lendingPaused() : QString();
}

void TogetherSession::updatePersonRows() {
    for (const auto &[id, person] : persons_) updatePersonRow(person);
}

void TogetherSession::updatePersonRow(const Person &person) {
    if (person.id.isEmpty() || person.id == you_) return;
    const bool lending = lendingTo_.count(person.id) != 0;
    QString state, pause;
    if (lending) {
        pause = lendPause();
        const bool started = lendRooms_.count(person.id) != 0 && remote_ != nullptr && remote_->lenderRunning();
        state = person.away              ? QStringLiteral("away")
                : !pause.isEmpty()       ? QStringLiteral("paused")
                : person.mine.machines > 0 && started ? QStringLiteral("connected")
                : started                ? QStringLiteral("connecting")
                                         : QStringLiteral("waiting");
    }
    QVariantMap values{{"id", person.id},
                       {"name", person.name},
                       {"isYou", false},
                       {"isHost", person.host},
                       {"away", person.away},
                       {"tases", static_cast<int>(person.tasOrder.size())},
                       {"lendingToThem", lending},
                       {"lendingToYou", lentBy_.count(person.id) != 0},
                       {"lendState", state},
                       {"lendPause", pause},
                       {"myMachines", lending ? person.mine.machines : 0},
                       {"myMachinesUsed", lending && person.mine.used},
                       {"theirMachines", person.theirs.machines},
                       {"theirMachinesUsed", person.theirs.used}};
    if (person.position) {
        const auto tas = person.tases.find(person.position->tas);
        values.insert(QStringLiteral("positionTas"), person.position->tas);
        values.insert(QStringLiteral("positionTasName"), tas == person.tases.end() ? QString() : tas->second.name);
        values.insert(QStringLiteral("positionTime"), person.position->timeMs);
        values.insert(QStringLiteral("camera"), person.position->camera.toVariantMap());
    }
    peopleModel_.set(person.id, values);
}

void TogetherSession::updateTasRow(const Person &person, const TogetherTas &tas) {
    tases_.set(person.id + QLatin1Char('/') + tas.id,
               QVariantMap{{"person", person.id}, {"personName", person.name}, {"id", tas.id}, {"name", tas.name},
                           {"result", tas.result}, {"hasRun", !tas.inputs.isEmpty()}, {"settingsCode", tas.settingsCode},
                           {"searching", tas.searching}, {"attempts", tas.attempts},
                           {"attemptsPerSecond", tas.attemptsPerSecond}, {"away", person.away}},
               person.id + QLatin1Char('/'));
}

void TogetherSession::removePerson(const QString &id) {
    if (persons_.erase(id) == 0) return;
    failAsks(id, tr("That person is no longer in the session."));
    tases_.removeGroup(id + QLatin1Char('/'));
    history_.removeGroup(id + QLatin1Char('/'));
    peopleModel_.remove(id);
    answers_.erase(std::remove_if(answers_.begin(), answers_.end(), [&](const Answer &answer) { return answer.to == id; }),
                   answers_.end());
    if (lendingTo_.erase(id) + lendRooms_.erase(id) != 0) updateLending();
    if (lentBy_.erase(id) != 0) {
        // (the room's code they know no longer works)
        if (remote_ != nullptr) remote_->setSessionRoomOpen(false);
        answerLenders();
        emit lendingChanged();
    }
}

std::vector<TogetherTas> TogetherSession::tasesOf(const QString &id) const {
    std::vector<TogetherTas> list;
    const auto person = persons_.find(id);
    if (person == persons_.end()) return list;
    for (const QString &tas : person->second.tasOrder) list.push_back(person->second.tases.at(tas));
    return list;
}

QString TogetherSession::personName(const QString &id) const {
    const auto person = persons_.find(id);
    return person == persons_.end() ? QString() : person->second.name;
}

std::optional<TogetherPosition> TogetherSession::positionOf(const QString &id) const {
    const auto person = persons_.find(id);
    return person == persons_.end() ? std::nullopt : person->second.position;
}

// ---- what this window shares ----

void TogetherSession::setTases(const std::vector<TogetherTas> &tases) {
    local_.assign(tases.begin(), tases.begin() + static_cast<std::ptrdiff_t>(std::min(tases.size(), kMaxTases)));
    for (auto sent = sentTas_.begin(); sent != sentTas_.end();) {
        const bool kept = std::any_of(local_.begin(), local_.end(), [&](const TogetherTas &tas) { return tas.id == sent->first; });
        sent = kept ? std::next(sent) : sentTas_.erase(sent);
    }
    changed(QStringLiteral("list"));
    for (const TogetherTas &tas : local_) {
        changed(QStringLiteral("best:") + tas.id);
        changed(QStringLiteral("settings:") + tas.id);
        changed(QStringLiteral("search:") + tas.id);
    }
    if (!you_.isEmpty()) peopleModel_.set(you_, QVariantMap{{"tases", static_cast<int>(local_.size())}});
}

void TogetherSession::setTas(const TogetherTas &tas) {
    std::vector<TogetherTas> tases = local_;
    const auto found = std::find_if(tases.begin(), tases.end(), [&](const TogetherTas &other) { return other.id == tas.id; });
    if (found != tases.end()) *found = tas;
    else tases.push_back(tas);
    setTases(tases);
}

void TogetherSession::removeTas(const QString &id) {
    std::vector<TogetherTas> tases = local_;
    tases.erase(std::remove_if(tases.begin(), tases.end(), [&](const TogetherTas &tas) { return tas.id == id; }), tases.end());
    setTases(tases);
}

void TogetherSession::addHistory(const TogetherHistoryRow &row) {
    localHistory_.push_back(row);
    while (localHistory_.size() > static_cast<std::size_t>(kStateHistoryRows)) localHistory_.pop_front();
    unsentHistory_.push_back(row);
    changed(QStringLiteral("history"));
}

void TogetherSession::setPosition(const TogetherPosition &position) {
    TogetherPosition kept = position;
    if (QJsonDocument(kept.camera).toJson(QJsonDocument::Compact).size() > kCameraBytes) kept.camera = QJsonObject();
    localPosition_ = kept;
    changed(QStringLiteral("position"));
}

// Something this window shares changed: it goes in the next update (now, if none went for kUpdateMs and its
// kind was not sent for its own interval; else at the end of those: what it is then, changes in between superseded).
void TogetherSession::changed(const QString &key) {
    if (!welcomed_) return;   // (the state sent on connecting carries it)
    pending_.insert(key);
    scheduleUpdate();
}

void TogetherSession::scheduleUpdate() {
    if (pending_.empty()) return;
    const qint64 now = clock_.elapsed();
    qint64 due = std::numeric_limits<qint64>::max();
    for (const QString &key : pending_) {
        const auto last = lastSent_.find(key);
        due = std::min(due, last == lastSent_.end() ? now : last->second + IntervalOf(key));
    }
    const qint64 at = std::max(due, lastUpdate_ + kUpdateMs);
    if (at <= now) {
        updateTimer_.stop();
        sendUpdate();
        return;
    }
    const int wait = static_cast<int>(at - now);
    if (!updateTimer_.isActive() || updateTimer_.remainingTime() > wait) updateTimer_.start(wait);
}

void TogetherSession::sendUpdate() {
    if (!welcomed_) return;
    const qint64 now = clock_.elapsed();
    if (const qint64 wait = sendBudget_.waitMs(now); wait > 0) {
        updateTimer_.start(static_cast<int>(wait));   // (out of budget: everything due goes once it allows)
        return;
    }
    QJsonObject update{{"type", "update"}};
    std::vector<std::pair<QString, std::function<void()>>> included;   // (what it holds: known to the others once sent)
    for (auto key = pending_.begin(); key != pending_.end();) {
        const auto last = lastSent_.find(*key);
        if (last != lastSent_.end() && last->second + IntervalOf(*key) > now) {
            ++key;   // (not due yet: the next update)
            continue;
        }
        QJsonObject larger = update;
        if (const std::function<void()> known = addToUpdate(*key, larger)) {
            if (QJsonDocument(larger).toJson(QJsonDocument::Compact).size() > kUpdateBytes) {
                if (!included.empty()) break;   // (it and the rest next time)
                diagnostics::Log("together: %s is too large to share", qUtf8Printable(*key));
                known();
                key = pending_.erase(key);
                continue;
            }
            update = larger;
            included.emplace_back(*key, known);
        }
        key = pending_.erase(key);
    }
    if (!included.empty()) {
        if (!send(update)) {   // (nothing of it went: all of it again)
            for (const auto &[key, known] : included) pending_.insert(key);
            updateTimer_.start(kUpdateMs);
            return;
        }
        lastUpdate_ = now;
        for (const auto &[key, known] : included) {
            known();
            lastSent_[key] = now;
            ++sent_[QStringLiteral("update/") + key.section(QLatin1Char(':'), 0, 0)];
        }
    }
    if (!unsentHistory_.empty()) pending_.insert(QStringLiteral("history"));
    scheduleUpdate();
}

bool TogetherSession::searchWorthSending(const TogetherTas &tas, const Sent &sent) const {
    if (!sent.known || tas.searching != sent.searching) return true;
    if (!tas.searching) return tas.attempts != sent.attempts;   // (its final count)
    // the others count on at its speed: sent again when the speed changes by a quarter, or now and then
    if (std::abs(tas.attemptsPerSecond - sent.perSecond) > 0.25 * std::max(sent.perSecond, 1.0)) return true;
    return clock_.elapsed() - sent.searchAt >= kAttemptsRefreshMs && tas.attempts != sent.attempts;
}

std::function<void()> TogetherSession::addToUpdate(const QString &key, QJsonObject &update) {
    const auto local = [&](const QString &id) -> const TogetherTas * {
        const auto found = std::find_if(local_.begin(), local_.end(), [&](const TogetherTas &tas) { return tas.id == id; });
        return found == local_.end() ? nullptr : &*found;
    };
    const auto append = [&](const char *field, const QJsonValue &value) {
        QJsonArray list = update.value(QLatin1String(field)).toArray();
        list.append(value);
        update.insert(QLatin1String(field), list);
    };
    if (key == QLatin1String("list")) {
        QJsonArray list;
        for (const TogetherTas &tas : local_) list.append(QJsonObject{{"id", tas.id}, {"name", tas.name}});
        if (list == sentList_) return {};
        update.insert(QStringLiteral("tases"), list);
        return [this, list] { sentList_ = list; };
    }
    if (key.startsWith(QLatin1String("best:"))) {
        const TogetherTas *const tas = local(key.mid(5));
        if (tas == nullptr) return {};
        const Sent &known = sentTas_[tas->id];
        if (tas->result == known.result && tas->inputs == known.inputs && tas->seed == known.seed) return {};
        // only the inputs: the map is the session's
        const QString packed = PackInputs(tas->inputs);
        QJsonObject best{{"tas", tas->id}, {"result", tas->result}};
        if (packed.size() <= kBestBytes) best.insert(QStringLiteral("inputs"), packed);
        if (tas->seed >= 0) best.insert(QStringLiteral("seed"), tas->seed);
        append("bests", best);
        return [this, id = tas->id, result = tas->result, inputs = tas->inputs, seed = tas->seed] {
            Sent &told = sentTas_[id];
            told.result = result;
            told.inputs = inputs;
            told.seed = seed;
        };
    }
    if (key.startsWith(QLatin1String("settings:"))) {
        const TogetherTas *const tas = local(key.mid(9));
        if (tas == nullptr || tas->settingsCode == sentTas_[tas->id].settingsCode) return {};
        append("settings", QJsonObject{{"tas", tas->id}, {"code", tas->settingsCode}});
        return [this, id = tas->id, code = tas->settingsCode] { sentTas_[id].settingsCode = code; };
    }
    if (key.startsWith(QLatin1String("search:"))) {
        const TogetherTas *const tas = local(key.mid(7));
        if (tas == nullptr || !searchWorthSending(*tas, sentTas_[tas->id])) return {};
        append("searches", QJsonObject{{"tas", tas->id}, {"searching", tas->searching}, {"attempts", tas->attempts},
                                       {"perSecond", tas->attemptsPerSecond}});
        return [this, id = tas->id, searching = tas->searching, attempts = tas->attempts,
                perSecond = tas->attemptsPerSecond] {
            Sent &told = sentTas_[id];
            told.known = true;
            told.searching = searching;
            told.attempts = attempts;
            told.perSecond = perSecond;
            told.searchAt = clock_.elapsed();
        };
    }
    if (key == QLatin1String("history")) {
        if (unsentHistory_.empty()) return {};
        QJsonArray rows;
        const std::size_t count = std::min(unsentHistory_.size(), static_cast<std::size_t>(kHistoryPerMessage));
        for (std::size_t index = 0; index < count; ++index) rows.append(RowJson(unsentHistory_[index]));
        update.insert(QStringLiteral("history"), rows);
        return [this, count] {
            unsentHistory_.erase(unsentHistory_.begin(), unsentHistory_.begin() + static_cast<std::ptrdiff_t>(count));
        };
    }
    if (key == QLatin1String("position")) {
        if (!localPosition_ || localPosition_ == sentPosition_) return {};
        update.insert(QStringLiteral("position"), PositionJson(*localPosition_));
        return [this, position = localPosition_] { sentPosition_ = position; };
    }
    return {};
}

QJsonObject TogetherSession::tasState(const TogetherTas &tas, bool withInputs) const {
    QJsonObject state{{"id", tas.id}, {"name", tas.name}, {"result", tas.result}, {"settingsCode", tas.settingsCode},
                      {"searching", tas.searching}, {"attempts", tas.attempts}, {"perSecond", tas.attemptsPerSecond}};
    const QString packed = withInputs ? PackInputs(tas.inputs) : QString();
    if (!packed.isEmpty() && packed.size() <= kBestBytes) state.insert(QStringLiteral("inputs"), packed);
    if (tas.seed >= 0) state.insert(QStringLiteral("seed"), tas.seed);
    return state;
}

// Everything this window shares, to one person (a newcomer) or to everyone (on connecting).
bool TogetherSession::sendState(const QString &to) {
    if (!welcomed_) return false;
    // (a newcomer gets the rows already sent; those still waiting go to everyone with the next history message)
    const std::size_t rows = localHistory_.size() - (to.isEmpty() ? 0 : std::min(localHistory_.size(), unsentHistory_.size()));
    QJsonArray history;
    for (std::size_t index = 0; index < rows; ++index) history.append(RowJson(localHistory_[index]));
    bool withInputs = true;
    QJsonObject state;
    for (int attempt = 0; attempt < 2; ++attempt) {
        QJsonArray tases;
        for (const TogetherTas &tas : local_) tases.append(tasState(tas, withInputs));
        state = QJsonObject{{"type", "state"}, {"tases", tases}, {"history", history}};
        if (localPosition_) state.insert(QStringLiteral("position"), PositionJson(*localPosition_));
        if (!to.isEmpty()) state.insert(QStringLiteral("to"), to);
        if (QJsonDocument(state).toJson(QJsonDocument::Compact).size() <= kStateBytes) break;
        withInputs = false;   // too large: the bests' inputs go one by one
    }
    if (!send(state)) return false;
    if (!to.isEmpty() && withInputs) return true;
    if (to.isEmpty()) {
        // everyone knows everything now
        sentList_ = QJsonArray();
        for (const TogetherTas &tas : local_) {
            sentList_.append(QJsonObject{{"id", tas.id}, {"name", tas.name}});
            Sent &known = sentTas_[tas.id];
            known = Sent{true, tas.result, withInputs ? tas.inputs : QString(), tas.settingsCode, tas.seed,
                         tas.searching, tas.attempts, tas.attemptsPerSecond, clock_.elapsed()};
        }
        sentPosition_ = localPosition_;
        unsentHistory_.clear();
        pending_.clear();
    }
    if (!withInputs) {
        for (const TogetherTas &tas : local_) {
            if (to.isEmpty()) sentTas_[tas.id].inputs.clear();
            else sentTas_[tas.id].inputs = QStringLiteral("\x01");   // (everyone gets it again: the newcomer too)
            changed(QStringLiteral("best:") + tas.id);
        }
    }
    return true;
}

// ---- answering the others ----

void TogetherSession::queueAnswer(const QString &kind, const QString &to, const QString &row) {
    int asks = 0;
    for (const Answer &answer : answers_) {
        if (answer.kind == kind && answer.to == to && answer.row == row) return;   // (waiting already)
        if (answer.kind == QLatin1String("inputs") && answer.to == to) ++asks;
    }
    if (kind == QLatin1String("inputs") && asks >= kAsksQueued) {
        ++sent_[QStringLiteral("dropped/inputs")];   // (someone asking faster than anyone branches)
        return;
    }
    answers_.push_back(Answer{kind, to, row});
    sendAnswers();
}

// The answers waiting, as the budgets allow: each its own, and the updates' reserve of the whole.
void TogetherSession::sendAnswers() {
    while (welcomed_ && !answers_.empty()) {
        const qint64 now = clock_.elapsed();
        const qint64 wait = std::max(answerBudget_.waitMs(now), sendBudget_.waitMs(now, kAnswerReserve));
        if (wait > 0) {
            ++sent_[QStringLiteral("held/") + answers_.front().kind];
            if (!answerTimer_.isActive()) answerTimer_.start(static_cast<int>(wait));
            return;
        }
        const Answer answer = answers_.front();
        answers_.pop_front();
        const auto person = persons_.find(answer.to);
        if (person == persons_.end() || person->second.away) continue;   // (gone: told again when back)
        bool sent = false;
        if (answer.kind == QLatin1String("state")) {
            sent = sendState(answer.to);
        } else if (answer.kind == QLatin1String("lend")) {
            const bool on = lendingTo_.count(answer.to) != 0;
            sent = send(QJsonObject{{"type", "lend"}, {"to", answer.to}, {"on", on}});
            if (sent && on) toldLend_.insert(answer.to);
            else if (sent) toldLend_.erase(answer.to);
        } else if (answer.kind == QLatin1String("room")) {
            // (the room as it is now; its secret proves to the relay it is this window's, and goes no further)
            const QString code = remote_ != nullptr ? remote_->sessionRoomCode() : QString();
            if (code.isEmpty() || lentBy_.count(answer.to) == 0) continue;
            sent = send(QJsonObject{{"type", "room"}, {"to", answer.to}, {"code", code},
                                    {"secret", remote_->sessionRoomSecret()}});
        } else if (answer.kind == QLatin1String("inputs")) {
            sent = answerAsk(answer.to, answer.row);
        } else if (answer.kind == QLatin1String("lent")) {
            // (as it is now: the latest count)
            if (lentBy_.count(answer.to) == 0) continue;
            const Lent &lent = person->second.theirs;
            sent = send(QJsonObject{{"type", "lent"}, {"to", answer.to}, {"machines", lent.machines}, {"used", lent.used}});
        }
        if (sent) answerBudget_.tokens -= 1.0;
    }
}

// ---- lending ----

void TogetherSession::setRemoteSearch(RemoteSearch *remote) {
    remote_ = remote;
    if (remote == nullptr) return;
    // (a new code to give; or the room closed or failed: opened again while people lend)
    connect(remote, &RemoteSearch::sessionRoomChanged, this, &TogetherSession::answerLenders);
    connect(remote, &RemoteSearch::groupsChanged, this, &TogetherSession::roomsLentChanged);
    // (the lent machine started or ended, this computer's GPU busy or free: the lending's state)
    connect(remote, &RemoteSearch::groupsChanged, this, &TogetherSession::updatePersonRows);
}

// This computer stopped lending to a room it was given (the room ended, or its connection to it did): the
// borrower is asked for its room again (it answers with the code of the room it has now, a new one if it
// opened one), at most every kAskRoomAgainMs.
void TogetherSession::roomsLentChanged() {
    if (remote_ == nullptr) return;
    const QStringList lent = remote_->roomLending();
    std::vector<QString> ended;
    for (const auto &[person, code] : lendRooms_)
        if (!lent.contains(code)) ended.push_back(person);
    for (const QString &person : ended) {
        lendRooms_.erase(person);
        if (lendingTo_.count(person) == 0) continue;
        const qint64 now = clock_.elapsed();
        const auto last = askedAgain_.find(person);
        const int wait = last == askedAgain_.end() ? 0 : static_cast<int>(std::max<qint64>(0, last->second + kAskRoomAgainMs - now));
        askedAgain_[person] = now + wait;
        diagnostics::Log("together: the room of %s ended here: asking for it again", qUtf8Printable(person));
        QTimer::singleShot(wait, this, [this, person, generation = generation_] {
            if (generation != generation_ || lendingTo_.count(person) == 0 || lendRooms_.count(person) != 0) return;
            queueAnswer(QStringLiteral("lend"), person);
        });
    }
}

void TogetherSession::askInputs(const QString &person, const QString &rowId) {
    if (persons_.count(person) == 0 || rowId.isEmpty()) {
        emit inputsReceived(person, rowId, {}, -1, tr("That person is no longer in the session."));
        return;
    }
    const quint64 ask = ++askSerial_;
    if (!asked_.emplace(std::pair(person, rowId), ask).second) return;   // (asked already: one answer)
    QTimer::singleShot(kAskMs, this, [this, person, rowId, ask] {
        const auto waiting = asked_.find({person, rowId});
        if (waiting == asked_.end() || waiting->second != ask) return;
        asked_.erase(waiting);
        emit inputsReceived(person, rowId, {}, -1, tr("No answer came: try again."));
    });
    if (!send(QJsonObject{{"type", "ask"}, {"to", person}, {"row", rowId}})) {
        asked_.erase({person, rowId});
        emit inputsReceived(person, rowId, {}, -1,
                            socket_ != nullptr && welcomed_ ? tr("Too many messages at once: try again in a moment.")
                                                            : tr("Not connected to the session."));
    }
}

bool TogetherSession::answerAsk(const QString &from, const QString &rowId) {
    QString inputs;
    qint64 seed = -1;
    QJsonObject answer{{"type", "inputs"}, {"to", from}, {"row", rowId}};
    if (inputsProvider_ && inputsProvider_(rowId, &inputs, &seed) && !inputs.isEmpty()) {
        const QString packed = PackInputs(inputs);
        if (!packed.isEmpty() && packed.size() <= kBestBytes) {
            answer.insert(QStringLiteral("inputs"), packed);
            if (seed >= 0) answer.insert(QStringLiteral("seed"), seed);
        } else {
            answer.insert(QStringLiteral("error"), tr("Its inputs are too long to send."));
        }
    } else {
        answer.insert(QStringLiteral("error"), tr("Its inputs are no longer there."));
    }
    return send(answer);
}

void TogetherSession::lendTo(const QString &person, bool lend) {
    if (lend == (lendingTo_.count(person) != 0) || persons_.count(person) == 0) return;
    persons_[person].mine = Lent{};
    if (lend) {
        lendingTo_.insert(person);
    } else {
        lendingTo_.erase(person);
        lendRooms_.erase(person);
        updateLending();
    }
    queueAnswer(QStringLiteral("lend"), person);
    updatePersonRow(persons_[person]);
    emit lendingChanged();
}

// Someone lends to this window, or no more: whoever lends gets the room's code (their window asking again gets
// it again); whoever stops leaves a room whose code they know, so it closes and another opens for the others.
void TogetherSession::personLending(const QString &from, bool on) {
    const bool was = lentBy_.count(from) != 0;
    if (on && was) {
        queueAnswer(QStringLiteral("room"), from);
        return;
    }
    if (on == was) return;
    if (on) {
        lentBy_.insert(from);
        queueAnswer(QStringLiteral("room"), from);
    } else {
        lentBy_.erase(from);
        if (persons_.count(from) != 0) persons_[from].theirs = Lent{};
        if (remote_ != nullptr) remote_->setSessionRoomOpen(false);
    }
    if (persons_.count(from) != 0) updatePersonRow(persons_[from]);
    answerLenders();
    emit lendingChanged();
}

// The room of the people lending to this window: open while anyone lends (opened again when it ends, at most
// every kReopenMs), closed when nobody does; a new code goes to every one of them.
void TogetherSession::answerLenders() {
    if (remote_ == nullptr) return;
    if (lentBy_.empty()) {
        remote_->setSessionRoomOpen(false);
        answeredRoom_.clear();
        return;
    }
    if (!remote_->sessionRoomOpen()) {
        if (sinceRoomOpened_.isValid() && sinceRoomOpened_.elapsed() < kReopenMs) {
            if (!reopenTimer_.isActive()) reopenTimer_.start(static_cast<int>(kReopenMs - sinceRoomOpened_.elapsed()));
            return;
        }
        sinceRoomOpened_.restart();
        answeredRoom_.clear();
        remote_->setSessionRoomOpen(true);   // (its code comes with RemoteSearch::sessionRoomChanged)
        return;
    }
    const QString code = remote_->sessionRoomCode();
    if (code.isEmpty() || code == answeredRoom_) return;
    answeredRoom_ = code;
    for (const QString &person : lentBy_) queueAnswer(QStringLiteral("room"), person);
}

// This computer lends to the rooms of the people it lends to (beside its groups).
void TogetherSession::updateLending() {
    if (remote_ != nullptr) {
        QStringList codes;
        for (const auto &[person, code] : lendRooms_) codes << code;
        // (its machines say whose they are: this window's person in the session)
        remote_->setRoomLending(codes, you_);
    }
    updatePersonRows();
    emit lendingChanged();
}

void TogetherSession::setLentMachines(const std::map<QString, Lent> &lent) {
    for (auto &[id, person] : persons_) {
        const auto found = lent.find(id);
        const Lent now = lentBy_.count(id) != 0 && found != lent.end() ? found->second : Lent{};
        if (now == person.theirs) continue;
        person.theirs = now;
        updatePersonRow(person);
        if (lentBy_.count(id) != 0) queueAnswer(QStringLiteral("lent"), id);
    }
}

}  // namespace forevertas::app::remote
