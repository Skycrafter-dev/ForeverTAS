#include "app/action_surface.h"
#include "app/local_voice_codec.h"
#include "app/voice_module_check.h"
#include "app/voice_understanding.h"
#include "app/voice_modules.h"
#include "app/voice_wasm_host.h"
#include "app/app_preferences.h"
#include "app/search_session_store.h"
#include "app/tab_manager.h"
#include "app/window_instance.h"
#include "app/together_link.h"
#include "app/tas_library.h"
#include "app/app_settings.h"
#include "app/appimage_replace.h"
#include "app/file_writer.h"
#include "app/finish_saves.h"
#include "app/network_ready.h"
#include "app/compute_check.h"
#include "app/replay_verdict.h"
#include "app/search_cli.h"
#include "app/diagnostics_startup.h"
#include "app/stall_watch.h"
#include "diagnostics/diagnostics_log.h"
#include "app/local_control.h"
#ifdef FOREVERTAS_LOCAL_VOICE
#include "app/local_voice.h"
#include "app/local_moonshine.h"
#ifdef FOREVERTAS_PARAKEET
#include "app/local_parakeet.h"
#endif
#include "app/voice_model_installer.h"
#endif
#include "app/mcp_bridge.h"
#include "app/mcp_protocol.h"
#include "app/mcp_relay.h"
#include "app/remote/remote_search.h"
#include "app/remote/remote_worker.h"
#include "app/update_controller.h"
#include "app/numeric_locale.h"
#include "app/compute_modules.h"
#include "app/background_threads.h"
#include "app/code_font.h"
#include "app/shutdown_controller.h"
#include "viewer/eco_mode.h"
#include "viewer/race_timeline_item.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/render_module_library.h"
#include "viewer/race_drawing_check.h"
#include "viewer/video_export_process.h"
#include "viewer/viewer_shutdown.h"

#include <QProcess>
#include <QMessageBox>
#include <atomic>
#include <memory>
#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QQuickStyle>
#include <QSslSocket>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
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

// The window's graphics failed before its first frame: the app starts again once on the software renderer (from the
// AppImage itself when there is one: this process's mount goes away with it), after this one has closed.
std::atomic<bool> g_relaunchOnSoftware{false};
const char kGraphicsRetry[] = "FOREVERTAS_GRAPHICS_RETRY";

bool StartedAgainOnSoftware() { return qEnvironmentVariable(kGraphicsRetry) == QLatin1String("software"); }

