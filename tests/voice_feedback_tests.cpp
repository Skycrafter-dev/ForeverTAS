#include "app/voice_feedback_log.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <iostream>

using forevertas::app::VoiceFeedbackLog;
static QList<QJsonObject> records(const QString &path){
    QList<QJsonObject> rows;QDir d(path);
    for(const auto &name:d.entryList({"commands-*.jsonl"},QDir::Files,QDir::Name)){
        QFile f(d.filePath(name));if(!f.open(QIODevice::ReadOnly))return {};
        while(!f.atEnd())rows<<QJsonDocument::fromJson(f.readLine()).object();
    }
    return rows;
}
#define CHECK(x) if(!(x)){std::cerr<<"failed line "<<__LINE__<<": "<<#x<<"\n";return 1;}
int main(int argc,char **argv){
    QCoreApplication app(argc,argv);QTemporaryDir tmp;CHECK(tmp.isValid());
    const auto path=tmp.filePath("app-data/voice-feedback");
    VoiceFeedbackLog log(path,113);
    const auto append=[&](bool on,QString source,QString text,QString status){
        return log.append(on,source,"Parakeet Ultra","test-module",text,"search.test",status,"shown message","2026-01-02T03:04:05.001Z");
    };
    CHECK(append(false,"spoken","private fixture","ok"));CHECK(!QDir(path).exists());
    CHECK(log.failedText().isEmpty());CHECK(log.clear());CHECK(!QDir(path).exists());
    CHECK(append(true,"spoken","worked","ok"));CHECK(append(true,"typed","typo","invalid"));
    CHECK(append(true,"spoken","refused case","blocked"));CHECK(append(true,"spoken","question","choices"));
    auto rows=records(path);CHECK(rows.size()==4);CHECK(rows[0]["engine"]=="Parakeet Ultra");CHECK(rows[0]["voice_module_version"]=="test-module" && rows[0]["module_answered"]==true);
    CHECK(rows[1]["source"]=="typed"&&rows[1]["engine"]=="typed"&&rows[1]["outcome"]=="not understood");
    const auto copy=log.failedText();CHECK(copy.contains("typo")&&copy.contains("refused case")&&copy.contains("question")&&!copy.contains("worked"));
    CHECK(append(false,"typed","do not keep","blocked"));CHECK(records(path).size()==4);
    {QLockFile busy(QDir(path).filePath(".feedback.lock"));CHECK(busy.tryLock());
      bool ok=true;CHECK(log.failedText(&ok).isEmpty() && !ok);}
    {VoiceFeedbackLog empty(tmp.filePath("absent"));bool ok=false;CHECK(empty.failedText(&ok).isEmpty() && ok);}
    for(int i=4;i<405;++i)CHECK(append(true,"typed",QString::number(i),"ok"));
    rows=records(path);CHECK(rows.size()==113);CHECK(rows.front()["sequence"].toInteger()==292);CHECK(rows.last()["sequence"].toInteger()==404);
    for(int i=0;i<rows.size();++i)CHECK(rows[i]["transcript"].toString()==QString::number(292+i));
    QFile neighbor(QDir(path).filePath("notes.txt"));CHECK(neighbor.open(QIODevice::WriteOnly));neighbor.write("retain");neighbor.close();
    CHECK(log.clear());CHECK(!log.exists());CHECK(records(path).isEmpty());CHECK(QFile::exists(neighbor.fileName()));
    // A one-record window exercises rotation when oldest and newest share one page.
    VoiceFeedbackLog single(path,1);
    for(int i=0;i<102;++i)CHECK(single.append(true,"typed","unused","v",QString::number(i),"x","ok","done","now"));
    rows=records(path);CHECK(rows.size()==1&&rows.front()["transcript"]=="101");
    // Seed valid pages immediately below capacity. Focus the real I/O on the
    // shipping boundary, instead of racing Windows filesystem scanners through
    // 5,002 successive QSaveFile replacements. The earlier smaller windows still
    // exercise starting empty, appending, locks and crossing page boundaries.
    VoiceFeedbackLog shipping(tmp.filePath("shipping"));
    QDir shippingDir(shipping.folder());
    CHECK(QDir().mkpath(shipping.folder()));
    constexpr int recordsPerPage = 100;
    for (int page = 0; page < 50; ++page) {
        const auto name = QStringLiteral("commands-%1.jsonl").arg(page, 14, 10, QChar('0'));
        QFile file(shippingDir.filePath(name));
        CHECK(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QByteArray payload;
        for (int offset = 0; offset < recordsPerPage; ++offset) {
            const int sequence = page * recordsPerPage + offset;
            if (sequence >= 4999) break;
            payload += QJsonDocument(QJsonObject{{"sequence",sequence},{"transcript",QString::number(sequence)}})
                       .toJson(QJsonDocument::Compact) + '\n';
        }
        CHECK(file.write(payload)==payload.size());
        CHECK(file.flush());
    }
    for (int i = 4999; i < 5002; ++i) {
        CHECK(shipping.append(true,"typed","","",QString::number(i),"help","ok","done","now","installed-V"));
        rows=records(shipping.folder());
        const int oldest=i-4999;
        CHECK(rows.size()==5000 && rows.front()["sequence"].toInteger()==oldest && rows.last()["sequence"].toInteger()==i);
        CHECK(rows.last()["voice_module_version"]=="installed-V" && rows.last()["module_answered"]==false);
    }
    // Clamping an excessive requested capacity also keeps the hard cap.
    VoiceFeedbackLog oversized(shipping.folder(),6000);
    CHECK(oversized.append(true,"typed","","","5002","help","ok","done","now","installed-V"));
    rows=records(shipping.folder());
    CHECK(rows.size()==5000);
    for(int i=0;i<rows.size();++i)CHECK(rows[i]["sequence"].toInteger()==i+3);
    std::cout<<"Feedback opt-in, spoken + typed fields, failed-only copy, exact retention, private clear passed.\n";
}
