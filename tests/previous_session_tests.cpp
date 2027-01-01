// Which earlier session is said not to have closed normally: one that ended
// without its closing line, never another window that is open now.
#include "app/diagnostics_startup.h"
#include "diagnostics/diagnostics_log.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <iostream>
#include <string>

namespace {

int failures = 0;

void Check(bool ok, const char *what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

// Set for the processes this test starts, "open" or "end": they are sessions
// and never start others. (Not an argument: Qt takes some out, --session is one.)
constexpr char kSessionVariable[] = "FOREVERTAS_TEST_SESSION";

// One session, in a process of its own. It writes the log it says did not
// close normally, then waits for its input to close ("end": closes normally at
// once).
int RunSession(bool end) {
    if (!forevertas::app::StartDiagnostics()) return 3;
    const forevertas::app::DiagnosticsLogs logs;
    std::cout << "previous=" << logs.previousSessionLog().toStdString() << std::endl;
    if (!end) {
        std::string line;
        std::getline(std::cin, line);
    }
    forevertas::app::FinishDiagnostics();
    return 0;
}

struct Session {
    QProcess process;
    QString previous;

    bool start(bool end) {
        static int started = 0;
        if (qEnvironmentVariableIsSet(kSessionVariable) || ++started > 3) return false;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromLatin1(kSessionVariable), end ? QStringLiteral("end") : QStringLiteral("open"));
        process.setProcessEnvironment(environment);
        process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        process.start(QCoreApplication::applicationFilePath(), QStringList());
        while (!process.canReadLine())
            if (!process.waitForReadyRead(20000)) return false;
        previous = QString::fromUtf8(process.readLine()).trimmed().mid(9);
        return !end || (process.waitForFinished(20000) && process.exitCode() == 0);
    }
};

}  // namespace

int main(int argc, char **argv) {
    const QByteArray session = qgetenv(kSessionVariable);
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("PreviousSession"));
    QStandardPaths::setTestModeEnabled(true);
    if (!session.isEmpty()) return RunSession(session == "end");

    QDir folder(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/logs"));
    folder.removeRecursively();
    const auto locks = [&] { return folder.entryList({QStringLiteral("*.lock")}, QDir::Files | QDir::Hidden).size(); };
    Session open;
    if (!open.start(false)) {
        std::cerr << "FAIL: a session did not start\n";
        return 1;
    }
    Check(open.previous.isEmpty(), "the first session has none before it");
    Session second;
    Check(second.start(true) && second.previous.isEmpty(), "a window that is open is not a session that crashed");
    // (its log, the newest, closed normally: put away, so that the open one's is the newest again)
    for (const QFileInfo &log : folder.entryInfoList({QStringLiteral("*.log")}, QDir::Files))
        if (!QFileInfo::exists(folder.filePath(log.completeBaseName() + QStringLiteral(".lock"))))
            QFile::remove(log.absoluteFilePath());
    Check(locks() == 1, "only the open session has its lock");
    open.process.kill();
    open.process.waitForFinished(20000);
    Session after;
    Check(after.start(true) && !after.previous.isEmpty(), "a session that was killed is said");
    Check(locks() == 0, "no lock is left");
    std::cout << (failures == 0 ? "PASS" : "FAIL") << '\n';
    folder.removeRecursively();
    return failures == 0 ? 0 : 1;
}
