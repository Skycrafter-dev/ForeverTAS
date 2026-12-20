#include "app/voice_model_installer.h"
#include <QSettings>
#include "voice_model_manifest.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <cstring>

namespace forevertas::app {
class FakeReply final : public QNetworkReply {
public:
    FakeReply(QObject *p, const QNetworkRequest &req, QByteArray body, bool online) :
        QNetworkReply(p), data(std::move(body)) {
        setRequest(req); setUrl(req.url()); open(QIODevice::ReadOnly);
        QTimer::singleShot(0, this, [this, online] {
            if (isFinished()) return;
            if (!online) { setError(HostNotFoundError, "offline"); emit errorOccurred(error()); }
            else { setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200); emit readyRead(); }
            if (!isFinished()) { setFinished(true); emit finished(); }
        });
    }
    void abort() override {
        if (isFinished()) return;
        setError(OperationCanceledError, "cancelled"); setFinished(true); emit finished();
    }
    qint64 bytesAvailable() const override { return data.size()-pos + QIODevice::bytesAvailable(); }
    qint64 readData(char *p, qint64 n) override {
        n = qMin<qint64>(n, data.size()-pos); if (!n) return -1;
        std::memcpy(p, data.constData()+pos, n); pos+=n; return n;
    }
private: QByteArray data; qsizetype pos=0;
};
class FakeNetwork final : public QNetworkAccessManager {
public:
    QHash<QString,QByteArray> content{{"a.ort","ABC"},{"b.bin","DEFG"}};
    bool online=true; int count=0;
    QNetworkReply *createRequest(Operation op, const QNetworkRequest &req, QIODevice*) override {
        ++count;
        if(op!=GetOperation || req.url().scheme()!="https" || req.url().host()!="download.moonshine.ai"
           || req.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt()!=QNetworkRequest::SameOriginRedirectPolicy)
            qFatal("unexpected network operation");
        return new FakeReply(this,req,content.value(req.url().fileName()),online);
    }
};
class VoiceModelInstallerTest {
public:
// Manual release gate, not registered as a networked CTest: only accepts an
// explicitly-created private QA root. No ambient user cache or real microphone.
static int cacheGate(const QString &verb,const QString &root) {
    // This offline manual gate uses the same explicit selector/default as the real app.
    VoiceModelInstaller selection;
    const QByteArray manifest=selection.engine()=="parakeet"?kParakeetModelManifest:kMoonshineModelManifest;
    if (!QDir::isAbsolutePath(root) || !QFileInfo(QDir(root).filePath(".ft-qa-consent")).isFile()) return 2;
    const auto cache=QDir(root).filePath("voice"); QString e;
    if(verb=="--check-cache") {
        auto path=VoiceModelInstaller::verified(cache,manifest,&e);
        std::printf("%s\n",path.isEmpty()?qPrintable(e):"verified offline speech model");
        return path.isEmpty()?1:0;
    }
    if(verb!="--install-cache")return 2;
    VoiceModelInstaller ctl(nullptr,cache,manifest,nullptr);
    QEventLoop loop; int code=2; QTimer timeout; timeout.setSingleShot(true);
    QObject::connect(&timeout,&QTimer::timeout,&loop,[&](){ctl.cancel();});
    QObject::connect(&ctl,&VoiceModelInstaller::finished,&loop,[&](bool ok){code=ok?0:1;loop.quit();});
    timeout.start(300000); ctl.startDownload();if(ctl.busy())loop.exec();
    std::printf("%s (%d%%)\n",code==0?"consented exact model activated":qPrintable(ctl.error()),ctl.progress());
    return code;
}
static int run() {
    FakeNetwork net; QTemporaryDir tmp; auto root=tmp.filePath("data/voice");
    QJsonArray rows;
    for (const QString &name : {QStringLiteral("a.ort"),QStringLiteral("b.bin")}) {
        const auto bytes=net.content[name];
        rows.append(QJsonObject{{"name",name},{"url","https://download.moonshine.ai/test/"+name},
            {"size",bytes.size()},{"sha256",QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())}});
    }
    QByteArray m=QJsonDocument(QJsonObject{{"schema",1},{"id","test-model"},{"total_size",7},{"files",rows}}).toJson();
    VoiceModelInstaller ctl(&net,root,m,nullptr);
    auto path = [&]() {return VoiceModelInstaller::verified(root,m,nullptr);};
    auto leftovers = [&]() {return QDir(root).entryList(QDir::AllEntries|QDir::Hidden|QDir::NoDotAndDotDot).join('|');};
    auto start = [&](bool cancel=false) {
        QEventLoop loop; int result=-1; QTimer timeout; timeout.setSingleShot(true);
        QObject::connect(&timeout,&QTimer::timeout,&loop,&QEventLoop::quit);
        auto conn=QObject::connect(&ctl,&VoiceModelInstaller::finished,&loop,[&](bool ok){result=ok?1:0;loop.quit();});
        timeout.start(5000); ctl.startDownload(); if(cancel) ctl.cancel(); if(result<0) loop.exec();
        QObject::disconnect(conn); return result;
    };
    auto check=[&](bool b,const char *label) {std::printf("%s: %s\n",b?"PASS":"FAIL",label);return b?0:1;};
    int bad=0; auto test=[&](bool b,const char *s){bad+=check(b,s);};
    test(tmp.isValid() && path().isEmpty() && net.count==0 && !QFileInfo::exists(root),"offline missing model inspected without network or writes");
    // A normal app close during a consented, unfinished transfer must not
    // activate staged files, keep the lock, or deliver finished after closing.
    int lateResults = 0;
    {
        VoiceModelInstaller closing(&net,root,m,nullptr);
        QObject::connect(&closing,&VoiceModelInstaller::finished,QCoreApplication::instance(),
                         [&](bool){++lateResults;});
        closing.startDownload();
        test(closing.busy() && net.count == 1, "weight transfer active before close");
    }
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    test(lateResults == 0 && path().isEmpty() && leftovers().isEmpty(), "close releases weight stage and lock without activation");
    net.online=false; test(start()==0 && ctl.error().contains("offline") && path().isEmpty() && leftovers().isEmpty(),"no network fails cleanly and removes partial");
    net.online=true; net.content["b.bin"]="DEFX";
    test(start()==0 && ctl.error().contains("checksum") && path().isEmpty() && leftovers().isEmpty(),"same-size corrupt last file rejected; first file not activated");
    net.content["b.bin"]="DE";
    test(start()==0 && ctl.error().contains("incomplete") && leftovers().isEmpty(),"truncated final file rejected and cleaned");
    net.content["b.bin"]="DEFGH";
    test(start()==0 && ctl.error().contains("larger") && leftovers().isEmpty(),"oversized file rejected without writing excess");
    net.content["b.bin"]="DEFG";
    test(start(true)==0 && ctl.error().contains("cancel",Qt::CaseInsensitive) && leftovers().isEmpty(),"cancel cleans the private stage");
    test(start()==1 && !path().isEmpty() && ctl.progress()==100 && leftovers()=="test-model","retry fully installs an atomic exact tree");
    int previous=net.count;net.online=false;
    test(!path().isEmpty() && net.count==previous,"verified offline reopening makes zero requests");
    net.content["b.bin"]="oops";test(start()==0 && !path().isEmpty(),"failed reinstall preserves previous good model");
    auto final=path(); QFile f(QDir(final).filePath("b.bin")); bool wrote=f.open(QIODevice::WriteOnly)&& f.write("XXXX")==4; f.close();
    test(wrote && path().isEmpty(),"same-size cache corruption is not a ready model");
    net.online=true;net.content["b.bin"]="DEFG";
    test(start()==1 && !path().isEmpty() && leftovers()=="test-model","repair corrupted existing cache with verified retry");
    QFile extra(QDir(path()).filePath("private.txt")); extra.open(QIODevice::WriteOnly); extra.write("test"); extra.close();
    test(path().isEmpty(),"unexpected cache contents rejected");
#ifdef FOREVERTAS_PARAKEET
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,tmp.path());
    QCoreApplication::setOrganizationName("FT-ASR-Test");
    QCoreApplication::setApplicationName("Selector");
    VoiceModelInstaller own;
    auto manifest=QJsonDocument::fromJson(kParakeetModelManifest).object();
    const auto assets=manifest.value("files").toArray();
    test(assets.size()==4 && manifest.value("total_size").toInteger()==629512715,"four Parakeet release pins");
    for(const auto &wrongSource:{"http://github.com/x/encoder.int8.onnx","https://download.moonshine.ai/encoder.int8.onnx","https://github.com/other/releases/download/tag/encoder.int8.onnx"}){
        auto first=assets.at(0).toObject();first["url"]=wrongSource;
        auto fs=assets;fs[0]=first;auto altered=manifest;altered["files"]=fs;
        VoiceModelInstaller rejected(&net,root,QJsonDocument(altered).toJson(),nullptr);
        test(rejected.selectedBytes()==0 && !rejected.busy(),"invalid Parakeet source rejected before fetch");
    }
    test(own.dualEngine() && own.engine()=="parakeet" && own.selectedBytes()==629512715,"fresh dual-engine profile defaults to Parakeet without downloading");
    test(own.chooseEngine("moonshine") && own.selectedBytes()==142465862 && own.chooseEngine("parakeet") && own.selectedBytes()==629512715 && !own.busy() &&
        VoiceModelInstaller::DownloadBytes()==629512715,"selecting Parakeet adjusts consent, never starts a download");
    VoiceModelInstaller reopened;
    test(reopened.engine()=="parakeet" && reopened.canChooseFallback() &&
         !reopened.chooseEngine("unknown") && !reopened.busy(),"explicit engine survives restart; unknown choices refused");
    reopened.offerFallback();
    test(reopened.engine()=="moonshine" && reopened.selectedBytes()==142465862 && !reopened.busy(),"automatic fallback describes only the smaller download");
    reopened.cancel();VoiceModelInstaller afterCancel;
    test(reopened.engine()=="parakeet" && afterCancel.engine()=="parakeet","automatic fallback offer persisted a choice even though it was canceled");
    reopened.selectFallback();VoiceModelInstaller smaller;
    test(smaller.engine()=="moonshine" && smaller.selectedBytes()==142465862,"fallback selection persists, with its own consent");

#else
    test(VoiceModelInstaller::DownloadBytes()==142465862,"Moonshine consent matches eight pinned files");
#endif
    return bad?1:0;
}
};
}
int main(int argc,char**argv){QCoreApplication app(argc,argv);if(argc==3)return forevertas::app::VoiceModelInstallerTest::cacheGate(app.arguments()[1],app.arguments()[2]);return forevertas::app::VoiceModelInstallerTest::run();}
