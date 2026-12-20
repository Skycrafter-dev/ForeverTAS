#ifndef FOREVERTAS_TESTS_HISTORY_FIXTURE_H
#define FOREVERTAS_TESTS_HISTORY_FIXTURE_H

// History sessions written as a search writes them (session.json,
// restart-N.json and the inputs), without searching: for the History
// model's tests and the panels' screenshots.
#include "app/file_writer.h"
#include "app/search_session_store.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QThread>

#include <cmath>
#include <filesystem>
#include <system_error>
#include <vector>

namespace forevertas::tests {

struct FixtureRestart {
    qint64 restart = 0;
    double result = 0.0;
    double base = std::nan("");   // the base's own result (none: unknown)
    int baseRevision = 1;
    qint64 attempts = 1000;
    qint64 elapsedMs = 10000;
    QString inputs = QStringLiteral("0.00 press up\n");
    qint64 savedMsAgo = 0;
};

struct FixtureSession {
    QString mapKey;
    QString mapName = QStringLiteral("Map");
    QString tasId;
    QString tasName;
    QString tabId;
    QString tabName;
    // "speed" (Speed, higher), "finish" (Finish time, lower)
    QString target = QStringLiteral("speed");
    QString searchName = QStringLiteral("Brute force");
    QStringList passes{QStringLiteral("Input perturbation")};
    QString backend = QStringLiteral("optimized-cpu");
    bool approximate = false;
    qint64 createdMsAgo = 0;
    QString packsDirectory;
    QString replayPath;
    std::vector<FixtureRestart> restarts;
};

inline void WriteFixtureFile(const QString &path, const QByteArray &contents) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(contents) != contents.size() || !file.flush())
        qFatal("Could not write History fixture %s: %s", qPrintable(path), qPrintable(file.errorString()));
}

inline void WriteJson(const QString &path, const QJsonObject &object) {
    WriteFixtureFile(path, QJsonDocument(object).toJson());
}

// The session's folder.
inline QString WriteSession(const FixtureSession &session, const QString &root = {}) {
    static int serial = 0;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    // The app saves TASes into the same map folder on its file thread: let those writes land first
    // (on Windows, creating the folder while they did failed now and then). One folder per call and
    // per process, and a failed attempt is retried before giving up.
    app::FileWriter::Instance().flush();
    const QString directory = app::SearchSessionStore::MapDirectory(session.mapKey, session.mapName, root) +
            QStringLiteral("/fixture-%1-%2-%3")
                    .arg(QCoreApplication::applicationPid())
                    .arg(now.toMSecsSinceEpoch())
                    .arg(++serial);
    std::error_code error;
    for (int attempt = 0; attempt < 20; ++attempt) {
        error.clear();
        std::filesystem::create_directories(std::filesystem::path(directory.toStdWString()), error);
        if (!error && QFileInfo(directory).isDir()) break;
        QThread::msleep(50);
    }
    if (!QFileInfo(directory).isDir())
        qFatal("Could not create the History fixture folder %s after 20 attempts over 1 s: %s",
               qPrintable(QDir::toNativeSeparators(directory)), error.message().c_str());
    const bool finish = session.target == QLatin1String("finish");
    QJsonArray passes;
    for (const QString &pass : session.passes) passes.append(pass);
    WriteJson(directory + QStringLiteral("/session.json"),
              {{"format", 1}, {"mapKey", session.mapKey}, {"mapName", session.mapName},
               {"packsDirectory", session.packsDirectory}, {"replayPath", session.replayPath},
               {"horizonMs", 60000}, {"targetId", finish ? "precise-finish-time" : "velocity"},
               {"targetLabel", finish ? "Finish time" : "Speed"},
               {"targetName", finish ? "Finish time" : "Speed"},
               {"approximate", session.approximate},
               {"createdUtc", now.addMSecs(-session.createdMsAgo).toString(Qt::ISODateWithMs)},
               {"tasId", session.tasId}, {"tasName", session.tasName},
               {"tabId", session.tabId}, {"tabName", session.tabName},
               {"searchName", session.searchName}, {"passes", passes}, {"backend", session.backend}});
    const QJsonArray columns = finish
            ? QJsonArray{QJsonObject{{"label", "Finish time"}, {"kind", "finishTime"}, {"better", "lower"}}}
            : QJsonArray{QJsonObject{{"label", "Speed"}, {"kind", "speed"}, {"better", "higher"}},
                         QJsonObject{{"label", "At"}, {"kind", "time"}, {"better", ""}}};
    const auto metrics = [finish](double value) {
        return finish ? QJsonArray{value} : QJsonArray{value, 12340.0};
    };
    for (const FixtureRestart &restart : session.restarts) {
        const QString stem = QStringLiteral("restart-%1").arg(restart.restart, 6, 10, QLatin1Char('0'));
        WriteFixtureFile(directory + '/' + stem + QStringLiteral(".txt"), restart.inputs.toUtf8());
        QJsonObject record{{"format", 1}, {"aborted", false}, {"restart", restart.restart},
                           {"attempts", restart.attempts}, {"attemptsExact", QString::number(restart.attempts)},
                           {"elapsedMs", restart.elapsedMs}, {"inputFile", stem + QStringLiteral(".txt")},
                           {"score", restart.result}, {"evaluationTimeMs", 12340.0}, {"summary", ""},
                           {"targetId", finish ? "precise-finish-time" : "velocity"},
                           {"metrics", metrics(restart.result)}, {"objectiveScores", QJsonArray{}},
                           {"columns", columns}, {"baseRevision", restart.baseRevision},
                           {"savedUtc", now.addMSecs(-restart.savedMsAgo).toString(Qt::ISODateWithMs)}};
        if (!std::isnan(restart.base))
            record.insert("base", QJsonObject{{"score", restart.base}, {"metrics", metrics(restart.base)},
                                              {"objectiveScores", QJsonArray{}}});
        WriteJson(directory + '/' + stem + QStringLiteral(".json"), record);
    }
    return directory;
}

}  // namespace forevertas::tests

#endif
