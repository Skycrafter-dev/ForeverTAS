// The box's handles in the race view (qml/BoxGizmo.qml), with no map: each is
// found where the camera draws it, and a drag moves or resizes the box as far
// as the pointer went, off-centre projections (docked panels) included.
//
// FTAS_PICTURE=FILE: the gizmo saved as a picture (needs a platform that
// draws the 3D view: not offscreen).
#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickWindow>
#include <QVector3D>
#include <QtQml/qqmlcontext.h>

#include <cmath>
#include <iostream>
#include <memory>

namespace {

const char kScene[] = R"(
import QtQuick
import QtQuick3D
import ForeverTAS

Window {
    id: root
    width: 800; height: 600; visible: true; color: "#34404d"
    property vector3d center: Qt.vector3d(3, 2, -1)
    property vector3d size: Qt.vector3d(4, 2, 6)
    property bool editing: true
    property real shift: 0.2
    property vector3d eye: Qt.vector3d(11, 8, 13)
    property alias gizmo: gizmo

    function matrix() {
        const f = 1 / Math.tan(35 * Math.PI / 180), near = 0.1, far = 1000
        return Qt.matrix4x4(f * 600 / 800, 0, shift, 0,  0, f, 0, 0,
                            0, 0, -(far + near) / (far - near), -2 * far * near / (far - near),
                            0, 0, -1, 0)
    }
    // the pixel a place in the world is drawn at
    function pixel(point) {
        const v = point.minus(camera.scenePosition), p = matrix()
        const depth = v.dotProduct(camera.forward)
        const nx = p.m11 * v.dotProduct(camera.right) / depth - p.m13
        const ny = p.m22 * v.dotProduct(camera.up) / depth - p.m23
        return Qt.point((nx + 1) / 2 * gizmo.width, (1 - ny) / 2 * gizmo.height)
    }
    // from the center, in arrow lengths
    function place(x, y, z) { return center.plus(Qt.vector3d(x, y, z).times(gizmo.arm)) }
    function found(x, y, z) { const at = pixel(place(x, y, z)); return gizmo.handleAt(at.x, at.y) }
    function drag(from, to) {
        const a = pixel(from), b = pixel(to)
        if (!gizmo.beginDrag(a.x, a.y)) return false
        // there and past it, then back: only where it ends counts
        gizmo.dragTo(a.x + 1.5 * (b.x - a.x), a.y + 1.5 * (b.y - a.y))
        gizmo.dragTo(b.x, b.y)
        gizmo.endDrag()
        return true
    }
    function reset() { center = Qt.vector3d(3, 2, -1); size = Qt.vector3d(4, 2, 6) }

    View3D {
        id: view
        anchors.fill: parent
        camera: camera
        environment: SceneEnvironment { backgroundMode: SceneEnvironment.Transparent }
        CustomCamera {
            id: camera
            position: root.eye
            Component.onCompleted: lookAt(Qt.vector3d(3, 2, -1))
            projection: root.matrix()
        }
        Model {
            source: "#Cube"
            position: root.center
            scale: root.size.times(0.01)
            materials: DefaultMaterial {
                lighting: DefaultMaterial.NoLighting
                diffuseColor: "#55a7d8"; opacity: 0.27; cullMode: Material.NoCulling
            }
        }
    }
    BoxGizmo {
        id: gizmo
        anchors.fill: parent
        sourceCamera: camera
        boxCenter: root.center
        boxSize: root.size
        active: root.editing
        onMoved: center => root.center = center
        onResized: size => root.size = size
    }
}
)";

