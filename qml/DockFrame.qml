import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import ForeverTAS.Viewer 1.0

// The glass sheet around one group of panels: header with the tabs,
// float/dock, collapse and close buttons, and resize edges when floating.
// The group shows its panels as tabs across the header, tabs down its side,
// or stacked sections that open and close (its layout button).
// DockSpace creates one per group and moves it with place().
Item {
    id: frame

    property Item space
    property string groupId
    property var tabs: []
    property string currentPanel
    property bool floating: false
    property bool collapsed: false
    // "tabs", "side" or "stacked", and the open sections when stacked
    property string style: "tabs"
    property var expanded: []
    // (kDockSideTabsWidth: the layout keeps it on top of the panels' widths)
    readonly property real sideWidth: style === "side" ? 132 : 0
    // stacked: where each panel's section lies below the header
    readonly property var sections: style === "stacked" && space !== null
        ? (expanded, space.layout.sections(groupId, Math.max(0, height - headerSpace - 8)))
        : ({})
    readonly property string groupTitle: tabs.map(panelTitle).join(" · ")
    property bool dragging: false
    property bool resizing: false
    readonly property bool maximized: space !== null && space.maximizedPanel !== ""
                                      && currentPanel === space.maximizedPanel
    property bool retiring: false
    // The header shows or hides panel by panel (DockLayout.hiddenHeaders); a
    // collapsed panel is only its header, which stays.
    readonly property bool headerShown: space === null || collapsed || space.layout.hiddenHeaders.indexOf(currentPanel) < 0
    // The header's height, sliding in and out over headerT. While it slides,
    // the frame's own change of place (shiftY, shiftH) slides with it, so the
    // content stays still.
    property real headerT: 1
    property real headerFrom: 0
    property real shiftY: 0
    property real shiftH: 0
    // its full height: taller by the rows of tabs that wrap (the layout keeps
    // them in a collapsed group)
    readonly property real headerFull: AppTheme.headerHeight + tabRow.extraHeight
    readonly property real headerExtra: tabRow.extraHeight
    function reportHeaderExtra() {
        if (space !== null && groupId.length > 0)
            space.layout.setHeaderExtra(groupId, headerExtra)
    }
    // (after the change: telling the layout makes it place the frames again,
    // which would re-enter the bindings that changed it)
    onHeaderExtraChanged: Qt.callLater(reportHeaderExtra)
    onGroupIdChanged: Qt.callLater(reportHeaderExtra)
    onSpaceChanged: Qt.callLater(reportHeaderExtra)
    readonly property real headerSpace: {
        const target = headerShown ? headerFull : 0
        return headerT >= 1 ? target : headerFrom + (target - headerFrom) * headerT
    }
    NumberAnimation {
        id: headerSlide
        target: frame
        property: "headerT"
        from: 0
        to: 1
        duration: 220
        easing.type: Easing.OutCubic
    }
    // Set once the layout has given the frame its first panel: from then on a
    // header shown or hidden slides.
    property bool settled: false
    onHeaderShownChanged: {
        if (!settled || space === null || !space.ready)
            return
        const before = Qt.rect(x, y, width, height)
        const from = headerSpace
        const target = headerShown ? headerFull : 0
        if (floating && !maximized) {
            const change = headerChange(target - from)
            if (change.dy !== 0 || change.dh !== 0) {
                const used = space.layout.placeFloating(
                        groupId, Qt.rect(tx, ty + change.dy, tw, th + change.dh))
                place(used.x, used.y, used.width, used.height)
            }
        }
        // where the frame is drawn now, relative to its new place
        shiftY = before.y - (maximized ? space.area.y : ty)
        shiftH = before.height - (maximized ? space.area.height : th)
        headerFrom = from
        headerT = 0
        headerSlide.restart()
    }
    // What the frame's top and bottom are snapped to: the area's edge or
    // another panel's (one gap apart, side by side with this one); the room
    // left beyond each.
    function snaps() {
        const a = space.area
        const reach = AppTheme.gap + 2
        let top = ty <= a.y + 1.5
        let bottom = ty + th >= a.y + a.height - 1.5
        let roomAbove = ty - a.y
        let roomBelow = a.y + a.height - (ty + th)
        for (const id in space.frames) {
            const other = space.frames[id]
            if (other === frame || other.retiring || !other.visible)
                continue
            if (other.tx >= tx + tw || other.tx + other.tw <= tx)
                continue   // not above or below this one
            const otherBottom = other.ty + other.th
            if (otherBottom <= ty + 1.5) {
                roomAbove = Math.min(roomAbove, ty - otherBottom - AppTheme.gap)
                if (ty - otherBottom <= reach)
                    top = true
            }
            if (other.ty >= ty + th - 1.5) {
                roomBelow = Math.min(roomBelow, other.ty - (ty + th) - AppTheme.gap)
                if (other.ty - (ty + th) <= reach)
                    bottom = true
            }
        }
        return { top: top, bottom: bottom, above: Math.max(0, roomAbove), below: Math.max(0, roomBelow) }
    }
    // How a floating frame changes for a header growing by delta (negative:
    // hiding): it grows above the content, or shrinks from the top. Snapped
    // at the top (the area's edge or a panel above), it stays there and
    // changes at the bottom; snapped at both, it keeps its size and the
    // content takes or gives the space.
    function headerChange(delta) {
        const snap = snaps()
        if (snap.top && snap.bottom)
            return { dy: 0, dh: 0 }
        if (delta < 0)
            return snap.top ? { dy: 0, dh: delta } : { dy: -delta, dh: delta }
        if (snap.top)
            return { dy: 0, dh: Math.min(delta, snap.below) }
        const up = Math.min(delta, snap.above)
        const down = Math.min(delta - up, snap.below)
        return { dy: -up, dh: up + down }
    }

    property real tx: 0
    property real ty: 0
    property real tw: 0
    property real th: 0
    function place(x0, y0, w0, h0) { tx = x0; ty = y0; tw = w0; th = h0 }

    readonly property bool settle: space !== null && space.animating && !dragging && !resizing
                                   && !space.splitting
    x: maximized ? space.area.x : tx
    y: (maximized ? space.area.y : ty) + shiftY * (1 - headerT)
    width: maximized ? space.area.width : tw
    height: (maximized ? space.area.height : th) + shiftH * (1 - headerT)
    Behavior on x { enabled: frame.settle; SpringAnimation { spring: 3.6; damping: 0.36; epsilon: 0.25 } }
    Behavior on y { enabled: frame.settle; SpringAnimation { spring: 3.6; damping: 0.36; epsilon: 0.25 } }
    Behavior on width { enabled: frame.settle; SpringAnimation { spring: 4.2; damping: 0.42; epsilon: 0.25 } }
    Behavior on height { enabled: frame.settle; SpringAnimation { spring: 4.2; damping: 0.42; epsilon: 0.25 } }

    opacity: retiring ? 0 : 1
    visible: opacity > 0.01
    Behavior on opacity { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }

    function panelTitle(id) {
        const panel = space ? space.panel(id) : null
        return panel ? panel.title : id
    }

    // Clicks and wheel turns on the sheet never reach the race view below.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onPressed: frame.space.raise(frame)
        onWheel: wheel => wheel.accepted = true
    }

    Glass {
        anchors.fill: parent
        origin: Qt.point(frame.space.backdropOrigin.x + frame.x * AppTheme.zoom,
                         frame.space.backdropOrigin.y + frame.y * AppTheme.zoom)
        radius: Math.min(AppTheme.panelRadius, frame.height / 2)
        lift: frame.dragging ? 1 : 0
        // edge to edge (no space around panels): docked ones cast no shadow
        // on their neighbours
        shadowAlpha: frame.dragging ? 0.58 : frame.floating ? 0.44 : AppTheme.panelGaps ? 0.34 : 0
        shadowRadius: frame.dragging ? 30 : frame.floating ? 22 : 16
        shadowOffset: frame.dragging ? 16 : frame.floating ? 9 : 6
    }

    function tabItem(panel) {
        const index = tabs.indexOf(panel)
        if (index < 0)
            return null
        // What the group shows in place of them: the title of a collapsed
        // one, a hidden header's edge.
        if (collapsed && style !== "tabs")
            return groupTitleLabel
        if (style === "tabs" && !headerShown)
            return headerToggle
        if (style === "stacked")
            return dockSectionItems.itemAt(index)
        if (style === "side")
            return dockSideItems.itemAt(index)
        return dockTabItems.itemAt(index)
    }

    // ---- header ---------------------------------------------------------
    Item {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        // collapses with the slide: its row moves up out of the clip and
        // fades, never lying over the content
        height: frame.headerSpace
        clip: true
        visible: height > 0.5
        opacity: Math.min(1, frame.headerSpace / frame.headerFull)
        // (its first row: the buttons', and the first of the tabs)
        readonly property real rowCenter: height - frame.headerFull + AppTheme.headerHeight / 2

        MouseArea {
            id: headerArea
            objectName: "dockHeaderDragArea"
            anchors.fill: parent
            preventStealing: true
            cursorShape: frame.dragging ? Qt.ClosedHandCursor : Qt.ArrowCursor
            property point pressPoint
            property string pressedTab
            property bool moved: false
            onPressed: mouse => {
                pressPoint = mapToItem(frame.space, mouse.x, mouse.y)
                const tab = tabRow.childAt(mapToItem(tabRow, mouse.x, mouse.y).x,
                                           mapToItem(tabRow, mouse.x, mouse.y).y)
                pressedTab = tab && tab.panelId !== undefined ? tab.panelId : ""
                moved = false
                frame.space.raise(frame)
                if (pressedTab !== "" && pressedTab !== frame.currentPanel)
                    frame.space.layout.setCurrent(frame.groupId, pressedTab)
            }
            // A tab of several: along the row it changes place; it comes
            // loose only when pulled well out of the header.
            readonly property real tabPull: 28
            // (tabs that wrap: the rows above, then along the point's row)
            function tabIndexAt(p) {
                let row = 0
                for (let i = 0; i < tabRow.children.length; ++i) {
                    const tab = tabRow.children[i]
                    if (tab.panelId !== undefined && tab.y <= Math.max(0, p.y))
                        row = Math.max(row, tab.y)
                }
                let index = -1
                for (let i = 0; i < tabRow.children.length; ++i) {
                    const tab = tabRow.children[i]
                    if (tab.panelId === undefined)
                        continue
                    if (tab.y < row || (tab.y === row && p.x >= tab.x))
                        index = Math.max(index, frame.tabs.indexOf(tab.panelId))
                }
                return Math.max(0, index)
            }
            onPositionChanged: mouse => {
                if (!pressed)
                    return
                const p = mapToItem(frame.space, mouse.x, mouse.y)
                if (!moved && pressedTab !== "" && frame.tabs.length > 1) {
                    const pulledOut = mouse.y < -tabPull || mouse.y > height + tabPull
                                      || mouse.x < -tabPull || mouse.x > width + tabPull
                    // (kept in place: tabs only change order)
                    if (!pulledOut || Preferences.panelsLocked) {
                        const index = tabIndexAt(mapToItem(tabRow, mouse.x, mouse.y))
                        if (frame.tabs[index] !== pressedTab)
                            frame.space.layout.moveTab(frame.groupId, pressedTab, index)
                        return
                    }
                    moved = true
                    frame.space.beginDrag(frame, pressedTab, pressPoint)
                }
                if (!moved && !Preferences.panelsLocked
                        && Math.hypot(p.x - pressPoint.x, p.y - pressPoint.y) > 5) {
                    moved = true
                    frame.space.beginDrag(frame, pressedTab, pressPoint)
                }
                if (moved)
                    frame.space.updateDrag(p)
            }
            onReleased: mouse => {
                if (moved)
                    frame.space.endDrag(mapToItem(frame.space, mouse.x, mouse.y))
                moved = false
            }
            onCanceled: {
                if (moved)
                    frame.space.endDrag()
                moved = false
            }
            onDoubleClicked: {
                if (frame.floating)
                    frame.space.setCollapsed(frame.groupId, !frame.collapsed)
            }
        }

        Label {
            id: groupTitleLabel
            objectName: "dockGroupTitle"
            visible: frame.style !== "tabs"
            anchors.left: parent.left
            anchors.leftMargin: 12
            y: header.rowCenter - height / 2
            width: Math.max(0, buttons.x - 20)
            elide: Text.ElideRight
            text: frame.groupTitle
            color: AppTheme.textMuted
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }

        Item {
            id: tabRow
            visible: frame.style === "tabs"
            anchors.left: parent.left
            anchors.leftMargin: 8
            y: header.rowCenter - tabHeight / 2
            // (one row: up to the buttons)
            width: wraps ? fullWidth : room
            height: rows * rowPitch - (rowPitch - tabHeight)
            readonly property real fullWidth: Math.max(0, header.width - 2 * anchors.leftMargin)
            clip: true
            readonly property real spacing: 2
            // More tabs than room: they wrap onto more rows (the header grows), every name whole: the first
            // row beside the buttons, the others across the whole header. A collapsed group keeps its rows
            // (the layout is told: setHeaderExtra).
            readonly property real room: Math.max(0, buttons.x - 12 - anchors.leftMargin)
            readonly property real tabHeight: AppTheme.headerHeight - 8
            readonly property real rowPitch: tabHeight + 4
            readonly property bool wraps: crowded && frame.style === "tabs"
            readonly property var places: DockDefaults.tabPlaces(frame.tabs.map(panel => natural(panel)),
                wraps ? room : Infinity, wraps ? fullWidth : Infinity, spacing)
            readonly property int rows: places.length > 0 ? places[places.length - 1].row + 1 : 1
            readonly property real extraHeight: (rows - 1) * rowPitch
            function natural(panel) { return tabMetrics.advanceWidth(frame.panelTitle(panel)) + 20 }
            readonly property bool crowded: {
                let total = spacing * Math.max(0, frame.tabs.length - 1)
                for (const panel of frame.tabs) total += natural(panel)
                return total > room
            }
            FontMetrics {
                id: tabMetrics
                font.pixelSize: 12
                font.weight: Font.DemiBold
            }

            Repeater {
                id: dockTabItems
                model: frame.tabs
                Item {
                    objectName: "dockTab"
                    readonly property string panelId: modelData
                    readonly property bool active: modelData === frame.currentPanel
                    readonly property bool checked: active
                    Accessible.role: Accessible.PageTab
                    Accessible.name: frame.panelTitle(modelData)
                    Accessible.checked: active
                    readonly property var place: tabRow.places[index] ?? ({ x: 0, row: 0, width: 0 })
                    x: place.x
                    y: place.row * tabRow.rowPitch
                    width: place.width
                    height: tabRow.tabHeight

                    Gloss {
                        anchors.fill: parent
                        anchors.margins: -3
                        visible: frame.tabs.length > 1
                        fill: parent.active ? Qt.rgba(1, 1, 1, 0.13) : Qt.rgba(1, 1, 1, 0)
                        rimLight: parent.active ? 0.55 : 0
                        radius: 8 * AppTheme.cornerScale
                    }
                    Label {
                        id: tabLabel
                        anchors.centerIn: parent
                        width: Math.min(implicitWidth, parent.width - 12)
                        elide: Text.ElideRight
                        text: frame.panelTitle(modelData)
                        color: parent.active ? AppTheme.text : AppTheme.textMuted
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                    }
                }
            }
        }

        Row {
            id: buttons
            anchors.right: parent.right
            anchors.rightMargin: 6
            y: header.rowCenter - height / 2
            spacing: 0

            DockHeaderButton {
                objectName: "dockCloseSectionsButton"
                visible: frame.style === "stacked" && frame.expanded.length > 0
                iconName: "minus"
                tip: qsTr("Close every section")
                onClicked: frame.space.layout.collapseSections(frame.groupId)
            }
            DockHeaderButton {
                id: styleButton
                objectName: "dockStyleButton"
                iconName: frame.style === "side" ? "panel-left" : frame.style === "stacked" ? "rows-3" : "panel-top"
                tip: qsTr("Show this group as tabs, side tabs or stacked sections")
                // (made when first opened: a menu per frame at the start cost every start a frame's worth)
                onClicked: {
                    if (!frame.styleMenu)
                        frame.styleMenu = styleMenuComponent.createObject(styleButton)
                    frame.styleMenu.popup(styleButton, 0, styleButton.height)
                }
            }
            DockHeaderButton {
                id: panelMenuButton
                objectName: "dockPanelMenuButton"
                visible: frame.style !== "stacked"
                iconName: "ellipsis"
                tip: qsTr("Move or close %1").arg(frame.panelTitle(frame.currentPanel))
                onClicked: frame.openPanelMenu(frame.currentPanel, panelMenuButton)
            }
            DockHeaderButton {
                objectName: "dockCompactButton"
                readonly property bool compact: Preferences.compactPanels.indexOf(frame.currentPanel) >= 0
                iconName: compact ? "maximize-2" : "minimize-2"
                tip: compact ? qsTr("Normal size") : qsTr("Compact: smaller text and spacing in this panel")
                onClicked: Preferences.toggleCompactPanel(frame.currentPanel)
            }
            DockHeaderButton {
                objectName: "dockCollapseButton"
                visible: frame.floating
                iconName: frame.collapsed ? "chevron-down" : "minus"
                tip: frame.collapsed ? qsTr("Expand") : qsTr("Collapse")
                onClicked: frame.space.setCollapsed(frame.groupId, !frame.collapsed)
            }
            DockHeaderButton {
                objectName: "dockFloatButton"
                visible: !frame.maximized && !Preferences.panelsLocked
                iconName: frame.floating ? "panel-left" : "detach"
                tip: frame.floating ? qsTr("Dock") : qsTr("Float")
                onClicked: frame.space.toggleFloating(frame.groupId)
            }
            DockHeaderButton {
                objectName: "dockCloseButton"
                iconName: "x"
                tip: qsTr("Close %1").arg(frame.panelTitle(frame.currentPanel))
                onClicked: frame.space.closePanel(frame.currentPanel)
            }
        }
    }

    // ---- a panel's tab down the side, or its section's header -------------
    // A click shows it (side) or opens and closes it (stacked); a drag takes
    // it out, as a tab in the header does.
    component PanelGrip: MouseArea {
        id: grip
        property string panelId
        signal clickedPanel()
        preventStealing: true
        property point pressPoint
        property bool moved: false
        onPressed: mouse => {
            pressPoint = mapToItem(frame.space, mouse.x, mouse.y)
            moved = false
            frame.space.raise(frame)
        }
        onPositionChanged: mouse => {
            if (!pressed)
                return
            const p = mapToItem(frame.space, mouse.x, mouse.y)
            if (!moved && !Preferences.panelsLocked && Math.hypot(p.x - pressPoint.x, p.y - pressPoint.y) > 5) {
                moved = true
                frame.space.beginDrag(frame, frame.tabs.length > 1 ? panelId : "", pressPoint)
            }
            if (moved)
                frame.space.updateDrag(p)
        }
        onReleased: mouse => {
            if (moved)
                frame.space.endDrag(mapToItem(frame.space, mouse.x, mouse.y))
            else
                grip.clickedPanel()
            moved = false
        }
        onCanceled: {
            if (moved)
                frame.space.endDrag()
            moved = false
        }
    }

    Column {
        objectName: "dockSideTabs"
        visible: frame.style === "side" && !frame.collapsed
        x: 6
        y: frame.headerSpace + 6
        width: frame.sideWidth - 12
        spacing: 2

        Repeater {
            id: dockSideItems
            model: frame.style === "side" ? frame.tabs : []
            Item {
                objectName: "dockSideTab"
                readonly property string panelId: modelData
                readonly property bool active: modelData === frame.currentPanel
                Accessible.role: Accessible.PageTab
                Accessible.name: frame.panelTitle(modelData)
                Accessible.checked: active
                width: parent.width
                height: 28

                Gloss {
                    anchors.fill: parent
                    fill: parent.active ? Qt.rgba(1, 1, 1, 0.13) : sideGrip.containsMouse ? Qt.rgba(1, 1, 1, 0.06) : Qt.rgba(1, 1, 1, 0)
                    rimLight: parent.active ? 0.55 : 0
                    radius: 7 * AppTheme.cornerScale
                }
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    x: 8
                    width: parent.width - 16
                    elide: Text.ElideRight
                    text: frame.panelTitle(modelData)
                    color: parent.active ? AppTheme.text : AppTheme.textMuted
                    font.pixelSize: 12
                    font.weight: parent.active ? Font.DemiBold : Font.Normal
                }
                PanelGrip {
                    id: sideGrip
                    anchors.fill: parent
                    hoverEnabled: true
                    panelId: modelData
                    onClickedPanel: frame.space.layout.setCurrent(frame.groupId, modelData)
                }
            }
        }
    }
    Rectangle {
        visible: frame.style === "side" && !frame.collapsed
        x: frame.sideWidth - 1
        y: frame.headerSpace + 6
        width: 1
        height: Math.max(0, frame.height - frame.headerSpace - 12)
        color: Qt.rgba(1, 1, 1, 0.08)
    }

    Repeater {
        id: dockSectionItems
        model: frame.style === "stacked" && !frame.collapsed ? frame.tabs : []
        Item {
            id: section
            objectName: "dockSection"
            readonly property string panelId: modelData
            readonly property var place: frame.sections[modelData] ?? ({ headerY: 0, expanded: false })
            readonly property bool open: place.expanded === true
            Accessible.role: Accessible.Button
            Accessible.name: frame.panelTitle(modelData)
            x: 6
            y: frame.headerSpace + 4 + place.headerY
            width: frame.width - 12
            height: 30

            Gloss {
                anchors.fill: parent
                fill: sectionGrip.containsMouse ? Qt.rgba(1, 1, 1, 0.09) : Qt.rgba(1, 1, 1, 0.05)
                rimLight: section.open ? 0.35 : 0
                radius: 8 * AppTheme.cornerScale
            }
            IconImage {
                id: chevron
                x: 8
                anchors.verticalCenter: parent.verticalCenter
                width: 14
                height: 14
                source: "qrc:/icons/" + (section.open ? "chevron-down" : "chevron-right") + ".svg"
                sourceSize: Qt.size(14, 14)
                color: AppTheme.textMuted
            }
            Label {
                anchors.left: chevron.right
                anchors.leftMargin: 8
                anchors.right: sectionMenuButton.left
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                elide: Text.ElideRight
                text: frame.panelTitle(modelData)
                color: section.open ? AppTheme.text : AppTheme.textMuted
                font.pixelSize: 12
                font.weight: Font.DemiBold
            }
            PanelGrip {
                id: sectionGrip
                anchors.fill: parent
                hoverEnabled: true
                panelId: modelData
                onClickedPanel: frame.space.layout.setSectionExpanded(frame.groupId, modelData, !section.open)
            }
            DockHeaderButton {
                id: sectionMenuButton
                objectName: "dockSectionMenuButton"
                anchors.right: parent.right
                anchors.rightMargin: 3
                anchors.verticalCenter: parent.verticalCenter
                iconName: "ellipsis"
                tip: qsTr("Move or close %1").arg(frame.panelTitle(modelData))
                onClicked: frame.openPanelMenu(modelData, sectionMenuButton)
            }
        }
    }

    // ---- a panel's menu: into another group, a group of its own, closed ----
    property string menuPanel: ""
    property var panelMenu: null
    function openPanelMenu(panel, button) {
        menuPanel = panel
        // (made when first opened: its rows follow every group of the layout, at every layout change)
        if (!panelMenu)
            panelMenu = panelMenuComponent.createObject(frame)
        panelMenu.popup(button, 0, button.height)
    }
    property var styleMenu: null
    Component {
        id: styleMenuComponent
        GlassMenu {
            objectName: "dockStyleMenu"
            ThemedMenuItem {
                objectName: "dockStyleTabs"
                text: qsTr("Tabs")
                showMark: true
                marked: frame.style === "tabs"
                onTriggered: frame.space.layout.setGroupStyle(frame.groupId, "tabs")
            }
            ThemedMenuItem {
                objectName: "dockStyleSide"
                text: qsTr("Side tabs")
                showMark: true
                marked: frame.style === "side"
                onTriggered: frame.space.layout.setGroupStyle(frame.groupId, "side")
            }
            ThemedMenuItem {
                objectName: "dockStyleStacked"
                text: qsTr("Stacked sections")
                showMark: true
                marked: frame.style === "stacked"
                onTriggered: frame.space.layout.setGroupStyle(frame.groupId, "stacked")
            }
        }
    }
    Component {
        id: panelMenuComponent
        GlassMenu {
            objectName: "dockPanelMenu"

            Repeater {
                model: frame.space ? frame.space.layout.groups : []
                ThemedMenuItem {
                    required property var modelData
                    visible: modelData.id !== frame.groupId
                    height: visible ? implicitHeight : 0
                    text: qsTr("Move to %1").arg(modelData.tabs.map(frame.panelTitle).join(" · "))
                    onTriggered: frame.space.layout.movePanelTo(frame.menuPanel, modelData.id)
                }
            }
            ThemedMenuItem {
                objectName: "dockPanelOwnGroup"
                text: qsTr("A group of its own")
                visible: frame.tabs.length > 1
                height: visible ? implicitHeight : 0
                onTriggered: frame.space.layout.splitPanel(frame.menuPanel)
            }
            ThemedMenuItem {
                objectName: "dockPanelClose"
                text: qsTr("Close (View brings it back)")
                onTriggered: frame.space.closePanel(frame.menuPanel)
            }
        }
    }

    Rectangle {
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        height: 1
        color: Qt.rgba(1, 1, 1, 0.08)
        opacity: header.opacity
        visible: !frame.collapsed && frame.headerSpace > 0
    }

    // The top-edge handle only restores a hidden header. Normal clicks
    // and drags on a shown dock must not hide it; View > Header does that.
    // Beside the frame, over its panel, so a hidden header is reachable.
    MouseArea {
        id: headerToggle
        objectName: "dockHeaderToggle"
        parent: frame.parent
        x: frame.x + 24
        y: frame.y
        width: Math.max(0, frame.width - 48)
        height: 5
        z: frame.z + 0.75
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        visible: frame.visible && !frame.collapsed && !frame.headerShown
        onClicked: frame.space.setHeaderShown(frame.currentPanel, true)
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 1
            width: Math.min(64, parent.width)
            height: 3
            radius: 1.5
            color: Qt.rgba(1, 1, 1, parent.containsMouse ? 0.45 : 0.16)
            Behavior on color { ColorAnimation { duration: 120 } }
        }
    }

    // ---- resize edges (floating only) ------------------------------------
    component Edge: MouseArea {
        id: edge
        property int edges: 0
        visible: frame.floating && !frame.collapsed && !frame.maximized
        hoverEnabled: true
        preventStealing: true
        z: 5
        cursorShape: edges === (Qt.LeftEdge | Qt.TopEdge) || edges === (Qt.RightEdge | Qt.BottomEdge)
                     ? Qt.SizeFDiagCursor
                     : edges === (Qt.RightEdge | Qt.TopEdge) || edges === (Qt.LeftEdge | Qt.BottomEdge)
                       ? Qt.SizeBDiagCursor
                       : (edges & (Qt.LeftEdge | Qt.RightEdge)) ? Qt.SizeHorCursor : Qt.SizeVerCursor
        property point start
        property rect startRect
        onPressed: mouse => {
            start = mapToItem(frame.space, mouse.x, mouse.y)
            startRect = Qt.rect(frame.tx, frame.ty, frame.tw, frame.th)
            frame.resizing = true
            frame.space.raise(frame)
        }
        onPositionChanged: mouse => {
            if (!pressed)
                return
            const p = mapToItem(frame.space, mouse.x, mouse.y)
            const dx = p.x - start.x, dy = p.y - start.y
            let l = startRect.x, t = startRect.y
            let r = startRect.x + startRect.width, b = startRect.y + startRect.height
            if (edges & Qt.LeftEdge) l += dx
            if (edges & Qt.RightEdge) r += dx
            if (edges & Qt.TopEdge) t += dy
            if (edges & Qt.BottomEdge) b += dy
            const wanted = Qt.rect(l, t, r - l, b - t)
            frame.space.schedule(function() { edge.resizeTo(wanted) })
        }
        function resizeTo(wanted) {
            const used = frame.space.layout.resizeFloating(frame.groupId, wanted, edges)
            frame.place(used.x, used.y, used.width, used.height)
        }
        onReleased: {
            frame.space.applyPendingMove()
            frame.resizing = false
        }
        onCanceled: {
            frame.space.applyPendingMove()
            frame.resizing = false
        }
    }
    readonly property real edgeSize: 8
    Edge { edges: Qt.LeftEdge; x: -5; y: 12; width: frame.edgeSize; height: frame.height - 24 }
    Edge { edges: Qt.RightEdge; x: frame.width - 3; y: 12; width: frame.edgeSize; height: frame.height - 24 }
    Edge { edges: Qt.TopEdge; x: 12; y: -5; width: frame.width - 24; height: frame.edgeSize }
    Edge { edges: Qt.BottomEdge; x: 12; y: frame.height - 3; width: frame.width - 24; height: frame.edgeSize }
    Edge { edges: Qt.LeftEdge | Qt.TopEdge; x: -4; y: -4; width: 16; height: 16 }
    Edge { edges: Qt.RightEdge | Qt.TopEdge; x: frame.width - 12; y: -4; width: 16; height: 16 }
    Edge { edges: Qt.LeftEdge | Qt.BottomEdge; x: -4; y: frame.height - 12; width: 16; height: 16 }
    Edge { edges: Qt.RightEdge | Qt.BottomEdge; x: frame.width - 12; y: frame.height - 12; width: 16; height: 16 }
}
