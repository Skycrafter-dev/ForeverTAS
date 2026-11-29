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

    SettingCombo {
        label: qsTr("Measure")

        helpId: "distance-target.route"
        comboObjectName: "distanceRouteField"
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
    SettingCombo {
        helpId: "distance-target.eventType"
        label: qsTr("Event")
        comboObjectName: "distanceEventTypeField"
        options: [{ label: qsTr("Checkpoint"), value: "checkpoint" },
                  { label: qsTr("Finish"), value: "finish" }]
        value: root.settings["eventType"] ?? "checkpoint"
        running: root.controller.running
        onSelected: value => root.controller.setEvaluationTargetSetting("eventType", value)
    }
    SettingTextField {
        label: qsTr("Checkpoint number")
        helpId: "distance-target.checkpointIndex"
        fieldObjectName: "distanceCheckpointNumberField"
        visible: root.settings["eventType"] !== "finish"
        value: root.settings["checkpointIndex"] ?? "1"
        running: root.controller.running
        minimum: 1
        maximum: 4294967295
        onEdited: value => root.controller.setEvaluationTargetSetting("checkpointIndex", value)
    }
    SettingTextField {
        helpId: "distance-target.lap"
        label: qsTr("Lap")
        fieldObjectName: "distanceLapField"
        value: root.settings["lap"] ?? "1"
        running: root.controller.running
        minimum: 1
        maximum: 4294967295
        onEdited: value => root.controller.setEvaluationTargetSetting("lap", value)
    }
    SettingTextField {
        label: qsTr("Map slot (-1 = any)")
        helpId: "distance-target.checkpointSlot"
        fieldObjectName: "distanceSlotField"
        visible: root.settings["eventType"] !== "finish"
        value: root.settings["checkpointSlot"] ?? "-1"
        running: root.controller.running
        minimum: -1
        maximum: 4294967295
        onEdited: value => root.controller.setEvaluationTargetSetting("checkpointSlot", value)
    }
    SettingTextField {
        label: qsTr("Event index (0 = any)")
        helpId: "distance-target.eventIndex"
        fieldObjectName: "distanceEventIndexField"
        value: root.settings["eventIndex"] ?? "0"
        running: root.controller.running
        minimum: 0
        maximum: 18446744073709551615
        onEdited: value => root.controller.setEvaluationTargetSetting("eventIndex", value)
    }
}
