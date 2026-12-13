#include "app/app_preferences.h"
#include "app/tab_manager.h"
#include "app/together_link.h"
#include "app/tas_library.h"
#include "app/app_settings.h"
#include "app/file_writer.h"
#include "app/network_ready.h"
#include "app/compute_check.h"
#include "app/diagnostics_startup.h"
#include "app/stall_watch.h"
#include "diagnostics/diagnostics_log.h"
#include "app/mcp_bridge.h"
#include "app/mcp_protocol.h"
#include "app/mcp_relay.h"
#include "app/remote/remote_search.h"
#include "app/remote/remote_worker.h"
#include "app/update_controller.h"
#include "app/numeric_locale.h"
#include "app/shutdown_controller.h"
#include "viewer/eco_mode.h"
#include "viewer/race_timeline_item.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/render_module_library.h"
#include "viewer/race_drawing_check.h"
#include "viewer/video_export_process.h"

#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QQuickStyle>
#include <QSslSocket>
#include <QTimer>
#include <QThreadPool>
#include <QVariant>
#include <QJSValue>
#include <QLockFile>
#include <cstdio>
#include <iostream>
#include <cstdlib>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

// Ends the process once ForeverTAS has saved everything. On Windows the DLLs
// are not unloaded: unloading them at exit can hang the process there for
// good (the In-game module's thread-local cleanup waits for a lock that a
// thread the exit ended still holds).
[[noreturn]] void EndProcess(int exitCode) {
    std::fflush(nullptr);
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exitCode));
#endif
    std::_Exit(exitCode);
}

int Run(int argc, char **argv) {
    // The stdio MCP server an MCP client runs (no window; see app/mcp_relay.h).
    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--mcp-stdio")) {
        return forevertas::app::RunMcpRelay(argc, argv, QStringLiteral(FOREVERTAS_VERSION));
    }
    // A remote worker (docs/REMOTE.md): no window, searches for a client.
    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--worker")) {
        return forevertas::app::remote::RunRemoteWorker(argc, argv, QStringLiteral(FOREVERTAS_VERSION));
    }
    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--check-compute-module")) {
        QCoreApplication checker(argc, argv);
        forevertas::app::UseDecimalPointNumbers();
        return forevertas::app::CheckComputeModule(argc, argv);
    }
    // A release's In-game render module: found and loaded by this app, with what it calls
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--check-render-module")) {
        QCoreApplication checker(argc, argv);
        forevertas::app::UseDecimalPointNumbers();
        const forevertas::viewer::RenderModuleLibrary &module = forevertas::viewer::LoadedRenderModule();
        // (loaded: its version is this app's, with every function it calls)
        if (!module.loaded || module.carState == nullptr) {
            std::cerr << "the render module is missing, cannot be loaded, or is older than this app\n";
            return 1;
        }
        std::cout << "render module: " << module.label.toStdString() << ", API " << module.version
                  << (module.exportVideo != nullptr ? ", video export" : "") << '\n';
        return 0;
    }
    // The first race the render module draws on this graphics card and
    // driver, drawn in a process of its own (viewer/race_drawing_check.h): a
    // driver's crash there leaves the window open.
    if (argc >= 4 && QString::fromLocal8Bit(argv[1]) ==
                             QLatin1String(forevertas::viewer::kRaceDrawingCheckArgument)) {
        QGuiApplication checker(argc, argv);
        QCoreApplication::setOrganizationName(QStringLiteral("ForeverTAS"));
        QCoreApplication::setOrganizationDomain(QStringLiteral("forevertas.local"));
        QCoreApplication::setApplicationName(QStringLiteral("ForeverTAS"));
        QCoreApplication::setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));
        forevertas::app::StartDiagnostics(QStringLiteral("RaceDrawingCheck"));
        const int exitCode = forevertas::viewer::RunRaceDrawingCheck(argc, argv);
        forevertas::diagnostics::Log("closed (%d)", exitCode);
        forevertas::app::FinishDiagnostics();
        // (no teardown: a driver's, once the frame is drawn, says nothing)
        EndProcess(exitCode);
    }
    // The Export dialog's video, made in a process of its own (see
    // viewer/video_export_process.h): a crash there leaves the window open.
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) ==
                             QLatin1String(forevertas::viewer::kVideoExportArgument)) {
        QGuiApplication exporter(argc, argv);
        QCoreApplication::setOrganizationName(QStringLiteral("ForeverTAS"));
        QCoreApplication::setOrganizationDomain(QStringLiteral("forevertas.local"));
        QCoreApplication::setApplicationName(QStringLiteral("ForeverTAS"));
        QCoreApplication::setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));
        forevertas::app::StartDiagnostics(QStringLiteral("VideoExport"));
        const int exitCode = forevertas::viewer::RunVideoExport(QString::fromLocal8Bit(argv[2]));
        forevertas::diagnostics::Log("closed (%d)", exitCode);
        forevertas::app::FinishDiagnostics();
        // (no teardown: the driver's, after the file is written, cannot change it)
        EndProcess(exitCode);
    }
