#ifndef FOREVERTAS_VIEWER_RACE_VIEWER_CONTROLLER_H
#define FOREVERTAS_VIEWER_RACE_VIEWER_CONTROLLER_H
#include "jump_history.h"

#include "physics_backend.h"
#include "searches/search_algorithm.h"
#include "viewer/car_instancing.h"
#include "viewer/race_geometry.h"
#include "viewer/moving_blocks.h"
#include "viewer/recorded_frames.h"
#include "viewer/simulation_debugger_model.h"
#include "viewer/track_wire.h"
#include "viewer/whiteboard_model.h"
#include "viewer/camera_clip_planes.h"
#include "viewer/gamepad_input.h"

#include <QExplicitlySharedDataPointer>
#include <QElapsedTimer>
#include <QObject>
#include <QQuaternion>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVector2D>
#include <QVector3D>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <map>
#include <optional>
#include <vector>

class QThread;

namespace forevertas {
class CarTriggerDistances;
}
namespace forevertas::app {
struct SearchCompletion;
struct ReplayEventSnapshot;
struct LocalPlayedCheckpointPair;
}

#include <functional>

namespace forevertas::viewer {
struct LocalComparisonHistoryEdge;

class ManualDriveRuntime;
class RaceCameraResources;
class RaceCameraRuntime;

// The wheels' collision shapes on the car's body.
struct RaceViewerWheelShapes : QSharedData {
    explicit RaceViewerWheelShapes(const std::array<forevervalidator::experimental::PhysicsSandboxWheelShape, 4> &shapes)
        : values(shapes) {}
    std::array<forevervalidator::experimental::PhysicsSandboxWheelShape, 4> values;
};

struct RaceViewerFrame {
    std::int64_t timeMs = 0;
    QVector3D position{};
    QQuaternion rotation{};
    float accelerate = 0.0f;
    float brake = 0.0f;
    float steering = 0.0f;
    std::uint32_t checkpointsCollected = 0u;
    std::uint32_t checkpointsTotal = 0u;
    std::uint32_t completedLaps = 0u;
    std::uint32_t totalLaps = 1u;
    bool raceCompleted = false;
    std::optional<std::uint32_t> finishTimeMs;
    QVector3D linearSpeed{};
    float signedSpeed = 0.0f;
    float turbo = 0.0f;
    float cameraFlightTransition = 0.0f;
    bool burning = false;
    bool gearChanged = false;
    std::array<bool, 4> wheelContact{{true, true, true, true}};
    std::array<bool, 4> wheelHasSurface{{true, true, true, true}};
    QVector3D cameraSupportUp{0.0f, 1.0f, 0.0f};
    std::optional<std::uint32_t> stuntsScore;
    // The rest of what the conditions' language reads (the telemetry and
    // the condition preview read the run as a search would).
    QVector3D angularSpeed{};
    QVector3D localSpeed{};
    float rpm = 0.0f;
    float turningRate = 0.0f;
    float turboBoostFactor = 0.0f;
    std::int32_t gear = 0;
    std::uint32_t turboType = 0u;
    bool freeWheeling = false;
    bool lateralContact = false;
    bool sliding = false;
    std::array<bool, 4> wheelSliding{};
    std::uint8_t burnoutPhase = 0u;
    std::array<std::uint16_t, 4> wheelSurface{};
    // Only in runs simulated here: a search's improvements don't have them,
    // and thousands of ticks of those are kept.
    QExplicitlySharedDataPointer<const RaceViewerWheelShapes> wheelShapes{};
    // Preserve native tick orientation for signed body-rate telemetry. The
    // display quaternion is normalized and is not the scorer's raw basis.
    std::array<forevervalidator::Vector3,3> bodyAxes{};
    // How many times as large as usual the car is: a TMUnlimiter map can
    // change it during the race.
    QVector3D carSize{1.0f, 1.0f, 1.0f};   // along its x, y and z
    // Which car it is: 0 the race's own, else one that the map put in its
    // place (RaceViewerController::cars).
    std::uint32_t carNumber = 0u;
    // The clock that the map's moving blocks are placed by.
    std::uint32_t blockClockMs = 0u;
};

// A frame as the conditions' language reads a tick.
forevervalidator::experimental::PhysicsSandboxStateView ConditionStateOf(const RaceViewerFrame &frame);

struct RaceViewerSplit {
    std::uint32_t index = 0u;
    std::int64_t timeMs = 0;
    bool isFinish = false;
    bool hasRecordedFinishTime = false;
};

struct RaceViewerInputSample {
    float accelerate = 0.0f;
    float brake = 0.0f;
    float steering = 0.0f;
};

struct RaceViewerRun {
    QString id;
    QString name;
    std::vector<RaceViewerFrame> frames;
    std::vector<SandboxInputEvent> inputs;
    QVector3D position{};
    QQuaternion rotation{};
    std::vector<RaceViewerSplit> checkpointSplits;
    std::shared_ptr<ManualDriveRuntime> runtime;
    // Attempts (a race driven from a takeover): their number (0 for other
    // runs), the first driven input's time and the line taken over.
    int attemptNumber = 0;
    std::optional<std::int32_t> takeoverTimeMs;
    QString sourceRunId;
    // The car's size at the pose, and which car it is.
    QVector3D carSize{1.0f, 1.0f, 1.0f};   // along its x, y and z
    std::uint32_t carNumber = 0u;
};

// Another tab's run on the same map, shown as a ghost car (docs/TABS.md).
struct RaceViewerGhost {
    QString id;
    QString name;
    std::vector<RaceViewerFrame> frames;
};

// An input script's run on a map (a replay's or a Challenge.Gbx, with the
// seed a rebuilt map needs), simulated as the comparison car is: a frame a
// tick until the finish, or a few seconds after the last input, or limitMs.
// Empty with *error set when it cannot be. Blocking: off the UI thread.
std::vector<RaceViewerFrame> SimulateRunFrames(const QString &packsDirectory, const QString &scenarioPath,
                                               std::optional<std::uint32_t> validationSeed,
                                               const QString &inputScript, std::uint64_t limitMs,
                                               QString *mapKey = nullptr, QString *error = nullptr);

struct RaceViewerMeshBuffers {
    QByteArray filled;
    QByteArray wire;
    // the wire's lines, two indices each (the track's: its points shared, with their colours)
    QByteArray wireIndices;
    QVector3D boundsMin{};
    QVector3D boundsMax{};
};

// A part of the track that one of the scene's block motions moves.
struct MovingTrackMesh {
    std::size_t motion = 0u;
    RaceViewerMeshBuffers mesh;
    std::vector<bool> passable;   // as RaceViewerLoadResult::trackPassable
};

struct RaceViewerLoadResult {
    std::uint64_t sourceEpoch = 0;
    QString error;
    QString packsDirectory;
    QString replayPath;
    std::optional<std::uint32_t> validationSeed;
    QString mapKey;
    QString lookKey;
    QString mapName;
    QString mapNote;
    bool filesMissing = false;   // blocks or textures that players made, not found
    RaceViewerMeshBuffers track;
    // Each car's shapes (RaceViewerController::cars).
    QVariantList cars;
    std::vector<std::vector<forevervalidator::experimental::PhysicsSandboxEllipsoid>>
            carShapes;
    std::vector<float> engineRevsMaximum;   // each car's
    std::vector<forevervalidator::experimental::PhysicsSandboxCheckpointTrigger>
            checkpointTriggers;
    std::uint32_t checkpointsPerLap = 0u;
    std::uint32_t laps = 1u;
    std::shared_ptr<const CarTriggerDistances> carTriggerDistances;
    std::int64_t triangleCount = 0;
    // per triangle of the track (blocks' helpers are not among them): one the
    // car can't rest on (NotCollidable: it passes through)
    std::vector<bool> trackPassable;
    // a Stadium map (the huge sphere around the stadium is among its triangles)
    bool stadium = false;
    int mapWorld = 0;          // FTRM_WORLD_*: what the map is built as
    RecordedFrames recordedFrames;
    // The map's blocks that move: their meshes apart from the track's, where
    // the map places them, and the scene's motions.
    std::vector<MovingTrackMesh> movingTrack;
    forevervalidator::experimental::PhysicsSandboxSceneView movingBlocks;
    // The file the render module reads the map from: the replay or challenge
    // itself, or the player's own map file when only that one has all of it.
    QString mapFile;
    std::shared_ptr<ManualDriveRuntime> manualRuntime;
    // the input preview's own simulation, ready (a copy of the map's)
    std::shared_ptr<ManualDriveRuntime> previewRuntime;
    std::shared_ptr<const RaceCameraResources> cameraResources;
    PhysicsBackend backend = PhysicsBackend::OptimizedCpu;
    // The map as every viewer showing it shares it (kept while one does).
    std::shared_ptr<const void> sharedScene;
    // the replay's or challenge's bytes the map was loaded from
    std::shared_ptr<const forevervalidator::AssetBytes> file;
};

struct RaceViewerInputPreviewResult {
    QString error;
    std::shared_ptr<ManualDriveRuntime> runtime;
    std::vector<RaceViewerFrame> frames;
    std::vector<SandboxInputEvent> inputs;
    TrajectoryMeshBuffers mesh;
    bool canceled = false;
};

// Tabs on the same map share it as it was first loaded. When blocks or
// textures of `replayPath`'s map were not found then, the next viewer that
// loads it reads it again: the player may have added their files since.
void ReadMapAgainIfFilesWereMissing(const QString &replayPath);

class RaceViewerController final : public QObject {
    Q_OBJECT

