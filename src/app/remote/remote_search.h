#ifndef FOREVERTAS_APP_REMOTE_REMOTE_SEARCH_H
#define FOREVERTAS_APP_REMOTE_REMOTE_SEARCH_H

// Remote searching in the window (docs/REMOTE.md): a room on the relay that
// other machines join with its code, the machines that joined, and which of
// them a search uses (each as one more device). And ForeverTAS@home: the
// groups this ForeverTAS is a member of, lending this computer to them and
// searching with their machines (a group is one more device).

#include "app/remote/remote_hub.h"

#include <QObject>
#include <QSet>
#include <QTimer>
#include <QString>
#include <QVariantList>

#include <map>
#include <memory>
#include <vector>

class QNetworkAccessManager;
class QProcess;

namespace forevertas::app::remote {

class RemoteSearch final : public QObject {
    Q_OBJECT
    // A room is open (or opening): machines can join with its code.
    Q_PROPERTY(bool open READ open WRITE setOpen NOTIFY changed)
    Q_PROPERTY(QString code READ code NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    // [{id, name, backend, used}]: the machines that joined.
    Q_PROPERTY(QVariantList workers READ workers NOTIFY changed)
    // How a machine joins: the command for this room's code (and the same
    // with the code hidden).
    Q_PROPERTY(QString workerCommand READ workerCommand NOTIFY changed)
    Q_PROPERTY(QString hiddenWorkerCommand READ hiddenWorkerCommand NOTIFY changed)
    // The name the groups see for this ForeverTAS (its machines' credit).
    Q_PROPERTY(QString memberName READ memberName WRITE setMemberName NOTIFY groupsChanged)
    // [{id, name, invite, owner, isPublic, lend, search, lending, connected, machines, searches, yours,
    //   members, credits: [{name, you, attempts, hours}]}]: the groups joined.
    Q_PROPERTY(QVariantList groups READ groups NOTIFY groupsChanged)
    // What the last group action said (a failure, or what happened).
    Q_PROPERTY(QString groupMessage READ groupMessage NOTIFY groupsChanged)
    // What this computer lends to groups: its GPU (if ForeverTAS searches on one here), CPU threads (0: none).
    Q_PROPERTY(bool lendGpu READ lendGpu WRITE setLendGpu NOTIFY groupsChanged)
    Q_PROPERTY(int lendCpuThreads READ lendCpuThreads WRITE setLendCpuThreads NOTIFY groupsChanged)
    Q_PROPERTY(int cpuThreads READ cpuThreads CONSTANT)
    Q_PROPERTY(bool hasGpu READ hasGpu NOTIFY localGpusChanged)
    // It lends something.
    Q_PROPERTY(bool canLend READ canLend NOTIFY groupsChanged)
    // What lending could not lend, as the lending process said ("": nothing wrong).
    Q_PROPERTY(QString lenderProblem READ lenderProblem NOTIFY groupsChanged)
    // This computer: [{name, backend, ready, status}] its graphics cards ForeverTAS knows; its processor.
    Q_PROPERTY(QVariantList localGpus READ localGpus NOTIFY localGpusChanged)
    Q_PROPERTY(QString cpuName READ cpuName CONSTANT)
    // The machines in the room: [{id, name, parts: [{key, name, detail, used}]}] (each GPU, the CPU's threads).
    Q_PROPERTY(QVariantList roomMachines READ roomMachines NOTIFY changed)

public:
    explicit RemoteSearch(QObject *parent = nullptr);
    ~RemoteSearch() override;
    // What must be over before the process ends (the destructor's work, once): for an app that ends without
    // destroying this (main.cpp).
    void shutDown();

    bool open() const { return open_; }
    void setOpen(bool open);
    QString code() const { return hub_.roomCode(); }
    QString status() const { return status_; }
    QVariantList workers() const;
    QString workerCommand() const;
    QString hiddenWorkerCommand() const;
    // A code as shown while codes are hidden: a dot per character.
    Q_INVOKABLE QString hidden(const QString &text) const;
    Q_INVOKABLE void copyText(const QString &text) const;
    Q_INVOKABLE void setUsed(const QString &id, bool used);

    QString memberName() const;
    void setMemberName(const QString &name);
    QVariantList groups() const;
    QString groupMessage() const { return groupMessage_; }
    bool canLend() const;
    QVariantList localGpus() const;
    QString cpuName() const;
    QVariantList roomMachines() const;
    bool hasGpu() const;
    bool lendGpu() const;
    void setLendGpu(bool lend);
    // A GPU module was installed or went: the cards shown, and lent from now on.
    void refreshLocalGpus();
    int lendCpuThreads() const;
    void setLendCpuThreads(int threads);
    int cpuThreads() const;
    Q_INVOKABLE void createGroup(const QString &name);
    // An invite ("GROUPID-KEY"), or "public" for the public pool.
    Q_INVOKABLE void joinGroup(const QString &invite);
    Q_INVOKABLE void leaveGroup(const QString &id);
    Q_INVOKABLE void newInvite(const QString &id);
    Q_INVOKABLE void setLending(const QString &id, bool lend);
    Q_INVOKABLE void setSearching(const QString &id, bool search);
    Q_INVOKABLE void refreshGroups();

    // Where lent machines find the game (the window's Packs folder), and
    // whether this computer searches on its GPU now (lending waits meanwhile).
    void setPacksDirectory(const QString &directory);
    void setLocalGpuBusy(bool busy);
    // The ForeverTAS lent machines run (default: this one; tests: the app beside them).
    void setLenderApp(const QString &app) { lenderApp_ = app; }
    // Lends this computer to other people's rooms as well (TAS together: their pairing codes), before its
    // groups. A room that ends (with its window) is not lent to again until it is given again. Its machines
    // tell the rooms whose they are (`lender`: the person in the session).
    void setRoomLending(const QStringList &codes, const QString &lender = QString());
    QStringList roomLending() const { return lendRooms_; }
    // The lent machine runs (for a group or a room).
    bool lenderRunning() const;
    // ForeverTAS closes: nothing is lent any more.
    void endLending();
    // Why this computer lends nothing now though it would ("" when nothing stops it): it searches on its GPU,
    // nothing is set to lend, no Packs folder.
    QString lenderProblem() const { return lenderProblem_; }
    QString lendingPaused() const;
    // Tests: the groups' connections drop, as when the network or the relay fails.
    void dropGroupConnections();

    // TAS together: a room of its own for the people who lend to this window in a session (TogetherSession
    // opens and closes it, and gives its code to them alone). Its machines search only for searches on the
    // session's map (setSessionMapKey), never for this window's other searches.
    void setSessionRoomOpen(bool open);
    bool sessionRoomOpen() const { return sessionOpen_; }
    QString sessionRoomCode() const { return sessionHub_.roomCode(); }
    QString sessionRoomSecret() const { return sessionHub_.roomSecret(); }
    void setSessionMapKey(const QString &mapKey);
    QString sessionMapKey() const { return sessionMapKey_; }
    // The machines in the session's room: worker id -> the person in the session who lent it ("" unknown).
    std::map<QString, QString> sessionMachines() const;
    // The device name a search uses for one of them (as SearchDevice::remote).
    static QString SessionDevice(const QString &worker);
    RemoteHub &sessionHub() { return sessionHub_; }

    // The machines a search on a map (its key, as TASes have it) uses, as devices (each calibrates its own
    // batches): the room's, the groups searched with, and on the session's map the session room's.
    std::vector<SearchDevice> devices(const QString &mapKey = QString()) const;
    // The machine a device (SearchDevice::remote) is: its name ("" unknown).
    QString deviceMachineName(const QString &device) const;
    RemoteHub &hub() { return hub_; }

signals:
    void changed();
    void groupsChanged();
    // The session room opened (its code), closed or failed.
    void sessionRoomChanged();
    // The machines a search would use changed.
    void devicesChanged();
    // This computer's graphics cards changed (a GPU module installed).
    void localGpusChanged();

private:
    RemoteHub hub_;
    bool open_ = false;
    RemoteHub sessionHub_;
    bool sessionOpen_ = false;
    QString sessionMapKey_;
    QString status_;
    QSet<QString> unused_;

    struct Joined {
        QString id, name, invite;
        bool owner = false, lend = false, search = false;
        QJsonObject status;
        std::unique_ptr<RemoteHub> hub;   // searching with it
    };
    void load();
    void save() const;
    void joined(const QJsonObject &answer, const QString &invite, bool owner);
    void updateGroup(Joined &group);   // its hub as its choices say, and the lending
    // One lent machine for every group lent to (its desk takes them one search at a time, the public pool last).
    void updateLending();
    void startLender(const QStringList &ids);
    void stopLender();
    void restartLenders();
    QNetworkAccessManager *network();

    std::map<QString, Joined> groups_;
    QString groupMessage_;
    QString packsDirectory_;
    QString lenderApp_;
    bool lendingOver_ = false;
    QProcess *lender_ = nullptr;
    QString lenderProblem_;   // what the lending process said it cannot lend ("": nothing)
    QStringList lentTo_;   // the groups it lends to ("room:CODE": a room)
    QStringList lendRooms_;
    QString roomLender_;
    bool localGpuBusy_ = false;
    QNetworkAccessManager *network_ = nullptr;
    QTimer statusTimer_;
};

}  // namespace forevertas::app::remote

#endif
