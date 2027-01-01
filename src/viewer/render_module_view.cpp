#include "viewer/render_module_view.h"
#include "diagnostics/diagnostics_log.h"

#include "viewer/eco_mode.h"
#include "viewer/race_drawing_check.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/render_module_library.h"
#include "viewer/return_freed_memory.h"
#include "viewer/viewer_shutdown.h"

#include <QElapsedTimer>
#include <QQuickWindow>
#include <QRunnable>
#include <QSGRendererInterface>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QSGTextureProvider>
#include <QThread>
#include <QTimer>
#include <QVulkanInstance>
#include <QtMath>
#include <QtQuick/qsgtexture_platform.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

namespace forevertas::viewer {
namespace {

bool SameFrame(const FtrmFrame &a, const FtrmFrame &b) {
    return std::memcmp(&a.camera, &b.camera, sizeof a.camera) == 0 &&
           a.raceTimeMs == b.raceTimeMs && a.showCar == b.showCar;
}

QString ErrorText(const std::array<char, 1024> &error,
                  const QString &fallback) {
    const QString text = QString::fromUtf8(error.data());
    return text.isEmpty() ? fallback : text;
}

// A first frame of a loaded map, drawn on the loading thread into an image of
// its own: it makes the pipelines the map's frames use (seconds, the first
// time on a computer), while the window's frames go on (the module takes the
// queue only to submit). Drawn in the window after this, the map's first
// frame does not wait for them.
void DrawFirstFrame(const RenderModuleLibrary &library, FtrmModule *module) {
    std::array<char, 1024> error{};
    unsigned long long vkImage = 0;
    FtrmImage *image = library.imageCreate(320, 180, &vkImage, error.data(), static_cast<int>(error.size()));
    if (image == nullptr) return;
    QElapsedTimer clock;
    clock.start();
    FtrmFrame frame{};
    frame.showCar = 1;
    frame.gameCamera = 1;
    const int drawn = library.drawImage(module, image, &frame, error.data(), static_cast<int>(error.size()));
    diagnostics::Log("in-game view: first frame made off the window in %lld ms%s", clock.elapsed(),
                     drawn == 1 ? "" : " (it failed: the window's draw tells)");
    library.imageDestroy(image);
}

// Syncs a replaced image or texture stays alive: until the item's node and
// the 3D view's materials have taken the new one (each in a sync after the
// replacement), and the frames in flight that used it are done.
constexpr int kRetireSyncs = 3;

// A frame's image that found no graphics memory is tried again after this.
constexpr int kImageRetryMs = 2000;

}  // namespace

// The render thread's side: the modules (one per loaded map), the frame
// drawn next, and the image it is drawn into. The module draws on the
// window's own Vulkan device (UseRenderModuleDevice), into an image the
// window samples as an ordinary texture: no copy, nothing shared between
// graphics APIs. Every call into a module after its load happens here, in
// beforeRendering, before the window's frame takes the device's queue to
// submit (the module takes it for its own submits).
class RenderModuleRenderer : public QSGTextureProvider {
    Q_OBJECT

public:
    explicit RenderModuleRenderer(QQuickWindow *window) : window_(window) {}

    ~RenderModuleRenderer() override {
        const RenderModuleLibrary &library = LoadedRenderModule();
        if (incoming_ != nullptr) library.destroy(incoming_);
        if (module_ != nullptr) {
            library.release(module_);
            library.destroy(module_);
        }
        for (const Parked &parked : parked_) {
            library.release(parked.module);
            library.destroy(parked.module);
        }
        texture_.reset();
        if (image_ != nullptr) library.imageDestroy(image_);
        if (pending_ != nullptr) library.imageDestroy(pending_);
        for (Retired &retired : retired_) {
            retired.texture.reset();
            if (retired.image != nullptr) library.imageDestroy(retired.image);
        }
    }

    QSGTexture *texture() const override { return texture_.get(); }

    // --- Called in sync, with the GUI thread blocked.

    // What it reports from here on is said under this round (reloadLater).
    void setRound(quint64 round) { round_ = round; }

    void takeModule(FtrmModule *module, quint64 source, const QString &identity) {
        if (incoming_ != nullptr) {
            LoadedRenderModule().destroy(incoming_);
        }
        incoming_ = module;
        incomingSource_ = source;
        incomingIdentity_ = identity;
    }

    // The map wanted (packs + map) and the ones to keep loaded (the other
    // tabs'): a kept map shows again without loading.
    void select(const QString &identity, quint64 source, const QStringList &kept) {
        if (kept != kept_) keptChanged_ = true;
        kept_ = kept;
        if (identity == identity_) {
            source_ = source;
            switchTo_.clear();
            return;
        }
        for (const Parked &parked : parked_) {
            if (parked.identity == identity) {
                switchTo_ = identity;
                switchSource_ = source;
                return;
            }
        }
        switchTo_.clear();
    }

    void setFrame(bool drawing, const FtrmFrame &frame, const QSize &size,
                  const std::vector<FtrmControl> &controls,
                  quint64 controlsRevision, bool showTrackWireframe,
                  const std::shared_ptr<const TrackWire> &wire, const QString &wireIdentity,
                  quint64 wireRevision) {
        ageRetired();
        if (showTrackWireframe != showTrackWireframe_) {
            showTrackWireframe_ = showTrackWireframe;
            wireframeSent_ = false;
            dirty_ = true;
        }
        if (wireRevision != wireRevision_) {
            wire_ = wire;
            wireIdentity_ = wireIdentity;
            wireRevision_ = wireRevision;
            wireframeSent_ = false;
            dirty_ = true;
        }
        // Drawn again only when something it shows changed.
        if (drawing && !drawing_) {
            dirty_ = true;
        }
        drawing_ = drawing;
        if (!SameFrame(frame, frame_)) {
            frame_ = frame;
            dirty_ = true;
        }
        if (controlsRevision != controlsRevision_) {
            controls_ = controls;
            controlsRevision_ = controlsRevision;
            controlsSent_ = false;
            dirty_ = true;
        }
        if (drawing && size != size_ && !size.isEmpty()) {
            size_ = size;
            dirty_ = true;
        }
    }

