import QtQuick
import QtQuick.Controls

// The answer belongs in the scene, separate from the always-available mic
// and from the explicitly opened typed command palette.
Rectangle {
    id: notice
    objectName: "localVoiceNotice"
    required property var bar
    required property rect sceneArea
    readonly property bool review: bar.pendingReview
    readonly property bool explanatory: !review && ["app.help", "app.explain"].includes(bar.outcome.command)
    readonly property bool error: ["invalid", "blocked", "busy", "stale", "changed"].includes(bar.outcome.status)
    readonly property color stateColor: review ? AppTheme.warning : error ? AppTheme.error : AppTheme.success
    readonly property real chromeWidth: 39 + (apply.visible ? apply.width + 8 : 0) +
                (cancel.visible ? cancel.width + 8 : 0) + (undo.visible ? undo.width + 8 : 0)
    // Keep the receipt over the race. A narrow or hidden race view must
    // never crop the review controls; center over the window in that case.
    readonly property bool inScene: sceneArea.width >= Math.max(212, chromeWidth + 100)
    readonly property real availableWidth: Math.max(0, (inScene ? sceneArea.width : parent.width) - 24)
    readonly property real middle: inScene ? sceneArea.x + sceneArea.width / 2 : parent.width / 2
    width: Math.min(availableWidth, Math.min(Math.ceil(measuredReply.advanceWidth) + 6, 390) + chromeWidth)
    height: label.maximumLineCount > 1 ? 48 : 34
    x: Math.round(Math.max(12, Math.min(parent.width - width - 12, middle - width / 2)))
    y: Math.round(Math.max(52, parent.height - height - Math.min(108, parent.height * 0.18)))
    visible: bar.showReply
    z: 263
    radius: 10 * AppTheme.cornerScale
    color: AppTheme.solidPanels ? AppTheme.glassTint : AppTheme.overlayStrong
    border.color: AppTheme.overlayBorder
    Accessible.role: Accessible.StaticText
    Accessible.name: label.text
    Accessible.description: String(bar.outcome.message || "")

    TextMetrics {
        id: measuredReply
        text: label.text
        font: label.font
    }

    Row {
        id: contents
        x: 13
        height: parent.height
        spacing: 8

        Rectangle {
            anchors.verticalCenter: parent.verticalCenter
            width: 5; height: 5; radius: 2.5
            color: notice.stateColor
        }
        Label {
            id: label
            objectName: "localVoiceReceipt"
            width: Math.max(0, notice.width - notice.chromeWidth)
            height: parent.height
            verticalAlignment: Text.AlignVCenter
            color: AppTheme.text
            text: notice.bar.reply
            textFormat: Text.PlainText
            wrapMode: maximumLineCount > 1 ? Text.Wrap : Text.NoWrap
            maximumLineCount: notice.explanatory || (notice.review && measuredReply.advanceWidth > width) ? 2 : 1
            elide: Text.ElideRight
            font.pixelSize: 13
            font.weight: Font.Medium
            HoverHandler { id: replyHover }
            ToolTip.visible: replyHover.hovered && label.truncated
            ToolTip.text: label.text
            ToolTip.delay: 450
        }
        ThemedButton {
            id: apply
            objectName: "localVoiceApprove"
            highlighted: true
            visible: notice.review && notice.bar.available
            anchors.verticalCenter: parent.verticalCenter
            height: 24
            width: visible ? Math.max(45, implicitWidth) : 0
            leftPadding: 8; rightPadding: 8; topPadding: 0; bottomPadding: 0
            text: notice.bar.outcome.command === "search.start" ? qsTr("Start")
                  : notice.bar.outcome.command === "search.stop" ? qsTr("Stop") : qsTr("Apply")
            Accessible.name: text
            Accessible.description: String(notice.bar.outcome.message || "")
            font.pixelSize: 12
            onClicked: notice.bar.confirmReview()
        }
        ThemedButton {
            id: cancel
            objectName: "localVoiceReviewCancel"
            flat: true
            visible: apply.visible
            anchors.verticalCenter: parent.verticalCenter
            width: visible ? 23 : 0
            height: 23
            leftPadding: 2; rightPadding: 2; topPadding: 0; bottomPadding: 0
            text: "×"
            Accessible.name: qsTr("Cancel voice review")
            onClicked: notice.bar.cancel()
        }
        ThemedButton {
            id: undo
            objectName: "localVoiceUndo"
            flat: true
            visible: notice.bar.showUndo && notice.bar.available
            anchors.verticalCenter: parent.verticalCenter
            width: visible ? 43 : 0
            height: 24
            leftPadding: 2; rightPadding: 2; topPadding: 0; bottomPadding: 0
            text: qsTr("Undo")
            font.pixelSize: 12
            Accessible.name: qsTr("Undo this pass edit")
            onClicked: notice.bar.undo()
        }
    }
}