void Settle(int ms) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

}  // namespace

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QQmlEngine engine;
    engine.addImportPath(QStringLiteral(FOREVERTAS_QML_IMPORT_DIR));
    QQmlComponent component(&engine);
    component.setData(kScene, QUrl(QStringLiteral("qrc:/BoxGizmoTest.qml")));
    const std::unique_ptr<QObject> root(component.create());
    if (!root) {
        std::cerr << component.errorString().toStdString() << '\n';
        return 1;
    }
    Settle(200);

    int failures = 0;
    const auto evaluate = [&](const QString &script) {
        QQmlExpression expression(qmlContext(root.get()), root.get(), script);
        const QVariant value = expression.evaluate();
        if (expression.hasError()) {
            std::cerr << expression.error().toString().toStdString() << '\n';
            ++failures;
        }
        return value;
    };
    const auto vector = [&](const char *name) { return root->property(name).value<QVector3D>(); };
    const auto check = [&](bool okay, const char *what) {
        if (okay) return;
        const QVector3D c = vector("center"), s = vector("size");
        std::cerr << "FAILED: " << what << " (center " << c.x() << ' ' << c.y() << ' ' << c.z() << ", size "
                  << s.x() << ' ' << s.y() << ' ' << s.z() << ")\n";
        ++failures;
    };
    const auto near = [](const QVector3D &a, const QVector3D &b) { return (a - b).length() < 0.01F; };
    const QVector3D center(3, 2, -1), size(4, 2, 6);

    // every handle where it is drawn, nothing beside them
    const struct { const char *place; const char *handle; } handles[] = {
            {"0, 0, 0", "resize:all"},    {"0.5, 0, 0", "resize:x"},     {"0, 0.5, 0", "resize:y"},
            {"0, 0, 0.5", "resize:z"},    {"0.85, 0, 0", "move:x"},      {"0, 0.85, 0", "move:y"},
            {"0, 0, 0.85", "move:z"},     {"0.28, 0.28, 0", "move:xy"},  {"0, 0.28, 0.28", "move:yz"},
            {"0.28, 0, 0.28", "move:xz"}, {"-0.5, 0, 0", ""},            {"0, 1.4, 0", ""}};
    for (const auto &handle : handles) {
        const QString found = evaluate(QStringLiteral("found(%1)").arg(QLatin1String(handle.place))).toString();
        if (found != QLatin1String(handle.handle)) {
            std::cerr << "FAILED: at " << handle.place << " found \"" << found.toStdString() << "\", not \""
                      << handle.handle << "\"\n";
            ++failures;
        }
    }

    // arrows and squares move the box by what the pointer moved, its size kept
    const struct { const char *from; const char *by; QVector3D moved; } moves[] = {
            {"0.85, 0, 0", "2, 0, 0", {2, 0, 0}},          {"0, 0.85, 0", "0, 1.5, 0", {0, 1.5F, 0}},
            {"0, 0, 0.85", "0, 0, -2", {0, 0, -2}},        {"0.28, 0, 0.28", "1, 0, -2", {1, 0, -2}},
            {"0.28, 0.28, 0", "-1, 1, 0", {-1, 1, 0}},     {"0, 0.28, 0.28", "0, 1, 1", {0, 1, 1}}};
    for (const auto &move : moves) {
        evaluate(QStringLiteral("reset()"));
        const bool taken = evaluate(QStringLiteral("drag(place(%1), place(%1).plus(Qt.vector3d(%2)))")
                                            .arg(QLatin1String(move.from), QLatin1String(move.by))).toBool();
        check(taken && near(vector("center"), center + move.moved) && near(vector("size"), size), move.from);
    }

    // a cube resizes its axis alone, about a center that stays
    evaluate(QStringLiteral("reset()"));
    evaluate(QStringLiteral("drag(place(0.5, 0, 0), place(1, 0, 0))"));
    check(near(vector("size"), {8, 2, 6}) && near(vector("center"), center), "the X cube twice as far doubles X");
    evaluate(QStringLiteral("reset()"));
    evaluate(QStringLiteral("drag(place(0, 0, 0.5), place(0, 0, -0.5))"));
    check(near(vector("size"), {4, 2, 0.01F}) && vector("size").z() > 0, "a cube past the center stops at the smallest side");
    evaluate(QStringLiteral("reset()"));
    evaluate(QStringLiteral("drag(center, center.plus(gizmo.camera.up.times(gizmo.arm)))"));
    check(near(vector("size"), size * 2) && near(vector("center"), center), "the middle cube resizes every side alike");

    // the same size on screen near and far; not there when no box is edited
    const double nearArm = evaluate(QStringLiteral("gizmo.arm / gizmo.depth")).toDouble();
    evaluate(QStringLiteral("eye = Qt.vector3d(3 + 80, 2 + 60, -1 + 140)"));
    const double farArm = evaluate(QStringLiteral("gizmo.arm / gizmo.depth")).toDouble();
    check(nearArm > 0 && std::abs(nearArm - farArm) < 1e-4, "the gizmo keeps its size on screen");
    // seen end-on, an axis can't be dragged along: only the others are there
    evaluate(QStringLiteral("eye = center.plus(Qt.vector3d(0, 0, 20))"));
    check(!evaluate(QStringLiteral("gizmo.axisUsable('z')")).toBool() &&
                  evaluate(QStringLiteral("gizmo.axisUsable('x') && gizmo.planeUsable('xy')")).toBool() &&
                  !evaluate(QStringLiteral("gizmo.planeUsable('xz')")).toBool(),
          "handles seen end-on or edge-on go");
    evaluate(QStringLiteral("eye = Qt.vector3d(11, 8, 13)"));
    evaluate(QStringLiteral("editing = false"));
    check(evaluate(QStringLiteral("found(0, 0, 0)")).toString().isEmpty() &&
                  !evaluate(QStringLiteral("gizmo.visible")).toBool(),
          "no handles without an edited box");

    if (qEnvironmentVariableIsSet("FTAS_PICTURE")) {
        evaluate(QStringLiteral("reset()"));
        evaluate(QStringLiteral("editing = true"));
        if (qEnvironmentVariableIsSet("FTAS_HOVER"))
            root->property("gizmo").value<QObject *>()->setProperty("hovered", qEnvironmentVariable("FTAS_HOVER"));
        Settle(1500);
        if (!qobject_cast<QQuickWindow *>(root.get())->grabWindow().save(qEnvironmentVariable("FTAS_PICTURE")))
            ++failures;
    }
    if (failures == 0) std::cout << "the box gizmo's handles are found, move and resize the box\n";
    return failures == 0 ? 0 : 1;
}
