// Voice modules on this computer: signed index, download, self-test verdict,
// Latest compatible, pin and rollback, fallback, offline start, tampering.
// The voice host is a fake and the key pair is a test key. The network is a
// fake too, but for the last test: a server on this computer, reached by the
// downloader the app uses.
#include "app/voice_modules.h"
#include "app/voice_wasm_host.h"

#include "monocypher-ed25519.h"

#include <atomic>
#include <chrono>
#include <thread>
#include <QElapsedTimer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include <iostream>

using namespace forevertas::app;

namespace {
int failures = 0;
void Check(bool ok, const QString &what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what.toStdString() << "\n";
    }
}
QString Sha(const QByteArray &b) { return QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex()); }

struct Keys {
    uint8_t secret[64], pub[32];
    Keys() {
        uint8_t seed[32];
        std::fill(std::begin(seed), std::end(seed), uint8_t(3));
        crypto_ed25519_key_pair(secret, pub, seed);
    }
    QByteArray publicKey() const { return QByteArray(reinterpret_cast<const char *>(pub), 32); }
    QByteArray sign(const QByteArray &d) const {
        uint8_t sig[64];
        crypto_ed25519_sign(sig, secret, reinterpret_cast<const uint8_t *>(d.constData()), size_t(d.size()));
        return QByteArray(reinterpret_cast<const char *>(sig), 64).toBase64();
    }
};

// A fake release server: url -> bytes.
struct Server {
    QHash<QString, QByteArray> files;
    bool online = true;
    int downloads = 0;
    QString url(const QString &version) const {
        return QStringLiteral("https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/m-%1.wasm").arg(version);
    }
    QJsonObject entry(const QString &version, const QByteArray &bytes, const QString &minApp = "0.5.0") {
        files.insert(url(version), bytes);
        return {{"version", version}, {"interface", 1}, {"min_app", minApp}, {"sha256", Sha(bytes)},
                {"size", bytes.size()}, {"url", url(version)}, {"changelog", "Changes of " + version}};
    }
};

QByteArray Index(qint64 serial, const QJsonArray &modules) {
    return QJsonDocument(QJsonObject{{"schema", "forevertas.voice-index/1"}, {"serial", serial}, {"modules", modules}})
            .toJson(QJsonDocument::Compact);
}

void Write(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    f.open(QIODevice::WriteOnly);
    f.write(bytes);
}
}  // namespace

