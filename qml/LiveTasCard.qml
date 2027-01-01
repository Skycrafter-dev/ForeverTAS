import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Someone's TAS in TAS together, shown while the pointer rests on it in the
// TAS together panel (as a tab's card): its name and owner, its run seen from
// above (once simulated here for their car), its live best, its search, and
// what its settings code holds.
Popup {
    id: card
    objectName: "liveTasCard"
    required property var together
    property Item anchorItem: null
    property var row: null
    readonly property bool hovered: cardHover.hovered
    property var outline: []
    property var lines: []

    function show(item, values) {
        hideLater.stop()
        anchorItem = item
        row = values
        outline = together.runOutline(values.person, values.id, 160)
        lines = together.settingsLines(values.settingsCode)
        runView.requestPaint()
    }
    function leave(item) {
        if (anchorItem === item)
            hideLater.restart()
    }
    Timer {
        id: hideLater
        interval: 250
        onTriggered: if (!card.hovered) card.anchorItem = null
    }

    visible: anchorItem !== null && row !== null
    closePolicy: Popup.NoAutoClose
    padding: 12
    width: 290
    parent: anchorItem
    x: anchorItem ? -width - 8 : 0
    y: 0

    background: GlassPopupBackground {}

    HoverHandler {
        id: cardHover
        onHoveredChanged: if (!hovered) hideLater.restart()
    }

    contentItem: ColumnLayout {
        spacing: 6

        Label {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: card.row ? card.row.name : ""
            font.bold: true
            font.pixelSize: 13
            color: AppTheme.text
            elide: Text.ElideRight
        }
        Label {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: card.row ? qsTr("%1's TAS").arg(card.row.personName) : ""
            color: AppTheme.textMuted
            font.pixelSize: 11
            elide: Text.ElideRight
        }
        Canvas {
            id: runView
            Layout.fillWidth: true
            Layout.preferredHeight: 110
            visible: card.outline.length >= 4
            onPaint: {
                const context = getContext("2d")
                context.reset()
                context.fillStyle = Qt.rgba(0, 0, 0, 0.25)
                context.fillRect(0, 0, width, height)
                const points = card.outline
                if (points.length < 4)
                    return
                let minX = points[0], maxX = points[0], minZ = points[1], maxZ = points[1]
                for (let i = 0; i + 1 < points.length; i += 2) {
                    minX = Math.min(minX, points[i]); maxX = Math.max(maxX, points[i])
                    minZ = Math.min(minZ, points[i + 1]); maxZ = Math.max(maxZ, points[i + 1])
                }
                const span = Math.max(maxX - minX, maxZ - minZ, 1) * 1.12
                const scale = Math.min(width, height) / span
                const cx = (minX + maxX) / 2, cz = (minZ + maxZ) / 2
                context.strokeStyle = AppTheme.info
                context.lineWidth = 2
                context.lineJoin = "round"
                context.beginPath()
                for (let i = 0; i + 1 < points.length; i += 2) {
                    const x = width / 2 + (points[i] - cx) * scale
                    const y = height / 2 + (points[i + 1] - cz) * scale
                    if (i === 0) context.moveTo(x, y)
                    else context.lineTo(x, y)
                }
                context.stroke()
            }
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Rectangle {
                width: 7
                height: 7
                radius: 3.5
                color: card.row && card.row.searching ? AppTheme.success : Qt.rgba(1, 1, 1, 0.25)
            }
            Label {
                Layout.fillWidth: true
                text: card.row && card.row.searching ? qsTr("Searching") : qsTr("Not searching")
                color: AppTheme.text
                font.pixelSize: 12
            }
        }
        Label {
            Layout.fillWidth: true
            text: !card.row ? ""
                  : card.row.result.length > 0 ? qsTr("Best: %1").arg(card.row.result)
                  : card.row.hasRun ? qsTr("Its base run (no search result yet)") : qsTr("No run yet")
            color: AppTheme.text
            font.pixelSize: 12
            elide: Text.ElideRight
        }
        Label {
            Layout.fillWidth: true
            visible: card.row !== null && card.row.attempts > 0
            text: card.row ? qsTr("%1 attempts").arg(Number(card.row.attempts).toLocaleString(Qt.locale("en_US"), "f", 0)) : ""
            color: AppTheme.textMuted
            font.pixelSize: 11
        }
        Label {
            Layout.fillWidth: true
            visible: card.lines.length > 0
            text: card.lines.join("\n")
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
    }
}
