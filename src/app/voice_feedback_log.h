#pragma once

#include <QJsonObject>
#include <QString>

namespace forevertas::app {
// Text-only, opt-in. The caller supplies the product's app-data subdirectory;
// tests supply a disposable directory. No microphone, network or developer trace.
class VoiceFeedbackLog {
public:
    explicit VoiceFeedbackLog(QString folder, int capacity=5000);
    QString folder() const { return folder_; }
    bool append(bool consent, const QString &source, const QString &engine, const QString &version,
                const QString &transcript, const QString &command, const QString &status,
                const QString &message, const QString &time, const QString &configuredVersion = {}) const;
    QString failedText(bool *readOk=nullptr) const;
    bool clear() const;
    bool exists() const;
private:
    QString folder_;
    int capacity_;
};
}  // namespace forevertas::app
