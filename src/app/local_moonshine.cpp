#include "app/local_moonshine.h"
#include "app/speech/MseAdapter.hpp"
#include "app/local_search_plan.h"
#include "app/voice_understanding.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QFile>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QtEndian>
#include <vector>
#include <array>
#include <optional>

namespace forevertas::app {
bool HasMoonshineFiles(const QString &path) {
    if(path.isEmpty()||!QDir::isAbsolutePath(path)||!QFileInfo(path).isDir())return false;
    QDir dir(path);
    for(const char *file:{"frontend.model.ort","frontend.weights.ort","encoder.ort","adapter.ort","cross_kv.ort","decoder_kv.ort","streaming_config.json","tokenizer.bin"})
        if(!QFileInfo(dir.filePath(QString::fromLatin1(file))).isFile())return false;
    return true;
}
namespace {
std::filesystem::path nativePath(const QString& path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::u8path(path.toUtf8().constData());
#endif
}
QString runtimePath() {
    // The operator can select a model, never a library name with a command,
    // settings file or environment variable. Use the app's packaged runtime.
    const QDir bin(QCoreApplication::applicationDirPath());
#ifdef Q_OS_WIN
    return bin.filePath(QStringLiteral("voice/mse/mse.dll"));
#else
    return bin.filePath(QStringLiteral("voice/mse/libmse.so"));
#endif
}
// The packaged speech engine, mse 1.0.2 (engine commit 713c2a9; the same pin as
// packaging/release/voice.json). Checked before loading: a damaged library can
// crash the process inside the loader.
struct RuntimeFile {const char *name;qint64 size;const char *sha256;};
#ifdef Q_OS_WIN
constexpr RuntimeFile kRuntimeFiles[]={
    {"mse.dll",503808,"fda1c1ad8eb48d900e2b969c706236cb7533f51f68eb4e6f3172b9ef70e36ed3"}};
#else
constexpr RuntimeFile kRuntimeFiles[]={
    {"libmse.so",403912,"d19deb40f29d8aabf6afab69d8044eacae177f1a55ff44f96cf39c1c8386136c"}};
#endif
// Once per process (about 0.1 s); a failure is remembered too.
bool RuntimeFilesIntact(QString *problem) {
    static QMutex lock;static int state=0;static QString failure;
    QMutexLocker locker(&lock);
    if(state==0){
        state=1;
        const QDir dir=QFileInfo(runtimePath()).absoluteDir();
        for(const auto &file:kRuntimeFiles){
            const QString path=dir.filePath(QString::fromLatin1(file.name));
            const QFileInfo info(path);
            if(!info.exists()){failure=QStringLiteral("Voice runtime file missing: %1").arg(path);state=2;break;}
            QFile in(path);
            if(info.isSymLink()||!info.isFile()||info.size()!=file.size||!in.open(QIODevice::ReadOnly)){failure=QStringLiteral("Voice runtime file damaged: %1").arg(path);state=2;break;}
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if(!hash.addData(&in)||hash.result().toHex()!=QByteArray(file.sha256)){failure=QStringLiteral("Voice runtime file damaged: %1").arg(path);state=2;break;}
        }
    }
    if(state==2&&problem)*problem=failure;
    return state==1;
}
class MoonReader final:public LocalRecognizer {
public:
    bool prepare(const QString&path)override{
        if(engine_)return true;
        if(!HasMoonshineFiles(path))return false;
        if(!RuntimeFilesIntact(&problem_))return false;
        try{engine_=std::make_unique<ftvoice::MseAdapter>(nativePath(runtimePath()),nativePath(path));return true;}
        catch(const std::exception&e){problem_=QString::fromUtf8(e.what()).left(384);return false;}
    }
    void setReplyVocabulary(const QStringList &terms)override {reply_=!terms.isEmpty();}
    void reset()override {
        live_=false;frames_=blocks_=stableSince_=0;skippedPartials_=0;left_.clear();partialTrace_={};draft_.clear();candidate_.reset();offered_.reset();partialCount_=0;unchangedFinal_=false;addUs_=0;partialUs_=0;maxPartialUs_=0;
        if(!engine_)return;
        try{engine_->abort();engine_->begin();live_=true;}catch(const std::exception&e){problem_=QString::fromUtf8(e.what()).left(384);}
    }
    // One stream, fed in audio time: 640-sample blocks, and a transcript request
    // after every 7th block (the short last block counts when it is the 7th).
    // The engine's final depends only on the audio, never on this cadence.
    // The live text shown while speaking is the same request's result.
    void block(const QByteArray &pcm,QString &stable,qsizetype queuedFrames){
        const int n=static_cast<int>(pcm.size()/2);std::array<float,640> f{};
        if(n<1||n>640)throw std::runtime_error("Invalid reblocked speech frame.");
        for(int i=0;i<n;++i)f[i]=qFromLittleEndian<qint16>(pcm.constData()+2*i)/32768.f;
        QElapsedTimer clock;clock.start();engine_->add(f.data(),static_cast<size_t>(n));addUs_+=clock.nsecsElapsed()/1000;frames_+=n;
        if(++blocks_%7!=0)return;
        // Yield partial work when >150 ms of already captured audio is queued.
        // Opening a device (or a quiet callback gap) is not decoder backlog.
        if(queuedFrames>16000*150/1000){++skippedPartials_;return;}
        clock.restart();
        const QString next=QString::fromUtf8(engine_->partial().text.c_str()).simplified();
        const qint64 costUs=clock.nsecsElapsed()/1000;maxPartialUs_=qMax(maxPartialUs_,costUs);partialUs_+=costUs;
        ++partialCount_;unchangedFinal_=!next.isEmpty()&&next==draft_;draft_=next;
        if(partialTrace_.size()<165)partialTrace_.append(QJsonObject{{"samples",frames_},{"text",draft_},{"cost_us",costUs}});
        if(!reply_){
            const auto closed=UnderstandVoicePrefix(draft_);
            if(closed!=candidate_){candidate_=closed;stableSince_=frames_;}
            if(candidate_!=offered_&&frames_-stableSince_>=6000){
                stable=candidate_?draft_:QStringLiteral("");offered_=candidate_;
            }
        }
    }
    bool push(const QByteArray&pcm,QString&partial,QString&stable,int queuedFramesAfterBatch=0)override{
        if(!engine_||!live_||pcm.size()%2)return false;
        try{
            left_+=pcm;
            while(left_.size()>=1280){
                const auto queuedFrames=queuedFramesAfterBatch+(left_.size()-1280)/2;
                block(left_.first(1280),stable,queuedFrames);left_.remove(0,1280);
            }
            partial=draft_;return true;
        }catch(const std::exception&e){problem_=QString::fromUtf8(e.what()).left(384);engine_->abort();live_=false;return false;}
    }
    LocalRecognition finalize(bool audit)override{
        LocalRecognition out;out.engine="mse-moonshine-small-en";out.confidence=-1.; // Token log-probabilities exist but are not calibrated as a confidence.
        if(!live_||!engine_)return out;
        try{
            if(!left_.isEmpty()){QString ignore;block(left_,ignore,0);left_.clear();}
            QElapsedTimer finalizeClock;finalizeClock.start();const auto snap=engine_->finish();live_=false;const auto finalUs=finalizeClock.nsecsElapsed()/1000;
            out.text=QString::fromUtf8(snap.text.c_str()).simplified();
            out.finalRepeated=unchangedFinal_ && out.text==draft_;
            out.finalNative=!out.text.isEmpty();
            // mse 1.0.2 N-best: the final first, then the other readings, best first by total
            // log-probability (one decoder, one utterance: the scores order them, nothing more).
            QJsonArray ranked;
            if(snap.hypotheses.size()>1)
                for(const auto &h:snap.hypotheses)
                    ranked.append(QJsonObject{{"text",QString::fromUtf8(h.text.c_str()).simplified()},{"score",h.totalLogprob}});
            out.alternatives=ranked;
            if(audit)out.evidence={{"engine",out.engine},{"interface","mse-1.0.2-c"},{"final_transcript",out.text},
                {"last_partial",draft_},{"partial_polls",partialCount_},{"partial_schedule","640x7"},{"partials_skipped",skippedPartials_},{"total_add_us",addUs_},{"total_partial_us",partialUs_},{"max_partial_us",maxPartialUs_},{"native_final_us",finalUs},{"partial_trace",partialTrace_},{"final_repeated",out.finalRepeated},
                {"confidence",QJsonValue::Null},{"word_times",QJsonValue::Null},{"ranked_alternatives",ranked.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(ranked)},
                {"frames_16khz",frames_},{"reply_context",reply_},{"decision","native-final; no calibrated word scores; N-best readings ranked by total log-probability"},{"eos_logprob",snap.eosLogprob},{"ended",snap.ended}};
        }catch(const std::exception&e){problem_=QString::fromUtf8(e.what()).left(384);live_=false;
            if(audit)out.evidence={{"engine",out.engine},{"error",problem_}};}
        return out;
    }
    QString problem()const{return problem_;}
private:
    std::unique_ptr<ftvoice::MseAdapter> engine_;int skippedPartials_=0;QString problem_,draft_;bool reply_=false,live_=false,unchangedFinal_=false;
    qint64 addUs_=0,partialUs_=0,maxPartialUs_=0;
    QByteArray left_;QJsonArray partialTrace_;
    int frames_=0,blocks_=0,stableSince_=0,partialCount_=0;std::optional<LocalSearchPrefix> candidate_,offered_;
};
}
std::unique_ptr<LocalRecognizer> MakeLocalRecognizer(){return std::make_unique<MoonReader>();}
bool CheckMoonshineRuntime(QString *problem) {
    if(!RuntimeFilesIntact(problem))return false;
    try{ftvoice::MseAdapter runtime(nativePath(runtimePath()));return true;}
    catch(const std::exception&e){if(problem)*problem=QString::fromUtf8(e.what()).left(384);return false;}
}
QString VoiceModelOverride() {
#ifdef FOREVERTAS_VOICE_TEST_BUILD
    return qEnvironmentVariable("FOREVERTAS_SPEECH_MODEL");
#else
    return {};
#endif
}
bool CheckMoonshineModel(const QString&model,QString *problem) {
    MoonReader r;if(!r.prepare(model)){if(problem)*problem=r.problem().isEmpty()?QStringLiteral("Speech model not installed or incomplete."):r.problem();return false;}
    r.reset();QByteArray silence(3200,'\0');QString partial,stable;
    if(!r.push(silence,partial,stable)){if(problem)*problem=QStringLiteral("Could not start the speech stream.");return false;}
    (void)r.finalize(false);return r.problem().isEmpty();
}
}
