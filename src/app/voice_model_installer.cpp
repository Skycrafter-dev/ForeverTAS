#include "app/voice_model_installer.h"
#include "app/verified_download.h"
#include "voice_model_manifest.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>

namespace forevertas::app {
namespace {
struct FilePin { QString name; QUrl url; qint64 size; QByteArray hash; };
struct Pins { QString id; qint64 total = 0; QList<FilePin> files; };
Pins pins(const QByteArray &manifest) {
    const auto json = QJsonDocument::fromJson(manifest).object();
    const QString id = json.value("id").toString();
    static const QRegularExpression safe(QStringLiteral("^[a-z0-9][a-z0-9_.-]{0,100}$"));
    static const QRegularExpression hex(QStringLiteral("^[a-f0-9]{64}$"));
    if (!safe.match(id).hasMatch() || json.value("schema").toInt() != 1) return {};
    Pins p; p.id = id;
    QSet<QString> seen;
    const bool parakeet=id==QStringLiteral("parakeet-ultra-int8-3282a6e");
    const auto arr = json.value("files").toArray();
    for (const auto &v : arr) {
        const auto f = v.toObject();
        auto name = f.value("name").toString();
        QUrl url(f.value("url").toString(), QUrl::StrictMode);
        qint64 size = f.value("size").toInteger();
        auto hash = f.value("sha256").toString();
        if (!safe.match(name).hasMatch() || seen.contains(name) || !hex.match(hash).hasMatch()
            || !url.isValid() || url.scheme() != QLatin1String("https") || !url.userInfo().isEmpty()
            || (parakeet ? (url.host()!=QLatin1String("github.com") ||
                url.path()!=QStringLiteral("/Skycrafter-dev/ForeverTAS-Voice/releases/download/speech-parakeet-ultra-3282a6e/")+name)
                : url.host()!=QLatin1String("download.moonshine.ai")) || url.port() != -1
            || url.hasQuery() || url.hasFragment() || url.fileName() != name || size <= 0
            || size > 1'000'000'000 || p.files.size() >= 32) return {};
        seen.insert(name); p.files.push_back({name, url, size, QByteArray::fromHex(hash.toLatin1())}); p.total += size;
    }
    if (!p.total || p.total != json.value("total_size").toInteger()) return {};
    return p;
}
// Both engines are optional. Inspecting preferences does not install, verify,
// load models or open audio devices. An explicit Moonshine preference is preserved across upgrades.
QByteArray selectedManifest() {
#ifdef FOREVERTAS_PARAKEET
    if (QSettings().value(QStringLiteral("voice/recognitionEngine")).toString() != QStringLiteral("moonshine"))
        return kParakeetModelManifest;
#endif
    return kMoonshineModelManifest;
}
QString rootDirectory() {
    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return base.isEmpty() ? QString{} : QDir(base).filePath(QStringLiteral("voice"));
}
bool linkLike(const QFileInfo &i) {
    return i.isSymLink() || i.isJunction();
}
bool safeExisting(const QString &dir) {
    const QFileInfo i(dir);
    return !linkLike(i) && (!i.exists() || i.isDir());
}
QString verifyDirectory(const QString &dir, const Pins &p) {
    if (p.files.isEmpty()) return QObject::tr("The speech model manifest is invalid.");
    if (!QFileInfo(dir).isDir() || !safeExisting(dir))
        return QObject::tr("The speech model is not installed. Download it to enable voice.");
    QSet<QString> names;
    for (const auto &pin : p.files) names.insert(pin.name);
    const auto entries = QDir(dir).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const auto &i : entries) if (!names.contains(i.fileName()) || !i.isFile() || linkLike(i))
        return QObject::tr("The speech model contains an unexpected file.");
    for (const auto &pin : p.files) {
        QFile f(QDir(dir).filePath(pin.name)); QFileInfo i(f);
        if (!i.isFile() || linkLike(i) || i.size() != pin.size || !f.open(QIODevice::ReadOnly))
            return QObject::tr("Invalid or missing speech model file: %1. Retry the download.").arg(pin.name);
        QCryptographicHash sha(QCryptographicHash::Sha256);
        if (!sha.addData(&f) || f.error() != QFileDevice::NoError || sha.result() != pin.hash)
            return QObject::tr("The speech model checksum did not match: %1. Retry the download.").arg(pin.name);
    }
    return {};
}
} // namespace

struct VoiceModelInstaller::State {
    QString root, error; QByteArray manifest,preferred;
    QNetworkAccessManager *net = nullptr;
    Pins p; int index = 0, progress = 0; qint64 completed = 0;
    bool busy = false, cancelled = false;
    std::unique_ptr<QLockFile> lock;
    std::unique_ptr<QTemporaryDir> tmp;
    std::unique_ptr<VerifiedDownload> download;
};
VoiceModelInstaller::VoiceModelInstaller(QObject *parent)
  : VoiceModelInstaller(nullptr, rootDirectory(), selectedManifest(), parent) {}
VoiceModelInstaller::VoiceModelInstaller(QNetworkAccessManager *network, QString root, QByteArray manifest, QObject *parent)
  : QObject(parent), d(std::make_unique<State>()) {
    d->root = std::move(root); d->manifest = std::move(manifest); d->p = pins(d->manifest); d->preferred=d->manifest;
    d->net = network; // create the real network manager lazily after consent
}
VoiceModelInstaller::~VoiceModelInstaller() = default;
bool VoiceModelInstaller::busy() const { return d->busy; }
int VoiceModelInstaller::progress() const { return d->progress; }
QString VoiceModelInstaller::error() const { return d->error; }
qint64 VoiceModelInstaller::selectedBytes()const{return d->p.total;}
QString VoiceModelInstaller::modelName()const{return d->p.id=="parakeet-ultra-int8-3282a6e"?tr("Parakeet Ultra"):tr("Moonshine English");}
QString VoiceModelInstaller::engine() const {
    return d->manifest == kParakeetModelManifest ? QStringLiteral("parakeet") : QStringLiteral("moonshine");
}
bool VoiceModelInstaller::dualEngine() const {
#ifdef FOREVERTAS_PARAKEET
    return d->preferred == kMoonshineModelManifest || d->preferred == kParakeetModelManifest;
#else
    return false;
#endif
}
bool VoiceModelInstaller::chooseEngine(const QString &name) {
    if (!dualEngine() || d->busy || (name != QStringLiteral("parakeet") && name != QStringLiteral("moonshine")))
        return false;
    const QByteArray wanted = name == QStringLiteral("parakeet") ? kParakeetModelManifest : kMoonshineModelManifest;
    if (d->manifest == wanted && d->preferred == wanted) return true;
    QSettings().setValue(QStringLiteral("voice/recognitionEngine"),name);
    d->preferred = wanted; d->manifest = wanted; d->p = pins(wanted);
    d->progress = 0; d->error.clear(); emit changed();
    return true;
}
bool VoiceModelInstaller::canChooseFallback()const{return !d->busy&&d->preferred==kParakeetModelManifest&&d->manifest!=kMoonshineModelManifest;}
void VoiceModelInstaller::offerFallback(){
    if(!canChooseFallback())return;
    // Preparing an offer is not an engine selection or consent to download.
    d->manifest=kMoonshineModelManifest;d->p=pins(d->manifest);d->error.clear();d->progress=0;
    emit changed();
}
void VoiceModelInstaller::selectFallback(){
    if(!canChooseFallback())return;
    chooseEngine(QStringLiteral("moonshine"));
}
void VoiceModelInstaller::selectPreferred(){
    if(d->busy||d->manifest==d->preferred)return;
    d->manifest=d->preferred;d->p=pins(d->manifest);d->error.clear();emit changed();
}
QString VoiceModelInstaller::InstalledFallbackPath(){return verified(rootDirectory(),kMoonshineModelManifest,nullptr);}
qint64 VoiceModelInstaller::DownloadBytes() { return pins(selectedManifest()).total; }
QString VoiceModelInstaller::verified(const QString &root, const QByteArray &manifest, QString *error) {
    const auto p = pins(manifest);
    const auto dir = QDir(root).filePath(p.id);
    const auto e = (!QDir::isAbsolutePath(root) || !safeExisting(root)) ? tr("The speech model storage is unavailable.")
      : verifyDirectory(dir, p);
    if (error) *error = e;
    return e.isEmpty() ? dir : QString{};
}
QString VoiceModelInstaller::InstalledModelPath(QString *error) { return verified(rootDirectory(), selectedManifest(), error); }
void VoiceModelInstaller::startDownload() {
    if (d->busy) return;
    if(d->manifest!=d->preferred)chooseEngine(engine()); // explicit Download accepts this offered engine
    d->busy = true; d->error.clear(); d->cancelled = false; d->progress = 0; d->index = 0; d->completed = 0;
    if (d->p.files.isEmpty() || !QDir::isAbsolutePath(d->root) || !safeExisting(d->root) || !QDir().mkpath(d->root)) {
        end(tr("The speech model storage or manifest is unavailable.")); return;
    }
    d->lock = std::make_unique<QLockFile>(QDir(d->root).filePath(d->p.id + ".lock"));
    d->lock->setStaleLockTime(0); // do not evict a slow, live transfer
    if (!d->lock->tryLock()) { end(tr("Another ForeverTAS instance is installing this model. Retry when it finishes.")); return; }
    // A previous process may have crashed. Remove only this version's
    // app-generated workspaces, after acquiring its exclusive lock.
    const auto leftovers = QDir(d->root).entryInfoList(QStringList{".partial-" + d->p.id + "-*"},
                                    QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const auto &x : leftovers) if (!linkLike(x)) QDir(x.absoluteFilePath()).removeRecursively();
    const QStorageInfo storage(d->root);
    if (storage.isValid() && storage.isReady() && storage.bytesAvailable() < d->p.total) {
        end(tr("Not enough disk space for the speech model.")); return;
    }
    d->tmp = std::make_unique<QTemporaryDir>(QDir(d->root).filePath(".partial-" + d->p.id + "-XXXXXX"));
    if (!d->tmp->isValid()) { end(tr("Cannot create the temporary speech model folder.")); return; }
    if (!d->net) d->net = new QNetworkAccessManager(this);
    emit changed(); next();
}
void VoiceModelInstaller::cancel() {
    if (!d->busy) {selectPreferred();return;}
    d->cancelled = true;
    if (d->download) d->download->abort();
}
void VoiceModelInstaller::dropUnfinished() { d->download.reset(); d->tmp.reset(); d->lock.reset(); }
void VoiceModelInstaller::next() {
    if (d->cancelled) { end(tr("Download cancelled. You can retry whenever you like.")); return; }
    if (d->index == d->p.files.size()) {
        // Every staged file was size- and hash-checked before QSaveFile
        // committed it. Rename the whole directory only after all succeeded.
        QDir root(d->root);
        const auto final = root.filePath(d->p.id);
        const auto backup = root.filePath(".previous-" + d->p.id + "-" + QUuid::createUuid().toString(QUuid::Id128));
        if (!safeExisting(final)) { end(tr("The destination is not a normal model directory.")); return; }
        const bool existed = QFileInfo::exists(final);
        if (existed && !root.rename(final, backup)) { end(tr("Cannot replace the previous model. Close other ForeverTAS instances and retry.")); return; }
        if (!root.rename(d->tmp->path(), final)) {
            if (existed) root.rename(backup, final);
            end(tr("Cannot activate the verified speech model.")); return;
        }
        d->tmp->setAutoRemove(false);
        if (existed) {
            // Never remove unrecognized user content from a cache directory.
            QSet<QString> expected; for (const auto &f : d->p.files) expected.insert(f.name);
            auto items = QDir(backup).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
            bool ours = true; for (const auto &i : items) if (!expected.contains(i.fileName()) || linkLike(i) || !i.isFile()) ours = false;
            if (ours) QDir(backup).removeRecursively();
        }
        end({}); return;
    }
    const auto pin = d->p.files.at(d->index);
    d->download = std::make_unique<VerifiedDownload>(*d->net, pin.url, d->tmp->filePath(pin.name), pin.hash,
        [this, size=pin.size](int partial) {
            const int v = int((100 * d->completed + size * partial) / d->p.total);
            if (d->progress != v) { d->progress = qMin(99, v); emit changed(); }
        }, [this, pin](const QString &err) {
            QTimer::singleShot(0, this, [this, pin, err]() {
                d->download.reset();
                if (d->cancelled) { end(tr("Download cancelled. You can retry whenever you like.")); return; }
                if (!err.isEmpty()) { end(tr("Could not download %1: %2. Retry to enable local voice.").arg(pin.name, err)); return; }
                d->completed += pin.size; ++d->index; next();
            });
        }, pin.size, true, d->p.id==QStringLiteral("parakeet-ultra-int8-3282a6e")
            ? VerifiedDownload::RedirectCheck([](const QUrl &to) {
                // Only GitHub's HTTPS release-asset CDN for this exact public repository.
                static const QRegularExpression asset(QStringLiteral("^/github-production-release-asset/1501082281/[a-zA-Z0-9_-]+$"));
                return to.scheme()==QStringLiteral("https") && to.host()==QStringLiteral("release-assets.githubusercontent.com") &&
                       to.port()==-1 && to.userInfo().isEmpty() && !to.hasFragment() && asset.match(to.path()).hasMatch();
            }) : VerifiedDownload::RedirectCheck{});
    if (!d->download->startError().isEmpty()) end(d->download->startError());
}
void VoiceModelInstaller::end(QString message) {
    d->download.reset(); d->tmp.reset(); d->lock.reset(); d->error = std::move(message); d->busy = false;
    const bool success = d->error.isEmpty();
    if (success) d->progress = 100;
    emit changed(); emit finished(success);
}
} // namespace forevertas::app
