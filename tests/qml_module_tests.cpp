#include "searches/release_search_features.h"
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
#include "app/action_surface.h"
#include "app/local_control.h"
#include "app/edit_history.h"
#include "app/voice_understanding.h"
#include "app/local_voice_codec.h"
#include <set>
#include <QScopeGuard>
#include "app/input_preview_binding.h"
#include "app/mcp_bridge.h"
#include "app/map_triggers.h"
#include "app/setup_store.h"
#include "app/remote/remote_search.h"
#include "app/remote/remote_worker.h"
#include "app/app_preferences.h"
#include "app/manual_catalog.h"
#include "app/dock_layout.h"
#include "app/search_controller.h"
#include "app/unit_display.h"
#include "app/unit_display.h"
#include "conditions/condition_program.h"
#include "test_tabs.h"
#include "history_fixture.h"
#include "viewer/race_controls.h"
#include "viewer/race_timeline_item.h"
#include "viewer/race_viewer_controller.h"
#include "app/pose_target_model.h"
#include "evaluators/distance_target_evaluator.h"
#include "mutations/replay_input_script.h"
#include "viewer/target_readout.h"
#include "viewer/render_module_library.h"
#include "viewer/race_drawing_check.h"

#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QJSValue>
#include <QUrl>
#include <QQmlComponent>
#include <QKeyEvent>
#include <QLocale>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QImage>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQmlListReference>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QEventLoop>
#include <QTimer>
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
#include <cstring>
#include <memory>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <functional>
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

int TestWheelVertexPick(QQuickWindow *window, forevertas::app::SearchController &controller,
                        forevertas::viewer::RaceViewerController &viewer,
                        const QString &packs, const QString &replay) {
    const auto fail = [](const char *why) {
        std::cerr << "wireframe wheel pick: " << why << '\n';
        return 1;
    };
    forevertas::app::AppPreferences::Instance().setPacksDirectory(packs);
    controller.setReplayPath(replay);
    QElapsedTimer clock;
    clock.start();
    while (!viewer.isMapLoaded(packs, replay) && clock.elapsed() < 30000) Settle(25);
    if (!viewer.isMapLoaded(packs, replay)) return fail("map not loaded");
    window->setProperty("renderMode", QStringLiteral("wireframe"));
    controller.setEvaluationTargetId(QStringLiteral("pose-target"));
    controller.editTargetTrigger(true);
    auto *dock = window->findChild<QQuickItem *>(QStringLiteral("dockSpace"));
    QObject *layout = dock ? dock->property("layout").value<QObject *>() : nullptr;
    if (!layout) return fail("no target dock");
    const auto target = QStringLiteral("target");
    QString group;
    QMetaObject::invokeMethod(layout, "setOpen", Q_ARG(QString, target), Q_ARG(bool, true));
    QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, target));
    QMetaObject::invokeMethod(layout, "setCurrent", Q_ARG(QString, group), Q_ARG(QString, target));
    Settle(150);
    auto *poses = controller.poseTargets();
    if (!poses->wheelsKnown() || !poses->keepWheelOnPoint(0)) return fail("the car's wheel was not lockable");
    Settle(100);
    auto *const viewport = window->findChild<QQuickItem *>(QStringLiteral("raceViewport"));
    auto *const view = window->findChild<QQuickItem *>(QStringLiteral("rasterMapView"));
    auto *const picker = window->findChild<QQuickItem *>(QStringLiteral("poseTargetPickWheelVertex"));
    if (!viewport || !view || !picker || !picker->isVisible() || !picker->isEnabled() ||
        !viewer.wireframeShown())
        return fail("picker button is not usable in the real Wireframe editor");
    const auto position = [&] { return poses->editedTarget().value("position").value<QVector3D>(); };
    const auto point = [&] {
        const auto pose = poses->editedTarget();
        return QVector3D(pose.value("wheelX").toFloat(), pose.value("wheelY").toFloat(),
                         pose.value("wheelZ").toFloat());
    };
    const auto original = point();
    const auto startRotation = poses->editedTarget().value("rotation").value<QQuaternion>();
    const QVector3D origin = viewer.carPosition() + QVector3D(0, 20, 0);
    const auto candidates = viewer.collisionVerticesAtRay(origin, QVector3D(0, -1, 0));
    if (candidates.size() != 3 || !viewer.collisionVerticesAtRay(origin, QVector3D()).isEmpty())
        return fail("physical collision ray did not return an actual triangle or mishandled an invalid ray");
    if (poses->placeLockedWheelOnVertex(QStringLiteral("another-pose"), 0,
                                         candidates.first().value<QVector3D>()) || point() != original)
        return fail("a stale pose selection accepted the vertex");

    const auto startPick = [&] {
        if (!QMetaObject::invokeMethod(picker, "click")) return false;
        Settle(25);
        return viewport->property("wheelVertexPlacementActive").toBool();
    };
    if (!startPick()) return fail("clicking the picker did not start a framed pick");
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &escape);
    Settle(25);
    if (viewport->property("wheelVertexPlacementActive").toBool() || point() != original)
        return fail("Escape changed the point or did not cancel picking");

    QQmlContext ctx(qmlContext(window));
    ctx.setContextProperty("wheelPickView", view);
    bool picked = false;
    QVector3D chosen;
    for (const auto &candidate : candidates) {
        const QVector3D vertex = candidate.value<QVector3D>();
        ctx.setContextProperty("wheelPickVertex", vertex);
        QQmlExpression focus(&ctx, viewport, QStringLiteral("focusCuboid(wheelPickVertex, Qt.vector3d(3,3,3))"));
        focus.evaluate();
        if (focus.hasError()) return fail("cannot frame the physical vertex");
        Settle(100);
        QQmlExpression pixel(&ctx, window, QStringLiteral("framedPixel(wheelPickView,wheelPickVertex)"));
        const QPointF local = pixel.evaluate().toPointF();
        if (pixel.hasError() || !std::isfinite(local.x()) || !std::isfinite(local.y()) ||
            !QRectF(0, 0, view->width(), view->height()).contains(local)) continue;
        if (!viewport->property("wheelVertexPlacementActive").toBool() && !startPick())
            return fail("the pick could not restart");
        ctx.setContextProperty("wheelPickLocal", local);
        QQmlExpression hitProbe(&ctx, window, QStringLiteral(
                "(() => { const r = framedRay(wheelPickView,wheelPickLocal.x,wheelPickLocal.y); "
                "return viewer.collisionVerticesAtRay(r.origin,r.direction); })()"));
        const QVariant probe = hitProbe.evaluate();
        const auto rayHits = probe.metaType() == QMetaType::fromType<QJSValue>()
                ? probe.value<QJSValue>().toVariant().toList() : probe.toList();
        if (hitProbe.hasError() || std::none_of(rayHits.begin(), rayHits.end(), [&](const QVariant &hit) {
            return (hit.value<QVector3D>() - vertex).length() < 1e-3f;
        })) continue; // This corner is behind a different collision face from the current view.
        Click(window, view->mapToScene(local));
        Settle(25);
        if (!viewport->property("wheelVertexPlacementActive").toBool() && (point() - vertex).length() < 1e-3f) {
            picked = true;
            chosen = vertex;
            break;
        }
    }
    const auto rotation = poses->editedTarget().value("rotation").value<QQuaternion>();
    if (!picked || std::abs(QQuaternion::dotProduct(startRotation, rotation)) < 0.99999f)
        return fail("a real framed click did not place the locked wheel without rotating it");
    const auto placed = position();
    if (!poses->setRotationComponent(poses->editedIndex(), QStringLiteral("roll"), QStringLiteral("25")) ||
        position() == placed || (point() - chosen).length() >= 1e-3f)
        return fail("turning the pose did not keep the chosen vertex fixed");
    std::cout << "Native wheel vertex: ray, visible real click, preserved rotation, exact corner, stale and Esc.\n";
    return 0;
}

// The Distance target's checkpoints to pick: all of the map's, also when the run shown takes none; picked, the line under
// the target says what is missing before it, and the run that takes it reaches it when it does.
int TestCheckpointChoice(QQuickWindow *window, QQmlApplicationEngine &engine, forevertas::app::SearchController &controller,
                         forevertas::viewer::RaceViewerController &viewer, const QString &packs, const QString &replay) {
    const auto fail = [](const QString &why) { std::cerr << "checkpoint choice: " << why.toStdString() << '\n'; return 1; };
    const auto until = [](const auto &done) {
        QElapsedTimer clock;
        clock.start();
        while (!done() && clock.elapsed() < 20000) Settle(20);
        return done();
    };
    forevertas::app::AppPreferences::Instance().setPacksDirectory(packs);
    const auto show = [&](const QString &inputs) {
        viewer.setPreviewInputScript(inputs);
        viewer.loadMap(packs, replay);
        return until([&] { return viewer.loaded() && !viewer.loading() && viewer.tickCount() > 100; });
    };
    if (!show(QStringLiteral("0.00 press down\n"))) return fail(QStringLiteral("the map did not load"));
    std::set<int> places;
    for (const QVariant &trigger : viewer.checkpointTriggers())
        if (!trigger.toMap().value(QStringLiteral("finish")).toBool()) places.insert(trigger.toMap().value(QStringLiteral("slot")).toInt());
    const auto frames = viewer.selectedRunFrames();
    if (places.empty() || frames.empty() || frames.back().checkpointsCollected != 0u)
        return fail(QStringLiteral("the test needs a map with checkpoints and a run that takes none"));
    const QVariantList choices = viewer.checkpointChoices();
    if (choices.size() != static_cast<qsizetype>(places.size()) + 1 || !choices.back().toMap().value(QStringLiteral("finish")).toBool())
        return fail(QStringLiteral("%1 choices for %2 checkpoints and the finish").arg(choices.size()).arg(places.size()));
    for (const QVariant &choice : choices)
        if (choice.toMap().value(QStringLiteral("timeMs")).toLongLong() != -1) return fail(QStringLiteral("a time for a checkpoint not reached"));

    controller.setEvaluationTargetId(QStringLiteral("distance-target"));
    QQmlComponent component(&engine);
    component.setData("import QtQuick\nimport \"qrc:/qt/qml/ForeverTAS/qml/settings\"\n"
                      "DistanceTargetEvaluationSettings { width: 290 }", QUrl());
    std::unique_ptr<QObject> made(component.createWithInitialProperties(
            {{QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller))},
             {QStringLiteral("viewer"), QVariant::fromValue(static_cast<QObject *>(&viewer))}}));
    auto *const settings = qobject_cast<QQuickItem *>(made.get());
    if (!settings) return fail(component.errorString());
    settings->setParentItem(window->contentItem());
    Settle(50);
    const std::function<QQuickItem *(QQuickItem *, const QString &)> shown = [&](QQuickItem *in, const QString &name) -> QQuickItem * {
        if (in->objectName() == name) return in;
        for (QQuickItem *const child : in->childItems())
            if (QQuickItem *const found = shown(child, name)) return found;
        return nullptr;
    };
    forevertas::viewer::TargetReadout readout;
    readout.setViewer(&viewer);
    const auto summary = [&] {
        QVariantMap of = controller.evaluationTargetSettings();
        of.insert(QStringLiteral("minTimeMs"), 0.0);
        return readout.summary({{QStringLiteral("targetId"), QStringLiteral("distance-target")}, {QStringLiteral("settings"), of},
                                {QStringLiteral("evaluationMaximum"), 1e9}}).value(QStringLiteral("label")).toString();
    };
    const auto pick = [&](const QString &name) {
        auto *const button = shown(settings, QStringLiteral("distanceChoice_") + name);
        if (!button || !button->isVisible() || !QMetaObject::invokeMethod(button, "click")) return false;
        Settle(20);
        return button->property("highlighted").toBool();
    };
    for (int number = 1; number <= static_cast<int>(places.size()) + 1; ++number) {
        const bool finish = number > static_cast<int>(places.size());
        if (!pick(finish ? QStringLiteral("finish") : QString::number(number) + QStringLiteral("_1")))
            return fail(QStringLiteral("number %1 cannot be picked").arg(number));
        const QVariantMap now = controller.evaluationTargetSettings();
        if (now.value(QStringLiteral("eventType")).toString() != (finish ? QStringLiteral("finish") : QStringLiteral("checkpoint")) ||
            (!finish && now.value(QStringLiteral("checkpointIndex")).toString() != QString::number(number)))
            return fail(QStringLiteral("number %1 picked something else").arg(number));
        const QString line = summary(), missing = number == 1 ? QString() : number == 2 ? QStringLiteral("(1 checkpoint before it)")
                : QStringLiteral("(%1 checkpoints before it)").arg(number - 1);
        std::cout << (finish ? "finish: " : "checkpoint: ") << line.toStdString() << '\n';
        if (!line.startsWith(QStringLiteral("Closest: ")) || (missing.isEmpty() ? line.contains(QStringLiteral("before it")) : !line.endsWith(missing)))
            return fail(QStringLiteral("the line under the target says: ") + line);
    }
    // the replay's own run takes them all
    if (!show(QString::fromStdString(forevertas::ExtractReplayInputScript(packs.toStdString(), replay.toStdString()))))
        return fail(QStringLiteral("the replay's run did not load"));
    Settle(50);
    const QVariantList taken = viewer.checkpointChoices();
    for (const QVariant &choice : taken) {
        const QVariantMap of = choice.toMap();
        const double time = of.value(QStringLiteral("timeMs")).toDouble();
        const bool finish = of.value(QStringLiteral("finish")).toBool();
        if (time < 0.0) return fail(QStringLiteral("the replay does not reach ") + of.value(QStringLiteral("label")).toString());
        if (!pick(finish ? QStringLiteral("finish") : QStringLiteral("%1_%2").arg(of.value(QStringLiteral("index")).toInt())
                                                               .arg(of.value(QStringLiteral("lap")).toInt())))
            return fail(QStringLiteral("a checkpoint the run reaches cannot be picked"));
        if (finish) controller.setEvaluationTargetSetting(QStringLiteral("lap"), of.value(QStringLiteral("lap")).toString());
        const QString line = summary();
        std::cout << of.value(QStringLiteral("label")).toString().toStdString() << " at " << time << " ms: " << line.toStdString() << '\n';
        if (!line.startsWith(QStringLiteral("Reached at "))) return fail(QStringLiteral("the line under the target says: ") + line);
    }
    std::cout << "every checkpoint of the map can be picked: " << places.size() << '\n';
    return 0;
}