#if defined(Q_OS_LINUX)
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) ==
                             QStringLiteral("--apply-update")) {
        QCoreApplication updaterProcess(argc, argv);
        return forevertas::app::ApplyAppImageUpdate(
                qEnvironmentVariable("APPIMAGE"),
                QString::fromLocal8Bit(argv[2]),
                QString::fromLocal8Bit(argv[3]).toLongLong());
    }
#endif
#if defined(Q_OS_LINUX)
    const QString currentDesktop =
            qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    if (qEnvironmentVariableIsSet("KDE_FULL_SESSION") ||
        currentDesktop.contains(QStringLiteral("KDE"), Qt::CaseInsensitive)) {
        // KDE Plasma's Qt platform theme can leave Qt Quick 3D View3D
        // offscreen output transparent on affected Qt/Wayland combinations.
        // ForeverTAS owns its application palette and QML styling, so avoid
        // importing desktop settings while retaining the native Wayland
        // platform and the user's KDE session environment.
        QGuiApplication::setDesktopSettingsAware(false);
    }
#endif
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication application(argc, argv);
    forevertas::app::UseDecimalPointNumbers();
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTAS"));
    QCoreApplication::setOrganizationDomain(
            QStringLiteral("forevertas.local"));
    QCoreApplication::setApplicationName(QStringLiteral("ForeverTAS"));
    QCoreApplication::setApplicationVersion(
            QStringLiteral(FOREVERTAS_VERSION));
    application.setWindowIcon(
            QIcon(QStringLiteral(":/icons/forevertas.svg")));
    const bool smokeTest = application.arguments().contains(
            QStringLiteral("--qml-smoke-test"));
    if (!smokeTest) forevertas::app::StartDiagnostics();
    forevertas::app::StartNetworkWarmUp();
    forevertas::app::DiagnosticsLogs logs;

    // Held while this window runs (MCP on or not): the MCP relay then knows
    // not to start another.
    QLockFile presence(forevertas::app::McpPresenceLockPath());
    presence.setStaleLockTime(0);
    static_cast<void>(presence.tryLock(200));

    forevertas::app::AppPreferences &preferences = forevertas::app::AppPreferences::Instance();
    forevertas::app::LogLoadedGpuRuntimes();
    forevertas::app::UpdateController updates;
    // Freezes in the log from here: the start, up to the first events, too.
    if (!smokeTest) forevertas::app::StartStallWatch();
    // The TASes, and the tabs as they were left (their searches stopped).
    forevertas::app::TasLibrary tases;
    forevertas::app::TabManager tabs(tases);
    tabs.restore();
    preferences.detectPacksDirectory();
    forevertas::app::ShutdownController shutdown(
            [&] { tabs.requestShutdown(); updates.cancelDownload(); },
            [&] { return tabs.shutdownReady() &&
                         QThreadPool::globalInstance()->activeThreadCount() == 0; },
            [&] { tabs.flush(); forevertas::app::AppSettings::Instance().sync(); },
            [] {
                forevertas::app::AppSettings::Instance().shutDown();
                forevertas::app::FileWriter::Instance().shutDown();
                forevertas::app::StopStallWatch();
                forevertas::diagnostics::Log("closed");
                forevertas::app::FinishDiagnostics();
                std::_Exit(EXIT_SUCCESS);
            });
    shutdown.setPendingDescription([&] {
        const int background = QThreadPool::globalInstance()->activeThreadCount();
        const QString tabsPending = tabs.shutdownPending();
        return (tabsPending.isEmpty() ? QString() : tabsPending + QStringLiteral("; ")) +
               QStringLiteral("%1 background task(s)").arg(background);
    });
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    // The In-game view's module draws on its own Vulkan device, and the
    // window draws on that same device: its frames are the window's textures.
    if (forevertas::viewer::LoadedRenderModule().loaded && forevertas::viewer::StartRenderModuleVulkan()) {
        forevertas::diagnostics::Log("render module loaded: the window draws with Vulkan on the module's device");
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
        // (what this graphics driver is known to do with the module's races, applied to it)
        forevertas::viewer::KnownRaceDrawing();
        const forevertas::viewer::EcoMode &eco = forevertas::viewer::EcoMode::Instance();
        forevertas::diagnostics::Log("eco mode: %s", !eco.on() ? "off" : eco.automatic() ? "on by itself" : "on");
    }
    // Other machines searching for this one (docs/REMOTE.md): off until a room is opened
    forevertas::app::remote::RemoteSearch remote;
    tabs.setRemoteSearch(&remote);
    QObject::connect(&preferences, &forevertas::app::AppPreferences::computeBackendsChanged, &remote,
                     &forevertas::app::remote::RemoteSearch::refreshLocalGpus);
    // TAS together (docs/REMOTE.md): a session on the relay, tied to the tabs
    forevertas::app::TogetherLink together(tabs, &remote);
    // (declared after what the window reads, so the window goes first)
    QQmlApplicationEngine engine;
    // MCP: off unless turned on in Preferences, or for this session when an
    // MCP client started the window (--enable-mcp).
    forevertas::app::McpBridge mcp(tabs, &engine,
                                   application.arguments().contains(QStringLiteral("--enable-mcp")) &&
                                           !smokeTest);
    engine.addImportPath(QCoreApplication::applicationDirPath() +
                         QStringLiteral("/qml"));
    engine.setInitialProperties({
            // (shown once it has its graphics device: after the load)
            {QStringLiteral("shown"), false},
            {QStringLiteral("shutdown"), QVariant::fromValue(static_cast<QObject *>(&shutdown))},
            {QStringLiteral("tabs"),
             QVariant::fromValue(static_cast<QObject *>(&tabs))},

            {QStringLiteral("updater"),
             QVariant::fromValue(static_cast<QObject *>(&updates))},
            {QStringLiteral("logs"),
             QVariant::fromValue(static_cast<QObject *>(&logs))},
            {QStringLiteral("mcp"),
             QVariant::fromValue(static_cast<QObject *>(&mcp))},
            {QStringLiteral("remote"),
             QVariant::fromValue(static_cast<QObject *>(&remote))},
            {QStringLiteral("together"),
             QVariant::fromValue(static_cast<QObject *>(&together))}});
    QObject::connect(
            &engine,
            &QQmlApplicationEngine::objectCreationFailed,
            &application,
            []() { QCoreApplication::exit(1); },
            Qt::QueuedConnection);
    engine.loadFromModule(QStringLiteral("ForeverTAS"),
                          QStringLiteral("Main"));
    // The main window on the module's device, before its native window exists.
    if (auto *const window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0))) {
        if (forevertas::viewer::RenderModuleVulkanReady() && !forevertas::viewer::UseRenderModuleDevice(window)) {
            forevertas::diagnostics::Log("in-game: the window draws on a device of its own");
        }
        window->setProperty("shown", true);
    }
    forevertas::diagnostics::Log("window loaded");
    forevertas::app::LogQmlSetup(engine);
    forevertas::app::WatchWindow(
            qobject_cast<QQuickWindow *>(engine.rootObjects().value(0)));

    if (smokeTest) {
        QTimer::singleShot(100, &application, [&]() {
            QObject *const root = engine.rootObjects().value(0);
            QObject *const inspector = root != nullptr
                    ? root->findChild<QObject *>(
                              QStringLiteral("graphicsInspector"))
                    : nullptr;
            QObject *const renderMode = root != nullptr
                    ? root->findChild<QObject *>(
                              QStringLiteral("renderModeSelector"))
                    : nullptr;
            const QVariant rows = inspector != nullptr
                    ? inspector->property("rows") : QVariant{};
            const bool valid = inspector != nullptr && renderMode != nullptr &&
                    (rows.typeId() == qMetaTypeId<QJSValue>() ? rows.value<QJSValue>().toVariant().toList()
                                                               : rows.toList()).size() >= 5 &&
                    renderMode->property("currentValue").toString() ==
                            root->property("renderMode").toString() &&
                    QSslSocket::supportsSsl();
            if (!valid)
                std::cerr << "Graphics inspector or TLS failed to initialize\n";
            QCoreApplication::exit(valid ? 0 : 1);
        });
    } else {
        QObject::connect(&updates, &forevertas::app::UpdateController::computeModulesChanged,
                         &preferences, &forevertas::app::AppPreferences::refreshComputeBackends);
        QTimer::singleShot(0, &updates,
                           &forevertas::app::UpdateController::checkForUpdates);
        QTimer::singleShot(0, &updates,
                           &forevertas::app::UpdateController::installComputeModule);
    }
    const int exitCode = application.exec();
    forevertas::app::StopStallWatch();
    forevertas::diagnostics::Log("closed (%d)", exitCode);
    forevertas::app::FinishDiagnostics();
    return exitCode;
}

}  // namespace

int main(int argc, char **argv) {
    const int exitCode = Run(argc, argv);
#if defined(_WIN32)
    EndProcess(exitCode);
#else
    return exitCode;
#endif
}
