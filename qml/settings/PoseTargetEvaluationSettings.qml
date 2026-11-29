import QtQuick
import ForeverTAS.Viewer 1.0
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

ColumnLayout {
    id: root

    objectName: "poseTargetEvaluationSettings"
    property var controller
    property var viewer
    property var viewport
    readonly property var targets: controller.poseTargets
    readonly property var selected: targets.selectedTarget
    readonly property var settings: controller.evaluationTargetSettings
    // The Car buttons also set the time window to the car's moment.
    property bool carSetsTime:
        !!controller && String(Preferences.uiSetting("poseCarSetsTime", false)) === "true"

    function copyCarTime() {
        if (!root.carSetsTime)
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

        StyledComboBox {
            id: targetSelector

            objectName: "poseTargetSelector"
            Layout.fillWidth: true
            model: root.targets.targets
            textRole: "name"
            valueRole: "id"
            currentIndex: root.targets.selectedIndex
            enabled: !root.controller.running
            onActivated: index => root.targets.selectTarget(index)
        }

        ThemeControls.ThemedButton {
            objectName: "addPoseTargetButton"
            text: "+"
            Layout.preferredWidth: 38
            enabled: !root.controller.running
                     && root.targets.count < root.targets.maximumCount
            onClicked: {
                const position = root.viewer && root.viewer.loaded
                                 ? root.viewer.carPosition
                                 : root.selected.position
                const rotation = root.viewer && root.viewer.loaded
                                 ? root.viewer.carRotation
                                 : root.selected.rotation
                root.targets.addTarget(
                    position.x, position.y, position.z, rotation)
            }
            ToolTip.visible: hovered
            ToolTip.text: qsTr("Add car pose")
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        ThemeControls.ThemedButton {
            objectName: "duplicatePoseTargetButton"
            Layout.fillWidth: true
            text: qsTr("Duplicate")
            enabled: !root.controller.running
                     && root.targets.count < root.targets.maximumCount
            onClicked: root.targets.duplicateSelected()
        }

        ThemeControls.ThemedButton {
            objectName: "focusPoseTargetButton"
            Layout.fillWidth: true
            text: qsTr("Focus")
            enabled: root.targets.count > 0
            onClicked: root.controller.focusSelectedPoseTarget()
        }

        ThemeControls.ThemedButton {
            objectName: "removePoseTargetButton"
            Layout.fillWidth: true
            text: qsTr("Remove")
            enabled: !root.controller.running && root.targets.count > 1
            onClicked: root.targets.removeTarget(root.targets.selectedIndex)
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
            color: ThemeControls.AppTheme.textMuted
        }
        ThemeControls.ThemedButton {
            objectName: "poseTargetPositionFromCameraButton"
            Layout.fillWidth: true
            text: qsTr("Camera")
            enabled: !root.controller.running && root.viewport
            onClicked: {
                const position = root.viewport.sceneCameraPosition
                root.targets.moveSelectedPositionTo(position.x, position.y, position.z)
            }
        }
        ThemeControls.ThemedButton {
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
            color: ThemeControls.AppTheme.textMuted
        }
        ThemeControls.ThemedButton {
            objectName: "poseTargetRotationFromCameraButton"
            Layout.fillWidth: true
            text: qsTr("Camera")
            enabled: !root.controller.running && root.viewport
            onClicked: root.targets.turnSelectedTo(root.viewport.sceneCameraCarRotation)
        }
        ThemeControls.ThemedButton {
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

        ThemeControls.ThemedCheckBox {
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
            root.targets.setName(root.targets.selectedIndex, text)
            text = root.targets.selectedTarget.name
        }
    }

    Vector3Settings {
        objectName: "poseTargetPositionSettings"
        title: qsTr("Target position")
        settings: root.selected
        running: root.controller.running
        minimum: -10000000
        maximum: 10000000
        updateSetting: (key, value) =>
            root.targets.setPositionComponent(
                root.targets.selectedIndex, key, value)
    }

    ColumnLayout {
        objectName: "poseTargetRotationSettings"
        Layout.fillWidth: true
        spacing: 4

        Label {
            text: qsTr("Target rotation (degrees)")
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
                    root.targets.selectedIndex, "yaw", value)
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
                    root.targets.selectedIndex, "pitch", value)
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
                    root.targets.selectedIndex, "roll", value)
        }
    }

    TimeWindowSettings {
        chainController: root.controller
        chainKey: "target"
        viewer: root.viewer
        settings: root.settings
        updateSetting: (key, value) => root.controller.setEvaluationTargetSetting(key, value)
        running: root.controller.running
    }

    SettingSlider {

        helpId: "pose-target.rotationWeightPercent"
        sliderObjectName: "rotationWeightSlider"
        label: qsTr("Rotation weight (%)")
        value: root.settings["rotationWeightPercent"] ?? ""
        running: root.controller.running
        from: 0
        to: 100
        stepSize: 1
        suffix: "%"
        onEdited: value =>
            root.controller.setEvaluationTargetSetting(
                "rotationWeightPercent", value)
    }

    PoseWeightsEditor {
        settings: root.settings
        running: root.controller.running
        onEdited: (key, value) =>
            root.controller.setEvaluationTargetSetting(key, value)
    }
}
