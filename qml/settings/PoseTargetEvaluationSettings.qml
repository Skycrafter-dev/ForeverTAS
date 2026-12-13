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
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        font.pixelSize: 12
        color: ThemeControls.AppTheme.textMuted
        text: qsTr("Add, move and turn car poses in the Triggers panel.")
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
