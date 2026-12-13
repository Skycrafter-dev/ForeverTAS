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

    function synchronizeTargetSelector() {
        if (!controller)
            return
        targetSelector.model = targetOptions
        targetSelector.currentIndex = selectedOptionIndex
    }

    onControllerChanged: Qt.callLater(synchronizeTargetSelector)
    onTargetOptionsChanged: Qt.callLater(synchronizeTargetSelector)
    onSelectedOptionIndexChanged: Qt.callLater(synchronizeTargetSelector)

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
    }

    SettingCombo {

        helpId: "volume-entry.measure"
        comboObjectName: "shapeMeasureCombo"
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
        text: qsTr("Add, move and shape boxes and shapes in the Triggers panel.")
    }
}
