import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// A TAS's card in the TASes panel, shown while the pointer rests on it (the
// same card as a tab's): its name, where it came from, its base's run seen
// from above (over this tab's base), its revision, its tabs and its best.
Popup {
    id: card
    objectName: "tasPreviewCard"
    required property var panel
    property Item item: null
    readonly property var tas: item ? item.model.tas : null
    readonly property bool hovered: cardHover.hovered
    signal left()

    property var outlines: ({})
    property int outlinesRevision: 0
    readonly property var viewer: panel.viewer
    readonly property var controller: panel.controller
    readonly property string runKey: tas ? "tas#" + tas.id + "#" + tas.baseRevision : ""
    readonly property string baseKey: controller.tas ? "base#" + controller.tas.baseRevision : ""

    function show(target) {
        item = target
        if (tas && outlines[runKey] === undefined && tas.baseScript.length > 0)
            viewer.outlineInputs(runKey, tas.baseScript, 160)
        if (baseKey.length > 0 && outlines[baseKey] === undefined && controller.baseInputScript.length > 0
                && (!controller.tas || controller.tas !== tas))
            viewer.outlineInputs(baseKey, controller.baseInputScript, 160)
        open()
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

    closePolicy: Popup.NoAutoClose
    padding: 12
    width: 280
    parent: item
    x: {
        if (!item) return 0
        const left = item.mapToItem(null, 0, 0).x
        return left > width + 24 ? -width - 10 : item.width + 10
    }
    y: -10
    background: GlassPopupBackground {}

    HoverHandler {
        id: cardHover
        onHoveredChanged: if (!hovered) card.left()
    }

    contentItem: ColumnLayout {
        spacing: 5
        Label {
            Layout.fillWidth: true
            text: card.tas ? card.tas.name : ""
            font.bold: true
            font.pixelSize: 13
            color: AppTheme.text
            elide: Text.ElideRight
        }
        Label {
            Layout.fillWidth: true
            text: card.tas ? card.panel.originText(card.tas) : ""
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        LiveRunPreview {
            id: livePreview
            objectName: "tasCardLive"
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            visible: available
            viewer: card.viewer
            inputs: card.tas ? card.tas.baseScript : ""
            running: card.visible && visible && card.viewer.loaded
            emptyText: card.tas && card.tas.baseScript.length === 0 ? qsTr("No inputs yet")
                       : !card.viewer.loaded ? qsTr("No map loaded") : ""
        }
        RunOutlineView {
            objectName: "tasCardRunView"
            visible: !livePreview.available
            Layout.fillWidth: true
            Layout.preferredHeight: 120
            marks: card.viewer.checkpointTriggers
            baseLabel: qsTr("this tab's base")
            bestLabel: qsTr("this TAS's base")
            bestColor: AppTheme.runColor(card.item ? card.item.index : 0)
            base: card.outlinesRevision >= 0 && card.controller.tas !== card.tas ? card.outlines[card.baseKey] ?? [] : []
            best: card.outlinesRevision >= 0 ? card.outlines[card.runKey] ?? [] : []
            emptyText: card.tas && card.tas.baseScript.length === 0 ? qsTr("No inputs yet")
                       : !card.viewer.loaded ? qsTr("No map loaded") : qsTr("Working out its run...")
        }
        Label {
            Layout.fillWidth: true
            text: card.tas ? qsTr("Revision %1 · made %2").arg(card.tas.baseRevision)
                                                          .arg(card.panel.whenText(card.tas.createdUtc)) : ""
            color: AppTheme.text
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            Layout.fillWidth: true
            text: {
                if (!card.tas) return ""
                const shownIn = card.panel.tabsOf(card.tas.id)
                return shownIn.length === 0 ? qsTr("In no tab")
                     : (shownIn.length === 1 ? qsTr("Tab ") : qsTr("Tabs ")) + shownIn.map(t => t.name + (t.searching ? qsTr(" (searching)") : "")).join(", ")
            }
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            objectName: "tasCardBest"
            Layout.fillWidth: true
            readonly property var best: card.tas ? card.panel.bestOf(card.tas.id) : ({})
            visible: best.result !== undefined
            text: best.result !== undefined
                  ? qsTr("Best: %1 %2 (%3)").arg(best.resultLabel).arg(HistoryFormat.result(best, true))
                                            .arg(HistoryFormat.place(best))
                  : ""
            color: AppTheme.text
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            Layout.fillWidth: true
            readonly property int rows: card.tas && card.panel.revision >= 0 ? card.panel.history.rowsOfTas(card.tas.id) : 0
            text: rows === 1 ? qsTr("1 restart in History") : qsTr("%1 restarts in History").arg(rows)
            color: AppTheme.textMuted
            font.pixelSize: 11
        }
    }
}
