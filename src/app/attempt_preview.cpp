#include "app/attempt_preview.h"

#include "app/app_settings.h"
#include "app/background_threads.h"
#include "app/cuboid_target_model.h"
#include "app/custom_volume_target_model.h"
#include "app/pose_target_model.h"
#include "app/search_controller.h"
#include "searches/search_runner.h"
#include "viewer/race_viewer_controller.h"

#include <QColor>
#include <QCoreApplication>
#include <QThread>
#include <QVector3D>

#include <vector>

namespace forevertas::app {
namespace {

constexpr char kEnabledKey[] = "search/previewAttempts";
// how long after a change the preview starts
constexpr int kDelayMs = 600;

// The best attempt green, the worst red; one without a score grey.
QColor RankColor(std::size_t rank, std::size_t scored) {
    const QColor best(0x5f, 0xd3, 0x8d), worst(0xe0, 0x6c, 0x5a);
    const double t = scored > 1u ? static_cast<double>(rank) / static_cast<double>(scored - 1u) : 0.0;
    QColor color = QColor::fromRgbF(static_cast<float>(best.redF() + (worst.redF() - best.redF()) * t),
                                    static_cast<float>(best.greenF() + (worst.greenF() - best.greenF()) * t),
                                    static_cast<float>(best.blueF() + (worst.blueF() - best.blueF()) * t));
    color.setAlphaF(0.75f);
    return color;
}

}  // namespace

AttemptPreview::AttemptPreview(QObject *parent) : QObject(parent) {
    enabled_ = AppSettings::Instance().value(QLatin1String(kEnabledKey), true).toBool();
    delay_.setSingleShot(true);
    delay_.setInterval(kDelayMs);
    connect(&delay_, &QTimer::timeout, this, &AttemptPreview::start);
}

AttemptPreview::~AttemptPreview() {
    if (cancelled_) cancelled_->store(true);
    for (const QPointer<QThread> &thread : threads_)
        if (thread) thread->wait(5000);
}

QObject *AttemptPreview::controller() const {
    return controller_.data();
}

void AttemptPreview::setController(QObject *object) {
    auto *const controller = qobject_cast<SearchController *>(object);
    if (controller == controller_) return;
    if (controller_) disconnect(controller_, nullptr, this, nullptr);
    controller_ = controller;
    if (controller_) {
        for (const auto signal : {&SearchController::modifierPassesChanged, &SearchController::evaluationTargetIdChanged,
                                  &SearchController::evaluationTargetSettingsChanged,
                                  &SearchController::conditionScriptChanged, &SearchController::searchAlgorithmIdChanged,
                                  &SearchController::searchAlgorithmSettingsChanged,
                                  &SearchController::simulationHorizonMsChanged, &SearchController::windowChainsChanged,
                                  &SearchController::baseInputScriptChanged, &SearchController::replayPathChanged,
                                  &SearchController::runningChanged})
            connect(controller_, signal, this, &AttemptPreview::schedule);
        connect(controller_->cuboidTargets(), &CuboidTargetModel::targetsChanged, this, &AttemptPreview::schedule);
        connect(controller_->customVolumeTargets(), &CustomVolumeTargetModel::targetsChanged, this,
                &AttemptPreview::schedule);
        connect(controller_->poseTargets(), &PoseTargetModel::targetsChanged, this, &AttemptPreview::schedule);
    }
    emit controllerChanged();
    schedule();
}

QObject *AttemptPreview::viewer() const {
    return viewer_.data();
}

void AttemptPreview::setViewer(QObject *object) {
    auto *const viewer = qobject_cast<viewer::RaceViewerController *>(object);
    if (viewer == viewer_) return;
    if (viewer_) {
        viewer_->setAttemptLines({}, {});
        disconnect(viewer_, nullptr, this, nullptr);
    }
    viewer_ = viewer;
    // the map loaded: the attempts on it
    if (viewer_) connect(viewer_, &viewer::RaceViewerController::stateChanged, this, &AttemptPreview::schedule);
    emit controllerChanged();
    schedule();
}

void AttemptPreview::setEnabled(bool enabled) {
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    AppSettings::Instance().setValue(QLatin1String(kEnabledKey), enabled);
    emit enabledChanged();
    schedule();
}

void AttemptPreview::requestShutdown() {
    shuttingDown_ = true;
    delay_.stop();
    if (cancelled_) cancelled_->store(true);
}

void AttemptPreview::schedule() {
    if (shuttingDown_) return;
    // the one being worked out is out of date
    if (cancelled_) cancelled_->store(true);
    delay_.start();
}

void AttemptPreview::clear(const QString &problem) {
    if (cancelled_) cancelled_->store(true);
    ++generation_;
    working_ = false;
    baseText_.clear();
    bestText_.clear();
    attempts_ = scoredAttempts_ = 0;
    problem_ = problem;
    if (viewer_) viewer_->setAttemptLines({}, {});
    emit resultChanged();
}

void AttemptPreview::start() {
    // (not while the tab searches: the search has the CPU)
    if (!enabled_ || !controller_ || !viewer_ || controller_->running() || !viewer_->loaded()) {
        clear({});
        return;
    }
    std::optional<SearchRequest> request = controller_->previewRequest();
    if (!request) {
        clear(controller_->validationMessage());
        return;
    }
    if (cancelled_) cancelled_->store(true);
    const auto cancelled = std::make_shared<std::atomic_bool>(false);
    cancelled_ = cancelled;
    const std::uint64_t generation = ++generation_;
    working_ = true;
    emit resultChanged();
    QPointer<AttemptPreview> self(this);
    QThread *const thread = NewBackgroundThread("previewing attempts",
                                                 [self, request = std::move(*request), cancelled, generation] {
        auto preview = std::make_shared<AttemptsPreview>();
        QString error;
        try {
            SearchRunControl control;
            control.cancellationRequested = [cancelled] { return cancelled->load(std::memory_order_relaxed); };
            *preview = PreviewAttempts(request, kAttempts, &control);
        } catch (const SearchCancelled &) {
            return;
        } catch (const std::exception &exception) {
            error = QString::fromUtf8(exception.what());
        }
        // on the window's thread, if it is still wanted
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, preview, error, generation] {
            if (!self || generation != self->generation_) return;
            self->working_ = false;
            self->problem_ = error;
            self->baseText_ = !error.isEmpty() ? QString()
                    : preview->base.sample ? QString::fromStdString(preview->base.sample->description)
                                           : tr("no score");
            std::vector<std::vector<QVector3D>> lines;
            std::vector<QColor> colors;
            std::size_t scored = 0u;
            for (const PreviewedRun &attempt : preview->attempts) scored += attempt.sample ? 1u : 0u;
            for (std::size_t index = 0u; index < preview->attempts.size(); ++index) {
                const PreviewedRun &attempt = preview->attempts[index];
                std::vector<QVector3D> points;
                points.reserve(attempt.positions.size());
                for (const auto &position : attempt.positions) points.emplace_back(position[0], position[1], position[2]);
                lines.push_back(std::move(points));
                QColor grey(0x8a, 0x8f, 0x98);
                grey.setAlphaF(0.4f);
                colors.push_back(attempt.sample ? RankColor(index, scored) : grey);
            }
            self->attempts_ = static_cast<int>(preview->attempts.size());
            self->scoredAttempts_ = static_cast<int>(scored);
            self->bestText_ = scored > 0u ? QString::fromStdString(preview->attempts.front().sample->description)
                                          : QString();
            if (self->viewer_) self->viewer_->setAttemptLines(lines, colors);
            emit self->resultChanged();
        }, Qt::QueuedConnection);
    });
    thread->setStackSize(static_cast<uint>(kSearchThreadStackBytes));
    threads_.removeAll(nullptr);
    threads_.append(thread);
    thread->start();
}

}  // namespace forevertas::app
