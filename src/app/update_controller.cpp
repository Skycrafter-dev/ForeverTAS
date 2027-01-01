#include "app/update_controller.h"
#include "app/verified_download.h"

#include "app/app_settings.h"
#include "app/appimage_replace.h"
#include "app/compute_archive.h"
#include "app/module_staging.h"
#include "app/compute_modules.h"
#include "app/network_ready.h"
#include "app/update_manual_check.h"
#include "compute/compute_local.h"
#include "diagnostics/diagnostics_log.h"
#include "forevertas_compute_abi.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QVersionNumber>
#include <QtConcurrentRun>

#include <cstdio>

#if defined(Q_OS_LINUX)
#include <csignal>
#endif

namespace forevertas::app {
namespace {

const QUrl releaseFeed(QStringLiteral(
        "https://github.com/Skycrafter-dev/ForeverTAS/"
        "releases/latest/download/updates.json"));

bool successfulResponse(QNetworkReply *reply) {
    const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
    return reply->error() == QNetworkReply::NoError &&
           status >= 200 && status < 300;
}

QNetworkRequest Request(const QUrl &url, int timeoutMs) {
    QNetworkRequest request(url);
    request.setTransferTimeout(timeoutMs);
    request.setRawHeader("User-Agent", "ForeverTAS-updater");
    return request;
}

// Disk-only stage: the caller has already checked the complete download.
QString StageVerifiedModuleFiles(const ComputeModuleRelease &module, const QString &root, const QString &archive) {
    const QString folder = QDir(root).filePath(module.id);
    const QString staging = folder + QStringLiteral(".new");
    QDir(staging).removeRecursively();
    QString error;
    if (ExtractComputeArchive(archive, staging, &error)) {
        QDir(folder).removeRecursively();
        if (!QDir().rename(staging, folder)) {
            error = QObject::tr("cannot install it in %1").arg(folder);
        } else {
            // Runtime activation and UI notification occur on the controller's thread.
            QSaveFile active(QDir(root).filePath(QStringLiteral("active-") + module.backend));
            const auto id = module.id.toUtf8();
            if (!active.open(QIODevice::WriteOnly) || active.write(id) != id.size() || !active.commit())
                error = QObject::tr("cannot write %1").arg(active.fileName());
        }
    }
    if (!error.isEmpty()) QDir(staging).removeRecursively();
    return error;
}

#if !defined(Q_OS_LINUX)
// Where the installers of updates are downloaded.
QString InstallersFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/ForeverTAS-updates");
}
#endif

} // namespace

UpdateController::UpdateController(QObject *parent)
    : QObject(parent) {
#if !defined(Q_OS_LINUX)
    RemoveOldInstallers(InstallersFolder());
#endif
#if defined(Q_OS_WIN)
    m_supported = QFileInfo::exists(QCoreApplication::applicationDirPath() +
                                   QStringLiteral("/.forevertas-installed"));
#elif defined(Q_OS_LINUX)
    const QString appImage = qEnvironmentVariable("APPIMAGE");
    const QFileInfo image(appImage);
    m_supported = image.isAbsolute() && image.isFile() &&
                  image.isWritable() && QFileInfo(image.absolutePath()).isWritable();
#endif
}

UpdateController::~UpdateController() = default;

bool UpdateController::supported() const { return m_supported; }
bool UpdateController::updateAvailable() const {
    return m_catalog && m_catalog->app &&
           QVersionNumber::compare(QVersionNumber::fromString(m_catalog->version),
                                   QVersionNumber::fromString(QCoreApplication::applicationVersion())) > 0;
}
bool UpdateController::checking() const { return m_checking; }
bool UpdateController::downloading() const { return m_appDownload != nullptr; }
int UpdateController::downloadProgress() const { return m_downloadProgress; }
QString UpdateController::latestVersion() const {
    return m_catalog ? m_catalog->version : QString{};
}
QUrl UpdateController::releaseUrl() const {
    return m_catalog ? m_catalog->releaseUrl : QUrl{};
}
QString UpdateController::errorMessage() const { return m_errorMessage; }
QString UpdateController::computeStatus() const { return m_computeStatus; }

void UpdateController::setError(const QString &message) {
    if (m_errorMessage == message)
        return;
    m_errorMessage = message;
    if (!message.isEmpty()) diagnostics::Log("update: %s", qUtf8Printable(message));
    emit errorMessageChanged();
}

void UpdateController::setComputeStatus(const QString &status) {
    if (m_computeStatus == status) return;
    m_computeStatus = status;
    emit computeStatusChanged();
}

void UpdateController::fetchCatalog(const QUrl &url,
                                    std::function<void(std::optional<UpdateCatalog>)> done) {
    WhenNetworkReady(this, [this, url, done = std::move(done)] { fetchCatalogNow(url, done); });
}

