import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// Search results as a table (History, Current best): copy, the target's
// result columns, Approximate and Drift for approximate searches, Attempts,
// Elapsed, Restart. Its columns, lines and widths come from ResultTableData
// (C++); this lays them out.
ColumnLayout {
    id: root
    property alias rows: table.rows
    property alias liveRow: table.liveRow
    property alias sortable: table.sortable
    property double selectedRestart: -1
    // row: the index in rows, or -1 for the live row
    signal chosen(int row)
    signal copyRequested(int row)

    property alias sortColumn: table.sortColumn
    property alias sortAscending: table.sortAscending
    // The width the table may take (0: any)
    property alias fitWidth: table.fitWidth
    readonly property var columns: table.columns
    readonly property var body: table.body
    readonly property var widths: table.widths
    spacing: 0

    FontMetrics { id: cellMetrics; font.family: "monospace" }
    FontMetrics { id: headerMetrics; font.weight: Font.Medium }
    ResultTableData {
        id: table
        liveRow: null
        cellFont: cellMetrics.font
        headerFont: headerMetrics.font
    }
    TextEdit { id: countClipboard; visible: false }

    RowLayout {
        spacing: 0
        visible: root.columns.length > 0
        Repeater {
            model: root.columns
            Item {
                required property var modelData
                required property int index
                Layout.preferredWidth: root.widths[index] ?? 40
                Layout.preferredHeight: 26
                visible: Layout.preferredWidth > 0
                Label {
                    anchors.fill: parent
                    rightPadding: 9
                    horizontalAlignment: Text.AlignRight
                    verticalAlignment: Text.AlignVCenter
                    font.weight: Font.Medium
                    color: headerArea.containsMouse && root.sortable ? AppTheme.text : AppTheme.textMuted
                    text: parent.modelData.id === "copy" ? ""
                          : parent.modelData.label + table.arrow(parent.modelData.id)
                }
                MouseArea {
                    id: headerArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: root.sortable && parent.modelData.id !== "copy"
                                 ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: table.sortBy(parent.modelData.id)
                }
                ToolTip.visible: headerArea.containsMouse && (modelData.tooltip ?? "").length > 0
                ToolTip.text: modelData.tooltip ?? ""
            }
        }
    }

    // One delegate per line, kept while lines only change their values (the
    // live row updates many times a second): the copy buttons stay under the
    // pointer.
    Repeater {
        objectName: "resultLines"
        model: table
        Rectangle {
            id: line
            required property int index
            required property int source
            required property var row
            required property bool best
            required property var cells
            required property var tips
            readonly property var entry: ({ source: source, row: row, best: best,
                                            cells: cells, tips: tips })
            Layout.preferredWidth: cellRow.implicitWidth
            Layout.preferredHeight: 28
            color: line.entry.source >= 0 && root.selectedRestart === Number(line.entry.row.restart)
                   ? AppTheme.selection : AppTheme.surface
            Rectangle {
                visible: line.entry.best
                width: 3
                height: parent.height
                color: AppTheme.accent
            }
            MouseArea {
                anchors.fill: parent
                onClicked: root.chosen(line.entry.source)
            }
            Row {
                id: cellRow
                Repeater {
                    model: root.columns.length
                    Item {
                        id: cell
                        required property int index
                        readonly property var column: root.columns[index]
                        width: root.widths[index] ?? 40
                        height: 28
                        visible: width > 0
                        ThemedIconButton {
                            id: copyButton
                            // a check mark for a moment once copied
                            property bool copied: false
                            objectName: "resultCopyButton"
                            visible: cell.column.id === "copy"
                            anchors.centerIn: parent
                            implicitWidth: 26
                            implicitHeight: 26
                            icon.source: copied ? "qrc:/icons/check.svg" : "qrc:/icons/copy.svg"
                            ToolTip.visible: hovered
                            ToolTip.text: copied ? qsTr("Copied") : qsTr("Copy inputs")
                            onClicked: {
                                root.copyRequested(line.entry.source)
                                copied = true
                                copiedTimer.restart()
                            }
                            Timer {
                                id: copiedTimer
                                interval: 1500
                                onTriggered: copyButton.copied = false
                            }
                        }
                        Label {
                            visible: cell.column.id !== "copy"
                            anchors.fill: parent
                            rightPadding: 9
                            verticalAlignment: Text.AlignVCenter
                            horizontalAlignment: Text.AlignRight
                            font.family: "monospace"
                            font.bold: line.entry.best && cell.column.id === "m0"
                            color: cell.column.id === "restart" && line.entry.row.running
                                   ? AppTheme.accent : AppTheme.text
                            text: line.entry.cells[cell.index] ?? ""
                            MouseArea {
                                id: hover
                                anchors.fill: parent
                                hoverEnabled: true
                                acceptedButtons: cell.column.id === "attempts"
                                                 ? Qt.RightButton : Qt.NoButton
                                onClicked: countMenu.popup()
                            }
                            GlassMenu {
                                id: countMenu
                                ThemedMenuItem {
                                    text: qsTr("Copy exact attempt count")
                                    onTriggered: {
                                        countClipboard.text = String(
                                            line.entry.row.attemptsExact
                                            ?? line.entry.row.attempts)
                                        countClipboard.selectAll()
                                        countClipboard.copy()
                                    }
                                }
                            }
                            ToolTip.visible: hover.containsMouse
                                             && (line.entry.tips[cell.index] ?? "").length > 0
                            ToolTip.text: line.entry.tips[cell.index] ?? ""
                        }
                    }
                }
            }
        }
    }
}
