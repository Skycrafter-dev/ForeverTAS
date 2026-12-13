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

    Layout.fillWidth: true
    spacing: 8

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        ThemedButton {
            objectName: "duplicatePoseTargetButton"
            Layout.fillWidth: true
            text: qsTr("Duplicate")
            enabled: !root.controller.running
                     && root.targets.count < root.targets.maximumCount
            onClicked: root.targets.duplicateSelected()
        }

        ThemedButton {
            objectName: "focusPoseTargetButton"
            Layout.fillWidth: true
            text: qsTr("Focus")
            enabled: root.targets.count > 0
            onClicked: root.controller.focusSelectedPoseTarget()
        }

        ThemedButton {
            objectName: "removePoseTargetButton"
            Layout.fillWidth: true
            text: qsTr("Remove")
            enabled: !root.controller.running && root.targets.count > 1
            onClicked: root.targets.removeTarget(root.targets.editedIndex)
        }
    }

    // The pose's position and its rotation, each taken from the camera or
    // the car on its own.
    GridLayout {
        Layout.fillWidth: true
        columns: 3
        columnSpacing: 6
        rowSpacing: 6

        Label {
            text: qsTr("Position from")
            color: AppTheme.textMuted
        }
        ThemedButton {
            objectName: "poseTargetPositionFromCameraButton"
            Layout.fillWidth: true
            text: qsTr("Camera")
            enabled: !root.controller.running && root.viewport
            onClicked: {
                const position = root.viewport.sceneCameraPosition
                root.targets.moveSelectedPositionTo(position.x, position.y, position.z)
            }
        }
        ThemedButton {
            objectName: "poseTargetPositionFromCarButton"
            Layout.fillWidth: true
            text: qsTr("Car")
            enabled: !root.controller.running
                     && root.viewer && root.viewer.loaded
            onClicked: {
                const position = root.viewer.carPosition
                root.targets.moveSelectedPositionTo(position.x, position.y, position.z)
                root.copyCarTime()
            }
        }

        Label {
            text: qsTr("Rotation from")
            color: AppTheme.textMuted
        }
        ThemedButton {
            objectName: "poseTargetRotationFromCameraButton"
            Layout.fillWidth: true
            text: qsTr("Camera")
            enabled: !root.controller.running && root.viewport
            onClicked: root.targets.turnSelectedTo(root.viewport.sceneCameraCarRotation)
        }
        ThemedButton {
            objectName: "poseTargetRotationFromCarButton"
            Layout.fillWidth: true
            text: qsTr("Car")
            enabled: !root.controller.running
                     && root.viewer && root.viewer.loaded
            onClicked: {
                root.targets.turnSelectedTo(root.viewer.carRotation)
                root.copyCarTime()
            }
        }

        ThemedCheckBox {
            objectName: "poseTargetCarSetsTimeCheckBox"
            Layout.columnSpan: 3
            Layout.fillWidth: true
            text: qsTr("Car also sets the time window")
            checked: root.carSetsTime
            onToggled: {
                root.carSetsTime = checked
                Preferences.setUiSetting("poseCarSetsTime", checked)
            }
        }
    }

    TextField {
        objectName: "poseTargetNameField"
        Layout.fillWidth: true
        text: root.selected.name ?? ""
        enabled: !root.controller.running
        selectByMouse: true
        maximumLength: 80
        placeholderText: qsTr("Pose target name")
        onEditingFinished: {
            root.targets.setName(root.targets.editedIndex, text)
            text = root.targets.editedTarget.name
        }
    }

    Vector3Settings {
        objectName: "poseTargetPositionSettings"
        title: qsTr("Position")
        settings: root.selected
        running: root.controller.running
        minimum: -10000000
        maximum: 10000000
        updateSetting: (key, value) =>
            root.targets.setPositionComponent(
                root.targets.editedIndex, key, value)
    }

    ColumnLayout {
        objectName: "poseTargetRotationSettings"
        Layout.fillWidth: true
        spacing: 4

        Label {
            text: qsTr("Angles (degrees)")
            font.weight: Font.Medium
        }

        SettingTextField {
            label: qsTr("Yaw")
            value: root.selected.yawDegrees ?? ""
            running: root.controller.running
            integer: false
            decimals: 3
            dragStep: 1
            minimum: -10000000
            maximum: 10000000
            onEdited: value =>
                root.targets.setRotationComponent(
                    root.targets.editedIndex, "yaw", value)
        }

        SettingTextField {
            label: qsTr("Pitch")
            value: root.selected.pitchDegrees ?? ""
            running: root.controller.running
            integer: false
            decimals: 3
            dragStep: 1
            minimum: -10000000
            maximum: 10000000
            onEdited: value =>
                root.targets.setRotationComponent(
                    root.targets.editedIndex, "pitch", value)
        }

        SettingTextField {
            label: qsTr("Roll")
            value: root.selected.rollDegrees ?? ""
            running: root.controller.running
            integer: false
            decimals: 3
            dragStep: 1
            minimum: -10000000
            maximum: 10000000
            onEdited: value =>
                root.targets.setRotationComponent(
                    root.targets.editedIndex, "roll", value)
        }
    }

}