void UpdateController::fetchCatalogNow(const QUrl &url,
                                       std::function<void(std::optional<UpdateCatalog>)> done) {
    QNetworkReply *const reply = m_network.get(Request(url, 20000));
    ++m_catalogFetches;
    connect(reply, &QNetworkReply::finished, this, [this, reply, done]() {
        --m_catalogFetches;
        std::optional<UpdateCatalog> catalog;
        if (successfulResponse(reply)) {
            const QByteArray data = reply->read(2 * 1024 * 1024 + 1);
            if (data.size() <= 2 * 1024 * 1024) {
                catalog = ParseUpdateCatalog(data, QStringLiteral(FOREVERTAS_UPDATE_PLATFORM),
                                             QStringLiteral(FOREVERTAS_UPDATE_ARCH));
            }
        } else {
            diagnostics::Log("update: %s: %s", qUtf8Printable(reply->url().toString()),
                             qUtf8Printable(reply->errorString()));
        }
        reply->deleteLater();
        // (the connection left open would be closed by the server a minute
        // later, which Qt's TLS on Windows logs as a read of a closed socket;
        // closed while another catalog was still on it, that one never
        // finished: the update check at start lost to the GPU module's)
        if (m_catalogFetches == 0 && !m_appDownload && !m_moduleDownload) m_network.clearConnectionCache();
        done(catalog);
    });
}

void UpdateController::checkForUpdates() {
    if (!m_supported || m_checking || m_appDownload)
        return;
    setError({});
    m_checking = true;
    emit checkingChanged();
    fetchCatalog(releaseFeed, [this](std::optional<UpdateCatalog> catalog) {
        m_checking = false;
        emit checkingChanged();
        if (!catalog || !catalog->app) {
            setError(tr("Could not check for updates."));
            return;
        }
        m_catalog = catalog;
        emit updateAvailableChanged();
    });
}

void UpdateController::checkNow() {
    if (m_manualChecking) return;
    m_manualChecking = true;
    m_manualCheckNote.clear();
    emit manualCheckChanged();
    CheckLatestRelease(this, [this](ManualUpdateCheck check) {
        m_manualChecking = false;
        if (check.catalog) {
            setError({});
            m_catalog = check.catalog;
            emit updateAvailableChanged();
            if (updateAvailable() && !m_supported)
                m_manualCheckNote = tr("This copy of ForeverTAS can't install it itself: get it from the download page.");
        } else {
            diagnostics::Log("update: Help > Check for updates: %s", qUtf8Printable(check.failure));
            m_manualCheckNote = tr("Could not check for updates: %1").arg(check.failure);
        }
        emit manualCheckChanged();
    });
}

void UpdateController::installComputeModule() {
    // not for developer builds with CUDA/HIP built in, or modules from elsewhere
    if (m_moduleDownload || compute::LocalHas(PhysicsBackend::Cuda) ||
        compute::LocalHas(PhysicsBackend::Hip) ||
        !qEnvironmentVariable("FOREVERTAS_COMPUTE_DIR").isEmpty() || m_detectingHardware) {
        return;
    }
    // which graphics cards: asked off the window's thread (a driver can take
    // long to answer), the rest goes on here
    m_detectingHardware = true;
    auto *const watcher = new QFutureWatcher<UpdateHardware>(this);
    connect(watcher, &QFutureWatcher<UpdateHardware>::finished, this, [this, watcher]() {
        watcher->deleteLater();
        m_detectingHardware = false;
        m_hardware = watcher->result();
        if (m_hardware.nvidiaComputeCapability < 50 && !m_hardware.amdHipCard) {
            diagnostics::Log("GPU module: no NVIDIA (compute capability 5.0 or later) or AMD RDNA card");
            return;
        }
        findComputeModules();
    });
    watcher->setFuture(QtConcurrent::run([]() {
        QElapsedTimer timer;
        timer.start();
        UpdateHardware hardware = DetectUpdateHardware();
        diagnostics::Log("GPU module: graphics cards checked in %lld ms", static_cast<long long>(timer.elapsed()));
        return hardware;
    }));
}

namespace {

// where a module that could not be loaded is remembered, per backend
QString FailedModuleKey(const QString &backend) {
    return QStringLiteral("compute/failedModule/") + backend;
}

PhysicsBackend BackendOf(const ComputeModuleRelease &module) {
    return module.backend == QStringLiteral("cuda") ? PhysicsBackend::Cuda : PhysicsBackend::Hip;
}

QString NameOf(const ComputeModuleRelease &module) {
    return module.backend == QStringLiteral("cuda") ? QStringLiteral("CUDA") : QStringLiteral("HIP");
}

QString LoadFailure(const ComputeModuleRelease &module) {
    const QString error = ComputeModules::Instance().LoadError(BackendOf(module));
    return UpdateController::tr("%1 is installed but could not be loaded: %2")
            .arg(NameOf(module), error.isEmpty() ? UpdateController::tr("its files are missing") : error);
}

}  // namespace