int TestComparisonInputs(QQuickWindow *window, forevertas::app::TabManager &tabs,
                         const QString &packs, const QString &replay) {
    using namespace forevertas;
    const auto fail = [](const char *why) { std::cerr << "A12 input comparison: " << why << '\n'; return 1; };
    const auto until = [](const auto &done) {
        QElapsedTimer clock;
        clock.start();
        while (!done() && clock.elapsed() < 30000) Settle(20);
        return done();
    };
    const auto js = [](QObject *object, const QString &source) {
        if (!object) return false;
        QQmlExpression expr(qmlContext(object), object, source);
        expr.evaluate();
        if (expr.hasError()) std::cerr << expr.error().toString().toStdString() << '\n';
        return !expr.hasError();
    };
    const auto child = [&](const char *name) { return window->findChild<QObject *>(QString::fromLatin1(name)); };
    const auto action = [&](const char *name, const char *signal) {
        auto *item = child(name);
        return item && item->property("enabled").toBool() && QMetaObject::invokeMethod(item, signal);
    };
    const auto panel = [&](const char *name, const char *objectName) {
        auto *docks = child("dockSpace");
        const QVariant id = QString::fromLatin1(name);
        return docks && QMetaObject::invokeMethod(docks, "setOpen", Q_ARG(QVariant, id), Q_ARG(QVariant, QVariant(true)))
            && QMetaObject::invokeMethod(docks, "selectShownPanel", Q_ARG(QVariant, id))
            && until([&] { return child(objectName) && child(objectName)->property("visible").toBool(); });
    };
    app::AppPreferences::Instance().setPacksDirectory(packs);
    QVariantMap plan;
    bool planDone = false;
    tabs.planFileOpen(replay, [&](const QVariantMap &value, const QString &) { plan = value; planDone = true; });
    if (!until([&] { return planDone; }) || plan.isEmpty() || tabs.openPrepared(plan, QStringLiteral("new"), false) < 0)
        return fail("File > Open could not prepare the real replay's map and inputs");
    auto &view = *tabs.current()->viewer();
    auto &ctl = *tabs.current()->controller();
    const QString script = ctl.baseInputScript();
    const QString map = plan.value("mapKey").toString();
    if (script.isEmpty() || !until([&] { return view.isMapLoaded(packs, replay) && view.loadedMapKey() == map; }))
        return fail("did not open real map and replay inputs in one tab");
    auto settled = [&](const QString &name) {
        return until([&] { return view.localSettledComparisonSerial() && view.comparisonName().contains(name); });
    };
    view.loadComparison(replay);
    if (!until([&] { return view.localSettledComparisonSerial().has_value(); })) return fail("replay did not load");
    const auto mainRun = view.selectedRunId();
    const auto *replayFrames = view.localComparisonFrames(*view.localSettledComparisonSerial());
    if (!replayFrames) return fail("expected to be watching the main car before comparing");
    const auto frames = *replayFrames;
    if (frames.size() < 200 || !frames.back().raceCompleted || !frames.back().finishTimeMs)
        return fail("the witness must be a real finisher");
    view.setSelectedRunId(QStringLiteral("comparison"));
    view.setPresentationTime(frames.back().timeMs);
    const auto splits = view.checkpointSplits();
    if (splits.isEmpty()) return fail("the actual replay has no checkpoint/finish rows");
    view.setSelectedRunId(mainRun); // the secondary-car frames are exposed only while watching another car
    if (!action("compareInputsMenuItem", "triggered") || !until([&] { auto *dialog = child("comparisonInputsDialog"); return dialog && dialog->property("visible").toBool(); }))
        return fail("File > Compare with inputs did not open the editor");
    child("comparisonScriptEditor")->setProperty("text", script);
    if (!action("comparePastedInputsButton", "clicked") || !settled("Pasted inputs"))
        return fail("pasting the replay's input script did not create its comparison");
    const auto serial = *view.localSettledComparisonSerial();
    const auto *actual = view.localComparisonFrames(serial);
    if (!actual || actual->size() != frames.size()) {
        std::cerr << "File " << frames.size() << " frames; inputs " << (actual ? actual->size() : 0)
                  << " while watching " << view.selectedRunId().toStdString() << std::endl;
        return fail("script run has a different length");
    }
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto &a = (*actual)[i], &b = frames[i];
        if (a.timeMs != b.timeMs || a.position != b.position || a.rotation != b.rotation ||
            a.linearSpeed != b.linearSpeed || a.steering != b.steering || a.accelerate != b.accelerate ||
            a.brake != b.brake || a.checkpointsCollected != b.checkpointsCollected ||
            a.raceCompleted != b.raceCompleted || a.finishTimeMs != b.finishTimeMs)
            return fail("poses, controls, checkpoint timing or finish differ from the actual replay");
    }
    view.setSelectedRunId(QStringLiteral("comparison"));
    view.setPresentationTime(frames.back().timeMs);
    if (view.checkpointSplits() != splits)
        return fail("script did not adopt the replay's split list");
    view.setSelectedRunId(mainRun);
    view.setPresentationTime(2000.);
    view.setComparisonOffsetMs(320);
    bool shiftedCar = false, hasTrail = false;
    for (const auto &value : view.runPoses()) {
        const auto row = value.toMap();
        if (row.value("id") == "comparison") {
            const auto pose = row.value("position").value<QVector3D>();
            // Positive display offset delays the ghost: at 2.00 s it shows
            // the 1.68 s pose.
            const auto witness = std::find_if(frames.begin(), frames.end(), [](const auto &f) { return f.timeMs == 1680; });
            shiftedCar = witness != frames.end() && (pose - witness->position).length() < .001f;
        }
    }
    for (const auto &value : view.trajectoryPaths())
        if (value.toMap().value("runId") == "comparison" && value.toMap().value("geometry").value<QObject *>()) hasTrail = true;
    if (!shiftedCar || !hasTrail)
        return fail("the comparison offset or trail did not work");

    ctl.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    ctl.setSimulationHorizonMs(QStringLiteral("2400"));

    view.setSelectedRunId(QStringLiteral("comparison"));
    view.setPresentationTime(frames.back().timeMs);
    if (!view.loadComparisonInputs("this is not driving input", "invalid", view.comparisonSourceContext(), map) ||
        !until([&] { return !view.comparisonLoading(); }) || view.statusFailure().isEmpty() ||
        view.localSettledComparisonSerial() != serial || view.comparisonOffsetMs() != 320 ||
        view.checkpointSplits() != splits)
        return fail("invalid script did not preserve the old comparison and tell the user why");
    if (view.loadComparisonInputs(script, "other map", view.comparisonSourceContext(), map + "x") ||
        view.loadComparisonInputs({}, "missing", view.comparisonSourceContext(), map))
        return fail("accepted missing or foreign-map inputs");
    view.setSelectedRunId(mainRun);
    if (!action("compareInputsMenuItem", "triggered") || !action("compareCurrentBaseButton", "clicked") ||
        !settled("Current Base") || view.comparisonOffsetMs() != 0 || ctl.baseInputScript() != script)
        return fail("actual current Base action failed or changed the Base");

    // Retained native History input file. Loading it for comparison must not select
    // a History preview, replace Base, or launch a search.
    tests::FixtureSession history;
    history.mapKey = map; history.mapName = plan.value("mapName").toString();
    history.tasId = tabs.current()->tas()->id(); history.tasName = tabs.current()->tas()->name();
    history.tabId = tabs.current()->id(); history.packsDirectory = packs; history.replayPath = replay;
    tests::FixtureRestart restart;
    restart.restart = 3; restart.inputs = "0.00 press up\n0.50 press right\n1.20 rel right\n";
    history.restarts = {restart};
    const auto directory = tests::WriteSession(history);
    if (!panel("history", "historyPanel")) return fail("History panel did not open");
    auto &model = *tabs.history();
    model.reload();
    if (!until([&] { return model.searches()->indexOfKey(directory) >= 0; })) return fail("retained History session missing");
    model.setSearch(directory);
    if (!until([&] { return model.indexOf(directory, 3) >= 0; })) return fail("retained History result missing");
    auto *historyPanel = child("historyPanel");
    const auto prevPreview = view.previewInputScript();
    if (!js(historyPanel, QStringLiteral("readyContextMenus().resultPopup.popupFor(%1)").arg(model.indexOf(directory, 3))) ||
        !until([&] { return child("historyMenuCompare") && child("historyMenuCompare")->property("enabled").toBool(); }) ||
        !action("historyMenuCompare", "triggered") || !settled("restart 3"))
        return fail("retained History result was not adopted using the row's action");
    auto *historyFrames = view.localComparisonFrames(*view.localSettledComparisonSerial());
    if (!historyFrames || historyFrames->size() < 200 ||
        ((*historyFrames)[190].position - frames[190].position).length() < .01f ||
        ctl.baseInputScript() != script || view.previewInputScript() != prevPreview || ctl.running())
        return fail("History comparison did not play its distinct inputs, or altered the Base/preview");
    if (auto *menu = child("historyRowMenu")) js(menu, "close()");

    app::TasLibrary::NewTas tc;
    tc.mapKey = map; tc.mapName = history.mapName; tc.scenarioPath = replay;
    tc.name = "Saved A12 alternate"; tc.baseScript = restart.inputs;
    auto *saved = tabs.library().create(tc);
    if (!saved || !panel("tases", "tasesPanel")) return fail("saved TAS panel did not open");
    child("tasesPanel")->setProperty("selectedId", saved->id());
    if (!js(child("tasContextMenu"), "popup()") || !action("tasMenuCompare", "triggered") || !settled(saved->name()) ||
        ctl.baseInputScript() != script || tabs.current()->tas() == saved)
        return fail("saved TAS action failed or replaced the active TAS instead of the comparison");
    if (auto *menu = child("tasContextMenu")) js(menu, "close()");
    // Real native proposal receiver and A12 simulation. The injected module only
    // emits one supplied typed reference; it never simulates or chooses a file.
    {
        app::EditHistory edits; edits.setTabSources(tabs.current());
        app::LocalControl control(tabs);
        control.bindHistory(&edits); control.bindHistoryPanel(historyPanel);
        const auto resetModule=qScopeGuard([]{app::SetVoiceUnderstanding({});});
        view.setSelectedRunId(mainRun); view.setComparisonOffsetMs(240);
        const auto prior=view.localSettledComparisonSerial();
        const auto priorName=view.comparisonName();
        const auto priorMap=view.loadedMapKey();
        if (!prior || !view.localComparisonFrames(*prior) || view.localComparisonFrames(*prior)->empty())
            return fail("typed witness needs an existing comparison");
        const auto priorSplits=view.localComparisonFrames(*prior)->back().timeMs;
        QString want, named, overrideId, lastId; bool compound=false; QString reason;
        app::RegisterLocalVoiceCodec();
        app::SetVoiceUnderstanding([&](const QJsonObject &req){
            const auto context=req.value("context").toObject();
            lastId.clear();reason.clear();
            const auto rows=context.value("comparison_input_sources_v1").toArray();
            for(auto value:rows){
                const auto row=value.toObject();
                if(row.value("kind").toString()==want && (named.isEmpty() || row.value("name")==named)){
                    if(!lastId.isEmpty()) {lastId.clear(); break;}
                    lastId=row.value("id").toString();
                }
            }
            QJsonObject step{{"capability","setup.comparison_inputs_v1"},
                             {"args",QJsonObject{{"source_id",overrideId.isEmpty()?lastId:overrideId}}}};
            QJsonArray steps{step};if(compound) steps.append(step);
            QJsonObject answer{{"kind","program"},{"steps",steps},{"id",req.value("id")},
                    {"interface",req.value("interface")},{"context_revision",req.value("context_revision")}};
            const auto check=app::CheckVoiceAnswer(answer,req,req.value("context_revision").toInteger(),app::AppAnswerRules());
            if(!check.ok) {reason=check.problem;answer["kind"]="refuse";answer["reason"]=reason;answer.remove("steps");}
            return answer;
        });
        auto run=[&]{return control.submit(control.begin(),"Use the requested source as comparison.").value("status").toString();};
        auto priorIntact=[&]{
            const auto serial=view.localSettledComparisonSerial();
            return prior && serial==prior && view.comparisonOffsetMs()==240 && view.comparisonName()==priorName &&
                view.localComparisonFrames(*serial)->back().timeMs==priorSplits && view.loadedMapKey()==priorMap &&
                view.selectedRunId()==mainRun && ctl.baseInputScript()==script && !ctl.running();
        };
        auto exercise=[&](QString kind, QString label, QString filter={}){
            want=kind;named=filter;const auto before=edits.recordedSteps();
            const auto state=run();
            if(state!="accepted" || lastId.size()!=64 || !settled(label) || edits.recordedSteps()!=before+1 ||
               ctl.baseInputScript()!=script || view.selectedRunId()!=mainRun || view.comparisonOffsetMs()!=0 || ctl.running()) {
                std::cerr<<"source="<<kind.toStdString()<<" outcome="<<state.toStdString()
                         <<" token-size="<<lastId.size()<<" reason="<<reason.toStdString()<<'\n'; return false;
            }
            const auto next=view.localSettledComparisonSerial();
            return next && next!=prior && edits.undo() && priorIntact() && edits.redo() &&
                   view.localSettledComparisonSerial()==next && view.comparisonOffsetMs()==0 && edits.undo() && priorIntact();
        };
        if(!prior || !exercise("base","Current Base"))return fail("typed Base or scoped Undo/Redo");
        const QString expired=lastId;
        if(!exercise("tas",saved->name(),saved->name()))return fail("typed named same-map TAS or Undo/Redo");
        if(!js(historyPanel,QStringLiteral("choose(%1, false)").arg(model.indexOf(directory,3))) ||
           !until([&]{return ctl.selectedInputsText()==restart.inputs;}) ||
           !exercise("history","Selected History result"))return fail("typed selected retained History or Undo/Redo");
        if(!control.stageComparisonDraft(restart.inputs,view.comparisonSourceContext()) ||
           !exercise("pasted","Staged pasted inputs"))return fail("explicitly staged paste or Undo/Redo");
        if(control.stageComparisonDraft("invalid for driving",view.comparisonSourceContext()) ||
           control.stageComparisonDraft(restart.inputs,"old"))return fail("unparsed or stale native paste");
        const auto count=edits.recordedSteps();
        want="base"; named.clear(); overrideId=expired;
        if(run()=="accepted" || view.comparisonLoading() || edits.recordedSteps()!=count || !priorIntact())
            return fail("expired source token accepted");
        overrideId.clear();compound=true;
        if(run()=="accepted" || view.comparisonLoading() || edits.recordedSteps()!=count || !priorIntact())
            return fail("mixed comparison partially applied");
        compound=false;
        if(run()!="accepted")return fail("failed to start stale completion witness");
        view.invalidateComparisonSource();
        if(!until([&]{return !view.comparisonLoading();}) || edits.recordedSteps()!=count || !priorIntact())
            return fail("late comparison altered current replay or history");
        // A genuine source change must invalidate the receipt even when neither
        // the document nor the old comparison generation changed.
        want="tas"; named=saved->name();
        if(run()!="accepted")return fail("failed to start changed-source witness");
        const auto originalName=saved->name(); saved->setName(originalName+" edited");
        if(!until([&]{return !view.comparisonLoading();}) || edits.recordedSteps()!=count || !priorIntact())
            return fail("changed saved source was adopted after the worker started");
        saved->setName(originalName);
        std::cout<<"Four typed A12 comparison sources; retained prior identity/offset, native Undo/Redo, stale ID/async and partial-program refusals.\n";
    }


    // The test substitute emits only a typed program. Both the application
    // policy validator and the actual native edit/history paths still run.
    {
        app::EditHistory edits;
        edits.setTabSources(tabs.current());
        app::LocalControl control(tabs);
        control.bindHistory(&edits);
        auto *docks = child("dockSpace");
        auto *layout = docks ? qobject_cast<app::DockLayoutModel *>(docks->property("layout").value<QObject *>()) : nullptr;
        if (!layout) return fail("no actual Search controls panel registry");
        layout->setShown(true);
        layout->setHideAll(false);
        control.setVoiceDockLayout(layout);
        control.setVoiceDockReady(true);
        QString cap; QJsonObject args;
        const auto resetModule=qScopeGuard([]{app::SetVoiceUnderstanding({});});
        app::RegisterLocalVoiceCodec();
        app::SetVoiceUnderstanding([&](const QJsonObject &req) {
            QJsonObject answer{{"kind","program"},{"steps",QJsonArray{QJsonObject{{"capability",cap},{"args",args}}}},
                {"id",req.value("id")},{"interface",req.value("interface")},{"context_revision",req.value("context_revision")}};
            const auto checked=app::CheckVoiceAnswer(answer,req,req.value("context_revision").toInteger(),app::AppAnswerRules());
            if (!checked.ok) {
                answer["kind"]="refuse";
                answer["reason"]=checked.problem;
                answer.remove("steps");
            }
            return answer;
        });
        auto run=[&](QString name,QJsonObject fields) {
            cap=std::move(name);args=std::move(fields);
            const auto outcome=control.submit(control.begin(),"Apply the test setup.");
            const auto status=outcome.value("status").toString();
            if (status!="ok") std::cerr << cap.toStdString() << " (" << status.toStdString() << "): "
                << outcome.value("message").toString().toStdString() << '\n';
            return status;
        };
        const auto searchSerial=ctl.searchSerial();
        const auto exactScript=ctl.conditionScript();
        int slot=0;
        while (slot<=1023 && !view.localHasCheckpointCollisionDistance(slot)) ++slot;
        if (slot>1023 || !view.localHasCheckpointCollisionDistance(forevertas::CarTriggerDistances::kAnyCheckpoint)) return fail("no A12 physical checkpoint collision geometry");
        const auto expr=QStringLiteral("distance(car, checkpoint(%1)) <= 0.750").arg(slot);
        if (run("setup.checkpoint_collision_distance_v1",{{"checkpoint",slot},{"relation","lte"},{"millimetres",750}})!="ok" ||
            !ctl.conditionScript().split(u'\n').contains(expr) || !edits.undo() || ctl.conditionScript()!=exactScript ||
            !edits.redo() || !ctl.conditionScript().split(u'\n').contains(expr) || !edits.undo())
            return fail("typed collision condition or scoped Undo/Redo");
        if (run("setup.checkpoint_collision_distance_v1",{{"checkpoint",1024},{"relation","lte"},{"millimetres",750}})=="ok" ||
            ctl.conditionScript()!=exactScript)
            return fail("invalid checkpoint changed conditions");
        const auto oldTarget=ctl.evaluationTargetId();
        if (run("setup.race_goal_v1",{{"goal","stunt-points"}})!="ok" || ctl.evaluationTargetId()!="stunt-points" ||
            !edits.undo() || ctl.evaluationTargetId()!=oldTarget ||
            !edits.redo() || ctl.evaluationTargetId()!="stunt-points" ||
            run("setup.race_goal_v1",{{"goal","path-follow"}})=="ok" || ctl.evaluationTargetId()!="stunt-points")
            return fail("typed goal select or scoped Undo/Redo");
        const auto panelId=QStringLiteral("searchControls");
        layout->setOpen(panelId,false);
        const auto closed=layout->state();
        const auto setup=ctl.setup()->values();
        if (run("setup.search_controls_panel_v1",{{"operation","show"}})!="ok" ||
            !layout->isOpen(panelId) || !edits.undo() || layout->state()!=closed ||
            !edits.redo() || !layout->isOpen(panelId) ||
            run("setup.search_controls_panel_v1",{{"operation","hide"}})!="ok" ||
            layout->isOpen(panelId) || !edits.undo() || !layout->isOpen(panelId))
            return fail("typed Search controls panel or exact scoped layout Undo/Redo");
        if (ctl.running() || ctl.searchSerial()!=searchSerial || ctl.setup()->values()!=setup || ctl.baseInputScript()!=script ||
            view.selectedRunId()!=mainRun)
            return fail("view-only panel setup or target selection launched/changed unrelated state");
        std::cout<<"Typed checkpoint, the race target and actual Search controls docking passed; Undo/Redo and no search launch.\n";
    }

    const auto adopted = view.localSettledComparisonSerial();
    const auto beforeSwitch = view.comparisonSourceContext();
    if (!view.loadComparisonInputs(script, "stale pending", beforeSwitch, map) || !ctl.setTas(saved) ||
        !until([&] { return !view.comparisonLoading(); }) || view.localSettledComparisonSerial() != adopted ||
        view.loadComparisonInputs(script, "old chooser", beforeSwitch, map))
        return fail("a same-file TAS switch adopted an older pending run or chooser");
    const auto beforeReload = view.comparisonSourceContext();
    if (!view.loadComparisonInputs(script, "stale reload", beforeReload, map)) return fail("reload witness not started");
    view.loadMap(packs, replay);
    if (!until([&] { return view.isMapLoaded(packs, replay) && !view.comparisonLoading(); }) ||
        view.localSettledComparisonSerial() != adopted || view.loadComparisonInputs(script, "stale", beforeReload, map))
        return fail("reloading even the same map accepted an obsolete script result");
    view.removeComparison();
    if (view.localSettledComparisonSerial() || view.previewHasComparison()) return fail("remove left stale comparison");
    std::shared_ptr<viewer::LocalComparisonHistoryEdge> emptyEdge;
    if (!view.stageLocalComparisonInputs(script,"empty-state undo",view.comparisonSourceContext(),map,
           [&](const auto &edge){ emptyEdge=edge; return view.applyLocalComparisonEdge(edge,false); }) ||
        !settled("empty-state undo") || !emptyEdge || !view.applyLocalComparisonEdge(emptyEdge,true) ||
        view.localSettledComparisonSerial() || view.previewHasComparison() ||
        !view.applyLocalComparisonEdge(emptyEdge,false) || !settled("empty-state undo"))
        return fail("empty comparison did not round-trip");
    view.removeComparison();
    if (view.applyLocalComparisonEdge(emptyEdge,true) || view.localSettledComparisonSerial())
        return fail("foreign removal was overwritten by a stale undo edge");
    std::cout << "A12 script vs replay: " << frames.size() << " native 10-ms poses/controls exact, "
              << splits.size() << " split rows, finish " << *frames.back().finishTimeMs << " ms; 320 ms display offset and trail verified. "
              << "File paste, Base, retained History, saved TAS, malformed input, same-file TAS swap, same-map reload passed.\n";
    return 0;
}

