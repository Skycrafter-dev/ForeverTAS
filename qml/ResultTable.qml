import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0

// Search results, with the input-copy gutter outside the horizontal viewport.
Item {
    id: root

    property alias rows: table.rows
    property alias liveRow: table.liveRow
    property alias sortable: table.sortable
    property double selectedRestart: -1
    property alias sortColumn: table.sortColumn
    property alias sortAscending: table.sortAscending
    // Distinct per use (restart/attempt results, live best).
    property string tableId: "search-results"
    readonly property var columns: table.columns
    readonly property var body: table.body
    readonly property var widths: table.widths
    signal chosen(int row)
    signal copyRequested(int row)

    readonly property int headerHeight: 26
    readonly property int rowHeight: 28
    readonly property int gutterWidth: columns.length ? 34 : 0
    readonly property bool overflowing: columnWidth > bodyView.width + 0.5
    readonly property real columnWidth: displayColumns.reduce((sum, c) => sum + c.width, 0)
    implicitWidth: gutterWidth + columnWidth
    implicitHeight: columns.length
                    ? headerHeight + results.count * rowHeight + (overflowing ? horizontalBar.height + 2 : 0)
                    : 0
    LayoutMirroring.enabled: false

    readonly property var availableColumns: columns.slice(1).map((c, i) => ({
        id: c.id, label: c.label, tooltip: c.tooltip, key: c.key,
        sourceIndex: i + 1, width: widths[i + 1] ?? 40
    }))
    readonly property var displayColumns: layoutState.displayColumns
    TableColumnLayout {
        id: layoutState
        tableId: root.tableId
        availableColumns: root.availableColumns
    }

    property string draggedKey: ""
    property int dropSlot: -1
    property real dragX: 0
    function dragTo(x) {
        dragX = x
        dropSlot = slotAt(x - bodyView.x + bodyView.contentX)
    }
    function slotAt(offset) {
        let x = 0
        for (let i = 0; i < displayColumns.length; ++i) {
            const width = displayColumns[i].width
            if (offset < x + width / 2) return i
            x += width
        }
        return displayColumns.length
    }
    function cancelDrag() {
        draggedKey = ""
        dropSlot = -1
    }

    // A long table can be reordered without first hiding columns to make
    // them fit. Scroll at a viewport edge only while a header is grabbed.
    Timer {
        interval: 25
        repeat: true
        running: root.draggedKey.length > 0 && root.overflowing
        onTriggered: {
            const edge = Math.min(20, bodyView.width / 4)
            const right = bodyView.x + bodyView.width
            const delta = root.dragX < bodyView.x + edge ? -12 : root.dragX > right - edge ? 12 : 0
            if (delta) {
                bodyView.contentX = Math.max(0, Math.min(bodyView.contentWidth - bodyView.width,
                                                        bodyView.contentX + delta))
                root.dragTo(root.dragX)
            }
        }
    }

    FontMetrics { id: cellMetrics; font.family: "monospace" }
    FontMetrics { id: headerMetrics; font.weight: Font.Medium }
    ResultTableData {
        id: table
        liveRow: null
        cellFont: cellMetrics.font
        headerFont: headerMetrics.font
    }
    TextEdit { id: countClipboard; visible: false }

    Flickable {
        id: bodyView
        objectName: "resultTableViewport"
        x: root.gutterWidth
        width: Math.max(0, root.width - x)
        height: resultsColumn.implicitHeight
        contentWidth: root.columnWidth
        contentHeight: height
        clip: true
        pixelAligned: true
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.horizontal: ScrollBar {
            id: horizontalBar
            objectName: "resultTableHorizontalScrollBar"
            // Leave room under the rows so the bar never covers values or Copy.
            parent: root
            x: bodyView.x
            y: bodyView.height + 2
            width: bodyView.width
            policy: root.overflowing ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            active: root.overflowing
        }

        Column {
            id: resultsColumn
            width: root.columnWidth
            Item {
                id: header
                width: resultsColumn.width
                height: root.columns.length ? root.headerHeight : 0
                Row {
                    Repeater {
                        // Same delegates during frequent live value/width updates.
                        model: root.displayColumns.length
                        Item {
                            id: title
                            required property int index
                            readonly property var column: root.displayColumns[index]
                            objectName: "resultHeader_" + (column?.id ?? "")
                            width: column?.width ?? 0
                            height: root.headerHeight
                            Label {
                                // Let the label refresh even if only the sort direction changed.
                                readonly property string arrow: {
                                    const sort = [root.sortColumn, root.sortAscending]
                                    return title.column ? table.arrow(title.column.id) : ""
                                }
                                anchors.fill: parent
                                rightPadding: 9
                                horizontalAlignment: Text.AlignRight
                                verticalAlignment: Text.AlignVCenter
                                font.weight: Font.Medium
                                color: headerArea.containsMouse || root.draggedKey === title.column?.key
                                       ? AppTheme.text : AppTheme.textMuted
                                text: title.column ? title.column.label + arrow : ""
                            }
                            MouseArea {
                                id: headerArea
                                anchors.fill: parent
                                acceptedButtons: Qt.LeftButton | Qt.RightButton
                                hoverEnabled: true
                                preventStealing: true
                                cursorShape: root.draggedKey ? Qt.ClosedHandCursor
                                             : root.sortable ? Qt.PointingHandCursor : Qt.OpenHandCursor
                                property real pressX: 0
                                onPressed: mouse => {
                                    pressX = mapToItem(root, mouse.x, mouse.y).x
                                    root.cancelDrag()
                                }
                                onPositionChanged: mouse => {
                                    if (!(pressedButtons & Qt.LeftButton) || !title.column) return
                                    const px = mapToItem(root, mouse.x, mouse.y).x
                                    if (root.draggedKey || Math.abs(px - pressX) >= Qt.styleHints.startDragDistance) {
                                        root.draggedKey = title.column.key
                                        root.dragTo(px)
                                    }
                                }
                                onCanceled: root.cancelDrag()
                                onReleased: mouse => {
                                    if (mouse.button === Qt.RightButton) {
                                        columnsMenu.popup()
                                    } else if (root.draggedKey) {
                                        const key = root.draggedKey
                                        const slot = root.dropSlot
                                        root.cancelDrag()
                                        layoutState.moveColumn(key, slot)
                                    } else if (containsMouse && title.column) {
                                        table.sortBy(title.column.id)
                                    }
                                }
                            }
                            ToolTip.visible: headerArea.containsMouse && !root.draggedKey && (column?.tooltip ?? "").length > 0
                            ToolTip.text: column?.tooltip ?? ""
                            ToolTip.delay: 550
                        }
                    }
                }
                Rectangle {
                    visible: root.dropSlot >= 0
                    x: Math.max(0, root.displayColumns.slice(0, root.dropSlot).reduce((sum, c) => sum + c.width, 0) - 1)
                    width: 2
                    height: root.headerHeight
                    color: AppTheme.accent
                }
            }

            // ResultTableData retains the same rows as live values change.
            Repeater {
                id: results
                objectName: "resultLines"
                model: table
                Rectangle {
                    id: line
                    required property int source
                    required property var row
                    required property bool best
                    required property var cells
                    required property var tips
                    readonly property var entry: ({ source: source, row: row, best: best, cells: cells, tips: tips })
                    width: resultsColumn.width
                    height: root.rowHeight
                    color: line.source >= 0 && root.selectedRestart === Number(line.row.restart)
                           ? AppTheme.selection : AppTheme.surface
                    MouseArea {
                        anchors.fill: parent
                        onClicked: root.chosen(line.source)
                    }
                    Row {
                        Repeater {
                            model: root.displayColumns.length
                            Label {
                                id: cell
                                required property int index
                                readonly property var column: root.displayColumns[index]
                                width: column?.width ?? 0
                                height: root.rowHeight
                                rightPadding: 9
                                verticalAlignment: Text.AlignVCenter
                                horizontalAlignment: Text.AlignRight
                                font.family: "monospace"
                                font.bold: line.best && column?.id === "m0"
                                color: column?.id === "restart" && line.row.running ? AppTheme.accent : AppTheme.text
                                text: line.cells[column?.sourceIndex ?? -1] ?? ""
                                MouseArea {
                                    id: hover
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    acceptedButtons: cell.column?.id === "attempts" ? Qt.RightButton : Qt.NoButton
                                    onClicked: countMenu.popup()
                                }
                                GlassMenu {
                                    id: countMenu
                                    ThemedMenuItem {
                                        text: qsTr("Copy exact attempt count")
                                        onTriggered: {
                                            countClipboard.text = String(line.row.attemptsExact ?? line.row.attempts)
                                            countClipboard.selectAll()
                                            countClipboard.copy()
                                        }
                                    }
                                }
                                ToolTip.visible: hover.containsMouse && (line.tips[column?.sourceIndex ?? -1] ?? "").length > 0
                                ToolTip.text: line.tips[column?.sourceIndex ?? -1] ?? ""
                            }
                        }
                    }
                }
            }
        }
    }

    Column {
        visible: root.columns.length > 0
        width: root.gutterWidth
        Item {
            width: root.gutterWidth
            height: root.headerHeight
            ThemedIconButton {
                id: menuButton
                objectName: "resultColumnMenuButton"
                anchors.centerIn: parent
                implicitWidth: 26
                implicitHeight: 24
                display: AbstractButton.TextOnly
                text: "⋯"
                Accessible.name: qsTr("Result columns")
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Show or hide result columns")
                onClicked: columnsMenu.popup(menuButton, 0, height)
            }
        }
        Repeater {
            model: table
            Rectangle {
                required property int source
                required property var row
                required property bool best
                width: root.gutterWidth
                height: root.rowHeight
                color: source >= 0 && root.selectedRestart === Number(row.restart)
                       ? AppTheme.selection : AppTheme.surface
                Rectangle {
                    visible: parent.best
                    width: 3
                    height: parent.height
                    color: AppTheme.accent
                }
                ThemedIconButton {
                    id: copyButton
                    property bool copied: false
                    objectName: "resultCopyButton"
                    anchors.centerIn: parent
                    implicitWidth: 26
                    implicitHeight: 26
                    icon.source: copied ? "qrc:/icons/check.svg" : "qrc:/icons/copy.svg"
                    Accessible.name: qsTr("Copy inputs")
                    ToolTip.visible: hovered
                    ToolTip.text: copied ? qsTr("Copied") : Accessible.name
                    onClicked: {
                        root.copyRequested(parent.source)
                        copied = true
                        copiedTimer.restart()
                    }
                    Timer {
                        id: copiedTimer
                        interval: 1500
                        onTriggered: copyButton.copied = false
                    }
                }
            }
        }
    }

    TableColumnsMenu {
        id: columnsMenu
        columnLayout: layoutState
    }
}
