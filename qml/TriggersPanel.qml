import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts

// The map's boxes, shapes and car poses (its triggers): every tab on the map
// has them, the targets use them and the conditions name them. One line each:
// its kind by its glyph (lit when the target uses it), the target button;
// the one clicked opens its editor under it.
Rectangle {
    id: root

    required property var controller
    property var viewer: null
    property var viewport: null
    // where a new one goes: the car, when a map is shown
    readonly property vector3d newPlace: viewer && viewer.loaded ? viewer.carPosition : Qt.vector3d(0, 0, 0)

    color: AppTheme.panel

    readonly property var rows: controller.triggers
    // the row edited, from the models at once (the list itself is refreshed
    // at most every 150 ms): boxes, then shapes, then poses
    readonly property int editedRow: {
        const kind = controller.editedTriggerKind
        if (kind === "box")
            return controller.cuboidTargets.editedIndex
        if (kind === "shape")
            return controller.cuboidTargets.count + controller.customVolumeTargets.editedIndex
        if (kind === "pose")
            return controller.cuboidTargets.count + controller.customVolumeTargets.count
                   + controller.poseTargets.editedIndex
        return -1
    }

    // one trigger: its glyph (lit when the target uses it), its name, the
    // target button; a click edits it
    component TriggerRow: Rectangle {
        id: row
        required property var modelData
        readonly property bool pose: modelData.kind === "pose"
        readonly property bool edited: modelData.kind === root.controller.editedTriggerKind
                                       && modelData.index === (pose ? root.controller.poseTargets.editedIndex
                                                               : modelData.kind === "shape"
                                                                 ? root.controller.customVolumeTargets.editedIndex
                                                                 : root.controller.cuboidTargets.editedIndex)
        objectName: "triggerRow_" + modelData.condition
        Layout.fillWidth: true
        Layout.leftMargin: 8
        Layout.rightMargin: 8
        implicitHeight: 34
        radius: 7 * AppTheme.cornerScale
        color: row.edited ? AppTheme.selection
               : rowHover.hovered ? AppTheme.controlHover : "transparent"

        HoverHandler { id: rowHover }
        ToolTip.visible: rowHover.hovered
        ToolTip.delay: 900
        ToolTip.text: (row.modelData.chosen ? qsTr("The target uses it. ") : "")
                      + qsTr("In conditions: %1").arg(row.modelData.condition)

        // a click on the line: edit this one
        MouseArea {
            anchors.fill: parent
            onClicked: root.controller.editTrigger(row.modelData.kind, row.modelData.index)
        }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 4
            spacing: 8

            IconImage {
                source: "qrc:/icons/" + (row.pose ? "axis-3d" : row.modelData.kind === "shape" ? "pentagon"
                                                                                                 : "box") + ".svg"
                sourceSize: Qt.size(16, 16)
                color: row.modelData.chosen ? AppTheme.accent : AppTheme.textFaint
            }
            Label {
                Layout.fillWidth: true
                text: row.modelData.name
                elide: Text.ElideRight
                color: row.edited ? AppTheme.text : AppTheme.textMuted
                font.weight: row.edited ? Font.DemiBold : Font.Normal
            }
            IconButton {
                objectName: "useTriggerButton"
                icon.source: "qrc:/icons/crosshair.svg"
                icon.color: row.modelData.chosen ? AppTheme.accent : AppTheme.textMuted
                selected: row.modelData.chosen
                tip: row.modelData.chosen ? qsTr("The target uses it")
                                          : qsTr("Use it for the target and move the camera to it")
                enabled: !root.controller.running
                onClicked: root.controller.chooseTrigger(row.modelData.kind, row.modelData.index)
            }
        }
    }

    // a small button with an icon and its explanation on hover
    component IconButton: ThemedIconButton {
        property string tip
        Layout.preferredWidth: 28
        Layout.preferredHeight: 28
        icon.width: 15
        icon.height: 15
        Accessible.name: tip
        ToolTip.visible: hovered
        ToolTip.delay: 500
        ToolTip.text: tip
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
            spacing: 2

            Item { Layout.preferredHeight: 6 }

            RowLayout {
                Layout.leftMargin: 12
                Layout.rightMargin: 12
                Layout.bottomMargin: 6
                spacing: 4

                Repeater {
                    model: [{ kind: "box", icon: "box", tip: qsTr("Add a box"), name: "addBoxTriggerButton" },
                            { kind: "shape", icon: "pentagon", tip: qsTr("Add a shape"), name: "addShapeTriggerButton" },
                            { kind: "pose", icon: "axis-3d", tip: qsTr("Add a car pose"), name: "addPoseTriggerButton" }]
                    delegate: ThemedButton {
                        required property var modelData
                        objectName: modelData.name
                        implicitHeight: 30
                        leftPadding: 8
                        rightPadding: 10
                        enabled: !root.controller.running
                        Accessible.name: modelData.tip
                        ToolTip.visible: hovered
                        ToolTip.delay: 500
                        ToolTip.text: modelData.tip
                        onClicked: root.controller.addTrigger(modelData.kind, root.newPlace)
                        contentItem: RowLayout {
                            spacing: 3
                            IconImage {
                                source: "qrc:/icons/plus.svg"
                                sourceSize: Qt.size(12, 12)
                                color: AppTheme.textMuted
                            }
                            IconImage {
                                source: "qrc:/icons/" + parent.parent.modelData.icon + ".svg"
                                sourceSize: Qt.size(16, 16)
                                color: AppTheme.text
                            }
                        }
                    }
                }
                Item { Layout.fillWidth: true }
            }

            // the rows up to the one edited, its editor, the rows after it: the
            // editors stay (only their bindings follow the one edited), the
            // rows come again when the list does (at most every 150 ms)
            Repeater {
                objectName: "triggerRows"
                model: root.editedRow >= 0 ? root.rows.slice(0, root.editedRow + 1) : root.rows
                delegate: TriggerRow {}
            }
            TriggerShapeEditor {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 8
                Layout.topMargin: 4
                Layout.bottomMargin: 10
                visible: root.editedRow >= 0 && root.controller.editedTriggerKind !== "pose"
                kind: root.controller.editedTriggerKind
                controller: root.controller
                viewer: root.viewer
                viewport: root.viewport
            }
            TriggerPoseEditor {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 8
                Layout.topMargin: 4
                Layout.bottomMargin: 10
                visible: root.editedRow >= 0 && root.controller.editedTriggerKind === "pose"
                controller: root.controller
                viewer: root.viewer
                viewport: root.viewport
            }
            Repeater {
                model: root.editedRow >= 0 ? root.rows.slice(root.editedRow + 1) : []
                delegate: TriggerRow {}
            }

            Item { Layout.preferredHeight: 12 }
        }
    }
}