bool RealTriggerSplit(QQuickWindow *window, forevertas::viewer::RaceViewerController &viewer,
                      const QString &packs, const QString &replay) {
    const auto fail = [](const char *reason) {
        std::cerr << "A12 trigger split: " << reason << '\n';
        return false;
    };
    const auto await = [](const auto &done, int limit) {
        QElapsedTimer clock;
        clock.start();
        while (!done() && clock.elapsed() < limit) Settle(25);
        return done();
    };
    viewer.loadMap(packs, replay);
    if (!await([&] { return viewer.loaded() && viewer.runCount() > 0; }, 30000)) return fail("map not loaded");
    viewer.loadComparison(replay);
    if (!await([&] { return viewer.localSettledComparisonSerial().has_value(); }, 30000)) return fail("comparison not settled");
    const auto *const real = viewer.localComparisonFrames(*viewer.localSettledComparisonSerial());
    if (!real || real->empty()) return fail("comparison has no frames");
    const auto wanted = std::find_if(real->begin(), real->end(),
            [](const auto &frame) { return frame.timeMs >= 1500; });
    if (wanted == real->end() || (wanted->position - real->front().position).length() < 1.0f) return fail("fixture did not move");
    const QVector3D p = wanted->position;
    std::vector<forevertas::SearchTimelineFrame> preview;
    // Feed the real replay's already simulated frames to the normal result
    // preview, so the independently loaded comparison must give zero delta.
    for (const auto &frame : *real) {
        if (frame.timeMs > 2500) break;
        forevertas::SearchTimelineFrame value;
        value.timeMs = frame.timeMs;
        value.positionX = frame.position.x();
        value.positionY = frame.position.y();
        value.positionZ = frame.position.z();
        value.rotationX = frame.rotation.x();
        value.rotationY = frame.rotation.y();
        value.rotationZ = frame.rotation.z();
        value.rotationW = frame.rotation.scalar();
        value.checkpointsCollected = frame.checkpointsCollected;
        value.checkpointsTotal = frame.checkpointsTotal;
        preview.push_back(value);
    }
    viewer.addSearchRun(packs, replay, preview);
    viewer.setProperty("selectedRunId", QStringLiteral("best"));
    viewer.setProperty("timeMs", 0);

    auto &store = forevertas::app::MapTriggers::Store(viewer.loadedMapKey());
    const QString key = QStringLiteral("targets/cuboids");
    struct RestoreStore {
        forevertas::app::SetupStore &store;
        QString key;
        QVariant previous;
        ~RestoreStore() {
            if (previous.isValid()) store.setValue(key, previous);
            else store.remove(key);
        }
    } restore{store, key, store.value(key)};
    const QString name = QStringLiteral("Recorded line trigger");
    const QString sameTime = QStringLiteral("Second recorded line trigger");
    const auto box = [&](const QString &id, const QString &label) {
        return QJsonObject{{QStringLiteral("id"), id},
                           {QStringLiteral("name"), label},
                           {QStringLiteral("center"), QJsonArray{p.x(), p.y(), p.z()}},
                           {QStringLiteral("size"), QJsonArray{0.5, 1.0, 0.5}}};
    };
    store.setValue(key, QJsonDocument(QJsonObject{
            {QStringLiteral("version"), 1},
            {QStringLiteral("targets"), QJsonArray{box(QStringLiteral("test-split-box"), name),
                                                   box(QStringLiteral("test-split-tie"), sameTime)}}}).toJson(QJsonDocument::Compact));

    auto *const space = window->findChild<QQuickItem *>(QStringLiteral("dockSpace"));
    QObject *const layout = space ? space->property("layout").value<QObject *>() : nullptr;
    if (!layout) return fail("dock layout missing");
    const QString panel = QStringLiteral("splits");
    QMetaObject::invokeMethod(layout, "setOpen", Q_ARG(QString, panel), Q_ARG(bool, true));
    QString group;
    QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group), Q_ARG(QString, panel));
    QMetaObject::invokeMethod(layout, "setCurrent", Q_ARG(QString, group), Q_ARG(QString, panel));
    if (!await([&] { return viewer.previewSplitsEnabled(); }, 3000) || !viewer.previewSplitRows().isEmpty())
        return fail("panel not enabled or had entries before the playhead");
    viewer.setProperty("timeMs", 2000);
    qsizetype rowIndex = -1;
    QVariantMap entry;
    if (!await([&] {
            const auto rows = viewer.previewSplitRows();
            for (qsizetype i = 0; i < rows.size(); ++i) {
                const auto row = rows.at(i).toMap();
                if (row.value(QStringLiteral("label")).toString() == name) {
                    rowIndex = i;
                    entry = row;
                    return true;
                }
            }
            return false;
        }, 6000)) return fail("trigger row never appeared");
    const auto *const list = window->findChild<QQuickItem *>(QStringLiteral("checkpointSplitList"));
    if (!list) return fail("Splits list missing");
    // A ListView owns delegates in its visual tree rather than as
    // QObject children of the window.
    const auto findVisual = [](const auto &self, const QQuickItem *parent, const QString &name) -> const QQuickItem * {
        if (parent->objectName() == name) return parent;
        for (auto *child : parent->childItems())
            if (const auto *match = self(self, child, name)) return match;
        return nullptr;
    };
    const auto iconName = QStringLiteral("triggerSplitIcon_%1").arg(rowIndex);
    const auto deltaName = QStringLiteral("checkpointSplitDelta_%1").arg(rowIndex);
    const auto labelsVisible = [&] {
        const auto *icon = findVisual(findVisual, list, iconName);
        const auto *delta = findVisual(findVisual, list, deltaName);
        return icon && icon->isVisible() && delta && delta->isVisible() &&
               delta->property("text").toString() == QStringLiteral("0.000");
    };
    const double time = entry.value(QStringLiteral("timeMs")).toDouble();
    if (!entry.value(QStringLiteral("trigger")).toBool() || time <= 0.0 || time > 1500.0 ||
        entry.value(QStringLiteral("delta")).toString() != QStringLiteral("0.000") ||
        !await(labelsVisible, 1500)) {
        std::cerr << "entry ms " << time << ", delta " << entry.value(QStringLiteral("delta")).toString().toStdString()
                  << ", dock list " << list->width() << 'x' << list->height()
                  << ", visible " << list->isVisible() << ", count " << list->property("count").toInt() << '\n';
        return fail("bad timing, comparison or UI row");
    }
    const auto reached = viewer.previewSplitRows();
    if (reached.size() <= rowIndex + 1 ||
        reached.at(rowIndex + 1).toMap().value(QStringLiteral("label")) != sameTime ||
        reached.at(rowIndex + 1).toMap().value(QStringLiteral("timeMs")).toDouble() != time)
        return fail("equal-time derived rows did not retain their order");
    viewer.setProperty("timeMs", 0);
    Settle(50);
    if (!viewer.previewSplitRows().isEmpty()) return fail("rewind did not clear entries past playhead");
    viewer.setProperty("timeMs", 2000);
    Settle(50);
    if (viewer.previewSplitRows() != reached || !await(labelsVisible, 1500))
        return fail("recrossing did not restore the exact rows and comparison labels");
    viewer.removeComparison();
    if (!await([&] {
        const auto rows = viewer.previewSplitRows();
        return rows.size() == reached.size() && rows.at(rowIndex).toMap().value(QStringLiteral("label")) == name &&
               !rows.at(rowIndex).toMap().contains(QStringLiteral("delta"));
    }, 3000)) return fail("comparison removal did not refresh the visible rows");
    std::cout << "A12 real-run trigger in Splits at " << time
              << " ms, trigger icon, Δ 0.000, stable ties, rewind/recross and comparison removal\n";
    return true;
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
    // (its handles show while the Triggers panel does, or with Edit in the Target panel)
    QMetaObject::invokeMethod(&controller, "editTrigger", Q_ARG(QString, QStringLiteral("box")), Q_ARG(int, index));
    QObject *const layout = window->findChild<QObject *>(QStringLiteral("dockSpace"))
                                    ->property("layout").value<QObject *>();
    QMetaObject::invokeMethod(layout, "setOpen", Q_ARG(QString, QStringLiteral("triggers")), Q_ARG(bool, true));
    Settle(300);
    QQuickItem *const view = window->findChild<QQuickItem *>(QStringLiteral("boxGizmo"));
    QObject *const arrow = window->findChild<QObject *>(QStringLiteral("cuboidMoveHandleX"));
    if (view == nullptr || arrow == nullptr || !view->isVisible())
        return "no race view or no X arrow on the new box";
    // where the camera's projection draws the arrow's head
    QVector3D onScreen;
    QMetaObject::invokeMethod(view, "mapFrom3DScene", Q_RETURN_ARG(QVector3D, onScreen),
                              Q_ARG(QVector3D, arrow->property("scenePosition").value<QVector3D>()));
    if (onScreen.z() < 0 || onScreen.x() < 0 || onScreen.y() < 0 || onScreen.x() > view->width() ||
        onScreen.y() > view->height())
        return "the X arrow is not in the race view";
    const QPointF at = view->mapToScene(QPointF(onScreen.x(), onScreen.y()));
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

int TestAntiTriggerEditor(QQuickWindow *window, QQmlApplicationEngine &engine,
                          forevertas::app::SearchController &controller) {
    using namespace forevertas;
    forevertas::app::DurationDisplay::Instance().setUnit(QStringLiteral("seconds"));
    controller.setSimulationHorizonMs(QStringLiteral("3000"));
    controller.setConditionScript(QStringLiteral("car.speed >= 0"));
    const int box = controller.addTrigger(QStringLiteral("box"), QVector3D(0, 0, 0));
    if (box < 0 || !controller.renameTrigger(
                QStringLiteral("box"), box, QStringLiteral("Pit \"Turn\"\\Side")))
        return std::cerr << "anti-trigger: failed to make the named box fixture\n", 1;
    Settle(200);

    QQmlComponent component(&engine);
    component.setData("import QtQuick\nimport ForeverTAS 1.0\nItem {\n"
                      "  id: harness; required property var controller; width: 290; height: 700\n"
                      "  AntiTriggersEditor { objectName: 'list'; width: 290; controller: harness.controller }\n"
                      "  TriggersPanel { objectName: 'triggers'; x: 300; width: 290; height: 700; controller: harness.controller }\n"
                      "}", QUrl());
    auto *const panel = qobject_cast<QQuickItem *>(component.createWithInitialProperties(
            {{QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller))}}));
    if (!panel) return std::cerr << component.errorString().toStdString() << '\n', 1;
    panel->setParentItem(window->contentItem());
    panel->setZ(1e6);
    window->requestActivate();
    Settle(30);
    // (a Repeater's lines are found among the items shown)
    const std::function<QQuickItem *(QQuickItem *, const QString &)> shown = [&](QQuickItem *in, const QString &name) -> QQuickItem * {
        if (in->objectName() == name) return in;
        for (QQuickItem *const child : in->childItems())
            if (QQuickItem *const found = shown(child, name)) return found;
        return nullptr;
    };
    const auto item = [&](const char *name) { return shown(panel, QString::fromLatin1(name)); };
    const auto fail = [&](const char *why) {
        std::cerr << "anti-trigger list: " << why << "\n" << controller.conditionScript().toStdString() << '\n';
        delete panel;
        return 1;
    };
    // the Triggers panel only places them
    auto *const triggers = item("triggers");
    if (!triggers) return fail("no Triggers panel");
    controller.editTrigger(QStringLiteral("box"), box);
    Settle(200);
    const std::function<bool(QQuickItem *)> uses = [&](QQuickItem *in) {
        const QString name = in->objectName();
        if (name == QStringLiteral("useTriggerButton") || name.startsWith(QStringLiteral("antiTrigger"))) return true;
        const auto children = in->childItems();
        return std::any_of(children.begin(), children.end(), uses);
    };
    if (uses(triggers) || !shown(triggers, QStringLiteral("triggerShapeEditor")))
        return fail("the Triggers panel still sets what a trigger is for, or lost its editor");

    auto *const add = item("addAntiTriggerButton");
    if (!add || !add->isEnabled() || !QMetaObject::invokeMethod(add, "clicked")) return fail("no way to add one");
    Settle(60);
    auto *const menu = panel->findChild<QObject *>(QStringLiteral("antiTriggerMenu"));
    if (!menu || !menu->property("visible").toBool() || menu->property("count").toInt() < 1)
        return fail("adding one offers no boxes and shapes");
    if (!QMetaObject::invokeMethod(menu, "picked", Q_ARG(QString, QStringLiteral("box")), Q_ARG(int, box)))
        return fail("the menu's choice did not fire");
    QMetaObject::invokeMethod(menu, "close");
    Settle(60);
    if (controller.antiTriggers().size() != 1 || controller.conditionRules() != QStringLiteral("car.speed >= 0"))
        return fail("the box chosen was not added on its own");
    // the new one is open: its window
    auto *const window0 = item("antiTriggerWindow_0");
    auto *const from = window0 ? shown(window0, QStringLiteral("minimumTimeField")) : nullptr;
    if (!from || !from->isVisible() || !from->isEnabled()) return fail("no editable window");
    from->forceActiveFocus();
    from->setProperty("text", QStringLiteral("0.50"));
    PressEnter(window);
    Settle(60);
    const auto script = controller.conditionScript();
    const auto compiled = CompileConditionScript(script.toStdString(), {}, controller.conditionTriggers());
    if (!script.startsWith(QStringLiteral("car.speed >= 0\nalways 0.50-3.00:")) ||
        !compiled.program || !compiled.program->HasWindows() ||
        compiled.program->cuda.windows.size() != 1u ||
        compiled.program->cuda.windows.front().fromMs != 500 ||
        compiled.program->cuda.windows.front().toMs != 3000)
        return fail("did not make a full escaped rule without editing the existing one");

    using forevervalidator::experimental::PhysicsSandboxStateView;
    PhysicsSandboxStateView before{}, atStart{}, next{};
    before.car.position = {-100, 0, 0};
    atStart.car.position = {100, 0, 0};
    next.car.position = {-100, 0, 0};
    before.timeMs = 490;
    atStart.timeMs = 500;
    next.timeMs = 510;
    ConditionWindowState state;
    if (!compiled.program->Tick(before, atStart, {}, state) ||
        compiled.program->Tick(atStart, next, {}, state) ||
        compiled.program->Met(state))
        return fail("the rule included motion before the window, or missed a crossing inside it");
    // an impossible window is explained, and not stored
    from->forceActiveFocus();
    from->setProperty("text", QStringLiteral("9.00"));
    PressEnter(window);
    Settle(60);
    auto *const problem = item("antiTriggerWindowProblem");
    if (controller.conditionScript() != script || !problem || !problem->isVisible())
        return fail("an impossible window was stored, or refused without a word");
    from->forceActiveFocus();
    from->setProperty("text", QStringLiteral("0.50"));
    PressEnter(window);
    Settle(60);
    if (controller.conditionScript() != script || problem->isVisible()) return fail("the window corrected is still refused");

    // off, on, gone
    auto *const enabled = item("antiTriggerEnabled_0");
    if (!enabled || !QMetaObject::invokeMethod(enabled, "click")) return fail("no switch");
    Settle(30);
    if (controller.antiTriggers().value(0).toMap().value(QStringLiteral("enabled")).toBool() ||
        enabled->property("checked").toBool() ||
        CompileConditionScript(controller.conditionScript().toStdString(), {}, controller.conditionTriggers()).program->HasWindows())
        return fail("its switch did not turn it off");
    QMetaObject::invokeMethod(enabled, "click");
    Settle(30);
    if (controller.conditionScript() != script) return fail("its switch did not turn it on as it was");
    auto *const remove = item("removeAntiTrigger_0");
    if (!remove || !QMetaObject::invokeMethod(remove, "click")) return fail("no way to remove it");
    Settle(30);
    if (controller.conditionScript() != QStringLiteral("car.speed >= 0") || item("antiTriggerRow_0"))
        return fail("removing it did not leave the rules alone");
    delete panel;
    std::cout << "anti-trigger list: added from the map's triggers, window 500..3000 ms, escaped name, "
                 "refused window explained, switched off and on, removed\n";
    return 0;
}

int TestSteeringInsertionHoldFields(QQuickWindow *window, QQmlApplicationEngine &engine) {
    forevertas::app::DurationDisplay::Instance().setUnit(QStringLiteral("seconds"));
    QQmlComponent component(&engine);
    component.setData(R"QML(
import QtQuick
import ForeverTAS 1.0

InputInsertionSettings {
    id: harness
    width: 360
    property int edits: 0
    settings: ({ steerEnabled: "true", steerMaxHoldMs: "200",
                 steerMinCount: "1", steerMaxCount: "2",
                 minTimeMs: "100", maxTimeMs: "1500" })
    updateSetting: (name, value) => {
        ++harness.edits
        const next = Object.assign({}, settings)
        next[name] = value
        settings = next
    }
}
)QML", QUrl());
    auto *const panel = qobject_cast<QQuickItem *>(component.create());
    if (!panel) return std::cerr << component.errorString().toStdString(), 1;
    panel->setParentItem(window->contentItem());
    panel->setHeight(panel->implicitHeight());
    panel->setZ(1e6);
    window->requestActivate();
    Settle(30);

    auto *const low = panel->findChild<QQuickItem *>(QStringLiteral("steeringInsertionMinimumHoldField"));
    auto *const high = panel->findChild<QQuickItem *>(QStringLiteral("steeringInsertionMaximumHoldField"));
    const auto textOf = [](QQuickItem *field) { return field->property("text").toString(); };
    const auto fail = [&](const char *why) {
        std::cerr << "steering hold fields: " << why << '\n';
        delete panel;
        return 1;
    };
    if (!low || !high || !low->isVisible() || !high->isVisible())
        return fail("missing steering range fields");
    low->forceActiveFocus();
    if (textOf(low) != QStringLiteral("0.00 s"))
        return fail("an old setup did not show a zero-second duration");
    const auto stored = [&](const char *key) {
        const QVariant value = panel->property("settings");
        const QString name = QString::fromLatin1(key);
        return (value.metaType() == QMetaType::fromType<QJSValue>()
                ? value.value<QJSValue>().property(name).toVariant()
                : value.toMap().value(name)).toString();
    };
    const auto enter = [&](QQuickItem *field, const QString &duration) {
        field->forceActiveFocus();
        QKeyEvent select(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
        QCoreApplication::sendEvent(window, &select);
        for (const QChar ch : duration) {
            QKeyEvent key(QEvent::KeyPress, ch.unicode(), Qt::NoModifier, QString(ch));
            QCoreApplication::sendEvent(window, &key);
        }
        if (textOf(field) != duration) return false;
        PressEnter(window);
        return true;
    };
    if (!enter(low, QStringLiteral("0.03")) || stored("steerMinHoldMs") != QStringLiteral("30") ||
        stored("steerMaxHoldMs") != QStringLiteral("200"))
        return fail("saving the lower hold did not address its own millisecond value");
    if (!enter(high, QStringLiteral("0.05")) || stored("steerMaxHoldMs") != QStringLiteral("50") ||
        stored("steerMinHoldMs") != QStringLiteral("30") || panel->property("edits").toInt() != 2)
        return fail("saving the upper hold changed the other end or repeated an edit");
    panel->setProperty("running", true);
    Settle(20);
    if (low->isEnabled() || high->isEnabled())
        return fail("running search left the range edit enabled");
    delete panel;
    std::cout << "native steering hold fields: legacy zero, independent 30/50 ms edits and running lock\n";
    return 0;
}

int TestNumericExpressions(QQuickWindow *window, QQmlApplicationEngine &engine) {
    auto &steering = forevertas::app::SteeringDisplay::Instance();
    steering.setUnit(QStringLiteral("native"));
    auto &duration = forevertas::app::DurationDisplay::Instance();
    duration.setUnit(QStringLiteral("seconds"));

    // Real controls from the same packaged QML module. Deliberately hold
    // the pass owner's acknowledgment until *after* Enter and focus-out.
    QQmlComponent component(&engine);
    component.setData(R"QML(
import QtQuick
import ForeverTAS 1.0

Item {
    id: harness
    width: 390
    height: 630
    property int steerEdits: 0
    property string storedSteer: "-0.25"
    property string proposedSteer: ""
    property int timeEdits: 0
    property string storedTime: "1000"
    property int sliderEdits: 0
    property string storedSlider: "1"
    property string proposedSlider: ""
    Item { objectName: "leave"; width: 1; height: 1 }
    ExistingEventPerturbationSettings {
        width: parent.width
        settings: ({ steerMode: "delta", steerDeltaMin: harness.storedSteer, steerDeltaMax: "1",
                     minCount: "1", maxCount: "2", maxTimeShiftMs: "20" })
        updateSetting: (name, value) => {
            if (name === "steerDeltaMin") {
                ++harness.steerEdits
                harness.proposedSteer = value
            }
        }
    }
    WindowTimeField {
        y: 460; width: 180; height: 32
        fieldObjectName: "mathDuration"
        value: harness.storedTime
        onEdited: value => {
            ++harness.timeEdits
            harness.storedTime = value
        }
    }
    SliderValueField {
        y: 510; width: 180; height: 32
        objectName: "mathSlider"
        integer: true; from: 0; to: 10
        value: harness.storedSlider
        onEdited: value => {
            ++harness.sliderEdits
            harness.proposedSlider = value
        }
    }
}
)QML", QUrl());
    auto *const harness = qobject_cast<QQuickItem *>(component.create());
    if (!harness) return std::cerr << component.errorString().toStdString(), 1;
    harness->setParentItem(window->contentItem());
    harness->setZ(1e6);
    window->requestActivate();
    Settle(30);

    const auto item = [harness](const char *name) {
        return harness->findChild<QQuickItem *>(QString::fromLatin1(name));
    };
    auto *const low = item("perturbationDeltaMinimumField");
    auto *const time = item("mathDuration");
    auto *const slider = item("mathSlider");
    auto *const leave = item("leave");
    const auto fail = [&](const char *reason) {
        std::cerr << "numeric expressions: " << reason << '\n';
        delete harness;
        return 1;
    };
    if (!low || !time || !slider || !leave) return fail("missing native controls");

    const auto textOf = [](QQuickItem *field) { return field->property("text").toString(); };
    const auto send = [window](int key, Qt::KeyboardModifiers modifiers, const QString &text) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
        QCoreApplication::sendEvent(window, &event);
    };
    const auto type = [&](QQuickItem *field, const QString &input) {
        field->forceActiveFocus();
        if (!field->hasActiveFocus()) return false;
        send(Qt::Key_A, Qt::ControlModifier, {});
        QString seen;
        for (const QChar ch : input) {
            seen += ch;
            send(ch.toUpper().unicode(), Qt::NoModifier, QString(ch));
            if (textOf(field) != seen) {
                std::cerr << "typed \"" << seen.toStdString() << "\" but field shows \""
                          << textOf(field).toStdString() << "\"\n";
                return false;
            }
        }
        return true;
    };
    const auto blur = [&]() { leave->forceActiveFocus(); };
    const auto stored = [harness](const char *name) { return harness->property(name).toString(); };
    const auto edits = [harness](const char *name) { return harness->property(name).toInt(); };

    if (!type(low, QStringLiteral("-65536/2")) || edits("steerEdits") != 0)
        return fail("typing changed the pass before Enter");
    PressEnter(window);
    if (textOf(low) != QStringLiteral("-32768") ||
        stored("proposedSteer") != QStringLiteral("-0.5") ||
        stored("storedSteer") != QStringLiteral("-0.25") || edits("steerEdits") != 1)
        return fail("Enter did not translate native steering into normalized storage");
    blur();
    if (textOf(low) != QStringLiteral("-32768") || edits("steerEdits") != 1)
        return fail("blur reverted a calculation before the pass owner saved it");
    harness->setProperty("storedSteer", stored("proposedSteer"));
    if (!type(low, QStringLiteral("1/0"))) return fail("division draft not editable");
    PressEnter(window);
    if (textOf(low) != QStringLiteral("-32768") || !low->property("validationFailed").toBool() ||
        edits("steerEdits") != 1)
        return fail("divide by zero changed steering or failed to explain rejection");

    if (!type(time, QStringLiteral("(1.2+.3)")) || edits("timeEdits") != 0)
        return fail("time draft reverted while typing");
    blur();
    if (stored("storedTime") != QStringLiteral("1500") || edits("timeEdits") != 1)
        return fail("focus-out did not calculate in seconds");
    if (!type(time, QStringLiteral("1.020+0.006"))) return fail("off-tick draft not editable");
    blur();
    if (stored("storedTime") != QStringLiteral("1500") || edits("timeEdits") != 1 ||
        !time->property("validationFailed").toBool())
        return fail("off-tick calculation changed the saved time");
    if (!type(time, QStringLiteral("1:02.30"))) return fail("ordinary clock draft not editable");
    PressEnter(window);
    if (stored("storedTime") != QStringLiteral("62300") || edits("timeEdits") != 2)
        return fail("ordinary clock entry changed");
    blur();
    duration.setUnit(QStringLiteral("ms"));
    if (!type(time, QStringLiteral("250*2"))) return fail("milliseconds draft not editable");
    PressEnter(window);
    if (stored("storedTime") != QStringLiteral("500") || edits("timeEdits") != 3)
        return fail("milliseconds were interpreted as seconds");
    blur();
    duration.setUnit(QStringLiteral("clock"));
    if (!type(time, QStringLiteral("120/2"))) return fail("clock calculation not editable");
    PressEnter(window);
    if (stored("storedTime") != QStringLiteral("60000") || edits("timeEdits") != 4)
        return fail("clock arithmetic did not use seconds");

    if (!type(slider, QStringLiteral("1+2/4")) || edits("sliderEdits") != 0)
        return fail("slider draft changed storage while typing");
    blur();
    if (textOf(slider) != QStringLiteral("2") ||
        stored("proposedSlider") != QStringLiteral("2") || edits("sliderEdits") != 1)
        return fail("integer slider did not round and commit once on blur");
    harness->setProperty("storedSlider", stored("proposedSlider"));
    if (!type(slider, QStringLiteral("5*3"))) return fail("out-of-range slider draft not editable");
    PressEnter(window);
    if (edits("sliderEdits") != 1 || !slider->property("validationFailed").toBool())
        return fail("slider accepted calculation outside its usual limits");
    blur();
    if (textOf(slider) != QStringLiteral("2"))
        return fail("invalid slider draft still shown after blur");

    // A French keyboard's decimal comma, typed key by key: read as the point
    // on any system. "1,000" is one on a French system and refused on an
    // English one, where it could be a thousand.
    const QLocale before;
    harness->setProperty("storedSteer", QStringLiteral("-0.5"));
    slider->setProperty("integer", false);
    for (const QLocale::Language language : {QLocale::French, QLocale::English}) {
        const bool french = language == QLocale::French;
        QLocale::setDefault(QLocale(language));
        const int steered = edits("steerEdits"), timed = edits("timeEdits"), slid = edits("sliderEdits");
        if (!type(low, QStringLiteral("-8192,0*2")))
            return fail("a steering field dropped the decimal comma");
        PressEnter(window);
        if (stored("proposedSteer") != QStringLiteral("-0.25") || edits("steerEdits") != steered + 1)
            return fail("a steering field misread the decimal comma");
        blur();
        harness->setProperty("storedSteer", QStringLiteral("-0.25"));   // (kept, then changed back)
        harness->setProperty("storedSteer", QStringLiteral("-0.5"));
        harness->setProperty("storedTime", QStringLiteral("1000"));
        if (!type(time, QStringLiteral("1,5+2"))) return fail("a time field dropped the decimal comma");
        PressEnter(window);
        if (stored("storedTime") != QStringLiteral("3500") || edits("timeEdits") != timed + 1)
            return fail("a time field misread the decimal comma");
        blur();
        harness->setProperty("storedSlider", QStringLiteral("2"));
        if (!type(slider, QStringLiteral("3,75"))) return fail("a slider field dropped the decimal comma");
        PressEnter(window);
        if (stored("proposedSlider") != QStringLiteral("3.75") || edits("sliderEdits") != slid + 1)
            return fail("a slider field misread the decimal comma");
        blur();
        harness->setProperty("storedSlider", QStringLiteral("3.75"));
        if (!type(slider, QStringLiteral("1,000"))) return fail("a slider field dropped the comma of 1,000");
        PressEnter(window);
        if (french ? stored("proposedSlider") != QStringLiteral("1")
                   : edits("sliderEdits") != slid + 1 || !slider->property("validationFailed").toBool())
            return fail("1,000 was not read as this system writes it");
        blur();
        harness->setProperty("storedSlider", QStringLiteral("2"));
    }
    QLocale::setDefault(before);
    delete harness;
    std::cout << "native numeric fields: steering conversion, delayed persistence, invalid reversion, "
                 "seconds/ms/clock, former clock grammar, and exact slider range/rounding\n";
    return 0;
}

}  // namespace