    Q_PROPERTY(QQuick3DGeometry *trackFilledGeometry READ
                       trackFilledGeometry CONSTANT)
    Q_PROPERTY(QQuick3DGeometry *trackWireGeometry READ
                       trackWireGeometry CONSTANT)
    // [{filled, wire, place}]: the track's parts that move (MovingBlockPlace).
    Q_PROPERTY(QVariantList movingTrackParts READ movingTrackParts NOTIFY stateChanged)
    // The Wireframe view shows: its lines are made (off the window's thread)
    // while it does, for each map loaded, and only then.
    Q_PROPERTY(bool wireframeShown READ wireframeShown WRITE setWireframeShown
                       NOTIFY wireframeShownChanged)
    // The Wireframe view draws the huge sphere around the stadium (its
    // triangles of more than 2 km; Stadium maps).
    Q_PROPERTY(bool stadiumSphereShown READ stadiumSphereShown WRITE setStadiumSphereShown
                       NOTIFY stadiumSphereShownChanged)
    // The map loaded is a Stadium map.
    Q_PROPERTY(bool stadium READ stadium NOTIFY sceneChanged)
    // The replay loaded was driven with TMUnlimiter running, and the map is
    // built as the mod builds it (physics and view alike).
    Q_PROPERTY(bool mapBuiltAsWithTMUnlimiter READ mapBuiltAsWithTMUnlimiter NOTIFY stateChanged)
    // FTRM_WORLD_*, for the In-game module
    Q_PROPERTY(int mapWorld READ mapWorld NOTIFY stateChanged)
    Q_PROPERTY(forevertas::viewer::RecordedFrames recordedFrames READ recordedFrames NOTIFY stateChanged)
    Q_PROPERTY(QString mapFile READ mapFile NOTIFY stateChanged)
    Q_PROPERTY(QQuick3DGeometry *ellipsoidFilledGeometry READ
                       ellipsoidFilledGeometry CONSTANT)
    Q_PROPERTY(QQuick3DGeometry *selectedEllipsoidFilledGeometry READ
                       selectedEllipsoidFilledGeometry NOTIFY selectedRunChanged)
    Q_PROPERTY(QVariantList ellipsoidFilledGeometries READ
                       ellipsoidFilledGeometries CONSTANT)
    Q_PROPERTY(QQuick3DGeometry *ellipsoidWireGeometry READ
                       ellipsoidWireGeometry CONSTANT)
    Q_PROPERTY(QVariantList carEllipsoids READ carEllipsoids NOTIFY
                       sceneChanged)
    // The shapes of every car that can be in a race on this map, each a list
    // like carEllipsoids: the race's own, then those the map can put in its
    // place.
    Q_PROPERTY(QVariantList cars READ cars NOTIFY sceneChanged)
    // Checkpoint and finish triggers: slot, finish, center, top.
    Q_PROPERTY(QVariantList checkpointTriggers READ checkpointTriggers NOTIFY
                       sceneChanged)
    Q_PROPERTY(QVariantList trajectoryPaths READ trajectoryPaths NOTIFY
                       trajectoriesChanged)
    Q_PROPERTY(quint64 visualStyleRevision READ visualStyleRevision NOTIFY
                       visualStylesChanged)
    Q_PROPERTY(qint64 trajectoryCount READ trajectoryCount NOTIFY
                       trajectoriesChanged)
    Q_PROPERTY(QString previewInputScript READ previewInputScript WRITE
                       setPreviewInputScript NOTIFY previewInputScriptChanged)
    Q_PROPERTY(bool previewingHistory READ previewingHistory WRITE setPreviewingHistory
                       NOTIFY previewingHistoryChanged)
    Q_PROPERTY(qint64 simulationHorizonMs READ simulationHorizonMs WRITE
                       setSimulationHorizonMs NOTIFY simulationHorizonMsChanged)
    Q_PROPERTY(QVariantList runOptions READ runOptions NOTIFY runsChanged)
    Q_PROPERTY(QVariantList runPoses READ runPoses NOTIFY poseChanged)
    Q_PROPERTY(QQuick3DInstancing *improvementCars READ improvementCars CONSTANT)
    Q_PROPERTY(int improvementCarCount READ improvementCarCount
                       NOTIFY trajectoriesChanged)
    Q_PROPERTY(qint64 runCount READ runCount NOTIFY runsChanged)
    // The comparison car: another replay's run on this map, shown as a car
    // of its own beside the runs ("" when there is none).
    Q_PROPERTY(QString comparisonName READ comparisonName NOTIFY comparisonChanged)
    Q_PROPERTY(bool comparisonLoading READ comparisonLoading NOTIFY comparisonChanged)
    // Display shift for the ghost, not a change to the replay's clock.
    Q_PROPERTY(qint64 comparisonOffsetMs READ comparisonOffsetMs WRITE setComparisonOffsetMs
                       NOTIFY comparisonOffsetChanged)
    Q_PROPERTY(qint64 comparisonOffsetLimitMs READ comparisonOffsetLimitMs CONSTANT)
    Q_PROPERTY(QString selectedRunId READ selectedRunId WRITE setSelectedRunId
                       NOTIFY selectedRunChanged)
    Q_PROPERTY(int selectedRunIndex READ selectedRunIndex NOTIFY
                       selectedRunChanged)
    // The selected car's color and style follow the line it was driven
    // from: the race being driven and its attempts look like that line.
    Q_PROPERTY(int selectedRunColorIndex READ selectedRunColorIndex NOTIFY
                       selectedRunChanged)
    Q_PROPERTY(QString selectedRunStyleId READ selectedRunStyleId NOTIFY
                       selectedRunChanged)
    Q_PROPERTY(QVector3D carPosition READ carPosition NOTIFY poseChanged)
    Q_PROPERTY(QQuaternion carRotation READ carRotation NOTIFY poseChanged)
    // How many times as large as usual the selected run's car is.
    Q_PROPERTY(QVector3D carSize READ carSize NOTIFY poseChanged)
    // Which of the cars it is.
    Q_PROPERTY(int carNumber READ carNumber NOTIFY poseChanged)
    Q_PROPERTY(QVector3D carVelocity READ carVelocity NOTIFY poseChanged)
    Q_PROPERTY(QVector3D carHeading READ carHeading NOTIFY poseChanged)
    // The gauges: the selected run's car at the time shown, its speed in
    // whole km/h, its gear (R in reverse), and its revs as a share of the
    // engine's top (0..1).
    Q_PROPERTY(int carSpeedKmh READ carSpeedKmh NOTIFY poseChanged)
    Q_PROPERTY(QString carGear READ carGear NOTIFY poseChanged)
    Q_PROPERTY(int carRevs READ carRevs NOTIFY poseChanged)
    Q_PROPERTY(double carRevsShare READ carRevsShare NOTIFY poseChanged)
    Q_PROPERTY(int cameraPreset READ cameraPreset WRITE setCameraPreset NOTIFY
                       cameraPresetChanged)
    Q_PROPERTY(bool carCameraAvailable READ carCameraAvailable NOTIFY
                       cameraChanged)
    // the car cameras (1, 2, 3) this map's car has
    Q_PROPERTY(QVariantList carCameras READ carCameras NOTIFY cameraChanged)
    Q_PROPERTY(QVector3D carCameraPosition READ carCameraPosition NOTIFY
                       cameraChanged)
    Q_PROPERTY(QQuaternion carCameraRotation READ carCameraRotation NOTIFY
                       cameraChanged)
    Q_PROPERTY(QVector3D carCameraTarget READ carCameraTarget NOTIFY
                       cameraChanged)
    Q_PROPERTY(double carCameraFieldOfView READ carCameraFieldOfView NOTIFY
                       cameraChanged)
    Q_PROPERTY(bool hideSelectedCar READ hideSelectedCar NOTIFY cameraChanged)
    Q_PROPERTY(QString telemetryScript READ telemetryScript WRITE
                       setTelemetryScript NOTIFY telemetryScriptChanged)
    Q_PROPERTY(QString defaultTelemetryScript READ defaultTelemetryScript
                       CONSTANT)
    Q_PROPERTY(qint64 durationMs READ durationMs NOTIFY timelineChanged)
    Q_PROPERTY(qint64 timeMs READ timeMs WRITE setTimeMs NOTIFY timeChanged)
    // The race time shown, fractions of a millisecond included (timeMs is
    // its whole milliseconds): cars and cameras blend between ticks.
    Q_PROPERTY(double presentationTimeMs READ presentationTimeMs NOTIFY timeChanged)
    Q_PROPERTY(qint64 currentTick READ currentTick WRITE setCurrentTick NOTIFY
                       timeChanged)
    Q_PROPERTY(qint64 tickCount READ tickCount NOTIFY timelineChanged)
    Q_PROPERTY(int tickDurationMs READ tickDurationMs CONSTANT)
    Q_PROPERTY(QString timeText READ timeText NOTIFY timeChanged)
    // The shown run's checkpoints and finish, in the order it takes them, for
    // a target's checkpoint choice: [{label, timeMs, finish, index, lap,
    // laps}] (index and lap as the Checkpoint time target counts them). The
    // finish is always there (timeMs -1 when the run doesn't finish).
    Q_PROPERTY(QVariantList checkpointChoices READ checkpointChoices NOTIFY timelineChanged)
    Q_PROPERTY(QVariantList checkpointSplits READ checkpointSplits NOTIFY
                       timeChanged)
    Q_PROPERTY(QVariantList previewSplitRows READ previewSplitRows NOTIFY previewSplitRowsChanged)
    Q_PROPERTY(bool previewSplitsEnabled READ previewSplitsEnabled WRITE setPreviewSplitsEnabled NOTIFY previewSplitsEnabledChanged)
    Q_PROPERTY(bool previewHasComparison READ previewHasComparison NOTIFY previewSplitRowsChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playbackChanged)
    Q_PROPERTY(bool takeOverOnInput READ takeOverOnInput WRITE
                       setTakeOverOnInput NOTIFY takeOverOnInputChanged)
    // The race clock's speed for playing, driving and rewinding (1: real
    // time).
    Q_PROPERTY(double playbackSpeed READ playbackSpeed WRITE setPlaybackSpeed
                       NOTIFY playbackSpeedChanged)
    Q_PROPERTY(bool rewinding READ rewinding NOTIFY playbackChanged)
    // Each takeover's race, newest first (the one being driven too): id,
    // name, takeoverMs, endMs, checkpoints, finished, finishTimeMs, live.
    Q_PROPERTY(QVariantList attempts READ attempts NOTIFY attemptsChanged)
    Q_PROPERTY(int savestateCount READ savestateCount WRITE setSavestateCount
                       NOTIFY savestatesChanged)
    // Per slot: saved (bool), timeMs, driving (bool).
    Q_PROPERTY(QVariantList savestates READ savestates NOTIFY
                       savestatesChanged)
    Q_PROPERTY(bool manualDriving READ manualDriving NOTIFY
                       manualDrivingChanged)
    Q_PROPERTY(forevertas::viewer::GamepadInput* gamepad READ gamepad CONSTANT)
    Q_PROPERTY(bool manualSteeringTakenOver READ manualSteeringTakenOver NOTIFY
                       manualInputChanged)
    Q_PROPERTY(bool manualLongitudinalTakenOver READ
                       manualLongitudinalTakenOver NOTIFY manualInputChanged)
    Q_PROPERTY(bool manualLeft READ manualLeft NOTIFY manualInputChanged)
    Q_PROPERTY(bool manualRight READ manualRight NOTIFY manualInputChanged)
    Q_PROPERTY(bool manualAccelerate READ manualAccelerate NOTIFY
                       manualInputChanged)
    Q_PROPERTY(bool manualBrake READ manualBrake NOTIFY manualInputChanged)
    Q_PROPERTY(bool canCopyCurrentInputs READ canCopyCurrentInputs NOTIFY
                       timelineChanged)
    Q_PROPERTY(bool loaded READ loaded NOTIFY stateChanged)
    Q_PROPERTY(QString loadedReplayPath READ loadedReplayPath NOTIFY
                       stateChanged)
    Q_PROPERTY(QString loadedPacksDirectory READ loadedPacksDirectory NOTIFY
                       stateChanged)
    // The map loaded (MapIdentity's key), empty before.
    Q_PROPERTY(QString loadedMapKey READ loadedMapKey NOTIFY stateChanged)
    // What the map loaded holds of the TMUnlimiter mod that is not simulated.
    Q_PROPERTY(QString mapNote READ mapNote NOTIFY stateChanged)
    // Whether the replay loaded is valid (app/replay_verdict.h): a few words and a sentence, empty for a map.
    Q_PROPERTY(QString replayVerdictLabel READ replayVerdictLabel NOTIFY replayVerdictChanged)
    Q_PROPERTY(QString replayVerdictText READ replayVerdictText NOTIFY replayVerdictChanged)
    // what the map looks like (MapLookKey): the views keep it loaded under this
    Q_PROPERTY(QString loadedLookKey READ loadedLookKey NOTIFY stateChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY stateChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY stateChanged)
    // Plain explanation of the failure in statusText; empty otherwise.
    Q_PROPERTY(QVariantMap statusFailure READ statusFailure NOTIFY stateChanged)
    Q_PROPERTY(qint64 triangleCount READ triangleCount NOTIFY sceneChanged)
    Q_PROPERTY(qint64 shadowCount READ shadowCount NOTIFY sceneChanged)
    Q_PROPERTY(qint64 ellipsoidCount READ ellipsoidCount NOTIFY sceneChanged)
    Q_PROPERTY(double sceneRadius READ sceneRadius NOTIFY sceneChanged)
    Q_PROPERTY(QVector3D sceneBoundsMin READ sceneBoundsMin NOTIFY sceneChanged)
    Q_PROPERTY(QVector3D sceneBoundsMax READ sceneBoundsMax NOTIFY sceneChanged)
    Q_PROPERTY(forevertas::viewer::WhiteboardModel *whiteboard READ
                       whiteboard CONSTANT)
    Q_PROPERTY(forevertas::viewer::SimulationDebuggerModel *simulationDebugger READ
                       simulationDebugger CONSTANT)
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)

public:
    explicit RaceViewerController(QObject *parent = nullptr);
    ~RaceViewerController() override;

