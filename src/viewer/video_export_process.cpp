#include "viewer/video_export_process.h"

#include "diagnostics/diagnostics_log.h"
#include "viewer/render_module_library.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QThread>

#include <array>
#include <cstdint>
#include <vector>

namespace forevertas::viewer {
namespace {

QJsonObject ReadJson(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    return document.isObject() ? document.object() : QJsonObject{};
}

// status.json, replaced whole (the app never reads half of it). The app may
// hold it open for a moment: a failed replace is tried again.
class Status {
public:
    explicit Status(const QString &folder) : path_(QDir(folder).filePath(QStringLiteral("status.json"))) {
        timer_.start();
    }
    void set(const char *key, const QJsonValue &value) { status_.insert(QLatin1String(key), value); }
    // Written at most every 100 ms unless forced; true once written.
    bool write(bool force) {
        if (!force && timer_.isValid() && timer_.elapsed() < 100) return false;
        for (int attempt = 0; attempt < (force ? 20 : 1); ++attempt) {
            QSaveFile file(path_);
            if (file.open(QIODevice::WriteOnly) &&
                file.write(QJsonDocument(status_).toJson(QJsonDocument::Compact)) >= 0 && file.commit()) {
                timer_.restart();
                return true;
            }
            QThread::msleep(25);
        }
        return false;
    }

private:
    QString path_;
    QJsonObject status_;
    QElapsedTimer timer_;
};

struct Progress {
    Status *status = nullptr;
    QString stopPath;
    volatile int cancel = 0;
    int lastLogged = -1;
};

}  // namespace

int RunVideoExport(const QString &folder) {
    Status status(folder);
    status.set("log", QString::fromStdString(diagnostics::LogPath()));
    status.write(true);
    const auto fail = [&status](const QString &message) {
        diagnostics::Log("video export: %s", qUtf8Printable(message));
        status.set("returned", 0);
        status.set("error", message);
        status.write(true);
        return 1;
    };
    const QJsonObject request = ReadJson(QDir(folder).filePath(QStringLiteral("request.json")));
    if (request.isEmpty()) return fail(QStringLiteral("the export request could not be read"));
    const auto stopMarker = QDir(folder).filePath(QStringLiteral("stop"));
    if (QFileInfo::exists(stopMarker)) return fail(QStringLiteral("Stopped."));
    const RenderModuleLibrary &module = LoadedRenderModule();
    if (module.exportVideo == nullptr) return fail(QStringLiteral("the In-game module cannot export video"));
    // (this graphics driver draws races only without 64-bit floats: race_drawing_check.h)
    if (!request.value(QStringLiteral("float64")).toBool(true) && module.allowFloat64 != nullptr)
        module.allowFloat64(0);

    const int mapWorld = request.value(QStringLiteral("mapWorld")).toInt(FTRM_WORLD_GAME);
    const RecordedFrames frames = RecordedFrames::FromJson(request.value(QStringLiteral("recordedFrames")).toObject());
    if ((mapWorld != FTRM_WORLD_GAME && module.exportVideoInWorld == nullptr) ||
        (!frames.empty() && module.exportVideoWithFrames == nullptr)) {
        return fail(TMUnlimiterMapUnsupported());
    }

    std::vector<FtrmControl> controls;
    for (const QJsonValue &value : request.value(QStringLiteral("controls")).toArray()) {
        const QJsonArray control = value.toArray();
        controls.push_back({control.at(0).toInt(), control.at(1).toInt(), control.at(2).toInt()});
    }
    const QByteArray packs = request.value(QStringLiteral("packs")).toString().toUtf8();
    const QByteArray cache = request.value(QStringLiteral("cache")).toString().toUtf8();
    const QByteArray map = request.value(QStringLiteral("map")).toString().toUtf8();
    const QByteArray output = request.value(QStringLiteral("output")).toString().toUtf8();
    FtrmVideoSettings settings{};
    settings.packsDirectory = packs.constData();
    settings.cacheDirectory = cache.constData();
    settings.mapPath = map.constData();
    settings.outputPath = output.constData();
    settings.controls = controls.data();
    settings.controlCount = static_cast<int>(controls.size());
    settings.durationMs = request.value(QStringLiteral("durationMs")).toInt();
    settings.camera = request.value(QStringLiteral("camera")).toInt(1);
    settings.width = request.value(QStringLiteral("width")).toInt();
    settings.height = request.value(QStringLiteral("height")).toInt();
    settings.framesPerSecond = request.value(QStringLiteral("framesPerSecond")).toInt();
    settings.codec = request.value(QStringLiteral("format")).toString() == QLatin1String("h264") ? FTRM_VIDEO_H264
                                                                                                 : FTRM_VIDEO_AV1;
    diagnostics::Log("video export: %s, %s %dx%d at %d fps, camera %d, %d ms, %d controls, map %s",
                     output.constData(), settings.codec == FTRM_VIDEO_H264 ? "H.264" : "AV1",
                     settings.width, settings.height, settings.framesPerSecond,
                     settings.camera, settings.durationMs, settings.controlCount, map.constData());

    // (the module draws on a device of its own, with the GPU's video encoder)
    settings.useCurrentContext = 0;
    diagnostics::Log("video export: the module starts");
    Progress progress;
    progress.status = &status;
    progress.stopPath = stopMarker;
    if (QFileInfo::exists(stopMarker)) return fail(QStringLiteral("Stopped."));
    std::array<char, 1024> error{};
    const FtrmVideoProgress report = [](void *user, int done, int count) {
        auto *const state = static_cast<Progress *>(user);
        if (QFile::exists(state->stopPath)) state->cancel = 1;
        state->status->set("done", done);
        state->status->set("count", count);
        state->status->write(done == count);
        if (count > 0 && done * 10 / count != state->lastLogged) {
            state->lastLogged = done * 10 / count;
            diagnostics::Log("video export: frame %d of %d", done, count);
        }
    };
    const FtrmRecordedFrames recorded = frames.forModule();
    const int succeeded = !frames.empty()
            ? module.exportVideoWithFrames(&settings, mapWorld, &recorded, report, &progress, &progress.cancel,
                                           error.data(), static_cast<int>(error.size()))
            : mapWorld != FTRM_WORLD_GAME
            ? module.exportVideoInWorld(&settings, mapWorld, report, &progress, &progress.cancel,
                                        error.data(), static_cast<int>(error.size()))
            : module.exportVideo(&settings, report, &progress, &progress.cancel, error.data(),
                                 static_cast<int>(error.size()));
    diagnostics::Log("video export: the module returned %d%s%s", succeeded,
                     error[0] != '\0' ? ": " : "", error.data());
    status.set("returned", succeeded);
    status.set("error", QString::fromUtf8(error.data()));
    status.write(true);
    return succeeded != 0 ? 0 : 1;
}

bool Mp4Complete(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const qint64 size = file.size();
    qint64 at = 0;
    bool movie = false;
    bool media = false;
    while (at < size) {
        if (!file.seek(at)) return false;
        const QByteArray header = file.read(16);
        if (header.size() < 8) return false;
        const auto byte = [&header](int index) {
            return static_cast<std::uint64_t>(static_cast<unsigned char>(header[index]));
        };
        std::uint64_t length = byte(0) << 24 | byte(1) << 16 | byte(2) << 8 | byte(3);
        const QByteArray type = header.mid(4, 4);
        if (length == 1) {   // a 64-bit size follows the type
            if (header.size() < 16) return false;
            length = 0;
            for (int index = 8; index < 16; ++index) length = length << 8 | byte(index);
        } else if (length == 0) {   // to the end of the file
            length = static_cast<std::uint64_t>(size - at);
        }
        if (length < 8 || length > static_cast<std::uint64_t>(size - at)) return false;
        movie |= type == "moov";
        media |= type == "mdat";
        at += static_cast<qint64>(length);
    }
    return movie && media && at == size;
}

}  // namespace forevertas::viewer
