// Called only by pulse_voice_input_tests.py, on its isolated null devices.
#include "app/pulse_voice_input.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QFileInfo>
#include <iostream>
#include <algorithm>

int main(int argc,char **argv){
    QCoreApplication app(argc,argv);
    const auto server=qEnvironmentVariable("PULSE_SERVER");
    if(argc!=2 || server!=QStringLiteral("unix:")+QString::fromLocal8Bit(argv[1]) ||
       !QFileInfo(QString::fromLocal8Bit(argv[1])).fileName().startsWith("private-forevertas-qa"))return 2;
    forevertas::app::PulseVoiceInput mic(QStringLiteral("ForeverTAS_QA_Input"));
    if(!mic.start())return 3;
    QString error;QElapsedTimer clock;clock.start();qint64 frames=0,warm=-1,warmMs=0,firstMs=-1;
    // A completely idle null sink can initially be asleep; start the
    // throughput interval from delivered media, not from socket creation.
    // Report and bound initial delivery separately rather than hiding it.
    while(clock.elapsed()<8500 && (warm<0 || clock.elapsed()-warmMs<3600)){
        QThread::msleep(20);const auto data=mic.take(error);
        if(!error.isEmpty()){std::cerr<<error.toStdString()<<std::endl;return 4;}
        if(!data.isEmpty()&&firstMs<0)firstMs=clock.elapsed();
        frames+=data.size()/2;
        if(warm<0&&firstMs>=0&&clock.elapsed()-firstMs>=500){warm=frames;warmMs=clock.elapsed();}
    }
    const double rate=1000.*(frames-warm)/std::max<qint64>(1,clock.elapsed()-warmMs);
    std::cout<<"idle null sink first PCM "<<firstMs<<" ms, observed steady input "<<rate<<" Hz"<<std::endl;
    if(firstMs<0||firstMs>3500||warm<=0||rate<14500.||rate>17500.)return 5;
    mic.revoke();QThread::msleep(120);if(!mic.take(error).isEmpty())return 6;
    forevertas::app::PulseVoiceInput missing(QStringLiteral("No such QA microphone"));
    if(!missing.start())return 7;
    clock.restart();
    while(error.isEmpty()&&clock.elapsed()<2800){QThread::msleep(15);if(!missing.take(error).isEmpty())return 8;}
    if(error.isEmpty())return 9;
    std::cout<<"PASS: named virtual input "<<rate<<" frames/s; revoke stopped input; missing microphone did not fall back.\n";
}
