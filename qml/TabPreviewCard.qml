import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// A tab's preview card, shown while the pointer rests on the tab: its name,
// TAS and map, its run playing as the game draws it (its search's best, else
// its base inputs' run; seen from above without the In-game module), and its
// search: the live best, attempts and attempts per second.
Popup {
    id: card
    objectName: "tabPreviewCard"
    required property var tabs
    property int index: -1
    property Item anchorItem: null
    readonly property var session: index >= 0 ? tabs.tabAt(index) : null
    readonly property var controller: session ? session.controller : null
    readonly property var viewer: session ? session.viewer : null
    readonly property bool hovered: cardHover.hovered
    signal left()

    visible: session !== null && anchorItem !== null
    closePolicy: Popup.NoAutoClose
    padding: 12
    width: 280
    parent: anchorItem
    x: anchorItem ? Math.max(-anchorItem.mapToItem(null, 0, 0).x + 8, 0) : 0
    y: anchorItem ? anchorItem.height + 4 : 0

    background: GlassPopupBackground {}

    // the best as its first result column shows it
    readonly property string bestText: {
        const live = controller ? controller.liveRow : null
        const value = HistoryFormat.liveBest(live)
        return value.length > 0 ? live.columns[0].label + " " + value : ""
    }

    HoverHandler {
        id: cardHover
        onHoveredChanged: if (!hovered) card.left()
    }

    contentItem: ColumnLayout {
        spacing: 6

        Label {
            Layout.fillWidth: true
            text: card.session ? card.session.name : ""
            font.bold: true
            font.pixelSize: 13
            color: AppTheme.text
            elide: Text.ElideRight
        }
        Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: {
                const tas = card.session ? card.session.tas : null
                if (!tas || !tas.stored)
                    return qsTr("No map yet")
                return (tas.name !== card.session.name ? qsTr("TAS %1 · ").arg(tas.name) : "") + tas.mapName
            }
            color: AppTheme.textMuted
            font.pixelSize: 11
            elide: Text.ElideRight
        }

        // the run as the game draws it
        LiveRunPreview {
            id: livePreview
            objectName: "tabPreviewLive"
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            visible: available && card.viewer !== null && card.viewer.loaded
            viewer: card.viewer
            property int runsRevision: 0
            inputs: {
                livePreview.runsRevision
                const best = card.viewer && card.visible ? card.viewer.runInputScript("best") : ""
                return best.length > 0 ? best : card.controller ? card.controller.baseInputScript : ""
            }
            running: card.visible && visible
            emptyText: inputs.length === 0 ? qsTr("No inputs yet") : ""
            Connections {
                target: card.viewer
                enabled: card.visible
                function onRunsChanged() { livePreview.runsRevision++ }
            }
        }
        // the run seen from above (without the In-game module)
        RunOutlineView {
            id: runView
            objectName: "tabPreviewRunView"
            Layout.fillWidth: true
            Layout.preferredHeight: 120
            marks: card.viewer ? card.viewer.checkpointTriggers : []
            baseLabel: qsTr("base")
            bestLabel: qsTr("search's best")
            visible: !livePreview.available && card.viewer !== null && card.viewer.loaded
            function refresh() {
                const outline = card.viewer && card.visible ? card.viewer.runOutline(160) : ({})
                base = outline.base ?? []
                best = outline.best ?? []
            }
            Connections {
                target: card.viewer
                enabled: card.visible
                function onTrajectoriesChanged() { refreshLater.restart() }
                function onRunsChanged() { refreshLater.restart() }
                function onSceneChanged() { refreshLater.restart() }
            }
            Timer {
                id: refreshLater
                interval: 250
                onTriggered: runView.refresh()
            }
            Connections {
                target: card
                function onVisibleChanged() { if (card.visible) runView.refresh() }
                function onIndexChanged() { if (card.visible) runView.refresh() }
            }
        }
        Label {
            visible: card.viewer !== null && !card.viewer.loaded
            Layout.fillWidth: true
            text: card.viewer && card.viewer.loading ? qsTr("Loading the map...") : qsTr("No map loaded")
            color: AppTheme.textFaint
            font.pixelSize: 11
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Rectangle {
                width: 7
                height: 7
                radius: 3.5
                color: card.controller && card.controller.running ? AppTheme.success : Qt.rgba(1, 1, 1, 0.25)
            }
            Label {
                objectName: "tabPreviewState"
                Layout.fillWidth: true
                text: !card.controller ? ""
                      : card.controller.running ? (card.controller.stopping ? qsTr("Stopping") : qsTr("Searching"))
                      : card.controller.liveMetricsVisible ? qsTr("Stopped") : qsTr("Not searching")
                color: AppTheme.text
                font.pixelSize: 12
            }
        }
        Label {
            objectName: "tabPreviewBest"
            Layout.fillWidth: true
            visible: card.bestText.length > 0
            text: qsTr("Best: %1").arg(card.bestText)
            color: AppTheme.text
            font.pixelSize: 12
            elide: Text.ElideRight
        }
        Label {
            objectName: "tabPreviewAttempts"
            Layout.fillWidth: true
            visible: card.controller !== null && card.controller.liveMetricsVisible
            text: (card.controller ? HistoryFormat.attempts(card.controller.liveMetricsVisible, card.controller.iterationCountText, card.controller.running, card.controller.throughputText) : "")
            color: AppTheme.textMuted
            font.pixelSize: 11
        }
    }
}
