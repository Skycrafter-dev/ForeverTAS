#include "app/search_session_store.h"
#include "app/app_settings.h"
#include "app/autorestart_options.h"
#include "app/compact_number_format.h"
#include "diagnostics/diagnostics_log.h"
#include "evaluators/distance_target_evaluator.h"
#include "evaluators/pose_target_evaluator.h"

#include "mutations/input_event_formatter.h"
#include "physics_backend.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/result_input_script.h"
#include "share/share_code.h"
#include "viewer/map_identity.h"

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/native.h>

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QHash>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <map>
#include <limits>
#include <system_error>
#include <thread>
#include <utility>

namespace forevertas::app {
namespace {

template<typename T, typename E>
T Require(forevervalidator::DiscriminatedResult<T, E> result,
          const char *operation) {
    if (!result) {
        throw std::runtime_error(std::string(operation) + ": " +
                                 result.Error().diagnostic);
    }
    return std::move(result).Value();
}

QString SafeMapName(QString name) {
    for (qsizetype i = 0; i < name.size(); ++i) {
        if (!name[i].isLetterOrNumber() && name[i] != '-' &&
            name[i] != '_') name[i] = '_';
    }
    name = name.left(64);
    return name.isEmpty() ? QStringLiteral("map") : name;
}

// A base the session searched from, by the TAS's base revision (named as the
// TAS's own copies are).
QString BasePath(const QString &directory, int revision) {
    return directory + QStringLiteral("/bases/base-%1.txt").arg(revision, 6, 10, QLatin1Char('0'));
}

constexpr qsizetype kRecoveryFileBytes = 4 * 1024 * 1024;
constexpr auto kRecoveryInterval = std::chrono::milliseconds(750);
constexpr char kRecoveryFileName[] = "/.live-restart-v1.json";
constexpr char kRecoveryLockName[] = "/.live-restart.lock";

QString RestartStem(std::uint64_t restart) {
    return QStringLiteral("restart-%1").arg(static_cast<qulonglong>(restart), 6, 10, QLatin1Char('0'));
}

std::optional<QByteArray> ReadRecoveryBytes(const QString &path) {
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || info.size() > kRecoveryFileBytes) return std::nullopt;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
    QByteArray bytes = file.read(kRecoveryFileBytes + 1);
    if (bytes.size() > kRecoveryFileBytes || !file.atEnd() || file.error() != QFileDevice::NoError)
        return std::nullopt;
    return bytes;
}

void AtomicWrite(const QString &path, const QByteArray &bytes) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit()) {
        throw std::runtime_error(
                QStringLiteral("Could not save %1: %2")
                        .arg(path, file.errorString()).toStdString());
    }
}

QJsonObject ReadObject(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(
            file.readAll(), &error);
    return error.error == QJsonParseError::NoError && document.isObject()
            ? document.object() : QJsonObject{};
}

QJsonObject Column(const QString &label, const char *kind, const char *better) {
    return {{"label", label}, {"kind", kind}, {"better", better}};
}

// When the best was measured: a tick, so hundredths say it all.
QJsonObject AtColumn() {
    QJsonObject column = Column(QStringLiteral("At"), "time", "");
    column.insert("decimals", 2);
    return column;
}

// A target's result columns: the label, how the value is shown ("speed" m/s,
// "time" ms, "finishTime" ns, "distance" m, "number", "integer") and which way
// is better ("lower", "higher", or "" for a column that only says when).
// Saved with every restart; the values are the matching Metrics entries.
QJsonArray ColumnsFor(const std::string &targetId, const OptionSettings &settings) {
    const auto setting = [&settings](const char *key) {
        const auto found = settings.find(key);
        return found == settings.end() ? std::string() : found->second;
    };
    const QJsonObject at = AtColumn();
    if (targetId == kScriptedTargetEvaluationId) {
        QJsonArray columns;
        const QStringList lines = QString::fromStdString(setting("script"))
                                          .split(QLatin1Char('\n'));
        for (const QString &source : lines) {
            const QString line = source.trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
            QJsonObject column = Column(
                    QStringLiteral("Objective %1").arg(columns.size() + 1), "number", "higher");
            column.insert("tooltip", line);
            column.insert("objective", columns.size());
            columns.append(column);
        }
        columns.append(at);
        return columns;
    }
    if (targetId == kVelocityEvaluationId) {
        return {Column(setting("mode") == "projected" ? QStringLiteral("Projection")
                                                      : QStringLiteral("Speed"),
                       "speed", "higher"),
                at};
    }
    if (targetId == kPointTargetEvaluationId) {
        return {Column(QStringLiteral("Distance"), "distance", "lower"), at};
    }
    if (targetId == kDistanceTargetEvaluationId) {
        // The score orders reaching before distance (see DistanceParts):
        // shown as what it is made of.
        return {Column(QStringLiteral("Reached at"), "time", "lower"),
                Column(QStringLiteral("Checkpoints before"), "integer", "lower"),
                Column(QStringLiteral("Distance"), "distance", "lower"), at};
    }
    if (targetId == kPoseTargetEvaluationId) {
        using forevervalidator::experimental::pose_secondary::Mode;
        const auto secondary = ReadPoseSecondaryOptions(settings);
        if (secondary && secondary->mode != Mode::Off) {
            QJsonObject rank = Column(QStringLiteral("Pose rank"), "number", "lower");
            rank.insert("tooltip", QStringLiteral(
                    "Ranks all qualifying poses ahead of misses; the selected goal orders qualifying poses."));
            QJsonObject measure = secondary->mode == Mode::Speed
                    ? Column(QStringLiteral("Speed in pose"), "speed", "higher")
                    : Column(QStringLiteral("Pose reached at"), "time", "lower");
            QJsonObject physicalError = Column(QStringLiteral("Pose error"), "number", "");
            physicalError.insert("posePhysicalError", true);
            measure.insert("poseSecondaryMetric", true);
            return {rank, physicalError, measure, at};
        }
        return {Column(QStringLiteral("Pose error"), "number", "lower"), at};
    }
    if (targetId == kVolumeEntryEvaluationId || targetId == kCustomVolumeEntryEvaluationId) {
        if (setting("measure") == "speed") {
            return {Column(QStringLiteral("Entry speed"), "speed", "higher"), at};
        }
        return {Column(QStringLiteral("Entry time"), "time", "lower")};
    }
    if (targetId == kStuntPointsEvaluationId) {
        return {Column(QStringLiteral("Stunt points"), "integer", "higher")};
    }
    if (targetId == kPreciseFinishTimeEvaluationId) {
        return {Column(QStringLiteral("Finish time"), "finishTime", "lower")};
    }
    if (targetId == kCheckpointTimeEvaluationId) {
        return {Column(QStringLiteral("Checkpoint time"), "time", "lower")};
    }
    if (targetId == kTimeEvaluationId) {
        return {Column(QStringLiteral("Time"), "time",
                       setting("goal") == "latest" ? "higher" : "lower")};
    }
    return {Column(QStringLiteral("Score"), "number", "")};
}

