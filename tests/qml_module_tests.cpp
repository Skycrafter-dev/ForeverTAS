// UI checks in the app's own QML module (loadFromModule, as the app loads it;
// the QML smoke tests load the source files):
// - a panel's hidden header comes back with a click on the panel's top edge,
//   even where the panel's content reaches that edge;
// - with the 3D view drawn (not offscreen: run under a display), a box's
//   arrow dragged moves the box;
// - the pose target's position and rotation, each copied on its own from the
//   camera or the car; from the camera, the pose faces where it looks;
// - Enter in every number field of the search settings, for every target.
//   With PACKS REPLAY, after a stopped search's improvements, where users'
//   windows hung: Qt 6.9's garbage collector, marking a value QML compiled to
//   C++ held, read one that was gone and allocated without end (hence the
//   module is bytecode only). It fails on that runaway (std::bad_alloc), a
//   crash, or an Enter slower than 500 ms.
#include "app/input_preview_binding.h"
#include "app/mcp_bridge.h"
#include "app/remote/remote_search.h"
#include "app/remote/remote_worker.h"
#include "app/app_preferences.h"
#include "app/search_controller.h"
#include "test_tabs.h"
#include "viewer/race_timeline_item.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/target_readout.h"
#include "viewer/render_module_library.h"

#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QJSValue>
#include <QUrl>
#include <QQmlComponent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QImage>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QQuaternion>
#include <QVector3D>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <QJsonArray>
#include <iostream>
#include <string>
#include <vector>

#ifndef FOREVERTAS_QML_IMPORT_DIR
#error "FOREVERTAS_QML_IMPORT_DIR must be defined"
#endif

namespace {

void Settle(int milliseconds = 30) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

// The number fields a user can type in now (ScrubNumberField).
QList<QQuickItem *> VisibleNumberFields(QObject *root) {
    QList<QQuickItem *> fields;
    for (QQuickItem *item : root->findChildren<QQuickItem *>()) {
        if (item->property("scrubbable").toBool() && item->isVisible() && item->isEnabled())
            fields.push_back(item);
    }
    return fields;
}

void Click(QQuickWindow *window, QPointF at) {
    for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, at, at, window->mapToGlobal(at), Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &event);
    }
}

void Drag(QQuickWindow *window, QPointF from, QPointF to) {
    QMouseEvent press(QEvent::MouseButtonPress, from, from, window->mapToGlobal(from), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &press);
    Settle(30);
    for (int step = 1; step <= 20; ++step) {
        const QPointF at = from + (to - from) * (step / 20.0);
        QMouseEvent move(QEvent::MouseMove, at, at, window->mapToGlobal(at), Qt::NoButton, Qt::LeftButton,
                         Qt::NoModifier);
        QCoreApplication::sendEvent(window, &move);
        Settle(10);
    }
    QMouseEvent release(QEvent::MouseButtonRelease, to, to, window->mapToGlobal(to), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &release);
    Settle(50);
}

// A box target's X arrow dragged in the race view moves the box (needs the
// 3D view drawn: not on the offscreen platform). Empty when it does.
std::string GizmoDragProblem(QQuickWindow *window, forevertas::app::SearchController &controller,
                             forevertas::viewer::RaceViewerController &viewer) {
    QObject *const boxes = controller.property("cuboidTargets").value<QObject *>();
    const QVector3D car = viewer.carPosition();
    std::cout << "car at " << car.x() << " " << car.y() << " " << car.z() << '\n';
    int index = -1;
    QMetaObject::invokeMethod(boxes, "addTarget", Q_RETURN_ARG(int, index), Q_ARG(double, car.x()),
                              Q_ARG(double, car.y()), Q_ARG(double, car.z()));
    QMetaObject::invokeMethod(boxes, "selectTarget", Q_ARG(int, index));
    for (const char *axis : {"x", "y", "z"})
        QMetaObject::invokeMethod(boxes, "setSizeComponent", Q_ARG(int, index),
                                  Q_ARG(QString, QString::fromLatin1(axis)), Q_ARG(QString, QStringLiteral("2")));
    controller.setEvaluationTargetId(QStringLiteral("volume-entry-time"));
    Settle(800);
    // targets drawn through blocks are in the overlay view, which the app picks in then
    const bool through = controller.property("drawTargetsThroughBlocks").toBool();
    QQuickItem *const view = window->findChild<QQuickItem *>(
            through ? QStringLiteral("throughBlocksOverlay") : QStringLiteral("rasterMapView"));
    QObject *const scene = window->findChild<QObject *>(
            through ? QStringLiteral("throughCuboidEditorScene") : QStringLiteral("rasterCuboidEditorScene"));
    QObject *arrow = nullptr;
    for (QObject *object : scene != nullptr ? scene->findChildren<QObject *>() : QList<QObject *>{})
        if (object->property("editorKind").toString() == QStringLiteral("move") &&
            object->property("editorAxis").toString() == QStringLiteral("x") &&
            object->property("targetIndex").toInt() == index)
            arrow = object;
    if (view == nullptr || arrow == nullptr)
        return "no race view or no X arrow on the new box";
    // a point of the arrow off its middle, away from the box (Qt's own pick,
    // without the camera's framing, took it for the resize handle)
    const qreal barLength = arrow->parent() != nullptr ? arrow->parent()->property("barLength").toReal() : 0;
    const QVector3D onArrow = arrow->property("scenePosition").value<QVector3D>() +
                              QVector3D(float(0.35 * barLength), 0, 0);
    QVector3D onScreen;
    QMetaObject::invokeMethod(view, "mapFrom3DScene", Q_RETURN_ARG(QVector3D, onScreen),
                              Q_ARG(QVector3D, onArrow));
    if (onScreen.z() < 0 || onScreen.x() < 0 || onScreen.y() < 0 || onScreen.x() > view->width() ||
        onScreen.y() > view->height())
        return "the X arrow is not in the race view";
    // where the camera's projection draws that point
    const QPointF at = view->mapToScene(QPointF(onScreen.x(), onScreen.y()));
    if (qEnvironmentVariableIsSet("FTAS_GIZMO_PROBE")) {
        // along the X arrow's row: drawn red or not, and what the pick finds
        const QImage picture = window->grabWindow();
        const qreal ratio = picture.width() / qreal(window->width());
        std::string drawnRow, pickedRow;
        for (int x = 300; x < 900; x += 4) {
            const QPointF scene(x, at.y());
            const QColor c = picture.pixelColor(int(scene.x() * ratio), int(scene.y() * ratio));
            drawnRow += c.red() > 170 && c.green() < 130 && c.blue() < 130 ? 'R' : '.';
            const QPointF local = view->mapFromScene(scene);
            QQmlExpression probe(qmlContext(view), view, QStringLiteral(
                    "(function(){ const h = viewport.editorPick(%3, %1, %2);"
                    " return h ? String(h.editorKind) + ':' + String(h.editorAxis) : '' })()")
                    .arg(local.x()).arg(local.y()).arg(view->objectName()));
            const QString hit = probe.evaluate().toString();
            pickedRow += hit == QStringLiteral("move:x") ? 'M' : hit == QStringLiteral("resize:x") ? 'S'
                       : hit.isEmpty() ? '.' : 'o';
        }
        std::cout << "x 300..900 step 4 at y " << at.y() << "\n  drawn  " << drawnRow << "\n  picked " << pickedRow
                  << '\n';
    }
    const QVariantMap before = boxes->property("selectedTarget").toMap();
    Drag(window, at, at + QPointF(80, 0));
    const QVariantMap after = boxes->property("selectedTarget").toMap();
    std::cout << "box center x " << before.value(QStringLiteral("centerX")).toDouble() << " -> "
              << after.value(QStringLiteral("centerX")).toDouble() << " (arrow at " << at.x() << ", "
              << at.y() << ")\n";
    if (before.value(QStringLiteral("centerX")) == after.value(QStringLiteral("centerX")))
        return "dragging the box's X arrow did not move the box";
    return {};
}

