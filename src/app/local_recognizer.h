#pragma once
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <functional>
namespace forevertas::app {
// Engines receive identical 16 kHz mono S16LE audio. They never hold an
// app controller or apply actions. The independent typed resolver and effect
// policy live outside the engine. Unavailable timings and n-best stay absent,
// not fabricated by repeating a transcript with different confidence scores.
struct LocalRecognition {
    QString text;
    double confidence=0.;
    bool finalNative=false,finalRepeated=false;
    QString engine;
    QJsonObject evidence;
    QJsonArray alternatives;
};
class LocalRecognizer {
public:
    virtual ~LocalRecognizer()=default;
    virtual bool prepare(const QString &resourcePath)=0;
    virtual void setReplyVocabulary(const QStringList& terms)=0;
    virtual void reset()=0;
    // Worker thread only. Ordinary utterance errors do not invalidate a healthy backend.
    virtual bool backendUnavailable() { return false; }
    // Frames of captured PCM waiting behind this batch (not time since the mic opened).
    virtual bool push(const QByteArray &pcm,QString &partial,QString &stablePrefix,
                      int queuedFramesAfterBatch=0)=0;
    virtual LocalRecognition finalize(bool includeDiagnosticEvidence)=0;
    virtual LocalRecognition finalizeWhile(bool audit,const std::function<bool()> &) {
        return finalize(audit);
    }
};
}