// What a session searched, for its name: the result's label (a script's
// target is named as such).
QString TargetLabel(const std::string &targetId, const QJsonArray &columns) {
    if (targetId == kScriptedTargetEvaluationId) return QStringLiteral("Script");
    return columns.isEmpty() ? QString() : columns.first().toObject().value("label").toString();
}

QJsonArray Columns(const SearchRequest &request) {
    const auto &target = request.evaluationTarget;
    QJsonArray columns = ColumnsFor(target.id, target.settings);
    bool showScoringSpeed = target.id == kPointTargetEvaluationId || target.id == kPoseTargetEvaluationId;
    if (target.id == kVolumeEntryEvaluationId || target.id == kCustomVolumeEntryEvaluationId) {
        const auto measure = target.settings.find("measure");
        // Fastest entry already has a speed column (the interpolated
        // entry speed it ranks); do not show a second speed beside it.
        showScoringSpeed = measure == target.settings.end() || measure->second != "speed";
    }
    if (showScoringSpeed) {
        QJsonObject speed = Column(QStringLiteral("Speed"), "speed", "");
        speed.insert("scoringTickSpeed", true);
        speed.insert("tooltip", QStringLiteral("Total speed at the tick when this result was scored. Does not affect ranking."));
        columns.append(speed);
    }
    return columns;
}

// The distance target's score, as the columns show it.
struct DistanceParts {
    QJsonValue reachedMs;   // null when not reached
    double eventsBefore = 0.0;
    double distance = 0.0;
};

DistanceParts SplitDistanceScore(double score) {
    DistanceParts parts;
    if (const auto miss = DistanceTargetMissOf(score)) {
        parts.eventsBefore = miss->before;
        parts.distance = miss->metres;
    } else {
        parts.reachedMs = score;
    }
    return parts;
}

template<typename Result>
QJsonArray Metrics(const SearchRequest &request,
                   const Result &result) {
    QJsonArray metrics;
    if (request.evaluationTarget.id == kScriptedTargetEvaluationId) {
        // one value per objective column (none yet: empty), then At
        const qsizetype objectives = Columns(request).size() - 1;
        for (double value : result.metricValues) {
            if (metrics.size() < objectives) metrics.append(value);
        }
        while (metrics.size() < objectives) metrics.append(QJsonValue());
        metrics.append(result.metricValues.empty() ? QJsonValue()
                                                   : QJsonValue(result.bestEvaluationTimeMs));
        return metrics;
    }
    if (request.evaluationTarget.id == kDistanceTargetEvaluationId) {
        const DistanceParts parts = SplitDistanceScore(result.bestScore);
        metrics.append(parts.reachedMs);
        metrics.append(parts.eventsBefore);
        metrics.append(parts.distance);
        metrics.append(result.bestEvaluationTimeMs);
        return metrics;
    }
    for (const QJsonValue &column : Columns(request)) {
        const auto description = column.toObject();
        if (description.value("scoringTickSpeed").toBool()) {
            // The search already captures this winner's state. No viewer,
            // additional simulation, per-attempt instrumentation or scoring
            // changes. For an interpolated crossing this is the winning tick.
            if (result.bestEvaluationDescription.empty()) {
                metrics.append(QJsonValue());
            } else {
                const auto &velocity = result.bestState.car.linearSpeed;
                const double x = velocity.x, y = velocity.y, z = velocity.z;
                const double speed = std::sqrt((x * x + y * y) + z * z);
                metrics.append(std::isfinite(speed) ? QJsonValue(speed) : QJsonValue());
            }
        } else if (description.value("posePhysicalError").toBool()) {
            if (result.bestEvaluationDescription.empty()) {
                metrics.append(QJsonValue());
            } else if (result.bestScore >= 0.0) {
                metrics.append(result.bestScore);
            } else {
                const auto error = PoseErrorAt(request.evaluationTarget.settings, result.bestState);
                metrics.append(error && std::isfinite(*error) ? QJsonValue(*error) : QJsonValue());
            }
        } else if (description.value("poseSecondaryMetric").toBool()) {
            const auto pose = ReadPoseSecondaryOptions(request.evaluationTarget.settings);
            metrics.append(pose && result.bestScore < 0.0 && !result.bestEvaluationDescription.empty()
                    ? QJsonValue(PoseSecondaryMetricFromRank(
                            pose->mode, result.bestScore, result.bestEvaluationTimeMs))
                    : QJsonValue());
        } else {
            metrics.append(description.value("label").toString() == QStringLiteral("At")
                                   ? result.bestEvaluationTimeMs : result.bestScore);
        }
    }
    return metrics;
}

