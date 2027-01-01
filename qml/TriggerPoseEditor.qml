import QtQuick
import ForeverTAS.Viewer 1.0
import QtQuick.Controls
import QtQuick.Layouts
import "settings"

// The car pose edited in the Triggers panel: its place and its angles.
ColumnLayout {
    id: root

    objectName: "triggerPoseEditor"
    property var controller
    property var viewer
    property var viewport
    readonly property var targets: controller.poseTargets
    readonly property var selected: targets.editedTarget
    // The Car buttons also set the pose target's time window to the car's moment.
    property bool carSetsTime:
        !!controller && String(Preferences.uiSetting("poseCarSetsTime", false)) === "true"

    function copyCarTime() {
        if (!root.carSetsTime || root.controller.evaluationTargetId !== "pose-target")
            return
        const now = String(root.viewer.currentTick * root.viewer.tickDurationMs)
        root.controller.setEvaluationTargetSetting("maxTimeMode", "fixed")
        root.controller.setEvaluationTargetSetting("minTimeMs", now)
        root.controller.setEvaluationTargetSetting("maxTimeMs", now)
    }

    // a wheel kept on a point: the angles turn the car about it
    readonly property bool wheelKept: (root.selected.wheel ?? -1) >= 0

    Layout.fillWidth: true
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
            objectName: "poseTargetNameField"
            Layout.fillWidth: true
            // the one the typed name is for
            property string typedFor: ""
            text: root.selected.name ?? ""
            enabled: !root.controller.running
            selectByMouse: true
            maximumLength: 80
            placeholderText: qsTr("Name")
            onTextEdited: typedFor = root.selected.id
            onEditingFinished: {
                if (typedFor.length > 0 && typedFor === root.selected.id)
                    root.targets.setName(root.targets.editedIndex, text)
                typedFor = ""
                // (as stored: trimmed, or the old name when emptied)
                text = Qt.binding(() => root.selected.name ?? "")
            }
        }
        IconButton {
            objectName: "focusPoseTargetButton"
            icon.source: "qrc:/icons/eye.svg"
            tip: qsTr("Show it: the camera goes to it")
            enabled: root.targets.count > 0
            onClicked: root.controller.focusSelectedPoseTarget()
        }
        IconButton {
            objectName: "duplicatePoseTargetButton"
            icon.source: "qrc:/icons/copy.svg"
            tip: qsTr("Duplicate")
            enabled: !root.controller.running
                     && root.targets.count < root.targets.maximumCount
            onClicked: root.targets.duplicateSelected()
        }
        IconButton {
            objectName: "removePoseTargetButton"
            icon.source: "qrc:/icons/trash-2.svg"
            tip: qsTr("Remove")
            enabled: !root.controller.running && root.targets.count > 1
            onClicked: root.targets.removeTarget(root.targets.editedIndex)
        }
    }

    // where the car is: typed, dragged, or taken from the car or the camera;
    // down to the ground keeps x, z and the angles
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Vector3Settings {
            objectName: "poseTargetPositionSettings"
            title: qsTr("Position")
            settings: root.selected
            // (a wheel kept on a point places the car)
            running: root.controller.running || root.wheelKept
            minimum: -10000000
            maximum: 10000000
            updateSetting: (key, value) =>
                root.targets.setPositionComponent(
                    root.targets.editedIndex, key, value)
        }
        IconButton {
            objectName: "poseTargetPositionFromCarButton"
            icon.source: "qrc:/icons/car.svg"
            tip: qsTr("Where the car is at the time shown")
            enabled: !root.controller.running && !root.wheelKept
                     && root.viewer && root.viewer.loaded
            onClicked: {
                const position = root.viewer.carPosition
                root.targets.moveSelectedPositionTo(position.x, position.y, position.z)
                root.copyCarTime()
            }
        }
        IconButton {
            objectName: "poseTargetPositionFromCameraButton"
            icon.source: "qrc:/icons/camera.svg"
            tip: qsTr("Where the camera is")
            enabled: !root.controller.running && !root.wheelKept && root.viewport
            onClicked: {
                const position = root.viewport.sceneCameraPosition
                root.targets.moveSelectedPositionTo(position.x, position.y, position.z)
            }
        }
        IconButton {
            objectName: "poseTargetToGroundButton"
            icon.source: "qrc:/icons/arrow-down-to-line.svg"
            tip: qsTr("Down to the ground: lowered until the car rests on what is under it")
            enabled: !root.controller.running && !root.wheelKept && root.viewer && root.viewer.loaded
                     && root.targets.editedIndex >= 0
            onClicked: {
                const pose = root.selected
                const y = root.viewer.groundHeightUnder(pose.position, pose.rotation)
                if (!isNaN(y))
                    root.targets.moveSelectedPositionTo(pose.position.x, y, pose.position.z)
            }
        }
    }

    // its angles: taken from the car or the camera, or levelled
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Label {
            Layout.fillWidth: true
            text: qsTr("Rotation")
            color: AppTheme.textMuted
        }
        IconButton {
            objectName: "poseTargetRotationFromCarButton"
            icon.source: "qrc:/icons/car.svg"
            tip: qsTr("The car's angles at the time shown")
            enabled: !root.controller.running
                     && root.viewer && root.viewer.loaded
            onClicked: {
                root.targets.turnSelectedTo(root.viewer.carRotation)
                root.copyCarTime()
            }
        }
        IconButton {
            objectName: "poseTargetRotationFromCameraButton"
            icon.source: "qrc:/icons/camera.svg"
            tip: qsTr("The way the camera looks")
            enabled: !root.controller.running && root.viewport
            onClicked: root.targets.turnSelectedTo(root.viewport.sceneCameraCarRotation)
        }
        IconButton {
            objectName: "poseTargetRotationReset"
            icon.source: "qrc:/icons/rotate-cw.svg"
            tip: qsTr("Level: yaw, pitch and roll back to 0")
            enabled: !root.controller.running && root.targets.editedIndex >= 0
                     && (Number(root.selected.yawDegrees) !== 0 || Number(root.selected.pitchDegrees) !== 0
                         || Number(root.selected.rollDegrees) !== 0)
            onClicked: {
                root.targets.setRotationComponent(root.targets.editedIndex, "yaw", "0")
                root.targets.setRotationComponent(root.targets.editedIndex, "pitch", "0")
                root.targets.setRotationComponent(root.targets.editedIndex, "roll", "0")
            }
        }
    }

    // its angles: the car seen from above, from the side and from the front
    RowLayout {
        objectName: "poseTargetRotationSettings"
        Layout.fillWidth: true
        spacing: 6

        AngleDial {
            kind: "yaw"
            value: root.selected.yawDegrees ?? "0"
            running: root.controller.running
            onEdited: degrees => root.targets.setRotationComponent(root.targets.editedIndex, "yaw", degrees)
        }
        AngleDial {
            kind: "pitch"
            value: root.selected.pitchDegrees ?? "0"
            running: root.controller.running
            onEdited: degrees => root.targets.setRotationComponent(root.targets.editedIndex, "pitch", degrees)
        }
        AngleDial {
            kind: "roll"
            value: root.selected.rollDegrees ?? "0"
            running: root.controller.running
            onEdited: degrees => root.targets.setRotationComponent(root.targets.editedIndex, "roll", degrees)
        }
    }

    // a wheel locked where its lowest point is now (or a point typed): the
    // angles then turn the car about it
    RowLayout {
        objectName: "poseWheelOnPointRow"
        Layout.fillWidth: true
        spacing: 8

        // (an aid to placing the pose by hand: the target never reads it)
        ColumnLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
            spacing: 2

            Label {
                Layout.fillWidth: true
                text: qsTr("Lock wheel")
                wrapMode: Text.WordWrap
                color: AppTheme.textMuted
            }
            Label {
                objectName: "poseWheelLockNote"
                Layout.fillWidth: true
                text: qsTr("Only for editing: turning the pose pivots on that wheel. The target doesn't use it.")
                wrapMode: Text.WordWrap
                color: AppTheme.textFaint
                font.pixelSize: 11
            }
        }
        // the car from above, nose up: a click locks that wheel, a click on
        // the locked one frees the car
        WheelPickerItem {
            id: wheelPicker
            objectName: "poseWheelOnPointStrip"
            Layout.preferredWidth: 40
            Layout.preferredHeight: 56
            wheel: root.selected.wheel ?? -1
            color: AppTheme.accent
            enabled: !root.controller.running && root.targets.wheelsKnown
            onClicked: wheel => root.targets.keepWheelOnPoint(wheel === root.selected.wheel ? -1 : wheel)

            ToolTip.visible: hoveredWheel >= 0
            ToolTip.delay: 400
            ToolTip.text: hoveredWheel === root.selected.wheel ? qsTr("Unlock: editing moves the car freely again")
                        : [qsTr("Lock the front left wheel while you edit"), qsTr("Lock the front right wheel while you edit"),
                           qsTr("Lock the back left wheel while you edit"), qsTr("Lock the back right wheel while you edit")][Math.max(0, hoveredWheel)]
        }
    }
    Vector3Settings {
        objectName: "poseWheelPointSettings"
        visible: root.wheelKept
        title: qsTr("Wheel point")
        settings: root.selected
        xKey: "wheelX"
        yKey: "wheelY"
        zKey: "wheelZ"
        running: root.controller.running
        minimum: -10000000
        maximum: 10000000
        updateSetting: (key, value) =>
            root.targets.setWheelPointComponent(root.targets.editedIndex, key, value)
    }

    RowLayout {
        Layout.fillWidth: true
        visible: root.wheelKept
        readonly property bool picking: root.viewport?.wheelVertexPlacementActive
                                      && root.viewport.wheelVertexPlacement.id === root.selected.id
        ThemedButton {
            objectName: "poseTargetPickWheelVertex"
            text: parent.picking ? qsTr("Cancel pick") : qsTr("Pick vertex")
            enabled: !!root.viewport && !!root.viewer && root.viewer.wireframeShown
                     && root.viewport.targetMouseEditingAllowed && root.wheelKept
            ToolTip.visible: hovered
            ToolTip.text: qsTr("Place this wheel's lowest point on a visible collision corner in Wireframe.")
            onClicked: root.viewport.startWheelVertexPlacement(root.targets, root.selected.id,
                                                               root.selected.wheel)
        }
        Label {
            Layout.fillWidth: true
            visible: parent.picking || !root.viewer?.wireframeShown
            text: parent.picking ? root.viewport.wheelVertexHint : qsTr("Switch to Wireframe to pick.")
            wrapMode: Text.WordWrap
            color: AppTheme.textMuted
            font.pixelSize: 11
        }
    }

    ThemedCheckBox {
        objectName: "poseTargetCarSetsTimeCheckBox"
        Layout.fillWidth: true
        text: qsTr("The car buttons also set the time window")
        checked: root.carSetsTime
        onToggled: {
            root.carSetsTime = checked
            Preferences.setUiSetting("poseCarSetsTime", checked)
        }
    }
}