void RelaunchOnSoftwareIfAsked() {
    if (!g_relaunchOnSoftware.exchange(false)) return;
    QProcess process;
    const QString appImage = qEnvironmentVariable("APPIMAGE");
    process.setProgram(appImage.isEmpty() ? QCoreApplication::applicationFilePath() : appImage);
    process.setArguments(QCoreApplication::arguments().mid(1));
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(kGraphicsRetry), QStringLiteral("software"));
    process.setProcessEnvironment(environment);
    forevertas::diagnostics::Log("window: starting again on the software renderer: %s",
                                 process.startDetached() ? "started" : "could not start");
}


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
    // Local batch search: no GUI, profile creation, remote worker or relay.
    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--search")) {
        QCoreApplication cli(argc, argv);
        QCoreApplication::setOrganizationName(QStringLiteral("ForeverTAS"));
        QCoreApplication::setOrganizationDomain(QStringLiteral("forevertas.local"));
        QCoreApplication::setApplicationName(QStringLiteral("ForeverTAS"));
        QCoreApplication::setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));
        forevertas::app::UseDecimalPointNumbers();
        return forevertas::app::RunSearchCli();
    }
    // A replay's validity: for scripts, and for the check of the window's own replay.
    if (argc >= 2 && QString::fromLocal8Bit(argv[1]) == QLatin1String(forevertas::app::kValidateArgument)) {
        QCoreApplication cli(argc, argv);
        QCoreApplication::setApplicationName(QStringLiteral("ForeverTAS"));
        QCoreApplication::setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));
        return forevertas::app::RunValidateCli();
    }
    // Answers of voice modules carry today's commands in this codec (src/app/local_voice_codec.h).
    forevertas::app::RegisterLocalVoiceCodec();
    forevertas::app::AddSurfaceObjects({
            {"updates", &forevertas::app::UpdateController::staticMetaObject, "app"},
#ifdef FOREVERTAS_LOCAL_VOICE
            {"voice_model", &forevertas::app::VoiceModelInstaller::staticMetaObject, "app"},
#endif
            {"logs", &forevertas::app::DiagnosticsLogs::staticMetaObject, "app"},
    });
    if(argc==2 && QString::fromLocal8Bit(argv[1])==QStringLiteral("--check-local-voice")){
        QCoreApplication checker(argc,argv);
        checker.setOrganizationName(QStringLiteral("ForeverTAS"));checker.setApplicationName(QStringLiteral("ForeverTAS"));
#ifdef FOREVERTAS_LOCAL_VOICE
        // The runtime first (a broken runtime never prints a healthy line),
        // then the verified first-use model, then one silent decode.
        using namespace forevertas::app; QString problem;
        if(!CheckMoonshineRuntime(&problem)){std::cerr<<"local voice: Moonshine runtime unavailable: "<<problem.toStdString()<<"\n";return 1;}
        const auto overridePath=VoiceModelOverride();
        const auto model=overridePath.isNull()?VoiceModelInstaller::InstalledModelPath(&problem):LocalVoice::modelPath(checker.applicationDirPath(),overridePath);
        if(model.isEmpty()){
            std::cout<<"local voice: Moonshine runtime ready; model not installed\n";
            if(!problem.isEmpty())std::cerr<<problem.toStdString()<<"\n";
            return 1;
        }
#ifdef FOREVERTAS_PARAKEET
        if(HasParakeetFiles(model)){
            auto reader=MakeParakeetRecognizer();
            QString draft,stable;
            if(reader->prepare(model)){
                reader->reset();
                const bool accepted=reader->push(QByteArray(6400,'\0'),draft,stable,0);
                if(accepted && reader->finalize(true).evidence.contains("native_final_us")){
                    std::cout<<"local voice: Parakeet Ultra decoder ready\n";return 0;
                }
            }
            std::cerr<<"local voice: Parakeet Ultra decoder unusable\n";return 1;
        }
#endif
        if(CheckMoonshineModel(model,&problem)){std::cout<<"local voice: Moonshine Small English decoder ready\n";return 0;}
        std::cerr<<"local voice: Moonshine model unusable: "<<problem.toStdString()<<"\n";return 1;
#else
        std::cerr<<"local voice: not compiled\n";return 1;
#endif
    }
    // The action surface for voice modules (docs/VOICE_MODULES.md).
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--export-capabilities")) {
        QCoreApplication exporter(argc, argv);
        QString problem;
        if (!forevertas::app::ExportCapabilities(exporter.arguments().at(2), QStringLiteral(FOREVERTAS_VERSION), &problem)) {
            std::cerr << "capabilities not written: " << problem.toStdString() << "\n";
            return 1;
        }
        std::cout << "capabilities: " << forevertas::app::ActionSurface().size() << ", surface "
                  << forevertas::app::SurfaceHash().left(16).toStdString() << "\n";
        return 0;
    }
    // Loads a voice module exactly as this app does and answers requests (docs/VOICE_MODULES.md).
    if (argc >= 3 && argc <= 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--check-voice-module")) {
        QCoreApplication checker(argc, argv);
        return forevertas::app::RunVoiceModuleCheck(checker.arguments().mid(2), QStringLiteral(FOREVERTAS_VERSION));
    }
    // The bundled voice module: present, the file built in, and it loads and
    // passes its self-test with this app's capabilities (release checks).
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--check-voice-module")) {
        QCoreApplication checker(argc, argv);
        QCoreApplication::setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));
        const QString version = QStringLiteral(FOREVERTAS_VOICE_BUNDLED_VERSION);
        if (version.isEmpty()) {
            std::cout << "voice module: none bundled\n";
            return 1;
        }
        QFile file(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("voice/module/forevertas-voice.wasm")));
        const QByteArray wasm = file.open(QIODevice::ReadOnly) ? file.read(16 << 20) : QByteArray();
        if (QString::fromLatin1(QCryptographicHash::hash(wasm, QCryptographicHash::Sha256).toHex()) !=
            QStringLiteral(FOREVERTAS_VOICE_BUNDLED_SHA256)) {
            std::cerr << "voice module: the bundled file is missing or not the one this app was built with\n";
            return 1;
        }
        int cases = 0;
        qint64 maxFuel = 0;
        if (const QString why = forevertas::app::CheckVoiceModuleFile(wasm, &cases, &maxFuel); !why.isEmpty()) {
            std::cerr << "voice module: " << version.toStdString() << " refused: " << why.toStdString() << "\n";
            return 1;
        }
        std::cout << "voice module: " << version.toStdString() << " ready (" << cases << " self-test cases, max fuel "
                  << maxFuel << ")\n";
        return 0;
    }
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
        if (!module.loaded || module.carState == nullptr || module.setMapWorld == nullptr ||
            module.flatMapCreateInWorld == nullptr || module.exportVideoInWorld == nullptr) {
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
        const int exitCode = forevertas::viewer::RunRaceDrawingCheck(checker.arguments());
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
        const int exitCode = forevertas::viewer::RunVideoExport(exporter.arguments().at(2));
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
    forevertas::app::UseCodeFont();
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
    // One window per results folder: this start shows the one already open.
    // (before the log: this start is no session of its own then)
    forevertas::app::WindowInstance instance;
    if (!smokeTest) {
        using Start = forevertas::app::WindowInstance::Start;
        switch (instance.start(forevertas::app::SearchSessionStore::Root())) {
        case Start::Go:
            break;
        case Start::Shown:
            return EXIT_SUCCESS;
        case Start::NoAnswer:
            QMessageBox::warning(nullptr, QStringLiteral("ForeverTAS"),
                                 QStringLiteral("ForeverTAS is already open, but its window does not answer. "
                                                "Wait until it does, or end it, then start ForeverTAS again."));
            return EXIT_FAILURE;
        case Start::Closing:
            QMessageBox::warning(nullptr, QStringLiteral("ForeverTAS"),
                                 QStringLiteral("ForeverTAS is still closing. Start it again in a moment."));
            return EXIT_FAILURE;
        }
    }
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
            [&] { forevertas::viewer::BeginViewerShutdown(); tabs.requestShutdown(); updates.cancelDownload(); },
            [&] { return tabs.shutdownReady() && forevertas::viewer::ViewerIdle() &&
                         QThreadPool::globalInstance()->activeThreadCount() == 0; },
            [&] { tabs.flush(); forevertas::app::AppSettings::Instance().sync(); },
            [&presence] {
                forevertas::viewer::EndViewerProcesses();
                forevertas::app::AppSettings::Instance().shutDown();
                forevertas::app::FileWriter::Instance().shutDown();
                forevertas::app::StopStallWatch();
                forevertas::diagnostics::Log("closed");
                presence.unlock();   // (the process ends without destroying it)
                RelaunchOnSoftwareIfAsked();
                forevertas::app::FinishDiagnostics();
                EndProcess(EXIT_SUCCESS);
            });
    instance.setClosing([&shutdown] { return shutdown.closing(); });
    QObject::connect(&preferences, &forevertas::app::AppPreferences::resultsSavingChanged, &instance, [&instance, smokeTest] {
        if (!smokeTest) instance.follow(forevertas::app::SearchSessionStore::Root());
    });
    shutdown.setPendingDescription([&] {
        const int background = QThreadPool::globalInstance()->activeThreadCount();
        const QString tabsPending = tabs.shutdownPending();
        const QString viewPending = forevertas::viewer::ViewerPending();
        return (tabsPending.isEmpty() ? QString() : tabsPending + QStringLiteral("; ")) +
               (viewPending.isEmpty() ? QString() : viewPending + QStringLiteral("; ")) +
               QStringLiteral("%1 background task(s)").arg(background);
    });
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    // The In-game view's module draws on its own Vulkan device, and the
    // window draws on that same device: its frames are the window's textures.
    // Started again after the window's graphics failed: the software renderer, without In-game.
    const bool softwareWindow = StartedAgainOnSoftware();
    if (softwareWindow) {
        forevertas::diagnostics::Log("window: started again on the software renderer (the graphics failed at the last start)");
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    } else if (forevertas::viewer::LoadedRenderModule().loaded && forevertas::viewer::StartRenderModuleVulkan() &&
               forevertas::viewer::RenderModuleCanPresent()) {
        forevertas::diagnostics::Log("render module loaded: the window draws with Vulkan on the module's device");
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
        // (what this graphics driver is known to do with the module's races, applied to it)
        forevertas::viewer::KnownRaceDrawing();
        const forevertas::viewer::EcoMode &eco = forevertas::viewer::EcoMode::Instance();
        forevertas::diagnostics::Log("eco mode: %s", !eco.on() ? "off" : eco.automatic() ? "on by itself" : "on");
    }
    forevertas::app::ReplayVerdicts &verdicts = forevertas::app::ReplayVerdicts::Instance();
    verdicts.enable(QCoreApplication::applicationFilePath());
    QObject::connect(&application, &QCoreApplication::aboutToQuit, &verdicts, &forevertas::app::ReplayVerdicts::stop);
    // Other machines searching for this one (docs/REMOTE.md): off until a room is opened
    forevertas::app::remote::RemoteSearch remote;
    tabs.setRemoteSearch(&remote);
    // (on Windows the process ends without destroying anything: the lending process is ended here)
    QObject::connect(&application, &QCoreApplication::aboutToQuit, &remote, &forevertas::app::remote::RemoteSearch::endLending);
    QObject::connect(&preferences, &forevertas::app::AppPreferences::computeBackendsChanged, &remote,
                     &forevertas::app::remote::RemoteSearch::refreshLocalGpus);
    // TAS together (docs/REMOTE.md): a session on the relay, tied to the tabs
    forevertas::app::TogetherLink together(tabs, &remote);
    // A semantic, in-process command palette; independent of the MCP server.
    forevertas::app::LocalControl localControl(tabs, [&] {
        using Status = forevertas::app::remote::TogetherSession::Status;
        const Status status = together.session()->status();
        return shutdown.closing() || (status != Status::Idle && status != Status::Ended);
    });