int TestResultTableColumns(QQuickWindow *window, QQmlApplicationEngine &engine) {
    auto &prefs = forevertas::app::AppPreferences::Instance();
    const QString key = QStringLiteral("resultColumns/v1/native-results-layout");
    const QVariant previous = prefs.uiSetting(key, QStringLiteral("{}"));
    prefs.setUiSetting(key, QStringLiteral("{}"));
    QQmlComponent component(&engine);
    component.setData("import QtQuick\nimport \"" +
                      QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                                          QStringLiteral("/ForeverTAS/qml")).toString().toUtf8() +
                      "\"\nResultTable { width: 220; tableId: \"native-results-layout\";"
                      " property int copiedSource: -10; onCopyRequested: row => copiedSource = row }",
                      QUrl());
    const auto makeTable = [&](const QString &scoreLabel) -> QQuickItem * {
        auto *const item = qobject_cast<QQuickItem *>(component.create());
        if (!item) {
            std::cerr << component.errorString().toStdString() << '\n';
            return nullptr;
        }
        item->setParentItem(window->contentItem());
        item->setPosition(QPointF(90, 100));
        item->setZ(100000.0);
        const QVariantList columns{
            QVariantMap{{"label", scoreLabel}, {"kind", "number"}, {"better", "lower"}, {"objective", 0}},
            QVariantMap{{"label", "At"}, {"kind", "time"}, {"better", "lower"}},
        };
        QVariantList samples;
        for (int i = 0; i < 6; ++i) {
            samples.push_back(QVariantMap{
                {"columns", columns}, {"restart", i}, {"elapsedMs", i * 311}, {"attempts", i * 800},
                {"metrics", QVariantList{100.0 - i, 5200 + 300 * i}},
                {"objectiveScores", QVariantList{100.0 - i}},
                {"at", 1765000000000.0 + i * 60000.0},
            });
        }
        item->setProperty("rows", samples);
        Settle(100);
        return item;
    };
    const auto fail = [](const char *why) { std::cerr << why << '\n'; return 1; };
    const auto find = [](const auto &self, QQuickItem *item, const QString &name) -> QQuickItem * {
        if (!item) return nullptr;
        if (item->objectName() == name) return item;
        for (QQuickItem *child : item->childItems()) {
            if (auto *const match = self(self, child, name)) return match;
        }
        return nullptr;
    };
    const auto centre = [](QQuickItem *item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
    };
    const auto order = [](QQuickItem *item) {
        QQmlExpression ids(qmlContext(item), item, QStringLiteral("displayColumns.map(c => c.id).join(',')"));
        return ids.evaluate().toString().split(QLatin1Char(','), Qt::SkipEmptyParts);
    };
    auto *item = makeTable(QStringLiteral("Pose error"));
    if (!item) return 1;
    auto *const viewport = find(find, item, QStringLiteral("resultTableViewport"));
    auto *const bar = find(find, item, QStringLiteral("resultTableHorizontalScrollBar"));
    auto *const copy = find(find, item, QStringLiteral("resultCopyButton"));
    auto *const score = find(find, item, QStringLiteral("resultHeader_m0"));
    auto *const time = find(find, item, QStringLiteral("resultHeader_m1"));
    if (!viewport || !bar || !copy || !score || !time)
        return fail("overflow, Copy, or the real score/At headers are missing");
    if (!bar->isVisible() || !bar->property("active").toBool() ||
        !item->property("overflowing").toBool() || bar->y() < viewport->height())
        return fail("overflow did not show a stationary bar below the rows without a hover");
    const QPointF copyPosition = centre(copy);
    viewport->setProperty("contentX", viewport->property("contentWidth").toDouble() - viewport->width());
    Settle();
    if (viewport->property("contentX").toDouble() <= 0.0 || centre(copy) != copyPosition)
        return fail("scrolling moved the pinned Copy button");
    Click(window, copyPosition);
    Settle();
    if (item->property("copiedSource").toInt() != 5)
        return fail("Copy did not reach the originally best row at the right scroll edge");
    viewport->setProperty("contentX", 0);
    Settle();
    const QPointF leftOfScore = score->mapToScene(QPointF(2, score->height() / 2));
    Drag(window, centre(time), leftOfScore);
    if (order(item).mid(0, 2) != QStringList{QStringLiteral("m1"), QStringLiteral("m0")} ||
        !item->property("sortColumn").toString().isEmpty())
        return fail("a real header drag did not move At before score without sorting");
    auto *const movedScore = find(find, item, QStringLiteral("resultHeader_m0"));
    Click(window, centre(movedScore));
    Settle();
    if (item->property("sortColumn").toString() != QStringLiteral("m0") ||
        item->property("sortAscending").toBool())
        return fail("normal header click no longer sorts by the same semantic metric");

    const QPointF where = centre(movedScore);
    for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, where, where, window->mapToGlobal(where), Qt::RightButton,
                          type == QEvent::MouseButtonPress ? Qt::RightButton : Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &event);
    }
    Settle();
    auto *const menu = item->findChild<QObject *>(QStringLiteral("resultColumnMenu"));
    if (!menu) return fail("no column visibility menu");
    QQmlExpression menuScore(qmlContext(menu), menu,
                             QStringLiteral("itemAt(0)"));
    const QVariant entry = menuScore.evaluate();
    auto *const hideScore = qobject_cast<QQuickItem *>(entry.canConvert<QJSValue>()
                ? entry.value<QJSValue>().toQObject() : entry.value<QObject *>());
    if (!menu->property("opened").toBool() || !hideScore ||
        hideScore->objectName() != QStringLiteral("toggleResultColumn_m0"))
        return fail("header right-click did not present a column visibility menu");
    Click(window, centre(hideScore));
    Settle();
    if (order(item).contains(QStringLiteral("m0")) || order(item).value(0) != QStringLiteral("m1"))
        return fail("choosing a menu item did not hide only that column");
    delete item;

    item = makeTable(QStringLiteral("Pose error"));
    if (!item) return 1;
    if (order(item).contains(QStringLiteral("m0")) || order(item).value(0) != QStringLiteral("m1"))
        return fail("a fresh results table lost saved order or visibility");
    auto *other = makeTable(QStringLiteral("Speed"));
    if (!other) return 1;
    if (!order(other).contains(QStringLiteral("m0")))
        return fail("a hidden Pose score also hid Speed because both have the m0 position");
    other->setProperty("tableId", QStringLiteral("native-separate-results-layout"));
    Settle();
    if (order(other).value(0) != QStringLiteral("m0"))
        return fail("a separate table inherited the saved order");
    delete other;
    item->setWidth(1000);
    Settle();
    auto *const fittingBar = find(find, item, QStringLiteral("resultTableHorizontalScrollBar"));
    if (!fittingBar || fittingBar->isVisible() || item->property("overflowing").toBool())
        return fail("a fitting results table still displayed a scrollbar");
    prefs.setUiSetting(key, QStringLiteral("{}"));
    Settle();
    if (!order(item).contains(QStringLiteral("m0")) || order(item).value(0) != QStringLiteral("m0"))
        return fail("resetting the layout did not restore the default columns");
    delete item;
    prefs.setUiSetting(key, previous);
    std::cout << "Results columns: native drag, sort, right-click, saved layout, overflow and pinned Copy passed\n";
    return 0;
}

int TestTriggerMeasureNarrow(QQuickWindow *window, QQmlApplicationEngine &engine,
                             forevertas::app::SearchController &controller,
                             forevertas::viewer::RaceViewerController &viewer) {
    controller.setEvaluationTargetId(QStringLiteral("volume-entry-time"));
    QQmlComponent component(&engine);
    component.loadUrl(QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                        QStringLiteral("/ForeverTAS/qml/settings/VolumeEntryEvaluationSettings.qml")));
    auto *const panel = qobject_cast<QQuickItem *>(component.createWithInitialProperties(
            {{QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller))},
             {QStringLiteral("viewer"), QVariant::fromValue(static_cast<QObject *>(&viewer))}}));
    if (!panel) {
        std::cerr << component.errorString().toStdString() << '\n';
        return 1;
    }
    panel->setParentItem(window->contentItem());
    panel->setPosition(QPointF(90, 100));
    panel->setZ(100000.0);
    panel->setWidth(280);
    window->requestActivate();
    Settle(100);
    const auto find = [](const auto &self, QQuickItem *item, const QString &name) -> QQuickItem * {
        if (item->objectName() == name) return item;
        for (auto *child : item->childItems()) {
            if (auto *const found = self(self, child, name)) return found;
        }
        return nullptr;
    };
    const auto get = [&](const char *name) { return find(find, panel, QString::fromLatin1(name)); };
    const auto fail = [](const char *why) { std::cerr << why << '\n'; return 1; };
    auto *const strip = get("shapeMeasureCombo");
    auto *const earliest = get("shapeMeasureCombo_time");
    auto *const fastest = get("shapeMeasureCombo_speed");
    if (!strip || !earliest || !fastest) return fail("missing Trigger Measure controls");
    for (auto *const button : {earliest, fastest}) {
        const QRectF box = button->mapRectToItem(panel, button->boundingRect());
        auto *const text = button->property("contentItem").value<QQuickItem *>();
        if (!button->isVisible() || box.x() < -0.5 || box.right() > 280.5 ||
            !text || text->width() + 0.5 < text->implicitWidth()) {
            std::cerr << "at 280px, " << button->objectName().toStdString()
                      << " occupies x=" << box.x() << ".." << box.right() << " and its caption has "
                      << (text ? text->width() : 0.0) << " / " << (text ? text->implicitWidth() : 0.0)
                      << " pixels; clipped\n";
            return 1;
        }
    }
    const auto pick = [&](QQuickItem *button, const QString &choice) {
        Click(window, button->mapToScene(QPointF(button->width() / 2, button->height() / 2)));
        Settle();
        return controller.evaluationTargetSettings().value(QStringLiteral("measure")).toString() == choice;
    };
    if (!pick(fastest, QStringLiteral("speed")) || !pick(earliest, QStringLiteral("time")))
        return fail("a Measure choice was not taken");
    delete panel;
    std::cout << "Trigger Measure: full labels at 280 px, both choices\n";
    return 0;
}

int TestWeightedTargetHelp(QQmlApplicationEngine &engine, forevertas::app::SearchController &controller) {
    controller.setEvaluationTargetId(QStringLiteral("scripted-target"));
    const QString draft = QStringLiteral("min car.x");
    controller.setEvaluationTargetSetting(QStringLiteral("script"), draft);
    QQmlComponent component(&engine);
    component.setData(R"QML(
import QtQuick
import QtQuick.Window
import ForeverTAS
Window {
    id: view
    width: 280
    height: 410
    visible: true
    required property var search
    ScriptedTargetEvaluationSettings {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        controller: view.search
    }
})QML", QUrl());
    std::unique_ptr<QObject> object(component.createWithInitialProperties({
        {QStringLiteral("search"), QVariant::fromValue(static_cast<QObject *>(&controller))}
    }));
    auto *window = qobject_cast<QQuickWindow *>(object.get());
    if (!window) return std::cerr << component.errorString().toStdString() << std::endl, 1;
    auto *button = window->findChild<QQuickItem *>("weightedTargetHelpButton");
    if (!button) return std::cerr << "Custom target Weights help missing" << std::endl, 1;
    window->requestActivate();
    Settle(120);
    const auto at = button->mapToScene(QPointF(button->width() * 0.5, button->height() * 0.5));
    Click(window, at);
    Settle(120);
    auto &manual = forevertas::app::ManualCatalog::Instance();
    const int block = manual.blockOf(QStringLiteral("weighted-combinations"));
    if (!manual.shown() || manual.chapter() != QStringLiteral("targets") || block < 0 ||
        manual.targetBlock() != block ||
        controller.evaluationTargetSettings().value(QStringLiteral("script")).toString() != draft) {
        return std::cerr << "Weights help missed its manual section or changed the user's draft" << std::endl, 1;
    }
    manual.setShown(false);
    std::cout << "Custom target Weights button opens exact recipe and preserves draft" << std::endl;
    return 0;
}

