import QtQuick
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// Input changes: inputs the run already has in the window, moved and given
// new values.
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

    property alias voiceTimeWindow: voiceWindow
    TimeWindowSettings {
        id: voiceWindow
        chainController: root.chainController
        chainKey: root.windowChainKey
        viewer: root.viewer
        settings: root.settings
        updateSetting: root.updateSetting
        running: root.running
        helpId: "pass.window"
    }

    RangeRow {
        label: qsTr("Changed per attempt")
        helpId: "existing-event-perturbation.minCount"
        lowValue: root.settings["minCount"] ?? ""
        highValue: root.settings["maxCount"] ?? ""
        running: root.running
        minimum: 0
        onLowEdited: value => root.updateSetting("minCount", value)
        onHighEdited: value => root.updateSetting("maxCount", value)
    }
    DurationField {
        label: qsTr("Moved by up to")
        helpId: "existing-event-perturbation.maxTimeShiftMs"
        value: root.settings["maxTimeShiftMs"] ?? ""
        running: root.running
        dragStep: 10
        minimum: 0
        onEdited: value => root.updateSetting("maxTimeShiftMs", value)
    }
    ChoiceStrip {
        stripObjectName: "perturbationSteeringModeCombo"
        label: qsTr("Steering")
        helpId: "existing-event-perturbation.steerMode"
        options: [
            { label: qsTr("Change by"), value: "delta" },
            { label: qsTr("Set to"), value: "absolute" }
        ]
        value: root.settings["steerMode"] ?? "delta"
        running: root.running
        onSelected: value => root.updateSetting("steerMode", value)
    }
    RangeRow {
        visible: (root.settings["steerMode"] ?? "delta") !== "absolute"
        label: qsTr("Change by")
        helpId: "existing-event-perturbation.steerDeltaMin"
        lowObjectName: "perturbationDeltaMinimumField"
        highObjectName: "perturbationDeltaMaximumField"
        lowValue: SteeringDisplay.displayValue(root.settings["steerDeltaMin"] ?? "", SteeringDisplay.unit)
        highValue: SteeringDisplay.displayValue(root.settings["steerDeltaMax"] ?? "", SteeringDisplay.unit)
        running: root.running
        integer: SteeringDisplay.nativeUnits
        decimals: SteeringDisplay.nativeUnits ? 0 : 3
        dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
        minimum: SteeringDisplay.nativeUnits ? -131072 : -2
        maximum: SteeringDisplay.nativeUnits ? 131072 : 2
        onLowEdited: value => root.updateSetting("steerDeltaMin", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
        onHighEdited: value => root.updateSetting("steerDeltaMax", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    RangeRow {
        visible: (root.settings["steerMode"] ?? "delta") === "absolute"
        label: qsTr("Set to")
        helpId: "existing-event-perturbation.steerAbsoluteMin"
        lowObjectName: "perturbationAbsoluteMinimumField"
        highObjectName: "perturbationAbsoluteMaximumField"
        lowValue: SteeringDisplay.displayValue(root.settings["steerAbsoluteMin"] ?? "", SteeringDisplay.unit)
        highValue: SteeringDisplay.displayValue(root.settings["steerAbsoluteMax"] ?? "", SteeringDisplay.unit)
        running: root.running
        integer: SteeringDisplay.nativeUnits
        decimals: SteeringDisplay.nativeUnits ? 0 : 3
        dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
        minimum: SteeringDisplay.nativeUnits ? -65536 : -1
        maximum: SteeringDisplay.nativeUnits ? 65536 : 1
        onLowEdited: value => root.updateSetting("steerAbsoluteMin", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
        onHighEdited: value => root.updateSetting("steerAbsoluteMax", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingSwitch {
        label: qsTr("Also flips accelerate")
        helpId: "existing-event-perturbation.toggleAccelerate"
        checked: (root.settings["toggleAccelerate"] ?? "false") === "true"
        running: root.running
        onToggled: checked =>
            root.updateSetting("toggleAccelerate", checked ? "true" : "false")
    }
    SettingSwitch {
        label: qsTr("Also flips brake")
        helpId: "existing-event-perturbation.toggleBrake"
        checked: (root.settings["toggleBrake"] ?? "false") === "true"
        running: root.running
        onToggled: checked =>
            root.updateSetting("toggleBrake", checked ? "true" : "false")
    }

    SettingTextField {
        label: qsTr("Seed")
        helpId: "existing-event-perturbation.seed"
        value: root.settings["seed"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("seed", value)
    }
}
