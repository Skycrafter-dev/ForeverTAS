import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// The TASes panel (docs/TABS.md): the TASes of the shown tab's map. Each
// shows its best, its base revision, and each tab on it with its search's
// state, live best and attempts; the one chosen shows its lineage (every change of its base,
// newest first). New TAS makes one from the start of the map; the buttons
// and the right button open, branch, rename and delete. A double click
// shows the TAS: its tab when one shows it, else in this tab.
FocusScope {
    id: root
    objectName: "tasesPanel"
    required property var tabs
    required property var controller
    required property var viewer
    readonly property var history: tabs.history
    // History is read while the panel shows (each TAS's best and restarts)
    Binding {
        target: root.history
        property: "tasesShown"
        value: root.visible
    }
    readonly property var shownTas: tabs.current && tabs.current.tas && tabs.current.tas.stored ? tabs.current.tas : null
    readonly property string mapKey: shownTas ? shownTas.mapKey : ""
    readonly property var tases: mapKey.length > 0 ? tabs.tasList(mapKey) : null
    signal showHistory(string tasId)

    property string selectedId: shownTas ? shownTas.id : ""
    readonly property var selected: revision >= 0 && selectedId.length > 0 ? tabs.findTas(selectedId) : null
    onShownTasChanged: if (shownTas) selectedId = shownTas.id
    // tabs and History change what each row says
    property int revision: 0
    Connections {
        target: root.tabs
        function onCountChanged() { root.revision++ }
        function onDataChanged() { root.revision++ }
        function onSearchingChanged() { root.revision++ }
        function onCurrentChanged() { root.revision++ }
    }
    Connections {
        target: root.history
        function onRowsChanged() { historyRevision.restart() }
    }
    // History changes many times a second while searching
    Timer {
        id: historyRevision
        interval: 500
        onTriggered: root.revision++
    }

    function tabsOf(id) { return revision >= 0 ? tabs.tabsOfTas(id) : [] }
    function searching(id) { return tabsOf(id).some(t => t.searching) }
    function bestText(id) {
        const best = revision >= 0 ? history.bestOfTas(id) : ({})
        if (best.result === undefined) return ""
        return HistoryFormat.result(best, true)
    }
    function bestOf(id) { return revision >= 0 ? history.bestOfTas(id) : ({}) }
    // shows a TAS: the tab showing it, else in this tab (a new one when this one searches)
    function show(id) {
        const shownIn = tabsOf(id)
        if (shownIn.length > 0) {
            tabs.currentIndex = shownIn[0].index
            return
        }
        tabs.openTas(id, root.controller.running)
    }
    function raceTime(ms) {
        const total = Math.max(0, Math.round(ms / 10)) / 100
        const minutes = Math.floor(total / 60)
        const seconds = (total - minutes * 60).toFixed(2)
        return minutes > 0 ? minutes + ":" + (seconds < 10 ? "0" : "") + seconds : seconds
    }
    // how a base change came, in words
    function changeText(tas, entry) {
        const source = entry.source ?? ({})
        switch (entry.kind) {
        case "start": return qsTr("From the start of the map")
        case "replay": {
            const path = String(source.replay ?? "")
            return path.length > 0 ? qsTr("From the replay %1").arg(path.split(/[\\/]/).pop()) : qsTr("From a replay")
        }
        case "keep": {
            if ((source.session ?? "").length > 0 && source.base === true) {
                const searched = history.searchOf(source.session)
                return searched.searchNumber !== undefined
                       ? qsTr("Took the base of search %1, restart %2").arg(searched.searchNumber).arg(source.restart)
                       : qsTr("Took the base of restart %1 of a search").arg(source.restart)
            }
            if ((source.session ?? "").length > 0) {
                const search = history.searchOf(source.session)
                return search.searchNumber !== undefined
                       ? qsTr("Kept search %1, restart %2").arg(search.searchNumber).arg(source.restart)
                       : qsTr("Kept restart %1 of a search").arg(source.restart)
            }
            if (source.attempt !== undefined) return qsTr("Kept the attempt %1").arg(source.attempt)
            if (source.search === "best") return qsTr("Kept the search's best")
            return qsTr("Kept a result")
        }
        case "edit": return qsTr("Edited the inputs")
        case "restore": return qsTr("Back to revision %1").arg(source.revision)
        case "branch":
            return source.atMs !== undefined
                   ? qsTr("Branched from %1 at %2 (its revision %3)").arg(source.tasName).arg(raceTime(source.atMs)).arg(source.revision)
                   : qsTr("Branched from %1, all its inputs (its revision %2)").arg(source.tasName).arg(source.revision)
        case "history": {
            const search = history.searchOf(source.session ?? "")
            return search.searchNumber !== undefined
                   ? qsTr("From %1's search %2, restart %3").arg(source.tasName ?? "").arg(search.searchNumber).arg(source.restart)
                   : qsTr("From a History row of %1").arg(source.tasName ?? "")
        }
        }
        return entry.kind
    }
    function originText(tas) {
        const lineage = tas ? tas.lineage : []
        return lineage.length > 0 ? changeText(tas, lineage[0]) : ""
    }
    function whenText(utc) {
        const ms = Date.parse(utc)
        return isFinite(ms) ? HistoryFormat.when(ms) : ""
    }
    readonly property string deleteRefusal: selected && searching(selected.id)
                                           ? qsTr("A tab on this TAS is searching: stop it first.") : ""

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            visible: root.mapKey.length > 0
            spacing: 4
            ThemedButton {
                objectName: "newTasButton"
                text: qsTr("New TAS")
                implicitHeight: 26
                font.pixelSize: 11
                onClicked: namePopup.ask("start")
            }
            ThemedButton {
                objectName: "branchTasButton"
                text: qsTr("Branch")
                implicitHeight: 26
                font.pixelSize: 11
                enabled: root.selected !== null
                onClicked: namePopup.ask("branch")
            }
            Item { Layout.fillWidth: true }
            Label {
                text: root.tases ? (root.tases.count === 1 ? qsTr("1 TAS") : qsTr("%1 TASes").arg(root.tases.count)) : ""
                color: AppTheme.textFaint
                font.pixelSize: 11
            }
        }

        ListView {
            id: list
            objectName: "tasList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 60
            visible: root.mapKey.length > 0
            clip: true
            focus: true
            spacing: 2
            model: root.tases
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            Keys.onPressed: event => {
                const ids = []
                for (let i = 0; i < list.count; ++i) ids.push(root.tases.at(i).id)
                const at = ids.indexOf(root.selectedId)
                if (event.key === Qt.Key_Down && at + 1 < ids.length) root.selectedId = ids[at + 1]
                else if (event.key === Qt.Key_Up && at > 0) root.selectedId = ids[at - 1]
                else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) { if (root.selected) root.show(root.selectedId) }
                else if (event.key === Qt.Key_F2) { const item = list.itemAtIndex(at); if (item) item.renaming = true }
                else if (event.key === Qt.Key_Delete) { if (root.selected) deleteDialog.ask(root.selected) }
                else return
                event.accepted = true
            }

            delegate: Rectangle {
                id: item
                required property int index
                required property var model
                readonly property string tasId: model.id
                readonly property string name: model.name
                readonly property int baseRevision: model.baseRevision
                readonly property bool chosen: item.tasId === root.selectedId
                readonly property bool shownHere: root.shownTas !== null && root.shownTas.id === item.tasId
                readonly property var shownIn: root.tabsOf(item.tasId)
                readonly property bool searching: shownIn.some(t => t.searching)
                readonly property var best: root.bestOf(item.tasId)
                property bool renaming: false
                objectName: "tasRow_" + index
                width: ListView.view.width
                // a line for the TAS, one for its counts, one per tab on it
                height: 40 + shownIn.length * 34
                radius: 6 * AppTheme.cornerScale
                color: chosen ? AppTheme.selection : rowMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.05) : Qt.rgba(1, 1, 1, 0.02)

                Rectangle {
                    x: 0
                    width: 3
                    height: parent.height
                    radius: 1.5
                    color: AppTheme.runColor(item.index)
                }
                MouseArea {
                    id: rowMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: mouse => {
                        list.forceActiveFocus()
                        root.selectedId = item.tasId
                        if (mouse.button === Qt.RightButton) tasMenu.popup()
                    }
                    onDoubleClicked: root.show(item.tasId)
                    onContainsMouseChanged: {
                        if (containsMouse) {
                            root.hoveredItem = item
                            if (card.visible) card.show(item)
                            else cardTimer.restart()
                        } else if (root.hoveredItem === item) {
                            root.hoveredItem = null
                            cardHide.restart()
                        }
                    }
                }
                ColumnLayout {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.leftMargin: 10
                    anchors.rightMargin: 8
                    anchors.topMargin: 3
                    spacing: 0
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 17
                        spacing: 6
                        Rectangle {
                            objectName: "tasSearchingDot"
                            visible: item.searching
                            width: 7; height: 7; radius: 3.5
                            color: AppTheme.success
                        }
                        Label {
                            objectName: "tasName"
                            visible: !item.renaming
                            Layout.fillWidth: true
                            text: item.name
                            elide: Text.ElideRight
                            font.pixelSize: 12
                            font.bold: item.shownHere
                            color: AppTheme.text
                        }
                        ThemedTextField {
                            id: renameField
                            objectName: "tasRenameField"
                            visible: item.renaming
                            Layout.fillWidth: true
                            implicitHeight: 20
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
                                    text = item.name
                                    selectAll()
                                    forceActiveFocus()
                                }
                            }
                            onAccepted: {
                                if (text.trim().length > 0) root.tabs.renameTas(item.tasId, text)
                                item.renaming = false
                                list.forceActiveFocus()
                            }
                            Keys.onEscapePressed: { item.renaming = false; list.forceActiveFocus() }
                            onActiveFocusChanged: if (!activeFocus && item.renaming) accepted()
                        }
                        Label {
                            objectName: "tasBest"
                            text: item.best.result !== undefined ? HistoryFormat.result(item.best, true) : ""
                            font.family: "monospace"
                            font.pixelSize: 11
                            color: item.best.running ? AppTheme.success : AppTheme.text
                        }
                    }
                    Label {
                        objectName: "tasLine"
                        Layout.fillWidth: true
                        Layout.preferredHeight: 17
                        elide: Text.ElideRight
                        font.pixelSize: 11
                        color: AppTheme.textMuted
                        text: {
                            const parts = [qsTr("revision %1").arg(item.baseRevision)]
                            const rows = root.revision >= 0 ? root.history.rowsOfTas(item.tasId) : 0
                            parts.push(rows === 1 ? qsTr("1 restart") : qsTr("%1 restarts").arg(rows))
                            if (item.shownIn.length === 0)
                                parts.push(qsTr("in no tab"))
                            return parts.join(" · ")
                        }
                    }
                    // each tab on it: its search's state, live best and
                    // attempts, to compare tabs searching side by side
                    Repeater {
                        model: item.shownIn
                        delegate: ColumnLayout {
                            id: tabLine
                            required property var modelData
                            readonly property var session: root.tabs.tabAt(modelData.index)
                            readonly property var searchController: session ? session.controller : null
                            readonly property bool running: searchController !== null && searchController.running
                            objectName: "tasTabLine"
                            Layout.fillWidth: true
                            Layout.preferredHeight: 34
                            spacing: 0
                            RowLayout {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 17
                                spacing: 6
                                Rectangle {
                                    Layout.leftMargin: 2
                                    width: 7; height: 7; radius: 3.5
                                    color: tabLine.running ? AppTheme.success : Qt.rgba(1, 1, 1, 0.28)
                                }
                                Label {
                                    objectName: "tasTabName"
                                    Layout.fillWidth: true
                                    text: tabLine.modelData.name
                                    elide: Text.ElideRight
                                    font.pixelSize: 11
                                    font.bold: root.tabs.current !== null && root.tabs.current === tabLine.session
                                    color: AppTheme.text
                                }
                                Label {
                                    objectName: "tasTabBest"
                                    text: tabLine.searchController ? HistoryFormat.liveBest(tabLine.searchController.liveRow) : ""
                                    visible: text.length > 0
                                    font.family: "monospace"
                                    font.pixelSize: 11
                                    color: tabLine.running ? AppTheme.success : AppTheme.text
                                }
                            }
                            Label {
                                objectName: "tasTabAttempts"
                                Layout.fillWidth: true
                                Layout.leftMargin: 15
                                Layout.preferredHeight: 17
                                elide: Text.ElideRight
                                text: tabLine.searchController
                                      ? (tabLine.searchController.liveMetricsVisible
                                         ? HistoryFormat.attempts(tabLine.searchController.liveMetricsVisible, tabLine.searchController.iterationCountText, tabLine.searchController.running, tabLine.searchController.throughputText)
                                         : qsTr("not searching"))
                                      : ""
                                font.pixelSize: 11
                                color: AppTheme.textMuted
                            }
                        }
                    }
                }
            }
        }

        // ---- the TAS chosen: its actions and lineage ----
        ColumnLayout {
            objectName: "tasDetails"
            Layout.fillWidth: true
            visible: root.selected !== null
            spacing: 4
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: AppTheme.border
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                ThemedButton {
                    objectName: "openTasButton"
                    text: qsTr("Open")
                    implicitHeight: 26
                    font.pixelSize: 11
                    onClicked: openMenu.popup()
                }
                ThemedButton {
                    objectName: "tasHistoryButton"
                    text: qsTr("History")
                    implicitHeight: 26
                    font.pixelSize: 11
                    onClicked: root.showHistory(root.selectedId)
                }
                ThemedButton {
                    objectName: "renameTasButton"
                    text: qsTr("Rename")
                    implicitHeight: 26
                    font.pixelSize: 11
                    onClicked: {
                        for (let i = 0; i < list.count; ++i) {
                            const row = list.itemAtIndex(i)
                            if (row && row.tasId === root.selectedId) row.renaming = true
                        }
                    }
                }
                Item { Layout.fillWidth: true }
                ThemedButton {
                    objectName: "deleteTasButton"
                    text: qsTr("Delete")
                    implicitHeight: 26
                    font.pixelSize: 11
                    // refused while searching, saying why
                    opacity: root.deleteRefusal.length > 0 ? 0.5 : 1
                    onClicked: root.deleteRefusal.length > 0 ? refusalTip.open() : deleteDialog.ask(root.selected)
                    ToolTip.visible: hovered
                    ToolTip.delay: 300
                    ToolTip.text: root.deleteRefusal.length > 0 ? root.deleteRefusal : qsTr("Delete this TAS (asks first)")
                    ToolTip {
                        id: refusalTip
                        text: root.deleteRefusal
                        timeout: 2500
                    }
                }
            }
            Label {
                objectName: "tasOrigin"
                Layout.fillWidth: true
                elide: Text.ElideRight
                font.pixelSize: 11
                color: AppTheme.textMuted
                text: root.selected ? qsTr("Made %1 · %2").arg(root.whenText(root.selected.createdUtc)).arg(root.originText(root.selected)) : ""
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Lineage")
                font.pixelSize: 11
                font.weight: Font.Medium
                color: AppTheme.textMuted
            }
            ListView {
                id: lineage
                objectName: "tasLineage"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 132)
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                model: root.selected ? root.selected.lineage.slice().reverse() : []
                delegate: Rectangle {
                    id: change
                    required property var modelData
                    required property int index
                    width: ListView.view.width
                    height: 22
                    color: changeMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.05) : "transparent"
                    radius: 4
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 4
                        anchors.rightMargin: 4
                        spacing: 6
                        Label {
                            text: "r" + change.modelData.revision
                            font.family: "monospace"
                            font.pixelSize: 11
                            font.bold: root.selected && change.modelData.revision === root.selected.baseRevision
                            color: AppTheme.text
                            Layout.preferredWidth: 30
                        }
                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            font.pixelSize: 11
                            color: AppTheme.text
                            text: root.changeText(root.selected, change.modelData)
                                  + ((change.modelData.tabName ?? "").length > 0 ? qsTr(" · tab %1").arg(change.modelData.tabName) : "")
                        }
                        Label {
                            visible: !restoreButton.visible
                            text: root.whenText(change.modelData.utc)
                            font.pixelSize: 11
                            color: AppTheme.textMuted
                        }
                    }
                    MouseArea {
                        id: changeMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: {
                            // that revision's inputs in the race view
                            const inputs = root.tabs.tasBaseAt(root.selectedId, change.modelData.revision)
                            if (inputs.length === 0) return
                            root.viewer.previewingHistory = true
                            root.viewer.previewInputScript = inputs
                        }
                    }
                    // (on the row the pointer is on, but the base's own)
                    ThemedButton {
                        id: restoreButton
                        objectName: "tasRestoreRevision_" + change.modelData.revision
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        implicitHeight: 20
                        font.pixelSize: 10
                        text: qsTr("Make it the base")
                        visible: (changeMouse.containsMouse || hovered) && root.selected
                                 && change.modelData.revision !== root.selected.baseRevision
                        onClicked: root.tabs.restoreTasRevision(root.selectedId, change.modelData.revision)
                    }
                    ToolTip.visible: changeMouse.containsMouse && !restoreButton.hovered
                    ToolTip.delay: 700
                    ToolTip.text: qsTr("Show revision %1 in the race view").arg(change.modelData.revision)
                }
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.mapKey.length === 0
            text: qsTr("Open a map: its TASes show here.")
            color: AppTheme.textMuted
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    GlassMenu {
        id: openMenu
        ThemedMenuItem {
            objectName: "openTasHere"
            text: qsTr("Open in this tab")
            enabled: root.selected !== null && !root.controller.running && root.selected !== root.shownTas
            onTriggered: root.tabs.openTas(root.selectedId, false)
        }
        ThemedMenuItem {
            objectName: "openTasNewTab"
            text: qsTr("Open in a new tab")
            enabled: root.selected !== null
            onTriggered: root.tabs.openTas(root.selectedId, true)
        }
        ThemedMenuItem {
            readonly property var shownIn: root.selected ? root.tabsOf(root.selectedId) : []
            text: shownIn.length > 0 ? qsTr("Show tab %1").arg(shownIn[0].name) : qsTr("Show its tab")
            enabled: shownIn.length > 0
            onTriggered: root.tabs.currentIndex = shownIn[0].index
        }
    }

    GlassMenu {
        id: tasMenu
        objectName: "tasContextMenu"
        property var comparisonOwner: null
        property string comparisonContext: ""
        property string comparisonTasId: ""
        onAboutToShow: {
            comparisonOwner = root.viewer
            comparisonContext = root.viewer.comparisonSourceContext()
            comparisonTasId = root.selectedId
        }
        ThemedMenuItem {
            objectName: "tasMenuCompare"
            text: qsTr("Use as comparison car")
            enabled: !!root.selected && root.selected.id === tasMenu.comparisonTasId &&
                     tasMenu.comparisonOwner === root.viewer && root.viewer.loaded && !root.viewer.loading &&
                     !root.viewer.comparisonLoading && root.selected.mapKey === root.viewer.loadedMapKey &&
                     root.selected.baseScript.length > 0
            onTriggered: {
                const tas = root.tabs.findTas(tasMenu.comparisonTasId)
                if (tas && tasMenu.comparisonOwner === root.viewer && tas.id === root.selectedId)
                    root.viewer.loadComparisonInputs(tas.baseScript, tas.name, tasMenu.comparisonContext, tas.mapKey)
            }
        }
        ThemedMenuItem {
            text: qsTr("Open in this tab")
            enabled: root.selected !== null && !root.controller.running && root.selected !== root.shownTas
            onTriggered: root.tabs.openTas(root.selectedId, false)
        }
        ThemedMenuItem {
            text: qsTr("Open in a new tab")
            onTriggered: root.tabs.openTas(root.selectedId, true)
        }
        ThemedMenuItem {
            text: qsTr("Show its History")
            onTriggered: root.showHistory(root.selectedId)
        }
        ThemedMenuItem {
            objectName: "tasCopyRunCode"
            text: qsTr("Share run")
            enabled: root.selected !== null && root.tabs.shareCodes !== null
            onTriggered: root.tabs.shareCodes.copyRunCodeOfTas(root.selectedId)
        }
        MenuSeparator {}
        ThemedMenuItem {
            text: qsTr("Rename")
            shortcutText: "F2"
            onTriggered: {
                for (let i = 0; i < list.count; ++i) {
                    const row = list.itemAtIndex(i)
                    if (row && row.tasId === root.selectedId) row.renaming = true
                }
            }
        }
        ThemedMenuItem {
            objectName: "branchAtTimeMenuItem"
            text: qsTr("New TAS with the inputs up to %1").arg(root.raceTime(root.viewer.timeMs))
            onTriggered: root.tabs.branchTas(root.selectedId, root.viewer.timeMs,
                                             qsTr("%1 from %2").arg(root.selected.name).arg(root.raceTime(root.viewer.timeMs)), true)
        }
        ThemedMenuItem {
            text: qsTr("New TAS with all its inputs")
            onTriggered: root.tabs.branchTas(root.selectedId, -1, "", true)
        }
        MenuSeparator {}
        ThemedMenuItem {
            text: qsTr("Delete...")
            shortcutText: "Del"
            enabled: root.deleteRefusal.length === 0
            onTriggered: deleteDialog.ask(root.selected)
        }
    }

    // New TAS / Branch: its name, and where to open it
    GlassDialog {
        id: namePopup
        objectName: "tasNameDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 360
        modal: true
        property string mode: "start"
        property bool allInputs: false
        title: mode === "start" ? qsTr("New TAS from the start of the map") : qsTr("Branch %1").arg(root.selected ? root.selected.name : "")
        function ask(what) {
            mode = what
            allInputs = false
            nameField.text = what === "start" ? "" : (root.selected ? qsTr("%1 from %2").arg(root.selected.name).arg(root.raceTime(root.viewer.timeMs)) : "")
            open()
            nameField.forceActiveFocus()
            nameField.selectAll()
        }
        function create(newTab) {
            const source = mode === "start" ? (root.shownTas ? root.shownTas.id : root.selectedId) : root.selectedId
            if (mode === "start")
                root.tabs.newTasFromStart(source, nameField.text, newTab)
            else
                root.tabs.branchTas(source, allInputs ? -1 : root.viewer.timeMs, nameField.text, newTab)
            close()
        }
        contentItem: ColumnLayout {
            spacing: 8
            ThemedTextField {
                id: nameField
                objectName: "tasNameField"
                Layout.fillWidth: true
                placeholderText: namePopup.mode === "start" ? (root.shownTas ? root.shownTas.mapName : "") : qsTr("Name")
                placeholderTextColor: AppTheme.textFaint
                color: AppTheme.text
                selectByMouse: true
                onAccepted: namePopup.create(true)
                background: Rectangle {
                    radius: 5 * AppTheme.cornerScale
                    color: AppTheme.surface
                    border.width: 1
                    border.color: nameField.activeFocus ? AppTheme.focus : AppTheme.border
                }
            }
            ColumnLayout {
                visible: namePopup.mode === "branch"
                spacing: 2
                ThemedRadioButton {
                    text: qsTr("Its inputs up to %1 (the race view's time)").arg(root.raceTime(root.viewer.timeMs))
                    checked: !namePopup.allInputs
                    onClicked: namePopup.allInputs = false
                }
                ThemedRadioButton {
                    text: qsTr("All its inputs")
                    checked: namePopup.allInputs
                    onClicked: namePopup.allInputs = true
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                ThemedButton {
                    text: qsTr("Cancel")
                    onClicked: namePopup.close()
                }
                ThemedButton {
                    objectName: "tasCreateHere"
                    text: qsTr("In this tab")
                    enabled: !root.controller.running
                    onClicked: namePopup.create(false)
                }
                ThemedButton {
                    objectName: "tasCreateNewTab"
                    text: qsTr("In a new tab")
                    highlighted: true
                    onClicked: namePopup.create(true)
                }
            }
        }
    }

    GlassDialog {
        id: deleteDialog
        objectName: "deleteTasDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 380
        modal: true
        property var tas: null
        title: tas ? qsTr("Delete %1?").arg(tas.name) : ""
        function ask(value) {
            if (!value) return
            if (root.searching(value.id)) {
                refusalTip.open()
                return
            }
            tas = value
            open()
        }
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: AppTheme.text
                text: {
                    if (!deleteDialog.tas) return ""
                    const shownIn = root.tabsOf(deleteDialog.tas.id)
                    return (shownIn.length === 0 ? qsTr("Its inputs and lineage go for good.")
                            : shownIn.length === 1 ? qsTr("Its inputs and lineage go for good, and its tab closes.")
                            : qsTr("Its inputs and lineage go for good, and its %1 tabs close.").arg(shownIn.length))
                           + " " + qsTr("Its History rows stay with the map.")
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                ThemedButton {
                    text: qsTr("Cancel")
                    onClicked: deleteDialog.close()
                }
                ThemedButton {
                    objectName: "confirmDeleteTas"
                    text: qsTr("Delete")
                    highlighted: true
                    onClicked: {
                        root.tabs.deleteTas(deleteDialog.tas.id)
                        deleteDialog.close()
                    }
                }
            }
        }
    }

    // ---- the card ----
    property Item hoveredItem: null
    Timer {
        id: cardTimer
        interval: 500
        onTriggered: if (root.hoveredItem) card.show(root.hoveredItem)
    }
    Timer {
        id: cardHide
        interval: 250
        onTriggered: if (!card.hovered && root.hoveredItem === null) card.close()
    }
    TasPreviewCard {
        id: card
        panel: root
        onLeft: cardHide.restart()
    }
}
