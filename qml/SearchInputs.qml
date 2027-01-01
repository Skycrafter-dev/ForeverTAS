import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// Results panel: the search's current best (its result as a History row,
// how it got there, its inputs), Keep and Copy all. Earlier restarts are in
// the History panel (HistoryPanel.qml).
ColumnLayout {
    id: root
    objectName: "searchInputs"
    required property var controller
    // Copy run code: the best with its map (ShareCodes)
    property var shareCodes: null
    // The real Keep control, for a voice review to present at.
    readonly property Item voiceKeepControl: keepButton
    readonly property Item voiceCopyControl: copyButton
    readonly property Item voiceRunCodeControl: runCodeButton
    property int tabIndex: -1
    readonly property var liveRow: controller.liveRow ?? ({})
    readonly property string script: controller.bestInputsText
    spacing: 6

    // the title above the buttons when both don't fit on one row
    Label {
        objectName: "currentBestTitleAbove"
        visible: bestButtons.narrow
        Layout.fillWidth: true
        text: currentBestTitle.text
        font: currentBestTitle.font
        color: AppTheme.text
    }
    RowLayout {
        id: bestButtons
        Layout.fillWidth: true
        readonly property bool narrow: width < currentBestTitle.implicitWidth + keepButton.implicitWidth
                                       + (runCodeButton.visible ? runCodeButton.implicitWidth + spacing : 0)
                                       + copyButton.implicitWidth + 2 * spacing + 8
        Label {
            id: currentBestTitle
            objectName: "currentBestTitle"
            visible: !bestButtons.narrow
            Layout.fillWidth: true
            text: qsTr("Current best")
            font.weight: Font.Medium
            color: AppTheme.text
        }
        Item {
            visible: bestButtons.narrow
            Layout.fillWidth: true
        }
        ThemedButton {
            id: keepButton
            objectName: "keepInputsButton"
            text: qsTr("Keep")
            enabled: root.script.length > 0 && root.script !== root.controller.baseInputScript
            onClicked: root.controller.keepInputs(root.script, { search: "best" })
        }
        ThemedButton {
            id: runCodeButton
            objectName: "copyRunCodeButton"
            visible: root.shareCodes !== null
            text: qsTr("Share run")
            icon.source: "qrc:/icons/link.svg"
            enabled: root.script.length > 0
            onClicked: root.shareCodes.copyRunCodeOfBest(root.tabIndex)
        }
        ThemedButton {
            id: copyButton
            objectName: "copyBestInputsButton"
            text: qsTr("Copy all")
            enabled: root.script.length > 0
            onClicked: {
                bestInputsArea.selectAll()
                bestInputsArea.copy()
                bestInputsArea.select(0, 0)
            }
        }
    }
    // Current best: the search's best as one row of the History table, and
    // how it got there
    ColumnLayout {
        objectName: "currentBestRow"
        Layout.fillWidth: true
        visible: root.liveRow.columns !== undefined
        spacing: 4
        ResultTable {
            id: currentBest
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            tableId: "current-best"
            sortable: false
            liveRow: root.liveRow.columns !== undefined ? root.liveRow : null
            onCopyRequested: {
                bestInputsArea.selectAll()
                bestInputsArea.copy()
                bestInputsArea.select(0, 0)
            }
        }
        Label {
            Layout.fillWidth: true
            readonly property var live: root.liveRow
            readonly property int count: Number(live.improvements ?? 0)
            text: count === 0 ? qsTr("No improvement yet")
                : (count === 1 ? qsTr("1 improvement") : qsTr("%1 improvements").arg(count))
                  + (live.lastImprovementMs !== undefined
                     ? qsTr(", the last after %1").arg(
                           ResultFormat.format("elapsed", live.lastImprovementMs, 1))
                     : "")
            color: AppTheme.textMuted
            font.pixelSize: 11
        }
    }

    Label {
        objectName: "inputsEmptyHint"
        Layout.fillWidth: true
        visible: root.script.length === 0
        text: qsTr("No best inputs yet. Start a search to find some. Earlier results are in History.")
        color: AppTheme.textMuted
        wrapMode: Text.WordWrap
    }

    ScrollView {
        id: bestInputsScroll
        objectName: "bestInputsScrollView"
        visible: root.script.length > 0
        Layout.fillWidth: true
        Layout.preferredHeight: bestInputsEdge.boxHeight
        Layout.bottomMargin: -parent.spacing
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AsNeeded
        ScrollBar.vertical.policy: ScrollBar.AsNeeded
        ThemedTextArea {
            id: bestInputsArea
            objectName: "bestInputsTextArea"
            width: Math.max(bestInputsScroll.availableWidth,
                            contentWidth + leftPadding + rightPadding)
            text: root.script
            readOnly: true
            selectByMouse: true
            wrapMode: TextEdit.NoWrap
            textFormat: TextEdit.PlainText
            font.family: "monospace"
            font.pixelSize: 12
            color: AppTheme.text
            background: Rectangle {
                color: AppTheme.surface
                border.width: 1
                border.color: bestInputsArea.activeFocus ? AppTheme.focus : AppTheme.border
                radius: 6
            }
        }
    }
    BoxEdge {
        id: bestInputsEdge
        objectName: "bestInputsEdge"
        name: "bestInputs"
        usualHeight: 260
        box: bestInputsScroll
    }
}
