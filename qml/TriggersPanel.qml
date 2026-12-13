import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The map's boxes, shapes and car poses (its triggers): every tab on the map
// has them, the targets use them and the conditions name them.
Rectangle {
    id: root

    required property var controller
    property var viewer: null
    property var viewport: null
    // where a new one goes: the car, when a map is shown
    readonly property vector3d newPlace: viewer && viewer.loaded ? viewer.carPosition : Qt.vector3d(0, 0, 0)

    color: AppTheme.panel

    component Note: Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        font.pixelSize: 12
        color: AppTheme.textMuted
    }

    ScrollView {
        id: scroll
        objectName: "triggersScroll"
        anchors.fill: parent
        clip: true
        contentWidth: availableWidth
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

        ColumnLayout {
            width: scroll.availableWidth
            spacing: 10

            Item { Layout.preferredHeight: 4 }

            RowLayout {
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                spacing: 6

                ThemedButton {
                    objectName: "addBoxTriggerButton"
                    text: qsTr("Add box")
                    enabled: !root.controller.running
                    onClicked: root.controller.addTrigger("box", root.newPlace)
                }
                ThemedButton {
                    objectName: "addShapeTriggerButton"
                    text: qsTr("Add shape")
                    enabled: !root.controller.running
                    onClicked: root.controller.addTrigger("shape", root.newPlace)
                }
                ThemedButton {
                    objectName: "addPoseTriggerButton"
                    text: qsTr("Add car pose")
                    enabled: !root.controller.running
                    onClicked: root.controller.addTrigger("pose", root.newPlace)
                }
            }

            Repeater {
                objectName: "triggerRows"
                model: root.controller.triggers

                delegate: Rectangle {
                    id: row
                    required property var modelData

                    objectName: "triggerRow_" + modelData.condition
                    Layout.fillWidth: true
                    Layout.leftMargin: 10
                    Layout.rightMargin: 10
                    implicitHeight: rowContent.implicitHeight + 14
                    radius: 6 * AppTheme.cornerScale
                    color: modelData.edited ? AppTheme.selection : "transparent"
                    border.width: modelData.chosen ? 1 : 0
                    border.color: AppTheme.borderStrong

                    // a click on the row: edit this one
                    MouseArea {
                        anchors.fill: parent
                        onClicked: root.controller.editTrigger(row.modelData.kind, row.modelData.index)
                    }

                    ColumnLayout {
                        id: rowContent
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        spacing: 4

                        RowLayout {
                            spacing: 6

                            TextField {
                                objectName: "triggerNameField"
                                Layout.fillWidth: true
                                text: row.modelData.name
                                enabled: !root.controller.running
                                selectByMouse: true
                                maximumLength: 80
                                onEditingFinished: root.controller.renameTrigger(
                                                       row.modelData.kind, row.modelData.index, text)
                            }
                            ThemedButton {
                                objectName: "useTriggerButton"
                                text: qsTr("Use")
                                enabled: !root.controller.running
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Pick it for the target and move the camera to it")
                                onClicked: root.controller.chooseTrigger(row.modelData.kind, row.modelData.index)
                            }
                        }
                        Note {
                            text: row.modelData.summary
                        }
                    }
                }
            }

            // the one edited: its place, size, polygon or angles
            TriggerShapeEditor {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Layout.topMargin: 6
                visible: root.controller.editedTriggerKind !== "pose"
                kind: root.controller.editedTriggerKind
                controller: root.controller
                viewer: root.viewer
                viewport: root.viewport
            }
            TriggerPoseEditor {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Layout.topMargin: 6
                visible: root.controller.editedTriggerKind === "pose"
                controller: root.controller
                viewer: root.viewer
                viewport: root.viewport
            }

            Item { Layout.preferredHeight: 12 }
        }
    }
}
