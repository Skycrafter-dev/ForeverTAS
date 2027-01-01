#pragma once

#include "compute/compute_module_api.h"
#include "compute/gpu_restart_state.h"
#include "physics_backend.h"
#include "searches/search_runner.h"

#include <QDateTime>
#include <QDir>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <vector>

namespace forevertas::app {

// The modules in the folder they are installed in that nothing uses any more,
// for deletion: replaced ones, and what is left of one whose files were in use
// when it was deleted, or that was never unpacked whole. Not `loaded` ones (this
// process has them open: Windows would delete all but their libraries), nor any
// touched in the last hour (another ForeverTAS may be installing it).
QStringList LeftoverModuleFolders(const QDir &installed, const QStringList &loaded, const QDateTime &now);

// The GPU backends this app can run: compiled in (a developer build with CUDA
// or HIP), or a GPU module installed for this computer (releases: the app has
// no GPU code; it downloads the module for its GPU, see UpdateController).
class ComputeModules final {
public:
    static ComputeModules &Instance();
    // Normal shutdown only, after searches have joined and before the
    // process or a device runtime begins teardown. Does not load modules.
    static void ReleaseSearchCachesAtExit();

    // Loads the installed modules again (after one was installed).
    void Reload();
    bool Has(PhysicsBackend backend) const;
    compute::GpuStatus Status(PhysicsBackend backend) const;
    // A search on any backend: GPU ones in the module, the rest here. Throws
    // what RunSearch throws.
    SearchResult RunSearch(const SearchRequest &request, const SearchRunControl *control) const;
    // The same search on several GPUs at once (two or more devices; with one,
    // the request's backend alone).
    SearchResult RunSearch(const SearchRequest &request, const std::vector<SearchDevice> &devices,
                           const SearchRunControl *control) const;

    // Runs a remote device (SearchDevice::remote) of a search on several
    // devices: the app's remote hub (docs/REMOTE.md).
    using RemoteRunner = std::function<SearchResult(const SearchRequest &, const SearchRunControl *)>;
    void SetRemoteRunner(RemoteRunner runner) { remoteRunner_ = std::move(runner); }

    // Where modules are installed: one folder per module, with module.json.
    static QString InstallDirectory();
    // The installed module's id for a backend ("cuda-sm86"), empty if none.
    QString InstalledId(PhysicsBackend backend) const;
    // Why the module installed for a backend could not be loaded; empty when
    // it was, or none is installed.
    QString LoadError(PhysicsBackend backend) const;
    // Why searches cannot run on a graphics card's backend here (not
    // installed, not loaded, no card or driver for it) and what to do: the
    // same sentences in Preferences and in errors. Empty when they can.
    QString UnavailableText(PhysicsBackend backend) const;

private:
    ComputeModules();
    // The standalone archive checker owns just its staged copy and must
    // release all file handles before the staging directory is destroyed.
    friend int CheckComputeModule(int argc, char **argv);
    explicit ComputeModules(const QString &checkDirectory);
    ~ComputeModules();
    void LoadDirectories(const QStringList &directories, bool unloadOnDestruction);
    struct Loaded;
    std::unique_ptr<Loaded> cuda_;
    std::unique_ptr<Loaded> hip_;
    QString cudaLoadError_;
    QString hipLoadError_;
    RemoteRunner remoteRunner_;
    mutable compute::GpuRestartState restartState_;
    const Loaded *ModuleFor(PhysicsBackend backend) const;
};

}  // namespace forevertas::app