// Keys pressed in the race view on AZERTY and Russian keyboards, as Qt
// reports them: what the key types, and its place.
int TestKeyboardLayouts(QQuickWindow *window) {
    auto *const viewport = window->findChild<QQuickItem *>(QStringLiteral("raceViewport"));
    auto *const race = window->findChild<QQuickItem *>(QStringLiteral("manualInputFocus"));
    auto *const controls = qobject_cast<forevertas::viewer::RaceControls *>(
            window->findChild<QObject *>(QStringLiteral("raceControls")));
    QObject *const preferences = window->findChild<QObject *>(QStringLiteral("preferencesDialog"));
    if (!viewport || !race || !controls || !preferences) return std::cerr << "no race view\n", 1;
    const auto fail = [&](const char *reason) {
        std::cerr << "keyboard layouts: " << reason << '\n';
        controls->resetAll();
        return 1;
    };
    window->requestActivate();
    Settle(30);
    controls->resetAll();
    // `place`: the key's PC scan code
    const auto key = [&](QEvent::Type type, int code, int place, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
#if defined(Q_OS_WIN)
        const quint32 scan = static_cast<quint32>(place);
#else
        const quint32 scan = static_cast<quint32>(place) + 8u;
#endif
        QKeyEvent event(type, code, modifiers, scan, 0, 0);
        QCoreApplication::sendEvent(window, &event);
        return event.isAccepted();
    };
    // what the last key opened
    const auto closeOpened = [&] {
        for (const char *const name : {"goToPopup", "localCommandPalette"}) {
            QObject *const popup = window->findChild<QObject *>(QString::fromLatin1(name));
            if (popup == nullptr || !popup->property("visible").toBool()) continue;
            QMetaObject::invokeMethod(popup, "close");
            Settle(250);
        }
        race->forceActiveFocus();
    };
    const auto tap = [&](int code, int place, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        closeOpened();
        const bool taken = key(QEvent::KeyPress, code, place, modifiers);
        key(QEvent::KeyRelease, code, place, modifiers);
        return taken;
    };
    const auto bind = [&](const char *action, const QVariant &binding) {
        controls->setBinding(QString::fromLatin1(action), 0, binding);
    };
    const auto shown = [&](int code) {
        return controls->bindingText(QVariantMap{{"key", code}, {"modifiers", 0}});
    };
    const auto lettered = [](char16_t letter) { return static_cast<int>(letter); };
    race->forceActiveFocus();
    if (!race->hasActiveFocus()) return fail("the race view took no focus");

    // the cameras are on AZERTY's & é " and è, which type numbers with Shift
    viewport->setProperty("freeCamera", false);
    if (tap(Qt::Key_Ampersand, 8, Qt::ShiftModifier) || viewport->property("freeCamera").toBool())
        return fail("Shift+7 of a QWERTY keyboard moved the camera");
    if (!tap(Qt::Key_Ampersand, 2) || !tap(Qt::Key_Eacute, 3) || !tap(Qt::Key_QuoteDbl, 4))
        return fail("AZERTY's 1, 2 and 3 are not the car's cameras");
    if (!tap(Qt::Key_Egrave, 8) || !viewport->property("freeCamera").toBool())
        return fail("AZERTY's 7 is not the free camera");

    // Russian letters move the free camera from the places of W A S D
    if (!key(QEvent::KeyPress, lettered(u'\u0426'), 17) || !viewport->property("freeMoveForward").toBool())
        return fail("the free camera does not move with a Russian keyboard's W");
    key(QEvent::KeyRelease, lettered(u'\u0426'), 17);
    if (viewport->property("freeMoveForward").toBool()) return fail("the free camera did not stop");
    viewport->setProperty("freeCamera", false);

    // the race's keys, by place where the letter is not a Latin one
    int asked = 0, command = 0;
    const auto asking = QObject::connect(controls, &forevertas::viewer::RaceControls::goToRequested, [&asked] { ++asked; });
    const auto commanding =
            QObject::connect(controls, &forevertas::viewer::RaceControls::commandFieldRequested, [&command] { ++command; });
    const auto disconnected = qScopeGuard([&] {
        QObject::disconnect(asking);
        QObject::disconnect(commanding);
    });
    bind("goTo", QVariantMap{{"key", int(Qt::Key_R)}, {"modifiers", 0}});
    if (!tap(lettered(u'\u041a'), 19) || asked != 1) return fail("a Russian keyboard's R is not R");
    if (tap(lettered(u'\u0415'), 20) || asked != 1) return fail("a Russian keyboard's T is R");
    if (!tap(Qt::Key_R, 24) || asked != 2) return fail("a Latin key was read by its place");
    // the command field's key, taken before the race view
    controls->setProperty("commandKeysEnabled", true);
    bind("commandPalette", QVariantMap{{"key", int(Qt::Key_J)}, {"modifiers", 0}});
    if (!tap(lettered(u'\u041e'), 36) || command != 1)
        return fail("a Russian keyboard's J does not open the command field");
    controls->setProperty("commandKeysEnabled", false);
    // a key bound as it is typed keeps what it does, on the row of numbers too
    bind("goTo", QVariantMap{{"key", int(Qt::Key_Eacute)}, {"modifiers", 0}});
    if (!tap(Qt::Key_Eacute, 3) || asked != 3) return fail("a bound é was taken as the camera's 2");
    bind("goTo", QVariantMap{{"key", lettered(u'\u041a')}, {"modifiers", 0}});
    if (!tap(lettered(u'\u041a'), 19) || asked != 4) return fail("a saved Russian key no longer works");

    // picked in the preferences on a Russian keyboard: the Latin key at its place
    closeOpened();
    preferences->setProperty("section", 0);
    QMetaObject::invokeMethod(preferences, "open");
    Settle(300);
    const std::function<QQuickItem *(QQuickItem *)> pickButton = [&](QQuickItem *item) -> QQuickItem * {
        if (item->objectName() == QStringLiteral("key_goTo_0")) return item;
        for (QQuickItem *const child : item->childItems()) {
            if (QQuickItem *const found = pickButton(child)) return found;
        }
        return nullptr;
    };
    QQuickItem *const button = pickButton(window->contentItem());
    if (button == nullptr || !QMetaObject::invokeMethod(button, "click")) return fail("no key to pick in the preferences");
    key(QEvent::KeyPress, lettered(u'\u0428'), 23);
    const QVariantMap picked = controls->property("bindings").toMap().value("goTo").toList().value(0).toMap();
    QMetaObject::invokeMethod(preferences, "close");
    if (picked.value("key").toInt() != Qt::Key_I) return fail("a key picked on a Russian keyboard is not its Latin key");

    if (shown(Qt::Key_Eacute) != QStringLiteral("\u00c9") || shown(lettered(u'\u041a')) != QStringLiteral("\u041a") ||
        shown(Qt::Key_Dead_Circumflex) != QStringLiteral("^") || shown(Qt::Key_R) != QStringLiteral("R") ||
        shown(Qt::Key_Pause).startsWith(QLatin1Char('#')) || shown(Qt::Key_Menu).startsWith(QLatin1Char('#')))
        return fail("a key is shown by its number");
    controls->resetAll();
    std::cout << "keyboard layouts: AZERTY cameras, Russian race keys, key names\n";
    return 0;
}

int TestTrajectoryWindow(QQuickWindow *window, forevertas::viewer::RaceViewerController &viewer,
                         const QString &packs, const QString &replay) {
    using namespace forevertas::viewer;
    auto &prefs = forevertas::app::AppPreferences::Instance();
    const auto oldDuration = prefs.trajectoryTailMs();
    const auto oldPacks = prefs.packsDirectory();
    struct Restore {
        forevertas::app::AppPreferences &prefs;
        int ms;
        QString packs;
        ~Restore() { prefs.setTrajectoryTailMs(ms); prefs.setPacksDirectory(packs); }
    } restore{prefs, oldDuration, oldPacks};
    prefs.setTrajectoryTailMs(0);
    prefs.setPacksDirectory(packs);
    viewer.loadMap(packs, replay);
    QElapsedTimer load;
    load.start();
    while (!(viewer.loaded() && viewer.runCount() > 0) && load.elapsed() < 20000)
        Settle(50);
    if (!viewer.loaded()) return std::cerr << "trajectory test map did not load\n", 1;
    std::vector<forevertas::SearchTimelineFrame> frames(401);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        frames[i].timeMs = static_cast<std::int64_t>(i) * 10;
        frames[i].positionX = 512.0f + static_cast<float>(i) * 0.1f;
        frames[i].positionY = 10.0f;
        frames[i].positionZ = 512.0f;
        frames[i].rotationW = 1.0f;
    }
    viewer.addSearchRun(packs, replay, frames);
    viewer.setSelectedRunId("best");
    viewer.setAttemptLines({{{1, 2, 3}, {2, 2, 3}, {3, 2, 3}}}, {QColor(Qt::yellow)});
    viewer.addSearchImprovement(packs, replay, frames, QStringLiteral("optimized-cpu"), 1u, 1u, 1u);
    Settle(250);
    const auto findGeometry = [&](const QString &id) -> RaceGeometry * {
        for (const auto &row : viewer.trajectoryPaths()) {
            const auto path = row.toMap();
            if (path.value("visualId").toString() == id)
                return qobject_cast<RaceGeometry *>(path.value("geometry").value<QObject *>());
        }
        return nullptr;
    };
    auto *best = findGeometry(QStringLiteral("trajectory:best"));
    auto *attempts = findGeometry(QStringLiteral("trajectory:attempts"));
    auto *improvement = findGeometry(QStringLiteral("trajectory:improvements:latest"));
    if (!best || !attempts || !improvement) return std::cerr << "missing real trajectory geometry\n", 1;
    const auto bytes = best->vertexData();
    const auto indices = best->indexData();
    const auto validateVertices = [](RaceGeometry *mesh, float first, float last) {
        const auto vertices = mesh->vertexData();
        if (mesh->stride() != static_cast<int>(sizeof(TrajectoryVertex)) || vertices.isEmpty() ||
            vertices.size() % sizeof(TrajectoryVertex) != 0) return false;
        TrajectoryVertex start{}, end{};
        std::memcpy(&start, vertices.constData(), sizeof start);
        std::memcpy(&end, vertices.constData() + vertices.size() - sizeof end, sizeof end);
        return std::abs(start.seconds - first) < 1e-6f && std::abs(end.seconds - last) < 1e-6f;
    };
    if (!validateVertices(best, 0.0f, 4.0f) || !validateVertices(attempts, 0.01f, 0.03f) ||
        !validateVertices(improvement, 0.0f, 4.0f) ||
        bytes.size() != 400 * 8 * static_cast<int>(sizeof(TrajectoryVertex)) ||
        indices.size() != 400 * 36 * static_cast<int>(sizeof(std::uint32_t)))
        return std::cerr << "trajectory mesh lost per-vertex time or indexed topology\n", 1;

    const auto findModel = [&](const char *name) -> QQuick3DObject * {
        auto *repeater = window->findChild<QObject *>(QString::fromLatin1(name));
        const int count = repeater ? repeater->property("count").toInt() : 0;
        // Repeater3D may keep old QObject children after removing them
        // from the scene. Bindings on those objects are no longer live.
        for (int i = 0; i < count; ++i) {
            QQuick3DObject *obj = nullptr;
            if (QMetaObject::invokeMethod(repeater, "objectAt",
                                          Q_RETURN_ARG(QQuick3DObject *, obj), Q_ARG(int, i)) &&
                obj && obj->property("geometry").value<QObject *>() == best) return obj;
        }
        return nullptr;
    };
    const auto fullPath = [&](const char *name) {
        auto *model = findModel(name);
        const QQmlListReference materials(model, "materials");
        return model && !model->property("trailingWindowActive").toBool() &&
               materials.count() == 1 && materials.at(0)->objectName() != "trajectoryWindowMaterial";
    };
    if (!fullPath("sceneTrajectoryRows") || !fullPath("throughTrajectoryRows"))
        return std::cerr << "full path is not the default in both trajectory passes" << std::endl, 1;
    auto *slider = window->findChild<QQuickItem *>("trajectoryTailDurationSlider");
    if (!slider) return std::cerr << "trajectory control missing under Graphics overlays\n", 1;
    slider->setProperty("value", 1.5);
    QMetaObject::invokeMethod(slider, "moved");
    Settle();
    if (prefs.trajectoryTailMs() != 1500) return std::cerr << "trajectory control did not set 1.5 seconds\n", 1;

    int geometryChanges = 0;
    QObject observer;
    QObject::connect(best, &QQuick3DGeometry::geometryChanged, &observer,
                     [&geometryChanges] { ++geometryChanges; });
    const auto correctBounds = [&](qint64 seek, double start, double end) {
        viewer.setTimeMs(seek);
        Settle(60);
        for (const auto *name : {"sceneTrajectoryRows", "throughTrajectoryRows"}) {
            auto *model = findModel(name);
            if (!model || !model->property("trailingWindowActive").toBool()) {
                std::cerr << "trajectory window mode disabled in " << name << " at " << seek << std::endl;
                return false;
            }
            QQmlListReference materials(model, "materials");
            const auto *mat = materials.count() == 1 ? materials.at(0) : nullptr;
            const auto lo = mat ? mat->property("clipStart").toDouble() : 0.0;
            const auto hi = mat ? mat->property("clipEnd").toDouble() : 0.0;
            if (!mat || mat->objectName() != "trajectoryWindowMaterial" ||
                std::abs(lo - start) > 1e-6 || std::abs(hi - end) > 1e-6) {
                std::cerr << "trajectory clip bounds at " << seek << ": " << lo << ".." << hi
                          << " expected " << start << ".." << end << ", playhead " << viewer.presentationTimeMs() << '\n';
                return false;
            }
        }
        if (geometryChanges || best->vertexData() != bytes || best->indexData() != indices) {
            std::cerr << "seek changed geometry " << geometryChanges << " time(s)\n";
            return false;
        }
        return true;
    };
    if (!correctBounds(2600, 1.1, 2.6) || !correctBounds(600, -0.9, 0.6) ||
        !correctBounds(3980, 2.48, 3.98) || !correctBounds(0, -1.5, 0.0))
        return std::cerr << "seek/wrap did not move both clip ranges without rebuilding geometry\n", 1;
    prefs.setTrajectoryTailMs(0);
    Settle();
    if (!fullPath("sceneTrajectoryRows") || !fullPath("throughTrajectoryRows") ||
        geometryChanges || best->vertexData() != bytes || best->indexData() != indices)
        return std::cerr << "disabling the trail window did not restore existing full geometry\n", 1;
    std::cout << "Trajectory trail: default full, real setting, timed tubes/attempts/improvements, both depth paths, rewind and loop seek, no mesh upload\n";
    return 0;
}

int TestVoiceGraphicsView(QQuickWindow *window, forevertas::app::TabManager &tabs,
                          const QString &packs, const QString &replay, bool wireframe) {
    using namespace forevertas;
    auto fail=[](const char *why) { std::cerr << "Typed Graphics: " << why << '\n'; return 1; };
    auto wait=[](const auto &done, int max=12000) {
        QElapsedTimer clock; clock.start();
        while (!done() && clock.elapsed()<max) Settle(25);
        return done();
    };
    auto *tab=tabs.current();
    auto &view=*tab->viewer();
    auto &ctl=*tab->controller();
    auto &prefs=app::AppPreferences::Instance();
    const QString key=wireframe ? "texturedWireframe" : "simplifiedGameCar";
    const QString other=wireframe ? "simplifiedGameCar" : "texturedWireframe";
    const auto desiredMode=wireframe ? QStringLiteral("module") : QStringLiteral("simplified");

    app::LocalControl control(tabs);
    window->setProperty("localControl",QVariant::fromValue(static_cast<QObject *>(&control)));
    const auto reset=qScopeGuard([&]{
        app::SetVoiceUnderstanding({});
        window->setProperty("localControl",QVariant::fromValue(static_cast<QObject *>(nullptr)));
    });
    auto *edits=window->findChild<app::EditHistory *>("editHistory");
    auto *dock=window->findChild<QQuickItem *>("dockSpace");
    if (!edits || !dock) return fail("no native history or graphics panel");
    control.bindHistory(edits);
    const QVariant graphicsId=QStringLiteral("graphics");
    QMetaObject::invokeMethod(dock,"setOpen",Q_ARG(QVariant,graphicsId),Q_ARG(QVariant,QVariant(true)));
    QMetaObject::invokeMethod(dock,"selectShownPanel",Q_ARG(QVariant,graphicsId));
    prefs.setUiSetting(key,false);
    prefs.setPacksDirectory(packs);
    ctl.setReplayPath(replay);
    view.loadMap(packs,replay);
    window->setProperty("renderMode",desiredMode);
    const auto ready=[&]{return control.property(wireframe ? "voiceInGameWireframeReady" : "voiceSimplifiedRealCarReady").toBool();};
    const auto wrongReady=[&]{return control.property(wireframe ? "voiceSimplifiedRealCarReady" : "voiceInGameWireframeReady").toBool();};
    if (!wait([&]{return view.loaded() && ready() && !wrongReady();},wireframe ? 70000 : 16000))
        return fail("real renderer did not expose readiness");
    const char *checkName=wireframe ? "texturedWireframeCheckBox" : "simplifiedGameCarCheckBox";
    auto *check=window->findChild<QQuickItem *>(checkName);
    if (!check || !check->isVisible() || !check->isEnabled()) return fail("no actual enabled Graphics checkbox");
    auto *module=window->findChild<QObject *>("moduleRenderView");
    if (!module) return fail("no native render object");
    const auto flag=[&](const QString &field){return prefs.uiSetting(field,false).toBool();};
    const bool otherFlag=flag(other), gameCar=window->property("moduleGameCar").toBool();
    const auto state=[&](bool on) {
        const auto actual=wireframe ? module->property("showTrackWireframe") : window->property("simplifiedCarShown");
        return actual.isValid() && actual.toBool()==on && check->property("checked").toBool()==on &&
               window->property(key.toLatin1().constData()).toBool()==on && flag(key)==on &&
               flag(other)==otherFlag && window->property("moduleGameCar").toBool()==gameCar &&
               window->property("renderMode").toString()==desiredMode;
    };
    QString cap=wireframe ? "setup.ingame_wireframe_v1" : "setup.simplified_real_car_v1";
    QJsonObject args{{"enabled",true}};
    bool denied=false, contextOk=false;
    app::RegisterLocalVoiceCodec();
    app::SetVoiceUnderstanding([&](const QJsonObject &req){
        const auto context=req.value("context").toObject();
        contextOk=context.value(wireframe?"ingame_wireframe_ready_v1":"simplified_real_car_ready_v1").isBool() &&
                  context.value(wireframe?"ingame_wireframe_ready_v1":"simplified_real_car_ready_v1").toBool()==ready();
        QJsonObject answer{{"kind","program"},{"steps",QJsonArray{QJsonObject{{"capability",cap},{"args",args}}}},
            {"interface",req.value("interface")},{"id",req.value("id")},{"context_revision",req.value("context_revision")}};
        const auto checked=app::CheckVoiceAnswer(answer,req,req.value("context_revision").toInteger(),app::AppAnswerRules());
        denied=!checked.ok;
        if (denied) {
            answer["kind"]="refuse";
            answer["reason"]=checked.problem;
            answer.remove("steps");
        }
        return answer;
    });
    QString message;
    const auto submit=[&](const QString &ticket={}) {
        const auto result=control.submit(ticket.isEmpty()?control.begin():ticket,"Apply Graphics test setting.");
        message=result.value("message").toString();
        return result.value("status").toString();
    };
    const auto runSerial=ctl.searchSerial();
    const auto scenario=view.localScenarioLoadSerial();
    const auto setup=ctl.setup()->values();
    const auto run=view.selectedRunId();
    edits->flush();
    const auto n=edits->recordedSteps();
    if (!state(false) || submit()!="ok" || denied || !contextOk || !state(true) ||
        edits->recordedSteps()!=n+1 || !edits->undo() || !state(false) || !edits->redo() || !state(true))
        return fail("one exact preference write and Undo/Redo did not reach QML and its backing renderer");
    if (submit()!="ok" || edits->recordedSteps()!=n+1 || !state(true))
        return fail("idempotent request created another history entry");
    args={{"enabled","false"}};
    if (submit()=="ok" || !denied || !state(true)) return fail("string-as-bool was not refused");
    args={{"enabled",false},{"render_mode","neutral"}};
    if (submit()=="ok" || !denied || !state(true)) return fail("unexpected argument was not refused");
    args={{"enabled",false}};
    const auto beforeMouse=control.begin();
    if (!QMetaObject::invokeMethod(check,"click") || !state(false) ||
        !QMetaObject::invokeMethod(check,"click") || !state(true) || submit(beforeMouse)=="ok" || !state(true))
        return fail("manual bool ABA let stale voice change the Graphics setting");
    if (edits->undo() || !state(true)) return fail("Undo clobbered an independent human edit");
    const auto restoreMode=[&] {
        window->setProperty("renderMode",desiredMode);
        return wait([&]{return ready();},wireframe ? 70000 : 16000);
    };
    window->setProperty("renderMode",QStringLiteral("neutral"));
    if (!wait([&]{return !ready();}) || submit()=="ok" || !flag(key) || !restoreMode())
        return fail("unsafe write when another renderer is active");
    const auto beforeMode=control.begin();
    window->setProperty("renderMode",QStringLiteral("neutral"));
    if (!wait([&]{return !ready();}) || !restoreMode() || submit(beforeMode)=="ok" || !state(true))
        return fail("old request survived switching away and back");
    if (submit()!="ok" || !state(false) || ctl.running() || ctl.searchSerial()!=runSerial ||
        ctl.setup()->values()!=setup || view.selectedRunId()!=run || view.localScenarioLoadSerial()!=scenario)
        return fail("fresh off failed or the setting touched search/race state");
    prefs.reload();
    if (!state(false)) return fail("did not preserve the persisted Graphics value");
    if (!wireframe) {
        cap="setup.condition";
        const QString original=QStringLiteral("  car.position.y > -100\n\n");
        ctl.setConditionScript(original);
        edits->flush();
        QString expected=original;
        for (const QString &expr : {QStringLiteral("once 0.20-0.22: iterations = 2"),
                                   QStringLiteral("always 0.20-0.22: time_since(last_improvement.time) < 0.75"),
                                   QStringLiteral("once 0.20-0.22: time_since(last_restart.time) >= 0.75")}) {
            args={{"expr",expr}};
            const auto prior=expected;
            if (!expected.endsWith(u'\n')) expected+=u'\n';
            expected+=expr;
            if (submit()!="ok" || ctl.conditionScript()!=expected ||
                !edits->undo() || ctl.conditionScript()!=prior ||
                !edits->redo() || ctl.conditionScript()!=expected)
                { std::cerr << message.toStdString() << '\n'; return fail("existing Conditions capability did not do a precise native clock/ordinal append"); }
            const auto count=edits->recordedSteps();
            if (submit()!="ok" || ctl.conditionScript()!=expected || edits->recordedSteps()!=count)
                return fail("duplicate condition created another window or Undo edge");
        }
        QStringList full;
        for (int i=1;i<=16;++i) full<<QStringLiteral("once %1-%1: iterations >= 0").arg(i);
        ctl.setConditionScript(full.join(u'\n'));
        edits->flush();
        const auto fullBefore=ctl.conditionScript();
        const auto fullHistory=edits->recordedSteps();
        args={{"expr","always 17-17: time_since(last_restart.time) > 0.75"}};
        if (submit()=="ok" || !message.contains("at most 16") || ctl.conditionScript()!=fullBefore ||
            edits->recordedSteps()!=fullHistory || ctl.searchSerial()!=runSerial || ctl.running())
            return fail("the merged script's 16-window cap did not refuse without changes");
        std::cout << "Existing setup.condition clock/ordinal Always/Once: exact append, Undo/Redo, no duplicate,"
                     " no launch, rejected 17th window without touching the 16 existing.\n";
    }
    std::cout << "Typed Graphics " << key.toStdString()
              << ": actual UI/renderer and saved preference, exact undo/redo, no-op,"
                 " malformed/extra args, human ABA, wrong/stale view, no search mutation\n";
    return 0;
}

