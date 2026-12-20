// Screenshots of the main window in given UI states, for checking layouts by
// eye. The replay's inputs are the previewed run.
//
//   forevertas-ui-capture PACKS REPLAY OUT_DIR [STATE...]
//
// States (each one PNG, applied in order, cumulative): vertical, horizontal
// (the Inputs timeline across), headers-off, headers-on, scrub (the timeline
// a second in), and for the tabs: tab-open:REPLAY (a new tab, a new TAS),
// tab-duplicate, tab-rename:NAME, tab-switch:N, tab-hover:N (its preview
// card), tab-search:N / tab-stop:N, ghosts:on / ghosts:off; and for TAS
// together (a relay at FOREVERTAS_RELAY, e.g. `wrangler dev` in relay/):
// together-start (a session on the shown tab's map, the Live TAS panel
// shown), together-guest:NAME (someone joins: two TASes, one searching, a
// History row, where they are), together-hover:NAME (the card of their first
// TAS), together-lend:NAME (lending them this computer), together-away:NAME
// (their connection drops and stays down), together-drop (this window's
// connection drops: shot at once), together-follow:NAME,
// together-join-from:FILE (joins the invite another capture writes to FILE;
// FT_CAPTURE_LENDER_APP: the app lent machines run); for the History
// and TASes panels: history-data (TASes, a second tab, searches with
// restarts: History rows of three TASes), hover:OBJECT and click:OBJECT (the
// pointer on an item, e.g. historyRow_2, tasRow_1, or a dock tab: dockTab=search),
// key:OBJECT:down|up|end; geometry:OBJECT (where an item is, printed: no PNG);
// paste:FILE (the file's text pasted: the code's dialog once read and checked).
// input-check: keys and mouse through the window as the platform delivers
// them (Ctrl+T, Ctrl+Tab, Ctrl+Shift+Tab, Ctrl+W, middle click, double
// click rename, dragging a tab, Ctrl+V of a code), each "ok" or "FAILED".
// With a render module (FOREVERTAS_RENDER_MODULE), the window draws on its
// Vulkan device as the app's does. FT_CAPTURE_SETTINGS="key=value;...":
// settings in place before the window loads (e.g. ui/renderMode=module).
#include "app/app_settings.h"
#include "app/diagnostics_startup.h"
#include "app/app_preferences.h"
#include "app/search_controller.h"
#include "app/tab_manager.h"
#include "app/tas_library.h"
#include "app/together_link.h"
#include "app/remote/remote_search.h"
#include "app/share_codes.h"
#include "app/share_variant.h"
#include "share/share_code.h"
#include "app/search_session_store.h"
#include "app/tas.h"
#include "history_fixture.h"
#include "viewer/race_drawing_check.h"
#include "viewer/race_timeline_item.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/render_module_library.h"

#include <QApplication>
#include <QDateTime>
#include <QJsonObject>
#include <QDir>
#include <QGuiApplication>
#include <QFile>
#include <QElapsedTimer>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QCursor>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQmlContext>
#include <QQmlExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QKeyEvent>
#include <QClipboard>
#include <QTest>
#include <QWheelEvent>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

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
        Wait(50);
    }
    return true;
}

}  // namespace

