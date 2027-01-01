#include "viewer/module_run_preview.h"

#include "diagnostics/diagnostics_log.h"
#include "viewer/eco_mode.h"
#include "viewer/race_drawing_check.h"
#include "viewer/race_viewer_controller.h"
#include "mutations/input_event_utils.h"
#include "viewer/render_module_library.h"
#include "viewer/viewer_shutdown.h"

#include <QMetaObject>
#include <QPointer>
#include <QQuickWindow>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QThread>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <mutex>

namespace forevertas::viewer {
namespace {

// The run plays at its own pace, a frame every 40 ms at most.
constexpr int kFrameIntervalMs = 40;
// After the last input: the time the run goes on (one loop).
constexpr double kAfterLastInputMs = 2000.0;
constexpr double kShortestLoopMs = 3000.0;
constexpr double kLongestLoopMs = 120000.0;

// One module for every preview, on a thread of its own: the map of the last
// one drawn stays loaded for the next.
class PreviewDrawer : public QObject {
public:
    // Both entry points that obtain the drawer run on the GUI thread.
    // Releasing an unused preview must not start a worker just to do nothing.
    static PreviewDrawer *Get(bool create) {
        static PreviewDrawer *drawer = nullptr;
        if (!drawer && create) {
            auto *thread = new QThread();
            thread->setObjectName(QStringLiteral("ModuleRunPreview"));
            drawer = new PreviewDrawer();
            drawer->moveToThread(thread);
            thread->start();
        }
        return drawer;
    }

    struct Request {
        QPointer<ModuleRunPreview> item;
        quint64 serial = 0;
        QString packs;
        QString map;
        // the map's look (loadedLookKey): the file may be saved again with another
        QString look;
        int mapWorld = FTRM_WORLD_GAME;
        RecordedFrames recordedFrames;
        std::vector<FtrmControl> controls;
        quint64 controlsRevision = 0;
        QSize size;
        FtrmFrame frame{};
    };

    // From the GUI thread: drawn in turn on the drawing thread.
    void draw(Request request) {
        QMetaObject::invokeMethod(this, [this, request = std::move(request)]() mutable { run(std::move(request)); },
                                  Qt::QueuedConnection);
    }

    // From the GUI thread: the loaded map let go, in turn.
    void releaseLater() {
        QMetaObject::invokeMethod(this, [this] { release(); }, Qt::QueuedConnection);
    }

private:
    void run(Request request) {
        if (request.item.isNull()) return;
        const RenderModuleLibrary &library = LoadedRenderModule();
        std::array<char, 1024> error{};
        const auto fail = [&](const QString &message) {
            QMetaObject::invokeMethod(request.item.data(), [item = request.item, serial = request.serial, message] {
                if (item) item->frameFailed(serial, message);
            }, Qt::QueuedConnection);
        };
        // (made on a device lost since: made again on the new one)
        if (module_ != nullptr && generation_ != RenderModuleDeviceGeneration()) release();
        // A request queued before device loss must not create another
        // standalone renderer after the window has fallen back.
        if (!RenderModuleVulkanReady()) {
            release();
            fail(QObject::tr("The In-game renderer is unavailable."));
            return;
        }
        if (module_ == nullptr || packs_ != request.packs || map_ != request.map ||
            look_ != request.look) {
            QMetaObject::invokeMethod(request.item.data(), [item = request.item, serial = request.serial] {
                if (item) item->loading(serial);
            }, Qt::QueuedConnection);
            release();
            if (ViewerClosing()) return;
            const ViewerMapLoad counted;
            // (the first race on this graphics driver: drawn in a process of its own first)
            if (CheckRaceDrawing(request.packs, request.map) == RaceDrawing::Fails) {
                fail(QObject::tr("This graphics driver can't draw the run. Update it."));
                return;
            }
            if (ViewerClosing()) return;   // (the check above ended for it)
            module_ = library.create(request.packs.toUtf8().constData(),
                                     RenderModuleCacheDirectory().toUtf8().constData(), error.data(),
                                     static_cast<int>(error.size()));
            if (module_ == nullptr || !PrepareModuleMap(library, module_, request.map.toUtf8().constData(),
                                                        request.mapWorld, request.recordedFrames, error.data(),
                                                        static_cast<int>(error.size())) ||
                !library.upload(module_, error.data(), static_cast<int>(error.size()))) {
                diagnostics::Log("run preview: the map could not be loaded: %s", error.data());
                release();
                fail(QObject::tr("The map could not be loaded."));
                return;
            }
            packs_ = request.packs;
            map_ = request.map;
            look_ = request.look;
            generation_ = RenderModuleDeviceGeneration();
            diagnostics::Log("run preview: map loaded for the cards (%s)", qUtf8Printable(map_));
            controlsRevision_ = ~quint64(0);
            controlsOwner_ = nullptr;
        }
        if (controlsOwner_ != request.item.data() || controlsRevision_ != request.controlsRevision) {
            library.setControls(module_, request.controls.data(), static_cast<int>(request.controls.size()));
            controlsOwner_ = request.item.data();
            controlsRevision_ = request.controlsRevision;
        }
        // (Opaque: the module's frames leave alpha as it comes.)
        QImage image(request.size, QImage::Format_RGBX8888);
        int drawn = library.drawPixels(module_, &request.frame, image.width(), image.height(), image.bits(),
                                       static_cast<int>(image.bytesPerLine()), error.data(),
                                       static_cast<int>(error.size()));
        if (drawn == FTRM_DRAW_FRAMES_REPLACED) {
            drawn = library.drawPixels(module_, &request.frame, image.width(), image.height(), image.bits(),
                                       static_cast<int>(image.bytesPerLine()), error.data(),
                                       static_cast<int>(error.size()));
        }
        if (drawn != 1) {
            diagnostics::Log("run preview: a frame failed: %s", error.data());
            fail(QObject::tr("The run could not be drawn."));
            return;
        }
        FtrmCarState car{};
        QVector3D position;
        if (library.carState != nullptr && library.carState(module_, &car)) {
            position = QVector3D(car.position[0], car.position[1], car.position[2]);
        }
        const double raceTimeMs = request.frame.raceTimeMs;
        QMetaObject::invokeMethod(request.item.data(), [item = request.item, serial = request.serial,
                                                        image = std::move(image), position, raceTimeMs] {
            if (item) item->frameDrawn(serial, image, position, raceTimeMs);
        }, Qt::QueuedConnection);
    }