template<typename Result>
QJsonArray ObjectiveScores(const Result &result) {
    QJsonArray scores;
    for (double score : result.objectiveScores) scores.append(score);
    return scores;
}

QJsonArray ModifierSeeds(const SearchRequest &request) {
    QJsonArray seeds;
    for (const OptionConfiguration &modifier : request.modifiers) {
        const auto seed = modifier.settings.find("seed");
        seeds.append(seed == modifier.settings.end()
                             ? QJsonValue{} : QJsonValue(
                                   QString::fromStdString(seed->second)));
    }
    return seeds;
}

}  // namespace

QString SearchSessionStore::Root(const QString &overrideRoot) {
    if (!overrideRoot.isEmpty()) return overrideRoot;
    const QString environmentRoot = qEnvironmentVariable(
            "FOREVERTAS_AUTORESTARTS_ROOT");
    if (!environmentRoot.isEmpty()) {
        return environmentRoot;
    }
    const QString chosen = AppSettings::Instance().value(QLatin1String(kResultsFolderKey)).toString();
    return chosen.isEmpty() ? DefaultRoot() : chosen;
}

QString SearchSessionStore::DefaultRoot() {
    return QStandardPaths::writableLocation(
                   QStandardPaths::DocumentsLocation) +
            QStringLiteral("/ForeverTAS/Scripts/Autorestarts");
}

QVariantList SearchSessionStore::TargetColumns(const std::string &targetId, const OptionSettings &settings) {
    return ColumnsFor(targetId, settings).toVariantList();
}

QString SearchSessionStore::MapDirectory(const QString &mapKey, const QString &mapName,
                                         const QString &root) {
    const QString base = Root(root);
    const QString suffix = QLatin1Char('-') + mapKey.right(16);
    // The maps' folders, listed once: listed at every TAS save (on the window's thread), they froze it more
    // the more maps there were.
    static std::mutex mutex;
    static QHash<QString, QStringList> listed;   // base -> its folders
    std::lock_guard lock(mutex);
    const auto list = [&base] {
        QStringList found;
        for (const QFileInfo &entry : QDir(base).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
            found << entry.absoluteFilePath();
        return found;
    };
    const auto known = [&suffix](const QStringList &folders) {
        for (const QString &folder : folders) {
            if (folder.endsWith(suffix)) return folder;
        }
        return QString();
    };
    auto folders = listed.find(base);
    if (folders == listed.end()) folders = listed.insert(base, list());
    if (const QString folder = known(*folders); !folder.isEmpty()) return folder;
    const QString folder = base + '/' + SafeMapName(mapName) + suffix;
    // Asked without the map's name (are there TASes of it?): not the folder
    // the map will have, which is named after it.
    if (mapName.isEmpty()) return folder;
    // (one may have been made since under a name not known here)
    *folders = list();
    if (const QString made = known(*folders); !made.isEmpty()) return made;
    folders->append(folder);
    return folder;
}

SearchSessionLocation SearchSessionStore::Create(
        const SearchRequest &request, const SearchTags &tags, const QString &root) {
    // (Identify loads the whole map: seconds, at every search's start)
    SearchSessionLocation location = tags.mapKey.isEmpty()
            ? Identify(request) : SearchSessionLocation{tags.mapKey, tags.mapName, {}};
    const QString mapDirectory = MapDirectory(location.mapKey, location.mapName, root);
    const QString sessionId = QDateTime::currentDateTimeUtc().toString(
            QStringLiteral("yyyyMMdd-HHmmss-zzz")) + '-' +
            QUuid::createUuid().toString(QUuid::WithoutBraces);
    location.directory = mapDirectory + '/' + sessionId;
    if (!QDir().mkpath(location.directory)) {
        throw std::runtime_error(
                QStringLiteral("Could not create session directory: %1")
                        .arg(location.directory).toStdString());
    }
    QJsonObject metadata{{"format", 1}, {"mapKey", location.mapKey},
                         {"mapName", location.mapName}, {"sessionId", sessionId},
                         {"packsDirectory", QString::fromStdString(
                                                      request.packDirectory)},
                         {"replayPath", QString::fromStdString(
                                               request.replayPath)},
                         {"horizonMs", static_cast<qint64>(
                                               request.simulationHorizonMs)},
                         {"targetId", QString::fromStdString(
                                                  request.evaluationTarget.id)},
                         {"targetLabel", TargetLabel(request.evaluationTarget.id,
                                                     Columns(request))},
                         {"createdUtc", QDateTime::currentDateTimeUtc()
                                                .toString(Qt::ISODateWithMs)}};
    // what searched, in words (History shows it with each row)
    if (const SearchAlgorithmRegistration *search = FindSearchAlgorithm(request.searchAlgorithm.id))
        metadata.insert("searchName", QString::fromStdString(search->displayName));
    if (const EvaluationTargetRegistration *target = FindEvaluationTarget(request.evaluationTarget.id))
        metadata.insert("targetName", QString::fromStdString(target->displayName));
    QJsonArray passes;
    for (const OptionConfiguration &modifier : request.modifiers) {
        const ModifierRegistration *registration = FindModifier(modifier.id);
        passes.append(registration != nullptr ? QString::fromStdString(registration->displayName)
                                              : QString::fromStdString(modifier.id));
    }
    metadata.insert("passes", passes);
    // where its passes start changing the run (History's preview starts near it)
    if (const auto changesFrom = EvaluationStartMs(request.modifiers, request.simulationHorizonMs))
        metadata.insert("changesFromMs", static_cast<qint64>(*changesFrom));
    metadata.insert("backend", QString::fromLatin1(PhysicsBackendId(request.backend).data(),
                                                   static_cast<qsizetype>(PhysicsBackendId(request.backend).size())));
    if (!tags.tasId.isEmpty()) {
        metadata.insert("tasId", tags.tasId);
        metadata.insert("tasName", tags.tasName);
    }
    if (!tags.tabId.isEmpty()) {
        metadata.insert("tabId", tags.tabId);
        metadata.insert("tabName", tags.tabName);
    }
    if (tags.searchId != 0u) metadata.insert("searchId", static_cast<qint64>(tags.searchId));
    if (!tags.setup.isEmpty()) metadata.insert("setup", QJsonObject::fromVariantMap(tags.setup));
    // a map rebuilt from a run code: the seed its runs start from
    if (request.validationSeed) metadata.insert("validationSeed", static_cast<qint64>(*request.validationSeed));
    AtomicWrite(location.directory + QStringLiteral("/session.json"),
                QJsonDocument(metadata).toJson());
    return location;
}

SearchSessionLocation SearchSessionStore::Identify(
        const SearchRequest &request) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const ReplayIdentity identity{request.replayPath};
    AssetSource source = Require(
            OpenInstalledPackDirectory(request.packDirectory),
            "opening Packs directory for session");
    AssetBytes replay = Require(
            ReadReplayFileUtf8(request.replayPath, identity),
            "reading replay for session");
    PhysicsSandboxOptions options;
    options.backend = ToForeverValidatorBackend(
            kAuxiliarySimulationBackend);
    options.tickDurationMs = kSearchTickDurationMs;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = request.simulationHorizonMs;
    options.validationSeed = request.validationSeed;
    PhysicsSandbox sandbox = Require(
            CreatePhysicsSandbox(std::move(source), options),
            "creating session sandbox");
    Require(sandbox.LoadScenario({replay.data(), replay.size()}, identity),
            "loading replay for session");
    const QString mapName = QString::fromUtf8(Require(
            sandbox.ReadMapName(), "reading map name"));
    const QString mapKey = viewer::MapKey(Require(
            sandbox.ReadScene(), "reading map collision scene"));
    return {mapKey, mapName, {}};
}

