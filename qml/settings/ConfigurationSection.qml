import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

Rectangle {
    id: root

    property string title
    property string description
    default property alias sectionContent: contentColumn.data

    // compact: no frame, no title or explanation, little room
    readonly property bool dense: Density.compact
    Layout.fillWidth: true
    implicitHeight: sectionLayout.implicitHeight + (dense ? 8 : 28)
    radius: dense ? 0 : 10
    color: dense ? "transparent" : ThemeControls.AppTheme.panelAlternate
    border.width: dense ? 0 : 1
    border.color: ThemeControls.AppTheme.border

    ColumnLayout {
        id: sectionLayout
        anchors.fill: parent
        anchors.margins: root.dense ? 4 : 14
        spacing: root.dense ? 5 : 10

        Label {
            Layout.fillWidth: true
            visible: !root.dense && text.length > 0
            text: root.title
            color: ThemeControls.AppTheme.text
            font.pixelSize: 16
            font.weight: Font.DemiBold
        }

        Label {
            Layout.fillWidth: true
            visible: !root.dense && text.length > 0
            text: root.description
            color: ThemeControls.AppTheme.textMuted
            font.pixelSize: 12
            wrapMode: Text.WordWrap
        }

        ColumnLayout {
            id: contentColumn
            Layout.fillWidth: true
            spacing: root.dense ? 5 : 8
        }
    }
}