    QQuick3DGeometry *trackFilledGeometry();
    QQuick3DGeometry *trackWireGeometry();
    // The map's wire for the In-game view (track_wire.h).
    std::shared_ptr<const TrackWire> trackWire() const;
    QVariantList movingTrackParts() const;
    bool wireframeShown() const { return wireframeShown_; }
    void setWireframeShown(bool value);
    bool stadiumSphereShown() const { return stadiumSphereShown_; }
    bool stadium() const { return stadium_; }
    bool mapBuiltAsWithTMUnlimiter() const { return mapWorld_ != 0; }
    int mapWorld() const { return mapWorld_; }
    RecordedFrames recordedFrames() const { return recordedFrames_; }
    QString mapFile() const { return mapFile_; }
    void setStadiumSphereShown(bool value);
    QQuick3DGeometry *ellipsoidFilledGeometry();
    QQuick3DGeometry *selectedEllipsoidFilledGeometry();
    QVariantList ellipsoidFilledGeometries() const;
    QQuick3DGeometry *ellipsoidWireGeometry();
    WhiteboardModel *whiteboard();
    SimulationDebuggerModel *simulationDebugger();
    QVariantList carEllipsoids() const;
    QVariantList cars() const;
    QVariantList checkpointTriggers() const;
    // The selected run's whole input timeline, in race time order.
    std::vector<SandboxInputEvent> selectedRunInputs() const;
    // An input script's events as the loaded map plays them (its fixed
    // inputs, steering keys as analog); none without a map or when it does
    // not read.
    std::vector<SandboxInputEvent> scriptInputEvents(const QString &script) const;
    // The car's distance to the finish ("finish") or a checkpoint slot (any
    // checkpoint when negative), as the Distance target measures it.
    Q_INVOKABLE double distanceToTrigger(const QString &target, int slot,
                                         const QVector3D &position,
                                         const QQuaternion &rotation) const;
    // With the car and the blocks as they are at a tick of a run.
    // Of any checkpoint (slot -1): without those taken, unless all are; nearest gets the slot of the one it is.
    double distanceToTrigger(const QString &target, int slot, const RaceViewerFrame &frame,
                             const std::vector<std::uint32_t> &taken = {}, std::uint32_t *nearest = nullptr) const;
    // The height the car's position takes, at the same x, z and rotation,
    // when it is lowered (or raised out of the ground) until one of its
    // collision shapes rests on the map: NaN with no ground under it.
    Q_INVOKABLE QVariantList collisionVerticesAtRay(const QVector3D &origin,
                                                   const QVector3D &direction) const;
    Q_INVOKABLE double groundHeightUnder(const QVector3D &position, const QQuaternion &rotation) const;
    QVariantList trajectoryPaths() const;
    quint64 visualStyleRevision() const;
    Q_INVOKABLE QVariantMap visualStyle(const QString &id) const;
    // A look as drawn: the saved one over `defaults` ({visible,
    // throughBlocks, color, width, opacity, linePattern}; unset: visible,
    // not through blocks, width 2, opacity 1, solid). QML passes
    // visualStyleRevision so its bindings follow the looks.
    Q_INVOKABLE QVariantMap visualStyleOr(const QString &id, const QVariantMap &defaults,
                                          quint64 revision = 0) const;
    Q_INVOKABLE void setVisualStyle(const QString &id,
                                   const QString &property,
                                   const QVariant &value);
    qint64 trajectoryCount() const;
    QString previewInputScript() const;
    bool previewingHistory() const;
    qint64 simulationHorizonMs() const;
    QVariantList runOptions() const;
    QVariantList runPoses() const;
    QQuick3DInstancing *improvementCars() { return &improvementCars_; }
    int improvementCarCount() const { return static_cast<int>(improvementPreviews_.size()); }
    qint64 runCount() const;
    QString selectedRunId() const;
    int selectedRunIndex() const;
    int selectedRunColorIndex() const;
    QString selectedRunStyleId() const;
    QVector3D carPosition() const;
    QQuaternion carRotation() const;
    QVector3D carSize() const;
    // The shapes of a car (one of `cars`) that is `size` times as large.
    Q_INVOKABLE static QVariantList carShapes(QVariantList shapes, const QVector3D &size);
    int carNumber() const;
    QVector3D carVelocity() const;
    QVector3D carHeading() const;
    int carSpeedKmh() const;
    QString carGear() const;
    int carRevs() const;
    double carRevsShare() const;
    // The selected run for the target overlays (EvaluationOverlay.qml),
    // without handing JavaScript every frame (runs reach hundreds of
    // thousands; a loop over them per mouse move froze the window): its
    // time span ([first, last] ms; [] without frames), the sample at a time
    // ({timeMs, position, stuntsScore}, between frames interpolated; null
    // outside the span), its frames in [minimum, maximum] and the first after
    // (what crosses `maximum`) ({timeMs,
    // position, rotation, velocity, checkpointsCollected, raceCompleted,
    // finishTimeMs?, stuntsScore?}), when it finished (-1: it did not).
    Q_INVOKABLE QVariantList selectedRunTimeSpan() const;
    // (for C++ readers: none without a selected run)
    const std::vector<RaceViewerFrame> &selectedRunFrames() const;
    Q_INVOKABLE QVariant selectedRunSampleAt(double timeMs) const;
    Q_INVOKABLE QVariantList selectedRunSamples(double minimum, double maximum) const;
    Q_INVOKABLE double selectedRunFinishTime() const;
    // The selected run seen from a camera (unscaled, vertical field of view;
    // points nearer than clipNear hidden): its frames in [minimum, maximum]
    // as screen paths (a hidden frame breaks one; points within half a
    // pixel of the last merged), and the point along them nearest
    // `position`: {time (ms, on the 10 ms grid; -1: none), distance (px)}.
    Q_INVOKABLE QVariantList projectedSelectedRunPaths(
            const QVector3D &cameraPosition, const QQuaternion &cameraRotation,
            double fieldOfView, double width, double height, double clipNear,
            double minimum, double maximum) const;
    Q_INVOKABLE QVariantMap nearestProjectedSelectedRunSample(
            const QVector3D &cameraPosition, const QQuaternion &cameraRotation,
            double fieldOfView, double width, double height, double clipNear,
            const QPointF &position, double minimum, double maximum) const;
    Q_INVOKABLE QQuick3DGeometry *timeRangeGeometry(
            const QString &id, const QString &runId,
            qint64 minimumMs, qint64 maximumMs, bool dashed);
    Q_INVOKABLE QQuick3DGeometry *visualLineGeometry(
            const QString &id, const QVariantList &points, bool closed);
    Q_INVOKABLE QVariantMap conditionPreview(const QString &script) const;
    int cameraPreset() const;
    bool carCameraAvailable() const;
    QVariantList carCameras() const;
    QVector3D carCameraPosition() const;
    QQuaternion carCameraRotation() const;
    QVector3D carCameraTarget() const;
    double carCameraFieldOfView() const;
    bool hideSelectedCar() const;
    QString telemetryScript() const;
    QString defaultTelemetryScript() const;
    qint64 durationMs() const;
    qint64 timelineSeekLimitMs() const;
    qint64 timeMs() const;
    qint64 currentTick() const;
    qint64 tickCount() const;
    int tickDurationMs() const;
    QString timeText() const;
    QVariantList checkpointSplits() const;
    QVariantList previewSplitRows() const;
    bool previewSplitsEnabled() const;
    void setPreviewSplitsEnabled(bool enabled);
    bool previewHasComparison() const;
    // Every checkpoint and the finish of the shown run, in order (ms).
    std::vector<std::int64_t> checkpointTimesMs() const;
    QVariantList checkpointChoices() const;
    bool playing() const;
    bool takeOverOnInput() const;
    double playbackSpeed() const;
    double presentationTimeMs() const;
    bool rewinding() const;
    QVariantList attempts() const;
    int savestateCount() const;
    QVariantList savestates() const;
    bool manualDriving() const;
    bool manualSteeringTakenOver() const;
    bool manualLongitudinalTakenOver() const;
    bool manualLeft() const;
    bool manualRight() const;
    bool manualAccelerate() const;
    bool manualBrake() const;
    bool canCopyCurrentInputs() const;
    bool loaded() const;
    QString loadedReplayPath() const { return loadedReplayPath_; }
    QString loadedPacksDirectory() const { return loadedPacksDirectory_; }
    QString loadedMapName() const { return loadedMapName_; }
    QString mapNote() const { return mapNote_; }
    QString replayVerdictLabel() const;
    QString replayVerdictText() const;
    // The loaded scenario's start (what loading it into a sandbox returns), for answers about the map.
    const std::optional<forevervalidator::experimental::PhysicsSandboxStateView> &loadedStartView() const {
        return loadedStartView_;
    }
    bool loading() const;
    QString statusText() const;
    QVariantMap statusFailure() const { return statusFailure_; }
    qint64 triangleCount() const;
    qint64 shadowCount() const;
    qint64 ellipsoidCount() const;
    double sceneRadius() const;
    QVector3D sceneBoundsMin() const;
    QVector3D sceneBoundsMax() const;
    RaceViewerInputSample inputSample(qint64 tick) const noexcept;
    void requestShutdown();
    bool shutdownReady() const;
    // what shutdownReady waits for, in words
    QStringList shutdownPending() const;
    static constexpr std::size_t kMaximumLiveTrajectories = 64;
    static constexpr std::size_t kMaximumLiveTrajectoryBytes = 64u * 1024u * 1024u;
    Q_INVOKABLE quint64 retainedImprovementBytes() const;
    Q_INVOKABLE quint64 pendingImprovementBytes() const;
    void beginSearchPreview(std::uint64_t searchId);
    void completeSearchPreview(std::shared_ptr<const app::SearchCompletion> completion);
    void endSearchPreview();
    void showLiveBest();
    void addSearchRun(
            const QString &packsDirectory,
            const QString &replayPath,
            const std::vector<SearchTimelineFrame> &frames);
    void addSearchRun(
            const QString &packsDirectory,
            const QString &replayPath,
            const std::vector<SearchTimelineFrame> &frames,
            const QString &backendId);
    void addSearchRun(
            const QString &packsDirectory,
            const QString &replayPath,
            const std::vector<SearchTimelineFrame> &frames,
            const std::vector<SandboxInputEvent> &inputs);
    void addSearchRun(
            const QString &packsDirectory,
            const QString &replayPath,
            const std::vector<SearchTimelineFrame> &frames,
            const std::vector<SandboxInputEvent> &inputs,
            const QString &backendId);
    void addSearchImprovement(
            const QString &packsDirectory,
            const QString &replayPath,
            const std::vector<SearchTimelineFrame> &frames,
            const QString &backendId,
            std::uint64_t searchId,
            std::uint64_t improvementNumber,
            std::uint64_t restartNumber = 0u,
            std::chrono::steady_clock::time_point generatedAt = std::chrono::steady_clock::now());
    // Not exposed to QML: previews are only cleared with the search results.
    void clearPreviewTrajectories();

public slots:
    void setTimeMs(qint64 value);
    void setCurrentTick(qint64 tick);
    void setSelectedRunId(const QString &value);
    void setPreviewInputScript(const QString &value);
    void setPreviewingHistory(bool value);
    void setSimulationHorizonMs(qint64 value);
    // Preview extent "after the last input": every run is shown to its own
    // last input plus this (ms); -1 shows them all to simulationHorizonMs.
    void setPreviewAfterInputsMs(qint64 value);
    void setTakeOverOnInput(bool value);
    void setPlaybackSpeed(double value);
    void setPresentationTime(double value);
    void setSavestateCount(int value);
    // The next slower / faster of 1/100, 1/20, 1/5, 1/2, 1, 2, 5, 20, 50.
    Q_INVOKABLE void slower();
    Q_INVOKABLE void faster();
    // A held rewind: the race runs backwards until it ends. Then, or on
    // play after a seek, a race driven past its takeover is driven on
    // from there (a new attempt); otherwise its line plays again.
    Q_INVOKABLE void beginRewind();
    Q_INVOKABLE void endRewind();
    // The key's or button's release will not come (another tab, another
    // window): stands still where it is.
    Q_INVOKABLE void cancelRewind();
    // One tick back or forward, paused (forward on a race being driven
    // steps it with the controls held).
    Q_INVOKABLE void stepTick(int delta);
    // The base inputs again from the start, playing.
    Q_INVOKABLE void restartRun();
    Q_INVOKABLE void watchAttempt(const QString &id);
    Q_INVOKABLE QString attemptScript(const QString &id) const;
    Q_INVOKABLE void saveState(int slot);
    Q_INVOKABLE void loadState(int slot);
    void setCameraPreset(int value);
    void setTelemetryScript(const QString &value);
    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void togglePlayback();
    // Goes to a place typed as it comes to mind (viewer/go_to.h: 30, 1:02.35,
    // +2, cp 3, next, finish, 50%...); "" when it went, else why not.
    Q_INVOKABLE QString goTo(const QString &text);
    void seekAndRemember(qint64 timeMs);
    qint64 previousJumpOrRewind();
public:
    // A native, not invokable, transaction. The completion runs on the owner thread
    // and may adopt the candidate exactly once after revalidating its source.
    using ComparisonReady = std::function<bool(const std::shared_ptr<LocalComparisonHistoryEdge> &)>;
    bool stageLocalComparisonInputs(const QString &script, const QString &name, const QString &document,
                                    const QString &map, ComparisonReady ready);
    bool applyLocalComparisonEdge(const std::shared_ptr<LocalComparisonHistoryEdge> &edge, bool undo);
    // C++-only local-control reads: not slots, so moc never needs their types.
    // Read a real picked-up split without navigating. With neither a number
    // nor 'next', resolve only when the selected run picked up exactly one.
    std::optional<qint64> localCheckpointTime(int number, bool next) const;
    app::ReplayEventSnapshot localReplayEventSnapshot() const;
    // Owner-thread and read-only. Returns the published full selected
    // preview generation for these exact inputs/role, not a pending rebuild.
    std::optional<quint64> localSettledInputPreviewSerial(
            const QString &exactInputs, bool historyPreview=false) const;
    app::LocalPlayedCheckpointPair localPlayedCheckpointPair(const QString &exactHistoryInputs) const;
    // Cheap identity only: no clock scan, preview change, or loading.
    std::optional<quint64> localSettledComparisonSerial() const;
    bool localHasCheckpointCollisionDistance(int checkpoint) const;
    quint64 localScenarioLoadSerial() const noexcept { return loadSerial_; }
    // Owner-thread only. Borrowed until return to the event loop.
    const std::vector<RaceViewerFrame> *localComparisonFrames(quint64 expectedSerial) const;
public slots:
    Q_INVOKABLE void jumpToStart();
    Q_INVOKABLE void jumpToEnd();
    Q_INVOKABLE void startManualDrive();
    Q_INVOKABLE void stopManualDrive();
    Q_INVOKABLE bool giveUpManualDrive();
    Q_INVOKABLE bool respawnManualDrive();
    Q_INVOKABLE bool startSimulationDebugger();
    Q_INVOKABLE void stopSimulationDebugger();
    Q_INVOKABLE void setManualInput(const QString &input, bool active);
    Q_INVOKABLE void setGamepadInput(int steering, bool accelerate, bool brake);
    GamepadInput *gamepad();
    // The tab shown (docs/TABS.md): its viewer drives the whiteboards and
    // takes the gamepad; a viewer in the background pauses and lets go.
    bool active() const { return active_; }
    void setActive(bool value);
    // The map loaded (MapIdentity's key), empty before.
    QString loadedMapKey() const { return loadedMapKey_; }
    QString loadedLookKey() const { return loadedLookKey_; }
    // The run this tab shows as a ghost in the others: its search's latest
    // best, else the best kept, else its base inputs' run.
    std::vector<RaceViewerFrame> ghostFrames() const;
    // The other tabs' runs as ghost cars (runs "ghost:<id>"), replacing the
    // last ones; none: no ghosts.
    void setGhosts(std::vector<RaceViewerGhost> ghosts);
    // A search's sample attempts (app::AttemptPreview): faint lines, each in
    // its colour, listed with the trajectories as "Sample attempts"; none
    // clears them.
    void setAttemptLines(const std::vector<std::vector<QVector3D>> &lines, const std::vector<QColor> &colors);
    // A small picture of the tab's runs (the tab's preview card): seen from
    // above, the base inputs' run ("base") and the search's latest best
    // ("best"), each at most maxPoints points as x, z, x, z..., and the
    // map's bounds ("min", "max": [x, z]).
    Q_INVOKABLE QVariantMap runOutline(int maxPoints) const;
    // A run's inputs ("best", "preview"...) as an input script, empty
    // without such a run.
    Q_INVOKABLE QString runInputScript(const QString &runId) const;
    // Any inputs' run on this map seen from above (History rows, other
    // TASes' bases), worked out off this thread on a simulation of its own:
    // inputsOutlined(key, points) follows, points as runOutline's (empty
    // when they do not run). While one runs, only the latest request waits.
    Q_INVOKABLE void outlineInputs(const QString &key, const QString &script, int maxPoints);
    Q_INVOKABLE void releaseManualInputs();
    Q_INVOKABLE QString currentInputScript() const;
    Q_INVOKABLE bool hasTrajectoryForRun(const QString &runId) const;
    Q_INVOKABLE bool trajectoryVisibleForRun(const QString &runId) const;
    Q_INVOKABLE void setTrajectoryVisibleForRun(const QString &runId,
                                                bool visible);
    Q_INVOKABLE bool hasPreviewTrajectories() const;
    // True when this map is fully loaded, however its paths are spelled.
    // Loaded with the validation seed set by setValidationSeed too.
    // Native scene-sharing identity, not a pointer exposed through QML or MCP.
    bool sharesStaticSceneWith(const RaceViewerController &other) const {
        return sharedScene_ && sharedScene_ == other.sharedScene_;
    }
    Q_INVOKABLE bool isMapLoaded(const QString &packsDirectory,
                                 const QString &replayPath) const;
    // The race's validation seed for the maps loaded from now on, when the
    // map file does not carry the run's (a map rebuilt from a run code; the
    // car's start depends on it). Unset: the file's own. The viewer's
    // simulations (preview, driving, rebuilt runs, the simulation debugger)
    // start from it.
    void setValidationSeed(std::optional<std::uint32_t> seed);
    std::optional<std::uint32_t> validationSeed() const { return validationSeed_; }
    std::optional<std::uint32_t> loadedValidationSeed() const { return loadedValidationSeed_; }
    void clearSearchResults();
    Q_INVOKABLE void refreshInputPreview();
    // Plays a replay of the loaded map (a world record, say) and shows its
    // run as the comparison car; one at a time.
    Q_INVOKABLE void loadComparison(const QString &replayPath);
    // A chooser is pinned to the current document and comparison generation,
    // not just to a map name (a later tab or a reload may show that same map).
    Q_INVOKABLE QString comparisonSourceContext() const;
    void invalidateComparisonSource();
    Q_INVOKABLE bool loadComparisonInputs(const QString &script, const QString &name,
                                          const QString &context, const QString &sourceMapKey);
    Q_INVOKABLE void removeComparison();
    QString comparisonName() const;
    bool comparisonLoading() const { return comparisonThread_ != nullptr; }
    qint64 comparisonOffsetMs() const;
    qint64 comparisonOffsetLimitMs() const;
    void setComparisonOffsetMs(qint64 value);
    Q_INVOKABLE void focusInputPreview();
    // The base inputs' run shown at the same time (a drive ended, its attempt
    // kept), whatever run was watched: after an edit of the base inputs.
    void showInputPreview();
    Q_INVOKABLE void loadMap(const QString &packsDirectory,
                            const QString &replayPath);
    Q_INVOKABLE void loadMap(const QString &packsDirectory,
                            const QString &replayPath,
                            const QString &backendId);
    // Where the selected run's car is at timeMs (the diagnostics compare the
    // In-game view's car with it).
    Q_INVOKABLE QVector3D selectedRunPositionAt(double timeMs) const;
    Q_INVOKABLE QVector2D cameraClipPlanes(const QVector3D &cameraPosition,
                                           double cameraDistance) const;
    Q_INVOKABLE QString renderTelemetry(
            const QString &script,
            const QVector3D &cameraPosition) const;
    Q_INVOKABLE QString renderTelemetryWithContext(
            const QString &script,
            const QVector3D &cameraPosition,
            const QVariantMap &context,
            bool richText) const;
    Q_INVOKABLE QString telemetryScriptError(const QString &script) const;

signals:
    void replayVerdictChanged();
    void wireframeShownChanged();
    // trackWire(): made, or another map's
    void trackWireChanged();
    void stadiumSphereShownChanged();
    void sceneChanged();
    void poseChanged();
    void timelineChanged();
    void timeChanged();
    void previewSplitRowsChanged();
    void previewSplitsEnabledChanged();
    void playbackChanged();
    void takeOverOnInputChanged();
    void playbackSpeedChanged();
    void attemptsChanged();
    void savestatesChanged();
    void manualDrivingChanged();
    void manualInputChanged();
    void stateChanged();
    void runsChanged();
    void selectedRunChanged();
    void trajectoriesChanged();
    void inputsOutlined(const QString &key, const QVariantList &points);
    void visualStylesChanged();
    void previewInputScriptChanged();
    void previewingHistoryChanged();
    void simulationHorizonMsChanged();
    void cameraPresetChanged();
    void cameraChanged();
    void telemetryScriptChanged();
    void comparisonChanged();
    void comparisonOffsetChanged();
    void activeChanged();

private:
    struct PreviewSplitWork;
    const RaceViewerRun *previewComparisonRun() const;
    void schedulePreviewSplits();
    void launchPreviewSplits();
    void notifyPreviewSplitRows(bool force);
    std::unique_ptr<PreviewSplitWork> previewSplitWork_;

