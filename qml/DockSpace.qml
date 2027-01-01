import QtQuick
import QtCore
import ForeverTAS.Viewer 1.0

// Holds the DockPanel children and arranges them, ImGui style: panels dock
// to any edge of the window or of another panel, stack as tabs, or float.
// The race view gets what is left (layout.center). The arrangement itself
// lives in the C++ DockLayout; this item draws it and handles the mouse.
Item {
    id: space

    // The default arrangement for a given area size: DockLayout's state
    // (JSON); used on first run and by View > Reset layout.
    property var defaultLayout: function(width, height) { return "" }
    property string savedState
    signal stateSaved(string state)

    property alias layout: dockLayout
    property alias hideAll: dockLayout.hideAll
    // Panel headers (tabs, float, close) show or hide panel by panel: a click
    // on a panel's top edge, or View > (the panel) > Header. Hidden, the
    // panel's content takes the header's place (DockLayout keeps the list).
    function headerShown(panelId) { return dockLayout.headerShown(panelId) }
    function setHeaderShown(panelId, shown) { dockLayout.setHeaderShown(panelId, shown) }
    // The panel filling the whole area (Code's expand button); set by the
    // window. Moving or closing panels asks for it to end.
    property string maximizedPanel: ""
    signal maximizeEnded()
    // Where this item's top-left sits over the race view, in race view px
    // (set by the window, which knows where both are).
    property point backdropOrigin: Qt.point(0, 0)
    readonly property rect area: Qt.rect(AppTheme.margin, AppTheme.margin,
                                         Math.max(0, width - 2 * AppTheme.margin),
                                         Math.max(0, height - 2 * AppTheme.margin))
    // Panels glide to their new place after something the user did (a drop,
    // dock/float, close/open); window resizes and zoom apply at once.
    property bool animating: false
    function animateLayoutChange() {
        animating = true
        animationWindow.restart()
    }
    Timer {
        id: animationWindow
        interval: 600
        onTriggered: space.animating = false
    }
    property bool splitting: false
    property bool ready: false
    property int splitterSlots: 0
    Connections {
        target: dockLayout
        function onGeometryChanged() {
            space.splitterSlots = Math.max(space.splitterSlots, dockLayout.splitters.length)
        }
    }

    property var frames: ({})
    // An explicit Bring to front can lift a docked group above overlapping
    // floats without moving either group or writing a different saved layout.
    property string raisedDockGroup: ""
    readonly property real raisedDockZ: 800
    onHideAllChanged: if (hideAll) raiseDockGroupTemporarily("")
    onMaximizedPanelChanged: raiseDockGroupTemporarily("")
    function raiseDockGroupTemporarily(id) {
        if (raisedDockGroup === id)
            return
        const prior = frames[raisedDockGroup]
        if (prior && !prior.floating && !prior.dragging)
            prior.z = 10
        raisedDockGroup = id
        const next = frames[id]
        if (next && !next.floating && !next.dragging)
            next.z = raisedDockZ
    }
    property Item dragFrame: null
    property point grabOffset: Qt.point(0, 0)
    property rect dragRect: Qt.rect(0, 0, 0, 0)
    // The drop targets a drag offers, and the one under the pointer
    readonly property var dropTargets: dockLayout.dropTargets
    readonly property string hitKey: dockLayout.hitKey
    readonly property real edgeReach: 14
    // A panel's header: its title (as a tab, DockFrame) beside the header's
    // buttons (a floating group's six, 26 px each) and margins. No group is
    // made narrower, so a lone tab's name is whole and a group's first row
    // has room for any of its tabs.
    readonly property real headerChromeWidth: 8 + 12 + 6 + 6 * 26
    FontMetrics {
        id: headerTitleMetrics
        font.pixelSize: 12
        font.weight: Font.DemiBold
    }
    function headerWidth(p) { return headerTitleMetrics.advanceWidth(p.title) + 20 + headerChromeWidth }

    function panels() {
        const out = []
        for (let i = 0; i < children.length; ++i)
            if (children[i] && children[i].isDockPanel === true)
                out.push(children[i])
        return out
    }
    function panel(id) {
        for (const p of panels())
            if (p.panelId === id)
                return p
        return null
    }
    function isOpen(id) { return dockLayout.revision >= 0 && dockLayout.isOpen(id) }
    function setOpen(id, open) {
        animateLayoutChange()
        dockLayout.setOpen(id, open)
    }
    function toggleFloating(groupId) {
        animateLayoutChange()
        dockLayout.toggleFloating(groupId)
    }
    function setCollapsed(groupId, collapsed) {
        animateLayoutChange()
        dockLayout.setCollapsed(groupId, collapsed)
    }
    function closePanel(id) {
        if (maximizedPanel === id)
            maximizeEnded()
        animateLayoutChange()
        const p = panel(id)
        if (p && p.closeHandler)
            p.closeHandler()
        else
            dockLayout.setOpen(id, false)
    }
    function resetLayout() {
        raiseDockGroupTemporarily("")
        if (maximizedPanel !== "")
            maximizeEnded()
        dockLayout.defaultState = defaultLayout(area.width, area.height)
        animateLayoutChange()
        dockLayout.resetLayout()
    }

    DockLayout {
        id: dockLayout
        area: space.area
        shown: space.Window.window ? space.Window.window.visible : false
        gap: AppTheme.gap
        headerHeight: AppTheme.headerHeight
        headersKey: "dock/headersHidden"
        // (at the start each panel and the saved layout change it once: the frames are made once, when it is ready)
        onGeometryChanged: {
            if (!space.ready) return
            if (!space.updatingPanelMetadata) {
                space.syncFrames() // selection, resizing and drag stay immediate
                return
            }
            // A document switch changes several dock availabilities together.
            // The model is already current; paint only the settled set of frames.
            space.panelFramesPending = true
            Qt.callLater(space.finishPanelFrames)
        }
        onStateChanged: {
            if (space.ready)
                saveTimer.restart()
        }
    }

    // Saving rewrites the settings file: once the layout has stopped
    // changing, not on every pixel of a resize.
    Timer {
        id: saveTimer
        interval: 500
        onTriggered: space.stateSaved(dockLayout.state)
    }
    function flushState() {
        if (saveTimer.running) {
            saveTimer.stop()
            stateSaved(dockLayout.state)
        }
    }

    // Pointer moves can arrive many times a frame (fast mice); a drag,
    // resize or split applies only the latest one, once per frame.
    property var pendingMove: null
    function schedule(move) {
        pendingMove = move
    }
    function applyPendingMove() {
        const move = pendingMove
        pendingMove = null
        if (move)
            move()
    }
    FrameAnimation {
        running: space.pendingMove !== null
        onTriggered: space.applyPendingMove()
    }

    Component {
        id: frameComponent
        DockFrame {}
    }

    // Expose the real native header and the same panel selection used
    // by the header widget. Coordinates/list indexes are not stored.
    function panelTabItem(panelId) {
        const frame = frames[dockLayout.groupOf(panelId)]
        return frame && !frame.retiring ? frame.tabItem(panelId) : null
    }

    function canUsePanel(panelId) {
        const p = panel(panelId)
        return ready && !hideAll && !dragFrame && !splitting && !maximizedPanel &&
               p && p.available && isOpen(panelId)
    }

    function selectShownPanel(panelId) {
        if (!canUsePanel(panelId))
            return false
        const group = dockLayout.groupOf(panelId)
        if (!group)
            return false
        if (dockLayout.isCollapsed(group))
            animateLayoutChange()
        return dockLayout.revealPanel(panelId)
    }

    function canBringPanelToFront(panelId) {
        return ready && !hideAll && !dragFrame && !splitting && maximizedPanel === ""
                && Boolean(panel(panelId)?.available)
    }

    function bringPanelToFront(panelId) {
        if (!canBringPanelToFront(panelId) || !dockLayout.revealPanel(panelId))
            return false
        const group = dockLayout.groupOf(panelId)
        raiseDockGroupTemporarily(dockLayout.isFloating(group) ? "" : group)
        return true
    }

    function showingPanel(panelId) {
        const group = dockLayout.groupOf(panelId)
        const frame = frames[group]
        // A stacked group can show more than its selected panel.
        // Match the actual dock body, not the across-tabs selection:
        // otherwise guidance waits on a hidden tab for a visible control.
        const body = panel(panelId)
        return !!frame && !frame.retiring && !!body && body.frame === frame
            && body.onTop && body.visible
    }

    function createFrame(id, rect) {
        const frame = frameComponent.createObject(space, {
            space: space, groupId: id,
            tx: rect.x, ty: rect.y, tw: rect.width, th: rect.height
        })
        frames[id] = frame
        return frame
    }

    property bool updatingPanelMetadata: false
    property bool panelFramesPending: false

    function finishPanelFrames() {
        if (panelFramesPending)
            syncFrames()
    }

    function syncFrames() {
        panelFramesPending = false
        const groups = dockLayout.groups
        if (raisedDockGroup !== "" && !groups.some(g => g.id === raisedDockGroup && !g.floating))
            raiseDockGroupTemporarily("")
        const seen = {}
        for (const g of groups) {
            let frame = frames[g.id]
            const fresh = !frame
            if (fresh)
                frame = createFrame(g.id, Qt.rect(g.x, g.y, g.width, g.height))
            frame.retiring = false
            // (the same tabs again: a new list would rebuild the frame's tab rows)
            const tabs = frame.tabs
            if (tabs.length !== g.tabs.length || tabs.some((t, i) => t !== g.tabs[i]))
                frame.tabs = g.tabs
            frame.currentPanel = g.current
            frame.floating = g.floating
            frame.collapsed = g.collapsed
            frame.style = g.style
            frame.expanded = g.expanded
            frame.z = g.floating ? 100 + g.order : g.id === raisedDockGroup ? raisedDockZ : 10
            if (fresh || !frame.dragging)
                frame.place(g.x, g.y, g.width, g.height)
            frame.settled = true
            seen[g.id] = true
        }
        // The dragged group is out of the layout but keeps its frame (which
        // holds the mouse grab), from the start of the drag on.
        const dragId = dockLayout.dragging ? dockLayout.dragGroup : ""
        // A group leaves the layout for a while when its panels are all
        // unavailable (Splits before the first checkpoint, every time a run
        // plays past it) and comes back with the same id: its frame waits,
        // hidden, to be shown again instead of a new frame each time. Only
        // the frames of groups no panel belongs to any more are destroyed.
        const owned = {}
        for (const p of panels()) {
            const id = dockLayout.groupOf(p.panelId)
            if (id !== "")
                owned[id] = true
        }
        for (const id in frames) {
            if (seen[id] || id === dragId)
                continue
            if (owned[id])
                park(id)
            else
                retire(id)
        }
        for (const p of panels()) {
            const id = dockLayout.groupOf(p.panelId)
            p.frame = seen[id] || (id !== "" && id === dragId) ? frames[id] || null : null
        }
    }

    // Hidden (it fades out and then takes no input) and kept for its group.
    function park(id) {
        const frame = frames[id]
        if (frame)
            frame.retiring = true
    }

    function retire(id) {
        const frame = frames[id]
        delete frames[id]
        if (!frame)
            return
        frame.retiring = true
        frame.destroy(200)
    }

    function raise(frame) {
        if (frame.floating && !frame.dragging) {
            raiseDockGroupTemporarily("")
            dockLayout.raise(frame.groupId)
        }
    }

    // One passive observer above the floating group bodies, rather than a
    // stacked input item on every DockPanel. No control loses its click and
    // there is no per-panel wheel/topmost hit area for Qt to traverse.
    Item {
        anchors.fill: parent
        z: 850 // Above panel content, below transient dock guides.
        // The native wheel redirector must see the real content beneath us.
        readonly property bool pointerTransparent: true
        PointHandler {
            enabled: space.ready && !space.hideAll && !space.dragFrame
                     && space.maximizedPanel === ""
                     && dockLayout.groups.some(group => group.floating)
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onActiveChanged: {
                if (active) space.raiseFloatingContentAt(point.position)
            }
        }
    }

    function raiseFloatingContentAt(position) {
        const raised = frames[raisedDockGroup]
        if (raised && raised.visible && !raised.retiring
                && raised.contains(raised.mapFromItem(space, position)))
            return
        let front = null
        for (const id in frames) {
            const frame = frames[id]
            if (!frame.floating || frame.retiring || !frame.visible
                    || !frame.contains(frame.mapFromItem(space, position))
                    || (front && front.z >= frame.z))
                continue
            front = frame
        }
        // The buttons of its header, too: only the header around them raises
        // the panel itself.
        if (front) {
            // Let Qt finish delivering the original press before reordering
            // the scene it is traversing.
            Qt.callLater(space.raisePressedFrame, front)
        }
    }

    function raisePressedFrame(frame) {
        if (frame && !hideAll && !dragFrame && !maximizedPanel
                && frame === frames[frame.groupId] && !frame.retiring)
            raise(frame)
    }

    // ---- dragging ---------------------------------------------------------
    function beginDrag(frame, tabPanel, pressPoint) {
        raiseDockGroupTemporarily("")
        if (maximizedPanel !== "")
            maximizeEnded()
        const r = Qt.rect(frame.x, frame.y, frame.width, frame.height)
        const singleTab = tabPanel !== "" && frame.tabs.length > 1
        const tabs = singleTab ? [tabPanel] : frame.tabs.slice()
        const current = singleTab ? tabPanel : frame.currentPanel
        const grip = dockLayout.dragGrip(r, frame.floating, singleTab, pressPoint)
        grabOffset = grip.grabOffset
        dragRect = Qt.rect(pressPoint.x - grabOffset.x, pressPoint.y - grabOffset.y,
                           grip.size.width, grip.size.height)

        const id = dockLayout.beginDrag(frame.groupId, singleTab ? tabPanel : "",
                                        Qt.rect(0, 0, grip.size.width, grip.size.height))
        let drag = frames[id]
        if (!drag)
            drag = createFrame(id, r)
        drag.tabs = tabs
        drag.currentPanel = current
        drag.floating = true
        drag.collapsed = false
        drag.retiring = false
        drag.dragging = true
        drag.z = 1000
        dragFrame = drag
        for (const p of panels())
            if (tabs.indexOf(p.panelId) >= 0)
                p.frame = drag
        updateDrag(pressPoint)
    }

    function updateDrag(p) {
        if (dragFrame)
            schedule(function() { moveDrag(p) })
    }
    function moveDrag(p) {
        if (!dragFrame)
            return
        dragRect = dockLayout.dragTo(p, grabOffset, Qt.size(dragRect.width, dragRect.height),
                                     Qt.size(width, height), edgeReach)
        dragFrame.place(dragRect.x, dragRect.y, dragRect.width, dragRect.height)
    }

    function endDrag(p) {
        if (!dragFrame)
            return
        pendingMove = null
        if (p !== undefined)
            moveDrag(p)
        const frame = dragFrame
        frame.dragging = false
        dragFrame = null
        animateLayoutChange()
        dockLayout.endDrag(dragRect)
        syncFrames()
    }

    // (the model keeps a first start's layout as the default of the area as it is)
    onAreaChanged: if (ready) dockLayout.defaultState = defaultLayout(area.width, area.height)
    Component.onCompleted: {
        dockLayout.defaultState = defaultLayout(area.width, area.height)
        for (const p of panels()) {
            const update = function() {
                const previous = space.updatingPanelMetadata
                space.updatingPanelMetadata = true
                try {
                    dockLayout.setPanel(p.panelId, p.available,
                                        Math.max(p.minimumContentWidth + 2 * p.padding, space.headerWidth(p)),
                                        p.minimumContentHeight + 2 * p.padding + AppTheme.headerHeight)
                } finally {
                    space.updatingPanelMetadata = previous
                }
            }
            update()
            p.availableChanged.connect(update)
            p.minimumContentWidthChanged.connect(update)
            p.minimumContentHeightChanged.connect(update)
            p.titleChanged.connect(update)
        }
        dockLayout.state = savedState
        ready = true
        syncFrames()
    }

    // ---- where the dragged panel would land ---------------------------------
    Item {
        id: ghost
        z: 900
        readonly property rect r: dockLayout.previewRect
        x: r.x
        y: r.y
        width: r.width
        height: r.height
        opacity: space.dragFrame && r.width > 0 ? 1 : 0
        visible: opacity > 0.01
        Behavior on opacity { NumberAnimation { duration: 140 } }
        Behavior on x { enabled: space.dragFrame !== null; SpringAnimation { spring: 4; damping: 0.4 } }
        Behavior on y { enabled: space.dragFrame !== null; SpringAnimation { spring: 4; damping: 0.4 } }
        Behavior on width { enabled: space.dragFrame !== null; SpringAnimation { spring: 4; damping: 0.4 } }
        Behavior on height { enabled: space.dragFrame !== null; SpringAnimation { spring: 4; damping: 0.4 } }

        Glass {
            anchors.fill: parent
            origin: Qt.point(space.backdropOrigin.x + ghost.x * AppTheme.zoom,
                             space.backdropOrigin.y + ghost.y * AppTheme.zoom)
            tintAmount: 0.14
            frost: 0.4
            refraction: AppTheme.edgeBend * 1.6
            dispersion: 0.3
            shadowAlpha: 0
            specular: 1.3
            tint: AppTheme.accent
        }
        Rectangle {
            anchors.fill: parent
            radius: AppTheme.panelRadius
            color: "transparent"
            border.width: 1.5
            border.color: Qt.rgba(0.55, 0.95, 0.72, 0.6)
        }
    }

    // ---- drop targets --------------------------------------------------------
    // Made once and kept (a drag only moves and shows them): building nine
    // of them as each drag starts, and drawing their glass for the first
    // time then, made the first drag stutter.
    readonly property int dropTargetSlots: 9
    property bool warmingUp: true
    Timer {
        // their first frames, drawn all but invisibly once the window is up
        running: space.ready && space.warmingUp
        interval: 1500
        onTriggered: space.warmingUp = false
    }
    Repeater {
        model: space.dropTargetSlots
        Item {
            readonly property var modelData: index < space.dropTargets.length
                ? space.dropTargets[index]
                : { target: "-", side: "center", x: 30, y: 30, size: 38, edge: false }
            readonly property bool used: index < space.dropTargets.length
            visible: used || space.warmingUp
            opacity: used ? 1 : 0.004
            readonly property bool hot: used && space.hitKey === modelData.target + "|" + modelData.side
            z: 1100
            scale: hot ? 1.12 : 1
            Behavior on scale { NumberAnimation { duration: 90 } }
            x: modelData.x - modelData.size / 2
            y: modelData.y - modelData.size / 2
            width: modelData.size
            height: modelData.size
            Gloss {
                anchors.fill: parent
                anchors.margins: -3
                radius: 10 * AppTheme.cornerScale
                fill: Qt.rgba(0.27, 0.72, 0.47, parent.hot ? 0.62 : 0.30)
                rimLight: 0.8
                shadowAlpha: 0.5
            }
            // A little picture of the result: which part of the target the
            // panel would take.
            Rectangle {
                readonly property string side: modelData.side
                readonly property real inset: 7
                x: side === "right" ? parent.width / 2 : inset
                y: side === "bottom" ? parent.height / 2 : inset
                width: side === "left" || side === "right" ? parent.width / 2 - inset : parent.width - 2 * inset
                height: side === "top" || side === "bottom" ? parent.height / 2 - inset : parent.height - 2 * inset
                radius: 3 * AppTheme.cornerScale
                color: Qt.rgba(0.62, 1, 0.78, 0.85)
            }
            Rectangle {
                anchors.fill: parent
                anchors.margins: 4
                radius: 6 * AppTheme.cornerScale
                color: "transparent"
                border.width: modelData.edge === true ? 1 : 1.5
                border.color: Qt.rgba(1, 1, 1, 0.55)
            }
        }
    }

    // ---- split handles ---------------------------------------------------------
    Repeater {
        // never fewer: a drag empties the list for a moment, and the handles
        // would all be made again after it
        model: space.splitterSlots
        Item {
            id: handle
            visible: index < dockLayout.splitters.length
            readonly property var s: dockLayout.splitters[index] || ({ x: 0, y: 0, width: 0, height: 0, row: true })
            z: 50
            x: s.row ? s.x - 3 : s.x + 24
            y: s.row ? s.y + 24 : s.y - 3
            width: s.row ? s.width + 6 : Math.max(0, s.width - 48)
            height: s.row ? Math.max(0, s.height - 48) : s.height + 6
            Gloss {
                anchors.centerIn: parent
                width: handle.s.row ? 11 : 62
                height: handle.s.row ? 62 : 11
                radius: 3 * AppTheme.cornerScale
                fill: Qt.rgba(1, 1, 1, splitArea.pressed ? 0.75 : 0.45)
                rimLight: 0.6
                opacity: splitArea.containsMouse || splitArea.pressed ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120 } }
            }
            MouseArea {
                id: splitArea
                objectName: "dockSplitHandle"
                anchors.fill: parent
                hoverEnabled: true
                preventStealing: true
                cursorShape: handle.s.row ? Qt.SizeHorCursor : Qt.SizeVerCursor
                property real offset
                onPressed: mouse => {
                    const p = mapToItem(space, mouse.x, mouse.y)
                    offset = (handle.s.row ? p.x - handle.s.x : p.y - handle.s.y)
                    space.splitting = true
                }
                onPositionChanged: mouse => {
                    if (!pressed)
                        return
                    const p = mapToItem(space, mouse.x, mouse.y)
                    const s = handle.s
                    const along = (s.row ? p.x : p.y) - offset - s.start
                    const first = Math.max(s.minimumFirst, Math.min(s.total - s.minimumSecond, along))
                    const id = s.id, ratio = first / Math.max(1, s.total)
                    space.schedule(function() { dockLayout.setRatio(id, ratio) })
                }
                onReleased: {
                    space.applyPendingMove()
                    space.splitting = false
                }
                onCanceled: {
                    space.applyPendingMove()
                    space.splitting = false
                }
            }
        }
    }
}
