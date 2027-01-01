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
    readonly property bool secondaryOn: root.settings["secondaryEnabled"] === "true"
                                        || root.settings["secondaryEnabled"] === "1"
    readonly property string secondaryMode: root.settings["secondaryMode"] ?? "speed"
    function update(key, value) { root.controller.setEvaluationTargetSetting(key, value) }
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
            selectedIndex: root.targets.selectedIndex
            enabled: !root.controller.running
            onActivated: index => root.targets.selectTarget(index)
        }
        ThemeControls.ThemedButton {
            objectName: "editTargetTriggerButton"
            text: qsTr("Edit")
            checkable: true
            checked: root.controller.targetTriggerEditing
            enabled: !root.controller.running && root.targets.count > 0
            onClicked: root.controller.editTargetTrigger(checked)
        }
    }

    // the chosen pose, edited here as in the Triggers panel
    Loader {
        Layout.fillWidth: true
        active: !!root.controller && root.controller.targetTriggerEditing === true
        visible: active
        sourceComponent: ThemeControls.TriggerPoseEditor {
            controller: root.controller
            viewer: root.viewer
            viewport: root.viewport
        }
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        font.pixelSize: 12
        color: ThemeControls.AppTheme.textMuted
        visible: !root.controller.targetTriggerEditing
        text: qsTr("Edit changes the chosen one here; add more in the Triggers panel.")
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

    SettingSwitch {
        objectName: "poseSecondarySwitch"
        helpId: "pose-target.secondaryEnabled"
        label: qsTr("Switch goal within pose tolerance")
        checked: root.secondaryOn
        running: root.controller.running
        onToggled: checked => root.update("secondaryEnabled", String(checked))
    }

    RowLayout {
        visible: root.secondaryOn
        Layout.fillWidth: true
        Label {
            text: qsTr("Weighted pose tolerance")
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
        }
        ScrubNumberField {
            objectName: "poseSecondaryTolerance"
            Layout.preferredWidth: 90
            value: root.settings["poseTolerance"] ?? "0.1"
            enabled: !root.controller.running
            integer: false
            dragStep: 0.005
            decimals: 6
            minimum: 0
            onEdited: value => root.update("poseTolerance", value)
        }
    }

    ChoiceStrip {
        visible: root.secondaryOn
        stripObjectName: "poseSecondaryMeasure"
        wrapChoices: true
        label: qsTr("Within tolerance")
        options: [
            { label: qsTr("Fastest"), value: "speed" },
            { label: qsTr("Earliest"), value: "time" }
        ]
        value: root.secondaryMode
        running: root.controller.running
        onSelected: value => root.update("secondaryMode", value)
    }

    MoreFold {
        foldObjectName: "poseMore"
        summary: root.controller.changedSettings(
                     "pose-target", root.settings ?? ({}),
                     ["weightX", "weightY", "weightZ", "weightYaw", "weightPitch", "weightRoll"],
                     { weightX: qsTr("weights"), weightY: qsTr("weights"), weightZ: qsTr("weights"),
                       weightYaw: qsTr("weights"), weightPitch: qsTr("weights"), weightRoll: qsTr("weights") })

        PoseWeightsEditor {
            settings: root.settings
            running: root.controller.running
            onEdited: (key, value) =>
                root.controller.setEvaluationTargetSetting(key, value)
        }
    }
}
