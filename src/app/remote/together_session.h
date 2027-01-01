#ifndef FOREVERTAS_APP_REMOTE_TOGETHER_SESSION_H
#define FOREVERTAS_APP_REMOTE_TOGETHER_SESSION_H

// TAS together (docs/REMOTE.md, "TAS together"): people TASing one map at once,
// through a session on the relay. Everyone owns their TASes; the session shows
// each person's TASes, live bests (their inputs, against the session's map),
// settings (as settings codes), history and where they are (timeline time,
// camera), and lets someone lend their computer to another person's searches
// (through that person's room, as their own machines join it).
//
// TogetherSession is one window's side: it creates or joins a session, sends
// what this window shares (only what changed, throttled: the relay is billed
// for every message it receives) and keeps what the others share as list
// models for the TAS together panel.
//
// The others are not trusted: what they send is bounded (each text, each
// list, inputs as they unpack, all of a person's inputs together) and what
// they ask of this window (states, a row's inputs, a room's code) is answered
// within a budget of its own, so that nobody can make it send more than the
// relay takes.

#include "app/remote/remote_groups.h"

#include <QAbstractListModel>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

class QNetworkAccessManager;
class QWebSocket;

namespace forevertas::app::remote {

class RemoteSearch;

// One TAS as TAS together shows it (the window maps its TASes to this).
struct TogetherTas {
    QString id;                       // its owner's id for it (the same while the session lives)
    QString name;
    QString result;                   // its best's result as shown ("" for its base inputs)
    QString inputs;                   // its best's inputs as script text, on the session's map ("" before any)
    qint64 seed = -1;                 // the validation seed the inputs start from (-1: the session map's)
    QString settingsCode;             // its setup as a settings code
    bool searching = false;
    qint64 attempts = 0;              // the attempts its searches made
    double attemptsPerSecond = 0.0;   // while searching
};

// One history row, compact: what a history list shows of it. Its inputs are
// not sent with it: whoever wants them asks its owner (askInputs).
struct TogetherHistoryRow {
    QString id;       // its owner's id for it (to ask for its inputs)
    QString tas;
    QString result;   // as shown
    QString gain;     // as shown ("-0.12"), against the TAS's row before
    QString source;   // where it came from (a tab, a search, a restart), as shown
    qint64 at = 0;    // when, in ms since the epoch
    int baseRevision = -1;   // the TAS's base revision its restart searched from (-1: unknown)
};

// Where someone is: the TAS they look at, the time on its timeline, their camera.
struct TogetherPosition {
    QString tas;
    qint64 timeMs = 0;
    QJsonObject camera;   // small: which camera, or a free camera's pose
    bool operator==(const TogetherPosition &other) const {
        return tas == other.tas && timeMs == other.timeMs && camera == other.camera;
    }
};

// A list model whose rows are keyed by text, each row a map of role name to
// value (QML reads the names as roles). Rows that share a key prefix (a
// person's) stay together.
class TogetherListModel final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    explicit TogetherListModel(QStringList roles, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    int count() const { return static_cast<int>(rows_.size()); }

    // Sets a row's values (the others kept); only the roles that changed are
    // signalled. A new row goes after the last one whose key starts with
    // `group` (at the end if none), or first with `first`.
    void set(const QString &key, const QVariantMap &values, const QString &group = QString(), bool first = false);
    void remove(const QString &key);
    void removeGroup(const QString &group);
    int indexOf(const QString &key) const;
    QVariantMap row(const QString &key) const;
    Q_INVOKABLE QVariantMap get(int row) const;

signals:
    void countChanged();

private:
    QStringList roles_;
    std::vector<std::pair<QString, QVariantMap>> rows_;
};

class TogetherSession final : public QObject {
    Q_OBJECT
    Q_PROPERTY(Status status READ status NOTIFY statusChanged)
    // Why it ended or could not start, or "" (Idle, Connected).
    Q_PROPERTY(QString message READ message NOTIFY statusChanged)
    Q_PROPERTY(QString invite READ invite NOTIFY sessionChanged)
    Q_PROPERTY(QString name READ name NOTIFY sessionChanged)
    Q_PROPERTY(QString mapUid READ mapUid NOTIFY sessionChanged)
    Q_PROPERTY(QString mapName READ mapName NOTIFY sessionChanged)
    // The session's map as a run code (what a window that joins loads).
    Q_PROPERTY(QString mapRunCode READ mapRunCode NOTIFY sessionChanged)
    // This window's person ("p1"...) and whether it started the session.
    Q_PROPERTY(QString you READ you NOTIFY sessionChanged)
    Q_PROPERTY(bool host READ host NOTIFY sessionChanged)
    // The ForeverTAS@home group whose members see the session in their list ("": invite only).
    Q_PROPERTY(QString group READ group NOTIFY sessionChanged)
    // The name the others see for this window (setYourName changes it, in the session too).
    Q_PROPERTY(QString yourName READ yourName NOTIFY yourNameChanged)
    // Rows: id, name, isYou, isHost, away, tases (how many), lendingToThem, lendingToYou,
    //       positionTas, positionTasName, positionTime, camera;
    //       lending to them: lendState ("waiting": for their room's code, "connecting": this computer's lent
    //       machine starting or joining their room, "connected", "paused": this computer lends nothing now,
    //       lendPause says why, "away": they are away), myMachines (this computer's machines connected to their
    //       room, as they say), myMachinesUsed (a search of theirs uses them);
    //       lending to you: theirMachines (their machines connected to this window's room), theirMachinesUsed (a
    //       search here uses them).
    Q_PROPERTY(QAbstractItemModel *people READ people CONSTANT)
    // The others' TASes, a person's together. Rows: person, personName, id, name, result, hasRun (its best's
    //       inputs are here), settingsCode, searching, attempts, attemptsPerSecond, attemptsAt (ms since the
    //       epoch, here), bestAt, away (its person is away: what is shown is as last heard). While searching
    //       (and not away): attempts now = attempts + attemptsPerSecond * (now - attemptsAt) / 1000.
    Q_PROPERTY(QAbstractItemModel *tases READ tases CONSTANT)
    // The others' history rows, newest first. Rows: person, personName, rowId, tas, tasName, result, gain,
    //       source, at, baseRevision.
    Q_PROPERTY(QAbstractItemModel *history READ history CONSTANT)

public:
    enum class Status { Idle, Connecting, Connected, Reconnecting, Ended };
    Q_ENUM(Status)