    // --- Called on the render thread.

    void render() {
        if (!drawing_ || (!dirty_ && incoming_ == nullptr && switchTo_.isEmpty() && !keptChanged_) ||
            size_.isEmpty()) {
            return;
        }
        const RenderModuleLibrary &library = LoadedRenderModule();
        std::array<char, 1024> error{};
        if (keptChanged_) evictUnkept(library);
        if (incoming_ != nullptr) {
            upload(library, &error);
        } else if (!switchTo_.isEmpty()) {
            switchModule(library);
        }
        if (module_ != nullptr && dirty_) {
            if (!controlsSent_) {
                library.setControls(module_, controls_.data(),
                                    static_cast<int>(controls_.size()));
                controlsSent_ = true;
            }
            if (!wireframeSent_) {
                if (showTrackWireframe_) sendWire(library);
                if (library.setTrackWireframe != nullptr)
                    library.setTrackWireframe(module_, showTrackWireframe_ ? 1 : 0);
                wireframeSent_ = true;
            }
            draw(library, &error);
        }
        dirty_ = false;
    }

    // Eco mode, another view chosen: every map let go. The images stay (the
    // 3D view may still sample them; one frame's size each).
    void letGoOfMaps() {
        const RenderModuleLibrary &library = LoadedRenderModule();
        if (incoming_ != nullptr) library.destroy(incoming_);
        incoming_ = nullptr;
        parkCurrent(library);
        for (const Parked &parked : parked_) {
            library.release(parked.module);
            library.destroy(parked.module);
        }
        parked_.clear();
        switchTo_.clear();
    }

signals:
    // round: the view's when this was so (one it has left tells nothing).
    // notice: the module's note about how it draws, or empty.
    void uploaded(quint64 round, quint64 source, const QString &identity, const QString &error, const QString &notice);
    // A kept map was let go (no tab shows it any more).
    void evicted(const QString &identity);
    // The texture is another image's: the item's node takes it in its next
    // sync (until then the old one stays).
    void textureReplaced();
    void drawn(quint64 round, quint64 source);
    void failed(quint64 round, quint64 source, const QString &error);
    // No memory for the frame's image; the map is still loaded.
    void imageFailed(quint64 round, quint64 source, const QString &error);

private:
    struct Retired {
        int syncs = kRetireSyncs;
        FtrmImage *image = nullptr;
        std::unique_ptr<QSGTexture> texture;
    };

    void ageRetired() {
        const RenderModuleLibrary &library = LoadedRenderModule();
        for (auto retired = retired_.begin(); retired != retired_.end();) {
            if (--retired->syncs > 0) {
                ++retired;
                continue;
            }
            retired->texture.reset();
            if (retired->image != nullptr) library.imageDestroy(retired->image);
            retired = retired_.erase(retired);
        }
    }

    void upload(const RenderModuleLibrary &library, std::array<char, 1024> *error) {
        FtrmModule *const module = incoming_;
        const quint64 source = incomingSource_;
        const QString identity = incomingIdentity_;
        incoming_ = nullptr;
        // (loaded again: never two copies of one map)
        if (identity_ == identity) letGoOfShown(library);
        for (auto parked = parked_.begin(); parked != parked_.end();) {
            if (parked->identity != identity) {
                ++parked;
                continue;
            }
            library.release(parked->module);
            library.destroy(parked->module);
            parked = parked_.erase(parked);
        }
        parkCurrent(library);
        if (!library.upload(module, error->data(),
                            static_cast<int>(error->size()))) {
            library.release(module);
            library.destroy(module);
            emit uploaded(round_, source, identity, ErrorText(*error, tr("The map could not be loaded.")), QString());
            return;
        }
        module_ = module;
        source_ = source;
        identity_ = identity;
        controlsSent_ = false;
        wireframeSent_ = false;
        dirty_ = true;
        const char *notice = library.deviceNotice != nullptr ? library.deviceNotice(module_) : nullptr;
        if (notice != nullptr) diagnostics::Log("render module: %s", notice);
        emit uploaded(round_, source, identity, QString(), notice != nullptr ? QString::fromUtf8(notice) : QString());
    }

    // The viewer's wire to the map shown when it is that map's, else none
    // (until the map's own is made).
    void sendWire(const RenderModuleLibrary &library) {
        if (library.setTrackWire == nullptr) return;
        std::vector<FtrmWirePart> parts;
        if (wire_ != nullptr && wireIdentity_ == identity_) {
            for (const TrackWire::Part &part : wire_->parts) {
                FtrmWirePart out{};
                out.motion = part.motion;
                out.points = reinterpret_cast<const float *>(part.points.constData());
                out.pointCount = static_cast<int>(part.points.size() / static_cast<qsizetype>(7u * sizeof(float)));
                out.lines = reinterpret_cast<const unsigned int *>(part.lines.constData());
                out.indexCount = static_cast<int>(part.lines.size() / static_cast<qsizetype>(sizeof(unsigned int)));
                parts.push_back(out);
            }
        }
        if (library.setTrackWire(module_, parts.data(), static_cast<int>(parts.size())) != 1)
            diagnostics::Log("in-game view: the track's wire was not taken");
    }

