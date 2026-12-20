#include "app/local_parakeet.h"
#include "app/voice_understanding.h"
#include "app/local_search_plan.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QProcessEnvironment>
#include <QThread>
#include <algorithm>
#include <optional>

namespace forevertas::app {
bool HasParakeetFiles(const QString &path) {
    if(!QDir::isAbsolutePath(path)||path.isEmpty())return false;
    const QDir d(path);
    for(const char *n:{"encoder.int8.onnx","decoder.int8.onnx","joiner.int8.onnx","tokens.txt"}){
        QFileInfo f(d.filePath(QString::fromLatin1(n))); if(!f.isFile()||f.isSymLink()||f.isJunction())return false;
    }
    return true;
}
namespace {
struct Pin { const char *name;const char *sha256; };
#ifdef Q_OS_WIN
constexpr Pin pins[]={
    {"sherpa-onnx-c-api.dll","ea2b0a61d57160b737360d27431921c5b306beb42215684ffe4494c9aee07e72"},
    {"onnxruntime.dll","422d776ab0e3218260f7f628fcb84606aaa5c21116f720c8619a6da5e0b2e0f9"},
    {"onnxruntime_providers_shared.dll","0190137dee4933261c065c5d030c3568a68c7aa43cad942b4726a07011738bc2"}};
constexpr auto workerName="forevertas-parakeet-worker.exe";
#else
constexpr Pin pins[]={
    {"libsherpa-onnx-c-api.so","a01f09f095921f3c920d4ab9034d91a8517970741eac6e818fbb8385ce921a3f"},
    {"libonnxruntime.so","4b3607aebd1784b26b6f9b20e4bd974c7ab8287043e4d095cb7d2cb40b5e566e"}};
constexpr auto workerName="forevertas-parakeet-worker";
#endif
bool intact(const QDir &dir) {
    for(const auto &pin:pins){
        QFile f(dir.filePath(QString::fromLatin1(pin.name)));const QFileInfo info(f);
        if(!info.isFile()||info.isSymLink()||info.isJunction()||!f.open(QIODevice::ReadOnly))return false;
        QCryptographicHash h(QCryptographicHash::Sha256);
        if(!h.addData(&f)||h.result().toHex()!=pin.sha256)return false;
    }
    return true;
}
class ParakeetReader final:public LocalRecognizer {
    // All operations and destruction happen on the same worker thread.
    std::unique_ptr<QProcess> process_;
    std::function<QString()> verifiedLocation_;
    QString modelPath_;
    bool alive(){
        if(!process_ || process_->state()==QProcess::NotRunning)return false;
        (void)process_->waitForFinished(0); // worker pool threads need not run an event loop
        return process_->state()==QProcess::Running;
    }
    void retire(){
        ready_=false;pending_=false;
        if(process_ && process_->state()!=QProcess::NotRunning){
            process_->closeWriteChannel();
            if(!process_->waitForFinished(80)){process_->kill();process_->waitForFinished(800);}
        }
        process_.reset();
    }
    QByteArray audio_;QString draft_;quint64 turn_=0,partialTurn_=0;qsizetype next_=4800;
    qint64 partialCost_=0;int samplesAtDraft_=0,polls_=0;bool pending_=false,reply_=false,ready_=false;
    std::optional<LocalSearchPrefix> candidate_,offered_;int candidateAt_=0;
    bool send(char k){
        if(!process_||process_->state()!=QProcess::Running||audio_.isEmpty())return false;
        const QByteArray h=QByteArray(1,k)+" "+QByteArray::number(turn_)+" "+QByteArray::number(audio_.size()/2)+"\n";
        return process_->write(h)==h.size()&&process_->write(audio_)==audio_.size();
    }
    QJsonObject read(int wait){
        if(!process_)return {};
        if(!process_->canReadLine())process_->waitForReadyRead(wait);
        if(!process_->canReadLine())return {};
        return QJsonDocument::fromJson(process_->readLine()).object();
    }
    void partialResult(const QJsonObject &o,QString *stable) {
        if(o["kind"].toString()!="P")return;
        const auto id=static_cast<quint64>(o["id"].toInteger());
        if(id==partialTurn_)pending_=false;
        if(id!=turn_)return;
        const int frames=o["frames"].toInt();
        const qint64 cost=o["us"].toInteger();if(cost<=0)return;
        ++polls_;partialCost_=cost;
        draft_=o["result"].toObject()["text"].toString().simplified();samplesAtDraft_=frames;
        next_=qMax<qsizetype>(next_,frames+std::clamp<qint64>(cost*16*3/1000,4800,16000*120));
        if(!reply_&&stable){
            const auto v=UnderstandVoicePrefix(draft_);
            if(v!=candidate_){candidate_=v;candidateAt_=frames;}
            if(candidate_!=offered_&&frames-candidateAt_>=6000){*stable=candidate_?draft_:QStringLiteral("");offered_=candidate_;}
        }
    }
public:
    explicit ParakeetReader(std::function<QString()> verifiedLocation):verifiedLocation_(std::move(verifiedLocation)){}
    ~ParakeetReader()override{retire();}
    bool backendUnavailable()override{return !ready_ || !alive();}
    bool prepare(const QString &path)override{
        if(ready_ && alive())return true;
        retire();
        const QDir d(QDir(QCoreApplication::applicationDirPath()).filePath("voice/parakeet"));
        const QFileInfo exe(d.filePath(QString::fromLatin1(workerName)));
        if(!HasParakeetFiles(path)||!exe.isExecutable()||exe.isSymLink()||!intact(d))return false;
        process_=std::make_unique<QProcess>();
        auto env=QProcessEnvironment::systemEnvironment();
#ifndef Q_OS_WIN
        env.remove("LD_PRELOAD");env.insert("LD_LIBRARY_PATH",d.absolutePath());
#endif
        process_->setProcessEnvironment(env);process_->setWorkingDirectory(d.absolutePath());
        process_->setStandardErrorFile(QProcess::nullDevice()); // no speech or model paths in logs
        process_->start(exe.absoluteFilePath(),{path,QString::number(qBound(1,QThread::idealThreadCount()-1,2))});
        if(!process_->waitForStarted(3000))return false;
        QElapsedTimer t;t.start();
        while(t.elapsed()<30000&&process_->state()!=QProcess::NotRunning){
            const auto o=read(150);
            if(o["ready"].toBool()&&o["protocol"].toInt()==1){ready_=true;modelPath_=path;return true;}
        }
        return false;
    }
    void setReplyVocabulary(const QStringList &terms)override{reply_=!terms.isEmpty();}
    void reset()override{
        // At most one replacement per new utterance. Production revalidates the
        // installed selection; the previous turn's speech is never replayed.
        if(backendUnavailable() && !modelPath_.isEmpty()){
            const auto checked=verifiedLocation_ ? verifiedLocation_() : modelPath_;
            if(!checked.isEmpty())prepare(checked);
        }
        ++turn_;audio_.clear();draft_.clear();next_=4800;samplesAtDraft_=polls_=candidateAt_=0;
        partialCost_=0;candidate_.reset();offered_.reset();
    }
    bool push(const QByteArray &pcm,QString &partial,QString &stable,int backlog)override{
        if(!ready_||pcm.size()%2||audio_.size()+pcm.size()>120*32000||process_->state()!=QProcess::Running)return false;
        audio_+=pcm;
        for(auto o=read(0);!o.isEmpty();o=read(0))partialResult(o,&stable);
        const auto frames=audio_.size()/2;
        if(!pending_&&frames>=next_&&backlog<2400&&process_->bytesToWrite()==0){
            if(!send('P'))return false;
            partialTurn_=turn_;pending_=true;next_=frames+4800;
        }
        partial=draft_;return true;
    }
    LocalRecognition finalize(bool audit)override{return finalizeWhile(audit,[]{return true;});}
    LocalRecognition finalizeWhile(bool audit,const std::function<bool()> &current)override{
        LocalRecognition result;result.engine="sherpa-parakeet-ultra-int8";result.confidence=-1;
        if(!current()){retire();return result;}
        if(!ready_||!send('F'))return result;
        QElapsedTimer timer;timer.start();
        while(timer.elapsed()<90000&&process_->state()!=QProcess::NotRunning){
            if(!current()){retire();return result;}
            const auto o=read(35);if(o.isEmpty())continue;
            if(o["kind"].toString()=="P"){partialResult(o,nullptr);continue;}
            if(o["kind"].toString()!="F"||static_cast<quint64>(o["id"].toInteger())!=turn_)continue;
            result.text=o["result"].toObject()["text"].toString().simplified();
            result.finalNative=!result.text.isEmpty();
            result.finalRepeated=samplesAtDraft_>0&&result.finalNative&&result.text==draft_;
            if(audit)result.evidence=QJsonObject{{"engine",result.engine},{"backend",result.engine},
                {"strategy","catalog-biased-beam-single"},{"final_transcript",result.text},
                {"ranked_alternatives",QJsonValue::Null},{"confidence",QJsonValue::Null},
                {"last_partial",draft_},{"final_repeated",result.finalRepeated},
                {"frames_16khz",o["frames"]},{"partial_polls",polls_},{"last_partial_us",partialCost_},{"native_final_us",o["us"]}};
            return result;
        }
        retire(); // a timed-out final cannot indefinitely block the next turn
        return result;
    }
};
}
std::unique_ptr<LocalRecognizer> MakeParakeetRecognizer(std::function<QString()> verifiedLocation){
    return std::make_unique<ParakeetReader>(std::move(verifiedLocation));
}
}
