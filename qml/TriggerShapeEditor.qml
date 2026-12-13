import QtQuick
import ForeverTAS.Viewer 1.0
import QtQuick.Controls
import QtQuick.Layouts
import "settings"

// The box or shape edited in the Triggers panel: its place, size or polygon.
ColumnLayout {
    id: root

    objectName: "triggerShapeEditor"
    property var controller
    property var viewer
    property var viewport
    // "box" or "shape"
    property string kind: "box"
    readonly property bool customActive: kind === "shape"
    readonly property var activeModel:
        customActive ? controller.customVolumeTargets
                     : controller.cuboidTargets
    readonly property var selected: activeModel.editedTarget
    spacing: 8

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        ThemedButton {
            objectName: "duplicateShapeTargetButton"
            Layout.fillWidth: true
            text: qsTr("Duplicate")
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
                     && root.activeModel.count
                        < root.activeModel.maximumCount
            onClicked: root.activeModel.duplicateSelected()
        }

        ThemedButton {
            objectName: "focusShapeTargetButton"
            Layout.fillWidth: true
            text: qsTr("Focus")
            enabled: root.activeModel.count > 0
            onClicked: {
                if (root.customActive)
                    root.controller.focusSelectedCustomVolume()
                else
                    root.controller.focusSelectedCuboid()
            }
        }

        ThemedButton {
            objectName: "removeShapeTargetButton"
            Layout.fillWidth: true
            text: qsTr("Remove")
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
                     && root.activeModel.count > 1
            onClicked:
                root.activeModel.removeTarget(root.activeModel.editedIndex)
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        Label {
            text: qsTr("Move to")
            color: AppTheme.textMuted
        }

        ThemedButton {
            objectName: "moveShapeTargetToCameraButton"
            Layout.fillWidth: true
            text: qsTr("Camera")
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
                     && root.viewport
            onClicked: {
                const position = root.viewport.sceneCameraPosition
                root.activeModel.moveSelectedTo(
                    position.x, position.y, position.z)
            }
        }

        ThemedButton {
            objectName: "moveShapeTargetToCarButton"
            Layout.fillWidth: true
            text: qsTr("Car")
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
                     && root.viewer && root.viewer.loaded
            onClicked: {
                const position = root.viewer.carPosition
                root.activeModel.moveSelectedTo(
                    position.x, position.y, position.z)
            }
        }
    }

    TextField {
        id: targetName

        objectName: "shapeTargetNameField"
        Layout.fillWidth: true
        text: root.selected.name ?? ""
        enabled: !root.controller.running
                 && !root.controller.customVolumeDrawing
        selectByMouse: true
        maximumLength: 80
        placeholderText: qsTr("Name")
        onEditingFinished: {
            root.activeModel.setName(root.activeModel.editedIndex, text)
            text = root.activeModel.editedTarget.name
        }
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: !root.customActive
        spacing: 8

        Vector3Settings {
            objectName: "cuboidCenterSettings"
            title: qsTr("Center")
            decimals: 2
            settings: root.selected
            running: root.controller.running
            xKey: "centerX"
            yKey: "centerY"
            zKey: "centerZ"
            updateSetting: (key, value) => {
                root.controller.cuboidTargets.setCenterComponent(
                    root.controller.cuboidTargets.selectedIndex,
                    key.slice(-1).toLowerCase(),
                    value)
            }
        }

        Vector3Settings {
            objectName: "cuboidSizeSettings"
            title: qsTr("Size")
            decimals: 2
            settings: root.selected
            running: root.controller.running
            xKey: "sizeX"
            yKey: "sizeY"
            zKey: "sizeZ"
            minimum: 0.001
            updateSetting: (key, value) => {
                root.controller.cuboidTargets.setSizeComponent(
                    root.controller.cuboidTargets.selectedIndex,
                    key.slice(-1).toLowerCase(),
                    value)
            }
        }
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: root.customActive
        spacing: 8

        SettingCombo {
            objectName: "customVolumePlaneSetting"
            label: qsTr("Drawing plane")
            value: root.selected.plane ?? "xz"
            options: [
                { "label": qsTr("Horizontal (XZ)"), "value": "xz" },
                { "label": qsTr("Vertical (XY)"), "value": "xy" },
                { "label": qsTr("Vertical (YZ)"), "value": "yz" }
            ]
            running: root.controller.running
                     || root.controller.customVolumeDrawing
            onSelected: value =>
                root.controller.customVolumeTargets.setPlane(
                    root.controller.customVolumeTargets.selectedIndex,
                    value)
        }

        Vector3Settings {
            objectName: "customVolumeOriginSettings"
            title: qsTr("Plane origin")
            decimals: 2
            settings: root.selected
            running: root.controller.running
                     || root.controller.customVolumeDrawing
            minimum: -10000000
            maximum: 10000000
            xKey: "originX"
            yKey: "originY"
            zKey: "originZ"
            updateSetting: (key, value) => {
                root.controller.customVolumeTargets.setOriginComponent(
                    root.controller.customVolumeTargets.selectedIndex,
                    key.slice(-1).toLowerCase(),
                    value)
            }
        }

        SettingTextField {
            objectName: "customVolumeDepthSetting"
            fieldObjectName: "customVolumeDepthField"
            label: qsTr("Extrusion depth")
            value: root.selected.depth ?? ""
            running: root.controller.running
                     || root.controller.customVolumeDrawing
            integer: false
            decimals: 2
            dragStep: 0.1
            minimum: 0.001
            maximum: 10000000
            onEdited: value =>
                root.controller.customVolumeTargets.setDepth(
                    root.controller.customVolumeTargets.selectedIndex,
                    value)
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            ThemedButton {
                objectName: "drawCustomVolumeButton"
                Layout.fillWidth: true
                text: root.controller.customVolumeDrawing
                      ? qsTr("Finish polygon") : qsTr("Draw polygon")
                enabled: !root.controller.running
                         && root.viewer
                         && root.viewer.loaded
                         && (!root.controller.customVolumeDrawing
                             || root.selected.valid)
                highlighted: root.controller.customVolumeDrawing
                onClicked: {
                    if (root.controller.customVolumeDrawing)
                        root.controller.finishCustomVolumeDrawing()
                    else
                        root.controller.beginCustomVolumeDrawing()
                }
            }

            ThemedButton {
                objectName: "cancelCustomVolumeDrawingButton"
                visible: root.controller.customVolumeDrawing
                text: qsTr("Cancel")
                onClicked: root.controller.cancelCustomVolumeDrawing()
            }
        }

        Label {
            Layout.fillWidth: true
            visible: root.controller.customVolumeDrawing
            text: root.selected.vertexCount < 3
                  ? qsTr("%1 of 3 minimum vertices")
                        .arg(root.selected.vertexCount)
                  : qsTr("%1 vertices").arg(root.selected.vertexCount)
            color: root.selected.valid
                   ? AppTheme.success
                   : AppTheme.warning
            font.pixelSize: 11
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Polygon vertices")
            font.weight: Font.Medium
        }

        Repeater {
            model: root.selected.vertices ?? []

            delegate: RowLayout {
                required property var modelData
                Layout.fillWidth: true
                spacing: 6

                Label {
                    Layout.preferredWidth: 20
                    text: modelData.index + 1
                    color: AppTheme.textMuted
                    horizontalAlignment: Text.AlignHCenter
                }
                ScrubNumberField {
                    objectName: "customVolumeVertexUField_" + modelData.index
                    Layout.fillWidth: true
                    scrubLabel: "U"
                    liveScrub: false
                    value: modelData.u
                    enabled: !root.controller.running
                             && !root.controller.customVolumeDrawing
                    integer: false
                    decimals: 2
                    dragStep: 0.1
                    minimum: -10000000
                    maximum: 10000000
                    onEdited: value =>
                        root.controller.customVolumeTargets.setVertex(
                            root.controller.customVolumeTargets.selectedIndex,
                            modelData.index,
                            "u",
                            value)
                }
                ScrubNumberField {
                    objectName: "customVolumeVertexVField_" + modelData.index
                    Layout.fillWidth: true
                    scrubLabel: "V"
                    liveScrub: false
                    value: modelData.v
                    enabled: !root.controller.running
                             && !root.controller.customVolumeDrawing
                    integer: false
                    decimals: 2
                    dragStep: 0.1
                    minimum: -10000000
                    maximum: 10000000
                    onEdited: value =>
                        root.controller.customVolumeTargets.setVertex(
                            root.controller.customVolumeTargets.selectedIndex,
                            modelData.index,
                            "v",
                            value)
                }
                ThemedToolButton {
                    text: "x"
                    enabled: !root.controller.running
                             && !root.controller.customVolumeDrawing
                             && root.selected.vertexCount > 3
                    onClicked:
                        root.controller.customVolumeTargets.removeVertex(
                            root.controller.customVolumeTargets.selectedIndex,
                            modelData.index)
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Remove vertex")
                }
            }
        }
    }

}