std::string PoseCopyProblem(QQuickWindow *window, forevertas::app::SearchController &controller,
                            forevertas::viewer::RaceViewerController &viewer) {
    QObject *const poses = controller.property("poseTargets").value<QObject *>();
    QQuickItem *const viewport = window->findChild<QQuickItem *>(QStringLiteral("raceViewport"));
    // the button a user sees (the settings may exist more than once)
    const auto button = [&](const char *name) {
        QQuickItem *found = nullptr;
        for (QQuickItem *item : window->findChildren<QQuickItem *>(QString::fromLatin1(name)))
            if (found == nullptr || (item->isVisible() && !found->isVisible()))
                found = item;
        return found != nullptr && found->property("enabled").toBool() &&
               QMetaObject::invokeMethod(found, "clicked");
    };
    const auto pose = [&]() { return poses->property("selectedTarget").toMap(); };
    const auto position = [&]() { return pose().value(QStringLiteral("position")).value<QVector3D>(); };
    const auto rotation = [&]() { return pose().value(QStringLiteral("rotation")).value<QQuaternion>(); };
    const auto same = [](const QQuaternion &a, const QQuaternion &b) {
        return std::abs(QQuaternion::dotProduct(a.normalized(), b.normalized())) > 0.99999F;
    };
    if (viewport == nullptr)
        return "no race viewport";
    const QQuaternion before = rotation();
    // the camera as the click finds it (a drawn view's camera may still be settling)
    if (!button("poseTargetPositionFromCameraButton"))
        return "no Position from Camera button";
    const QVector3D camera = viewport->property("sceneCameraPosition").value<QVector3D>();
    Settle(20);
    if (position() != camera || !same(rotation(), before))
        return "Position from Camera did not take the camera's position alone: pose at (" +
               std::to_string(position().x()) + ", " + std::to_string(position().y()) + ", " +
               std::to_string(position().z()) + "), camera at (" + std::to_string(camera.x()) + ", " +
               std::to_string(camera.y()) + ", " + std::to_string(camera.z()) + "), rotation kept " +
               std::to_string(same(rotation(), before));
    if (!button("poseTargetRotationFromCameraButton"))
        return "no Rotation from Camera button";
    const QQuaternion cameraRotation = viewport->property("sceneCameraRotation").value<QQuaternion>();
    Settle(20);
    const QQuaternion fromCamera = rotation();
    const float ahead = (fromCamera.rotatedVector(QVector3D(0, 0, 1)) -
                         cameraRotation.rotatedVector(QVector3D(0, 0, -1))).length();
    const float right = (fromCamera.rotatedVector(QVector3D(-1, 0, 0)) -
                         cameraRotation.rotatedVector(QVector3D(1, 0, 0))).length();
    if (position() != camera || ahead > 1e-3F || right > 1e-3F)
        return "Rotation from Camera: the pose does not face where the camera looks (ahead off by " +
               std::to_string(ahead) + ", right by " + std::to_string(right) + ")";
    if (!button("poseTargetPositionFromCarButton"))
        return "no Position from Car button";
    Settle(20);
    if (position() != viewer.carPosition() || !same(rotation(), fromCamera))
        return "Position from Car did not take the car's position alone";
    if (!button("poseTargetRotationFromCarButton"))
        return "no Rotation from Car button";
    Settle(20);
    if (position() != viewer.carPosition() || !same(rotation(), viewer.carRotation()))
        return "Rotation from Car did not take the car's rotation alone";
    // "Car also sets the time window": a Car button then sets the window's
    // start and end to the car's time; off, the window stays.
    const auto window_ = [&]() {
        const QVariantMap settings = controller.evaluationTargetSettings();
        return std::to_string(settings.value(QStringLiteral("minTimeMs")).toLongLong()) + ".." +
               std::to_string(settings.value(QStringLiteral("maxTimeMs")).toLongLong());
    };
    QQuickItem *carTime = nullptr;
    for (QQuickItem *item : window->findChildren<QQuickItem *>(QStringLiteral("poseTargetCarSetsTimeCheckBox")))
        if (carTime == nullptr || item->isVisible()) carTime = item;
    if (carTime == nullptr)
        return "no \"Car also sets the time window\" box";
    const std::string windowBefore = window_();
    if (!button("poseTargetPositionFromCarButton") || window_() != windowBefore)
        return "a Car button changed the time window with the box off";
    carTime->setProperty("checked", true);
    QMetaObject::invokeMethod(carTime, "toggled");
    viewer.setProperty("timeMs", 2340);
    Settle(50);
    const std::string now = std::to_string(viewer.currentTick() * viewer.tickDurationMs());
    if (!button("poseTargetRotationFromCarButton") || window_() != now + ".." + now)
        return "Rotation from Car with the box on set the window to " + window_() + ", not the car's time " + now;
    if (forevertas::app::AppPreferences::Instance().uiSetting(QStringLiteral("poseCarSetsTime"), false).toString() != QStringLiteral("true"))
        return "the \"Car also sets the time window\" box was not saved";
    carTime->setProperty("checked", false);
    QMetaObject::invokeMethod(carTime, "toggled");
    return {};
}

void PressEnter(QQuickWindow *window) {
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
    QCoreApplication::sendEvent(window, &press);
    QCoreApplication::sendEvent(window, &release);
}

}  // namespace

