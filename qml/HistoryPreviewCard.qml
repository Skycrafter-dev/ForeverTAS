import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// A History row's card, shown while the pointer rests on the row (the same
// card as a tab's): its result and gain, whose it is (TAS, tab, owner), its
// run seen from above over the TAS's base as it is now, where it came from
// (search, restart, base revision), what searched, and whether it was kept.
Popup {
    id: card
    objectName: "historyPreviewCard"
    required property var viewer
    required property var controller
    required property var history
    property bool ownerShown: false
    property Item line: null
    property string key: ""
    property var row: ({})
    // this row's inputs (its own run, for the live picture)
    property string rowInputs: ""
    readonly property bool hovered: cardHover.hovered
    signal left()

    // outlines by key ("base#N": the TAS's base at revision N)
    property var outlines: ({})
    property int outlinesRevision: 0

    function show(item) {
        line = item
        key = item.row.key
        refresh()
        open()
    }
    function hide() {
        close()
        line = null
    }
    function refresh() {
        const index = history.indexOfKey(key)
        if (index < 0) {
            hide()
            return
        }
        row = history.get(index)
        rowInputs = row.local && !row.running ? history.inputsOf(index) : ""
        // the TAS's base as it is now, and this row's run
        const tasRevision = controller.tas ? controller.tas.baseRevision : -1
        if (outlines["base#" + tasRevision] === undefined && controller.baseInputScript.length > 0)
            viewer.outlineInputs("base#" + tasRevision, controller.baseInputScript, 160)
        if (row.local && !row.running && outlines[key] === undefined) {
            const inputs = history.inputsOf(index)
            if (inputs.length > 0)
                viewer.outlineInputs(key, inputs, 160)
        }
    }
    Connections {
        target: card.viewer
        function onInputsOutlined(key, points) {
            // none: asked again next time
            if (points.length > 0)
                card.outlines[key] = points
            card.outlinesRevision++
        }
        function onSceneChanged() { card.outlines = ({}); card.outlinesRevision++ }
    }
    Connections {
        target: card.history
        enabled: card.visible
        function onRowsChanged() { card.refresh() }
    }

    closePolicy: Popup.NoAutoClose
    padding: 12
    width: 290
    parent: line
    // beside the panel: on its left when there is room, else on its right
    x: {
        if (!line) return 0
        const left = line.mapToItem(null, 0, 0).x
        return left > width + 24 ? -width - 10 : line.width + 10
    }
    y: {
        if (!line) return 0
        const top = line.mapToItem(null, 0, 0).y
        const room = (card.Overlay.overlay ? card.Overlay.overlay.height : 900) - top - height - 8
        return Math.min(0, room) - 20
    }

    background: GlassPopupBackground {}

    HoverHandler {
        id: cardHover
        onHoveredChanged: if (!hovered) card.left()
    }

    contentItem: ColumnLayout {
        spacing: 5

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Label {
                objectName: "historyCardResult"
                text: HistoryFormat.result(card.row, true)
                font.bold: true
                font.pixelSize: 13
                color: AppTheme.text
                elide: Text.ElideRight
                Layout.fillWidth: true
            }
            Label {
                objectName: "historyCardGain"
                readonly property int way: HistoryFormat.direction(card.row)
                visible: text !== "—"
                // a row no better than its base says so
                text: card.row.change === 0 ? qsTr("no gain") : HistoryFormat.change(card.row, true)
                font.family: "monospace"
                font.pixelSize: 11
                color: way > 0 ? AppTheme.success : way < 0 ? AppTheme.error : AppTheme.textMuted
            }
        }
        Label {
            Layout.fillWidth: true
            text: {
                const parts = []
                if ((card.row.resultLabel ?? "").length > 0)
                    parts.push(card.row.resultLabel)
                if (card.ownerShown)
                    parts.push(card.row.local ? qsTr("Yours") : card.row.owner ?? "")
                parts.push(qsTr("TAS %1").arg(card.row.tasName ?? "") + (card.row.tasKnown === false ? qsTr(" (deleted)") : ""))
                if ((card.row.tabName ?? "").length > 0)
                    parts.push(qsTr("tab %1").arg(card.row.tabName) + (card.row.tabOpen === false && card.row.local ? qsTr(" (closed)") : ""))
                return parts.join(" · ")
            }
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }

        LiveRunPreview {
            id: livePreview
            objectName: "historyCardLive"
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            visible: available && card.row.local === true
            viewer: card.viewer
            inputs: card.rowInputs
            // 2 s before its search's passes start changing the run
            startMs: Math.max(0, (card.row.changesFromMs ?? -1) - 2000)
            running: card.visible && visible && card.viewer.loaded
            emptyText: card.row.running ? qsTr("Running") : !card.viewer.loaded ? qsTr("No map loaded")
                       : card.rowInputs.length === 0 ? qsTr("Its inputs are not kept") : ""
        }
        RunOutlineView {
            objectName: "historyCardRunView"
            Layout.fillWidth: true
            Layout.preferredHeight: 120
            marks: card.viewer.checkpointTriggers
            baseLabel: qsTr("base now")
            bestLabel: qsTr("this row")
            visible: !livePreview.available && card.row.local === true
            bestColor: AppTheme.runColor(card.row.tasColor ?? 0)
            base: card.outlinesRevision >= 0 && card.controller.tas
                  ? card.outlines["base#" + card.controller.tas.baseRevision] ?? [] : []
            best: card.outlinesRevision >= 0 ? card.outlines[card.key] ?? [] : []
            emptyText: card.row.running ? qsTr("Running") : !card.viewer.loaded ? qsTr("No map loaded") : qsTr("Working out its run...")
        }

        Label {
            Layout.fillWidth: true
            text: {
                const parts = [HistoryFormat.place(card.row)]
                if (card.row.baseRevision >= 0)
                    parts.push(card.row.tasRevision > card.row.baseRevision
                               ? qsTr("from base revision %1 (now %2)").arg(card.row.baseRevision).arg(card.row.tasRevision)
                               : qsTr("from base revision %1").arg(card.row.baseRevision))
                return parts.filter(p => p.length > 0).join(", ")
            }
            color: AppTheme.text
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: [card.row.target ?? "", card.row.settings ?? ""].filter(p => p.length > 0).join(" · ")
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            Layout.fillWidth: true
            visible: (card.row.passes ?? []).length > 0
            text: qsTr("Passes: %1").arg((card.row.passes ?? []).join(", "))
            color: AppTheme.textFaint
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            Layout.fillWidth: true
            text: {
                const parts = []
                if ((card.row.attemptsExactText ?? "").length > 0)
                    parts.push(qsTr("%1 attempts in %2").arg(card.row.attemptsExactText).arg(HistoryFormat.elapsed(card.row.elapsedMs)))
                else if ((card.row.attemptsText ?? "").length > 0)
                    parts.push(qsTr("%1 attempts").arg(card.row.attemptsText))
                parts.push(HistoryFormat.when(card.row.at))
                return parts.join(" · ")
            }
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            Layout.fillWidth: true
            readonly property var approximate: card.row.record ? card.row.record.approximate : undefined
            visible: approximate !== undefined && approximate !== null
            text: approximate ? qsTr("Approximate physics expected %1, the run strayed %2 mm")
                                .arg(ResultFormat.format(card.row.resultKind, approximate.score, ResultFormat.bounds(card.row.resultKind)[1]))
                                .arg(ResultFormat.isValue(approximate.driftMm) ? Number(approximate.driftMm).toFixed(2) : "—")
                              : ""
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            objectName: "historyCardKept"
            Layout.fillWidth: true
            visible: text.length > 0
            text: HistoryFormat.kept(card.row)
            color: AppTheme.accent
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            Layout.fillWidth: true
            visible: (card.row.source ?? "").length > 0
            text: card.row.source ?? ""
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
    }
}
