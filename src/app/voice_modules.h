#pragma once
// Voice modules on this computer (docs/VOICE_MODULES.md): the bundled one,
// the versions the signed index lists, which one is used, and the picker's
// "Voice control version" list.
//
// The index comes from ForeverTAS-Voice's releases (its own fetch, offline
// safe: the last accepted index is kept and checked again at start). A version
// is used only when its file's SHA-256 is the signed entry's, it is compatible
// with this app (interface, min_app, required capabilities) and the voice host
// loads it and passes its self-test. A version that fails is remembered by its
// SHA-256 and never tried again; the previous version, then the bundled one,
// takes over. "Latest compatible" is the default; the user can pin a version
// (rollback) in the picker.
#include "app/voice_index.h"

#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QVariantList>

#include <QHash>

#include <atomic>
#include <functional>
#include <future>
#include <optional>
#include <memory>

class QNetworkAccessManager;

namespace forevertas::app {

// The voice host's verdict on a module file with this app's capabilities:
// "" when it loads and passes its self-test (src/app/voice_wasm_host.h).
QString CheckVoiceModuleFile(const QByteArray &wasm, int *selftestCases = nullptr, qint64 *maxFuel = nullptr);

class VoiceModules final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList versions READ versions NOTIFY changed)
    // "" = Latest compatible; else a pinned version.
    Q_PROPERTY(QString choice READ choice WRITE setChoice NOTIFY changed)
    Q_PROPERTY(QString activeVersion READ activeVersion NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(bool retryAvailable READ retryAvailable NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool updatesAvailable READ updatesAvailable CONSTANT)

public:
    struct Bundled {
        QString version;
        QString path;      // the module file in the app's folder
        QString sha256;    // pinned at build time
        QString changelog;
    };
    // The voice host's verdict on a module file: "" = loads and passes its
    // self-test with this app's capabilities; else why not.
    using HostCheck = std::function<QString(const QByteArray &wasm)>;
    // Downloads url to dest, checked against sha256 (in hex, as the index has it) and size; done("") or done(problem).
    using Fetch = std::function<void(const QUrl &url, qint64 size, const QByteArray &sha256, const QString &dest,
                                     std::function<void(const QString &)> done)>;
    // Gets a small file (the index and its signature).
    using Get = std::function<void(const QUrl &url, std::function<void(const QByteArray &, const QString &)> done)>;

    struct Options {
        QString directory;        // AppLocalData/voice-modules
        QString appVersion;
        int interfaceVersion = 1;
        QSet<QString> capabilities;
        QByteArray publicKey;     // empty: bundled module only
        Bundled bundled;
        HostCheck check;
        // The host's verdict is deterministic for (module, capabilities, host):
        // a module that passed with this key is not checked again. Empty: checked again in every session.
        QString verdictKey;
        Fetch fetch;              // default: VerifiedDownload
        Get get;                  // default: QNetworkAccessManager
        // The network of the default fetch and get; empty: Qt's own.
        std::function<std::unique_ptr<QNetworkAccessManager>()> network;
    };
    explicit VoiceModules(Options options, QObject *parent = nullptr);
    ~VoiceModules() override;
    // What must be over before the process ends (the destructor's work, once): for an app that ends without
    // destroying this (main.cpp).
    void shutDown();

    static QUrl IndexUrl();

    QVariantList versions() const;
    QString choice() const { return choice_; }
    void setChoice(const QString &version);
    QString activeVersion() const { return active_; }
    QString status() const;
    bool retryAvailable() const { return updateUnavailable_; }
    bool busy() const { return updating_ || downloading_; }  // fetching the index or a module
    bool checking() const { return checking_; }  // a module check runs on a worker thread
    bool updatesAvailable() const { return options_.publicKey.size() == 32; }

    // Fetches the index again (Help-style manual check; also at start).
    Q_INVOKABLE void checkForUpdates();
    // An index and its signature, from the network or a test. False with the
    // reason in status() when it is not accepted (bad signature, older serial).
    bool acceptIndex(const QByteArray &index, const QByteArray &signature);

    // The module files to ask, in order: the one in use, the previous one,
    // the bundled one. Each passed its checks here with this host and action
    // surface; the loader refuses a file whose bytes are not the ones that passed.
    QList<VoiceModuleFile> chainFiles() const;
    QStringList chain() const;  // their paths
    QString activePath() const;

signals:
    void changed();
    // The chain to load may have changed: another version is active, or a check ended.
    void activeChanged();

private:
    void load();
    void save() const;
    void reselect();
    bool tryInstalled(const VoiceModuleEntry &entry);
    void download(const VoiceModuleEntry &entry);
    void reject(const VoiceModuleEntry &entry, const QString &why);
    void announceActive();
    void retryDownloads();
    void activate(const QString &version);
    void useBundled(const QString &why);
    void prune();
    void setStatus(const QString &status);
    QString currentStatus() const;  // status() without a failed download
    // The module host's checks (load + self-test, seconds in the interpreter) run on a worker thread: a module
    // that already passed here with this host and action surface is accepted at once, any other is checked
    // while the window stays responsive and `done` gets the verdict (empty: passed) on this object's thread.
    bool passedBefore(const QString &sha256) const;
    // This version may answer: listed, compatible, not rejected, passed its checks (the bundled one: passed them).
    bool trusted(const QString &version) const;
    void verdictLater(const QByteArray &wasm, const QString &sha256, std::function<void(const QString &)> done);
    QString moduleDir(const QString &version) const;
    QString modulePath(const QString &version) const;
    const VoiceModuleEntry *entry(const QString &version) const;

    Options options_;
    std::optional<VoiceIndex> index_;
    QString choice_;
    QString active_;
    QString previous_;
    QSet<QString> rejected_;
    QSet<QString> skipped_;  // failed to download: tried again when the user asks, or at the next start
    QString downloadProblem_;  // why, said until the user asks again
    QSet<QString> passed_;   // "<sha256>:<verdictKey>" of modules that passed here
    QSet<QString> verified_; // SHA-256 of modules that passed in this session
    QHash<QString, QString> failures_;
    qint64 serial_ = 0;
    QString status_;
    bool updateUnavailable_ = false;  // failed to fetch update information; offline use is independent
    bool updating_ = false;     // fetching the index
    bool downloading_ = false;  // fetching a module: no reselection meanwhile, its end reselects
    bool bundledOk_ = false;
    bool checking_ = false;  // a verdict is being computed: no reselection meanwhile, its end reselects
    bool announced_ = false; // activeChanged was emitted since the last check ended
    std::future<void> check_;  // the running check (stopped and waited for when this object goes away)
    // set when this object goes away: the running check stops at its next self-test case and its verdict is dropped
    std::shared_ptr<std::atomic<bool>> stop_ = std::make_shared<std::atomic<bool>>(false);
    std::unique_ptr<QNetworkAccessManager> network_;
};

}  // namespace forevertas::app