namespace {

// A restart's record (restart-N.json), also the live row's source.
template<typename Result>
QJsonObject CycleMetadata(const SearchRequest &request,
                          std::uint64_t restartNumber,
                          const Result &result,
                          bool aborted,
                          const QString &inputName,
                          int baseRevision = -1,
                          const SearchLiveUpdate *base = nullptr) {
    QJsonObject metadata{
            {"format", 1},
            {"savedUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"aborted", aborted},
            {"restart", static_cast<qint64>(restartNumber)},
            {"attempts", static_cast<qint64>(result.iterations)},
            {"attemptsExact", QString::number(static_cast<qulonglong>(result.iterations))},
            {"elapsedMs", static_cast<qint64>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                            result.elapsed).count())},
            {"inputFile", inputName},
            {"score", result.bestScore},
            {"evaluationTimeMs", result.bestEvaluationTimeMs},
            {"summary", QString::fromStdString(
                                result.bestEvaluationDescription)},
            {"targetId", QString::fromStdString(
                                 request.evaluationTarget.id)},
            {"modifierSeeds", ModifierSeeds(request)},
            {"metrics", Metrics(request, result)},
            {"objectiveScores", ObjectiveScores(result)},
            {"columns", Columns(request)}};
    if (baseRevision >= 0) metadata.insert("baseRevision", baseRevision);
    // the base inputs' own result in this restart: what the gain is from
    if (base != nullptr) {
        metadata.insert("base", QJsonObject{{"score", base->bestScore},
                                            {"metrics", Metrics(request, *base)},
                                            {"objectiveScores", ObjectiveScores(*base)}});
    }
    return metadata;
}

// A record as a table row: the columns of records saved before they were
// stored, the attempt counts as text.
QVariantMap RowFromMetadata(const QJsonObject &metadata) {
    auto row = metadata.toVariantMap();
    if (!metadata.contains("columns")) {
        const std::string targetId = metadata.value("targetId").toString().toStdString();
        const EvaluationTargetRegistration *registration = FindEvaluationTarget(targetId);
        OptionSettings settings = registration != nullptr ? registration->defaultSettings
                                                          : OptionSettings{};
        const QString first = metadata.value("metricLabels").toArray().first().toString();
        if (first.startsWith(QStringLiteral("Projection"))) settings["mode"] = "projected";
        if (targetId == kScriptedTargetEvaluationId) {
            QStringList lines;
            for (const QJsonValue &label : metadata.value("metricLabels").toArray())
                lines.append(label.toString());
            settings["script"] = lines.join(QLatin1Char('\n')).toStdString();
        }
        row.insert(QStringLiteral("columns"), ColumnsFor(targetId, settings).toVariantList());
    }
    // Distance targets saved before their score was split: the "Distance"
    // column held the raw score.
    if (metadata.value("targetId").toString().toStdString() == kDistanceTargetEvaluationId &&
        row.value(QStringLiteral("columns")).toList().size() == 2) {
        const QJsonArray metrics = metadata.value("metrics").toArray();
        const DistanceParts parts = SplitDistanceScore(metrics.at(0).toDouble());
        row.insert(QStringLiteral("columns"),
                   ColumnsFor(kDistanceTargetEvaluationId, {}).toVariantList());
        row.insert(QStringLiteral("metrics"),
                   QVariantList{parts.reachedMs.toVariant(), parts.eventsBefore, parts.distance,
                                metrics.at(1).toVariant()});
    }
    const auto count = row.value(QStringLiteral("attemptsExact"), row.value(QStringLiteral("attempts"))).toULongLong();
    row.insert(QStringLiteral("attemptsExact"), QString::number(count));
    row.insert(QStringLiteral("attemptsText"), FormatCompactNumber(static_cast<double>(count)));
    row.insert(QStringLiteral("attemptsExactText"), FormatExactCount(count));
    return row;
}