    void applySearchRun(const QString &packsDirectory, const QString &replayPath,
                        const std::vector<SearchTimelineFrame> &frames,
                        const std::vector<SandboxInputEvent> &inputs,
                        const QString &backendId, bool select, bool loadIfNeeded);
    // A map that cannot be read: the one loaded goes on.
    void endFailedMapLoad();
    void applyLoadResult(std::uint64_t loadSerial,
                         RaceViewerLoadResult result);
    void beginMapLoad(const QString &packsDirectory,
                      const QString &replayPath,
                      PhysicsBackend backend,
                      std::optional<std::uint32_t> validationSeed);
    void applyPendingRunIfReady();
    bool applyPendingImprovementsIfReady();
    bool upsertImprovementPreview(
            std::uint64_t searchId,
            std::uint64_t restartNumber,
            std::uint64_t improvementNumber,
            std::vector<RaceViewerFrame> frames);
    void rebuildImprovementTrajectories(bool earlierChanged);
    void updateImprovementCars();
    void discardEmptyDebugRun();
    void updateBestTrajectory(
            const QString &name,
            const std::vector<RaceViewerFrame> &frames);
    void refreshStyledTrajectory(const QString &runId);
    void scheduleInputPreviewRebuild();
    void scheduleStoredRunRebuilds();
    void startStoredRunRebuilds();
    void cancelStoredRunRebuilds();
    void waitForStoredRunWorker();
    void waitForOutlineWorker();
    void startInputPreviewBuild();
    // `partial`: the run as far as simulated so far (more comes).
    void applyInputPreviewResult(
            std::uint64_t previewSerial,
            std::uint64_t loadSerial,
            RaceViewerInputPreviewResult result,
            bool partial = false);
    void cancelInputPreviewBuild();
    void waitForInputPreviewWorker();
    void clearInputPreview();
    bool beginManualTakeover(const QString &input, bool active);
    // Runs inputs live from tick, the race so far shown by prefix, to be
    // taken over axis by axis (sourceRunId: the line it plays).
    // rootRunId: the line under all takeovers so far; chainTakeoverMs: the
    // earliest of them (none when the race has not been driven yet).
    bool goLive(const QString &rootRunId,
                std::optional<std::int32_t> chainTakeoverMs, qint64 tick,
                std::vector<SandboxInputEvent> inputs,
                std::vector<RaceViewerFrame> prefix);
    bool goLiveFrom(const RaceViewerRun &source, qint64 tick,
                    std::vector<SandboxInputEvent> inputs,
                    std::vector<RaceViewerFrame> prefix);
    // Takes over every axis now, with the controls as held.
    bool takeAllAxes();
    // Runs the race being driven; applyHeld: with the controls held while
    // it stood still.
    void resumeLive(bool applyHeld = true);
    // Ends the race being driven: kept as an attempt when it was driven.
    // Returns the attempt's id (empty when not kept).
    QString endLive();
    // After a seek or rewind of the race being driven.
    void resolveLiveSeek();
    bool stepLive(qint64 ticks);
    void applyHeldInputs();
    std::optional<std::int32_t> liveTakeoverTimeMs() const;
    const RaceViewerRun *findRun(const QString &id) const;
    // The run whose color and style a run wears (the line under it).
    QString styleRunId(const RaceViewerRun &run) const;
    int colorIndex(const RaceViewerRun &run) const;
    bool applyManualInput(const QString &input, bool active);
    std::vector<SandboxInputEvent> inputHistoryForRun(
            const RaceViewerRun &run) const;
    std::vector<SandboxInputEvent> effectiveManualInputs() const;
    void resetManualTakeoverState();
    void upsertRun(QString id,
                   QString name,
                   std::vector<RaceViewerFrame> frames,
                   std::vector<SandboxInputEvent> inputs,
                   bool select,
                   std::shared_ptr<ManualDriveRuntime> runtime = nullptr);
    const RaceViewerRun *selectedRun() const noexcept;
    RaceViewerRun *selectedRun() noexcept;
    QQuick3DGeometry *ellipsoidFilledGeometryForRun(int runIndex);
    void refreshSelectedRun();
    void setLoading(bool value);
    void setStatusText(const QString &value);
    void setStatusFailure(const QString &stage, const QString &details,
                          const QString &statusText);
    void waitForWorker();
    void updatePose();
    void updateCarCamera();
    void advancePlayback();
    void advanceManualDrive();
    void appendSimulationDebuggerFrame(const QVariantMap &frame);
    void setPlaying(bool value);
    bool resetManualDriveSession(const QString &status,
                                 bool preserveHeldInputs = false);
    void finishManualDrive(const QString &status, bool releaseInputs);
    bool replaceManualInputs();
    void appendHeldManualInputs(std::int32_t timeMs);
    void resetManualInputState();

