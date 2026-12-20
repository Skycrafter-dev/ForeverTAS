#include <QDir>
#include "diagnostics/diagnostics_log.h"
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonObject>
// Synthetic-device-only QA. Never open a hardware microphone from this tool.
// Input: "dummy" for quiet input, or absolute path to generated raw PCM in the virtual device’s reported format.
#include "app/local_voice.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFile>
#include <QTimer>
#include <SDL3/SDL.h>
#include <iostream>
#include <algorithm>
#ifdef _WIN32
# ifndef NOMINMAX
#  define NOMINMAX
# endif
# include <windows.h>
#else
# include <sys/resource.h>
#endif
namespace {
double processCpuSeconds(){
#ifdef _WIN32
    FILETIME start,stop,kernel,user;
    if(!GetProcessTimes(GetCurrentProcess(),&start,&stop,&kernel,&user))return -1.;
    auto ticks=[](FILETIME v){return (static_cast<quint64>(v.dwHighDateTime)<<32)|v.dwLowDateTime;};
    return (ticks(kernel)+ticks(user))*1e-7;
#else
    rusage r{};if(getrusage(RUSAGE_SELF,&r))return -1.;
    return r.ru_utime.tv_sec+r.ru_stime.tv_sec+(r.ru_utime.tv_usec+r.ru_stime.tv_usec)*1e-6;
#endif
}
}
// Exercise the real LocalVoice stream and model without a device. A held key
// may precede the first audio callback by well over 150 ms. Pace actual PCM so
// the decoder is caught up despite that delay; the UI needs nonempty partials
// *during* the hold, not a good final after it. Supply generated mono S16LE/16k.
static int fallbackCheck(QCoreApplication &app,const QString &parakeet,const QString &moonshine){
    using forevertas::app::LocalVoice;
    // Run from an isolated test layout WITHOUT the Parakeet worker, with
    // real valid models. Do not remove/damage a live runtime to test fallback.
    if(!QDir::isAbsolutePath(parakeet)||!QDir::isAbsolutePath(moonshine)||
       QDir(app.applicationDirPath()+"/voice/parakeet").exists())return 2;
    bool prompted=false;
    {
        LocalVoice missing("");
        missing.setOptionalInstaller(nullptr,[]{return QString();},[&]{return moonshine;});
        QObject::connect(&missing,&LocalVoice::modelRequired,&app,[&]{prompted=true;app.quit();});
        QTimer stop;stop.setSingleShot(true);QObject::connect(&stop,&QTimer::timeout,&app,&QCoreApplication::quit);stop.start(20000);
        missing.prepare();app.exec();
        if(!prompted||missing.ready()||missing.capturing())return 3;
    }
    LocalVoice fallback("");
    fallback.setOptionalInstaller(nullptr,[&]{return parakeet;},[&]{return moonshine;});
    QObject::connect(&fallback,&LocalVoice::stateChanged,&app,[&]{if(!fallback.preparing())app.quit();});
    QTimer stop;stop.setSingleShot(true);QObject::connect(&stop,&QTimer::timeout,&app,&QCoreApplication::quit);stop.start(25000);
    fallback.prepare();app.exec();
    const bool ok=fallback.ready()&&fallback.recognizerName()=="Moonshine"&&fallback.recognizerNotice().contains("using the installed Moonshine")&&!fallback.capturing();
    if(ok)std::cout<<"Selected absent model prompted even with Moonshine cached; selected installed Parakeet with missing runtime fell back to the real Moonshine decoder with a visible notice. No input device opened.\n";
    return ok?0:4;
}
static int delayedHold(QCoreApplication &app,const QString &model,const QString &file){
    QFile input(file);
    if(!QFileInfo(file).isAbsolute()||!input.open(QIODevice::ReadOnly)||
       input.size()<32000||input.size()>30*32000||input.size()%2)return 2;
    forevertas::app::LocalVoice voice(model);
    QElapsedTimer total,capture;total.start();
    bool released=false,started=false;
    int edits=0,firstMs=-1;QString last;
    QObject::connect(&voice,&forevertas::app::LocalVoice::partialChanged,[&]{
        if(!released&&voice.listening()&&!voice.partial().isEmpty()&&voice.partial()!=last){
            last=voice.partial();if(edits++==0)firstMs=int(capture.elapsed());}});
    QObject::connect(&voice,&forevertas::app::LocalVoice::failed,[&](QString why){
        std::cerr<<why.toStdString()<<"\n";app.exit(3);});
    QObject::connect(&voice,&forevertas::app::LocalVoice::proposed,[&](QString text,double){
        std::cout<<"while_held_edits="<<edits<<" first_partial_ms="<<firstMs<<" final="<<text.toStdString()<<"\n";
        app.exit(released&&edits>0&&!text.trimmed().isEmpty()?0:4);});
    voice.prepare();
    QTimer tick;tick.setTimerType(Qt::PreciseTimer);tick.setInterval(10);
    QObject::connect(&tick,&QTimer::timeout,[&]{
        if(total.elapsed()>45000){app.exit(5);return;}
        if(!started&&voice.ready()){if(!voice.beginStream()){app.exit(6);return;}started=true;capture.start();}
        if(!started||released||capture.elapsed()<600)return;
        // A 600 ms mic-open delay with an empty queue, then real-time 20 ms frames.
        while(!input.atEnd()&&input.pos()/32+20<=capture.elapsed()-600){
            if(!voice.feedPcm(input.read(640))){app.exit(7);return;}
        }
        if(input.atEnd()){released=true;voice.finish();}
    });
    tick.start();return app.exec();
}
int main(int argc,char **argv){
    QCoreApplication app(argc,argv);
    if(argc==4&&QString::fromLocal8Bit(argv[1])=="--fallback-test")return fallbackCheck(app,QString::fromLocal8Bit(argv[2]),QString::fromLocal8Bit(argv[3]));
    if(argc==5&&QString::fromLocal8Bit(argv[1])=="--diagnostic-hold"){
        // Synthetic fixture, private temporary developer log; no recordings or
        // access to any pre-existing log or speech. The store is not enabled.
        const QByteArray mode(argv[4]);if(mode!="0"&&mode!="1")return 2;
        qunsetenv("FOREVERTAS_VOICE_RECORDINGS_DIR");qputenv("FOREVERTAS_VOICE_DIAGNOSTICS",mode);
        QTemporaryDir tmp;if(!tmp.isValid())return 2;
        const auto path=tmp.filePath("capture.log");if(!forevertas::diagnostics::OpenLog(path.toStdString()))return 2;
        const int run=delayedHold(app,QString::fromLocal8Bit(argv[2]),QString::fromLocal8Bit(argv[3]));if(run)return run;
        QFile file(path);if(!file.open(QIODevice::ReadOnly))return 2;
        int n=0;while(!file.atEnd()){const auto line=file.readLine();const int pos=line.indexOf("voice {");if(pos<0)continue;
            const auto o=QJsonDocument::fromJson(line.mid(pos+6)).object();if(o["event"]!="decoded")continue;
            ++n;if(o["final_transcript"].toString().compare("enable tree search",Qt::CaseInsensitive)!=0||
                   !o.contains("ranked_alternatives")||!o["ranked_alternatives"].isNull()||!o.contains("confidence")||!o["confidence"].isNull())return 7;
        }
        if(n!=(mode=="1"?1:0))return 8;
        std::cout<<"decoded events: "<<n<<" (synthetic only)\n";return 0;
    }
    if(argc==4&&QString::fromLocal8Bit(argv[1])=="--delayed-hold")
        return delayedHold(app,QString::fromLocal8Bit(argv[2]),QString::fromLocal8Bit(argv[3]));
    if(argc!=5){std::cerr<<"MODEL dummy|GENERATED-PCM hold|monitor SECONDS or --delayed-hold MODEL GENERATED-S16LE-16KHZ\n";return 2;}
    const QString file=QString::fromLocal8Bit(argv[2]),mode=QString::fromLocal8Bit(argv[3]);
    const bool silent=file=="dummy",hold=mode=="hold";
    bool ok=false;const int seconds=QString::fromLocal8Bit(argv[4]).toInt(&ok);
    if(!ok||seconds<2||seconds>30||(!hold&&mode!="monitor")||
       (!silent&&(!QFileInfo(file).isAbsolute()||!QFileInfo(file).isFile())))return 2;
    const QByteArray driver=silent?"dummy":"disk";
    // Force exactly one known virtual SDL backend; refuse platform fallback.
    qputenv("SDL_AUDIO_DRIVER",driver);qputenv("SDL_AUDIODRIVER",driver);
    qputenv(SDL_HINT_AUDIO_CHANNELS,"1"); qputenv(SDL_HINT_AUDIO_FREQUENCY,"16000");
    qputenv(SDL_HINT_AUDIO_FORMAT,"S16LE"); qputenv(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES,"320");
    if(!silent)qputenv(SDL_HINT_AUDIO_DISK_INPUT_FILE,file.toUtf8());
    if(!SDL_InitSubSystem(SDL_INIT_AUDIO) || QByteArray(SDL_GetCurrentAudioDriver())!=driver)return 3;
    forevertas::app::LocalVoice voice(QString::fromLocal8Bit(argv[1]));
    QElapsedTimer total,measure;total.start();double startCpu=0,endCpu=0,wall=0;int starts=0,finals=0,errors=0;
    bool started=false,early=false;QString text;int nonemptyPartials=0;double peakLevel=0;
    QObject::connect(&voice,&forevertas::app::LocalVoice::partialChanged,[&]{if(!voice.partial().isEmpty())++nonemptyPartials;});
    QObject::connect(&voice,&forevertas::app::LocalVoice::levelChanged,[&]{peakLevel=std::max(peakLevel,voice.inputLevel());});
    QObject::connect(&voice,&forevertas::app::LocalVoice::utteranceStarted,[&]{++starts;});
    QObject::connect(&voice,&forevertas::app::LocalVoice::proposed,[&](QString t,double){++finals;text=t;});
    QObject::connect(&voice,&forevertas::app::LocalVoice::failed,[&](QString why){++errors;if(errors<=2)std::cerr<<why.toStdString()<<"\n";});
    auto measureNow=[&]{started=true;measure.start();startCpu=processCpuSeconds();};
    voice.prepare();
    if(hold){early=voice.preparing();measureNow(); voice.pressToTalk();}
    QTimer tick;tick.setInterval(10);
    QObject::connect(&tick,&QTimer::timeout,[&]{
        if(total.elapsed()>45000){app.exit(5);return;}
        if(!started && voice.ready()){measureNow();voice.monitor();}
        if(!started)return;
        if(!hold && measure.elapsed()<seconds*1000 && !voice.finishing()&&!voice.listening())voice.monitor();
        if(measure.elapsed()<seconds*1000)return;
        if(hold&&voice.listening())voice.finish();
        if(voice.finishing())return;
        if(wall==0.){wall=measure.elapsed()*.001;endCpu=processCpuSeconds();voice.cancel();}
        app.exit(0);
    });tick.start();const int exit=app.exec();
    const auto audioSeconds=voice.capturedFrames()/16000.;
    std::cout<<"mode="<<mode.toStdString()<<" driver="<<driver.constData()<<" seconds="<<wall<<" cpu_s="<<endCpu-startCpu
        <<" input_s="<<audioSeconds<<" decoder_input_s="<<voice.decodedInputFrames()/16000.<<" cpu_per_audio_s="<<(audioSeconds>0?(endCpu-startCpu)/audioSeconds:0)
        <<" cores="<<(wall>0?(endCpu-startCpu)/wall:0)<<" starts="<<starts<<" finals="<<finals<<" errors="<<errors
        <<" live_partials="<<nonemptyPartials<<" peak_level="<<peakLevel<<" cold_hold="<<early<<" final="<<text.toStdString()<<"\n";
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return exit?exit:(!started||wall<=0||startCpu<0||endCpu<0||errors>0||(!silent&&(finals<1||text.trimmed().isEmpty()))||(!hold&&silent&&starts!=0));
}
