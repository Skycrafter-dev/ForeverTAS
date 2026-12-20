#include "app/compute_modules.h"

#include "compute/compute_local.h"
#include "diagnostics/diagnostics_log.h"
#include "forevertas_compute_abi.h"
#include "searches/search_algorithm.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QStandardPaths>

#include <algorithm>
#include <stdexcept>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace forevertas::app {

struct ComputeModules::Loaded {
    QLibrary library;
    const compute::ModuleApi *api = nullptr;
    QString id;
    compute::GpuStatus status;
};

namespace {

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

QStringList SearchDirectories() {
    QStringList directories;
    const QString override = qEnvironmentVariable("FOREVERTAS_COMPUTE_DIR");
    if (!override.isEmpty()) directories << override;
    directories << ComputeModules::InstallDirectory()
                << QCoreApplication::applicationDirPath() + QStringLiteral("/compute");
    return directories;
}

}  // namespace

ComputeModules &ComputeModules::Instance() {
    static ComputeModules modules;
    return modules;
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

void ComputeModules::Reload() {
    for (const QString &root : SearchDirectories()) {
        const QDir directory(root);
        // installed modules: only each backend's active one (UpdateController
        // installs a new one beside the old, then names it here); the others go
        const auto activeFor = [&](const QString &backend) {
            QFile activeFile(directory.filePath(QStringLiteral("active-") + backend));
            return activeFile.open(QIODevice::ReadOnly) ? QString::fromUtf8(activeFile.readAll()).trimmed()
                                                        : QString();
        };
        for (const QString &name : directory.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString folder = directory.filePath(name);
            QFile file(folder + QStringLiteral("/module.json"));
            if (!file.open(QIODevice::ReadOnly)) continue;
            const QJsonObject manifest = QJsonDocument::fromJson(file.readAll()).object();
            file.close();
            const QString backend = manifest.value(QStringLiteral("backend")).toString();
            const QString id = manifest.value(QStringLiteral("id")).toString();
            const QString active = activeFor(backend);
            if (!active.isEmpty() && name != active) {
                if (root == InstallDirectory()) QDir(folder).removeRecursively();
                continue;
            }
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
            auto loaded = std::make_unique<Loaded>();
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
                diagnostics::Log("GPU module %s could not be loaded: %s", qUtf8Printable(id),
                                 qUtf8Printable(opened ? QStringLiteral("not a matching module")
                                                       : loaded->library.errorString()));
                continue;
            }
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
    if (const Loaded *module = ModuleFor(backend)) return module->status;
    compute::GpuStatus status;
    compute::LocalStatus(backend, &status);
    return status;
}

QString ComputeModules::InstalledId(PhysicsBackend backend) const {
    const Loaded *module = ModuleFor(backend);
    return module != nullptr ? module->id : QString();
}

SearchResult ComputeModules::RunSearch(const SearchRequest &request,
                                       const SearchRunControl *control) const {
    const Loaded *module = compute::LocalHas(request.backend) ? nullptr : ModuleFor(request.backend);
    if (module == nullptr) return forevertas::RunSearch(request, control);
    compute::SearchOutcome outcome;
    module->api->runSearch(request, control, &outcome);
    switch (outcome.kind) {
    case compute::SearchOutcome::Kind::Done:
        return std::move(*outcome.result);
    case compute::SearchOutcome::Kind::NoEligibleEvaluation:
        throw NoEligibleEvaluation();
    case compute::SearchOutcome::Kind::Cancelled:
        throw SearchCancelled();
    case compute::SearchOutcome::Kind::Failed:
        break;
    }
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