#ifdef FOREVERTAS_LOCAL_VOICE
    // Discover the packaged model without opening an audio device.
    // Loading the model and pressing the microphone are separate gestures.
    const auto voiceOverride=forevertas::app::VoiceModelOverride();
    forevertas::app::VoiceModelInstaller voiceInstaller;
    forevertas::app::LocalVoice localVoice(forevertas::app::LocalVoice::modelPath(QCoreApplication::applicationDirPath(),voiceOverride));
    if(voiceOverride.isNull())localVoice.setOptionalInstaller(&voiceInstaller,[]{return forevertas::app::VoiceModelInstaller::InstalledModelPath();},
        []{return forevertas::app::VoiceModelInstaller::InstalledFallbackPath();});
#endif
    // (declared after what the window reads, so the window goes first)
    QQmlApplicationEngine engine;
    // MCP: off unless turned on in Preferences, or for this session when an
    // MCP client started the window (--enable-mcp).
    forevertas::app::McpBridge mcp(tabs, &engine,
                                   application.arguments().contains(QStringLiteral("--enable-mcp")) &&
                                           !smokeTest);
    engine.addImportPath(QCoreApplication::applicationDirPath() +
                         QStringLiteral("/qml"));
    // Voice modules (docs/VOICE_MODULES.md): the bundled one and the signed
    // updates, each loaded and self-tested by the module host before use.
    forevertas::app::VoiceModules voiceModules([] {
        forevertas::app::VoiceModules::Options o;
        o.directory = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                              .filePath(QStringLiteral("voice-modules"));
        o.appVersion = QStringLiteral(FOREVERTAS_VERSION);
        o.interfaceVersion = forevertas::app::kVoiceInterface;
        for (const auto &c : forevertas::app::ActionSurface()) o.capabilities.insert(c.name);
        o.publicKey = forevertas::app::VoiceIndexPublicKey();
        o.bundled = {QStringLiteral(FOREVERTAS_VOICE_BUNDLED_VERSION),
                     QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("voice/module/forevertas-voice.wasm")),
                     QStringLiteral(FOREVERTAS_VOICE_BUNDLED_SHA256), QString()};
        o.check = [](const QByteArray &wasm) { return forevertas::app::CheckVoiceModuleFile(wasm); };
        o.verdictKey = forevertas::app::SurfaceHash() + u':' + forevertas::app::voice_wasm::hostVersion();
        return o;
    }());
    // Voice requests are answered by the modules VoiceModules chose (selected, previous, bundled).
    localControl.beginVoiceStartup();
    const auto installVoiceChain = [&voiceModules,&localControl]() {
        const auto generation=localControl.nextVoiceLoad();
        if (voiceModules.checking()) return; // A final may arrive while the bundled self-test is running.
        const QPointer<forevertas::app::LocalControl> control(&localControl);
        forevertas::app::InstallVoiceModuleChain(voiceModules.chainFiles(),QStringLiteral(FOREVERTAS_VERSION),
            [control,generation](bool usable){
                if (auto *app=QCoreApplication::instance())
                    QMetaObject::invokeMethod(app,[control,generation,usable]{
                        if(control)control->finishVoiceStartup(generation,usable);
                    },Qt::QueuedConnection);
            });
    };
    installVoiceChain();
    QObject::connect(&voiceModules, &forevertas::app::VoiceModules::activeChanged, &voiceModules, installVoiceChain);
    if (voiceModules.updatesAvailable() && !smokeTest)
        QTimer::singleShot(15000, &voiceModules, [&voiceModules]() { voiceModules.checkForUpdates(); });
    engine.setInitialProperties({
            {QStringLiteral("voiceModules"), QVariant::fromValue(static_cast<QObject *>(&voiceModules))},
            // (shown once it has its graphics device: after the load)
            {QStringLiteral("shown"), false},
            {QStringLiteral("shutdown"), QVariant::fromValue(static_cast<QObject *>(&shutdown))},
            {QStringLiteral("tabs"),
             QVariant::fromValue(static_cast<QObject *>(&tabs))},

            {QStringLiteral("updater"),
             QVariant::fromValue(static_cast<QObject *>(&updates))},
            {QStringLiteral("logs"),
             QVariant::fromValue(static_cast<QObject *>(&logs))},
#ifdef FOREVERTAS_LOCAL_VOICE
            {QStringLiteral("localVoice"), QVariant::fromValue(static_cast<QObject *>(&localVoice))},
#endif
            {QStringLiteral("localControl"),
             QVariant::fromValue(static_cast<QObject *>(&localControl))},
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
        // ForeverTAS started again: this window comes to the front
        QObject::connect(&instance, &forevertas::app::WindowInstance::showRequested, window, [window](const QByteArray &token) {
            forevertas::diagnostics::Log("window: started again, shown");
            forevertas::app::BringToFront(*window, token);
        });
    }
    tabs.addStartNotice(forevertas::app::UpdateFailedMessage(QCoreApplication::arguments()));
    QTimer::singleShot(0, &tabs, &forevertas::app::TabManager::tellStartNotice);
    forevertas::diagnostics::Log("window loaded");
    forevertas::app::LogQmlSetup(engine);
    forevertas::app::WatchWindow(
            qobject_cast<QQuickWindow *>(engine.rootObjects().value(0)));
    // Never a running app without a window: graphics that fail before the first frame start the app again on the
    // software renderer once, and if that fails too it says so and ends.
    if (auto *const window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0))) {
        auto framed = std::make_shared<std::atomic<bool>>(false);
        QObject::connect(window, &QQuickWindow::frameSwapped, window, [framed] { *framed = true; }, Qt::DirectConnection);
        QObject::connect(
                window, &QQuickWindow::sceneGraphError, &application,
                [&shutdown, framed, softwareWindow](QQuickWindow::SceneGraphError, const QString &message) {
                    if (*framed) return;
                    // (the tabs and settings are saved as at any close; nothing was shown yet)
                    const auto closeNow = [&shutdown] {
                        if (shutdown.requestClose()) QCoreApplication::quit();
                        else QObject::connect(&shutdown, &forevertas::app::ShutdownController::readyToClose,
                                              QCoreApplication::instance(), [] { QCoreApplication::quit(); });
                    };
                    forevertas::diagnostics::Log("window: graphics failed before the first frame (%s)", qUtf8Printable(message));
                    if (!softwareWindow) {
                        g_relaunchOnSoftware = true;
                        closeNow();
                        return;
                    }
                    QMessageBox::critical(
                            nullptr, QStringLiteral("ForeverTAS"),
                            QCoreApplication::translate("main", "ForeverTAS could not start its window: the graphics "
                                                                "driver refused both the graphics card and the software "
                                                                "renderer (%1). Update the graphics driver and try again.")
                                    .arg(message));
                    closeNow();
                },
                Qt::QueuedConnection);
    }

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
    // On Wayland the window is neither hidden nor destroyed at the end. Both wait without limit for Qt's render
    // thread, and a graphics driver can hold that thread for good while it shows a frame (NVIDIA: in
    // vkQueuePresentKHR, waiting for an event of the compositor). So, once everything is saved, the teardown runs
    // without the window: what each destructor of Run would finish, in their order, then the process ends. No event
    // is handled in between: a frame of the window could wait for that thread too. (Searches, the viewer's work and
    // its processes ended before the close was ready. X11 keeps the whole teardown: Qt hands what was copied to the
    // clipboard manager there.)
    const auto endInPlace = [&](int exitCode) {
        forevertas::app::StopStallWatch();
        forevertas::diagnostics::Log("closed (%d)", exitCode);
        presence.unlock();   // (the process ends without destroying it)
        RelaunchOnSoftwareIfAsked();
        forevertas::app::FinishDiagnostics();
        forevertas::app::WaitForBackgroundThreads();
        voiceModules.shutDown();
        mcp.shutDown();
#ifdef FOREVERTAS_LOCAL_VOICE
        localVoice.shutDown();
        voiceInstaller.dropUnfinished();
#endif
        remote.setRoomLending({});
        remote.setSessionRoomOpen(false);
        remote.shutDown();
        forevertas::viewer::EndViewerProcesses();
        tabs.flush();
        forevertas::app::AppPreferences::FlushVoiceFeedback();
        QThreadPool::globalInstance()->waitForDone();
        forevertas::app::ComputeModules::ReleaseSearchCachesAtExit();
        forevertas::app::AppSettings::Instance().shutDown();
        forevertas::app::FileWriter::Instance().shutDown();
        instance.release();
        EndProcess(exitCode);
    };
    const bool endsInPlace = QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
    if (endsInPlace) shutdown.setFinish([&endInPlace] { endInPlace(EXIT_SUCCESS); });
    const int exitCode = application.exec();
    if (endsInPlace) endInPlace(exitCode);
#if defined(_WIN32)
    // (the process ends below without destroying anything: what the close saved last is still being written)
    if (!smokeTest) forevertas::app::FinishSaves(tabs);
#endif
    forevertas::app::StopStallWatch();
    forevertas::diagnostics::Log("closed (%d)", exitCode);
    presence.unlock();   // (on Windows the process ends without destroying it)
    RelaunchOnSoftwareIfAsked();
    forevertas::app::FinishDiagnostics();
#if defined(_WIN32)
    // (no teardown on Windows: destroying the window system at exit crashed in Qt's platform plugin after the log
    // said "closed normally")
    forevertas::viewer::EndViewerProcesses();
    forevertas::app::ComputeModules::ReleaseSearchCachesAtExit();
    EndProcess(exitCode);
#endif
    // (the close waited for them already; one could still have started since)
    forevertas::app::WaitForBackgroundThreads();
    return exitCode;
}

}  // namespace

int main(int argc, char **argv) {
    const int exitCode = Run(argc, argv);
    forevertas::app::ComputeModules::ReleaseSearchCachesAtExit();
#if defined(_WIN32)
    EndProcess(exitCode);
#else
    return exitCode;
#endif
}