    RaceGeometry trackFilledGeometry_;
    RaceGeometry trackWireGeometry_;
    struct MovingTrackPart {
        std::size_t motion = 0u;
        std::vector<bool> passable;
        std::unique_ptr<RaceGeometry> filled, wire;
        std::unique_ptr<MovingBlockPlace> place;
    };
    std::vector<MovingTrackPart> movingTrack_;
    forevervalidator::experimental::PhysicsSandboxSceneView movingBlocks_;   // (its motions and clock only)
    std::uint32_t blockClockMs() const;   // at the race time shown
    void setMovingTrack(std::vector<MovingTrackMesh> meshes);
    void moveBlocks();
    std::vector<forevervalidator::experimental::PhysicsSandboxCollisionTriangle> trianglesAt(
            const forevervalidator::experimental::PhysicsSandboxCheckpointTrigger &trigger,
            std::uint32_t clockMs) const;
    template <class Visit>
    void forEachSolidTriangle(const Visit &visit) const;
    void buildTrackWire();
    bool wireframeShown_ = false;
    bool stadiumSphereShown_ = false;
    bool stadium_ = false;            // the map loaded is a Stadium map
    int mapWorld_ = 0;                // FTRM_WORLD_*: what the map loaded is built as
    RecordedFrames recordedFrames_;
    QString mapFile_;                 // the file the render module reads the map from
    std::vector<bool> trackPassable_;  // the map loaded's (RaceViewerLoadResult)
    bool trackWireMade_ = false;      // for the map loaded (or being made)
    int trackWireGeneration_ = 0;     // the latest making's number (older ones are dropped)
    bool active_ = true;
    std::vector<std::unique_ptr<RaceGeometry>>
            ellipsoidFilledGeometries_;
    RaceGeometry ellipsoidWireGeometry_;
    struct MapLoadRequest {
        QString packsDirectory;
        QString replayPath;
        PhysicsBackend backend = PhysicsBackend::OptimizedCpu;
        std::optional<std::uint32_t> validationSeed;
    };
    struct PendingRun {
        QString packsDirectory;
        QString replayPath;
        PhysicsBackend backend = PhysicsBackend::OptimizedCpu;
        std::vector<RaceViewerFrame> frames;
        std::vector<SandboxInputEvent> inputs;
        bool select = true;
    };
    struct PendingImprovement {
        QString packsDirectory;
        QString replayPath;
        PhysicsBackend backend = PhysicsBackend::OptimizedCpu;
        std::uint64_t searchId = 0u;
        std::uint64_t restartNumber = 0u;
        std::uint64_t improvementNumber = 0u;
        std::vector<RaceViewerFrame> frames;
    };
    // The latest improvement of one auto-restart cycle: its trajectory and a
    // car that follows playback time.
    struct ImprovementPreview {
        std::uint64_t searchId = 0u;
        std::uint64_t restartNumber = 0u;
        std::uint64_t improvementNumber = 0u;
        RaceViewerRun run;
    };