    // The shown map let go altogether.
    void letGoOfShown(const RenderModuleLibrary &library) {
        if (module_ == nullptr) return;
        library.release(module_);
        library.destroy(module_);
        module_ = nullptr;
        identity_.clear();
    }

    // The shown map steps aside for another: kept loaded while a tab shows
    // it, else let go, as are the kept maps no tab shows any more.
    void parkCurrent(const RenderModuleLibrary &library) {
        if (module_ != nullptr) {
            parked_.push_back({identity_, module_});
            module_ = nullptr;
            identity_.clear();
        }
        evictUnkept(library);
    }

    void evictUnkept(const RenderModuleLibrary &library) {
        keptChanged_ = false;
        for (auto parked = parked_.begin(); parked != parked_.end();) {
            if (kept_.contains(parked->identity) || parked->identity == switchTo_) {
                ++parked;
                continue;
            }
            library.release(parked->module);
            library.destroy(parked->module);
            diagnostics::Log("in-game view: a map no tab shows was let go");
            emit evicted(parked->identity);
            parked = parked_.erase(parked);
        }
    }

    // Shows a kept map again.
    void switchModule(const RenderModuleLibrary &library) {
        const QString identity = switchTo_;
        const quint64 source = switchSource_;
        parkCurrent(library);
        switchTo_.clear();
        for (auto parked = parked_.begin(); parked != parked_.end(); ++parked) {
            if (parked->identity != identity) continue;
            module_ = parked->module;
            identity_ = identity;
            source_ = source;
            parked_.erase(parked);
            controlsSent_ = false;
            wireframeSent_ = false;
            dirty_ = true;
            return;
        }
    }

    // The frame drawn into the image at the wanted size: a new image (after
    // a resize) is shown once a frame is in it; the window may still sample
    // the old one for a few frames.
    void draw(const RenderModuleLibrary &library, std::array<char, 1024> *error) {
        FtrmImage *target = image_;
        if (image_ == nullptr || imageSize_ != size_) {
            if (pending_ != nullptr && pendingSize_ != size_) {
                library.imageDestroy(pending_);
                pending_ = nullptr;
            }
            if (pending_ == nullptr) {
                pending_ = library.imageCreate(size_.width(), size_.height(), &pendingVkImage_, error->data(),
                                               static_cast<int>(error->size()));
                pendingSize_ = size_;
                if (pending_ == nullptr) {
                    // The map stays loaded (it is whole): the image is tried
                    // again a little later (imageFailed).
                    emit imageFailed(round_, source_, ErrorText(*error, tr("The frame could not be allocated.")));
                    return;
                }
            }
            target = pending_;
        }
        int result = library.drawImage(module_, target, &frame_, error->data(), static_cast<int>(error->size()));
        if (result == FTRM_DRAW_FRAMES_REPLACED) {
            // The GPU device was lost and the map made again.
            result = library.drawImage(module_, target, &frame_, error->data(), static_cast<int>(error->size()));
        }
        if (result != 1) {
            // The map is let go: the view loads it again (frameFailed).
            letGoOfShown(library);
            emit failed(round_, source_, ErrorText(*error, tr("The map could not be drawn.")));
            return;
        }
        if (target == pending_) {
            Retired old;
            old.image = image_;
            old.texture = std::move(texture_);
            if (old.image != nullptr || old.texture) retired_.push_back(std::move(old));
            image_ = pending_;
            imageSize_ = pendingSize_;
            pending_ = nullptr;
            texture_.reset(QNativeInterface::QSGVulkanTexture::fromNative(
                    reinterpret_cast<VkImage>(static_cast<std::uintptr_t>(pendingVkImage_)),
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, window_, imageSize_));
            texture_->setFiltering(QSGTexture::Linear);
            emit textureChanged();
            emit textureReplaced();
        }
        emit drawn(round_, source_);
    }

    QQuickWindow *window_;
    FtrmModule *module_ = nullptr;
    quint64 round_ = 0;
    quint64 source_ = 0;
    FtrmModule *incoming_ = nullptr;
    quint64 incomingSource_ = 0;

    bool drawing_ = false;
    bool dirty_ = false;
    FtrmFrame frame_{};
    std::vector<FtrmControl> controls_;
    quint64 controlsRevision_ = 0;
    bool controlsSent_ = false;
    bool showTrackWireframe_ = false;
    bool wireframeSent_ = false;
    std::shared_ptr<const TrackWire> wire_;
    QString wireIdentity_;
    quint64 wireRevision_ = 0;

    // The size wanted, the image shown (and its texture), one made for a
    // new size that has no frame yet, and those replaced.
    QSize size_;
    FtrmImage *image_ = nullptr;
    QSize imageSize_;
    std::unique_ptr<QSGTexture> texture_;
    FtrmImage *pending_ = nullptr;
    unsigned long long pendingVkImage_ = 0u;
    QSize pendingSize_;
    std::vector<Retired> retired_;

