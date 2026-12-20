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

    // set once its Loader drops these settings (another target picked, or
    // undo): a call queued before that must not touch the dropped list
    property bool dropped: false
    Component.onDestruction: dropped = true

    // The list follows targetOptions through its binding; a new list resets
    // its current entry, so the picked one is shown again after the change.
    function showSelectedTarget() {
        if (!controller || dropped)
            return
        targetSelector.currentIndex = selectedOptionIndex
    }

    onControllerChanged: Qt.callLater(showSelectedTarget)
    onTargetOptionsChanged: Qt.callLater(showSelectedTarget)
    onSelectedOptionIndexChanged: Qt.callLater(showSelectedTarget)

    RowLayout {
        Layout.fillWidth: true
        spacing: 6

        StyledComboBox {
            id: targetSelector

            objectName: "shapeTargetSelector"
            Layout.fillWidth: true
            model: root.targetOptions
            textRole: "name"
            currentIndex: root.selectedOptionIndex
            enabled: !root.controller.running
                     && !root.controller.customVolumeDrawing
            onActivated: index => {
                const option = root.targetOptions[index]
                // Cuboids and polygon volumes are judged the same way.
                const measure = root.measure
                if (option.kind === "custom") {
                    root.controller.customVolumeTargets.selectTarget(
                        option.index)
                    root.controller.evaluationTargetId =
                        "custom-volume-entry-time"
                } else {
                    root.controller.cuboidTargets.selectTarget(option.index)
                    root.controller.evaluationTargetId = "volume-entry-time"
                }
                if (root.measure !== measure)
                    root.controller.setEvaluationTargetSetting("measure",
                                                               measure)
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
