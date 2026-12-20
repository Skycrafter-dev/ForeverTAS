import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0

// The gauges for the shown run's car (the Speedometer and Gear and revs
// panels): its speed in big figures, its gear and a revs bar up to the
// engine's top.
Column {
    id: root

    property var viewer
    property bool speedShown: false
    property bool revsShown: false
    spacing: 2

    Row {
        anchors.right: parent.right
        visible: root.speedShown
        spacing: 6

        Label {
            id: speedValue
            objectName: "speedometerValue"
            text: root.viewer.carSpeedKmh
            color: AppTheme.viewerOverlayText
            font.pixelSize: 56
            font.weight: Font.Bold
            font.features: { "tnum": 1 }
            style: Text.Outline
            styleColor: Qt.rgba(0, 0, 0, 0.55)
        }
        Label {
            anchors.baseline: speedValue.baseline
            text: qsTr("km/h")
            color: AppTheme.viewerOverlayMuted
            font.pixelSize: 15
            style: Text.Outline
            styleColor: Qt.rgba(0, 0, 0, 0.55)
        }
    }

    Row {
        anchors.right: parent.right
        visible: root.revsShown
        spacing: 8

        Label {
            objectName: "gearValue"
            anchors.verticalCenter: parent.verticalCenter
            text: root.viewer.carGear
            color: AppTheme.viewerOverlayText
            font.pixelSize: 30
            font.weight: Font.Bold
            style: Text.Outline
            styleColor: Qt.rgba(0, 0, 0, 0.55)
        }
        Column {
            anchors.verticalCenter: parent.verticalCenter
            spacing: 3

            Rectangle {
                objectName: "revsBar"
                width: 170
                height: 10
                radius: 5
                color: Qt.rgba(0, 0, 0, 0.45)
                border.color: Qt.rgba(1, 1, 1, 0.25)

                Rectangle {
                    width: parent.width * root.viewer.carRevsShare
                    height: parent.height
                    radius: parent.radius
                    color: AppTheme.accent
                }
            }
            Label {
                text: qsTr("%L1 rpm").arg(root.viewer.carRevs)
                color: AppTheme.viewerOverlayMuted
                font.pixelSize: 11
                font.features: { "tnum": 1 }
                style: Text.Outline
                styleColor: Qt.rgba(0, 0, 0, 0.55)
            }
        }
    }
}