    // Maps loaded but not shown (another tab's), and which to keep.
    struct Parked {
        QString identity;
        FtrmModule *module = nullptr;
    };
    std::vector<Parked> parked_;
    QStringList kept_;
    bool keptChanged_ = false;
    QString identity_;
    QString incomingIdentity_;
    QString switchTo_;
    quint64 switchSource_ = 0;
};

namespace {

// Deletes the render side on the render thread.
class RendererCleanup : public QRunnable {
public:
    explicit RendererCleanup(RenderModuleRenderer *renderer)
        : renderer_(renderer) {}
    void run() override { delete renderer_; }

private:
    RenderModuleRenderer *renderer_;
};

// The renderer's maps let go on the render thread, the renderer kept (the 3D
// view takes its texture: deleting it would leave the view a dangling one).
class RendererLetGo : public QRunnable {
public:
    explicit RendererLetGo(RenderModuleRenderer *renderer)
        : renderer_(renderer) {}
    void run() override {
        if (renderer_) renderer_->letGoOfMaps();
    }

private:
    QPointer<RenderModuleRenderer> renderer_;
};

}  // namespace

RenderModuleView::RenderModuleView(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    connect(&EcoMode::Instance(), &EcoMode::changed, this, &RenderModuleView::ecoModeChanged);
    connect(&RenderModuleDeviceEvents::Instance(), &RenderModuleDeviceEvents::replaced, this,
            &RenderModuleView::deviceReplaced);
    loadingTick_.setInterval(1000);
    connect(&loadingTick_, &QTimer::timeout, this, &RenderModuleView::loadingChanged);
    imageRetry_.setSingleShot(true);
    imageRetry_.setInterval(kImageRetryMs);
    connect(&imageRetry_, &QTimer::timeout, this, [this] {
        if (ready_ || !active_) return;
        ++controlsRevision_;   // (drawn again though nothing it shows changed)
        update();
    });
}

RenderModuleView::~RenderModuleView() {
    if (loader_ != nullptr) {
        loader_->wait();
        delete loader_;
    }
    if (prepared_ != nullptr) {
        LoadedRenderModule().destroy(prepared_);
    }
}

bool RenderModuleView::available() const {
    // (a module whose device could not start here offers no In-game view, nor
    // one whose races this graphics driver cannot draw)
    return LoadedRenderModule().loaded && RenderModuleVulkanReady() &&
            KnownRaceDrawing() != RaceDrawing::Fails;
}

QString RenderModuleView::problem() const {
    if (!LoadedRenderModule().loaded) return QString();
    if (!RenderModuleVulkanReady()) return RenderModuleVulkanProblem();
    return KnownRaceDrawing() == RaceDrawing::Fails ? RaceDrawingProblem() : QString();
}

QString RenderModuleView::label() const { return LoadedRenderModule().label; }

bool RenderModuleView::active() const { return active_; }

void RenderModuleView::setActive(bool active) {
    if (active_ == active) {
        return;
    }
    active_ = active;
    emit activeChanged();
    if (!active_ && EcoMode::Instance().on()) letGoOfMaps();
    startLoad();
    update();
}

QString RenderModuleView::packsDirectory() const { return packsDirectory_; }

void RenderModuleView::setPacksDirectory(const QString &directory) {
    if (packsDirectory_ == directory) {
        return;
    }
    packsDirectory_ = directory;
    emit sourceChanged();
    sourceMayHaveChanged();
}

QString RenderModuleView::mapPath() const { return mapPath_; }

void RenderModuleView::setMapPath(const QString &path) {
    if (mapPath_ == path) {
        return;
    }
    mapPath_ = path;
    emit sourceChanged();
    sourceMayHaveChanged();
}

void RenderModuleView::setMapWorld(int value) {
    if (mapWorld_ == value) return;
    mapWorld_ = value;
    emit sourceChanged();
    sourceMayHaveChanged();
}

void RenderModuleView::setRecordedFrames(const RecordedFrames &value) {
    if (recordedFrames_ == value) return;
    recordedFrames_ = value;
    emit sourceChanged();
    sourceMayHaveChanged();
}

void RenderModuleView::setMapKey(const QString &key) {
    if (mapKey_ == key) {
        return;
    }
    mapKey_ = key;
    emit sourceChanged();
    sourceMayHaveChanged();
}

void RenderModuleView::setKeptMapKeys(const QStringList &keys) {
    if (keptMapKeys_ == keys) {
        return;
    }
    keptMapKeys_ = keys;
    emit sourceChanged();
    update();
}

QString RenderModuleView::wantedIdentity() const {
    if (packsDirectory_.isEmpty() || mapPath_.isEmpty()) return {};
    return packsDirectory_ + QLatin1Char('\n') + (mapKey_.isEmpty() ? mapPath_ : mapKey_);
}

QStringList RenderModuleView::keptIdentities() const {
    QStringList identities;
    if (!identity_.isEmpty()) identities.push_back(identity_);
    if (EcoMode::Instance().on()) return identities;
    for (const QString &key : keptMapKeys_) {
        if (!key.isEmpty() && !packsDirectory_.isEmpty()) identities.push_back(packsDirectory_ + QLatin1Char('\n') + key);
    }
    return identities;
}

void RenderModuleView::sourceMayHaveChanged() {
    // The packs, the path and the key change one binding at a time.
    if (sourceCheckQueued_) return;
    sourceCheckQueued_ = true;
    QMetaObject::invokeMethod(this, &RenderModuleView::checkSource, Qt::QueuedConnection);
}

void RenderModuleView::checkSource() {
    sourceCheckQueued_ = false;
    const QString identity = wantedIdentity();
    if (identity == identity_) {
        return;   // (another replay of the same map)
    }
    identity_ = identity;
    ++source_;
    if (loaded_.contains(identity_)) {
        // Still loaded (another tab's): shown again, nothing to load.
        diagnostics::Log("in-game view: a map still loaded is shown again");
        loadingSource_ = source_;
        update();
        return;
    }
    setReady(false);
    if (identity_.isEmpty()) {
        setLoading(false);
        setStatus({});
    }
    startLoad();
}

QObject *RenderModuleView::viewer() const { return viewer_; }

void RenderModuleView::setViewer(QObject *viewer) {
    auto *const controller = qobject_cast<RaceViewerController *>(viewer);
    if (viewer_ == controller) {
        return;
    }
    if (viewer_ != nullptr) {
        disconnect(viewer_, nullptr, this, nullptr);
    }
    viewer_ = controller;
    if (controller != nullptr) {
        for (const auto signal :
             {&RaceViewerController::runsChanged,
              &RaceViewerController::selectedRunChanged,
              &RaceViewerController::timelineChanged,
              &RaceViewerController::manualInputChanged}) {
            connect(controller, signal, this,
                    &RenderModuleView::refreshControls);
        }
        connect(controller, &RaceViewerController::trackWireChanged, this, &RenderModuleView::refreshTrackWire);
    }
    emit viewerChanged();
    refreshControls();
    refreshTrackWire();
}

double RenderModuleView::raceTimeMs() const { return raceTimeMs_; }

void RenderModuleView::setRaceTimeMs(double timeMs) {
    const bool changed = raceTimeMs_ != timeMs;
    raceTimeMs_ = timeMs;
    setFrameValue(changed);
}

bool RenderModuleView::showCar() const { return showCar_; }

void RenderModuleView::setShowCar(bool show) {
    const bool changed = showCar_ != show;
    showCar_ = show;
    setFrameValue(changed);
}

bool RenderModuleView::trackWireframeAvailable() const {
    return LoadedRenderModule().setTrackWireframe != nullptr && LoadedRenderModule().setTrackWire != nullptr;
}

bool RenderModuleView::showTrackWireframe() const { return showTrackWireframe_; }

void RenderModuleView::setShowTrackWireframe(bool show) {
    const bool changed = showTrackWireframe_ != show;
    showTrackWireframe_ = show;
    setFrameValue(changed);
}

QVector3D RenderModuleView::cameraPosition() const { return cameraPosition_; }

void RenderModuleView::setCameraPosition(const QVector3D &position) {
    const bool changed = cameraPosition_ != position;
    cameraPosition_ = position;
    setFrameValue(changed);
}

QVector3D RenderModuleView::cameraTarget() const { return cameraTarget_; }

void RenderModuleView::setCameraTarget(const QVector3D &target) {
    const bool changed = cameraTarget_ != target;
    cameraTarget_ = target;
    setFrameValue(changed);
}

QVector3D RenderModuleView::cameraUp() const { return cameraUp_; }

void RenderModuleView::setCameraUp(const QVector3D &up) {
    const bool changed = cameraUp_ != up;
    cameraUp_ = up;
    setFrameValue(changed);
}

float RenderModuleView::fieldOfView() const { return fieldOfView_; }

void RenderModuleView::setFieldOfView(float degrees) {
    const bool changed = fieldOfView_ != degrees;
    fieldOfView_ = degrees;
    setFrameValue(changed);
}

float RenderModuleView::clipNear() const { return clipNear_; }

void RenderModuleView::setClipNear(float distance) {
    const bool changed = clipNear_ != distance;
    clipNear_ = distance;
    setFrameValue(changed);
}

float RenderModuleView::clipFar() const { return clipFar_; }

void RenderModuleView::setClipFar(float distance) {
    const bool changed = clipFar_ != distance;
    clipFar_ = distance;
    setFrameValue(changed);
}

bool RenderModuleView::ready() const { return ready_; }

QString RenderModuleView::status() const { return status_; }

QSize RenderModuleView::frameSize() const { return frameSize_; }

QRectF RenderModuleView::framing() const { return framing_; }

void RenderModuleView::setFraming(const QRectF &framing) {
    if (framing_ == framing) {
        return;
    }
    framing_ = framing;
    emit frameChanged();
    update();
}

QSize RenderModuleView::imageSize() const {
    QSize size;
    QPointF origin;
    float fieldOfView = 0.0f;
    imageLayout(&size, &origin, &fieldOfView);
    return size;
}

QPointF RenderModuleView::imageOrigin() const {
    QSize size;
    QPointF origin;
    float fieldOfView = 0.0f;
    imageLayout(&size, &origin, &fieldOfView);
    return origin;
}

void RenderModuleView::imageLayout(QSize *size, QPointF *origin,
                                   float *fieldOfView) const {
    const QSize view = pixelSize();
    const qreal ratio = window() != nullptr ? window()->devicePixelRatio() : 1.0;
    const QRectF framed = framing_.isEmpty()
            ? QRectF(QPointF(0, 0), QSizeF(view))
            : QRectF(framing_.x() * ratio, framing_.y() * ratio,
                     framing_.width() * ratio, framing_.height() * ratio);
    const QPointF center = framed.center();
    // Symmetric around the framed part's centre, reaching every edge.
    const auto even = [](double value) {
        return std::max(2, static_cast<int>(std::ceil(value / 2.0)) * 2);
    };
    const int width = even(2.0 * std::max(center.x(), view.width() - center.x()));
    const int height = even(2.0 * std::max(center.y(), view.height() - center.y()));
    *size = QSize(width, height);
    *origin = QPointF(width / 2.0 - center.x(), height / 2.0 - center.y());
    const double halfAngle = qDegreesToRadians(static_cast<double>(fieldOfView_)) / 2.0;
    *fieldOfView = static_cast<float>(qRadiansToDegrees(
            2.0 * std::atan(std::tan(halfAngle) * height /
                            std::max(1.0, framed.height()))));
}

bool RenderModuleView::isTextureProvider() const { return true; }

QSGTextureProvider *RenderModuleView::textureProvider() const {
    // Called on the render thread, like updatePaintNode.
    ensureRenderer();
    return renderer_;
}

void RenderModuleView::ensureRenderer() const {
    if (renderer_ != nullptr || window() == nullptr) {
        return;
    }
    auto *const self = const_cast<RenderModuleView *>(this);
    renderer_ = new RenderModuleRenderer(window());
    connect(window(), &QQuickWindow::beforeRendering, renderer_,
            &RenderModuleRenderer::render, Qt::DirectConnection);
    connect(window(), &QQuickWindow::sceneGraphInvalidated, self,
            &RenderModuleView::cleanup, Qt::DirectConnection);
    // (what it says arrives later: not taken once its maps were let go meanwhile)
    connect(renderer_, &RenderModuleRenderer::uploaded, self,
            [self](quint64 round, quint64 source, const QString &identity, const QString &error, const QString &notice) {
                if (round == self->round_) self->uploadFinished(source, identity, error, notice);
            },
            Qt::QueuedConnection);
    connect(renderer_, &RenderModuleRenderer::drawn, self,
            [self](quint64 round, quint64 source) {
                if (round == self->round_) self->frameDrawn(source);
            },
            Qt::QueuedConnection);
    connect(renderer_, &RenderModuleRenderer::evicted, self,
            [self](const QString &identity) {
                self->loaded_.remove(identity);
                // (let go just as it was wanted again: loaded anew)
                if (identity == self->identity_ && !self->ready_ && self->loader_ == nullptr) {
                    self->loadingSource_ = 0;
                    self->startLoad();
                }
            },
            Qt::QueuedConnection);
    connect(renderer_, &RenderModuleRenderer::failed, self,
            [self](quint64 round, quint64 source, const QString &error) {
                if (round == self->round_) self->frameFailed(source, error);
            },
            Qt::QueuedConnection);
    connect(renderer_, &RenderModuleRenderer::imageFailed, self,
            [self](quint64 round, quint64 source, const QString &error) {
                if (round == self->round_) self->imageFailed(source, error);
            },
            Qt::QueuedConnection);
    connect(renderer_, &RenderModuleRenderer::textureReplaced, self, [self] { self->update(); },
            Qt::QueuedConnection);
}

QSGNode *RenderModuleView::updatePaintNode(QSGNode *node,
                                           UpdatePaintNodeData *) {
    // The GUI thread waits meanwhile: everything the frame needs is copied
    // here, so the module's frame and the 3D view's show the same moment.
    if (window() == nullptr || !available()) {
        delete node;
        return nullptr;
    }
    ensureRenderer();
    renderer_->setRound(round_);
    if (prepared_ != nullptr) {
        renderer_->takeModule(prepared_, preparedSource_, preparedIdentity_);
        prepared_ = nullptr;
    }
    renderer_->select(identity_, source_, keptIdentities());
    FtrmFrame frame{};
    const QVector3D *vectors[] = {&cameraPosition_, &cameraTarget_,
                                  &cameraUp_};
    float *fields[] = {frame.camera.position, frame.camera.target,
                       frame.camera.up};
    for (int i = 0; i < 3; ++i) {
        fields[i][0] = vectors[i]->x();
        fields[i][1] = vectors[i]->y();
        fields[i][2] = vectors[i]->z();
    }
    QSize imageSize;
    QPointF imageOrigin;
    float imageFieldOfView = fieldOfView_;
    imageLayout(&imageSize, &imageOrigin, &imageFieldOfView);
    frame.camera.verticalFovDegrees = imageFieldOfView;
    frame.camera.nearClip = clipNear_;
    frame.camera.farClip = clipFar_;
    frame.raceTimeMs = raceTimeMs_;
    frame.showCar = showCar_ ? 1 : 0;
    const bool drawing = active_ && loadingSource_ != 0 &&
                         width() > 0 && height() > 0;
    renderer_->setFrame(drawing, frame, imageSize, controls_,
                        controlsRevision_, showTrackWireframe_, trackWire_, trackWireIdentity_,
                        trackWireRevision_);

    QSGTexture *const texture = renderer_->texture();
    if (texture == nullptr || !ready_) {
        delete node;
        return nullptr;
    }
    auto *textureNode = static_cast<QSGSimpleTextureNode *>(node);
    if (textureNode == nullptr) {
        textureNode = new QSGSimpleTextureNode;
        textureNode->setFiltering(QSGTexture::Linear);
    }
    textureNode->setTexture(texture);
    textureNode->setRect(boundingRect());
    // The module's image reaches past the view, and its rows run bottom-up
    // (OpenGL's order, render_module_api.h).
    const QSizeF shown(pixelSize());
    textureNode->setSourceRect(QRectF(QPointF(imageOrigin.x(), imageSize.height() - imageOrigin.y() - shown.height()),
                                      shown));
    textureNode->setTextureCoordinatesTransform(QSGSimpleTextureNode::MirrorVertically);
    return textureNode;
}

void RenderModuleView::geometryChange(const QRectF &newGeometry,
                                      const QRectF &oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) {
        const QSize size = pixelSize();
        if (frameSize_ != size) {
            frameSize_ = size;
            emit readyChanged();
        }
        emit frameChanged();
        update();
    }
}

