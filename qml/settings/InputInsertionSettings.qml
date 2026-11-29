import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

ColumnLayout {
    id: root
    objectName: "inputInsertionSettings"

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
        helpId: "input-insertion.seed"
        value: root.settings["seed"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("seed", value)
    }

    Label { text: qsTr("Steering"); font.weight: Font.Medium }
    SettingSwitch {
        helpId: "input-insertion.steerEnabled"
        label: qsTr("Enable steering insertion")
        checked: (root.settings["steerEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked =>
            root.updateSetting("steerEnabled", checked ? "true" : "false")
    }
    SettingCombo {
        comboObjectName: "insertionSteeringModeCombo"
        label: qsTr("Steering value mode")
        helpId: "input-insertion.steerMode"
        options: [
            { label: qsTr("Change by"), value: "offset" },
            { label: qsTr("Set to"), value: "absolute" }
        ]
        value: root.settings["steerMode"] ?? "offset"
        running: root.running
        onSelected: value => root.updateSetting("steerMode", value)
    }
    SettingTextField {
        label: qsTr("Minimum steering insertions")
        helpId: "input-insertion.steerMinCount"
        value: root.settings["steerMinCount"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("steerMinCount", value)
    }
    SettingTextField {
        label: qsTr("Maximum steering insertions")
        helpId: "input-insertion.steerMaxCount"
        value: root.settings["steerMaxCount"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("steerMaxCount", value)
    }
    DurationField {
        label: qsTr("Maximum steering hold")
        helpId: "input-insertion.steerMaxHoldMs"
        value: root.settings["steerMaxHoldMs"] ?? ""
        running: root.running
        dragStep: 10
        minimum: 0
        onEdited: value => root.updateSetting("steerMaxHoldMs", value)
    }
    SettingSlider {
        sliderObjectName: "insertionAbsoluteMinimumSlider"
        label: qsTr("Lowest steering value")
        helpId: "input-insertion.steerAbsoluteMin"
        value: SteeringDisplay.displayValue(root.settings["steerAbsoluteMin"] ?? "", SteeringDisplay.unit)
        running: root.running
        from: SteeringDisplay.nativeUnits ? -65536 : -1
        to: SteeringDisplay.nativeUnits ? 65536 : 1
        stepSize: SteeringDisplay.nativeUnits ? 1 : 0.01
        decimals: SteeringDisplay.nativeUnits ? 0 : 2
        onEdited: value => root.updateSetting("steerAbsoluteMin", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingSlider {
        sliderObjectName: "insertionAbsoluteMaximumSlider"
        label: qsTr("Highest steering value")
        helpId: "input-insertion.steerAbsoluteMax"
        value: SteeringDisplay.displayValue(root.settings["steerAbsoluteMax"] ?? "", SteeringDisplay.unit)
        running: root.running
        from: SteeringDisplay.nativeUnits ? -65536 : -1
        to: SteeringDisplay.nativeUnits ? 65536 : 1
        stepSize: SteeringDisplay.nativeUnits ? 1 : 0.01
        decimals: SteeringDisplay.nativeUnits ? 0 : 2
        onEdited: value => root.updateSetting("steerAbsoluteMax", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingTextField {
        label: qsTr("Smallest steering change")
        helpId: "input-insertion.steerOffsetMin"
        value: SteeringDisplay.displayValue(root.settings["steerOffsetMin"] ?? "", SteeringDisplay.unit)
        running: root.running
        integer: SteeringDisplay.nativeUnits
        decimals: SteeringDisplay.nativeUnits ? 0 : 3
        dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
        minimum: SteeringDisplay.nativeUnits ? -65536 : -1
        maximum: SteeringDisplay.nativeUnits ? 65536 : 1
        onEdited: value => root.updateSetting("steerOffsetMin", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingTextField {
        label: qsTr("Largest steering change")
        helpId: "input-insertion.steerOffsetMax"
        value: SteeringDisplay.displayValue(root.settings["steerOffsetMax"] ?? "", SteeringDisplay.unit)
        running: root.running
        integer: SteeringDisplay.nativeUnits
        decimals: SteeringDisplay.nativeUnits ? 0 : 3
        dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
        minimum: SteeringDisplay.nativeUnits ? -65536 : -1
        maximum: SteeringDisplay.nativeUnits ? 65536 : 1
        onEdited: value => root.updateSetting("steerOffsetMax", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }

    Label { text: qsTr("Accelerate"); font.weight: Font.Medium }
    SettingSwitch {
        helpId: "input-insertion.accelerateEnabled"
        label: qsTr("Enable accelerate insertion")
        checked: (root.settings["accelerateEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked =>
            root.updateSetting("accelerateEnabled", checked ? "true" : "false")
    }
    SettingTextField {
        label: qsTr("Minimum accelerate insertions")
        helpId: "input-insertion.accelerateMinCount"
        value: root.settings["accelerateMinCount"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("accelerateMinCount", value)
    }
    SettingTextField {
        label: qsTr("Maximum accelerate insertions")
        helpId: "input-insertion.accelerateMaxCount"
        value: root.settings["accelerateMaxCount"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("accelerateMaxCount", value)
    }
    DurationField {
        label: qsTr("Maximum accelerate hold")
        helpId: "input-insertion.accelerateMaxHoldMs"
        value: root.settings["accelerateMaxHoldMs"] ?? ""
        running: root.running
        dragStep: 10
        minimum: 0
        onEdited: value => root.updateSetting("accelerateMaxHoldMs", value)
    }

    Label { text: qsTr("Brake"); font.weight: Font.Medium }
    SettingSwitch {
        helpId: "input-insertion.brakeEnabled"
        label: qsTr("Enable brake insertion")
        checked: (root.settings["brakeEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked =>
            root.updateSetting("brakeEnabled", checked ? "true" : "false")
    }
    SettingTextField {
        label: qsTr("Minimum brake insertions")
        helpId: "input-insertion.brakeMinCount"
        value: root.settings["brakeMinCount"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("brakeMinCount", value)
    }
    SettingTextField {
        label: qsTr("Maximum brake insertions")
        helpId: "input-insertion.brakeMaxCount"
        value: root.settings["brakeMaxCount"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("brakeMaxCount", value)
    }
    DurationField {
        label: qsTr("Maximum brake hold")
        helpId: "input-insertion.brakeMaxHoldMs"
        value: root.settings["brakeMaxHoldMs"] ?? ""
        running: root.running
        dragStep: 10
        minimum: 0
        onEdited: value => root.updateSetting("brakeMaxHoldMs", value)
    }
}
