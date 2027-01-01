#ifndef FOREVERTAS_APP_LOCAL_VOICE_H
#define FOREVERTAS_APP_LOCAL_VOICE_H

#include <QByteArray>
#include <QObject>
#include <QVariantList>
#include <QString>

#include <memory>

#include <functional>
namespace forevertas::app {

// Optional adapter for a local model. It has no reference to the command
// dispatcher, tab, or user files. A stable prefix may propose reversible
// checkpoint navigation; only the full release may authorize settings.
class LocalVoice final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject* modelInstaller READ modelInstaller CONSTANT)
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    Q_PROPERTY(QString recognizerName READ recognizerName NOTIFY stateChanged)
    Q_PROPERTY(QString recognizerNotice READ recognizerNotice NOTIFY stateChanged)
    Q_PROPERTY(bool preparing READ preparing NOTIFY stateChanged)
    Q_PROPERTY(bool listening READ listening NOTIFY stateChanged)
    Q_PROPERTY(bool finishing READ finishing NOTIFY stateChanged)
    Q_PROPERTY(bool monitoring READ monitoring NOTIFY stateChanged)
    Q_PROPERTY(bool capturing READ capturing NOTIFY stateChanged)
    Q_PROPERTY(qreal inputLevel READ inputLevel NOTIFY levelChanged)
    Q_PROPERTY(QString partial READ partial NOTIFY partialChanged)
    Q_PROPERTY(bool nativeFinal READ nativeFinal NOTIFY stateChanged)
    Q_PROPERTY(bool stableNativeFinal READ stableNativeFinal NOTIFY stateChanged)
    Q_PROPERTY(QVariantList alternatives READ alternatives NOTIFY stateChanged)

public:
    // A null override looks next to the executable or in its install prefix.
    // An explicit empty override disables voice. Never probe the working directory.
    static QString modelPath(const QString &applicationDirectory, const QString &overridePath);
    explicit LocalVoice(const QString &modelDirectory, QObject *parent = nullptr);
    ~LocalVoice() override;
    // What must be over before the process ends (the destructor's work, once): for an app that ends without
    // destroying this (main.cpp).
    void shutDown();

    QObject* modelInstaller()const;
    void setOptionalInstaller(QObject* installer,std::function<QString()> verifiedLocation, std::function<QString()> verifiedFallback = {});
    QString recognizerName() const;
    QString recognizerNotice() const;
    bool monitoring() const;
    bool capturing() const;
    qreal inputLevel() const;
    // Aggregate sample counts only (no audio): actual input/decoder duty in QA.
    quint64 capturedFrames() const;
    quint64 decodedInputFrames() const;
    Q_INVOKABLE QStringList inputDevices(); // names only; never opens a microphone
    Q_INVOKABLE void selectInput(const QString &name);
    Q_INVOKABLE void setPauseMs(int ms);
    Q_INVOKABLE void monitor();
    Q_INVOKABLE void discardMonitorTail();
    bool ready() const;
    bool preparing() const;
    bool listening() const;
    bool finishing() const;
    QString partial() const;
    QVariantList alternatives() const;
    bool nativeFinal() const;
    bool stableNativeFinal() const;

    Q_INVOKABLE void prepare();       // loads the model, never opens a device
    Q_INVOKABLE void invalidateModel(); // selection alone never loads or opens audio
    Q_INVOKABLE void reloadInstalled(); // no device: explicit new installation only
    Q_INVOKABLE void pressToTalk();   // explicit held/toggled capture
    Q_INVOKABLE void finish();        // closes the device before final decoding
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void setReplyVocabulary(const QStringList& terms);
    Q_INVOKABLE void reportOutcome(const QString &command,const QString &status,const QString &detail);

    // C++ only: the same path for a non-microphone source or a test fixture.
    bool beginStream();
    bool feedPcm(QByteArray mono16le16kHz);

signals:
    void stateChanged();
    void levelChanged();
    void partialChanged();
    void utteranceStarted();
    void stablePlanPrefix(const QString &text);
    void proposed(const QString &text, double confidence);
    void failed(const QString &message);
    void modelRequired();
    void smallerModelOffered();

private:
    struct State;
    std::unique_ptr<State> d_;
    bool openInput(bool allowTestRecording);
    bool routeAudio(QByteArray pcm,bool freshFromMicrophone);
    bool startUtterance(bool allowPreparing);
    void updateLevel(qreal rms);
    void readAudio();
    bool missedAudio();
    void drainNative(bool atEnd);
    void saveCapture(const QString &event);
    void closeDevice(bool background = false);
    void reject(const QString &reason);
    void setPartial(const QString &partial);
};

}  // namespace forevertas::app

#endif
