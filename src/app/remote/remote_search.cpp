#include "app/remote/remote_search.h"

#include "app/app_settings.h"
#include "app/compute_modules.h"
#include "app/remote/peer_text.h"
#include "app/remote/remote_groups.h"
#include "app/remote/remote_worker.h"
#include "diagnostics/diagnostics_log.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QSysInfo>

#include <algorithm>
#include <memory>
#include <mutex>
#include <thread>

namespace forevertas::app::remote {

namespace {

// A group's hub lives as long as the window (a search may be running on it when its group is left or unticked).
std::mutex groupHubsLock;
std::map<QString, std::unique_ptr<RemoteHub>> groupHubs;

RemoteHub *GroupHub(const QString &id, bool make) {
    std::lock_guard<std::mutex> guard(groupHubsLock);
    std::unique_ptr<RemoteHub> &hub = groupHubs[id];
    if (!hub && make) hub = std::make_unique<RemoteHub>();
    return hub.get();
}

const QString kGroupDevice = QStringLiteral("group:");
const QString kSessionDevice = QStringLiteral("session:");
const QString kRoomLending = QStringLiteral("room:");

// A hub's workers as devices (each GPU one, its CPU one on every thread it lends), but those unused.
void AddWorkerDevices(std::vector<SearchDevice> &devices, const RemoteHub &hub, const QString &prefix,
                      const QSet<QString> &unused) {
    for (const QString &id : hub.workers()) {
        const QJsonObject hello = hub.workerHello(id);
        for (const QJsonValue &value : hello.value("gpus").toArray()) {
            const QString backendName = value.toObject().value("backend").toString();
            const auto backend = ParsePhysicsBackend(backendName.toStdString());
            if (!backend || unused.contains(id + QLatin1Char('/') + backendName)) continue;
            SearchDevice device;
            device.remote = (prefix + id).toStdString();
            device.backend = *backend;
            device.calibrate = true;
            device.parallelSampleCount = 1u;
            devices.push_back(device);
        }
        const int threads = hello.value("cpu").toObject().value("threads").toInt();
        if (threads <= 0 || unused.contains(id + QStringLiteral("/cpu"))) continue;
        SearchDevice device;
        device.remote = (prefix + id).toStdString();
        device.backend = threads > 1 ? PhysicsBackend::MultiThreadedCpu : PhysicsBackend::OptimizedCpu;
        device.parallelSampleCount = static_cast<std::uint32_t>(threads);
        devices.push_back(device);
    }
}

}  // namespace

RemoteSearch::RemoteSearch(QObject *parent) : QObject(parent) {
    ComputeModules::Instance().SetRemoteRunner([this](const SearchRequest &request, const SearchRunControl *control) {
        const QString device = QString::fromStdString(request.remoteDevice);
        if (device.startsWith(kGroupDevice)) {
            RemoteHub *const hub = GroupHub(device.mid(kGroupDevice.size()), false);
            if (hub == nullptr) throw std::runtime_error("remote: that group is not connected");
            return hub->runOnGroup(request, control);
        }
        if (device.startsWith(kSessionDevice))
            return sessionHub_.runOnWorker(device.mid(kSessionDevice.size()), request, control);
        return hub_.runOnWorker(device, request, control);
    });
    connect(&hub_, &RemoteHub::roomChanged, this, [this](const QString &code) {
        if (code.isEmpty()) {
            open_ = false;
            status_ = tr("The room closed.");
        } else {
            status_ = tr("Machines join with the code below.");
        }
        emit changed();
        emit devicesChanged();
    });
    connect(&hub_, &RemoteHub::roomFailed, this, [this](const QString &why) {
        open_ = false;
        status_ = tr("No room: %1").arg(why);
        emit changed();
    });
    connect(&hub_, &RemoteHub::workersChanged, this, [this] {
        emit changed();
        emit devicesChanged();
    });
    sessionHub_.setChecksLiveBests(true);   // (its machines are other people's)
    connect(&sessionHub_, &RemoteHub::roomChanged, this, [this](const QString &code) {
        if (code.isEmpty()) sessionOpen_ = false;   // (it ended by itself: TogetherSession opens another)
        emit sessionRoomChanged();
        emit devicesChanged();
    });
    connect(&sessionHub_, &RemoteHub::roomFailed, this, [this](const QString &why) {
        diagnostics::Log("together: no room for the people lending here: %s", qUtf8Printable(why));
        sessionOpen_ = false;
        emit sessionRoomChanged();
    });
    connect(&sessionHub_, &RemoteHub::workersChanged, this, &RemoteSearch::devicesChanged);
    load();
    statusTimer_.setInterval(60 * 1000);
    connect(&statusTimer_, &QTimer::timeout, this, &RemoteSearch::refreshGroups);
    statusTimer_.start();
    QTimer::singleShot(0, this, [this] {
        for (auto &[id, group] : groups_) updateGroup(group);
        refreshGroups();
    });
}

// ForeverTAS closes: the lending process goes with it, and none starts any more.
void RemoteSearch::endLending() {
    lendingOver_ = true;
    stopLender();
}

RemoteSearch::~RemoteSearch() { shutDown(); }

void RemoteSearch::shutDown() {
    endLending();
    // (killed: each ends at once)
    for (QProcess *const process : findChildren<QProcess *>()) process->waitForFinished(2000);
    // (before the application: their sockets are its objects)
    std::lock_guard<std::mutex> guard(groupHubsLock);
    groupHubs.clear();
}

void RemoteSearch::setOpen(bool open) {
    if (open == open_) return;
    open_ = open;
    if (open) {
        status_ = tr("Opening a room...");
        hub_.openRoom();
    } else {
        status_.clear();
        hub_.closeRoom();
    }
    emit changed();
}

void RemoteSearch::setSessionRoomOpen(bool open) {
    if (open == sessionOpen_) return;
    sessionOpen_ = open;
    if (open) {
        sessionHub_.openRoom();   // (a new code each time: an old one no longer works)
    } else {
        sessionHub_.closeRoom();
    }
    emit sessionRoomChanged();
}

void RemoteSearch::setSessionMapKey(const QString &mapKey) {
    if (mapKey == sessionMapKey_) return;
    sessionMapKey_ = mapKey;
    emit devicesChanged();
}

QVariantList RemoteSearch::workers() const {
    // one entry a thing a machine lends: each GPU, its CPU (key: machine/backend)
    QVariantList list;
    for (const QString &id : hub_.workers()) {
        const QJsonObject hello = hub_.workerHello(id);
        for (const QJsonValue &value : hello.value("gpus").toArray()) {
            const QJsonObject gpu = value.toObject();
            const QString key = id + QLatin1Char('/') + gpu.value("backend").toString();
            list.append(QVariantMap{{"id", id}, {"key", key}, {"name", PeerText(gpu.value("name").toString(), 100)},
                                    {"backend", gpu.value("backend").toString()}, {"threads", 0},
                                    {"used", !unused_.contains(key)}});
        }
        const QJsonObject cpu = hello.value("cpu").toObject();
        if (cpu.value("threads").toInt() > 0) {
            const QString key = id + QStringLiteral("/cpu");
            list.append(QVariantMap{{"id", id}, {"key", key}, {"name", PeerText(cpu.value("name").toString(), 100)},
                                    {"backend", QStringLiteral("cpu")}, {"threads", cpu.value("threads").toInt()},
                                    {"used", !unused_.contains(key)}});
        }
    }
    return list;
}

QString RemoteSearch::workerCommand() const {
    const QString code = hub_.roomCode();
    return code.isEmpty() ? QString()
                          : QStringLiteral("ForeverTAS --worker %1 --packs /path/to/TmForever/Packs").arg(code);
}

QString RemoteSearch::hiddenWorkerCommand() const {
    const QString code = hub_.roomCode();
    return code.isEmpty() ? QString()
                          : QStringLiteral("ForeverTAS --worker %1 --packs /path/to/TmForever/Packs").arg(hidden(code));
}

QString RemoteSearch::hidden(const QString &text) const {
    return QString(text.size(), QChar(0x2022));
}

void RemoteSearch::copyText(const QString &text) const {
    if (QClipboard *const clipboard = QGuiApplication::clipboard()) clipboard->setText(text);
}

void RemoteSearch::setUsed(const QString &id, bool used) {
    if (used == !unused_.contains(id)) return;
    if (used) {
        unused_.remove(id);
    } else {
        unused_.insert(id);
    }
    emit changed();
    emit devicesChanged();
}

std::vector<SearchDevice> RemoteSearch::devices(const QString &mapKey) const {
    std::vector<SearchDevice> devices;
    AddWorkerDevices(devices, hub_, QString(), unused_);
    // the people lending in a session: for searches on its map alone (what the session shares)
    if (!sessionMapKey_.isEmpty() && mapKey == sessionMapKey_) AddWorkerDevices(devices, sessionHub_, kSessionDevice, {});
    // the groups searched with: each one device, whatever machines it is given
    for (const auto &[id, group] : groups_) {
        if (!group.search) continue;
        const RemoteHub *const hub = GroupHub(id, false);
        if (hub == nullptr || !hub->groupOpen()) continue;
        SearchDevice device;
        device.backend = PhysicsBackend::Cuda;   // (each machine searches on its own kind of GPU)
        device.calibrate = true;
        device.parallelSampleCount = 1u;
        device.remote = (kGroupDevice + id).toStdString();
        devices.push_back(device);
    }
    return devices;
}

QString RemoteSearch::deviceMachineName(const QString &device) const {
    if (device.startsWith(kGroupDevice)) {
        const auto group = groups_.find(device.mid(kGroupDevice.size()));
        return group != groups_.end() ? tr("group %1").arg(group->second.name) : QString();
    }
    const bool session = device.startsWith(kSessionDevice);
    const QJsonObject hello = session ? sessionHub_.workerHello(device.mid(kSessionDevice.size()))
                                      : hub_.workerHello(device);
    const QString machine = PeerText(hello.value("machine").toString(), 100);
    return machine.isEmpty() ? device : machine;
}

// ---- groups (ForeverTAS@home) ----

QNetworkAccessManager *RemoteSearch::network() {
    if (network_ == nullptr) network_ = new QNetworkAccessManager(this);
    return network_;
}

void RemoteSearch::load() {
    const QJsonArray saved =
            QJsonDocument::fromJson(AppSettings::Instance().value(QStringLiteral("remote/groups")).toByteArray()).array();
    for (const QJsonValue &value : saved) {
        const QJsonObject object = value.toObject();
        Joined group;
        group.id = object.value("id").toString();
        if (group.id.isEmpty()) continue;
        group.name = PeerText(object.value("name").toString(), 100);
        group.invite = object.value("invite").toString();
        group.owner = object.value("owner").toBool();
        group.lend = object.value("lend").toBool();
        group.search = object.value("search").toBool();
        groups_[group.id] = std::move(group);
    }
}

void RemoteSearch::save() const {
    QJsonArray saved;
    for (const auto &[id, group] : groups_)
        saved.append(QJsonObject{{"id", id}, {"name", group.name}, {"invite", group.invite},
                                 {"owner", group.owner}, {"lend", group.lend}, {"search", group.search}});
    AppSettings::Instance().setShared(QStringLiteral("remote/groups"),
                                     QJsonDocument(saved).toJson(QJsonDocument::Compact));
}

QString RemoteSearch::memberName() const {
    const QString name = CurrentMember().name;
    return name.isEmpty() ? QSysInfo::machineHostName() : name;
}

void RemoteSearch::setMemberName(const QString &name) {
    if (name.trimmed() == memberName()) return;
    SetMemberName(name);
    // the groups learn it when this member joins again (a member's join keeps its credit)
    for (const auto &[id, group] : groups_) {
        Member member = CurrentMember();
        member.name = memberName();
        GroupRequest(network(), id, QStringLiteral("join"), member, QJsonObject{{"invite", group.invite}},
                     [](const QJsonObject &, const QString &) {});
    }
    emit groupsChanged();
}

QVariantList RemoteSearch::groups() const {
    QVariantList list;
    for (const auto &[id, group] : groups_) {
        const RemoteHub *const hub = GroupHub(id, false);
        QVariantList credits;
        for (const QJsonValue &value : group.status.value("credits").toArray()) {
            QVariantMap credit = value.toObject().toVariantMap();
            credit.insert(QStringLiteral("name"), PeerText(credit.value(QStringLiteral("name")).toString(), 100));
            credits.append(credit);
        }
        list.append(QVariantMap{{"id", id},
                                {"name", group.name},
                                {"invite", id == QLatin1String("public") ? QString() : group.invite},
                                {"owner", group.owner},
                                {"isPublic", id == QLatin1String("public")},
                                {"lend", group.lend},
                                {"search", group.search},
                                {"lending", lender_ != nullptr && lender_->state() == QProcess::Running &&
                                                    lentTo_.contains(id)},
                                {"connected", hub != nullptr && hub->groupOpen()},
                                {"machines", group.status.value("machines").toInt()},
                                {"searches", group.status.value("searches").toInt()},
                                {"yours", group.status.value("yours").toInt()},
                                {"members", group.status.value("members").toInt()},
                                {"credits", credits}});
    }
    return list;
}

void RemoteSearch::joined(const QJsonObject &answer, const QString &invite, bool owner) {
    const QString id = answer.value("id").toString();
    Joined &group = groups_[id];
    group.id = id;
    group.name = PeerText(answer.value("name").toString(), 100);
    if (!invite.isEmpty()) group.invite = invite;
    group.owner = group.owner || owner;
    save();
    groupMessage_ = id == QLatin1String("public") ? tr("You are in the public pool.") : tr("You are in %1.").arg(group.name);
    updateGroup(group);
    refreshGroups();
    emit groupsChanged();
}

void RemoteSearch::createGroup(const QString &name) {
    Member member = CurrentMember();
    member.name = memberName();
    GroupRequest(network(), QString(), QStringLiteral("create"), member, QJsonObject{{"name", name.trimmed()}},
                 [this](const QJsonObject &answer, const QString &error) {
                     if (!error.isEmpty()) {
                         groupMessage_ = tr("No group: %1").arg(error);
                         emit groupsChanged();
                         return;
                     }
                     joined(answer, answer.value("invite").toString(), true);
                 });
}

void RemoteSearch::joinGroup(const QString &invite) {
    const QString id = GroupOfInvite(invite);
    if (id.isEmpty()) {
        groupMessage_ = tr("That is not an invite (it looks like ABCD2345-0123456789AB).");
        emit groupsChanged();
        return;
    }
    Member member = CurrentMember();
    member.name = memberName();
    GroupRequest(network(), id, QStringLiteral("join"), member, QJsonObject{{"invite", invite.trimmed()}},
                 [this, id, invite](QJsonObject answer, const QString &error) {
                     if (!error.isEmpty()) {
                         groupMessage_ = tr("Not joined: %1").arg(error);
                         emit groupsChanged();
                         return;
                     }
                     answer.insert("id", id);
                     joined(answer, id == QLatin1String("public") ? QString() : invite.trimmed(), false);
                 });
}

void RemoteSearch::leaveGroup(const QString &id) {
    const auto found = groups_.find(id);
    if (found == groups_.end()) return;
    if (RemoteHub *const hub = GroupHub(id, false)) hub->closeRoom();
    Member member = CurrentMember();
    GroupRequest(network(), id, QStringLiteral("leave"), member, {}, [](const QJsonObject &, const QString &) {});
    groupMessage_ = tr("You left %1.").arg(found->second.name);
    groups_.erase(found);
    save();
    updateLending();
    emit groupsChanged();
    emit devicesChanged();
}

void RemoteSearch::newInvite(const QString &id) {
    GroupRequest(network(), id, QStringLiteral("invite"), CurrentMember(), {},
                 [this, id](const QJsonObject &answer, const QString &error) {
                     const auto found = groups_.find(id);
                     if (found == groups_.end()) return;
                     if (!error.isEmpty()) {
                         groupMessage_ = tr("No new invite: %1").arg(error);
                     } else {
                         found->second.invite = answer.value("invite").toString();
                         save();
                         groupMessage_ = tr("New invite for %1: the old one no longer works.").arg(found->second.name);
                     }
                     emit groupsChanged();
                 });
}

void RemoteSearch::setLending(const QString &id, bool lend) {
    const auto found = groups_.find(id);
    if (found == groups_.end() || found->second.lend == lend) return;
    found->second.lend = lend;
    save();
    updateGroup(found->second);
    emit groupsChanged();
}

void RemoteSearch::setSearching(const QString &id, bool search) {
    const auto found = groups_.find(id);
    if (found == groups_.end() || found->second.search == search) return;
    found->second.search = search;
    save();
    updateGroup(found->second);
    emit groupsChanged();
    emit devicesChanged();
}

void RemoteSearch::refreshGroups() {
    for (const auto &[id, group] : groups_) {
        GroupRequest(network(), id, QStringLiteral("status"), CurrentMember(), {},
                     [this, id = id](const QJsonObject &answer, const QString &error) {
                         const auto found = groups_.find(id);
                         if (found == groups_.end()) return;
                         if (error.isEmpty()) {
                             found->second.status = answer;
                             const QString name = PeerText(answer.value("name").toString(), 100);
                             if (!name.isEmpty()) found->second.name = name;
                         }
                         emit groupsChanged();
                     });
    }
}

void RemoteSearch::setPacksDirectory(const QString &directory) {
    if (directory == packsDirectory_) return;
    packsDirectory_ = directory;
    restartLenders();
}

void RemoteSearch::setLocalGpuBusy(bool busy) {
    if (busy == localGpuBusy_) return;
    localGpuBusy_ = busy;
    for (auto &[id, group] : groups_) updateGroup(group);
    emit groupsChanged();
}

void RemoteSearch::dropGroupConnections() {
    for (const auto &[id, group] : groups_)
        if (RemoteHub *const hub = GroupHub(id, false)) hub->closeRoom();
}

bool RemoteSearch::hasGpu() const {
    return ComputeModules::Instance().Status(PhysicsBackend::Cuda).ready ||
           ComputeModules::Instance().Status(PhysicsBackend::Hip).ready;
}

QVariantList RemoteSearch::localGpus() const {
    QVariantList gpus;
    for (const PhysicsBackend backend : {PhysicsBackend::Cuda, PhysicsBackend::Hip}) {
        const compute::GpuStatus status = ComputeModules::Instance().Status(backend);
        if (status.deviceName.empty() && !status.ready) continue;
        gpus.append(QVariantMap{{"name", QString::fromStdString(status.deviceName)},
                                {"backend", backend == PhysicsBackend::Cuda ? QStringLiteral("CUDA") : QStringLiteral("HIP")},
                                {"ready", status.ready},
                                {"status", status.ready ? QString() : QString::fromStdString(status.diagnostic)}});
    }
    return gpus;
}

QString RemoteSearch::cpuName() const {
    return CpuName();
}

QVariantList RemoteSearch::roomMachines() const {
    QVariantList machines;
    std::map<QString, QVariantList> parts;
    for (const QVariant &value : workers()) {
        const QVariantMap entry = value.toMap();
        const int threads = entry.value("threads").toInt();
        parts[entry.value("id").toString()].append(QVariantMap{
                {"key", entry.value("key")},
                {"name", entry.value("name")},
                {"detail", threads == 1 ? tr("1 CPU thread") : threads > 1 ? tr("%1 CPU threads").arg(threads)
                                                  : entry.value("backend").toString().toUpper()},
                {"used", entry.value("used")}});
    }
    for (auto &[id, list] : parts) {
        const QString name = PeerText(hub_.workerHello(id).value("machine").toString(), 100);
        machines.append(QVariantMap{{"id", id}, {"name", name.isEmpty() ? id : name}, {"parts", list}});
    }
    return machines;
}

bool RemoteSearch::canLend() const {
    return (lendGpu() && hasGpu()) || lendCpuThreads() > 0;
}

bool RemoteSearch::lendGpu() const {
    return AppSettings::Instance().value(QStringLiteral("remote/lendGpu"), true).toBool();
}

void RemoteSearch::setLendGpu(bool lend) {
    if (lend == lendGpu()) return;
    AppSettings::Instance().setValue(QStringLiteral("remote/lendGpu"), lend);
    restartLenders();
}

int RemoteSearch::cpuThreads() const {
    return static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
}

int RemoteSearch::lendCpuThreads() const {
    // by default all but two per GPU lent (each GPU is fed from the CPU)
    const int automatic = std::max(0, cpuThreads() - (lendGpu() && hasGpu() ? 2 : 0));
    return std::clamp(AppSettings::Instance().value(QStringLiteral("remote/lendCpuThreads"), automatic).toInt(), 0,
                      cpuThreads());
}

void RemoteSearch::setLendCpuThreads(int threads) {
    threads = std::clamp(threads, 0, cpuThreads());
    if (threads == lendCpuThreads()) return;
    AppSettings::Instance().setValue(QStringLiteral("remote/lendCpuThreads"), threads);
    restartLenders();
}

void RemoteSearch::refreshLocalGpus() {
    emit localGpusChanged();
    restartLenders();
}

// what is lent changed: the lent machines start again with it
void RemoteSearch::restartLenders() {
    stopLender();
    updateLending();
    emit groupsChanged();
}

void RemoteSearch::updateGroup(Joined &group) {
    if (group.search) {
        const bool made = GroupHub(group.id, false) == nullptr;
        RemoteHub *const hub = GroupHub(group.id, true);
        if (made) {
            const QString id = group.id;
            connect(hub, &RemoteHub::groupChanged, this, [this, id](bool open) {
                emit groupsChanged();
                emit devicesChanged();
                if (open) return;
                // dropped (the network, the relay): connected again a little later, while still searched with
                QTimer::singleShot(5000, this, [this, id] {
                    const auto found = groups_.find(id);
                    if (found != groups_.end() && found->second.search) updateGroup(found->second);
                });
            });
        }
        if (!hub->roomActive()) hub->openGroup(GroupUrl(group.id, QStringLiteral("client"), CurrentMember()));
    } else if (RemoteHub *const hub = GroupHub(group.id, false)) {
        hub->closeRoom();
    }
    updateLending();
}

void RemoteSearch::setRoomLending(const QStringList &codes, const QString &lender) {
    if (codes == lendRooms_ && lender == roomLender_) return;
    if (lender != roomLender_ && !lendRooms_.isEmpty()) stopLender();   // (its machines say whose they are anew)
    lendRooms_ = codes;
    roomLender_ = lender;
    updateLending();
}

bool RemoteSearch::lenderRunning() const {
    return lender_ != nullptr && lender_->state() != QProcess::NotRunning;
}

QString RemoteSearch::lendingPaused() const {
    if (!canLend()) return tr("nothing is set to lend (Edit > Preferences > Remote)");
    if (packsDirectory_.isEmpty() || !QDir(packsDirectory_).exists()) return tr("the Packs folder is not set");
    if (localGpuBusy_) return tr("this computer is searching on its GPU: lending waits until that search stops");
    return {};
}

std::map<QString, QString> RemoteSearch::sessionMachines() const {
    std::map<QString, QString> machines;
    for (const QString &id : sessionHub_.workers())
        machines[id] = sessionHub_.workerHello(id).value(QStringLiteral("lender")).toString();
    return machines;
}

QString RemoteSearch::SessionDevice(const QString &worker) {
    return kSessionDevice + worker;
}

void RemoteSearch::updateLending() {
    QStringList wanted;
    if (!lendingOver_ && !localGpuBusy_ && lendingPaused().isEmpty()) {
        for (const QString &code : lendRooms_) wanted << kRoomLending + code;   // (rooms first: as a machine's own)
        for (const auto &[id, group] : groups_)
            if (group.lend && id != QLatin1String("public")) wanted << id;
        const auto pool = groups_.find(QStringLiteral("public"));
        if (pool != groups_.end() && pool->second.lend) wanted << pool->first;   // (the public pool last)
    }
    if (wanted == lentTo_ && (lender_ != nullptr || wanted.isEmpty())) return;
    stopLender();
    if (!wanted.isEmpty()) startLender(wanted);
}

// The lent machine: this ForeverTAS as a worker for every group lent to, in a process of its own (in bubblewrap on
// Linux: the system read-only, no home folder but the Packs and the GPU modules; on Windows an AppContainer).
void RemoteSearch::startLender(const QStringList &ids) {
    auto *process = new QProcess(this);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    QStringList urls;
    for (const QString &id : ids)
        if (id.startsWith(kRoomLending)) {
            // (a TAS together room: its machines say whose they are)
            QUrl room = WorkerUrl(id.mid(kRoomLending.size()));
            if (!roomLender_.isEmpty()) room.setQuery(QStringLiteral("lender=") + QString::fromLatin1(QUrl::toPercentEncoding(roomLender_)));
            urls << room.toString(QUrl::FullyEncoded);
        } else {
            urls << GroupUrl(id, QStringLiteral("worker"), CurrentMember()).toString(QUrl::FullyEncoded);
        }
    environment.insert(QStringLiteral("FOREVERTAS_WORKER_URLS"), urls.join(QLatin1Char('\n')));
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    // the GPUs this window searches on: the lender says so when one does not start in its sandbox
    QStringList ready;
    for (const PhysicsBackend backend : {PhysicsBackend::Cuda, PhysicsBackend::Hip})
        if (ComputeModules::Instance().Status(backend).ready)
            ready << QString::fromLatin1(PhysicsBackendId(backend).data(), static_cast<int>(PhysicsBackendId(backend).size()));
    environment.insert(QStringLiteral("FOREVERTAS_LEND_GPUS"), ready.join(QLatin1Char(',')));
    // the GPU modules where this window has them: in a Windows AppContainer, the app's local data folder is one of
    // the container's own, without them
    if (!environment.contains(QStringLiteral("FOREVERTAS_COMPUTE_DIR")))
        environment.insert(QStringLiteral("FOREVERTAS_COMPUTE_DIR"), ComputeModules::InstallDirectory());
    process->setProcessEnvironment(environment);
    process->setProcessChannelMode(QProcess::MergedChannels);
    const QString app = lenderApp_.isEmpty() ? QCoreApplication::applicationFilePath() : lenderApp_;
    const LendCommand command = LenderCommand(
            app, packsDirectory_,
            {ComputeModules::InstallDirectory(), qEnvironmentVariable("FOREVERTAS_COMPUTE_DIR"),
             qEnvironmentVariable("APPDIR", QCoreApplication::applicationDirPath())},
            {QStringLiteral("--lend"), lendGpu() ? QStringLiteral("gpu,cpu") : QStringLiteral("cpu"),
             QStringLiteral("--cpu-threads"), QString::number(lendCpuThreads())});
    // What it printed last, and whether the worker itself has spoken: a sandbox that refuses to start it says why
    // in a line of its own.
    struct Said {
        bool worker = false;
        QByteArray last;
    };
    const auto said = std::make_shared<Said>();
    connect(process, &QProcess::readyRead, this, [this, process, said] {
        while (process->canReadLine()) {
            const QByteArray line = process->readLine().trimmed();
            diagnostics::Log("lent: %s", line.constData());
            if (line.contains("worker:")) said->worker = true;
            else if (!line.isEmpty()) said->last = line.left(300);
            if (lender_ != process) continue;
            static const QByteArray kProblem = "worker: problem: ";
            if (const qsizetype at = line.indexOf(kProblem); at >= 0) {
                lenderProblem_ = QString::fromUtf8(line.mid(at + kProblem.size()));
                emit groupsChanged();
            }
        }
    });
    const auto over = [this, process, said](const QString &why) {
        process->deleteLater();
        if (lender_ != process) return;
        lender_ = nullptr;
        if (lenderProblem_.isEmpty() && !said->worker)
            lenderProblem_ = tr("Lending could not start: %1")
                                     .arg(said->last.isEmpty() ? why : QString::fromUtf8(said->last));
        // the rooms it lent to have ended (a room ends with its window)
        for (const QString &id : lentTo_)
            if (id.startsWith(kRoomLending)) lendRooms_.removeAll(id.mid(kRoomLending.size()));
        lentTo_.clear();
        emit groupsChanged();
        // it ended by itself (the relay, the network): again a little later
        QTimer::singleShot(30 * 1000, this, [this] { updateLending(); });
    };
    connect(process, &QProcess::finished, this, [over](int code) {
        diagnostics::Log("lent: the worker ended (%d)", code);
        over(tr("the lending process ended at once (%1)").arg(code));
    });
    // (a program that cannot be started never finishes)
    connect(process, &QProcess::errorOccurred, this, [over, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        diagnostics::Log("lent: the worker did not start (%s)", qUtf8Printable(process->errorString()));
        over(process->errorString());
    });
    lender_ = process;
    lentTo_ = ids;
    lenderProblem_.clear();
    bool sandboxed = command.sandboxed;
#if defined(Q_OS_WIN)
    // Windows: an AppContainer (a GPU that does not work in it is simply not lent)
    QString why;
    if (qEnvironmentVariable("FOREVERTAS_LEND_UNSANDBOXED").isEmpty()) {
        sandboxed = SandboxLender(process, packsDirectory_,
                                  {ComputeModules::InstallDirectory(), qEnvironmentVariable("FOREVERTAS_COMPUTE_DIR"),
                                   QFileInfo(app).absolutePath()},
                                  &why);
        if (!sandboxed) diagnostics::Log("lending: %s", qUtf8Printable(why));
    }
#endif
    diagnostics::Log("lending to %s (%s)", qUtf8Printable(ids.join(QStringLiteral(", "))),
                     sandboxed ? "in a sandbox" : "no sandbox");
    EndWithThisProcess(process);
    process->start(command.program, command.arguments);
    emit groupsChanged();
}

// Never waits (the window's thread): the worker is killed (on Windows a process without a window cannot be asked
// to close; its connections simply drop, and the relays give its searches' parts to others), and forgotten once it
// has ended.
void RemoteSearch::stopLender() {
    QProcess *const process = lender_;
    if (process == nullptr) return;
    lender_ = nullptr;
    lentTo_.clear();
    process->kill();
    emit groupsChanged();
}

}  // namespace forevertas::app::remote
