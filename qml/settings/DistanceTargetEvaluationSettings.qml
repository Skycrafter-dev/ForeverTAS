import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

// Distance to a checkpoint or the finish, picked like the Checkpoint time
// target: runs that reach it rank by when they do, the others by how many
// checkpoints they still need before it, then by how close the car's body
// got to its trigger.
ColumnLayout {
    id: root
    objectName: "distanceTargetEvaluationSettings"
    property var controller
    property var viewer
    readonly property var settings: controller.evaluationTargetSettings

    Layout.fillWidth: true
    spacing: 8

    TimeWindowSettings {
        chainController: root.controller
        chainKey: "target"
        settings: root.settings
        updateSetting: (key, value) => root.controller.setEvaluationTargetSetting(key, value)
        running: root.controller.running
        viewer: root.viewer
    }

    ChoiceStrip {
        label: qsTr("Measure")
        helpId: "distance-target.route"
        stripObjectName: "distanceRouteField"
        options: [{ label: qsTr("Straight line"), value: "straight" },
                  { label: qsTr("Around walls"), value: "around" }]
        value: root.settings["route"] ?? "straight"
        running: root.controller.running
        onSelected: value => root.controller.setEvaluationTargetSetting("route", value)
    }
    SettingTextField {
        label: qsTr("Walls within (m)")
        helpId: "distance-target.reach"
        fieldObjectName: "distanceReachField"
        visible: root.settings["route"] === "around"
        value: root.settings["reach"] ?? "32"
        running: root.controller.running
        minimum: 1
        maximum: 256
        onEdited: value => root.controller.setEvaluationTargetSetting("reach", value)
    }
    CheckpointChoice {
        controller: root.controller
        viewer: root.viewer
        settings: root.settings
        componentId: "distance-target"
        namePrefix: "distance"
    }
}
