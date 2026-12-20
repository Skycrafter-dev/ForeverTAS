// Integration fixture: only the direct worker started by this test; synthetic silence, no mic.
#include "app/local_parakeet.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QThread>
#include <csignal>
#include <iostream>
#include <unistd.h>
using namespace forevertas::app;
static pid_t ownWorker() {
    const auto pid=QCoreApplication::applicationPid();
    QFile f(QString("/proc/self/task/%1/children").arg(pid));
    if(!f.open(QIODevice::ReadOnly))return -1;
    const auto expected=QFileInfo(QCoreApplication::applicationDirPath()+"/voice/parakeet/forevertas-parakeet-worker").canonicalFilePath();
    for(const auto &word:f.readAll().simplified().split(' ')){
        bool ok=false;const auto child=word.toLongLong(&ok);
        if(ok && child>1 && !expected.isEmpty() && QFileInfo(QString("/proc/%1/exe").arg(child)).symLinkTarget()==expected)return child;
    }
    return -1;
}
int main(int argc,char **argv){
    QCoreApplication app(argc,argv);
    const auto path=qEnvironmentVariable("FOREVERTAS_QA_PARAKEET_MODEL");
    if(path.isEmpty())return 77; // No user profile, network access or implicit model installation.
    auto r=MakeParakeetRecognizer();
    if(!r->prepare(path))return 2;
    QString p,s;QByteArray audio(32000,0);
    r->reset();if(!r->push(audio,p,s))return 3;
    int bad=0;
    int polls=0; auto canceled=r->finalizeWhile(true,[&]{return ++polls==1;});
    if(polls<2 || !canceled.evidence.isEmpty() || !canceled.text.isEmpty()){std::cerr<<"canceled inference kept running\n";++bad;}
    // An ordinary new turn must still complete after cancellation.
    r->reset();if(!r->push(audio,p,s) || r->finalize(true).evidence.value("frames_16khz").toInt()!=16000){std::cerr<<"replacement turn did not finish\n";++bad;}
    const auto worker=ownWorker();if(worker<=1||::kill(worker,SIGTERM)!=0)return 4;
    QElapsedTimer t;t.start();while(t.elapsed()<2500 && QFileInfo::exists(QString("/proc/%1").arg(worker))){app.processEvents();QThread::msleep(5);}
    if(QFileInfo::exists(QString("/proc/%1").arg(worker)))return 5;
    r->reset();bool accepted=r->push(audio,p,s);auto final=accepted?r->finalize(true):LocalRecognition{};
    if(!accepted||final.evidence.value("frames_16khz").toInt()!=16000){std::cerr<<"next turn could not recover exited worker; replacement="<<ownWorker()<<" accepted="<<accepted<<" frames="<<final.evidence.value("frames_16khz").toInt(-1)<<"\n";++bad;}
    std::cout<<"lifecycle failures: "<<bad<<"\n";return bad?1:0;
}
