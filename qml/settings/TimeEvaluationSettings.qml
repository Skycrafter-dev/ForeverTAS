import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0
import QtQuick.Layouts
import ".." as ThemeControls

ColumnLayout {
    id: root
    objectName: "timeEvaluationSettings"
    property var controller
    property var viewer
    readonly property var settings: controller.evaluationTargetSettings

    Layout.fillWidth: true
    spacing: 8

    Label {
        Layout.fillWidth: true
        visible: !Density.compact
        text: qsTr("Finds the first moment when all your Conditions are true, "
                   + "then makes that moment happen as early or as late as "
                   + "possible. Set them in the Conditions panel.")
        color: ThemeControls.AppTheme.textMuted
        wrapMode: Text.WordWrap
        font.pixelSize: 12
    }

    ChoiceStrip {
        helpId: "time.goal"
        stripObjectName: "timeGoalCombo"
        label: qsTr("Goal")
        options: [
            { label: qsTr("Earliest"), value: "earliest" },
            { label: qsTr("Latest"), value: "latest" }
        ]
        value: root.settings["goal"] ?? "earliest"
        running: root.controller.running
        onSelected: value => root.controller.setEvaluationTargetSetting("goal", value)
    }

    TimeWindowSettings {
        chainController: root.controller
        chainKey: "target"
        settings: root.settings
        updateSetting: (key, value) => root.controller.setEvaluationTargetSetting(key, value)
        running: root.controller.running
        viewer: root.viewer
    }

    Label {
        objectName: "timeNeedsConditionsHint"
        Layout.fillWidth: true
        visible: root.controller.conditionRules.trim().length === 0
                 && !root.controller.antiTriggers.some(row => row.enabled)
        text: qsTr("No conditions yet. Add at least one in the Conditions panel, "
                   + "for example car.cps >= 2.")
        color: ThemeControls.AppTheme.warning
        wrapMode: Text.WordWrap
        font.pixelSize: 12
    }
}