template<typename Result>
PreparedCycle Prepare(
        const SearchSessionLocation &session,
        const SearchRequest &request,
        std::uint64_t restartNumber,
        const Result &result,
        bool aborted,
        int baseRevision,
        const SearchLiveUpdate *base) {
    PreparedCycle cycle;
    cycle.restart = restartNumber;
    cycle.score = result.bestScore;
    // the inputs under the chosen name
    cycle.inputStem = ResultFileStem(
            AppSettings::Instance().value(QLatin1String(SearchSessionStore::kResultFileNameKey)).toString(),
            session.mapName, restartNumber,
                                             QDateTime::currentDateTime(), Columns(request),
                                             Metrics(request, result));
    cycle.inputs = QByteArray::fromStdString(FormatResultInputScript(
            result.bestInputs, request.evaluationTarget.id, result.bestState));
    cycle.metadata = CycleMetadata(request, restartNumber, result, aborted, QString(), baseRevision, base);
    return cycle;
}

bool Holds(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && file.size() == bytes.size() && file.readAll() == bytes;
}

}  // namespace

void SearchSessionStore::SavePrepared(const QString &directory, const PreparedCycle &cycle) {
    const QString stem = RestartStem(cycle.restart);
    const QString metadataPath = directory + '/' + stem + QStringLiteral(".json");
    if (QFileInfo::exists(metadataPath))
        throw CycleExists("Restart result already exists; refusing to overwrite it");
    // " (2)", " (3)"... when the chosen name is taken. Its own inputs, there
    // since a save that failed after them, are used again under the plain name.
    QString inputName = cycle.inputStem + QStringLiteral(".txt");
    for (int copy = 2; cycle.inputStem != stem && QFileInfo::exists(directory + '/' + inputName); ++copy)
        inputName = QStringLiteral("%1 (%2).txt").arg(cycle.inputStem).arg(copy);
    const QString inputPath = directory + '/' + inputName;
    if (QFileInfo::exists(inputPath)) {
        if (!Holds(inputPath, cycle.inputs))
            throw CycleExists("Restart result already exists; refusing to overwrite it");
    } else {
        AtomicWrite(inputPath, cycle.inputs);
    }
    QJsonObject metadata = cycle.metadata;
    metadata.insert(QStringLiteral("inputFile"), inputName);
    try {
        AtomicWrite(metadataPath, QJsonDocument(metadata).toJson());
    } catch (...) {
        QFile::remove(inputPath);   // (no result names it)
        throw;
    }
}

struct SearchRecoveryJournal::Impl {
    struct Snapshot {
        std::uint64_t restart;
        QVariantMap row;
        QString inputs;
    };

    explicit Impl(const QString &directory)
        : journal(directory + QLatin1String(kRecoveryFileName)), owner(directory + QLatin1String(kRecoveryLockName)) {
        // A two-hour search is not stale because of its age. A dead local
        // process's lock can still be reclaimed by QLockFile.
        owner.setStaleLockTime(0);
        if (!owner.tryLock(0)) return;
        try {
            writer = std::thread([this] { Write(); });
        } catch (const std::system_error &error) {
            diagnostics::Log("search: recovery writer could not start: %s", error.what());
        }
    }

    ~Impl() {
        if (!writer.joinable()) return;
        {
            const std::lock_guard<std::mutex> hold(mutex);
            stopping = true;
        }
        changed.notify_one();
        writer.join();
        if (lastWritten && committed && *lastWritten <= *committed) QFile::remove(journal);
    }

    void Write() {
        auto nextWrite = std::chrono::steady_clock::time_point::min();
        for (;;) {
            std::optional<Snapshot> snapshot;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [this] { return pending.has_value() || stopping; });
                while (!stopping && pending && std::chrono::steady_clock::now() < nextWrite)
                    changed.wait_until(lock, nextWrite);
                if (!pending) {
                    if (stopping) return;
                    continue;
                }
                snapshot = std::exchange(pending, std::nullopt);
            }
            try {
                QJsonObject metadata = QJsonObject::fromVariantMap(snapshot->row);
                metadata.remove("running");
                metadata.remove("attemptsText");
                metadata.remove("attemptsExactText");
                // A fixed internal file name is assigned only when recovered.
                metadata.remove("inputFile");
                metadata.insert("aborted", true);
                metadata.insert("recovered", true);
                const auto bytes = QJsonDocument(QJsonObject{
                    {"format", 1}, {"metadata", metadata}, {"inputs", snapshot->inputs}
                }).toJson(QJsonDocument::Compact);
                if (bytes.size() <= kRecoveryFileBytes) {
                    AtomicWrite(journal, bytes);
                    lastWritten = snapshot->restart;
                }
            } catch (const std::exception &error) {
                // Storage can fail independently of the search (e.g. disk
                // full). Keep the last complete checkpoint if there is one.
                if (!loggedFailure) diagnostics::Log("search: recovery checkpoint could not be saved: %s", error.what());
                loggedFailure = true;
            }
            nextWrite = std::chrono::steady_clock::now() + kRecoveryInterval;
        }
    }

    QString journal;
    QLockFile owner;
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<Snapshot> pending;
    std::optional<std::uint64_t> committed;
    std::optional<std::uint64_t> lastWritten; // writer-only until joined
    bool stopping = false;
    bool loggedFailure = false;
    std::thread writer;
};

