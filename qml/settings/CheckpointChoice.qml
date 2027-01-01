import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// Which checkpoint (or the finish) a target is about, shared by Checkpoint
// time and Distance: the map's checkpoints and the finish as one click
// each, with the time the shown run reaches them (the ones it doesn't reach
// too, to the end of the lap it is in); the checkpoint's number and lap; the
// map slot and which passage under More (any, unless set).
ColumnLayout {
    id: root

    property var controller
    property var viewer
    property var settings: ({})
    // "checkpoint-time" or "distance-target": its defaults and help
    property string componentId
    // the fields' object names start with it ("checkpointTime", "distance")
    property string namePrefix
    // the finish offered too (Distance; Checkpoint time shows it only for a
    // setup already set to it: Finish time is the finish's own target)
    property bool finishChoice: true
    readonly property bool running: controller.running
    readonly property bool finish: settings["eventType"] === "finish"
    readonly property bool anySlot: (settings["checkpointSlot"] ?? "-1") === "-1"
    readonly property bool anyPassage: (settings["eventIndex"] ?? "0") === "0"
    readonly property var choices: viewer ? viewer.checkpointChoices : [{ label: qsTr("Finish"), timeMs: -1, finish: true,
                                                                       index: 0, lap: 1, laps: 1 }]
    readonly property int laps: choices.length > 0 ? choices[0].laps : 1

    Layout.fillWidth: true
    spacing: 8

    Flow {
        objectName: root.namePrefix + "EventTypeField"
        Layout.fillWidth: true
        spacing: 4

        Repeater {
            model: root.choices
            delegate: ThemeControls.ThemedButton {
                required property var modelData
                objectName: root.namePrefix + "Choice_" + (modelData.finish ? "finish" : modelData.index + "_" + modelData.lap)
                visible: !modelData.finish || root.finishChoice || root.finish
                readonly property bool chosen: modelData.finish
                    ? root.finish
                    : !root.finish && String(root.settings["checkpointIndex"] ?? "1") === String(modelData.index)
                      && String(root.settings["lap"] ?? "1") === String(modelData.lap)
                implicitHeight: 28
                leftPadding: 9
                rightPadding: 9
                topPadding: 2
                bottomPadding: 2
                font.pixelSize: 12
                text: modelData.timeMs >= 0
                      ? modelData.label + "  " + DurationDisplay.text(modelData.timeMs, DurationDisplay.unit)
                      : modelData.label
                highlighted: chosen
                enabled: !root.running
                ToolTip.visible: hovered
                ToolTip.delay: 500
                ToolTip.text: modelData.timeMs >= 0
                              ? qsTr("The shown run reaches it at %1").arg(DurationDisplay.text(modelData.timeMs, DurationDisplay.unit))
                              : qsTr("The shown run doesn't reach it")
                onClicked: {
                    root.controller.setEvaluationTargetSetting("eventType", modelData.finish ? "finish" : "checkpoint")
                    if (!modelData.finish) {
                        root.controller.setEvaluationTargetSetting("checkpointIndex", String(modelData.index))
                        root.controller.setEvaluationTargetSetting("lap", String(modelData.lap))
                    }
                }
            }
        }
    }
    Label {
        Layout.fillWidth: true
        visible: root.choices.length === 1 && !Density.compact
        text: root.viewer && root.viewer.loaded
              ? qsTr("This map has no checkpoints.")
              : qsTr("Load a map to pick one of its checkpoints, or type its number below.")
        color: ThemeControls.AppTheme.textFaint
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }
    SettingTextField {
        label: qsTr("Checkpoint number")
        helpId: root.componentId + ".checkpointIndex"
        fieldObjectName: root.namePrefix + "NumberField"
        visible: !root.finish
        value: root.settings["checkpointIndex"] ?? "1"
        running: root.running
        minimum: 1
        maximum: 4294967295
        onEdited: value => root.controller.setEvaluationTargetSetting("checkpointIndex", value)
    }
    SettingTextField {
        helpId: root.componentId + ".lap"
        label: qsTr("Lap")
        fieldObjectName: root.namePrefix + "LapField"
        visible: root.laps > 1 || String(root.settings["lap"] ?? "1") !== "1"
        value: root.settings["lap"] ?? "1"
        running: root.running
        minimum: 1
        maximum: 4294967295
        onEdited: value => root.controller.setEvaluationTargetSetting("lap", value)
    }

    MoreFold {
        foldObjectName: root.namePrefix + "More"
        summary: root.controller.changedSettings(root.componentId, root.settings ?? ({}),
                                                 ["checkpointSlot", "eventIndex"],
                                                 { checkpointSlot: qsTr("map slot"),
                                                   eventIndex: qsTr("passage") })

        ChoiceStrip {
            visible: !root.finish
            helpId: root.componentId + ".checkpointSlot"
            stripObjectName: root.namePrefix + "SlotChoice"
            label: qsTr("Map slot")
            options: [{ label: qsTr("Any"), value: "any" }, { label: qsTr("One"), value: "one" }]
            value: root.anySlot ? "any" : "one"
            running: root.running
            onSelected: value => root.controller.setEvaluationTargetSetting(
                            "checkpointSlot", value === "any" ? "-1" : "0")
        }
        SettingTextField {
            label: qsTr("Slot")
            helpId: root.componentId + ".checkpointSlot"
            fieldObjectName: root.namePrefix + "SlotField"
            visible: !root.finish && !root.anySlot
            value: root.settings["checkpointSlot"] ?? "-1"
            running: root.running
            minimum: -1
            maximum: 4294967295
            onEdited: value => root.controller.setEvaluationTargetSetting("checkpointSlot", value)
        }
        ChoiceStrip {
            helpId: root.componentId + ".eventIndex"
            stripObjectName: root.namePrefix + "PassageChoice"
            label: qsTr("Passage")
            options: [{ label: qsTr("Any"), value: "any" }, { label: qsTr("Number"), value: "number" }]
            value: root.anyPassage ? "any" : "number"
            running: root.running
            onSelected: value => root.controller.setEvaluationTargetSetting(
                            "eventIndex", value === "any" ? "0" : "1")
        }
        SettingTextField {
            label: qsTr("Passage number")
            helpId: root.componentId + ".eventIndex"
            fieldObjectName: root.namePrefix + "EventIndexField"
            visible: !root.anyPassage
            value: root.settings["eventIndex"] ?? "0"
            running: root.running
            minimum: 0
            maximum: 18446744073709551615
            onEdited: value => root.controller.setEvaluationTargetSetting("eventIndex", value)
        }
    }
}
