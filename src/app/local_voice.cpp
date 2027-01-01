#include "app/local_voice.h"
#include "app/voice_activity_gate.h"
#include "app/voice_overlap_tail.h"
#ifdef FOREVERTAS_VOICE_PULSE
#include "app/pulse_voice_input.h"
#endif
#include "app/local_voice_capture.h"
#include "app/local_recognizer.h"
#include <QDateTime>
#include <QElapsedTimer>
#include "app/local_number_normalizer.h"
#include <QUuid>

#include "app/local_intent.h"
#include "app/local_pass_window.h"
#include "app/local_search_plan.h"

#include <SDL3/SDL.h>
#include "app/local_moonshine.h"
#ifdef FOREVERTAS_PARAKEET
#include "app/local_parakeet.h"
#endif
#include <QStandardPaths>

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThreadPool>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QTimer>
#include <QRegularExpression>
#include <cmath>

#include <algorithm>
#include <atomic>
#include <utility>

namespace forevertas::app {
namespace {

constexpr int kSampleRate = 16000;

constexpr int kBytesPerSecond = kSampleRate * 2;
constexpr int kMaxSeconds = 120;
constexpr int kMaxBytes = kMaxSeconds * kBytesPerSecond;
constexpr int kMaxFrame = kBytesPerSecond / 10;
}  // namespace

struct LocalVoice::State {
    explicit State(QString path) : directory(std::move(path)) { worker.setMaxThreadCount(1); worker.setExpiryTimeout(-1); io.setMaxThreadCount(1); closers.setMaxThreadCount(2); }
    QString directory;QObject* installer=nullptr;std::function<QString()> verifiedLocation,verifiedFallback;QString engineName,engineNotice;
    std::unique_ptr<LocalRecognizer> decoder=MakeLocalRecognizer();
    QThreadPool worker, closers;
    std::atomic_int retiring{0};
#ifdef FOREVERTAS_VOICE_PULSE
    std::shared_ptr<PulseVoiceInput> pulse;
#endif
    std::atomic<quint64> generation{0};
    QTimer poll;
    QTimer timeout;
    SDL_AudioStream *stream = nullptr;
    SDL_AudioStream *converter = nullptr;
    SDL_AudioDeviceID nativeDevice=0;
    SDL_AudioSpec format{SDL_AUDIO_UNKNOWN,0,0};
    CaptureReceipt capture;
    QString lastId, inputName;
    bool privateUtterance=false;
    bool monitoring=false, permitNext=false;
    VoiceOverlapTail monitorTail; // bounded RAM only, during the previous final
    VoiceActivityGate gate;
    bool clipped=false; // a command was cut by lost input: the next monitoring starts at a pause, not in its rest
    void resetGate(){if(clipped)gate.missedInput();else gate.reset();}
    VoiceInputMeter captureMeter;
    quint64 decodedFrames=0;
    qreal level=0;
    QElapsedTimer levelClock;

