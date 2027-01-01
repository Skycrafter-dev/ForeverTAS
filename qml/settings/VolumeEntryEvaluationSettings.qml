import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

ColumnLayout {
    id: root

    objectName: "volumeEntryEvaluationSettings"
    property var controller
    property var viewer
    property var viewport
    readonly property bool customActive:
        controller.evaluationTargetId === "custom-volume-entry-time"
    readonly property var activeModel:
        customActive ? controller.customVolumeTargets
                     : controller.cuboidTargets
    readonly property var selected: activeModel.selectedTarget
    readonly property string measure:
        controller.evaluationTargetSettings["measure"] ?? "time"
    readonly property var targetOptions: {
        let result = []
        const cuboids = controller.cuboidTargets.targets
        for (let index = 0; index < cuboids.length; ++index) {
            result.push({
                            "name": cuboids[index].name,
                            "kind": "cuboid",
                            "index": index
                        })
        }
        const customVolumes = controller.customVolumeTargets.targets
        for (let index = 0; index < customVolumes.length; ++index) {
            result.push({
                            "name": customVolumes[index].name,
                            "kind": "custom",
                            "index": index
                        })
        }
        return result
    }
    readonly property int selectedOptionIndex:
        customActive
        ? controller.cuboidTargets.count
          + controller.customVolumeTargets.selectedIndex
        : controller.cuboidTargets.selectedIndex
    spacing: 8

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        StyledComboBox {
            id: targetSelector

            objectName: "shapeTargetSelector"
            Layout.fillWidth: true
            model: root.targetOptions
            textRole: "name"
            selectedIndex: root.selectedOptionIndex
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
            onActivated: index => {
                const option = root.targetOptions[index]
                const controller = root.controller
                // Boxes and shapes are judged the same way: the measure stays
                // across the switch. (The panel's Loader may replace this item.)
                const measure = root.measure
                if (option.kind === "custom") {
                    controller.customVolumeTargets.selectTarget(option.index)
                    controller.evaluationTargetId = "custom-volume-entry-time"
                } else {
                    controller.cuboidTargets.selectTarget(option.index)
                    controller.evaluationTargetId = "volume-entry-time"
                }
                if (controller.evaluationTargetSettings["measure"] !== measure)
                    controller.setEvaluationTargetSetting("measure", measure)
            }
        }
        ThemeControls.ThemedButton {
            objectName: "editTargetTriggerButton"
            text: qsTr("Edit")
            checkable: true
            checked: root.controller.targetTriggerEditing
            enabled: !root.controller.running && root.targetOptions.length > 0
            onClicked: root.controller.editTargetTrigger(checked)
        }
    }

    // the chosen box or shape, edited here as in the Triggers panel
    Loader {
        Layout.fillWidth: true
        active: !!root.controller && root.controller.targetTriggerEditing === true
        visible: active
        sourceComponent: ThemeControls.TriggerShapeEditor {
            kind: root.controller.editedTriggerKind
            controller: root.controller
            viewer: root.viewer
            viewport: root.viewport
        }
    }

    ChoiceStrip {
        helpId: "volume-entry.measure"
        stripObjectName: "shapeMeasureCombo"
        wrapChoices: true
        label: qsTr("Measure")
        options: [
            { label: qsTr("Earliest entry"), value: "time" },
            { label: qsTr("Fastest entry"), value: "speed" }
        ]
        value: root.measure
        running: root.controller.running
        onSelected: value =>
            root.controller.setEvaluationTargetSetting("measure", value)
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        font.pixelSize: 12
        color: ThemeControls.AppTheme.textMuted
        visible: !root.controller.targetTriggerEditing
        text: qsTr("Edit changes the chosen one here; add more in the Triggers panel.")
    }
}
