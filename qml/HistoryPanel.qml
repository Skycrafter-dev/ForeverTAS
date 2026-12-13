import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// The History panel (docs/TABS.md): the map's History, every TAS's restarts
// (tabs.history, a HistoryModel), this TAS's by default. One row per
// restart: its result and its gain on the base it searched from, its TAS,
// tab, search and restart, the base revision, the target, attempts, time,
// when, and whether it was kept. Click a row to see its run in the race
// view; the right button and the buttons under the table do the rest;
// resting the pointer on a row shows its card.
FocusScope {
    id: root
    objectName: "historyPanel"
    required property var tabs
    required property var controller
    required property var viewer
    // TAS together (TogetherLink): someone else's row is branched through it
    property var together: null
    readonly property var history: tabs.history
    readonly property var setups: tabs.setups
    readonly property var tas: tabs.current ? tabs.current.tas : null
    readonly property string tasId: tas && tas.stored ? tas.id : ""
    readonly property bool hasMap: root.history.mapKey.length > 0

    component ScopeButton: ThemedButton {
        flat: !checked
        implicitHeight: 26
        leftPadding: 9
        rightPadding: 9
        font.pixelSize: 11
        elideText: false
    }
    // What a row's search started with: its setup and the base its restart
    // searched from (the right button's menu and the buttons under the table).
    component SetupMenu: GlassMenu {
        id: setupMenu
        property int rowIndex: -1
        // HistoryModel.setupOf: {} when the search did not save it
        property var setup: ({})
        readonly property bool saved: setup.code !== undefined
        title: qsTr("Setup it searched with")
        onAboutToShow: setup = root.history.setupOf(rowIndex)
        ThemedMenuItem {
            text: qsTr("Not saved: searches before this version didn't keep it")
            enabled: false
            visible: !setupMenu.saved
            height: visible ? implicitHeight : 0
        }
        ThemedMenuItem {
            objectName: "historyUseSetup"
            text: qsTr("Use in this tab")
            enabled: setupMenu.saved && !root.controller.running
            onTriggered: root.setups.useSearchSetup(setupMenu.setup, root.tabs.currentIndex)
        }
        ThemedMenuItem {
            objectName: "historySaveSetup"
            text: qsTr("Save as a setup")
            enabled: setupMenu.saved
            onTriggered: root.setups.saveSearchSetup(setupMenu.setup)
        }
        ThemedMenuItem {
            objectName: "historyCopySetupCode"
            text: qsTr("Copy settings code")
            enabled: setupMenu.saved
            onTriggered: root.setups.copySearchSetupCode(setupMenu.setup)
        }
    }
    component BaseMenu: GlassMenu {
        id: baseMenu
        property int rowIndex: -1
        // HistoryModel.baseOf: "" when neither the search nor its TAS has it
        property string base: ""
        property var row: ({})
        title: qsTr("Base it searched from")
        onAboutToShow: {
            row = root.history.get(rowIndex)
            base = root.history.baseOf(rowIndex)
        }
        ThemedMenuItem {
            text: qsTr("Not saved for this search")
            enabled: false
            visible: baseMenu.base.length === 0
            height: visible ? implicitHeight : 0
        }
        ThemedMenuItem {
            objectName: "historyShowSearchBase"
            text: qsTr("Show in the race view")
            enabled: baseMenu.base.length > 0
            onTriggered: root.previewRun(baseMenu.row, baseMenu.base)
        }
        ThemedMenuItem {
            objectName: "historyCopySearchBase"
            text: qsTr("Copy inputs")
            enabled: baseMenu.base.length > 0
            onTriggered: root.copyText(baseMenu.base)
        }
        ThemedMenuItem {
            objectName: "historyUseSearchBase"
            text: root.tas ? qsTr("Make it the base of %1").arg(root.tas.name) : qsTr("Make it the base")
            enabled: baseMenu.base.length > 0 && root.tasId.length > 0
                     && baseMenu.base !== root.controller.baseInputScript
            onTriggered: root.controller.keepInputs(baseMenu.base, { session: baseMenu.row.session,
                                                                     restart: baseMenu.row.restart, base: true })
        }
    }
    // "this" (the shown tab's TAS), "all", or another TAS's id
    property string scope: "this"
    readonly property string otherTasName: {
        if (scope === "this" || scope === "all") return ""
        const other = tabs.findTas(scope)
        return other ? other.name : ""
    }
    // the row chosen: a key of the model
    property string selectedKey: ""
    readonly property int selectedIndex: rowsRevision >= 0 ? history.indexOfKey(selectedKey) : -1
    readonly property var selected: selectedIndex >= 0 && rowsRevision >= 0 ? history.get(selectedIndex) : null
    property int rowsRevision: 0
    property bool inputsShown: false
    // the selected row's search, while it runs: its current best
    readonly property int runningTab: selected !== null && selected.running === true
                                      ? history.runningTab(selectedIndex) : -1
    readonly property var runningController: runningTab >= 0 ? tabs.tabAt(runningTab).controller : null
    readonly property string runningBest: runningController !== null ? runningController.bestInputsText : ""
    // Shows another TAS's rows (the TASes panel's "Show its History").
    function showTas(id) {
        scope = id === tasId ? "this" : id
    }
    Binding {
        target: root.history
        property: "tasFilter"
        value: root.scope === "all" ? "" : root.scope === "this" ? root.tasId : root.scope
    }
    Connections {
        target: root.history
        function onRowsChanged() { root.rowsRevision++ }
        function onMapKeyChanged() { root.scope = "this"; root.selectedKey = "" }
    }
    // the controller's choice (a search running picks its newest restart)
    function followController() {
        const directory = root.controller.selectedSessionDirectory
        const restart = root.controller.selectedCycleRestart
        if (directory.length > 0 && restart >= 0)
            root.selectedKey = directory + "#" + restart
    }
    Connections {
        target: root.controller
        function onHistoryChanged() { root.followController() }
    }
    onControllerChanged: followController()

    // A row chosen: its inputs are the History row shown (Keep, Copy all),
    // and its run shows in the race view (preview).
    function choose(index, preview = true) {
        const row = history.get(index)
        if (!row.key)
            return
        root.selectedKey = row.key
        table.positionViewAtIndex(index, ListView.Contain)
        if (!row.local)
            return
        if (row.running) {
            // the shown tab's running restart: the race view shows its search's best
            if (preview && tabs.current && row.tabId === tabs.current.id)
                root.controller.previewBaseInputs()
            return
        }
        if (!root.controller.selectHistoryRow(row.session, row.restart))
            return
        root.selectedKey = row.key
        if (!preview)
            return
        root.previewRun(row, root.controller.selectedInputsText)
    }
    // inputs on a row's map in the race view, as History shows its rows
    function previewRun(row, inputScript) {
        viewer.previewingHistory = true
        const alreadySelected = viewer.previewInputScript === inputScript
        viewer.previewInputScript = inputScript
        const packs = row.packsDirectory && row.packsDirectory.length > 0 ? row.packsDirectory : Preferences.packsDirectory
        const replay = root.controller.replayPath.length > 0 ? root.controller.replayPath : (row.replayPath ?? "")
        const needsMap = packs.length > 0 && replay.length > 0 && !viewer.isMapLoaded(packs, replay)
        if (needsMap)
            viewer.loadMap(packs, replay)
        else if (alreadySelected && viewer.loaded && packs.length > 0 && replay.length > 0)
            viewer.refreshInputPreview()
    }
    function canKeep(row) {
        // (the running search of this tab: its current best)
        if (!!row && row.running === true)
            return root.runningController === root.controller && root.selected !== null
                   && row.key === root.selected.key && root.runningBest.length > 0
                   && root.runningBest !== root.controller.baseInputScript
        return !!row && row.local === true && row.running !== true && root.tasId.length > 0
               && root.controller.selectedInputsText.length > 0
               && root.controller.selectedInputsText !== root.controller.baseInputScript
               && root.controller.selectedSessionDirectory === row.session
               && root.controller.selectedCycleRestart === row.restart
    }
    function keep(row) {
        if (!canKeep(row))
            return
        if (row.running === true)
            root.controller.keepInputs(root.runningBest, { search: "best" })
        else
            root.controller.keepInputs(root.controller.selectedInputsText, { session: row.session, restart: row.restart })
    }
    // someone else's row (TAS together): its inputs are asked of its owner
    function canBranch(row) {
        return !!row && row.local === false && root.together !== null
               && (row.ownerId ?? "").length > 0 && (row.rowId ?? "").length > 0
    }
    function newTas(row, newTab) {
        if (root.canBranch(row)) {
            root.together.branchHistory(row.ownerId, row.rowId)
            return
        }
        if (row === null || !row.local || row.running)
            return
        // named after the row: its TAS, search and restart
        const name = row.searchNumber > 0
                     ? qsTr("%1, search %2, restart %3").arg(row.tasName).arg(row.searchNumber).arg(row.restart)
                     : qsTr("%1, restart %2").arg(row.tasName).arg(row.restart)
        // a new tab opens in the background: History stays where it was
        const id = tabs.newTasFromHistory(row.session, row.restart, name, newTab, !newTab)
        if (id.length > 0 && newTab)
            madeTas.shown(id)
    }
    function copyInputs(index) {
        const text = history.inputsOf(index)
        if (text.length === 0)
            return
        clipboard.text = text
        clipboard.selectAll()
        clipboard.copy()
    }
    TextEdit { id: clipboard; visible: false }
    function copyText(text) {
        clipboard.text = text
        clipboard.selectAll()
        clipboard.copy()
    }

    // ---- columns ----
    FontMetrics { id: numberMetrics; font.family: "monospace"; font.pixelSize: 11 }
    FontMetrics { id: textMetrics; font.pixelSize: 11 }
    FontMetrics { id: headerMetrics; font.pixelSize: 11; font.weight: Font.Medium }
    // the first result column, when every row shown has the same one
    readonly property var resultColumn: rowsRevision >= 0 && history.sharedResult.label !== undefined
                                        ? history.sharedResult : null
    function sample(kind) {
        switch (kind) {
        case "speed": return "888.888888"
        case "time": return "88:88.888888"
        case "finishTime": return "88:88.888888888"
        case "distance": return "88888.888888"
        case "integer": return "8888888"
        default: return "88888.88888888"
        }
    }
    readonly property var columns: {
        const unit = resultColumn ? ResultFormat.unit(resultColumn.kind) : ""
        const kind = resultColumn ? resultColumn.kind : "speed"
        const width = (text, metrics) => Math.ceil(metrics.advanceWidth(text)) + 14
        const all = [
            { id: "mark", label: "", width: 18, keep: true },
            { id: "result", label: resultColumn ? ResultFormat.header(resultColumn.label, resultColumn.kind) : qsTr("Result"),
              sort: "result", numeric: true, keep: true,
              width: Math.max(width(resultColumn ? sample(kind) : "888.888888 km/h", numberMetrics),
                              width(resultColumn ? "" : sample("finishTime"), numberMetrics),
                              width((resultColumn ? ResultFormat.header(resultColumn.label, resultColumn.kind) : qsTr("Result")) + " ↓",
                                    headerMetrics)) },
            { id: "gain", label: qsTr("Gain"), sort: "gain", numeric: true, keep: true,
              width: width("+" + sample(resultColumn ? kind : "finishTime"), numberMetrics),
              tip: qsTr("The change from the base inputs' own result in the same restart; green when better") },
            { id: "raceAt", label: qsTr("At"), sort: "raceAt", numeric: true, width: width("88:88.88 ↓", numberMetrics),
              tip: qsTr("The race time of the result") },
            { id: "owner", label: qsTr("Owner"), sort: "owner", width: 80, shown: history.ownerShown },
            { id: "tas", label: qsTr("TAS"), sort: "tas", width: 84, stretch: true,
              shown: history.severalTases || root.scope === "all" },
            { id: "tab", label: qsTr("Tab"), sort: "tab", width: 90, stretch: true },
            { id: "search", label: qsTr("Search"), sort: "search", numeric: true, width: width("Search ↑", headerMetrics),
              tip: qsTr("Its TAS's searches, counted from the first") },
            { id: "restart", label: qsTr("Restart"), sort: "restart", numeric: true,
              width: width("Restart ↑", headerMetrics) },
            { id: "base", label: qsTr("Base"), sort: "base", numeric: true, width: width("Base ↑", headerMetrics),
              tip: qsTr("The revision of the TAS's base it searched from") },
            { id: "target", label: qsTr("Target"), sort: "target", width: 96 },
            { id: "attempts", label: qsTr("Attempts"), sort: "attempts", numeric: true, width: width("Attempts ↑", headerMetrics) },
            { id: "elapsed", label: qsTr("Elapsed"), sort: "elapsed", numeric: true, width: width("88:88.8", numberMetrics) },
            { id: "when", label: qsTr("When"), sort: "when", width: width("88 Mmm 88:88", textMetrics) }
        ]
        return all.filter(c => c.shown === undefined || c.shown)
    }
    // the columns that fit, the least needed going first; what is left over
    // widens the name columns
    readonly property var layoutColumns: {
        const available = Math.max(0, table.width - 4)
        // the target matters when the rows have several
        // (whose a row is goes last: without it someone else's row would look like yours)
        // (when it ran stays long: it tells the rows apart)
        const dropOrder = resultColumn ? ["target", "elapsed", "attempts", "base", "tab", "search", "raceAt", "restart", "when", "tas", "owner"]
                                       : ["elapsed", "attempts", "base", "tab", "search", "target", "raceAt", "restart", "when", "tas", "owner"]
        let shown = columns.slice()
        const total = list => list.reduce((sum, c) => sum + c.width, 0)
        for (const id of dropOrder) {
            if (total(shown) <= available) break
            shown = shown.filter(c => c.id !== id)
        }
        const stretchers = shown.filter(c => c.stretch)
        const extra = available - total(shown)
        return shown.map(c => Object.assign({}, c, {
            width: c.stretch && extra > 0 ? c.width + Math.min(120, extra / stretchers.length) : c.width
        }))
    }
    readonly property real rowWidth: layoutColumns.reduce((sum, c) => sum + c.width, 0)

    function cellText(row, id) {
        switch (id) {
        case "result": return root.resultColumn === null ? row.resultCellUnit : row.resultCell
        case "gain": return row.changeCell
        case "owner": return row.local ? qsTr("You") : row.owner
        case "tas": return row.tasName + (row.tasKnown ? "" : qsTr(" (deleted)"))
        case "tab": return row.tabName
        case "search": return row.searchNumber > 0 ? String(row.searchNumber) : "—"
        case "restart": return row.running ? qsTr("Running") : row.restart >= 0 ? String(row.restart) : "—"
        case "base": return row.baseRevision >= 0 ? "r" + row.baseRevision : "—"
        case "target": return row.target
        case "attempts": return row.attemptsText.length > 0 ? row.attemptsText : "—"
        case "raceAt": return row.raceAtMs === undefined ? "—" : ResultFormat.format("time", row.raceAtMs, 2)
        case "elapsed": return HistoryFormat.elapsed(row.elapsedMs)
        case "when": return HistoryFormat.when(row.at)
        }
        return ""
    }
    function cellColor(row, id) {
        switch (id) {
        case "gain": return row.direction > 0 ? AppTheme.success : row.direction < 0 ? AppTheme.error : AppTheme.textFaint
        case "restart": return row.running ? AppTheme.accent : AppTheme.text
        case "tab": return row.tabOpen ? AppTheme.text : AppTheme.textMuted
        case "tas": return row.tasKnown ? AppTheme.text : AppTheme.textMuted
        case "base": return row.tasRevision > row.baseRevision && row.baseRevision >= 0 ? AppTheme.textMuted : AppTheme.text
        case "raceAt": case "search": case "target": case "attempts": case "elapsed": case "when": case "owner":
            return AppTheme.textMuted
        }
        return AppTheme.text
    }
    function sortBy(column) {
        if (column.sort === undefined) return
        if (history.sortKey === column.sort) {
            history.sortAscending = !history.sortAscending
        } else {
            history.sortKey = column.sort
            // best first, newest first, highest first; names A to Z
            history.sortAscending = column.sort === "tas" || column.sort === "tab" || column.sort === "owner"
                                    || column.sort === "target"
        }
    }

    // ---- keys ----
    function move(by) {
        if (history.count === 0) return
        const from = selectedIndex < 0 ? (by > 0 ? -1 : history.count) : selectedIndex
        choose(Math.max(0, Math.min(history.count - 1, from + by)))
    }
    Keys.onPressed: event => {
        const page = Math.max(1, Math.floor(table.height / 24) - 1)
        if (event.key === Qt.Key_Down) move(1)
        else if (event.key === Qt.Key_Up) move(-1)
        else if (event.key === Qt.Key_PageDown) move(page)
        else if (event.key === Qt.Key_PageUp) move(-page)
        else if (event.key === Qt.Key_Home) move(-history.count)
        else if (event.key === Qt.Key_End) move(history.count)
        else if (event.key === Qt.Key_C && (event.modifiers & Qt.ControlModifier)) copyInputs(selectedIndex)
        else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (event.modifiers & Qt.ControlModifier))
            keep(selected)
        else if (event.key === Qt.Key_F && (event.modifiers & Qt.ControlModifier)) filterField.forceActiveFocus()
        else return
        event.accepted = true
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 6

        // ---- what is shown ----
        RowLayout {
            Layout.fillWidth: true
            spacing: 4
            visible: root.hasMap

            ScopeButton {
                objectName: "historyThisTas"
                text: qsTr("This TAS")
                checked: root.scope === "this"
                onClicked: root.scope = "this"
            }
            ScopeButton {
                objectName: "historyAllTases"
                text: qsTr("All TASes")
                checked: root.scope === "all"
                onClicked: root.scope = "all"
            }
            ScopeButton {
                objectName: "historyOtherTas"
                visible: root.otherTasName.length > 0
                checked: true
                text: root.otherTasName + "  ×"
                onClicked: root.scope = "this"
            }
            ScopeButton {
                objectName: "historySearchFilter"
                visible: root.history.sessionFilter.length > 0
                checked: true
                text: {
                    const search = root.history.sessionFilter.length > 0 && root.rowsRevision >= 0
                                   ? root.history.searchOf(root.history.sessionFilter) : ({})
                    return qsTr("Search %1").arg(search.searchNumber ?? "") + "  ×"
                }
                onClicked: root.history.sessionFilter = ""
            }
            TextField {
                id: filterField
                objectName: "historyFilter"
                Layout.fillWidth: true
                Layout.minimumWidth: 60
                implicitHeight: 26
                placeholderText: qsTr("Filter")
                rightPadding: countLabel.implicitWidth + 12
                placeholderTextColor: AppTheme.textMuted
                font.pixelSize: 11
                leftPadding: 8
                topPadding: 3
                bottomPadding: 3
                color: AppTheme.text
                selectByMouse: true
                text: root.history.textFilter
                onTextEdited: root.history.textFilter = text
                Keys.onEscapePressed: { text = ""; root.history.textFilter = ""; table.forceActiveFocus() }
                Keys.onDownPressed: table.forceActiveFocus()
                background: Rectangle {
                    radius: 5 * AppTheme.cornerScale
                    color: AppTheme.field
                    border.width: 1
                    border.color: filterField.activeFocus ? AppTheme.focus : AppTheme.fieldBorder
                }
                Label {
                    id: countLabel
                    objectName: "historyCount"
                    anchors.right: parent.right
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.rowsRevision >= 0
                          ? (root.history.count === root.history.tasCount
                             ? String(root.history.count)
                             : qsTr("%1 of %2").arg(root.history.count).arg(root.history.tasCount))
                          : ""
                    color: AppTheme.textMuted
                    font.pixelSize: 11
                    HoverHandler { id: countHover }
                }
            }
            ScopeButton {
                objectName: "historyGainsOnly"
                text: qsTr("Gains only")
                checkable: true
                checked: root.history.improvedOnly
                onToggled: root.history.improvedOnly = checked
            }
        }
        // ---- the table ----
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 80
            visible: root.hasMap

            // header
            Row {
                id: header
                objectName: "historyHeader"
                x: -table.contentX
                height: 24
                Repeater {
                    model: root.layoutColumns
                    Item {
                        required property var modelData
                        width: modelData.width
                        height: 24
                        Label {
                            anchors.fill: parent
                            leftPadding: 6
                            rightPadding: 6
                            verticalAlignment: Text.AlignVCenter
                            horizontalAlignment: parent.modelData.numeric ? Text.AlignRight : Text.AlignLeft
                            elide: Text.ElideRight
                            font.pixelSize: 11
                            font.weight: Font.Medium
                            color: headerArea.containsMouse ? AppTheme.text : AppTheme.textMuted
                            text: parent.modelData.label
                                  + (root.history.sortKey === parent.modelData.sort && parent.modelData.sort !== undefined
                                     ? (root.history.sortAscending ? " ↑" : " ↓") : "")
                        }
                        MouseArea {
                            id: headerArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: parent.modelData.sort !== undefined ? Qt.PointingHandCursor : Qt.ArrowCursor
                            onClicked: root.sortBy(parent.modelData)
                        }
                        ToolTip.visible: headerArea.containsMouse && (modelData.tip ?? "").length > 0
                        ToolTip.delay: 600
                        ToolTip.text: modelData.tip ?? ""
                    }
                }
            }
            Rectangle {
                anchors.top: header.bottom
                width: parent.width
                height: 1
                color: AppTheme.border
            }

            ListView {
                id: table
                objectName: "historyTable"
                anchors.top: header.bottom
                anchors.topMargin: 1
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                clip: true
                focus: true
                // the panel's keys choose rows (and show them)
                keyNavigationEnabled: false
                model: root.history
                boundsBehavior: Flickable.StopAtBounds
                contentWidth: root.rowWidth
                flickableDirection: Flickable.AutoFlickIfNeeded
                reuseItems: true
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: Rectangle {
                    id: line
                    required property int index
                    required property var model
                    readonly property var row: model
                    readonly property bool chosen: line.row.key === root.selectedKey
                    objectName: "historyRow_" + index
                    width: Math.max(table.width, root.rowWidth)
                    height: 24
                    color: chosen ? AppTheme.selection
                         : rowMouse.containsMouse ? Qt.rgba(1, 1, 1, 0.05)
                         : index % 2 === 1 ? Qt.rgba(1, 1, 1, 0.018) : "transparent"

                    Row {
                        Repeater {
                            model: root.layoutColumns
                            Item {
                                id: cell
                                required property var modelData
                                width: modelData.width
                                height: 24
                                // the mark: running, kept, the TAS's best
                                Rectangle {
                                    visible: cell.modelData.id === "mark"
                                    anchors.left: parent.left
                                    width: 3
                                    height: parent.height
                                    color: root.tabsColor(line.row.tasColor ?? 0)
                                    opacity: line.row.best === true ? 1 : 0.35
                                }
                                Item {
                                    visible: cell.modelData.id === "mark"
                                    anchors.fill: parent
                                    anchors.leftMargin: 3
                                    Rectangle {
                                        anchors.centerIn: parent
                                        visible: line.row.running === true
                                        width: 7; height: 7; radius: 3.5
                                        color: AppTheme.success
                                    }
                                    Label {
                                        anchors.centerIn: parent
                                        visible: line.row.running !== true && (line.row.kept ?? []).length > 0
                                        text: "✓"
                                        font.pixelSize: 12
                                        font.bold: true
                                        color: AppTheme.accent
                                    }
                                }
                                Label {
                                    visible: cell.modelData.id !== "mark"
                                    anchors.fill: parent
                                    leftPadding: 6
                                    rightPadding: 6
                                    verticalAlignment: Text.AlignVCenter
                                    horizontalAlignment: cell.modelData.numeric ? Text.AlignRight : Text.AlignLeft
                                    elide: Text.ElideRight
                                    font.family: cell.modelData.numeric ? "monospace" : Qt.application.font.family
                                    font.pixelSize: 11
                                    font.bold: cell.modelData.id === "result" && line.row.best === true
                                    color: root.cellColor(line.row, cell.modelData.id)
                                    text: root.cellText(line.row, cell.modelData.id) ?? ""
                                }
                            }
                        }
                    }
                    MouseArea {
                        id: rowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        onClicked: mouse => {
                            table.forceActiveFocus()
                            root.choose(line.index, mouse.button === Qt.LeftButton)
                            if (mouse.button === Qt.RightButton)
                                rowMenu.popupFor(line.index)
                        }
                        onContainsMouseChanged: {
                            if (containsMouse) {
                                root.hoveredLine = line
                                if (card.visible) card.show(line)
                                else hoverTimer.restart()
                            } else if (root.hoveredLine === line) {
                                root.hoveredLine = null
                                cardHide.restart()
                            }
                        }
                    }
                }

                // nothing shown: why, and where the rows that exist are
                ColumnLayout {
                    anchors.centerIn: parent
                    width: parent.width - 24
                    visible: root.history.count === 0
                    spacing: 8
                    // rows of other TASes of the map (someone else's too, in TAS together)
                    readonly property int elsewhere: root.history.totalCount - root.history.tasCount
                    readonly property bool pointsElsewhere: root.history.tasCount === 0 && root.scope !== "all"
                                                            && elsewhere > 0
                    Label {
                        objectName: "historyEmptyText"
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.WordWrap
                        color: AppTheme.textMuted
                        font.pixelSize: 12
                        text: root.history.tasCount > 0 ? qsTr("No row matches the filter.")
                            : !parent.pointsElsewhere ? qsTr("No search on this map yet.")
                            : root.history.othersCount > 0
                              ? (parent.elsewhere === 1 ? qsTr("No search on this TAS yet. The map has 1 row of another TAS (someone else's in the session): All TASes shows it.")
                                                        : qsTr("No search on this TAS yet. The map has %1 rows of other TASes (someone else's in the session among them): All TASes shows them.").arg(parent.elsewhere))
                              : (parent.elsewhere === 1 ? qsTr("No search on this TAS yet. The map has 1 row of another TAS: All TASes shows it.")
                                                        : qsTr("No search on this TAS yet. The map has %1 rows of other TASes: All TASes shows them.").arg(parent.elsewhere))
                    }
                    ThemedButton {
                        objectName: "historyShowAll"
                        Layout.alignment: Qt.AlignHCenter
                        visible: parent.pointsElsewhere
                        text: qsTr("Show all TASes")
                        onClicked: root.scope = "all"
                    }
                }
            }
        }

        // ---- older restarts not read ----
        RowLayout {
            Layout.fillWidth: true
            visible: root.hasMap && root.history.truncated
            Label {
                Layout.fillWidth: true
                text: qsTr("The newest 256 restarts of each search are shown.")
                color: AppTheme.textFaint
                font.pixelSize: 11
                elide: Text.ElideRight
            }
            ThemedButton {
                objectName: "historyAllRestarts"
                text: qsTr("Show all")
                flat: true
                implicitHeight: 24
                font.pixelSize: 11
                onClicked: root.history.allRestarts = true
            }
        }

        // ---- the row chosen ----
        ColumnLayout {
            objectName: "historyDetails"
            Layout.fillWidth: true
            visible: root.hasMap && root.selected !== null
            spacing: 2

            // the result and its gain
            RowLayout {
                objectName: "historyDetailsTitle"
                Layout.fillWidth: true
                spacing: 10
                Label {
                    objectName: "historyDetailsResult"
                    text: root.selected ? (root.selected.resultLabel.length > 0 ? root.selected.resultLabel + "  " : "")
                                          + HistoryFormat.result(root.selected, true) : ""
                    color: AppTheme.text
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    font.family: "monospace"
                }
                Rectangle {
                    objectName: "historyDetailsChange"
                    readonly property int way: root.selected ? HistoryFormat.direction(root.selected) : 0
                    readonly property string text: !root.selected ? ""
                                                   : root.selected.change === 0 ? qsTr("no gain")
                                                   : HistoryFormat.change(root.selected, true)
                    visible: text.length > 0 && text !== "—"
                    implicitWidth: changeText.implicitWidth + 14
                    implicitHeight: changeText.implicitHeight + 6
                    radius: height / 2
                    color: way > 0 ? AppTheme.successSoft : way < 0 ? AppTheme.errorSoft
                                                                         : AppTheme.surfaceRaised
                    Label {
                        id: changeText
                        anchors.centerIn: parent
                        text: parent.text
                        font.family: "monospace"
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                        color: parent.way > 0 ? AppTheme.success : parent.way < 0 ? AppTheme.error : AppTheme.textMuted
                    }
                }
                Item { Layout.fillWidth: true }
            }
            // its figures, as cards
            Flow {
                objectName: "historyDetailsFigures"
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 6
                Repeater {
                    model: root.selected ? HistoryFormat.figures(root.selected) : []
                    delegate: Rectangle {
                        required property var modelData
                        width: Math.max(78, figure.implicitWidth + 16)
                        height: 42
                        radius: 7
                        color: AppTheme.surfaceRaised
                        border.width: 1
                        border.color: AppTheme.border
                        ToolTip.visible: modelData.tip.length > 0 && figureHover.hovered
                        ToolTip.text: modelData.tip
                        HoverHandler { id: figureHover }
                        ColumnLayout {
                            id: figure
                            anchors.centerIn: parent
                            spacing: 1
                            Label {
                                Layout.alignment: Qt.AlignHCenter
                                text: modelData.label
                                color: AppTheme.textMuted
                                font.pixelSize: 10
                            }
                            Label {
                                Layout.alignment: Qt.AlignHCenter
                                text: modelData.value
                                color: AppTheme.text
                                font.family: "monospace"
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                }
            }
            // what it was
            GridLayout {
                objectName: "historyDetailsFacts"
                Layout.fillWidth: true
                Layout.topMargin: 4
                columns: 2
                columnSpacing: 10
                rowSpacing: 3
                Repeater {
                    model: root.selected ? HistoryFormat.facts(root.selected) : []
                    delegate: Label {
                        required property var modelData
                        required property int index
                        Layout.row: index
                        Layout.column: 0
                        Layout.alignment: Qt.AlignTop
                        text: modelData.label
                        color: AppTheme.textMuted
                        font.pixelSize: 11
                    }
                }
                Repeater {
                    model: root.selected ? HistoryFormat.facts(root.selected) : []
                    delegate: Label {
                        required property var modelData
                        required property int index
                        Layout.row: index
                        Layout.column: 1
                        Layout.fillWidth: true
                        text: modelData.value
                        color: AppTheme.text
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                    }
                }
            }
            // the TAS just made from a row, in a tab in the background
            RowLayout {
                id: madeTas
                objectName: "historyMadeTas"
                property string tasId: ""
                readonly property var tas: tasId.length > 0 && root.rowsRevision >= 0 ? root.tabs.findTas(tasId) : null
                function shown(id) {
                    tasId = id
                    madeTasTimer.restart()
                }
                Layout.fillWidth: true
                visible: tas !== null
                spacing: 6
                Timer {
                    id: madeTasTimer
                    interval: 12000
                    onTriggered: madeTas.tasId = ""
                }
                Label {
                    objectName: "historyMadeTasText"
                    Layout.fillWidth: true
                    text: madeTas.tas ? qsTr("New TAS %1 is in a new tab.").arg(madeTas.tas.name) : ""
                    color: AppTheme.accentHover
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }
                ThemedButton {
                    objectName: "historyShowMadeTas"
                    text: qsTr("Show it")
                    flat: true
                    implicitHeight: 22
                    font.pixelSize: 11
                    onClicked: {
                        const shownIn = root.tabs.tabsOfTas(madeTas.tasId)
                        if (shownIn.length > 0) root.tabs.currentIndex = shownIn[0].index
                        madeTas.tasId = ""
                    }
                }
            }
            // wraps when the panel is narrow
            Flow {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 6
                ThemedButton {
                    objectName: "historyKeepButton"
                    text: qsTr("Keep")
                    highlighted: true
                    implicitHeight: 26
                    enabled: root.canKeep(root.selected)
                    onClicked: root.keep(root.selected)
                }
                ThemedButton {
                    objectName: "historyNewTasButton"
                    text: qsTr("New TAS")
                    implicitHeight: 26
                    enabled: (root.selected !== null && root.selected.local && !root.selected.running)
                             || root.canBranch(root.selected)
                    onClicked: root.newTas(root.selected, true)
                }
                ThemedButton {
                    objectName: "historyCopyButton"
                    text: qsTr("Copy")
                    implicitHeight: 26
                    enabled: root.selected !== null && root.selected.local
                             && (!root.selected.running || root.runningBest.length > 0)
                    onClicked: root.copyInputs(root.selectedIndex)
                }
                ThemedButton {
                    objectName: "historyRunCodeButton"
                    text: qsTr("Share run")
                    icon.source: "qrc:/icons/link.svg"
                    implicitHeight: 26
                    enabled: root.selected !== null && root.selected.local
                             && (!root.selected.running || root.runningBest.length > 0)
                             && root.tabs.shareCodes !== null
                    onClicked: {
                        if (root.selected.running)
                            root.tabs.shareCodes.copyRunCodeOfBest(root.runningTab)
                        else
                            root.tabs.shareCodes.copyRunCodeOfHistory(root.selected.session, root.selected.restart)
                    }
                }
                ThemedButton {
                    objectName: "historyOnlySearchButton"
                    text: root.history.sessionFilter.length > 0 ? qsTr("Show every search") : qsTr("Only this search")
                    implicitHeight: 26
                    visible: root.selected !== null && (root.selected.session ?? "").length > 0
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Show only the restarts of the search this row belongs to")
                    onClicked: root.history.sessionFilter = root.history.sessionFilter.length > 0 ? "" : root.selected.session
                }
                ThemedButton {
                    objectName: "previewBaseInputsButton"
                    visible: root.viewer.previewingHistory
                    flat: true
                    implicitHeight: 26
                    text: qsTr("Show base")
                    onClicked: root.controller.previewBaseInputs()
                }
                ThemedButton {
                    id: setupButton
                    objectName: "historySetupButton"
                    visible: root.selected !== null && root.selected.local
                    implicitHeight: 26
                    text: qsTr("Setup it searched with") + " \u25be"
                    onClicked: detailsSetupMenu.popup(setupButton, 0, setupButton.height + 4)
                    SetupMenu {
                        id: detailsSetupMenu
                        rowIndex: root.selectedIndex
                    }
                }
                ThemedButton {
                    id: baseButton
                    objectName: "historyBaseButton"
                    visible: root.selected !== null && root.selected.local
                    implicitHeight: 26
                    text: qsTr("Base it searched from") + " \u25be"
                    onClicked: detailsBaseMenu.popup(baseButton, 0, baseButton.height + 4)
                    BaseMenu {
                        id: detailsBaseMenu
                        rowIndex: root.selectedIndex
                    }
                }
                ThemedButton {
                    objectName: "historyInputsToggle"
                    flat: !checked
                    checkable: true
                    checked: root.inputsShown
                    implicitHeight: 26
                    text: qsTr("Inputs")
                    enabled: root.selected !== null && root.selected.local
                             && (!root.selected.running || root.runningBest.length > 0)
                    onToggled: root.inputsShown = checked
                }
            }
            ScrollView {
                id: historyInputsView
                objectName: "historyInputsView"
                Layout.fillWidth: true
                Layout.preferredHeight: historyInputsEdge.boxHeight
                Layout.bottomMargin: -parent.spacing
                Layout.topMargin: 4
                visible: root.inputsShown && root.selected !== null && root.selected.local
                         && (!root.selected.running || root.runningBest.length > 0)
                clip: true
                TextArea {
                    objectName: "historyInputsText"
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.NoWrap
                    textFormat: TextEdit.PlainText
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: AppTheme.text
                    text: root.selected && root.selected.running ? root.runningBest
                          : root.selected && root.controller.selectedSessionDirectory === root.selected.session
                            && root.controller.selectedCycleRestart === root.selected.restart
                          ? root.controller.selectedInputsText : ""
                    background: Rectangle {
                        color: AppTheme.codeSurface
                        radius: 6
                        border.width: 1
                        border.color: AppTheme.border
                    }
                }
            }
            BoxEdge {
                id: historyInputsEdge
                objectName: "historyInputsEdge"
                name: "historyInputs"
                usualHeight: 150
                box: historyInputsView
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !root.hasMap
            text: qsTr("Open a map: the History of its searches shows here.")
            color: AppTheme.textMuted
            wrapMode: Text.WordWrap
            verticalAlignment: Text.AlignVCenter
            horizontalAlignment: Text.AlignHCenter
        }
    }

    // ---- the right button ----
    function tabsColor(index) { return AppTheme.runColor(index) }
    GlassMenu {
        id: rowMenu
        objectName: "historyRowMenu"
        property int index: -1
        property var row: ({})
        function popupFor(at) {
            index = at
            row = root.history.get(at)
            popup()
        }
        readonly property bool saved: row.local === true && row.running !== true
        // a running restart: its search's current best
        readonly property int runningTab: row.running === true ? root.history.runningTab(index) : -1
        ThemedMenuItem {
            text: qsTr("Show in the race view")
            enabled: rowMenu.saved
            onTriggered: root.choose(rowMenu.index)
        }
        ThemedMenuItem {
            objectName: "historyMenuKeep"
            text: root.tas ? qsTr("Keep in %1").arg(root.tas.name) : qsTr("Keep")
            shortcutText: "Ctrl+Enter"
            enabled: root.canKeep(rowMenu.row)
            onTriggered: root.keep(rowMenu.row)
        }
        ThemedMenuItem {
            objectName: "historyMenuNewTas"
            text: qsTr("New TAS from this row")
            enabled: rowMenu.saved || root.canBranch(rowMenu.row)
            onTriggered: root.newTas(rowMenu.row, true)
        }
        ThemedMenuItem {
            text: qsTr("New TAS from this row, in this tab")
            enabled: rowMenu.saved && !root.controller.running
            onTriggered: root.newTas(rowMenu.row, false)
        }
        ThemedMenuItem {
            text: qsTr("Copy inputs")
            shortcutText: "Ctrl+C"
            enabled: rowMenu.saved || rowMenu.runningTab >= 0
            onTriggered: root.copyInputs(rowMenu.index)
        }
        ThemedMenuItem {
            objectName: "historyMenuCopyRunCode"
            text: qsTr("Share run")
            enabled: (rowMenu.saved || rowMenu.runningTab >= 0) && root.tabs.shareCodes !== null
            onTriggered: {
                if (rowMenu.runningTab >= 0)
                    root.tabs.shareCodes.copyRunCodeOfBest(rowMenu.runningTab)
                else
                    root.tabs.shareCodes.copyRunCodeOfHistory(rowMenu.row.session, rowMenu.row.restart)
            }
        }
        ThemedMenuItem {
            text: qsTr("Copy exact attempt count")
            enabled: (rowMenu.row.attemptsExactText ?? "").length > 0
            onTriggered: root.copyText(String(rowMenu.row.record ? (rowMenu.row.record.attemptsExact ?? rowMenu.row.attempts) : rowMenu.row.attempts))
        }
        MenuSeparator {}
        SetupMenu {
            rowIndex: rowMenu.index
        }
        BaseMenu {
            rowIndex: rowMenu.index
        }
        MenuSeparator {}
        ThemedMenuItem {
            objectName: "historyMenuOnlySearch"
            text: root.history.sessionFilter.length > 0 ? qsTr("Show every search")
                                                         : qsTr("Show only search %1").arg(rowMenu.row.searchNumber ?? "")
            enabled: root.history.sessionFilter.length > 0 || (rowMenu.row.session ?? "").length > 0
            onTriggered: root.history.sessionFilter = root.history.sessionFilter.length > 0 ? "" : rowMenu.row.session
        }
        ThemedMenuItem {
            text: qsTr("Show only %1").arg(rowMenu.row.tasName ?? "")
            visible: rowMenu.row.tasId !== undefined && rowMenu.row.tasId !== root.history.tasFilter
            height: visible ? implicitHeight : 0
            onTriggered: root.showTas(rowMenu.row.tasId)
        }
        ThemedMenuItem {
            text: qsTr("Open %1 in a new tab").arg(rowMenu.row.tasName ?? "")
            visible: rowMenu.row.local === true && rowMenu.row.tasKnown === true && rowMenu.row.tasId !== root.tasId
            height: visible ? implicitHeight : 0
            onTriggered: root.tabs.openTas(rowMenu.row.tasId, true)
        }
        ThemedMenuItem {
            text: qsTr("Open its folder")
            enabled: rowMenu.saved
            onTriggered: {
                if (root.controller.selectHistoryRow(rowMenu.row.session, rowMenu.row.restart))
                    root.controller.openResultsFolder()
            }
        }
        ThemedMenuItem {
            text: qsTr("Show tab %1").arg(rowMenu.row.tabName ?? "")
            visible: rowMenu.row.tabOpen === true && root.tabs.current && rowMenu.row.tabId !== root.tabs.current.id
            height: visible ? implicitHeight : 0
            onTriggered: root.tabs.currentIndex = root.tabs.indexOf(rowMenu.row.tabId)
        }
    }

    // ---- the card ----
    property Item hoveredLine: null
    Timer {
        id: hoverTimer
        interval: 500
        onTriggered: if (root.hoveredLine) card.show(root.hoveredLine)
    }
    Timer {
        id: cardHide
        interval: 250
        onTriggered: if (!card.hovered && root.hoveredLine === null) card.hide()
    }
    HistoryPreviewCard {
        id: card
        viewer: root.viewer
        controller: root.controller
        history: root.history
        ownerShown: root.history.ownerShown
        onLeft: cardHide.restart()
    }
}
