#pragma once
#include <QObject>
#include <memory>

class QNetworkAccessManager;
namespace forevertas::app {
// No constructor, inspection or lookup accesses the network. The UI starts
// a download only after the user explicitly accepts the displayed size.
class VoiceModelInstaller final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString engine READ engine NOTIFY changed)
    Q_PROPERTY(bool dualEngine READ dualEngine CONSTANT)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int progress READ progress NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QString modelName READ modelName NOTIFY changed)
    Q_PROPERTY(qint64 downloadBytes READ selectedBytes NOTIFY changed)
    Q_PROPERTY(bool canChooseFallback READ canChooseFallback NOTIFY changed)
public:
    explicit VoiceModelInstaller(QObject *parent = nullptr);
    ~VoiceModelInstaller() override;
    // An unfinished download leaves nothing on disk (for an app that ends without destroying this).
    void dropUnfinished();
    static QString InstalledModelPath(QString *error = nullptr);
    static qint64 DownloadBytes();
    static QString InstalledFallbackPath();
    QString modelName() const;
    QString engine() const;
    bool dualEngine() const;
    Q_INVOKABLE bool chooseEngine(const QString &name);
    qint64 selectedBytes() const;
    bool canChooseFallback() const;
    Q_INVOKABLE void selectFallback();
    Q_INVOKABLE void offerFallback();
    Q_INVOKABLE void selectPreferred();
    bool busy() const;
    int progress() const;
    QString error() const;
    Q_INVOKABLE void startDownload();
    Q_INVOKABLE void cancel();
signals:
    void changed();
    void finished(bool success);
private:
    friend class VoiceModelInstallerTest;
    struct State;
    std::unique_ptr<State> d;
    VoiceModelInstaller(QNetworkAccessManager *network, QString root, QByteArray manifest, QObject *parent);
    static QString verified(const QString &root, const QByteArray &manifest, QString *error);
    void next();
    void end(QString message);
};
} // namespace forevertas::app
