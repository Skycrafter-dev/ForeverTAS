import QtQuick

// Visual coordinator only. Every step has a live semantic anchor and an
// explicit native activation. An end-of-animation callback is not a
// painted frame, so wait for frameSwapped before doing anything visible.
Item {
    id: trail
    objectName: "localActionTrail"
    anchors.fill: parent
    enabled: false
    z: 100000
    visible: active || parked || waitingPaint || flying

    required property var session
    property int mode: 0
    property var queue: []
    property var step: null
    property var stillValid: null
    property var onInterrupted: null
    property var onFinished: null
    property int generation: 0
    property int stepNumber: 0
    property int paintedFrame: 0
    property int lastActionFrame: 0
    property string phase: ""
    property string action: ""
    property string targetKey: ""
    property bool active: false
    property bool flying: false
    property bool waitingPaint: false
    property bool waitingEffectPaint: false
    property bool effectPresented: false
    property bool landed: false
    property bool applying: false
    property bool parked: false
    property real travel: 0
    property real pulse: 1
    property int waited: 0
    property point origin: Qt.point(0, 0)
    // Keep a screen-space parking point even after the transient arrow fades.
    // A second command (or taking over mid-flight) starts at the last visible tip.
    property bool hasRestingPoint: false
    property point restingPoint: Qt.point(0, 0)
    property rect targetRect: Qt.rect(0, 0, 0, 0)
    property point intendedTip: Qt.point(0, 0)
    readonly property bool hasTarget: targetRect.width > 0 && targetRect.height > 0
    readonly property bool pointerVisible: hasTarget && (flying || waitingPaint || landed || parked)
    readonly property real tipX: pointAt(travel).x
    readonly property real tipY: pointAt(travel).y
    readonly property var host: trail.Window.window
    signal aboutToAct(string name, int row, int frame)
    signal observed(string name, int row, int frame)

    onSessionChanged: if (!applying) clear()
    onModeChanged: clear()

    function clear(silent) {
        if (pointerVisible && Number.isFinite(tipX) && Number.isFinite(tipY)) {
            restingPoint = Qt.point(tipX, tipY)
            hasRestingPoint = true
        }
        const callback = active ? onInterrupted : null
        ++generation
        active = flying = waitingPaint = waitingEffectPaint = landed = parked = false
        step = stillValid = onInterrupted = onFinished = null
        queue = []
        targetRect = Qt.rect(0, 0, 0, 0)
        targetKey = action = phase = ""
        flight.stop()
        ripple.stop()
        settle.stop()
        frameDeadline.stop()
        effectDwell.stop()
        effectPresented = false
        if (callback && !silent)
            callback()
    }
    function intersect(a, b) {
        const x = Math.max(a.x, b.x), y = Math.max(a.y, b.y)
        return Qt.rect(x, y, Math.max(0, Math.min(a.x + a.width, b.x + b.width) - x),
                      Math.max(0, Math.min(a.y + a.height, b.y + b.height) - y))
    }
    function liveRect(item) {
        const empty = Qt.rect(0, 0, 0, 0)
        if (!item || !item.visible || !item.width || !item.height || item.Window.window !== host)
            return empty
        let box = item.mapToItem(trail, 0, 0, item.width, item.height)
        for (let ancestor = item; ancestor; ancestor = ancestor.parent) {
            if (!ancestor.visible || ancestor.opacity < 0.05)
                return empty
            if (ancestor.clip)
                box = intersect(box, ancestor.mapToItem(trail, 0, 0, ancestor.width, ancestor.height))
        }
        box = intersect(box, Qt.rect(0, 0, width, height))
        return box.width >= 4 && box.height >= 4 ? box : empty
    }
    function center(rect) { return Qt.point(rect.x + rect.width * 0.5, rect.y + rect.height * 0.5) }
    function pointAt(t) {
        const b = center(targetRect)
        const u = 1 - (1 - t) * (1 - t)
        const bend = Math.min(20, Math.abs(b.x - origin.x) * 0.05)
        return Qt.point(origin.x + u * (b.x - origin.x),
                        origin.y + u * (b.y - origin.y) - bend * u * (1-u) * 4)
    }
    function follow(id, steps, source, check, complete, interrupted) {
        clear()
        if (!steps.length || mode !== 0 || !host)
            return false
        const rect = liveRect(source)
        origin = hasRestingPoint
            ? Qt.point(Math.max(0,Math.min(width,restingPoint.x)), Math.max(0,Math.min(height,restingPoint.y)))
            : (rect.width ? center(rect) : Qt.point(width/2, height/2))
        action = id
        phase = "prepared"
        active = true
        stepNumber = 0
        queue = steps
        stillValid = check
        onFinished = complete
        onInterrupted = interrupted
        nextStep()
        return true
    }
    function nextStep() {
        if (!active)
            return
        while (stepNumber < queue.length && queue[stepNumber].skip && queue[stepNumber].skip())
            ++stepNumber
        if (stepNumber >= queue.length) {
            const callback = onFinished
            active = false
            phase = "ok"
            parked = landed = hasTarget
            onInterrupted = onFinished = stillValid = null
            queue = []
            step = null
            settle.restart()
            if (callback) callback()
            return
        }
        if (hasTarget)
            origin = Qt.point(tipX, tipY)
        step = queue[stepNumber++]
        targetKey = step.kind
        travel = 0
        waited = 0
        flying = waitingPaint = waitingEffectPaint = landed = false
        if (!stillValid()) {
            clear()
            return
        }
        refresh()
    }
    // What the last step opened is still moving into place (a folded group
    // unfolds): the next step's control is not where it will be yet.
    function stillOpening() { return waitingEffectPaint && !!step?.opening && step.opening() }
    function refresh() {
        if (!active || !step || applying)
            return
        if (!stillValid()) {
            clear()
            return
        }
        const rect = liveRect(step.anchor())
        if (!rect.width) {
            if (stillOpening())
                return
            if (flying || waitingPaint || ++waited > 20)
                clear()
            return
        }
        targetRect = rect
        if (flying || waitingPaint || landed)
            return
        flying = true
        const end = center(rect)
        const distance = Math.hypot(end.x - origin.x, end.y - origin.y)
        const composed = action === "search.compose"
        flight.duration = composed ? Math.max(82, Math.min(190, 80 + distance * 0.32))
                                   : Math.max(115, Math.min(255, 104 + distance * 0.40))
        flight.restart()
    }
    function atArrivalFrame() {
        if (!active || applying)
            return
        if (waitingEffectPaint) {
            if (!effectPresented) {
                effectPresented = true
                // Give the actually presented menu, selection, or pending state
                // a short readable beat, including the final checked state.
                effectDwell.restart()
            }
            return
        }
        if (!waitingPaint)
            return
        ++paintedFrame
        const rect = liveRect(step.anchor()), c = center(rect)
        if (!stillValid() || !rect.width) {
            clear()
            return
        }
        if (Math.hypot(c.x - intendedTip.x, c.y - intendedTip.y) > 1.5) {
            targetRect = rect
            intendedTip = c
            host.update()
            return
        }
        const token = generation
        const thisStep = step
        waitingPaint = false
        landed = true
        frameDeadline.stop()
        // The frame queue has already received the settled cursor. Run the
        // normal controller/selection method on the next UI event.
        Qt.callLater(function() {
            if (token !== trail.generation || !trail.active || !trail.stillValid()) {
                if (token === trail.generation) trail.clear()
                return
            }
            const now = trail.liveRect(thisStep.anchor())
            const tip = trail.center(now)
            if (!now.width || Math.hypot(tip.x - c.x, tip.y - c.y) > 1.5) {
                trail.clear()
                return
            }
            trail.aboutToAct(thisStep.kind, thisStep.row || 0, trail.paintedFrame)
            trail.applying = true
            let applied = false
            try {
                applied = thisStep.arrive() !== false
            } finally {
                trail.applying = false
            }
            if (token !== trail.generation)
                return
            if (!applied) {
                trail.clear()
                return
            }
            trail.lastActionFrame = trail.paintedFrame
            trail.observed(thisStep.kind, thisStep.row || 0, trail.lastActionFrame)
            trail.rippleFrom(tip)
            // The new menu, selection, or pending checkbox must paint
            // before the next flight (or the final document commit).
            trail.effectPresented = false
            trail.waitingEffectPaint = true
            frameDeadline.restart()
            trail.host.update()
        })
    }

    Connections {
        target: trail.host
        function onFrameSwapped() { trail.atArrivalFrame() }
    }
    Timer { interval: 16; repeat: true; running: trail.active; onTriggered: trail.refresh() }
    Timer {
        id: effectDwell
        interval: trail.action === "search.compose" ? 43 : 56
        onTriggered: {
            if (!trail.active || !trail.waitingEffectPaint)
                return
            frameDeadline.stop()
            if (trail.stillOpening()) {
                restart()
                return
            }
            trail.waitingEffectPaint = false
            trail.nextStep()
        }
    }
    Timer { id: frameDeadline; interval: 680; onTriggered: trail.clear() }
    Timer { id: settle; interval: 440; onTriggered: trail.clear(true) }
    NumberAnimation {
        id: flight
        target: trail
        property: "travel"
        from: 0; to: 1
        onFinished: {
            if (!trail.active || !trail.hasTarget)
                return
            trail.flying = false
            trail.waitingPaint = true
            trail.intendedTip = trail.center(trail.targetRect)
            frameDeadline.restart()
            trail.host.update()
        }
    }

    property point ringAt: Qt.point(0, 0)
    function rippleFrom(point) {
        ringAt = point
        ripple.restart()
    }
    NumberAnimation {
        id: ripple
        target: trail
        property: "pulse"
        from: 0; to: 1
        duration: 170
        easing.type: Easing.OutCubic
    }
    Rectangle {
        visible: trail.pointerVisible && trail.pulse < 1
        width: 8 + trail.pulse * 26
        height: width
        radius: width/2
        x: trail.ringAt.x - width/2
        y: trail.ringAt.y - height/2
        color: "transparent"
        opacity: (1 - trail.pulse) * 0.8
        border.width: 1.7
        border.color: AppTheme.focus
    }
    Canvas {
        objectName: "localActionPointer"
        visible: trail.pointerVisible
        width: 28
        height: 34
        x: trail.tipX - 3
        y: trail.tipY - 3
        antialiasing: true
        onPaint: {
            const p = getContext("2d")
            p.reset()
            p.beginPath()
            p.moveTo(3, 3); p.lineTo(3.6, 25.2); p.lineTo(9.4, 20.1)
            p.lineTo(13.7, 30); p.lineTo(18.5, 28); p.lineTo(14.1, 18.5)
            p.lineTo(22.8, 18.3); p.closePath()
            p.fillStyle = "#ffffff"; p.fill()
            p.strokeStyle = "#101521"; p.lineWidth = 2.2; p.lineJoin = "round"; p.stroke()
            p.beginPath(); p.moveTo(13.6, 24.5); p.lineTo(15.1, 28)
            p.strokeStyle = AppTheme.accent.toString(); p.lineWidth = 2.3; p.stroke()
        }
    }
}
