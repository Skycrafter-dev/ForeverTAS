#include "app/compute_modules.h"

#include "compute/compute_local.h"
#include "diagnostics/diagnostics_log.h"
#include "forevertas_compute_abi.h"
#include "searches/search_algorithm.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QStandardPaths>

#include <algorithm>
#include <atomic>
#include <stdexcept>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace forevertas::app {

struct ComputeModules::Loaded {
    explicit Loaded(bool unloadOnDestruction) : unloadOnDestruction(unloadOnDestruction) {}
    ~Loaded() {
        // QLibrary's destructor alone does not unload the library.
        if (unloadOnDestruction && library.isLoaded()) {
            if (releaseSearchCaches != nullptr) releaseSearchCaches();
            library.unload();
        }
    }

    bool unloadOnDestruction;
    QLibrary library;
    const compute::ModuleApi *api = nullptr;
    void (*releaseSearchCaches)() = nullptr;
    QString id;
    compute::GpuStatus status;
};

namespace {

std::atomic<ComputeModules *> usedModules{nullptr};

#if defined(Q_OS_LINUX)
// A GPU search on an AMD card runs each batch as one GPU job of seconds; on a card that also draws (the screen, this
// window), drawing waits for it, and the driver resets what waited too long (In-game's device, the window's). On a
// computer with a screen, the search leaves an eighth of each AMD card's compute units to drawing: ROCm's
// HSA_CU_MASK, read once when the HIP runtime starts (a mask the user set is kept).
void HoldBackComputeUnitsForDrawing() {
    static bool done = false;
    if (done) return;
    done = true;
    if (qEnvironmentVariableIsSet("HSA_CU_MASK")) {
        diagnostics::Log("GPU: HSA_CU_MASK=%s, as set", qgetenv("HSA_CU_MASK").constData());
        return;
    }
    // (with only some cards visible, the mask's card numbers would not be theirs)
    if (qEnvironmentVariableIsSet("ROCR_VISIBLE_DEVICES") || qEnvironmentVariableIsSet("HIP_VISIBLE_DEVICES")) return;
    bool screen = false;
    const QDir drm(QStringLiteral("/sys/class/drm"));
    for (const QString &connector : drm.entryList({QStringLiteral("card*-*")}, QDir::Dirs | QDir::System)) {
        QFile status(drm.filePath(connector + QStringLiteral("/status")));
        if (status.open(QIODevice::ReadOnly) && status.readAll().trimmed() == "connected") screen = true;
    }
    if (!screen) return;
    // the cards in ROCm's order: the topology's nodes with compute units
    const QDir nodes(QStringLiteral("/sys/class/kfd/kfd/topology/nodes"));
    QStringList names = nodes.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) { return a.toInt() < b.toInt(); });
    QStringList masks;
    int card = 0;
    for (const QString &name : names) {
        QFile file(nodes.filePath(name + QStringLiteral("/properties")));
        if (!file.open(QIODevice::ReadOnly)) continue;
        int simds = 0, simdsPerUnit = 0;
        for (const QByteArray &line : file.readAll().split('\n')) {
            const QList<QByteArray> words = line.split(' ');
            if (words.size() != 2) continue;
            if (words[0] == "simd_count") simds = words[1].toInt();
            else if (words[0] == "simd_per_cu") simdsPerUnit = words[1].toInt();
        }
        if (simds <= 0) continue;   // (a processor)
        const int units = simdsPerUnit > 0 ? simds / simdsPerUnit : 0;
        // (pairs: RDNA cards give compute units two by two)
        const int kept = std::max(2, (units / 8 + 1) / 2 * 2);
        if (units > kept) masks << QStringLiteral("%1:0-%2").arg(card).arg(units - kept - 1);
        ++card;
    }
    if (masks.isEmpty()) return;
    const QByteArray mask = masks.join(QLatin1Char(';')).toLatin1();
    qputenv("HSA_CU_MASK", mask);
    diagnostics::Log("GPU: searches leave part of each AMD card to drawing (HSA_CU_MASK=%s)", mask.constData());
}
#endif

// The module UpdateController last installed for a backend ("" when it installed none).
QString ActiveModule(const QDir &directory, const QString &backend) {
    QFile file(directory.filePath(QStringLiteral("active-") + backend));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).trimmed() : QString();
}