    explicit TogetherSession(QObject *parent = nullptr);
    ~TogetherSession() override;

    // Who this window is (default: this ForeverTAS's member) and the relay (default: RelayUrl()).
    void setMember(const Member &member);
    void setRelay(const QUrl &relay);

    Status status() const { return status_; }
    QString message() const { return message_; }
    QString invite() const { return invite_; }
    QString name() const { return name_; }
    QString mapUid() const { return mapUid_; }
    QString mapName() const { return mapName_; }
    QString mapRunCode() const { return mapRunCode_; }
    QString you() const { return you_; }
    bool host() const { return host_; }
    QString group() const { return group_; }
    QString yourName() const;
    QAbstractItemModel *people() { return &peopleModel_; }
    QAbstractItemModel *tases() { return &tases_; }
    QAbstractItemModel *history() { return &history_; }

    // Starts a session on a map (its run code: what the others load) and joins it; shown to a group's
    // members when `group` is given (this ForeverTAS must be one).
    Q_INVOKABLE void create(const QString &mapUid, const QString &mapName, const QString &mapRunCode,
                            const QString &name = QString(), const QString &group = QString());
    // Joins by invite ("SESSIONID-KEY", from someone in it or a group's list).
    Q_INVOKABLE void join(const QString &invite);
    // The name the others see (kept as this ForeverTAS's member name): in the session at once.
    Q_INVOKABLE void setYourName(const QString &name);
    // Leaves (the session goes on for the others).
    Q_INVOKABLE void leave();
    // Ends the session for everyone (its host only).
    Q_INVOKABLE void close();
    // The sessions a group's members see: groupSessionsListed gives
    // [{id, invite, name, map: {uid, name}, since, people: [{name, host?, away?}]}].
    Q_INVOKABLE void listGroupSessions(const QString &group);
    // Lends this computer to someone's searches on the session's map, or no more (opt-in, per person).
    Q_INVOKABLE void lendTo(const QString &person, bool lend);
    Q_INVOKABLE bool lendingTo(const QString &person) const { return lendingTo_.count(person) != 0; }

