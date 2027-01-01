#include "app/pulse_voice_input.h"
#include <pulse/pulseaudio.h>
#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <algorithm>
#include <atomic>
#include <utility>

namespace forevertas::app {
struct PulseVoiceInput::State {
    explicit State(QString choice) : selected(std::move(choice)) {}
    const QString selected;
    QByteArray source, pcm;
    QString error;
    bool missed=false;
    QMutex lock;
    std::atomic_bool accepting{true}, ready{false};
    QElapsedTimer connecting;
    pa_threaded_mainloop *loop=nullptr;
    pa_context *context=nullptr;
    pa_stream *stream=nullptr;
    bool started=false;
    int matches=0;
    void fail(const QString &message) {
        QMutexLocker locker(&lock);
        if(accepting.exchange(false)){error=message;pcm.clear();}
    }
    static void state(pa_context *ctx,void *arg){
        auto &s=*static_cast<State*>(arg);
        if(!s.accepting.load())return;
        switch(pa_context_get_state(ctx)){
        case PA_CONTEXT_READY:
            if(s.selected.isEmpty()){s.open();break;}
            if(auto *op=pa_context_get_source_info_list(ctx,&sourceInfo,&s))pa_operation_unref(op);
            else s.fail(QStringLiteral("Could not enumerate the selected microphone."));
            break;
        case PA_CONTEXT_FAILED:case PA_CONTEXT_TERMINATED:s.fail(QStringLiteral("Microphone connection closed."));break;
        default:break;
        }
    }
    static void sourceInfo(pa_context*,const pa_source_info *i,int end,void *arg){
        auto &s=*static_cast<State*>(arg);
        if(!s.accepting.load())return;
        if(end){
            if(end>0&&s.matches==1)s.open();
            else s.fail(QStringLiteral("Selected microphone unavailable or ambiguous. Choose a microphone in Preferences."));
        }else if(i && i->name && i->description && QString::fromUtf8(i->description)==s.selected){
            ++s.matches;s.source=i->name;
        }
    }
    void open(){
        const pa_sample_spec audio{PA_SAMPLE_S16LE,16000,1};
        stream=pa_stream_new(context,"Voice input",&audio,nullptr);
        if(!stream){fail(QStringLiteral("Could not create microphone stream."));return;}
        pa_stream_set_state_callback(stream,&streamState,this);
        pa_stream_set_read_callback(stream,&read,this);
        pa_buffer_attr a{32000U,static_cast<uint32_t>(-1),static_cast<uint32_t>(-1),static_cast<uint32_t>(-1),640U};
        const auto flags=static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY | (source.isEmpty()?0:PA_STREAM_DONT_MOVE));
        if(pa_stream_connect_record(stream,source.isEmpty()?nullptr:source.constData(),&a,flags)<0)
            fail(QStringLiteral("Could not open the selected microphone."));
    }
    static void streamState(pa_stream *in,void *arg){
        auto &s=*static_cast<State*>(arg);
        switch(pa_stream_get_state(in)){
        case PA_STREAM_READY:s.ready=true;break;
        case PA_STREAM_FAILED:case PA_STREAM_TERMINATED:s.fail(QStringLiteral("Microphone stream closed."));break;
        default:break;
        }
    }
    static void read(pa_stream *in,size_t,void *arg){
        auto &s=*static_cast<State*>(arg);
        while(s.accepting.load()){
            const auto bytes=pa_stream_readable_size(in);
            if(!bytes)return;
            const void *data=nullptr;size_t n=0;
            if(bytes==static_cast<size_t>(-1)||pa_stream_peek(in,&data,&n)<0){s.fail(QStringLiteral("Could not read the microphone."));return;}
            if(!n)return;
            {
                QMutexLocker locker(&s.lock);
                if(!s.accepting.load())return;
                if(n%2){s.accepting=false;s.pcm.clear();s.error=QStringLiteral("Could not read the microphone.");return;}
                // At most one second of undelivered PCM. The reader is told about the gap, so that it never
                // decodes a clipped command; the microphone itself is fine and goes on.
                if(s.pcm.size()+static_cast<qsizetype>(n)>32000){s.pcm.clear();s.missed=true;}
                if(n>32000)s.missed=true;
                else if(data)s.pcm.append(static_cast<const char*>(data),static_cast<qsizetype>(n));
                else s.pcm.append(QByteArray(static_cast<qsizetype>(n),'\0'));
            }
            if(pa_stream_drop(in)<0){s.fail(QStringLiteral("Could not advance microphone input."));return;}
        }
    }
};
PulseVoiceInput::PulseVoiceInput(const QString &name):d_(std::make_unique<State>(name)){}
bool PulseVoiceInput::start(){
   auto &s=*d_;s.connecting.start();
   s.loop=pa_threaded_mainloop_new();
   if(!s.loop)return false;
   s.context=pa_context_new(pa_threaded_mainloop_get_api(s.loop),"ForeverTAS Voice");
   if(!s.context)return false;
   pa_context_set_state_callback(s.context,&State::state,&s);
   if(pa_context_connect(s.context,nullptr,PA_CONTEXT_NOAUTOSPAWN,nullptr)<0)return false;
   s.started=pa_threaded_mainloop_start(s.loop)>=0;return s.started;
}
QByteArray PulseVoiceInput::take(QString &error,bool *missed){
    if(!d_->ready.load()&&d_->connecting.elapsed()>2500)d_->fail(QStringLiteral("Timed out opening the microphone."));
    QMutexLocker locker(&d_->lock);error=std::exchange(d_->error,{});
    const bool gap=std::exchange(d_->missed,false);if(missed)*missed=gap;return std::exchange(d_->pcm,{});
}
void PulseVoiceInput::revoke(){
    d_->accepting=false;QMutexLocker locker(&d_->lock);d_->pcm.clear();
}
PulseVoiceInput::~PulseVoiceInput(){
    revoke();auto &s=*d_;
    if(s.started)pa_threaded_mainloop_stop(s.loop);
    if(s.stream){pa_stream_set_read_callback(s.stream,nullptr,nullptr);pa_stream_set_state_callback(s.stream,nullptr,nullptr);pa_stream_disconnect(s.stream);pa_stream_unref(s.stream);}
    if(s.context){pa_context_set_state_callback(s.context,nullptr,nullptr);pa_context_disconnect(s.context);pa_context_unref(s.context);}
    if(s.loop)pa_threaded_mainloop_free(s.loop);
}
}