int TestSimplifiedGameCar(QQuickWindow *window, forevertas::viewer::RaceViewerController &viewer,
                          const QString &packs, const QString &replay, bool expectCar, bool saved) {
    const auto fail = [](const char *why) {
        std::cerr << "Simplified exterior car: " << why << '\n';
        return 1;
    };
    const auto waitFor = [](const auto &done) {
        QElapsedTimer timer;
        timer.start();
        while (!done() && timer.elapsed() < 20000) Settle(25);
        return done();
    };
    const auto &library = forevertas::viewer::LoadedRenderModule();
    if (!library.flatMaps() || (library.flatMapCreateWithVehicle != nullptr) != expectCar)
        return fail("wrong module fixture");
    viewer.loadMap(packs, replay);
    auto *flat = window->findChild<QObject *>("flatMapData");
    if (!flat || !waitFor([&] { return viewer.loaded() && viewer.runCount() > 0 &&
                                        !flat->property("meshes").toList().isEmpty(); })) {
        std::cerr << "map loaded=" << viewer.loaded() << " runs=" << viewer.runCount()
                  << " status=" << viewer.statusText().toStdString() << " flat="
                  << (flat ? flat->property("error").toString().toStdString() : "missing") << '\n';
        return fail("no actual map geometry");
    }
    auto *selected = window->findChild<QObject *>("selectedRunCarRoot");
    auto *car = selected ? selected->findChild<QObject *>("simplifiedGameCar") : nullptr;
    if (!car || !selected->property("visible").toBool()) return fail("no selected car");
    const auto modelAt = [](QObject *repeater, int index) -> QObject * {
        QQuick3DObject *model = nullptr;
        return repeater && QMetaObject::invokeMethod(repeater, "objectAt",
                                                    Q_RETURN_ARG(QQuick3DObject *, model), Q_ARG(int, index))
                ? model : nullptr;
    };
    const auto vehicle = flat->property("vehicleMeshes").toList();
    const auto world = flat->property("meshes").toList();
    auto *graphics = window->findChild<QQuickItem *>("graphicsInspector");
    auto *dock = window->findChild<QQuickItem *>("dockSpace");
    auto *toggle = graphics ? graphics->findChild<QQuickItem *>("simplifiedGameCarCheckBox") : nullptr;
    if (!dock || !toggle) return fail("missing Graphics real-car checkbox");
    const QVariant graphicsId = QStringLiteral("graphics");
    QMetaObject::invokeMethod(dock, "setOpen", Q_ARG(QVariant, graphicsId), Q_ARG(QVariant, QVariant(true)));
    QMetaObject::invokeMethod(dock, "selectShownPanel", Q_ARG(QVariant, graphicsId));
    Settle(250);
    auto &prefs = forevertas::app::AppPreferences::Instance();
    const auto pref = [&] { return prefs.uiSetting("simplifiedGameCar", false).toBool(); };
    // Repeater3D may retain removed QObject children. Inspect its live delegate list,
    // just as the renderer does, rather than finding retired Model objects.
    auto *ellipsoids = selected->findChild<QObject *>("selectedRunCarEllipsoids");
    if (!ellipsoids) return fail("no collision-shape repeater");
    const auto bubbleModel = [&](const char *name) -> QObject * {
        auto *body = modelAt(ellipsoids, 0);
        return body ? body->findChild<QObject *>(QString::fromLatin1(name)) : nullptr;
    };
    const auto bubbles = [&] { return bubbleModel("selectedRunCarFilledModel") != nullptr; };
    const bool gameCar = window->property("moduleGameCar").toBool();
    const auto state = [&](bool requested) {
        const bool exterior = requested && expectCar;
        return window->property("renderMode").toString() == QLatin1String("simplified") &&
               window->property("simplifiedGameCar").toBool() == requested && pref() == requested &&
               window->property("moduleGameCar").toBool() == gameCar &&
               toggle->property("checked").toBool() == exterior &&
               window->property("simplifiedCarShown").toBool() == exterior &&
               car->property("count").toInt() == (exterior ? vehicle.size() : 0) &&
               (exterior ? ellipsoids->property("count").toInt() == 0 : bubbles());
    };
    if (!toggle->isVisible() || toggle->isEnabled() != expectCar || !waitFor([&] { return state(saved); }))
        return fail("bad initial preference, mesh readiness, or bubble fallback");
    const auto click = [&](bool on) {
        const bool ok = toggle->isEnabled() && QMetaObject::invokeMethod(toggle, "click") &&
                        waitFor([&] { return state(on) && flat->property("vehicleMeshes").toList() == vehicle; });
        if (!ok) {
            std::cerr << "toggle requested=" << on << " checked=" << toggle->property("checked").toBool()
                      << " saved=" << pref() << " real=" << window->property("simplifiedCarShown").toBool()
                      << " meshCount=" << car->property("count").toInt() << " expectedMeshes=" << vehicle.size()
                      << " hasBubble=" << bubbles() << " mode=" << window->property("renderMode").toString().toStdString()
                      << " stableMeshes=" << (flat->property("vehicleMeshes").toList() == vehicle) << '\n';
        }
        return ok;
    };
    if (expectCar) {
        if (saved && !click(false)) return fail("could not disable saved real-car preference");
        if (!click(true) || !click(false) || !click(true))
            return fail("the actual checkbox did not toggle and save the exact car representation");
    }
    if (expectCar == vehicle.isEmpty() || window->property("simplifiedCarShown").toBool() != expectCar ||
        car->property("count").toInt() != vehicle.size())
        return fail("wrong selected car representation");
    if (expectCar) {
        for (int i = 0; i < vehicle.size(); ++i) {
            const auto row = vehicle[i].toMap();
            auto *model = modelAt(car, i);
            auto *mesh = row.value("geometry").value<QObject *>();
            if (!model || !mesh || model->property("geometry").value<QObject *>() != mesh ||
                world.contains(vehicle[i]))
                return fail("car entered world/water batches or did not use car geometry");
        }
        if (bubbleModel("selectedRunCarFilledModel"))
            return fail("old bubble also instantiated");
    } else if (!bubbleModel("selectedRunCarFilledModel")) {
        return fail("older render module lost its collision-shape fallback");
    }
    if (const auto output = qEnvironmentVariable("FOREVERTAS_SIMPLIFIED_CAR_QA_IMAGE"); !output.isEmpty()) {
        window->setVisibility(QWindow::Windowed);
        window->resize(1440, 840);
        Settle(100);
        auto *viewport = window->findChild<QQuickItem *>("raceViewport");
        auto *view = window->findChild<QQuickItem *>("rasterMapView");
        if (!viewport || !view) return fail("no viewport for optional capture");
        viewport->setProperty("orbitYaw", 36.0);
        viewport->setProperty("orbitPitch", -18.0);
        QQmlContext ctx(qmlContext(window));
        ctx.setContextProperty("captureCarFocus", viewer.carPosition() + QVector3D(0, 0.45f, 0));
        QQmlExpression focus(&ctx, viewport, QStringLiteral("focusCuboid(captureCarFocus,Qt.vector3d(6,3,7))"));
        focus.evaluate();
        Settle(250);
        if (focus.hasError()) return fail("could not frame the car");
        if (expectCar && qEnvironmentVariableIntValue("FOREVERTAS_SIMPLIFIED_CAR_QA_FRAME_TIMES") == 1) {
            // Fixed-camera readback, not gameplay FPS: request a fresh raster
            // capture and time its completion in both representations.
            const auto timeCapture = [&]() -> double {
                QElapsedTimer clock;
                clock.start();
                const auto shot = view->grabToImage(QSize(960, 540));
                if (!shot) return -1.0;
                QEventLoop wait;
                QTimer deadline;
                deadline.setSingleShot(true);
                QObject::connect(shot.data(), &QQuickItemGrabResult::ready, &wait, &QEventLoop::quit);
                QObject::connect(&deadline, &QTimer::timeout, &wait, &QEventLoop::quit);
                if (shot->image().isNull()) {
                    deadline.start(5000);
                    wait.exec();
                }
                return shot->image().isNull() ? -1.0 : clock.nsecsElapsed() / 1000000.0;
            };
            const auto sample = [&](const char *name, bool on) {
                if (!state(on) && !click(on)) return false;
                for (int i = 0; i < 2; ++i) if (timeCapture() < 0.0) return false;
                std::vector<double> times;
                for (int i = 0; i < 8; ++i) {
                    const double ms = timeCapture();
                    if (ms < 0.0) return false;
                    times.push_back(ms);
                }
                std::sort(times.begin(), times.end());
                std::cout << "Simplified raster readback " << name << ": " << times.size()
                          << " frames 960x540, min/median/max "
                          << times.front() << "/" << (times[3] + times[4]) / 2.0
                          << "/" << times.back() << " ms\n";
                return true;
            };
            if (!sample("collision", false) || !sample("exterior", true) ||
                !sample("restored", false) || !click(true))
                return fail("could not complete the bounded timing capture");
        }
        const auto offImage = qEnvironmentVariable("FOREVERTAS_SIMPLIFIED_CAR_QA_OFF_IMAGE");
        if (expectCar && !offImage.isEmpty()) {
            if (!click(false)) return fail("could not disable the exterior for the before capture");
            Settle(250);
            if (!window->grabWindow().save(offImage) || !click(true))
                return fail("could not capture the bubble and restore the exterior");
            Settle(250);
        }
        if (!window->grabWindow().save(output)) return fail("could not capture the car");
    }
    const QString styleId = QStringLiteral("car:") + viewer.selectedRunStyleId();
    if (expectCar) {
        viewer.setVisualStyle(styleId, QStringLiteral("opacity"), 0.4);
        viewer.setVisualStyle(styleId, QStringLiteral("throughBlocks"), true);
        Settle(50);
        bool hasStyledOverlay = false;
        for (auto *run : window->findChildren<QObject *>("throughRunCarRoot")) {
            if (!run->property("visible").toBool()) continue;
            auto *model = modelAt(run->findChild<QObject *>("simplifiedGameCar"), 0);
            QQmlListReference paint(model, "materials");
            if (paint.count() == 1 && std::abs(paint.at(0)->property("opacity").toDouble() - 0.4) < 1e-5)
                hasStyledOverlay = true;
        }
        if (selected->property("visible").toBool() || !hasStyledOverlay)
            return fail("through-block overlay lost the real geometry or the layer opacity");
        viewer.setVisualStyle(styleId, QStringLiteral("throughBlocks"), false);
        viewer.setVisualStyle(styleId, QStringLiteral("opacity"), 1.0);
        Settle();
    }
    viewer.loadComparison(replay);
    if (!waitFor([&] { return viewer.localSettledComparisonSerial().has_value() && viewer.runCount() > 1; }))
        return fail("comparison could not load");
    bool hasComparisonMesh = false;
    for (auto *run : window->findChildren<QObject *>("runCarRoot")) {
        auto *repeater = run->findChild<QObject *>("simplifiedGameCar");
        auto *m = modelAt(repeater, 0);
        if (m && m->property("geometry").value<QObject *>() == vehicle.value(0).toMap().value("geometry").value<QObject *>())
            hasComparisonMesh = true;
    }
    if (hasComparisonMesh != expectCar) return fail("comparison did not share the selected car mesh");
    viewer.setPresentationTime(2000.0);
    Settle();
    if (selected->property("position").value<QVector3D>() != viewer.carPosition() ||
        selected->property("rotation").value<QQuaternion>() != viewer.carRotation() ||
        flat->property("vehicleMeshes").toList() != vehicle)
        return fail("seeking did not move the car without reloading geometry");
    for (const auto *mode : {"wireframe", "collision", "simplified"}) {
        window->setProperty("renderMode", QString::fromLatin1(mode));
        Settle();
        const bool exterior = expectCar && QByteArray(mode) == "simplified";
        if (window->property("simplifiedCarShown").toBool() != exterior ||
            car->property("count").toInt() != (exterior ? vehicle.size() : 0) ||
            toggle->isVisible() != (QByteArray(mode) == "simplified") || pref() != (expectCar || saved) ||
            window->property("moduleGameCar").toBool() != gameCar ||
            (!exterior && !bubbleModel("selectedRunCarWireModel")))
            return fail("diagnostic render modes did not retain the old shape");
    }
    std::cout << "Simplified exterior car: " << (expectCar ? "real shared geometry" : "legacy bubble fallback")
              << ", world/water separation, layers, comparison, seek, Collision/Wireframe preserved\n";
    return 0;
}

int TestTexturedWireframe(QQuickWindow *window, forevertas::viewer::RaceViewerController &viewer,
                          const QString &packs, const QString &replay, bool inGame) {
    const auto fail = [](const char *why) {
        std::cerr << "Wireframe overlay: " << why << '\n';
        return 1;
    };
    const auto waitFor = [](const auto &done, int limit = 20000) {
        QElapsedTimer clock;
        clock.start();
        while (!done() && clock.elapsed() < limit) Settle(25);
        return done();
    };
    if (window->property("texturedWireframe").toBool() || viewer.wireframeShown())
        return fail("fresh profile should not allocate or show a wire overlay");
    window->setVisibility(QWindow::Windowed);
    window->resize(1440, 840);
    viewer.loadMap(packs, replay);
    auto *flat = window->findChild<QObject *>("flatMapData");
    if (!flat || !waitFor([&] { return viewer.loaded() && !flat->property("meshes").toList().isEmpty(); }))
        return fail("no textured map loaded");
    auto *viewport = window->findChild<QQuickItem *>("raceViewport");
    auto *raster = window->findChild<QQuickItem *>("rasterMapView");
    auto *graphic = window->findChild<QObject *>("graphicsInspector");
    auto *check = graphic ? graphic->findChild<QQuickItem *>("texturedWireframeCheckBox") : nullptr;
    auto *overlay = window->findChild<QObject *>("texturedTrackWireModel");
    auto *standalone = window->findChild<QObject *>("trackWireModel");
    auto *module = window->findChild<QObject *>("moduleRenderView");
    if (!viewport || !raster || !check || !overlay || !standalone || !module)
        return fail("missing viewport, module, overlay, or Graphics control");
    const bool native = inGame && module->property("trackWireframeAvailable").toBool();
    bool hasExpectation = false;
    const int expectedNative = qEnvironmentVariableIntValue("FOREVERTAS_EXPECT_NATIVE_WIRE", &hasExpectation);
    if (hasExpectation && native != (expectedNative != 0))
        return fail("loaded a different wireframe route than required");
    viewport->setProperty("orbitYaw", 24.0);
    // Keep the native witness centred on the track rather than animated
    // sponsor boards, so the exact off/restored check is meaningful.
    viewport->setProperty("orbitPitch", native ? -53.0 : -27.0);
    QQmlContext ctx(qmlContext(window));
    QVector3D captureTarget = viewer.carPosition() + QVector3D(0, 0.4f, 4);
    QVector3D captureSize(27, 8, 27);
    // FOREVERTAS_WIRE_QA_MOVING_MS: the first moving block, where it is then
    bool movingShown = false;
    const int movingMs = qEnvironmentVariableIntValue("FOREVERTAS_WIRE_QA_MOVING_MS", &movingShown);
    if (movingShown) {
        const QVariantList parts = viewer.movingTrackParts();
        if (parts.isEmpty()) return fail("the map has no moving blocks");
        viewer.setTimeMs(movingMs);
        Settle(300);
        const QVariantMap part = parts.front().toMap();
        auto *const geometry = qobject_cast<QQuick3DGeometry *>(part.value("wire").value<QObject *>());
        auto *const place = qobject_cast<forevertas::viewer::MovingBlockPlace *>(part.value("place").value<QObject *>());
        if (!geometry || !place) return fail("a moving block without its wire");
        captureTarget = place->map((geometry->boundsMin() + geometry->boundsMax()) * 0.5f);
        captureSize = (geometry->boundsMax() - geometry->boundsMin()) * 1.6f + QVector3D(8, 8, 8);
    }
    ctx.setContextProperty("wireCaptureTarget", captureTarget);
    ctx.setContextProperty("wireCaptureSize", captureSize);
    QQmlExpression focus(&ctx, viewport, QStringLiteral("focusCuboid(wireCaptureTarget,wireCaptureSize)"));
    focus.evaluate();
    if (focus.hasError()) return fail("camera did not frame the track area");
    const auto mode = inGame ? QStringLiteral("module") : QStringLiteral("simplified");
    window->setProperty("renderMode", mode);
    if (inGame && !waitFor([&] { return window->property("moduleMapShown").toBool(); }, 70000))
        return fail("In-game render module did not produce a frame");
    Settle(350);
    const auto grab = [&]() {
        const auto result = raster->grabToImage();
        if (!result || !waitFor([&] { return !result->image().isNull(); }, 6000)) return QImage();
        return result->image().convertToFormat(QImage::Format_RGBA8888);
    };
    const auto prefix = qEnvironmentVariable("FOREVERTAS_WIRE_QA_IMAGE_PREFIX");
    const auto save = [&](const QImage &frame, const QString &suffix) {
        return !frame.isNull() && (prefix.isEmpty() || frame.save(prefix + suffix + ".png"));
    };
    const auto before = grab();
    if (!save(before, "-off")) return fail("could not capture the original textured view");
    if (!check->isEnabled() || !QMetaObject::invokeMethod(check, "click"))
        return fail("could not activate the actual checkbox");
    auto *wire = viewer.trackWireGeometry();
    if (native) {
        // In-game draws the same collision wire itself, not the 3D view's
        if (!wire || !waitFor([&] { return module->property("showTrackWireframe").toBool() &&
                                           viewer.wireframeShown() && !wire->indexData().isEmpty() &&
                                           !overlay->property("visible").toBool(); }))
            return fail("In-game did not take over the collision wire");
    } else {
        if (!wire || !waitFor([&] { return viewer.wireframeShown() && !wire->indexData().isEmpty(); }))
            return fail("no indexed collision-edge geometry for fallback");
        if (!overlay->property("visible").toBool() || overlay->property("geometry").value<QObject *>() != wire ||
            module->property("showTrackWireframe").toBool())
            return fail("fallback was missing or also enabled the native route");
    }
    if (!window->property("texturedWireframe").toBool() ||
        window->property("renderMode").toString() != mode || standalone->property("visible").toBool())
        return fail("overlay changed the selected render mode");
    Settle(250);
    const auto with = grab();
    if (!save(with, "-on") || with.size() != before.size())
        return fail("could not capture the selected wireframe layer over textures");
    std::size_t changed = 0u, strong = 0u;
    for (int y = 0; y < before.height(); ++y) {
        for (int x = 0; x < before.width(); ++x) {
            const auto *off = before.constScanLine(y) + 4 * x;
            const auto *on = with.constScanLine(y) + 4 * x;
            changed += std::memcmp(off, on, 4u) != 0;
            strong += std::max({std::abs(int(off[0]) - int(on[0])),
                                std::abs(int(off[1]) - int(on[1])),
                                std::abs(int(off[2]) - int(on[2]))}) >= 32;
        }
    }
    const auto pixels = static_cast<std::size_t>(before.width()) * before.height();
    // A native blend/resolve can shift untouched-looking surfaces by an
    // eight-bit level. Bound visible coverage by RGB contrast, not by
    // any-channel quantization; the restored frame still has to be exact.
    if (changed < 40u || (native ? strong < 40u || 10u * strong > 6u * pixels : 4u * changed > pixels))
        return std::cerr << "Wireframe overlay: unexpected image difference " << changed << '/' << pixels
                         << " with " << strong << " strongly changed\n", 1;
    if (!QMetaObject::invokeMethod(check, "click")) return fail("could not turn the overlay off");
    Settle(250);
    const auto after = grab();
    if (!save(after, "-restored") || before != after || overlay->property("visible").toBool() ||
        viewer.wireframeShown() || module->property("showTrackWireframe").toBool() ||
        window->property("renderMode").toString() != mode)
        return fail("turning the overlay off did not restore the exact original textured pixels");
    // Selecting the standalone diagnostic still draws the same collision geometry.
    const auto originalEdges = wire->indexData();
    window->setProperty("renderMode", QStringLiteral("wireframe"));
    if (!waitFor([&] { return standalone->property("visible").toBool() &&
                              wire && !wire->indexData().isEmpty(); }) ||
        overlay->property("visible").toBool() ||
        standalone->property("geometry").value<QObject *>() != wire ||
        wire->indexData() != originalEdges ||
        window->property("texturedWireframe").toBool())
        return fail("standalone Wireframe changed");
    Settle(250);
    if (!save(grab(), "-wireframe")) return fail("could not capture the standalone Wireframe view");
    std::cout << (inGame ? "In-game" : "Simplified") << " overlay ("
              << (native ? "drawn by In-game" : "drawn by the 3D view") << "): "
              << changed << '/' << pixels << " pixels changed, " << strong
              << " strongly; byte-exact off/on/off restoration\n";
    return 0;
}

