#include "app/voice_feedback_log.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>

namespace forevertas::app {
namespace {
constexpr int kPage = 100;
constexpr int kMaxPageBytes = 4*1024*1024;
constexpr auto kPrivate = QFileDevice::ReadOwner|QFileDevice::WriteOwner;
QStringList pages(QDir dir) {
    QStringList names;
    static const QRegularExpression page(QStringLiteral("^commands-[0-9]{14}\\.jsonl$"));
    for (const auto &name:dir.entryList({QStringLiteral("commands-*.jsonl")}, QDir::Files, QDir::Name))
        if (page.match(name).hasMatch()) names<<name;
    return names;
}
bool loadPage(const QString &path,QList<QByteArray> &lines) {
    if(QFileInfo(path).isSymLink()) return false;
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)||file.size()>kMaxPageBytes) return false;
    lines=file.readAll().split('\n');
    if(!lines.isEmpty()&&lines.back().isEmpty()) lines.removeLast();
    return lines.size()<=kPage;
}
bool savePage(const QString &path,const QList<QByteArray> &lines){
    if(QFileInfo(path).isSymLink()) return false;
    QSaveFile f(path);
    f.setDirectWriteFallback(false);
    if(!f.open(QIODevice::WriteOnly)||!f.setPermissions(kPrivate)) return false;
    for(const auto &line:lines) if(f.write(line)!=line.size()||f.write("\n",1)!=1) return false;
    return f.commit();
}
QString category(const QString &status) {
    if(status=="ok"||status=="accepted"||status=="opened"||status=="copied"||status=="watch") return "ran";
    if(status=="review"||status=="proposal"||status=="choices"||status=="clarify")return "asked";
    if(status=="invalid"||status=="unrecognized"||status=="none"||status=="unrelated")return "not understood";
    return "refused";
}
qint64 seq(const QByteArray &line) { return QJsonDocument::fromJson(line).object().value("sequence").toInteger(-1); }
} // namespace
VoiceFeedbackLog::VoiceFeedbackLog(QString folder,int capacity):
    folder_(std::move(folder)),capacity_(qBound(1,capacity,5000)){}
bool VoiceFeedbackLog::exists()const { return !QFileInfo(folder_).isSymLink()&&!pages(QDir(folder_)).isEmpty(); }
bool VoiceFeedbackLog::append(bool consent,const QString &source,const QString &engine,const QString &version,
    const QString &transcript,const QString &command,const QString &status,const QString &message,const QString &time,const QString &configuredVersion)const{
    if(!consent)return true;
    if((source!="spoken"&&source!="typed")||status.isEmpty()||status=="prepared"||status=="staged")return false;
    const QDir d(folder_);
    if(QFileInfo(folder_).isSymLink())return false;
    if(!d.exists()){
        if(!QDir().mkpath(folder_)||!QFile::setPermissions(folder_,kPrivate|QFileDevice::ExeOwner))return false;
    }
    const auto lockfile=d.filePath(".feedback.lock");
    if(QFileInfo(lockfile).isSymLink())return false;
    QLockFile lock(lockfile);
    if(!lock.tryLock(1000))return false;
    const auto list=pages(d); QList<QByteArray> tail;
    if(!list.isEmpty() && (!loadPage(d.filePath(list.last()),tail)||tail.isEmpty()))return false;
    const auto last=tail.isEmpty()?-1:seq(tail.last());
    if(!tail.isEmpty() && (last<0||last>=99999999999999LL*kPage))return false;
    const qint64 next=last+1, minimum=qMax<qint64>(0,next+1-capacity_);
    const auto name=QStringLiteral("commands-%1.jsonl").arg(next/kPage,14,10,QChar('0'));
    // Preserve exactly the newest capacity records, with at most two small
    // atomic page writes per command. An interrupted rotation never exceeds the limit.
    for(const auto &old:list){
        const auto block=old.mid(9,14).toLongLong();
        if((block+1)*kPage<=minimum){
            if(QFileInfo(d.filePath(old)).isSymLink()||!QFile::remove(d.filePath(old)))return false;
        }else if(block*kPage<minimum){
            QList<QByteArray> head;
            if(old==list.last())head=tail;else if(!loadPage(d.filePath(old),head))return false;
            while(!head.isEmpty()&&seq(head.front())<minimum)head.removeFirst();
            if(old==name)tail=head;
            else if(!savePage(d.filePath(old),head))return false;
            break;
        }else break;
    }
    if(list.isEmpty()||list.last()!=name)tail.clear();
    const QJsonObject entry{{"sequence",next},{"time",time.left(40)},{"source",source},
        {"engine",source=="typed"?QStringLiteral("typed"):engine.left(128)},{"voice_module_version",(version.isEmpty()?configuredVersion:version).left(128)},
        {"module_answered",!version.isEmpty()},
        {"transcript",transcript.left(4096)},{"command",command.left(160)},{"outcome",category(status)},
        {"message",message.left(1536)}};
    tail<<QJsonDocument(entry).toJson(QJsonDocument::Compact);
    return savePage(d.filePath(name),tail);
}
QString VoiceFeedbackLog::failedText(bool *readOk)const{
    if(readOk)*readOk=false;
    const QDir d(folder_);
    if(QFileInfo(folder_).isSymLink()||QFileInfo(d.filePath(".feedback.lock")).isSymLink())return {};
    if(!d.exists()){if(readOk)*readOk=!QFileInfo::exists(folder_);return {};}
    QLockFile lock(d.filePath(".feedback.lock"));if(!lock.tryLock(1000))return {};
    QStringList out;
    for(const auto &name:pages(d)){
        QList<QByteArray> lines;if(!loadPage(d.filePath(name),lines))return {};
        for(const auto &line:lines){
            const auto o=QJsonDocument::fromJson(line).object();const auto result=o.value("outcome").toString();
            if(result!="not understood"&&result!="refused"&&result!="asked")continue;
            out<<QStringLiteral("[%1; %2; %3] %4\n  %5: %6").arg(o["time"].toString(),o["engine"].toString(),o["voice_module_version"].toString(),
                o["transcript"].toString(),result,o["message"].toString());
        }
    }
    if(readOk)*readOk=true;
    return out.join("\n\n");
}
bool VoiceFeedbackLog::clear()const{
    const QDir d(folder_); if(!d.exists())return true;
    if(QFileInfo(folder_).isSymLink()||QFileInfo(d.filePath(".feedback.lock")).isSymLink())return false;
    QLockFile lock(d.filePath(".feedback.lock"));if(!lock.tryLock(1000))return false;
    for(const auto &name:pages(d))if(QFileInfo(d.filePath(name)).isSymLink()||!QFile::remove(d.filePath(name)))return false;
    return true;
}
} // namespace forevertas::app
