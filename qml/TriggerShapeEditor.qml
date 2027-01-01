import QtQuick
import ForeverTAS.Viewer 1.0
import QtQuick.Controls
import QtQuick.Layouts
import "settings" as Settings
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

    // its name, and what to do with it
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        ThemedTextField {
            id: targetName

            objectName: "shapeTargetNameField"
            Layout.fillWidth: true
            // the one the typed name is for
            property string typedFor: ""
            text: root.selected.name ?? ""
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
            selectByMouse: true
            maximumLength: 80
            placeholderText: qsTr("Name")
            onTextEdited: typedFor = root.selected.id
            onEditingFinished: {
                if (typedFor.length > 0 && typedFor === root.selected.id)
                    root.activeModel.setName(root.activeModel.editedIndex, text)
                typedFor = ""
                // (as stored: trimmed, or the old name when emptied)
                text = Qt.binding(() => root.selected.name ?? "")
            }
        }
        IconButton {
            objectName: "focusShapeTargetButton"
            icon.source: "qrc:/icons/eye.svg"
            tip: qsTr("Show it: the camera goes to it")
            enabled: root.activeModel.count > 0
            onClicked: {
                if (root.customActive)
                    root.controller.focusSelectedCustomVolume()
                else
                    root.controller.focusSelectedCuboid()
            }
        }
        IconButton {
            objectName: "duplicateShapeTargetButton"
            icon.source: "qrc:/icons/copy.svg"
            tip: qsTr("Duplicate")
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
                     && root.activeModel.count
                        < root.activeModel.maximumCount
            onClicked: root.activeModel.duplicateSelected()
        }
        IconButton {
            objectName: "removeShapeTargetButton"
            icon.source: "qrc:/icons/trash-2.svg"
            tip: qsTr("Remove")
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
                     && root.activeModel.count > 1
            onClicked:
                root.activeModel.removeTarget(root.activeModel.editedIndex)
        }
    }

    // where it is: typed, dragged, or taken from the camera or the car
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Vector3Settings {
            objectName: root.customActive ? "customVolumeOriginSettings" : "cuboidCenterSettings"
            title: root.customActive ? qsTr("Origin") : qsTr("Center")
            decimals: 2
            settings: root.selected
            running: root.controller.running || root.controller.customVolumeDrawing
            minimum: root.customActive ? -10000000 : -Number.MAX_VALUE
            maximum: root.customActive ? 10000000 : Number.MAX_VALUE
            xKey: root.customActive ? "originX" : "centerX"
            yKey: root.customActive ? "originY" : "centerY"
            zKey: root.customActive ? "originZ" : "centerZ"
            updateSetting: (key, value) => {
                if (root.customActive)
                    root.controller.customVolumeTargets.setOriginComponent(
                        root.controller.customVolumeTargets.editedIndex, key.slice(-1).toLowerCase(), value)
                else
                    root.controller.cuboidTargets.setCenterComponent(
                        root.controller.cuboidTargets.editedIndex, key.slice(-1).toLowerCase(), value)
            }
        }
        IconButton {
            objectName: "moveShapeTargetToCarButton"
            icon.source: "qrc:/icons/car.svg"
            tip: qsTr("Where the car is at the time shown")
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
                     && root.viewer && root.viewer.loaded
            onClicked: {
                const position = root.viewer.carPosition
                root.activeModel.moveSelectedTo(position.x, position.y, position.z)
            }
        }
        IconButton {
            objectName: "moveShapeTargetToCameraButton"
            icon.source: "qrc:/icons/camera.svg"
            tip: qsTr("Where the camera is")
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
                     && root.viewport
            onClicked: {
                const position = root.viewport.sceneCameraPosition
                root.activeModel.moveSelectedTo(position.x, position.y, position.z)
            }
        }
    }

    // a box: its size
    Vector3Settings {
        objectName: "cuboidSizeSettings"
        visible: !root.customActive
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
                root.controller.cuboidTargets.editedIndex,
                key.slice(-1).toLowerCase(),
                value)
        }
    }

    // and how it is turned, about x (pitch), y (yaw) and z (roll)
    Vector3Settings {
        objectName: "cuboidRotationSettings"
        visible: !root.customActive
        title: qsTr("Rotation")
        decimals: 2
        dragStep: 1
        settings: root.selected
        running: root.controller.running
        xKey: "pitchDegrees"
        yKey: "yawDegrees"
        zKey: "rollDegrees"
        minimum: -180
        maximum: 180
        updateSetting: (key, value) => {
            root.controller.cuboidTargets.setAngle(
                root.controller.cuboidTargets.editedIndex,
                key.replace("Degrees", ""),
                value)
        }
    }

    // a shape: its plane, depth and outline
    ColumnLayout {
        Layout.fillWidth: true
        visible: root.customActive
        spacing: 8

        Settings.ChoiceStrip {
            stripObjectName: "customVolumePlaneSetting"
            label: qsTr("Drawn on")
            options: [
                { "label": qsTr("Ground"), "value": "xz" },
                { "label": qsTr("Wall xy"), "value": "xy" },
                { "label": qsTr("Wall yz"), "value": "yz" }
            ]
            value: root.selected.plane ?? "xz"
            running: root.controller.running
                     || root.controller.customVolumeDrawing
            onSelected: value =>
                root.controller.customVolumeTargets.setPlane(
                    root.controller.customVolumeTargets.editedIndex,
                    value)
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            SettingTextField {
                objectName: "customVolumeDepthSetting"
                fieldObjectName: "customVolumeDepthField"
                label: qsTr("Depth (m)")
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
                        root.controller.customVolumeTargets.editedIndex,
                        value)
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            ThemedButton {
                objectName: "drawCustomVolumeButton"
                Layout.fillWidth: true
                icon.source: "qrc:/icons/pencil.svg"
                text: root.controller.customVolumeDrawing
                      ? qsTr("Finish the outline")
                      : root.selected.vertexCount > 0
                        ? qsTr("Draw again (%1 points)").arg(root.selected.vertexCount)
                        : qsTr("Draw its outline")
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
                  ? qsTr("%1 of 3 points at least")
                        .arg(root.selected.vertexCount)
                  : qsTr("%1 points").arg(root.selected.vertexCount)
            color: root.selected.valid
                   ? AppTheme.success
                   : AppTheme.warning
            font.pixelSize: 11
        }

        // its points, one by one (u and v on its plane)
        Settings.MoreFold {
            foldObjectName: "customVolumePoints"
            summary: root.selected.vertexCount > 0 ? qsTr("%1 points").arg(root.selected.vertexCount) : ""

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
                                root.controller.customVolumeTargets.editedIndex,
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
                                root.controller.customVolumeTargets.editedIndex,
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
                                root.controller.customVolumeTargets.editedIndex,
                                modelData.index)
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Remove vertex")
                    }
                }
            }
        }
    }
}