int TestComparisonOffsetControls(QQuickWindow *window, forevertas::viewer::RaceViewerController &viewer,
                                 const QString &packs, const QString &replay) {
    auto &prefs = forevertas::app::AppPreferences::Instance();
    const auto oldTail = prefs.trajectoryTailMs();
    struct Restore {
        forevertas::app::AppPreferences &prefs;
        int ms;
        ~Restore() { prefs.setTrajectoryTailMs(ms); }
    } restore{prefs, oldTail};
    const auto waitFor = [](const auto &done) {
        QElapsedTimer timer;
        timer.start();
        while (!done() && timer.elapsed() < 20000) Settle(30);
        return done();
    };
    viewer.loadMap(packs, replay);
    if (!waitFor([&] { return viewer.loaded() && viewer.runCount() > 0; }))
        return std::cerr << "map required for comparison offset UI" << std::endl, 1;
    auto *graphics = window->findChild<QQuickItem *>("graphicsInspector");
    auto *docks = window->findChild<QQuickItem *>("dockSpace");
    if (!graphics || !docks) return std::cerr << "Graphics panel missing" << std::endl, 1;
    const QVariant graphicsId = QStringLiteral("graphics");
    QMetaObject::invokeMethod(docks, "setOpen", Q_ARG(QVariant, graphicsId), Q_ARG(QVariant, QVariant(true)));
    QMetaObject::invokeMethod(docks, "selectShownPanel", Q_ARG(QVariant, graphicsId));
    Settle(700);
    graphics->setProperty("currentTab", 0);
    auto *field = graphics->findChild<QQuickItem *>("comparisonOffsetField");
    auto *reset = graphics->findChild<QQuickItem *>("resetComparisonOffset");
    if (!field || !reset || field->isVisible())
        return std::cerr << "comparison controls are only for a loaded comparison" << std::endl, 1;
    viewer.loadComparison(replay);
    if (!waitFor([&] { return viewer.localSettledComparisonSerial().has_value(); }))
        return std::cerr << "comparison did not load" << std::endl, 1;
    prefs.setTrajectoryTailMs(1500);
    viewer.setPresentationTime(2007.25);
    Settle(120);
    if (!field->isVisible() || !field->isEnabled() || reset->isEnabled())
        return std::cerr << "comparison controls not ready: Graphics visible " << graphics->isVisible()
                         << ", tab " << graphics->property("currentTab").toInt()
                         << ", field visible " << field->isVisible() << ", enabled " << field->isEnabled()
                         << ", reset enabled " << reset->isEnabled()
                         << ", name " << viewer.comparisonName().toStdString() << std::endl, 1;
    // Typed key by key, as the user would: whole seconds and decimals, with a
    // point or with the comma that many keyboards have on their number pad.
    auto *const leave = window->findChild<QQuickItem *>("manualInputFocus");
    const auto typeOffset = [&](const QString &text) {
        field->forceActiveFocus();
        Settle();
        QKeyEvent selectAll(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
        QCoreApplication::sendEvent(window, &selectAll);
        for (const QChar ch : text) {
            const bool pad = ch == QLatin1Char(',');
            QKeyEvent key(QEvent::KeyPress, ch.unicode(), pad ? Qt::KeypadModifier : Qt::NoModifier, QString(ch));
            QCoreApplication::sendEvent(window, &key);
        }
        const bool typed = field->property("text").toString() == text;
        PressEnter(window);
        Settle(120);
        return typed;
    };
    struct Typed {
        const char *text;
        qint64 offsetMs;
        const char *shown;
    };
    for (const Typed &each : {Typed{"-0.35", -350, "-0.35"}, Typed{"0,35", 350, "0.35"}, Typed{"-0,35", -350, "-0.35"},
                              Typed{"-1.234", -1234, "-1.234"}, Typed{".5", 500, "0.5"}, Typed{"-,01", -10, "-0.01"},
                              Typed{"1", 1000, "1"}}) {
        const bool typed = typeOffset(QString::fromLatin1(each.text));
        const QString committed = field->property("text").toString();
        if (leave) leave->forceActiveFocus();
        Settle();
        if (!typed || viewer.comparisonOffsetMs() != each.offsetMs || committed != QLatin1String(each.shown) ||
            field->property("text").toString() != QLatin1String(each.shown))
            return std::cerr << "typing " << each.text << " as the comparison offset gave " << viewer.comparisonOffsetMs()
                             << " ms, shown as " << committed.toStdString() << " and then "
                             << field->property("text").toString().toStdString()
                             << (typed ? "" : " (a key was refused)") << std::endl, 1;
    }
    typeOffset(QStringLiteral("-2"));
    if (viewer.comparisonOffsetMs() != -2000 || viewer.presentationTimeMs() != 2007.25 || !reset->isEnabled())
        return std::cerr << "typed negative offset did not shift only the comparison: "
                         << viewer.comparisonOffsetMs() << ", playhead " << viewer.presentationTimeMs()
                         << ", text " << field->property("text").toString().toStdString()
                         << ", active " << field->hasActiveFocus() << std::endl, 1;
    QObject *comparisonGeometry = nullptr;
    for (const auto &row : viewer.trajectoryPaths()) {
        const auto path = row.toMap();
        if (path.value("runId") == QStringLiteral("comparison"))
            comparisonGeometry = path.value("geometry").value<QObject *>();
    }
    if (!comparisonGeometry) return std::cerr << "comparison trail geometry missing" << std::endl, 1;
    const auto trailEnd = [&](const char *name) -> double {
        auto *repeater = window->findChild<QObject *>(QString::fromLatin1(name));
        const int count = repeater ? repeater->property("count").toInt() : 0;
        for (int i = 0; i < count; ++i) {
            QQuick3DObject *model = nullptr;
            if (QMetaObject::invokeMethod(repeater, "objectAt",
                                          Q_RETURN_ARG(QQuick3DObject *, model), Q_ARG(int, i)) &&
                model && model->property("geometry").value<QObject *>() == comparisonGeometry) {
                const QQmlListReference materials(model, "materials");
                if (materials.count() == 1) return materials.at(0)->property("clipEnd").toDouble();
            }
        }
        return -999.0;
    };
    for (const auto *name : {"sceneTrajectoryRows", "throughTrajectoryRows"})
        if (std::abs(trailEnd(name) - 4.00725) > 1e-6)
            return std::cerr << "offset comparison's timed path does not follow its ghost: "
                             << name << ' ' << trailEnd(name) << std::endl, 1;
    const auto at = reset->mapToScene(QPointF(reset->width() * 0.5, reset->height() * 0.5));
    Click(window, at);
    Settle(100);
    if (viewer.comparisonOffsetMs() != 0 || reset->isEnabled()) {
        const auto topLeft = graphics->mapToScene({});
        std::cerr << "comparison reset did not restore recorded alignment: "
                  << viewer.comparisonOffsetMs() << ", enabled " << reset->isEnabled()
                  << ", center " << at.x() << ',' << at.y() << ", graphics rect "
                  << topLeft.x() << ',' << topLeft.y() << ' ' << graphics->width() << 'x' << graphics->height()
                  << ", window " << window->width() << 'x' << window->height()
                  << ", reset focus " << reset->hasActiveFocus() << std::endl;
        return 1;
    }
    viewer.removeComparison();
    Settle(45);
    if (field->isVisible()) return std::cerr << "comparison offset controls did not disappear" << std::endl, 1;
    std::cout << "Comparison offset: whole and decimal keyboard edits (point and comma), shifted trail in both depth passes, click Reset" << std::endl;
    return 0;
}

int TestTrajectoryPixelWindow(QQmlApplicationEngine &engine) {
    using namespace forevertas::viewer;
    RaceGeometry geometry;
    QQmlEngine::setObjectOwnership(&geometry, QQmlEngine::CppOwnership);
    QQmlComponent component(&engine);
    component.setData(R"(
import QtQuick
import QtQuick.Window
import QtQuick3D
import ForeverTAS
Window {
    id: view
    width: 480; height: 240; visible: true
    required property var mesh
    property alias left: material.clipStart
    property alias right: material.clipEnd
    View3D {
        anchors.fill: parent
        environment: SceneEnvironment {
            clearColor: "black"
            backgroundMode: SceneEnvironment.Color
            tonemapMode: SceneEnvironment.TonemapModeNone
        }
        camera: eye
        OrthographicCamera { id: eye; z: 100; clipNear: 1; clipFar: 500 }
        Model {
            geometry: view.mesh
            materials: TrajectoryWindowMaterial {
                id: material
                useVertexColor: true
                lineWidth: 3
            }
        }
    }
})", QUrl());
    std::unique_ptr<QObject> object(component.createWithInitialProperties({
        {QStringLiteral("mesh"), QVariant::fromValue(static_cast<QObject *>(&geometry))}
    }));
    auto *window = qobject_cast<QQuickWindow *>(object.get());
    if (!window) return std::cerr << component.errorString().toStdString() << '\n', 1;
    const auto edges = [&](double lo, double hi) {
        window->setProperty("left", lo);
        window->setProperty("right", hi);
        window->requestUpdate();
        Settle(150);
        const auto image = window->grabWindow();
        int left = image.width(), right = -1;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) {
                const auto color = image.pixelColor(x, y);
                if (color.red() > 120 && color.green() < 70 && color.blue() < 70) {
                    left = std::min(left, x); right = std::max(right, x);
                }
            }
        std::cout << "shader interval " << lo << ".." << hi << " seconds: "
                  << left << ".." << right << " red pixels\n";
        return std::pair(left, right);
    };
    const auto vertex = [](float x, float y, float at) {
        return TrajectoryVertex{x, y, 0, 1, 0, 0, 1, at};
    };
    for (const bool lines : {false, true}) {
        TrajectoryMeshBuffers buffer;
        buffer.boundsMin = {-100, -12, 0};
        buffer.boundsMax = {100, 12, 0};
        const auto append = [&](const TrajectoryVertex &v) {
            buffer.vertices.append(reinterpret_cast<const char *>(&v), sizeof(v));
        };
        if (lines) {
            append(vertex(-100, 0, 0));
            append(vertex(100, 0, 4));
        } else {
            for (auto v : {vertex(-100, -12, 0), vertex(100, -12, 4), vertex(100, 12, 4),
                           vertex(-100, -12, 0), vertex(100, 12, 4), vertex(-100, 12, 0)}) append(v);
        }
        geometry.setTrajectoryMesh(std::move(buffer), lines ? QQuick3DGeometry::PrimitiveType::Lines
                                                           : QQuick3DGeometry::PrimitiveType::Triangles);
        const auto [left, right] = edges(0, 4);
        const auto width = right - left;
        if (width < 95) return std::cerr << "full timed geometry did not render\n", 1;
        const auto [midLo, midHi] = edges(1, 3);
        if (std::abs(midLo - (left + width / 4)) > 4 || std::abs(midHi - (left + 3 * width / 4)) > 4)
            return std::cerr << "visible shader segment did not clip both time boundaries\n", 1;
        const auto [rewindLo, rewindHi] = edges(0, 1);
        if (std::abs(rewindLo - left) > 4 || std::abs(rewindHi - (left + width / 4)) > 4 ||
            edges(5, 6).second != -1) return std::cerr << "rewound/finished clip was wrong\n", 1;
    }
    std::cout << "Trajectory shader physically clipped both boundaries on real triangles and colored lines\n";
    return 0;
}

QString FloatingTargetProfile(bool intentionallyOverlaid) {
    using namespace forevertas::app;
    // The reporter's layout, reconstructed from its screenshot (not their
    // profile file). Local coordinates inside DockSpace, approx. ±4 px.
    DockTree tree;
    const auto add = [&](QStringList panels, QRectF rect) {
        const auto current = panels.front();
        return tree.addFloating(DockGroup{{}, panels, current}, rect);
    };
    add({"tases", "graphics", "attempts"}, {8, 8, 520, 646});
    add({"inputs"}, {8, 661, 270, 654});
    add({"base"}, {287, 661, 354, 455});
    add({"speedometer", "gearRevs"}, {287, 1126, 277, 117});
    add({"telemetry"}, {1234, 8, 275, 123});
    add({"camera"}, {1518, 8, 249, 121});
    add({"target", "conditions"}, {1774, 8, 352, 872});
    add({"passes", "search", "liveTas", "triggers"},
        intentionallyOverlaid ? QRectF(1774, 8, 410, 872) : QRectF(2137, 8, 410, 872));
    add({"history", "results"}, {2004, 888, 543, 426});
    const QStringList unavailable{"playback", "code", "race", "splits", "manualDrive", "whiteboard", "help"};
    for (const auto &panel : unavailable) tree.setClosed(panel, true);
    auto json = tree.toJson();
    json["area"] = QJsonArray{8, 8, 2540, 1307};
    return QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact));
}

int TestFloatingTargetStartup(QQuickWindow *window, const QString &mode,
                               forevertas::app::SearchController &controller) {
    using forevertas::app::DockLayoutModel;
    auto *dock = window->findChild<QQuickItem *>("dockSpace");
    auto *target = window->findChild<QQuickItem *>("targetPanel");
    auto *layout = dock ? dock->property("layout").value<DockLayoutModel *>() : nullptr;
    if (!layout || !target) return std::cerr << "No actual Target panel or dock model\n", 1;
    const auto groupMap = [&](const QString &panel) {
        const auto id = layout->groupOf(panel);
        for (const auto &entry : layout->groups()) {
            auto g = entry.toMap();
            if (g.value("id").toString() == id) return g;
        }
        return QVariantMap{};
    };
    const auto rectFrom = [](const QVariantMap &g) {
        return QRectF(g.value("x").toDouble(), g.value("y").toDouble(),
                      g.value("width").toDouble(), g.value("height").toDouble());
    };
    const auto exposed = [&](QString label, bool checkHit) {
        const auto group = groupMap("target");
        const auto rect = rectFrom(group);
        const auto order = group.value("order").toInt();
        const auto area = layout->area();
        if (!layout->isOpen("target") || group.value("current").toString() != "target" ||
            !group.value("floating").toBool() || !target->isVisible() ||
            target->width() < 200 || target->height() < 80 || !area.contains(rect))
            return std::cerr << "Target did not restore as a visible floating control: " << qPrintable(label) << '\n', false;
        int available = 0;
        // Test actual top-of-panel controls, not Qt's inherited visible bit:
        // a higher floating group can cover every button while that bit stays true.
        for (int dy : {22, 38, 56, 76}) {
            for (int dx = 24; dx + 24 < rect.width(); dx += 24) {
                const auto point = target->mapToItem(dock, {static_cast<qreal>(dx), static_cast<qreal>(dy)});
                bool blocked = false;
                for (const auto &entry : layout->groups()) {
                    auto front = entry.toMap();
                    if (front.value("floating").toBool() && front.value("order").toInt() > order &&
                        rectFrom(front).contains(point)) {
                        blocked = true;
                        break;
                    }
                }
                if (!blocked) ++available;
            }
        }
        std::cout << qPrintable(label) << " area " << area.width() << 'x' << area.height() << ", Target "
                  << rect.x() << ',' << rect.y() << ' ' << rect.width() << 'x' << rect.height() << ", z "
                  << order << ", reachable samples " << available << '\n';
        return checkHit ? available > 0 : available == 0;
    };
    const auto clickTarget = [&] {
        auto *grid = target->findChild<QQuickItem *>("evaluationTargetIconRow");
        const auto options = controller.evaluationTargetOptions();
        const auto id = controller.evaluationTargetId() == "point-target"
                ? QStringLiteral("velocity") : QStringLiteral("point-target");
        if (!grid) return false;
        for (qsizetype i = 0; i < options.size(); ++i) {
            if (options[i].toMap().value("id").toString() != id) continue;
            const auto name = QStringLiteral("evaluationTargetIcon%1").arg(i);
            for (auto *item : grid->childItems()) {
                if (item->objectName() != name || !item->isVisible()) continue;
                Click(window, item->mapToScene({item->width()/2, item->height()/2}));
                Settle(120);
                if (controller.evaluationTargetId() == id) return true;
            }
        }
        std::cerr << "A real pointer click did not reach a visible Target tile\n";
        return false;
    };
    if (mode == "--floating-target-overlap") {
        window->resize(2559, 1387);
        Settle(120);
        if (!exposed("intentional overlap", false)) return 1;
        const auto before = rectFrom(groupMap("target"));
        const auto other = rectFrom(groupMap("passes"));
        auto *view = window->findChild<QObject *>("viewMenu");
        if (!view || !QMetaObject::invokeMethod(view, "open")) return 1;
        Settle();
        QObject *menu = nullptr;
        for (auto *candidate : view->findChildren<QObject *>()) {
            if (candidate->property("panelId").toString() != "target" ||
                candidate->metaObject()->indexOfProperty("actionsCreated") < 0) continue;
            menu = candidate;
            break;
        }
        if (!menu || !QMetaObject::invokeMethod(menu, "open")) return 1;
        Settle();
        auto *toggle = menu->findChild<QObject *>("panelShownMenuItem");
        auto *bring = menu->findChild<QObject *>("panelRevealMenuItem");
        if (!toggle || toggle->property("text").toString() != "Open" || !toggle->property("marked").toBool() ||
            !bring || !QMetaObject::invokeMethod(bring, "triggered")) return 1;
        QMetaObject::invokeMethod(menu, "close");
        QMetaObject::invokeMethod(view, "close");
        Settle(220);
        if (!exposed("Bring to front", true) || before != rectFrom(groupMap("target")) ||
            other != rectFrom(groupMap("passes"))) return 1;
        return clickTarget() ? 0 : 1;
    }
    for (const QSize size : {QSize(1240, 650), QSize(2559, 1387), QSize(1920, 1080), QSize(1240, 580),
                            QSize(2559, 1387)}) {
        window->resize(size);
        Settle(100);
        if (!exposed(QString("%1x%2").arg(size.width()).arg(size.height()), true)) return 1;
    }
    // The save/load path must not reinterpret a temporary startup rectangle.
    window->resize(1240, 650);
    Settle(100);
    layout->setState(layout->state());
    Settle(100);
    if (!exposed("compact reload", true)) return 1;
    window->resize(2559, 1387);
    Settle(100);
    return exposed("wide again", true) && clickTarget() ? 0 : 1;
}

