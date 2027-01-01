#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

#include <optional>

namespace forevertas::app {

struct UpdateRelease {
    QString version;
    QString assetName;
    QUrl downloadUrl;
    QUrl releaseUrl;
    QByteArray sha256;
};

// A GPU module of a release (src/compute): the search core built with CUDA
// for one GPU generation, or with HIP for AMD's.
struct ComputeModuleRelease {
    QString id;        // "cuda-sm86", "hip"
    QString backend;   // "cuda" or "hip"
    int sm = 0;        // CUDA: the generation it carries native code for
    bool ptx = false;  // CUDA: plus code later GPUs can compile at load
    QString abi;
    QUrl downloadUrl;
    QByteArray sha256;
};

struct UpdateCatalog {
    QString version;
    QUrl releaseUrl;
    // the app for this platform
    std::optional<UpdateRelease> app;
    QVector<ComputeModuleRelease> modules;
};

// updates.json: schema 1 (what installed apps up to 0.2.7 read: the app is
// its "universal" asset) plus "compute", the GPU modules per platform.
std::optional<UpdateCatalog> ParseUpdateCatalog(
        const QByteArray &json,
        const QString &platform,
        const QString &architecture);

// The modules for this computer's GPUs: for an NVIDIA card, native code for
// its generation (CUDA runs code for x.y on x.z, z >= y), else the newest with
// PTX; AMD's for any AMD card. Both with both cards; none when none fits.
QVector<ComputeModuleRelease> ChooseComputeModules(const QVector<ComputeModuleRelease> &modules,
                                                   const QString &abi,
                                                   int nvidiaComputeCapability,
                                                   bool amdHipCard);

// A module installed that then could not be loaded, as saved, so the next
// starts do not download the same one again and again.
QString FailedModuleRecord(const ComputeModuleRelease &module, const QDateTime &when);
// Whether to download a module though it failed before: another one, or the
// same a week later (the file on the disk may have been the cause).
bool TryModuleAgain(const QString &failedRecord, const ComputeModuleRelease &module, const QDateTime &now);

// Deletes the update installers in folder, but for the one named keep and for
// those of the last hour (one may be running, or another window's).
void RemoveOldInstallers(const QString &folder, const QString &keep = {});

} // namespace forevertas::app
