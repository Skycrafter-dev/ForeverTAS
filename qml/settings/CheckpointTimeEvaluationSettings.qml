import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: root
    objectName: "checkpointTimeEvaluationSettings"
    property var controller
    property var viewer
    readonly property var settings: controller.evaluationTargetSettings
    Layout.fillWidth: true
    spacing: 8

    SettingCombo {

        helpId: "checkpoint-time.eventType"
        label: qsTr("Event")
        comboObjectName: "checkpointTimeEventTypeField"
        options: [{ label: qsTr("Checkpoint"), value: "checkpoint" },
                  { label: qsTr("Finish"), value: "finish" }]
        value: root.settings["eventType"] ?? "checkpoint"
        running: root.controller.running
        onSelected: value => root.controller.setEvaluationTargetSetting("eventType", value)
    }
    SettingTextField {
        label: qsTr("Checkpoint number")
        helpId: "checkpoint-time.checkpointIndex"
        fieldObjectName: "checkpointTimeNumberField"
        visible: root.settings["eventType"] !== "finish"
        value: root.settings["checkpointIndex"] ?? "1"
        running: root.controller.running
        minimum: 1
        maximum: 4294967295
        onEdited: value => root.controller.setEvaluationTargetSetting("checkpointIndex", value)
    }
    SettingTextField {
        helpId: "checkpoint-time.lap"
        label: qsTr("Lap")
        fieldObjectName: "checkpointTimeLapField"
        value: root.settings["lap"] ?? "1"
        running: root.controller.running
        minimum: 1
        maximum: 4294967295
        onEdited: value => root.controller.setEvaluationTargetSetting("lap", value)
    }
    SettingTextField {
        label: qsTr("Map slot (-1 = any)")
        helpId: "checkpoint-time.checkpointSlot"
        fieldObjectName: "checkpointTimeSlotField"
        value: root.settings["checkpointSlot"] ?? "-1"
        running: root.controller.running
        minimum: -1
        maximum: 4294967295
        onEdited: value => root.controller.setEvaluationTargetSetting("checkpointSlot", value)
    }
    SettingTextField {
        label: qsTr("Event index (0 = any)")
        helpId: "checkpoint-time.eventIndex"
        fieldObjectName: "checkpointTimeEventIndexField"
        value: root.settings["eventIndex"] ?? "0"
        running: root.controller.running
        minimum: 0
        maximum: 18446744073709551615
        onEdited: value => root.controller.setEvaluationTargetSetting("eventIndex", value)
    }
}