    std::vector<RaceViewerRun> runs_;
    std::optional<MapLoadRequest> queuedMapLoad_;
    std::optional<PendingRun> pendingRun_;
    bool shuttingDown_ = false;
    // True until the user picks a run during a search; the finished best is
    // then selected automatically.
    bool autoSelectSearchBest_ = false;
    std::uint64_t liveSearchId_ = 0;
    std::vector<PendingImprovement> pendingImprovements_;
    std::chrono::steady_clock::time_point previewClearedAt_{};
    QVariantList cars_;
    std::vector<std::vector<forevervalidator::experimental::PhysicsSandboxEllipsoid>>
            carShapes_;   // (RaceViewerLoadResult)
    std::vector<float> engineRevsMaximum_;   // each car's (RaceViewerLoadResult)
    std::vector<forevervalidator::experimental::PhysicsSandboxCheckpointTrigger>
            checkpointTriggers_;
    std::uint32_t mapCheckpoints_ = 0u;   // in a lap
    std::uint32_t mapLaps_ = 1u;
    std::shared_ptr<const CarTriggerDistances> carTriggerDistances_;
    QVariantList trajectoryPaths_;
    quint64 visualStyleRevision_ = 0;
    RaceGeometry inputPreviewGeometry_;
    RaceGeometry bestTrajectoryGeometry_;
    // Improvement previews are drawn with a fixed number of draw calls,
    // however many restarts there are: one line mesh for the latest restart,
    // one for all earlier restarts, and one instanced car mesh.
    std::vector<ImprovementPreview> improvementPreviews_;
    RaceGeometry latestImprovementGeometry_;
    RaceGeometry earlierImprovementGeometry_;
    RaceGeometry attemptGeometry_;
    QVariantMap attemptPath_;
    CarInstancing improvementCars_;
    std::map<QString, std::unique_ptr<RaceGeometry>> timeRangeGeometries_;
    struct TimeRangeCacheState {
        qint64 start = 0;
        qint64 end = 0;
        bool dashed = false;
        quint64 runRevision = 0;
    };
    std::map<QString, TimeRangeCacheState> timeRangeCacheStates_;
    // The selected run's frames on screen for the last camera asked (NaN:
    // hidden), and what they were projected for.
    struct ProjectedRun {
        QVector3D cameraPosition;
        QQuaternion cameraRotation;
        double fieldOfView = 0.0;
        double width = 0.0;
        double height = 0.0;
        double clipNear = 0.0;
        const RaceViewerFrame *frames = nullptr;
        std::size_t frameCount = 0;
        quint64 runRevision = 0;
        std::vector<QPointF> points;
    };
    mutable ProjectedRun projectedRun_;
    const std::vector<QPointF> &projectSelectedRun(
            const QVector3D &cameraPosition, const QQuaternion &cameraRotation,
            double fieldOfView, double width, double height, double clipNear) const;
    quint64 runGeometryRevision_ = 0;
    quint64 bestRunRevision_ = 0;
    QVector3D carPosition_{};
    QQuaternion carRotation_{};
    QVector3D carSize_{1.0f, 1.0f, 1.0f};
    std::uint32_t carNumber_ = 0u;
    QVector3D carCameraPosition_{};
    QQuaternion carCameraRotation_{};
    QVector3D carCameraTarget_{};
    double carCameraFieldOfView_ = 75.0;
    int cameraPreset_ = 1;
    bool carCameraAvailable_ = false;
    QVariantList carCameras_;
    // The car camera is the driver's view (the selected car is hidden).
    bool carCameraInternal_ = false;
    QString statusText_ = QStringLiteral("No map loaded");
    QVariantMap statusFailure_;
    JumpHistory jumps_;
    QString selectedRunId_;
    QString loadedPacksDirectory_;
    QString loadedReplayPath_;
    std::uint64_t loadedSourceEpoch_ = 0;
    std::optional<std::uint32_t> loadedValidationSeed_;
    std::optional<std::uint32_t> validationSeed_;
    QString previewInputScript_;
    bool previewingHistory_ = false;
    bool selectNextInputPreview_ = false;
    // A preview still being simulated ends before the moment looked at.
    struct HeldPlayhead {
        double wantedMs = 0.0;
        qint64 shownMs = 0;
        bool playing = false;
    };
    std::optional<HeldPlayhead> heldPlayhead_;
    qint64 simulationHorizonMs_ = 6000;
    qint64 previewAfterInputsMs_ = -1;
    // How far a run with these inputs is shown (the Preview extent): its own
    // last input plus previewAfterInputsMs_, or simulationHorizonMs_.
    std::uint32_t horizonFor(const QString &script) const;
    struct Savestate {
        bool saved = false;
        qint64 timeMs = 0;
        std::vector<SandboxInputEvent> inputs;
        std::vector<RaceViewerFrame> frames;
        std::optional<std::int32_t> takeoverTimeMs;
        QString runId;
    };
    std::vector<Savestate> savestates_ = std::vector<Savestate>(4);
    double playbackSpeed_ = 1.0;
    double playbackStartMs_ = 0.0;
    // The race time shown (see presentationTimeMs).
    double presentationMs_ = 0.0;
    bool rewinding_ = false;
    bool rewindWasPlaying_ = false;
    qint64 rewindStartMs_ = 0;
    QTimer rewindTimer_;
    // The watched search's Best car follows its newest improvement, at most
    // a few times a second (its restart's preview).
    QTimer liveBestTimer_;
    std::uint64_t liveBestRestart_ = 0;
    QElapsedTimer rewindClock_;
    int attemptCounter_ = 0;
    std::optional<std::int32_t> liveChainTakeoverMs_;
    QString liveRootRunId_;
    // The driving controls as held now, applied while the race runs.
    bool heldLeft_ = false;
    bool heldRight_ = false;
    bool heldAccelerate_ = false;
    bool heldBrake_ = false;
    std::vector<SandboxInputEvent> takeoverSourceInputs_;
    QString takeoverSourceRunId_;
    std::optional<std::int32_t> steeringTakeoverTimeMs_;
    std::optional<std::int32_t> longitudinalTakeoverTimeMs_;
    qint64 durationMs_ = 0;
    qint64 timeMs_ = 0;
    qint64 triangleCount_ = 0;
    double sceneRadius_ = 1.0;
    QVector3D sceneBoundsMin_{};
    QVector3D sceneBoundsMax_{};
    qint64 playbackStartTick_ = 0;
    qint64 manualDriveStartTick_ = 0;
    bool loaded_ = false;
    bool loading_ = false;
    bool playing_ = false;
    bool takeOverOnInput_ = true;
    bool manualDriving_ = false;
    bool manualTakeover_ = false;
    bool inputPreviewVisible_ = false;
    bool manualLeft_ = false;
    bool manualRight_ = false;
    bool manualAccelerate_ = false;
    bool manualBrake_ = false;
    bool keyboardAccelerate_ = false;
    bool keyboardBrake_ = false;
    bool gamepadAccelerate_ = false;
    bool gamepadBrake_ = false;
    int gamepadSteering_ = 0;
    int appliedAnalogSteering_ = 0;
    QTimer playbackTimer_;
    QElapsedTimer playbackClock_;
    QTimer manualDriveTimer_;
    QElapsedTimer manualDriveClock_;
    SimulationDebuggerModel simulationDebugger_;
    std::shared_ptr<ManualDriveRuntime> manualRuntime_;
    std::shared_ptr<const RaceCameraResources> cameraResources_;
    std::unique_ptr<RaceCameraRuntime> cameraRuntime_;
    std::shared_ptr<ManualDriveRuntime> inputPreviewRuntime_;
    QThread *workerThread_ = nullptr;
    QThread *inputPreviewThread_ = nullptr;
    QThread *storedRunThread_ = nullptr;
    // outlineInputs: its thread, its simulation (of the map loaded then),
    // the request waiting
    struct OutlineRequest {
        QString key;
        QString script;
        int maxPoints = 160;
    };
    QThread *outlineThread_ = nullptr;
    std::shared_ptr<ManualDriveRuntime> outlineRuntime_;
    std::uint64_t outlineRuntimeSerial_ = 0;
    std::optional<OutlineRequest> pendingOutline_;
    void startOutline();
    // The comparison car's run, kept across reloads of its map.
    friend struct LocalComparisonHistoryEdge;
    struct Comparison {
        QString replayPath;
        QString mapKey;
        QString name;
        std::vector<RaceViewerFrame> frames;
        qint64 displayOffsetMs = 0;
    };
    std::optional<Comparison> comparison_;
    QThread *comparisonThread_ = nullptr;
    std::uint64_t comparisonSerial_ = 0u;
    QString loadedMapKey_;
    QString loadedLookKey_;
    QString loadedMapName_;
    QString mapNote_;
    std::optional<forevervalidator::experimental::PhysicsSandboxStateView> loadedStartView_;
    // The loaded map's shared scene (other tabs on the map load it from there).
    std::shared_ptr<const void> sharedScene_;
    RaceGeometry comparisonTrajectoryGeometry_;
    // The comparison's run and trajectory among the runs (after a load).
    void showComparison(bool announce);
    void startComparison(const QString &replayPath, QString name, std::optional<QString> script, ComparisonReady ready = {});
    void waitForComparisonWorker();
    std::uint64_t loadSerial_ = 0u;
    std::uint64_t inputPreviewSerial_ = 0u;
    std::uint64_t storedRunSerial_ = 0u;
    PhysicsBackend loadedBackend_ = PhysicsBackend::OptimizedCpu;
    bool inputPreviewBuildPending_ = false;
    bool storedRunBuildPending_ = false;
    // Passive provenance for a played input preview; no direct UI actions.
    quint64 previewRoleRevision_ = 1u;
    quint64 previewBuildRoleRevision_ = 0u;
    quint64 playedInputPreviewSerial_ = 0u;
    quint64 playedComparisonSerial_ = 0u;
};

}  // namespace forevertas::viewer

#endif
