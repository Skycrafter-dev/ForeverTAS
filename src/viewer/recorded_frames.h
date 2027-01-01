#ifndef FOREVERTAS_VIEWER_RECORDED_FRAMES_H
#define FOREVERTAS_VIEWER_RECORDED_FRAMES_H

#include "viewer/render_module_api.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QMetaType>
#include <QString>

namespace forevertas::viewer {

// When the frames of the loaded recording were drawn, and what else of it only
// its positions show (ForeverValidator's PhysicsSandboxRecordedFrames): the
// render module runs a TMUnlimiter map's clips, scripts and blocks by them, so that it shows the race that was
// simulated, and other maps' countdown and clock. Empty when nothing differs from an ordinary race.
struct RecordedFrames {
    Q_GADGET

public:
    bool clockKnown = false;
    quint32 clockAtStartMs = 0;
    QByteArray clipStartDelays;
    QList<int> ticksWithoutFrame;
    QList<int> ticksWithMoreFrames;
    bool bodyAsOnGround = false;
    QList<quint16> scriptDraws;
    QList<quint32> scriptStart;
    quint32 startLine = 0;
    QList<int> countdownKeys;  // as FtrmRecordedFrames has them
    quint32 countdownMs = 0;   // 0: as long as usual

    bool empty() const { return *this == RecordedFrames(); }
    // For the module; points into this.
    FtrmRecordedFrames forModule() const;
    // Differs between recordings that show the same map differently ("" when empty).
    QString key() const;
    QJsonObject toJson() const;
    static RecordedFrames FromJson(const QJsonObject &json);

    friend bool operator==(const RecordedFrames &a, const RecordedFrames &b) {
        return a.clockKnown == b.clockKnown && a.clockAtStartMs == b.clockAtStartMs &&
                a.clipStartDelays == b.clipStartDelays && a.ticksWithoutFrame == b.ticksWithoutFrame &&
                a.ticksWithMoreFrames == b.ticksWithMoreFrames && a.bodyAsOnGround == b.bodyAsOnGround &&
                a.scriptDraws == b.scriptDraws && a.scriptStart == b.scriptStart && a.startLine == b.startLine &&
                a.countdownKeys == b.countdownKeys && a.countdownMs == b.countdownMs;
    }
    friend bool operator!=(const RecordedFrames &a, const RecordedFrames &b) { return !(a == b); }
};

}  // namespace forevertas::viewer

Q_DECLARE_METATYPE(forevertas::viewer::RecordedFrames)

#endif