void RenderModuleView::releaseResources() {
    // The window's scene graph is going: the module's images go with it, on
    // the render thread.
    if (renderer_ != nullptr && window() != nullptr) {
        window()->scheduleRenderJob(new RendererCleanup(renderer_),
                                    QQuickWindow::BeforeSynchronizingStage);
        renderer_ = nullptr;
    }
    reloadLater();
}

void RenderModuleView::ecoModeChanged() {
    if (!EcoMode::Instance().on()) return;
    if (active_) {
        update();   // (the other tabs' maps go in the next frame)
    } else {
        letGoOfMaps();
    }
}

void RenderModuleView::letGoOfMaps() {
    letGoOfPrepared();
    if (renderer_ == nullptr || window() == nullptr || (loaded_.isEmpty() && loadingSource_ == 0)) return;
    window()->scheduleRenderJob(new RendererLetGo(renderer_), QQuickWindow::BeforeSynchronizingStage);
    diagnostics::Log("in-game view: its maps were let go (eco mode)");
    reloadLater();
}

// A map loaded but not handed to the render thread yet (only a view shown
// takes it): loaded again when wanted.
void RenderModuleView::letGoOfPrepared() {
    if (prepared_ == nullptr) return;
    LoadedRenderModule().destroy(prepared_);
    prepared_ = nullptr;
    loadingSource_ = 0;
    setLoading(false);
    setStatus({});
}

