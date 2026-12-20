import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Checkpoint time: when the run reaches a checkpoint (Finish time is the
// finish's own target).
ColumnLayout {
    id: root
    objectName: "checkpointTimeEvaluationSettings"
    property var controller
    property var viewer
    readonly property var settings: controller.evaluationTargetSettings
    Layout.fillWidth: true
    spacing: 8

    CheckpointChoice {
        controller: root.controller
        viewer: root.viewer
        settings: root.settings
        componentId: "checkpoint-time"
        namePrefix: "checkpointTime"
        finishChoice: false
    }
}
