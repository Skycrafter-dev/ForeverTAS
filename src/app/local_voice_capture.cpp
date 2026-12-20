#include "local_voice_capture.h"
#include "local_account_home.h"
#include "diagnostics/diagnostics_log.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStorageInfo>
#include <QCryptographicHash>
#include <QMutex>
#include <QRegularExpression>
#include <cstring>
namespace forevertas::app {
namespace {
constexpr auto kFileMode=QFileDevice::ReadOwner|QFileDevice::WriteOwner;
constexpr auto kDirMode=kFileMode|QFileDevice::ExeOwner;
bool privateDir(const QString &path){
 if (path!=RcRecordingDirectory()||path.isEmpty())return false;
 // Reject symlinked ancestors. This is a fixed local opt-in diagnostic
 // path, never a path that came from a recognized utterance.
 for(QString dir=path;!dir.isEmpty()&&dir!=QDir::rootPath();dir=QFileInfo(dir).absolutePath())
   if(QFileInfo(dir).isSymLink())return false;
 return QDir().mkpath(path)&&QFile::setPermissions(path,kDirMode);
}
bool permittedFormat(SDL_AudioFormat f){return f==SDL_AUDIO_U8||f==SDL_AUDIO_S16LE||f==SDL_AUDIO_S16BE||f==SDL_AUDIO_S32LE||f==SDL_AUDIO_S32BE||f==SDL_AUDIO_F32LE||f==SDL_AUDIO_F32BE;}
bool wave(const QString &path,const SDL_AudioSpec&fmt,const QByteArray &pcm){
 if(!permittedFormat(fmt.format)||fmt.channels<=0||fmt.channels>32||fmt.freq<=0||fmt.freq>384000||pcm.isEmpty())return false;
 const auto bits=SDL_AUDIO_BITSIZE(fmt.format);const auto bytes=fmt.channels*bits/8;
 if(bytes==0 || pcm.size()%bytes)return false;
 const bool big=SDL_AUDIO_ISBIGENDIAN(fmt.format);
 QByteArray h;auto u16=[&](quint16 v){for(int i=0;i<2;++i)h.append(char(v>>(8*(big?1-i:i))));};
 auto u32=[&](quint32 v){for(int i=0;i<4;++i)h.append(char(v>>(8*(big?3-i:i))));};
 const auto n=quint32(pcm.size());const auto pad=n%2;
 h.append(big?"RIFX":"RIFF",4);u32(36+n+pad);h.append("WAVEfmt ",8);u32(16);
 u16(SDL_AUDIO_ISFLOAT(fmt.format)?3:1);u16(quint16(fmt.channels));u32(quint32(fmt.freq));
 u32(quint32(fmt.freq*bytes));u16(quint16(bytes));u16(quint16(bits));h.append("data",4);u32(n);
 if(QFileInfo::exists(path)||QFileInfo(path).isSymLink())return false;
 QSaveFile f(path);
 if(!f.open(QIODevice::WriteOnly)||!f.setPermissions(kFileMode)||f.write(h)!=h.size()||f.write(pcm)!=pcm.size())return false;
 if(pad&&f.write("\0",1)!=1)return false;
 return f.commit();
}
QByteArray digest(const QByteArray &pcm){return QCryptographicHash::hash(pcm,QCryptographicHash::Sha256).toHex();}
}
QString RcRecordingDirectory(){
#ifdef FOREVERTAS_VOICE_TEST_BUILD
 // Test builds only (Mikael's microphone sessions): a release build has no
 // recording path at all and reads no variable for one.
 const auto home=VoiceCaptureAccountHome();
 if(home.isEmpty()||!QDir::isAbsolutePath(home))return {};
 const QString restricted=home+"/ft050/rc/state/voice-recordings";
 return qEnvironmentVariable("FOREVERTAS_VOICE_RECORDINGS_DIR")==restricted?restricted:QString{};
#else
 return {};
#endif
}
bool VoiceDiagnosticEnabled(){return qEnvironmentVariableIntValue("FOREVERTAS_VOICE_DIAGNOSTICS")==1||!RcRecordingDirectory().isEmpty();}
void LogVoiceEvent(QJsonObject event){
 if(!VoiceDiagnosticEnabled())return;
 event["utc"]=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
 const auto line=QJsonDocument(event).toJson(QJsonDocument::Compact);
 diagnostics::Log("voice %s",line.constData());
}
bool AppendVoiceEvent(const QString &dir,const QJsonObject &event){
 static QMutex mutex;QMutexLocker lock(&mutex);if(!privateDir(dir))return false;
 const auto file=dir+"/index.jsonl";
 if(QFileInfo(file).isSymLink()||QFileInfo(file).size()>16*1024*1024)return false;
 QFile f(file);
 if(!f.open(QIODevice::WriteOnly|QIODevice::Append)||!f.setPermissions(kFileMode))return false;
 const auto l=QJsonDocument(event).toJson(QJsonDocument::Compact)+'\n';return f.write(l)==l.size()&&f.flush();
}
bool StoreUtterance(const CaptureReceipt &r,QString *err){
 auto fail=[&](const QString&s){if(err)*err=s;return false;};
 static const QRegularExpression id(R"(^[a-zA-Z0-9-]{12,70}$)");
 if(!privateDir(r.dir)||!id.match(r.id).hasMatch())return fail("recording directory not enabled");
 QJsonObject ev{{"event","capture"},{"id",r.id},{"start_utc",r.startUtc},{"end_utc",r.endUtc},{"device",r.device},{"native_hz",r.native.freq},{"native_channels",r.native.channels},{"native_format",QString::fromLatin1(SDL_GetAudioFormatName(r.native.format))},{"truncated",r.truncated},{"raw_bytes",r.raw.size()},{"recognizer_bytes",r.processed.size()}};
 auto indexFail=[&](const QString &why){ev["error"]=why;AppendVoiceEvent(r.dir,ev);return fail(why);};
 if(r.truncated)return indexFail("capture exceeded the recording limit");
 qint64 bytes=0; const auto entries=QDir(r.dir).entryInfoList(QDir::Files|QDir::NoSymLinks);for(const auto &entry:entries)bytes+=entry.size();
 if(bytes+r.raw.size()+r.processed.size()>512LL*1024*1024 || QStorageInfo(r.dir).bytesAvailable()<128LL*1024*1024)return indexFail("private recording storage limit reached");
 const auto a=r.id+"-raw.wav",b=r.id+"-16k.wav";
 if(!wave(r.dir+"/"+a,r.native,r.raw))return indexFail("native audio was unavailable or unsupported");
 if(!wave(r.dir+"/"+b,{SDL_AUDIO_S16LE,1,16000},r.processed)){QFile::remove(r.dir+"/"+a);return indexFail("recognizer audio was unavailable");}
 ev["raw_file"]=a;ev["recognizer_file"]=b;ev["raw_pcm_sha256"]=QString::fromLatin1(digest(r.raw));ev["recognizer_pcm_sha256"]=QString::fromLatin1(digest(r.processed));
 return AppendVoiceEvent(r.dir,ev);
}
}