// A module check runs on a worker thread and reports back through the event loop.
void Settle(VoiceModules &m) {
    QElapsedTimer t;
    t.start();
    while (m.checking() && t.elapsed() < 10000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    QCoreApplication::processEvents();
}

// Answers GET with the file of the path's last part; counts what was asked.
class LocalServer final : public QTcpServer {
public:
    QHash<QString, QByteArray> files;
    QHash<QString, int> asked;
    LocalServer() {
        QObject::connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *const socket = nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                    if (!socket->peek(8192).contains("\r\n\r\n")) return;
                    const QByteArray path = socket->readAll().split(' ').value(1);
                    const QString name = QString::fromUtf8(path.mid(path.lastIndexOf('/') + 1));
                    ++asked[name];
                    const bool found = files.contains(name);
                    const QByteArray body = files.value(name);
                    socket->write((found ? "HTTP/1.1 200 OK" : "HTTP/1.1 404 Not Found") + QByteArray("\r\nContent-Length: ") +
                                  QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
                QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }
};

// Every address leads to the local server: the index and the modules keep
// their real ones, which are all the app accepts.
class LocalNetwork final : public QNetworkAccessManager {
public:
    explicit LocalNetwork(quint16 port) : port_(port) {}

protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request, QIODevice *data) override {
        QNetworkRequest local(request);
        QUrl url = request.url();
        url.setScheme(QStringLiteral("http"));
        url.setHost(QStringLiteral("127.0.0.1"));
        url.setPort(port_);
        local.setUrl(url);
        return QNetworkAccessManager::createRequest(operation, local, data);
    }

private:
    quint16 port_;
};

// The app's own index request and download (VerifiedDownload), nothing faked between them and the server.
void TestRealDownload(const Keys &keys, VoiceModules::Options o) {
    LocalServer http;
    Check(http.listen(QHostAddress::LocalHost), "real download: the local server listens");
    o.fetch = {};
    o.get = {};
    o.network = [port = http.serverPort()] { return std::make_unique<LocalNetwork>(port); };
    const auto publish = [&](qint64 serial, const QString &version, const QByteArray &listed, const QByteArray &served) {
        Server names;
        const auto index = Index(serial, {names.entry(version, listed)});
        http.files.insert("voice-index.json", index);
        http.files.insert("voice-index.json.sig", keys.sign(index));
        http.files.insert(QStringLiteral("m-%1.wasm").arg(version), served);
    };
    const auto update = [](VoiceModules &m) {
        m.checkForUpdates();
        QElapsedTimer t;
        t.start();
        while ((m.busy() || m.checking()) && t.elapsed() < 10000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QCoreApplication::processEvents();
    };
    // (larger than one read of the downloader, and not all text)
    QByteArray module;
    for (int i = 0; i < 300000; ++i) module.append(static_cast<char>(i * 7 + i / 251));

    VoiceModules m(o);
    Settle(m);
    publish(1, "0.5.1", module, module);
    update(m);
    QFile installed(QDir(o.directory).filePath("0.5.1/module.wasm"));
    Check(m.activeVersion() == "0.5.1" && installed.open(QIODevice::ReadOnly) && installed.readAll() == module,
          "real download: the newer version is installed and used: " + m.status());
    Check(http.asked.value("m-0.5.1.wasm") == 1, "real download: downloaded once");

    QByteArray changed = module;
    changed[1234] = static_cast<char>(changed[1234] ^ 1);
    publish(2, "0.5.2", module + "2", changed + "2");
    update(m);
    Check(http.asked.value("m-0.5.2.wasm") == 1 && m.activeVersion() != "0.5.2" &&
                  !QFile::exists(QDir(o.directory).filePath("0.5.2/module.wasm")),
          "real download: a file that is not the signed one is refused");
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    const Keys keys;
    Server server;
    QSet<QString> failSelfTest;  // module contents the fake host refuses

    const QByteArray bundledBytes = "bundled-module-0.5.0-preview.1";
    const QString bundledPath = tmp.filePath("app/voice/module/forevertas-voice.wasm");
    Write(bundledPath, bundledBytes);

    const auto options = [&](const QString &dir, QByteArray key) {
        VoiceModules::Options o;
        o.directory = tmp.filePath(dir);
        o.appVersion = "0.5.0";
        o.capabilities = {"app.status"};
        o.publicKey = std::move(key);
        o.bundled = {"0.5.0-preview.1", bundledPath, Sha(bundledBytes), "First preview."};
        o.check = [&](const QByteArray &wasm) { return failSelfTest.contains(QString::fromLatin1(wasm)) ? QStringLiteral("self-test case 3 failed") : QString(); };
        o.fetch = [&](const QUrl &url, qint64 size, const QByteArray &sha, const QString &dest, std::function<void(const QString &)> done) {
            ++server.downloads;
            if (!server.online || !server.files.contains(url.toString())) return done("offline");
            const auto bytes = server.files.value(url.toString());
            if (bytes.size() != size || Sha(bytes).toLatin1() != sha) return done("checksum mismatch");
            Write(dest, bytes);
            done({});
        };
        o.get = [&](const QUrl &, std::function<void(const QByteArray &, const QString &)> done) { done({}, "offline"); };
        return o;
    };

    // No key (a build without one): the bundled module only.
    {
        VoiceModules m(options("nokey", {}));
        Settle(m);
        Check(!m.updatesAvailable(), "no key: no updates");
        Check(m.activeVersion() == "0.5.0-preview.1" && m.chain() == QStringList{bundledPath}, "no key: bundled in use");
        Check(m.versions().size() == 1 && m.versions()[0].toMap()["bundled"].toBool(), "picker lists the bundled module");
    }

    // Closing while a module is checked: the check stops at its next case, the close does not wait seconds, and
    // the verdict activates nothing.
    {
        auto o = options("closing", {});
        o.verdictKey = "surface:host";
        std::atomic<bool> sawStop{false}, checking{false};
        o.check = [&](const QByteArray &) {
            checking = true;
            QElapsedTimer cap;
            cap.start();
            while (!forevertas::app::voice_wasm::checkStopRequested() && cap.elapsed() < 10000)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            sawStop = forevertas::app::voice_wasm::checkStopRequested();
            return QString();
        };
        QElapsedTimer closing;
        {
            VoiceModules m(o);
            for (int i = 0; i < 200 && !checking; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            Check(checking && m.checking(), "closing: a check is running");
            closing.start();
        }
        Check(sawStop, "closing: the running check was told to stop");
        Check(closing.elapsed() < 1000, "closing: the app waited for the whole check");
        QCoreApplication::processEvents();
    }

    // The host's check runs on a worker thread: the window is not held while a module is self-tested
    // (Mikael's RC1/RC3 logs: 5.2-5.9 s startup freezes on the first start of a version).
    {
        auto o = options("async", {});
        o.verdictKey = "surface:host";
        std::atomic<bool> release{false};
        const auto inner = o.check;
        o.check = [&, inner](const QByteArray &w) {
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return inner(w);
        };
        QElapsedTimer t;
        t.start();
        VoiceModules m(o);
        Check(t.elapsed() < 1000 && m.checking() && m.chain().isEmpty() && m.status() == "Checking that this voice version works…",
              "the bundled module is checked without holding the caller: " + m.status());
        release = true;
        Settle(m);
        Check(!m.checking() && m.activeVersion() == "0.5.0-preview.1" && m.chain() == QStringList{bundledPath} &&
                      m.status().isEmpty(),
              "after its check the bundled module is in use: " + m.status());
    }

    // A damaged bundled module and no index: voice control is off, with a reason.
    {
        auto o = options("damaged", {});
        o.bundled.sha256 = QString(64, QLatin1Char('0'));
        VoiceModules m(o);
        Settle(m);
        Check(m.activeVersion().isEmpty() && m.chain().isEmpty(), "damaged bundled: off, no module to ask");
        Check(m.status() == "Voice control is off because the included version didn’t pass its checks "
                            "(The file is missing or damaged). Reinstall ForeverTAS or pick another voice version.",
              "damaged bundled: says it is off and what to do: " + m.status());
        bool listedUnusable = false;
        for (const auto &row : m.versions())
            if (row.toMap()["bundled"].toBool())
                listedUnusable = !row.toMap()["usable"].toBool() && !row.toMap()["active"].toBool() &&
                                 row.toMap()["reason"] == "The file is missing or damaged";
        Check(listedUnusable, "damaged bundled: greyed in the picker with why");
    }
    // A bundled module that fails the host's self-test: off too, with the host's reason.
    {
        auto o = options("selftestfail", {});
        o.check = [](const QByteArray &) { return QStringLiteral("self-test case 3 failed"); };
        VoiceModules m(o);
        Settle(m);
        Check(m.activeVersion().isEmpty() && m.chain().isEmpty() &&
                      m.status().startsWith("Voice control is off because the included version didn’t pass its checks (self-test case 3 failed)"),
              "bundled failing its self-test: off: " + m.status());
    }

    const auto Accepted = [](VoiceModules &modules, const QByteArray &index, const QByteArray &signature) {
        const bool ok = modules.acceptIndex(index, signature);
        Settle(modules);
        return ok;
    };
    VoiceModules m(options("store", keys.publicKey()));
    Settle(m);
    const QByteArray v051 = "module-0.5.1", v052 = "module-0.5.2", v060 = "module-0.6.0";
    auto index = Index(2, {server.entry("0.5.1", v051), server.entry("0.5.2", v052), server.entry("0.6.0", v060, "0.6.0")});

    // Signature and serial.
    Check(!Accepted(m, index, Keys().sign(index + " ")), "a signature over other bytes is refused");
    Check(m.activeVersion() == "0.5.0-preview.1", "refused index: bundled stays");
    Check(Accepted(m, index, keys.sign(index)), "good index accepted");
    Check(m.activeVersion() == "0.5.2", "Latest compatible = 0.5.2 (0.6.0 needs a newer app)");
    Check(m.chain() == QStringList({tmp.filePath("store/0.5.2/module.wasm"), bundledPath}), "chain: 0.5.2 then bundled");
    // The same list again is accepted; another list under the same serial is not (cc-fvw F3).
    Check(Accepted(m, index, keys.sign(index)), "the same list again");
    const auto sameSerial = Index(2, {server.entry("0.5.1", v051)});
    Check(!Accepted(m, sameSerial, keys.sign(sameSerial)) && m.activeVersion() == "0.5.2",
          "another list under the same serial is refused");
    const auto older = Index(1, {server.entry("0.5.1", v051)});
    Check(!Accepted(m, older, keys.sign(older)), "an older serial is refused");
    Check(m.activeVersion() == "0.5.2", "older index changes nothing");

    // Picker rows.
    for (const auto &row : m.versions()) {
        const auto r = row.toMap();
        if (r["version"] == "0.6.0") Check(!r["usable"].toBool() && r["reason"] == "Needs ForeverTAS 0.6.0 or later", "0.6.0 greyed");
        if (r["version"] == "0.5.2") Check(r["active"].toBool() && r["latest"].toBool() && r["changelog"] == "Changes of 0.5.2", "0.5.2 row");
    }

    // Pin (rollback) and back to Latest compatible: no second download of 0.5.2.
    m.setChoice("0.5.1");
    Settle(m);
    Check(m.activeVersion() == "0.5.1", "pinned 0.5.1");
    Check(m.chain().size() == 3 && m.chain()[1] == tmp.filePath("store/0.5.2/module.wasm"), "previous version kept for rollback");
    const int before = server.downloads;
    m.setChoice({});
    Settle(m);
    Check(m.activeVersion() == "0.5.2" && server.downloads == before, "back to latest without downloading again");

    // A newer version that fails its self-test here: rejected, never retried; 0.5.2 stays.
    failSelfTest.insert("module-0.5.3");
    auto index3 = Index(3, {server.entry("0.5.1", v051), server.entry("0.5.2", v052), server.entry("0.5.3", "module-0.5.3")});
    Check(Accepted(m, index3, keys.sign(index3)), "index 3 accepted");
    Check(m.activeVersion() == "0.5.2", "0.5.3 failed its self-test: 0.5.2 stays");
    Check(!QFile::exists(tmp.filePath("store/0.5.3/module.wasm")), "the failed module file is removed");
    for (const auto &row : m.versions())
        if (row.toMap()["version"] == "0.5.3")
            Check(!row.toMap()["usable"].toBool() && row.toMap()["reason"] == "self-test case 3 failed", "0.5.3 shows why");
    const int afterFail = server.downloads;
    Check(Accepted(m, index3, keys.sign(index3)) && server.downloads == afterFail, "a rejected module is not downloaded again");

    // A server file that does not match the signed entry: not installed.
    auto index4 = Index(4, {server.entry("0.5.2", v052), server.entry("0.5.4", "module-0.5.4")});
    server.files[server.url("0.5.4")] = "tampered";
    Check(Accepted(m, index4, keys.sign(index4)), "index 4 accepted");
    Check(m.activeVersion() == "0.5.2", "a tampered download is not used");

    // The host's verdict is cached per (module, verdict key): a restart does not check again.
    {
        int checks = 0;
        auto o = options("cached", {});
        o.verdictKey = "surface:host";
        const auto inner = o.check;
        o.check = [&, inner](const QByteArray &w) { ++checks; return inner(w); };
        { VoiceModules first(o); Settle(first); }
        { VoiceModules second(o); Settle(second); }
        Check(checks == 1, QStringLiteral("a passed module is checked once per verdict key (%1)").arg(checks));
        o.verdictKey = "surface2:host";
        { VoiceModules third(o); Settle(third); }
        Check(checks == 2, "a new surface checks again");
    }
    // Start again offline: the saved index is checked again and the installed module used.
    server.online = false;
    {
        auto offline=options("store",keys.publicKey());
        int requests=0;
        // Never contact the live update server. Reuse the already accepted
        // local fixture when this response becomes available on Retry.
        offline.get=[&](const QUrl &url,auto done){
            ++requests;
            if(!server.online)return done({},"simulated offline");
            const auto body=index3;
            return done(url.path().endsWith(".sig")?keys.sign(body):body,{});
        };
        VoiceModules again(offline);
        Settle(again);
        Check(again.activeVersion() == "0.5.2", "offline start: installed 0.5.2 in use");
        again.checkForUpdates();
        Check(again.retryAvailable() && again.status().contains("internet connection")
                      && again.status().contains("still using version 0.5.2")
                      && again.activeVersion()=="0.5.2", "offline update explains installed version and offers Retry");
        server.online=true;
        again.checkForUpdates();Settle(again);
        Check(requests==3 && !again.retryAvailable() && again.activeVersion()=="0.5.2", "Retry cleared offline status without losing the installed module");
        server.online=false;
    }
    // Another version picked while one downloads, is checked, or while the list is fetched: the last pick wins.
    server.online = true;
    const auto held = [&](const QString &dir) {
        // A store with 0.5.1 in use whose next download waits until `finish` is called.
        struct Held {
            std::shared_ptr<std::function<void()>> finish = std::make_shared<std::function<void()>>();
            std::shared_ptr<bool> hold = std::make_shared<bool>(false);
            VoiceModules::Options options;
        } h;
        h.options = options(dir, keys.publicKey());
        const auto fetch = h.options.fetch;
        h.options.fetch = [fetch, finish = h.finish, hold = h.hold](const QUrl &url, qint64 size, const QByteArray &sha,
                                                                   const QString &dest, std::function<void(const QString &)> done) {
            if (!*hold) return fetch(url, size, sha, dest, done);
            *finish = [=]() { fetch(url, size, sha, dest, done); };
        };
        return h;
    };
    const auto one = Index(10, {server.entry("0.5.1", v051)});
    const auto two = Index(11, {server.entry("0.5.1", v051), server.entry("0.5.2", v052)});
    {
        auto h = held("pick-download");
        VoiceModules m(h.options);
        Settle(m);
        Check(Accepted(m, one, keys.sign(one)) && m.activeVersion() == "0.5.1", "pick: 0.5.1 in use");
        *h.hold = true;
        Check(m.acceptIndex(two, keys.sign(two)) && m.busy(), "pick: 0.5.2 downloading");
        m.setChoice("0.5.1");
        (*h.finish)();
        Settle(m);
        Check(m.activeVersion() == "0.5.1" && !m.busy(), "a version picked during a download is the one in use: " + m.activeVersion());
        *h.hold = false;
        m.setChoice({});
        Settle(m);
        Check(m.activeVersion() == "0.5.2", "Latest compatible again after that");
    }
    {
        auto o = options("pick-check", keys.publicKey());
        std::atomic<bool> release{true};
        o.check = [&](const QByteArray &) {
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return QString();
        };
        VoiceModules m(o);
        Settle(m);
        Check(Accepted(m, one, keys.sign(one)) && m.activeVersion() == "0.5.1", "pick: 0.5.1 in use before the check");
        release = false;
        Check(m.acceptIndex(two, keys.sign(two)) && m.checking(), "pick: 0.5.2 in its check");
        m.setChoice("0.5.1");
        release = true;
        Settle(m);
        Check(m.activeVersion() == "0.5.1", "a version picked during a check is the one in use: " + m.activeVersion());
    }
    {
        auto o = options("pick-update", keys.publicKey());
        std::function<void(const QByteArray &, const QString &)> answer;
        o.get = [&](const QUrl &, std::function<void(const QByteArray &, const QString &)> done) { answer = done; };
        VoiceModules m(o);
        Settle(m);
        Check(Accepted(m, two, keys.sign(two)) && m.activeVersion() == "0.5.2", "pick: 0.5.2 in use before the update check");
        m.checkForUpdates();
        Check(m.busy(), "pick: update check running");
        m.setChoice("0.5.1");
        answer({}, "offline");
        Settle(m);
        Check(m.activeVersion() == "0.5.1" && m.retryAvailable() && !m.busy(),
              "a version picked during an update check that fails is the one in use: " + m.activeVersion());
    }

    // A download that failed says so whatever is in use, and is tried again when the user asks.
    {
        auto o = options("retry", keys.publicKey());
        QByteArray list = one;
        o.get = [&](const QUrl &url, std::function<void(const QByteArray &, const QString &)> done) {
            done(url.path().endsWith(".sig") ? keys.sign(list) : list, {});
        };
        VoiceModules m(o);
        Settle(m);
        m.checkForUpdates();
        Settle(m);
        Check(m.activeVersion() == "0.5.1", "retry: 0.5.1 in use");
        list = two;
        server.online = false;
        m.checkForUpdates();
        Settle(m);
        Check(m.activeVersion() == "0.5.1" && m.status().contains("Couldn’t download voice version 0.5.2"),
              "a failed download is reported while another version is in use: " + m.status());
        const int tries = server.downloads;
        m.setChoice("0.5.2");
        Settle(m);
        Check(server.downloads == tries + 1 && m.activeVersion() == "0.5.1" && m.status().contains("Couldn’t download"),
              "picking the version tries its download again and reports the failure");
        server.online = true;
        m.setChoice("0.5.2");
        Settle(m);
        Check(m.activeVersion() == "0.5.2" && m.status().isEmpty(), "picking it once more, online, installs it: " + m.status());
        m.setChoice({});
        list = Index(12, {server.entry("0.5.1", v051), server.entry("0.5.2", v052), server.entry("0.5.5", "module-0.5.5")});
        server.online = false;
        m.checkForUpdates();
        Settle(m);
        Check(m.activeVersion() == "0.5.2" && m.status().contains("0.5.5"), "retry: 0.5.5 did not download");
        server.online = true;
        m.checkForUpdates();
        Settle(m);
        Check(m.activeVersion() == "0.5.5" && !m.status().contains("Couldn’t"),
              "Check for updates tries a failed download again: " + m.activeVersion() + ' ' + m.status());
    }

    // An installed update whose check fails at start: the bundled version was and stays in use, and the app
    // (which waits for activeChanged while a check runs) is told once that it can load its modules.
    {
        auto o = options("start-fails", keys.publicKey());
        o.verdictKey = "surface:host";
        { VoiceModules first(o); Settle(first); }
        const auto dir = QDir(o.directory);
        Write(dir.filePath("voice-index.json"), two);
        Write(dir.filePath("voice-index.json.sig"), keys.sign(two));
        Write(dir.filePath("0.5.2/module.wasm"), v052);
        auto state = [&]() {
            QFile f(dir.filePath("state.json"));
            f.open(QIODevice::ReadOnly);
            return QJsonDocument::fromJson(f.readAll()).object();
        }();
        state["serial"] = 11;
        state["choice"] = "0.5.2";
        Write(dir.filePath("state.json"), QJsonDocument(state).toJson());
        server.online = false;
        failSelfTest.insert(v052);
        VoiceModules m(o);
        int told = 0;
        QStringList loaded;
        QObject::connect(&m, &VoiceModules::activeChanged, &m, [&]() { ++told; if (!m.checking()) loaded = m.chain(); });
        Check(m.checking() && m.activeVersion() == "0.5.0-preview.1", "start: the installed 0.5.2 is being checked");
        Settle(m);
        Check(told >= 1 && loaded == QStringList{bundledPath} && m.activeVersion() == "0.5.0-preview.1",
              QStringLiteral("a check that fails at start still lets the app load its modules (%1)").arg(told));
        failSelfTest.remove(v052);
        server.online = true;
    }

    // The version to go back to answers only when it passed its checks with this host and action surface.
    {
        auto o = options("previous", keys.publicKey());
        o.verdictKey = "surface:host";
        const QString old = tmp.filePath("previous/0.5.1/module.wasm");
        {
            VoiceModules m(o);
            Settle(m);
            Accepted(m, one, keys.sign(one));
            Accepted(m, two, keys.sign(two));
            Check(m.activeVersion() == "0.5.2" && m.chain().size() == 3 && m.chain()[1] == old, "previous: 0.5.1 kept");
            Check(m.chainFiles()[1].sha256 == Sha(v051) && m.chainFiles()[2].sha256 == Sha(bundledBytes),
                  "the loader gets the SHA-256 each module file must have");
        }
        {
            VoiceModules m(o);
            Settle(m);
            Check(m.chain().size() == 3, "previous: still trusted at the next start");
        }
        o.verdictKey = "surface2:host";
        VoiceModules m(o);
        Settle(m);
        Check(m.activeVersion() == "0.5.2" && m.chain().size() == 2 && !m.chain().contains(old),
              "a previous version not checked with this ForeverTAS does not answer");
    }

    // A changed module file on disk is downloaded again (online) instead of used.
    Write(tmp.filePath("store/0.5.2/module.wasm"), "changed on disk");
    server.online = true;
    {
        VoiceModules again(options("store", keys.publicKey()));
        Settle(again);
        QFile f(tmp.filePath("store/0.5.2/module.wasm"));
        f.open(QIODevice::ReadOnly);
        Check(again.activeVersion() == "0.5.2" && f.readAll() == v052, "a changed module file is replaced by the signed one");
    }
    // A changed saved index is not trusted: bundled.
    {
        QFile f(tmp.filePath("store/voice-index.json"));
        f.open(QIODevice::Append);
        f.write(" ");
    }
    {
        VoiceModules again(options("store", keys.publicKey()));
        Settle(again);
        Check(again.activeVersion() == "0.5.0-preview.1", "a changed saved index is not trusted");
    }

    TestRealDownload(keys, options("download", keys.publicKey()));

    std::cout << "voice modules " << (failures ? "FAILED" : "passed") << "\n";
    return failures ? 1 : 0;
}
