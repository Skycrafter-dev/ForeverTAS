import QtQuick
import ForeverTAS.Viewer 1.0
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes

Item {
    id: root

    property var controller
    property var viewer
    property var projector
    // What (x, y) shows, nearest first's hit (the race view's pick as drawn).
    property var pickAt: (x, y) => projector.pick(x, y)
    property bool suppressed: false
    readonly property string targetId: controller.evaluationTargetId
    readonly property var settings: controller.evaluationTargetSettings
    // (the scripted target's end of 0 is the search's end)
    readonly property real evaluationMaximum: settings.maxTimeMode === "horizon"
        || (targetId === "scripted-target" && Number(settings.maxTimeMs) === 0)
        ? Number(controller.simulationHorizonMs) : Number(settings.maxTimeMs)
    onEvaluationMaximumChanged: Qt.callLater(refreshSummary)
    // The selected run's time span, [first, last] ms ([] without a run).
    // Its frames stay in C++ (viewer.selectedRunSampleAt and the like): runs
    // reach hundreds of thousands of frames, too many to hand JavaScript.
    readonly property var runSpan: {
        viewer.selectedRunId
        viewer.runOptions
        return viewer.selectedRunTimeSpan()
    }
    readonly property var selectedPose: controller.poseTargets.selectedTarget
    readonly property var selectedCustom:
        controller.customVolumeTargets.selectedTarget
    property var dragPreview: null
    property var summary: ({ label: "", event: null })
    // A drag may emit many setting changes before the next rendered frame.
    onRunSpanChanged: {
        Qt.callLater(refreshSummary)
        projectionDirty = true
    }
    onTargetIdChanged: Qt.callLater(refreshSummary)
    onSettingsChanged: Qt.callLater(refreshSummary)
    onSelectedPoseChanged: Qt.callLater(refreshSummary)
    onSelectedCustomChanged: Qt.callLater(refreshSummary)
    Component.onCompleted: Qt.callLater(refreshSummary)

    Connections {
        target: root.controller
        function onModifierPassesChanged() {
            Qt.callLater(root.refreshSummary)
        }
        function onSimulationHorizonMsChanged() {
            Qt.callLater(root.refreshSummary)
        }
    }

    Connections {
        target: root.controller.cuboidTargets
        function onSelectedTargetChanged() {
            Qt.callLater(root.refreshSummary)
        }
    }

    function refreshSummary() {
        summary = calculateSummary()
    }
    readonly property var current: calculateCurrent()
    readonly property var condition: {
        const script = controller.conditionScript
        const time = viewer.timeMs
        const selected = viewer.selectedRunId
        return script.trim().length ? viewer.conditionPreview(script) : ({})
    }
    readonly property var telemetryContext: {
        // a scripted target by its name (`#: Name`): Entry time + speed, a saved one
        const scriptName = targetId === "scripted-target" ? ScriptBank.headerName(settings.script ?? "") : ""
        const target = scriptName || (controller.evaluationTargetOptions.find(
            option => option.id === targetId)?.label ?? "")
        const name = qsTr("Target: ") + target + qsTr(" · selected run")
        const detail = [name, summary.label, current]
            .filter(line => line.length > 0).join("\n")
        const hasCondition = condition.available !== undefined
        const conditionColor = condition.available
            ? condition.passed ? AppTheme.success : AppTheme.error
            : AppTheme.viewerOverlayMuted
        const score = Number(summary.score)
        const deadline = Number(settings.targetTimeMs)
        const context = {
            "target.name": target,
            "target.summary": summary.label,
            "target.now": current,
            "target.readout": detail,
            // each value in the colour of the lines reading it
            "conditions.acceptance": !hasCondition ? "" : [{
                text: qsTr("Conditions: ") + (condition.available
                    ? (condition.passed ? qsTr("Pass") : qsTr("Fail")) : (condition.message ?? "")),
                color: conditionColor
            }].concat((condition.segments ?? []).map(segment => ({
                text: " \u00b7 " + segment.text,
                color: segment.passed ? AppTheme.success : AppTheme.error
            })))
        }
        if (Number.isFinite(score))
            context["target.score"] = score
        if (targetId === "stunt-points" && Number.isFinite(deadline))
            context["target.deadline"] = deadline / 1000
        return context
    }
    readonly property var requestedProjectionFrame: {
        const camera = projector.camera
        return [camera.scenePosition, camera.sceneRotation,
                camera.fieldOfView, projector.width, projector.height,
                camera.clipNear]
    }
    property var projectionFrame: null
    property bool projectionDirty: true
    onRequestedProjectionFrameChanged: projectionDirty = true
    FrameAnimation {
        running: root.visible && root.projectionDirty
        onTriggered: {
            root.projectionDirty = false
            root.projectionFrame = root.requestedProjectionFrame
        }
    }
    readonly property var velocityVisual: calculateVelocityVisual()
    readonly property var passColors: ["#b782df", "#f09d6c", "#69bde7",
                                      "#cf7db2", "#8bc46f", "#e4c15d",
                                      "#8e9fe5", "#da7b78", "#60c6b2",
                                      "#c793e6", "#d7ad70", "#9cc96a"]
    function style(id, color, width) {
        return viewer.visualStyleOr(id, {
            throughBlocks: true, color: color, width: width,
            opacity: id === "evaluation:window" ? 0.55 : 1,
            linePattern: id === "condition:threshold" ? "dash" : "solid"
        }, viewer.visualStyleRevision)
    }
    function stroke(style) {
        const color = Qt.lighter(style.color, 1)
        return Qt.rgba(color.r, color.g, color.b,
                       color.a * style.opacity)
    }
    readonly property var windowStyle: style("evaluation:window", "#80e0b4", 4)
    readonly property var horizonStyle: style("simulation:horizon", "#e8b959", 2)
    readonly property var stuntStyle: style("evaluation:stunt-deadline", "#fff276", 2)
    readonly property var pointStyle: style("target:point", "#f6a45a", 2)
    readonly property var velocityStyle: style("target:velocity", "#65d0e2", 3)
    readonly property var finishStyle: style("target:finish", "#fff276", 2)
    readonly property var eventStyle:
        targetId === "precise-finish-time" ? finishStyle
        : targetId === "stunt-points" ? stuntStyle
        : style("evaluation:event", "#fff276", 2)
    readonly property var conditionStyle: style("condition:threshold", "#e47a77", 1.5)
    readonly property var windowHandles: {
        const result = []
        const evaluation = windowRange("evaluation", -1)
        const min = evaluation[0]
        const max = evaluation[1]
        if (Number.isFinite(min) && Number.isFinite(max)) {
            result.push({ kind: "evaluation", endpoint: "minTimeMs",
                          time: min, other: max, index: -1 })
            result.push({ kind: "evaluation", endpoint: "maxTimeMs",
                          time: max, other: min, index: -1 })
        }
        const modifiers = controller.modifierPasses
        for (let index = 0; index < modifiers.length; ++index) {
            if (modifiers[index].enabled === false) continue
            const window = windowRange("modifier", index)
            const start = window[0]
            const end = window[1]
            if (!Number.isFinite(start) || !Number.isFinite(end))
                continue
            result.push({ kind: "modifier", endpoint: "minTimeMs",
                          time: start, other: end, index: index })
            result.push({ kind: "modifier", endpoint: "maxTimeMs",
                          time: end, other: start, index: index })
        }
        if (targetId === "stunt-points") {
            const deadline = stuntTime()
            if (Number.isFinite(deadline))
                result.push({ kind: "stunt", endpoint: "targetTimeMs",
                              time: deadline, index: -1 })
        }
        const horizon = horizonTime()
        if (Number.isFinite(horizon))
            result.push({ kind: "horizon", endpoint: "simulationHorizonMs",
                          time: horizon, index: -1 })
        return result
    }

    objectName: "evaluationRaceOverlay"

    TargetReadout {
        id: readout
        viewer: root.viewer
    }

    // the summary's times and speeds in the units chosen
    Connections {
        target: DurationDisplay
        function onUnitChanged() { Qt.callLater(root.refreshSummary) }
    }
    visible: viewer.loaded && !suppressed
    clip: true
    z: 2.8

    function distance(a, b) {
        return Math.hypot(a.x - b.x, a.y - b.y, a.z - b.z)
    }

    function pointTarget() {
        return readout.point(settings)
    }

    // The Velocity target can aim at a point instead of a fixed direction;
    // the point shows like the Point target's.
    readonly property bool velocityAlignment: targetId === "velocity" && settings.alignmentEnabled === "true"
    readonly property bool showsVelocityDirection: targetId === "velocity"
        && (settings.mode === "projected" || velocityAlignment)
    readonly property bool velocityTowardsPoint: showsVelocityDirection
        && (settings.directionMode ?? "fixed") === "point"
    readonly property bool showsPoint: targetId === "point-target"
                                       || velocityTowardsPoint

    // The velocity direction seen from a car position.
    function directionFrom(position) {
        return readout.direction(settings, position)
    }

    // The pose target's error as the search scores it: distance and angle,
    // each axis weighted (pose_target_evaluator.cpp).
    function sampleAt(time) {
        runSpan
        return viewer.selectedRunSampleAt(time) ?? null
    }

    // What the target reads out (TargetReadout: the run's frames stay in C++).
    function targetRequest() {
        return { targetId: targetId, settings: settings,
                 evaluationMaximum: evaluationMaximum,
                 evaluationStartMs: controller.evaluationStartMs(),
                 horizonMs: Number(controller.simulationHorizonMs),
                 pose: selectedPose,
                 cuboid: controller.cuboidTargets.selectedTarget,
                 custom: selectedCustom }
    }

    function calculateSummary() {
        runSpan
        return readout.summary(targetRequest())
    }

    function calculateCurrent() {
        // A live "Now" reading uses this pose and target, not the search
        // window or any run history. The summary still gets targetRequest()
        // in full. Constructing it here validated the whole modifier stack
        // on every movement, even for targets that have no "Now" readout.
        return readout.now({ targetId: targetId, settings: settings, pose: selectedPose },
                           viewer.carPosition, viewer.carRotation, viewer.carVelocity)
    }

    function projected(position) {
        const cameraFrame = projectionFrame
        if (!cameraFrame)
            return null
        const point = projector.mapFrom3DScene(position)
        return point && point.z > 0 ? point : null
    }

    function markerPaths(position, radius, square) {
        if (!position)
            return []
        const point = projected(position)
        if (!point)
            return []
        if (square)
            return [[Qt.point(point.x - radius, point.y - radius),
                     Qt.point(point.x + radius, point.y - radius),
                     Qt.point(point.x + radius, point.y + radius),
                     Qt.point(point.x - radius, point.y + radius),
                     Qt.point(point.x - radius, point.y - radius)]]
        const circle = []
        for (let step = 0; step <= 24; ++step) {
            const angle = step * Math.PI / 12
            circle.push(Qt.point(point.x + radius * Math.cos(angle),
                                 point.y + radius * Math.sin(angle)))
        }
        return [circle]
    }

    // The run's frames in [minimum, maximum] on screen.
    function windowPaths(minimum, maximum) {
        const cameraFrame = projectionFrame
        runSpan
        if (!cameraFrame)
            return []
        return viewer.projectedSelectedRunPaths(
            cameraFrame[0], cameraFrame[1], cameraFrame[2],
            cameraFrame[3], cameraFrame[4], cameraFrame[5], minimum, maximum)
    }

    function windowMarkerPaths(minimum, maximum, radius) {
        return markerPaths(sampleAt(minimum)?.position, radius, true)
            .concat(markerPaths(sampleAt(maximum)?.position, radius, true))
    }

    function linePaths(start, end) {
        if (!start || !end)
            return []
        const a = projected(start)
        const b = projected(end)
        return a && b ? [[Qt.point(a.x, a.y), Qt.point(b.x, b.y)]] : []
    }

    function calculateVelocityVisual() {
        const result = { axis: [], arrow: [], cone: [] }
        // the direction only when the target uses it
        if (!showsVelocityDirection)
            return result
        const start = viewer.carPosition
        const axis = directionFrom(start)
        const length = Math.max(4, viewer.carVelocity.length())
        const end = Qt.vector3d(start.x + axis.x * length,
                                start.y + axis.y * length,
                                start.z + axis.z * length)
        const a = projected(start)
        const b = projected(end)
        if (!a || !b)
            return result
        result.axis = [[Qt.point(a.x, a.y), Qt.point(b.x, b.y)]]
        // The signed projection uses the axis even when its alignment
        // threshold is off. Do not draw the disabled alignment guide.
        if (!velocityAlignment)
            return result
        const angle = Math.atan2(b.y - a.y, b.x - a.x)
        result.arrow = [[Qt.point(b.x - 12 * Math.cos(angle - 0.45),
                                  b.y - 12 * Math.sin(angle - 0.45)),
                         Qt.point(b.x, b.y),
                         Qt.point(b.x - 12 * Math.cos(angle + 0.45),
                                  b.y - 12 * Math.sin(angle + 0.45))]]
        const threshold = Number(settings.minAlignmentPercent)
        if (!Number.isFinite(threshold) || threshold <= -100 || threshold >= 100)
            return result
        const halfAngle = Math.acos(threshold / 100)
        const perpendicularLength = Math.hypot(axis.z, axis.x)
        const perpendicular = perpendicularLength > 1e-6
            ? Qt.vector3d(-axis.z / perpendicularLength, 0,
                          axis.x / perpendicularLength)
            : Qt.vector3d(1, 0, 0)
        for (const side of [-1, 1]) {
            const edge = Qt.vector3d(
                start.x + (axis.x * Math.cos(halfAngle)
                           + side * perpendicular.x * Math.sin(halfAngle))
                          * length,
                start.y + axis.y * Math.cos(halfAngle) * length,
                start.z + (axis.z * Math.cos(halfAngle)
                           + side * perpendicular.z * Math.sin(halfAngle))
                          * length)
            result.cone = result.cone.concat(linePaths(start, edge))
        }
        return result
    }

    function conditionPlaneCorners() {
        const axis = condition.thresholdAxis
        if (!axis)
            return []
        const value = condition.thresholdValue
        const minimum = viewer.sceneBoundsMin
        const maximum = viewer.sceneBoundsMax
        const pad = 4
        let corners
        if (axis === 1) {
            corners = [Qt.vector3d(value, minimum.y - pad, minimum.z - pad),
                       Qt.vector3d(value, maximum.y + pad, minimum.z - pad),
                       Qt.vector3d(value, maximum.y + pad, maximum.z + pad),
                       Qt.vector3d(value, minimum.y - pad, maximum.z + pad)]
        } else if (axis === 2) {
            corners = [Qt.vector3d(minimum.x - pad, value, minimum.z - pad),
                       Qt.vector3d(maximum.x + pad, value, minimum.z - pad),
                       Qt.vector3d(maximum.x + pad, value, maximum.z + pad),
                       Qt.vector3d(minimum.x - pad, value, maximum.z + pad)]
        } else {
            corners = [Qt.vector3d(minimum.x - pad, minimum.y - pad, value),
                       Qt.vector3d(maximum.x + pad, minimum.y - pad, value),
                       Qt.vector3d(maximum.x + pad, maximum.y + pad, value),
                       Qt.vector3d(minimum.x - pad, maximum.y + pad, value)]
        }
        return corners
    }

    function conditionPlanePaths() {
        const path = []
        const corners = conditionPlaneCorners()
        for (const corner of corners) {
            const screen = projected(corner)
            if (screen)
                path.push(Qt.point(screen.x, screen.y))
        }
        if (path.length < 2)
            return []
        path.push(path[0])
        return [path]
    }

    function nearestSampleTime(position) {
        return nearestProjectedSample(position, -Infinity, Infinity).time
    }

    function windowRange(kind, index) {
        if (dragPreview && dragPreview.kind === kind
            && dragPreview.index === index)
            return [dragPreview.minimum, dragPreview.maximum]
        const settingsForRange = kind === "evaluation" ? settings
            : controller.modifierPasses[index]?.settings
        // (the scripted target's end of 0 is the search's end)
        const toSearchEnd = settingsForRange && (settingsForRange.maxTimeMode === "horizon"
            || (kind === "evaluation" && targetId === "scripted-target" && Number(settingsForRange.maxTimeMs) === 0))
        return settingsForRange
            ? [Number(settingsForRange.minTimeMs),
               toSearchEnd
                   ? Math.max(0, Number(controller.simulationHorizonMs)
                              - (kind === "modifier" ? viewer.tickDurationMs : 0))
                   : Number(settingsForRange.maxTimeMs)] : [-1, -1]
    }

    function horizonTime() {
        return dragPreview?.kind === "horizon"
            ? dragPreview.time : Number(controller.simulationHorizonMs)
    }

    function stuntTime() {
        return dragPreview?.kind === "stunt"
            ? dragPreview.time : Number(settings.targetTimeMs)
    }

    // The point along the run on screen nearest a position, in [minimum,
    // maximum]: {time, distance}.
    function nearestProjectedSample(position, minimum, maximum) {
        const cameraFrame = projectionFrame
        if (!cameraFrame)
            return { time: -1, distance: Infinity }
        return viewer.nearestProjectedSelectedRunSample(
            cameraFrame[0], cameraFrame[1], cameraFrame[2],
            cameraFrame[3], cameraFrame[4], cameraFrame[5],
            Qt.point(position.x, position.y), minimum, maximum)
    }

    function handleStyle(handle) {
        return handle.kind === "evaluation" ? windowStyle
             : handle.kind === "modifier"
               ? style("modifier:" + handle.index,
                       passColors[handle.index % passColors.length], 2)
             : handle.kind === "stunt" ? stuntStyle : horizonStyle
    }

    function canDragAt(layer, position, time) {
        if (layer.throughBlocks)
            return true
        const sample = sampleAt(time)
        if (!sample)
            return false
        const picked = root.pickAt(position.x, position.y)
        if (!picked.objectHit)
            return true
        const camera = projector.camera.scenePosition
        return distance(camera, picked.scenePosition) + 0.1
               >= distance(camera, sample.position)
    }

    function targetDragLocked(hit) {
        return Preferences.targetMouseEditingLocked
            && (hit.kind === "evaluation" || hit.kind === "stunt")
    }

    function dragCandidates(position) {
        if (controller.running || !runSpan.length)
            return []
        if (nearestProjectedSample(position, -Infinity, Infinity).distance > 25)
            return []
        const handles = []
        for (const handle of windowHandles) {
            if (targetDragLocked(handle)) continue
            const layer = handleStyle(handle)
            if (!layer.visible)
                continue
            const sample = sampleAt(handle.time)
            const point = sample ? projected(sample.position) : null
            if (!point)
                continue
            const distance = Math.hypot(position.x - point.x,
                                        position.y - point.y)
            if (distance <= 12 && canDragAt(layer, position, handle.time))
                handles.push({ hit: handle, distance: distance })
        }
        if (handles.length) {
            handles.sort((a, b) => a.distance - b.distance)
            return handles.map(candidate => candidate.hit)
        }
        const evaluation = windowRange("evaluation", -1)
        const ranges = [{ kind: "evaluation", index: -1,
                          minimum: evaluation[0], maximum: evaluation[1],
                          style: windowStyle }]
        for (let index = 0; index < controller.modifierPasses.length; ++index) {
            if (controller.modifierPasses[index].enabled === false) continue
            const pass = windowRange("modifier", index)
            ranges.push({ kind: "modifier", index: index,
                          minimum: pass[0], maximum: pass[1],
                          style: style("modifier:" + index,
                              passColors[index % passColors.length], 2) })
        }
        const paths = []
        for (const range of ranges) {
            if (targetDragLocked(range)) continue
            if (!range.style.visible || !Number.isFinite(range.minimum)
                || !Number.isFinite(range.maximum)
                || range.maximum <= range.minimum)
                continue
            const nearest = nearestProjectedSample(
                position, range.minimum, range.maximum)
            const distance = nearest.distance
            if (nearest.time >= 0 && distance <= Math.max(9, range.style.width + 5)
                && canDragAt(range.style, position, nearest.time)) {
                paths.push({ distance: distance,
                             hit: { kind: range.kind, index: range.index,
                                    endpoint: "range", time: nearest.time,
                                    minimum: range.minimum,
                                    maximum: range.maximum } })
            }
        }
        paths.sort((a, b) => a.distance - b.distance)
        return paths.map(candidate => candidate.hit)
    }

    function dragHit(position, cycle) {
        const candidates = dragCandidates(position)
        return candidates.length
            ? candidates[(cycle ?? 0) % candidates.length] : null
    }

    function applyDrag(hit, time) {
        if (!hit || time < 0 || controller.running || targetDragLocked(hit))
            return
        time = Math.round(time / 10) * 10
        const start = Math.ceil(runSpan[0] / 10) * 10
        const end = Math.floor(runSpan[1] / 10) * 10
        if (hit.endpoint === "range") {
            const delta = Math.max(start - hit.minimum,
                Math.min(end - hit.maximum, time - hit.time))
            const minimum = Math.round((hit.minimum + delta) / 10) * 10
            const maximum = Math.round((hit.maximum + delta) / 10) * 10
            dragPreview = { kind: hit.kind, index: hit.index,
                            minimum: minimum, maximum: maximum }
            return
        }
        let next = Math.max(start, Math.min(end, time))
        if (hit.endpoint === "minTimeMs")
            next = Math.min(next, Math.floor((hit.other - 10) / 10) * 10)
        else if (hit.endpoint === "maxTimeMs")
            next = Math.max(next, Math.ceil((hit.other + 10) / 10) * 10)
        else if (hit.kind === "horizon")
            next = Math.max(10, next)
        if (hit.kind === "evaluation" || hit.kind === "modifier") {
            const range = windowRange(hit.kind, hit.index)
            dragPreview = { kind: hit.kind, index: hit.index,
                            minimum: hit.endpoint === "minTimeMs"
                                ? next : range[0],
                            maximum: hit.endpoint === "maxTimeMs"
                                ? next : range[1] }
        } else {
            dragPreview = { kind: hit.kind, index: hit.index, time: next }
        }
    }

    function commitDrag(hit) {
        const preview = dragPreview
        if (hit && (controller.running || targetDragLocked(hit))) {
            dragPreview = null
            return
        }
        if (!hit || !preview)
            return
        if (preview.kind === "horizon") {
            controller.simulationHorizonMs = String(preview.time)
        } else if (preview.kind === "stunt") {
            controller.setEvaluationTargetSetting("targetTimeMs",
                                                  String(preview.time))
        } else {
            const previous = hit.kind === "evaluation"
                ? [Number(settings.minTimeMs), Number(settings.maxTimeMs)]
                : [Number(controller.modifierPasses[hit.index]
                          .settings.minTimeMs),
                   Number(controller.modifierPasses[hit.index]
                          .settings.maxTimeMs)]
            const set = (key, value) => {
                if (key === "maxTimeMs") {
                    if (hit.kind === "evaluation")
                        controller.setEvaluationTargetSetting("maxTimeMode", "fixed")
                    else
                        controller.setModifierPassSetting(hit.index, "maxTimeMode", "fixed")
                }
                if (hit.kind === "evaluation")
                    controller.setEvaluationTargetSetting(key, String(value))
                else
                    controller.setModifierPassSetting(hit.index, key,
                                                      String(value))
            }
            if (hit.endpoint === "minTimeMs") {
                // (its end stays as it is, also "until the search end")
                set("minTimeMs", preview.minimum)
            } else if (hit.endpoint === "maxTimeMs") {
                set("maxTimeMs", preview.maximum)
            } else if (preview.minimum > previous[0]) {
                set("maxTimeMs", preview.maximum)
                set("minTimeMs", preview.minimum)
            } else {
                set("minTimeMs", preview.minimum)
                set("maxTimeMs", preview.maximum)
            }
        }
        dragPreview = null
    }

    function dragPreviewText(hit) {
        if (!hit || !dragPreview)
            return ""
        if (hit.kind === "horizon")
            return qsTr("Simulation horizon: %1").arg(DurationDisplay.text(dragPreview.time, DurationDisplay.unit))
        if (hit.kind === "stunt")
            return qsTr("Stunt deadline: %1").arg(DurationDisplay.text(dragPreview.time, DurationDisplay.unit))
        const title = hit.kind === "evaluation"
            ? qsTr("Evaluation window")
            : qsTr("Pass %1").arg(hit.index + 1)
        return qsTr("%1: %2 - %3")
            .arg(title).arg(DurationDisplay.text(dragPreview.minimum, DurationDisplay.unit))
            .arg(DurationDisplay.text(dragPreview.maximum, DurationDisplay.unit))
    }

    function dragHint(hit) {
        if (!hit)
            return ""
        if (hit.kind === "stunt")
            return qsTr("Drag stunt deadline")
        if (hit.kind === "horizon")
            return qsTr("Drag simulation horizon")
        const part = hit.endpoint === "range" ? qsTr("window")
                   : hit.endpoint === "minTimeMs" ? qsTr("start")
                                                    : qsTr("end")
        return hit.kind === "evaluation"
            ? qsTr("Drag evaluation %1").arg(part)
            : qsTr("Drag pass %1 %2").arg(hit.index + 1).arg(part)
    }

    Shape {
        objectName: "evaluationOverlayShapes"
        anchors.fill: parent
        visible: root.viewer.runCount > 0
        asynchronous: false

        ShapePath {
            strokeColor: root.stroke(root.windowStyle)
            strokeWidth: root.windowStyle.width
            strokeStyle: root.windowStyle.linePattern === "dash"
                ? ShapePath.DashLine : ShapePath.SolidLine
            fillColor: "transparent"
            PathMultiline {
                objectName: "evaluationWindowPath"
                paths: root.windowStyle.visible && root.windowStyle.throughBlocks
                    ? root.windowPaths(root.windowRange("evaluation", -1)[0],
                                       root.windowRange("evaluation", -1)[1]) : []
            }
        }
        ShapePath {
            strokeColor: root.stroke(root.windowStyle)
            strokeWidth: root.windowStyle.width
            fillColor: "transparent"
            PathMultiline {
                paths: root.windowStyle.visible && root.windowStyle.throughBlocks
                    ? root.windowMarkerPaths(
                        root.windowRange("evaluation", -1)[0],
                        root.windowRange("evaluation", -1)[1], 4) : []
            }
        }
        ShapePath {
            strokeColor: root.stroke(root.horizonStyle)
            strokeWidth: root.horizonStyle.width
            fillColor: "transparent"
            PathMultiline {
                paths: root.horizonStyle.visible
                       && root.horizonStyle.throughBlocks
                    ? root.markerPaths(root.sampleAt(
                    root.horizonTime())?.position,
                    5, true) : []
            }
        }
        ShapePath {
            strokeColor: root.stroke(root.eventStyle)
            strokeWidth: root.eventStyle.width
            fillColor: "transparent"
            PathMultiline {
                paths: root.eventStyle.visible
                       && root.eventStyle.throughBlocks
                    ? root.markerPaths(root.targetId === "stunt-points"
                                       ? root.sampleAt(root.stuntTime())?.position
                                       : root.summary.event?.position,
                                       7, false) : []
            }
        }
        ShapePath {
            strokeColor: root.stroke(root.pointStyle)
            strokeWidth: root.pointStyle.width
            fillColor: "transparent"
            PathMultiline {
                paths: root.pointStyle.visible
                    && root.pointStyle.throughBlocks
                    && root.showsPoint
                    ? root.markerPaths(root.pointTarget(), 9, false) : []
            }
        }
        ShapePath {
            strokeColor: root.stroke(root.pointStyle)
            strokeWidth: root.pointStyle.width
            strokeStyle: ShapePath.DashLine
            dashPattern: [5, 4]
            fillColor: "transparent"
            PathMultiline {
                paths: root.pointStyle.visible
                    && root.pointStyle.throughBlocks
                    && root.targetId === "point-target"
                    ? root.linePaths(root.summary.event?.position,
                                     root.pointTarget()) : []
            }
        }
        ShapePath {
            strokeColor: root.stroke(root.velocityStyle)
            strokeWidth: root.velocityStyle.width
            fillColor: "transparent"
            PathMultiline { paths: root.velocityStyle.visible
                                   && root.velocityStyle.throughBlocks
                                   ? root.velocityVisual.axis : [] }
        }
        ShapePath {
            strokeColor: root.stroke(root.velocityStyle)
            strokeWidth: root.velocityStyle.width
            fillColor: "transparent"
            PathMultiline { paths: root.velocityStyle.visible
                                   && root.velocityStyle.throughBlocks
                                   ? root.velocityVisual.arrow : [] }
        }
        ShapePath {
            strokeColor: root.stroke(root.velocityStyle)
            strokeWidth: root.velocityStyle.width
            strokeStyle: ShapePath.DashLine
            dashPattern: [4, 4]
            fillColor: "transparent"
            PathMultiline { paths: root.velocityStyle.visible
                                   && root.velocityStyle.throughBlocks
                                   ? root.velocityVisual.cone : [] }
        }
        ShapePath {
            strokeColor: root.stroke(root.conditionStyle)
            strokeWidth: root.conditionStyle.width
            strokeStyle: root.conditionStyle.linePattern === "dash"
                ? ShapePath.DashLine : ShapePath.SolidLine
            dashPattern: [6, 5]
            fillColor: "transparent"
            PathMultiline { paths: root.conditionStyle.visible
                                   && root.conditionStyle.throughBlocks
                                   ? root.conditionPlanePaths() : [] }
        }
    }

    Repeater {
        model: root.controller.modifierPasses

        delegate: Shape {
            id: passShape
            required property int index
            required property var modelData
            readonly property color passColor:
                root.passColors[index % root.passColors.length]
            readonly property var layerStyle:
                root.style("modifier:" + index, passColor, 2)
            readonly property var passSettings:
                root.windowRange("modifier", index)

            anchors.fill: parent
            visible: root.viewer.runCount > 0
                     && modelData.enabled !== false
                     && layerStyle.visible && layerStyle.throughBlocks
            asynchronous: false

            ShapePath {
                strokeColor: root.stroke(passShape.layerStyle)
                strokeWidth: passShape.layerStyle.width
                strokeStyle: passShape.layerStyle.linePattern === "dash"
                    ? ShapePath.DashLine : ShapePath.SolidLine
                fillColor: "transparent"
                PathMultiline {
                    paths: root.windowPaths(
                        passShape.passSettings[0],
                        passShape.passSettings[1])
                }
            }
            ShapePath {
                strokeColor: root.stroke(passShape.layerStyle)
                strokeWidth: passShape.layerStyle.width
                fillColor: "transparent"
                PathMultiline {
                    paths: root.windowMarkerPaths(
                        passShape.passSettings[0],
                        passShape.passSettings[1], 3)
                }
            }
        }
    }

    MouseArea {
        id: worldDragArea
        objectName: "evaluationWorldDragArea"
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton
        property var activeHit: null
        property var hoveredHit: null
        property point lastPressPosition: Qt.point(-100, -100)
        property real lastPressTime: 0
        property int overlapIndex: 0
        property bool movedDuringDrag: false
        property real lastDragTime: -1
        cursorShape: activeHit || hoveredHit ? Qt.OpenHandCursor
                                             : Qt.ArrowCursor
        onPressed: mouse => {
            const position = Qt.point(mouse.x, mouse.y)
            const candidates = root.dragCandidates(position)
            const now = Date.now()
            if (now - lastPressTime < 800
                && Math.hypot(position.x - lastPressPosition.x,
                              position.y - lastPressPosition.y) < 12)
                overlapIndex = (overlapIndex + 1) % Math.max(1, candidates.length)
            else
                overlapIndex = 0
            activeHit = candidates[overlapIndex] ?? null
            lastDragTime = activeHit ? activeHit.time : -1
            lastPressPosition = position
            lastPressTime = now
            movedDuringDrag = false
            if (!activeHit)
                mouse.accepted = false
        }
        // A fast mouse sends a move every millisecond: a drag looks along the
        // run once per frame, where the pointer is then; a hover at most
        // every 8 ms (no timer or frame callback for it: those draw frames,
        // and hovering changes nothing drawn).
        property var pendingPosition: null
        property real lastHoverTime: 0
        FrameAnimation {
            running: worldDragArea.pendingPosition !== null
            onTriggered: worldDragArea.applyPendingPosition()
        }
        function applyPendingPosition() {
            const position = pendingPosition
            pendingPosition = null
            if (position)
                moveTo(position)
        }
        onPositionChanged: mouse => {
            const position = Qt.point(mouse.x, mouse.y)
            if (pressed && activeHit) {
                pendingPosition = position
                return
            }
            const now = Date.now()
            if (now - lastHoverTime < 8)
                return
            lastHoverTime = now
            moveTo(position)
        }
        function moveTo(position) {
            if (pressed && activeHit) {
                if (Math.hypot(position.x - lastPressPosition.x,
                               position.y - lastPressPosition.y) > 3)
                    movedDuringDrag = true
                if (movedDuringDrag) {
                    const global = root.nearestProjectedSample(
                        position, -Infinity, Infinity)
                    const nearby = root.nearestProjectedSample(
                        position, lastDragTime - 1000,
                        lastDragTime + 1000)
                    const time = nearby.time >= 0
                        && nearby.distance <= global.distance + 6
                        ? nearby.time : global.time
                    if (time >= 0) {
                        lastDragTime = time
                        root.applyDrag(activeHit, time)
                    }
                }
            } else {
                hoveredHit = root.dragHit(position)
            }
        }
        onReleased: {
            applyPendingPosition()
            root.commitDrag(activeHit)
            if (movedDuringDrag)
                lastPressTime = 0
            activeHit = null
        }
        onCanceled: {
            pendingPosition = null
            root.dragPreview = null
            lastPressTime = 0
            activeHit = null
        }
        onExited: hoveredHit = null
        ToolTip.visible: worldDragArea.containsMouse
                         && (activeHit || hoveredHit)
        ToolTip.delay: activeHit ? 0 : 500
        ToolTip.text: activeHit && root.dragPreview
            ? root.dragPreviewText(activeHit)
            : root.dragHint(activeHit ?? hoveredHit)
    }


    // Checkpoint map slots and the finish, over their triggers, whatever the
    // target; the one the Distance or Checkpoint time target aims for stands
    // out. (Graphics > Overlays > Checkpoint numbers turns them off.)
    Repeater {
        model: !root.suppressed && Preferences.checkpointNumbers ? root.viewer.checkpointTriggers : []
        Label {
            required property var modelData
            readonly property var point: {
                root.projectionFrame
                return root.projected(modelData.top)
            }
            readonly property bool targeted: (root.targetId === "distance-target" || root.targetId === "checkpoint-time")
                && (modelData.finish
                    ? root.settings.eventType === "finish"
                    : root.settings.eventType !== "finish"
                      && Number(root.settings.checkpointSlot) === modelData.slot)
            visible: point !== null
            x: (point ? point.x : 0) - width / 2
            y: (point ? point.y : 0) - height - 4
            text: modelData.finish ? qsTr("Finish") : String(modelData.slot)
            color: targeted ? AppTheme.textOnAccent : AppTheme.text
            font.pixelSize: 12
            font.weight: Font.DemiBold
            padding: 4
            leftPadding: 7
            rightPadding: 7
            background: Rectangle {
                radius: 6
                color: parent.targeted ? AppTheme.accent : Qt.rgba(0, 0, 0, 0.55)
                border.width: 1
                border.color: Qt.rgba(1, 1, 1, 0.25)
            }
        }
    }
}
