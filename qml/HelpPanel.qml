import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// What the control under the pointer (or being edited) does, in plain words
// (Help, C++). Pointing at this panel keeps what it shows.
Item {
    id: root
    // pointing here keeps the explanation (HelpCatalog)
    property bool helpHold: true

    HoverHandler {
        onHoveredChanged: Help.held = hovered
    }

    ScrollView {
        anchors.fill: parent
        anchors.margins: 10
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: parent.width
            spacing: 8

            Label {
                Layout.fillWidth: true
                visible: Help.topic.length === 0
                text: qsTr("Point at any setting or button to see what it does.")
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            Label {
                objectName: "helpTitle"
                Layout.fillWidth: true
                visible: Help.topic.length > 0
                text: Help.title
                font.weight: Font.Medium
                font.pixelSize: 15
                wrapMode: Text.WordWrap
            }
            Label {
                objectName: "helpText"
                Layout.fillWidth: true
                visible: Help.topic.length > 0
                text: Help.text
                textFormat: Text.MarkdownText
                wrapMode: Text.WordWrap
                color: AppTheme.text
                lineHeight: 1.15
            }
            Label {
                objectName: "helpManualKey"
                Layout.fillWidth: true
                visible: Help.manual.length > 0
                text: qsTr("Ctrl+M: more on this in the manual")
                color: AppTheme.textMuted
                font.pixelSize: 12
                wrapMode: Text.WordWrap
            }
        }
    }
}
