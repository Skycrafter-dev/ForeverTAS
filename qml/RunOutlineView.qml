import QtQuick

// Runs seen from above, for the preview cards (tabs, History rows, TASes):
// `base` in white under `best` in `bestColor`, each x, z, x, z... as
// RaceViewerController.runOutline gives them, framed on both, kept square.
// The map shows around them: its blocks' grid (32 m), the checkpoints and
// the finish (`viewer.checkpointTriggers`), and where the runs start. A
// ring marks where each run ends; the corner says which line is which.
Canvas {
    id: view
    property var base: []
    property var best: []
    property color bestColor: AppTheme.accent
    // what each line is, for the corner's key
    property string baseLabel: qsTr("base")
    property string bestLabel: qsTr("this run")
    // checkpoints and finish: [{center: vector3d, finish: bool}]
    property var marks: []
    // shown over the picture when there is nothing to draw
    property string emptyText: ""

    implicitHeight: 120
    onBaseChanged: requestPaint()
    onBestChanged: requestPaint()
    onBestColorChanged: requestPaint()
    onMarksChanged: requestPaint()
    onWidthChanged: requestPaint()
    onHeightChanged: requestPaint()

    readonly property bool hasBase: (base ?? []).length >= 4
    readonly property bool hasBest: (best ?? []).length >= 4
    readonly property bool drawn: hasBase || hasBest
    // the two runs are one (a row whose run is the base's)
    readonly property bool same: hasBase && hasBest && base.length === best.length
                                 && base.every((value, index) => Math.abs(value - best[index]) < 0.05)

    Text {
        anchors.centerIn: parent
        visible: !view.drawn && view.emptyText.length > 0
        text: view.emptyText
        color: AppTheme.textMuted
        font.pixelSize: 11
    }

    // which line is which
    Row {
        objectName: "runOutlineKey"
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: 5
        spacing: 8
        visible: view.drawn
        Repeater {
            model: view.same ? [{ color: view.bestColor, text: qsTr("%1 = %2").arg(view.bestLabel).arg(view.baseLabel) }]
                   : [view.hasBase ? { color: Qt.rgba(1, 1, 1, 0.8), text: view.baseLabel } : null,
                      view.hasBest ? { color: view.bestColor, text: view.bestLabel } : null].filter(entry => entry !== null)
            Row {
                required property var modelData
                spacing: 4
                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
                    width: 12
                    height: 3
                    radius: 1.5
                    color: parent.modelData.color
                }
                Text {
                    text: parent.modelData.text
                    color: AppTheme.text
                    font.pixelSize: 10
                    style: Text.Outline
                    styleColor: Qt.rgba(0, 0, 0, 0.6)
                }
            }
        }
    }

    onPaint: {
        const context = getContext("2d")
        context.reset()
        context.fillStyle = Qt.rgba(0, 0, 0, 0.32)
        context.fillRect(0, 0, width, height)
        const base = view.base ?? []
        const best = view.best ?? []
        const all = base.concat(best)
        if (all.length < 4)
            return
        // the runs' extent, a little more (three blocks at least), kept square
        let minX = all[0], maxX = all[0], minZ = all[1], maxZ = all[1]
        for (let i = 0; i + 1 < all.length; i += 2) {
            minX = Math.min(minX, all[i]); maxX = Math.max(maxX, all[i])
            minZ = Math.min(minZ, all[i + 1]); maxZ = Math.max(maxZ, all[i + 1])
        }
        const span = Math.max(maxX - minX, maxZ - minZ, 96) * 1.2
        const scale = Math.min(width, height) / span
        const cx = (minX + maxX) / 2, cz = (minZ + maxZ) / 2
        const px = x => width / 2 + (x - cx) * scale
        const pz = z => height / 2 + (z - cz) * scale

        // the map's blocks (32 m)
        context.strokeStyle = Qt.rgba(1, 1, 1, 0.07)
        context.lineWidth = 1
        context.beginPath()
        const left = cx - width / 2 / scale, right = cx + width / 2 / scale
        const top = cz - height / 2 / scale, bottom = cz + height / 2 / scale
        for (let x = Math.ceil(left / 32) * 32; x <= right; x += 32) {
            context.moveTo(Math.round(px(x)) + 0.5, 0)
            context.lineTo(Math.round(px(x)) + 0.5, height)
        }
        for (let z = Math.ceil(top / 32) * 32; z <= bottom; z += 32) {
            context.moveTo(0, Math.round(pz(z)) + 0.5)
            context.lineTo(width, Math.round(pz(z)) + 0.5)
        }
        context.stroke()

        // checkpoints (yellow) and the finish (red) in sight
        for (const mark of view.marks ?? []) {
            if (!mark || !mark.center)
                continue
            const mx = px(mark.center.x), mz = pz(mark.center.z)
            if (mx < -6 || mx > width + 6 || mz < -6 || mz > height + 6)
                continue
            context.fillStyle = mark.finish ? "#f07b78" : "#e9c46a"
            context.fillRect(mx - 3.5, mz - 3.5, 7, 7)
        }

        const draw = (points, color, lineWidth) => {
            if (points.length < 4)
                return
            context.strokeStyle = color
            context.lineWidth = lineWidth
            context.lineJoin = "round"
            context.lineCap = "round"
            context.beginPath()
            for (let i = 0; i + 1 < points.length; i += 2) {
                if (i === 0) context.moveTo(px(points[i]), pz(points[i + 1]))
                else context.lineTo(px(points[i]), pz(points[i + 1]))
            }
            context.stroke()
            // where the run ends: a ring
            const n = points.length
            context.beginPath()
            context.arc(px(points[n - 2]), pz(points[n - 1]), lineWidth + 2, 0, 2 * Math.PI)
            context.stroke()
        }
        // the base wide and pale under the run: both show where they overlap
        draw(base, Qt.rgba(1, 1, 1, 0.5), 4)
        draw(best, view.bestColor, 1.8)

        // where the runs start
        const start = base.length >= 2 ? base : best
        context.fillStyle = "#ffffff"
        context.beginPath()
        context.arc(px(start[0]), pz(start[1]), 2.5, 0, 2 * Math.PI)
        context.fill()
    }
}