    // What this window shares. setTases: all its TASes, every time anything
    // changes (renames, bests, settings, searching, attempts): only what
    // changed is sent. setTas: one of them (added if new); removeTas: one gone.
    void setTases(const std::vector<TogetherTas> &tases);
    void setTas(const TogetherTas &tas);
    void removeTas(const QString &id);
    void addHistory(const TogetherHistoryRow &row);
    // Where this window is: as often as it changes (sent at most 3 times a second, the last one always).
    void setPosition(const TogetherPosition &position);

    // A person's TASes as received (for code, not QML).
    std::vector<TogetherTas> tasesOf(const QString &person) const;
    QString personName(const QString &person) const;

    // A history row's inputs, asked of its owner (on demand: rows travel without them); inputsReceived follows.
    Q_INVOKABLE void askInputs(const QString &person, const QString &rowId);
    // What answers the others' asks for this window's rows: the row's inputs and seed, false if it has none.
    using InputsProvider = std::function<bool(const QString &rowId, QString *inputs, qint64 *seed)>;
    void setInputsProvider(InputsProvider provider) { inputsProvider_ = std::move(provider); }
    std::optional<TogetherPosition> positionOf(const QString &person) const;

    // Lending goes through the remote searching of this window: a room of its
    // own opened for the people who lend to it (its machines search only on
    // the session's map; a new code whenever someone stops lending), and this
    // computer lent to the rooms of the people it lends to (rooms the relay
    // checked are theirs).
    void setRemoteSearch(RemoteSearch *remote);
    // The rooms this window lends to: person -> pairing code.
    std::map<QString, QString> lendRooms() const { return lendRooms_; }
    // The machines lent to this window, by the person lending them: how many are connected to its room, and
    // whether a search here uses them. Each lender is told (when it changes), so that their window can say so.
    struct Lent {
        int machines = 0;
        bool used = false;
        bool operator==(const Lent &other) const { return machines == other.machines && used == other.used; }
    };
    void setLentMachines(const std::map<QString, Lent> &lent);

    // Messages sent to the relay so far, by type ("update", "state", "ping"...; "update/best": updates that
    // carried a best, and so on; "held/state"...: answers not sent yet for the budget, "dropped/inputs": asks
    // not answered), and their bytes.
    std::map<QString, int> sentCounts() const { return sent_; }
    qint64 sentBytes() const { return sentBytes_; }

    // The session of an invite, or "" if it is not one.
    static QString SessionOfInvite(const QString &invite);
    // Whether an invite's last letter checks the rest (false: it is mistyped).
    static bool InviteChecks(const QString &invite);
    static QChar InviteCheck(const QString &text);
    // Throttling: everything due goes in one message (an update), at most one every kUpdateMs; and each kind
    // of thing at most once every (ms):
    static constexpr int kUpdateMs = 334;
    static constexpr int kPositionMs = 334;
    static constexpr int kListMs = 500;
    static constexpr int kBestMs = 2000;
    static constexpr int kSettingsMs = 1000;
    static constexpr int kSearchMs = 250;
    static constexpr int kHistoryMs = 2000;
    static constexpr int kAttemptsRefreshMs = 30000;   // attempts sent again while searching at an even speed
    static constexpr int kReopenMs = 5000;             // a lent-to room that ended is opened again after at least this
    static constexpr int kAskRoomAgainMs = 15000;      // a lender asks for a borrower's room again at most this often
    static constexpr int kTooFastWaitMs = 15000;       // closed by the relay for too many messages: back after this
    // What this window sends at most (the relay takes a burst of 60, then 10 a second): every message but leaving
    // and closing; and of that, what answers the others (states to newcomers, a row's inputs, a room's code,
    // lending said again), which leaves kAnswerReserve messages for its own updates.
    static constexpr double kSendBurst = 50, kSendPerSecond = 8;
    static constexpr double kAnswerBurst = 16, kAnswerPerSecond = 1, kAnswerReserve = 10;
    static constexpr int kAsksQueued = 4;   // a person's asks waiting for an answer at most (more are dropped)
    // What the others send, bounded: ids (TASes, rows) of more characters are dropped, names, results and sources
    // cut, settings codes of more dropped; inputs unpack to at most kInputsBytes and kInputsRatio times their
    // packed size (kInputsFloor at least), and a person's inputs together to kInputsPerPerson characters (a best
    // beyond goes without its inputs).
    static constexpr int kIdChars = 64, kNameChars = 100, kResultChars = 40, kSourceChars = 200;
    static constexpr int kSettingsCodeChars = 16 * 1024;
    static constexpr int kInputsBytes = 2 * 1024 * 1024, kInputsRatio = 32, kInputsFloor = 64 * 1024;
    static constexpr qint64 kInputsPerPerson = 4 * 1024 * 1024;