void RenderModuleView::deviceReplaced() {
    if (prepared_ != nullptr) {
        LoadedRenderModule().destroy(prepared_);
        prepared_ = nullptr;
    }
    diagnostics::Log("in-game view: loading its map again on the new device");
    emit availableChanged();
    reloadLater();
}

void RenderModuleView::cleanup() {
    // Render thread, scene graph invalidated: the context is still current.
    delete renderer_;
    renderer_ = nullptr;
    QMetaObject::invokeMethod(this, &RenderModuleView::reloadLater,
                              Qt::QueuedConnection);
}

void RenderModuleView::reloadLater() {
    // A new scene graph needs the map uploaded again (and the kept ones are
    // gone with the old one). What the renderer still says about those is old.
    ++round_;
    loaded_.clear();
    if (prepared_ == nullptr) {
        loadingSource_ = 0;
    }
    setReady(false);
    QMetaObject::invokeMethod(this, &RenderModuleView::startLoad,
                              Qt::QueuedConnection);
}

QSize RenderModuleView::pixelSize() const {
    const qreal ratio = window() != nullptr ? window()->devicePixelRatio() : 1.0;
    return QSize(std::max(1, static_cast<int>(std::lround(width() * ratio))),
                 std::max(1, static_cast<int>(std::lround(height() * ratio))));
}

