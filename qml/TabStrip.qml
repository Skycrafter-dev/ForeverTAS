import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The tab bar under the menu bar (docs/TABS.md): a thin glass strip, one tab
// per open TAS window. Click shows a tab, double click renames it, the
// middle button closes it, dragging moves it, the right button has the rest;
// resting the pointer on a tab shows its preview card.
Item {
    id: strip
    objectName: "tabStrip"
    required property var tabs
    property real commandWidth: 0
    readonly property alias commandSlot: commandDock
    function tabItem(index) { return tabs && index >= 0 ? tabRow.itemAt(index) : null }
    function activeTabItem() { return tabs ? tabItem(tabs.currentIndex) : null }

    property bool currentRevealPending: false
    property var currentRevealSample: null
    function requestCurrentReveal() {
        currentRevealSample = null
        currentRevealPending = true
    }
    function revealCurrentTab() {
        const tab = activeTabItem()
        if (!currentRevealPending || !tab || flick.width <= 0 || flick.moving)
            return
        const first = tab.x
        const last = first + tab.width
        if (tab.width <= 0 || (tab.index > 0 && first <= 0) || flick.contentWidth < last - 0.5)
            return

        // The newly inserted delegate can initially have its placeholder
        // width. Wait for one full frame with the same laid-out geometry.
        // Do not arm this on ordinary width changes to attempt badges.
        const sample = [tab, first, last, flick.width, flick.contentWidth]
        if (!currentRevealSample || sample.some((v, i) => v !== currentRevealSample[i])) {
            currentRevealSample = sample
            return
        }
        let scroll = flick.contentX
        if (first < scroll || tab.width >= flick.width)
            scroll = first
        else if (last > scroll + flick.width)
            scroll = last - flick.width
        currentRevealPending = false
        currentRevealSample = null
        if (scroll !== flick.contentX)
            flick.contentX = Math.max(0, Math.min(scroll, flick.contentWidth - flick.width))
    }
    FrameAnimation {
        running: strip.currentRevealPending && strip.visible && repeater.count > 0 && !flick.moving
        onTriggered: strip.revealCurrentTab()
    }

    // A selected tab should be in view, including when it was selected
    // before the app opened. Don't snap back during deliberate scrolling
    // or when a background search changes the width of its attempt count.
    Component.onCompleted: requestCurrentReveal()
    Connections {
        target: strip.tabs
        function onCurrentChanged() { strip.requestCurrentReveal() }
    }
    // Where this strip's top-left sits over the race view (race view px).
    property point backdropOrigin: Qt.point(0, 0)
    // The tab whose card shows, the tab under the pointer (-1: none).
    property int previewIndex: -1
    property int hoveredIndex: -1
    readonly property Item previewAnchor: previewIndex >= 0 ? tabRow.itemAt(previewIndex) : null
    signal closeRequested(int index)

    Glass {
        anchors.fill: parent
        origin: strip.backdropOrigin
        radius: 0
        bevel: 4
        refraction: AppTheme.edgeBend * 0.4
        tintAmount: Math.min(0.85, AppTheme.darkening + 0.18)
        shadowAlpha: 0.25
        shadowRadius: 8
        shadowOffset: 2
    }

    // 1:02.35 for 62350 ms
    function raceTime(ms) {
        const total = Math.max(0, Math.round(ms / 10)) / 100
        const minutes = Math.floor(total / 60)
        const seconds = (total - minutes * 60).toFixed(2)
        return minutes > 0 ? minutes + ":" + (seconds < 10 ? "0" : "") + seconds : seconds
    }

    function startRename(index) {
        const item = tabRow.itemAt(index)
        if (item)
            item.renaming = true
    }

    Flickable {
        id: flick
        objectName: "tasTabViewport"
        anchors.left: parent.left
        anchors.leftMargin: 6
        anchors.right: commandDock.left
        anchors.rightMargin: 4
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        contentWidth: tabRow.width
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        interactive: contentWidth > width
        onWidthChanged: strip.requestCurrentReveal()
        // An ordinary mouse wheel should reach clipped tabs, too. Leave
        // horizontal trackpad gestures to the Flickable.
        WheelHandler {
            target: null
            acceptedDevices: PointerDevice.Mouse
            onWheel: event => {
                if (!flick.interactive)
                    return
                const delta = event.pixelDelta.y || event.angleDelta.y / 120 * 60
                if (delta === 0)
                    return
                strip.currentRevealPending = false
                strip.currentRevealSample = null
                flick.contentX = Math.max(0, Math.min(flick.contentX - delta, flick.contentWidth - flick.width))
                event.accepted = true
            }
        }

        Row {
            id: tabRow
            height: flick.height
            spacing: 2
            function itemAt(index) { return repeater.itemAt(index) }

            Repeater {
                id: repeater
                model: strip.tabs
                delegate: Item {
                    id: tab
                    required property int index
                    required property var session
                    required property string name
                    readonly property bool current: index === strip.tabs.currentIndex
                    // A replay's name can arrive after the initial delegate
                    // was already shown with its placeholder title.
                    onNameChanged: if (current) strip.requestCurrentReveal()
                    readonly property bool searching: session && session.controller.running
                    property bool renaming: false
                    objectName: "tab_" + index
                    width: Math.min(260, Math.max(96, nameWidth.advanceWidth + attempts.implicitWidth + 50))
                    TextMetrics {
                        id: nameWidth
                        font: label.font
                        text: tab.name
                    }
                    height: tabRow.height

                    Gloss {
                        anchors.fill: parent
                        anchors.topMargin: 3
                        anchors.bottomMargin: 2
                        radius: 7 * AppTheme.cornerScale
                        fill: tab.current ? Qt.rgba(1, 1, 1, 0.16)
                              : mouse.containsMouse ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(1, 1, 1, 0.02)
                        rimLight: tab.current ? 0.6 : 0.15
                    }
                    Rectangle {
                        // the active tab's mark
                        visible: tab.current
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 2
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: parent.width - 18
                        height: 2
                        radius: 1
                        color: AppTheme.accent
                    }
                    Rectangle {
                        // searching
                        id: dot
                        objectName: "tabSearchingDot"
                        anchors.left: parent.left
                        anchors.leftMargin: 9
                        anchors.verticalCenter: parent.verticalCenter
                        width: 7
                        height: 7
                        radius: 3.5
                        color: tab.searching ? AppTheme.success : Qt.rgba(1, 1, 1, 0.22)
                        SequentialAnimation on opacity {
                            running: tab.searching
                            loops: Animation.Infinite
                            NumberAnimation { to: 0.35; duration: 700; easing.type: Easing.InOutSine }
                            NumberAnimation { to: 1; duration: 700; easing.type: Easing.InOutSine }
                            onRunningChanged: if (!running) dot.opacity = 1
                        }
                    }
                    Text {
                        id: label
                        visible: !tab.renaming
                        anchors.left: dot.right
                        anchors.leftMargin: 7
                        anchors.right: attempts.left
                        anchors.rightMargin: 2
                        anchors.verticalCenter: parent.verticalCenter
                        text: tab.name
                        elide: Text.ElideRight
                        font.pixelSize: 12
                        color: tab.current ? AppTheme.text : AppTheme.textMuted
                    }
                    // its attempts so far, to compare tabs searching side by side
                    Text {
                        id: attempts
                        objectName: "tabAttempts"
                        visible: !tab.renaming && text.length > 0
                        anchors.right: closeButton.left
                        anchors.rightMargin: 3
                        anchors.verticalCenter: parent.verticalCenter
                        text: tab.session && tab.session.controller.liveMetricsVisible
                              ? tab.session.controller.iterationCountText : ""
                        font.pixelSize: 11
                        font.family: "monospace"
                        color: tab.searching ? AppTheme.success : tab.current ? AppTheme.text : AppTheme.textMuted
                    }
                    ThemedTextField {
                        id: renameField
                        objectName: "tabRenameField"
                        visible: tab.renaming
                        anchors.left: dot.right
                        anchors.leftMargin: 4
                        anchors.right: parent.right
                        anchors.rightMargin: 4
                        anchors.verticalCenter: parent.verticalCenter
                        height: parent.height - 6
                        font.pixelSize: 12
                        padding: 2
                        color: AppTheme.text
                        selectByMouse: true
                        background: Rectangle {
                            radius: 4
                            color: AppTheme.surface
                            border.width: 1
                            border.color: AppTheme.focus
                        }
                        onVisibleChanged: {
                            if (visible) {
                                text = tab.session.customName.length > 0 ? tab.session.customName : tab.name
                                forceActiveFocus()
                                selectAll()
                            }
                        }
                        // hidden again, it gives the keys back (Ctrl+V, typing)
                        function finish() {
                            tab.renaming = false
                            focus = false
                        }
                        onAccepted: {
                            strip.tabs.renameTab(tab.index, text)
                            finish()
                        }
                        onActiveFocusChanged: if (!activeFocus && tab.renaming) accepted()
                        Keys.onEscapePressed: finish()
                    }
                    MouseArea {
                        id: mouse
                        anchors.fill: parent
                        enabled: !tab.renaming
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
                        property real pressX: 0
                        property bool dragging: false
                        onPressed: event => {
                            pressX = event.x
                            dragging = false
                            strip.previewIndex = -1
                            if (event.button === Qt.LeftButton)
                                strip.tabs.currentIndex = tab.index
                        }
                        onPositionChanged: event => {
                            if (!(pressed && (pressedButtons & Qt.LeftButton)))
                                return
                            if (!dragging && Math.abs(event.x - pressX) < 8)
                                return
                            dragging = true
                            // the tab moves to where it is dragged
                            const p = mapToItem(tabRow, event.x, height / 2)
                            for (let i = 0; i < repeater.count; ++i) {
                                const other = repeater.itemAt(i)
                                if (i !== tab.index && p.x >= other.x && p.x < other.x + other.width) {
                                    strip.tabs.moveTab(tab.index, i)
                                    break
                                }
                            }
                        }
                        onClicked: event => {
                            if (event.button === Qt.MiddleButton)
                                strip.closeRequested(tab.index)
                            else if (event.button === Qt.RightButton)
                                tabMenu.popupFor(tab.index)
                        }
                        onDoubleClicked: event => {
                            if (event.button === Qt.LeftButton)
                                tab.renaming = true
                        }
                        onContainsMouseChanged: {
                            if (containsMouse) {
                                strip.hoveredIndex = tab.index
                                // from one tab's card to the next at once
                                if (strip.previewIndex >= 0 && !pressed)
                                    strip.previewIndex = tab.index
                                else if (!pressed)
                                    previewTimer.restart()
                            } else {
                                if (strip.hoveredIndex === tab.index)
                                    strip.hoveredIndex = -1
                                hideTimer.restart()
                            }
                        }
                        Timer {
                            id: previewTimer
                            interval: 450
                            onTriggered: if (mouse.containsMouse && !mouse.pressed && !tab.renaming)
                                             strip.previewIndex = tab.index
                        }
                    }
                    ThemedIconButton {
                        id: closeButton
                        objectName: "tabCloseButton"

                        anchors.right: parent.right
                        anchors.rightMargin: 3
                        anchors.verticalCenter: parent.verticalCenter
                        width: 18
                        height: 18
                        padding: 3
                        opacity: tab.current || mouse.containsMouse || hovered ? 1 : 0
                        visible: !tab.renaming
                        icon.source: "qrc:/icons/x.svg"
                        icon.color: hovered ? AppTheme.text : AppTheme.textMuted
                        icon.width: 12
                        icon.height: 12
                        background: Rectangle {
                            radius: 4
                            color: closeButton.hovered ? Qt.rgba(1, 1, 1, 0.14) : "transparent"
                        }
                        onClicked: strip.closeRequested(tab.index)
                        ToolTip.visible: hovered
                        ToolTip.delay: 600
                        ToolTip.text: qsTr("Close tab (Ctrl+W)")
                    }
                }
            }
        }
    }

    Item {
        id: commandDock
        anchors.right: newTabButton.left
        anchors.rightMargin: strip.commandWidth > 0 ? 6 : 0
        anchors.verticalCenter: parent.verticalCenter
        width: strip.commandWidth
        height: parent.height
    }

    ThemedIconButton {
        id: newTabButton
        objectName: "newTabButton"

        anchors.right: parent.right
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        width: 24
        height: 22
        padding: 4
        icon.source: "qrc:/icons/plus.svg"
        icon.color: hovered ? AppTheme.text : AppTheme.textMuted
        icon.width: 14
        icon.height: 14
        background: Rectangle {
            radius: 5
            color: newTabButton.hovered ? Qt.rgba(1, 1, 1, 0.12) : "transparent"
        }
        onClicked: strip.tabs.newTab()
        ToolTip.visible: hovered
        ToolTip.delay: 600
        ToolTip.text: qsTr("New tab (Ctrl+T)")
    }

    Timer {
        id: hideTimer
        interval: 250
        onTriggered: {
            if (!card.hovered && strip.hoveredIndex < 0)
                strip.previewIndex = -1
        }
    }

    TabPreviewCard {
        id: card
        tabs: strip.tabs
        index: strip.previewIndex
        anchorItem: strip.previewAnchor
        onLeft: hideTimer.restart()
    }

    GlassMenu {
        id: tabMenu
        objectName: "tabMenu"
        // The tab clicked, wherever it is by the time of the choice.
        property QtObject session: null
        readonly property bool stored: session !== null && session.tas !== null && session.tas.stored
        function popupFor(tabIndex) {
            session = strip.tabs.tabAt(tabIndex)
            popup()
        }
        function tabIndex() {
            return session ? strip.tabs.indexOf(session.id) : -1
        }
        ThemedMenuItem {
            text: qsTr("Rename")
            onTriggered: strip.startRename(tabMenu.tabIndex())
        }
        ThemedMenuItem {
            objectName: "duplicateTabMenuItem"
            text: qsTr("Duplicate")
            onTriggered: strip.tabs.duplicateTab(tabMenu.tabIndex())
        }
        ThemedMenuItem {
            objectName: "saveSetupToTasMenuItem"
            text: qsTr("Save setup to TAS")
            enabled: tabMenu.stored && tabMenu.session.setupDiffersFromTas
            onTriggered: strip.tabs.saveSetupToTas(tabMenu.tabIndex())
        }
        MenuSeparator {}
        ThemedMenuItem {
            objectName: "copyTabRunCodeMenuItem"
            text: qsTr("Share run")
            enabled: tabMenu.stored
            onTriggered: strip.tabs.shareCodes.copyRunCodeOfTas(tabMenu.session.tas.id)
        }
        ThemedMenuItem {
            objectName: "copyTabSettingsCodeMenuItem"
            text: qsTr("Copy settings code")
            onTriggered: strip.tabs.shareCodes.copySettingsCodeOfTab(tabMenu.tabIndex())
        }
        MenuSeparator {}
        // new TASes from this tab's: in a new tab
        ThemedMenuItem {
            objectName: "branchHereMenuItem"
            text: tabMenu.stored ? qsTr("New TAS with the inputs up to %1").arg(strip.raceTime(tabMenu.session.viewer.timeMs))
                         : qsTr("New TAS with the inputs up to here")
            enabled: tabMenu.stored
            onTriggered: strip.tabs.branchTas(tabMenu.session.tas.id, tabMenu.session.viewer.timeMs,
                                              qsTr("%1 from %2").arg(tabMenu.session.tas.name)
                                                  .arg(strip.raceTime(tabMenu.session.viewer.timeMs)), true)
        }
        ThemedMenuItem {
            objectName: "newTasFromStartMenuItem"
            text: qsTr("New TAS from the start of the map")
            enabled: tabMenu.stored
            onTriggered: strip.tabs.newTasFromStart(tabMenu.session.tas.id, "", true)
        }
        MenuSeparator {}
        ThemedMenuItem {
            text: qsTr("Close")
            shortcutText: "Ctrl+W"
            onTriggered: strip.closeRequested(tabMenu.tabIndex())
        }
    }
}
