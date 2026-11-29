// Autorestart soak: the search and the race viewer wired as the app wires
// them (no window), many short restarts, and what the process holds after
// each: resident memory, the viewer's retained preview bytes and, on a GPU
// backend, the device memory this process uses (nvidia-smi).
//
//   forevertas-restart-soak PACKS REPLAY BACKEND SECONDS [ATTEMPTS [approximate]]
//
// Prints a line per restart and, at the end, the growth per restart over the
// second half of the run.
#include "app/app_settings.h"
#include "app/input_preview_binding.h"
#include "app/app_preferences.h"
#include "app/search_controller.h"
#include "viewer/race_viewer_controller.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <functional>
#include <iostream>
#include <vector>

namespace {

double ResidentMiB() {
    QFile status(QStringLiteral("/proc/self/status"));
    if (!status.open(QIODevice::ReadOnly)) return 0.0;
    for (const QByteArray &line : status.readAll().split('\n')) {
        if (line.startsWith("VmRSS:")) return line.mid(6).trimmed().split(' ').first().toDouble() / 1024.0;
    }
    return 0.0;
}

double DeviceMiB() {
    QProcess smi;
    smi.start(QStringLiteral("nvidia-smi"), {QStringLiteral("--query-compute-apps=pid,used_memory"),
                                             QStringLiteral("--format=csv,noheader,nounits")});
    if (!smi.waitForFinished(5000)) return -1.0;
    const QByteArray pid = QByteArray::number(QCoreApplication::applicationPid());
    for (const QByteArray &line : smi.readAllStandardOutput().split('\n')) {
        const QList<QByteArray> fields = line.split(',');
        if (fields.size() == 2 && fields[0].trimmed() == pid) return fields[1].trimmed().toDouble();
    }
    return 0.0;
}

void Wait(int milliseconds) {
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}

bool WaitUntil(const std::function<bool()> &condition, int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > milliseconds) return false;
        Wait(20);
    }
    return true;
}

struct Sample {
    int restart;
    double resident;
    double retained;
    double device;
};

}  // namespace

int main(int argc, char **argv) {
    if (argc < 5) {
        std::cerr << "usage: forevertas-restart-soak PACKS REPLAY BACKEND SECONDS [ATTEMPTS [approximate]]\n";
        return 2;
    }
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("RestartSoak"));
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir sessions;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", sessions.path().toUtf8());
    forevertas::app::AppSettings::Instance().clear();
    const QString backend = QString::fromLocal8Bit(argv[3]);
    const int seconds = std::atoi(argv[4]);
    const QString attempts = argc > 5 ? QString::fromLocal8Bit(argv[5]) : QStringLiteral("200");
    const bool approximate = argc > 6 && QString::fromLocal8Bit(argv[6]) == QStringLiteral("approximate");

    forevertas::app::SearchController controller;
    forevertas::viewer::RaceViewerController viewer;
    forevertas::app::BindInputPreview(controller, viewer);
    using forevertas::app::SearchController;
    QObject::connect(&controller, &SearchController::searchStarted, &viewer,
                     &forevertas::viewer::RaceViewerController::beginSearchPreview);
    QObject::connect(&controller, &SearchController::runningChanged, &viewer, [&]() {
        if (!controller.running()) viewer.endSearchPreview();
    });
    QObject::connect(&controller, &SearchController::searchImprovement, &viewer,
                     [&viewer](forevertas::app::SearchImprovementPtr improvement) {
                         viewer.addSearchImprovement(improvement->packsDirectory, improvement->replayPath,
                                                     improvement->timeline, improvement->simulationBackendId,
                                                     improvement->searchId, improvement->improvementNumber,
                                                     improvement->restartNumber, improvement->generatedAt);
                     });
    QObject::connect(&controller, &SearchController::searchCompleted, &viewer,
                     [&viewer](forevertas::app::SearchCompletionPtr completion) {
                         viewer.completeSearchPreview(std::move(completion));
                     });

    forevertas::app::AppPreferences::Instance().setPacksDirectory(QString::fromLocal8Bit(argv[1]));
    controller.setReplayPath(QString::fromLocal8Bit(argv[2]));
    controller.extractReplayInputs();
    if (!WaitUntil([&] { return !controller.baseInputScript().isEmpty(); }, 20000)) {
        std::cerr << "the replay's inputs did not load\n";
        return 1;
    }
    controller.previewBaseInputs();
    WaitUntil([&] { return viewer.loaded(); }, 30000);
    controller.setSimulationBackendId(backend);
    controller.setApproximatePhysics(approximate);
    controller.setSimulationHorizonMs(QStringLiteral("2000"));
    controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("0"));
    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("1500"));
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("0"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("2000"));
    controller.setAutoRestartMode(QStringLiteral("attempts"));
    controller.setAutoRestartAttempts(attempts);
    if (!controller.canStart()) {
        std::cerr << "cannot start: " << controller.validationMessage().toStdString() << '\n';
        return 1;
    }
    std::vector<Sample> samples;
    QObject::connect(&controller, &SearchController::statusChanged, &controller, [&]() {
        const QString status = controller.statusText();
        if (!status.startsWith(QStringLiteral("Starting restart"))) return;
        const int restart = status.mid(17).split(QLatin1Char('.')).first().toInt();
        samples.push_back({restart, ResidentMiB(), viewer.retainedImprovementBytes() / 1048576.0,
                           backend == QStringLiteral("cuda") ? DeviceMiB() : 0.0});
        const Sample &s = samples.back();
        std::cout << "restart " << s.restart << ": resident " << s.resident << " MiB, previews " << s.retained
                  << " MiB, device " << s.device << " MiB" << std::endl;
    });
    controller.startSearch();
    WaitUntil([&] { return !controller.running(); }, seconds * 1000);
    controller.stopSearch();
    WaitUntil([&] { return !controller.running(); }, 20000);
    if (samples.size() >= 4) {
        const Sample &a = samples[samples.size() / 2];
        const Sample &b = samples.back();
        const double restarts = b.restart - a.restart;
        std::cout << "per restart over restarts " << a.restart << ".." << b.restart << ": resident "
                  << (b.resident - a.resident) / restarts << " MiB, previews " << (b.retained - a.retained) / restarts
                  << " MiB, device " << (b.device - a.device) / restarts << " MiB" << std::endl;
    }
    std::cout << "status: " << controller.statusText().toStdString() << std::endl;
    forevertas::app::AppSettings::Instance().clear();
    return 0;
}