int main(int argc, char **argv) {
    // (In-game's first race on this driver, in a process of its own: this program, as the app)
    if (argc >= 4 && QByteArray(argv[1]) == forevertas::viewer::kRaceDrawingCheckArgument) {
        QGuiApplication checker(argc, argv);
        QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
        QCoreApplication::setApplicationName(QStringLiteral("UiCapture"));
        QStandardPaths::setTestModeEnabled(true);
        std::_Exit(forevertas::viewer::RunRaceDrawingCheck(argc, argv));
    }
    if (argc < 4) {
        std::cerr << "usage: forevertas-ui-capture PACKS REPLAY OUT_DIR [STATE...]\n";
        return 2;
    }
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("UiCapture"));
    // (as the app: machines lent to it check they run the same version)
    QCoreApplication::setApplicationVersion(QStringLiteral(FOREVERTAS_VERSION));
    QStandardPaths::setTestModeEnabled(true);
    forevertas::app::AppSettings::Instance().clear();
    for (const QString &setting : qEnvironmentVariable("FT_CAPTURE_SETTINGS").split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const qsizetype equals = setting.indexOf(QLatin1Char('='));
        if (equals > 0) forevertas::app::AppSettings::Instance().setValue(setting.left(equals), setting.mid(equals + 1));
    }
    // the tabs and TASes of this capture only
    const QString results = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) +
            QStringLiteral("/capture-results");
    QDir(results).removeRecursively();
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", results.toUtf8());

    forevertas::app::TasLibrary tases;
    forevertas::app::TabManager tabs(tases);
    tabs.restore();
    forevertas::app::SearchController &controller = *tabs.current()->controller();
    forevertas::viewer::RaceViewerController &viewer = *tabs.current()->viewer();
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    // The log: next to the screenshots.
    forevertas::app::StartDiagnostics();
    const bool inGame = !qEnvironmentVariableIsSet("FT_CAPTURE_FLAT_ONLY") &&
            forevertas::viewer::LoadedRenderModule().loaded && forevertas::viewer::StartRenderModuleVulkan();
    if (inGame) QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
    forevertas::app::DiagnosticsLogs logs;
    forevertas::app::remote::RemoteSearch remote;
    // (lending in TAS together: the lent machine is the app, not this program)
    if (!qEnvironmentVariableIsEmpty("FT_CAPTURE_LENDER_APP")) remote.setLenderApp(qEnvironmentVariable("FT_CAPTURE_LENDER_APP"));
    tabs.setRemoteSearch(&remote);
    forevertas::app::TogetherLink together(tabs, &remote);
    std::vector<std::unique_ptr<forevertas::app::remote::TogetherSession>> guests;
    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, [](const QList<QQmlError> &warnings) {
        for (const QQmlError &warning : warnings) std::cerr << warning.toString().toStdString() << '\n';
    });
    engine.setInitialProperties({{QStringLiteral("shown"), !inGame},
                                 {QStringLiteral("tabs"), QVariant::fromValue(static_cast<QObject *>(&tabs))},
                                 {QStringLiteral("logs"), QVariant::fromValue(static_cast<QObject *>(&logs))},
                                 {QStringLiteral("remote"), QVariant::fromValue(static_cast<QObject *>(&remote))},
                                 {QStringLiteral("together"), QVariant::fromValue(static_cast<QObject *>(&together))}});
    engine.load(QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_SOURCE_DIR "/qml/Main.qml")));
    if (engine.rootObjects().isEmpty()) {
        std::cerr << "failed to create Main.qml\n";
        return 1;
    }
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().front());
    if (window == nullptr) return 1;
    if (inGame) {
        if (!forevertas::viewer::UseRenderModuleDevice(window)) std::cerr << "In-game: the window has a device of its own\n";
        window->setProperty("shown", true);
    }
    window->resize(1600, 900);
    // a capture killed before leaves the "did not close normally" notice
    if (QObject *notice = window->findChild<QObject *>(QStringLiteral("previousSessionDialog")))
        QTimer::singleShot(200, notice, [notice] { QMetaObject::invokeMethod(notice, "close"); });

    forevertas::app::AppPreferences::Instance().setPacksDirectory(QString::fromLocal8Bit(argv[1]));
    // FT_CAPTURE_SESSIONS=N: N saved sessions for this map in History
    if (const int sessions = qEnvironmentVariableIntValue("FT_CAPTURE_SESSIONS"); sessions > 0) {
        forevertas::SearchRequest request{argv[1], argv[2]};
        for (int session = 0; session < sessions; ++session) {
            // listed only with a saved restart
            const auto location = forevertas::app::SearchSessionStore::Create(request);
            forevertas::app::SearchSessionStore::SaveAbortedCycle(location, request, 0, forevertas::SearchLiveUpdate{});
        }
    }
    controller.setReplayPath(QString::fromLocal8Bit(argv[2]));
    controller.extractReplayInputs();
    WaitUntil([&] { return !controller.baseInputScript().isEmpty(); }, 20000);
    controller.previewBaseInputs();
    if (!WaitUntil([&] { return viewer.loaded() && viewer.runCount() > 0; }, 30000)) {
        std::cerr << "the replay's run did not load\n";
        return 1;
    }
    Wait(1500);

    const QString directory = QString::fromLocal8Bit(argv[3]);
    QDir().mkpath(directory);
    auto *timeline = window->findChild<QObject *>(QStringLiteral("raceTimeline"));
    auto *dockSpace = window->findChild<QObject *>(QStringLiteral("dockSpace"));
    int failures = 0;
    for (int i = 4; i < argc; ++i) {
        const QString state = QString::fromLocal8Bit(argv[i]);
        if (state == "horizontal" || state == "vertical") {
            if (timeline) timeline->setProperty("horizontal", state == "horizontal");
        } else if (state == "headers-off" || state == "headers-on") {
            // every panel's header
            for (QQuickItem *item : dockSpace ? dockSpace->findChildren<QQuickItem *>() : QList<QQuickItem *>()) {
                if (item->property("isDockPanel").toBool())
                    QMetaObject::invokeMethod(dockSpace, "setHeaderShown", Q_ARG(QVariant, item->property("panelId")),
                                              Q_ARG(QVariant, state == "headers-on"));
            }
        } else if (state.startsWith("hide:") || state.startsWith("show:")) {
            // one panel's header; where its content and frame go while it slides
            QQuickItem *panel = nullptr;
            for (QQuickItem *item : dockSpace->findChildren<QQuickItem *>()) {
                if (item->property("isDockPanel").toBool() &&
                    item->property("panelId").toString() == state.mid(5)) panel = item;
            }
            const auto content = [&] {
                return panel ? QRectF(panel->mapToScene(QPointF(0, 0)), panel->size()) : QRectF();
            };
            const QRectF before = content();
            if (dockSpace)
                QMetaObject::invokeMethod(dockSpace, "setHeaderShown",
                                          Q_ARG(QVariant, state.mid(5)),
                                          Q_ARG(QVariant, state.startsWith("show:")));
            double topLow = before.top(), topHigh = before.top();
            double bottomLow = before.bottom(), bottomHigh = before.bottom();
            for (int step = 0; step < 30; ++step) {
                Wait(16);
                const QRectF now = content();
                topLow = std::min(topLow, now.top());
                topHigh = std::max(topHigh, now.top());
                bottomLow = std::min(bottomLow, now.bottom());
                bottomHigh = std::max(bottomHigh, now.bottom());
            }
            const QRectF after = content();
            std::cout << state.toStdString() << ": content top " << before.top() << " -> "
                      << after.top() << " (range " << topLow << ".." << topHigh << "), bottom "
                      << before.bottom() << " -> " << after.bottom() << " (range " << bottomLow
                      << ".." << bottomHigh << ")\n";
        } else if (state.startsWith("float:")) {
            // float:PANEL:x,y,w,h puts the panel's group floating there
            const QStringList parts = state.split(':');
            QObject *layout = dockSpace ? dockSpace->property("layout").value<QObject *>() : nullptr;
            QString group;
            if (layout)
                QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group),
                                          Q_ARG(QString, parts.value(1)));
            bool floating = false;
            if (layout)
                QMetaObject::invokeMethod(layout, "isFloating", Q_RETURN_ARG(bool, floating),
                                          Q_ARG(QString, group));
            if (layout && !floating)
                QMetaObject::invokeMethod(layout, "toggleFloating", Q_ARG(QString, group));
            const QStringList r = parts.value(2).split(',');
            if (layout && r.size() == 4) {
                QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group),
                                          Q_ARG(QString, parts.value(1)));
                QRectF used;
                QMetaObject::invokeMethod(layout, "placeFloating", Q_RETURN_ARG(QRectF, used),
                                          Q_ARG(QString, group),
                                          Q_ARG(QRectF, QRectF(r[0].toDouble(), r[1].toDouble(),
                                                               r[2].toDouble(), r[3].toDouble())));
            }
        } else if (state.startsWith("cuboid-drag")) {
            // cuboid-drag[:through|:raster]: a box ahead of the car, selected;
            // its Z resize handle (across the view) dragged 80 px with the
            // mouse; did it change?
            if (state.endsWith(":raster") || state.endsWith(":through"))
                forevertas::app::AppPreferences::Instance().setDrawTargetsThroughBlocks(state.endsWith(":through"));
            auto *boxes = controller.cuboidTargets();
            const QVector3D car = viewer.property("carPosition").value<QVector3D>();
            if (boxes->count() == 0) boxes->addTarget(car.x(), car.y(), car.z());
            boxes->selectTarget(0);
            boxes->moveSelectedTo(car.x() + 12, car.y(), car.z());
            controller.setEvaluationTargetId(QStringLiteral("volume-entry-time"));
            Wait(1500);
            const auto before = boxes->selectedTarget();
            QQuickItem *raster = window->findChild<QQuickItem *>(QStringLiteral("rasterMapView"));
            QObject *handle = nullptr;
            for (QObject *model : window->findChildren<QObject *>(QStringLiteral("cuboidResizeHandleZ"))) {
                if (model->property("visible").toBool()) handle = model;
            }
            if (raster == nullptr || handle == nullptr) {
                std::cout << "cuboid-drag: no handle\n";
                ++failures;
                continue;
            }
            QVector3D at;
            QMetaObject::invokeMethod(raster, "mapFrom3DScene", Q_RETURN_ARG(QVector3D, at),
                                      Q_ARG(QVector3D, handle->property("scenePosition").value<QVector3D>()));
            const QPointF start = raster->mapToScene(QPointF(at.x(), at.y()));
            const auto send = [&](QEvent::Type type, QPointF point, Qt::MouseButtons buttons) {
                QMouseEvent event(type, point, point, window->mapToGlobal(point.toPoint()),
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons,
                                  Qt::NoModifier);
                QCoreApplication::sendEvent(window, &event);
            };
            send(QEvent::MouseButtonPress, start, Qt::LeftButton);
            QObject *viewportItem = window->findChild<QObject *>(QStringLiteral("raceViewport"));
            std::cout << "cuboid-drag: after the press, drag active "
                      << (viewportItem ? viewportItem->property("cuboidDragActive").toBool() : false)
                      << ", pointer captured "
                      << (viewportItem ? viewportItem->property("cuboidPointerCaptured").toBool() : false)
                      << ", handle visible " << handle->property("visible").toBool() << " pickable "
                      << handle->property("pickable").toBool() << '\n';
            for (int step = 1; step <= 8; ++step) {
                Wait(30);
                send(QEvent::MouseMove, start + QPointF(10.0 * step, 0), Qt::LeftButton);
            }
            send(QEvent::MouseButtonRelease, start + QPointF(80, 0), Qt::NoButton);
            Wait(500);
            const auto after = boxes->selectedTarget();
            std::cout << "cuboid-drag: handle at (" << start.x() << ", " << start.y() << "), size x "
                      << before.value("sizeX").toDouble() << " -> " << after.value("sizeX").toDouble()
                      << ", size z " << before.value("sizeZ").toDouble() << " -> "
                      << after.value("sizeZ").toDouble() << ", center z "
                      << before.value("centerZ").toDouble() << " -> " << after.value("centerZ").toDouble()
                      << (before == after ? " UNCHANGED" : " changed") << '\n';
        } else if (state == "timeline-wrap") {
            // the timeline's cursor dragged to the window's edge along time:
            // the pointer should come back from the other edge, time going on
            QQuickItem *line = window->findChild<QQuickItem *>(QStringLiteral("raceTimeline"));
            if (line == nullptr) { ++failures; continue; }
            const bool across = line->property("horizontal").toBool();
            const QPointF center = line->mapToScene(QPointF(line->width() / 2, line->height() / 2));
            const auto send = [&](QEvent::Type type, QPointF point, Qt::MouseButtons buttons) {
                QCursor::setPos(window->screen(), window->mapToGlobal(point.toPoint()));
                QMouseEvent event(type, point, point, window->mapToGlobal(point),
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons,
                                  Qt::NoModifier);
                QCoreApplication::sendEvent(window, &event);
            };
            send(QEvent::MouseButtonPress, center, Qt::LeftButton);
            const qint64 start = viewer.property("timeMs").toLongLong();
            // the timeline's own far edge along time
            const QPointF edge = line->mapToScene(across ? QPointF(line->width() - 0.5, line->height() / 2)
                                                         : QPointF(line->width() / 2, line->height() - 0.5));
            const QPointF near = line->mapToScene(across ? QPointF(line->width() - 40, line->height() / 2)
                                                         : QPointF(line->width() / 2, line->height() - 40));
            send(QEvent::MouseMove, near, Qt::LeftButton);
            Wait(100);
            const qint64 beforeEdge = viewer.property("timeMs").toLongLong();
            send(QEvent::MouseMove, edge, Qt::LeftButton);
            Wait(100);
            const QPoint jumped = window->mapFromGlobal(QCursor::pos(window->screen()));
            const QPointF jumpedInLine = line->mapFromScene(QPointF(jumped));
            const qint64 atEdge = viewer.property("timeMs").toLongLong();
            // carry on 30 px past the jump, as the hand would; where the
            // pointer could not jump (Wayland), on past the edge
            const bool warped = QRectF(QPointF(0, 0), line->size()).contains(jumpedInLine) &&
                                (across ? jumpedInLine.x() : jumpedInLine.y()) < 20;
            QPointF on = warped ? QPointF(jumped) : edge;
            if (across) on.setX(on.x() + 30); else on.setY(on.y() + 30);
            const auto move = [&](QPointF point) {
                QMouseEvent event(QEvent::MouseMove, point, point, window->mapToGlobal(point), Qt::NoButton,
                                  Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &event);
            };
            if (warped) {
                move(QPointF(jumped));
                Wait(100);
            }
            move(on);
            Wait(300);
            if (!warped) window->grabWindow().save(directory + "/timeline-drawn-pointer.png");
            const qint64 after = viewer.property("timeMs").toLongLong();
            send(QEvent::MouseButtonRelease, on, Qt::NoButton);
            std::cout << "timeline-wrap: " << (warped ? "pointer moved" : "pointer drawn (cannot move it)") << ", "
                      << (across ? "horizontal" : "vertical")
                      << ", pointer at the timeline's edge (" << (across ? line->width() : line->height())
                      << " px long) -> " << (across ? jumpedInLine.x() : jumpedInLine.y())
                      << "; time " << start << " -> " << beforeEdge << " -> " << atEdge << " -> " << after
                      << " ms\n";
        } else if (state.startsWith("panel-drag:") || state.startsWith("panel-resize:")) {
            // panel-drag:PANEL drags its header 200 px; panel-resize:PANEL its
            // bottom edge (floating): the time each pointer move takes
            const bool resize = state.startsWith("panel-resize:");
            const QString panelId = state.section(':', 1);
            QQuickItem *frame = nullptr;
            for (QQuickItem *item : dockSpace->findChildren<QQuickItem *>()) {
                if (item->property("groupId").isValid() && item->property("currentPanel").toString() == panelId)
                    frame = item;
            }
            if (frame == nullptr) { std::cout << state.toStdString() << ": no frame\n"; ++failures; continue; }
            const QPointF start = resize
                    ? frame->mapToScene(QPointF(frame->width() / 2, frame->height() - 1))
                    : frame->mapToScene(QPointF(frame->width() / 2, 12));
            const auto send = [&](QEvent::Type type, QPointF point, Qt::MouseButtons buttons) {
                QMouseEvent event(type, point, point, window->mapToGlobal(point),
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons,
                                  Qt::NoModifier);
                QCoreApplication::sendEvent(window, &event);
            };
            // perf record --control=fifo:PERF_CTL: only this drag is recorded
            static bool profiled = false;
            const QByteArray control = qgetenv("PERF_CTL");
            const bool profile = !profiled && !control.isEmpty();
            const auto perf = [&](const char *command) {
                if (!profile) return;
                if (FILE *fifo = std::fopen(control.constData(), "w")) {
                    std::fputs(command, fifo);
                    std::fclose(fifo);
                }
            };
            perf("enable\n");
            QElapsedTimer total;
            total.start();
            send(QEvent::MouseButtonPress, start, Qt::LeftButton);
            std::vector<double> times;
            for (int step = 1; step <= 40; ++step) {
                QElapsedTimer one;
                one.start();
                send(QEvent::MouseMove, start + QPointF(resize ? 0 : 5.0 * step, resize ? -2.0 * step : 3.0 * step),
                     Qt::LeftButton);
                QCoreApplication::processEvents();
                // PANEL_DRAG_FRAMES=1: a frame drawn after each move, as the screen would
                if (qEnvironmentVariableIsSet("PANEL_DRAG_FRAMES")) window->grabWindow();
                times.push_back(one.nsecsElapsed() / 1e6);
            }
            send(QEvent::MouseButtonRelease, start + QPointF(resize ? 0 : 200, resize ? -80 : 120), Qt::NoButton);
            perf("disable\n");
            profiled = profiled || profile;
            std::cout << state.toStdString() << ": first moves";
            for (std::size_t index = 0; index < 6 && index < times.size(); ++index)
                std::cout << ' ' << times[index];
            std::cout << " ms\n";
            std::sort(times.begin(), times.end());
            double sum = 0;
            for (double t : times) sum += t;
            std::cout << state.toStdString() << ": " << times.size() << " moves, mean " << sum / times.size()
                      << " ms, median " << times[times.size() / 2] << " ms, max " << times.back()
                      << " ms, total " << total.elapsed() << " ms\n";
        } else if (state.startsWith("hide-mid:")) {
            // a panel's header half way through hiding: a picture of it
            QMetaObject::invokeMethod(dockSpace, "setHeaderShown", Q_ARG(QVariant, state.mid(9)),
                                      Q_ARG(QVariant, false));
            Wait(70);
            const QString path = directory + "/" + QString::number(i - 3) + "-hide-mid.png";
            window->grabWindow().save(path);
            std::cout << path.toStdString() << '\n';
            Wait(600);
            continue;
        } else if (state == "timeline-grab") {
            // the yellow arrow held: pressed, then the pointer moved by the
            // system (X11: 30 moves of 10 px by events; Wayland: by whoever
            // moves the real pointer while /tmp/timeline-grab-ready exists,
            // e.g. wlrctl), then released; the time and where the pointer is
            QQuickItem *line = window->findChild<QQuickItem *>(QStringLiteral("raceTimeline"));
            if (line == nullptr) { ++failures; continue; }
            const bool across = line->property("horizontal").toBool();
            const QPointF center = line->mapToScene(QPointF(line->width() / 2, line->height() / 2));
            const QPointF global = window->mapToGlobal(center);
            const auto send = [&](QEvent::Type type, QPointF point, QPointF at, Qt::MouseButtons buttons) {
                QMouseEvent event(type, point, point, at,
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons,
                                  Qt::NoModifier);
                QCoreApplication::sendEvent(window, &event);
            };
            const qint64 start = viewer.property("timeMs").toLongLong();
            const bool wayland = QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
            if (wayland) {
                // a real pointer (a virtual device in the compositor) presses
                // at the arrow, moves and lets go: its x y in the window here
                QFile ready(QStringLiteral("/tmp/timeline-grab-ready"));
                ready.open(QIODevice::WriteOnly);
                ready.write(QStringLiteral("%1 %2 %3 %4\n").arg(qRound(center.x())).arg(qRound(center.y()))
                                    .arg(window->width()).arg(window->height()).toUtf8());
                ready.close();
                WaitUntil([] { return QFile::exists(QStringLiteral("/tmp/timeline-grab-done")); }, 20000);
                QFile::remove(QStringLiteral("/tmp/timeline-grab-ready"));
                QFile::remove(QStringLiteral("/tmp/timeline-grab-done"));
                Wait(300);
                std::cout << "timeline-grab: wayland, time " << start << " -> "
                          << viewer.property("timeMs").toLongLong() << " ms\n";
                continue;
            }
            QCursor::setPos(window->screen(), global.toPoint());
            send(QEvent::MouseButtonPress, center, global, Qt::LeftButton);
            {
                for (int step = 0; step < 30; ++step) {
                    // each move from where the pointer was put back
                    const QPoint now = QCursor::pos(window->screen());
                    const QPointF next = QPointF(now) + (across ? QPointF(10, 0) : QPointF(0, 10));
                    send(QEvent::MouseMove, window->mapFromGlobal(next), next, Qt::LeftButton);
                    Wait(20);
                }
            }
            Wait(300);
            const qint64 during = viewer.property("timeMs").toLongLong();
            const QPoint before = QCursor::pos(window->screen());
            send(QEvent::MouseButtonRelease, center, global, Qt::NoButton);
            Wait(300);
            const QPointF after = line->mapFromGlobal(QPointF(QCursor::pos(window->screen())));
            std::cout << "timeline-grab: " << QGuiApplication::platformName().toStdString() << ", "
                      << (across ? "horizontal" : "vertical") << ", time " << start << " -> " << during
                      << " ms; pointer held at (" << before.x() << ", " << before.y()
                      << "), after release in the timeline at (" << after.x() << ", " << after.y() << ")\n";
        } else if (state.startsWith("tab-drag:")) {
            // tab-drag:PANEL:DX:DY: its tab pressed, moved by DX,DY in steps,
            // let go; the group's tabs after and whether it came loose
            const QStringList parts = state.split(':');
            const QString panelId = parts.value(1);
            QObject *layout = dockSpace->property("layout").value<QObject *>();
            QString group;
            QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, panelId));
            QQuickItem *tab = nullptr;
            std::function<void(QQuickItem *)> look = [&](QQuickItem *item) {
                for (QQuickItem *child : item->childItems()) {
                    if (child->property("panelId").toString() == panelId &&
                        !child->property("isDockPanel").toBool() && child->property("active").isValid() &&
                        child->isVisible())
                        tab = child;
                    look(child);
                }
            };
            look(window->contentItem());
            if (tab == nullptr) { std::cout << "tab-drag: no tab\n"; ++failures; continue; }
            const QPointF start = tab->mapToScene(QPointF(tab->width() / 2, tab->height() / 2));
            const QPointF by(parts.value(2).toDouble(), parts.value(3).toDouble());
            const auto send = [&](QEvent::Type type, QPointF point, Qt::MouseButtons buttons) {
                QMouseEvent event(type, point, point, window->mapToGlobal(point),
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &event);
            };
            send(QEvent::MouseButtonPress, start, Qt::LeftButton);
            for (int step = 1; step <= 20; ++step) {
                send(QEvent::MouseMove, start + by * (step / 20.0), Qt::LeftButton);
                Wait(15);
            }
            send(QEvent::MouseButtonRelease, start + by, Qt::NoButton);
            Wait(800);
            QString after;
            QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, after), Q_ARG(QString, panelId));
            QStringList tabs;
            for (const QVariant &entry : layout->property("groups").toList()) {
                const QVariantMap map = entry.toMap();
                if (map.value("id").toString() == group) tabs = map.value("tabs").toStringList();
            }
            std::cout << state.toStdString() << ": " << (after == group ? "still in its group" : "came loose")
                      << "; that group's tabs: " << tabs.join(',').toStdString() << '\n';
            continue;
        } else if (state == "cameras") {
            // which of the car cameras 1, 2, 3 can show this run
            for (int preset = 1; preset <= 3; ++preset) {
                viewer.setProperty("cameraPreset", preset);
                Wait(200);
                std::cout << "cameras: " << preset << (viewer.property("carCameraAvailable").toBool() ? " shows" : " NOT AVAILABLE")
                          << '\n';
            }
            continue;
        } else if (state == "timeline-overshoot") {
            // the arrow held, dragged 3000 px past the run's end, then 100 px
            // back: time should come back from the end at once
            QQuickItem *line = window->findChild<QQuickItem *>(QStringLiteral("raceTimeline"));
            if (line == nullptr) { ++failures; continue; }
            const bool across = line->property("horizontal").toBool();
            const QPointF center = line->mapToScene(QPointF(line->width() / 2, line->height() / 2));
            const auto send = [&](QEvent::Type type, QPointF point, QPointF at, Qt::MouseButtons buttons) {
                QMouseEvent event(type, point, point, at,
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons,
                                  Qt::NoModifier);
                QCoreApplication::sendEvent(window, &event);
            };
            const auto moveBy = [&](qreal pixels, int steps) {
                for (int step = 0; step < steps; ++step) {
                    const QPoint now = QCursor::pos(window->screen());
                    const QPointF next = QPointF(now) + (across ? QPointF(pixels / steps, 0) : QPointF(0, pixels / steps));
                    send(QEvent::MouseMove, window->mapFromGlobal(next), next, Qt::LeftButton);
                    Wait(10);
                }
            };
            QCursor::setPos(window->screen(), window->mapToGlobal(center).toPoint());
            send(QEvent::MouseButtonPress, center, window->mapToGlobal(center), Qt::LeftButton);
            moveBy(3000, 60);
            Wait(200);
            const qint64 atEnd = viewer.property("timeMs").toLongLong();
            moveBy(-100, 10);
            Wait(200);
            const qint64 back = viewer.property("timeMs").toLongLong();
            send(QEvent::MouseButtonRelease, center, window->mapToGlobal(center), Qt::NoButton);
            Wait(200);
            std::cout << "timeline-overshoot: end " << viewer.property("durationMs").toLongLong() << " ms, at the end "
                      << atEnd << " ms, 100 px back " << back << " ms\n";
        } else if (state.startsWith("qml:")) {
            // qml:EXPRESSION run in the window (open a dialog, set a look...)
            QQmlExpression expression(qmlContext(window), window, state.mid(4));
            expression.evaluate();
            if (expression.hasError()) {
                std::cerr << state.toStdString() << ": " << expression.error().toString().toStdString() << '\n';
                ++failures;
                continue;
            }
        } else if (state.startsWith("set:")) {
            // set:OBJECT:PROPERTY:VALUE on the first object of that name (true,
            // false, a number or text)
            const QStringList parts = state.split(':');
            QObject *object = window->findChild<QObject *>(parts.value(1));
            // items a Repeater made are found through the item tree
            std::function<QQuickItem *(QQuickItem *)> visual = [&](QQuickItem *item) -> QQuickItem * {
                if (item->objectName() == parts.value(1)) return item;
                for (QQuickItem *child : item->childItems())
                    if (QQuickItem *found = visual(child)) return found;
                return nullptr;
            };
            if (object == nullptr) object = visual(window->contentItem());
            if (object == nullptr) { std::cerr << "no " << parts.value(1).toStdString() << '\n'; ++failures; continue; }
            const QString text = parts.mid(3).join(':');
            bool number = false;
            const double value = text.toDouble(&number);
            object->setProperty(parts.value(2).toUtf8().constData(),
                                text == QLatin1String("true") || text == QLatin1String("false")
                                        ? QVariant(text == QLatin1String("true"))
                                        : number ? QVariant(value) : QVariant(text));
        } else if (state.startsWith("panel:")) {
            // panel:ID shown (its tab chosen)
            QObject *layout = dockSpace ? dockSpace->property("layout").value<QObject *>() : nullptr;
            QString group;
            if (layout) {
                QMetaObject::invokeMethod(layout, "setOpen", Q_ARG(QString, state.mid(6)), Q_ARG(bool, true));
                QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, state.mid(6)));
                QMetaObject::invokeMethod(layout, "setCurrent", Q_ARG(QString, group), Q_ARG(QString, state.mid(6)));
            }
        } else if (state.startsWith("scroll:")) {
            // scroll:OBJECT:Y scrolls that scroll view's content to Y
            const QStringList parts = state.split(':');
            QObject *scroll = window->findChild<QObject *>(parts.value(1));
            QObject *flick = scroll ? scroll->property("contentItem").value<QObject *>() : nullptr;
            if (flick == nullptr) { std::cerr << "no scroll view " << parts.value(1).toStdString() << '\n'; ++failures; continue; }
            flick->setProperty("contentY", parts.value(2).toDouble());
        } else if (state.startsWith("compare:")) {
            // compare:REPLAY adds that replay's run as the comparison car
            viewer.loadComparison(state.mid(8));
            WaitUntil([&] { return !viewer.comparisonLoading(); }, 30000);
            std::cout << "compare: " << viewer.comparisonName().toStdString() << " ("
                      << viewer.statusText().toStdString() << ")\n";
        } else if (state.startsWith("geometry:")) {
            // geometry:OBJECT prints where that item is in the window (x y width height), to check nothing moves
            std::function<QQuickItem *(QQuickItem *)> visual = [&](QQuickItem *item) -> QQuickItem * {
                if (item->objectName() == state.mid(9)) return item;
                for (QQuickItem *child : item->childItems())
                    if (QQuickItem *found = visual(child)) return found;
                return nullptr;
            };
            QQuickItem *const item = visual(window->contentItem());
            if (item == nullptr) { std::cerr << "no " << state.mid(9).toStdString() << '\n'; ++failures; continue; }
            const QRectF place = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
            std::cout << "geometry " << state.mid(9).toStdString() << ' ' << place.x() << ' ' << place.y() << ' '
                      << place.width() << ' ' << place.height() << (item->isVisible() ? "" : " (hidden)") << '\n';
            continue;
        } else if (state.startsWith("wait:")) {
            Wait(state.mid(5).toInt());
            continue;
        } else if (state == "play" || state == "pause") {
            QMetaObject::invokeMethod(&viewer, state == "play" ? "play" : "pause");
            continue;
        } else if (state == "c03-water-restarts") {
            // Centre of a real 16-metre C03 water triangle. Controlled above/below poses enter
            // the normal auto-restart history and actual Simplified instanced draw.
            auto *view = window->findChild<QQuickItem *>(QStringLiteral("raceViewport"));
            auto *raster = window->findChild<QQuickItem *>(QStringLiteral("rasterMapView"));
            if (!view || !raster) { ++failures; continue; }
            window->setProperty("renderMode", "simplified");
            view->setProperty("freeCamera", true);
            view->setProperty("orbitYaw", 0.0);
            float cx=107.3137f, cz=251.3137f, pitch=-90.0f;
            const auto marker=qEnvironmentVariable("FT_WATER_QA_XZ").split(QLatin1Char(','));
            if(marker.size()==2) {cx=marker[0].toFloat();cz=marker[1].toFloat();}
            if(qEnvironmentVariableIsSet("FT_WATER_QA_PITCH"))
                pitch=std::clamp(qEnvironmentVariable("FT_WATER_QA_PITCH").toFloat(),-90.0f,-30.0f);
            view->setProperty("orbitPitch",pitch);
            const float eyeZ=cz+23.0f/std::tan(-pitch*0.01745329252f);
            view->setProperty("freeCameraPosition",QVariant::fromValue(QVector3D(cx,31,eyeZ)));
            QList<QObject *> water;
            if (!WaitUntil([&]{
                water.clear();
                for (auto *m : window->findChildren<QObject *>(QStringLiteral("flatMapModel")))
                    if (m->property("modelData").toMap().value(QStringLiteral("translucent")).toBool()) water << m;
                return !water.isEmpty();
            }, 20000)) { std::cerr << "No C03 translucent map model loaded\n"; ++failures;continue; }
            const auto render = [&](const QString &file, float y) {
                Wait(250);
                QVector3D p;
                if (!QMetaObject::invokeMethod(raster,"mapFrom3DScene",Q_RETURN_ARG(QVector3D,p),
                                              Q_ARG(QVector3D,QVector3D(cx,y,cz)))) return false;
                const auto centre = raster->mapToScene(QPointF(p.x(),p.y()));
                auto image = window->grabWindow();
                const auto dpr = image.devicePixelRatio();
                const QRect region(qRound(centre.x()*dpr)-64,qRound(centre.y()*dpr)-64,128,128);
                return image.rect().contains(region) && image.copy(region).save(directory+"/"+file+".png");
            };
            for (const auto y : {11.0f,5.3f,7.3f}) for (const bool latest : {true,false}) {
                const auto id = QString("%1-%2").arg(y>8 ? "above" : y<6 ? "below" : "crossing", latest ? "latest" : "earlier");
                for (auto *m : water) m->setProperty("visible",true);
                viewer.clearPreviewTrajectories();
                if(!render(id+"-on-empty",y)) ++failures;
                const auto add = [&](float offset,int r) {
                    std::vector<forevertas::SearchTimelineFrame> frames(2);
                    for (int j=0;j<2;++j) {
                        auto &f=frames[j];f.timeMs=j*10;f.positionX=cx+offset;f.positionY=y;f.positionZ=cz;f.rotationW=1;
                    }
                    viewer.addSearchImprovement(QString::fromLocal8Bit(argv[1]),QString::fromLocal8Bit(argv[2]),frames,
                                                QStringLiteral("optimized-cpu"),71,r+1,r);
                };
                if(latest) {add(30,0);add(0,1);} else {add(0,1);add(30,2);}
                viewer.setTimeMs(0);
                if(viewer.improvementCarCount()!=2 || !render(id+"-on-car",y)) ++failures;
                for (auto *m : water) m->setProperty("visible",false);
                if(!render(id+"-off-car",y)) ++failures;
                viewer.clearPreviewTrajectories();
                for (auto *m : water) m->setProperty("visible",false); // stateChanged reruns native visibility bindings
                if(!render(id+"-off-empty",y)) ++failures;
            }
            continue;
        } else if (state.startsWith("render:")) {
            window->setProperty("renderMode", state.mid(7));
        } else if (state == "scrub") {
            viewer.setTimeMs(1000);
        } else if (state == "ghosts:on" || state == "ghosts:off") {
            // Graphics: the other tabs on the map as ghost cars
            forevertas::app::AppPreferences::Instance().setTabGhosts(state == "ghosts:on");
        } else if (state == "rss") {
            // the process's memory now (Linux), after a moment to settle
            Wait(1500);
            QFile status(QStringLiteral("/proc/self/status"));
            if (status.open(QIODevice::ReadOnly)) {
                for (const QByteArray &line : status.readAll().split('\n')) {
                    if (line.startsWith("VmRSS")) std::cout << "rss: " << tabs.count() << " tabs, " << line.simplified().toStdString() << '\n';
                }
            }
            continue;
        } else if (state.startsWith("tab-open:")) {
            // a replay in a new tab, as a new TAS
            QVariantMap plan;
            QString reason;
            const auto ready = QObject::connect(&tabs, &forevertas::app::TabManager::openReady,
                                                [&](const QVariantMap &value) { plan = value; });
            const auto failed = QObject::connect(&tabs, &forevertas::app::TabManager::openFailed,
                                                 [&](const QString &, const QString &why) { reason = why; });
            tabs.prepareOpen(state.mid(9));
            WaitUntil([&] { return !plan.isEmpty() || !reason.isEmpty(); }, 30000);
            QObject::disconnect(ready);
            QObject::disconnect(failed);
            if (plan.isEmpty()) {
                std::cerr << "tab-open failed: " << reason.toStdString() << '\n';
                ++failures;
                continue;
            }
            // the window asks which TAS and which tab: a new TAS, a new tab
            QObject *dialog = window->findChild<QObject *>(QStringLiteral("openRunDialog"));
            if (dialog != nullptr && dialog->property("opened").toBool()) {
                Wait(400);
                const QString shot = directory + "/" + QString::number(i - 3) + "-open-dialog.png";
                window->grabWindow().save(shot);
                std::cout << shot.toStdString() << '\n';
                QMetaObject::invokeMethod(dialog, "accept");
            } else {
                tabs.openPrepared(plan, QStringLiteral("new"), true);
            }
            WaitUntil([&] { return tabs.current()->viewer()->loaded() && tabs.current()->viewer()->runCount() > 0; },
                      30000);
            std::cout << "tab-open: " << tabs.count() << " tabs, now " << tabs.current()->name().toStdString()
                      << '\n';
        } else if (state == "together-start") {
            together.start(QStringLiteral("Saturday TAS"), QString());
            if (!WaitUntil([&] { return together.mapReady(); }, 20000)) {
                std::cerr << "together-start: " << together.problem().toStdString() << '\n';
                ++failures;
                continue;
            }
            QObject *layout = dockSpace ? dockSpace->property("layout").value<QObject *>() : nullptr;
            if (layout) QMetaObject::invokeMethod(layout, "setOpen", Q_ARG(QString, QStringLiteral("liveTas")), Q_ARG(bool, true));
            std::cout << "together-start: " << together.session()->invite().toStdString() << std::endl;
        } else if (state.startsWith("together-guest:")) {
            // someone joins: their TASes (one searching, from this tab's run), a History row, where they are
            auto guest = std::make_unique<forevertas::app::remote::TogetherSession>();
            const QString name = state.mid(15);
            guest->setMember({QStringLiteral("capture-%1-member").arg(name), QStringLiteral("capture-%1-secret-0123456789").arg(name), name});
            forevertas::share::ShareSettings settings;
            settings.search = forevertas::OptionConfiguration{controller.searchAlgorithmId().toStdString(), {}};
            const QString code = QString::fromStdString(forevertas::share::EncodeSettingsCode(settings).text);
            forevertas::app::remote::TogetherTas line;
            line.id = name + QStringLiteral("-1");
            line.name = guests.empty() ? QStringLiteral("Nosebug line") : QStringLiteral("Wide entry");
            line.result = guests.empty() ? QStringLiteral("Speed 431.20 km/h") : QStringLiteral("Speed 428.05 km/h");
            // (their own line: this run's inputs up to a moment, then nothing)
            line.inputs = forevertas::app::CutInputScript(controller.baseInputScript(), guests.empty() ? 1500 : 2600);
            line.settingsCode = code;
            line.searching = true;
            line.attempts = guests.empty() ? 1840000 : 312000;
            line.attemptsPerSecond = guests.empty() ? 52000 : 18500;
            forevertas::app::remote::TogetherTas other;
            other.id = name + QStringLiteral("-2");
            other.name = QStringLiteral("Safe finish");
            other.inputs = controller.baseInputScript();
            other.settingsCode = code;
            other.attempts = 90000;
            guest->setTases({line, other});
            guest->addHistory({QStringLiteral("s1:4"), line.id, line.result, QStringLiteral("+0.84 km/h"),
                               QStringLiteral("Tab 1, restart 4"), QDateTime::currentMSecsSinceEpoch() - 125000, 3});
            guest->setPosition({line.id, guests.empty() ? 7420 : 12980, QJsonObject{{"preset", 2}}});
            guest->join(together.session()->invite());
            WaitUntil([&] { return guest->status() == forevertas::app::remote::TogetherSession::Status::Connected; }, 10000);
            guests.push_back(std::move(guest));
            WaitUntil([&] { return together.session()->tases()->rowCount() >= static_cast<int>(2 * guests.size()); }, 10000);
            std::cout << "together-guest: " << name.toStdString() << ", " << together.session()->people()->rowCount()
                      << " people\n";
        } else if (state.startsWith("together-hover:") || state.startsWith("together-lend:")) {
            const bool hover = state.startsWith("together-hover:");
            const QString name = state.mid(hover ? 15 : 14);
            QQuickItem *target = nullptr;
            std::function<void(QQuickItem *)> look = [&](QQuickItem *item) {
                const QString object = item->objectName();
                if (target == nullptr && item->isVisible() &&
                    object.startsWith(QStringLiteral("tas_") + name + QLatin1Char('_')))
                    target = item;
                for (QQuickItem *child : item->childItems()) look(child);
            };
            if (hover) look(window->contentItem());
            if (hover && target == nullptr) { std::cerr << "no " << state.toStdString() << '\n'; ++failures; continue; }
            if (hover) {
                const QPointF centre = target->mapToScene(QPointF(target->width() / 3, target->height() / 2));
                QMouseEvent move(QEvent::MouseMove, centre, centre, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &move);
            } else {
                auto *people = static_cast<forevertas::app::remote::TogetherListModel *>(together.session()->people());
                for (int row = 0; row < people->count(); ++row)
                    if (people->get(row).value("name") == name)
                        together.session()->lendTo(people->get(row).value("id").toString(), true);
            }
            Wait(800);
        } else if (state.startsWith("together-join-from:")) {
            // joins the invite another window writes to a file (both windows load at once): its map, once built
            QString invite;
            WaitUntil([&] {
                QFile file(state.mid(19));
                if (file.open(QIODevice::ReadOnly)) invite = QString::fromUtf8(file.readAll()).trimmed();
                return !invite.isEmpty();
            }, 40000);
            together.join(invite);
            if (!WaitUntil([&] { return together.mapReady(); }, 20000)) {
                std::cerr << "together-join-from: " << together.problem().toStdString() << '\n';
                ++failures;
                continue;
            }
            std::cout << "together-join-from: " << invite.toStdString() << std::endl;
        } else if (state.startsWith("together-away:")) {
            // someone's connection drops and stays down (their window gone without leaving): away for the others
            const QString name = state.mid(14);
            const auto found = std::find_if(guests.begin(), guests.end(), [&](const auto &guest) {
                return guest->yourName() == name;
            });
            if (found == guests.end()) { std::cerr << "no guest " << name.toStdString() << '\n'; ++failures; continue; }
            const QString id = (*found)->you();
            guests.erase(found);
            WaitUntil([&] {
                auto *people = static_cast<forevertas::app::remote::TogetherListModel *>(together.session()->people());
                return people->row(id).value(QStringLiteral("away")).toBool();
            }, 10000);
        } else if (state == "together-drop") {
            // this window's connection drops: shown at once (it connects again within a second)
            together.session()->dropConnection();
            Wait(250);
            const QString path = directory + "/" + QString::number(i - 3) + "-together-drop.png";
            if (!window->grabWindow().save(path)) ++failures;
            std::cout << path.toStdString() << '\n';
            continue;
        } else if (state.startsWith("together-follow:")) {
            auto *people = static_cast<forevertas::app::remote::TogetherListModel *>(together.session()->people());
            for (int row = 0; row < people->count(); ++row)
                if (people->get(row).value("name") == state.mid(16)) together.setFollowing(people->get(row).value("id").toString());
        } else if (state == "tab-duplicate") {
            tabs.duplicateTab(tabs.currentIndex());
            WaitUntil([&] { return tabs.current()->viewer()->loaded() && tabs.current()->viewer()->runCount() > 0; },
                      30000);
        } else if (state.startsWith("tab-rename:")) {
            tabs.renameTab(tabs.currentIndex(), state.mid(11));
        } else if (state.startsWith("tab-switch:")) {
            QElapsedTimer clock;
            clock.start();
            tabs.setCurrentIndex(state.mid(11).toInt());
            const qint64 switched = clock.nsecsElapsed();
            // the next frame drawn with the new tab
            QEventLoop frame;
            QObject::connect(window, &QQuickWindow::frameSwapped, &frame, &QEventLoop::quit);
            QTimer::singleShot(2000, &frame, &QEventLoop::quit);
            frame.exec();
            std::cout << "tab-switch: " << switched / 1e6 << " ms to switch, " << clock.nsecsElapsed() / 1e6
                      << " ms to the first frame (" << tabs.current()->name().toStdString() << ")\n";
        } else if (state == "history-data") {
            // TASes on this map, a second tab, and their searches' rows
            forevertas::app::Tas *const main = tabs.current()->tas();
            if (main == nullptr || !main->stored()) { std::cerr << "history-data: no TAS\n"; ++failures; continue; }
            main->setName(QStringLiteral("Wall line"));
            const QString base = main->baseScript();
            const QStringList lines = base.split('\n', Qt::SkipEmptyParts);
            // inputs a little off the base: cut after a share of the lines
            const auto variant = [&lines](double share) {
                return lines.mid(0, std::max<qsizetype>(1, static_cast<qsizetype>(lines.size() * share))).join('\n') + '\n';
            };
            const QString mainTab = tabs.current()->id();
            const QString late = tabs.branchTas(main->id(), 4000, QStringLiteral("Late brake"), true);
            WaitUntil([&] { return tabs.current()->viewer()->loaded(); }, 30000);
            tabs.renameTab(tabs.currentIndex(), QStringLiteral("Late brake, tree"));
            const QString lateTab = tabs.current()->id();
            const QString cut = tabs.newTasFromStart(main->id(), QStringLiteral("Corner cut"), false);
            tabs.openTas(late, false);
            using forevertas::tests::FixtureSession;
            const auto session = [&](const QString &tasId, const QString &tabId, const QString &tabName, qint64 ago) {
                FixtureSession values;
                values.mapKey = main->mapKey();
                values.mapName = main->mapName();
                values.tasId = tasId;
                values.tasName = tabs.findTas(tasId)->name();
                values.tabId = tabId;
                values.tabName = tabName;
                values.createdMsAgo = ago;
                values.packsDirectory = QString::fromLocal8Bit(argv[1]);
                values.replayPath = QString::fromLocal8Bit(argv[2]);
                return values;
            };
            FixtureSession a = session(main->id(), mainTab, QStringLiteral("Wall line"), 7200000);
            a.restarts = {{0, 141.204311, 140.982144, 1, 1840000, 120000, variant(0.9), 7000000},
                          {1, 140.982144, 140.982144, 1, 1790000, 120000, base, 6880000},
                          {2, 141.877065, 140.982144, 1, 1920000, 120000, variant(0.8), 6760000},
                          {3, 141.330902, 140.982144, 1, 1860000, 120000, variant(0.7), 6640000}};
            const QString keptSession = forevertas::tests::WriteSession(a);
            FixtureSession b = session(main->id(), mainTab, QStringLiteral("Wall line"), 3600000);
            b.searchName = QStringLiteral("Tree search");
            b.passes = {QStringLiteral("Input perturbation"), QStringLiteral("Steering smoothing")};
            b.approximate = true;
            b.backend = QStringLiteral("cuda");
            b.restarts = {{0, 142.310577, 141.877065, 2, 48200000, 300000, variant(0.85), 3300000},
                          {1, 141.877065, 141.877065, 2, 47900000, 300000, variant(0.8), 3000000}};
            forevertas::tests::WriteSession(b);
            FixtureSession c = session(late, lateTab, QStringLiteral("Late brake, tree"), 1800000);
            c.restarts = {{0, 139.004512, 138.512007, 1, 960000, 60000, variant(0.6), 1700000},
                          {1, 139.411870, 138.512007, 1, 990000, 60000, variant(0.65), 1600000},
                          {2, 138.512007, 138.512007, 1, 1010000, 60000, variant(0.5), 1500000}};
            forevertas::tests::WriteSession(c);
            FixtureSession d = session(cut, QStringLiteral("closed"), QStringLiteral("Corner cut"), 900000);
            d.target = QStringLiteral("finish");
            d.restarts = {{0, 24.53e9, 24.61e9, 1, 400000, 30000, variant(0.95), 800000},
                          {1, 24.58e9, 24.61e9, 1, 410000, 30000, variant(0.9), 700000}};
            forevertas::tests::WriteSession(d);
            // one row kept into Wall line
            tabs.setCurrentIndex(tabs.indexOf(mainTab));
            tabs.history()->reload();
            tabs.current()->controller()->selectHistoryRow(keptSession, 2);
            tabs.current()->controller()->keepInputs(tabs.current()->controller()->selectedInputsText(),
                                                     {{QStringLiteral("session"), keptSession},
                                                      {QStringLiteral("restart"), 2}});
            WaitUntil([&] { return tabs.current()->viewer()->loaded(); }, 30000);
            std::cout << "history-data: " << tabs.count() << " tabs, " << tabs.history()->searchCount() << " searches\n";
        } else if (state.startsWith("hover:") || state.startsWith("click:") || state.startsWith("key:")) {
            const QStringList parts = state.split(':');
            QQuickItem *target = nullptr;
            // OBJECT, or OBJECT=PANEL for a dock tab (dockTab=search)
            const QString name = parts.value(1).section('=', 0, 0), panel = parts.value(1).section('=', 1);
            std::function<void(QQuickItem *)> look = [&](QQuickItem *item) {
                if (target == nullptr && item->objectName() == name && item->isVisible() &&
                    (panel.isEmpty() || item->property("panelId").toString() == panel))
                    target = item;
                for (QQuickItem *child : item->childItems()) look(child);
            };
            look(window->contentItem());
            if (target == nullptr) { std::cerr << "no " << parts.value(1).toStdString() << '\n'; ++failures; continue; }
            const QPointF centre = target->mapToScene(QPointF(std::min(target->width() / 2, 60.0), target->height() / 2));
            if (parts.value(0) == "key") {
                target->forceActiveFocus();
                const int key = parts.value(2) == "down" ? Qt::Key_Down : parts.value(2) == "up" ? Qt::Key_Up : Qt::Key_End;
                QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &press);
                QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &release);
            } else {
                QMouseEvent move(QEvent::MouseMove, centre, centre, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(window, &move);
                if (parts.value(0) == "click") {
                    for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                        QMouseEvent event(type, centre, centre, window->mapToGlobal(centre), Qt::LeftButton,
                                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
                        QCoreApplication::sendEvent(window, &event);
                    }
                }
            }
            Wait(parts.value(0) == "hover" ? 1500 : 400);
        } else if (state == "input-check") {
            // the platform's event path (QTest through the window): shortcuts,
            // double clicks and drags as real keys and mice give them
            window->requestActivate();
            WaitUntil([&] { return QGuiApplication::focusWindow() == window; }, 3000);
            const auto report = [&](const char *what, bool ok, const QString &detail = {}) {
                std::cout << "input-check: " << what << ": " << (ok ? "ok" : "FAILED")
                          << (detail.isEmpty() ? "" : " (" + detail.toStdString() + ")") << '\n';
                if (!ok) ++failures;
            };
            const auto find = [&](const QString &name) {
                QQuickItem *found = nullptr;
                std::function<void(QQuickItem *)> look = [&](QQuickItem *item) {
                    if (found == nullptr && item->objectName() == name && item->isVisible()) found = item;
                    for (QQuickItem *child : item->childItems()) look(child);
                };
                look(window->contentItem());
                return found;
            };
            const auto centre = [](QQuickItem *item) {
                return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
            };
            const auto names = [&] {
                QStringList list;
                for (int index = 0; index < tabs.count(); ++index) list << tabs.tabAt(index)->name();
                return list.join(", ");
            };
            const int before = tabs.count();
            QTest::keyClick(window, Qt::Key_T, Qt::ControlModifier);
            Wait(400);
            report("Ctrl+T opens a tab", tabs.count() == before + 1, names());
            const int opened = tabs.currentIndex();
            QTest::keyClick(window, Qt::Key_Tab, Qt::ControlModifier);
            Wait(400);
            report("Ctrl+Tab shows the next tab", tabs.currentIndex() == (opened + 1) % tabs.count(),
                   QString::number(tabs.currentIndex()));
            QTest::keyClick(window, Qt::Key_Backtab, Qt::ControlModifier | Qt::ShiftModifier);
            Wait(400);
            report("Ctrl+Shift+Tab shows the previous tab", tabs.currentIndex() == opened,
                   QString::number(tabs.currentIndex()));
            QTest::keyClick(window, Qt::Key_W, Qt::ControlModifier);
            Wait(400);
            report("Ctrl+W closes the shown tab", tabs.count() == before, names());
            QTest::keyClick(window, Qt::Key_T, Qt::ControlModifier);
            Wait(600);
            if (QQuickItem *tab = find(QStringLiteral("tab_%1").arg(tabs.currentIndex()))) {
                QTest::mouseClick(window, Qt::MiddleButton, Qt::NoModifier, centre(tab));
                Wait(400);
            }
            report("middle click closes a tab", tabs.count() == before, names());
            // double click: rename
            if (QQuickItem *tab = find(QStringLiteral("tab_0"))) {
                QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, centre(tab));
                Wait(400);
                QQuickItem *field = find(QStringLiteral("tabRenameField"));
                report("double click opens the name field", field != nullptr);
                for (const char character : std::string("Renamed by keys")) QTest::keyClick(window, character);
                QTest::keyClick(window, Qt::Key_Return);
                Wait(400);
            }
            report("typing a name and Enter renames", tabs.tabAt(0)->name() == QStringLiteral("Renamed by keys"), names());
            // drag the first tab past the second
            if (tabs.count() >= 2) {
                const QString first = tabs.tabAt(0)->id();
                QQuickItem *from = find(QStringLiteral("tab_0"));
                QQuickItem *to = find(QStringLiteral("tab_1"));
                if (from != nullptr && to != nullptr) {
                    const QPoint start = centre(from);
                    const QPoint end = centre(to) + QPoint(static_cast<int>(to->width() / 4), 0);
                    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
                    for (int step = 1; step <= 12; ++step) {
                        QTest::mouseMove(window, start + (end - start) * step / 12);
                        Wait(20);
                    }
                    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, end);
                    Wait(400);
                }
                report("dragging a tab moves it", tabs.tabAt(1)->id() == first, names());
            }
            // Ctrl+V: a settings code opens its window; a damaged code says why
            QObject *dialog = window->findChild<QObject *>(QStringLiteral("shareCodeDialog"));
            QGuiApplication::clipboard()->setText(static_cast<forevertas::app::ShareCodes *>(tabs.shareCodes())->settingsCodeOfTab(tabs.currentIndex()));
            {
                QQuickItem *focus = window->activeFocusItem();
                std::cout << "input-check: focus before Ctrl+V: "
                          << (focus ? focus->metaObject()->className() : "none") << " "
                          << (focus ? focus->objectName().toStdString() : "") << ", clipboard "
                          << QGuiApplication::clipboard()->text().size() << " characters\n";
            }
            QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
            WaitUntil([&] { return dialog != nullptr && dialog->property("opened").toBool(); }, 2000);
            report("Ctrl+V reads a settings code", dialog != nullptr && dialog->property("opened").toBool());
            const QString shot = directory + "/" + QString::number(i - 3) + "-pasted-settings.png";
            window->grabWindow().save(shot);
            std::cout << shot.toStdString() << '\n';
            if (dialog != nullptr) QMetaObject::invokeMethod(dialog, "close");
            Wait(300);
            QString code = static_cast<forevertas::app::ShareCodes *>(tabs.shareCodes())->settingsCodeOfTab(tabs.currentIndex());
            code[code.size() / 2] = QLatin1Char('Q');
            QGuiApplication::clipboard()->setText(code);
            QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
            Wait(500);
            QObject *notice = window->findChild<QObject *>(QStringLiteral("shareCodeNotice"));
            report("Ctrl+V of a damaged code says why", notice != nullptr && notice->property("opened").toBool(),
                   notice != nullptr ? notice->property("text").toString() : QString());
        } else if (state.startsWith("tab-hover:")) {
            QQuickItem *tab = nullptr;
            std::function<void(QQuickItem *)> look = [&](QQuickItem *item) {
                if (item->objectName() == QStringLiteral("tab_") + state.mid(10)) tab = item;
                for (QQuickItem *child : item->childItems()) look(child);
            };
            look(window->contentItem());
            if (tab == nullptr) { std::cerr << "no tab " << state.mid(10).toStdString() << '\n'; ++failures; continue; }
            const QPointF centre = tab->mapToScene(QPointF(tab->width() / 2, tab->height() / 2));
            QMouseEvent move(QEvent::MouseMove, centre, centre, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(window, &move);
            Wait(1200);
        } else if (state.startsWith("paste:")) {
            // a file's text read as a pasted code: its dialog, once read (and checked)
            QFile file(state.mid(6));
            file.open(QIODevice::ReadOnly);
            auto *codes = qobject_cast<forevertas::app::ShareCodes *>(tabs.shareCodes());
            codes->readText(QString::fromUtf8(file.readAll()), QStringLiteral("clipboard"));
            WaitUntil([&] {
                return !codes->reading() &&
                        codes->pending().value(QStringLiteral("check")).toMap().value(QStringLiteral("state")) !=
                                QStringLiteral("checking");
            }, 30000);
        } else if (state.startsWith("tab-search:") || state.startsWith("tab-stop:")) {
            const bool start = state.startsWith("tab-search:");
            auto *session = tabs.tabAt(state.mid(start ? 11 : 9).toInt());
            if (session == nullptr) { ++failures; continue; }
            if (start) session->controller()->startSearch();
            else session->controller()->stopSearch();
            WaitUntil([&] { return session->controller()->running() == start; }, 20000);
            if (start) Wait(3000);
        } else {
            std::cerr << "unknown state " << state.toStdString() << '\n';
            ++failures;
            continue;
        }
        Wait(2000);
        const QString path = directory + "/" + QString::number(i - 3) + "-" + QString(state).replace('/', '_') + ".png";
        if (!window->grabWindow().save(path)) ++failures;
        std::cout << path.toStdString() << '\n';
    }
    return failures == 0 ? 0 : 1;
}