void UpdateController::findComputeModules() {
    // this version's catalog: its modules are made for this exact app
    const QUrl url(QStringLiteral("https://github.com/Skycrafter-dev/ForeverTAS/releases/download/v%1/updates.json")
                           .arg(QCoreApplication::applicationVersion()));
    diagnostics::Log("GPU module: looking for one (NVIDIA compute capability %d, AMD RDNA %s)",
                     m_hardware.nvidiaComputeCapability, m_hardware.amdHipCard ? "yes" : "no");
    fetchCatalog(url, [this](std::optional<UpdateCatalog> catalog) {
        const QVector<ComputeModuleRelease> modules = catalog
                ? ChooseComputeModules(catalog->modules, QLatin1String(kComputeAbi),
                                       m_hardware.nvidiaComputeCapability,
                                       m_hardware.amdHipCard)
                : QVector<ComputeModuleRelease>{};
        if (modules.isEmpty()) {
            diagnostics::Log("GPU module: none for this computer in %s", catalog ? "the catalog" : "no catalog");
            return;
        }
        // one per graphics card; the right one installed (and loaded) already
        // stays, another one (a new graphics card) is replaced
        m_pendingModules.clear();
        for (const ComputeModuleRelease &module : modules) {
            const PhysicsBackend backend = BackendOf(module);
            if (ComputeModules::Instance().InstalledId(backend) == module.id) continue;
            // installed, but it cannot be loaded here (it was tried again at
            // this start): the same files again would not change that
            const QString failed = AppSettings::Instance().value(FailedModuleKey(module.backend)).toString();
            if (!ComputeModules::Instance().LoadError(backend).isEmpty() &&
                !TryModuleAgain(failed, module, QDateTime::currentDateTimeUtc())) {
                diagnostics::Log("GPU module: %s is installed and cannot be loaded: not downloaded again",
                                 qUtf8Printable(module.id));
                setComputeStatus(LoadFailure(module));
                continue;
            }
            m_pendingModules.push_back(module);
        }
        installNextModule();
    });
}

void UpdateController::installNextModule() {
    if (m_moduleDownload || m_pendingModules.isEmpty()) return;
    const ComputeModuleRelease module = m_pendingModules.takeFirst();
    installModule(module);
}

void UpdateController::installModule(const ComputeModuleRelease &module) {
    const QString name = NameOf(module);
    const QString root = ComputeModules::InstallDirectory();
    const QString archive = QDir(root).filePath(module.id + QStringLiteral(".tar.zst"));
    diagnostics::Log("GPU module: installing %s from %s", qUtf8Printable(module.id),
                     qUtf8Printable(module.downloadUrl.toString()));
    setComputeStatus(tr("Installing %1 for this graphics card...").arg(name));
    m_moduleDownload = std::make_unique<VerifiedDownload>(
            m_network, module.downloadUrl, archive, module.sha256,
            [this, name](int percent) {
                setComputeStatus(tr("Installing %1 for this graphics card... %2%").arg(name).arg(percent));
            },
            [this, module, name, root, archive](const QString &failure) {
                RunModuleStaging(this, failure, [module, root, archive] {
                    return StageVerifiedModuleFiles(module, root, archive);
                }, [this, module, name, archive](const QString &error) {
                    QFile::remove(archive);
                    QMetaObject::invokeMethod(
                            this,
                            [this]() {
                                m_moduleDownload.reset();
                                installNextModule();
                            },
                            Qt::QueuedConnection);
                    if (!error.isEmpty()) {
                        diagnostics::Log("GPU module: %s could not be installed: %s", qUtf8Printable(module.id),
                                         qUtf8Printable(error));
                        setComputeStatus(tr("%1 could not be installed: %2").arg(name, error));
                        return;
                    }
                    ComputeModules &modules = ComputeModules::Instance();
                    const PhysicsBackend backend = BackendOf(module);
                    const bool another = !modules.InstalledId(backend).isEmpty();
                    modules.Reload();
                    const QString failedKey = FailedModuleKey(module.backend);
                    if (!another && modules.InstalledId(backend).isEmpty()) {
                        AppSettings::Instance().setValue(
                                failedKey, FailedModuleRecord(module, QDateTime::currentDateTimeUtc()));
                        setComputeStatus(LoadFailure(module));
                    } else {
                        AppSettings::Instance().remove(failedKey);
                        // a loaded module cannot be swapped: the new one is used next time
                        setComputeStatus(another ? tr("%1 for this graphics card is installed. Restart ForeverTAS to use it.")
                                                           .arg(name)
                                                 : QString());
                    }
                    emit computeModulesChanged();
                });
            });
    if (!m_moduleDownload->startError().isEmpty()) {
        setComputeStatus(tr("%1 could not be installed: %2").arg(name, m_moduleDownload->startError()));
        m_moduleDownload.reset();
        installNextModule();
    }
}

