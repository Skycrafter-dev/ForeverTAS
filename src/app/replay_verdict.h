#ifndef FOREVERTAS_APP_REPLAY_VERDICT_H
#define FOREVERTAS_APP_REPLAY_VERDICT_H

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

class QProcess;

namespace forevertas::app {

// Whether a replay is valid, from ForeverValidator's JSON report. The check
// runs in a process of its own (ForeverTAS --validate FILE --packs DIR), which
// prints the report: a long one never holds up the window.
inline constexpr char kValidateArgument[] = "--validate";

// Called with a QCoreApplication, before the GUI is started. Returns 0 for a
// valid replay, 1 for one that is not and 2 when it could not be checked.
int RunValidateCli();

// The verdict in plain words, and in two or three of them for a label. Empty
// without one, as for a map or a replay without inputs.
QString ReplayVerdictText(const QJsonObject &report);
QString ReplayVerdictLabel(const QJsonObject &report);
// What a program gets of the report: status, caveats and reason.
QJsonObject ReplayVerdictSummary(const QJsonObject &report);

// Checks the replays that race views load, one after the other, and keeps what
// came out while the file stays the same.
class ReplayVerdicts : public QObject {
    Q_OBJECT

public:
    static ReplayVerdicts &Instance();

    // Until then nothing is checked, so that a test does not start itself.
    void enable(const QString &program);
    void check(const QString &packsDirectory, const QString &replay);
    // Ends the check that is running, for an application that closes.
    void stop();

    // Empty as long as there is none.
    QJsonObject report(const QString &packsDirectory, const QString &replay) const;
    bool checking(const QString &packsDirectory, const QString &replay) const;

signals:
    void changed();

private:
    struct Check {
        QString key;
        QString packsDirectory;
        QString replay;
    };

    ReplayVerdicts();
    void startNext();
    void finish(const QJsonObject &report);

    QString program_;
    QHash<QString, QJsonObject> reports_;
    QList<Check> waiting_;
    QProcess *process_ = nullptr;
    Check current_;
    QTimer limit_;
};

}  // namespace forevertas::app

#endif