    QVariantList alternatives;bool nativeFinal=false,stableFinal=false;
    QStringList nextReplyTerms;
    QThreadPool io;
    std::atomic<int> ioJobs{0};
    std::atomic<qint64> ioBytes{0};
    // GUI-thread submissions only; the worker only returns reservations.
    // Bound even a stalled/slow recording filesystem without ever blocking PTT.
    template <class F> bool queueIo(qint64 bytes,F &&work) {
        constexpr qint64 maxBytes=64LL*1024*1024;
        if(bytes<0||bytes>maxBytes||ioJobs.load()>=48||ioBytes.load()>maxBytes-bytes) return false;
        ++ioJobs;ioBytes.fetch_add(bytes);
        io.start([this,bytes,f=std::forward<F>(work)]() mutable {
            const auto finished=qScopeGuard([&]{ioBytes.fetch_sub(bytes);--ioJobs;});f();
        });
        return true;
    }
    bool audio = false;
    bool ready = false;
    bool preparing = false;
    bool listening = false;
    bool finishing = false;
    QString partial;
    int bytes = 0;
    struct Utterance {
        QMutex lock;QByteArray audio;int cursor=0,consumed=0,highWater=0;
        bool draining=false,closed=false,uiPosted=false;QString partial,stable;QElapsedTimer clock;
    };
    std::shared_ptr<Utterance> utterance;
};

QString LocalVoice::modelPath(const QString &applicationDirectory, const QString &overridePath) {
    if (!overridePath.isNull()) {
        bool valid=HasMoonshineFiles(overridePath);
#ifdef FOREVERTAS_PARAKEET
        valid=valid||HasParakeetFiles(overridePath);
#endif
        return valid?QDir::cleanPath(overridePath):QString{};
    }
    if (!QDir::isAbsolutePath(applicationDirectory)) return {};
    // User installs are discovered and verified on a worker only after the
    // user enables voice. Never silently search a bundled or working directory.
    return {};
}

LocalVoice::LocalVoice(const QString &modelDirectory, QObject *parent)
    : QObject(parent), d_(std::make_unique<State>(modelDirectory)) {
    d_->poll.setInterval(20);
    d_->poll.setTimerType(Qt::PreciseTimer);
    connect(&d_->poll, &QTimer::timeout, this, &LocalVoice::readAudio);
    d_->timeout.setSingleShot(true);
    connect(&d_->timeout, &QTimer::timeout, this, [this] {
        reject(QStringLiteral("Voice cancelled after two minutes. Try a shorter plan."));
    });
}

LocalVoice::~LocalVoice() {
    shutDown();
    if (d_->audio) SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void LocalVoice::shutDown() {
    ++d_->generation;
    closeDevice();
    d_->worker.clear();
    // The persistent recognizer and its optional child-process pipes belong
    // to the voice worker, not the GUI thread.
    d_->worker.start([this]{d_->decoder.reset();});
    d_->worker.waitForDone();
    d_->io.waitForDone();
    d_->closers.waitForDone();
}

QObject* LocalVoice::modelInstaller()const{return d_->installer;}
void LocalVoice::setOptionalInstaller(QObject*obj,std::function<QString()> lookup,std::function<QString()> fallback){
    if(d_->preparing||d_->ready)return;
    d_->installer=obj;d_->verifiedLocation=std::move(lookup);d_->verifiedFallback=std::move(fallback);
}
QString LocalVoice::recognizerName()const{return d_->engineName;}
QString LocalVoice::recognizerNotice()const{return d_->engineNotice;}
bool LocalVoice::monitoring()const { return d_->monitoring; }
bool LocalVoice::capturing()const {
#ifdef FOREVERTAS_VOICE_PULSE
    if(d_->pulse)return true;
#endif
    return d_->stream != nullptr;
}
qreal LocalVoice::inputLevel()const { return d_->level; }
quint64 LocalVoice::capturedFrames()const { return d_->captureMeter.frames; }
quint64 LocalVoice::decodedInputFrames()const { return d_->decodedFrames; }
void LocalVoice::setPauseMs(int ms){d_->gate.setPauseMs(ms);}
void LocalVoice::selectInput(const QString &name){
    if(d_->inputName==name)return;
    cancel(); d_->inputName=name;
}
QStringList LocalVoice::inputDevices(){
    QStringList names;
    if(!d_->audio)d_->audio=SDL_InitSubSystem(SDL_INIT_AUDIO);
    if(!d_->audio)return names;
    int count=0; auto *ids=SDL_GetAudioRecordingDevices(&count);
    for(int i=0;ids&&i<count;++i) {
        const auto name=QString::fromUtf8(SDL_GetAudioDeviceName(ids[i]));
        if(!name.isEmpty()&&!names.contains(name))names<<name;
    }
    SDL_free(ids); return names;
}
void LocalVoice::updateLevel(qreal value){
    const auto level=qBound(0., value*6.,1.);
    if(level>0 && d_->levelClock.isValid() && d_->levelClock.elapsed()<55)return;
    if(std::abs(level-d_->level)>.012 || (level==0. && d_->level!=0.)){
        d_->level=level; d_->levelClock.start(); emit levelChanged();
    }
}
bool LocalVoice::ready() const { return d_->ready; }
bool LocalVoice::preparing() const { return d_->preparing; }
bool LocalVoice::listening() const { return d_->listening; }
bool LocalVoice::finishing() const { return d_->finishing; }
QString LocalVoice::partial() const { return d_->partial; }
bool LocalVoice::nativeFinal()const{return d_->nativeFinal;}
bool LocalVoice::stableNativeFinal()const{return d_->stableFinal;}
QVariantList LocalVoice::alternatives() const {return d_->alternatives;}

void LocalVoice::invalidateModel() {
    if(preparing()||capturing()||listening()||monitoring()||finishing())return;
    d_->ready=false;d_->engineName.clear();d_->engineNotice.clear();
    d_->worker.start([this]{ d_->decoder=MakeLocalRecognizer(); });
    emit stateChanged();
}
void LocalVoice::reloadInstalled() {
    if(preparing()||capturing()||listening()||monitoring()||finishing())return;
    d_->ready=false;prepare();
}
void LocalVoice::prepare() {
    if (d_->ready || d_->preparing) return;
    d_->preparing = true;
    emit stateChanged();
    d_->worker.start([this] {
        QString path=d_->directory;
        const bool optional=bool(d_->verifiedLocation);
        if(optional)path=d_->verifiedLocation();
        bool missing=optional&&path.isEmpty();
        bool ok=false,fallbackOffer=false;QString name,notice;
#ifdef FOREVERTAS_PARAKEET
        if(HasParakeetFiles(path)){
            auto reader=MakeParakeetRecognizer(d_->verifiedLocation);
            if(reader->prepare(path)){d_->decoder=std::move(reader);ok=true;name=QStringLiteral("Parakeet Ultra");}
            else if(optional){fallbackOffer=true;notice=tr("Parakeet Ultra couldn’t start on this computer. The smaller Moonshine model is available instead.");}
        }
        if(!ok&&fallbackOffer&&d_->verifiedFallback){
            const auto prior=d_->verifiedFallback();
            if(!prior.isEmpty()&&HasMoonshineFiles(prior))path=prior;
        }
#endif
        if(!ok&&HasMoonshineFiles(path)){
            d_->decoder=MakeLocalRecognizer();ok=d_->decoder->prepare(path);
            if(ok){name=QStringLiteral("Moonshine");missing=false;
#ifdef FOREVERTAS_PARAKEET
                if(fallbackOffer)notice=tr("Parakeet Ultra is unavailable. Voice is using the installed Moonshine model.");
#endif
            }
        }
        QMetaObject::invokeMethod(this, [this, ok,missing,name,notice,fallbackOffer] {
            d_->engineName=name;d_->engineNotice=notice;
            d_->preparing = false;
            d_->ready = ok;
            emit stateChanged();
            if(!ok && (capturing()||listening()||finishing())) cancel();
            if(missing){emit modelRequired();return;}
            if(!ok&&fallbackOffer){emit smallerModelOffered();return;}
            if (!ok) emit failed(QStringLiteral("Could not load the local voice model. Typing still works."));
        }, Qt::QueuedConnection);
    });
}

void LocalVoice::setPartial(const QString &value) {
    if (d_->partial == value) return;
    d_->partial = value;
    emit partialChanged();
}

void LocalVoice::setReplyVocabulary(const QStringList& terms){
    if(listening()||finishing())return;
    d_->nextReplyTerms.clear();
    for(const auto &term:terms){if(d_->nextReplyTerms.size()>=64)break;
        const auto s=term.trimmed().toLower();if(s.size()<=64 &&
           QRegularExpression(QStringLiteral("^[a-z ]{1,64}$")).match(s).hasMatch())d_->nextReplyTerms<<s;}
}
bool LocalVoice::beginStream() { return startUtterance(false); }
bool LocalVoice::startUtterance(bool allowPreparing) {
    if ((!ready() && !(allowPreparing && preparing())) || listening() || finishing()) return false;
    const auto generation = ++d_->generation;
    d_->bytes=0;d_->utterance=std::make_shared<State::Utterance>();d_->utterance->clock.start();
    d_->capture={};
    d_->privateUtterance=d_->monitoring;
    d_->alternatives.clear();
    d_->capture.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    d_->lastId=d_->capture.id;
    d_->capture.startUtc=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    d_->capture.device=d_->nativeDevice ? QString::fromUtf8(SDL_GetAudioDeviceName(d_->nativeDevice)) :
        capturing() ? (d_->inputName.isEmpty()?QStringLiteral("default recording device"):d_->inputName) : QStringLiteral("injected PCM (not microphone)");
    d_->capture.dir=d_->nativeDevice ? RcRecordingDirectory() : QString{};
    d_->capture.native=d_->format;
    if(!d_->privateUtterance)LogVoiceEvent({{"event","start"},{"id",d_->lastId},{"device",d_->capture.device},{"capture_format",
       QString::fromLatin1(SDL_GetAudioFormatName(d_->format.format))},{"capture_hz",d_->format.freq},
       {"capture_channels",d_->format.channels},{"recognizer_hz",16000},{"recognizer_channels",1},{"recognizer_format","S16LE"}});
    d_->nativeFinal=d_->stableFinal=false;
    d_->listening = true;
    const auto terms=std::exchange(d_->nextReplyTerms,QStringList{});
    d_->worker.start([this, generation,terms] {
        if (generation == d_->generation) {d_->decoder->setReplyVocabulary(terms);d_->decoder->reset();}
    });
    d_->timeout.start(kMaxSeconds * 1000);
    emit stateChanged();
    emit utteranceStarted();
    return listening();
}

bool LocalVoice::openInput(bool allowTestRecording) {
    if (!d_->audio) d_->audio = SDL_InitSubSystem(SDL_INIT_AUDIO);
    // Bound the number of asynchronously retiring devices, even on a broken
    // audio service. Every retired handle has already lost admission.
    if(d_->retiring.load()>=4){emit failed(QStringLiteral("Microphone still closing. Please try again."));return false;}
    const SDL_AudioSpec format{SDL_AUDIO_S16LE, 1, kSampleRate};
    d_->format={SDL_AUDIO_UNKNOWN,0,0};
    SDL_AudioDeviceID device=SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
    if (!d_->inputName.isEmpty()) {
        device=0; int count=0; auto *ids=d_->audio?SDL_GetAudioRecordingDevices(&count):nullptr;
        int matches=0;
        for(int i=0;ids&&i<count;++i) {
            if(QString::fromUtf8(SDL_GetAudioDeviceName(ids[i]))==d_->inputName){device=ids[i];++matches;}
        }
        SDL_free(ids);
        // SDL IDs are session-local. Do not silently use the first of two
        // physical inputs with the saved name after unplug/reconnect.
        if(matches!=1){emit failed(matches ? QStringLiteral("Two microphones have that name. Choose System default or rename one in system settings.")
                                          : QStringLiteral("Selected microphone unavailable. Choose a microphone in Preferences."));return false;}
    }
#ifdef FOREVERTAS_VOICE_PULSE
    if(d_->audio && QByteArray(SDL_GetCurrentAudioDriver())=="pulseaudio" &&
       (!allowTestRecording || RcRecordingDirectory().isEmpty())) {
        auto source=std::make_shared<PulseVoiceInput>(d_->inputName);
        if(!source->start()){emit failed(QStringLiteral("Microphone unavailable. Check permissions or type a command."));return false;}
        d_->pulse=std::move(source);d_->format=format;d_->poll.start();return true;
    }
#endif
    if (allowTestRecording && d_->audio && !RcRecordingDirectory().isEmpty()) {
        // Explicit device-format capture. SDL's convenience stream is already
        // converted: calling its bytes "raw" loses exactly what RC diagnoses.
        d_->nativeDevice=SDL_OpenAudioDevice(device,nullptr);
        if(d_->nativeDevice && SDL_GetAudioDeviceFormat(d_->nativeDevice,&d_->format,nullptr)) {
            d_->stream=SDL_CreateAudioStream(&d_->format,&d_->format);
            if(d_->stream && SDL_BindAudioStream(d_->nativeDevice,d_->stream))
                d_->converter=SDL_CreateAudioStream(&d_->format,&format);
        }
    } else if(d_->audio) {
        d_->stream=SDL_OpenAudioDeviceStream(device,&format,nullptr,nullptr);
        if(d_->stream)SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(d_->stream),&d_->format,nullptr);
    }
    if (!d_->stream || (d_->nativeDevice&&!d_->converter) || !SDL_ResumeAudioStreamDevice(d_->stream)) {
        LogVoiceEvent({{"event","mic_open_failed"},{"reason",QString::fromUtf8(SDL_GetError())}});
        closeDevice();
        emit failed(QStringLiteral("Microphone unavailable. Check permissions or type a command."));
        return false;
    }
    d_->poll.start();
    return true;
}

void LocalVoice::pressToTalk(){
    if (capturing() || finishing() || listening()) return;
    if (!ready() && !preparing()) prepare();
    if (!openInput(true)) return;
    // The single worker queues reset, audio and final behind model load.
    // Buffering is bounded by the utterance cap; a failed load cancels the lot.
    if (!startUtterance(true)) closeDevice();
}

void LocalVoice::discardMonitorTail(){
    d_->monitorTail.clear();
    if(!listening())d_->resetGate();
}
void LocalVoice::monitor(){
    if (finishing() || listening()) return;
    if (monitoring()) {
        if(d_->permitNext)return;
        d_->permitNext=true;
        bool overflow=false;
        const auto data=d_->monitorTail.take(overflow);
        if(overflow){d_->gate.missedInput();emit failed(QStringLiteral("Next utterance overlapped processing for too long. Please repeat it."));return;}
        for(qsizetype offset=0;offset<data.size() && monitoring();offset+=kMaxFrame)
            routeAudio(data.mid(offset,kMaxFrame),false);
        return;
    }
    if(capturing())return;
    if (!ready() && !preparing()) prepare();
    if (!openInput(false)) return; // monitor mode never writes audio, even in a test build
    d_->resetGate(); d_->clipped=false; d_->monitoring=true; d_->permitNext=true; emit stateChanged();
}

bool LocalVoice::routeAudio(QByteArray pcm,bool freshFromMicrophone){
    if(pcm.isEmpty() || pcm.size()%2)return false;
    d_->captureMeter.record(pcm,freshFromMicrophone?VoiceFrameSource::Microphone:VoiceFrameSource::Buffered);
    if(freshFromMicrophone)updateLevel(VoiceActivityGate::rms(pcm));
    if(!d_->monitoring)return feedPcm(std::move(pcm));
    if(!d_->permitNext){
        if(finishing())d_->monitorTail.append(pcm);
        return true;
    }
    using Edge=VoiceActivityGate::Edge;
    d_->gate.push(pcm,[&](Edge edge,const QByteArray &data){
        if(!d_->monitoring)return false;
        if(edge==Edge::Start && !startUtterance(true))return false;
        if(edge==Edge::End){
            // Keep the SDL device open across utterances. Admission of the
            // next command is explicit, after the UI handles the prior final.
            d_->permitNext=false;
            finish();
            return false;
        }
        for(qsizetype offset=0;offset<data.size();offset+=kMaxFrame)
            if(!feedPcm(data.mid(offset,kMaxFrame)))return false;
        return true;
    });
    return d_->monitoring;
}

// The app did not read the microphone in time (it was busy) and part of the sound is gone. The microphone is fine:
// only a command that was being said is lost with it. True: go on reading.
bool LocalVoice::missedAudio(){
    if(listening()){
        // (no word of the microphone: LocalVoiceControl.qml mutes always-listening for a lost device)
        d_->clipped=monitoring();
        reject(tr("ForeverTAS was busy and missed part of that. Please say it again."));
        return false;
    }
    d_->monitorTail.missedInput();
    d_->gate.missedInput();
    return monitoring();
}

void LocalVoice::readAudio() {
    if (!listening() && !monitoring()) return;
#ifdef FOREVERTAS_VOICE_PULSE
    if(d_->pulse){
        QString error;bool missed=false;const auto packet=d_->pulse->take(error,&missed);
        if(!error.isEmpty()){reject(error);return;}
        if(missed&&!missedAudio())return;
        for(qsizetype offset=0;offset<packet.size();offset+=kMaxFrame)
            if(!routeAudio(packet.mid(offset,kMaxFrame),true))return;
        return;
    }
#endif
    if(!d_->stream)return;
    if(d_->converter){drainNative(false);return;}
    if(!listening() && SDL_GetAudioStreamAvailable(d_->stream)>10*kMaxFrame){
        SDL_ClearAudioStream(d_->stream);missedAudio();return;
    }
    // Bound a single UI turn too. Excess backlog is never treated as a
    // complete command. At normal cadence each read has about 20 ms of PCM.
    for (int i = 0; i < 10; ++i) {
        QByteArray pcm(kMaxFrame, Qt::Uninitialized);
        const int received = SDL_GetAudioStreamData(d_->stream, pcm.data(), kMaxFrame);
        if (received < 0) { reject(QStringLiteral("Could not read the microphone.")); return; }
        if (received == 0) return;
        pcm.resize(received);
        if (!routeAudio(std::move(pcm),true) || received < kMaxFrame) return;
    }
    if(listening())missedAudio();  // (else the rest is read on the next turn)
}

void LocalVoice::drainNative(bool atEnd) {
    // Limit to one real second of queued native frames. A partial utterance
    // must not be interpreted when the machine falls behind.
    const int stride=d_->format.channels*int(SDL_AUDIO_BYTESIZE(d_->format.format));
    const int available=SDL_GetAudioStreamAvailable(d_->stream);
    if(stride<=0||available<0||available>d_->format.freq*stride) {
        if(stride<=0||available<0){reject(QStringLiteral("Could not read the microphone."));return;}
        SDL_ClearAudioStream(d_->stream);SDL_ClearAudioStream(d_->converter);missedAudio();return;
    }
    QByteArray packet(std::max(stride,(16384/stride)*stride),Qt::Uninitialized);
    int left=available;
    while(left>0) {
        const int n=SDL_GetAudioStreamData(d_->stream,packet.data(),std::min(left,int(packet.size())));
        if(n<0||n%stride){reject(QStringLiteral("Native microphone read failed."));return;}
        if(!n)break;
        left-=n;
        if(!d_->capture.truncated && d_->capture.raw.size()+n<=32*1024*1024)d_->capture.raw.append(packet.constData(),n);
        else d_->capture.truncated=true;
        if(!SDL_PutAudioStreamData(d_->converter,packet.constData(),n)){reject(QStringLiteral("Microphone conversion failed."));return;}
    }
    if(atEnd&&!SDL_FlushAudioStream(d_->converter)){reject(QStringLiteral("Microphone conversion did not finish."));return;}
    for(;;) {
        QByteArray pcm(kMaxFrame,Qt::Uninitialized);
        const int n=SDL_GetAudioStreamData(d_->converter,pcm.data(),kMaxFrame);
        if(n<0){reject(QStringLiteral("Microphone conversion failed."));return;}
        if(!n)return;
        pcm.resize(n);
        if(!routeAudio(std::move(pcm),true))return;
    }
}

bool LocalVoice::feedPcm(QByteArray pcm) {
    if (!listening()) return false;
    if(pcm.isEmpty()||pcm.size()%2||pcm.size()>kMaxFrame||d_->bytes+pcm.size()>kMaxBytes||!d_->utterance){
        reject(QStringLiteral("Invalid audio frame or two-minute utterance limit reached; nothing was applied."));return false;
    }
    const auto u=d_->utterance;const quint64 generation=d_->generation;
    if(!d_->capture.dir.isEmpty()&&!d_->capture.truncated)d_->capture.processed+=pcm;
    d_->bytes+=static_cast<int>(pcm.size());
    d_->decodedFrames+=quint64(pcm.size()/2);
    {
        QMutexLocker lock(&u->lock);u->audio+=pcm;
        u->highWater=qMax(u->highWater,static_cast<int>(u->audio.size())-u->consumed);
        if(u->draining)return true;
        u->draining=true;
    }
    // One scheduled drain per utterance; never allocate a job per sound
    // callback. The complete bounded PCM outlives a stalled decoder.
    d_->worker.start([this,generation,u]{
        while(generation==d_->generation){
            QByteArray batch;
            int queuedFramesAfterBatch=0;
            {
                QMutexLocker lock(&u->lock);
                if(u->cursor>=u->audio.size()){u->draining=false;return;}
                const int pending=static_cast<int>(u->audio.size())-u->cursor;
                const int n=qMin(pending,8*1280);
                batch=u->audio.mid(u->cursor,n);u->cursor+=n;
                queuedFramesAfterBatch=(pending-n)/2;
            }
            QString partial,stable;
            const bool ok=d_->decoder->push(batch,partial,stable,queuedFramesAfterBatch);
            if(!ok){const bool lost=d_->decoder->backendUnavailable();QMetaObject::invokeMethod(this,[this,generation,lost]{
                if(generation!=d_->generation)return;
                if(lost)d_->ready=false;
                reject(lost ? tr("Speech recognition stopped. Try again to reload the model.") : tr("Voice decoding failed. Please try again."));
            },Qt::QueuedConnection);return;}
            bool post=false;{
                QMutexLocker lock(&u->lock);u->consumed+=static_cast<int>(batch.size());
                if(!u->closed){u->partial=partial;if(!stable.isNull())u->stable=stable;
                    if(!u->uiPosted){u->uiPosted=true;post=true;}}
            }
            if(post)QMetaObject::invokeMethod(this,[this,generation,u]{
                QString draft,stable;{
                    QMutexLocker lock(&u->lock);draft=u->partial;stable=std::exchange(u->stable,QString{});u->uiPosted=false;
                }
                if(generation==d_->generation&&listening()){setPartial(draft);if(!stable.isNull())emit stablePlanPrefix(stable);}
            },Qt::QueuedConnection);
        }
    });
    return true;
}

void LocalVoice::closeDevice(bool background) {
    d_->poll.stop();
    d_->timeout.stop();
    d_->monitoring=false; d_->permitNext=false; discardMonitorTail(); d_->resetGate(); updateLevel(0);
    auto *converter=std::exchange(d_->converter,nullptr);
    auto *stream=std::exchange(d_->stream,nullptr);
    const auto native=std::exchange(d_->nativeDevice,0u);
#ifdef FOREVERTAS_VOICE_PULSE
    auto pulse=std::exchange(d_->pulse,{});
    if(pulse)pulse->revoke();
    if(!pulse && !converter && !stream && !native)return;
#else
    if(!converter && !stream && !native)return;
#endif
    auto dispose=[converter,stream,native
#ifdef FOREVERTAS_VOICE_PULSE
                  ,pulse=std::move(pulse)
#endif
                  ]() mutable {
        if(converter)SDL_DestroyAudioStream(converter);
        if(stream)SDL_DestroyAudioStream(stream);
        if(native)SDL_CloseAudioDevice(native);
#ifdef FOREVERTAS_VOICE_PULSE
        pulse.reset();
#endif
    };
    if(background){
        auto *state=d_.get();++state->retiring;
        state->closers.start([state,dispose=std::move(dispose)]()mutable{dispose();--state->retiring;});
    }else dispose();
}

void LocalVoice::finish() {
    if (!listening()) return;
    if (d_->stream && !monitoring()) {
        SDL_PauseAudioStreamDevice(d_->stream);
        if(d_->converter)drainNative(true);else readAudio();
        if (!listening()) return;
    }
#ifdef FOREVERTAS_VOICE_PULSE
    if(d_->pulse&&!monitoring()) {readAudio();if(!listening())return;}
#endif
    if(monitoring())d_->timeout.stop(); else closeDevice(true);
    if(d_->utterance){QMutexLocker lock(&d_->utterance->lock);d_->utterance->closed=true;}
    d_->listening = false;
    saveCapture(QStringLiteral("release"));
    d_->finishing = true;
    const quint64 generation = d_->generation;
    emit stateChanged();
    if (generation != d_->generation) return;
    const auto u=d_->utterance;
    const bool diagnostic=!d_->privateUtterance && VoiceDiagnosticEnabled();
    d_->worker.start([this,generation,u,diagnostic] {
        if(generation!=d_->generation)return;
        auto observation=d_->decoder->finalizeWhile(diagnostic,[this,generation]{return generation==d_->generation;});
        if(generation!=d_->generation)return;
        if(d_->decoder->backendUnavailable()){
            QMetaObject::invokeMethod(this,[this,generation]{
                if(generation!=d_->generation)return;
                d_->ready=false;reject(tr("Speech recognition stopped. Try again to reload the model."));
            },Qt::QueuedConnection);
            return;
        }
        if(u){QMutexLocker lock(&u->lock);
            if(u->consumed!=u->audio.size()) {QMetaObject::invokeMethod(this,[this,generation]{if(generation==d_->generation)reject(QStringLiteral("Incomplete audio; nothing ran."));},Qt::QueuedConnection);return;}
            if(!observation.evidence.isEmpty()){observation.evidence["captured_bytes"]=u->audio.size();observation.evidence["decoded_bytes"]=u->consumed;observation.evidence["max_backlog_bytes"]=u->highWater;}
            u->audio.clear();
        }
        const auto text=observation.text;const double confidence=observation.confidence;
        const bool native=observation.finalNative,stable=observation.finalRepeated;
        const auto audit=observation.evidence; const auto alternatives=observation.alternatives.toVariantList();
        QMetaObject::invokeMethod(this, [this, generation, text, confidence,audit,alternatives,native,stable] {
            if(generation==d_->generation && !audit.isEmpty()) {
                auto event=audit;event["event"]="decoded";event["id"]=d_->lastId;LogVoiceEvent(event);
                const auto dir=RcRecordingDirectory();
                if(!dir.isEmpty()){event["utc"]=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
                    (void)d_->queueIo(QJsonDocument(event).toJson(QJsonDocument::Compact).size(),[dir,event]{(void)AppendVoiceEvent(dir,event);});}
            }
            if (generation != d_->generation) return;
            d_->alternatives=alternatives;d_->nativeFinal=native;d_->stableFinal=stable;
            d_->finishing = false;
            setPartial({});
            emit stateChanged();
            if (generation != d_->generation) return;
            if (text.isEmpty() || text.size() > 620 || text.contains(QStringLiteral("[unk]"))) {
                if(!alternatives.isEmpty())emit proposed({},0.); // suggestion only; no acoustic confidence invented
                else {
                    const auto reason=tr("I couldn't make that out. Try again or type a command.");
                    reportOutcome({},QStringLiteral("refused"),reason);emit failed(reason);
                }
            } else {
                emit proposed(text, confidence);
            }
        }, Qt::QueuedConnection);
    });
}

void LocalVoice::saveCapture(const QString &event) {
    if(d_->privateUtterance){d_->capture={};return;}
    if(d_->capture.id.isEmpty())return;
    auto receipt=std::exchange(d_->capture,CaptureReceipt{});
    receipt.endUtc=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    LogVoiceEvent({{"event",event},{"id",receipt.id},{"recognizer_bytes",d_->bytes}});
    if(!receipt.dir.isEmpty()) {
        const qint64 bytes=receipt.raw.size()+receipt.processed.size();const auto id=receipt.id;
        if(!d_->queueIo(bytes,[receipt=std::move(receipt)] {
            QString error;if(!StoreUtterance(receipt,&error))LogVoiceEvent({{"event","recording_unavailable"},{"id",receipt.id},{"reason",error}});
        })) LogVoiceEvent({{"event","recording_unavailable"},{"id",id},{"reason","private I/O backlog limit"}});
    }
}
void LocalVoice::reportOutcome(const QString &command,const QString &status,const QString &detail) {
    if(d_->privateUtterance||!VoiceDiagnosticEnabled()||d_->lastId.isEmpty())return;
    QJsonObject event{{"event","outcome"},{"id",d_->lastId},{"command",command.left(120)},{"status",status.left(80)},{"detail",detail.left(512)},{"utc",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    LogVoiceEvent(event);const auto dir=RcRecordingDirectory();if(!dir.isEmpty())(void)d_->queueIo(QJsonDocument(event).toJson(QJsonDocument::Compact).size(),[dir,event]{(void)AppendVoiceEvent(dir,event);});
}
void LocalVoice::cancel() {
    saveCapture(QStringLiteral("cancel"));
    ++d_->generation;
    d_->utterance.reset();
    closeDevice(true);
    if (!d_->preparing) d_->worker.clear();
    d_->listening = d_->finishing = false;
    setPartial({});
    emit stateChanged();
}

void LocalVoice::reject(const QString &reason) {
    reportOutcome({},QStringLiteral("refused"),reason);
    cancel();
    emit failed(reason);
}

}  // namespace forevertas::app