QStringList SearchDirectories() {
    QStringList directories;
    const QString override = qEnvironmentVariable("FOREVERTAS_COMPUTE_DIR");
    if (!override.isEmpty()) directories << override;
    directories << ComputeModules::InstallDirectory()
                << QCoreApplication::applicationDirPath() + QStringLiteral("/compute");
    return directories;
}

}  // namespace

QStringList LeftoverModuleFolders(const QDir &installed, const QStringList &loaded, const QDateTime &now) {
    QStringList leftover;
    for (const QFileInfo &folder :
         installed.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name)) {
        if (loaded.contains(folder.fileName()) || folder.lastModified().secsTo(now) < 3600) continue;
        QFile file(folder.filePath() + QStringLiteral("/module.json"));
        // (its manifest goes first, or never came)
        bool unused = !file.exists() || folder.fileName().endsWith(QStringLiteral(".new"));
        if (!unused && file.open(QIODevice::ReadOnly)) {
            const QString backend = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("backend")).toString();
            const QString active = ActiveModule(installed, backend);
            unused = !active.isEmpty() && folder.fileName() != active;
        }
        if (unused) leftover << folder.fileName();
    }
    return leftover;
}

ComputeModules &ComputeModules::Instance() {
    static ComputeModules modules;
    usedModules.store(&modules, std::memory_order_release);
    return modules;
}

void ComputeModules::ReleaseSearchCachesAtExit() {
    // Each loaded compute library owns its own copy of the search core.
    DropCachedGpuSandboxes(PhysicsBackend::Cuda);
    DropCachedGpuSandboxes(PhysicsBackend::Hip);
    if (const auto *modules = usedModules.load(std::memory_order_acquire)) {
        for (const auto *slot : {modules->cuda_.get(), modules->hip_.get()}) {
            if (slot != nullptr && slot->releaseSearchCaches != nullptr) slot->releaseSearchCaches();
        }
    }
}

ComputeModules::ComputeModules() {
#if defined(Q_OS_LINUX)
    if (compute::LocalHas(PhysicsBackend::Hip)) HoldBackComputeUnitsForDrawing();
#endif
    Reload();
}

QString ComputeModules::InstallDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) +
            QStringLiteral("/compute");
}

ComputeModules::ComputeModules(const QString &checkDirectory) {
    LoadDirectories({checkDirectory}, true);
}

ComputeModules::~ComputeModules() = default;

void ComputeModules::Reload() {
    LoadDirectories(SearchDirectories(), false);
}