void UpdateController::downloadAndInstall() {
    if (!m_supported || !updateAvailable() || m_appDownload)
        return;
    setError({});
    const UpdateRelease release = *m_catalog->app;
#if defined(Q_OS_LINUX)
    const QString destination = qEnvironmentVariable("APPIMAGE") + QStringLiteral(".download");
#else
    const QString destination = QDir(InstallersFolder()).filePath(release.assetName);
    RemoveOldInstallers(InstallersFolder(), release.assetName);
#endif
    m_downloadProgress = 0;
    emit downloadProgressChanged();
    m_appDownload = std::make_unique<VerifiedDownload>(
            m_network, release.downloadUrl, destination, release.sha256,
            [this](int percent) {
                if (m_downloadProgress == percent) return;
                m_downloadProgress = percent;
                emit downloadProgressChanged();
            },
            [this, destination](const QString &error) {
                QMetaObject::invokeMethod(this, [this]() {
                    m_appDownload.reset();
                    emit downloadingChanged();
                }, Qt::QueuedConnection);
                if (!error.isEmpty()) {
                    setError(tr("The update download failed: %1").arg(error));
                    return;
                }
#if defined(Q_OS_LINUX)
                const QFile::Permissions permissions = QFile::ReadOwner |
                        QFile::WriteOwner | QFile::ExeOwner |
                        QFile::ReadGroup | QFile::ExeGroup |
                        QFile::ReadOther | QFile::ExeOther;
                if (!QFile::setPermissions(destination, permissions)) {
                    setError(tr("Cannot make the downloaded AppImage executable."));
                    return;
                }
                const bool started = QProcess::startDetached(
                        destination,
                        {QStringLiteral("--apply-update"),
                         qEnvironmentVariable("APPIMAGE"),
                         QString::number(QCoreApplication::applicationPid())});
#else
                const bool started = QProcess::startDetached(
                        destination,
                        {QStringLiteral("/SILENT"), QStringLiteral("/NORESTART"),
                         QStringLiteral("/CLOSEAPPLICATIONS")});
#endif
                if (!started) {
                    setError(tr("The downloaded update could not be started."));
                    return;
                }
                QCoreApplication::quit();
            });
    if (!m_appDownload->startError().isEmpty()) {
        setError(tr("The update download failed: %1").arg(m_appDownload->startError()));
        m_appDownload.reset();
        return;
    }
    emit downloadingChanged();
}

void UpdateController::cancelDownload() {
    if (m_appDownload) m_appDownload->abort();
}

int ApplyAppImageUpdate(const QString &downloadedAppImage,
                        const QString &installedAppImage,
                        qint64 previousPid) {
#if defined(Q_OS_LINUX)
    if (previousPid <= 0 || !QFileInfo(downloadedAppImage).isFile() ||
        !QFileInfo(installedAppImage).isFile() ||
        downloadedAppImage == installedAppImage) {
        return 2;
    }
    // Closing can take a while: a search that stops, files on a slow disk,
    // the question the window asks. (Nothing is lost by waiting: an app that
    // stays open is left alone.)
    constexpr int kCloseWaitMs = 10 * 60 * 1000;
    QElapsedTimer waited;
    waited.start();
    while (kill(static_cast<pid_t>(previousPid), 0) == 0) {
        if (waited.elapsed() > kCloseWaitMs) {
            std::fprintf(stderr, "ForeverTAS did not exit for the update.\n");
            return 3;
        }
        QThread::msleep(100);
    }
    // The app closed for this: whatever happens, it comes back
    const auto startAgain = [&installedAppImage](const char *reason) {
        QProcess::startDetached(installedAppImage, {QLatin1String(kUpdateFailedArgument), QLatin1String(reason)});
    };
    switch (ReplaceAppImage(downloadedAppImage, installedAppImage)) {
    case AppImageReplacement::Done:
        break;
    case AppImageReplacement::NotReplaced:
        std::fprintf(stderr, "Could not replace the AppImage.\n");
        startAgain("replace");
        return 4;
    case AppImageReplacement::BackupBlocked:
        std::fprintf(stderr, "Could not back up the previous AppImage.\n");
        startAgain("backup");
        return 5;
    }
    if (!QProcess::startDetached(installedAppImage, {})) {
        PutBackAppImage(downloadedAppImage, installedAppImage);
        std::fprintf(stderr, "Could not restart ForeverTAS.\n");
        startAgain("start");
        return 6;
    }
    return 0;
#else
    Q_UNUSED(downloadedAppImage)
    Q_UNUSED(installedAppImage)
    Q_UNUSED(previousPid)
    return 2;
#endif
}

} // namespace forevertas::app
