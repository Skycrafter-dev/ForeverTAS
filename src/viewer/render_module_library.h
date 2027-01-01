#ifndef FOREVERTAS_VIEWER_RENDER_MODULE_LIBRARY_H
#define FOREVERTAS_VIEWER_RENDER_MODULE_LIBRARY_H

#include "viewer/recorded_frames.h"
#include "viewer/render_module_api.h"

#include <QObject>
#include <QString>

#include <cstdint>
#include <vector>

#include <forevervalidator/experimental/physics_sandbox.h>

class QQuickWindow;

namespace forevertas::viewer {

// The optional render module (render_module_api.h), loaded once: next to
// the executable, in the library folder beside it (AppImage), or where
// FOREVERTAS_RENDER_MODULE points (then only there).
struct RenderModuleLibrary {
    // The module file loaded.
    QString path;
    bool loaded = false;
    QString label;
    // The library's file.
    QString fileName;
    // FTRM_API_VERSION of the module (4: the window draws on its device).
    int version = 0;
    FtrmCreateFunction create = nullptr;
    FtrmPrepareFunction prepare = nullptr;
    // Optional: the world maps are built as (PrepareModuleMap).
    FtrmSetMapWorldFunction setMapWorld = nullptr;
    // Optional: when the frames of the runs shown were drawn (PrepareModuleMap).
    FtrmSetRecordedFramesFunction setRecordedFrames = nullptr;
    FtrmUploadFunction upload = nullptr;
    FtrmSetControlsFunction setControls = nullptr;
    FtrmSetTrackWireframeFunction setTrackWireframe = nullptr;
    FtrmSetTrackWireFunction setTrackWire = nullptr;
    FtrmReleaseFunction release = nullptr;
    FtrmDestroyFunction destroy = nullptr;
    // (null in modules without it)
    FtrmAllowFloat64Function allowFloat64 = nullptr;
    // Null when the module cannot export video.
    FtrmExportVideoFunction exportVideo = nullptr;
    // Optional: the same in a world of the caller's choice.
    FtrmExportVideoInWorldFunction exportVideoInWorld = nullptr;
    // Optional: the same, and when the run's frames were drawn.
    FtrmExportVideoWithFramesFunction exportVideoWithFrames = nullptr;
    FtrmCarStateFunction carState = nullptr;
    // Optional: how the prepared map is drawn, for the user.
    FtrmDeviceNoticeFunction deviceNotice = nullptr;
    // Frames drawn on the module's device and copied to memory (run
    // previews).
    FtrmDrawPixelsFunction drawPixels = nullptr;
    // Optional: the map as coloured triangles (the Simplified view).
    FtrmFlatMapCreateFunction flatMapCreate = nullptr;
    FtrmFlatMapCreateWithVehicleFunction flatMapCreateWithVehicle = nullptr;
    FtrmFlatMapCreateInWorldFunction flatMapCreateInWorld = nullptr;
    FtrmFlatMapMeshCountFunction flatMapMeshCount = nullptr;
    FtrmFlatMapMeshFunction flatMapMesh = nullptr;
    // Optional: which of its meshes move, and where they are.
    FtrmFlatMapMeshMotionFunction flatMapMeshMotion = nullptr;
    FtrmFlatMapMotionFunction flatMapMotion = nullptr;
    FtrmFlatMapDestroyFunction flatMapDestroy = nullptr;
    // The window's device, and the frames drawn into images on it.
    FtrmVulkanInstanceExtensionsFunction vulkanInstanceExtensions = nullptr;
    FtrmVulkanOpenFunction vulkanOpen = nullptr;
    // Optional: a new device after the graphics card was lost.
    FtrmVulkanReopenFunction vulkanReopen = nullptr;
    FtrmVulkanLockQueueFunction lockQueue = nullptr;
    FtrmVulkanUnlockQueueFunction unlockQueue = nullptr;
    FtrmImageCreateFunction imageCreate = nullptr;
    FtrmImageDestroyFunction imageDestroy = nullptr;
    FtrmDrawImageFunction drawImage = nullptr;

    bool flatMaps() const {
        return flatMapCreate != nullptr && flatMapMeshCount != nullptr && flatMapMesh != nullptr &&
                flatMapDestroy != nullptr;
    }
};

const RenderModuleLibrary &LoadedRenderModule();

// Prepares a map on the module (FtrmPrepareFunction), built as with
// TMUnlimiter for its worlds (mapWorld: FTRM_WORLD_*), its clips and moving blocks as in the
// recording (frames). A module that cannot build it that way draws other ground than the car
// drives on: it fails with a message.
bool PrepareModuleMap(const RenderModuleLibrary &library, FtrmModule *module, const char *map, int mapWorld,
                      const RecordedFrames &frames, char *error, int errorSize);
// That message.
QString TMUnlimiterMapUnsupported();

// The In-game view draws on the module's Vulkan device, and so does the
// window that shows it: the module's frames are images of that device the
// window samples like its own textures, nothing crosses between graphics
// APIs. Before the application's windows exist: the Vulkan instance and the
// module's device on it. False (with RenderModuleVulkanProblem saying why)
// when In-game cannot draw here; the windows then draw as they would
// without the module.
bool StartRenderModuleVulkan();
// Whether that worked: In-game can draw here.
bool RenderModuleVulkanReady();
// Whether the module's device can present to a window on this display (checked with a hidden window before the main
// window exists). If not, In-game is off with a reason and the window must not draw on that device.
bool RenderModuleCanPresent();
// Why In-game cannot draw on this computer (empty when it can).
QString RenderModuleVulkanProblem();
// The graphics card and driver the module's device is on ("" before it is
// made): its name, vendor and device ids, and the driver's version.
QString RenderModuleDriver();
// The memory of that graphics card in bytes (its largest heap of its own),
// 0 before the device is made.
std::uint64_t RenderModuleDeviceMemory();
// The window that shows In-game: drawn on the module's device. Call before
// its native window exists (before it is first shown). False when it cannot be (it then draws on a device of
// its own and In-game is unavailable in it).
bool UseRenderModuleDevice(QQuickWindow *window);
// Whether this window draws on the module's device.
bool DrawsOnRenderModuleDevice(const QQuickWindow *window);
// (tests only: the module as started and this window as on its device, with
// a module that needs none)
void AssumeRenderModuleDeviceForTests(const QQuickWindow *window);

// When the graphics card is lost (it stopped and the system reset it), the
// window that draws on the module's device would make its renderer again on
// that same dead device, and never draw again. Instead the module makes a
// new device and the window takes it before its next frame; what was made
// on the old one is made again (RenderModuleDeviceEvents). When no new
// device can be made, the window draws on one of its own and In-game is off.
// How many times that happened this run.
int RenderModuleDeviceGeneration();
class RenderModuleDeviceEvents : public QObject {
    Q_OBJECT

public:
    static RenderModuleDeviceEvents &Instance();

signals:
    // On the GUI thread, once the window has its new device (or its own).
    void replaced();

private:
    RenderModuleDeviceEvents() = default;
};

// Where the module keeps work worth reusing between runs.
QString RenderModuleCacheDirectory();

// In-game and Simplified read the game's GameData folder, beside its Packs
// folder: what to do when the Packs folder picked has none beside it (a copy
// of the packs on their own), or empty.
QString GameFolderProblem(const QString &packsDirectory);

// A run's controls as the module takes them.
std::vector<FtrmControl> RenderModuleControls(
        const std::vector<forevervalidator::experimental::PhysicsSandboxInputEvent>
                &events);

}  // namespace forevertas::viewer

#endif
