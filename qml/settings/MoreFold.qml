import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import ".." as ThemeControls

// What a form needs less often, folded away: its closed line names what was
// changed from the defaults ("More · Seed"), so nothing changed hides.
ColumnLayout {
    id: root

    // The changed settings' names, "" when none.
    property string summary: ""
    property string title: qsTr("More")
    readonly property alias voiceHeading: heading
    property bool open: false
    property string foldObjectName: "moreFold"
    default property alias content: inner.data

    Layout.fillWidth: true
    spacing: 8

    Rectangle {
        id: heading
        objectName: root.foldObjectName
        Layout.fillWidth: true
        implicitHeight: 28
        radius: 7
        color: foldArea.containsMouse ? ThemeControls.AppTheme.controlHover : "transparent"
        Accessible.role: Accessible.Button
        Accessible.name: root.title

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 4
            anchors.rightMargin: 6
            spacing: 6

            IconImage {
                Layout.preferredWidth: 14
                Layout.preferredHeight: 14
                source: "qrc:/icons/" + (root.open ? "chevron-down" : "chevron-right") + ".svg"
                sourceSize: Qt.size(14, 14)
                color: ThemeControls.AppTheme.textMuted
            }
            Label {
                text: root.title
                color: ThemeControls.AppTheme.textMuted
            }
            Label {
                Layout.fillWidth: true
                text: root.summary.length > 0 ? "· " + root.summary : ""
                color: ThemeControls.AppTheme.textFaint
                elide: Text.ElideRight
            }
        }
        MouseArea {
            id: foldArea
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: root.open = !root.open
        }
    }

    ColumnLayout {
        id: inner
        Layout.fillWidth: true
        Layout.leftMargin: 10
        visible: root.open
        spacing: 8
    }
}
