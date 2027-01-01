#include "viewer/race_viewer_controller.h"
#include "app/background_threads.h"
#include <forevervalidator/experimental/body_angular_velocity.h>
#include "viewer/scenario_epoch.h"
#include "viewer/viewer_shared.h"
#include "viewer/go_to.h"

#include "app/app_settings.h"
#include "app/map_triggers.h"
#include "app/setup_store.h"
#include "app/replay_event_reference.h"
#include "app/local_checkpoint_comparison.h"
#include "diagnostics/diagnostics_log.h"

#include "evaluators/distance_target_evaluator.h"
#include "evaluators/trigger_entry_events.h"

#include "app/replay_verdict.h"
#include "app/search_completion.h"
#include "app/search_diagnostic.h"
#include "conditions/anti_trigger_rules.h"
#include "conditions/condition_program.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "replay_file_io.h"
#include "searches/loaded_maps.h"
#include "searches/search_runner.h"
#include "time_format.h"
#include "viewer/map_identity.h"
#include "viewer/return_freed_memory.h"
#include "viewer/render_module_api.h"

#include <forevervalidator/camera.h>
#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/native.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMetaObject>
#include <QPointer>
#include <QMatrix4x4>
#include <QJsonDocument>
#include <QQmlEngine>
#include <QColor>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>
#include <QVariantMap>
#include <QtEndian>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <string_view>
#include <tuple>
#include <utility>

namespace forevertas::viewer {

namespace {

RecordedFrames ToRecordedFrames(
        const forevervalidator::experimental::PhysicsSandboxRecordedFrames &source) {
    using namespace forevervalidator::experimental;
    RecordedFrames frames;
    frames.clockKnown = source.clockAtStartMs.has_value();
    frames.clockAtStartMs = source.clockAtStartMs.value_or(0u);
    for (const std::uint8_t delay : source.clipStartDelays) {
        frames.clipStartDelays.append(static_cast<char>(delay));
    }
    frames.ticksWithoutFrame = QList<int>(source.ticksWithoutFrame.begin(), source.ticksWithoutFrame.end());
    frames.ticksWithMoreFrames = QList<int>(source.ticksWithMoreFrames.begin(), source.ticksWithMoreFrames.end());
    frames.bodyAsOnGround = source.bodyAsOnGround;
    frames.scriptDraws = QList<quint16>(source.scriptDraws.begin(), source.scriptDraws.end());
    frames.scriptStart = QList<quint32>(source.scriptStart.begin(), source.scriptStart.end());
    frames.startLine = source.startLine;
    frames.countdownMs = source.countdownMs;
    for (const PhysicsSandboxInputEvent &event : source.countdownInputs) {
        frames.countdownKeys << event.timeMs
                             << (event.action == PhysicsSandboxInputAction::Horn              ? 0
                                 : event.action == PhysicsSandboxInputAction::TMUnlimiterKey1 ? 1
                                                                                              : 2)
                             << (event.value.switchState != PhysicsSandboxSwitchState::Released ? 1 : 0);
    }
    return frames;
}

int ModuleMapWorld(forevervalidator::MapWorld world) {
    switch (world) {
    case forevervalidator::MapWorld::Game: return FTRM_WORLD_GAME;
    case forevervalidator::MapWorld::TMUnlimiter: return FTRM_WORLD_TMUNLIMITER;
    case forevervalidator::MapWorld::TMUnlimiter1302: return FTRM_WORLD_TMUNLIMITER_1302;
    case forevervalidator::MapWorld::TMUnlimiter13: return FTRM_WORLD_TMUNLIMITER_13;
    case forevervalidator::MapWorld::TMUnlimiter20: return FTRM_WORLD_TMUNLIMITER_20;
    case forevervalidator::MapWorld::GameInMapSize: return FTRM_WORLD_MAP_SIZE;
    }
    return FTRM_WORLD_GAME;
}

const QString &DefaultTelemetryScript() {
    static const QString script = QStringLiteral(
            "Camera pos: X {camera.x:2}   Y {camera.y:2}   Z {camera.z:2}\n"
            "{target.readout}\n{conditions.acceptance}");
    return script;
}

const QString &LegacyTelemetryScript() {
    static const QString script = QStringLiteral(
            "Camera pos: X {camera.x:2}   Y {camera.y:2}   Z {camera.z:2}");
    return script;
}

RaceViewerFrame SampleTelemetryFrame(
        const std::vector<RaceViewerFrame> &frames,
        qint64 timeMs) {
    if (frames.empty()) {
        return {};
    }
    const auto upper = std::lower_bound(
            frames.begin(), frames.end(), timeMs,
            [](const RaceViewerFrame &frame, qint64 time) {
                return frame.timeMs < time;
            });
    if (upper == frames.begin()) {
        return *upper;
    }
    if (upper == frames.end()) {
        return frames.back();
    }
    if (upper->timeMs == timeMs) {
        return *upper;
    }
    const RaceViewerFrame &after = *upper;
    const RaceViewerFrame &before = *(upper - 1);
    const qint64 interval = after.timeMs - before.timeMs;
    const float blend = interval > 0
            ? static_cast<float>(timeMs - before.timeMs) /
                    static_cast<float>(interval)
            : 0.0f;
    RaceViewerFrame result = before;
    result.timeMs = timeMs;
    result.position = before.position * (1.0f - blend) +
            after.position * blend;
    result.linearSpeed = before.linearSpeed * (1.0f - blend) +
            after.linearSpeed * blend;
    result.signedSpeed = before.signedSpeed * (1.0f - blend) +
            after.signedSpeed * blend;
    result.accelerate = before.accelerate * (1.0f - blend) +
            after.accelerate * blend;
    result.brake = before.brake * (1.0f - blend) + after.brake * blend;
    result.steering = before.steering * (1.0f - blend) +
            after.steering * blend;
    return result;
}

QString FormatTelemetryNumber(double value, int precision) {
    if (!std::isfinite(value)) {
        return QString::number(value);
    }
    const double threshold = 0.5 * std::pow(10.0, -precision);
    if (std::abs(value) < threshold) {
        value = 0.0;
    }
    return QString::number(value, 'f', precision);
}

struct TelemetryRenderResult {
    QString text;
    QString error;
};

// The telemetry's own names' values (ConditionSymbol::telemetryOnly), from
// the camera and the overlay's context: the numbers for the language, the
// texts as they are shown.
struct TelemetryNames {
    forevertas::ConditionVariables numbers;
    QVariantMap texts;
};

TelemetryNames TelemetryNamesOf(const QVector3D &cameraPosition, const QString &runName,
                                const QVariantMap &context) {
    TelemetryNames names;
    names.numbers["camera.position"] = {cameraPosition.x(), cameraPosition.y(), cameraPosition.z(), true};
    names.numbers["camera.x"] = {cameraPosition.x()};
    names.numbers["camera.y"] = {cameraPosition.y()};
    names.numbers["camera.z"] = {cameraPosition.z()};
    for (const char *name : {"target.score", "target.deadline"}) {
        const QVariant value = context.value(QString::fromLatin1(name));
        if (value.isValid()) names.numbers[name] = {value.toDouble()};
    }
    names.texts.insert(QStringLiteral("run.name"), runName);
    for (const char *name : {"target.name", "target.summary", "target.now", "target.readout", "conditions.acceptance"}) {
        const QString key = QString::fromLatin1(name);
        names.texts.insert(key, context.value(key));
    }
    return names;
}

// The telemetry: text with values in braces, each an expression of the
// conditions' language (docs/CONDITIONS.md) on the shown run at this time,
// with an optional ":N" for N decimals (2 by default): "{kmh(car.speed):1}".
// A text name (run.name, target.readout...) is written alone in its braces.
// "{{" and "}}" write braces.
TelemetryRenderResult RenderTelemetryTemplate(
        const QString &script,
        const QVector3D &cameraPosition,
        const RaceViewerFrame &previous,
        const RaceViewerFrame &frame,
        const QString &runName,
        const QVariantMap &context = {},
        bool richText = false,
        const ConditionTriggers &triggers = {},
        const std::shared_ptr<const CarTriggerDistances> &carTriggerDistances = {}) {
    TelemetryRenderResult result;
    const TelemetryNames names = TelemetryNamesOf(cameraPosition, runName, context);
    const forevervalidator::experimental::PhysicsSandboxStateView previousState = ConditionStateOf(previous);
    const forevervalidator::experimental::PhysicsSandboxStateView currentState = ConditionStateOf(frame);
    const auto escape = [&](QString text) {
        return richText ? text.toHtmlEscaped() : text;
    };
    for (qsizetype index = 0; index < script.size();) {
        if (script.at(index) == QLatin1Char('{') &&
            index + 1 < script.size() &&
            script.at(index + 1) == QLatin1Char('{')) {
            result.text += QLatin1Char('{');
            index += 2;
            continue;
        }
        if (script.at(index) == QLatin1Char('}') &&
            index + 1 < script.size() &&
            script.at(index + 1) == QLatin1Char('}')) {
            result.text += QLatin1Char('}');
            index += 2;
            continue;
        }
        if (script.at(index) != QLatin1Char('{')) {
            if (script.at(index) == QLatin1Char('}')) {
                result.error = QStringLiteral(
                        "Unexpected '}' at character %1").arg(index + 1);
                return result;
            }
            result.text += escape(QString(script.at(index++)));
            continue;
        }
        const qsizetype close = script.indexOf(
                QLatin1Char('}'), index + 1);
        if (close < 0) {
            result.error = QStringLiteral(
                    "Unclosed '{' at character %1").arg(index + 1);
            return result;
        }
        const QString token = script.mid(index + 1, close - index - 1);
        index = close + 1;
        const qsizetype colon = token.lastIndexOf(QLatin1Char(':'));
        const QString source = (colon < 0 ? token : token.left(colon)).trimmed();
        const QString precisionText = colon < 0 ? QString{} : token.mid(colon + 1).trimmed();
        if (source.isEmpty() || (colon >= 0 &&
            (precisionText.size() != 1 || precisionText.at(0) < QLatin1Char('0') ||
             precisionText.at(0) > QLatin1Char('6')))) {
            result.error = QStringLiteral("{%1}: write a value, then :0 to :6 for its decimals").arg(token);
            return result;
        }
        const QString textName = source.toLower();
        if (names.texts.contains(textName)) {
            if (!precisionText.isEmpty()) {
                result.error = QStringLiteral("{%1} is text: it takes no decimals").arg(source);
                return result;
            }
            const QVariant value = names.texts.value(textName);
            if (value.typeId() == QMetaType::QVariantMap || value.typeId() == QMetaType::QVariantList) {
                // text with its colour, or pieces each with its own (conditions.acceptance)
                const QVariantList pieces = value.typeId() == QMetaType::QVariantList ? value.toList()
                                                                                      : QVariantList{value};
                for (const QVariant &piece : pieces) {
                    const QVariantMap colored = piece.toMap();
                    QString text = escape(colored.value(QStringLiteral("text")).toString());
                    const QColor color = colored.value(QStringLiteral("color")).value<QColor>();
                    if (richText && color.isValid() && !text.isEmpty())
                        text = QStringLiteral("<span style=\"color:%1\">%2</span>").arg(color.name(QColor::HexRgb), text);
                    result.text += text;
                }
            } else {
                result.text += escape(value.toString());
            }
            continue;
        }
        auto compiled = forevertas::CompileTelemetryExpression(source.toStdString(), names.numbers, triggers);
        if (!compiled.program) {
            result.error = QStringLiteral("{%1}: %2").arg(source, QString::fromStdString(
                    compiled.error.value_or("cannot be read")));
            return result;
        }
        if (UsesCarTriggerDistance(compiled.program->instructions))
            compiled.program->BindCarTriggerDistances(carTriggerDistances, false);
        const std::optional<double> value = compiled.program->Evaluate(
                previousState, currentState,
                forevertas::ConditionExecutionContext{});
        result.text += value ? FormatTelemetryNumber(*value, precisionText.isEmpty() ? 2 : precisionText.toInt())
                             : QStringLiteral("--");
    }
    while (result.text.endsWith(QLatin1Char('\n')))
        result.text.chop(1);
    if (richText)
        result.text.replace(QLatin1Char('\n'), QStringLiteral("<br/>"));
    return result;
}

}  // namespace

class ManualDriveRuntime {
public:
    struct Snapshot {
        Snapshot(std::int64_t time,
                 std::size_t frames,
                 forevervalidator::experimental::PhysicsSandboxState value)
            : timeMs(time), frameCount(frames), state(std::move(value)) {}
        std::int64_t timeMs;
        std::size_t frameCount;
        forevervalidator::experimental::PhysicsSandboxState state;
    };

    ManualDriveRuntime(
            forevervalidator::experimental::PhysicsSandbox sandboxValue,
            forevervalidator::experimental::PhysicsSandboxState initialValue,
            std::vector<
                    forevervalidator::experimental::PhysicsSandboxInputEvent>
                    fixedValue,
            forevervalidator::experimental::PhysicsSandboxStateView stateValue,
            std::uint32_t horizonMs)
        : sandbox(std::move(sandboxValue)),
          initialState(std::move(initialValue)),
          fixedInputs(std::move(fixedValue)),
          state(stateValue),
          simulationHorizonMs(horizonMs) {}

    forevervalidator::experimental::PhysicsSandbox sandbox;
    forevervalidator::experimental::PhysicsSandboxState initialState;
    std::vector<
            forevervalidator::experimental::PhysicsSandboxInputEvent>
            fixedInputs;
    std::vector<
            forevervalidator::experimental::PhysicsSandboxInputEvent>
            driverInputs;
    forevervalidator::experimental::PhysicsSandboxStateView state{};
    std::vector<
            forevervalidator::experimental::PhysicsSandboxInputEvent>
            simulatedInputs;
    std::vector<RaceViewerFrame> simulatedFrames;
    std::vector<Snapshot> snapshots;
    std::uint32_t simulationHorizonMs = 0u;
};

class RaceCameraResources {
public:
    forevervalidator::VehicleModel vehicleModel =
            forevervalidator::VehicleModel::Unknown;
    forevervalidator::camera::RaceCameraEnvironment vehicleEnvironment;
    std::optional<forevervalidator::camera::RaceCameraEnvironment>
            sharedFarEnvironment;
    QVector3D hoodLocalPosition{0.0f, 1.1f, 0.75f};
    // A copy of the map's sandbox, for the game's collision casts of the
    // race cameras (the close camera keeps above the ground with them).
    std::shared_ptr<const forevervalidator::experimental::PhysicsSandbox>
            collision;
};

class RaceCameraRuntime {
public:
    explicit RaceCameraRuntime(
            std::shared_ptr<const RaceCameraResources> resources)
        : resources_(std::move(resources)) {}

    bool Evaluate(const RaceViewerRun &run,
                  int preset,
                  double timeMs,
                  QVector3D *position,
                  QQuaternion *rotation,
                  QVector3D *target,
                  double *fieldOfView,
                  bool *internal) {
        if (resources_ == nullptr || run.frames.empty() ||
            position == nullptr || rotation == nullptr ||
            target == nullptr || fieldOfView == nullptr ||
            internal == nullptr) {
            return false;
        }
        const double clampedTime = std::clamp<double>(
                timeMs, static_cast<double>(run.frames.front().timeMs),
                static_cast<double>(run.frames.back().timeMs));
        if (preset == 3 && !SelectSession(preset)) {
            const RaceViewerFrame sampled = SampleFrame(
                    run.frames, static_cast<qint64>(std::llround(clampedTime)));
            // RaceViewerFrame::rotation is already the Qt local-to-world
            // rotation used by the rendered car. A Qt camera looks down its
            // local -Z axis while the car faces local +Z, so the only required
            // adjustment is the fixed 180-degree camera-axis rotation.
            const QQuaternion vehicleRotation = sampled.rotation.normalized();
            *position = sampled.position +
                    vehicleRotation.rotatedVector(
                            resources_->hoodLocalPosition);
            *rotation = vehicleRotation *
                    QQuaternion::fromAxisAndAngle(0.0f, 1.0f, 0.0f, 180.0f);
            *target = *position +
                    rotation->rotatedVector(QVector3D(0.0f, 0.0f, -10.0f));
            *fieldOfView = 75.0;
            *internal = true;
            session_.reset();
            runId_ = run.id;
            preset_ = preset;
            lastTimeMs_ = std::numeric_limits<qint64>::min();
            nextFrameIndex_ = 0u;
            return true;
        }

        // The camera runs tick by tick, as the game's does; a time between
        // two ticks shows it blended between them.
        const qint64 upper = std::min<qint64>(
                static_cast<qint64>(std::ceil(clampedTime / kCountdownTickMs)) *
                        kCountdownTickMs,
                run.frames.back().timeMs);
        // (the run's frames replaced, not only extended, under the same id: a
        // new base, an undo; the camera's place came from the old ones)
        const bool sameTrack = nextFrameIndex_ == 0u ||
                (nextFrameIndex_ <= run.frames.size() &&
                 run.frames[nextFrameIndex_ - 1u].timeMs == lastTimeMs_ &&
                 run.frames[nextFrameIndex_ - 1u].position == lastFramePosition_);
        if (preset != preset_ || run.id != runId_ ||
            !session_ || upper < lastTimeMs_ || !sameTrack) {
            if (!Reset(run, preset)) {
                return false;
            }
        }
        *internal = internal_;
        while (nextFrameIndex_ < run.frames.size() &&
               run.frames[nextFrameIndex_].timeMs <= upper) {
            EvaluateFrame(run.frames, run.frames[nextFrameIndex_]);
            ++nextFrameIndex_;
        }
        if (!outputValid_) {
            return false;
        }
        const double behind = static_cast<double>(lastTimeMs_) - clampedTime;
        if (behind > 0.0 && previousValid_ &&
            previousTimeMs_ == lastTimeMs_ - kCountdownTickMs) {
            WriteOutput(Blend(previous_, output_,
                              1.0 - behind / kCountdownTickMs),
                        position, rotation, target, fieldOfView);
        } else {
            WriteOutput(output_, position, rotation, target, fieldOfView);
        }
        return true;
    }

    // Whether camera `preset` can run for this car at all (3 falls back
    // to a hood view).
    bool Offers(int preset) const {
        return resources_ != nullptr && (preset == 3 || SelectSession(preset));
    }

private:
    static constexpr std::uint32_t kCountdownMs = 2600u;
    static constexpr std::uint32_t kCountdownTickMs = 10u;

    struct SessionSelection {
        const forevervalidator::camera::RaceCameraEnvironment *environment =
                nullptr;
        forevervalidator::camera::RaceCameraProfile profile =
                forevervalidator::camera::RaceCameraProfile::Race;
        std::optional<std::size_t> resourceIndex;
    };

    static RaceViewerFrame SampleFrame(
            const std::vector<RaceViewerFrame> &frames, qint64 timeMs) {
        const auto upper = std::lower_bound(
                frames.begin(), frames.end(), timeMs,
                [](const RaceViewerFrame &frame, qint64 time) {
                    return frame.timeMs < time;
                });
        if (upper == frames.begin()) {
            RaceViewerFrame result = *upper;
            result.timeMs = timeMs;
            return result;
        }
        if (upper == frames.end()) {
            RaceViewerFrame result = frames.back();
            result.timeMs = timeMs;
            return result;
        }
        if (upper->timeMs == timeMs) {
            return *upper;
        }
        const RaceViewerFrame &after = *upper;
        const RaceViewerFrame &before = *(upper - 1);
        const qint64 interval = after.timeMs - before.timeMs;
        const float blend = interval > 0
                ? static_cast<float>(timeMs - before.timeMs) /
                          static_cast<float>(interval)
                : 0.0f;
        RaceViewerFrame result = before;
        result.timeMs = timeMs;
        result.position = before.position * (1.0f - blend) +
                after.position * blend;
        result.rotation = QQuaternion::slerp(
                before.rotation, after.rotation, blend).normalized();
        result.linearSpeed = before.linearSpeed * (1.0f - blend) +
                after.linearSpeed * blend;
        result.signedSpeed = before.signedSpeed * (1.0f - blend) +
                after.signedSpeed * blend;
        result.accelerate = before.accelerate * (1.0f - blend) +
                after.accelerate * blend;
        result.brake = before.brake * (1.0f - blend) +
                after.brake * blend;
        result.steering = before.steering * (1.0f - blend) +
                after.steering * blend;
        return result;
    }

    static std::optional<std::size_t> FindResource(
            const forevervalidator::camera::RaceCameraEnvironment &environment,
            forevervalidator::camera::RaceCameraProfile profile,
            std::string_view text) {
        for (std::size_t index = 0u;
             index < environment.ResourceCount(profile); ++index) {
            if (environment.ResourceName(profile, index).find(text) !=
                std::string_view::npos) {
                return index;
            }
        }
        return std::nullopt;
    }

    std::optional<SessionSelection> SelectSession(int preset) const {
        using forevervalidator::VehicleModel;
        using forevervalidator::camera::RaceCameraProfile;
        const auto &vehicle = resources_->vehicleEnvironment;
        // The game's keys 1, 2 and 3 pick the car's camera slots 0, 1 and
        // 2 (StadiumCar: Race2 behind, Race3 close, Internal).
        if (const auto slot = vehicle.ResourceForCollectorIndex(
                    static_cast<std::uint32_t>(preset - 1))) {
            return SessionSelection{
                    &vehicle, slot->profile, slot->resourceIndex};
        }
        if (preset == 3) {
            return std::nullopt;
        }
        if (preset == 2) {
            if (vehicle.HasProfile(RaceCameraProfile::Race2)) {
                return SessionSelection{
                        &vehicle, RaceCameraProfile::Race2, std::nullopt};
            }
            if (vehicle.HasProfile(RaceCameraProfile::Race)) {
                return SessionSelection{
                        &vehicle, RaceCameraProfile::Race,
                        FindResource(vehicle, RaceCameraProfile::Race,
                                     "Raprochee")};
            }
            return std::nullopt;
        }
        if (vehicle.HasProfile(RaceCameraProfile::Race)) {
            std::optional<std::size_t> resource;
            if (resources_->vehicleModel == VehicleModel::SnowCar) {
                resource = FindResource(
                        vehicle, RaceCameraProfile::Race, "Normale2");
            } else if (resources_->vehicleModel == VehicleModel::RallyCar) {
                resource = FindResource(
                        vehicle, RaceCameraProfile::Race, "Rally");
            } else if (resources_->vehicleModel == VehicleModel::DesertCar) {
                const std::size_t count =
                        vehicle.ResourceCount(RaceCameraProfile::Race);
                if (count != 0u) {
                    resource = count - 1u;
                }
            }
            return SessionSelection{
                    &vehicle, RaceCameraProfile::Race, resource};
        }
        if (resources_->sharedFarEnvironment &&
            resources_->sharedFarEnvironment->HasProfile(
                    RaceCameraProfile::Race)) {
            const auto &shared = *resources_->sharedFarEnvironment;
            const std::size_t count =
                    shared.ResourceCount(RaceCameraProfile::Race);
            return SessionSelection{
                    &shared, RaceCameraProfile::Race,
                    count == 0u
                            ? std::optional<std::size_t>{}
                            : std::optional<std::size_t>{count - 1u}};
        }
        return std::nullopt;
    }

    static forevervalidator::camera::RaceCameraVehicleState ToCameraState(
            const RaceViewerFrame &frame) {
        forevervalidator::camera::RaceCameraVehicleState result;
        result.targetId = 1u;
        // The camera's clock starts with the countdown.
        result.timeMs = static_cast<std::uint32_t>(
                std::clamp<std::int64_t>(
                        frame.timeMs + kCountdownMs, std::int64_t{0},
                        static_cast<std::int64_t>(
                                std::numeric_limits<std::uint32_t>::max())));
        result.transform.position = {
                frame.position.x(), frame.position.y(), frame.position.z()};
        // RaceViewerFrame stores Qt's column-basis local-to-world rotation.
        // Validator's camera controller consumes the game basis-row
        // convention, so transpose it just as WriteOutput transposes the
        // result in the opposite direction.
        const QQuaternion rotation = frame.rotation.conjugated().normalized();
        result.transform.rotation = {rotation.scalar(), rotation.x(),
                                     rotation.y(), rotation.z()};
        result.linearSpeed = {frame.linearSpeed.x(), frame.linearSpeed.y(),
                              frame.linearSpeed.z()};
        result.signedSpeed = frame.signedSpeed;
        result.steering = frame.steering;
        result.accelerate = frame.accelerate;
        result.brake = frame.brake;
        result.turbo = frame.turbo;
        result.cameraFlightTransition = frame.cameraFlightTransition;
        result.burning = frame.burning;
        result.gearChanged = frame.gearChanged;
        result.wheelContact = frame.wheelContact;
        result.wheelHasSurface = frame.wheelHasSurface;
        result.cameraSupportUp = {
                frame.cameraSupportUp.x(), frame.cameraSupportUp.y(),
                frame.cameraSupportUp.z()};
        return result;
    }

    bool Reset(const RaceViewerRun &run, int preset) {
        const std::optional<SessionSelection> selection =
                SelectSession(preset);
        if (!selection || selection->environment == nullptr) {
            return false;
        }
        if (selection->resourceIndex) {
            session_ = std::make_unique<
                    forevervalidator::camera::RaceCameraSession>(
                    *selection->environment, selection->profile,
                    *selection->resourceIndex);
        } else {
            session_ = std::make_unique<
                    forevervalidator::camera::RaceCameraSession>(
                    *selection->environment, selection->profile);
        }
        // The game runs the race camera through the countdown with the car
        // held at its start, no controls and every wheel down, so it starts
        // the race settled behind the car.
        forevervalidator::camera::RaceCameraVehicleState initial =
                ToCameraState(run.frames.front());
        initial.steering = initial.accelerate = initial.brake =
                initial.turbo = initial.cameraFlightTransition = 0.0f;
        initial.burning = initial.gearChanged = false;
        initial.wheelContact.fill(true);
        initial.wheelHasSurface.fill(true);
        initial.linearSpeed = {};
        initial.signedSpeed = 0.0f;
        initial.timeMs = 0u;
        session_->Reset(initial);
        for (std::uint32_t clock = kCountdownTickMs;
             clock <= kCountdownMs; clock += kCountdownTickMs) {
            forevervalidator::camera::RaceCameraQuery query;
            query.vehicle = initial;
            query.vehicle.timeMs = clock;
            session_->Evaluate(query);
        }
        internal_ = selection->profile ==
                forevervalidator::camera::RaceCameraProfile::Internal;
        runId_ = run.id;
        preset_ = preset;
        lastTimeMs_ = std::numeric_limits<qint64>::min();
        nextFrameIndex_ = 0u;
        outputValid_ = false;
        previousValid_ = false;
        return true;
    }

    // The game draws the car a tick behind the race clock, and its camera
    // follows that drawn pose while reading the rest of the car (speed,
    // controls, wheels) at the race clock, a tick later. So the camera for
    // the car drawn at frame.timeMs runs a tick later on the newer state.
    void EvaluateFrame(const std::vector<RaceViewerFrame> &frames,
                       const RaceViewerFrame &frame) {
        const RaceViewerFrame next = SampleFrame(
                frames, std::min<qint64>(frame.timeMs + kCountdownTickMs,
                                         frames.back().timeMs));
        forevervalidator::camera::RaceCameraQuery query;
        query.vehicle = ToCameraState(next);
        const forevervalidator::camera::RaceCameraVehicleState drawn =
                ToCameraState(frame);
        query.vehicle.resetTransform = query.vehicle.transform;
        query.vehicle.transform = drawn.transform;
        query.vehicle.timeMs = drawn.timeMs + kCountdownTickMs;
        if (const auto *collision = resources_->collision.get()) {
            query.segmentCollision =
                    [collision](const forevervalidator::camera::SegmentQuery
                                        &segment)
                    -> std::optional<forevervalidator::camera::SegmentHit> {
                const std::optional<float> fraction =
                        collision->IntersectStaticSegment(
                                {segment.start.x, segment.start.y,
                                 segment.start.z},
                                {segment.end.x, segment.end.y,
                                 segment.end.z});
                if (!fraction) {
                    return std::nullopt;
                }
                return forevervalidator::camera::SegmentHit{*fraction};
            };
        }
        previous_ = output_;
        previousValid_ = outputValid_;
        previousTimeMs_ = lastTimeMs_;
        output_ = session_->Evaluate(query);
        outputValid_ = true;
        lastTimeMs_ = frame.timeMs;
        lastFramePosition_ = frame.position;
    }

    // a and b part of the way from a to b.
    static forevervalidator::camera::RaceCameraOutput Blend(
            const forevervalidator::camera::RaceCameraOutput &a,
            const forevervalidator::camera::RaceCameraOutput &b, double weight) {
        const float w = static_cast<float>(std::clamp(weight, 0.0, 1.0));
        forevervalidator::camera::RaceCameraOutput result = b;
        const auto &pa = a.transform.position;
        const auto &pb = b.transform.position;
        result.transform.position = {pa.x + (pb.x - pa.x) * w, pa.y + (pb.y - pa.y) * w,
                                     pa.z + (pb.z - pa.z) * w};
        const auto &ra = a.transform.rotation;
        const auto &rb = b.transform.rotation;
        const QQuaternion rotation = QQuaternion::slerp(
                QQuaternion(ra.w, ra.x, ra.y, ra.z), QQuaternion(rb.w, rb.x, rb.y, rb.z), w);
        result.transform.rotation = {rotation.scalar(), rotation.x(), rotation.y(),
                                     rotation.z()};
        result.lens.fieldOfViewDegrees = a.lens.fieldOfViewDegrees +
                (b.lens.fieldOfViewDegrees - a.lens.fieldOfViewDegrees) * w;
        return result;
    }

    static void WriteOutput(const forevervalidator::camera::RaceCameraOutput &output,
                            QVector3D *position,
                            QQuaternion *rotation,
                            QVector3D *target,
                            double *fieldOfView) {
        *position = QVector3D(output.transform.position.x,
                              output.transform.position.y,
                              output.transform.position.z);
        const QQuaternion validatorRotation(
                output.transform.rotation.w,
                output.transform.rotation.x,
                output.transform.rotation.y,
                output.transform.rotation.z);
        // Validator preserves the game camera basis-row convention. Qt uses
        // basis columns; conjugation performs the required transpose.
        *rotation = validatorRotation.conjugated().normalized() *
                QQuaternion::fromAxisAndAngle(0.0f, 1.0f, 0.0f, 180.0f);
        *target = *position +
                rotation->rotatedVector(QVector3D(0.0f, 0.0f, -10.0f));
        *fieldOfView = std::clamp<double>(
                output.lens.fieldOfViewDegrees, 20.0, 150.0);
    }

    std::shared_ptr<const RaceCameraResources> resources_;
    std::unique_ptr<forevervalidator::camera::RaceCameraSession> session_;
    QString runId_;
    int preset_ = 0;
    qint64 lastTimeMs_ = std::numeric_limits<qint64>::min();
    QVector3D lastFramePosition_;
    std::size_t nextFrameIndex_ = 0u;
    forevervalidator::camera::RaceCameraOutput output_{};
    bool outputValid_ = false;
    // The output a tick before output_, to blend between them.
    forevervalidator::camera::RaceCameraOutput previous_{};
    bool previousValid_ = false;
    qint64 previousTimeMs_ = 0;
    bool internal_ = false;
};

namespace {

using forevervalidator::DiscriminatedResult;
using forevervalidator::experimental::PhysicsSandboxCheckpointTrigger;
using forevervalidator::experimental::PhysicsSandboxCollisionTriangle;
using forevervalidator::experimental::PhysicsSandboxInputAction;
using forevervalidator::experimental::PhysicsSandboxInputEvent;
using forevervalidator::experimental::PhysicsSandboxInputValueKind;
using forevervalidator::experimental::PhysicsSandboxState;
using forevervalidator::experimental::PhysicsSandboxStateView;
using forevervalidator::experimental::PhysicsSandboxSwitchState;

constexpr std::uint32_t kViewerTickDurationMs = 10u;

template<typename T, typename Error>
T Require(DiscriminatedResult<T, Error> result, const char *operation) {
    if (!result) {
        std::string message = operation;
        if (!result.Error().diagnostic.empty()) {
            message += ": ";
            message += result.Error().diagnostic;
        }
        throw std::runtime_error(std::move(message));
    }
    return std::move(result).Value();
}

QVector3D ToQt(const forevervalidator::Vector3 &value) {
    return {value.x, value.y, value.z};
}

// A car's shapes as the QML draws them.
QVariantList ShapesOfCar(const std::vector<forevervalidator::experimental::PhysicsSandboxEllipsoid> &ellipsoids,
                         const std::array<std::int32_t, 4> &wheels) {
    QVariantList shapes;
    for (const auto &ellipsoid : ellipsoids) {
        QVariantMap item;
        item.insert(QStringLiteral("position"), ToQt(ellipsoid.position));
        item.insert(QStringLiteral("rotation"),
                    QQuaternion(ellipsoid.rotationW, ellipsoid.rotationX, ellipsoid.rotationY, ellipsoid.rotationZ)
                            .normalized());
        item.insert(QStringLiteral("radii"), ToQt(ellipsoid.radii));
        item.insert(QStringLiteral("sphere"), ellipsoid.sphere);
        // the wheel it is (0 front left .. 3 back right), or -1
        const auto shape = static_cast<std::int32_t>(&ellipsoid - ellipsoids.data());
        const auto wheel = std::find(wheels.begin(), wheels.end(), shape);
        item.insert(QStringLiteral("wheel"),
                    wheel == wheels.end() ? -1 : static_cast<int>(wheel - wheels.begin()));
        shapes.push_back(std::move(item));
    }
    return shapes;
}

std::string VehicleCameraPackName(forevervalidator::VehicleModel model) {
    using forevervalidator::VehicleModel;
    switch (model) {
    case VehicleModel::SnowCar:
        return "Alpine";
    case VehicleModel::DesertCar:
        return "Speed";
    case VehicleModel::RallyCar:
        return "Rally";
    case VehicleModel::IslandCar:
        return "Island";
    case VehicleModel::CoastCar:
        return "Coast";
    case VehicleModel::BayCar:
        return "Bay";
    case VehicleModel::StadiumCar:
        return "Stadium";
    case VehicleModel::Unknown:
        break;
    }
    return {};
}

QVector3D HoodCameraPosition(
        const forevervalidator::experimental::PhysicsSandboxSceneView &scene) {
    float top = 1.1f;
    float front = 0.75f;
    for (const auto &ellipsoid : scene.carEllipsoids) {
        const QQuaternion rotation(
                ellipsoid.rotationW, ellipsoid.rotationX,
                ellipsoid.rotationY, ellipsoid.rotationZ);
        const QVector3D x = rotation.rotatedVector(
                QVector3D(ellipsoid.radii.x, 0.0f, 0.0f));
        const QVector3D y = rotation.rotatedVector(
                QVector3D(0.0f, ellipsoid.radii.y, 0.0f));
        const QVector3D z = rotation.rotatedVector(
                QVector3D(0.0f, 0.0f, ellipsoid.radii.z));
        const QVector3D extent(
                std::fabs(x.x()) + std::fabs(y.x()) + std::fabs(z.x()),
                std::fabs(x.y()) + std::fabs(y.y()) + std::fabs(z.y()),
                std::fabs(x.z()) + std::fabs(y.z()) + std::fabs(z.z()));
        top = std::max(top, ellipsoid.position.y + extent.y());
        front = std::max(front, ellipsoid.position.z + extent.z());
    }
    return QVector3D(
            0.0f,
            std::clamp(top - 0.28f, 0.75f, 1.8f),
            std::clamp(front * 0.62f, 0.35f, 1.5f));
}

std::shared_ptr<const RaceCameraResources> LoadCameraResources(
        const QString &packsDirectory,
        forevervalidator::VehicleModel vehicleModel,
        const forevervalidator::experimental::PhysicsSandboxSceneView &scene,
        std::shared_ptr<const forevervalidator::experimental::PhysicsSandbox> collision) {
    const std::string packName = VehicleCameraPackName(vehicleModel);
    if (packName.empty()) {
        return {};
    }
    auto loaded = forevervalidator::LoadInstalledRaceCameraEnvironment(
            packsDirectory.toUtf8().toStdString(), packName);
    if (!loaded) {
        const auto &error = loaded.Error();
        diagnostics::Log("viewer: no car cameras: %s.pak: %s (%s)", packName.c_str(),
                         error.diagnostic.c_str(), error.relatedAsset.c_str());
        return {};
    }
    auto resources = std::make_shared<RaceCameraResources>();
    resources->vehicleModel = vehicleModel;
    resources->vehicleEnvironment = std::move(loaded).Value();
    resources->hoodLocalPosition = HoodCameraPosition(scene);
    // A static segment query only reads the loaded source. It doesn't drive
    // the car or need another mutable physics world and query accelerator.
    resources->collision = std::move(collision);
    using forevervalidator::camera::RaceCameraProfile;
    if (!resources->vehicleEnvironment.HasProfile(
                RaceCameraProfile::Race)) {
        auto shared = forevervalidator::LoadInstalledRaceCameraEnvironment(
                packsDirectory.toUtf8().toStdString(), "Alpine");
        if (shared) {
            resources->sharedFarEnvironment = std::move(shared).Value();
        } else {
            diagnostics::Log("viewer: %s.pak has no far race camera and Alpine.pak cannot lend one: %s",
                             packName.c_str(), shared.Error().diagnostic.c_str());
        }
    }
    return resources;
}

bool IsDriverInput(PhysicsSandboxInputAction action) {
    return action == PhysicsSandboxInputAction::Accelerate ||
            action == PhysicsSandboxInputAction::Gas ||
            action == PhysicsSandboxInputAction::Brake ||
            action == PhysicsSandboxInputAction::Steer ||
            action == PhysicsSandboxInputAction::SteerLeft ||
            action == PhysicsSandboxInputAction::SteerRight ||
            action == PhysicsSandboxInputAction::Respawn ||
            action == PhysicsSandboxInputAction::Horn ||
            action == PhysicsSandboxInputAction::TMUnlimiterKey1 ||
            action == PhysicsSandboxInputAction::TMUnlimiterKey2;
}

bool IsSteeringInput(PhysicsSandboxInputAction action) {
    return action == PhysicsSandboxInputAction::Steer ||
            action == PhysicsSandboxInputAction::SteerLeft ||
            action == PhysicsSandboxInputAction::SteerRight;
}

bool IsLongitudinalInput(PhysicsSandboxInputAction action) {
    return action == PhysicsSandboxInputAction::Accelerate ||
            action == PhysicsSandboxInputAction::Gas ||
            action == PhysicsSandboxInputAction::Brake;
}

bool SwitchInputActiveAt(
        const std::vector<PhysicsSandboxInputEvent> &events,
        PhysicsSandboxInputAction action,
        std::int32_t timeMs) {
    bool active = false;
    for (const PhysicsSandboxInputEvent &event : events) {
        if (event.timeMs > timeMs) {
            break;
        }
        if (event.action == action &&
            event.value.kind == PhysicsSandboxInputValueKind::Switch) {
            active = event.value.switchState !=
                    PhysicsSandboxSwitchState::Released;
        }
    }
    return active;
}

forevervalidator::AnalogInputState AnalogInputAt(
        const std::vector<PhysicsSandboxInputEvent> &events,
        PhysicsSandboxInputAction action,
        std::int32_t timeMs) {
    forevervalidator::AnalogInputState value = 0;
    for (const PhysicsSandboxInputEvent &event : events) {
        if (event.timeMs > timeMs) {
            break;
        }
        if (event.action == action &&
            event.value.kind == PhysicsSandboxInputValueKind::Analog) {
            value = event.value.analog;
        }
    }
    return value;
}

PhysicsSandboxInputEvent ManualSwitchEvent(
        std::int32_t timeMs,
        PhysicsSandboxInputAction action,
        bool active) {
    PhysicsSandboxInputEvent event;
    event.timeMs = timeMs;
    event.action = action;
    event.value.kind = PhysicsSandboxInputValueKind::Switch;
    event.value.switchState = active
            ? PhysicsSandboxSwitchState::Pressed
            : PhysicsSandboxSwitchState::Released;
    return event;
}

PhysicsSandboxInputEvent ManualAnalogInputEvent(
        std::int32_t timeMs,
        PhysicsSandboxInputAction action,
        forevervalidator::AnalogInputState value) {
    PhysicsSandboxInputEvent event;
    event.timeMs = timeMs;
    event.action = action;
    event.value.kind = PhysicsSandboxInputValueKind::Analog;
    event.value.analog = value;
    return event;
}

QString SandboxErrorText(
        const forevervalidator::experimental::PhysicsSandboxError &error) {
    return error.diagnostic.empty()
            ? QStringLiteral("physics simulation failed")
            : QString::fromUtf8(error.diagnostic);
}

std::vector<PhysicsSandboxInputEvent> ViewerFixedInputs(
        const std::vector<PhysicsSandboxInputEvent> &canonicalInputs) {
    std::vector<PhysicsSandboxInputEvent> fixedInputs;
    fixedInputs.reserve(canonicalInputs.size());
    std::copy_if(
            canonicalInputs.begin(),
            canonicalInputs.end(),
            std::back_inserter(fixedInputs),
            [](const PhysicsSandboxInputEvent &event) {
                return !IsDriverInput(event.action);
            });
    return fixedInputs;
}

struct FilledVertex {
    float x;
    float y;
    float z;
    float r;
    float g;
    float b;
    float a;
};

struct WireVertex {
    float x;
    float y;
    float z;
};

struct ViewerTriangle {
    QVector3D a;
    QVector3D b;
    QVector3D c;
};

void ExpandBounds(const QVector3D &point,
                  QVector3D &minimum,
                  QVector3D &maximum) {
    minimum.setX(std::min(minimum.x(), point.x()));
    minimum.setY(std::min(minimum.y(), point.y()));
    minimum.setZ(std::min(minimum.z(), point.z()));
    maximum.setX(std::max(maximum.x(), point.x()));
    maximum.setY(std::max(maximum.y(), point.y()));
    maximum.setZ(std::max(maximum.z(), point.z()));
}

constexpr int kCarPaletteCount = 16;

std::array<float, 4u> FaceColor(const ViewerTriangle &triangle,
                                int carPalette) {
    QVector3D normal = QVector3D::crossProduct(
            triangle.b - triangle.a, triangle.c - triangle.a);
    if (normal.lengthSquared() > 0.0f) {
        normal.normalize();
    }
    const float x = std::fabs(normal.x());
    const float y = std::fabs(normal.y());
    const float z = std::fabs(normal.z());
    switch (carPalette) {
    case -2: {
        const float shade = 0.69f + 0.22f * y + 0.09f * z;
        return {shade, shade, shade, 1.0f};
    }
    case 0:
        // Preserve the original orange collision-car palette exactly.
        return {0.78f + 0.16f * y,
                0.26f + 0.16f * z,
                0.08f + 0.10f * x,
                1.0f};
    case 1:
        return {0.08f + 0.10f * x,
                0.26f + 0.16f * z,
                0.78f + 0.16f * y,
                1.0f};
    case 2:
        return {0.10f + 0.10f * x,
                0.65f + 0.22f * y,
                0.20f + 0.14f * z,
                1.0f};
    case 3:
        return {0.55f + 0.20f * y,
                0.18f + 0.10f * x,
                0.72f + 0.18f * z,
                1.0f};
    case 4:
        return {0.72f + 0.18f * y,
                0.58f + 0.18f * z,
                0.08f + 0.08f * x,
                1.0f};
    case 5:
        return {0.08f + 0.08f * x,
                0.62f + 0.20f * y,
                0.68f + 0.18f * z,
                1.0f};
    case 6:
        return {0.80f + 0.16f * y, 0.23f + 0.12f * z,
                0.25f + 0.12f * x, 1.0f};
    case 7:
        return {0.31f + 0.12f * x, 0.39f + 0.14f * z,
                0.81f + 0.16f * y, 1.0f};
    case 8:
        return {0.56f + 0.16f * y, 0.70f + 0.14f * z,
                0.12f + 0.10f * x, 1.0f};
    case 9:
        return {0.77f + 0.15f * y, 0.33f + 0.13f * z,
                0.59f + 0.12f * x, 1.0f};
    case 10:
        return {0.13f + 0.12f * x, 0.56f + 0.13f * z,
                0.77f + 0.16f * y, 1.0f};
    case 11:
        return {0.61f + 0.13f * y, 0.50f + 0.12f * z,
                0.22f + 0.10f * x, 1.0f};
    case 12:
        return {0.72f + 0.13f * y, 0.18f + 0.11f * z,
                0.14f + 0.10f * x, 1.0f};
    case 13:
        return {0.45f + 0.12f * x, 0.31f + 0.12f * z,
                0.73f + 0.15f * y, 1.0f};
    case 14:
        return {0.11f + 0.10f * x, 0.56f + 0.13f * z,
                0.43f + 0.12f * y, 1.0f};
    case 15:
        return {0.72f + 0.13f * y, 0.25f + 0.11f * z,
                0.57f + 0.13f * x, 1.0f};
    default:
        return {0.26f + 0.20f * x,
                0.36f + 0.26f * y,
                0.43f + 0.20f * z,
                1.0f};
    }
}

RaceViewerMeshBuffers BuildMeshBuffers(
        const std::vector<ViewerTriangle> &triangles,
        int carPalette,
        bool withWire = true) {
    RaceViewerMeshBuffers result;
    if (triangles.empty()) {
        return result;
    }
    constexpr qsizetype FilledBytesPerTriangle =
            static_cast<qsizetype>(3u * sizeof(FilledVertex));
    constexpr qsizetype WireBytesPerTriangle =
            static_cast<qsizetype>(6u * sizeof(WireVertex));
    if (triangles.size() > static_cast<std::size_t>(
                std::numeric_limits<qsizetype>::max() /
                std::max(FilledBytesPerTriangle, WireBytesPerTriangle))) {
        throw std::runtime_error("viewer geometry is too large");
    }

    result.filled.resize(static_cast<qsizetype>(triangles.size()) *
                         FilledBytesPerTriangle);
    if (withWire)
        result.wire.resize(static_cast<qsizetype>(triangles.size()) *
                           WireBytesPerTriangle);
    auto *filled = reinterpret_cast<FilledVertex *>(result.filled.data());
    auto *wire = reinterpret_cast<WireVertex *>(result.wire.data());
    result.boundsMin = triangles.front().a;
    result.boundsMax = triangles.front().a;

    const auto addWire = [&](const QVector3D &point) {
        *wire++ = {point.x(), point.y(), point.z()};
    };
    for (const ViewerTriangle &triangle : triangles) {
        const std::array<float, 4u> color =
                FaceColor(triangle, carPalette);
        const std::array<QVector3D, 3u> points{
                triangle.a, triangle.b, triangle.c};
        for (const QVector3D &point : points) {
            *filled++ = {point.x(), point.y(), point.z(),
                         color[0], color[1], color[2], color[3]};
            ExpandBounds(point, result.boundsMin, result.boundsMax);
        }
        if (!withWire) continue;
        addWire(triangle.a);
        addWire(triangle.b);
        addWire(triangle.b);
        addWire(triangle.c);
        addWire(triangle.c);
        addWire(triangle.a);
    }
    return result;
}

// A point's heat (0 to 1) in the colours of the Wireframe view, cold to hot.
std::array<float, 3u> HeatColor(float heat) {
    struct Stop {
        float at;
        float r, g, b;
    };
    static constexpr std::array<Stop, 7u> kStops{{{0.00f, 0.16f, 0.20f, 0.42f},
                                                  {0.30f, 0.20f, 0.42f, 0.95f},
                                                  {0.45f, 0.10f, 0.80f, 0.95f},
                                                  {0.60f, 0.45f, 0.95f, 0.35f},
                                                  {0.75f, 1.00f, 0.70f, 0.10f},
                                                  {0.90f, 1.00f, 0.20f, 0.15f},
                                                  {1.00f, 1.00f, 0.35f, 0.95f}}};
    heat = std::clamp(heat, 0.0f, 1.0f);
    std::size_t upper = 1u;
    while (upper + 1u < kStops.size() && kStops[upper].at < heat) ++upper;
    const Stop &a = kStops[upper - 1u];
    const Stop &b = kStops[upper];
    const float f = b.at > a.at ? std::clamp((heat - a.at) / (b.at - a.at), 0.0f, 1.0f) : 0.0f;
    return {a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f, a.b + (b.b - a.b) * f};
}

// The map's edges for the Wireframe view, each once, coloured by how many
// triangles meet at their ends (where many do, contacts behave oddly:
// ubers): a point's heat is log2 of its triangles over log2 of 128, so 128
// and more are the hottest, 40 well above 10 and 10 well above 2; an edge
// goes from one end's colour to the other's. Points closer than a
// millimetre are one. Each point x, y, z, r, g, b, a; two indices an edge.
//
// Without the sphere around the stadium (withoutSphere, Stadium maps): its
// triangles are the map's only ones with an edge of more than 2 km (from
// 5.5 km; the others' longest, under 1 km).
bool StadiumWireSphereTriangle(const FilledVertex *corners) {
    constexpr float kSphereEdge = 2000.0f;
    const auto length = [](const FilledVertex &a, const FilledVertex &b) {
        return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
    };
    return std::max({length(corners[0], corners[1]), length(corners[1], corners[2]),
                     length(corners[2], corners[0])}) > kSphereEdge;
}

bool StadiumWireSphereTriangle(const ViewerTriangle &triangle) {
    const auto corner = [](const QVector3D &point) { return FilledVertex{point.x(), point.y(), point.z(), 0, 0, 0, 0}; };
    const std::array<FilledVertex, 3> corners{corner(triangle.a), corner(triangle.b), corner(triangle.c)};
    return StadiumWireSphereTriangle(corners.data());
}

void BuildHeatWire(const FilledVertex *corners, std::size_t triangleCount,
                   RaceViewerMeshBuffers &buffers, bool withoutSphere) {
    const auto started = std::chrono::steady_clock::now();
    std::size_t leftOut = 0u;
    struct Key {
        std::int32_t x, y, z;
        bool operator==(const Key &other) const { return x == other.x && y == other.y && z == other.z; }
    };
    struct KeyHash {
        std::size_t operator()(const Key &key) const {
            return (static_cast<std::size_t>(static_cast<std::uint32_t>(key.x)) * 73856093u) ^
                   (static_cast<std::size_t>(static_cast<std::uint32_t>(key.y)) * 19349663u) ^
                   (static_cast<std::size_t>(static_cast<std::uint32_t>(key.z)) * 83492791u);
        }
    };
    const auto keyOf = [](const FilledVertex &point) {
        return Key{static_cast<std::int32_t>(std::lround(point.x * 1000.0f)),
                   static_cast<std::int32_t>(std::lround(point.y * 1000.0f)),
                   static_cast<std::int32_t>(std::lround(point.z * 1000.0f))};
    };
    std::unordered_map<Key, std::uint32_t, KeyHash> indexOf;
    indexOf.reserve(triangleCount);
    std::vector<const FilledVertex *> points;
    std::vector<std::uint32_t> meeting;   // triangles at each point
    std::vector<std::uint32_t> lines;
    std::unordered_set<std::uint64_t> edges;
    edges.reserve(triangleCount * 2u);
    lines.reserve(triangleCount * 4u);
    for (std::size_t triangle = 0u; triangle < triangleCount; ++triangle) {
        if (withoutSphere && StadiumWireSphereTriangle(corners + triangle * 3u)) {
            ++leftOut;
            continue;
        }
        std::array<std::uint32_t, 3u> corner{};
        const FilledVertex *const at = corners + triangle * 3u;
        for (std::size_t index = 0u; index < 3u; ++index) {
            const auto [found, added] = indexOf.try_emplace(keyOf(at[index]), static_cast<std::uint32_t>(points.size()));
            if (added) {
                points.push_back(&at[index]);
                meeting.push_back(0u);
            }
            corner[index] = found->second;
        }
        for (std::size_t index = 0u; index < 3u; ++index) {
            // (once a triangle, whatever its corners)
            if (std::find(corner.begin(), corner.begin() + static_cast<std::ptrdiff_t>(index), corner[index]) ==
                corner.begin() + static_cast<std::ptrdiff_t>(index))
                ++meeting[corner[index]];
            const std::uint32_t from = corner[index];
            const std::uint32_t to = corner[(index + 1u) % 3u];
            if (from == to) continue;
            const std::uint64_t edge = (static_cast<std::uint64_t>(std::min(from, to)) << 32u) | std::max(from, to);
            if (!edges.insert(edge).second) continue;
            lines.push_back(from);
            lines.push_back(to);
        }
    }
    const auto most = std::max_element(meeting.begin(), meeting.end());
    diagnostics::Log("wireframe: %zu points, %zu edges (left out: %zu triangles of the "
                     "stadium's sphere); at most %u triangles at one point (%zu points with 40 or more), in %lld ms",
                     points.size(), lines.size() / 2u, leftOut, most == meeting.end() ? 0u : *most,
                     static_cast<std::size_t>(std::count_if(meeting.begin(), meeting.end(),
                                                            [](std::uint32_t count) { return count >= 40u; })),
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started).count()));
    buffers.wire.resize(static_cast<qsizetype>(points.size() * 7u * sizeof(float)));
    auto *vertex = reinterpret_cast<float *>(buffers.wire.data());
    const float hottest = std::log2(128.0f);
    for (std::size_t index = 0u; index < points.size(); ++index) {
        const std::array<float, 3u> color =
                HeatColor(std::log2(static_cast<float>(std::max<std::uint32_t>(1u, meeting[index]))) / hottest);
        *vertex++ = points[index]->x;
        *vertex++ = points[index]->y;
        *vertex++ = points[index]->z;
        *vertex++ = color[0];
        *vertex++ = color[1];
        *vertex++ = color[2];
        *vertex++ = 1.0f;
    }
    buffers.wireIndices.resize(static_cast<qsizetype>(lines.size() * sizeof(std::uint32_t)));
    std::memcpy(buffers.wireIndices.data(), lines.data(), lines.size() * sizeof(std::uint32_t));
}

TrajectoryVertex PathVertex(const QVector3D &point, std::int64_t timeMs,
                            const QColor &color = Qt::white) {
    return {point.x(), point.y(), point.z(), static_cast<float>(color.redF()),
            static_cast<float>(color.greenF()), static_cast<float>(color.blueF()),
            static_cast<float>(color.alphaF()), static_cast<float>(timeMs) / 1000.0f};
}

void AppendPathPoint(TrajectoryMeshBuffers &mesh, const QVector3D &point, std::int64_t timeMs,
                     const QColor &color = Qt::white) {
    const auto vertex = PathVertex(point, timeMs, color);
    if (mesh.vertices.isEmpty()) mesh.boundsMin = mesh.boundsMax = point;
    else ExpandBounds(point, mesh.boundsMin, mesh.boundsMax);
    mesh.vertices.append(reinterpret_cast<const char *>(&vertex), sizeof vertex);
}

TrajectoryMeshBuffers BuildTrajectoryMesh(const std::vector<RaceViewerFrame> &frames, float radius) {
    TrajectoryMeshBuffers result;
    if (frames.empty()) return result;
    // Keep eight actual corners per span, not thirty-six duplicated
    // vertices: the time attribute need not increase the old tube budget.
    constexpr auto bytesPerSpan = 8u * sizeof(TrajectoryVertex);
    constexpr auto indexBytesPerSpan = 36u * sizeof(std::uint32_t);
    const auto spans = std::max<std::size_t>(1u, frames.size() - 1u);
    if (spans > static_cast<std::size_t>(std::numeric_limits<qsizetype>::max()) / bytesPerSpan ||
        spans > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max()) / 8u)
        throw std::length_error("trajectory geometry is too large");
    result.vertices.reserve(static_cast<qsizetype>(spans * bytesPerSpan));
    result.indices.reserve(static_cast<qsizetype>(spans * indexBytesPerSpan));
    const auto appendSpan = [&](const std::array<QVector3D, 4u> &start,
                                const std::array<QVector3D, 4u> &end,
                                std::int64_t startMs, std::int64_t endMs) {
        const auto first = static_cast<std::uint32_t>(result.vertices.size() / sizeof(TrajectoryVertex));
        for (const auto &point : start) AppendPathPoint(result, point, startMs);
        for (const auto &point : end) AppendPathPoint(result, point, endMs);
        const auto quad = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
            const std::array<std::uint32_t, 6u> order{first + a, first + b, first + c,
                                                       first + a, first + c, first + d};
            result.indices.append(reinterpret_cast<const char *>(order.data()), sizeof order);
        };
        quad(0, 1, 2, 3);
        quad(7, 6, 5, 4);
        for (std::uint32_t n = 0; n < 4u; ++n) {
            const auto next = (n + 1u) % 4u;
            quad(n, n + 4u, next + 4u, next);
        }
    };
    for (std::size_t i = 1u; i < frames.size(); ++i) {
        const auto &last = frames[i - 1u];
        const auto &current = frames[i];
        QVector3D direction = current.position - last.position;
        if (direction.lengthSquared() < 0.000001f) continue;
        direction.normalize();
        const QVector3D up = std::fabs(direction.y()) < 0.9f
                ? QVector3D(0.0f, 1.0f, 0.0f) : QVector3D(1.0f, 0.0f, 0.0f);
        const QVector3D side = QVector3D::crossProduct(direction, up).normalized() * radius;
        const QVector3D normal = QVector3D::crossProduct(side, direction).normalized() * radius;
        const auto corners = [&](const QVector3D &at) {
            return std::array<QVector3D, 4u>{at + side + normal, at - side + normal,
                                            at - side - normal, at + side - normal};
        };
        appendSpan(corners(last.position), corners(current.position), last.timeMs, current.timeMs);
    }
    if (result.vertices.isEmpty()) {
        const auto center = frames.front().position;
        const auto time = frames.front().timeMs;
        const QVector3D x(radius, 0.0f, 0.0f), y(0.0f, radius, 0.0f), z(0.0f, 0.0f, radius);
        appendSpan({center - x - y - z, center + x - y - z, center + x + y - z, center - x + y - z},
                   {center - x - y + z, center + x - y + z, center + x + y + z, center - x + y + z},
                   time, time);
    }
    return result;
}

RaceViewerMeshBuffers BuildTrajectoryLineMesh(
        const std::vector<RaceViewerFrame> &frames,
        float stationaryMarkerRadius,
        bool dashed = false) {
    RaceViewerMeshBuffers result;
    if (frames.empty()) {
        return result;
    }
    std::vector<WireVertex> vertices;
    if (frames.size() - 1u > vertices.max_size() / 2u) {
        throw std::length_error("trajectory line is too large");
    }
    vertices.reserve((frames.size() - 1u) * 2u);
    const auto append = [&vertices](const QVector3D &point) {
        vertices.push_back({point.x(), point.y(), point.z()});
    };
    float traveled = 0.0f;
    const float dashLength = std::max(1.5f, stationaryMarkerRadius * 15.0f);
    for (std::size_t index = 1u; index < frames.size(); ++index) {
        const QVector3D &start = frames[index - 1u].position;
        const QVector3D &end = frames[index].position;
        const float distance = (end - start).length();
        if (distance < 0.001f) {
            continue;
        }
        if (!dashed) {
            append(start);
            append(end);
        } else {
            float local = 0.0f;
            while (local < distance) {
                const float phase = std::fmod(traveled + local,
                                              dashLength * 2.0f);
                const bool draw = phase < dashLength;
                const float remaining = draw ? dashLength - phase
                                             : dashLength * 2.0f - phase;
                const float next = std::min(distance,
                                            local + std::max(remaining, 0.001f));
                if (draw) {
                    append(start + (end - start) * (local / distance));
                    append(start + (end - start) * (next / distance));
                }
                local = next;
            }
        }
        traveled += distance;
    }
    if (vertices.empty()) {
        const QVector3D center = frames.front().position;
        const QVector3D x(stationaryMarkerRadius, 0.0f, 0.0f);
        const QVector3D y(0.0f, stationaryMarkerRadius, 0.0f);
        const QVector3D z(0.0f, 0.0f, stationaryMarkerRadius);
        append(center - x);
        append(center + x);
        append(center - y);
        append(center + y);
        append(center - z);
        append(center + z);
    }
    if (vertices.size() > static_cast<std::size_t>(
                std::numeric_limits<qsizetype>::max() /
                sizeof(WireVertex))) {
        throw std::length_error("trajectory line geometry is too large");
    }
    result.boundsMin = QVector3D(
            vertices.front().x, vertices.front().y, vertices.front().z);
    result.boundsMax = result.boundsMin;
    for (const WireVertex &vertex : vertices) {
        ExpandBounds(
                QVector3D(vertex.x, vertex.y, vertex.z),
                result.boundsMin,
                result.boundsMax);
    }
    result.wire.resize(
            static_cast<qsizetype>(vertices.size() * sizeof(WireVertex)));
    std::memcpy(result.wire.data(),
                vertices.data(),
                static_cast<std::size_t>(result.wire.size()));
    return result;
}

std::vector<ViewerTriangle> UnitEllipsoidTriangles() {
    constexpr unsigned Latitudes = 12u;
    constexpr unsigned Longitudes = 20u;
    constexpr float Pi = 3.14159265358979323846f;
    std::vector<ViewerTriangle> triangles;
    triangles.reserve(2u * Longitudes * (Latitudes - 1u));
    const auto point = [](float phi, float theta) {
        const float ring = std::cos(phi);
        return QVector3D(ring * std::cos(theta),
                         std::sin(phi),
                         ring * std::sin(theta));
    };
    const auto appendOutward = [&triangles](QVector3D a,
                                            QVector3D b,
                                            QVector3D c) {
        const QVector3D normal = QVector3D::crossProduct(b - a, c - a);
        if (QVector3D::dotProduct(normal, a + b + c) < 0.0f) {
            std::swap(b, c);
        }
        triangles.push_back({a, b, c});
    };
    for (unsigned latitude = 0u; latitude < Latitudes; ++latitude) {
        const float phi0 = -0.5f * Pi + Pi *
                static_cast<float>(latitude) /
                static_cast<float>(Latitudes);
        const float phi1 = -0.5f * Pi + Pi *
                static_cast<float>(latitude + 1u) /
                static_cast<float>(Latitudes);
        for (unsigned longitude = 0u; longitude < Longitudes; ++longitude) {
            const float theta0 = 2.0f * Pi *
                    static_cast<float>(longitude) /
                    static_cast<float>(Longitudes);
            const float theta1 = 2.0f * Pi *
                    static_cast<float>(longitude + 1u) /
                    static_cast<float>(Longitudes);
            const QVector3D a = point(phi0, theta0);
            const QVector3D b = point(phi0, theta1);
            const QVector3D c = point(phi1, theta1);
            const QVector3D d = point(phi1, theta0);
            if (latitude != 0u) {
                appendOutward(a, b, c);
            }
            if (latitude + 1u != Latitudes) {
                appendOutward(a, c, d);
            }
        }
    }
    return triangles;
}

RaceViewerLoadResult LoadMapData(const QString &packsDirectory,
                                 const QString &replayPath,
                                 PhysicsBackend backend,
                                 std::uint32_t simulationHorizonMs,
                                 std::optional<std::uint32_t> validationSeed) {
    static_cast<void>(backend);
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;

    RaceViewerLoadResult result;
    result.packsDirectory = packsDirectory;
    result.replayPath = replayPath;
    result.validationSeed = validationSeed;
    result.backend = kAuxiliarySimulationBackend;
    try {
        const std::string replayPathUtf8 =
                replayPath.toUtf8().toStdString();
        const ReplayIdentity identity{replayPathUtf8};
        AssetSource source = Require(
                OpenInstalledPackDirectory(
                        packsDirectory.toUtf8().toStdString()),
                "opening Packs directory failed");
        AssetBytes bytes = Require(
                ReadReplayFileUtf8(replayPathUtf8, identity),
                "reading scenario failed");
        PhysicsSandboxOptions options;
        options.backend = ToForeverValidatorBackend(
                kAuxiliarySimulationBackend);
        options.tickDurationMs = kViewerTickDurationMs;
        options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
        options.simulationHorizonMs = simulationHorizonMs;
        options.validationSeed = validationSeed;
        PhysicsSandbox sandbox = Require(
                CreatePhysicsSandbox(std::move(source), options),
                "creating scenario sandbox failed");
        const PhysicsSandboxStateView initialState = Require(
                sandbox.LoadScenario({bytes.data(), bytes.size()}, identity),
                "loading scenario failed");
        PhysicsSandboxSceneView scene = Require(
                sandbox.ReadScene(), "reading scenario scene failed");
        result.mapKey = MapKey(scene);
        result.mapWorld = ModuleMapWorld(scene.raceRules.mapWorld);
        result.mapFile = scene.raceRules.playerMapFile.empty()
                                 ? replayPath
                                 : QString::fromStdString(scene.raceRules.playerMapFile);
        result.lookKey = MapLookKey(result.mapKey, {bytes.data(), bytes.size()});
        // (the same map built both ways never shares a loaded view)
        if (result.mapWorld != FTRM_WORLD_GAME) result.lookKey += QStringLiteral("+world%1").arg(result.mapWorld);
        // (nor do two recordings whose blocks are elsewhere at the same time)
        result.recordedFrames = ToRecordedFrames(scene.recordedFrames);
        if (!result.recordedFrames.empty()) result.lookKey += QLatin1Char('+') + result.recordedFrames.key();
        result.mapName = QString::fromUtf8(Require(
                sandbox.ReadMapName(),
                "reading scenario map name failed"));
        // (nor does a map drawn from the player's own file of it)
        if (scene.raceRules.usesPlayerMapFile) result.lookKey += QStringLiteral("+file");
        QStringList notSimulated;
        for (const TMUnlimiterFeature feature : scene.raceRules.notSimulated) {
            notSimulated.append(QLatin1String(TMUnlimiterFeatureName(feature)));
        }
        QStringList missingBlocks;
        for (const std::string &name : scene.raceRules.missingBlocks) missingBlocks.append(QString::fromStdString(name));
        QStringList missingTextures;
        for (const std::string &name : scene.raceRules.missingTextures) missingTextures.append(QString::fromStdString(name));
        result.mapNote = forevertas::app::TMUnlimiterNote(notSimulated, missingBlocks, missingTextures);
        // (blocks and textures added since are drawn when the map is loaded again)
        const QStringList missing = missingBlocks + missingTextures;
        result.filesMissing = !missing.isEmpty();
        if (result.filesMissing) result.lookKey += QStringLiteral("+without ") + missing.join(QLatin1Char('|'));
        std::vector<ViewerTriangle> triangles;
        triangles.reserve(scene.collisionTriangles.size());
        struct MovingTriangles {
            std::vector<ViewerTriangle> triangles;
            std::vector<bool> passable;
        };
        std::map<std::int32_t, MovingTriangles> moving;
        for (const PhysicsSandboxCollisionTriangle &triangle :
             scene.collisionTriangles) {
            // What only the map editor shows of a block, such as a
            // checkpoint's arrow and frame: the game draws none of it, and
            // the car passes through.
            if (triangle.helper) continue;
            if (triangle.blockMotion >= 0) {
                MovingTriangles &part = moving[triangle.blockMotion];
                part.triangles.push_back({ToQt(triangle.a), ToQt(triangle.b), ToQt(triangle.c)});
                part.passable.push_back(triangle.material == 28u);
                continue;
            }
            triangles.push_back({
                    ToQt(triangle.a), ToQt(triangle.b), ToQt(triangle.c)});
            // (EPlugSurfaceMaterialId_NotCollidable: the car passes through)
            result.trackPassable.push_back(triangle.material == 28u);
        }
        // (its wire is made when the Wireframe view shows: buildTrackWire)
        result.track = BuildMeshBuffers(triangles, -1, false);
        result.triangleCount = static_cast<qint64>(triangles.size());
        for (auto &[motion, part] : moving) {
            MovingTrackMesh mesh;
            mesh.motion = static_cast<std::size_t>(motion);
            mesh.mesh = BuildMeshBuffers(part.triangles, -1, false);
            BuildHeatWire(reinterpret_cast<const FilledVertex *>(mesh.mesh.filled.constData()), part.triangles.size(),
                          mesh.mesh, false);
            mesh.passable = std::move(part.passable);
            result.movingTrack.push_back(std::move(mesh));
            result.triangleCount += static_cast<qint64>(part.triangles.size());
        }
        result.movingBlocks.blockMotions = scene.blockMotions;
        result.movingBlocks.blockClockWaitsForStart = scene.blockClockWaitsForStart;
        result.movingBlocks.recordedFrames.clockAtStartMs = scene.recordedFrames.clockAtStartMs;
        result.stadium = initialState.mapEnvironment == forevervalidator::MapEnvironment::Stadium;

        // (a list in a list: append would join them)
        result.cars.push_back(QVariant(ShapesOfCar(scene.carEllipsoids, scene.carWheelShapes)));
        result.carShapes.push_back(scene.carEllipsoids);
        result.engineRevsMaximum.push_back(scene.engineRevsMaximum);
        for (const auto &other : scene.otherCars) {
            result.cars.push_back(QVariant(ShapesOfCar(other.carEllipsoids, other.carWheelShapes)));
            result.carShapes.push_back(other.carEllipsoids);
            result.engineRevsMaximum.push_back(other.engineRevsMaximum);
        }
        result.file = std::make_shared<const AssetBytes>(bytes);
        result.checkpointTriggers = scene.checkpointTriggers;
        result.checkpointsPerLap = initialState.checkpointsTotal;
        result.laps = std::max(1u, initialState.totalLaps);
        result.carTriggerDistances = CarTriggerDistances::Prepare(scene);

        const std::vector<PhysicsSandboxInputEvent> canonicalInputs =
                Require(sandbox.ReadInputs(),
                        "reading canonical inputs for manual driving failed");
        std::vector<PhysicsSandboxInputEvent> fixedInputs =
                ViewerFixedInputs(canonicalInputs);
        PhysicsSandboxState manualStart = Require(
                sandbox.CaptureState(),
                "capturing manual-driving start state failed");
        result.manualRuntime = std::make_shared<ManualDriveRuntime>(
                std::move(sandbox),
                std::move(manualStart),
                std::move(fixedInputs),
                initialState,
                simulationHorizonMs);
        // This runtime becomes SharedMapScene::source, never a driven runtime.
        // The alias keeps its immutable sandbox alive even when a camera
        // outlives the map entry; each driver/preview still gets its own clone.
        const std::shared_ptr<const PhysicsSandbox> collision(result.manualRuntime,
                                                               &result.manualRuntime->sandbox);
        result.cameraResources = LoadCameraResources(
                packsDirectory, initialState.vehicleModel, scene, collision);
    } catch (const std::exception &exception) {
        result.error = QString::fromUtf8(exception.what());
    } catch (...) {
        result.error = QStringLiteral("Unexpected scenario viewer failure");
    }
    return result;
}

// A map loaded once and shared by every viewer that shows it (tabs on the
// same map, docs/TABS.md): its scene (meshes, materials, cameras) and the
// simulation the viewers' own ones are copied from. A viewer's simulations
// (driving, the input preview) are copies of it, which share the map's
// data; it is never run itself.
struct SharedMapScene {
    RaceViewerLoadResult scene;
    std::mutex cloneLock;
    // Published only after loading; shared by clone creation and read-only
    // camera collision queries, and never advanced by either.
    std::shared_ptr<const ManualDriveRuntime> source;
};

std::mutex gSharedMapScenesLock;
// Only worker threads wait on this one-key load. Other maps and searches taking
// an already-published scene never wait for heavy map construction.
struct InFlightMap {
    std::once_flag once;
    std::shared_ptr<SharedMapScene> scene;
    RaceViewerLoadResult failure;
};
struct SharedMapEntry {
    std::weak_ptr<SharedMapScene> scene;
    std::weak_ptr<InFlightMap> loading;
};
std::map<QString, SharedMapEntry> gSharedMapScenes;

std::shared_ptr<ManualDriveRuntime> CopyRuntime(SharedMapScene &shared) {
    const std::lock_guard<std::mutex> hold(shared.cloneLock);
    auto copy = forevervalidator::experimental::ClonePhysicsSandbox(shared.source->sandbox);
    if (!copy) return nullptr;
    return std::make_shared<ManualDriveRuntime>(std::move(copy).Value(), shared.source->initialState,
                                                shared.source->fixedInputs, shared.source->state,
                                                shared.source->simulationHorizonMs);
}

// A search on a map a viewer shows copies the viewer's simulation of it
// (searches/loaded_maps.h) instead of loading the map again.
[[maybe_unused]] const bool kSearchesCopyViewerMaps = [] {
    SetLoadedMapCopier([](const std::string &packs, const std::string &replay,
                          std::optional<std::uint32_t> seed)
                               -> std::optional<LoadedMapCopy> {
        const auto path = QString::fromStdString(replay);
        const auto key = SharedScenarioKey(QString::fromStdString(packs), path,
                                           seed ? QString::number(*seed) : QString(), ScenarioEpoch(path));
        std::shared_ptr<SharedMapScene> shared;
        {
            const std::lock_guard<std::mutex> hold(gSharedMapScenesLock);
            const auto found = gSharedMapScenes.find(key);
            if (found != gSharedMapScenes.end()) shared = found->second.scene.lock();
        }
        if (shared == nullptr || shared->source == nullptr) return std::nullopt;
        const std::lock_guard<std::mutex> hold(shared->cloneLock);
        auto copy = forevervalidator::experimental::ClonePhysicsSandbox(shared->source->sandbox);
        if (!copy) return std::nullopt;
        return LoadedMapCopy{std::move(copy).Value(), shared->scene.file};
    });
    return true;
}();

// The map as LoadMapData gives it, loaded once for every viewer on it.
RaceViewerLoadResult LoadSharedMapData(const QString &packsDirectory, const QString &replayPath,
                                       PhysicsBackend backend, std::uint32_t simulationHorizonMs,
                                       std::optional<std::uint32_t> validationSeed) {
    // the seed sets where the car starts: one shared simulation per seed
    const auto epoch = ScenarioEpoch(replayPath);
    const auto key = SharedScenarioKey(packsDirectory, replayPath,
                                       validationSeed ? QString::number(*validationSeed) : QString(), epoch);
    std::shared_ptr<SharedMapScene> shared;
    std::shared_ptr<InFlightMap> flight;
    {
        const std::lock_guard<std::mutex> hold(gSharedMapScenesLock);
        auto &entry = gSharedMapScenes[key];
        shared = entry.scene.lock();
        if (!shared) {
            flight = entry.loading.lock();
            if (!flight) {
                flight = std::make_shared<InFlightMap>();
                entry.loading = flight;
                for (auto it = gSharedMapScenes.begin(); it != gSharedMapScenes.end();) {
                    if (it->second.scene.expired() && it->second.loading.expired()) it = gSharedMapScenes.erase(it);
                    else ++it;
                }
            }
        }
    }
    if (!shared) {
        std::call_once(flight->once, [&] {
            auto loaded = LoadMapData(packsDirectory, replayPath, backend, simulationHorizonMs, validationSeed);
            if (!loaded.error.isEmpty() || !loaded.manualRuntime) {
                flight->failure = std::move(loaded);
                return;
            }
            auto completed = std::make_shared<SharedMapScene>();
            completed->source = std::move(loaded.manualRuntime);
            completed->scene = std::move(loaded);
            const std::lock_guard<std::mutex> hold(gSharedMapScenesLock);
            gSharedMapScenes[key].scene = completed;
            flight->scene = std::move(completed);
        });
        shared = flight->scene;
        if (!shared) return flight->failure;
    }
    RaceViewerLoadResult result = shared->scene;
    result.sourceEpoch = epoch;
    result.manualRuntime = CopyRuntime(*shared);
    result.previewRuntime = CopyRuntime(*shared);
    if (result.manualRuntime == nullptr) {
        result.error = QStringLiteral("copying the map's simulation failed");
        return result;
    }
    result.sharedScene = shared;
    return result;
}

std::shared_ptr<ManualDriveRuntime> LoadInputPreviewRuntime(
        const QString &packsDirectory,
        const QString &replayPath,
        PhysicsBackend backend,
        std::uint32_t simulationHorizonMs,
        std::optional<std::uint32_t> validationSeed) {
    static_cast<void>(backend);
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;

    const std::string replayPathUtf8 = replayPath.toUtf8().toStdString();
    const ReplayIdentity identity{replayPathUtf8};
    AssetSource source = Require(
            OpenInstalledPackDirectory(
                    packsDirectory.toUtf8().toStdString()),
            "opening Packs directory for input preview failed");
    AssetBytes bytes = Require(
            ReadReplayFileUtf8(replayPathUtf8, identity),
            "reading scenario for input preview failed");
    PhysicsSandboxOptions options;
    options.backend = ToForeverValidatorBackend(
            kAuxiliarySimulationBackend);
    options.tickDurationMs = kViewerTickDurationMs;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = simulationHorizonMs;
    options.validationSeed = validationSeed;
    PhysicsSandbox sandbox = Require(
            CreatePhysicsSandbox(std::move(source), options),
            "creating input preview sandbox failed");
    const PhysicsSandboxStateView initialState = Require(
            sandbox.LoadScenario({bytes.data(), bytes.size()}, identity),
            "loading scenario for input preview failed");
    std::vector<PhysicsSandboxInputEvent> fixedInputs = ViewerFixedInputs(
            Require(sandbox.ReadInputs(),
                    "reading canonical inputs for input preview failed"));
    PhysicsSandboxState initial = Require(
            sandbox.CaptureState(),
            "capturing input preview start state failed");
    return std::make_shared<ManualDriveRuntime>(
            std::move(sandbox),
            std::move(initial),
            std::move(fixedInputs),
            initialState,
            simulationHorizonMs);
}

QString FormatTime(qint64 milliseconds) {
    return QString::fromStdString(FormatFixedDurationMilliseconds(
            static_cast<std::uint64_t>(
                    std::max<qint64>(0, milliseconds))));
}

std::vector<RaceViewerFrame> ToViewerFrames(
        const std::vector<SearchTimelineFrame> &frames) {
    std::vector<RaceViewerFrame> result;
    result.reserve(frames.size());
    for (const SearchTimelineFrame &frame : frames) {
        RaceViewerFrame viewerFrame{
                frame.timeMs,
                QVector3D(frame.positionX,
                          frame.positionY,
                          frame.positionZ),
                QQuaternion(frame.rotationW,
                            frame.rotationX,
                            frame.rotationY,
                            frame.rotationZ).normalized(),
                frame.accelerate,
                frame.brake,
                frame.steering,
                frame.checkpointsCollected,
                frame.checkpointsTotal,
                frame.completedLaps,
                frame.totalLaps,
                frame.raceCompleted,
                frame.finishTimeMs,
                QVector3D(frame.linearSpeedX,
                          frame.linearSpeedY,
                          frame.linearSpeedZ),
                frame.signedSpeed,
                frame.turbo,
                frame.cameraFlightTransition,
                frame.burning,
                frame.gearChanged,
                frame.wheelContact,
                frame.wheelHasSurface,
                QVector3D(frame.cameraSupportUpX,
                          frame.cameraSupportUpY,
                          frame.cameraSupportUpZ),
                frame.stuntsScore};
        result.push_back(std::move(viewerFrame));
    }
    return result;
}

bool IsViewableTrajectory(
        const std::vector<RaceViewerFrame> &frames) {
    if (frames.empty() || frames.front().timeMs != 0) {
        return false;
    }
    std::int64_t previousTime = -1;
    for (const RaceViewerFrame &frame : frames) {
        if (frame.timeMs <= previousTime ||
            !std::isfinite(frame.position.x()) ||
            !std::isfinite(frame.position.y()) ||
            !std::isfinite(frame.position.z())) {
            return false;
        }
        previousTime = frame.timeMs;
    }
    return true;
}

RaceViewerFrame ToViewerFrame(const PhysicsSandboxStateView &state) {
    RaceViewerFrame frame{
            static_cast<std::int64_t>(state.timeMs),
            ToQt(state.car.position),
            QQuaternion(state.car.rotationW,
                        state.car.rotationX,
                        state.car.rotationY,
                        state.car.rotationZ).normalized(),
            state.accelerate,
            state.brake,
            state.steering,
            state.checkpointsCollected,
            state.checkpointsTotal,
            state.completedLaps,
            state.totalLaps,
            state.raceCompleted,
            state.finishTimeMs,
            ToQt(state.car.linearSpeed),
            state.car.signedSpeed,
            state.car.turbo,
            state.car.cameraFlightTransition,
            state.car.burning,
            state.car.gearChanged,
            state.car.wheelContact,
            state.car.wheelHasSurface,
            ToQt(state.car.cameraSupportUp),
            state.stuntsScore};
    frame.angularSpeed = ToQt(state.car.angularSpeed);
    frame.bodyAxes = {state.body.basisX, state.body.basisY, state.body.basisZ};
    frame.localSpeed = ToQt(state.car.localSpeed);
    frame.rpm = state.car.rpm;
    frame.turningRate = state.car.turningRate;
    frame.turboBoostFactor = state.car.turboBoostFactor;
    frame.gear = state.car.gear;
    frame.turboType = state.car.turboType;
    frame.burnoutPhase = static_cast<std::uint8_t>(state.car.burnoutPhase);
    frame.freeWheeling = state.car.freeWheeling;
    frame.lateralContact = state.car.lateralContact;
    frame.sliding = state.car.sliding;
    frame.wheelSliding = state.car.wheelSliding;
    frame.wheelSurface = state.car.wheelSurface;
    frame.wheelShapes = new RaceViewerWheelShapes(state.wheelShapes);
    frame.carSize = ToQt(state.carScale);
    frame.carNumber = state.carNumber;
    frame.blockClockMs = state.blockClockMs;
    return frame;
}

}  // namespace

PhysicsSandboxStateView ConditionStateOf(const RaceViewerFrame &frame) {
    PhysicsSandboxStateView state;
    state.timeMs = static_cast<std::uint64_t>(std::max<std::int64_t>(frame.timeMs, 0));
    state.tick = state.timeMs / kViewerTickDurationMs;
    const auto vector = [](const QVector3D &value) {
        return forevervalidator::Vector3{value.x(), value.y(), value.z()};
    };
    state.car.position = vector(frame.position);
    state.car.linearSpeed = vector(frame.linearSpeed);
    state.car.angularSpeed = vector(frame.angularSpeed);
    state.carScale = vector(frame.carSize);
    state.carNumber = frame.carNumber;
    state.blockClockMs = frame.blockClockMs;
    const auto &axes = frame.bodyAxes;
    if (axes[0].x != 0 || axes[0].y != 0 || axes[0].z != 0) {
        state.body = {axes[0], axes[1], axes[2], state.car.position};
    } else {
        // Imported/constructed display-only frames don't carry a native basis.
        state.body = {vector(frame.rotation.rotatedVector({1,0,0})), vector(frame.rotation.rotatedVector({0,1,0})),
                      vector(frame.rotation.rotatedVector({0,0,1})), state.car.position};
    }
    state.car.localSpeed = vector(frame.localSpeed);
    state.car.rotationX = frame.rotation.x();
    state.car.rotationY = frame.rotation.y();
    state.car.rotationZ = frame.rotation.z();
    state.car.rotationW = frame.rotation.scalar();
    state.car.wheelContact = frame.wheelContact;
    state.car.wheelSliding = frame.wheelSliding;
    state.car.wheelSurface = frame.wheelSurface;
    if (frame.wheelShapes) state.wheelShapes = frame.wheelShapes->values;
    state.car.freeWheeling = frame.freeWheeling;
    state.car.lateralContact = frame.lateralContact;
    state.car.sliding = frame.sliding;
    state.car.gear = frame.gear;
    state.car.rpm = frame.rpm;
    state.car.turningRate = frame.turningRate;
    state.car.turboType = frame.turboType;
    state.car.burnoutPhase = frame.burnoutPhase;
    state.car.turboBoostFactor = frame.turboBoostFactor;
    state.accelerate = frame.accelerate;
    state.brake = frame.brake;
    state.steering = frame.steering;
    state.checkpointsCollected = frame.checkpointsCollected;
    state.checkpointsTotal = frame.checkpointsTotal;
    state.completedLaps = frame.completedLaps;
    state.totalLaps = frame.totalLaps;
    state.raceCompleted = frame.raceCompleted;
    state.stuntsScore = frame.stuntsScore;
    return state;
}

namespace {

// `progress` (when given) receives the run as far as simulated, on this
// thread, while it goes on: at most every 200 ms and each time a quarter
// longer, so that showing them all costs a few times showing the whole.
RaceViewerInputPreviewResult BuildInputPreview(
        const QString &packsDirectory,
        const QString &replayPath,
        std::optional<std::uint32_t> validationSeed,
        PhysicsBackend backend,
        std::uint32_t simulationHorizonMs,
        const QString &script,
        float trajectoryRadius,
        std::shared_ptr<ManualDriveRuntime> runtime,
        const std::function<void(RaceViewerInputPreviewResult)> &progress = {}) {
    RaceViewerInputPreviewResult result;
    const auto canceled = []() {
        QThread *const thread = QThread::currentThread();
        return thread != nullptr && thread->isInterruptionRequested();
    };
    try {
        const InputScriptParseResult parsed =
                ParseInputScript(script.toStdString());
        if (!parsed || canceled()) {
            result.canceled = canceled();
            return result;
        }
        if (runtime == nullptr) {
            runtime = LoadInputPreviewRuntime(
                    packsDirectory,
                    replayPath,
                    backend,
                    simulationHorizonMs,
                    validationSeed);
        }
        result.runtime = runtime;
        if (canceled()) {
            result.canceled = true;
            return result;
        }

        InputScriptBaselineResult baseline = BuildInputScriptBaseline(
                runtime->fixedInputs,
                parsed.commands,
                kViewerTickDurationMs);
        if (!baseline) {
            return result;
        }
        ConvertKeyboardSteeringToAnalog(baseline.events);
        result.inputs = baseline.events;

        std::int64_t earliestChangedTimeMs =
                std::numeric_limits<std::int64_t>::max();
        std::size_t commonInputCount = std::min(
                runtime->simulatedInputs.size(), baseline.events.size());
        std::size_t firstChangedInput = 0u;
        while (firstChangedInput < commonInputCount &&
               SameInputEvent(runtime->simulatedInputs[firstChangedInput],
                              baseline.events[firstChangedInput])) {
            ++firstChangedInput;
        }
        if (firstChangedInput < runtime->simulatedInputs.size()) {
            earliestChangedTimeMs = std::min(
                    earliestChangedTimeMs,
                    static_cast<std::int64_t>(
                            runtime->simulatedInputs[firstChangedInput]
                                    .timeMs));
        }
        if (firstChangedInput < baseline.events.size()) {
            earliestChangedTimeMs = std::min(
                    earliestChangedTimeMs,
                    static_cast<std::int64_t>(
                            baseline.events[firstChangedInput].timeMs));
        }

        auto initial = runtime->sandbox.RestoreState(runtime->initialState);
        if (!initial) {
            result.error = QStringLiteral(
                                   "Updating the input preview failed: %1")
                                   .arg(SandboxErrorText(initial.Error()));
            return result;
        }
        auto resized = runtime->sandbox.SetSimulationHorizonMs(
                simulationHorizonMs);
        if (!resized) {
            result.error = QStringLiteral(
                                   "Updating the input preview failed: %1")
                                   .arg(SandboxErrorText(resized.Error()));
            return result;
        }
        initial = std::move(resized);

        std::size_t reusableSnapshotCount = 0u;
        for (std::size_t index = 0u; index < runtime->snapshots.size();
             ++index) {
            const ManualDriveRuntime::Snapshot &snapshot =
                    runtime->snapshots[index];
            const bool changedInputAlreadyApplied =
                    snapshot.timeMs != 0 &&
                    snapshot.timeMs >= earliestChangedTimeMs;
            if (snapshot.timeMs > simulationHorizonMs ||
                changedInputAlreadyApplied) {
                break;
            }
            reusableSnapshotCount = index + 1u;
        }
        std::vector<ManualDriveRuntime::Snapshot> snapshots;
        if (reusableSnapshotCount > 0u) {
            const ManualDriveRuntime::Snapshot &snapshot =
                    runtime->snapshots[reusableSnapshotCount - 1u];
            auto restored = runtime->sandbox.RestoreState(snapshot.state);
            if (!restored) {
                result.error = QStringLiteral(
                                       "Updating the input preview failed: %1")
                                       .arg(SandboxErrorText(restored.Error()));
                return result;
            }
            initial = std::move(restored);
            result.frames.assign(
                    runtime->simulatedFrames.begin(),
                    runtime->simulatedFrames.begin() +
                            static_cast<std::ptrdiff_t>(snapshot.frameCount));
            snapshots.assign(
                    runtime->snapshots.begin(),
                    runtime->snapshots.begin() +
                            static_cast<std::ptrdiff_t>(reusableSnapshotCount));
        }
        auto replaced = runtime->sandbox.ReplaceInputs(
                std::move(baseline.events));
        if (!replaced) {
            result.error = QStringLiteral(
                                   "Updating the input preview failed: %1")
                                   .arg(SandboxErrorText(replaced.Error()));
            return result;
        }

        PhysicsSandboxStateView state = initial.Value();
        const std::uint64_t remainingDuration =
                simulationHorizonMs > state.timeMs
                ? simulationHorizonMs - state.timeMs
                : 0u;
        const std::uint64_t maximumTicks =
                remainingDuration / kViewerTickDurationMs +
                (remainingDuration % kViewerTickDurationMs == 0u ? 0u : 1u);
        if (maximumTicks >= result.frames.max_size()) {
            throw std::length_error("trajectory contains too many ticks");
        }
        result.frames.reserve(
                result.frames.size() +
                static_cast<std::size_t>(maximumTicks) + 1u);
        if (result.frames.empty()) {
            result.frames.push_back(ToViewerFrame(state));
            auto captured = runtime->sandbox.CaptureState();
            if (!captured) {
                result.error = QStringLiteral(
                                       "Updating the input preview failed: %1")
                                       .arg(SandboxErrorText(captured.Error()));
                result.frames.clear();
                return result;
            }
            snapshots.emplace_back(
                    state.timeMs, result.frames.size(),
                    std::move(captured).Value());
        }
        auto lastProgress = std::chrono::steady_clock::now();
        std::size_t progressFrames = result.frames.size();
        for (std::uint64_t tick = 0u;
             tick < maximumTicks && state.timeMs < simulationHorizonMs &&
             !state.raceCompleted && !state.raceGivenUp;
             ++tick) {
            if (canceled()) {
                result.canceled = true;
                result.frames.clear();
                return result;
            }
            if (progress && tick % 64u == 0u && result.frames.size() >= 2u &&
                result.frames.size() * 4u >= progressFrames * 5u &&
                std::chrono::steady_clock::now() - lastProgress >= std::chrono::milliseconds(200)) {
                RaceViewerInputPreviewResult partial;
                partial.frames = result.frames;
                partial.inputs = result.inputs;
                partial.mesh = BuildTrajectoryMesh(partial.frames, trajectoryRadius);
                progressFrames = result.frames.size();
                if (!partial.mesh.vertices.isEmpty()) progress(std::move(partial));
                lastProgress = std::chrono::steady_clock::now();
            }
            auto advanced = runtime->sandbox.AdvanceTicks(1u);
            if (!advanced) {
                result.error = QStringLiteral(
                                       "Updating the input preview failed: %1")
                                       .arg(SandboxErrorText(
                                               advanced.Error()));
                result.frames.clear();
                return result;
            }
            state = advanced.Value();
            result.frames.push_back(ToViewerFrame(state));
            if (state.timeMs % 1000u == 0u) {
                auto captured = runtime->sandbox.CaptureState();
                if (!captured) {
                    result.error = QStringLiteral(
                                           "Updating the input preview failed: %1")
                                           .arg(SandboxErrorText(
                                                   captured.Error()));
                    result.frames.clear();
                    return result;
                }
                snapshots.emplace_back(
                        state.timeMs, result.frames.size(),
                        std::move(captured).Value());
            }
        }
        if (canceled()) {
            result.canceled = true;
            result.frames.clear();
            return result;
        }
        runtime->simulatedInputs = result.inputs;
        runtime->simulatedFrames = result.frames;
        runtime->snapshots = std::move(snapshots);
        runtime->simulationHorizonMs = simulationHorizonMs;
        result.mesh = BuildTrajectoryMesh(
                result.frames, trajectoryRadius);
        if (result.mesh.vertices.isEmpty()) {
            result.error = QStringLiteral(
                    "The input preview produced no viewable path.");
            result.frames.clear();
        }
    } catch (const std::exception &exception) {
        result.error = QStringLiteral("Updating the input preview failed: %1")
                               .arg(QString::fromUtf8(exception.what()));
        result.frames.clear();
    } catch (...) {
        result.error = QStringLiteral(
                "Updating the input preview failed unexpectedly.");
        result.frames.clear();
    }
    return result;
}

// Another replay's run, as the game plays it, for the comparison car.
struct ComparisonBuild {
    QString error;
    QString mapKey;
    std::vector<RaceViewerFrame> frames;
};

// Source tickets exposed to a chooser must never collide across two tabs
// that happen to have loaded the same map the same number of times.
std::uint64_t NextComparisonGeneration() {
    static std::atomic_uint64_t generation{0};
    return generation.fetch_add(1, std::memory_order_relaxed) + 1;
}

// The longest run a comparison replay plays (one hour).
constexpr std::uint64_t kComparisonLimitMs = 3600000u;

ComparisonBuild BuildComparison(const QString &packsDirectory,
                                const QString &replayPath) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    ComparisonBuild result;
    try {
        const std::string replayPathUtf8 = replayPath.toUtf8().toStdString();
        const ReplayIdentity identity{replayPathUtf8};
        AssetSource source = Require(
                OpenInstalledPackDirectory(packsDirectory.toUtf8().toStdString()),
                "opening the Packs directory failed");
        AssetBytes bytes = Require(ReadReplayFileUtf8(replayPathUtf8, identity),
                                   "reading the replay failed");
        PhysicsSandboxOptions options;
        options.backend = ToForeverValidatorBackend(kAuxiliarySimulationBackend);
        options.tickDurationMs = kViewerTickDurationMs;
        options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
        options.simulationHorizonMs = static_cast<std::uint32_t>(kComparisonLimitMs);
        PhysicsSandbox sandbox = Require(CreatePhysicsSandbox(std::move(source), options),
                                         "creating its sandbox failed");
        PhysicsSandboxStateView state = Require(
                sandbox.LoadScenario({bytes.data(), bytes.size()}, identity),
                "loading the replay failed");
        result.mapKey = MapKey(Require(sandbox.ReadScene(), "reading its map failed"));
        // the replay's own inputs, as File > Extract inputs reads them and the
        // base inputs are played, until the finish or a few seconds after the
        // last one
        const InputScriptParseResult parsed = ParseInputScript(
                ExtractReplayInputScript(packsDirectory.toUtf8().toStdString(), replayPathUtf8));
        if (!parsed) throw std::runtime_error("its inputs could not be read");
        InputScriptBaselineResult baseline = BuildInputScriptBaseline(
                ViewerFixedInputs(Require(sandbox.ReadInputs(), "reading its inputs failed")),
                parsed.commands, kViewerTickDurationMs);
        if (!baseline) throw std::runtime_error("its inputs could not be played");
        ConvertKeyboardSteeringToAnalog(baseline.events);
        std::uint64_t lastInputMs = 0u;
        for (const SandboxInputEvent &event : baseline.events) {
            lastInputMs = std::max<std::uint64_t>(lastInputMs, static_cast<std::uint64_t>(
                    std::max<std::int64_t>(0, event.timeMs)));
        }
        Require(sandbox.ReplaceInputs(std::move(baseline.events)), "playing its inputs failed");
        const std::uint64_t endMs = std::min(lastInputMs + 5000u, kComparisonLimitMs);
        result.frames.push_back(ToViewerFrame(state));
        while (state.timeMs < endMs && !state.raceCompleted && !state.raceGivenUp) {
            if (QThread::currentThread()->isInterruptionRequested()) {
                result.frames.clear();
                return result;
            }
            state = Require(sandbox.AdvanceTicks(1u), "playing the replay failed");
            result.frames.push_back(ToViewerFrame(state));
        }
    } catch (const std::exception &exception) {
        result.error = QString::fromUtf8(exception.what());
        result.frames.clear();
    }
    return result;
}

// An input script's run on a map, as the comparison car plays one.
ComparisonBuild BuildScriptRun(const QString &packsDirectory, const QString &scenarioPath,
                               std::optional<std::uint32_t> validationSeed, const QString &inputScript,
                               std::uint64_t limitMs, std::optional<std::uint64_t> comparisonExtentMs = {}, size_t maxRetainedFrames = 0) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    ComparisonBuild result;
    try {
        const InputScriptParseResult parsed = ParseInputScript(inputScript.toStdString());
        if (!parsed) throw std::runtime_error(*parsed.error);
        if (comparisonExtentMs && parsed.commands.empty())
            throw std::runtime_error("The script contains no driving inputs.");
        const std::string pathUtf8 = scenarioPath.toUtf8().toStdString();
        const ReplayIdentity identity{pathUtf8};
        AssetSource source = Require(
                OpenInstalledPackDirectory(packsDirectory.toUtf8().toStdString()),
                "opening the Packs directory failed");
        AssetBytes bytes = Require(ReadReplayFileUtf8(pathUtf8, identity), "reading the map failed");
        PhysicsSandboxOptions options;
        options.backend = ToForeverValidatorBackend(kAuxiliarySimulationBackend);
        options.tickDurationMs = kViewerTickDurationMs;
        options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
        options.simulationHorizonMs = static_cast<std::uint32_t>(std::min(limitMs, kComparisonLimitMs));
        options.validationSeed = validationSeed;
        PhysicsSandbox sandbox = Require(CreatePhysicsSandbox(std::move(source), options),
                                         "creating its sandbox failed");
        PhysicsSandboxStateView state = Require(
                sandbox.LoadScenario({bytes.data(), bytes.size()}, identity), "loading the map failed");
        result.mapKey = MapKey(Require(sandbox.ReadScene(), "reading its map failed"));
        InputScriptBaselineResult baseline = BuildInputScriptBaseline(
                ViewerFixedInputs(Require(sandbox.ReadInputs(), "reading its inputs failed")),
                parsed.commands, kViewerTickDurationMs);
        if (!baseline) throw std::runtime_error(*baseline.error);
        ConvertKeyboardSteeringToAnalog(baseline.events);
        std::uint64_t lastInputMs = 0u;
        for (const SandboxInputEvent &event : baseline.events) {
            lastInputMs = std::max<std::uint64_t>(lastInputMs, static_cast<std::uint64_t>(
                    std::max<std::int64_t>(0, event.timeMs)));
        }
        Require(sandbox.ReplaceInputs(std::move(baseline.events)), "playing its inputs failed");
        // A held control can keep driving well past the last input. A user
        // comparison covers at least the current timeline/search horizon.
        const std::uint64_t endMs = std::min({std::max(lastInputMs + 5000u, comparisonExtentMs.value_or(0u)),
                                              kComparisonLimitMs, limitMs});
        result.frames.push_back(ToViewerFrame(state));
        while (state.timeMs < endMs && !state.raceCompleted && !state.raceGivenUp) {
            if (maxRetainedFrames && result.frames.size() >= maxRetainedFrames)
                throw std::runtime_error("This comparison is too long to retain for Undo.");
            if (QThread::currentThread()->isInterruptionRequested()) {
                result.frames.clear();
                return result;
            }
            state = Require(sandbox.AdvanceTicks(1u), "playing the inputs failed");
            result.frames.push_back(ToViewerFrame(state));
        }
    } catch (const std::exception &exception) {
        result.error = QString::fromUtf8(exception.what());
        result.frames.clear();
    }
    return result;
}

void AppendCheckpointTransitions(
        std::vector<RaceViewerSplit> &splits,
        std::uint32_t previousCheckpointCount,
        const RaceViewerFrame &frame) {
    for (std::uint64_t index =
                 static_cast<std::uint64_t>(
                         previousCheckpointCount) + 1u;
         index <= static_cast<std::uint64_t>(
                          frame.checkpointsCollected);
         ++index) {
        splits.push_back({
                static_cast<std::uint32_t>(index),
                frame.timeMs,
                false});
    }
    if (frame.raceCompleted &&
        std::none_of(
                splits.cbegin(),
                splits.cend(),
                [](const RaceViewerSplit &split) {
                    return split.isFinish;
                })) {
        splits.push_back({
                0u,
                frame.finishTimeMs.has_value()
                        ? static_cast<std::int64_t>(*frame.finishTimeMs)
                        : frame.timeMs,
                true,
                frame.finishTimeMs.has_value()});
    }
}

std::vector<RaceViewerSplit> BuildCheckpointSplits(
        const std::vector<RaceViewerFrame> &frames) {
    std::vector<RaceViewerSplit> splits;
    std::uint32_t checkpointCount = 0u;
    for (const RaceViewerFrame &frame : frames) {
        AppendCheckpointTransitions(splits, checkpointCount, frame);
        checkpointCount =
                std::max(checkpointCount, frame.checkpointsCollected);
    }
    return splits;
}

void UpdateRunPose(RaceViewerRun &run, double timeMs) {
    // A run waiting for its first frame keeps its last pose; the world origin
    // is usually far outside the map.
    if (run.frames.empty()) {
        return;
    }
    const auto upper = std::lower_bound(
            run.frames.begin(),
            run.frames.end(),
            timeMs,
            [](const RaceViewerFrame &frame, double time) {
                return static_cast<double>(frame.timeMs) < time;
            });
    if (upper == run.frames.begin()) {
        run.position = upper->position;
        run.rotation = upper->rotation;
        run.carSize = upper->carSize;
        run.carNumber = upper->carNumber;
        return;
    }
    if (upper == run.frames.end()) {
        run.position = run.frames.back().position;
        run.rotation = run.frames.back().rotation;
        run.carSize = run.frames.back().carSize;
        run.carNumber = run.frames.back().carNumber;
        return;
    }
    const RaceViewerFrame &after = *upper;
    const RaceViewerFrame &before = *(upper - 1);
    const qint64 interval = after.timeMs - before.timeMs;
    const float blend = interval > 0
            ? static_cast<float>((timeMs - static_cast<double>(before.timeMs)) /
                                 static_cast<double>(interval))
            : 0.0f;
    run.position = before.position * (1.0f - blend) +
            after.position * blend;
    run.rotation = QQuaternion::slerp(
            before.rotation, after.rotation, blend);
    run.carSize = blend < 1.0f ? before.carSize : after.carSize;
    run.carNumber = blend < 1.0f ? before.carNumber : after.carNumber;
}

// The same map can be named in several ways (relative, "..", Windows
// backslashes). Comparing these raw strings made every search result look
// like it belonged to another map and reloaded it, wiping the cars.
QString CanonicalMapPath(const QString &path) {
    return path.isEmpty() ? path : QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

// One color per restart, stable for the whole search.
QColor ImprovementColor(std::uint64_t restartNumber) {
    static constexpr std::array<const char *, 12> colors{
            "#ffb84d", "#77cfa1", "#e88ac4", "#80b9f0",
            "#d5cf6b", "#b695e7", "#f18b75", "#70d1d0",
            "#c7a369", "#a9d879", "#de84a0", "#92a9ed"};
    return QColor(QLatin1String(colors[restartNumber % colors.size()]));
}

// Upper bound of what one improvement preview keeps: its frames (for the
// car pose) and its colored line vertices.
std::size_t ImprovementPreviewBytes(std::size_t frameCount) {
    return frameCount * sizeof(RaceViewerFrame) +
            std::max<std::size_t>(6u, frameCount == 0u ? 0u : (frameCount - 1u) * 2u) *
                    sizeof(TrajectoryVertex);
}

}  // namespace

void ReadMapAgainIfFilesWereMissing(const QString &replayPath) {
    const QString path = CanonicalMapPath(replayPath);
    bool missing = false;
    {
        const std::lock_guard<std::mutex> hold(gSharedMapScenesLock);
        for (const auto &[key, entry] : gSharedMapScenes) {
            const std::shared_ptr<SharedMapScene> shared = entry.scene.lock();
            missing |= shared != nullptr && shared->scene.filesMissing &&
                       CanonicalMapPath(shared->scene.replayPath) == path;
        }
    }
    if (missing) ScenarioEpoch(replayPath, true);
}

struct RaceViewerController::PreviewSplitWork {
    struct Hit {
        QString name;
        double timeMs;
        bool shape;
        std::optional<double> deltaMs;
    };
    QTimer timer;
    QFutureWatcher<std::vector<Hit>> watcher;
    QMetaObject::Connection triggerStore;
    QString mapKey;
    std::vector<Hit> hits;
    QVariantList visibleRows;
    std::shared_ptr<std::atomic_bool> cancel;
    std::uint64_t revision = 0u;
    std::uint64_t launched = 0u;
    std::size_t visibleCheckpoints = 0u;
    std::size_t visibleTriggers = 0u;
    bool enabled = false;
    bool inFlight = false;
};

QString RaceViewerController::replayVerdictLabel() const {
    if (!loaded_) return {};
    const app::ReplayVerdicts &verdicts = app::ReplayVerdicts::Instance();
    if (verdicts.checking(loadedPacksDirectory_, loadedReplayPath_)) return tr("Checking the replay…");
    return app::ReplayVerdictLabel(verdicts.report(loadedPacksDirectory_, loadedReplayPath_));
}

QString RaceViewerController::replayVerdictText() const {
    if (!loaded_) return {};
    return app::ReplayVerdictText(
            app::ReplayVerdicts::Instance().report(loadedPacksDirectory_, loadedReplayPath_));
}

RaceViewerController::RaceViewerController(QObject *parent)
    : QObject(parent), simulationDebugger_(this) {
    comparisonSerial_ = NextComparisonGeneration();
    connect(this,&RaceViewerController::selectedRunChanged,this,[this]{jumps_.clear();});
    connect(&app::ReplayVerdicts::Instance(), &app::ReplayVerdicts::changed, this,
            &RaceViewerController::replayVerdictChanged);
    connect(this, &RaceViewerController::selectedRunChanged, this, &RaceViewerController::schedulePreviewSplits);
    connect(this, &RaceViewerController::timelineChanged, this, &RaceViewerController::schedulePreviewSplits);
    connect(this, &RaceViewerController::comparisonChanged, this, &RaceViewerController::schedulePreviewSplits);
    connect(this, &RaceViewerController::sceneChanged, this, &RaceViewerController::schedulePreviewSplits);
    connect(this, &RaceViewerController::timeChanged, this, &RaceViewerController::moveBlocks);
    connect(this, &RaceViewerController::timeChanged, this, [this] {
        notifyPreviewSplitRows(false);
    });
    // The opt-in live best car was removed; drop its stale preference.
    app::AppSettings::Instance().remove(QStringLiteral("viewer/liveBestUpdates"));
    ViewerShared &shared = ViewerShared::Instance();
    shared.load(DefaultTelemetryScript(), LegacyTelemetryScript());
    connect(&shared.gamepad(), &GamepadInput::sample, this, [this](int steering, bool accelerate, bool brake) {
        if (active_) setGamepadInput(steering, accelerate, brake);
    });
    connect(&shared, &ViewerShared::visualStylesChanged, this,
            [this](const QString &id, const QString &property) {
                ++visualStyleRevision_;
                emit visualStylesChanged();
                if (id.isEmpty()) {
                    refreshStyledTrajectory(QStringLiteral("best"));
                    refreshStyledTrajectory(QStringLiteral("preview"));
                    refreshStyledTrajectory(QStringLiteral("comparison"));
                } else if (property == QLatin1String("width") &&
                           (id == QLatin1String("trajectory:best") ||
                            id == QLatin1String("trajectory:preview") ||
                            id == QLatin1String("trajectory:comparison"))) {
                    refreshStyledTrajectory(id.mid(QStringLiteral("trajectory:").size()));
                }
            });
    connect(&shared, &ViewerShared::telemetryScriptChanged, this, &RaceViewerController::telemetryScriptChanged);
    cameraPreset_ = std::clamp(
            app::AppSettings::Instance().value(
                    QStringLiteral("viewer/cameraPreset"), 1).toInt(),
            1, 3);
    playbackTimer_.setInterval(5);
    playbackTimer_.setTimerType(Qt::PreciseTimer);
    connect(&playbackTimer_,
            &QTimer::timeout,
            this,
            &RaceViewerController::advancePlayback);
    manualDriveTimer_.setInterval(5);
    manualDriveTimer_.setTimerType(Qt::PreciseTimer);
    connect(&manualDriveTimer_,
            &QTimer::timeout,
            this,
            &RaceViewerController::advanceManualDrive);
    liveBestTimer_.setSingleShot(true);
    liveBestTimer_.setInterval(250);
    connect(&liveBestTimer_, &QTimer::timeout, this, &RaceViewerController::showLiveBest);
    rewindTimer_.setInterval(5);
    rewindTimer_.setTimerType(Qt::PreciseTimer);
    connect(&rewindTimer_, &QTimer::timeout, this, [this]() {
        const double back = static_cast<double>(rewindClock_.elapsed()) *
                playbackSpeed_;
        const qint64 target = std::max<qint64>(
                0, rewindStartMs_ - static_cast<qint64>(std::llround(back)));
        setTimeMs(target);
        if (target == 0) {
            rewindTimer_.stop();
        }
    });
    connect(&simulationDebugger_,
            &SimulationDebuggerModel::frameProduced,
            this,
            &RaceViewerController::appendSimulationDebuggerFrame);
    connect(&simulationDebugger_,
            &SimulationDebuggerModel::stateChanged,
            this,
            [this]() {
                if (simulationDebugger_.active()) {
                    setPlaying(simulationDebugger_.running());
                } else if (selectedRunId_ == QStringLiteral("debug")) {
                    setPlaying(false);
                }
            });
    connect(&simulationDebugger_,
            &SimulationDebuggerModel::sessionFinished,
            this,
            [this]() {
                setPlaying(false);
                // It ended before its first tick: back to the inputs (a new
                // session about to start keeps the run it fills).
                if (!simulationDebugger_.startPending()) discardEmptyDebugRun();
                setStatusText(simulationDebugger_.statusText());
            });

    const std::vector<ViewerTriangle> ellipsoidTriangles =
            UnitEllipsoidTriangles();
    ellipsoidFilledGeometries_.reserve(kCarPaletteCount);
    for (int palette = 0; palette < kCarPaletteCount; ++palette) {
        const RaceViewerMeshBuffers ellipsoid =
                BuildMeshBuffers(ellipsoidTriangles, -2);
        auto geometry = std::make_unique<RaceGeometry>();
        geometry->setMesh(
                ellipsoid.filled,
                static_cast<int>(sizeof(FilledVertex)),
                QQuick3DGeometry::PrimitiveType::Triangles,
                true,
                ellipsoid.boundsMin,
                ellipsoid.boundsMax);
        if (palette == 0) {
            ellipsoidWireGeometry_.setMesh(
                    ellipsoid.wire,
                    static_cast<int>(sizeof(WireVertex)),
                    QQuick3DGeometry::PrimitiveType::Lines,
                    false,
                    ellipsoid.boundsMin,
                    ellipsoid.boundsMax);
        }
        ellipsoidFilledGeometries_.push_back(std::move(geometry));
    }
}

RaceViewerController::~RaceViewerController() {
    if (previewSplitWork_) {
        previewSplitWork_->enabled = false;
        previewSplitWork_->timer.stop();
        if (previewSplitWork_->cancel)
            previewSplitWork_->cancel->store(true, std::memory_order_relaxed);
    }
    playbackTimer_.stop();
    manualDriveTimer_.stop();
    simulationDebugger_.stopSession();
    waitForInputPreviewWorker();
    waitForStoredRunWorker();
    waitForOutlineWorker();
    waitForComparisonWorker();
    waitForWorker();
}

void RaceViewerController::requestShutdown() {
    if (shuttingDown_) return;
    shuttingDown_ = true;
    setPreviewSplitsEnabled(false);
    endSearchPreview();
    pause();
    stopManualDrive();
    manualDriveTimer_.stop();
    simulationDebugger_.stopSession();
    queuedMapLoad_.reset();
    pendingRun_.reset();
    pendingImprovements_.clear();
    ++loadSerial_;
    cancelInputPreviewBuild();
    cancelStoredRunRebuilds();
    if (comparisonThread_ != nullptr) comparisonThread_->requestInterruption();
    if (workerThread_ != nullptr) workerThread_->requestInterruption();
    pendingOutline_.reset();
    if (outlineThread_ != nullptr) outlineThread_->requestInterruption();
}

bool RaceViewerController::shutdownReady() const {
    return shutdownPending().isEmpty();
}

QStringList RaceViewerController::shutdownPending() const {
    QStringList pending;
    const std::pair<QThread *, const char *> threads[] = {
            {workerThread_, "loading the map"}, {inputPreviewThread_, "the inputs' preview"},
            {storedRunThread_, "a stored run"}, {comparisonThread_, "the comparison run"},
            {outlineThread_, "the map's outline"}};
    for (const auto &[thread, what] : threads)
        if (thread != nullptr && thread->isRunning()) pending << QString::fromLatin1(what);
    if (!simulationDebugger_.shutdownReady()) pending << QStringLiteral("the simulation debugger");
    return pending;
}

QQuick3DGeometry *RaceViewerController::trackFilledGeometry() {
    return &trackFilledGeometry_;
}

QQuick3DGeometry *RaceViewerController::trackWireGeometry() {
    return &trackWireGeometry_;
}

std::shared_ptr<const TrackWire> RaceViewerController::trackWire() const {
    auto wire = std::make_shared<TrackWire>();
    wire->packsDirectory = loadedPacksDirectory_;
    wire->lookKey = loadedLookKey_;
    wire->mapFile = mapFile_;
    if (!trackWireGeometry_.indexData().isEmpty())
        wire->parts.push_back({0u, trackWireGeometry_.vertexData(), trackWireGeometry_.indexData()});
    for (const MovingTrackPart &part : movingTrack_) {
        if (part.wire == nullptr || part.wire->indexData().isEmpty()) continue;
        wire->parts.push_back({static_cast<std::uint32_t>(part.motion + 1u), part.wire->vertexData(),
                               part.wire->indexData()});
    }
    return wire;
}

QVariantList RaceViewerController::movingTrackParts() const {
    QVariantList parts;
    for (const MovingTrackPart &part : movingTrack_) {
        parts.append(QVariantMap{{QStringLiteral("filled"), QVariant::fromValue(static_cast<QObject *>(part.filled.get()))},
                                 {QStringLiteral("wire"), QVariant::fromValue(static_cast<QObject *>(part.wire.get()))},
                                 {QStringLiteral("place"), QVariant::fromValue(static_cast<QObject *>(part.place.get()))}});
    }
    return parts;
}

void RaceViewerController::setMovingTrack(std::vector<MovingTrackMesh> meshes) {
    // (the view lets go of the old ones once it reads the new list)
    for (MovingTrackPart &part : movingTrack_) {
        part.filled.release()->deleteLater();
        part.wire.release()->deleteLater();
        part.place.release()->deleteLater();
    }
    movingTrack_.clear();
    for (MovingTrackMesh &mesh : meshes) {
        MovingTrackPart part;
        part.motion = mesh.motion;
        part.passable = std::move(mesh.passable);
        part.filled = std::make_unique<RaceGeometry>();
        part.filled->setMesh(std::move(mesh.mesh.filled), static_cast<int>(sizeof(FilledVertex)),
                             QQuick3DGeometry::PrimitiveType::Triangles, true, mesh.mesh.boundsMin, mesh.mesh.boundsMax);
        part.wire = std::make_unique<RaceGeometry>();
        part.wire->setIndexedLines(std::move(mesh.mesh.wire), std::move(mesh.mesh.wireIndices), mesh.mesh.boundsMin,
                                   mesh.mesh.boundsMax);
        part.place = std::make_unique<MovingBlockPlace>();
        for (QObject *const object : {static_cast<QObject *>(part.filled.get()), static_cast<QObject *>(part.wire.get()),
                                      static_cast<QObject *>(part.place.get())}) {
            QQmlEngine::setObjectOwnership(object, QQmlEngine::CppOwnership);
        }
        movingTrack_.push_back(std::move(part));
    }
    moveBlocks();
}

// The moving parts to where they are at the race time shown.
void RaceViewerController::moveBlocks() {
    for (const MovingTrackPart &part : movingTrack_) {
        part.place->moveTo(forevervalidator::experimental::BlockMotionTransform(
                movingBlocks_.blockMotions[part.motion], blockClockMs()));
    }
}

std::uint32_t RaceViewerController::blockClockMs() const {
    return forevervalidator::experimental::BlockMotionClock(
            movingBlocks_, static_cast<std::int32_t>(std::floor(presentationMs_)));
}

// The trigger's triangles where they are at the race time shown.
std::vector<PhysicsSandboxCollisionTriangle> RaceViewerController::trianglesAt(
        const PhysicsSandboxCheckpointTrigger &trigger, std::uint32_t clockMs) const {
    std::vector<PhysicsSandboxCollisionTriangle> triangles = trigger.triangles;
    if (trigger.blockMotion < 0) return triangles;
    MovingBlockPlace place;
    place.moveTo(forevervalidator::experimental::BlockMotionTransform(
            movingBlocks_.blockMotions[static_cast<std::size_t>(trigger.blockMotion)], clockMs));
    for (PhysicsSandboxCollisionTriangle &triangle : triangles) {
        for (forevervalidator::Vector3 *const corner : {&triangle.a, &triangle.b, &triangle.c}) {
            const QVector3D moved = place.map(ToQt(*corner));
            *corner = {moved.x(), moved.y(), moved.z()};
        }
    }
    return triangles;
}

void RaceViewerController::setWireframeShown(bool value) {
    if (wireframeShown_ == value) return;
    wireframeShown_ = value;
    emit wireframeShownChanged();
    if (value && !trackWireMade_) buildTrackWire();
}

void RaceViewerController::setStadiumSphereShown(bool value) {
    if (stadiumSphereShown_ == value) return;
    stadiumSphereShown_ = value;
    emit stadiumSphereShownChanged();
    // (made again with or without it: only a Stadium map's changes)
    if (stadium_ && trackWireMade_) buildTrackWire();
}

// The map's wire, from its triangles (the filled mesh's corners), off the
// window's thread: on a large map it takes seconds, so only once the
// Wireframe view shows.
void RaceViewerController::buildTrackWire() {
    const QByteArray corners = trackFilledGeometry_.vertexData();
    if (corners.isEmpty()) return;
    trackWireMade_ = true;
    const int generation = ++trackWireGeneration_;
    const QVector3D boundsMin = sceneBoundsMin_;
    const QVector3D boundsMax = sceneBoundsMax_;
    const bool withoutSphere = stadium_ && !stadiumSphereShown_;
    QPointer<RaceViewerController> self(this);
    QThread *const thread = app::NewBackgroundThread("the map's wire", [self, generation, corners,
                                                                          boundsMin, boundsMax, withoutSphere] {
        auto buffers = std::make_shared<RaceViewerMeshBuffers>();
        BuildHeatWire(reinterpret_cast<const FilledVertex *>(corners.constData()),
                      static_cast<std::size_t>(corners.size()) / (3u * sizeof(FilledVertex)),
                      *buffers, withoutSphere);
        QMetaObject::invokeMethod(qApp, [self, generation, buffers, boundsMin, boundsMax] {
            if (self == nullptr || generation != self->trackWireGeneration_) return;
            self->trackWireGeometry_.setIndexedLines(std::move(buffers->wire), std::move(buffers->wireIndices),
                                                     boundsMin, boundsMax);
            emit self->trackWireChanged();
        }, Qt::QueuedConnection);
    });
    thread->start();
}

QQuick3DGeometry *RaceViewerController::ellipsoidFilledGeometry() {
    return ellipsoidFilledGeometries_.front().get();
}

QQuick3DGeometry *RaceViewerController::selectedEllipsoidFilledGeometry() {
    return ellipsoidFilledGeometryForRun(selectedRunColorIndex());
}

QVariantList RaceViewerController::ellipsoidFilledGeometries() const {
    QVariantList geometries;
    geometries.reserve(
            static_cast<qsizetype>(ellipsoidFilledGeometries_.size()));
    for (const auto &geometry : ellipsoidFilledGeometries_) {
        geometries.push_back(QVariant::fromValue(
                static_cast<QObject *>(geometry.get())));
    }
    return geometries;
}

QQuick3DGeometry *RaceViewerController::ellipsoidWireGeometry() {
    return &ellipsoidWireGeometry_;
}

WhiteboardModel *RaceViewerController::whiteboard() {
    return &ViewerShared::Instance().whiteboard();
}

GamepadInput *RaceViewerController::gamepad() {
    return &ViewerShared::Instance().gamepad();
}

void RaceViewerController::setActive(bool value) {
    if (active_ == value) return;
    active_ = value;
    if (!active_) invalidateComparisonSource();
    if (active_) {
        simulationDebugger_.reloadSaved();
        if (loaded_) ViewerShared::Instance().whiteboard().setMapIdentity(loadedMapKey_, loadedMapName_);
    } else {
        releaseManualInputs();
        cancelRewind();
        if (playing_) pause();
        if (simulationDebugger_.active()) stopSimulationDebugger();
    }
    emit activeChanged();
}

SimulationDebuggerModel *RaceViewerController::simulationDebugger() {
    return &simulationDebugger_;
}

QVariantList RaceViewerController::carEllipsoids() const {
    return cars_.value(0).toList();
}

QVariantList RaceViewerController::cars() const {
    return cars_;
}

bool RaceViewerController::localHasCheckpointCollisionDistance(int checkpoint) const {
    // Map slots from 0, as the race view numbers them, not the order the car
    // takes them in (CarTriggerDistances::kAnyCheckpoint: any of them).
    return (checkpoint == CarTriggerDistances::kAnyCheckpoint || (checkpoint >= 0 && checkpoint <= 1023)) &&
            carTriggerDistances_ && carTriggerDistances_->Has(checkpoint);
}

QVariantList RaceViewerController::checkpointTriggers() const {
    QVariantList result;
    for (const auto &trigger : checkpointTriggers_) {
        if (trigger.triangles.empty()) continue;
        QVector3D minimum(std::numeric_limits<float>::max(),
                          std::numeric_limits<float>::max(),
                          std::numeric_limits<float>::max());
        QVector3D maximum = -minimum;
        for (const auto &triangle : trianglesAt(trigger, blockClockMs())) {
            for (const auto &vertex : {triangle.a, triangle.b, triangle.c}) {
                const QVector3D point = ToQt(vertex);
                minimum = QVector3D(std::min(minimum.x(), point.x()),
                                    std::min(minimum.y(), point.y()),
                                    std::min(minimum.z(), point.z()));
                maximum = QVector3D(std::max(maximum.x(), point.x()),
                                    std::max(maximum.y(), point.y()),
                                    std::max(maximum.z(), point.z()));
            }
        }
        QVariantMap item;
        item.insert(QStringLiteral("finish"),
                    trigger.role != forevervalidator::experimental::
                                            PhysicsSandboxCheckpointTriggerRole::
                                                    Checkpoint);
        item.insert(QStringLiteral("slot"),
                    static_cast<int>(trigger.checkpointSlot));
        item.insert(QStringLiteral("center"), (minimum + maximum) * 0.5f);
        item.insert(QStringLiteral("top"),
                    QVector3D((minimum.x() + maximum.x()) * 0.5f, maximum.y(),
                              (minimum.z() + maximum.z()) * 0.5f));
        result.push_back(item);
    }
    return result;
}

double RaceViewerController::distanceToTrigger(
        const QString &target, int slot, const QVector3D &position,
        const QQuaternion &rotation) const {
    RaceViewerFrame now;
    now.position = position;
    now.rotation = rotation;
    now.carSize = carSize_;
    now.carNumber = carNumber_;
    now.blockClockMs = blockClockMs();
    return distanceToTrigger(target, slot, now);
}

double RaceViewerController::distanceToTrigger(
        const QString &target, int slot, const RaceViewerFrame &frame,
        const std::vector<std::uint32_t> &taken, std::uint32_t *nearest) const {
    if (frame.carNumber >= carShapes_.size()) return std::numeric_limits<double>::infinity();
    const QVector3D &position = frame.position;
    const QQuaternion &rotation = frame.rotation;
    forevervalidator::experimental::PhysicsSandboxCarState car;
    car.position = {position.x(), position.y(), position.z()};
    car.rotationX = rotation.x();
    car.rotationY = rotation.y();
    car.rotationZ = rotation.z();
    car.rotationW = rotation.scalar();
    const bool finish = target == QStringLiteral("finish");
    double best = std::numeric_limits<double>::infinity();
    const auto isTaken = [&](const auto &trigger) {
        return std::find(taken.begin(), taken.end(), trigger.checkpointSlot) != taken.end();
    };
    const bool anyOpen = !finish && slot < 0 && !taken.empty() &&
            std::any_of(checkpointTriggers_.begin(), checkpointTriggers_.end(), [&](const auto &trigger) {
                return trigger.role == forevervalidator::experimental::PhysicsSandboxCheckpointTriggerRole::Checkpoint &&
                       !isTaken(trigger);
            });
    for (const auto &trigger : checkpointTriggers_) {
        if (anyOpen && isTaken(trigger)) continue;
        const bool finishLine =
                trigger.role != forevervalidator::experimental::
                                        PhysicsSandboxCheckpointTriggerRole::Checkpoint;
        // A negative slot is any checkpoint.
        if (finish ? !finishLine
                   : finishLine ||
                             (slot >= 0 &&
                              trigger.checkpointSlot !=
                                      static_cast<std::uint32_t>(slot))) {
            continue;
        }
        const double distance = CarDistanceToTriangles(carShapes_[frame.carNumber],
                                                       trianglesAt(trigger, frame.blockClockMs), car,
                                                       {frame.carSize.x(), frame.carSize.y(), frame.carSize.z()});
        if (distance < best) {
            best = distance;
            if (nearest != nullptr) *nearest = trigger.checkpointSlot;
        }
    }
    return best;
}

// Each triangle the car can rest on, where it is at the race time shown.
template <class Visit>
void RaceViewerController::forEachSolidTriangle(const Visit &visit) const {
    const auto each = [&visit](const RaceGeometry &geometry, const std::vector<bool> &passable, const auto &place) {
        const QByteArray corners = geometry.vertexData();
        const auto *const vertices = reinterpret_cast<const FilledVertex *>(corners.constData());
        const std::size_t count = static_cast<std::size_t>(corners.size()) / (3u * sizeof(FilledVertex));
        for (std::size_t triangle = 0u; triangle < count; ++triangle) {
            if (triangle < passable.size() && passable[triangle]) continue;
            const FilledVertex *const at = vertices + triangle * 3u;
            visit(ViewerTriangle{place({at[0].x, at[0].y, at[0].z}), place({at[1].x, at[1].y, at[1].z}),
                                 place({at[2].x, at[2].y, at[2].z})});
        }
    };
    each(trackFilledGeometry_, trackPassable_, [](const QVector3D &point) { return point; });
    for (const MovingTrackPart &part : movingTrack_) {
        each(*part.filled, part.passable, [&part](const QVector3D &point) { return part.place->map(point); });
    }
}

QVariantList RaceViewerController::collisionVerticesAtRay(const QVector3D &origin,
                                                         const QVector3D &direction) const {
    const auto finite = [](const QVector3D &p) {
        return std::isfinite(p.x()) && std::isfinite(p.y()) && std::isfinite(p.z());
    };
    if (!loaded_ || loading_ || !wireframeShown_ || !finite(origin) || !finite(direction) ||
        direction.lengthSquared() < 1e-8f)
        return {};
    const QVector3D ray = direction.normalized();
    const bool withoutSphere = stadium_ && !stadiumSphereShown_;
    std::optional<ViewerTriangle> winner;
    float best = std::numeric_limits<float>::infinity();
    constexpr float barycentricSlop = 1e-5f; // Use the common edge on either side of a shared corner.
    forEachSolidTriangle([&](const ViewerTriangle &corners) {
        const QVector3D a = corners.a, e1 = corners.b - a, e2 = corners.c - a;
        const QVector3D p = QVector3D::crossProduct(ray, e2);
        const float determinant = QVector3D::dotProduct(e1, p);
        if (std::abs(determinant) < 1e-8f) return;
        const QVector3D from = origin - a;
        const float u = QVector3D::dotProduct(from, p) / determinant;
        if (u < -barycentricSlop || u > 1.0f + barycentricSlop) return;
        const QVector3D q = QVector3D::crossProduct(from, e1);
        const float v = QVector3D::dotProduct(ray, q) / determinant;
        if (v < -barycentricSlop || u + v > 1.0f + barycentricSlop) return;
        const float hit = QVector3D::dotProduct(e2, q) / determinant;
        if (hit > 1e-4f && hit < best && (!withoutSphere || !StadiumWireSphereTriangle(corners))) {
            best = hit;
            winner = corners;
        }
    });
    if (!winner) return {};
    return {QVariant::fromValue(winner->a), QVariant::fromValue(winner->b), QVariant::fromValue(winner->c)};
}

double RaceViewerController::groundHeightUnder(const QVector3D &position, const QQuaternion &rotation) const {
    if (trackFilledGeometry_.vertexData().isEmpty() || carShapes_.empty()) return std::numeric_limits<double>::quiet_NaN();
    // the triangles under the car (and a little above it), from where it is down to 200 m below
    float reach = 0.0f;
    for (const auto &shape : carShapes_.front()) {
        reach = std::max(reach, std::hypot(shape.position.x, shape.position.y, shape.position.z) +
                                        std::max({shape.radii.x, shape.radii.y, shape.radii.z}));
    }
    std::vector<forevervalidator::experimental::PhysicsSandboxCollisionTriangle> ground;
    forEachSolidTriangle([&](const ViewerTriangle &at) {
        const QVector3D &a = at.a, &b = at.b, &c = at.c;
        const float minX = std::min({a.x(), b.x(), c.x()}), maxX = std::max({a.x(), b.x(), c.x()});
        const float minZ = std::min({a.z(), b.z(), c.z()}), maxZ = std::max({a.z(), b.z(), c.z()});
        const float minY = std::min({a.y(), b.y(), c.y()}), maxY = std::max({a.y(), b.y(), c.y()});
        if (maxX < position.x() - reach || minX > position.x() + reach || maxZ < position.z() - reach ||
            minZ > position.z() + reach || minY > position.y() + reach || maxY < position.y() - 200.0f - reach) {
            return;
        }
        ground.push_back({{a.x(), a.y(), a.z()}, {b.x(), b.y(), b.z()}, {c.x(), c.y(), c.z()}});
    });
    if (ground.empty()) return std::numeric_limits<double>::quiet_NaN();
    forevervalidator::experimental::PhysicsSandboxCarState car;
    car.rotationX = rotation.x();
    car.rotationY = rotation.y();
    car.rotationZ = rotation.z();
    car.rotationW = rotation.scalar();
    const auto clearance = [&](double y) {
        car.position = {position.x(), static_cast<float>(y), position.z()};
        return CarDistanceToTriangles(carShapes_.front(), ground, car);
    };
    // Out of the ground first (in it, the shapes meet faces from behind or
    // overlap), then down, each step no longer than the clearance (the
    // shapes can't pass a surface), to within a tenth of a millimetre.
    double y = position.y();
    for (int raise = 0; raise < 40 && clearance(y) <= 0.0; ++raise) y += 0.25;
    double above = y;   // (the lowest height found clear)
    for (int step = 0; step < 4000; ++step) {
        const double gap = clearance(y);
        if (gap <= 0.0) {
            // (a step went in: the contact is between the two)
            double low = y;
            for (int half = 0; half < 40 && above - low > 0.00005; ++half) {
                const double middle = (above + low) * 0.5;
                (clearance(middle) > 0.0 ? above : low) = middle;
            }
            return above;
        }
        if (gap < 0.0001) return y;
        if (y < position.y() - 200.0) break;
        above = y;
        y -= std::min(gap * 0.9, 50.0);
    }
    return std::numeric_limits<double>::quiet_NaN();
}

QVariantList RaceViewerController::trajectoryPaths() const {
    if (attemptPath_.isEmpty()) return trajectoryPaths_;
    QVariantList paths = trajectoryPaths_;
    paths.append(attemptPath_);
    return paths;
}

void RaceViewerController::setAttemptLines(const std::vector<std::vector<QVector3D>> &lines,
                                           const std::vector<QColor> &colors) {
    TrajectoryMeshBuffers mesh;
    for (std::size_t line = 0; line < lines.size(); ++line) {
        const auto &points = lines[line];
        const QColor color = line < colors.size() ? colors[line] : QColor(Qt::white);
        // PreviewAttempts stores consecutive samples beginning with the
        // first completed physics tick, including the shared base prefix.
        for (std::size_t index = 1; index < points.size(); ++index) {
            const auto time = static_cast<std::int64_t>(index) * kSearchTickDurationMs;
            AppendPathPoint(mesh, points[index - 1u], time, color);
            AppendPathPoint(mesh, points[index], time + kSearchTickDurationMs, color);
        }
    }
    const bool had = !attemptPath_.isEmpty();
    if (mesh.vertices.isEmpty()) {
        attemptGeometry_.clearMesh();
        attemptPath_.clear();
        if (had) emit trajectoriesChanged();
        return;
    }
    attemptGeometry_.setTrajectoryMesh(std::move(mesh), QQuick3DGeometry::PrimitiveType::Lines);
    attemptPath_ = {{QStringLiteral("kind"), QStringLiteral("attempts")},
                    {QStringLiteral("visualId"), QStringLiteral("trajectory:attempts")},
                    {QStringLiteral("name"), tr("Sample attempts")},
                    {QStringLiteral("color"), QStringLiteral("#ffffff")},
                    {QStringLiteral("vertexColors"), true},
                    {QStringLiteral("opacity"), 0.7},
                    {QStringLiteral("visible"), true},
                    {QStringLiteral("geometry"), QVariant::fromValue(static_cast<QObject *>(&attemptGeometry_))}};
    emit trajectoriesChanged();
}

quint64 RaceViewerController::visualStyleRevision() const {
    return visualStyleRevision_;
}

QVariantMap RaceViewerController::visualStyle(const QString &id) const {
    const QVariantMap styles = ViewerShared::Instance().visualStyles();
    QVariantMap style = styles.value(id).toMap();
    // A pass never shown or hidden yet is like the pass before it: hiding
    // pass 1 hides every pass added after it.
    static const QString pass = QStringLiteral("modifier:");
    if (id.startsWith(pass) && !style.contains(QStringLiteral("visible"))) {
        bool number = false;
        for (int index = id.mid(pass.size()).toInt(&number) - 1; number && index >= 0; --index) {
            const QVariant visible =
                    styles.value(pass + QString::number(index)).toMap().value(QStringLiteral("visible"));
            if (visible.isValid()) {
                style.insert(QStringLiteral("visible"), visible);
                break;
            }
        }
    }
    return style;
}

QVariantMap RaceViewerController::visualStyleOr(const QString &id, const QVariantMap &defaults, quint64) const {
    const QVariantMap saved = visualStyle(id);
    const auto either = [&](const char *key, const QVariant &fallback) {
        const QVariant mine = saved.value(QString::fromLatin1(key));
        if (mine.isValid() && !mine.isNull()) return mine;
        const QVariant given = defaults.value(QString::fromLatin1(key));
        return given.isValid() && !given.isNull() ? given : fallback;
    };
    return {{QStringLiteral("visible"), either("visible", true)},
            {QStringLiteral("throughBlocks"), either("throughBlocks", false)},
            {QStringLiteral("color"), either("color", QVariant())},
            {QStringLiteral("width"), either("width", 2.0)},
            {QStringLiteral("opacity"), either("opacity", 1.0)},
            {QStringLiteral("linePattern"), either("linePattern", QStringLiteral("solid"))}};
}

void RaceViewerController::setVisualStyle(
        const QString &id,
        const QString &property,
        const QVariant &value) {
    if (id.isEmpty() || id.size() > 160 ||
        !QList<QString>{QStringLiteral("visible"),
                        QStringLiteral("throughBlocks"),
                        QStringLiteral("color"),
                        QStringLiteral("width"),
                        QStringLiteral("opacity"),
                        QStringLiteral("linePattern")}
                 .contains(property)) {
        return;
    }
    QVariant normalized = value;
    if (property == QLatin1String("visible") ||
        property == QLatin1String("throughBlocks")) {
        normalized = value.toBool();
    } else if (property == QLatin1String("color")) {
        const QColor color(value.toString());
        if (!color.isValid()) return;
        normalized = color.name(QColor::HexRgb);
    } else if (property == QLatin1String("width") ||
               property == QLatin1String("opacity")) {
        bool okay = false;
        const double number = value.toDouble(&okay);
        if (!okay || !std::isfinite(number)) return;
        normalized = property == QLatin1String("width")
                ? std::clamp(number, 0.5, 20.0)
                : std::clamp(number, 0.0, 1.0);
    } else if (property == QLatin1String("linePattern")) {
        if (value != QLatin1String("solid") &&
            value != QLatin1String("dash")) return;
    }
    // its own style (not what it takes from another layer)
    QVariantMap style = ViewerShared::Instance().visualStyles().value(id).toMap();
    if (visualStyle(id).value(property) == normalized && style.contains(property)) return;
    style.insert(property, normalized);
    ViewerShared::Instance().setVisualStyle(id, property, style);
}

qint64 RaceViewerController::trajectoryCount() const {
    return static_cast<qint64>(trajectoryPaths_.size());
}

QString RaceViewerController::previewInputScript() const {
    return previewInputScript_;
}

bool RaceViewerController::previewingHistory() const {
    return previewingHistory_;
}

void RaceViewerController::setPreviewingHistory(bool value) {
    if (previewingHistory_ == value) return;
    previewingHistory_ = value;
    ++previewRoleRevision_;
    playedInputPreviewSerial_ = 0u;
    emit previewingHistoryChanged();
}

qint64 RaceViewerController::simulationHorizonMs() const {
    return simulationHorizonMs_;
}

QVariantList RaceViewerController::runOptions() const {
    QVariantList options;
    options.reserve(static_cast<qsizetype>(runs_.size()));
    for (const RaceViewerRun &run : runs_) {
        QVariantMap option;
        option.insert(QStringLiteral("id"), run.id);
        option.insert(QStringLiteral("name"), run.name);
        option.insert(QStringLiteral("colorIndex"), colorIndex(run));
        options.push_back(std::move(option));
    }
    return options;
}

QVariantList RaceViewerController::runPoses() const {
    QVariantList poses;
    poses.reserve(static_cast<qsizetype>(runs_.size()));
    for (std::size_t index = 0u; index < runs_.size(); ++index) {
        const RaceViewerRun &run = runs_[index];
        QVariantMap pose;
        pose.insert(QStringLiteral("id"), run.id);
        pose.insert(QStringLiteral("name"), run.name);
        pose.insert(QStringLiteral("index"),
                    static_cast<qint64>(index));
        pose.insert(QStringLiteral("position"), run.position);
        pose.insert(QStringLiteral("rotation"), run.rotation);
        pose.insert(QStringLiteral("carSize"), run.carSize);
        pose.insert(QStringLiteral("carNumber"), run.carNumber);
        pose.insert(QStringLiteral("selected"),
                    run.id == selectedRunId_);
        // Attempts show only their own car, when watched.
        pose.insert(QStringLiteral("hidden"), run.attemptNumber > 0);
        pose.insert(QStringLiteral("colorIndex"),
                    static_cast<qint64>(colorIndex(run)));
        pose.insert(QStringLiteral("styleId"), styleRunId(run));
        poses.push_back(std::move(pose));
    }
    return poses;
}

qint64 RaceViewerController::runCount() const {
    return static_cast<qint64>(runs_.size());
}

QString RaceViewerController::selectedRunId() const {
    return selectedRunId_;
}

int RaceViewerController::selectedRunIndex() const {
    const auto selected = std::find_if(
            runs_.begin(), runs_.end(), [this](const RaceViewerRun &run) {
                return run.id == selectedRunId_;
            });
    return selected == runs_.end()
            ? -1
            : static_cast<int>(selected - runs_.begin());
}

QString RaceViewerController::styleRunId(const RaceViewerRun &run) const {
    const QString root = run.id == QStringLiteral("manual") && manualDriving_
            ? liveRootRunId_
            : run.attemptNumber > 0 ? run.sourceRunId : run.id;
    return !root.isEmpty() && findRun(root) != nullptr ? root : run.id;
}

int RaceViewerController::colorIndex(const RaceViewerRun &run) const {
    const QString id = styleRunId(run);
    // the comparison car keeps its own colour (pink) wherever it is listed
    if (id == QLatin1String("comparison")) return 9;
    for (std::size_t index = 0u; index < runs_.size(); ++index) {
        if (runs_[index].id == id) return static_cast<int>(index);
    }
    return 0;
}

int RaceViewerController::selectedRunColorIndex() const {
    const RaceViewerRun *const run = selectedRun();
    return run == nullptr ? -1 : colorIndex(*run);
}

QString RaceViewerController::selectedRunStyleId() const {
    const RaceViewerRun *const run = selectedRun();
    return run == nullptr ? selectedRunId_ : styleRunId(*run);
}

QVector3D RaceViewerController::carPosition() const {
    return carPosition_;
}

QQuaternion RaceViewerController::carRotation() const {
    return carRotation_;
}

QVector3D RaceViewerController::carSize() const {
    return carSize_;
}

QVariantList RaceViewerController::carShapes(QVariantList shapes, const QVector3D &size) {
    if (size == QVector3D(1.0f, 1.0f, 1.0f)) return shapes;
    for (QVariant &value : shapes) {
        QVariantMap shape = value.toMap();
        shape[QStringLiteral("position")] = size * shape.value(QStringLiteral("position")).value<QVector3D>();
        // a round one stays round; a negative size mirrors the car
        const float largest = std::max({size.x(), size.y(), size.z()});
        const QVector3D grown = shape.value(QStringLiteral("sphere")).toBool() ? QVector3D(largest, largest, largest) : size;
        const QVector3D radii = grown * shape.value(QStringLiteral("radii")).value<QVector3D>();
        shape[QStringLiteral("radii")] = QVector3D(std::fabs(radii.x()), std::fabs(radii.y()), std::fabs(radii.z()));
        value = shape;
    }
    return shapes;
}

int RaceViewerController::carNumber() const {
    return static_cast<int>(carNumber_);
}

QVector3D RaceViewerController::carVelocity() const {
    const RaceViewerRun *const run = selectedRun();
    return run == nullptr ? QVector3D{}
                          : SampleTelemetryFrame(run->frames, timeMs_).linearSpeed;
}

int RaceViewerController::carSpeedKmh() const {
    return static_cast<int>(std::floor(carVelocity().length() * 3.6f));
}

QString RaceViewerController::carGear() const {
    const RaceViewerRun *const run = selectedRun();
    const int gear = run == nullptr ? 0 : SampleTelemetryFrame(run->frames, timeMs_).gear;
    return gear < 0 ? QStringLiteral("R") : gear == 0 ? QStringLiteral("N") : QString::number(gear);
}

int RaceViewerController::carRevs() const {
    const RaceViewerRun *const run = selectedRun();
    return run == nullptr ? 0 : static_cast<int>(std::lround(SampleTelemetryFrame(run->frames, timeMs_).rpm));
}

double RaceViewerController::carRevsShare() const {
    const float maximum = carNumber_ < engineRevsMaximum_.size() ? engineRevsMaximum_[carNumber_] : 0.0f;
    return maximum > 0.0f ? std::clamp(carRevs() / static_cast<double>(maximum), 0.0, 1.0) : 0.0;
}

QVector3D RaceViewerController::carHeading() const {
    // The car's nose is its local +Z (measured against the run's own travel direction).
    return carRotation_.rotatedVector(QVector3D(0.0f, 0.0f, 1.0f));
}

namespace {

QVariantMap OverlaySample(const RaceViewerFrame &frame) {
    QVariantMap sample{{QStringLiteral("timeMs"), static_cast<qlonglong>(frame.timeMs)},
                       {QStringLiteral("position"), frame.position},
                       {QStringLiteral("rotation"), frame.rotation},
                       {QStringLiteral("velocity"), frame.linearSpeed},
                       {QStringLiteral("checkpointsCollected"), frame.checkpointsCollected},
                       {QStringLiteral("raceCompleted"), frame.raceCompleted}};
    if (frame.finishTimeMs) sample.insert(QStringLiteral("finishTimeMs"), *frame.finishTimeMs);
    if (frame.stuntsScore) sample.insert(QStringLiteral("stuntsScore"), *frame.stuntsScore);
    return sample;
}

// The first frame at or after a time.
std::vector<RaceViewerFrame>::const_iterator FrameFrom(const std::vector<RaceViewerFrame> &frames, double timeMs) {
    return std::lower_bound(frames.begin(), frames.end(), timeMs,
                            [](const RaceViewerFrame &frame, double time) {
                                return static_cast<double>(frame.timeMs) < time;
                            });
}

bool Hidden(const QPointF &point) { return std::isnan(point.x()); }

}  // namespace

const std::vector<RaceViewerFrame> &RaceViewerController::selectedRunFrames() const {
    static const std::vector<RaceViewerFrame> none;
    const RaceViewerRun *const run = selectedRun();
    return run != nullptr ? run->frames : none;
}

QVariantList RaceViewerController::selectedRunTimeSpan() const {
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr || run->frames.empty()) return {};
    return {static_cast<double>(run->frames.front().timeMs), static_cast<double>(run->frames.back().timeMs)};
}

QVariant RaceViewerController::selectedRunSampleAt(double timeMs) const {
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr || run->frames.empty() || !std::isfinite(timeMs) ||
        timeMs < static_cast<double>(run->frames.front().timeMs) ||
        timeMs > static_cast<double>(run->frames.back().timeMs)) {
        return {};
    }
    const auto after = FrameFrom(run->frames, timeMs);
    const auto stunts = [](const RaceViewerFrame &frame) {
        return frame.stuntsScore ? QVariant(*frame.stuntsScore) : QVariant();
    };
    if (after == run->frames.begin()) {
        return QVariantMap{{QStringLiteral("timeMs"), static_cast<double>(after->timeMs)},
                           {QStringLiteral("position"), after->position},
                           {QStringLiteral("stuntsScore"), stunts(*after)}};
    }
    const RaceViewerFrame &before = *(after - 1);
    const double span = static_cast<double>(after->timeMs - before.timeMs);
    const double portion = span <= 0.0 ? 0.0
            : std::clamp((timeMs - static_cast<double>(before.timeMs)) / span, 0.0, 1.0);
    return QVariantMap{
            {QStringLiteral("timeMs"), timeMs},
            {QStringLiteral("position"), before.position + (after->position - before.position) *
                                                                   static_cast<float>(portion)},
            {QStringLiteral("stuntsScore"), portion < 1.0 ? stunts(before) : stunts(*after)}};
}

QVariantList RaceViewerController::selectedRunSamples(double minimum, double maximum) const {
    QVariantList samples;
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr || std::isnan(minimum) || std::isnan(maximum)) return samples;
    for (auto frame = FrameFrom(run->frames, minimum); frame != run->frames.end(); ++frame) {
        samples.push_back(OverlaySample(*frame));
        if (static_cast<double>(frame->timeMs) > maximum) break;
    }
    return samples;
}

double RaceViewerController::selectedRunFinishTime() const {
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr) return -1.0;
    for (const RaceViewerFrame &frame : run->frames) {
        if (frame.raceCompleted || frame.finishTimeMs) {
            return frame.finishTimeMs ? static_cast<double>(*frame.finishTimeMs)
                                      : static_cast<double>(frame.timeMs);
        }
    }
    return -1.0;
}

const std::vector<QPointF> &RaceViewerController::projectSelectedRun(
        const QVector3D &cameraPosition, const QQuaternion &cameraRotation,
        double fieldOfView, double width, double height, double clipNear) const {
    const RaceViewerRun *const run = selectedRun();
    ProjectedRun &cached = projectedRun_;
    const RaceViewerFrame *const frames = run != nullptr && !run->frames.empty() ? run->frames.data() : nullptr;
    const std::size_t frameCount = run != nullptr ? run->frames.size() : 0u;
    if (cached.frames == frames && cached.frameCount == frameCount && cached.runRevision == runGeometryRevision_ &&
        cached.cameraPosition == cameraPosition && cached.cameraRotation == cameraRotation &&
        cached.fieldOfView == fieldOfView && cached.width == width && cached.height == height &&
        cached.clipNear == clipNear) {
        return cached.points;
    }
    cached = {cameraPosition, cameraRotation, fieldOfView, width, height, clipNear,
              frames, frameCount, runGeometryRevision_, {}};
    if (run == nullptr || width <= 0 || height <= 0 || fieldOfView <= 0 || fieldOfView >= 180) {
        return cached.points;
    }
    // The viewer uses an unscaled, vertical-FOV perspective camera. Build its
    // transform once, rather than asking View3D to invert it for every tick.
    QMatrix4x4 view;
    view.rotate(cameraRotation.conjugated());
    view.translate(-cameraPosition);
    QMatrix4x4 projection;
    projection.perspective(static_cast<float>(fieldOfView),
                           static_cast<float>(width / height), 0.01f, 1.0f);
    const QMatrix4x4 transform = projection * view;
    const double hidden = std::numeric_limits<double>::quiet_NaN();
    cached.points.reserve(frameCount);
    for (const RaceViewerFrame &frame : run->frames) {
        const QVector4D point = transform * QVector4D(frame.position, 1.0f);
        cached.points.push_back(point.w() > clipNear
                ? QPointF((point.x() / point.w() + 1.0) * width * 0.5,
                          (1.0 - point.y() / point.w()) * height * 0.5)
                : QPointF(hidden, hidden));
    }
    return cached.points;
}

QVariantList RaceViewerController::projectedSelectedRunPaths(
        const QVector3D &cameraPosition, const QQuaternion &cameraRotation,
        double fieldOfView, double width, double height, double clipNear,
        double minimum, double maximum) const {
    QVariantList paths;
    if (!std::isfinite(minimum) || !std::isfinite(maximum) || maximum <= minimum) return paths;
    const std::vector<QPointF> &points =
            projectSelectedRun(cameraPosition, cameraRotation, fieldOfView, width, height, clipNear);
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr || points.size() != run->frames.size()) return paths;
    QVariantList current;
    QPointF last;
    const auto close = [&] {
        if (current.size() > 1) paths.push_back(current);
        current.clear();
    };
    for (auto frame = FrameFrom(run->frames, minimum);
         frame != run->frames.end() && static_cast<double>(frame->timeMs) <= maximum; ++frame) {
        const QPointF &point = points[static_cast<std::size_t>(frame - run->frames.begin())];
        if (Hidden(point)) {
            close();
            continue;
        }
        // (a path's points stay about as many as its pixels)
        const bool lastFrame = frame + 1 == run->frames.end() || static_cast<double>((frame + 1)->timeMs) > maximum;
        if (!current.isEmpty() && !lastFrame && std::abs(point.x() - last.x()) < 0.5 &&
            std::abs(point.y() - last.y()) < 0.5) {
            continue;
        }
        current.push_back(point);
        last = point;
    }
    close();
    return paths;
}

QVariantMap RaceViewerController::nearestProjectedSelectedRunSample(
        const QVector3D &cameraPosition, const QQuaternion &cameraRotation,
        double fieldOfView, double width, double height, double clipNear,
        const QPointF &position, double minimum, double maximum) const {
    const std::vector<QPointF> &points =
            projectSelectedRun(cameraPosition, cameraRotation, fieldOfView, width, height, clipNear);
    const RaceViewerRun *const run = selectedRun();
    double bestTime = -1.0;
    double bestDistance = std::numeric_limits<double>::infinity();
    if (run != nullptr && points.size() == run->frames.size()) {
        // along each segment between two frames shown, the nearest point
        const RaceViewerFrame *previous = nullptr;
        QPointF previousPoint;
        for (auto frame = std::isfinite(minimum) ? FrameFrom(run->frames, minimum) : run->frames.begin();
             frame != run->frames.end() && static_cast<double>(frame->timeMs) <= maximum; ++frame) {
            const QPointF &point = points[static_cast<std::size_t>(frame - run->frames.begin())];
            if (Hidden(point)) {
                previous = nullptr;
                continue;
            }
            double fraction = 0.0;
            if (previous != nullptr) {
                const double dx = point.x() - previousPoint.x();
                const double dy = point.y() - previousPoint.y();
                const double lengthSquared = dx * dx + dy * dy;
                if (lengthSquared > 0.0) {
                    fraction = std::clamp(((position.x() - previousPoint.x()) * dx +
                                           (position.y() - previousPoint.y()) * dy) / lengthSquared,
                                          0.0, 1.0);
                }
            }
            const double x = previous != nullptr ? previousPoint.x() + (point.x() - previousPoint.x()) * fraction
                                                 : point.x();
            const double y = previous != nullptr ? previousPoint.y() + (point.y() - previousPoint.y()) * fraction
                                                 : point.y();
            const double squared = (position.x() - x) * (position.x() - x) + (position.y() - y) * (position.y() - y);
            if (squared < bestDistance) {
                bestDistance = squared;
                bestTime = previous != nullptr
                        ? static_cast<double>(previous->timeMs) +
                                  static_cast<double>(frame->timeMs - previous->timeMs) * fraction
                        : static_cast<double>(frame->timeMs);
            }
            previous = &*frame;
            previousPoint = point;
        }
    }
    return {{QStringLiteral("time"), bestTime < 0.0 ? -1.0 : std::round(bestTime / 10.0) * 10.0},
            {QStringLiteral("distance"), std::sqrt(bestDistance)}};
}

QQuick3DGeometry *RaceViewerController::timeRangeGeometry(
        const QString &id, const QString &runId,
        qint64 minimumMs, qint64 maximumMs, bool dashed) {
    if (maximumMs < minimumMs) return nullptr;
    const auto run = std::find_if(
            runs_.begin(), runs_.end(), [&runId](const RaceViewerRun &entry) {
                return entry.id == runId;
            });
    if (run == runs_.end() || run->frames.empty()) return nullptr;
    const QString key = runId + QLatin1Char(':') + id;
    const qint64 start = std::clamp<qint64>(
            minimumMs, run->frames.front().timeMs,
            run->frames.back().timeMs);
    const qint64 end = std::clamp<qint64>(
            maximumMs, start, run->frames.back().timeMs);
    const auto cached = timeRangeCacheStates_.find(key);
    const auto geometryIt = timeRangeGeometries_.find(key);
    if (cached != timeRangeCacheStates_.end() &&
        geometryIt != timeRangeGeometries_.end() && geometryIt->second &&
        cached->second.start == start && cached->second.end == end &&
        cached->second.dashed == dashed &&
        cached->second.runRevision == runGeometryRevision_) {
        return geometryIt->second.get();
    }
    std::vector<RaceViewerFrame> frames;
    frames.push_back(SampleTelemetryFrame(run->frames, start));
    for (const RaceViewerFrame &frame : run->frames) {
        if (frame.timeMs > start && frame.timeMs < end)
            frames.push_back(frame);
    }
    if (end > start)
        frames.push_back(SampleTelemetryFrame(run->frames, end));
    const RaceViewerMeshBuffers mesh = BuildTrajectoryLineMesh(
            frames, static_cast<float>(
                    std::clamp(sceneRadius_ * 0.0008, 0.03, 0.3)), dashed);
    if (mesh.wire.isEmpty()) return nullptr;
    auto &geometry = timeRangeGeometries_[key];
    if (!geometry) {
        geometry = std::make_unique<RaceGeometry>();
        QQmlEngine::setObjectOwnership(geometry.get(), QQmlEngine::CppOwnership);
    }
    geometry->setMesh(mesh.wire,
                      static_cast<int>(sizeof(WireVertex)),
                      QQuick3DGeometry::PrimitiveType::Lines,
                      false,
                      mesh.boundsMin,
                      mesh.boundsMax);
    timeRangeCacheStates_[key] = {start, end, dashed, runGeometryRevision_};
    return geometry.get();
}

QQuick3DGeometry *RaceViewerController::visualLineGeometry(
        const QString &id, const QVariantList &points, bool closed) {
    if (id.isEmpty() || points.size() < 2 || points.size() > 64)
        return nullptr;
    std::vector<WireVertex> vertices;
    vertices.reserve(static_cast<std::size_t>(points.size() * 2));
    QVector3D minimum;
    QVector3D maximum;
    for (qsizetype index = 0; index < points.size(); ++index) {
        if (!closed && index == points.size() - 1) break;
        const QVector3D start = points[index].value<QVector3D>();
        const QVector3D end = points[(index + 1) % points.size()]
                                      .value<QVector3D>();
        if (index == 0) minimum = maximum = start;
        ExpandBounds(start, minimum, maximum);
        ExpandBounds(end, minimum, maximum);
        vertices.push_back({start.x(), start.y(), start.z()});
        vertices.push_back({end.x(), end.y(), end.z()});
    }
    QByteArray bytes;
    bytes.resize(static_cast<qsizetype>(
            vertices.size() * sizeof(WireVertex)));
    std::memcpy(bytes.data(), vertices.data(),
                static_cast<std::size_t>(bytes.size()));
    auto &geometry = timeRangeGeometries_[QStringLiteral("visual:") + id];
    if (!geometry) {
        geometry = std::make_unique<RaceGeometry>();
        QQmlEngine::setObjectOwnership(geometry.get(), QQmlEngine::CppOwnership);
    }
    geometry->setMesh(std::move(bytes),
                      static_cast<int>(sizeof(WireVertex)),
                      QQuick3DGeometry::PrimitiveType::Lines,
                      false, minimum, maximum);
    return geometry.get();
}

QVariantMap RaceViewerController::conditionPreview(
        const QString &script) const {
    if (script.trimmed().isEmpty()) return {};
    auto compiled = CompileConditionScript(script.toStdString(), {}, app::MapTriggers::ForConditions(loadedMapKey_));
    if (!compiled.program && !compiled.error) return {};
    if (!compiled.program) {
        return {{QStringLiteral("available"), false},
                {QStringLiteral("message"),
                 QString::fromStdString(ConditionErrorInPanel(
                         script.toStdString(), compiled.error.value_or("Condition cannot be parsed")))}};
    }
    using Value = forevervalidator::experimental::
            PhysicsSandboxCudaConditionValue;
    using Opcode = forevervalidator::experimental::
            PhysicsSandboxCudaConditionOpcode;
    const auto &instructions = compiled.program->cuda.instructions;
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr || run->frames.empty()) {
        return {{QStringLiteral("available"), false},
                {QStringLiteral("message"), QStringLiteral(
                     "No selected run to preview")}};
    }
    const RaceViewerFrame current =
            SampleTelemetryFrame(run->frames, timeMs_);
    const RaceViewerFrame previous = SampleTelemetryFrame(
            run->frames, std::max<qint64>(0, timeMs_ - kViewerTickDurationMs));
    if (compiled.program->UsesCarTriggerDistance()) {
        try {
            compiled.program->BindCarTriggerDistances(carTriggerDistances_);
        } catch (const std::invalid_argument &error) {
            return {{QStringLiteral("available"), false},
                    {QStringLiteral("message"), QString::fromUtf8(error.what())}};
        }
    }
    const auto currentState = ConditionStateOf(current);
    const auto plainHolds = [&](const ConditionProgram &program) {
        if (!program.HasTemporalPredicates()) {
            return program.Evaluate(ConditionStateOf(previous), currentState,
                    ConditionExecutionContext{0u, 0.0, 0.0, static_cast<double>(timeMs_) / 1000.0});
        }
        // Like every evaluator, the preview uses committed physics ticks,
        // never the visual interpolation at a fractional playhead time.
        auto plain = program;
        plain.cuda.windows.clear();
        if (!plain.RefreshTemporalMetadata()) return false;
        if (!plain.HasTemporalPredicates()) {
            return plain.Evaluate(ConditionStateOf(previous), currentState,
                    ConditionExecutionContext{0u, 0.0, 0.0, static_cast<double>(timeMs_) / 1000.0});
        }
        const auto first = run->frames.begin();
        const auto end = std::upper_bound(first, run->frames.end(), timeMs_,
                    [](qint64 seek, const RaceViewerFrame &frame) { return seek < frame.timeMs; });
        if (end - first < 2) return false;
        const auto warm = plain.FirstTemporalScoringTickMs((end - 1)->timeMs, kViewerTickDurationMs);
        auto tick = std::lower_bound(first + 1, end, warm,
                    [](const RaceViewerFrame &frame, qint64 at) { return frame.timeMs < at; });
        ConditionWindowState history;
        bool holds = false;
        for (; tick < end; ++tick) {
            holds = plain.Tick(ConditionStateOf(*(tick - 1)), ConditionStateOf(*tick),
                    ConditionExecutionContext{0u, 0.0, 0.0, static_cast<double>(tick->timeMs) / 1000.0}, history);
        }
        return holds;
    };
    bool passed = plainHolds(*compiled.program);
    // the values an instruction list reads, as the race view shows them
    const auto readoutsOf = [&](const auto &list) {
        QStringList readouts;
        for (const auto &instruction : list) {
            if (const auto slot = CarTriggerDistanceSlot(instruction)) {
                const auto gap = carTriggerDistances_ ? carTriggerDistances_->Measure(*slot, currentState)
                                                      : std::nullopt;
                const QString target = *slot == CarTriggerDistances::kFinish ? tr("Finish")
                        : *slot == CarTriggerDistances::kAnyCheckpoint ? tr("Nearest checkpoint")
                        : tr("Checkpoint, map slot %1").arg(*slot);
                const QString distance = gap ? tr("%1 m").arg(*gap, 0, 'f', 3) : tr("unavailable");
                readouts.push_back(tr("%1: %2").arg(target, distance));
                continue;
            }
            if (instruction.opcode != Opcode::Scalar &&
                instruction.opcode != Opcode::Vector) {
                continue;
            }
            if (instruction.value == Value::Position ||
                instruction.value == Value::PreviousPosition) {
                const bool prior = instruction.value == Value::PreviousPosition;
                const QVector3D position = prior ? previous.position
                                                 : current.position;
                const QString prefix = prior ? QStringLiteral("Prev ") : QString();
                const int component = static_cast<int>(instruction.x);
                if (component >= 1 && component <= 3) {
                    const char axis = "XYZ"[component - 1];
                    const float value = component == 1 ? position.x()
                            : component == 2 ? position.y() : position.z();
                    readouts.push_back(QStringLiteral("%1%2 %3 m")
                                               .arg(prefix)
                                               .arg(QChar(axis))
                                               .arg(value, 0, 'f', 1));
                } else {
                    readouts.push_back(QStringLiteral("%1position %2, %3, %4 m")
                                               .arg(prefix)
                                               .arg(position.x(), 0, 'f', 1)
                                               .arg(position.y(), 0, 'f', 1)
                                               .arg(position.z(), 0, 'f', 1));
                }
            } else if (instruction.value == Value::Speed ||
                       instruction.value == Value::PreviousSpeed) {
                const bool prior = instruction.value == Value::PreviousSpeed;
                const float speed = (prior ? previous.linearSpeed
                                           : current.linearSpeed).length() * 3.6f;
                readouts.push_back(QStringLiteral("%1%2 km/h")
                                           .arg(prior ? QStringLiteral("Prev ")
                                                      : QString())
                                           .arg(speed, 0, 'f', 1));
            } else if (instruction.value == Value::CheckpointCount) {
                readouts.push_back(QStringLiteral("%1 checkpoints")
                                           .arg(current.checkpointsCollected + current.completedLaps));
            } else if (instruction.value == Value::CompletedLaps) {
                readouts.push_back(QStringLiteral("%1 completed laps")
                                           .arg(current.completedLaps));
            } else if (instruction.value == Value::Velocity ||
                       instruction.value == Value::PreviousVelocity) {
                const bool prior = instruction.value == Value::PreviousVelocity;
                const QVector3D velocity = prior ? previous.linearSpeed
                                                 : current.linearSpeed;
                readouts.push_back(QStringLiteral("%1velocity %2, %3, %4 m/s")
                                           .arg(prior ? QStringLiteral("Prev ")
                                                      : QString())
                                           .arg(velocity.x(), 0, 'f', 1)
                                           .arg(velocity.y(), 0, 'f', 1)
                                           .arg(velocity.z(), 0, 'f', 1));
            } else if (instruction.value == Value::BodyAngularVelocity || instruction.value == Value::PreviousBodyAngularVelocity) {
                const bool prior = instruction.value == Value::PreviousBodyAngularVelocity;
                const auto &frame = prior ? previous : current;
                const auto sample = ConditionStateOf(frame);
                const auto b = forevervalidator::experimental::ProjectBodyAngularVelocity(sample.body, sample.car.angularSpeed);
                const int component = static_cast<int>(instruction.x);
                if (component >= 1 && component <= 3) {
                    const char *names[] = {"pitch", "yaw", "roll"};
                    const double rates[] = {b.pitch, b.yaw, b.roll};
                    readouts.push_back(QStringLiteral("%1body %2 %3 rad/s")
                            .arg(prior ? QStringLiteral("Prev ") : QString(), QString::fromLatin1(names[component-1]))
                            .arg(rates[component-1], 0, 'f', 3));
                }
            } else if (instruction.value >= Value::Yaw &&
                       instruction.value <= Value::PreviousRoll) {
                const int raw = static_cast<int>(instruction.value);
                const bool prior = raw >= static_cast<int>(Value::PreviousYaw);
                const int component = prior
                        ? raw - static_cast<int>(Value::PreviousYaw)
                        : raw - static_cast<int>(Value::Yaw);
                const QQuaternion rotation = prior ? previous.rotation
                                                   : current.rotation;
                const ConditionCarAngles angles = CarAnglesFromRotation(rotation.x(), rotation.y(),
                                                                       rotation.z(), rotation.scalar());
                const double radians = component == 0 ? angles.yaw : component == 1 ? angles.pitch : angles.roll;
                const double angle = radians * 180.0 / 3.14159265358979323846;
                readouts.push_back(QStringLiteral("%1%2 %3°")
                                           .arg(prior ? QStringLiteral("Prev ")
                                                      : QString())
                                           .arg(QStringList{
                                                   QStringLiteral("yaw"),
                                                   QStringLiteral("pitch"),
                                                   QStringLiteral("roll")}
                                                        .at(component))
                                           .arg(angle, 0, 'f', 1));
            } else if (instruction.value >= Value::WheelGroundContact0 &&
                       instruction.value <= Value::WheelGroundContact3) {
                const int wheel = static_cast<int>(instruction.value) -
                        static_cast<int>(Value::WheelGroundContact0);
                readouts.push_back(QStringLiteral("Wheel %1 %2")
                                           .arg(wheel + 1)
                                           .arg(current.wheelContact[wheel]
                                                        ? QStringLiteral("grounded")
                                                        : QStringLiteral("airborne")));
            }
        }
        readouts.removeDuplicates();
        return readouts;
    };
    const QStringList readouts = readoutsOf(instructions);
    // Each line on its own: whether it holds now, and the values it reads.
    // A value read by several lines shows once, failing if one of them fails;
    // a failing line that reads none shows as its text.
    QVariantList segments;
    QHash<QString, qsizetype> shown;
    const ConditionTriggers triggers = app::MapTriggers::ForConditions(loadedMapKey_);
    const QStringList scriptLines = QString::fromStdString(BlankBlockComments(script.toStdString())).split(QLatin1Char('\n'));
    for (const QString &line : scriptLines) {
        const std::string text = line.toStdString();
        const std::string_view stripped = StripScriptComment(text);
        const QString rule = QString::fromUtf8(stripped.data(), static_cast<qsizetype>(stripped.size())).trimmed();
        if (rule.isEmpty()) continue;
        auto one = CompileConditionScript(rule.toStdString(), {}, triggers);
        if (!one.program) continue;
        if (one.program->UsesCarTriggerDistance())
            one.program->BindCarTriggerDistances(carTriggerDistances_, false);
        if (one.program->HasWindows()) {
            // over the whole shown run: when it failed, or when it was met
            const auto &window = one.program->cuda.windows.front();
            ConditionWindowState windows;
            std::optional<qint64> at;
            for (std::size_t index = 1u; index < run->frames.size() && !windows.failed; ++index) {
                const std::uint32_t met = windows.met;
                one.program->Tick(ConditionStateOf(run->frames[index - 1u]), ConditionStateOf(run->frames[index]),
                                  ConditionExecutionContext{0u, 0.0, 0.0,
                                                            static_cast<double>(run->frames[index].timeMs) / 1000.0},
                                  windows);
                if (windows.met != met || (windows.failed && window.once == false)) at = run->frames[index].timeMs;
            }
            const bool met = one.program->Met(windows);
            passed = passed && met;
            const auto anti = ReadAntiTriggerRule(text);
            const QString span = QStringLiteral("%1 %2–%3 s")
                                         .arg(anti ? QStringLiteral("anti-trigger ") + QString::fromStdString(anti->trigger)
                                              : window.once ? QStringLiteral("once") : QStringLiteral("always"))
                                         .arg(window.fromMs / 1000.0, 0, 'f', 2)
                                         .arg(window.toMs / 1000.0, 0, 'f', 2);
            const QString verdict = window.once
                    ? (met ? QStringLiteral("met at %1 s").arg(*at / 1000.0, 0, 'f', 2) : QStringLiteral("never met"))
                    : (met ? QStringLiteral("holds") : at ? QStringLiteral("fails at %1 s").arg(*at / 1000.0, 0, 'f', 2)
                                                          : QStringLiteral("not reached"));
            segments.push_back(QVariantMap{{QStringLiteral("text"), span + QStringLiteral(": ") + verdict},
                                           {QStringLiteral("passed"), met}});
            continue;
        }
        const bool holds = plainHolds(*one.program);
        QStringList values = readoutsOf(one.program->cuda.instructions);
        if (values.isEmpty() && !holds) values.push_back(rule);
        for (const QString &value : values) {
            if (shown.contains(value)) {
                QVariantMap segment = segments[shown.value(value)].toMap();
                segment.insert(QStringLiteral("passed"), segment.value(QStringLiteral("passed")).toBool() && holds);
                segments[shown.value(value)] = segment;
                continue;
            }
            shown.insert(value, segments.size());
            segments.push_back(QVariantMap{{QStringLiteral("text"), value}, {QStringLiteral("passed"), holds}});
        }
    }
    QVariantMap result{
            {QStringLiteral("available"), true},
            {QStringLiteral("passed"), passed},
            {QStringLiteral("segments"), segments},
            {QStringLiteral("message"),
             QStringLiteral("%1 · %2")
                     .arg(passed ? QStringLiteral("Pass")
                                 : QStringLiteral("Fail"))
                     .arg(readouts.join(QStringLiteral(" · ")))}};
    if (instructions.size() == 3 &&
        instructions[0].opcode == Opcode::Scalar &&
        instructions[0].value == Value::Position &&
        instructions[1].opcode == Opcode::Constant &&
        (instructions[2].opcode == Opcode::Greater ||
         instructions[2].opcode == Opcode::GreaterOrEqual ||
         instructions[2].opcode == Opcode::Less ||
         instructions[2].opcode == Opcode::LessOrEqual)) {
        result.insert(QStringLiteral("thresholdAxis"),
                      static_cast<int>(instructions[0].x));
        result.insert(QStringLiteral("thresholdValue"), instructions[1].x);
    }
    return result;
}

int RaceViewerController::cameraPreset() const {
    return cameraPreset_;
}

bool RaceViewerController::carCameraAvailable() const {
    return carCameraAvailable_;
}

QVariantList RaceViewerController::carCameras() const {
    return carCameras_;
}

QVector3D RaceViewerController::carCameraPosition() const {
    return carCameraPosition_;
}

QQuaternion RaceViewerController::carCameraRotation() const {
    return carCameraRotation_;
}

QVector3D RaceViewerController::carCameraTarget() const {
    return carCameraTarget_;
}

double RaceViewerController::carCameraFieldOfView() const {
    return carCameraFieldOfView_;
}

bool RaceViewerController::hideSelectedCar() const {
    return carCameraAvailable_ && carCameraInternal_;
}

QString RaceViewerController::telemetryScript() const {
    return ViewerShared::Instance().telemetryScript();
}

QString RaceViewerController::defaultTelemetryScript() const {
    return DefaultTelemetryScript();
}

void RaceViewerController::setTelemetryScript(const QString &value) {
    ViewerShared::Instance().setTelemetryScript(value);
}

QString RaceViewerController::renderTelemetry(
        const QString &script,
        const QVector3D &cameraPosition) const {
    return renderTelemetryWithContext(script, cameraPosition, {}, false);
}

QString RaceViewerController::renderTelemetryWithContext(
        const QString &script,
        const QVector3D &cameraPosition,
        const QVariantMap &context,
        bool richText) const {
    const RaceViewerRun *const run = selectedRun();
    const RaceViewerFrame frame = run == nullptr
            ? RaceViewerFrame{}
            : SampleTelemetryFrame(run->frames, timeMs_);
    const RaceViewerFrame previous = run == nullptr
            ? RaceViewerFrame{}
            : SampleTelemetryFrame(run->frames, std::max<qint64>(0, timeMs_ - kViewerTickDurationMs));
    const TelemetryRenderResult result = RenderTelemetryTemplate(
            script, cameraPosition, previous, frame,
            run == nullptr ? QString{} : run->name, context, richText,
            app::MapTriggers::ForConditions(loadedMapKey_), run ? carTriggerDistances_ : nullptr);
    return result.error.isEmpty()
            ? result.text
            : QStringLiteral("Telemetry: %1").arg(result.error);
}

QString RaceViewerController::telemetryScriptError(
        const QString &script) const {
    return RenderTelemetryTemplate(script, {}, {}, {}, {}, {}, false, app::MapTriggers::ForConditions(loadedMapKey_)).error;
}

qint64 RaceViewerController::durationMs() const {
    return durationMs_;
}

qint64 RaceViewerController::timelineSeekLimitMs() const {
    const RaceViewerRun *const run = selectedRun();
    return run == nullptr || run->frames.empty()
            ? 0
            : std::clamp<qint64>(
                      run->frames.back().timeMs, 0, durationMs_);
}

qint64 RaceViewerController::timeMs() const {
    return timeMs_;
}

qint64 RaceViewerController::currentTick() const {
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr || run->frames.empty()) {
        return 0;
    }
    return std::clamp<qint64>(
            timeMs_ / static_cast<qint64>(kViewerTickDurationMs),
            0,
            tickCount() - 1);
}

qint64 RaceViewerController::tickCount() const {
    const RaceViewerRun *const run = selectedRun();
    return run == nullptr
            ? 0
            : static_cast<qint64>(run->frames.size());
}

int RaceViewerController::tickDurationMs() const {
    return static_cast<int>(kViewerTickDurationMs);
}

QString RaceViewerController::timeText() const {
    return FormatTime(timeMs_) + QStringLiteral(" / ") +
            FormatTime(durationMs_);
}

namespace {

QVariantMap CheckpointSplitRow(const RaceViewerSplit &split) {
    return {{QStringLiteral("label"), split.isFinish ? RaceViewerController::tr("Finish")
                                                    : RaceViewerController::tr("CP %1").arg(split.index)},
            {QStringLiteral("time"), QString::fromStdString(FormatFixedSplitMilliseconds(
                    static_cast<std::uint64_t>(std::max<std::int64_t>(0, split.timeMs))))},
            {QStringLiteral("timeMs"), static_cast<qlonglong>(split.timeMs)},
            {QStringLiteral("isFinish"), split.isFinish},
            {QStringLiteral("index"), static_cast<qulonglong>(split.index)}};
}

}  // namespace

QVariantList RaceViewerController::checkpointSplits() const {
    QVariantList result;
    const auto *const run = selectedRun();
    if (!run) return result;
    result.reserve(static_cast<qsizetype>(run->checkpointSplits.size()));
    for (const auto &split : run->checkpointSplits) {
        if (split.timeMs > timeMs_) break;
        result.push_back(CheckpointSplitRow(split));
    }
    return result;
}

namespace {

QString PreviewSplitTime(double milliseconds) {
    return QString::fromStdString(FormatFixedSplitMilliseconds(
            static_cast<std::uint64_t>(std::llround(std::max(0.0, milliseconds)))));
}

QString PreviewSplitDelta(double milliseconds) {
    const auto rounded = std::llround(milliseconds);
    return (rounded < 0 ? QStringLiteral("−") : rounded > 0 ? QStringLiteral("+") : QString()) +
           PreviewSplitTime(std::abs(static_cast<double>(rounded)));
}

}  // namespace

bool RaceViewerController::previewSplitsEnabled() const {
    return previewSplitWork_ && previewSplitWork_->enabled;
}

void RaceViewerController::setPreviewSplitsEnabled(bool enabled) {
    if (previewSplitsEnabled() == enabled) return;
    if (!previewSplitWork_) {
        previewSplitWork_ = std::make_unique<PreviewSplitWork>();
        auto &work = *previewSplitWork_;
        work.timer.setSingleShot(true);
        work.timer.setInterval(50);
        connect(&work.timer, &QTimer::timeout, this, &RaceViewerController::launchPreviewSplits);
        connect(&work.watcher, &QFutureWatcher<std::vector<PreviewSplitWork::Hit>>::finished, this, [this] {
            auto &state = *previewSplitWork_;
            state.inFlight = false;
            if (!state.enabled || shuttingDown_) return;
            if (state.revision != state.launched) {
                if (!state.timer.isActive()) state.timer.start();
                return;
            }
            try {
                state.hits = state.watcher.result();
            } catch (const std::exception &) {
                state.hits.clear();
            }
            notifyPreviewSplitRows(true);
        });
    }
    auto &work = *previewSplitWork_;
    work.enabled = enabled;
    if (enabled) {
        schedulePreviewSplits();
    } else {
        work.timer.stop();
        if (work.cancel) work.cancel->store(true, std::memory_order_relaxed);
        disconnect(work.triggerStore);
        work.mapKey.clear();
        work.hits.clear();
        work.visibleRows.clear();
        work.visibleCheckpoints = work.visibleTriggers = 0u;
        ++work.revision;
        if (!shuttingDown_) emit previewSplitRowsChanged();
    }
    emit previewSplitsEnabledChanged();
}

const RaceViewerRun *RaceViewerController::previewComparisonRun() const {
    const auto serial = localSettledComparisonSerial();
    return serial && localComparisonFrames(*serial) ? findRun(QStringLiteral("comparison")) : nullptr;
}

bool RaceViewerController::previewHasComparison() const {
    return previewComparisonRun() != nullptr;
}

void RaceViewerController::schedulePreviewSplits() {
    if (!previewSplitsEnabled() || shuttingDown_) return;
    auto &work = *previewSplitWork_;
    if (work.mapKey != loadedMapKey_) {
        disconnect(work.triggerStore);
        work.mapKey = loadedMapKey_;
        if (!work.mapKey.isEmpty()) {
            work.triggerStore = connect(&app::MapTriggers::Store(work.mapKey), &app::SetupStore::changed,
                                        this, &RaceViewerController::schedulePreviewSplits);
        }
    }
    ++work.revision;
    work.hits.clear();
    if (work.cancel) work.cancel->store(true, std::memory_order_relaxed);
    if (!work.timer.isActive() && !work.inFlight) work.timer.start();
    notifyPreviewSplitRows(true);
}

void RaceViewerController::launchPreviewSplits() {
    if (!previewSplitsEnabled() || shuttingDown_) return;
    auto &work = *previewSplitWork_;
    const RaceViewerRun *const run = selectedRun();
    if (!run || run->frames.size() < 2u || work.inFlight) return;
    auto triggers = app::MapTriggers::ForConditions(loadedMapKey_);
    if (std::none_of(triggers.begin(), triggers.end(), [](const ConditionTrigger &trigger) {
            return trigger.kind == ConditionTrigger::Kind::Box || trigger.kind == ConditionTrigger::Kind::Shape;
        })) return;
    const auto capture = [](const RaceViewerRun *source) {
        std::vector<TriggerTraceFrame> frames;
        if (source) {
            frames.reserve(source->frames.size());
            for (const auto &frame : source->frames) {
                frames.push_back({frame.timeMs, frame.position.x(), frame.position.y(), frame.position.z()});
            }
        }
        return frames;
    };
    work.launched = work.revision;
    work.cancel = std::make_shared<std::atomic_bool>(false);
    // The worker has only immutable trace and geometry snapshots. It does
    // not access the Sandbox, viewer, map store or playback state.
    work.inFlight = true;
    work.watcher.setFuture(QtConcurrent::run(
            [triggers = std::move(triggers), active = capture(run),
             comparison = capture(previewComparisonRun()), cancel = work.cancel] {
        std::vector<PreviewSplitWork::Hit> rows;
        auto found = TriggerEntryEvents(triggers, active, kViewerTickDurationMs, cancel.get());
        if (found.empty() || cancel->load(std::memory_order_relaxed)) return rows;
        const auto compared = TriggerEntryEvents(triggers, comparison, kViewerTickDurationMs, cancel.get());
        if (cancel->load(std::memory_order_relaxed)) return rows;
        std::vector<std::vector<double>> comparisonTimes(triggers.size());
        for (const auto &event : compared) comparisonTimes[event.trigger].push_back(event.timeMs);
        rows.reserve(found.size());
        for (const auto &event : found) {
            const auto &trigger = triggers[event.trigger];
            const auto &times = comparisonTimes[event.trigger];
            const auto delta = event.occurrence < times.size()
                    ? std::optional<double>(event.timeMs - times[event.occurrence]) : std::nullopt;
            rows.push_back({QString::fromStdString(trigger.name), event.timeMs,
                            trigger.kind == ConditionTrigger::Kind::Shape, delta});
        }
        return rows;
    }));
}

void RaceViewerController::notifyPreviewSplitRows(bool force) {
    if (!previewSplitsEnabled() || shuttingDown_) return;
    auto &work = *previewSplitWork_;
    const auto *const run = selectedRun();
    std::size_t checkpoints = 0u;
    if (run) {
        const auto &splits = run->checkpointSplits;
        checkpoints = static_cast<std::size_t>(std::upper_bound(splits.begin(), splits.end(), timeMs_,
                [](auto ms, const auto &split) { return ms < split.timeMs; }) - splits.begin());
    }
    const auto triggers = static_cast<std::size_t>(
            std::upper_bound(work.hits.begin(), work.hits.end(), static_cast<double>(timeMs_),
                    [](double ms, const auto &hit) { return ms < hit.timeMs; }) - work.hits.begin());
    // Each input is already chronological and a seek exposes a prefix of
    // both. At equal times put recorded checkpoints before derived hits,
    // just as when the old stable sort started with the checkpoint list.
    auto checkpoint = work.visibleCheckpoints;
    auto trigger = work.visibleTriggers;
    if (!force && checkpoints == checkpoint && triggers == trigger) return;
    if (!force && checkpoints <= checkpoint && triggers <= trigger) {
        work.visibleRows.resize(static_cast<qsizetype>(checkpoints + triggers));
    } else {
        // A data/selection change invalidates all rows. Normal forward
        // playback instead appends just the newly crossed splits.
        if (force || checkpoints < checkpoint || triggers < trigger) {
            work.visibleRows.clear();
            checkpoint = trigger = 0u;
        }
        const auto *const reference = previewComparisonRun();
        bool uniqueSlot = false;
        if (reference && checkpoint < checkpoints) {
            // Preview splits carry a pickup count, not the physical slot.
            using Role = forevervalidator::experimental::PhysicsSandboxCheckpointTriggerRole;
            std::optional<quint32> slot;
            bool ambiguous = false;
            for (const auto &entry : checkpointTriggers_) {
                if (entry.role != Role::Checkpoint) continue;
                ambiguous = ambiguous || (slot && *slot != entry.checkpointSlot);
                slot = entry.checkpointSlot;
            }
            uniqueSlot = slot.has_value() && !ambiguous;
        }
        while (checkpoint < checkpoints || trigger < triggers) {
            if (checkpoint < checkpoints && (trigger == triggers ||
                    static_cast<double>(run->checkpointSplits[checkpoint].timeMs) <= work.hits[trigger].timeMs)) {
                const auto &split = run->checkpointSplits[checkpoint++];
                auto row = CheckpointSplitRow(split);
                if (reference && (split.isFinish ? split.hasRecordedFinishTime : uniqueSlot)) {
                    const auto matching = std::find_if(reference->checkpointSplits.begin(),
                            reference->checkpointSplits.end(), [&split](const RaceViewerSplit &other) {
                        return split.isFinish ? other.isFinish && other.hasRecordedFinishTime
                                              : !other.isFinish && other.index == split.index;
                    });
                    if (matching != reference->checkpointSplits.end())
                        row.insert(QStringLiteral("delta"), PreviewSplitDelta(
                                static_cast<double>(split.timeMs - matching->timeMs)));
                }
                work.visibleRows.push_back(std::move(row));
            } else {
                const auto &hit = work.hits[trigger++];
                QVariantMap row{{QStringLiteral("label"), hit.name},
                                {QStringLiteral("time"), PreviewSplitTime(hit.timeMs)},
                                {QStringLiteral("timeMs"), hit.timeMs},
                                {QStringLiteral("trigger"), true},
                                {QStringLiteral("shape"), hit.shape}};
                if (reference && hit.deltaMs) row.insert(QStringLiteral("delta"), PreviewSplitDelta(*hit.deltaMs));
                work.visibleRows.push_back(std::move(row));
            }
        }
    }
    work.visibleCheckpoints = checkpoints;
    work.visibleTriggers = triggers;
    emit previewSplitRowsChanged();
}

QVariantList RaceViewerController::previewSplitRows() const {
    return previewSplitsEnabled() ? previewSplitWork_->visibleRows : QVariantList{};
}

std::vector<std::int64_t> RaceViewerController::checkpointTimesMs() const {
    std::vector<std::int64_t> result;
    if (const RaceViewerRun *const run = selectedRun(); run != nullptr) {
        result.reserve(run->checkpointSplits.size());
        for (const RaceViewerSplit &split : run->checkpointSplits) result.push_back(split.timeMs);
    }
    return result;
}

QVariantList RaceViewerController::checkpointChoices() const {
    QVariantList result;
    const RaceViewerRun *const run = selectedRun();
    const std::uint32_t laps = run != nullptr && !run->frames.empty() ? std::max(1u, run->frames.back().totalLaps)
            : loaded_ ? mapLaps_ : 1u;
    std::uint32_t lap = 1u;     // the one the run is in at its end
    std::uint32_t taken = 0u;   // of its checkpoints
    const auto item = [&](const QString &label, std::int64_t timeMs, bool finish, std::uint32_t index, std::uint32_t lap) {
        return QVariantMap{{QStringLiteral("label"), label},
                           {QStringLiteral("timeMs"), static_cast<qlonglong>(timeMs)},
                           {QStringLiteral("finish"), finish},
                           {QStringLiteral("index"), index},
                           {QStringLiteral("lap"), lap},
                           {QStringLiteral("laps"), laps}};
    };
    std::int64_t finishMs = -1;
    if (run != nullptr) {
        // each checkpoint's lap and place in it: a frame that completes a lap
        // gives its last checkpoint (the lap line) to the lap it completes
        std::uint32_t collected = 0u;
        std::uint32_t completed = 0u;
        std::uint32_t lapStart = 0u;
        for (const RaceViewerFrame &frame : run->frames) {
            for (std::uint32_t checkpoint = collected + 1u; checkpoint <= frame.checkpointsCollected; ++checkpoint) {
                const bool closesLap = frame.completedLaps > completed && checkpoint == frame.checkpointsCollected;
                const std::uint32_t ofLap = closesLap ? frame.completedLaps : completed + 1u;
                const std::uint32_t index = checkpoint - lapStart;
                result.append(item(laps > 1 ? tr("CP %1, lap %2").arg(index).arg(ofLap) : tr("CP %1").arg(index),
                                   frame.timeMs, false, index, ofLap));
            }
            if (frame.completedLaps > completed) lapStart = frame.checkpointsCollected;
            collected = std::max(collected, frame.checkpointsCollected);
            completed = std::max(completed, frame.completedLaps);
        }
        lap = completed + 1u;
        taken = collected - std::min(collected, lapStart);
        for (const RaceViewerSplit &split : run->checkpointSplits) {
            if (split.isFinish) finishMs = split.timeMs;
        }
    }
    // the ones the run doesn't reach, to the end of that lap (Distance works its way there)
    if (loaded_ && lap <= laps) {
        for (std::uint32_t index = taken + 1u; index <= mapCheckpoints_; ++index) {
            result.append(item(laps > 1 ? tr("CP %1, lap %2").arg(index).arg(lap) : tr("CP %1").arg(index), -1, false, index, lap));
        }
    }
    result.append(item(tr("Finish"), finishMs, true, 0u, laps));
    return result;
}

bool RaceViewerController::playing() const {
    return playing_;
}

bool RaceViewerController::takeOverOnInput() const {
    // A driving control always takes over the race that plays.
    return true;
}

bool RaceViewerController::manualDriving() const {
    return manualDriving_;
}

bool RaceViewerController::manualSteeringTakenOver() const {
    return manualTakeover_ && steeringTakeoverTimeMs_.has_value();
}

bool RaceViewerController::manualLongitudinalTakenOver() const {
    return manualTakeover_ && longitudinalTakeoverTimeMs_.has_value();
}

bool RaceViewerController::manualLeft() const {
    return manualLeft_;
}

bool RaceViewerController::manualRight() const {
    return manualRight_;
}

bool RaceViewerController::manualAccelerate() const {
    return manualAccelerate_;
}

bool RaceViewerController::manualBrake() const {
    return manualBrake_;
}

bool RaceViewerController::canCopyCurrentInputs() const {
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr) {
        return false;
    }
    return run->id == QStringLiteral("manual")
            ? manualRuntime_ != nullptr
            : !run->inputs.empty();
}

bool RaceViewerController::loaded() const {
    return loaded_;
}

bool RaceViewerController::loading() const {
    return loading_;
}

QString RaceViewerController::statusText() const {
    return statusText_;
}

qint64 RaceViewerController::triangleCount() const {
    return triangleCount_;
}

qint64 RaceViewerController::shadowCount() const { return 0; }

qint64 RaceViewerController::ellipsoidCount() const {
    return carEllipsoids().size();
}

double RaceViewerController::sceneRadius() const { return sceneRadius_; }

QVector3D RaceViewerController::sceneBoundsMin() const {
    return sceneBoundsMin_;
}

QVector3D RaceViewerController::sceneBoundsMax() const {
    return sceneBoundsMax_;
}

QVector3D RaceViewerController::selectedRunPositionAt(double timeMs) const {
    const RaceViewerRun *const selected = selectedRun();
    if (selected == nullptr) return {};
    RaceViewerRun run;
    run.frames = selected->frames;
    run.position = selected->position;
    UpdateRunPose(run, timeMs);
    return run.position;
}

QVector2D
RaceViewerController::cameraClipPlanes(const QVector3D &cameraPosition,
                                       double cameraDistance) const {
    const CameraClipPlanes planes = CalculateCameraClipPlanes(
            cameraPosition, static_cast<float>(cameraDistance), sceneBoundsMin_,
            sceneBoundsMax_);
    return {planes.nearPlane, planes.farPlane};
}

RaceViewerInputSample RaceViewerController::inputSample(qint64 tick) const
        noexcept {
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr || tick < 0 ||
        tick >= static_cast<qint64>(run->frames.size())) {
        return {};
    }
    const RaceViewerFrame &frame =
            run->frames[static_cast<std::size_t>(tick)];
    return {frame.accelerate, frame.brake, frame.steering};
}

void RaceViewerController::beginSearchPreview(std::uint64_t searchId) {
    if (shuttingDown_) return;
    endSearchPreview();
    liveSearchId_ = searchId;
    autoSelectSearchBest_ = true;
}

void RaceViewerController::endSearchPreview() {
    liveSearchId_ = 0;
    liveBestTimer_.stop();
}

void RaceViewerController::showLiveBest() {
    if (liveSearchId_ == 0 || shuttingDown_) return;
    const auto latest = std::find_if(
            improvementPreviews_.begin(), improvementPreviews_.end(), [this](const ImprovementPreview &preview) {
                return preview.searchId == liveSearchId_ && preview.restartNumber == liveBestRestart_;
            });
    if (latest == improvementPreviews_.end()) return;
    // Selected as the finished one would be: unless the user chose another run.
    const bool select = autoSelectSearchBest_ && !previewingHistory_ && !manualDriving_ &&
                        !simulationDebugger_.active() && selectedRunId_ != QStringLiteral("best");
    ++bestRunRevision_;
    upsertRun(QStringLiteral("best"), QStringLiteral("Best"), latest->run.frames, {}, select);
}

void RaceViewerController::completeSearchPreview(std::shared_ptr<const app::SearchCompletion> completion) {
    if (!completion || liveSearchId_ == 0 || completion->searchId != liveSearchId_) return;
    const bool select = autoSelectSearchBest_ && !previewingHistory_ && !manualDriving_ &&
                        !simulationDebugger_.active();
    endSearchPreview();
    // nothing improved: the best is the base, already shown (its frames are not the search's to give)
    if (completion->improvements == 0u && completion->bestTimeline.empty()) return;
    applySearchRun(completion->packsDirectory, completion->replayPath,
                   completion->bestTimeline, completion->bestInputs,
                   completion->simulationBackendId, select, select);
}

void RaceViewerController::addSearchRun(
        const QString &packsDirectory,
        const QString &replayPath,
        const std::vector<SearchTimelineFrame> &frames) {
    addSearchRun(packsDirectory,
                 replayPath,
                 frames,
                 std::vector<SandboxInputEvent>{},
                 QStringLiteral("optimized-cpu"));
}

void RaceViewerController::addSearchRun(
        const QString &packsDirectory,
        const QString &replayPath,
        const std::vector<SearchTimelineFrame> &frames,
        const QString &backendId) {
    addSearchRun(packsDirectory,
                 replayPath,
                 frames,
                 std::vector<SandboxInputEvent>{},
                 backendId);
}

void RaceViewerController::addSearchRun(
        const QString &packsDirectory,
        const QString &replayPath,
        const std::vector<SearchTimelineFrame> &frames,
        const std::vector<SandboxInputEvent> &inputs) {
    addSearchRun(packsDirectory,
                 replayPath,
                 frames,
                 inputs,
                 QStringLiteral("optimized-cpu"));
}

void RaceViewerController::addSearchRun(
        const QString &packsDirectory,
        const QString &replayPath,
        const std::vector<SearchTimelineFrame> &frames,
        const std::vector<SandboxInputEvent> &inputs,
        const QString &backendId) {
    applySearchRun(packsDirectory, replayPath, frames, inputs, backendId, true, true);
}

void RaceViewerController::applySearchRun(
        const QString &rawPacksDirectory, const QString &rawReplayPath,
        const std::vector<SearchTimelineFrame> &frames,
        const std::vector<SandboxInputEvent> &inputs, const QString &backendId,
        bool select, bool loadIfNeeded) {
    if (shuttingDown_) return;
    const QString packsDirectory = CanonicalMapPath(rawPacksDirectory);
    const QString replayPath = CanonicalMapPath(rawReplayPath);
    if (select) stopManualDrive();
    if (frames.empty()) {
        // A GPU search stopped before its newest best got its frames (made on
        // the CPU after the GPU's batch): the Best run takes its inputs, shown
        // with the frames it had (or the base's) until they are made from them.
        const RaceViewerRun *shown = findRun(QStringLiteral("best"));
        if (shown == nullptr || shown->frames.empty()) shown = findRun(QStringLiteral("preview"));
        if (inputs.empty() || shown == nullptr || shown->frames.empty() || !loaded_ ||
            loadedPacksDirectory_ != packsDirectory || loadedReplayPath_ != replayPath) {
            setStatusText(QStringLiteral("Best run produced no viewable frames."));
            return;
        }
        std::vector<RaceViewerFrame> placeholder = shown->frames;
        upsertRun(QStringLiteral("best"), QStringLiteral("Best"), std::move(placeholder), inputs, select);
        scheduleStoredRunRebuilds();
        setStatusText(QStringLiteral("Best run added"));
        return;
    }
    const std::optional<PhysicsBackend> backend =
            ParsePhysicsBackend(backendId.toStdString());
    if (!backend) {
        setStatusText(QStringLiteral("Select a valid physics backend."));
        return;
    }
    PendingRun pending{
            packsDirectory,
            replayPath,
            kAuxiliarySimulationBackend,
            ToViewerFrames(frames),
            inputs, select};
    if (loaded_ && loadedPacksDirectory_ == packsDirectory &&
        loadedReplayPath_ == replayPath) {
        upsertRun(QStringLiteral("best"),
                  QStringLiteral("Best"),
                  std::move(pending.frames),
                  std::move(pending.inputs),
                  select);
        scheduleStoredRunRebuilds();
        setStatusText(QStringLiteral("Best run added"));
        return;
    }
    pendingRun_ = std::move(pending);
    if (loadIfNeeded && workerThread_ == nullptr) {
        beginMapLoad(packsDirectory, replayPath,
                     kAuxiliarySimulationBackend, validationSeed_);
    }
}

void RaceViewerController::addSearchImprovement(
        const QString &rawPacksDirectory,
        const QString &rawReplayPath,
        const std::vector<SearchTimelineFrame> &frames,
        const QString &backendId,
        std::uint64_t searchId,
        std::uint64_t improvementNumber,
        std::uint64_t restartNumber,
        std::chrono::steady_clock::time_point generatedAt) {
    if (shuttingDown_ || generatedAt <= previewClearedAt_) return;
    const QString packsDirectory = CanonicalMapPath(rawPacksDirectory);
    const QString replayPath = CanonicalMapPath(rawReplayPath);
    if (ImprovementPreviewBytes(frames.size()) > kMaximumLiveTrajectoryBytes) {
        setStatusText(QStringLiteral("Live trajectory exceeds the 64 MiB preview budget; saved results are unchanged."));
        return;
    }
    if (searchId == 0u || improvementNumber == 0u ||
        frames.empty()) {
        setStatusText(QStringLiteral(
                "Search improvement produced no viewable trajectory."));
        return;
    }
    const std::optional<PhysicsBackend> backend =
            ParsePhysicsBackend(backendId.toStdString());
    if (!backend) {
        setStatusText(QStringLiteral("Select a valid physics backend."));
        return;
    }

    try {
        PendingImprovement pending{
                packsDirectory,
                replayPath,
                kAuxiliarySimulationBackend,
                searchId,
                restartNumber,
                improvementNumber,
                ToViewerFrames(frames)};
        if (!IsViewableTrajectory(pending.frames)) {
            setStatusText(QStringLiteral(
                    "Search improvement produced an invalid trajectory."));
            return;
        }
        if (loaded_ &&
            loadedPacksDirectory_ == packsDirectory &&
            loadedReplayPath_ == replayPath) {
            upsertImprovementPreview(
                    searchId,
                    restartNumber,
                    improvementNumber,
                    std::move(pending.frames));
            return;
        }
        // While the map loads, keep only the latest improvement per restart.
        const auto queued = std::find_if(
                pendingImprovements_.begin(),
                pendingImprovements_.end(),
                [searchId, restartNumber](const PendingImprovement &entry) {
                    return entry.searchId == searchId &&
                            entry.restartNumber == restartNumber;
                });
        if (queued != pendingImprovements_.end()) {
            if (queued->improvementNumber >= improvementNumber) return;
            *queued = std::move(pending);
        } else {
            while (!pendingImprovements_.empty() &&
                   (pendingImprovements_.size() >= kMaximumLiveTrajectories ||
                    pendingImprovementBytes() + pending.frames.size() * sizeof(RaceViewerFrame) >
                            kMaximumLiveTrajectoryBytes)) {
                pendingImprovements_.erase(pendingImprovements_.begin());
            }
            pendingImprovements_.push_back(std::move(pending));
        }
        if (workerThread_ == nullptr) {
            beginMapLoad(packsDirectory, replayPath,
                         kAuxiliarySimulationBackend, validationSeed_);
        }
    } catch (const std::exception &exception) {
        setStatusText(
                QStringLiteral(
                        "Adding search improvement trajectory failed: %1")
                        .arg(QString::fromUtf8(exception.what())));
    } catch (...) {
        setStatusText(QStringLiteral(
                "Adding search improvement trajectory failed unexpectedly."));
    }
}

quint64 RaceViewerController::retainedImprovementBytes() const {
    quint64 bytes = static_cast<quint64>(latestImprovementGeometry_.vertexData().size() +
                                         earlierImprovementGeometry_.vertexData().size());
    for (const ImprovementPreview &preview : improvementPreviews_)
        bytes += preview.run.frames.size() * sizeof(RaceViewerFrame);
    return bytes;
}

quint64 RaceViewerController::pendingImprovementBytes() const {
    quint64 bytes = 0;
    for (const auto &pending : pendingImprovements_) bytes += pending.frames.size() * sizeof(RaceViewerFrame);
    return bytes;
}

bool RaceViewerController::upsertImprovementPreview(
        std::uint64_t searchId,
        std::uint64_t restartNumber,
        std::uint64_t improvementNumber,
        std::vector<RaceViewerFrame> frames) {
    try {
        if (ImprovementPreviewBytes(frames.size()) > kMaximumLiveTrajectoryBytes) return false;
        auto existing = std::find_if(
                improvementPreviews_.begin(), improvementPreviews_.end(),
                [searchId, restartNumber](const ImprovementPreview &preview) {
                    return preview.searchId == searchId &&
                            preview.restartNumber == restartNumber;
                });
        bool earlierChanged = false;
        if (existing != improvementPreviews_.end()) {
            if (existing->improvementNumber >= improvementNumber) return true;
            existing->improvementNumber = improvementNumber;
            existing->run.frames = std::move(frames);
            earlierChanged = existing + 1 != improvementPreviews_.end();
        } else {
            // The previous latest restart joins the earlier restarts.
            earlierChanged = !improvementPreviews_.empty();
            ImprovementPreview preview;
            preview.searchId = searchId;
            preview.restartNumber = restartNumber;
            preview.improvementNumber = improvementNumber;
            preview.run.frames = std::move(frames);
            improvementPreviews_.push_back(std::move(preview));
        }
        const auto retainedBytes = [this] {
            std::size_t bytes = 0u;
            for (const ImprovementPreview &preview : improvementPreviews_)
                bytes += ImprovementPreviewBytes(preview.run.frames.size());
            return bytes;
        };
        // Drop the oldest restarts beyond the count or vertex budget; the
        // latest restart always stays.
        while (improvementPreviews_.size() > 1u &&
               (improvementPreviews_.size() > kMaximumLiveTrajectories ||
                retainedBytes() > kMaximumLiveTrajectoryBytes)) {
            improvementPreviews_.erase(improvementPreviews_.begin());
            earlierChanged = true;
        }
        rebuildImprovementTrajectories(earlierChanged);
        updateImprovementCars();
        // The search being watched: its newest improvement is the Best car
        // while it runs (the finished search's Best, with its inputs, takes
        // its place at the end).
        if (searchId == liveSearchId_) {
            liveBestRestart_ = restartNumber;
            if (!liveBestTimer_.isActive()) liveBestTimer_.start();
        }
        setStatusText(QStringLiteral("Improvement %1 shown").arg(improvementNumber));
        return true;
    } catch (const std::exception &exception) {
        setStatusText(
                QStringLiteral(
                        "Adding search improvement trajectory failed: %1")
                        .arg(QString::fromUtf8(exception.what())));
    } catch (...) {
        setStatusText(QStringLiteral(
                "Adding search improvement trajectory failed unexpectedly."));
    }
    return false;
}

void RaceViewerController::rebuildImprovementTrajectories(bool earlierChanged) {
    const float markerRadius = static_cast<float>(
            std::clamp(sceneRadius_ * 0.0004, 0.015, 0.15)) * 2.0f;
    // Several restarts share one colored line mesh, so they cost one draw call.
    const auto build = [markerRadius](auto first, auto last, RaceGeometry &geometry) {
        TrajectoryMeshBuffers mesh;
        for (auto preview = first; preview != last; ++preview) {
            const auto &frames = preview->run.frames;
            if (frames.empty()) continue;
            const QColor color = ImprovementColor(preview->restartNumber);
            bool drew = false;
            for (std::size_t i = 1; i < frames.size(); ++i) {
                const auto &start = frames[i - 1u];
                const auto &end = frames[i];
                if ((end.position - start.position).lengthSquared() < 0.000001f) continue;
                AppendPathPoint(mesh, start.position, start.timeMs, color);
                AppendPathPoint(mesh, end.position, end.timeMs, color);
                drew = true;
            }
            if (!drew) {
                const auto &start = frames.front();
                for (const QVector3D &axis : {QVector3D(markerRadius, 0, 0),
                                               QVector3D(0, markerRadius, 0),
                                               QVector3D(0, 0, markerRadius)}) {
                    AppendPathPoint(mesh, start.position - axis, start.timeMs, color);
                    AppendPathPoint(mesh, start.position + axis, start.timeMs, color);
                }
            }
        }
        if (mesh.vertices.isEmpty()) geometry.clearMesh();
        else geometry.setTrajectoryMesh(std::move(mesh), QQuick3DGeometry::PrimitiveType::Lines);
    };
    if (improvementPreviews_.empty()) {
        latestImprovementGeometry_.clearMesh();
        earlierImprovementGeometry_.clearMesh();
    } else {
        build(improvementPreviews_.end() - 1, improvementPreviews_.end(),
              latestImprovementGeometry_);
        if (earlierChanged)
            build(improvementPreviews_.begin(), improvementPreviews_.end() - 1,
                  earlierImprovementGeometry_);
    }

    QVariantList paths;
    paths.reserve(trajectoryPaths_.size() + 2);
    for (const QVariant &entry : trajectoryPaths_) {
        if (entry.toMap().value(QStringLiteral("kind")).toString() !=
            QStringLiteral("improvement"))
            paths.push_back(entry);
    }
    const auto improvementPath = [](const QString &visualId, const QString &name,
                                    double opacity, RaceGeometry *geometry) {
        QVariantMap path;
        path.insert(QStringLiteral("kind"), QStringLiteral("improvement"));
        path.insert(QStringLiteral("visualId"), visualId);
        path.insert(QStringLiteral("name"), name);
        // Each restart keeps its own vertex color; the layer color tints it.
        path.insert(QStringLiteral("color"), QStringLiteral("#ffffff"));
        path.insert(QStringLiteral("vertexColors"), true);
        path.insert(QStringLiteral("opacity"), opacity);
        path.insert(QStringLiteral("visible"), true);
        path.insert(QStringLiteral("geometry"),
                    QVariant::fromValue(static_cast<QObject *>(geometry)));
        return path;
    };
    if (improvementPreviews_.size() > 1u) {
        paths.push_back(improvementPath(
                QStringLiteral("trajectory:improvements:earlier"),
                QStringLiteral("Earlier restarts (%1)")
                        .arg(improvementPreviews_.size() - 1u),
                0.35, &earlierImprovementGeometry_));
    }
    if (!improvementPreviews_.empty()) {
        const ImprovementPreview &latest = improvementPreviews_.back();
        QVariantMap path = improvementPath(
                QStringLiteral("trajectory:improvements:latest"),
                QStringLiteral("Improvement %1 (restart %2)")
                        .arg(latest.improvementNumber)
                        .arg(latest.restartNumber),
                0.96, &latestImprovementGeometry_);
        path.insert(QStringLiteral("searchId"),
                    QVariant::fromValue<qulonglong>(latest.searchId));
        path.insert(QStringLiteral("improvementNumber"),
                    QVariant::fromValue<qulonglong>(latest.improvementNumber));
        path.insert(QStringLiteral("restartNumber"),
                    QVariant::fromValue<qulonglong>(latest.restartNumber));
        paths.push_back(std::move(path));
    }
    trajectoryPaths_ = std::move(paths);
    emit trajectoriesChanged();
}

void RaceViewerController::updateImprovementCars() {
    std::vector<CarInstancing::Instance> instances;
    instances.reserve(improvementPreviews_.size() *
                      static_cast<std::size_t>(ellipsoidCount()));
    for (std::size_t index = 0; index < improvementPreviews_.size(); ++index) {
        ImprovementPreview &preview = improvementPreviews_[index];
        UpdateRunPose(preview.run, presentationMs_);
        QMatrix4x4 car;
        car.translate(preview.run.position);
        car.rotate(preview.run.rotation);
        QColor color = ImprovementColor(preview.restartNumber);
        // Earlier restarts are dimmed like their trajectories.
        if (index + 1u < improvementPreviews_.size()) color.setAlphaF(0.45);
        const QVariantList shapes = carShapes(
                cars_.value(static_cast<qsizetype>(preview.run.carNumber)).toList(), preview.run.carSize);
        for (const QVariant &value : shapes) {
            const QVariantMap ellipsoid = value.toMap();
            QMatrix4x4 transform = car;
            transform.translate(ellipsoid.value(QStringLiteral("position")).value<QVector3D>());
            transform.rotate(ellipsoid.value(QStringLiteral("rotation")).value<QQuaternion>());
            transform.scale(ellipsoid.value(QStringLiteral("radii")).value<QVector3D>());
            instances.push_back({transform, color});
        }
    }
    improvementCars_.setInstances(instances);
}

void RaceViewerController::updateBestTrajectory(
        const QString &name,
        const std::vector<RaceViewerFrame> &frames) {
    try {
        const float radius = static_cast<float>(
                std::clamp(sceneRadius_ * 0.0004, 0.015, 0.15) *
                visualStyle(QStringLiteral("trajectory:best"))
                        .value(QStringLiteral("width"), 3.0).toDouble() /
                3.0);
        TrajectoryMeshBuffers mesh = BuildTrajectoryMesh(frames, radius);
        if (mesh.vertices.isEmpty()) {
            return;
        }
        bestTrajectoryGeometry_.setTrajectoryMesh(std::move(mesh), QQuick3DGeometry::PrimitiveType::Triangles);

        QVariantList paths = trajectoryPaths_;
        const auto existing = std::find_if(
                paths.begin(), paths.end(), [](const QVariant &entry) {
                    return entry.toMap()
                                   .value(QStringLiteral("runId"))
                                   .toString() == QStringLiteral("best");
                });
        const bool visible = existing == paths.end() ||
                existing->toMap()
                        .value(QStringLiteral("visible"), true)
                        .toBool();
        QVariantMap path;
        path.insert(QStringLiteral("kind"), QStringLiteral("run"));
        path.insert(QStringLiteral("runId"), QStringLiteral("best"));
        path.insert(QStringLiteral("visualId"), QStringLiteral("trajectory:best"));
        path.insert(QStringLiteral("name"), name);
        path.insert(QStringLiteral("color"), QStringLiteral("#58a6ff"));
        path.insert(QStringLiteral("opacity"), 0.9);
        path.insert(QStringLiteral("visible"), visible);
        path.insert(
                QStringLiteral("geometry"),
                QVariant::fromValue(
                        static_cast<QObject *>(&bestTrajectoryGeometry_)));
        if (existing == paths.end()) {
            paths.push_back(path);
        } else {
            *existing = path;
        }
        trajectoryPaths_ = std::move(paths);
        emit trajectoriesChanged();
    } catch (const std::exception &exception) {
        setStatusText(
                QStringLiteral("Updating the Best trajectory failed: %1")
                        .arg(QString::fromUtf8(exception.what())));
    } catch (...) {
        setStatusText(QStringLiteral(
                "Updating the Best trajectory failed unexpectedly."));
    }
}

void RaceViewerController::refreshStyledTrajectory(const QString &runId) {
    const auto run = std::find_if(
            runs_.begin(), runs_.end(), [&runId](const RaceViewerRun &entry) {
                return entry.id == runId;
            });
    if (run == runs_.end() || run->frames.empty()) return;
    const QString visualId = QStringLiteral("trajectory:") + runId;
    const float radius = static_cast<float>(
            std::clamp(sceneRadius_ * 0.0004, 0.015, 0.15) *
            visualStyle(visualId)
                    .value(QStringLiteral("width"), 3.0).toDouble() / 3.0);
    const TrajectoryMeshBuffers mesh = BuildTrajectoryMesh(run->frames, radius);
    if (mesh.vertices.isEmpty()) return;
    RaceGeometry &geometry = runId == QLatin1String("best") ? bestTrajectoryGeometry_
            : runId == QLatin1String("comparison")               ? comparisonTrajectoryGeometry_
                                                                 : inputPreviewGeometry_;
    geometry.setTrajectoryMesh(mesh, QQuick3DGeometry::PrimitiveType::Triangles);
}

void RaceViewerController::setTimeMs(qint64 value) {
    // The race being driven is shown earlier only while it stands still;
    // play goes on from there (resolveLiveSeek).
    if (manualDriving_ && playing_) {
        return;
    }
    const qint64 clamped = std::clamp<qint64>(value, 0, durationMs_);
    if (timeMs_ == clamped &&
        presentationMs_ == static_cast<double>(clamped)) {
        return;
    }
    timeMs_ = clamped;
    presentationMs_ = static_cast<double>(clamped);
    updatePose();
    emit timeChanged();
}

void RaceViewerController::setPresentationTime(double value) {
    const double clamped = std::clamp(value, 0.0, static_cast<double>(durationMs_));
    if (presentationMs_ == clamped) {
        return;
    }
    presentationMs_ = clamped;
    timeMs_ = static_cast<qint64>(std::floor(clamped));
    updatePose();
    emit timeChanged();
}

double RaceViewerController::presentationTimeMs() const {
    return presentationMs_;
}

void RaceViewerController::setCurrentTick(qint64 tick) {
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr || run->frames.empty()) {
        setTimeMs(0);
        return;
    }
    const qint64 clamped = std::clamp<qint64>(tick, 0, tickCount() - 1);
    setTimeMs(std::min<qint64>(
            durationMs_,
            clamped * static_cast<qint64>(kViewerTickDurationMs)));
}

void RaceViewerController::setSelectedRunId(const QString &value) {
    if (manualDriving_) {
        if (value == QStringLiteral("manual")) {
            return;
        }
        endLive();
    }
    if (simulationDebugger_.active() && value != QStringLiteral("debug")) {
        stopSimulationDebugger();
    }
    const auto selected = std::find_if(
            runs_.begin(), runs_.end(), [&value](const RaceViewerRun &run) {
                return run.id == value;
            });
    if (selected == runs_.end()) return;
    autoSelectSearchBest_ = false;
    if (selectedRunId_ == value) {
        return;
    }
    pause();
    selectedRunId_ = value;
    refreshSelectedRun();
    emit selectedRunChanged();
    emit timelineChanged();
    emit timeChanged();
}

void RaceViewerController::setPreviewInputScript(const QString &value) {
    if (previewInputScript_ == value) {
        return;
    }
    previewInputScript_ = value;
    playedInputPreviewSerial_ = 0u;
    emit previewInputScriptChanged();
    if (loaded_ && !loading_ && !manualDriving_) {
        scheduleInputPreviewRebuild();
    }
}

void RaceViewerController::refreshInputPreview() {
    scheduleInputPreviewRebuild();
}

void RaceViewerController::focusInputPreview() {
    stopManualDrive();
    stopSimulationDebugger();
    selectNextInputPreview_ = true;
    setSelectedRunId(QStringLiteral("preview"));
    jumpToStart();
}


std::optional<quint64> RaceViewerController::localSettledInputPreviewSerial(
        const QString &exactInputs, bool historyPreview) const {
    if (QThread::currentThread()!=thread() || !loaded_ || loading_ || shuttingDown_ || manualDriving_ ||
        rewinding_ || simulationDebugger_.active() || selectedRunId_!=QLatin1String("preview") ||
        previewingHistory_!=historyPreview || !playedInputPreviewSerial_ ||
        playedInputPreviewSerial_!=inputPreviewSerial_ || inputPreviewBuildPending_ || inputPreviewThread_ ||
        exactInputs.isEmpty() || exactInputs.size()>1024*1024 || exactInputs!=previewInputScript_) return {};
    const auto *const run=selectedRun();
    if (!run || run->frames.size()<2) return {};
    return playedInputPreviewSerial_;
}

app::ReplayEventSnapshot RaceViewerController::localReplayEventSnapshot() const {
    app::ReplayEventSnapshot snapshot;
    const auto *run = selectedRun();
    if (!run || loading() || !loaded() || run->frames.empty()) return snapshot;
    snapshot.identity = {run->id, loadSerial_, runGeometryRevision_};
    snapshot.currentMs = timeMs_;
    // Live hints can extend the editor's duration toward the search
    // horizon. Do not promise to seek to an unsampled tick or clamp it.
    snapshot.durationMs = std::min<qint64>(durationMs_, run->frames.back().timeMs);
    snapshot.tickMs = kViewerTickDurationMs;
    // This is the whole loaded run. checkpointSplits() is a public view
    // clipped to the current playhead and can't resolve a future pickup.
    snapshot.splits.reserve(run->checkpointSplits.size());
    for (const auto &split : run->checkpointSplits)
        snapshot.splits.push_back({split.index, split.timeMs, split.isFinish, split.hasRecordedFinishTime});
    return snapshot;
}

std::optional<quint64> RaceViewerController::localSettledComparisonSerial() const {
    if (QThread::currentThread()!=thread() || !loaded_ || loading_ || shuttingDown_ ||
        loadedMapKey_.isEmpty() || comparisonThread_ || !comparison_ || !playedComparisonSerial_ ||
        comparison_->mapKey!=loadedMapKey_)
        return std::nullopt;
    return playedComparisonSerial_;
}

const std::vector<RaceViewerFrame> *RaceViewerController::localComparisonFrames(quint64 expectedSerial) const {
    if (!expectedSerial || localSettledComparisonSerial() != expectedSerial) return nullptr;
    const auto *const run = findRun(QStringLiteral("comparison"));
    if (!run || run == selectedRun() || run->frames.empty()) return nullptr;
    return &run->frames;
}

app::LocalPlayedCheckpointPair RaceViewerController::localPlayedCheckpointPair(
        const QString &exactHistoryInputs) const {
    using Pair=app::LocalPlayedPairState;
    using Clock=app::LocalPickupClockState;
    app::LocalPlayedCheckpointPair pair;
    if (QThread::currentThread()!=thread() || !loaded_ || loading_ || shuttingDown_ || manualDriving_ ||
        rewinding_ || simulationDebugger_.active() || loadedMapKey_.isEmpty()) return pair;
    const auto compared=localSettledComparisonSerial();
    if (!compared) {
        pair.status=Pair::NeedComparison;
        return pair;
    }
    const auto *const historyRun=findRun(QStringLiteral("preview"));
    const auto *const referenceRun=findRun(QStringLiteral("comparison"));
    const auto settled=localSettledInputPreviewSerial(exactHistoryInputs,true);
    if (!historyRun || !referenceRun || !settled || loadedValidationSeed_.has_value() ||
        loadedBackend_!=kAuxiliarySimulationBackend) return pair;

    // Viewer frames carry a collected count, not the physical trigger ID.
    // Only one ordinary checkpoint slot makes the two first pickups
    // unambiguously the same gate. Never infer a slot from geometry/proximity.
    using Role=forevervalidator::experimental::PhysicsSandboxCheckpointTriggerRole;
    std::optional<quint32> uniqueSlot;
    for (const auto &trigger:checkpointTriggers_) {
        if (trigger.role!=Role::Checkpoint) continue;
        if (uniqueSlot && *uniqueSlot!=trigger.checkpointSlot) {
            pair.status=Pair::AmbiguousCourse;
            return pair;
        }
        uniqueSlot=trigger.checkpointSlot;
    }
    if (!uniqueSlot || (!historyRun->frames.empty() && historyRun->frames.front().totalLaps>1u) ||
        (!referenceRun->frames.empty() && referenceRun->frames.front().totalLaps>1u)) {
        pair.status=Pair::AmbiguousCourse;
        return pair;
    }

    const auto candidate=app::ReadObservedSingleCheckpoint(historyRun->frames);
    const auto reference=app::ReadObservedSingleCheckpoint(referenceRun->frames);
    if (candidate.status==Clock::Unreliable || reference.status==Clock::Unreliable) {
        pair.status=Pair::UnreliableClock;
        return pair;
    }
    if (!candidate.timeMs || !reference.timeMs) { pair.status=Pair::MissingPickup; return pair; }
    pair.status=Pair::Ready;
    pair.mapKey=loadedMapKey_;
    pair.comparisonName=comparison_->name.simplified().left(120);
    pair.historyRun={historyRun->id,loadSerial_,runGeometryRevision_};
    pair.comparisonRun={referenceRun->id,loadSerial_,runGeometryRevision_};
    pair.historyPreviewSerial=*settled;
    pair.comparisonSerial=*compared;
    pair.checkpointSlot=*uniqueSlot;
    pair.historyPickupMs=candidate.timeMs;
    pair.comparisonPickupMs=reference.timeMs;
    return pair;
}

std::optional<qint64> RaceViewerController::localCheckpointTime(int number, bool next) const {
    // Composed mutations and standalone seek resolve the same actual
    // selected-run pickup, including the same ambiguity/finish rules.
    if (number < 0 || (number > 0 && next)) return std::nullopt;
    const auto kind = next ? app::ReplayEventKind::Next
            : number > 0 ? app::ReplayEventKind::Number : app::ReplayEventKind::Only;
    const auto resolved = app::ResolveReplayEvent({kind, number, 0}, localReplayEventSnapshot());
    return resolved.status == app::ReplayEventStatus::Unique ? resolved.timeMs : std::nullopt;
}

void RaceViewerController::seekAndRemember(qint64 to) {
    const auto from=timeMs_;
    setTimeMs(to);
    jumps_.record(loadSerial_,selectedRunId_,from,timeMs_);
}

qint64 RaceViewerController::previousJumpOrRewind() {
    return jumps_.back(loadSerial_,selectedRunId_,timeMs_);
}

QString RaceViewerController::goTo(const QString &text) {
    GoToContext context;
    context.currentMs = timeMs_;
    context.durationMs = durationMs_;
    context.tickMs = kViewerTickDurationMs;
    if (const RaceViewerRun *const run = selectedRun()) {
        for (const RaceViewerSplit &split : run->checkpointSplits)
            context.marks.push_back({split.timeMs, static_cast<int>(split.index), split.isFinish});
    }
    const GoToResult result = ResolveGoTo(text, context);
    if (!result.timeMs) return result.error;
    // the race being driven stands still to be looked at earlier
    if (manualDriving_ && playing_) pause();
    seekAndRemember(*result.timeMs);
    return {};
}

void RaceViewerController::showInputPreview() {
    if (selectedRunId_ == QStringLiteral("preview") && !manualDriving_) return;
    if (manualDriving_) stopManualDrive();
    if (findRun(QStringLiteral("preview")) != nullptr) {
        const qint64 tick = currentTick();
        setSelectedRunId(QStringLiteral("preview"));
        setCurrentTick(tick);
    } else {
        selectNextInputPreview_ = true;
    }
}

void RaceViewerController::setSimulationHorizonMs(qint64 value) {
    constexpr qint64 maximumHorizonMs = 2147481040;
    if (value < kViewerTickDurationMs || value > maximumHorizonMs ||
        value % kViewerTickDurationMs != 0 ||
        simulationHorizonMs_ == value) {
        return;
    }
    simulationHorizonMs_ = value;
    cancelInputPreviewBuild();
    emit simulationHorizonMsChanged();
    if (!loaded_) {
        return;
    }
    stopSimulationDebugger();
    stopManualDrive();
    scheduleInputPreviewRebuild();
    scheduleStoredRunRebuilds();
}

void RaceViewerController::setPreviewAfterInputsMs(qint64 value) {
    if (value < -1) value = -1;
    if (previewAfterInputsMs_ == value) return;
    previewAfterInputsMs_ = value;
    cancelInputPreviewBuild();
    if (!loaded_) return;
    scheduleInputPreviewRebuild();
    scheduleStoredRunRebuilds();
}

std::uint32_t RaceViewerController::horizonFor(const QString &script) const {
    if (previewAfterInputsMs_ < 0) return static_cast<std::uint32_t>(simulationHorizonMs_);
    const InputScriptParseResult parsed = ParseInputScript(script.toStdString());
    qint64 last = 0;
    if (parsed) {
        for (const ParsedInputCommand &command : parsed.commands) last = std::max<qint64>(last, command.userTimeMs);
    }
    // on the 10 ms tick
    const qint64 end = (last + previewAfterInputsMs_ + kViewerTickDurationMs - 1) / kViewerTickDurationMs *
                       kViewerTickDurationMs;
    return static_cast<std::uint32_t>(std::clamp<qint64>(end, kViewerTickDurationMs, kMaximumSimulationHorizonMs));
}

void RaceViewerController::setTakeOverOnInput(bool value) {
    if (takeOverOnInput_ == value) {
        return;
    }
    takeOverOnInput_ = value;
    emit takeOverOnInputChanged();
}

void RaceViewerController::setCameraPreset(int value) {
    const int clamped = std::clamp(value, 1, 3);
    if (cameraPreset_ == clamped) {
        return;
    }
    cameraPreset_ = clamped;
    app::AppSettings::Instance().setValue(
            QStringLiteral("viewer/cameraPreset"), cameraPreset_);
    if (cameraResources_) {
        cameraRuntime_ =
                std::make_unique<RaceCameraRuntime>(cameraResources_);
    } else {
        cameraRuntime_.reset();
    }
    emit cameraPresetChanged();
    updateCarCamera();
}

void RaceViewerController::play() {
    if (shuttingDown_) return;
    if (simulationDebugger_.active()) {
        RaceViewerRun *const debugRun = selectedRun();
        if (!loaded_ || manualDriving_ || playing_ || debugRun == nullptr ||
            debugRun->id != QStringLiteral("debug")) {
            return;
        }
        timeMs_ = debugRun->frames.empty() ? 0 : debugRun->frames.back().timeMs;
        updatePose();
        emit timeChanged();
        simulationDebugger_.play();
        return;
    }
    if (playing_ || rewinding_) {
        return;
    }
    if (manualDriving_) {
        if (timeMs_ < durationMs_) {
            resolveLiveSeek();
        }
        if (manualDriving_) {
            resumeLive();
            return;
        }
        if (playing_) {
            return;
        }
    }
    const RaceViewerRun *const run = selectedRun();
    if (!loaded_ || manualDriving_ || run == nullptr ||
        run->frames.empty()) {
        return;
    }
    if (timeMs_ >= durationMs_) {
        setCurrentTick(0);
    }
    playbackStartMs_ = presentationMs_;
    playbackClock_.restart();
    playbackTimer_.start();
    setPlaying(true);
}

void RaceViewerController::pause() {
    playbackTimer_.stop();
    manualDriveTimer_.stop();
    if (manualDriving_ && playing_ && timeMs_ != durationMs_) {
        // Paused, the race being driven shows its newest tick.
        timeMs_ = durationMs_;
        presentationMs_ = static_cast<double>(durationMs_);
        updatePose();
        emit timeChanged();
    }
    if (simulationDebugger_.active()) {
        simulationDebugger_.pause();
    }
    setPlaying(false);
}

void RaceViewerController::togglePlayback() {
    if (playing_) {
        pause();
    } else {
        play();
    }
}

void RaceViewerController::jumpToStart() {
    pause();
    seekAndRemember(0);
}

void RaceViewerController::jumpToEnd() {
    pause();
    seekAndRemember(durationMs_);
}

void RaceViewerController::startManualDrive() {
    if (shuttingDown_) return;
    if (manualDriving_) {
        return;
    }
    if (!loaded_ || loading_ || manualRuntime_ == nullptr) {
        setStatusText(QStringLiteral(
                "Load a map before starting manual drive."));
        return;
    }

    if (simulationDebugger_.active()) {
        stopSimulationDebugger();
    }
    cancelInputPreviewBuild();
    cancelStoredRunRebuilds();
    pause();
    if (!resetManualDriveSession(QStringLiteral("Manual drive"))) {
        return;
    }
    manualDriving_ = true;
    emit manualDrivingChanged();
}

bool RaceViewerController::resetManualDriveSession(
        const QString &status,
        bool preserveHeldInputs) {
    if (manualRuntime_ == nullptr) {
        setStatusText(QStringLiteral(
                "Manual drive failed: physics runtime is unavailable."));
        return false;
    }
    auto restored =
            manualRuntime_->sandbox.RestoreState(
                    manualRuntime_->initialState);
    if (!restored) {
        setStatusText(
                QStringLiteral("Manual drive failed: %1")
                        .arg(SandboxErrorText(restored.Error())));
        return false;
    }
    auto resized = manualRuntime_->sandbox.SetSimulationHorizonMs(
            static_cast<std::uint32_t>(simulationHorizonMs_));
    if (!resized) {
        setStatusText(
                QStringLiteral("Manual drive failed: %1")
                        .arg(SandboxErrorText(resized.Error())));
        return false;
    }
    manualRuntime_->state = resized.Value();
    manualRuntime_->simulationHorizonMs =
            static_cast<std::uint32_t>(simulationHorizonMs_);
    resetManualTakeoverState();
    manualRuntime_->driverInputs.clear();
    if (preserveHeldInputs) {
        appendHeldManualInputs(static_cast<std::int32_t>(
                manualRuntime_->state.timeMs));
    } else {
        resetManualInputState();
    }
    if (!replaceManualInputs()) {
        return false;
    }

    upsertRun(
            QStringLiteral("manual"),
            QStringLiteral("Manual"),
            {ToViewerFrame(manualRuntime_->state)},
            {},
            true);
    manualDriveStartTick_ =
            static_cast<qint64>(manualRuntime_->state.tick);
    liveChainTakeoverMs_ = 0;
    liveRootRunId_ = QStringLiteral("preview");
    setStatusText(status);
    manualDriveClock_.restart();
    manualDriveTimer_.start();
    setPlaying(true);
    return true;
}

void RaceViewerController::stopManualDrive() {
    finishManualDrive(QStringLiteral("Manual drive stopped"), true);
}

bool RaceViewerController::giveUpManualDrive() {
    if (!manualDriving_ || manualRuntime_ == nullptr) {
        return false;
    }
    if (manualTakeover_) {
        const QString sourceRunId = takeoverSourceRunId_;
        const auto source = std::find_if(
                runs_.begin(), runs_.end(), [&sourceRunId](
                        const RaceViewerRun &run) {
                    return run.id == sourceRunId;
                });
        if (source == runs_.end()) {
            setStatusText(QStringLiteral(
                    "Restarting the source race failed because it is no "
                    "longer available."));
            return false;
        }
        const QString sourceName = source->name;
        pause();
        endLive();
        setSelectedRunId(sourceRunId);
        setCurrentTick(0);
        play();
        setStatusText(QStringLiteral("%1 restarted").arg(sourceName));
        return true;
    }
    manualDriveTimer_.stop();
    if (!resetManualDriveSession(
                QStringLiteral("Manual drive restarted"), true)) {
        finishManualDrive(statusText_, false);
        return false;
    }
    return true;
}

bool RaceViewerController::respawnManualDrive() {
    if (!manualDriving_ || manualRuntime_ == nullptr) {
        return false;
    }
    const std::uint64_t maximumEventTime =
            static_cast<std::uint64_t>(
                    std::numeric_limits<std::int32_t>::max());
    if (manualRuntime_->state.timeMs >
        maximumEventTime - 2u * kViewerTickDurationMs) {
        setStatusText(QStringLiteral(
                "Manual drive failed: respawn time is outside the "
                "supported race range."));
        return false;
    }
    const std::int32_t eventTime = static_cast<std::int32_t>(
            manualRuntime_->state.timeMs + kViewerTickDurationMs);
    const std::size_t previousEventCount =
            manualRuntime_->driverInputs.size();
    manualRuntime_->driverInputs.push_back(
            ManualSwitchEvent(
                    eventTime,
                    PhysicsSandboxInputAction::Respawn,
                    true));
    appendHeldManualInputs(eventTime + kViewerTickDurationMs);
    if (!replaceManualInputs()) {
        manualRuntime_->driverInputs.resize(previousEventCount);
        return false;
    }
    setStatusText(QStringLiteral("Manual drive: respawn queued"));
    return true;
}

bool RaceViewerController::startSimulationDebugger() {
    if (shuttingDown_) return false;
    if (!loaded_ || loading_ || manualRuntime_ == nullptr ||
        !simulationDebugger_.available()) {
        setStatusText(QStringLiteral(
                "Load a map before starting native source debugging."));
        return false;
    }

    pause();
    if (manualDriving_) {
        stopManualDrive();
    }
    upsertRun(
            QStringLiteral("debug"),
            QStringLiteral("Reference source"),
            {ToViewerFrame(manualRuntime_->state)},
            {},
            true);
    RaceViewerRun *const run = selectedRun();
    if (run != nullptr && run->id == QStringLiteral("debug")) {
        run->frames.clear();
        refreshSelectedRun();
        emit timelineChanged();
        emit timeChanged();
    }
    const bool started = simulationDebugger_.startSession(
            loadedPacksDirectory_,
            loadedReplayPath_,
            simulationHorizonMs_,
            previewInputScript_,
            loadedValidationSeed_ ? static_cast<qint64>(*loadedValidationSeed_) : -1);
    if (!started) discardEmptyDebugRun();
    setStatusText(simulationDebugger_.statusText());
    return started;
}

void RaceViewerController::discardEmptyDebugRun() {
    const auto debugRun = std::find_if(
            runs_.begin(), runs_.end(), [](const RaceViewerRun &run) {
                return run.id == QStringLiteral("debug");
            });
    if (debugRun == runs_.end() || !debugRun->frames.empty()) return;
    const bool selected = selectedRunId_ == QStringLiteral("debug");
    runs_.erase(debugRun);
    emit runsChanged();
    if (selected) {
        const auto preview = std::find_if(
                runs_.begin(), runs_.end(), [](const RaceViewerRun &run) {
                    return run.id == QStringLiteral("preview");
                });
        selectedRunId_ = preview != runs_.end() ? preview->id
                : runs_.empty() ? QString{} : runs_.front().id;
        emit selectedRunChanged();
    }
    refreshSelectedRun();
    emit timelineChanged();
    emit timeChanged();
}

void RaceViewerController::stopSimulationDebugger() {
    if (!simulationDebugger_.active()) {
        discardEmptyDebugRun();
        return;
    }
    pause();
    simulationDebugger_.stopSession();
    discardEmptyDebugRun();
    setStatusText(QStringLiteral("Native source debugging stopped"));
}

bool RaceViewerController::isMapLoaded(const QString &packsDirectory,
                                       const QString &replayPath) const {
    return loaded_ && !loading_ &&
            loadedPacksDirectory_ == CanonicalMapPath(packsDirectory) &&
            loadedReplayPath_ == CanonicalMapPath(replayPath) && loadedSourceEpoch_ == ScenarioEpoch(replayPath) &&
            loadedValidationSeed_ == validationSeed_;
}

void RaceViewerController::setValidationSeed(std::optional<std::uint32_t> seed) {
    validationSeed_ = seed;
}

void RaceViewerController::setManualInput(const QString &input,
                                         bool active) {
    if (manualRuntime_ == nullptr) {
        return;
    }
    if (input == QStringLiteral("left")) heldLeft_ = active;
    else if (input == QStringLiteral("right")) heldRight_ = active;
    else if (input == QStringLiteral("accelerate")) heldAccelerate_ = active;
    else if (input == QStringLiteral("brake")) heldBrake_ = active;
    // Paused, the controls do nothing; held ones apply once it runs.
    if (!playing_) {
        return;
    }
    if (!manualDriving_) {
        if (active && beginManualTakeover(input, active)) {
            keyboardAccelerate_ = heldAccelerate_;
            keyboardBrake_ = heldBrake_;
        }
        return;
    }
    if (input == QStringLiteral("accelerate")) {
        keyboardAccelerate_ = active;
        active = active || gamepadAccelerate_;
    } else if (input == QStringLiteral("brake")) {
        keyboardBrake_ = active;
        active = active || gamepadBrake_;
    }
    if (input == QStringLiteral("accelerate") || input == QStringLiteral("brake")) {
        // (a held key the axis took over with is the keyboard's too)
        keyboardAccelerate_ = heldAccelerate_;
        keyboardBrake_ = heldBrake_;
    }
    if (!applyManualInput(input, active)) {
        finishManualDrive(statusText_, false);
        return;
    }
    if (input == QStringLiteral("left") || input == QStringLiteral("right")) {
        appliedAnalogSteering_ = 0;
        if (!manualLeft_ && !manualRight_)
            setGamepadInput(gamepadSteering_, gamepadAccelerate_, gamepadBrake_);
    }
    emit manualInputChanged();
}

void RaceViewerController::setGamepadInput(int steering, bool accelerate, bool brake) {
    if (!manualRuntime_) return;
    steering = std::clamp(steering, -65536, 65536);
    if (!playing_) {
        return;
    }
    if (!manualDriving_) {
        if (!takeOverOnInput_ || !playing_ || (!steering && !accelerate && !brake)) return;
        if (!beginManualTakeover(steering ? QStringLiteral("left") :
                accelerate ? QStringLiteral("accelerate") : QStringLiteral("brake"), false)) return;
    }
    const bool oldAccelerate = gamepadAccelerate_;
    const bool oldBrake = gamepadBrake_;
    gamepadAccelerate_ = accelerate;
    gamepadBrake_ = brake;
    gamepadSteering_ = steering;
    bool okay = true;
    if (accelerate != oldAccelerate)
        okay = applyManualInput(QStringLiteral("accelerate"), accelerate || keyboardAccelerate_);
    if (okay && brake != oldBrake)
        okay = applyManualInput(QStringLiteral("brake"), brake || keyboardBrake_);
    if (okay && !manualLeft_ && !manualRight_ && steering != appliedAnalogSteering_) {
        // Establish the steering takeover boundary through the same path as
        // keyboard input, then record the analog value for the next 10 ms tick.
        okay = applyManualInput(QStringLiteral("left"), false);
        if (okay) {
            const auto time = manualRuntime_->state.timeMs + kViewerTickDurationMs;
            if (time > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {
                setStatusText(QStringLiteral("Manual drive failed: input time is outside the supported race range."));
                okay = false;
            } else {
                const auto size = manualRuntime_->driverInputs.size();
                manualRuntime_->driverInputs.push_back(ManualAnalogInputEvent(
                        static_cast<std::int32_t>(time), PhysicsSandboxInputAction::Steer, steering));
                okay = replaceManualInputs();
                if (!okay) manualRuntime_->driverInputs.resize(size);
                else appliedAnalogSteering_ = steering;
            }
        }
    }
    if (!okay) finishManualDrive(statusText_, false);
    emit manualInputChanged();
}

bool RaceViewerController::beginManualTakeover(const QString &input,
                                               bool active) {
    if (!playing_ || manualRuntime_ == nullptr || !loaded_ || loading_) {
        return false;
    }
    const RaceViewerRun *const sourceRun = selectedRun();
    // the comparison car is another replay's race: it is watched, not driven
    if (sourceRun == nullptr || sourceRun->frames.empty() ||
        sourceRun->id == QLatin1String("comparison")) {
        return false;
    }
    if (input != QStringLiteral("left") &&
        input != QStringLiteral("right") &&
        input != QStringLiteral("accelerate") &&
        input != QStringLiteral("brake")) {
        return false;
    }
    const qint64 sourceTick = currentTick();
    std::vector<RaceViewerFrame> prefix;
    for (const RaceViewerFrame &frame : sourceRun->frames) {
        if (frame.timeMs > sourceTick * kViewerTickDurationMs) break;
        prefix.push_back(frame);
    }
    const QString sourceId = sourceRun->id;
    pause();
    if (!goLiveFrom(*sourceRun, sourceTick, inputHistoryForRun(*sourceRun),
                    std::move(prefix))) {
        play();
        return false;
    }
    if (!applyManualInput(input, active)) {
        const QString status = statusText_;
        endLive();
        setSelectedRunId(sourceId);
        setStatusText(status);
        play();
        return false;
    }
    setStatusText(QStringLiteral("Driving"));
    // The key pressed takes over its axis only.
    resumeLive(false);
    return true;
}

const RaceViewerRun *RaceViewerController::findRun(const QString &id) const {
    const auto found = std::find_if(
            runs_.begin(), runs_.end(),
            [&id](const RaceViewerRun &run) { return run.id == id; });
    return found == runs_.end() ? nullptr : &*found;
}

bool RaceViewerController::goLiveFrom(const RaceViewerRun &source,
                                      qint64 tick,
                                      std::vector<SandboxInputEvent> inputs,
                                      std::vector<RaceViewerFrame> prefix) {
    // Driving over an attempt carries on its race: its takeover stays the
    // race's first.
    const bool attempt = source.attemptNumber > 0;
    return goLive(attempt ? source.sourceRunId : source.id,
                  attempt ? source.takeoverTimeMs : std::nullopt, tick,
                  std::move(inputs), std::move(prefix));
}

bool RaceViewerController::goLive(const QString &rootRunId,
                                  std::optional<std::int32_t> chainTakeoverMs,
                                  qint64 tick,
                                  std::vector<SandboxInputEvent> inputs,
                                  std::vector<RaceViewerFrame> prefix) {
    if (manualRuntime_ == nullptr) {
        return false;
    }
    const auto fail = [this](const QString &message) {
        setStatusText(message);
        return false;
    };
    auto restored = manualRuntime_->sandbox.RestoreState(
            manualRuntime_->initialState);
    if (!restored) {
        return fail(QStringLiteral("Manual takeover failed: %1")
                            .arg(SandboxErrorText(restored.Error())));
    }
    const std::uint32_t horizon = static_cast<std::uint32_t>(std::min<qint64>(
            std::max<qint64>(simulationHorizonMs_,
                             (tick + 1000) * kViewerTickDurationMs),
            kMaximumSimulationHorizonMs));
    auto resized = manualRuntime_->sandbox.SetSimulationHorizonMs(horizon);
    if (!resized) {
        return fail(QStringLiteral("Manual takeover failed: %1")
                            .arg(SandboxErrorText(resized.Error())));
    }
    manualRuntime_->state = resized.Value();
    manualRuntime_->simulationHorizonMs = horizon;
    auto replaced = manualRuntime_->sandbox.ReplaceInputs(inputs);
    if (!replaced) {
        return fail(QStringLiteral("Manual takeover failed: %1")
                            .arg(SandboxErrorText(replaced.Error())));
    }
    const std::uint64_t targetTick =
            static_cast<std::uint64_t>(std::max<qint64>(0, tick));
    if (targetTick > manualRuntime_->state.tick) {
        auto advanced = manualRuntime_->sandbox.AdvanceTicks(
                static_cast<std::uint32_t>(targetTick -
                                           manualRuntime_->state.tick));
        if (!advanced) {
            return fail(QStringLiteral("Manual takeover failed: %1")
                                .arg(SandboxErrorText(advanced.Error())));
        }
        manualRuntime_->state = advanced.Value();
    }
    if (simulationDebugger_.active()) {
        simulationDebugger_.stopSession();
    }
    takeoverSourceInputs_ = std::move(inputs);
    takeoverSourceRunId_ = rootRunId;
    liveRootRunId_ = rootRunId;
    liveChainTakeoverMs_ = chainTakeoverMs;
    manualRuntime_->driverInputs.clear();
    steeringTakeoverTimeMs_.reset();
    longitudinalTakeoverTimeMs_.reset();
    manualTakeover_ = true;
    manualLeft_ = manualRight_ = manualAccelerate_ = manualBrake_ = false;
    appliedAnalogSteering_ = 0;

    const RaceViewerFrame takeoverFrame = ToViewerFrame(manualRuntime_->state);
    if (!prefix.empty() && prefix.back().timeMs == takeoverFrame.timeMs) {
        prefix.back() = takeoverFrame;
    } else {
        prefix.push_back(takeoverFrame);
    }
    upsertRun(QStringLiteral("manual"), QStringLiteral("Driving"),
              std::move(prefix), {}, true);
    manualDriving_ = true;
    timeMs_ = durationMs_;
    manualDriveStartTick_ = static_cast<qint64>(manualRuntime_->state.tick);
    emit manualDrivingChanged();
    emit manualInputChanged();
    emit attemptsChanged();
    emit timeChanged();
    return true;
}

bool RaceViewerController::takeAllAxes() {
    return applyManualInput(QStringLiteral("left"), heldLeft_) &&
            applyManualInput(QStringLiteral("right"), heldRight_) &&
            applyManualInput(QStringLiteral("accelerate"),
                             heldAccelerate_ || gamepadAccelerate_) &&
            applyManualInput(QStringLiteral("brake"),
                             heldBrake_ || gamepadBrake_);
}

void RaceViewerController::resumeLive(bool applyHeld) {
    if (!manualDriving_ || manualRuntime_ == nullptr) {
        return;
    }
    timeMs_ = durationMs_;
    manualDriveStartTick_ = static_cast<qint64>(manualRuntime_->state.tick);
    manualDriveClock_.restart();
    manualDriveTimer_.start();
    setPlaying(true);
    if (applyHeld) applyHeldInputs();
}

void RaceViewerController::applyHeldInputs() {
    if (!manualDriving_ || manualRuntime_ == nullptr) {
        return;
    }
    const std::array<std::pair<QString, std::pair<bool, bool>>, 4> controls{{
            {QStringLiteral("left"), {heldLeft_, manualLeft_}},
            {QStringLiteral("right"), {heldRight_, manualRight_}},
            {QStringLiteral("accelerate"),
             {heldAccelerate_ || gamepadAccelerate_, manualAccelerate_}},
            {QStringLiteral("brake"),
             {heldBrake_ || gamepadBrake_, manualBrake_}},
    }};
    bool changed = false;
    for (const auto &[control, state] : controls) {
        const auto [held, applied] = state;
        if (held == applied) continue;
        if (control == QStringLiteral("accelerate")) keyboardAccelerate_ = heldAccelerate_;
        if (control == QStringLiteral("brake")) keyboardBrake_ = heldBrake_;
        if (!applyManualInput(control, held)) {
            finishManualDrive(statusText_, false);
            return;
        }
        changed = true;
    }
    if (changed) emit manualInputChanged();
}

std::optional<std::int32_t> RaceViewerController::liveTakeoverTimeMs() const {
    std::optional<std::int32_t> earliest = liveChainTakeoverMs_;
    for (const auto &time : {steeringTakeoverTimeMs_,
                             longitudinalTakeoverTimeMs_}) {
        if (time && (!earliest || *time < *earliest)) earliest = time;
    }
    if (!manualTakeover_ && !earliest) earliest = 0;
    return earliest;
}

QString RaceViewerController::endLive() {
    if (!manualDriving_) {
        return {};
    }
    manualDriveTimer_.stop();
    setPlaying(false);
    const std::optional<std::int32_t> takeover = liveTakeoverTimeMs();
    const QString root = liveRootRunId_;
    auto live = std::find_if(runs_.begin(), runs_.end(),
                             [](const RaceViewerRun &run) {
                                 return run.id == QStringLiteral("manual");
                             });
    QString kept;
    if (live != runs_.end()) {
        if (takeover) {
            live->inputs = effectiveManualInputs();
            // (kept as driven, to its Preview extent)
            const qint64 end = horizonFor(QString::fromStdString(FormatInputScript(live->inputs)));
            while (live->frames.size() > 1u && live->frames.back().timeMs > end) live->frames.pop_back();
            live->attemptNumber = ++attemptCounter_;
            live->id = QStringLiteral("attempt-%1").arg(live->attemptNumber);
            live->name = QStringLiteral("Attempt %1").arg(live->attemptNumber);
            live->takeoverTimeMs = takeover;
            live->sourceRunId = root;
            kept = live->id;
        } else {
            runs_.erase(live);
        }
    }
    if (selectedRunId_ == QStringLiteral("manual")) {
        selectedRunId_ = !kept.isEmpty() ? kept
                : findRun(root) != nullptr ? root
                : findRun(QStringLiteral("preview")) != nullptr
                        ? QStringLiteral("preview")
                        : runs_.empty() ? QString{} : runs_.front().id;
        emit selectedRunChanged();
    }
    // Only the newest attempts are kept.
    constexpr int kAttemptsKept = 30;
    for (;;) {
        int count = 0;
        auto oldest = runs_.end();
        for (auto it = runs_.begin(); it != runs_.end(); ++it) {
            if (it->attemptNumber == 0) continue;
            ++count;
            if (it->id != selectedRunId_ &&
                (oldest == runs_.end() || it->attemptNumber < oldest->attemptNumber)) {
                oldest = it;
            }
        }
        if (count <= kAttemptsKept || oldest == runs_.end()) break;
        runs_.erase(oldest);
    }
    manualDriving_ = false;
    resetManualInputState();
    resetManualTakeoverState();
    liveChainTakeoverMs_.reset();
    liveRootRunId_.clear();
    ++runGeometryRevision_;
    emit runsChanged();
    emit manualDrivingChanged();
    emit attemptsChanged();
    refreshSelectedRun();
    emit timelineChanged();
    emit timeChanged();
    scheduleInputPreviewRebuild();
    scheduleStoredRunRebuilds();
    return kept;
}

void RaceViewerController::resolveLiveSeek() {
    if (!manualDriving_) {
        return;
    }
    const RaceViewerRun *const live = findRun(QStringLiteral("manual"));
    if (live == nullptr) {
        endLive();
        return;
    }
    const qint64 tick = timeMs_ / kViewerTickDurationMs;
    const qint64 time = tick * kViewerTickDurationMs;
    std::vector<RaceViewerFrame> prefix;
    for (const RaceViewerFrame &frame : live->frames) {
        if (frame.timeMs > time) break;
        prefix.push_back(frame);
    }
    const std::optional<std::int32_t> takeover = liveTakeoverTimeMs();
    if (!takeover) {
        // Nothing was driven: the same line plays on from there.
        std::vector<SandboxInputEvent> inputs = takeoverSourceInputs_;
        const QString root = liveRootRunId_;
        endLive();
        goLive(root, std::nullopt, tick, std::move(inputs), std::move(prefix));
        return;
    }
    if (time >= *takeover) {
        // Driven before here: driven on from here, as a new attempt.
        const QString kept = endLive();
        const RaceViewerRun *const attempt = findRun(kept);
        if (attempt == nullptr) return;
        const RaceViewerRun source = *attempt;
        if (goLiveFrom(source, tick, source.inputs, std::move(prefix))) {
            takeAllAxes();
        }
        return;
    }
    // Before the race was first driven: its line plays again.
    const QString root = liveRootRunId_;
    endLive();
    setSelectedRunId(findRun(root) != nullptr ? root : QStringLiteral("preview"));
    setTimeMs(time);
}

void RaceViewerController::setPlaybackSpeed(double value) {
    value = std::clamp(value, 0.01, 50.0);
    if (playbackSpeed_ == value) {
        return;
    }
    playbackSpeed_ = value;
    if (playing_ && !manualDriving_) {
        playbackStartMs_ = presentationMs_;
        playbackClock_.restart();
    }
    if (playing_ && manualDriving_ && manualRuntime_ != nullptr) {
        manualDriveStartTick_ = static_cast<qint64>(manualRuntime_->state.tick);
        manualDriveClock_.restart();
    }
    if (rewinding_) {
        rewindStartMs_ = timeMs_;
        rewindClock_.restart();
    }
    emit playbackSpeedChanged();
}

double RaceViewerController::playbackSpeed() const { return playbackSpeed_; }

namespace {
constexpr std::array<double, 9> kPlaybackSpeeds{
        {0.01, 0.05, 0.2, 0.5, 1.0, 2.0, 5.0, 20.0, 50.0}};
}

void RaceViewerController::slower() {
    for (auto it = kPlaybackSpeeds.rbegin(); it != kPlaybackSpeeds.rend(); ++it) {
        if (*it < playbackSpeed_ - 1e-9) {
            setPlaybackSpeed(*it);
            return;
        }
    }
}

void RaceViewerController::faster() {
    for (const double speed : kPlaybackSpeeds) {
        if (speed > playbackSpeed_ + 1e-9) {
            setPlaybackSpeed(speed);
            return;
        }
    }
}

bool RaceViewerController::rewinding() const { return rewinding_; }

void RaceViewerController::beginRewind() {
    if (rewinding_ || !loaded_ || selectedRun() == nullptr) {
        return;
    }
    rewindWasPlaying_ = playing_;
    pause();
    rewinding_ = true;
    rewindStartMs_ = timeMs_;
    rewindClock_.restart();
    rewindTimer_.start();
    emit playbackChanged();
}

void RaceViewerController::endRewind() {
    if (!rewinding_) {
        return;
    }
    rewindTimer_.stop();
    rewinding_ = false;
    emit playbackChanged();
    if (rewindWasPlaying_) {
        play();
    }
}

void RaceViewerController::cancelRewind() {
    rewindWasPlaying_ = false;
    endRewind();
}

void RaceViewerController::stepTick(int delta) {
    if (!loaded_ || selectedRun() == nullptr || delta == 0) {
        return;
    }
    if (playing_) {
        pause();
    }
    if (manualDriving_) {
        if (delta > 0 && timeMs_ >= durationMs_) {
            // Frame advance: the race being driven moves on with the
            // controls as held.
            applyHeldInputs();
            if (manualDriving_) stepLive(delta);
            return;
        }
        const qint64 tick = timeMs_ / kViewerTickDurationMs;
        setTimeMs((tick + delta) * kViewerTickDurationMs);
        return;
    }
    setCurrentTick(currentTick() + delta);
}

void RaceViewerController::restartRun() {
    pause();
    if (manualDriving_) {
        endLive();
    }
    if (findRun(QStringLiteral("preview")) != nullptr) {
        setSelectedRunId(QStringLiteral("preview"));
    }
    setCurrentTick(0);
    play();
    // Keys held through the restart drive from the start, each taking over
    // its axis as if pressed now.
    if (playing_ && !manualDriving_) {
        for (const auto &[input, held] : {std::pair{QStringLiteral("accelerate"), heldAccelerate_},
                                          std::pair{QStringLiteral("brake"), heldBrake_},
                                          std::pair{QStringLiteral("left"), heldLeft_},
                                          std::pair{QStringLiteral("right"), heldRight_}}) {
            if (held) setManualInput(input, true);
        }
    }
}

QVariantList RaceViewerController::attempts() const {
    QVariantList list;
    const auto describe = [](const RaceViewerRun &run, bool live,
                             std::optional<std::int32_t> takeover) {
        QVariantMap item;
        item.insert(QStringLiteral("id"), run.id);
        item.insert(QStringLiteral("name"), run.name);
        item.insert(QStringLiteral("live"), live);
        item.insert(QStringLiteral("takeoverMs"),
                    takeover ? static_cast<qint64>(*takeover) : qint64{0});
        const RaceViewerFrame &last = run.frames.back();
        item.insert(QStringLiteral("endMs"), static_cast<qint64>(last.timeMs));
        item.insert(QStringLiteral("checkpoints"),
                    QStringLiteral("%1/%2").arg(last.checkpointsCollected)
                            .arg(last.checkpointsTotal));
        item.insert(QStringLiteral("finished"), last.raceCompleted);
        item.insert(QStringLiteral("finishTimeMs"),
                    last.finishTimeMs ? static_cast<qint64>(*last.finishTimeMs)
                                      : qint64{-1});
        return item;
    };
    if (manualDriving_) {
        const RaceViewerRun *const live = findRun(QStringLiteral("manual"));
        const auto takeover = liveTakeoverTimeMs();
        if (live != nullptr && !live->frames.empty() && takeover) {
            list.push_back(describe(*live, true, takeover));
        }
    }
    std::vector<const RaceViewerRun *> kept;
    for (const RaceViewerRun &run : runs_) {
        if (run.attemptNumber > 0 && !run.frames.empty()) kept.push_back(&run);
    }
    std::sort(kept.begin(), kept.end(), [](const auto *a, const auto *b) {
        return a->attemptNumber > b->attemptNumber;
    });
    for (const RaceViewerRun *run : kept) {
        list.push_back(describe(*run, false, run->takeoverTimeMs));
    }
    return list;
}

void RaceViewerController::watchAttempt(const QString &id) {
    const RaceViewerRun *const run = findRun(id);
    if (run == nullptr || run->attemptNumber == 0) {
        return;
    }
    const qint64 from = std::max<qint64>(
            0, static_cast<qint64>(run->takeoverTimeMs.value_or(0)) - 2000);
    pause();
    if (manualDriving_) {
        endLive();
    }
    setSelectedRunId(id);
    setTimeMs(from);
    play();
}

QString RaceViewerController::attemptScript(const QString &id) const {
    if (id == QStringLiteral("manual") && manualDriving_) {
        return QString::fromStdString(FormatInputScript(effectiveManualInputs()));
    }
    const RaceViewerRun *const run = findRun(id);
    return run == nullptr ? QString{}
                          : QString::fromStdString(FormatInputScript(run->inputs));
}

int RaceViewerController::savestateCount() const {
    return static_cast<int>(savestates_.size());
}

void RaceViewerController::setSavestateCount(int value) {
    value = std::clamp(value, 1, 12);
    if (value == savestateCount()) {
        return;
    }
    savestates_.resize(static_cast<std::size_t>(value));
    emit savestatesChanged();
}

QVariantList RaceViewerController::savestates() const {
    QVariantList list;
    for (const Savestate &state : savestates_) {
        QVariantMap item;
        item.insert(QStringLiteral("saved"), state.saved);
        item.insert(QStringLiteral("timeMs"), state.timeMs);
        item.insert(QStringLiteral("driving"),
                    state.takeoverTimeMs && state.timeMs >= *state.takeoverTimeMs);
        list.push_back(std::move(item));
    }
    return list;
}

void RaceViewerController::saveState(int slot) {
    const RaceViewerRun *const run = selectedRun();
    if (slot < 0 || slot >= savestateCount() || run == nullptr ||
        run->frames.empty() || manualRuntime_ == nullptr) {
        return;
    }
    Savestate state;
    state.saved = true;
    state.timeMs = (timeMs_ / kViewerTickDurationMs) * kViewerTickDurationMs;
    const bool live = run->id == QStringLiteral("manual") && manualDriving_;
    state.inputs = live ? effectiveManualInputs() : inputHistoryForRun(*run);
    for (const RaceViewerFrame &frame : run->frames) {
        if (frame.timeMs > state.timeMs) break;
        state.frames.push_back(frame);
    }
    state.takeoverTimeMs = live ? liveTakeoverTimeMs()
            : run->attemptNumber > 0 ? run->takeoverTimeMs
            : std::nullopt;
    state.runId = live ? liveRootRunId_
            : run->attemptNumber > 0 ? run->sourceRunId : run->id;
    savestates_[static_cast<std::size_t>(slot)] = std::move(state);
    setStatusText(QStringLiteral("Saved state %1 at %2")
                          .arg(slot + 1)
                          .arg(QString::fromStdString(FormatRaceTimeMilliseconds(static_cast<double>(savestates_[static_cast<std::size_t>(slot)].timeMs)))));
    emit savestatesChanged();
}

void RaceViewerController::loadState(int slot) {
    if (slot < 0 || slot >= savestateCount() || manualRuntime_ == nullptr) {
        return;
    }
    const Savestate state = savestates_[static_cast<std::size_t>(slot)];
    if (!state.saved || state.frames.empty()) {
        return;
    }
    const bool wasPlaying = playing_;
    pause();
    if (manualDriving_) {
        endLive();
    }
    const qint64 tick = state.timeMs / kViewerTickDurationMs;
    if (state.takeoverTimeMs && state.timeMs >= *state.takeoverTimeMs) {
        // Saved while driving: driven on from there, as a new attempt.
        if (goLive(state.runId, state.takeoverTimeMs, tick, state.inputs,
                   state.frames) &&
            takeAllAxes() && wasPlaying) {
            resumeLive();
        }
        return;
    }
    const RaceViewerRun *line = findRun(state.runId);
    if (line == nullptr) line = findRun(QStringLiteral("preview"));
    std::vector<SandboxInputEvent> lineInputs =
            line != nullptr ? inputHistoryForRun(*line)
                            : std::vector<SandboxInputEvent>{};
    const auto upTo = [&state](const std::vector<SandboxInputEvent> &inputs) {
        std::vector<SandboxInputEvent> result;
        for (const SandboxInputEvent &event : inputs) {
            if (event.timeMs <= state.timeMs) result.push_back(event);
        }
        return result;
    };
    const std::vector<SandboxInputEvent> saved = upTo(state.inputs);
    const std::vector<SandboxInputEvent> current = upTo(lineInputs);
    const bool same = saved.size() == current.size() &&
            std::equal(saved.begin(), saved.end(), current.begin(),
                       [](const SandboxInputEvent &a, const SandboxInputEvent &b) {
                           return SameInputEvent(a, b);
                       });
    if (line != nullptr && same) {
        setSelectedRunId(line->id);
        setTimeMs(state.timeMs);
        if (wasPlaying) play();
        return;
    }
    // The line has changed since: the saved race, then the line from there.
    std::vector<SandboxInputEvent> inputs = saved;
    for (const SandboxInputEvent &event : lineInputs) {
        if (event.timeMs > state.timeMs) inputs.push_back(event);
    }
    if (goLive(line != nullptr ? line->id : state.runId, std::nullopt, tick,
               std::move(inputs), state.frames) &&
        wasPlaying) {
        resumeLive();
    }
}

bool RaceViewerController::applyManualInput(const QString &input,
                                            bool active) {
    bool *state = nullptr;
    PhysicsSandboxInputAction action =
            PhysicsSandboxInputAction::Unmapped;
    bool steering = false;
    if (input == QStringLiteral("left")) {
        state = &manualLeft_;
        action = PhysicsSandboxInputAction::SteerLeft;
        steering = true;
    } else if (input == QStringLiteral("right")) {
        state = &manualRight_;
        action = PhysicsSandboxInputAction::SteerRight;
        steering = true;
    } else if (input == QStringLiteral("accelerate")) {
        state = &manualAccelerate_;
        action = PhysicsSandboxInputAction::Accelerate;
    } else if (input == QStringLiteral("brake")) {
        state = &manualBrake_;
        action = PhysicsSandboxInputAction::Brake;
    } else {
        return true;
    }

    std::optional<std::int32_t> &takeoverTime = steering
            ? steeringTakeoverTimeMs_
            : longitudinalTakeoverTimeMs_;
    const bool firstInterference = manualTakeover_ &&
            !takeoverTime.has_value();
    if (!firstInterference && *state == active) {
        return true;
    }

    const std::uint64_t time = manualRuntime_->state.timeMs;
    const std::uint64_t maximumEventTime =
            static_cast<std::uint64_t>(
                    std::numeric_limits<std::int32_t>::max());
    if (time > maximumEventTime - kViewerTickDurationMs) {
        setStatusText(QStringLiteral(
                "Manual drive failed: input time is outside the supported "
                "race range."));
        return false;
    }
    // The current state already includes the tick ending at `time`. The
    // first control tick that can still be changed is the following one.
    const std::int32_t eventTime = static_cast<std::int32_t>(
            time + kViewerTickDurationMs);
    const std::size_t previousEventCount =
            manualRuntime_->driverInputs.size();
    const bool previousLeft = manualLeft_;
    const bool previousRight = manualRight_;
    const bool previousAccelerate = manualAccelerate_;
    const bool previousBrake = manualBrake_;
    const std::optional<std::int32_t> previousTakeoverTime =
            takeoverTime;

    if (firstInterference) {
        takeoverTime = eventTime;
        if (steering) {
            manualLeft_ = false;
            manualRight_ = false;
            manualRuntime_->driverInputs.push_back(
                    ManualAnalogInputEvent(
                            eventTime,
                            PhysicsSandboxInputAction::Steer,
                            0));
            if (SwitchInputActiveAt(
                        takeoverSourceInputs_,
                        PhysicsSandboxInputAction::SteerLeft,
                        eventTime)) {
                manualRuntime_->driverInputs.push_back(
                        ManualSwitchEvent(
                                eventTime,
                                PhysicsSandboxInputAction::SteerLeft,
                                false));
            }
            if (SwitchInputActiveAt(
                        takeoverSourceInputs_,
                        PhysicsSandboxInputAction::SteerRight,
                        eventTime)) {
                manualRuntime_->driverInputs.push_back(
                        ManualSwitchEvent(
                                eventTime,
                                PhysicsSandboxInputAction::SteerRight,
                                false));
            }
        } else {
            manualAccelerate_ = false;
            manualBrake_ = false;
            if (AnalogInputAt(
                        takeoverSourceInputs_,
                        PhysicsSandboxInputAction::Gas,
                        eventTime) != 0) {
                manualRuntime_->driverInputs.push_back(
                        ManualAnalogInputEvent(
                                eventTime,
                                PhysicsSandboxInputAction::Gas,
                                0));
            }
            for (const PhysicsSandboxInputAction sourceAction :
                 {PhysicsSandboxInputAction::Accelerate,
                  PhysicsSandboxInputAction::Gas,
                  PhysicsSandboxInputAction::Brake}) {
                if (SwitchInputActiveAt(
                            takeoverSourceInputs_,
                            sourceAction,
                            eventTime)) {
                    manualRuntime_->driverInputs.push_back(
                            ManualSwitchEvent(
                                    eventTime,
                                    sourceAction,
                                    false));
                }
            }
        }
    }
    if (*state != active) {
        *state = active;
        manualRuntime_->driverInputs.push_back(
                ManualSwitchEvent(eventTime, action, active));
    }
    if (firstInterference) {
        // The axis taken over follows every control held on it, not only
        // the one pressed: accelerate held, brake pressed holds both.
        const auto alsoHeld = [&](bool &applied, PhysicsSandboxInputAction other, bool held) {
            if (!held || applied) return;
            applied = true;
            manualRuntime_->driverInputs.push_back(ManualSwitchEvent(eventTime, other, true));
        };
        if (steering) {
            alsoHeld(manualLeft_, PhysicsSandboxInputAction::SteerLeft, heldLeft_);
            alsoHeld(manualRight_, PhysicsSandboxInputAction::SteerRight, heldRight_);
        } else {
            alsoHeld(manualAccelerate_, PhysicsSandboxInputAction::Accelerate,
                     heldAccelerate_ || gamepadAccelerate_);
            alsoHeld(manualBrake_, PhysicsSandboxInputAction::Brake, heldBrake_ || gamepadBrake_);
        }
    }
    if (!replaceManualInputs()) {
        manualRuntime_->driverInputs.resize(previousEventCount);
        manualLeft_ = previousLeft;
        manualRight_ = previousRight;
        manualAccelerate_ = previousAccelerate;
        manualBrake_ = previousBrake;
        takeoverTime = previousTakeoverTime;
        return false;
    }
    if (firstInterference) {
        emit attemptsChanged();
    }
    return true;
}

void RaceViewerController::releaseManualInputs() {
    heldLeft_ = heldRight_ = heldAccelerate_ = heldBrake_ = false;
    setGamepadInput(0, false, false);
    if (!manualDriving_) {
        resetManualInputState();
        return;
    }
    if (manualTakeover_) {
        if (manualLeft_) {
            setManualInput(QStringLiteral("left"), false);
        }
        if (manualRight_) {
            setManualInput(QStringLiteral("right"), false);
        }
        if (manualAccelerate_) {
            setManualInput(QStringLiteral("accelerate"), false);
        }
        if (manualBrake_) {
            setManualInput(QStringLiteral("brake"), false);
        }
        return;
    }
    setManualInput(QStringLiteral("left"), false);
    setManualInput(QStringLiteral("right"), false);
    setManualInput(QStringLiteral("accelerate"), false);
    setManualInput(QStringLiteral("brake"), false);
}

std::vector<SandboxInputEvent> RaceViewerController::selectedRunInputs() const {
    const RaceViewerRun *const run = selectedRun();
    return run != nullptr ? inputHistoryForRun(*run)
                          : std::vector<SandboxInputEvent>{};
}

std::vector<SandboxInputEvent>
RaceViewerController::inputHistoryForRun(
        const RaceViewerRun &run) const {
    if (manualRuntime_ == nullptr) {
        return {};
    }

    std::vector<SandboxInputEvent> source;
    if (run.id == QStringLiteral("manual")) {
        source = effectiveManualInputs();
    } else {
        source = run.inputs;
    }
    if (source.empty()) {
        bool accelerate = false;
        bool brake = false;
        forevervalidator::AnalogInputState steering = 0;
        for (const RaceViewerFrame &frame : run.frames) {
            const std::int32_t eventTime = static_cast<std::int32_t>(
                    std::clamp<std::int64_t>(
                            frame.timeMs,
                            std::numeric_limits<std::int32_t>::min(),
                            std::numeric_limits<std::int32_t>::max()));
            const bool nextAccelerate = frame.accelerate > 0.5f;
            const bool nextBrake = frame.brake > 0.5f;
            const forevervalidator::AnalogInputState nextSteering =
                    SaturateAnalogInputState(
                            static_cast<std::int64_t>(std::llround(
                                    static_cast<double>(frame.steering) *
                                    static_cast<double>(
                                            kAnalogInputScale))));
            if (nextAccelerate != accelerate) {
                accelerate = nextAccelerate;
                source.push_back(ManualSwitchEvent(
                        eventTime,
                        PhysicsSandboxInputAction::Accelerate,
                        accelerate));
            }
            if (nextBrake != brake) {
                brake = nextBrake;
                source.push_back(ManualSwitchEvent(
                        eventTime,
                        PhysicsSandboxInputAction::Brake,
                        brake));
            }
            if (nextSteering != steering) {
                steering = nextSteering;
                source.push_back(ManualAnalogInputEvent(
                        eventTime,
                        PhysicsSandboxInputAction::Steer,
                        steering));
            }
        }
    }

    return MergeInputEvents(manualRuntime_->fixedInputs, std::move(source));
}

std::vector<SandboxInputEvent>
RaceViewerController::effectiveManualInputs() const {
    if (manualRuntime_ == nullptr) {
        return {};
    }
    std::vector<SandboxInputEvent> inputs = manualTakeover_
            ? takeoverSourceInputs_
            : manualRuntime_->fixedInputs;
    if (manualTakeover_) {
        inputs.erase(
                std::remove_if(
                        inputs.begin(),
                        inputs.end(),
                        [this](const SandboxInputEvent &event) {
                            return (steeringTakeoverTimeMs_ &&
                                    IsSteeringInput(event.action) &&
                                    event.timeMs >
                                            *steeringTakeoverTimeMs_) ||
                                    (longitudinalTakeoverTimeMs_ &&
                                     IsLongitudinalInput(event.action) &&
                                     event.timeMs >
                                             *longitudinalTakeoverTimeMs_);
                        }),
                inputs.end());
    }
    inputs.insert(
            inputs.end(),
            manualRuntime_->driverInputs.begin(),
            manualRuntime_->driverInputs.end());
    std::stable_sort(
            inputs.begin(),
            inputs.end(),
            [](const SandboxInputEvent &left,
               const SandboxInputEvent &right) {
                return left.timeMs < right.timeMs;
            });
    return inputs;
}

QString RaceViewerController::currentInputScript() const {
    const RaceViewerRun *const run = selectedRun();
    if (run == nullptr) {
        return {};
    }

    std::vector<SandboxInputEvent> inputs;
    if (run->id == QStringLiteral("manual")) {
        if (manualRuntime_ == nullptr) {
            return {};
        }
        inputs = effectiveManualInputs();
    } else {
        inputs = run->inputs;
    }

    std::int64_t raceStartTimeMs = 0;
    bool foundRaceStart = false;
    for (const SandboxInputEvent &event : inputs) {
        if (event.action != PhysicsSandboxInputAction::RaceRunning) {
            continue;
        }
        if (!foundRaceStart || event.timeMs < raceStartTimeMs) {
            raceStartTimeMs = event.timeMs;
            foundRaceStart = true;
        }
    }
    // Controls set on a driven race's last tick act on the next one: they
    // belong to it (keys released when a drive stops, too).
    const bool drivenEnd = run->id == QStringLiteral("manual") ||
            (run->attemptNumber > 0 && timeMs_ >= durationMs_);
    const std::int64_t pendingManualTick =
            drivenEnd ? kViewerTickDurationMs : 0;
    const std::int64_t cutoffTimeMs = std::clamp<std::int64_t>(
            raceStartTimeMs + timeMs_ + pendingManualTick,
            std::numeric_limits<std::int32_t>::min(),
            std::numeric_limits<std::int32_t>::max());
    inputs.erase(
            std::remove_if(
                    inputs.begin(),
                    inputs.end(),
                    [cutoffTimeMs](const SandboxInputEvent &event) {
                        return event.timeMs > cutoffTimeMs;
                    }),
            inputs.end());
    return QString::fromStdString(FormatInputScript(inputs));
}

QQuick3DGeometry *RaceViewerController::ellipsoidFilledGeometryForRun(
        int runIndex) {
    if (ellipsoidFilledGeometries_.empty()) return nullptr;
    const int count = static_cast<int>(ellipsoidFilledGeometries_.size());
    const int normalized = runIndex < 0 ? 0 : runIndex % count;
    return ellipsoidFilledGeometries_[static_cast<std::size_t>(normalized)]
            .get();
}

bool RaceViewerController::hasTrajectoryForRun(const QString &runId) const {
    return std::any_of(
            trajectoryPaths_.begin(),
            trajectoryPaths_.end(),
            [&runId](const QVariant &entry) {
                return entry.toMap()
                               .value(QStringLiteral("runId"))
                               .toString() == runId;
            });
}

bool RaceViewerController::trajectoryVisibleForRun(
        const QString &runId) const {
    const auto path = std::find_if(
            trajectoryPaths_.begin(),
            trajectoryPaths_.end(),
            [&runId](const QVariant &entry) {
                return entry.toMap()
                               .value(QStringLiteral("runId"))
                               .toString() == runId;
            });
    return path != trajectoryPaths_.end() &&
            path->toMap()
                    .value(QStringLiteral("visible"), true)
                    .toBool();
}

void RaceViewerController::setTrajectoryVisibleForRun(
        const QString &runId,
        bool visible) {
    QVariantList paths = trajectoryPaths_;
    const auto path = std::find_if(
            paths.begin(), paths.end(), [&runId](const QVariant &entry) {
                return entry.toMap()
                               .value(QStringLiteral("runId"))
                               .toString() == runId;
            });
    if (path == paths.end()) {
        return;
    }
    QVariantMap updated = path->toMap();
    if (updated.value(QStringLiteral("visible"), true).toBool() == visible) {
        return;
    }
    updated.insert(QStringLiteral("visible"), visible);
    *path = std::move(updated);
    trajectoryPaths_ = std::move(paths);
    emit trajectoriesChanged();
}


bool RaceViewerController::hasPreviewTrajectories() const {
    return !pendingImprovements_.empty() || !improvementPreviews_.empty();
}

void RaceViewerController::clearPreviewTrajectories() {
    previewClearedAt_ = std::chrono::steady_clock::now();
    if (!hasPreviewTrajectories()) {
        return;
    }
    std::vector<ImprovementPreview>().swap(improvementPreviews_);
    std::vector<PendingImprovement>().swap(pendingImprovements_);
    rebuildImprovementTrajectories(true);
    updateImprovementCars();
    setStatusText(QStringLiteral("Preview trajectories cleared"));
}

void RaceViewerController::clearSearchResults() {
    const auto isBest = [](const RaceViewerRun &run) {
        return run.id == QStringLiteral("best");
    };
    const bool hadBest = std::any_of(runs_.begin(), runs_.end(), isBest);
    if (!hadBest && !pendingRun_ && !hasPreviewTrajectories()) return;
    const bool rebuildPending = storedRunBuildPending_ || storedRunThread_ != nullptr;
    // In-flight rebuilds must not resurrect a result from the old session.
    cancelStoredRunRebuilds();
    pendingRun_.reset();
    clearPreviewTrajectories();
    const bool selected = selectedRunId_ == QStringLiteral("best");
    if (selected) pause();
    runs_.erase(std::remove_if(runs_.begin(), runs_.end(), isBest), runs_.end());
    trajectoryPaths_.erase(
            std::remove_if(trajectoryPaths_.begin(), trajectoryPaths_.end(),
                           [](const QVariant &path) {
                               return path.toMap().value(QStringLiteral("runId")) ==
                                       QStringLiteral("best");
                           }),
            trajectoryPaths_.end());
    bestTrajectoryGeometry_.clearMesh();
    ++runGeometryRevision_;
    if (selected) {
        selectedRunId_ = runs_.empty() ? QString{} : runs_.front().id;
        emit selectedRunChanged();
    }
    if (hadBest) {
        emit runsChanged();
        emit trajectoriesChanged();
        refreshSelectedRun();
        emit timelineChanged();
        emit timeChanged();
    }
    if (rebuildPending) scheduleStoredRunRebuilds();
}

void RaceViewerController::scheduleInputPreviewRebuild() {
    if (shuttingDown_) return;
    if (!loaded_ || manualRuntime_ == nullptr || manualDriving_) {
        return;
    }
    ++inputPreviewSerial_;
    inputPreviewBuildPending_ = true;
    if (inputPreviewThread_ != nullptr) {
        inputPreviewThread_->requestInterruption();
        return;
    }
    startInputPreviewBuild();
}

void RaceViewerController::startInputPreviewBuild() {
    if (shuttingDown_) return;
    // While a map loads, the loaded runtime and paths still belong to the old
    // map; a build started now could hand that runtime to the new map.
    if (!inputPreviewBuildPending_ || inputPreviewThread_ != nullptr ||
        !loaded_ || loading_ || manualRuntime_ == nullptr || manualDriving_) {
        return;
    }
    inputPreviewBuildPending_ = false;
    const std::uint64_t previewSerial = inputPreviewSerial_;
    const std::uint64_t loadSerial = loadSerial_;
    previewBuildRoleRevision_ = previewRoleRevision_;
    const QString packsDirectory = loadedPacksDirectory_;
    const QString replayPath = loadedReplayPath_;
    const std::optional<std::uint32_t> validationSeed = loadedValidationSeed_;
    const PhysicsBackend backend = loadedBackend_;
    const QString script = previewInputScript_;
    // (the Preview extent of the inputs shown: a History row's or a
    // revision's own last input, not the base's)
    const std::uint32_t simulationHorizonMs = horizonFor(script);
    const float trajectoryRadius = static_cast<float>(
            std::clamp(sceneRadius_ * 0.0004, 0.015, 0.15));
    std::shared_ptr<ManualDriveRuntime> runtime = inputPreviewRuntime_;
    auto result = std::make_shared<RaceViewerInputPreviewResult>();
    // The run as far as simulated, shown while the rest is (a later build,
    // or another map, drops it: see applyInputPreviewResult).
    const QPointer<RaceViewerController> self(this);
    auto progress = [self, previewSerial, loadSerial](RaceViewerInputPreviewResult partial) {
        QMetaObject::invokeMethod(
                self.data(),
                [self, previewSerial, loadSerial, partial = std::move(partial)]() mutable {
                    if (self) self->applyInputPreviewResult(previewSerial, loadSerial, std::move(partial), true);
                },
                Qt::QueuedConnection);
    };

    QThread *const thread = QThread::create(
            [result,
             packsDirectory,
             replayPath,
             validationSeed,
             backend,
             simulationHorizonMs,
             script,
             trajectoryRadius,
             runtime = std::move(runtime),
             progress = std::move(progress)]() mutable {
                *result = BuildInputPreview(
                        packsDirectory,
                        replayPath,
                        validationSeed,
                        backend,
                        simulationHorizonMs,
                        script,
                        trajectoryRadius,
                        std::move(runtime),
                        progress);
            });
    inputPreviewThread_ = thread;
    connect(thread, &QThread::finished, this,
            [this, thread, previewSerial, loadSerial,
             result = std::move(result)]() mutable {
        if (inputPreviewThread_ == thread) {
            inputPreviewThread_ = nullptr;
        }
        applyInputPreviewResult(
                previewSerial, loadSerial, std::move(*result));
        if (inputPreviewBuildPending_) {
            startInputPreviewBuild();
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void RaceViewerController::applyInputPreviewResult(
        std::uint64_t previewSerial,
        std::uint64_t loadSerial,
        RaceViewerInputPreviewResult result,
        bool partial) {
    const auto playedRole=previewBuildRoleRevision_;
    if (loadSerial == loadSerial_ && result.runtime != nullptr &&
        inputPreviewRuntime_ == nullptr) {
        inputPreviewRuntime_ = result.runtime;
    }
    if (previewSerial != inputPreviewSerial_ || loadSerial != loadSerial_ ||
        result.canceled) {
        return;
    }
    if (!result.error.isEmpty()) {
        setStatusFailure(QStringLiteral("Building the input preview"),
                         result.error, result.error);
        clearInputPreview();
        emit stateChanged();
        return;
    }
    if (result.frames.empty() || result.mesh.vertices.isEmpty()) {
        clearInputPreview();
        emit stateChanged();
        return;
    }

    const bool previewSelected = selectedRunId_ == QStringLiteral("preview");
    bool resumePlayback =
            playing_ && previewSelected && !simulationDebugger_.active();
    if (resumePlayback) {
        pause();
    }
    // The moment looked at. While the race so far ends before it, the end is
    // shown; it comes back with the rest, unless the person moved meanwhile.
    double wantedMs = presentationMs_;
    if (heldPlayhead_) {
        if (previewSelected && timeMs_ == heldPlayhead_->shownMs) {
            wantedMs = heldPlayhead_->wantedMs;
            resumePlayback = resumePlayback || heldPlayhead_->playing;
        }
        heldPlayhead_.reset();
    }
    QVariantList paths = trajectoryPaths_;
    QVariantMap path;
    path.insert(QStringLiteral("kind"), QStringLiteral("preview"));
    path.insert(QStringLiteral("runId"), QStringLiteral("preview"));
    path.insert(QStringLiteral("visualId"), QStringLiteral("trajectory:preview"));
    path.insert(QStringLiteral("name"), QStringLiteral("Inputs"));
    path.insert(QStringLiteral("color"), QStringLiteral("#41c979"));
    path.insert(QStringLiteral("opacity"), 0.94);
    path.insert(
            QStringLiteral("geometry"),
            QVariant::fromValue(
                    static_cast<QObject *>(&inputPreviewGeometry_)));
    const auto existingPath = std::find_if(
            paths.begin(), paths.end(), [](const QVariant &entry) {
                return entry.toMap()
                               .value(QStringLiteral("kind"))
                               .toString() == QStringLiteral("preview");
            });
    path.insert(
            QStringLiteral("visible"),
            existingPath == paths.end() ||
                    existingPath->toMap()
                            .value(QStringLiteral("visible"), true)
                            .toBool());
    if (existingPath == paths.end()) {
        paths.prepend(path);
    } else {
        *existingPath = path;
    }
    inputPreviewGeometry_.setTrajectoryMesh(std::move(result.mesh), QQuick3DGeometry::PrimitiveType::Triangles);
    trajectoryPaths_ = std::move(paths);
    inputPreviewVisible_ = true;
    emit trajectoriesChanged();
    upsertRun(
            QStringLiteral("preview"),
            QStringLiteral("Inputs"),
            std::move(result.frames),
            std::move(result.inputs),
            false,
            result.runtime);
    if (selectNextInputPreview_) {
        selectNextInputPreview_ = false;
        setSelectedRunId(QStringLiteral("preview"));
        jumpToStart();
    } else if (previewSelected) {
        setPresentationTime(wantedMs);
        if (partial && wantedMs > static_cast<double>(durationMs_)) {
            heldPlayhead_ = HeldPlayhead{wantedMs, timeMs_, resumePlayback};
            resumePlayback = false;
        }
    }
    if (visualStyle(QStringLiteral("trajectory:preview"))
                .contains(QStringLiteral("width"))) {
        refreshStyledTrajectory(QStringLiteral("preview"));
    }
    if (resumePlayback) {
        play();
    }
    if (!partial && playedRole==previewRoleRevision_ &&
        previewSerial==inputPreviewSerial_ && loadSerial==loadSerial_)
        playedInputPreviewSerial_ = previewSerial;
    emit stateChanged();
}

void RaceViewerController::cancelInputPreviewBuild() {
    ++inputPreviewSerial_;
    inputPreviewBuildPending_ = false;
    if (inputPreviewThread_ != nullptr) {
        inputPreviewThread_->requestInterruption();
    }
}

void RaceViewerController::waitForInputPreviewWorker() {
    cancelInputPreviewBuild();
    if (inputPreviewThread_ != nullptr) {
        inputPreviewThread_->quit();
        inputPreviewThread_->wait();
        inputPreviewThread_ = nullptr;
    }
}

void RaceViewerController::scheduleStoredRunRebuilds() {
    if (shuttingDown_) return;
    if (!loaded_ || manualDriving_) return;
    ++storedRunSerial_;
    storedRunBuildPending_ = true;
    if (storedRunThread_ != nullptr) {
        storedRunThread_->requestInterruption();
        return;
    }
    startStoredRunRebuilds();
}

void RaceViewerController::startStoredRunRebuilds() {
    if (shuttingDown_) return;
    if (!storedRunBuildPending_ || storedRunThread_ != nullptr ||
        !loaded_ || loading_ || manualDriving_) {
        return;
    }
    struct Job {
        QString id;
        QString name;
        QString script;
        PhysicsBackend backend;
        std::shared_ptr<ManualDriveRuntime> runtime;
        std::uint32_t horizon = 0;
    };
    std::vector<Job> jobs;
    for (const RaceViewerRun &run : runs_) {
        // Attempts keep the race as it was driven.
        if (run.id == QStringLiteral("preview") ||
            run.id == QStringLiteral("debug") || run.inputs.empty() ||
            run.attemptNumber > 0) {
            continue;
        }
        const QString script = QString::fromStdString(FormatInputScript(run.inputs));
        // (each to its own Preview extent: a best with later inputs further)
        jobs.push_back({run.id, run.name, script, kAuxiliarySimulationBackend, run.runtime, horizonFor(script)});
    }
    storedRunBuildPending_ = false;
    if (jobs.empty()) return;

    const std::uint64_t serial = storedRunSerial_;
    const std::uint64_t loadSerial = loadSerial_;
    const quint64 bestRevision = bestRunRevision_;
    const QString packsDirectory = loadedPacksDirectory_;
    const QString replayPath = loadedReplayPath_;
    const std::optional<std::uint32_t> validationSeed = loadedValidationSeed_;
    const float radius = static_cast<float>(
            std::clamp(sceneRadius_ * 0.0004, 0.015, 0.15));
    // Each run is shown as soon as it is rebuilt (on this thread, in
    // order; a later rebuild or another map drops it).
    const QPointer<RaceViewerController> self(this);
    auto apply = [self, serial, loadSerial, bestRevision](QString id, QString name,
                                                          RaceViewerInputPreviewResult result) {
        QMetaObject::invokeMethod(
                self.data(),
                [self, serial, loadSerial, bestRevision, id = std::move(id), name = std::move(name),
                 result = std::move(result)]() mutable {
                    if (!self || serial != self->storedRunSerial_ || loadSerial != self->loadSerial_) return;
                    // A later live improvement owns the best run, even if
                    // this older rebuild finishes in another search cycle.
                    if (id == QStringLiteral("best") && bestRevision != self->bestRunRevision_) return;
                    if (result.canceled) return;
                    if (!result.error.isEmpty() || result.frames.empty()) {
                        const QString details = result.error.isEmpty()
                                ? QStringLiteral("no frames were produced") : result.error;
                        self->setStatusFailure(QStringLiteral("Rebuilding %1").arg(name), details,
                                               QStringLiteral("Rebuilding %1 failed: %2").arg(name, details));
                        return;
                    }
                    self->upsertRun(std::move(id), std::move(name), std::move(result.frames),
                                    std::move(result.inputs), false, std::move(result.runtime));
                },
                Qt::QueuedConnection);
    };
    QThread *const thread = QThread::create(
            [apply = std::move(apply),
             jobs = std::move(jobs),
             packsDirectory,
             replayPath,
             validationSeed,
             radius]() mutable {
                for (Job &job : jobs) {
                    RaceViewerInputPreviewResult result = BuildInputPreview(
                            packsDirectory,
                            replayPath,
                            validationSeed,
                            job.backend,
                            job.horizon,
                            job.script,
                            radius,
                            std::move(job.runtime));
                    apply(std::move(job.id), std::move(job.name), std::move(result));
                    if (QThread::currentThread()->isInterruptionRequested()) {
                        break;
                    }
                }
            });
    storedRunThread_ = thread;
    connect(thread, &QThread::finished, this, [this, thread]() {
        if (storedRunThread_ == thread) storedRunThread_ = nullptr;
        if (storedRunBuildPending_) startStoredRunRebuilds();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void RaceViewerController::cancelStoredRunRebuilds() {
    ++storedRunSerial_;
    storedRunBuildPending_ = false;
    if (storedRunThread_ != nullptr) {
        storedRunThread_->requestInterruption();
    }
}

void RaceViewerController::waitForStoredRunWorker() {
    cancelStoredRunRebuilds();
    if (storedRunThread_ != nullptr) {
        storedRunThread_->quit();
        storedRunThread_->wait();
        storedRunThread_ = nullptr;
    }
}

void RaceViewerController::clearInputPreview() {
    const qsizetype previousPathCount = trajectoryPaths_.size();
    trajectoryPaths_.erase(
            std::remove_if(
                    trajectoryPaths_.begin(),
                    trajectoryPaths_.end(),
                    [](const QVariant &entry) {
                        return entry.toMap()
                                           .value(QStringLiteral("kind"))
                                           .toString() ==
                                QStringLiteral("preview");
                    }),
            trajectoryPaths_.end());
    if (inputPreviewVisible_) {
        inputPreviewGeometry_.clearMesh();
        inputPreviewVisible_ = false;
    }
    if (trajectoryPaths_.size() != previousPathCount) {
        emit trajectoriesChanged();
    }

    const auto previewRun = std::find_if(
            runs_.begin(), runs_.end(), [](const RaceViewerRun &run) {
                return run.id == QStringLiteral("preview");
            });
    if (previewRun == runs_.end()) {
        // (the selection waited for it: showComparison)
        if (selectedRunId_.isEmpty() && !runs_.empty()) {
            selectedRunId_ = runs_.front().id;
            emit selectedRunChanged();
            refreshSelectedRun();
            emit timelineChanged();
            emit timeChanged();
        }
        return;
    }
    const bool selected = selectedRunId_ == QStringLiteral("preview");
    if (selected) {
        pause();
    }
    runs_.erase(previewRun);
    emit runsChanged();
    if (selected) {
        selectedRunId_ = runs_.empty() ? QString{} : runs_.front().id;
        emit selectedRunChanged();
    }
    refreshSelectedRun();
    emit timelineChanged();
    emit timeChanged();
}

void RaceViewerController::loadMap(const QString &packsDirectory,
                                   const QString &replayPath) {
    loadMap(packsDirectory,
            replayPath,
            QStringLiteral("optimized-cpu"));
}

void RaceViewerController::loadMap(const QString &rawPacksDirectory,
                                   const QString &rawReplayPath,
                                   const QString &backendId) {
    if (shuttingDown_) return;
    const QString packsDirectory = CanonicalMapPath(rawPacksDirectory);
    const QString replayPath = CanonicalMapPath(rawReplayPath);
    stopSimulationDebugger();
    stopManualDrive();
    const std::optional<PhysicsBackend> backend =
            ParsePhysicsBackend(backendId.toStdString());
    if (!backend) {
        setStatusText(QStringLiteral("Select a valid physics backend."));
        return;
    }
    // Results waiting for this very map survive; results for another map
    // would otherwise pull the viewer back to that map after this load.
    if (pendingRun_ && (pendingRun_->packsDirectory != packsDirectory ||
                        pendingRun_->replayPath != replayPath)) {
        pendingRun_.reset();
    }
    pendingImprovements_.erase(
            std::remove_if(pendingImprovements_.begin(), pendingImprovements_.end(),
                           [&](const PendingImprovement &pending) {
                               return pending.packsDirectory != packsDirectory ||
                                       pending.replayPath != replayPath;
                           }),
            pendingImprovements_.end());
    if (workerThread_ != nullptr) {
        queuedMapLoad_ =
                MapLoadRequest{packsDirectory, replayPath,
                               kAuxiliarySimulationBackend, validationSeed_};
        setLoading(true);
        setStatusText(QStringLiteral("Waiting to load selected map..."));
        return;
    }
    beginMapLoad(packsDirectory, replayPath,
                 kAuxiliarySimulationBackend, validationSeed_);
}

void RaceViewerController::beginMapLoad(const QString &rawPacksDirectory,
                                        const QString &rawReplayPath,
                                        PhysicsBackend backend,
                                        std::optional<std::uint32_t> validationSeed) {
    if (shuttingDown_) return;
    const QString packsDirectory = CanonicalMapPath(rawPacksDirectory);
    const QString replayPath = CanonicalMapPath(rawReplayPath);
    if (workerThread_ != nullptr) {
        queuedMapLoad_ =
                MapLoadRequest{packsDirectory, replayPath, backend, validationSeed};
        setLoading(true);
        setStatusText(QStringLiteral("Waiting to load selected map..."));
        return;
    }
    queuedMapLoad_.reset();
    const QFileInfo packsInfo(packsDirectory);
    const QFileInfo replayInfo(replayPath);
    if (!packsInfo.isDir() || !packsInfo.isReadable()) {
        pendingRun_.reset();
        pendingImprovements_.clear();
        setStatusText(QStringLiteral(
                "Select a readable installed Packs directory."));
        endFailedMapLoad();
        return;
    }
    if (!replayInfo.isFile() || !replayInfo.isReadable()) {
        pendingRun_.reset();
        pendingImprovements_.clear();
        setStatusText(QStringLiteral(
                "Select a readable replay or challenge file."));
        endFailedMapLoad();
        return;
    }

    // Keep the published 3D scene attached until the replacement is complete.
    // Publishing an empty run/ellipsoid model detaches nested Repeater3D render
    // nodes on some Qt Quick 3D backends.
    setLoading(true);
    cancelInputPreviewBuild();
    cancelStoredRunRebuilds();
    setStatusText(QStringLiteral(
            "Loading map geometry and materials..."));

    const std::uint64_t loadSerial = ++loadSerial_;
    if (comparisonThread_) comparisonThread_->requestInterruption();
    const std::uint32_t simulationHorizonMs =
            static_cast<std::uint32_t>(simulationHorizonMs_);
    QThread *const thread = QThread::create(
            [this,
             packsDirectory,
             replayPath,
             backend,
             simulationHorizonMs,
             validationSeed,
             loadSerial]() {
                app::BackgroundThreadPoint("loading the map");
                RaceViewerLoadResult result =
                        LoadSharedMapData(
                                packsDirectory,
                                replayPath,
                                backend,
                                simulationHorizonMs,
                                validationSeed);
                QMetaObject::invokeMethod(
                        this,
                        [this, loadSerial,
                         result = std::move(result)]() mutable {
                            applyLoadResult(loadSerial, std::move(result));
                        },
                        Qt::QueuedConnection);
            });
    workerThread_ = thread;
    connect(thread, &QThread::finished, this, [this, thread]() {
        if (workerThread_ == thread) {
            workerThread_ = nullptr;
        }
        if (queuedMapLoad_) {
            const MapLoadRequest request = *queuedMapLoad_;
            queuedMapLoad_.reset();
            beginMapLoad(request.packsDirectory,
                         request.replayPath,
                         request.backend,
                         request.validationSeed);
            return;
        }
        if (pendingRun_ &&
            (!loaded_ ||
             loadedPacksDirectory_ != pendingRun_->packsDirectory ||
             loadedReplayPath_ != pendingRun_->replayPath)) {
            beginMapLoad(pendingRun_->packsDirectory,
                         pendingRun_->replayPath,
                         pendingRun_->backend,
                         validationSeed_);
            return;
        }
        if (!pendingImprovements_.empty()) {
            const PendingImprovement &pending =
                    pendingImprovements_.back();
            if (!loaded_ ||
                loadedPacksDirectory_ != pending.packsDirectory ||
                loadedReplayPath_ != pending.replayPath) {
                beginMapLoad(pending.packsDirectory,
                             pending.replayPath,
                             pending.backend,
                             validationSeed_);
            }
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void RaceViewerController::endFailedMapLoad() {
    // The load this one was queued behind left its builds to it.
    const bool queued = loading_;
    setLoading(false);
    if (!queued || !loaded_) return;
    scheduleInputPreviewRebuild();
    startStoredRunRebuilds();
}

void RaceViewerController::applyLoadResult(
        std::uint64_t loadSerial,
        RaceViewerLoadResult result) {
    if (loadSerial != loadSerial_) return;
    pause();
    // Once this result, the map it replaces and the views' loads are gone.
    ReturnFreedMemoryAfterLoads();
    if (!result.error.isEmpty()) {
        pendingRun_.reset();
        pendingImprovements_.clear();
        setStatusFailure(QStringLiteral("Loading the map"), result.error,
                         result.error);
        if (!queuedMapLoad_) setLoading(false);
        if (loaded_ && !queuedMapLoad_) {
            scheduleInputPreviewRebuild();
            startStoredRunRebuilds();
        }
        return;
    }
    const bool sameMap = loaded_ && loadedSourceEpoch_ == result.sourceEpoch &&
            loadedPacksDirectory_ == result.packsDirectory &&
            loadedReplayPath_ == result.replayPath &&
            loadedValidationSeed_ == result.validationSeed;
    stopManualDrive();

    trackFilledGeometry_.setMesh(
            std::move(result.track.filled),
            static_cast<int>(sizeof(FilledVertex)),
            QQuick3DGeometry::PrimitiveType::Triangles,
            true,
            result.track.boundsMin,
            result.track.boundsMax);
    // another map: its wire, when the Wireframe view shows
    stadium_ = result.stadium;
    mapWorld_ = result.mapWorld;
    recordedFrames_ = result.recordedFrames;
    movingBlocks_ = std::move(result.movingBlocks);
    setMovingTrack(std::move(result.movingTrack));
    mapFile_ = result.mapFile;
    trackPassable_ = std::move(result.trackPassable);
    ++trackWireGeneration_;
    trackWireGeometry_.clearMesh();
    trackWireMade_ = false;
    cars_ = std::move(result.cars);
    carShapes_ = std::move(result.carShapes);
    engineRevsMaximum_ = std::move(result.engineRevsMaximum);
    checkpointTriggers_ = std::move(result.checkpointTriggers);
    mapCheckpoints_ = result.checkpointsPerLap;
    mapLaps_ = result.laps;
    carTriggerDistances_ = std::move(result.carTriggerDistances);
    triangleCount_ = result.triangleCount;
    // the map's extent: its collision geometry's
    sceneBoundsMin_ = result.track.boundsMin;
    sceneBoundsMax_ = result.track.boundsMax;
    sceneRadius_ = std::max(
            1.0, 0.5 * static_cast<double>(
                    (result.track.boundsMax -
                     result.track.boundsMin).length()));
    if (wireframeShown_) buildTrackWire();
    timeMs_ = 0;
    heldPlayhead_.reset();
    // Savestates hold a race on the map they were saved on.
    if (loadedMapKey_ != result.mapKey &&
        std::any_of(savestates_.begin(), savestates_.end(), [](const Savestate &state) { return state.saved; })) {
        savestates_.assign(savestates_.size(), Savestate{});
        emit savestatesChanged();
    }
    loadedPacksDirectory_ = result.packsDirectory;
    loadedReplayPath_ = result.replayPath;
    loadedSourceEpoch_ = result.sourceEpoch;
    loadedValidationSeed_ = result.validationSeed;
    loadedBackend_ = result.backend;
    loadedMapKey_ = result.mapKey;
    loadedLookKey_ = result.lookKey;
    loadedMapName_ = result.mapName;
    emit trackWireChanged();
    mapNote_ = result.mapNote;
    app::ReplayVerdicts::Instance().check(loadedPacksDirectory_, loadedReplayPath_);
    emit replayVerdictChanged();
    if (active_) ViewerShared::Instance().whiteboard().setMapIdentity(result.mapKey, result.mapName);
    loadedStartView_ = result.manualRuntime
            ? std::optional<forevervalidator::experimental::PhysicsSandboxStateView>(result.manualRuntime->state)
            : std::nullopt;
    manualRuntime_ = std::move(result.manualRuntime);
    cameraResources_ = std::move(result.cameraResources);
    cameraRuntime_ = cameraResources_
            ? std::make_unique<RaceCameraRuntime>(cameraResources_)
            : nullptr;
    carCameras_.clear();
    for (int preset = 1; preset <= 3; ++preset) {
        if (cameraRuntime_ != nullptr && cameraRuntime_->Offers(preset)) carCameras_.append(preset);
    }
    diagnostics::Log("viewer: car cameras %s", carCameras_.isEmpty() ? "none" :
                     qUtf8Printable(QVariant(carCameras_).toStringList().join(QStringLiteral(", "))));
    emit cameraChanged();
    inputPreviewRuntime_ = std::move(result.previewRuntime);
    sharedScene_ = std::move(result.sharedScene);
    resetManualTakeoverState();
    simulationDebugger_.configure(QStringLiteral("Reference"));
    loaded_ = true;
    // Reloading the same map keeps search results: runs with inputs are
    // simulated again below, and improvement previews stay. Another map
    // starts clean.
    std::vector<RaceViewerRun> keptRuns;
    if (sameMap) {
        for (RaceViewerRun &run : runs_) {
            if (run.id == QStringLiteral("preview") ||
                run.id == QStringLiteral("debug") || run.inputs.empty()) {
                continue;
            }
            run.runtime.reset();
            keptRuns.push_back(std::move(run));
        }
    } else {
        improvementPreviews_.clear();
    }
    const bool keptSelection = std::any_of(
            keptRuns.begin(), keptRuns.end(),
            [this](const RaceViewerRun &run) { return run.id == selectedRunId_; });
    const bool comparisonSelected = selectedRunId_ == QStringLiteral("comparison");
    runs_ = std::move(keptRuns);
    if (!keptSelection) selectedRunId_.clear();
    trajectoryPaths_.clear();
    inputPreviewGeometry_.clearMesh();
    bestTrajectoryGeometry_.clearMesh();
    inputPreviewVisible_ = false;
    latestImprovementGeometry_.clearMesh();
    earlierImprovementGeometry_.clearMesh();
    for (const RaceViewerRun &run : runs_) {
        if (run.id == QStringLiteral("best")) updateBestTrajectory(run.name, run.frames);
    }
    // the comparison car stays with its map
    if (comparison_ && comparison_->mapKey != loadedMapKey_) {
        const bool shifted = comparisonOffsetMs() != 0;
        comparison_.reset();
        comparisonTrajectoryGeometry_.clearMesh();
        emit comparisonChanged();
        if (shifted) emit comparisonOffsetChanged();
    }
    showComparison(false);
    // It stays selected only if it was: else the inputs, once simulated.
    if (comparisonSelected && findRun(QStringLiteral("comparison")) != nullptr)
        selectedRunId_ = QStringLiteral("comparison");
    if (!improvementPreviews_.empty()) rebuildImprovementTrajectories(true);
    durationMs_ = 0;
    const bool addingPendingRun =
            pendingRun_ &&
            pendingRun_->packsDirectory == loadedPacksDirectory_ &&
            pendingRun_->replayPath == loadedReplayPath_;
    const bool addingPendingImprovements =
            std::any_of(
                    pendingImprovements_.begin(),
                    pendingImprovements_.end(),
                    [this](const PendingImprovement &pending) {
                        return pending.packsDirectory ==
                                        loadedPacksDirectory_ &&
                                pending.replayPath ==
                                        loadedReplayPath_;
                    });
    applyPendingRunIfReady();
    scheduleInputPreviewRebuild();
    if (!runs_.empty()) scheduleStoredRunRebuilds();
    const bool pendingImprovementsAdded =
            applyPendingImprovementsIfReady();
    if (!addingPendingImprovements ||
        pendingImprovementsAdded) {
        setStatusText(addingPendingRun
                              ? QStringLiteral("Best run added")
                              : addingPendingImprovements
                              ? QStringLiteral(
                                        "Search improvement trajectories added")
                              : QStringLiteral("Map loaded"));
    }
    updatePose();
    emit runsChanged();
    emit selectedRunChanged();
    emit trajectoriesChanged();
    emit timelineChanged();
    emit timeChanged();
    if (!queuedMapLoad_) {
        setLoading(false);
        // Builds requested during the load waited for it.
        startInputPreviewBuild();
        startStoredRunRebuilds();
    }
    emit sceneChanged();
    emit stateChanged();
}

QString RaceViewerController::comparisonName() const {
    return comparison_ ? comparison_->name : QString();
}

qint64 RaceViewerController::comparisonOffsetMs() const {
    return comparison_ ? comparison_->displayOffsetMs : 0;
}

qint64 RaceViewerController::comparisonOffsetLimitMs() const {
    return kMaximumSimulationHorizonMs;
}

void RaceViewerController::setComparisonOffsetMs(qint64 value) {
    if (!comparison_ || !loaded_ || loading_ || comparisonLoading() || shuttingDown_) return;
    const auto limit = comparisonOffsetLimitMs();
    value = std::clamp(value, -limit, limit);
    if (comparison_->displayOffsetMs == value) return;
    comparison_->displayOffsetMs = value;
    updatePose();
    emit comparisonOffsetChanged();
}

void RaceViewerController::invalidateComparisonSource() {
    comparisonSerial_ = NextComparisonGeneration(); // reject open choosers and pending jobs, not an already adopted comparison
    if (comparisonThread_) comparisonThread_->requestInterruption();
}

QString RaceViewerController::comparisonSourceContext() const {
    if (!active_ || shuttingDown_ || !isMapLoaded(loadedPacksDirectory_, loadedReplayPath_) ||
        loadedMapKey_.isEmpty()) return {};
    return QStringLiteral("%1:%2").arg(loadSerial_).arg(comparisonSerial_);
}

bool RaceViewerController::loadComparisonInputs(const QString &script, const QString &name,
                                                const QString &context, const QString &sourceMapKey) {
    if (context.isEmpty() || context != comparisonSourceContext() || sourceMapKey != loadedMapKey_) {
        if (active_ && !shuttingDown_)
            setStatusText(tr("The map or comparison changed. Choose the inputs again."));
        return false;
    }
    if (script.isEmpty()) {
        setStatusText(tr("There are no saved inputs to compare."));
        return false;
    }
    startComparison({}, name.simplified().left(160), script);
    return true;
}

void RaceViewerController::loadComparison(const QString &replayPath) {
    if (shuttingDown_ || replayPath.isEmpty()) return;
    if (!loaded_ || loading_) {
        setStatusText(QStringLiteral("Open a map before adding a comparison car"));
        return;
    }
    QString name = QFileInfo(replayPath).fileName();
    name.remove(QRegularExpression(QStringLiteral("\\.(replay|challenge)\\.gbx$"),
                                   QRegularExpression::CaseInsensitiveOption));
    startComparison(replayPath, name, std::nullopt);
}

// A process-wide ceiling for retained voice undo payloads; a long app session
// cannot turn 500 otherwise-small native undo entries per tab into gigabytes.
static std::atomic<size_t> comparisonUndoBytes{0};
struct LocalComparisonHistoryEdge {
    QPointer<RaceViewerController> owner;
    quint64 document = 0, oldId = 0, newId = 0;
    qint64 oldOffset = 0;
    bool applied = false;
    size_t reserved = 0;
    bool reserveFrames(size_t n) {
        const size_t bytes=n*(sizeof(RaceViewerFrame)+sizeof(RaceViewerWheelShapes)), limit=64*1024*1024;
        size_t used=comparisonUndoBytes.load(std::memory_order_relaxed);
        while(used<=limit && bytes<=limit-used)
            if(comparisonUndoBytes.compare_exchange_weak(used,used+bytes,std::memory_order_relaxed)) {
                reserved=bytes; return true;
            }
        return false;
    }
    ~LocalComparisonHistoryEdge() { comparisonUndoBytes.fetch_sub(reserved,std::memory_order_relaxed); }
    QString map;
    // Swap, do not re-simulate or copy the replay. Exactly one inactive payload
    // is retained for this undo edge, including the original display offset.
    std::optional<RaceViewerController::Comparison> inactive;
};

bool RaceViewerController::stageLocalComparisonInputs(const QString &script, const QString &name,
        const QString &document, const QString &map, ComparisonReady ready) {
    if (!ready || script.trimmed().isEmpty() || script.size() > 262144 || comparisonLoading() ||
        document.isEmpty() || document != comparisonSourceContext() || map != loadedMapKey_) return false;
    startComparison({}, name.simplified().left(160), script, std::move(ready));
    return true;
}

bool RaceViewerController::applyLocalComparisonEdge(const std::shared_ptr<LocalComparisonHistoryEdge> &e, bool undo) {
    if (!e || e->owner != this || !active_ || loading_ || shuttingDown_ || comparisonLoading() ||
        e->applied != undo || loadSerial_ != e->document || loadedMapKey_ != e->map ||
        playedComparisonSerial_ != (undo ? e->newId : e->oldId) ||
        comparisonOffsetMs() != (undo ? 0 : e->oldOffset)) return false;
    const auto desired = undo ? e->oldId : e->newId;
    const qint64 previousOffset = comparisonOffsetMs();
    auto old = std::move(comparison_);
    auto next = std::move(e->inactive);
    e->inactive = std::move(old);
    e->applied = !undo;
    if (!next) {
        removeComparison();
        playedComparisonSerial_ = desired;
    } else {
        invalidateComparisonSource();
        comparison_ = std::move(next);
        playedComparisonSerial_ = desired;
        if (previousOffset != comparisonOffsetMs()) emit comparisonOffsetChanged();
        showComparison(true);
        emit comparisonChanged();
    }
    return true;
}

void RaceViewerController::startComparison(const QString &replayPath, QString name, std::optional<QString> script, ComparisonReady ready) {
    if (comparisonThread_) comparisonThread_->requestInterruption();
    const auto request = comparisonSerial_ = NextComparisonGeneration();
    const auto load = loadSerial_;
    const auto packs = loadedPacksDirectory_;
    const auto scenario = loadedReplayPath_;
    const auto seed = loadedValidationSeed_;
    const auto extent = static_cast<std::uint64_t>(std::max(durationMs_, simulationHorizonMs_));
    auto result = std::make_shared<ComparisonBuild>();
    constexpr size_t maxUndoFrames = 30000;
    const size_t maxRetainedFrames = ready ? maxUndoFrames : 0;
    QThread *const thread = app::NewBackgroundThread("the comparison run", [result, packs, scenario, seed, extent, replayPath,
                                                                              maxRetainedFrames, script = std::move(script)]() {
        *result = script ? BuildScriptRun(packs, scenario, seed, *script, kComparisonLimitMs, extent, maxRetainedFrames)
                         : BuildComparison(packs, replayPath);
    });
    comparisonThread_ = thread;
    setStatusText(tr("Loading the comparison car..."));
    emit comparisonChanged();
    connect(thread, &QThread::finished, this, [this, thread, request, load, packs, scenario, result,
                                                replayPath, name = std::move(name), ready = std::move(ready)]() {
        if (comparisonThread_ == thread) comparisonThread_ = nullptr;
        if (shuttingDown_ || request != comparisonSerial_ || load != loadSerial_ || !isMapLoaded(packs, scenario)) {
            emit comparisonChanged();
            return;
        }
        // A failed replacement leaves the old frames, offset, splits, path and
        // their identity intact. Only a successful adoption changes that identity.
        if (!result->error.isEmpty() || result->frames.empty() || result->mapKey != loadedMapKey_) {
            const QString reason = !result->error.isEmpty() ? result->error
                : result->mapKey != loadedMapKey_ ? tr("The source is on another map.")
                                                 : tr("No comparison frames were produced.");
            setStatusFailure(tr("Loading the comparison car"), reason, tr("Comparison not changed: %1").arg(reason));
        } else if (ready) {
            // Voice does not replace a settled car until its scoped undo edge
            // can be recorded by the still-current tab's own edit history.
            if (result->frames.size() > maxUndoFrames || (comparison_ && comparison_->frames.size() > maxUndoFrames)) {
                setStatusText(tr("Comparison unchanged: these runs are too long to retain for Undo."));
            } else {
                auto edge = std::make_shared<LocalComparisonHistoryEdge>();
                edge->owner = this; edge->document = load; edge->map = result->mapKey;
                edge->oldId = playedComparisonSerial_; edge->oldOffset = comparisonOffsetMs(); edge->newId = request;
                edge->inactive = Comparison{replayPath, result->mapKey, tr("Comparison: %1").arg(name), std::move(result->frames)};
                const size_t existing=comparison_ ? comparison_->frames.capacity() : 0;
                if (!edge->reserveFrames(std::max(existing,edge->inactive->frames.capacity())))
                    setStatusText(tr("Comparison unchanged: there is not enough undo space for these runs."));
                else if (!ready(edge))
                    setStatusText(tr("Comparison unchanged: the source or active setup changed."));
                else setStatusText(tr("Comparison car added"));
            }
        } else {
            const bool shifted = comparisonOffsetMs() != 0;
            comparison_ = Comparison{replayPath, result->mapKey,
                                     tr("Comparison: %1").arg(name.isEmpty() ? tr("Inputs") : name),
                                     std::move(result->frames)};
            playedComparisonSerial_ = request;
            if (shifted) emit comparisonOffsetChanged();
            diagnostics::Log("comparison car: %s, %zu frames", qUtf8Printable(name), comparison_->frames.size());
            showComparison(true);
            setStatusText(tr("Comparison car added"));
        }
        emit comparisonChanged();
    });
    thread->start();
}

void RaceViewerController::removeComparison() {
    invalidateComparisonSource();
    playedComparisonSerial_ = comparisonSerial_; // a manual removal is a distinct absent state
    const bool shown = findRun(QStringLiteral("comparison")) != nullptr;
    const bool shifted = comparisonOffsetMs() != 0;
    comparison_.reset();
    if (shown) {
        const bool selected = selectedRunId_ == QLatin1String("comparison");
        if (selected) pause();
        runs_.erase(std::remove_if(runs_.begin(), runs_.end(),
                                   [](const RaceViewerRun &run) {
                                       return run.id == QLatin1String("comparison");
                                   }),
                    runs_.end());
        trajectoryPaths_.erase(
                std::remove_if(trajectoryPaths_.begin(), trajectoryPaths_.end(),
                               [](const QVariant &path) {
                                   return path.toMap().value(QStringLiteral("runId")) ==
                                           QStringLiteral("comparison");
                               }),
                trajectoryPaths_.end());
        comparisonTrajectoryGeometry_.clearMesh();
        ++runGeometryRevision_;
        if (selected) {
            selectedRunId_ = runs_.empty() ? QString{} : runs_.front().id;
            emit selectedRunChanged();
        }
        emit runsChanged();
        emit trajectoriesChanged();
        refreshSelectedRun();
        emit timelineChanged();
        emit timeChanged();
        setStatusText(QStringLiteral("Comparison car removed"));
    }
    emit comparisonChanged();
    if (shifted) emit comparisonOffsetChanged();
}

void RaceViewerController::showComparison(bool announce) {
    if (!comparison_ || comparison_->frames.empty()) return;
    const QString id = QStringLiteral("comparison");
    // No inputs: it is never simulated again here (reloads of its map show
    // it again from comparison_).
    RaceViewerRun run{id,
                      comparison_->name,
                      comparison_->frames,
                      {},
                      {},
                      {},
                      BuildCheckpointSplits(comparison_->frames),
                      nullptr,
                      0,
                      std::nullopt,
                      {}};
    const auto existing = std::find_if(runs_.begin(), runs_.end(),
                                       [&id](const RaceViewerRun &entry) { return entry.id == id; });
    if (existing == runs_.end()) {
        runs_.push_back(std::move(run));
    } else {
        *existing = std::move(run);
    }
    ++runGeometryRevision_;
    const float radius = static_cast<float>(
            std::clamp(sceneRadius_ * 0.0004, 0.015, 0.15) *
            visualStyle(QStringLiteral("trajectory:comparison"))
                    .value(QStringLiteral("width"), 3.0).toDouble() / 3.0);
    TrajectoryMeshBuffers mesh = BuildTrajectoryMesh(comparison_->frames, radius);
    if (!mesh.vertices.isEmpty()) {
        comparisonTrajectoryGeometry_.setTrajectoryMesh(std::move(mesh), QQuick3DGeometry::PrimitiveType::Triangles);
        QVariantList paths = trajectoryPaths_;
        const auto path = std::find_if(paths.begin(), paths.end(), [](const QVariant &entry) {
            return entry.toMap().value(QStringLiteral("runId")).toString() == QStringLiteral("comparison");
        });
        QVariantMap entry;
        entry.insert(QStringLiteral("kind"), QStringLiteral("run"));
        entry.insert(QStringLiteral("runId"), id);
        entry.insert(QStringLiteral("visualId"), QStringLiteral("trajectory:comparison"));
        entry.insert(QStringLiteral("name"), comparison_->name);
        entry.insert(QStringLiteral("color"), QStringLiteral("#e881bb"));
        entry.insert(QStringLiteral("opacity"), 0.9);
        entry.insert(QStringLiteral("visible"),
                     path == paths.end() || path->toMap().value(QStringLiteral("visible"), true).toBool());
        entry.insert(QStringLiteral("geometry"),
                     QVariant::fromValue(static_cast<QObject *>(&comparisonTrajectoryGeometry_)));
        if (path == paths.end()) paths.push_back(entry);
        else *path = entry;
        trajectoryPaths_ = std::move(paths);
    } else {
        // A stationary set of inputs has no trail. Do not retain the previous
        // comparison's moving trajectory after replacing it.
        comparisonTrajectoryGeometry_.clearMesh();
        trajectoryPaths_.erase(std::remove_if(trajectoryPaths_.begin(), trajectoryPaths_.end(),
            [&id](const QVariant &entry) { return entry.toMap().value(QStringLiteral("runId")) == id; }),
            trajectoryPaths_.end());
    }
    if (selectedRunId_.isEmpty() && !loading_ && !inputPreviewBuildPending_ &&
        inputPreviewThread_ == nullptr) {
        selectedRunId_ = id;
        if (announce) emit selectedRunChanged();
    }
    if (!announce) return;
    emit runsChanged();
    emit trajectoriesChanged();
    refreshSelectedRun();
    emit timelineChanged();
    emit timeChanged();
}

std::vector<RaceViewerFrame> RaceViewerController::ghostFrames() const {
    if (!improvementPreviews_.empty()) return improvementPreviews_.back().run.frames;
    if (const RaceViewerRun *best = findRun(QStringLiteral("best"))) return best->frames;
    if (const RaceViewerRun *preview = findRun(QStringLiteral("preview"))) return preview->frames;
    return {};
}

void RaceViewerController::setGhosts(std::vector<RaceViewerGhost> ghosts) {
    const auto isGhost = [](const QString &id) { return id.startsWith(QLatin1String("ghost:")); };
    QStringList wanted;
    for (const RaceViewerGhost &ghost : ghosts) {
        if (!ghost.frames.empty()) wanted.append(QStringLiteral("ghost:") + ghost.id);
    }
    bool changed = false;
    const bool selectedGone = isGhost(selectedRunId_) && !wanted.contains(selectedRunId_);
    const auto before = runs_.size();
    runs_.erase(std::remove_if(runs_.begin(), runs_.end(),
                               [&](const RaceViewerRun &run) { return isGhost(run.id) && !wanted.contains(run.id); }),
                runs_.end());
    changed |= runs_.size() != before;
    for (RaceViewerGhost &ghost : ghosts) {
        if (ghost.frames.empty()) continue;
        const QString id = QStringLiteral("ghost:") + ghost.id;
        auto existing = std::find_if(runs_.begin(), runs_.end(), [&id](const RaceViewerRun &run) {
            return run.id == id;
        });
        // No inputs: never simulated here, shown as it is.
        RaceViewerRun run{id, ghost.name, std::move(ghost.frames), {}, {}, {}, {}, nullptr, 0, std::nullopt, {}};
        run.checkpointSplits = BuildCheckpointSplits(run.frames);
        if (existing == runs_.end()) {
            runs_.push_back(std::move(run));
        } else {
            if (existing->name == run.name && existing->frames.size() == run.frames.size() &&
                (run.frames.empty() || existing->frames.back().timeMs == run.frames.back().timeMs) &&
                (run.frames.empty() || existing->frames.back().position == run.frames.back().position))
                continue;
            *existing = std::move(run);
        }
        changed = true;
    }
    if (!changed) return;
    ++runGeometryRevision_;
    if (selectedGone) {
        selectedRunId_ = runs_.empty() ? QString{} : runs_.front().id;
        emit selectedRunChanged();
    }
    emit runsChanged();
    refreshSelectedRun();
    emit timelineChanged();
    emit timeChanged();
}

namespace {

// A run seen from above: at most maxPoints points as x, z, x, z...
QVariantList OutlineOf(const std::vector<RaceViewerFrame> &frames, int maxPoints) {
        QVariantList points;
        if (frames.empty()) return points;
        const std::size_t count = frames.size();
        const std::size_t wanted = static_cast<std::size_t>(std::max(2, maxPoints));
        const std::size_t step = std::max<std::size_t>(1u, count / wanted);
        // x and z, one after the other
        const auto add = [&points](const RaceViewerFrame &frame) {
            points.push_back(static_cast<double>(frame.position.x()));
            points.push_back(static_cast<double>(frame.position.z()));
        };
        for (std::size_t index = 0; index < count; index += step) add(frames[index]);
        add(frames.back());
        return points;
}

}  // namespace

QVariantMap RaceViewerController::runOutline(int maxPoints) const {
    const auto outline = [maxPoints](const std::vector<RaceViewerFrame> &frames) {
        return OutlineOf(frames, maxPoints);
    };
    const RaceViewerRun *const preview = findRun(QStringLiteral("preview"));
    std::vector<RaceViewerFrame> best;
    if (!improvementPreviews_.empty()) best = improvementPreviews_.back().run.frames;
    else if (const RaceViewerRun *kept = findRun(QStringLiteral("best"))) best = kept->frames;
    return {{QStringLiteral("base"), preview != nullptr ? outline(preview->frames) : QVariantList{}},
            {QStringLiteral("best"), outline(best)},
            {QStringLiteral("min"), QVariantList{sceneBoundsMin_.x(), sceneBoundsMin_.z()}},
            {QStringLiteral("max"), QVariantList{sceneBoundsMax_.x(), sceneBoundsMax_.z()}}};
}

QString RaceViewerController::runInputScript(const QString &runId) const {
    const RaceViewerRun *const run = findRun(runId);
    if (run == nullptr) return {};
    const std::vector<SandboxInputEvent> inputs = inputHistoryForRun(*run);
    return inputs.empty() ? QString() : QString::fromStdString(FormatInputScript(inputs));
}

std::vector<SandboxInputEvent> RaceViewerController::scriptInputEvents(const QString &script) const {
    if (manualRuntime_ == nullptr) return {};
    const InputScriptParseResult parsed = ParseInputScript(script.toStdString());
    if (!parsed) return {};
    InputScriptBaselineResult baseline =
            BuildInputScriptBaseline(manualRuntime_->fixedInputs, parsed.commands, kViewerTickDurationMs);
    if (!baseline) return {};
    ConvertKeyboardSteeringToAnalog(baseline.events);
    return std::move(baseline.events);
}

void RaceViewerController::outlineInputs(const QString &key, const QString &script, int maxPoints) {
    if (shuttingDown_) return;
    pendingOutline_ = OutlineRequest{key, script, std::max(2, maxPoints)};
    startOutline();
}

void RaceViewerController::startOutline() {
    if (shuttingDown_ || outlineThread_ != nullptr || !pendingOutline_) return;
    if (!loaded_ || loading_) {
        // nothing to run them on (yet): no outline
        const QString key = pendingOutline_->key;
        pendingOutline_.reset();
        emit inputsOutlined(key, {});
        return;
    }
    const OutlineRequest request = *pendingOutline_;
    pendingOutline_.reset();
    if (outlineRuntimeSerial_ != loadSerial_) {
        outlineRuntime_.reset();
        outlineRuntimeSerial_ = loadSerial_;
    }
    const std::uint64_t loadSerial = loadSerial_;
    const QString packsDirectory = loadedPacksDirectory_;
    const QString replayPath = loadedReplayPath_;
    const std::optional<std::uint32_t> validationSeed = loadedValidationSeed_;
    const PhysicsBackend backend = loadedBackend_;
    const std::uint32_t horizon = horizonFor(request.script);
    auto result = std::make_shared<RaceViewerInputPreviewResult>();
    QThread *const thread = QThread::create(
            [result, packsDirectory, replayPath, validationSeed, backend, horizon, script = request.script,
             runtime = outlineRuntime_]() mutable {
                *result = BuildInputPreview(packsDirectory, replayPath, validationSeed, backend, horizon, script,
                                            0.05f, std::move(runtime));
            });
    outlineThread_ = thread;
    connect(thread, &QThread::finished, this, [this, thread, result, request, loadSerial] {
        if (outlineThread_ == thread) outlineThread_ = nullptr;
        if (loadSerial == loadSerial_ && outlineRuntime_ == nullptr) outlineRuntime_ = result->runtime;
        if (!shuttingDown_) {
            emit inputsOutlined(request.key, loadSerial == loadSerial_ && !result->canceled
                                                     ? OutlineOf(result->frames, request.maxPoints)
                                                     : QVariantList{});
        }
        startOutline();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void RaceViewerController::waitForOutlineWorker() {
    pendingOutline_.reset();
    if (outlineThread_ != nullptr) {
        outlineThread_->requestInterruption();
        outlineThread_->wait();
        outlineThread_ = nullptr;
    }
}

void RaceViewerController::waitForComparisonWorker() {
    if (comparisonThread_ != nullptr) {
        comparisonThread_->requestInterruption();
        comparisonThread_->wait();
        comparisonThread_ = nullptr;
    }
}

void RaceViewerController::applyPendingRunIfReady() {
    if (!pendingRun_ || !loaded_ ||
        pendingRun_->packsDirectory != loadedPacksDirectory_ ||
        pendingRun_->replayPath != loadedReplayPath_) {
        return;
    }
    std::vector<RaceViewerFrame> frames =
            std::move(pendingRun_->frames);
    std::vector<SandboxInputEvent> inputs =
            std::move(pendingRun_->inputs);
    const bool select = pendingRun_->select && !previewingHistory_;
    pendingRun_.reset();
    upsertRun(QStringLiteral("best"),
              QStringLiteral("Best"),
              std::move(frames),
              std::move(inputs),
              select);
    scheduleStoredRunRebuilds();
}

bool RaceViewerController::applyPendingImprovementsIfReady() {
    if (!loaded_ || pendingImprovements_.empty()) {
        return true;
    }
    bool succeeded = true;
    std::vector<PendingImprovement> remaining;
    remaining.reserve(pendingImprovements_.size());
    for (PendingImprovement &pending : pendingImprovements_) {
        if (pending.packsDirectory == loadedPacksDirectory_ &&
            pending.replayPath == loadedReplayPath_) {
            if (!upsertImprovementPreview(
                        pending.searchId,
                        pending.restartNumber,
                        pending.improvementNumber,
                        pending.frames)) {
                remaining.push_back(std::move(pending));
                succeeded = false;
            }
        } else {
            remaining.push_back(std::move(pending));
        }
    }
    pendingImprovements_ = std::move(remaining);
    return succeeded;
}

void RaceViewerController::setLoading(bool value) {
    if (loading_ == value) {
        return;
    }
    loading_ = value;
    diagnostics::Log("viewer: %s", value ? "loading a map" : "map loading done");
    emit stateChanged();
}

void RaceViewerController::setStatusText(const QString &value) {
    if (statusText_ == value && statusFailure_.isEmpty()) {
        return;
    }
    statusText_ = value;
    statusFailure_.clear();
    if (!value.isEmpty()) diagnostics::Log("viewer: %s", qUtf8Printable(value));
    emit stateChanged();
}

void RaceViewerController::setStatusFailure(const QString &stage,
                                            const QString &details,
                                            const QString &statusText) {
    statusText_ = statusText;
    diagnostics::Log("viewer failed (%s): %s", qUtf8Printable(stage), qUtf8Printable(details));
    statusFailure_ = forevertas::app::SearchDiagnostic(stage, details);
    emit stateChanged();
}

const RaceViewerRun *RaceViewerController::selectedRun() const noexcept {
    const auto selected = std::find_if(
            runs_.begin(), runs_.end(), [this](const RaceViewerRun &run) {
                return run.id == selectedRunId_;
            });
    return selected == runs_.end() ? nullptr : &*selected;
}

RaceViewerRun *RaceViewerController::selectedRun() noexcept {
    const auto selected = std::find_if(
            runs_.begin(), runs_.end(), [this](const RaceViewerRun &run) {
                return run.id == selectedRunId_;
            });
    return selected == runs_.end() ? nullptr : &*selected;
}

void RaceViewerController::upsertRun(QString id,
                                     QString name,
                                     std::vector<RaceViewerFrame> frames,
                                     std::vector<SandboxInputEvent> inputs,
                                     bool select,
                                     std::shared_ptr<ManualDriveRuntime> runtime) {
    if (frames.empty()) {
        return;
    }
    ++runGeometryRevision_;
    if (id == QStringLiteral("best")) {
        ++bestRunRevision_;
        updateBestTrajectory(name, frames);
    }
    auto existing = std::find_if(
            runs_.begin(), runs_.end(), [&id](const RaceViewerRun &run) {
                return run.id == id;
            });
    const QString runId = id;
    if (existing == runs_.end()) {
        std::vector<RaceViewerSplit> checkpointSplits =
                BuildCheckpointSplits(frames);
        runs_.push_back({std::move(id),
                         std::move(name),
                         std::move(frames),
                         std::move(inputs),
                         {},
                         {},
                         std::move(checkpointSplits),
                         std::move(runtime),
                         0,
                         std::nullopt,
                         {}});
    } else {
        existing->name = std::move(name);
        existing->frames = std::move(frames);
        existing->inputs = std::move(inputs);
        existing->checkpointSplits =
                BuildCheckpointSplits(existing->frames);
        if (runtime != nullptr) {
            existing->runtime = std::move(runtime);
        }
    }
    emit runsChanged();

    if (selectedRunId_.isEmpty()) {
        selectedRunId_ = runId;
        emit selectedRunChanged();
    } else if (select && selectedRunId_ != runId) {
        // (shown for the person, not chosen by them: what was playing goes on)
        const bool playing = playing_ && !manualDriving_ && !simulationDebugger_.active();
        setSelectedRunId(runId);
        if (playing) play();
        return;
    }
    refreshSelectedRun();
    emit timelineChanged();
    emit timeChanged();
}

void RaceViewerController::refreshSelectedRun() {
    const RaceViewerRun *const run = selectedRun();
    durationMs_ = run == nullptr || run->frames.empty()
            ? 0
            : static_cast<qint64>(run->frames.back().timeMs);
    timeMs_ = std::clamp<qint64>(timeMs_, 0, durationMs_);
    updatePose();
}

void RaceViewerController::waitForWorker() {
    if (workerThread_ != nullptr) {
        workerThread_->requestInterruption();
        workerThread_->quit();
        workerThread_->wait();
        workerThread_ = nullptr;
    }
}

void RaceViewerController::updatePose() {
    // Whatever set the whole milliseconds without the fraction.
    if (static_cast<qint64>(std::floor(presentationMs_)) != timeMs_) {
        presentationMs_ = static_cast<double>(timeMs_);
    }
    updateImprovementCars();
    if (runs_.empty()) {
        carPosition_ = {};
        carRotation_ = {};
        carSize_ = QVector3D(1.0f, 1.0f, 1.0f);
        carNumber_ = 0u;
        emit poseChanged();
        updateCarCamera();
        return;
    }
    const auto *selected = selectedRun();
    const double displayOffset = static_cast<double>(comparisonOffsetMs());
    for (RaceViewerRun &run : runs_) {
        // Positive places the ghost later on the main playhead, so sample
        // earlier in its replay. Watching that replay itself uses raw time.
        const bool shifted = displayOffset != 0.0 && &run != selected && run.id == QLatin1String("comparison");
        UpdateRunPose(run, shifted ? presentationMs_ - displayOffset : presentationMs_);
    }
    if (selected != nullptr) {
        carPosition_ = selected->position;
        carRotation_ = selected->rotation;
        carSize_ = selected->carSize;
        carNumber_ = selected->carNumber;
    }
    emit poseChanged();
    updateCarCamera();
}

void RaceViewerController::updateCarCamera() {
    const RaceViewerRun *const run = selectedRun();
    QVector3D position;
    QQuaternion rotation;
    QVector3D target;
    double fieldOfView = 75.0;
    bool internal = false;
    bool available = false;
    if (cameraRuntime_ != nullptr && run != nullptr) {
        try {
            available = cameraRuntime_->Evaluate(
                    *run, cameraPreset_, presentationMs_, &position, &rotation,
                    &target, &fieldOfView, &internal);
        } catch (...) {
            cameraRuntime_ = cameraResources_
                    ? std::make_unique<RaceCameraRuntime>(cameraResources_)
                    : nullptr;
        }
    }
    const bool changed =
            carCameraAvailable_ != available ||
            (available &&
             (carCameraPosition_ != position ||
              carCameraRotation_ != rotation ||
              carCameraTarget_ != target ||
              carCameraFieldOfView_ != fieldOfView ||
              carCameraInternal_ != internal));
    carCameraAvailable_ = available;
    if (available) {
        carCameraInternal_ = internal;
        carCameraPosition_ = position;
        carCameraRotation_ = rotation;
        carCameraTarget_ = target;
        carCameraFieldOfView_ = fieldOfView;
    }
    if (changed) {
        emit cameraChanged();
    }
}

void RaceViewerController::advancePlayback() {
    const RaceViewerRun *const run = selectedRun();
    if (!playing_ || run == nullptr || run->frames.empty()) {
        return;
    }
    // Fractions of a millisecond count: in slow motion the car moves on
    // every frame, not once per tick or per millisecond.
    const double target = static_cast<double>(playbackStartMs_) +
            static_cast<double>(playbackClock_.nsecsElapsed()) * 1e-6 *
                    playbackSpeed_;
    if (target >= static_cast<double>(durationMs_)) {
        setTimeMs(durationMs_);
        pause();
        return;
    }
    setPresentationTime(target);
}

void RaceViewerController::appendSimulationDebuggerFrame(
        const QVariantMap &frame) {
    const QVariantList position =
            frame.value(QStringLiteral("position")).toList();
    const QVariantList rotation =
            frame.value(QStringLiteral("rotation")).toList();
    const QVariantList linearSpeed =
            frame.value(QStringLiteral("linearSpeed")).toList();
    if (position.size() != 3 || rotation.size() != 4) {
        setStatusText(QStringLiteral(
                "Native debugger returned an invalid car pose."));
        simulationDebugger_.pause();
        return;
    }

    const RaceViewerFrame viewerFrame{
            frame.value(QStringLiteral("timeMs")).toLongLong(),
            QVector3D(
                    position[0].toFloat(),
                    position[1].toFloat(),
                    position[2].toFloat()),
            QQuaternion(
                    rotation[3].toFloat(),
                    rotation[0].toFloat(),
                    rotation[1].toFloat(),
                    rotation[2].toFloat())
                    .normalized(),
            frame.value(QStringLiteral("accelerate")).toFloat(),
            frame.value(QStringLiteral("brake")).toFloat(),
            frame.value(QStringLiteral("steering")).toFloat(),
            frame.value(QStringLiteral("checkpointsCollected")).toUInt(),
            frame.value(QStringLiteral("checkpointsTotal")).toUInt(),
            frame.value(QStringLiteral("completedLaps")).toUInt(),
            frame.value(QStringLiteral("totalLaps")).toUInt(),
            frame.value(QStringLiteral("raceCompleted")).toBool(),
            frame.contains(QStringLiteral("finishTimeMs"))
                    ? std::optional<std::uint32_t>(
                              frame.value(QStringLiteral("finishTimeMs"))
                                      .toUInt())
                    : std::nullopt,
            linearSpeed.size() == 3
                    ? QVector3D(linearSpeed[0].toFloat(),
                                linearSpeed[1].toFloat(),
                                linearSpeed[2].toFloat())
                    : QVector3D{},
            0.0f,
            0.0f,
            0.0f,
            false,
            false,
            {{true, true, true, true}},
            {{true, true, true, true}},
            QVector3D(0.0f, 1.0f, 0.0f),
            frame.contains(QStringLiteral("stuntsScore"))
                    ? std::optional<std::uint32_t>(
                              frame.value(QStringLiteral("stuntsScore"))
                                      .toUInt())
                    : std::nullopt};

    auto found = std::find_if(
            runs_.begin(), runs_.end(), [](const RaceViewerRun &run) {
                return run.id == QStringLiteral("debug");
            });
    if (found == runs_.end()) {
        std::vector<RaceViewerSplit> checkpointSplits =
                BuildCheckpointSplits({viewerFrame});
        runs_.push_back(
                {QStringLiteral("debug"),
                 QStringLiteral("Reference source"),
                 {viewerFrame},
                 {},
                 {},
                 {},
                 std::move(checkpointSplits),
                 {},
                 0,
                 std::nullopt,
                 {}});
        found = std::prev(runs_.end());
        emit runsChanged();
    } else if (
            !found->frames.empty() &&
            found->frames.back().timeMs == viewerFrame.timeMs) {
        found->frames.back() = viewerFrame;
        found->checkpointSplits =
                BuildCheckpointSplits(found->frames);
    } else if (
            found->frames.empty() ||
            found->frames.back().timeMs < viewerFrame.timeMs) {
        const std::uint32_t previousCheckpointCount =
                found->frames.empty()
                ? 0u
                : found->frames.back().checkpointsCollected;
        found->frames.push_back(viewerFrame);
        AppendCheckpointTransitions(
                found->checkpointSplits,
                previousCheckpointCount,
                viewerFrame);
    } else {
        setStatusText(QStringLiteral(
                "Native debugger returned a non-monotonic "
                "simulation frame."));
        simulationDebugger_.pause();
        return;
    }

    if (selectedRunId_ != QStringLiteral("debug")) {
        selectedRunId_ = QStringLiteral("debug");
        emit selectedRunChanged();
    }
    durationMs_ = std::max<qint64>(
            static_cast<qint64>(found->frames.back().timeMs),
            frame.value(QStringLiteral("horizonMs")).toLongLong());
    timeMs_ = found->frames.back().timeMs;
    updatePose();
    setStatusText(simulationDebugger_.statusText());
    emit timelineChanged();
    emit timeChanged();
}

void RaceViewerController::advanceManualDrive() {
    if (!manualDriving_ || manualRuntime_ == nullptr || !playing_) {
        return;
    }
    const double targetMs =
            static_cast<double>(manualDriveStartTick_ * kViewerTickDurationMs) +
            static_cast<double>(manualDriveClock_.nsecsElapsed()) * 1e-6 * playbackSpeed_;
    const qint64 targetTick = static_cast<qint64>(
            std::floor(targetMs / static_cast<double>(kViewerTickDurationMs)));
    const qint64 currentTick =
            static_cast<qint64>(manualRuntime_->state.tick);
    // At high speed a frame can owe many ticks; never more than a second's.
    stepLive(std::min<qint64>(std::max<qint64>(0, targetTick - currentTick),
                              100));
    if (!manualDriving_) return;
    // As the game does, the car is shown a tick behind the newest one and
    // moves towards it: smooth however slow the race runs.
    const double newest = static_cast<double>(durationMs_);
    const double shown = std::clamp(targetMs - kViewerTickDurationMs,
                                    newest - kViewerTickDurationMs, newest);
    if (shown != presentationMs_) {
        presentationMs_ = std::max(0.0, shown);
        timeMs_ = static_cast<qint64>(std::floor(presentationMs_));
        updatePose();
        emit timeChanged();
    }
}

bool RaceViewerController::stepLive(qint64 ticks) {
    RaceViewerRun *const run = selectedRun();
    if (run == nullptr || run->id != QStringLiteral("manual") ||
        run->frames.empty()) {
        finishManualDrive(
                QStringLiteral("Manual drive stopped: run is unavailable."),
                false);
        return false;
    }
    bool changed = false;
    for (qint64 step = 0; step < ticks; ++step) {
        if (manualRuntime_->state.timeMs + kViewerTickDurationMs >=
            static_cast<std::uint64_t>(manualRuntime_->simulationHorizonMs)) {
            // The race runs on as long as it is driven.
            const std::uint64_t longer = std::min<std::uint64_t>(
                    std::uint64_t{2} * manualRuntime_->simulationHorizonMs,
                    kMaximumSimulationHorizonMs);
            if (longer <= manualRuntime_->simulationHorizonMs) {
                finishManualDrive(
                        QStringLiteral("Manual drive complete"), true);
                break;
            }
            auto resized = manualRuntime_->sandbox.SetSimulationHorizonMs(
                    static_cast<std::uint32_t>(longer));
            if (!resized) {
                finishManualDrive(
                        QStringLiteral("Manual drive failed: %1")
                                .arg(SandboxErrorText(resized.Error())),
                        false);
                break;
            }
            manualRuntime_->simulationHorizonMs =
                    static_cast<std::uint32_t>(longer);
        }
        auto advanced = manualRuntime_->sandbox.AdvanceTicks(1u);
        if (!advanced) {
            finishManualDrive(
                    QStringLiteral("Manual drive failed: %1")
                            .arg(SandboxErrorText(advanced.Error())),
                    false);
            break;
        }
        manualRuntime_->state = advanced.Value();
        const RaceViewerFrame viewerFrame =
                ToViewerFrame(manualRuntime_->state);
        const std::uint32_t previousCheckpointCount =
                run->frames.back().checkpointsCollected;
        run->frames.push_back(viewerFrame);
        AppendCheckpointTransitions(
                run->checkpointSplits,
                previousCheckpointCount,
                viewerFrame);
        durationMs_ = static_cast<qint64>(
                manualRuntime_->state.timeMs);
        timeMs_ = durationMs_;
        changed = true;
        if (manualRuntime_->state.raceCompleted) {
            finishManualDrive(
                    QStringLiteral("Manual drive complete"), true);
            break;
        }
        if (manualRuntime_->state.raceGivenUp) {
            finishManualDrive(
                    QStringLiteral("Manual drive ended: the map gave up this run"), true);
            break;
        }
    }
    if (changed) {
        updatePose();
        emit timelineChanged();
        emit timeChanged();
    }
    return changed;
}

bool RaceViewerController::replaceManualInputs() {
    if (manualRuntime_ == nullptr) {
        return false;
    }
    std::vector<PhysicsSandboxInputEvent> inputs =
            effectiveManualInputs();
    auto replaced =
            manualRuntime_->sandbox.ReplaceInputs(std::move(inputs));
    if (!replaced) {
        setStatusText(
                QStringLiteral("Manual drive failed: %1")
                        .arg(SandboxErrorText(replaced.Error())));
        return false;
    }
    return true;
}

void RaceViewerController::appendHeldManualInputs(std::int32_t timeMs) {
    if (manualRuntime_ == nullptr) {
        return;
    }
    if (gamepadSteering_ != 0 && !manualLeft_ && !manualRight_) {
        manualRuntime_->driverInputs.push_back(ManualAnalogInputEvent(
                timeMs, PhysicsSandboxInputAction::Steer, gamepadSteering_));
    }
    const std::array<std::pair<bool, PhysicsSandboxInputAction>, 4> held{{
            {manualLeft_, PhysicsSandboxInputAction::SteerLeft},
            {manualRight_, PhysicsSandboxInputAction::SteerRight},
            {manualAccelerate_, PhysicsSandboxInputAction::Accelerate},
            {manualBrake_, PhysicsSandboxInputAction::Brake},
    }};
    for (const auto &[active, action] : held) {
        if (active) {
            manualRuntime_->driverInputs.push_back(
                    ManualSwitchEvent(timeMs, action, true));
        }
    }
}

void RaceViewerController::finishManualDrive(
        const QString &status,
        bool releaseInputs) {
    (void)releaseInputs;
    if (!manualDriving_) {
        return;
    }
    pause();
    endLive();
    setStatusText(status);
}

void RaceViewerController::resetManualInputState() {
    const bool changed = manualLeft_ || manualRight_ ||
            manualAccelerate_ || manualBrake_;
    manualLeft_ = false;
    manualRight_ = false;
    manualAccelerate_ = false;
    manualBrake_ = false;
    keyboardAccelerate_ = keyboardBrake_ = false;
    gamepadAccelerate_ = gamepadBrake_ = false;
    gamepadSteering_ = appliedAnalogSteering_ = 0;
    if (changed) {
        emit manualInputChanged();
    }
}

void RaceViewerController::resetManualTakeoverState() {
    const bool changed = manualTakeover_ ||
            steeringTakeoverTimeMs_.has_value() ||
            longitudinalTakeoverTimeMs_.has_value();
    manualTakeover_ = false;
    takeoverSourceInputs_.clear();
    takeoverSourceRunId_.clear();
    steeringTakeoverTimeMs_.reset();
    longitudinalTakeoverTimeMs_.reset();
    manualDriveStartTick_ = 0;
    if (changed) {
        emit manualInputChanged();
    }
}

void RaceViewerController::setPlaying(bool value) {
    if (playing_ == value) {
        return;
    }
    playing_ = value;
    emit playbackChanged();
}

std::vector<RaceViewerFrame> SimulateRunFrames(const QString &packsDirectory, const QString &scenarioPath,
                                               std::optional<std::uint32_t> validationSeed,
                                               const QString &inputScript, std::uint64_t limitMs,
                                               QString *mapKey, QString *error) {
    ComparisonBuild build = BuildScriptRun(packsDirectory, scenarioPath, validationSeed, inputScript, limitMs);
    if (mapKey != nullptr) *mapKey = build.mapKey;
    if (error != nullptr) *error = build.error;
    return std::move(build.frames);
}

}  // namespace forevertas::viewer