SearchRecoveryJournal::SearchRecoveryJournal(const SearchSessionLocation &session)
    : impl_(std::make_unique<Impl>(session.directory)) {}
SearchRecoveryJournal::~SearchRecoveryJournal() = default;

void SearchRecoveryJournal::Publish(std::uint64_t restart, const QVariantMap &liveRow, const QString &inputs) {
    const QVariant score = liveRow.value(QStringLiteral("score"));
    if (!impl_->writer.joinable() || inputs.size() > kRecoveryFileBytes ||
        !score.isValid() || score.isNull() || !std::isfinite(score.toDouble())) return;
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->committed && restart <= *impl_->committed) return;
        // The script is the complete one already shown in the UI, shared by
        // QString, not a second copy of inputs or a simulation timeline.
        impl_->pending = Impl::Snapshot{restart, liveRow, inputs};
    }
    impl_->changed.notify_one();
}

void SearchRecoveryJournal::MarkCommitted(std::uint64_t restart) {
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->committed || restart > *impl_->committed) impl_->committed = restart;
    if (impl_->pending && impl_->pending->restart <= restart) impl_->pending.reset();
    impl_->changed.notify_one();
}

void SearchSessionStore::RecoverInterrupted(const QString &directory) {
    const QString journal = directory + QLatin1String(kRecoveryFileName);
    if (!QFileInfo::exists(journal)) return; // the regular History scan stays cheap
    QLockFile lock(directory + QLatin1String(kRecoveryLockName));
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) return;
    const auto bytes = ReadRecoveryBytes(journal);
    if (!bytes) return;
    const auto document = QJsonDocument::fromJson(*bytes);
    const QJsonObject record = document.object();
    QJsonObject metadata = record.value("metadata").toObject();
    const QJsonValue inputs = record.value("inputs");
    const auto restart = metadata.value("restart").toInteger(-1);
    if (record.value("format").toInt() != 1 || metadata.value("format").toInt() != 1 ||
        restart < 0 || !inputs.isString() || !metadata.value("score").isDouble() ||
        !metadata.value("columns").isArray() || !metadata.value("metrics").isArray()) return;
    const QString stem = RestartStem(static_cast<std::uint64_t>(restart));
    const QString summary = directory + '/' + stem + QStringLiteral(".json");
    // A crash after the official save but before journal cleanup is not
    // another restart. In particular do not replace the real result.
    const QFileInfo completed(summary);
    if (completed.exists() || completed.isSymLink()) {
        if (const auto saved = ReadRecoveryBytes(summary)) {
            const auto official = QJsonDocument::fromJson(*saved).object();
            if (official.value("format").toInt() == 1 && official.value("restart").toInteger(-1) == restart &&
                official.value("inputFile").isString()) QFile::remove(journal);
        }
        // If a file is already there but not readable, keep both files. Do
        // not throw away the checkpoint or replace the existing record.
        return;
    }
    const QByteArray script = inputs.toString().toUtf8();
    try {
        for (int copy = 0; copy != 16; ++copy) {
            const QString inputName = stem + QStringLiteral(".recovered") +
                    (copy == 0 ? QString() : QStringLiteral("-%1").arg(copy)) + QStringLiteral(".txt");
            const QString inputPath = directory + '/' + inputName;
            const QFileInfo existing(inputPath);
            if (existing.isSymLink()) continue;
            if (existing.exists()) {
                // Idempotent after a crash between the input and JSON writes.
                const auto prior = ReadRecoveryBytes(inputPath);
                if (!prior || *prior != script) continue;
            } else {
                AtomicWrite(inputPath, script);
            }
            metadata.insert("inputFile", inputName);
            metadata.insert("aborted", true);
            metadata.insert("recovered", true);
            AtomicWrite(summary, QJsonDocument(metadata).toJson());
            QFile::remove(journal);
            return;
        }
    } catch (const std::exception &error) {
        diagnostics::Log("history: recovery checkpoint could not be materialized: %s", error.what());
    }
}

void SearchSessionStore::SaveCycle(const SearchSessionLocation &session,
                                   const SearchRequest &request,
                                   std::uint64_t restartNumber,
                                   const SearchResult &result,
                                   int baseRevision,
                                   const SearchLiveUpdate *base) {
    SavePrepared(session.directory, PrepareCycle(session, request, restartNumber, result, baseRevision, base));
}

void SearchSessionStore::SaveAbortedCycle(const SearchSessionLocation &session,
                                          const SearchRequest &request,
                                          std::uint64_t restartNumber,
                                          const SearchLiveUpdate &result,
                                          int baseRevision,
                                          const SearchLiveUpdate *base) {
    SavePrepared(session.directory, PrepareAbortedCycle(session, request, restartNumber, result, baseRevision, base));
}

PreparedCycle SearchSessionStore::PrepareCycle(const SearchSessionLocation &session, const SearchRequest &request,
                                               std::uint64_t restartNumber, const SearchResult &result,
                                               int baseRevision, const SearchLiveUpdate *base) {
    return Prepare(session, request, restartNumber, result, false, baseRevision, base);
}

PreparedCycle SearchSessionStore::PrepareAbortedCycle(const SearchSessionLocation &session,
                                                      const SearchRequest &request, std::uint64_t restartNumber,
                                                      const SearchLiveUpdate &result, int baseRevision,
                                                      const SearchLiveUpdate *base) {
    return Prepare(session, request, restartNumber, result, true, baseRevision, base);
}