    void release() {
        if (module_ == nullptr) return;
        const RenderModuleLibrary &library = LoadedRenderModule();
        library.release(module_);
        library.destroy(module_);
        module_ = nullptr;
        packs_.clear();
        map_.clear();
        look_.clear();
        diagnostics::Log("run preview: map let go");
    }

    FtrmModule *module_ = nullptr;
    QString packs_, map_, look_;
    // RenderModuleDeviceGeneration when module_ was made
    int generation_ = 0;
    // The controls sent: whose and which.
    const void *controlsOwner_ = nullptr;
    quint64 controlsRevision_ = ~quint64(0);
};

}  // namespace

ModuleRunPreview::ModuleRunPreview(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    timer_.setInterval(kFrameIntervalMs);
    connect(&timer_, &QTimer::timeout, this, &ModuleRunPreview::tick);
    const auto deviceChanged = [this] { resetSource(); emit availableChanged(); };
    connect(&RenderModuleDeviceEvents::Instance(), &RenderModuleDeviceEvents::replaced, this, deviceChanged);
    connect(&EcoMode::Instance(), &EcoMode::changed, this, deviceChanged);
}

ModuleRunPreview::~ModuleRunPreview() = default;

bool ModuleRunPreview::available() {
    const RenderModuleLibrary &library = LoadedRenderModule();
    return library.loaded && RenderModuleVulkanReady() && library.drawPixels != nullptr &&
            KnownRaceDrawing() != RaceDrawing::Fails &&
            !EcoMode::Instance().on();
}

void ModuleRunPreview::ReleaseMap() {
    if (auto *drawer = PreviewDrawer::Get(false)) drawer->releaseLater();
}

QObject *ModuleRunPreview::viewer() const { return viewer_; }

void ModuleRunPreview::setViewer(QObject *viewer) {
    auto *const controller = qobject_cast<RaceViewerController *>(viewer);
    if (controller == viewer_) return;
    if (viewer_) disconnect(viewer_, nullptr, this, nullptr);
    viewer_ = controller;
    sourcePath_ = controller ? controller->loadedReplayPath() : QString();
    sourceMap_ = controller ? controller->loadedLookKey() : QString();
    sourceLoaded_ = controller && controller->loaded();
    sourceLoading_ = controller && controller->loading();
    if (controller) {
        connect(controller, &RaceViewerController::stateChanged, this, [this] {
            if (!viewer_) return;
            const auto path = viewer_->loadedReplayPath();
            const auto map = viewer_->loadedLookKey();
            const bool loaded = viewer_->loaded(), loading = viewer_->loading();
            if (sourcePath_ == path && sourceMap_ == map && sourceLoaded_ == loaded && sourceLoading_ == loading) return;
            sourcePath_ = path; sourceMap_ = map; sourceLoaded_ = loaded; sourceLoading_ = loading;
            resetSource();
        });
        connect(controller, &QObject::destroyed, this, [this] {
            viewer_ = nullptr;
            resetSource();
            emit sourceChanged();
        });
    }
    resetSource();
    emit sourceChanged();
}

void ModuleRunPreview::setInputs(const QString &inputs) {
    if (inputs == inputs_) return;
    inputs_ = inputs;
    resetSource();
    emit sourceChanged();
}

void ModuleRunPreview::setRunning(bool running) {
    if (running == running_) return;
    running_ = running;
    if (running_ && !failed_) {
        // From its start each time it shows.
        raceTimeMs_ = startMs_;
        clock_.start();
        timer_.start();
        tick();
    } else {
        timer_.stop();
    }
    emit runningChanged();
}

void ModuleRunPreview::setStartMs(double startMs) {
    startMs = std::max(0.0, startMs);
    if (startMs == startMs_) return;
    startMs_ = startMs;
    // the loop's length again, from the new start
    resetSource();
    emit sourceChanged();
}

void ModuleRunPreview::retry() {
    if (failed_) resetSource();
}

void ModuleRunPreview::resetSource() {
    ++request_; // queued replies still belong to the previous run/device
    inFlight_ = false;
    controlsRevision_ = 0;
    image_ = {};
    imageChanged_ = true;
    setReady(false);
    setStatus({});
    if (failed_) { failed_ = false; emit failureChanged(); }
    if (running_) { raceTimeMs_ = startMs_; clock_.start(); timer_.start(); }
    update();
}

void ModuleRunPreview::tick() {
    if (!running_ || failed_ || !viewer_ || viewer_->loading() || !viewer_->loaded() || !available()) return;
    // The run's controls, again when its inputs or map changed.
    if (controlsRevision_ == 0) {
        static quint64 revisions = 0;
        const std::vector<SandboxInputEvent> events = viewer_->scriptInputEvents(inputs_);
        controls_ = RenderModuleControls(events);
        double last = 0.0;
        for (const SandboxInputEvent &event : events) last = std::max(last, static_cast<double>(event.timeMs));
        loopMs_ = std::max(std::clamp(last + kAfterLastInputMs, kShortestLoopMs, kLongestLoopMs),
                           startMs_ + kShortestLoopMs);
        controlsRevision_ = ++revisions;
        raceTimeMs_ = startMs_;
    }
    const double elapsed = static_cast<double>(clock_.restart());
    raceTimeMs_ += elapsed;
    if (raceTimeMs_ > loopMs_) raceTimeMs_ = startMs_;
    requestFrame();
}

void ModuleRunPreview::requestFrame() {
    // One frame at a time: the next waits for this one.
    if (inFlight_ || width() < 8 || height() < 8 || window() == nullptr) return;
    PreviewDrawer::Request request;
    request.item = this;
    request.serial = ++request_;
    request.packs = viewer_->loadedPacksDirectory();
    request.map = viewer_->mapFile();
    request.look = viewer_->loadedLookKey();
    request.mapWorld = viewer_->mapWorld();
    request.recordedFrames = viewer_->recordedFrames();
    request.controls = controls_;
    request.controlsRevision = controlsRevision_;
    const qreal ratio = window()->effectiveDevicePixelRatio();
    request.size = QSize(static_cast<int>(std::lround(width() * ratio)), static_cast<int>(std::lround(height() * ratio)));
    // TMUF's race camera, following the car as in the game.
    FtrmFrame &frame = request.frame;
    frame.gameCamera = 1;
    frame.camera.verticalFovDegrees = 70.0f;
    frame.camera.nearClip = 0.2f;
    frame.camera.farClip = 50000.0f;
    frame.raceTimeMs = raceTimeMs_;
    frame.showCar = 1;
    inFlight_ = true;
    PreviewDrawer::Get(true)->draw(std::move(request));
}

void ModuleRunPreview::frameDrawn(quint64 request, const QImage &image, const QVector3D &car, double raceTimeMs) {
    if (request != request_) return;
    inFlight_ = false;
    if (!ready_) {
        diagnostics::Log("run preview: first frame, %dx%d, car (%.1f, %.1f, %.1f) at %.0f ms", image.width(),
                         image.height(), car.x(), car.y(), car.z(), raceTimeMs);
    }
    image_ = image;
    imageChanged_ = true;
    setReady(true);
    setStatus(QString());
    update();
}

void ModuleRunPreview::frameFailed(quint64 request, const QString &error) {
    if (request != request_) return;
    ++request_; // ignore any queued progress or frame from the failed source
    inFlight_ = false;
    timer_.stop();
    image_ = {};
    imageChanged_ = true;
    setReady(false);
    failed_ = true;
    setStatus(error);
    emit failureChanged();
    update();
}

void ModuleRunPreview::loading(quint64 request) {
    if (request != request_) return;
    setStatus(tr("Loading the In-game view…"));
}

QSGNode *ModuleRunPreview::updatePaintNode(QSGNode *node, UpdatePaintNodeData *) {
    auto *textureNode = static_cast<QSGSimpleTextureNode *>(node);
    if (image_.isNull() || window() == nullptr) {
        delete textureNode;
        return nullptr;
    }
    if (textureNode == nullptr) {
        textureNode = new QSGSimpleTextureNode();
        textureNode->setOwnsTexture(true);
        textureNode->setFiltering(QSGTexture::Linear);
    }
    if (imageChanged_ || textureNode->texture() == nullptr) {
        textureNode->setTexture(window()->createTextureFromImage(image_));
        imageChanged_ = false;
    }
    textureNode->setRect(boundingRect());
    return textureNode;
}

void ModuleRunPreview::setReady(bool ready) {
    if (ready == ready_) return;
    ready_ = ready;
    emit readyChanged();
}

void ModuleRunPreview::setStatus(const QString &status) {
    if (status == status_) return;
    status_ = status;
    emit statusChanged();
}

}  // namespace forevertas::viewer
