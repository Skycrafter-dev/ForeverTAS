#include "app/voice_modules.h"

#include "app/action_surface.h"
#include "app/verified_download.h"
#include "app/voice_wasm_host.h"

#include <QMetaObject>
#include <QPointer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>

namespace forevertas::app {
namespace {

QByteArray ReadAll(const QString &path, qint64 limit) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return {};
    return file.readAll();
}

QString Sha256(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

bool WriteFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

}  // namespace

QString CheckVoiceModuleFile(const QByteArray &wasm, int *selftestCases, qint64 *maxFuel) {
    static const QByteArray capabilities =
            QJsonDocument(CapabilitiesDocument(QCoreApplication::applicationVersion())).toJson(QJsonDocument::Compact);
    VoiceModule::LoadResult result;
    VoiceModule::load(wasm, capabilities, {}, &result);
    if (selftestCases) *selftestCases = result.selftest.cases;
    if (maxFuel) *maxFuel = result.selftest.maxFuel;
    return result.ok ? QString() : result.reason;
}

QUrl VoiceModules::IndexUrl() {
    return QUrl(QStringLiteral(
            "https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/voice-index.json"));
}

VoiceModules::VoiceModules(Options options, QObject *parent) : QObject(parent), options_(std::move(options)) {
    if (!options_.get || !options_.fetch) network_ = std::make_unique<QNetworkAccessManager>();
    if (!options_.get) {
        options_.get = [this](const QUrl &url, std::function<void(const QByteArray &, const QString &)> done) {
            QNetworkRequest request(url);
            request.setTransferTimeout(30000);
            request.setRawHeader("User-Agent", "ForeverTAS-voice-modules");
            auto *reply = network_->get(request);
            connect(reply, &QNetworkReply::finished, this, [reply, done]() {
                reply->deleteLater();
                const auto bytes = reply->read(1 << 20);
                if (reply->error() != QNetworkReply::NoError) done({}, reply->errorString());
                else done(bytes, {});
            });
        };
    }
    if (!options_.fetch) {
        options_.fetch = [this](const QUrl &url, qint64 size, const QByteArray &sha256, const QString &dest,
                                std::function<void(const QString &)> done) {
            auto holder = std::make_shared<std::unique_ptr<VerifiedDownload>>();
            *holder = std::make_unique<VerifiedDownload>(
                    *network_, url, dest, sha256, [](int) {},
                    [holder, done](const QString &error) {
                        done(error);
                        QMetaObject::invokeMethod(QCoreApplication::instance(), [holder]() { holder->reset(); },
                                                  Qt::QueuedConnection);
                    },
                    size);
            if (!(*holder)->startError().isEmpty()) done((*holder)->startError());
        };
    }
    load();
    // The bundled module is the last fallback: check it once (per host and action surface). The first start of a
    // new version runs its self-test (seconds) on a worker thread; voice says it is not ready until then.
    const auto bundled = ReadAll(options_.bundled.path, kVoiceModuleMaxSize);
    if (bundled.isEmpty() || Sha256(bundled) != options_.bundled.sha256) {
        bundledOk_ = false;
        failures_.insert(options_.bundled.version, tr("The file is missing or damaged"));
    } else if (passedBefore(options_.bundled.sha256)) {
        bundledOk_ = true;
    } else {
        verdictLater(bundled, options_.bundled.sha256, [this](const QString &why) {
            bundledOk_ = why.isEmpty();
            if (!bundledOk_) failures_.insert(options_.bundled.version, why);
            const QString was = active_;
            reselect();
            // (a new active version already said so; the same one now holds the checked module: say it once)
            if (active_ == was) emit activeChanged();
        });
        return;
    }
    reselect();
}

VoiceModules::~VoiceModules() {
    // Closing: the running check stops before its next self-test case (not seconds later) and nothing uses its
    // verdict; waiting for it here is then short.
    stop_->store(true);
    if (check_.valid()) check_.wait();
}

QString VoiceModules::moduleDir(const QString &version) const { return QDir(options_.directory).filePath(version); }
QString VoiceModules::modulePath(const QString &version) const {
    return QDir(moduleDir(version)).filePath(QStringLiteral("module.wasm"));
}

const VoiceModuleEntry *VoiceModules::entry(const QString &version) const {
    if (!index_) return nullptr;
    for (const auto &e : index_->modules)
        if (e.version == version) return &e;
    return nullptr;
}

void VoiceModules::load() {
    const auto state = QJsonDocument::fromJson(ReadAll(QDir(options_.directory).filePath(QStringLiteral("state.json")), 1 << 20)).object();
    serial_ = state.value(QStringLiteral("serial")).toInteger();
    choice_ = state.value(QStringLiteral("choice")).toString();
    active_ = state.value(QStringLiteral("active")).toString();
    previous_ = state.value(QStringLiteral("previous")).toString();
    for (const auto &v : state.value(QStringLiteral("rejected")).toArray()) rejected_.insert(v.toString());
    for (const auto &v : state.value(QStringLiteral("passed")).toArray()) passed_.insert(v.toString());
    const auto failures = state.value(QStringLiteral("failures")).toObject();
    for (auto it = failures.begin(); it != failures.end(); ++it) failures_.insert(it.key(), it.value().toString());
    // The last accepted index, checked again: a changed file on disk is not trusted.
    const auto dir = QDir(options_.directory);
    const auto bytes = ReadAll(dir.filePath(QStringLiteral("voice-index.json")), 1 << 20);
    const auto sig = ReadAll(dir.filePath(QStringLiteral("voice-index.json.sig")), 4096);
    if (!bytes.isEmpty()) {
        QString why;
        if (auto parsed = ParseSignedVoiceIndex(bytes, sig, options_.publicKey, &why); parsed && parsed->serial == serial_)
            index_ = std::move(parsed);
    }
}

void VoiceModules::save() const {
    QJsonObject failures;
    for (auto it = failures_.begin(); it != failures_.end(); ++it) failures.insert(it.key(), it.value());
    QStringList rejected(rejected_.begin(), rejected_.end());
    rejected.sort();
    QStringList passed(passed_.begin(), passed_.end());
    passed.sort();
    const QJsonObject state{{QStringLiteral("serial"), serial_},
                            {QStringLiteral("choice"), choice_},
                            {QStringLiteral("active"), active_},
                            {QStringLiteral("previous"), previous_},
                            {QStringLiteral("rejected"), QJsonArray::fromStringList(rejected)},
                            {QStringLiteral("passed"), QJsonArray::fromStringList(passed)},
                            {QStringLiteral("failures"), failures}};
    WriteFile(QDir(options_.directory).filePath(QStringLiteral("state.json")), QJsonDocument(state).toJson());
}

bool VoiceModules::acceptIndex(const QByteArray &bytes, const QByteArray &signature) {
    QString why;
    auto parsed = ParseSignedVoiceIndex(bytes, signature, options_.publicKey, &why);
    if (!parsed) {
        setStatus(tr("Couldn’t verify the voice update information (%1). No version was installed.").arg(why));
        return false;
    }
    if (parsed->serial < serial_) {
        setStatus(tr("The server returned older update information. No voice versions were changed."));
        return false;
    }
    if (parsed->serial == serial_ && index_) {
        // The same list again is fine; another list under the same number is not
        // (a signed list never changes once published).
        const QDir dir(options_.directory);
        if (ReadAll(dir.filePath(QStringLiteral("voice-index.json")), 1 << 20) != bytes) {
            setStatus(tr("The update information didn’t match the previous check. No voice versions were changed."));
            return false;
        }
        reselect();
        return true;
    }
    const auto dir = QDir(options_.directory);
    if (!WriteFile(dir.filePath(QStringLiteral("voice-index.json")), bytes) ||
        !WriteFile(dir.filePath(QStringLiteral("voice-index.json.sig")), signature)) {
        setStatus(tr("Couldn’t save the voice update information on this computer."));
        return false;
    }
    serial_ = parsed->serial;
    index_ = std::move(parsed);
    save();
    reselect();
    return true;
}

void VoiceModules::checkForUpdates() {
    if (!updatesAvailable() || busy_) return;
    busy_ = true;
    updateUnavailable_ = false;
    setStatus(tr("Checking for a newer voice version…"));
    const QUrl sigUrl(IndexUrl().toString() + QStringLiteral(".sig"));
    options_.get(IndexUrl(), [this, sigUrl](const QByteArray &index, const QString &error) {
        if (!error.isEmpty()) {
            busy_ = false;
            updateUnavailable_ = true;
            setStatus({});
            return;
        }
        options_.get(sigUrl, [this, index](const QByteArray &signature, const QString &error) {
            busy_ = false;
            if (!error.isEmpty()) {
                updateUnavailable_ = true;
                setStatus({});
                return;
            }
            if (acceptIndex(index, signature) && !busy_ && !checking_ && !activePath().isEmpty())
                setStatus(tr("Update check complete. Voice is using version %1.").arg(active_));
        });
    });
}

void VoiceModules::setChoice(const QString &version) {
    if (version == choice_) return;
    choice_ = version;
    save();
    reselect();
}

void VoiceModules::reject(const VoiceModuleEntry &e, const QString &why) {
    rejected_.insert(e.sha256);
    failures_.insert(e.version, why);
    QDir(moduleDir(e.version)).removeRecursively();
    save();
}

bool VoiceModules::tryInstalled(const VoiceModuleEntry &e) {
    const auto bytes = ReadAll(modulePath(e.version), kVoiceModuleMaxSize);
    if (bytes.isEmpty() || Sha256(bytes) != e.sha256) return false;  // not here, or changed: download again
    if (passedBefore(e.sha256)) {
        activate(e.version);
        return true;
    }
    const VoiceModuleEntry copy = e;
    verdictLater(bytes, e.sha256, [this, copy](const QString &why) {
        if (!why.isEmpty()) {
            reject(copy, why);
            reselect();
            return;
        }
        const QString was = active_;
        activate(copy.version);
        if (active_ == was) emit activeChanged();  // checked now: the chain loads it (once) even if it already was active
    });
    return true;
}

void VoiceModules::download(const VoiceModuleEntry &e) {
    busy_ = true;
    setStatus(tr("Downloading voice version %1…").arg(e.version));
    QDir().mkpath(moduleDir(e.version));
    const VoiceModuleEntry copy = e;
    options_.fetch(QUrl(e.url), e.size, e.sha256.toLatin1(), modulePath(e.version), [this, copy](const QString &error) {
        busy_ = false;
        if (!error.isEmpty()) {
            QDir(moduleDir(copy.version)).removeRecursively();
            skipped_.insert(copy.sha256);
            const auto why = tr("Couldn’t download voice version %1 (%2).").arg(copy.version, error);
            reselect();
            if (active_.isEmpty() || active_ == options_.bundled.version) setStatus(why);
            return;
        }
        if (!tryInstalled(copy)) reject(copy, tr("The downloaded file does not match the list."));
    });
}

void VoiceModules::reselect() {
    if (busy_ || checking_) return;
    const VoiceModuleEntry *want = index_ ? ChooseVoiceModule(*index_, choice_, options_.appVersion, options_.interfaceVersion,
                                                              options_.capabilities, rejected_ | skipped_)
                                          : nullptr;
    // The bundled version is chosen when it is newer than what the index offers, or pinned.
    const bool bundledPinned = !choice_.isEmpty() && choice_ == options_.bundled.version;
    if (bundledPinned || !want || CompareVoiceVersions(options_.bundled.version, want->version) >= 0) {
        if (bundledOk_ || !want) {
            useBundled({});
            return;
        }
    }
    if (tryInstalled(*want)) return;
    download(*want);
}

void VoiceModules::activate(const QString &version) {
    if (active_ != version) {
        if (!active_.isEmpty()) previous_ = active_;
        active_ = version;
        save();
        prune();
        emit activeChanged();
    }
    setStatus({});
}

void VoiceModules::useBundled(const QString &why) {
    if (!bundledOk_) {
        active_.clear();
        save();
        emit activeChanged();
        // Off, and says so: no fallback answers in its place (the in-app
        // reference is for tests only).
        QString off = tr("Voice control is off because the included version didn’t pass its checks (%1). "
                         "Reinstall ForeverTAS or pick another voice version.")
                              .arg(failures_.value(options_.bundled.version, tr("not found")));
        if (!why.isEmpty()) off += u' ' + why;
        setStatus(off);
        return;
    }
    activate(options_.bundled.version);
    if (!why.isEmpty()) setStatus(why);
}

// Keep the module in use, the previous one (rollback) and a pinned one.
void VoiceModules::prune() {
    const QDir dir(options_.directory);
    for (const auto &name : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (name != active_ && name != previous_ && name != choice_) QDir(dir.filePath(name)).removeRecursively();
}

bool VoiceModules::passedBefore(const QString &sha256) const {
    return !options_.verdictKey.isEmpty() && passed_.contains(sha256 + u':' + options_.verdictKey);
}

void VoiceModules::verdictLater(const QByteArray &wasm, const QString &sha256, std::function<void(const QString &)> done) {
    if (check_.valid()) check_.wait();  // one check at a time (the previous one has already posted its verdict)
    checking_ = true;
    setStatus(tr("Checking that this voice version works…"));
    const auto check = options_.check;
    QPointer<VoiceModules> self(this);
    check_ = std::async(std::launch::async, [self, check, wasm, sha256, stop = stop_, done = std::move(done)]() {
        voice_wasm::setCheckStop(stop.get());
        const QString why = check ? check(wasm) : QCoreApplication::translate("forevertas::app::VoiceModules", "No voice host.");
        voice_wasm::setCheckStop(nullptr);
        if (stop->load()) return;  // closing: this verdict activates nothing
        // Back on this object's thread; dropped if the object is gone (its destructor waits for this task).
        QMetaObject::invokeMethod(self, [self, why, sha256, done]() {
            if (!self) return;
            self->checking_ = false;
            if (why.isEmpty() && !self->options_.verdictKey.isEmpty()) {
                self->passed_.insert(sha256 + u':' + self->options_.verdictKey);
                self->save();
            }
            if (!self->busy_) self->setStatus({});
            done(why);
        }, Qt::QueuedConnection);
    });
}

QString VoiceModules::status() const {
    if (!updateUnavailable_) return status_;
    const QString failed = tr("Couldn’t check for a newer voice version. Check your internet connection and try again.");
    if (!activePath().isEmpty())
        return failed + u' ' + tr("Voice is still using version %1.").arg(active_);
    if (checking_) return failed + u' ' + tr("ForeverTAS is checking the installed version.");
    return failed + u' ' + (status_.isEmpty() ? tr("No working voice version is available.") : status_);
}

void VoiceModules::setStatus(const QString &status) {
    status_ = status;
    emit changed();
}

QString VoiceModules::activePath() const {
    if (active_.isEmpty()) return {};
    if (checking_ && active_ == options_.bundled.version && !bundledOk_) return {};  // the bundled one, not checked yet
    return active_ == options_.bundled.version && bundledOk_ ? options_.bundled.path : modulePath(active_);
}

QStringList VoiceModules::chain() const {
    QStringList out;
    if (const QString path = activePath(); !path.isEmpty()) out << path;
    if (!previous_.isEmpty() && previous_ != active_ && previous_ != options_.bundled.version) {
        const auto *e = entry(previous_);
        if (e && !rejected_.contains(e->sha256) && QFile::exists(modulePath(previous_))) out << modulePath(previous_);
    }
    if (bundledOk_ && !out.contains(options_.bundled.path)) out << options_.bundled.path;
    return out;
}

QVariantList VoiceModules::versions() const {
    QVariantList out;
    const VoiceModuleEntry *latest = index_ ? ChooseVoiceModule(*index_, {}, options_.appVersion, options_.interfaceVersion,
                                                                options_.capabilities, rejected_)
                                            : nullptr;
    bool bundledListed = false;
    if (index_) {
        for (const auto &e : index_->modules) {
            const auto compat = CheckVoiceCompatibility(e, options_.appVersion, options_.interfaceVersion, options_.capabilities);
            QString why = compat.reason;
            if (compat.compatible && rejected_.contains(e.sha256)) why = failures_.value(e.version, tr("Failed its checks here."));
            if (e.version == options_.bundled.version) bundledListed = true;
            out.append(QVariantMap{{QStringLiteral("version"), e.version},
                                   {QStringLiteral("changelog"), e.changelog},
                                   {QStringLiteral("usable"), compat.compatible && !rejected_.contains(e.sha256)},
                                   {QStringLiteral("reason"), why},
                                   {QStringLiteral("active"), e.version == active_},
                                   {QStringLiteral("latest"), latest && latest->version == e.version},
                                   {QStringLiteral("bundled"), e.version == options_.bundled.version},
                                   {QStringLiteral("installed"), QFile::exists(modulePath(e.version))}});
        }
    }
    if (!bundledListed)
        out.append(QVariantMap{{QStringLiteral("version"), options_.bundled.version},
                               {QStringLiteral("changelog"), options_.bundled.changelog},
                               {QStringLiteral("usable"), bundledOk_},
                               {QStringLiteral("reason"), bundledOk_ ? QString() : failures_.value(options_.bundled.version)},
                               {QStringLiteral("active"), options_.bundled.version == active_},
                               {QStringLiteral("latest"), !latest},
                               {QStringLiteral("bundled"), true},
                               {QStringLiteral("installed"), true}});
    return out;
}

}  // namespace forevertas::app