int main(int argc, char **argv) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("QmlModuleTests"));
    QStandardPaths::setTestModeEnabled(true);

    // the window's tabs: one, whose search and viewer the test drives
    forevertas::tests::TestTabs testTabs;
    forevertas::app::SearchController &controller = testTabs.controller();
    forevertas::viewer::RaceViewerController &viewer = testTabs.viewer();
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    // FOREVERTAS_RENDER_MODULE set: the In-game render module, drawing as the app has it
    const bool inGame = qEnvironmentVariableIsSet("FOREVERTAS_RENDER_MODULE");
    if (inGame) {
        if (!forevertas::viewer::LoadedRenderModule().loaded) {
            std::cerr << "the render module did not load\n";
            return 1;
        }
        QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
    }
    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, [](const QList<QQmlError> &warnings) {
        for (const QQmlError &warning : warnings)
            std::cerr << warning.toString().toStdString() << '\n';
    });
    engine.addImportPath(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR));
    forevertas::app::McpBridge mcp(testTabs.tabs(), &engine, false);
    forevertas::app::remote::RemoteSearch remote;
    controller.setRemoteSearch(&remote);
    engine.setInitialProperties({
            {QStringLiteral("mcp"), QVariant::fromValue(static_cast<QObject *>(&mcp))},
            {QStringLiteral("remote"), QVariant::fromValue(static_cast<QObject *>(&remote))},
            {QStringLiteral("tabs"), QVariant::fromValue(testTabs.object())}});
    engine.loadFromModule(QStringLiteral("ForeverTAS"), QStringLiteral("Main"));
    auto *const window = qobject_cast<QQuickWindow *>(
            engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().front());
    if (window == nullptr) {
        std::cerr << "the ForeverTAS module's Main did not load\n";
        return 1;
    }
    // The offscreen plugin has no window manager to maximize the window.
    // On a fresh profile it can report 1x1; layout assertions on that window
    // neither exercise the production geometry nor say anything about a
    // user's compact desktop. Give the fixture a real, reproducible viewport.
    if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
        window->setVisibility(QWindow::Windowed);
        window->resize(1280, 720);
    }
    window->show();
    Settle(500);
    // A long run's base script (users froze for seconds at the start and at
    // every resize: a TextArea lays out every line) shows at once, and edits
    // as in a TextArea: a selection over lines, the clipboard, typing over
    // it, undo, select all, Enter; edits come back on commit.
    {
        QStringList lines;
        for (int tick = 0; tick < 300000; ++tick)
            lines.push_back(QStringLiteral("%1.%2 steer %3").arg(tick / 100).arg(tick % 100, 2, 10, QLatin1Char('0'))
                                    .arg(tick % 65536));
        const QString script = lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
        QElapsedTimer shown;
        shown.start();
        controller.setProperty("baseInputScript", script);
        Settle(50);
        const qint64 showMs = shown.elapsed();
        QQuickItem *const editor = window->findChild<QQuickItem *>(QStringLiteral("baseInputScriptTextArea"));
        if (editor == nullptr) return std::cerr << "no base script editor\n", 1;
        if (editor->property("text").toString() != script || editor->property("lineCount").toInt() != 300001)
            return std::cerr << "the base script editor does not hold the 300000-line script\n", 1;
        QElapsedTimer resized;
        resized.start();
        window->resize(window->width() - 60, window->height());
        Settle(30);
        const qint64 resizeMs = resized.elapsed();
        if (showMs > 1500 || resizeMs > 300) {
            std::cerr << "a base script of 300000 lines took " << showMs << " ms to show, " << resizeMs
                      << " ms to resize\n";
            return 1;
        }
        const auto key = [editor](int code, Qt::KeyboardModifiers modifiers = Qt::NoModifier,
                                  const QString &text = {}) {
            QKeyEvent press(QEvent::KeyPress, code, modifiers, text);
            QCoreApplication::sendEvent(editor, &press);
        };
        const auto selected = [editor] { return editor->property("selectedText").toString(); };
        window->requestActivate();
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        Settle(30);
        if (!editor->hasActiveFocus()) return std::cerr << "the base script editor took no focus\n", 1;
        key(Qt::Key_Home, Qt::ControlModifier);
        key(Qt::Key_Down);
        key(Qt::Key_Down);
        for (int down = 0; down < 3; ++down) key(Qt::Key_Down, Qt::ShiftModifier);
        const QString threeLines = lines.mid(2, 3).join(QLatin1Char('\n')) + QLatin1Char('\n');
        if (selected() != threeLines) return std::cerr << "Shift+Down did not select over lines\n", 1;
        key(Qt::Key_C, Qt::ControlModifier);
        if (QGuiApplication::clipboard()->text() != threeLines)
            return std::cerr << "Ctrl+C did not copy the lines selected\n", 1;
        key(Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
        const QStringList typed = editor->property("text").toString().split(QLatin1Char('\n'));
        if (typed.size() != 300001 - 3 || typed.at(2) != QStringLiteral("x") + lines.at(5))
            return std::cerr << "typing did not replace the lines selected\n", 1;
        key(Qt::Key_Z, Qt::ControlModifier);
        if (editor->property("text").toString() != script) return std::cerr << "Ctrl+Z did not undo the typing\n", 1;
        key(Qt::Key_A, Qt::ControlModifier);
        if (selected() != script) return std::cerr << "Ctrl+A did not select all of it\n", 1;
        key(Qt::Key_Home, Qt::ControlModifier);
        key(Qt::Key_End);
        key(Qt::Key_9, Qt::NoModifier, QStringLiteral("9"));
        key(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
        for (const QChar character : QStringLiteral("0.005 press up"))
            key(0, Qt::NoModifier, QString(character));
        key(Qt::Key_Down);
        key(Qt::Key_Home);
        key(Qt::Key_Backspace, Qt::NoModifier, QStringLiteral("\b"));
        // the focus elsewhere commits the edits
        editor->setFocus(false);
        Settle(30);
        const QStringList saved = controller.property("baseInputScript").toString().split(QLatin1Char('\n'));
        if (saved.size() != 300001 || saved.at(0) != lines.at(0) + QStringLiteral("9") ||
            saved.at(1) != QStringLiteral("0.005 press up") + lines.at(1) || saved.at(2) != lines.at(2)) {
            std::cerr << "the edits did not come back: " << saved.mid(0, 3).join(QStringLiteral(" | ")).toStdString()
                      << '\n';
            return 1;
        }
        controller.setProperty("baseInputScript", QStringLiteral("0.00 press up\n"));
        Settle(30);
        if (editor->property("text").toString() != QStringLiteral("0.00 press up\n"))
            return std::cerr << "a short base script is not in the editor\n", 1;
        window->resize(window->width() + 60, window->height());
        std::cout << "a base script of 300000 lines shows in " << showMs << " ms, resizes in " << resizeMs
                  << " ms, and edits as a TextArea does\n";
    }
    // With PACKS REPLAY: the replay loaded, as a user has it (the target
    // overlays then judge its run on every change).
    if (argc == 3) {
        forevertas::app::AppPreferences::Instance().setPacksDirectory(QString::fromLocal8Bit(argv[1]));
        controller.setReplayPath(QString::fromLocal8Bit(argv[2]));
        viewer.loadMap(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
        QElapsedTimer loading;
        loading.start();
        while (!(viewer.loaded() && viewer.runCount() > 0) && loading.elapsed() < 30000)
            Settle(50);
        if (!viewer.loaded()) {
            std::cerr << "the replay did not load\n";
            return 1;
        }
        // what a stopped search leaves (users froze there): its improvements,
        // each restart's latest shown, and the best run
        const QString packs = QString::fromLocal8Bit(argv[1]), replay = QString::fromLocal8Bit(argv[2]);
        const auto frames = [](float offset) {
            std::vector<forevertas::SearchTimelineFrame> result(1000);
            for (std::size_t index = 0; index < result.size(); ++index) {
                result[index].timeMs = static_cast<std::int64_t>(index) * 10;
                result[index].positionX = 500.0f + 0.3f * static_cast<float>(index);
                result[index].positionY = 10.0f;
                result[index].positionZ = 500.0f + offset;
                result[index].linearSpeedX = 30.0f;
                result[index].checkpointsTotal = 1u;
            }
            return result;
        };
        for (std::uint64_t number = 1; number <= 40; ++number)
            viewer.addSearchImprovement(packs, replay, frames(0.05f * static_cast<float>(number)),
                                        QStringLiteral("optimized-cpu"), 7u, number, number / 6u);
        // the best run turned: yaw 30, pitch 10, roll -20 degrees (the
        // conditions' convention, Qt's Euler angles)
        std::vector<forevertas::SearchTimelineFrame> best = frames(3.0f);
        const QQuaternion turned = QQuaternion::fromEulerAngles(10.0f, 30.0f, -20.0f);
        for (forevertas::SearchTimelineFrame &frame : best) {
            frame.rotationX = turned.x();
            frame.rotationY = turned.y();
            frame.rotationZ = turned.z();
            frame.rotationW = turned.scalar();
        }
        viewer.addSearchRun(packs, replay, best);
        Settle(500);
        // the car's rotation in scripted telemetry, in degrees
        viewer.setSelectedRunId(QStringLiteral("best"));
        viewer.setTimeMs(1000);
        const QString angles = viewer.renderTelemetry(
                QStringLiteral("{deg(car.yaw):1} {deg(car.pitch):1} {deg(car.roll):1}"), QVector3D());
        if (angles != QStringLiteral("30.0 10.0 -20.0")) {
            std::cerr << "telemetry car.yaw/pitch/roll read " << angles.toStdString()
                      << ", not 30.0 10.0 -20.0\n";
            return 1;
        }
        std::cout << "telemetry reads the car's yaw, pitch and roll\n";
        // A run of 300000 frames selected (users froze for minutes: the
        // target overlay looked along every frame in JavaScript at each mouse
        // move): switching to it and hovering stay quick.
        std::vector<forevertas::SearchTimelineFrame> longRun(300000);
        for (std::size_t index = 0; index < longRun.size(); ++index) {
            longRun[index].timeMs = static_cast<std::int64_t>(index) * 10;
            longRun[index].positionX = 500.0f + 0.001f * static_cast<float>(index);
            longRun[index].positionY = 10.0f;
            longRun[index].positionZ = 500.0f + 0.0005f * static_cast<float>(index);
            longRun[index].linearSpeedX = 30.0f;
            longRun[index].checkpointsTotal = 1u;
        }
        viewer.addSearchRun(packs, replay, longRun);
        QElapsedTimer switched;
        switched.start();
        viewer.setSelectedRunId(QStringLiteral("best"));
        for (int pass = 0; pass < 5; ++pass) QCoreApplication::processEvents();
        const qint64 switchMs = switched.elapsed();
        QObject *const overlay = window->findChild<QObject *>(QStringLiteral("evaluationRaceOverlay"));
        if (overlay == nullptr) return std::cerr << "no evaluation overlay\n", 1;
        Settle(300);
        QQmlExpression hover(qmlContext(overlay), overlay, QStringLiteral(
                "(function() { const started = Date.now();"
                " for (let i = 0; i < 20; ++i) dragHit(Qt.point(100 + 10 * i, 120));"
                " return Date.now() - started })()"));
        const int hoverMs = hover.evaluate().toInt();
        if (hover.hasError() || switchMs > 1500 || hoverMs > 400) {
            std::cerr << "a run of 300000 frames: selected in " << switchMs << " ms, 20 hovers in " << hoverMs
                      << " ms " << hover.error().toString().toStdString() << '\n';
            return 1;
        }
        std::cout << "a run of 300000 frames: selected in " << switchMs << " ms, 20 hovers in " << hoverMs << " ms\n";
    }

    if (inGame) {
        window->setProperty("renderMode", QStringLiteral("module"));
        Settle(3000);
    }
    // FTAS_RENDER_MODE / FTAS_THROUGH_BLOCKS: the gizmo check in that view
    if (qEnvironmentVariableIsSet("FTAS_RENDER_MODE"))
        window->setProperty("renderMode", qEnvironmentVariable("FTAS_RENDER_MODE"));
    if (qEnvironmentVariableIsSet("FTAS_THROUGH_BLOCKS"))
        controller.setProperty("drawTargetsThroughBlocks", true);
    Settle(500);
    // the 3D view drawn (not offscreen): the gizmo check, and not the Enter
    // rounds (too slow on a software renderer)
    const bool drawn = QGuiApplication::platformName() != QStringLiteral("offscreen");
    if (argc == 3 && drawn) {
        const std::string problem = GizmoDragProblem(window, controller, viewer);
        if (!problem.empty()) {
            std::cerr << problem << '\n';
            return 1;
        }
        std::cout << "a box's arrow drags the box\n";

    }
    QQuickItem *const space = window->findChild<QQuickItem *>(QStringLiteral("dockSpace"));
    QObject *const layout = space != nullptr ? space->property("layout").value<QObject *>() : nullptr;
    if (layout == nullptr) {
        std::cerr << "no dock layout\n";
        return 1;
    }
    const auto show = [&](const QString &panel) {
        QMetaObject::invokeMethod(layout, "setOpen", Q_ARG(QString, panel), Q_ARG(bool, true));
        QString group;
        QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, panel));
        QMetaObject::invokeMethod(layout, "setCurrent", Q_ARG(QString, group), Q_ARG(QString, panel));
        Settle();
    };
    // The scripted telemetry's edit button lies inside its panel and has an
    // icon (users saw no way to edit it).
    if (argc == 3) {
        // A small screen deliberately starts with Scripted telemetry closed.
        // Open/select its real dock before measuring the button, rather than
        // measuring the zero-width placeholder behind a closed panel.
        show(QStringLiteral("telemetry"));
        viewer.setProperty("telemetryScript", QStringLiteral(
                "Camera pos: X {camera.x} Y {camera.y} Z {camera.z} and a long tail of text to fill the line"));
        Settle(200);
        QQuickItem *const panel = window->findChild<QQuickItem *>(QStringLiteral("scriptedTelemetry"));
        QQuickItem *const edit = window->findChild<QQuickItem *>(QStringLiteral("editTelemetryButton"));
        if (panel == nullptr || edit == nullptr)
            return std::cerr << "no scripted telemetry panel or edit button\n", 1;
        const QRectF inPanel = edit->mapRectToItem(panel, QRectF(0, 0, edit->width(), edit->height()));
        if (!panel->isVisible() || !edit->isVisible() || panel->width() <= 0 ||
            panel->height() <= 0 || inPanel.isEmpty() || inPanel.right() > panel->width() + 0.5 ||
            inPanel.left() < -0.5 || inPanel.top() < -0.5 || inPanel.bottom() > panel->height() + 0.5) {
            std::cerr << "telemetry panel " << panel->width() << 'x' << panel->height()
                      << " (visible " << panel->isVisible() << "), button " << inPanel.x() << ','
                      << inPanel.y() << ' ' << inPanel.width() << 'x' << inPanel.height()
                      << " (visible " << edit->isVisible() << "), window " << window->width()
                      << 'x' << window->height() << '\n';
            return 1;
        }
        // drawn with an icon, not a character a font may lack
        // (a ThemedButton's own text label drew an icon set on it as nothing)
        QQmlExpression icon(qmlContext(edit), edit, QStringLiteral("icon.source.toString()"));
        const QObject *const content = edit->property("contentItem").value<QObject *>();
        if (icon.evaluate().toString().isEmpty() || content == nullptr ||
            !QByteArray(content->metaObject()->className()).contains("IconLabel"))
            return std::cerr << "the telemetry edit button draws no icon\n", 1;
        // FTAS_PICTURE: the window, to look at (needs the 3D view drawn),
        // and Edit > Preferences > MCP beside it (-mcp)
        if (qEnvironmentVariableIsSet("FTAS_PICTURE")) {
            window->grabWindow().save(qEnvironmentVariable("FTAS_PICTURE"));
            QObject *const preferences = window->findChild<QObject *>(QStringLiteral("preferencesDialog"));
            if (preferences != nullptr) {
                preferences->setProperty("section", 2);
                QMetaObject::invokeMethod(preferences, "open");
                Settle(400);
                window->grabWindow().save(qEnvironmentVariable("FTAS_PICTURE").replace(
                        QStringLiteral(".png"), QStringLiteral("-mcp.png")));
                // and Remote, a room opened on the relay (-remote)
                preferences->setProperty("section", 3);
                remote.setOpen(true);
                QElapsedTimer opening;
                opening.start();
                while (remote.code().isEmpty() && opening.elapsed() < 10000) Settle(50);
                // a machine joins the room (a GPU and four CPU threads)
                QThread machineThread;
                auto *machine = new forevertas::app::remote::RemoteWorker(
                        QString(), [](const forevertas::SearchRequest &, const forevertas::SearchRunControl *)
                                -> forevertas::SearchResult { throw std::runtime_error("a picture's machine searches nothing"); },
                        QJsonObject{{"gpus", QJsonArray{QJsonObject{{"backend", "cuda"}, {"name", "Tesla T4"}}}},
                                    {"cpu", QJsonObject{{"name", "Intel Xeon"}, {"threads", 4}}},
                                    {"machine", "colab"}});
                machine->moveToThread(&machineThread);
                QObject::connect(&machineThread, &QThread::finished, machine, &QObject::deleteLater);
                machineThread.start();
                const QString code = remote.code();
                QMetaObject::invokeMethod(machine, [machine, code] {
                    machine->connectTo(forevertas::app::remote::WorkerUrl(code));
                }, Qt::QueuedConnection);
                opening.restart();
                while (remote.roomMachines().isEmpty() && opening.elapsed() < 10000) Settle(50);
                if (QObject *const scroll = window->findChild<QObject *>(QStringLiteral("remoteScroll"))) {
                    if (QObject *const flick = scroll->property("contentItem").value<QObject *>())
                        flick->setProperty("contentY", 420.0);
                }
                Settle(300);
                window->grabWindow().save(qEnvironmentVariable("FTAS_PICTURE").replace(
                        QStringLiteral(".png"), QStringLiteral("-room.png")));
                machineThread.quit();
                machineThread.wait();
                Settle(300);
                window->grabWindow().save(qEnvironmentVariable("FTAS_PICTURE").replace(
                        QStringLiteral(".png"), QStringLiteral("-remote.png")));
                remote.setOpen(false);
                // and its groups (-groups): one made here, the public pool, scrolled to
                remote.createGroup(QStringLiteral("Route 43"));
                remote.joinGroup(QStringLiteral("public"));
                opening.restart();
                while (remote.groups().size() < 2 && opening.elapsed() < 15000) Settle(50);
                remote.setSearching(remote.groups().front().toMap().value("id").toString(), true);
                remote.refreshGroups();
                Settle(2000);
                // (the tab from top to bottom: -groups-1.png, -2, -3, ...)
                if (QObject *const scroll = window->findChild<QObject *>(QStringLiteral("remoteScroll"))) {
                    if (QObject *const flick = scroll->property("contentItem").value<QObject *>()) {
                        const double height = flick->property("height").toDouble();
                        const double content = flick->property("contentHeight").toDouble();
                        int page = 1;
                        for (double y = 0.0;; y += height * 0.85, ++page) {
                            flick->setProperty("contentY", std::min(y, std::max(0.0, content - height)));
                            Settle(300);
                            window->grabWindow().save(qEnvironmentVariable("FTAS_PICTURE").replace(
                                    QStringLiteral(".png"), QStringLiteral("-groups-%1.png").arg(page)));
                            if (y + height >= content) break;
                        }
                    }
                }
                for (const QVariant &group : remote.groups()) remote.leaveGroup(group.toMap().value("id").toString());
                QMetaObject::invokeMethod(preferences, "close");
                Settle(200);
            }
        }
        std::cout << "the telemetry edit button lies inside its panel\n";
    }
    // The pose target's position and rotation, each from the camera or the
    // car on its own; from the camera, the pose faces where it looks.
    if (argc == 3) {
        controller.setEvaluationTargetId(QStringLiteral("pose-target"));
        viewer.setProperty("selectedRunId", QStringLiteral("preview"));
        viewer.setProperty("timeMs", 3000);
        Settle(300);
        const std::string problem = PoseCopyProblem(window, controller, viewer);
        if (!problem.empty()) {
            std::cerr << problem << '\n';
            return 1;
        }
        std::cout << "pose position and rotation copy on their own; from the camera it faces its way;"
                     " the Car buttons set the time when asked\n";
    }
    // the settings live in these panels, a tab each: one shown at a time
    // The target panel's header hidden, then a click in the middle of its top edge.
    show(QStringLiteral("target"));
    QVariant shown;
    QMetaObject::invokeMethod(space, "setHeaderShown", Q_ARG(QVariant, QStringLiteral("target")),
                              Q_ARG(QVariant, false));
    QQuickItem *panel = nullptr;
    for (QQuickItem *item : space->findChildren<QQuickItem *>())
        if (item->property("panelId").toString() == QStringLiteral("target") &&
            item->property("isDockPanel").toBool())
            panel = item;
    QQuickItem *const frame = panel != nullptr ? panel->property("frame").value<QQuickItem *>() : nullptr;
    // the header slides away (slowly where drawing is slow)
    QElapsedTimer sliding;
    sliding.start();
    while (frame != nullptr && std::abs(panel->y() - frame->y()) > 1 && sliding.elapsed() < 4000)
        Settle(50);
    if (frame == nullptr || std::abs(panel->y() - frame->y()) > 1) {
        std::cerr << "the target panel's header did not hide\n";
        return 1;
    }
    Click(window, frame->mapToScene(QPointF(frame->width() / 2, 2)));
    Settle(400);
    QMetaObject::invokeMethod(space, "headerShown", Q_RETURN_ARG(QVariant, shown),
                              Q_ARG(QVariant, QStringLiteral("target")));
    if (!shown.toBool()) {
        std::cerr << "a click on the panel's top edge did not bring its header back\n";
        return 1;
    }
    std::cout << "a hidden header comes back with a click on the panel's top edge\n";

    const int rounds = drawn ? 0 : qEnvironmentVariableIntValue("FTAS_ENTER_ROUNDS") > 0
            ? qEnvironmentVariableIntValue("FTAS_ENTER_ROUNDS") : 1;
    int pressed = 0;
    // the slowest Enter, and where: a press that hangs the window is a bug too
    qint64 slowest = 0;
    std::string slowestField;
    for (int round = 0; round < rounds; ++round) {
        for (const QVariant &option : controller.evaluationTargetOptions()) {
            const QString target = option.toMap().value(QStringLiteral("id")).toString();
            controller.setEvaluationTargetId(target);
            int count = 0;
            for (const QString &panel : {QStringLiteral("target"), QStringLiteral("base"),
                                         QStringLiteral("passes"), QStringLiteral("search")}) {
                show(panel);
                const qsizetype fields = VisibleNumberFields(window).size();
                for (qsizetype index = 0; index < fields; ++index) {
                    // the field list changes as values do: take it again each time
                    const QList<QQuickItem *> now = VisibleNumberFields(window);
                    if (index >= now.size())
                        break;
                    QQuickItem *const field = now[index];
                    const QString original = field->property("text").toString();
                    // a different value (the setter runs), then the original back
                    for (const QString &text : {QStringLiteral("1"), original}) {
                        field->forceActiveFocus();
                        field->setProperty("text", text);
                        QElapsedTimer press;
                        press.start();
                        PressEnter(window);
                        QCoreApplication::processEvents();
                        if (press.elapsed() > slowest) {
                            slowest = press.elapsed();
                            slowestField = (target + QLatin1Char(' ') + panel + QLatin1Char(' ') +
                                            field->objectName()).toStdString();
                        }
                        Settle(2);
                        ++pressed;
                    }
                    ++count;
                }
            }
            if (round == 0)
                std::cout << target.toStdString() << ": Enter in " << count << " fields\n";
        }
    }
    if (pressed == 0 && !drawn) {
        std::cerr << "no number field was found to press Enter in\n";
        return 1;
    }
    std::cout << "Enter pressed " << pressed << " times without a crash; slowest " << slowest
              << " ms (" << slowestField << ")\n";
    const qint64 limit = 500;
    if (slowest > limit) {
        std::cerr << "an Enter took longer than " << limit << " ms\n";
        return 1;
    }

    // "Go to": a typed place is gone to, a wrong one says why, and the key's
    // box opens over the race view (needs the replay loaded).
    if (argc == 3 && !drawn) {
        QObject *const controls = window->findChild<QObject *>(QStringLiteral("raceControls"));
        // The Enter presses above changed fields the inputs' preview depends
        // on: it is rebuilt (some edits make it a few frames long) before the
        // run shown reaches 1.5 s again. Go to clamps to the run that exists.
        for (int waited = 0; waited < 10000 && viewer.durationMs() < 2000; waited += 20) Settle(20);
        QString error;
        QMetaObject::invokeMethod(controls, "goTo", Q_RETURN_ARG(QString, error),
                                  Q_ARG(QString, QStringLiteral("0:01.5")));
        Settle(50);
        if (!error.isEmpty() || viewer.timeMs() != 1500) {
            std::cerr << "go to 0:01.5 landed at " << viewer.timeMs() << " ms: " << error.toStdString()
                      << '\n';
            return 1;
        }
        QMetaObject::invokeMethod(controls, "goTo", Q_RETURN_ARG(QString, error),
                                  Q_ARG(QString, QStringLiteral("+0.5")));
        QString wrong;
        QMetaObject::invokeMethod(controls, "goTo", Q_RETURN_ARG(QString, wrong),
                                  Q_ARG(QString, QStringLiteral("banana")));
        if (viewer.timeMs() != 2000 || wrong.isEmpty()) {
            std::cerr << "go to +0.5 or a wrong place failed\n";
            return 1;
        }
        QMetaObject::invokeMethod(controls, "goToRequested");
        Settle(100);
        QObject *const box = window->findChild<QObject *>(QStringLiteral("goToPopup"));
        QObject *const field = box ? box->findChild<QObject *>(QStringLiteral("goToField")) : nullptr;
        if (box == nullptr || !box->property("opened").toBool() || field == nullptr ||
            field->property("text").toString() != QStringLiteral("+0.5")) {
            std::cerr << "the Go to box did not open with the last place\n";
            return 1;
        }
        QMetaObject::invokeMethod(box, "close");
        std::cout << "go to: typed places, a wrong one explained, the key's box\n";
    }

    // A number typed out of range or not whole is stored as the field shows
    // it (never a valid-looking number the search refuses).
    if (!drawn) {
        // a whole-number field from 0 to 10 that stores what it is edited to
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport \"" +
                                  QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                                                      QStringLiteral("/ForeverTAS/qml/settings")).toString().toUtf8() +
                                  "\"\nScrubNumberField { width: 120; height: 30; integer: true; minimum: 0;"
                                  " maximum: 10; value: \"1\"; onEdited: edited => value = edited }",
                          QUrl());
        auto *const whole = qobject_cast<QQuickItem *>(component.create());
        if (whole == nullptr) {
            std::cerr << "no number field: " << component.errorString().toStdString() << '\n';
            return 1;
        }
        whole->setParentItem(window->contentItem());
        whole->setZ(1e6);
        const qint64 minimum = qint64(whole->property("minimum").toDouble());
        const std::pair<QString, QString> cases[] = {
                {QStringLiteral("-5"), QString::number(minimum)},
                {QString::number(minimum + 2) + QStringLiteral(".6"), QString::number(minimum + 3)},
                {QStringLiteral("25"), QStringLiteral("10")},
                {QStringLiteral(".6"), QStringLiteral("1")},
                {QStringLiteral("-"), QStringLiteral("1")}};
        for (const auto &[typed, stored] : cases) {
            whole->forceActiveFocus();
            whole->setProperty("text", typed);
            PressEnter(window);
            Settle(50);
            const QString value = whole->property("value").toString();
            const QString text = whole->property("text").toString();
            if (value != stored || text != stored) {
                std::cerr << "typed " << typed.toStdString() << " in " << whole->objectName().toStdString() << ": stored "
                          << value.toStdString() << ", shown " << text.toStdString() << '\n';
                return 1;
            }
        }
        std::cout << "typed numbers are stored as the field shows them\n";
    }

    // An owner that stores an edit a moment later (a pass's time window: its
    // settings follow the passes on the next event): Enter shows the typed
    // value, and leaving the field keeps it (it reverted to the old one).
    if (!drawn) {
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport \"" +
                                  QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                                                      QStringLiteral("/ForeverTAS/qml/settings")).toString().toUtf8() +
                                  "\"\nScrubNumberField { width: 120; height: 30; integer: true; minimum: 0;"
                                  " value: \"26000\"; onEdited: edited => Qt.callLater(() => value = edited) }",
                          QUrl());
        auto *const later = qobject_cast<QQuickItem *>(component.create());
        if (later == nullptr) {
            std::cerr << "no number field: " << component.errorString().toStdString() << '\n';
            return 1;
        }
        later->setParentItem(window->contentItem());
        later->setZ(1e6);
        later->forceActiveFocus();
        Settle(20);
        later->setProperty("text", QStringLiteral("26500"));
        PressEnter(window);
        Settle(50);
        const QString shownAfterEnter = later->property("text").toString();
        const QString storedAfterEnter = later->property("value").toString();
        window->contentItem()->forceActiveFocus();
        Settle(50);
        const QString storedAfterLeaving = later->property("value").toString();
        const QString shownAfterLeaving = later->property("text").toString();
        delete later;
        if (shownAfterEnter != QStringLiteral("26500") || storedAfterEnter != QStringLiteral("26500") ||
            storedAfterLeaving != QStringLiteral("26500") || shownAfterLeaving != QStringLiteral("26500")) {
            std::cerr << "a value stored later: after Enter shown " << shownAfterEnter.toStdString() << " stored "
                      << storedAfterEnter.toStdString() << ", after leaving shown " << shownAfterLeaving.toStdString()
                      << " stored " << storedAfterLeaving.toStdString() << '\n';
            return 1;
        }
        std::cout << "a value its owner stores later is kept on Enter and on leaving the field\n";
    }

    // Current best: a live update changes the line's values in place (the
    // line and its copy button are the same objects), a new row adds a line.
    if (!drawn) {
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport \"" +
                                  QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                                                      QStringLiteral("/ForeverTAS/qml")).toString().toUtf8() +
                                  "\"\nResultTable { sortable: false }",
                          QUrl());
        auto *const table = qobject_cast<QQuickItem *>(component.create());
        if (table == nullptr) {
            std::cerr << "no result table: " << component.errorString().toStdString() << '\n';
            return 1;
        }
        table->setParentItem(window->contentItem());
        const auto live = [](int attempts) {
            return QVariantMap{
                    {QStringLiteral("columns"),
                     QVariantList{QVariantMap{{QStringLiteral("label"), QStringLiteral("Speed")},
                                              {QStringLiteral("kind"), QStringLiteral("speed")},
                                              {QStringLiteral("better"), QStringLiteral("higher")}}}},
                    {QStringLiteral("metrics"), QVariantList{50.0 + attempts}},
                    {QStringLiteral("attempts"), attempts},
                    {QStringLiteral("attemptsText"), QString::number(attempts)},
                    {QStringLiteral("elapsedMs"), attempts * 10},
                    {QStringLiteral("restart"), 0},
                    {QStringLiteral("running"), true}};
        };
        table->setProperty("liveRow", live(1));
        Settle(20);
        auto *const lines = table->findChild<QQuickItem *>(QStringLiteral("resultLines"));
        QQuickItem *first = nullptr;
        if (lines != nullptr) QMetaObject::invokeMethod(lines, "itemAt", Q_RETURN_ARG(QQuickItem *, first), Q_ARG(int, 0));
        bool kept = first != nullptr;
        for (int attempts = 2; kept && attempts < 30; ++attempts) {
            table->setProperty("liveRow", live(attempts));
            Settle(5);
            QQuickItem *now = nullptr;
            QMetaObject::invokeMethod(lines, "itemAt", Q_RETURN_ARG(QQuickItem *, now), Q_ARG(int, 0));
            kept = now == first && first->property("entry").toMap().value(QStringLiteral("cells")).toList()
                                                   .value(2).toString() == QString::number(attempts);
        }
        table->setProperty("rows", QVariantList{live(5)});
        Settle(20);
        QQuickItem *still = nullptr;
        QMetaObject::invokeMethod(lines, "itemAt", Q_RETURN_ARG(QQuickItem *, still), Q_ARG(int, 0));
        if (!kept || lines->property("count").toInt() != 2 || still != first) {
            std::cerr << "the result table rebuilt its lines on a live update\n";
            return 1;
        }
        delete table;
        std::cout << "result lines update in place\n";
    }
    if (argc == 3) {
        auto *overlay = window->findChild<QObject *>(QStringLiteral("evaluationRaceOverlay"));
        auto *readout = overlay ? overlay->findChild<forevertas::viewer::TargetReadout *>() : nullptr;
        if (!readout) return 1;
        const QString savedTarget = controller.evaluationTargetId();
        int checked = 0, nonempty = 0;
        for (const QVariant &option : controller.evaluationTargetOptions()) {
            const QString target = option.toMap().value(QStringLiteral("id")).toString();
            controller.setEvaluationTargetId(target);
            Settle(30);
            // Compare against the old full request on the same live replay.
            // If a future target needs a new field for its live reading, the
            // fast projection must pass that field, too.
            QVariant full;
            if (!QMetaObject::invokeMethod(overlay, "targetRequest", Q_RETURN_ARG(QVariant, full))) return 1;
            const QVariantMap map = full.metaType() == QMetaType::fromType<QJSValue>()
                    ? full.value<QJSValue>().toVariant().toMap() : full.toMap();
            if (map.value(QStringLiteral("targetId")).toString() != target) return 1;
            const QString expected = readout->now(map, viewer.carPosition(), viewer.carRotation(), viewer.carVelocity());
            if (overlay->property("current").toString() != expected) {
                std::cerr << "live readout differs for " << target.toStdString() << ": expected "
                          << expected.toStdString() << '\n';
                return 1;
            }
            ++checked;
            if (!expected.isEmpty()) ++nonempty;
        }
        controller.setEvaluationTargetId(savedTarget);
        if (!nonempty || !checked) return 1;
        std::cout << "matched full-request live readouts for " << checked << " targets (" << nonempty
                  << " nonempty)\n";
    }

    // The box target's settings, dropped by their Loader (undo back to the
    // Speed target) while a change to its box list is still waiting to reach
    // the box list: nothing touches the dropped list (RC6 crashed in
    // ComboBox::setModel on the dropped list).
    {
        controller.setEvaluationTargetId(QStringLiteral("volume-entry-time"));
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nLoader { property var controller\n"
                          "    source: \"" +
                                  QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                                                      QStringLiteral("/ForeverTAS/qml/settings/"
                                                                     "VolumeEntryEvaluationSettings.qml"))
                                          .toString()
                                          .toUtf8() +
                                  "\"\n    onLoaded: item.controller = controller }",
                          QUrl());
        auto *const loader = qobject_cast<QQuickItem *>(component.createWithInitialProperties(
                {{QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller))}}));
        if (loader == nullptr || loader->property("item").value<QObject *>() == nullptr) {
            std::cerr << "no box target settings: " << component.errorString().toStdString() << '\n';
            return 1;
        }
        loader->setParentItem(window->contentItem());
        const QUrl settingsUrl = QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                                                     QStringLiteral("/ForeverTAS/qml/settings/"
                                                                    "VolumeEntryEvaluationSettings.qml"));
        // the list shows every box and shape, the picked box current
        const auto entries = [&] {
            return controller.cuboidTargets()->count() + controller.customVolumeTargets()->count();
        };
        const auto listShown = [&] {
            QObject *const settings = loader->property("item").value<QObject *>();
            QObject *const selector = settings == nullptr ? nullptr
                                      : settings->findChild<QObject *>(QStringLiteral("shapeTargetSelector"));
            const bool ok = selector != nullptr &&
                            selector->property("count").toInt() == entries() &&
                            selector->property("currentIndex").toInt() == controller.cuboidTargets()->selectedIndex();
            if (!ok)
                std::cerr << "box list: " << (selector == nullptr ? -1 : selector->property("count").toInt())
                          << " shown, current " << (selector == nullptr ? -1 : selector->property("currentIndex").toInt())
                          << "; boxes and shapes " << entries() << ", picked "
                          << controller.cuboidTargets()->selectedIndex() << '\n';
            return ok;
        };
        bool shown = true;
        for (int round = 0; shown && round < 3; ++round) {
            // a new box reaches the shown list
            controller.cuboidTargets()->selectTarget(controller.cuboidTargets()->addTarget(10.0 + round, 3.0, -2.0));
            Settle(20);
            shown = listShown();
            if (!shown) std::cerr << "(after a new box, round " << round << ")\n";
            // a new box (the list is told later), then the settings dropped
            // in the same turn, as undo's target switch does
            controller.cuboidTargets()->selectTarget(controller.cuboidTargets()->addTarget(20.0 + round, 3.0, -2.0));
            loader->setProperty("source", QString());
            Settle(20);
            loader->setProperty("source", settingsUrl);
            Settle(20);
            shown = shown && listShown();
            if (!shown) std::cerr << "(after the settings came back, round " << round << ")\n";
        }
        delete loader;
        if (!shown) {
            std::cerr << "the box list did not show every box with the picked one current\n";
            return 1;
        }
        std::cout << "box target settings dropped with a box list change pending\n";
    }
    // The Triggers panel's fields change the trigger it shows, not the one the target uses.
    if (!drawn) {
        auto *const boxes = controller.cuboidTargets();
        auto *const shapes = controller.customVolumeTargets();
        const int usedBox = boxes->addTarget(1.0, 1.0, 1.0), editedBox = boxes->addTarget(2.0, 2.0, 2.0);
        const QString ground = QStringLiteral("xz");
        const int usedShape = shapes->addTarget(ground, 1.0, 1.0, 1.0), editedShape = shapes->addTarget(ground, 2.0, 2.0, 2.0);
        boxes->selectTarget(usedBox);
        shapes->selectTarget(usedShape);
        boxes->editTarget(editedBox);
        shapes->editTarget(editedShape);
        const QVariantMap boxUsed = boxes->selectedTarget(), shapeUsed = shapes->selectedTarget();
        for (const char *kind : {"box", "shape"}) {
            QQmlComponent component(&engine);
            component.setData("import QtQuick\nimport \"" +
                                      QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                                                          QStringLiteral("/ForeverTAS/qml")).toString().toUtf8() +
                                      "\"\nTriggerShapeEditor {}",
                              QUrl());
            auto *const editor = qobject_cast<QQuickItem *>(component.createWithInitialProperties(
                    {{QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller))},
                     {QStringLiteral("viewer"), QVariant::fromValue(static_cast<QObject *>(&viewer))},
                     {QStringLiteral("viewport"), QVariant::fromValue(static_cast<QObject *>(window->contentItem()))},
                     {QStringLiteral("kind"), QString::fromLatin1(kind)}}));
            if (editor == nullptr) {
                std::cerr << "no trigger editor: " << component.errorString().toStdString() << '\n';
                return 1;
            }
            // (its fields say what was typed: edited)
            const auto type = [editor](const char *settings, const char *value) {
                QObject *const row = editor->findChild<QObject *>(QString::fromLatin1(settings));
                for (QQuickItem *field : row != nullptr ? row->findChildren<QQuickItem *>() : QList<QQuickItem *>{})
                    if (field->property("scrubbable").isValid() && field->property("axis").toString() != QStringLiteral("y"))
                        QMetaObject::invokeMethod(field, "edited", Q_ARG(QString, QString::fromLatin1(value)));
            };
            const bool shape = qstrcmp(kind, "shape") == 0;
            type(shape ? "customVolumeOriginSettings" : "cuboidCenterSettings", "7");
            if (shape) type("customVolumeDepthSetting", "9");
            else type("cuboidSizeSettings", "9");
            const QVariantMap edited = shape ? shapes->editedTarget() : boxes->editedTarget();
            const bool changed = edited.value(shape ? "originX" : "centerX").toDouble() == 7.0 &&
                    edited.value(shape ? "originZ" : "centerZ").toDouble() == 7.0 &&
                    edited.value(shape ? "depth" : "sizeX").toDouble() == 9.0;
            const bool kept = shape ? shapes->selectedTarget() == shapeUsed : boxes->selectedTarget() == boxUsed;
            delete editor;
            if (!changed || !kept) {
                std::cerr << "a value typed for the " << kind << " shown "
                          << (kept ? "did not reach it" : "changed the one the target uses") << '\n';
                return 1;
            }
        }
        std::cout << "values typed in the Triggers panel change the trigger shown\n";
    }
    // The mic follows the saved execution choice (Preferences > Voice), both ways.
    {
        auto *const bar = window->findChild<QObject *>(QStringLiteral("localVoiceControl"));
        if (bar == nullptr) {
            std::cerr << "no voice bar\n";
            return 1;
        }
        auto &preferences = forevertas::app::AppPreferences::Instance();
        const bool saved = preferences.voiceRunClearCommands();
        for (const bool run : {true, false, true}) {
            preferences.setVoiceRunClearCommands(run);
            Settle(20);
            if (bar->property("runOnRelease").toBool() != run) {
                std::cerr << "the voice bar does not follow the saved Run clear commands choice\n";
                return 1;
            }
        }
        preferences.setVoiceRunClearCommands(saved);
        std::cout << "the voice bar follows the saved execution choice\n";
    }
    return 0;
}