    // Inputs as they travel: zlib, then base64 ("" if they are too large to send: InputsFit); and back ("" if it
    // is not that, or unpacks to more than InputsFit allows).
    static QString PackInputs(const QString &script);
    static QString UnpackInputs(const QString &packed, qint64 maxBytes = kInputsBytes);
    // Whether inputs of this size (UTF-8 bytes) may travel packed in this many characters.
    static bool InputsFit(qint64 bytes, qint64 packedChars);

    // Tests: the connection drops (as the network does); a message sent as is.
    void dropConnection();
    void sendRaw(const QString &text);

signals:
    void statusChanged();
    void sessionChanged();
    void yourNameChanged();
    void personJoined(const QString &person);
    void personLeft(const QString &person);
    // Someone looks at another of their TASes, or has other TASes.
    void shownTasChanged(const QString &person);
    // Someone started or stopped lending to this window, or the rooms it lends to changed.
    void lendingChanged();
    void groupSessionsListed(const QString &group, const QVariantList &sessions, const QString &error);
    // A person's TAS has a new best (its inputs in tasesOf).
    void bestReceived(const QString &person, const QString &tas);
    // The answer to askInputs: the inputs and seed, or why not (error).
    void inputsReceived(const QString &person, const QString &rowId, const QString &inputs, qint64 seed,
                        const QString &error);
    // What the relay refused (a message too large, too many).
    void relayError(const QString &message);

private:
    struct Person {
        QString id, name;
        bool host = false, away = false;
        Lent theirs, mine;   // their machines lent here; this computer's machines in their room (as they say)
        std::vector<QString> tasOrder;
        std::map<QString, TogetherTas> tases;
        std::deque<QString> historyKeys;
        std::optional<TogetherPosition> position;
    };
    struct Sent {   // what the others were last told of one TAS
        bool known = false;
        QString result, inputs, settingsCode;
        qint64 seed = -1;
        bool searching = false;
        qint64 attempts = 0;
        double perSecond = 0.0;
        qint64 searchAt = 0;   // (clock_ ms)
    };

    void setStatus(Status status, const QString &message = QString());
    void connectSocket();
    void closeSocket();
    void reconnectLater();
    void received(const QString &text);
    void welcome(const QJsonObject &message);
    void fromPerson(const QString &from, const QJsonObject &message);
    bool send(const QJsonObject &message);
    void resetSession();
    void endTies();
    void failAsks(const QString &person, const QString &why);

    // A token bucket: `size` messages at once, then `perSecond`.
    struct Budget {
        double size = 0, perSecond = 0, tokens = 0;
        qint64 at = 0;
        void refill(qint64 now);
        qint64 waitMs(qint64 now, double reserve = 0);   // until a message can go (keeping `reserve`), 0: now
    };
    // What answers the others, queued and sent within the answers' budget (built when sent, so it is current;
    // the same answer to the same person waiting once).
    struct Answer {
        QString kind, to, row;   // kind: "state", "lend", "room", "inputs" (row: the row asked), "lent"
    };
    void queueAnswer(const QString &kind, const QString &to, const QString &row = QString());
    void sendAnswers();

    // what this window shares
    void changed(const QString &key);
    void scheduleUpdate();
    void sendUpdate();
    // Adds what `key` has new to an update; what marks it as known to the others, for when it was sent (none: nothing new).
    std::function<void()> addToUpdate(const QString &key, QJsonObject &update);
    QJsonObject tasState(const TogetherTas &tas, bool withInputs) const;
    bool sendState(const QString &to);
    bool searchWorthSending(const TogetherTas &tas, const Sent &sent) const;