QStringList SearchSessionStore::SessionDirectories(const QString &mapKey, const QString &root) {
    if (mapKey.isEmpty()) return {};
    // its folder's, and its 0.3 key's (History saved by 0.3 is filed under it)
    QStringList suffixes{QLatin1Char('-') + mapKey.right(16)};
    const QString legacyKey = viewer::LegacyMapKey(mapKey);
    if (!legacyKey.isEmpty()) suffixes.append(QLatin1Char('-') + legacyKey.right(16));
    QFileInfoList sessions;
    for (const QFileInfo &map : QDir(Root(root)).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (std::none_of(suffixes.cbegin(), suffixes.cend(),
                         [&map](const QString &suffix) { return map.fileName().endsWith(suffix); }))
            continue;
        // (a session's folder is named after when it started; the map's TASes are in "tases")
        for (const QFileInfo &entry : QDir(map.absoluteFilePath()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
            if (entry.fileName() != QLatin1String("tases")) sessions.append(entry);
    }
    std::sort(sessions.begin(), sessions.end(),
              [](const QFileInfo &a, const QFileInfo &b) { return a.fileName() < b.fileName(); });
    QStringList directories;
    for (const QFileInfo &session : std::as_const(sessions)) directories.append(session.absoluteFilePath());
    return directories;
}

QVariantList SearchSessionStore::SessionsForMap(
        const QString &mapKey, const QString &root) {
    QVariantList sessions;
    const QString legacyKey = viewer::LegacyMapKey(mapKey);
    for (const QString &directory : SessionDirectories(mapKey, root)) {
        const QJsonObject metadata = ReadObject(directory + QStringLiteral("/session.json"));
        const QString sessionKey = metadata.value("mapKey").toString();
        if ((sessionKey != mapKey && (legacyKey.isEmpty() || sessionKey != legacyKey)) ||
            RestartNumbers(directory).empty())
            continue;
        sessions.append(SessionOf(directory, metadata));
    }
    return sessions;
}

std::vector<std::uint64_t> SearchSessionStore::RestartNumbers(const QString &directory) {
    std::vector<std::uint64_t> numbers;
    QDirIterator files(directory, {QStringLiteral("restart-*.json")}, QDir::Files);
    while (files.hasNext()) {
        files.next();
        const QString name = files.fileName();
        bool valid = false;
        const auto number = name.mid(8, name.size() - 13).toULongLong(&valid);
        if (valid) numbers.push_back(number);
    }
    std::sort(numbers.begin(), numbers.end());
    return numbers;
}

QVariantMap SearchSessionStore::Summary(const QString &directory) {
    const QJsonObject summary = ReadObject(directory + QStringLiteral("/summary.json"));
    return summary.value("format").toInt() == 1 ? summary.toVariantMap() : QVariantMap{};
}

void SearchSessionStore::SaveSummary(const QString &directory, const QVariantMap &summary) {
    QJsonObject saved = QJsonObject::fromVariantMap(summary);
    saved.insert("format", 1);
    try {
        AtomicWrite(directory + QStringLiteral("/summary.json"), QJsonDocument(saved).toJson());
    } catch (const std::exception &) {
        // (only a shortcut: History reads the restarts again next time)
    }
}

QVariantList SearchSessionStore::Cycles(const QString &directory) {
    return ReadCyclePage(directory).rows;
}

QVariantMap SearchSessionStore::Session(const QString &directory) {
    return SessionOf(directory, ReadObject(directory + QStringLiteral("/session.json")));
}

QVariantMap SearchSessionStore::SessionOf(const QString &directory, const QJsonObject &metadata) {
    // "13 Nov 06:10 · Speed": local time (the year when not this one), what was
    // searched, and "Approximate" for a search of an older version that ran so
    const QDateTime created = QDateTime::fromString(
            metadata.value("createdUtc").toString(), Qt::ISODateWithMs).toLocalTime();
    QStringList parts;
    if (created.isValid()) {
        parts.append(QLocale(QLocale::English).toString(
                created, created.date().year() == QDate::currentDate().year()
                                 ? QStringLiteral("d MMM HH:mm")
                                 : QStringLiteral("d MMM yyyy HH:mm")));
    } else {
        parts.append(metadata.value("createdUtc").toString());
    }
    const std::string targetId = metadata.value("targetId").toString().toStdString();
    QString target = metadata.value("targetLabel").toString();
    if (target.isEmpty()) {
        const EvaluationTargetRegistration *registration = FindEvaluationTarget(targetId);
        target = TargetLabel(targetId, ColumnsFor(targetId, registration != nullptr
                                                                    ? registration->defaultSettings
                                                                    : OptionSettings{}));
    }
    if (!target.isEmpty()) parts.append(target);
    if (metadata.value("approximate").toBool()) parts.append(QStringLiteral("Approximate"));
    if (!metadata.value("tasName").toString().isEmpty())
        parts.append(QStringLiteral("TAS %1").arg(metadata.value("tasName").toString()));
    return {{"directory", directory}, {"label", parts.join(QStringLiteral(" \u00b7 "))},
            {"packsDirectory", metadata.value("packsDirectory").toString()},
            {"replayPath", metadata.value("replayPath").toString()},
            {"horizonMs", metadata.value("horizonMs").toInt()},
            {"targetId", metadata.value("targetId").toString()},
            {"tasId", metadata.value("tasId").toString()},
            {"tasName", metadata.value("tasName").toString()},
            {"tabId", metadata.value("tabId").toString()},
            {"tabName", metadata.value("tabName").toString()},
            {"searchId", metadata.value("searchId").toInteger()},
            {"mapKey", metadata.value("mapKey").toString()},
            {"targetLabel", target},
            {"targetName", metadata.value("targetName").toString()},
            {"searchName", metadata.value("searchName").toString()},
            {"passes", metadata.value("passes").toArray().toVariantList()},
            {"changesFromMs", metadata.value("changesFromMs").toInteger(-1)},
            {"backend", metadata.value("backend").toString()},
            {"approximate", metadata.value("approximate").toBool()},
            {"createdUtc", metadata.value("createdUtc").toString()}};
}

QVariantMap SearchSessionStore::Cycle(const QString &directory, std::uint64_t restart) {
    const auto metadata = ReadObject(directory + QStringLiteral("/restart-%1.json")
            .arg(static_cast<qulonglong>(restart), 6, 10, QLatin1Char('0')));
    if (metadata.isEmpty()) return {};
    return RowFromMetadata(metadata);
}

QVariantMap SearchSessionStore::LiveRow(const SearchRequest &request,
                                        std::uint64_t restart,
                                        const SearchLiveUpdate &live,
                                        int baseRevision,
                                        const SearchLiveUpdate *base) {
    QVariantMap row = RowFromMetadata(CycleMetadata(request, restart, live, false, {}, baseRevision, base));
    row.insert(QStringLiteral("running"), true);
    // Live cache only. This is native winner provenance, not inferred from
    // attempts or improvement counts, and is not added to durable metadata.
    switch (live.winnerSource) {
    case SearchWinnerSource::Baseline:
        row.insert(QStringLiteral("winnerSource"), QStringLiteral("baseline"));
        break;
    case SearchWinnerSource::Mutation:
        row.insert(QStringLiteral("winnerSource"), QStringLiteral("mutation"));
        break;
    }
    row.insert(QStringLiteral("improvements"),
               static_cast<qulonglong>(live.mutationImprovementCount));
    if (live.lastImprovementElapsed) {
        row.insert(QStringLiteral("lastImprovementMs"),
                   static_cast<qint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                           *live.lastImprovementElapsed).count()));
    }
    return row;
}

