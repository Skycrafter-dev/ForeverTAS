import QtQuick
import QtQuick.Controls

// Over a panel of the tab's own settings while the Setups window is open:
// they wait until it closes, so one setup is edited at a time.
Rectangle {
    id: cover

    objectName: "setupsEditingCover"
    anchors.fill: parent
    z: 100
    color: Qt.rgba(AppTheme.panel.r, AppTheme.panel.g, AppTheme.panel.b, 0.82)

    // takes the clicks and the wheel, not the panel under it
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        onWheel: wheel => wheel.accepted = true
    }
    Label {
        anchors.centerIn: parent
        width: Math.min(parent.width - 40, 320)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        text: qsTr("A setup is being edited. This tab's settings wait until the Setups window closes.")
        color: AppTheme.textMuted
    }
}