    // what the others share
    Person &person(const QString &id);
    void updatePersonRow(const Person &person);
    void updatePersonRows();
    QString lendPause() const;
    void updateTasRow(const Person &person, const TogetherTas &tas);
    void setTasList(Person &person, const QJsonArray &list, bool full, qint64 *inflateLeft);
    // A best's inputs from a person (packed), within what they may still have; "" if not.
    QString inputsFrom(const Person &person, const QString &tas, const QString &packed, qint64 *inflateLeft) const;
    void addHistoryRows(Person &person, const QJsonArray &rows);
    void setPositionOf(Person &person, const QJsonObject &position);
    void removePerson(const QString &id);
    void personLending(const QString &from, bool on);
    void updateLending();
    void answerLenders();
    void roomsLentChanged();
    bool answerAsk(const QString &from, const QString &rowId);

    Member member_;
    bool memberSet_ = false;
    QUrl relay_;
    QNetworkAccessManager *network_ = nullptr;
    QWebSocket *socket_ = nullptr;
    QTimer reconnectTimer_, pingTimer_;
    QElapsedTimer clock_, sincePong_;
    int reconnects_ = 0;
    quint64 generation_ = 0;   // (a reply for an earlier session is dropped)
    bool wanted_ = false;   // should be connected
    bool welcomed_ = false;

    Status status_ = Status::Idle;
    QString message_;
    QString sessionId_, key_, invite_, name_, mapUid_, mapName_, mapRunCode_, you_, group_;
    bool host_ = false;

    // this window's TASes, history and position; and what the others were last told of them
    std::vector<TogetherTas> local_;
    std::deque<TogetherHistoryRow> localHistory_;
    std::vector<TogetherHistoryRow> unsentHistory_;
    std::optional<TogetherPosition> localPosition_, sentPosition_;
    QJsonArray sentList_;
    std::map<QString, Sent> sentTas_;
    std::map<QString, qint64> lastSent_;   // key -> clock_ ms
    std::set<QString> pending_;   // keys changed since they were last sent
    QTimer updateTimer_;
    qint64 lastUpdate_ = -1000000;
    Budget sendBudget_{kSendBurst, kSendPerSecond, kSendBurst, 0};
    Budget answerBudget_{kAnswerBurst, kAnswerPerSecond, kAnswerBurst, 0};
    std::deque<Answer> answers_;
    QTimer answerTimer_;

    std::map<QString, Person> persons_;
    TogetherListModel peopleModel_{{"id", "name", "isYou", "isHost", "away", "tases", "lendingToThem", "lendingToYou",
                                    "positionTas", "positionTasName", "positionTime", "camera", "lendState", "lendPause",
                                    "myMachines", "myMachinesUsed", "theirMachines", "theirMachinesUsed"}};
    TogetherListModel tases_{{"person", "personName", "id", "name", "result", "hasRun", "settingsCode", "searching",
                              "attempts", "attemptsPerSecond", "attemptsAt", "bestAt", "away"}};
    TogetherListModel history_{{"person", "personName", "rowId", "tas", "tasName", "result", "gain", "source", "at",
                                "baseRevision"}};
    quint64 historySerial_ = 0;

    // lending: the people this window lends to, their rooms, and the people lending to it
    QPointer<RemoteSearch> remote_;
    std::set<QString> lendingTo_, lentBy_;
    std::set<QString> toldLend_;   // who was last told this window lends to them (told when it no longer does)
    std::map<QString, QString> lendRooms_;
    QString answeredRoom_;   // the room code the lenders were given
    QElapsedTimer sinceRoomOpened_;   // (a room that keeps failing is opened again at most every kReopenMs)
    QTimer reopenTimer_;
    std::map<QString, qint64> askedAgain_;   // person -> clock_ ms: asked for their room again (theirs ended)

    InputsProvider inputsProvider_;
    std::map<std::pair<QString, QString>, quint64> asked_;   // (person, row) asked and not answered yet: which ask
    quint64 askSerial_ = 0;

    std::map<QString, int> sent_;
    qint64 sentBytes_ = 0;
};

}  // namespace forevertas::app::remote

#endif