void ComputeModules::LoadDirectories(const QStringList &directories, bool unloadOnDestruction) {
    for (const QString &root : directories) {
        const QDir directory(root);
        // installed modules: only each backend's active one (UpdateController
        // installs a new one beside the old, then names it here); the others go
        if (root == InstallDirectory()) {
            QStringList loaded;
            for (const Loaded *const slot : {cuda_.get(), hip_.get()}) {
                if (slot != nullptr) loaded << QFileInfo(slot->library.fileName()).dir().dirName();
            }
            for (const QString &name : LeftoverModuleFolders(directory, loaded, QDateTime::currentDateTime())) {
                diagnostics::Log("GPU module %s is not used any more: deleted", qUtf8Printable(name));
                QDir(directory.filePath(name)).removeRecursively();
            }
        }
        for (const QString &name : directory.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString folder = directory.filePath(name);
            QFile file(folder + QStringLiteral("/module.json"));
            if (!file.open(QIODevice::ReadOnly)) continue;
            const QJsonObject manifest = QJsonDocument::fromJson(file.readAll()).object();
            file.close();
            const QString backend = manifest.value(QStringLiteral("backend")).toString();
            const QString id = manifest.value(QStringLiteral("id")).toString();
            const QString active = ActiveModule(directory, backend);
            if (!active.isEmpty() && name != active) continue;
            std::unique_ptr<Loaded> &slot = backend == QStringLiteral("cuda") ? cuda_ : hip_;
            if ((backend != QStringLiteral("cuda") && backend != QStringLiteral("hip")) || slot ||
                compute::LocalHas(backend == QStringLiteral("cuda") ? PhysicsBackend::Cuda : PhysicsBackend::Hip)) {
                continue;
            }
            if (manifest.value(QStringLiteral("abi")).toString() != QLatin1String(kComputeAbi)) {
                diagnostics::Log("GPU module %s in %s is for another version of ForeverTAS (%s, this one %s)",
                                 qUtf8Printable(id), qUtf8Printable(folder),
                                 qUtf8Printable(manifest.value(QStringLiteral("abi")).toString()), kComputeAbi);
                continue;
            }
            QString &loadError = backend == QStringLiteral("cuda") ? cudaLoadError_ : hipLoadError_;
            auto loaded = std::make_unique<Loaded>(unloadOnDestruction);
            loaded->id = id;
            loaded->library.setFileName(folder + QLatin1Char('/') +
                                        manifest.value(QStringLiteral("file")).toString());
#if defined(Q_OS_LINUX)
            if (backend == QStringLiteral("hip")) HoldBackComputeUnitsForDrawing();
#endif
#if defined(_WIN32)
            // AMD's graphics driver installs the HIP runtime made for it, which runs every card the driver runs; the
            // module's own copy (HIP SDK 7) leaves out the RX 5000s and 6000s. The driver's goes first (the module
            // links to the amdhip64_7.dll already loaded); the module's own when the driver has none or it won't do.
            HMODULE driverHip = backend == QStringLiteral("hip")
                    ? LoadLibraryExW(L"amdhip64_7.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)
                    : nullptr;
            // its runtime DLLs (cudart, the HIP runtime) sit next to it
            SetDllDirectoryW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(folder).utf16()));
#endif
            bool opened = loaded->library.load();
#if defined(_WIN32)
            if (!opened && driverHip != nullptr) {
                diagnostics::Log("GPU module %s could not use the graphics driver's HIP runtime: %s",
                                 qUtf8Printable(id), qUtf8Printable(loaded->library.errorString()));
                FreeLibrary(driverHip);
                opened = loaded->library.load();
            }
            SetDllDirectoryW(nullptr);
#endif
            const auto entry = opened ? reinterpret_cast<compute::ModuleEntry>(
                                                loaded->library.resolve(compute::kModuleEntryName))
                                      : nullptr;
            loaded->api = entry != nullptr ? entry() : nullptr;
            if (loaded->api == nullptr || QLatin1String(loaded->api->abi) != QLatin1String(kComputeAbi) ||
                QLatin1String(loaded->api->backend) != backend) {
                loadError = opened ? QStringLiteral("not a matching module") : loaded->library.errorString();
                diagnostics::Log("GPU module %s could not be loaded: %s", qUtf8Printable(id), qUtf8Printable(loadError));
                continue;
            }
            loadError.clear();
            // Optional control symbol: older modules retain their present
            // behavior and ABI layouts do not change.
            loaded->releaseSearchCaches = reinterpret_cast<void (*)()>(
                    loaded->library.resolve("ForeverTasReleaseGpuCaches"));
            loaded->api->useLog(diagnostics::LogFile());
            loaded->api->status(&loaded->status);
            diagnostics::Log("GPU module %s: %s%s", qUtf8Printable(id),
                             loaded->status.ready ? "ready on " : "not ready: ",
                             loaded->status.ready ? loaded->status.deviceName.c_str()
                                                  : loaded->status.diagnostic.c_str());
            slot = std::move(loaded);
        }
    }
}

const ComputeModules::Loaded *ComputeModules::ModuleFor(PhysicsBackend backend) const {
    if (backend == PhysicsBackend::Cuda) return cuda_.get();
    if (backend == PhysicsBackend::Hip) return hip_.get();
    return nullptr;
}

bool ComputeModules::Has(PhysicsBackend backend) const {
    return compute::LocalHas(backend) || ModuleFor(backend) != nullptr;
}

compute::GpuStatus ComputeModules::Status(PhysicsBackend backend) const {
    compute::GpuStatus status;
    if (const auto failed = restartState_.Failure(backend)) {
        if (const Loaded *module = ModuleFor(backend)) status = module->status;
        status.ready = false;
        status.diagnostic = *failed;
    } else if (const Loaded *module = ModuleFor(backend)) {
        status = module->status;
    } else {
        compute::LocalStatus(backend, &status);
    }
    return status;
}

