import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0

// A run as the game draws it, live and looping, the camera behind the car
// (a card's picture of a run; see ModuleRunPreview). Its note shows until
// the first frame.
ModuleRunPreview {
    id: preview
    implicitHeight: Math.round(width * 9 / 16)
    // The note for no inputs or no map, else how the picture is coming.
    property string emptyText: ""

    Rectangle {
        anchors.fill: parent
        visible: !preview.ready || preview.emptyText.length > 0
        color: Qt.rgba(0, 0, 0, 0.35)
        radius: 6
        Column {
            anchors.centerIn: parent
            width: Math.max(0, parent.width - 16)
            spacing: 2
            Label {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: preview.emptyText.length > 0 ? preview.emptyText
                      : preview.status.length > 0 ? preview.status : qsTr("Loading the In-game view…")
                color: AppTheme.textFaint
                font.pixelSize: 11
            }
            ThemedButton {
                visible: preview.canRetry && preview.emptyText.length === 0
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Retry")
                onClicked: preview.retry()
            }
        }
    }
}
