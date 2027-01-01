#include "viewer/recorded_frames.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>

namespace forevertas::viewer {

FtrmRecordedFrames RecordedFrames::forModule() const {
    FtrmRecordedFrames frames{};
    frames.clockKnown = clockKnown ? 1 : 0;
    frames.clockAtStartMs = clockAtStartMs;
    frames.clipStartDelays = reinterpret_cast<const unsigned char *>(clipStartDelays.constData());
    frames.clipStartDelayCount = static_cast<int>(clipStartDelays.size());
    frames.ticksWithoutFrame = ticksWithoutFrame.constData();
    frames.tickWithoutFrameCount = static_cast<int>(ticksWithoutFrame.size());
    frames.ticksWithMoreFrames = ticksWithMoreFrames.constData();
    frames.tickWithMoreFramesCount = static_cast<int>(ticksWithMoreFrames.size());
    frames.bodyAsOnGround = bodyAsOnGround ? 1 : 0;
    frames.scriptDraws = scriptDraws.constData();
    frames.scriptDrawCount = static_cast<int>(scriptDraws.size());
    frames.scriptStart = scriptStart.constData();
    frames.scriptStartCount = static_cast<int>(scriptStart.size());
    frames.startLine = startLine;
    frames.countdownKeys = countdownKeys.constData();
    frames.countdownKeyCount = static_cast<int>(countdownKeys.size() / 3);
    frames.countdownMs = countdownMs;
    return frames;
}

QString RecordedFrames::key() const {
    if (empty()) return {};
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(toJson()).toJson(QJsonDocument::Compact),
                                                        QCryptographicHash::Sha1).toHex());
}

QJsonObject RecordedFrames::toJson() const {
    QJsonObject json;
    if (clockKnown) json.insert(QStringLiteral("clockAtStartMs"), static_cast<double>(clockAtStartMs));
    QJsonArray delays, ticks, more, draws, start, keys;
    for (const char delay : clipStartDelays) delays.append(static_cast<int>(static_cast<unsigned char>(delay)));
    for (const int tick : ticksWithoutFrame) ticks.append(tick);
    json.insert(QStringLiteral("clipStartDelays"), delays);
    for (const int tick : ticksWithMoreFrames) more.append(tick);
    for (const quint16 draw : scriptDraws) draws.append(static_cast<int>(draw));
    for (const quint32 word : scriptStart) start.append(static_cast<double>(word));
    json.insert(QStringLiteral("ticksWithoutFrame"), ticks);
    json.insert(QStringLiteral("ticksWithMoreFrames"), more);
    json.insert(QStringLiteral("bodyAsOnGround"), bodyAsOnGround);
    json.insert(QStringLiteral("scriptDraws"), draws);
    json.insert(QStringLiteral("scriptStart"), start);
    for (const int number : countdownKeys) keys.append(number);
    json.insert(QStringLiteral("countdownKeys"), keys);
    json.insert(QStringLiteral("startLine"), static_cast<double>(startLine));
    json.insert(QStringLiteral("countdownMs"), static_cast<double>(countdownMs));
    return json;
}

RecordedFrames RecordedFrames::FromJson(const QJsonObject &json) {
    RecordedFrames frames;
    const QJsonValue clock = json.value(QStringLiteral("clockAtStartMs"));
    frames.clockKnown = clock.isDouble();
    frames.clockAtStartMs = static_cast<quint32>(clock.toDouble());
    for (const QJsonValue &delay : json.value(QStringLiteral("clipStartDelays")).toArray()) {
        frames.clipStartDelays.append(static_cast<char>(static_cast<unsigned char>(delay.toInt())));
    }
    for (const QJsonValue &tick : json.value(QStringLiteral("ticksWithoutFrame")).toArray()) {
        frames.ticksWithoutFrame.append(tick.toInt());
    }
    for (const QJsonValue &tick : json.value(QStringLiteral("ticksWithMoreFrames")).toArray()) {
        frames.ticksWithMoreFrames.append(tick.toInt());
    }
    frames.bodyAsOnGround = json.value(QStringLiteral("bodyAsOnGround")).toBool();
    for (const QJsonValue &draw : json.value(QStringLiteral("scriptDraws")).toArray()) {
        frames.scriptDraws.append(static_cast<quint16>(draw.toInt()));
    }
    for (const QJsonValue &word : json.value(QStringLiteral("scriptStart")).toArray()) {
        frames.scriptStart.append(static_cast<quint32>(word.toDouble()));
    }
    frames.startLine = static_cast<quint32>(json.value(QStringLiteral("startLine")).toDouble());
    for (const QJsonValue &number : json.value(QStringLiteral("countdownKeys")).toArray()) {
        frames.countdownKeys.append(number.toInt());
    }
    frames.countdownMs = static_cast<quint32>(json.value(QStringLiteral("countdownMs")).toDouble());
    return frames;
}

}  // namespace forevertas::viewer
