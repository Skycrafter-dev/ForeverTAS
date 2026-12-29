import QtQuick
import QtQuick.Shapes
import QtQuick3D

// The handles of the box or car pose being edited, over the race view: at its
// center, always the same size on screen and in front of everything.
//   arrows   move it along an axis
//   squares  between two arrows: move it in their plane
//   cubes    on the arrows: resize it along an axis; in the middle: resize it whole
//            (not a car pose's)
//   circles  turn it about an axis; the white one: about the line of sight.
//            The angle turned so far, from 0, is written beside them.
// They follow the box's own axes, turned with it. Resizing and turning keep
// the center where it is. The handles are found by their
// geometry (handleAt), not by picking models: a few pixels beside one still
// grabs it. A drag is worked out from where it began, so it never drifts.
View3D {
    id: gizmo

    // The race view's camera: the gizmo is drawn with its place and projection.
    required property var sourceCamera
    property vector3d boxCenter
    property vector3d boxSize
    property quaternion boxRotation: Qt.quaternion(1, 0, 0, 0)
    property bool active: false
    // A car pose has no size to change.
    property bool resizable: true

    signal moved(vector3d center)
    signal resized(vector3d size)
    signal turned(quaternion rotation)

    // The length of an arrow, in pixels.
    property real armPixels: 110
    // The circles' radius, in arrow lengths; a turn's step with snap, in degrees.
    readonly property real ringRadius: 1.12
    readonly property real viewRingRadius: 1.3
    readonly property real snapDegrees: 15
    // The smallest side a drag makes, in metres.
    readonly property real minimumSide: 0.01

    // The handle under the pointer, and the one dragged: "move:x",
    // "move:xz", "resize:y", "resize:all", "rotate:z", "rotate:view", or "".
    property string hovered: ""
    property string dragged: ""
    readonly property string lit: dragged !== "" ? dragged : hovered

    readonly property vector3d toCenter: boxCenter.minus(gizmoCamera.position)
    readonly property real depth: toCenter.dotProduct(gizmoCamera.forward)
    // Metres an arrow is long: armPixels at the center's distance.
    readonly property real arm: depth > 0.01 && height > 0
        ? armPixels * depth * 2 / (height * gizmoCamera.projection.m22) : 0
    readonly property bool shown: active && arm > 0

    property var dragStart: null
    // The angle of the turn under way, from 0 where it began; "" without one.
    property string turnText: ""

    visible: shown
    camera: gizmoCamera
    environment: SceneEnvironment {
        backgroundMode: SceneEnvironment.Transparent
        antialiasingMode: SceneEnvironment.MSAA
        antialiasingQuality: SceneEnvironment.High
    }

    onShownChanged: {
        if (!shown) {
            hovered = ""
            endDrag()
        }
    }

    // the box's own axis, as it is turned
    function axisVector(axis) {
        const own = Qt.vector3d(axis === "x" ? 1 : 0, axis === "y" ? 1 : 0, axis === "z" ? 1 : 0)
        return boxRotation.times(own)
    }
    function normalOf(plane) {
        return axisVector(plane === "xy" ? "z" : plane === "yz" ? "x" : "y")
    }
    // An axis seen end-on can't be dragged along, a plane seen edge-on can't
    // be dragged in: their handles are not there then.
    function axisUsable(axis) {
        return Math.abs(toCenter.normalized().dotProduct(axisVector(axis))) < 0.985
    }
    function planeUsable(plane) {
        return Math.abs(toCenter.normalized().dotProduct(normalOf(plane))) > 0.12
    }

    // The camera's ray through (x, y), as its projection draws it.
    function rayAt(x, y) {
        const p = gizmoCamera.projection
        const nx = 2 * x / Math.max(1, width) - 1
        const ny = 1 - 2 * y / Math.max(1, height)
        const local = Qt.vector3d((nx + p.m13) / p.m11, (ny + p.m23) / p.m22, -1)
        return { origin: gizmoCamera.position,
                 direction: gizmoCamera.rotation.times(local).normalized() }
    }
    // How far along an axis through center the ray passes closest to it, in
    // metres; NaN when it does so behind the camera.
    function alongAxis(ray, center, axis) {
        const a = axisVector(axis)
        const w = ray.origin.minus(center)
        const b = a.dotProduct(ray.direction)
        const denominator = 1 - b * b
        if (denominator < 1e-5)
            return NaN
        const aw = a.dotProduct(w)
        const dw = ray.direction.dotProduct(w)
        return (b * aw - dw) / denominator > 0 ? (aw - b * dw) / denominator : NaN
    }
    // Where the ray meets the plane through center, or null.
    function onPlane(ray, center, normal) {
        const facing = ray.direction.dotProduct(normal)
        if (Math.abs(facing) < 1e-5)
            return null
        const distance = center.minus(ray.origin).dotProduct(normal) / facing
        return distance > 0 ? ray.origin.plus(ray.direction.times(distance)) : null
    }
    // How far the ray passes from a point, in arrow lengths.
    function missOf(ray, point) {
        return point.minus(ray.origin).crossProduct(ray.direction).length() / arm
    }

    // The pixel a place on the map is drawn at, or null behind the camera.
    function pixelOf(point) {
        const from = point.minus(gizmoCamera.position)
        const away = from.dotProduct(gizmoCamera.forward)
        if (away < 1e-4)
            return null
        const p = gizmoCamera.projection
        const nx = p.m11 * from.dotProduct(gizmoCamera.right) / away - p.m13
        const ny = p.m22 * from.dotProduct(gizmoCamera.up) / away - p.m23
        return Qt.point((nx + 1) / 2 * width, (1 - ny) / 2 * height)
    }

    function ringAxis(ring) {
        return ring === "view" ? toCenter.normalized() : axisVector(ring)
    }
    // The part of a circle that is drawn, as places on the map: the half
    // nearer the camera, or all of it when it is seen (nearly) flat.
    function ringPoints(ring) {
        const axis = ringAxis(ring)
        const radius = (ring === "view" ? viewRingRadius : ringRadius) * arm
        const near = toCenter.normalized().times(-1)
        let u = near.minus(axis.times(near.dotProduct(axis)))
        const whole = u.length() < 0.25
        if (u.length() < 1e-3)
            u = gizmoCamera.up.minus(axis.times(gizmoCamera.up.dotProduct(axis)))
        u = u.normalized().times(radius)
        const v = axis.crossProduct(u)
        const steps = whole ? 64 : 32
        const from = whole ? -Math.PI : -Math.PI / 2
        const points = []
        for (let step = 0; step <= steps; ++step) {
            const angle = from - 2 * from * step / steps
            points.push(boxCenter.plus(u.times(Math.cos(angle))).plus(v.times(Math.sin(angle))))
        }
        return points
    }
    function ringPixels(ring) {
        return shown ? ringPoints(ring).map(pixelOf).filter(at => at !== null) : []
    }
    // The circle within a few pixels of (x, y), and the place on it.
    function ringAt(x, y) {
        let best = null
        let bestMiss = 7
        for (const ring of ["x", "y", "z", "view"]) {
            const points = ringPoints(ring)
            for (let i = 1; i < points.length; ++i) {
                const a = pixelOf(points[i - 1]), b = pixelOf(points[i])
                if (a === null || b === null)
                    continue
                const dx = b.x - a.x, dy = b.y - a.y
                const along = Math.max(0, Math.min(1,
                    ((x - a.x) * dx + (y - a.y) * dy) / Math.max(1e-6, dx * dx + dy * dy)))
                const miss = Math.hypot(x - a.x - along * dx, y - a.y - along * dy)
                if (miss < bestMiss) {
                    bestMiss = miss
                    best = { ring: ring,
                             point: points[i - 1].plus(points[i].minus(points[i - 1]).times(along)) }
                }
            }
        }
        return best
    }

    // How a drag of a circle reads the pointer: by its angle in the circle's
    // plane, or how far it goes along the circle where that is seen edge-on.
    function beginTurn(x, y, taken) {
        const axis = ringAxis(taken.ring)
        const turn = { axis: axis, degrees: 0, last: 0, x: x, y: y }
        const arm = taken.point.minus(boxCenter)
        if (Math.abs(axis.dotProduct(toCenter.normalized())) > 0.3) {
            turn.u = arm.normalized()
            turn.v = axis.crossProduct(turn.u)
            turn.last = angleAt(turn, x, y, boxCenter)
        } else {
            // its nearest place goes this way, as far as its radius a radian
            const ahead = axis.crossProduct(toCenter.normalized().times(-0.01 * arm.length()))
            const from = pixelOf(boxCenter.minus(ahead)), to = pixelOf(boxCenter.plus(ahead))
            // pixels for one radian
            turn.dx = (to.x - from.x) / 0.02
            turn.dy = (to.y - from.y) / 0.02
        }
        return turn
    }
    function angleAt(turn, x, y, center) {
        const at = onPlane(rayAt(x, y), center, turn.axis)
        if (at === null)
            return NaN
        const from = at.minus(center)
        return Math.atan2(from.dotProduct(turn.v), from.dotProduct(turn.u)) * 180 / Math.PI
    }
    function turnTo(x, y, snap) {
        const turn = dragStart.turn
        if (turn.u !== undefined) {
            const angle = angleAt(turn, x, y, dragStart.center)
            if (isNaN(angle))
                return
            // the short way round from the last move: past half a turn too
            turn.degrees += (angle - turn.last + 540) % 360 - 180
            turn.last = angle
        } else {
            turn.degrees = ((x - turn.x) * turn.dx + (y - turn.y) * turn.dy)
                / Math.max(1, turn.dx * turn.dx + turn.dy * turn.dy) * 180 / Math.PI
        }
        const degrees = snap ? Math.round(turn.degrees / snapDegrees) * snapDegrees : turn.degrees
        sayTurn(degrees)
        turned(Quaternion.fromAxisAndAngle(turn.axis, degrees).times(dragStart.rotation).normalized())
    }

    function sayTurn(degrees) {
        // (+ 0: never "-0.0")
        turnText = (Math.round(degrees * 10) / 10 + 0).toFixed(1) + "°"
    }

    function handleAt(x, y) {
        if (!shown)
            return ""
        const ray = rayAt(x, y)
        if (resizable && missOf(ray, boxCenter) < 0.09)
            return "resize:all"
        let best = ""
        let bestMiss = 0.09
        for (const axis of ["x", "y", "z"]) {
            if (!resizable || !axisUsable(axis))
                continue
            const miss = missOf(ray, boxCenter.plus(axisVector(axis).times(0.5 * arm)))
            if (miss < bestMiss) {
                bestMiss = miss
                best = "resize:" + axis
            }
        }
        if (best !== "")
            return best
        for (const plane of ["xy", "yz", "xz"]) {
            const point = planeUsable(plane) ? onPlane(ray, boxCenter, normalOf(plane)) : null
            if (point === null)
                continue
            const at = point.minus(boxCenter).times(1 / arm)
            const u = at.dotProduct(axisVector(plane[0]))
            const v = at.dotProduct(axisVector(plane[1]))
            if (u > 0.19 && u < 0.37 && v > 0.19 && v < 0.37)
                return "move:" + plane
        }
        bestMiss = 0.06
        for (const axis of ["x", "y", "z"]) {
            const along = axisUsable(axis) ? alongAxis(ray, boxCenter, axis) : NaN
            if (isNaN(along) || along < 0.1 * arm || along > 1.05 * arm)
                continue
            const miss = missOf(ray, boxCenter.plus(axisVector(axis).times(along)))
            if (miss < bestMiss) {
                bestMiss = miss
                best = "move:" + axis
            }
        }
        if (best !== "")
            return best
        const taken = ringAt(x, y)
        return taken !== null ? "rotate:" + taken.ring : ""
    }

    function hover(x, y) {
        if (dragged === "")
            hovered = handleAt(x, y)
    }

    // Takes the handle at (x, y), if there is one.
    function beginDrag(x, y) {
        const handle = handleAt(x, y)
        if (handle === "")
            return false
        // (copies: a vector kept as it is reads its property again later)
        const turning = handle.startsWith("rotate:")
        dragStart = { center: boxCenter.times(1), size: boxSize.times(1), arm: arm,
                      rotation: boxRotation.times(Qt.quaternion(1, 0, 0, 0)),
                      turn: turning ? beginTurn(x, y, ringAt(x, y)) : null,
                      grabbed: turning ? null : grabPoint(handle, x, y, boxCenter) }
        dragged = handle
        if (turning)
            sayTurn(0)
        return true
    }

    // Where a drag of handle is at (x, y): metres along its axis, a point in
    // its plane or (the middle cube) in the plane facing the camera.
    function grabPoint(handle, x, y, center) {
        const ray = rayAt(x, y)
        const axis = handle.split(":")[1]
        if (axis.length === 1)
            return alongAxis(ray, center, axis)
        return onPlane(ray, center, axis === "all" ? gizmoCamera.forward : normalOf(axis))
    }

    // snap: a turn goes in steps of snapDegrees
    function dragTo(x, y, snap) {
        if (dragged === "" || dragStart === null)
            return
        if (dragStart.turn !== null) {
            turnTo(x, y, snap === true)
            return
        }
        const [kind, axis] = dragged.split(":")
        const from = dragStart.grabbed
        const to = grabPoint(dragged, x, y, dragStart.center)
        // past the horizon: it stays where it was
        if (to === null || from === null || (axis.length === 1 && (isNaN(to) || isNaN(from))))
            return
        if (kind === "move") {
            moved(dragStart.center.plus(axis.length === 1 ? axisVector(axis).times(to - from)
                                                          : to.minus(from)))
            return
        }
        const size = dragStart.size
        const least = side => Math.min(side, minimumSide)
        if (axis === "all") {
            // twice the size for each arrow's length up or right
            const by = to.minus(from)
            const pulled = by.dotProduct(gizmoCamera.right) + by.dotProduct(gizmoCamera.up)
            const smallest = Math.min(size.x, size.y, size.z)
            const factor = Math.max(least(smallest) / smallest, Math.pow(2, pulled / dragStart.arm))
            resized(size.times(factor))
            return
        }
        // the side follows its cube: twice as far from the center, twice as long
        const factor = to / from
        const scaled = side => Math.max(least(side), side * factor)
        resized(Qt.vector3d(axis === "x" ? scaled(size.x) : size.x,
                            axis === "y" ? scaled(size.y) : size.y,
                            axis === "z" ? scaled(size.z) : size.z))
    }

    function endDrag() {
        dragged = ""
        dragStart = null
        turnText = ""
    }

    component HandleMaterial: DefaultMaterial {
        property string handle
        property color base
        lighting: DefaultMaterial.NoLighting
        cullMode: Material.NoCulling
        diffuseColor: gizmo.lit === handle ? Qt.lighter(base, 1.5) : base
        opacity: gizmo.lit === handle || gizmo.dragged === "" ? 1 : 0.35
    }

    // the circles, drawn as lines behind the other handles
    component Ring: ShapePath {
        id: line
        required property string ring
        required property color base
        readonly property string handle: "rotate:" + ring
        readonly property bool on: gizmo.lit === handle
        strokeColor: on ? Qt.lighter(base, 1.3)
                        : Qt.rgba(base.r, base.g, base.b, gizmo.dragged === "" ? 0.9 : 0.3)
        strokeWidth: on ? 4 : 2.5
        fillColor: "transparent"
        capStyle: ShapePath.RoundCap
        joinStyle: ShapePath.RoundJoin
        PathPolyline { path: gizmo.ringPixels(line.ring) }
    }
    Shape {
        objectName: "cuboidRotateHandles"
        anchors.fill: parent
        z: -1
        preferredRendererType: Shape.CurveRenderer
        Ring { ring: "view"; base: "#f4f4f4" }
        Ring { ring: "x"; base: "#ff5555" }
        Ring { ring: "y"; base: "#7ee81a" }
        Ring { ring: "z"; base: "#559dff" }
    }

    // above the circles, to the right, as far as the view goes
    Text {
        objectName: "gizmoTurnText"
        readonly property point center: gizmo.shown ? gizmo.pixelOf(gizmo.boxCenter) ?? Qt.point(0, 0)
                                                    : Qt.point(0, 0)
        readonly property real reach: gizmo.viewRingRadius * gizmo.armPixels
        visible: text !== ""
        text: gizmo.turnText
        x: Math.max(4, Math.min(gizmo.width - width - 4, center.x + 0.3 * reach))
        y: Math.max(4, Math.min(gizmo.height - height - 4, center.y - reach - height))
        color: "#f4f4f4"
        style: Text.Outline
        styleColor: "#a0000000"
        font.pixelSize: 24
    }

    CustomCamera {
        id: gizmoCamera
        position: gizmo.sourceCamera.scenePosition
        rotation: gizmo.sourceCamera.sceneRotation
        projection: gizmo.sourceCamera.projection
    }

    Node {
        position: gizmo.boxCenter
        rotation: gizmo.boxRotation
        // (built 100 long, as Qt's own meshes are)
        scale: Qt.vector3d(gizmo.arm / 100, gizmo.arm / 100, gizmo.arm / 100)

        Model {
            objectName: "cuboidResizeHandleAll"
            visible: gizmo.resizable
            readonly property bool grown: gizmo.lit === "resize:all"
            source: "#Cube"
            scale: grown ? Qt.vector3d(0.13, 0.13, 0.13) : Qt.vector3d(0.1, 0.1, 0.1)
            materials: HandleMaterial { handle: "resize:all"; base: "#f4f4f4" }
        }

        Repeater3D {
            model: [{ axis: "x", turn: Qt.vector3d(0, 0, -90), color: "#ff5555" },
                    { axis: "y", turn: Qt.vector3d(0, 0, 0), color: "#7ee81a" },
                    { axis: "z", turn: Qt.vector3d(90, 0, 0), color: "#559dff" }]

            delegate: Node {
                id: arrow
                required property var modelData
                readonly property string move: "move:" + modelData.axis
                readonly property string resize: "resize:" + modelData.axis
                eulerRotation: modelData.turn
                visible: gizmo.axisUsable(modelData.axis)

                Model {
                    readonly property real thickness: gizmo.lit === arrow.move ? 0.032 : 0.02
                    source: "#Cylinder"
                    y: 48
                    scale: Qt.vector3d(thickness, 0.76, thickness)
                    materials: HandleMaterial { handle: arrow.move; base: arrow.modelData.color }
                }
                Model {
                    objectName: "cuboidMoveHandle" + arrow.modelData.axis.toUpperCase()
                    readonly property real thickness: gizmo.lit === arrow.move ? 0.13 : 0.1
                    source: "#Cone"
                    y: 84
                    scale: Qt.vector3d(thickness, 0.18, thickness)
                    materials: HandleMaterial { handle: arrow.move; base: arrow.modelData.color }
                }
                Model {
                    objectName: "cuboidResizeHandle" + arrow.modelData.axis.toUpperCase()
                    visible: gizmo.resizable
                    readonly property real side: gizmo.lit === arrow.resize ? 0.14 : 0.11
                    source: "#Cube"
                    y: 50
                    scale: Qt.vector3d(side, side, side)
                    materials: HandleMaterial { handle: arrow.resize; base: arrow.modelData.color }
                }
            }
        }

        Repeater3D {
            model: [{ plane: "xy", at: Qt.vector3d(28, 28, 0), turn: Qt.vector3d(0, 0, 0), color: "#559dff" },
                    { plane: "yz", at: Qt.vector3d(0, 28, 28), turn: Qt.vector3d(0, 90, 0), color: "#ff5555" },
                    { plane: "xz", at: Qt.vector3d(28, 0, 28), turn: Qt.vector3d(-90, 0, 0), color: "#7ee81a" }]

            delegate: Model {
                required property var modelData
                objectName: "cuboidMoveHandle" + modelData.plane.toUpperCase()
                source: "#Rectangle"
                position: modelData.at
                eulerRotation: modelData.turn
                scale: gizmo.lit === "move:" + modelData.plane ? Qt.vector3d(0.17, 0.17, 1)
                                                               : Qt.vector3d(0.14, 0.14, 1)
                visible: gizmo.planeUsable(modelData.plane)
                materials: HandleMaterial { handle: "move:" + modelData.plane; base: modelData.color }
            }
        }
    }
}