int TestDetachedSearchControls(QQuickWindow *window, forevertas::app::SearchController &controller,
                               forevertas::viewer::RaceViewerController &viewer, const QString &packs,
                               const QString &replay) {
    const auto fail = [&](const char *why) {
        if (controller.running()) controller.stopSearch();
        std::cerr << "Detached search controls: " << why << '\n';
        return 1;
    };
    const auto wait = [](auto ready, int ms) {
        for (int elapsed = 0; elapsed < ms; elapsed += 20) {
            Settle(20);
            if (ready()) return true;
        }
        return false;
    };
    window->resize(1240, 650);
    Settle(160);
    auto *dock = window->findChild<QQuickItem *>(QStringLiteral("dockSpace"));
    auto *layout = dock ? dock->property("layout").value<QObject *>() : nullptr;
    auto *history = window->findChild<QQuickItem *>(QStringLiteral("historyDockPanel"));
    auto *results = window->findChild<QQuickItem *>(QStringLiteral("resultsPanel"));
    auto *panel = window->findChild<QQuickItem *>(QStringLiteral("searchControlsPanel"));
    auto *start = window->findChild<QQuickItem *>(QStringLiteral("startSearchButton"));
    auto *stop = window->findChild<QQuickItem *>(QStringLiteral("stopSearchButton"));
    auto *splits = window->findChild<QQuickItem *>(QStringLiteral("splitsPanel"));
    if (!layout || !history || !results || !panel || !start || !stop || !splits)
        return fail("controls were not detached");
    const auto groupOf = [&](const char *id) {
        QString group;
        QMetaObject::invokeMethod(layout, "groupOf", Q_RETURN_ARG(QString, group),
                                  Q_ARG(QString, QString::fromLatin1(id)));
        return group;
    };
    const auto resultsGroup = groupOf("results");
    if (resultsGroup.isEmpty() || groupOf("searchControls") == resultsGroup ||
        !QMetaObject::invokeMethod(layout, "setCurrent", Q_ARG(QString, resultsGroup),
                                   Q_ARG(QString, QStringLiteral("history"))))
        return fail("History could not take the Results tab group's foreground");
    forevertas::app::AppPreferences::Instance().setPacksDirectory(packs);
    controller.setReplayPath(replay);
    controller.setSimulationBackendId(QStringLiteral("optimized-cpu"));
    forevertas::app::AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    controller.setSimulationHorizonMs(QStringLiteral("1700"));
    // The normal first pass reaches 6000 ms; use a real bounded short setup
    // so the fixture, not the Start button, controls readiness.
    controller.setModifierPassSetting(0, QStringLiteral("minTimeMs"), QStringLiteral("20"));
    controller.setModifierPassSetting(0, QStringLiteral("maxTimeMs"), QStringLiteral("990"));
    controller.setBaseInputScript(QStringLiteral("0.15 press up"));
    controller.setEvaluationTargetId(QStringLiteral("velocity"));
    controller.setEvaluationTargetSetting(QStringLiteral("minTimeMs"), QStringLiteral("1000"));
    controller.setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), QStringLiteral("1000"));
    if (!wait([&] { return viewer.isMapLoaded(packs, replay) && controller.canStart(); }, 15000)) {
        std::cerr << "map loaded: " << viewer.isMapLoaded(packs, replay)
                  << ", Start validation: " << qPrintable(controller.validationMessage()) << '\n';
        return fail("the exact local CPU search fixture was not ready");
    }
    const auto independent = [&] {
        return history->property("onTop").toBool() && !results->property("onTop").toBool() &&
               panel->property("onTop").toBool() && start->isVisible() && stop->isVisible();
    };
    if (!independent() || !start->isEnabled() || stop->isEnabled()) return fail("initial state with History visible");
    const auto click = [&](QQuickItem *button) {
        Click(window, button->mapToScene({button->width() / 2, button->height() / 2}));
    };
    click(start);
    if (!wait([&] { return controller.running() && stop->isEnabled(); }, 10000) || !independent() || start->isEnabled())
        return fail("real click did not start while leaving History selected");
    click(stop);
    if (!wait([&] { return !controller.running() && start->isEnabled(); }, 15000) || !independent() || stop->isEnabled())
        return fail("real click did not stop while leaving History selected");
    // A real restored layout can put a floating Splits panel above Start.
    // The overlap must continue to consume clicks until the user explicitly
    // brings Search controls to the front; recovering must not move any panel.
    const auto splitGroup=groupOf("splits");
    bool floating=false;
    if (splitGroup.isEmpty() || !QMetaObject::invokeMethod(layout,"isFloating",Q_RETURN_ARG(bool,floating),
                                                           Q_ARG(QString,splitGroup)))
        return fail("cannot identify the Splits group");
    if (!floating && !QMetaObject::invokeMethod(layout,"toggleFloating",Q_ARG(QString,splitGroup)))
        return fail("could not float Splits");
    if (!QMetaObject::invokeMethod(layout,"revealPanel",Q_ARG(QString,QStringLiteral("splits"))))
        return fail("could not show Splits");
    const auto at=start->mapToItem(dock,{start->width()/2,start->height()/2});
    const QRectF atop(at.x()-95,at.y()-100,230,260);
    if (!QMetaObject::invokeMethod(layout,"placeFloating",Q_ARG(QString,splitGroup),Q_ARG(QRectF,atop)) ||
        !wait([&]{return splits->isVisible() && splits->z()>panel->z() &&
                         splits->contains(splits->mapFromItem(dock,at));},2000))
        return fail("fixture did not cover Start with the actual floating Splits panel");
    const auto searchBefore=controller.searchSerial();
    click(start);
    Settle(100);
    if (controller.running() || controller.searchSerial()!=searchBefore || !controller.canStart())
        return fail("a click went through the overlying Splits panel");

    auto *viewMenu=window->findChild<QObject *>("viewMenu");
    const auto bring=[&](const QString &id) {
        if (!viewMenu || !QMetaObject::invokeMethod(viewMenu,"open")) return false;
        Settle();
        QObject *menu=nullptr;
        for (auto *candidate:viewMenu->findChildren<QObject *>()) {
            if (candidate->property("panelId").toString()==id &&
                candidate->metaObject()->indexOfProperty("actionsCreated")>=0) {
                menu=candidate;
                break;
            }
        }
        if (!menu || !QMetaObject::invokeMethod(menu,"open")) return false;
        Settle();
        auto *action=menu->findChild<QObject *>("panelRevealMenuItem");
        const bool ok=action && QMetaObject::invokeMethod(action,"triggered");
        QMetaObject::invokeMethod(menu,"close");
        QMetaObject::invokeMethod(viewMenu,"close");
        Settle(220);
        return ok;
    };
    const auto saved=layout->property("state").toString();
    if (!bring("searchControls") || panel->z()<=splits->z() ||
        layout->property("state").toString()!=saved || !independent())
        return fail("Bring to front did not lift docked Search controls without changing the saved layout");
    click(start);
    if (!wait([&]{return controller.running() && stop->isEnabled();},10000) || !independent())
        return fail("real click did not start after bringing Search controls in front of Splits");
    click(stop);
    if (!wait([&]{return !controller.running() && start->isEnabled();},15000) || !independent())
        return fail("real click did not stop after bringing Search controls in front of Splits");
    if (!bring("splits") || splits->z()<=panel->z() || layout->property("state").toString()!=saved)
        return fail("raising Splits did not clear the temporary docked elevation");
    std::cout << "Native Start/Stop clicks worked while History stayed selected at 1240x650; "
                 "Bring to front recovered from real floating Splits overlap without moving any saved frame.\n";
    return 0;
}

int main(int argc, char **argv) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    // The full suite saves deliberately overlapping floating panels. In
    // a separate physical-click test a higher floating frame can intercept
    // Reset even though the Graphics button has valid scene coordinates.
    const QString runMode = argc == 4 ? QString::fromLocal8Bit(argv[3]) : QString();
    const bool wheelPickTest = runMode == QStringLiteral("--wheel-vertex-pick");
    const bool comparisonOffsetTest = runMode == QStringLiteral("--comparison-offset");
    if (wheelPickTest)
        QCoreApplication::setApplicationName(QStringLiteral("QmlWheelVertexPickTests"));
    else if (comparisonOffsetTest)
        QCoreApplication::setApplicationName(QStringLiteral("QmlComparisonOffsetTests"));
    else if (runMode == QStringLiteral("--search-controls-panel"))
        QCoreApplication::setApplicationName(QStringLiteral("QmlDetachedSearchControlsTests"));
    else if (runMode == QStringLiteral("--checkpoint-choice"))
        QCoreApplication::setApplicationName(QStringLiteral("QmlCheckpointChoiceTests"));
    else if (runMode == QStringLiteral("--trigger-splits"))
        QCoreApplication::setApplicationName(QStringLiteral("QmlTriggerSplitsTests"));
    else
        QCoreApplication::setApplicationName(QStringLiteral("QmlModuleTests"));
    QStandardPaths::setTestModeEnabled(true);
    // The real In-game view checks a fresh driver/module in a separate
    // process. This native test executable services its own check the same way.
    if (argc > 1 && QByteArray(argv[1]) == forevertas::viewer::kRaceDrawingCheckArgument)
        return forevertas::viewer::RunRaceDrawingCheck(QCoreApplication::arguments());
    const QString dockMode = argc == 2 ? QString::fromLocal8Bit(argv[1]) : QString();
    const bool dockTest = dockMode.startsWith("--floating-target-");
    const auto &carMode = runMode;
    const bool restoredCarTest = carMode == "--simplified-car-restore";
    const bool legacyCarTest = carMode == "--simplified-car-legacy";
    const bool simplifiedCarTest = carMode == "--simplified-car" || restoredCarTest || legacyCarTest;
    if (legacyCarTest) // A saved opt-in must remain harmless if the installed module has no car export.
        forevertas::app::AppPreferences::Instance().setUiSetting("simplifiedGameCar", true);
    const bool texturedWireframeTest = carMode == "--textured-wireframe" || carMode == "--textured-wireframe-ingame";
    const bool voiceGraphics = carMode == "--voice-graphics-wireframe" || carMode == "--voice-graphics-car";
    const bool wireframeModule = carMode == "--textured-wireframe-ingame" || carMode == "--voice-graphics-wireframe";
    if (simplifiedCarTest || texturedWireframeTest) {
        forevertas::app::AppPreferences::Instance().setUiSetting("renderMode", QStringLiteral("simplified"));
    }
    if (dockTest && dockMode != "--floating-target-restart") {
        auto &prefs = forevertas::app::AppPreferences::Instance();
        prefs.setUiSetting("layout", FloatingTargetProfile(dockMode == "--floating-target-overlap"));
        prefs.setUiSetting("zoom", dockMode == "--floating-target-zoom" ? 1.25 : 1.0);
    }


    // the window's tabs: one, whose search and viewer the test drives
    forevertas::tests::TestTabs testTabs;
    forevertas::app::SearchController &controller = testTabs.controller();
    forevertas::viewer::RaceViewerController &viewer = testTabs.viewer();
    forevertas::viewer::RegisterRaceViewerQmlTypes();
    // FOREVERTAS_RENDER_MODULE set: the In-game render module, drawing as the app has it
    const bool inGame = qEnvironmentVariableIsSet("FOREVERTAS_RENDER_MODULE");
    const bool trajectoryPixels = argc == 2 &&
            QString::fromLocal8Bit(argv[1]) == QStringLiteral("--trailing-trajectory-pixels");
    if (trajectoryPixels) QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
    if (inGame) {
        if (!forevertas::viewer::LoadedRenderModule().loaded) {
            std::cerr << "the render module did not load\n";
            return 1;
        }
        if (wireframeModule) {
            if (!forevertas::viewer::StartRenderModuleVulkan() || !forevertas::viewer::RenderModuleCanPresent()) {
                std::cerr << "Wireframe overlay: native Vulkan does not present here: "
                          << forevertas::viewer::RenderModuleVulkanProblem().toStdString() << '\n';
                return 1;
            }
            QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
            std::cout << "Wireframe overlay: " << forevertas::viewer::RenderModuleDriver().toStdString() << std::endl;
        } else {
            QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
        }
    }
    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, [](const QList<QQmlError> &warnings) {
        for (const QQmlError &warning : warnings)
            std::cerr << warning.toString().toStdString() << '\n';
    });
    engine.addImportPath(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR));
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--weighted-target-help"))
        return TestWeightedTargetHelp(engine, controller);
    if (trajectoryPixels) return TestTrajectoryPixelWindow(engine);
    forevertas::app::McpBridge mcp(testTabs.tabs(), &engine, false);
    forevertas::app::remote::RemoteSearch remote;
    controller.setRemoteSearch(&remote);
    engine.setInitialProperties({
            {QStringLiteral("shown"), !wireframeModule},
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
    if (wireframeModule) {
        if (!forevertas::viewer::UseRenderModuleDevice(window)) {
            std::cerr << "Wireframe overlay: could not bind the window to the render module's Vulkan device\n";
            return 1;
        }
        window->setProperty("shown", true);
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
    if (argc == 4 && QString::fromLocal8Bit(argv[3]) == QStringLiteral("--trailing-trajectory"))
        return TestTrajectoryWindow(window, viewer, QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    if (voiceGraphics)
        return TestVoiceGraphicsView(window,testTabs.tabs(),QString::fromLocal8Bit(argv[1]),
                                     QString::fromLocal8Bit(argv[2]),wireframeModule);
    if (texturedWireframeTest)
        return TestTexturedWireframe(window, viewer, QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]),
                                     carMode == "--textured-wireframe-ingame");
    if (simplifiedCarTest)
        return TestSimplifiedGameCar(window, viewer, QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]),
                                     !legacyCarTest, restoredCarTest || legacyCarTest);
    if (runMode == QStringLiteral("--search-controls-panel"))
        return TestDetachedSearchControls(window, controller, viewer, QString::fromLocal8Bit(argv[1]),
                                          QString::fromLocal8Bit(argv[2]));
    if (runMode == QStringLiteral("--checkpoint-choice"))
        return TestCheckpointChoice(window, engine, controller, viewer, QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    if (runMode == QStringLiteral("--comparison-inputs") && argc == 4)
        return TestComparisonInputs(window, testTabs.tabs(), QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    if (comparisonOffsetTest)
        return TestComparisonOffsetControls(window, viewer, QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    if (dockTest) {
        const auto result = TestFloatingTargetStartup(window, dockMode, controller);
        window->close();
        return result;
    }
    if (argc == 4 && QString::fromLocal8Bit(argv[3]) == QStringLiteral("--wheel-vertex-pick"))
        return TestWheelVertexPick(window, controller, viewer, QString::fromLocal8Bit(argv[1]),
                                   QString::fromLocal8Bit(argv[2]));
    if (argc == 4 && QString::fromLocal8Bit(argv[3]) == QStringLiteral("--trigger-splits")) {
        if (RealTriggerSplit(window, viewer, QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2])))
            return 0;
        std::cerr << "real replay trigger/comparison did not reach the native Splits panel\n";
        return 1;
    }
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--anti-trigger"))
        return TestAntiTriggerEditor(window, engine, controller);
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--steering-hold"))
        return TestSteeringInsertionHoldFields(window, engine);
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--keyboard-layouts"))
        return TestKeyboardLayouts(window);
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--numeric-expressions"))
        return TestNumericExpressions(window, engine);
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--result-table-layout"))
        return TestResultTableColumns(window, engine);
    if (argc == 2 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--trigger-measure-narrow"))
        return TestTriggerMeasureNarrow(window, engine, controller, viewer);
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
    if (argc == 3) {
        const auto find = [&](const char *name) {
            return window->findChild<QQuickItem *>(QString::fromLatin1(name));
        };
        Settle(120);
        QQuickItem *const toggle = find("poseSecondarySwitch");
        QQuickItem *const tolerance = find("poseSecondaryTolerance");
        QQuickItem *const measure = find("poseSecondaryMeasure");
        bool secondaryControls = toggle && tolerance && measure &&
                measure->property("options").toList().size() == 2 &&
                toggle->isVisible() && !tolerance->isVisible() && !measure->isVisible();
        if (secondaryControls) {
            secondaryControls &= QMetaObject::invokeMethod(toggle, "toggled", Q_ARG(bool, true));
            Settle(90);
            secondaryControls &= tolerance->isVisible() && measure->isVisible();
            secondaryControls &= QMetaObject::invokeMethod(
                    measure, "selected", Q_ARG(QString, QStringLiteral("time")));
            Settle(90);
            secondaryControls &=
                    controller.evaluationTargetSettings().value(QStringLiteral("secondaryMode")).toString()
                            == QStringLiteral("time");
            secondaryControls &= QMetaObject::invokeMethod(toggle, "toggled", Q_ARG(bool, false));
            Settle(90);
            secondaryControls &= !tolerance->isVisible() &&
                    controller.evaluationTargetSettings().value(QStringLiteral("secondaryMode")).toString()
                            == QStringLiteral("time");
        }
        if (!secondaryControls) {
            std::cerr << "pose qualification controls did not show Fastest and Earliest correctly\n";
            return 1;
        }
        controller.setEvaluationTargetSetting(QStringLiteral("secondaryMode"), QStringLiteral("speed"));
        std::cout << "pose qualification controls toggle, choose Earliest, and restore the old score\n";
    }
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
    // The real Velocity panel: a single tick is the unchanged default; the
    // tolerance is editable only when a sustained window has been chosen.
    {
        const QString previousTarget = controller.evaluationTargetId();
        controller.setEvaluationTargetId(QStringLiteral("velocity"));
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nLoader {\n"
                          "    width: 640\n"
                          "    required property var controller\n"
                          "    source: \"" +
                                  QUrl::fromLocalFile(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR) +
                                                      QStringLiteral("/ForeverTAS/qml/settings/"
                                                                     "VelocityEvaluationSettings.qml"))
                                          .toString()
                                          .toUtf8() +
                                  "\"\n    onLoaded: item.controller = controller }",
                          QUrl());
        auto *const loader = qobject_cast<QQuickItem *>(component.createWithInitialProperties(
                {{QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller))}}));
        QObject *const settings = loader == nullptr ? nullptr : loader->property("item").value<QObject *>();
        if (settings == nullptr) {
            std::cerr << "no velocity target settings: " << component.errorString().toStdString() << '\n';
            return 1;
        }
        loader->setParentItem(window->contentItem());
        auto *const more = settings->findChild<QQuickItem *>(QStringLiteral("velocityMore"));
        auto *const ticks = settings->findChild<QQuickItem *>(QStringLiteral("velocityHoldTicksSlider"));
        auto *const drop = settings->findChild<QQuickItem *>(QStringLiteral("velocityHoldDropSlider"));
        if (!more || !more->parentItem() || !ticks || !drop ||
            !more->parentItem()->setProperty("open", true)) {
            std::cerr << "velocity hold controls missing from More\n";
            return 1;
        }
        Settle();
        if (!ticks->isVisible() || ticks->property("value").toInt() != 1 || drop->isVisible()) {
            std::cerr << "velocity hold default was not one tick with no tolerance control\n";
            return 1;
        }
        ticks->setProperty("value", 3);
        QMetaObject::invokeMethod(ticks, "moved");
        Settle();
        if (!drop->isVisible() ||
            controller.evaluationTargetSettings().value(QStringLiteral("holdTicks")).toString() != QStringLiteral("3")) {
            std::cerr << "editing hold ticks did not expose tolerance\n";
            return 1;
        }
        drop->setProperty("value", 10);
        QMetaObject::invokeMethod(drop, "moved");
        Settle();
        if (controller.evaluationTargetSettings().value(QStringLiteral("holdDropPercent")).toString() != QStringLiteral("10")) {
            std::cerr << "editing tolerance did not reach the velocity target\n";
            return 1;
        }
        delete loader;
        controller.setEvaluationTargetSetting(QStringLiteral("holdTicks"), QStringLiteral("1"));
        controller.setEvaluationTargetSetting(QStringLiteral("holdDropPercent"), QStringLiteral("0"));
        controller.setEvaluationTargetId(previousTarget);
        std::cout << "velocity hold controls update the real target\n";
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