QString ComputeModules::InstalledId(PhysicsBackend backend) const {
    const Loaded *module = ModuleFor(backend);
    return module != nullptr ? module->id : QString();
}

QString ComputeModules::LoadError(PhysicsBackend backend) const {
    if (Has(backend)) return {};
    return backend == PhysicsBackend::Cuda ? cudaLoadError_ : backend == PhysicsBackend::Hip ? hipLoadError_ : QString();
}

QString ComputeModules::UnavailableText(PhysicsBackend backend) const {
    if (backend != PhysicsBackend::Cuda && backend != PhysicsBackend::Hip) return {};
    const bool cuda = backend == PhysicsBackend::Cuda;
    const QString name = cuda ? QStringLiteral("CUDA") : QStringLiteral("HIP");
    if (const QString error = LoadError(backend); !error.isEmpty())
        return QStringLiteral("%1 is installed but could not be loaded. Search on the CPU meanwhile. (Message: %2)")
                .arg(name, error);
    if (!Has(backend))
        return QStringLiteral("%1 is not installed. ForeverTAS installs it when it finds %2. Meanwhile, search on the CPU.")
                .arg(name, cuda ? QStringLiteral("an NVIDIA graphics card")
                                : QStringLiteral("an AMD Radeon graphics card, RX 5000 or later"));
    const compute::GpuStatus status = Status(backend);
    if (compute::IsGpuRestartDiagnostic(status.diagnostic))
        return QStringLiteral("Restart ForeverTAS to use %1 again. You can search on the CPU now.").arg(name);
    if (status.ready) return {};
    return QStringLiteral("%1 cannot run on this computer. It needs %2 graphics card with an up-to-date driver. "
                          "Search on the CPU, or update the driver and restart ForeverTAS. (Driver message: %3)")
            .arg(name, cuda ? QStringLiteral("an NVIDIA") : QStringLiteral("a compatible"),
                 QString::fromStdString(status.diagnostic));
}

SearchResult ComputeModules::RunSearch(const SearchRequest &request,
                                       const SearchRunControl *control) const {
    if (const auto *reason = HeldSearchFeature(request)) throw std::invalid_argument(reason);
    if (!IsGpuBackend(request.backend)) return forevertas::RunSearch(request, control);
    if (const auto failed = restartState_.Failure(request.backend))
        throw std::runtime_error(*failed);
    const bool local = compute::LocalHas(request.backend);
    const Loaded *module = local ? nullptr : ModuleFor(request.backend);
    if (!local && module == nullptr) throw std::runtime_error(UnavailableText(request.backend).toStdString());
    compute::SearchOutcome outcome;
    if (local) compute::LocalRunSearch(request, control, &outcome);
    else module->api->runSearch(request, control, &outcome);
    switch (outcome.kind) {
    case compute::SearchOutcome::Kind::Done:
        return std::move(*outcome.result);
    case compute::SearchOutcome::Kind::NoEligibleEvaluation:
        throw NoEligibleEvaluation(outcome.attemptWindow);
    case compute::SearchOutcome::Kind::Cancelled:
        throw SearchCancelled();
    case compute::SearchOutcome::Kind::Failed:
        break;
    }
    restartState_.Record(request.backend, outcome.message);
    throw std::runtime_error(outcome.message);
}

SearchResult ComputeModules::RunSearch(const SearchRequest &request,
                                       const std::vector<SearchDevice> &devices,
                                       const SearchRunControl *control) const {
    if (devices.size() < 2u && (devices.empty() || devices.front().remote.empty())) return RunSearch(request, control);
    return RunSearchOnDevices(
            request, devices,
            [this](const SearchRequest &deviceRequest, const SearchRunControl *deviceControl) {
                if (!deviceRequest.remoteDevice.empty()) {
                    if (!remoteRunner_) throw std::runtime_error("remote searching is not available");
                    return remoteRunner_(deviceRequest, deviceControl);
                }
                return RunSearch(deviceRequest, deviceControl);
            },
            control);
}

}  // namespace forevertas::app