void RenderModuleView::startLoad() {
    if (!available() || !active_ || packsDirectory_.isEmpty() ||
        mapPath_.isEmpty() || loadingSource_ == source_ ||
        loader_ != nullptr || ViewerClosing()) {
        // Nothing loads or waits to be shown: the last load's status goes.
        if (loading_ && loader_ == nullptr && loadingSource_ != source_) {
            setLoading(false);
            setStatus({});
        } else if (!loading_ && loader_ != nullptr && active_ && !identity_.isEmpty()) {
            // (wanted again before the load for no longer wanted one ended)
            setLoading(true);
            setStatus(tr("Loading the map…"));
        }
        return;
    }
    if (loaded_.contains(identity_)) {
        loadingSource_ = source_;
        update();
        return;
    }
    if (window() != nullptr && !DrawsOnRenderModuleDevice(window())) {
        // (Vulkan or the graphics card failed at the start: the window draws
        // on a device of its own)
        setStatus(RenderModuleVulkanProblem().isEmpty()
                          ? tr("In-game can't show its picture on this computer.")
                          : RenderModuleVulkanProblem());
        return;
    }
    const quint64 source = source_;
    loadingSource_ = source;
    loadingIdentity_ = identity_;
    setReady(false);
    setLoading(true);
    // (the first race on this graphics driver: drawn in a process of its own first)
    setStatus(KnownRaceDrawing() == RaceDrawing::Unknown ? tr("Checking In-game on this graphics card…")
                                                         : tr("Loading the map…"));
    const QByteArray packs = packsDirectory_.toUtf8();
    const QByteArray map = mapPath_.toUtf8();
    const QByteArray cache = RenderModuleCacheDirectory().toUtf8();
    loadGeneration_ = RenderModuleDeviceGeneration();
    // The slow part of a load; the render thread uploads the result.
    loader_ = QThread::create([this, packs, map, cache, source, mapWorld = mapWorld_, frames = recordedFrames_,
                               load = std::make_shared<ViewerMapLoad>()]() mutable {
        // (counted from here to the thread's end: the app's close waits for it)
        const std::shared_ptr<ViewerMapLoad> counted = std::move(load);
        const RenderModuleLibrary &library = LoadedRenderModule();
        std::array<char, 1024> error{};
        if (CheckRaceDrawing(QString::fromUtf8(packs), QString::fromUtf8(map)) == RaceDrawing::Fails) {
            QMetaObject::invokeMethod(
                    this, [this, source] {
                        loadPrepared(nullptr, RaceDrawingProblem(), source);
                        emit availableChanged();
                    },
                    Qt::QueuedConnection);
            return;
        }
        if (ViewerClosing()) {   // (the check above ended for it)
            QMetaObject::invokeMethod(this, [this, source] { loadPrepared(nullptr, {}, source); },
                                      Qt::QueuedConnection);
            return;
        }
        // (on the window's device, which the module made at the start)
        FtrmModule *module =
                library.create(packs.constData(), cache.constData(),
                               error.data(), static_cast<int>(error.size()));
        if (module != nullptr &&
            !PrepareModuleMap(library, module, map.constData(), mapWorld, frames, error.data(),
                              static_cast<int>(error.size()))) {
            library.destroy(module);
            module = nullptr;
        }
        if (module != nullptr) DrawFirstFrame(library, module);
        QString message = module != nullptr
                ? QString()
                : ErrorText(error, tr("The map could not be loaded."));
        if (const QString problem = GameFolderProblem(QString::fromUtf8(packs));
            module == nullptr && !problem.isEmpty()) {
            diagnostics::Log("in-game view: %s", qUtf8Printable(message));
            message = problem;
        }
        QMetaObject::invokeMethod(
                this, [this, module, message, source] { loadPrepared(module, message, source); },
                Qt::QueuedConnection);
    });
    loader_->setObjectName(QStringLiteral("RenderModuleLoad"));
    loader_->start();
}