SearchSessionStore::CyclePage SearchSessionStore::ReadCyclePage(
        const QString &directory, std::optional<std::uint64_t> anchor, bool older) {
    std::map<std::uint64_t, bool> numbers;
    std::uint64_t minimum = std::numeric_limits<std::uint64_t>::max(), maximum = 0;
    QDirIterator files(directory, {QStringLiteral("restart-*.json")}, QDir::Files);
    // Scan names only, retaining one page. Read JSON only for that page.
    while (files.hasNext()) {
        files.next();
        const auto name = files.fileName();
        bool valid = false;
        const auto number = name.mid(8, name.size() - 13).toULongLong(&valid);
        if (!valid) continue;
        minimum = std::min(minimum, static_cast<std::uint64_t>(number));
        maximum = std::max(maximum, static_cast<std::uint64_t>(number));
        if (anchor && (older ? number >= *anchor : number <= *anchor)) continue;
        numbers.emplace(number, true);
        if (numbers.size() > kCyclePageSize)
            numbers.erase(older ? numbers.begin() : std::prev(numbers.end()));
    }
    CyclePage page;
    for (const auto &[number, unused] : numbers) {
        const auto row = Cycle(directory, number);
        if (!row.isEmpty()) page.rows.append(row);
    }
    if (!numbers.empty()) {
        page.hasOlder = minimum < numbers.begin()->first;
        page.hasNewer = maximum > numbers.rbegin()->first;
    }
    return page;
}

QString SearchSessionStore::Inputs(const QString &directory,
                                   const QString &fileName) {
    if (QFileInfo(fileName).fileName() != fileName ||
        !fileName.endsWith(QStringLiteral(".txt"))) return {};
    QFile file(directory + '/' + fileName);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll())
                                         : QString{};
}

void SearchSessionStore::SaveBase(const QString &directory, int revision, const QString &script) {
    const QString path = BasePath(directory, revision);
    if (revision < 0 || QFileInfo::exists(path)) return;
    if (!QDir().mkpath(QFileInfo(path).path()))
        throw std::runtime_error("Could not create the session's bases folder");
    AtomicWrite(path, script.toUtf8());
}

QString SearchSessionStore::Base(const QString &directory, int revision) {
    if (revision < 0) return {};
    QFile file(BasePath(directory, revision));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString{};
}

QVariantMap SearchSessionStore::Setup(const QString &directory, const QVariantList &seeds) {
    QVariantMap setup = ReadObject(directory + QStringLiteral("/session.json"))
                                .value("setup").toObject().toVariantMap();
    const QString code = setup.value(QStringLiteral("code")).toString();
    if (code.isEmpty()) return {};
    if (seeds.isEmpty()) return setup;
    share::DecodedShareCode decoded = share::DecodeShareCode(code.toStdString());
    if (!decoded.settings || !decoded.settings->passes) return setup;
    // the restart's seeds, one per pass it searched with (the turned-on ones, in order)
    qsizetype next = 0;
    for (share::SharePass &pass : *decoded.settings->passes) {
        if (!pass.enabled) continue;
        if (next >= seeds.size()) break;
        const QVariant seed = seeds.at(next++);
        if (!seed.isNull() && pass.pass.settings.count("seed") != 0u)
            pass.pass.settings["seed"] = seed.toString().toStdString();
    }
    const share::ShareEncodeResult encoded = share::EncodeSettingsCode(*decoded.settings);
    if (!encoded.problem) setup.insert(QStringLiteral("code"), QString::fromStdString(encoded.text));
    return setup;
}

}  // namespace forevertas::app
