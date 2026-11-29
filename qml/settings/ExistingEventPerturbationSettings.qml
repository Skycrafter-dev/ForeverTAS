import QtQuick
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

ColumnLayout {
    id: root
    objectName: "existingEventPerturbationSettings"

    property var settings: ({})
    property var updateSetting
    property string windowChainKey: ""
    property var chainController: null
    property bool running: false
    property var viewer

    Layout.fillWidth: true
    spacing: 6

    TimeWindowSettings {
        chainController: root.chainController
        chainKey: root.windowChainKey
        viewer: root.viewer
        settings: root.settings
        updateSetting: root.updateSetting
        running: root.running
        helpId: "pass.window"
    }

    SettingTextField {
        label: qsTr("Seed")

        helpId: "existing-event-perturbation.seed"
        value: root.settings["seed"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("seed", value)
    }
    SettingTextField {
        label: qsTr("Minimum event count")
        helpId: "existing-event-perturbation.minCount"
        value: root.settings["minCount"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("minCount", value)
    }
    SettingTextField {
        label: qsTr("Maximum event count")
        helpId: "existing-event-perturbation.maxCount"
        value: root.settings["maxCount"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("maxCount", value)
    }
    DurationField {
        label: qsTr("Maximum timing shift")
        helpId: "existing-event-perturbation.maxTimeShiftMs"
        value: root.settings["maxTimeShiftMs"] ?? ""
        running: root.running
        dragStep: 10
        minimum: 0
        onEdited: value => root.updateSetting("maxTimeShiftMs", value)
    }
    SettingCombo {
        comboObjectName: "perturbationSteeringModeCombo"
        label: qsTr("Steering change")
        helpId: "existing-event-perturbation.steerMode"
        options: [
            { label: qsTr("Change by"), value: "delta" },
            { label: qsTr("Set to"), value: "absolute" }
        ]
        value: root.settings["steerMode"] ?? "delta"
        running: root.running
        onSelected: value => root.updateSetting("steerMode", value)
    }
    SettingTextField {
        label: qsTr("Smallest steering change")
        helpId: "existing-event-perturbation.steerDeltaMin"
        value: SteeringDisplay.displayValue(root.settings["steerDeltaMin"] ?? "", SteeringDisplay.unit)
        running: root.running
        integer: SteeringDisplay.nativeUnits
        decimals: SteeringDisplay.nativeUnits ? 0 : 3
        dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
        minimum: SteeringDisplay.nativeUnits ? -65536 : -1
        maximum: SteeringDisplay.nativeUnits ? 65536 : 1
        onEdited: value => root.updateSetting("steerDeltaMin", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingTextField {
        label: qsTr("Largest steering change")
        helpId: "existing-event-perturbation.steerDeltaMax"
        value: SteeringDisplay.displayValue(root.settings["steerDeltaMax"] ?? "", SteeringDisplay.unit)
        running: root.running
        integer: SteeringDisplay.nativeUnits
        decimals: SteeringDisplay.nativeUnits ? 0 : 3
        dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
        minimum: SteeringDisplay.nativeUnits ? -65536 : -1
        maximum: SteeringDisplay.nativeUnits ? 65536 : 1
        onEdited: value => root.updateSetting("steerDeltaMax", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingSlider {
        sliderObjectName: "perturbationAbsoluteMinimumSlider"
        label: qsTr("Lowest steering value")
        helpId: "existing-event-perturbation.steerAbsoluteMin"
        value: SteeringDisplay.displayValue(root.settings["steerAbsoluteMin"] ?? "", SteeringDisplay.unit)
        running: root.running
        from: SteeringDisplay.nativeUnits ? -65536 : -1
        to: SteeringDisplay.nativeUnits ? 65536 : 1
        stepSize: SteeringDisplay.nativeUnits ? 1 : 0.01
        decimals: SteeringDisplay.nativeUnits ? 0 : 2
        onEdited: value => root.updateSetting("steerAbsoluteMin", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingSlider {
        sliderObjectName: "perturbationAbsoluteMaximumSlider"
        label: qsTr("Highest steering value")
        helpId: "existing-event-perturbation.steerAbsoluteMax"
        value: SteeringDisplay.displayValue(root.settings["steerAbsoluteMax"] ?? "", SteeringDisplay.unit)
        running: root.running
        from: SteeringDisplay.nativeUnits ? -65536 : -1
        to: SteeringDisplay.nativeUnits ? 65536 : 1
        stepSize: SteeringDisplay.nativeUnits ? 1 : 0.01
        decimals: SteeringDisplay.nativeUnits ? 0 : 2
        onEdited: value => root.updateSetting("steerAbsoluteMax", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingSwitch {
        label: qsTr("Toggle accelerate events")
        helpId: "existing-event-perturbation.toggleAccelerate"
        checked: (root.settings["toggleAccelerate"] ?? "false") === "true"
        running: root.running
        onToggled: checked =>
            root.updateSetting("toggleAccelerate", checked ? "true" : "false")
    }
    SettingSwitch {
        label: qsTr("Toggle brake events")
        helpId: "existing-event-perturbation.toggleBrake"
        checked: (root.settings["toggleBrake"] ?? "false") === "true"
        running: root.running
        onToggled: checked =>
            root.updateSetting("toggleBrake", checked ? "true" : "false")
    }
}