void RenderModuleView::loadPrepared(FtrmModule *module, const QString &error,
                                    quint64 source) {
    loader_->wait();
    delete loader_;
    loader_ = nullptr;
    // (made on a device lost meanwhile, or failed with it: made again)
    if (source != source_ || loadGeneration_ != RenderModuleDeviceGeneration()) {
        if (module != nullptr) {
            LoadedRenderModule().destroy(module);
        }
        loadingSource_ = 0;
        startLoad();
        return;
    }
    if (module == nullptr) {
        // Tried again only when the packs or the map change.
        setLoading(false);
        setStatus(error);
        return;
    }
    if (prepared_ != nullptr) {
        LoadedRenderModule().destroy(prepared_);
    }
    prepared_ = module;
    preparedSource_ = source;
    preparedIdentity_ = loadingIdentity_;
    loadingSource_ = source;   // (cleared when the other maps were let go during this load)
    if (!active_ && EcoMode::Instance().on()) {
        // Another view was chosen meanwhile: eco mode keeps no hidden map.
        diagnostics::Log("in-game view: the map loaded is let go, the view is not shown (eco mode)");
        letGoOfPrepared();
        return;
    }
    setStatus(tr("Sending the map to the graphics card…"));
    update();
}

void RenderModuleView::uploadFinished(quint64 source, const QString &identity, const QString &error,
                                      const QString &notice) {
    if (error.isEmpty()) {
        loaded_.insert(identity);
    }
    if (source != source_) {
        return;
    }
    notice_ = notice;
    if (!error.isEmpty()) {
        setReady(false);
        setLoading(false);
        setStatus(error);
        return;
    }
    setStatus(tr("Drawing the first frame…"));
    update();
}

void RenderModuleView::frameDrawn(quint64 source) {
    if (source != source_ || ready_) {
        return;
    }
    frameSize_ = pixelSize();
    // (The module's note on how it draws stays shown.)
    setStatus(notice_);
    setLoading(false);
    setReady(true);
    // The map is in: what preparing it and the previous map used goes back.
    ReturnFreedMemoryAfterLoads();
}

void RenderModuleView::frameFailed(quint64 source, const QString &error) {
    if (source != source_) {
        return;
    }
    setReady(false);
    setLoading(false);
    loaded_.remove(identity_);
    // Once in a while the map loads again by itself (after a stall or a
    // lost GPU, a fresh load usually draws again); otherwise the error stays.
    if (!reloadedAfterFailure_.isValid() || reloadedAfterFailure_.elapsed() > 15000) {
        reloadedAfterFailure_.start();
        diagnostics::Log("in-game view: a frame failed (%s); loading the map again", qUtf8Printable(error));
        loadingSource_ = 0;
        setStatus(tr("In-game stopped drawing; loading the map again…"));
        QMetaObject::invokeMethod(this, &RenderModuleView::startLoad, Qt::QueuedConnection);
        return;
    }
    setStatus(error);
}

void RenderModuleView::imageFailed(quint64 source, const QString &error) {
    if (source != source_) return;
    setReady(false);
    setLoading(false);
    setStatus(error);
    if (!imageRetry_.isActive()) imageRetry_.start();
}

void RenderModuleView::refreshControls() {
    std::vector<FtrmControl> controls =
            viewer_ != nullptr ? RenderModuleControls(viewer_->selectedRunInputs())
                               : std::vector<FtrmControl>{};
    const bool same = controls.size() == controls_.size() &&
            std::equal(controls.begin(), controls.end(), controls_.begin(),
                       [](const FtrmControl &a, const FtrmControl &b) {
                           return a.timeMs == b.timeMs &&
                                  a.control == b.control &&
                                  a.value == b.value;
                       });
    if (same) {
        return;
    }
    controls_ = std::move(controls);
    ++controlsRevision_;
    emit frameChanged();
    update();
}

// The viewer's wire, made or another map's: to the renderer in the next sync.
void RenderModuleView::refreshTrackWire() {
    trackWire_ = viewer_ != nullptr ? viewer_->trackWire() : nullptr;
    trackWireIdentity_.clear();
    if (trackWire_ != nullptr && !trackWire_->packsDirectory.isEmpty())
        trackWireIdentity_ = trackWire_->packsDirectory + QLatin1Char('\n') +
                (trackWire_->lookKey.isEmpty() ? trackWire_->mapFile : trackWire_->lookKey);
    ++trackWireRevision_;
    if (active_) update();
}

void RenderModuleView::setFrameValue(bool changed) {
    if (!changed) {
        return;
    }
    emit frameChanged();
    if (active_) {
        update();
    }
}

void RenderModuleView::setStatus(const QString &status) {
    if (status_ != status) {
        if (loading_) {
            diagnostics::Log("in-game view: %s (%lld ms into the load)",
                             status.isEmpty() ? "ready" : qUtf8Printable(status),
                             static_cast<long long>(loadingClock_.elapsed()));
        } else {
            diagnostics::Log("in-game view: %s", status.isEmpty() ? "ready" : qUtf8Printable(status));
        }
        status_ = status;
        emit statusChanged();
    }
}

bool RenderModuleView::loading() const { return loading_; }

int RenderModuleView::loadingSeconds() const {
    return loading_ ? static_cast<int>(loadingClock_.elapsed() / 1000) : 0;
}

void RenderModuleView::setLoading(bool loading) {
    if (loading_ == loading) {
        return;
    }
    loading_ = loading;
    if (loading) {
        loadingClock_.start();
        loadingTick_.start();
    } else {
        loadingTick_.stop();
    }
    emit loadingChanged();
}

void RenderModuleView::setReady(bool ready) {
    if (ready_ != ready) {
        ready_ = ready;
        emit readyChanged();
        update();
    }
}

}  // namespace forevertas::viewer

#include "render_module_view.moc"
