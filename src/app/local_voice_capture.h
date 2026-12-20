#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <SDL3/SDL_audio.h>
namespace forevertas::app {
// One bounded, private RC utterance. This object crosses to an I/O worker
// only after input has closed; no disk I/O in the real-time audio loop.
struct CaptureReceipt {
 QString id,device,dir,startUtc,endUtc;
 SDL_AudioSpec native{SDL_AUDIO_UNKNOWN,0,0};
 QByteArray raw,processed;
 bool truncated=false;
};
QString RcRecordingDirectory();
bool VoiceDiagnosticEnabled();
bool StoreUtterance(const CaptureReceipt &sample, QString *problem=nullptr);
bool AppendVoiceEvent(const QString &dir,const QJsonObject &event);
void LogVoiceEvent(QJsonObject event);
}
