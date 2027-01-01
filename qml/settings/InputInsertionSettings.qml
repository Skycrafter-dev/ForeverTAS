import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// Added inputs: new steering, accelerate or brake inputs at random times in
// the window, a card per input.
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
    ChannelCard {
        title: qsTr("Steering")
        channelColor: ThemeControls.AppTheme.info
        helpId: "input-insertion.steerEnabled"
        switchObjectName: "insertionSteeringSwitch"
        checked: (root.settings["steerEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked => root.updateSetting("steerEnabled", checked ? "true" : "false")

        RangeRow {
            label: qsTr("Added per attempt")
            helpId: "input-insertion.steerMinCount"
            lowValue: root.settings["steerMinCount"] ?? ""
            highValue: root.settings["steerMaxCount"] ?? ""
            running: root.running
            minimum: 0
            maximum: 10000
            onLowEdited: value => root.updateSetting("steerMinCount", value)
            onHighEdited: value => root.updateSetting("steerMaxCount", value)
        }
        DurationField {
            label: qsTr("Held at least")
            fieldObjectName: "steeringInsertionMinimumHoldField"
            helpId: "input-insertion.steerMinHoldMs"
            value: root.settings["steerMinHoldMs"] ?? "0"
            running: root.running
            minimum: 0
            onEdited: value => root.updateSetting("steerMinHoldMs", value)
        }
        DurationField {
            label: qsTr("Held up to")
            fieldObjectName: "steeringInsertionMaximumHoldField"
            helpId: "input-insertion.steerMaxHoldMs"
            value: root.settings["steerMaxHoldMs"] ?? ""
            running: root.running
            dragStep: 10
            minimum: 0
            onEdited: value => root.updateSetting("steerMaxHoldMs", value)
        }
        ChoiceStrip {
            stripObjectName: "insertionSteeringModeCombo"
            label: qsTr("Value")
            helpId: "input-insertion.steerMode"
            options: [
                { label: qsTr("Change by"), value: "offset" },
                { label: qsTr("Set to"), value: "absolute" }
            ]
            value: root.settings["steerMode"] ?? "offset"
            running: root.running
            onSelected: value => root.updateSetting("steerMode", value)
        }
        RangeRow {
            visible: (root.settings["steerMode"] ?? "offset") !== "absolute"
            label: qsTr("Change by")
            helpId: "input-insertion.steerOffsetMin"
            lowValue: SteeringDisplay.displayValue(root.settings["steerOffsetMin"] ?? "", SteeringDisplay.unit)
            highValue: SteeringDisplay.displayValue(root.settings["steerOffsetMax"] ?? "", SteeringDisplay.unit)
            running: root.running
            integer: SteeringDisplay.nativeUnits
            decimals: SteeringDisplay.nativeUnits ? 0 : 3
            dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
            minimum: SteeringDisplay.nativeUnits ? -131072 : -2
            maximum: SteeringDisplay.nativeUnits ? 131072 : 2
            onLowEdited: value => root.updateSetting("steerOffsetMin", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
            onHighEdited: value => root.updateSetting("steerOffsetMax", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
        }
        RangeRow {
            visible: (root.settings["steerMode"] ?? "offset") === "absolute"
            label: qsTr("Set to")
            helpId: "input-insertion.steerAbsoluteMin"
            lowObjectName: "insertionAbsoluteMinimumField"
            highObjectName: "insertionAbsoluteMaximumField"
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
    }
    ChannelCard {
        title: qsTr("Accelerate")
        channelColor: ThemeControls.AppTheme.accent
        helpId: "input-insertion.accelerateEnabled"
        switchObjectName: "insertionAccelerateSwitch"
        checked: (root.settings["accelerateEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked => root.updateSetting("accelerateEnabled", checked ? "true" : "false")

        RangeRow {
            label: qsTr("Added per attempt")
            helpId: "input-insertion.accelerateMinCount"
            lowValue: root.settings["accelerateMinCount"] ?? ""
            highValue: root.settings["accelerateMaxCount"] ?? ""
            running: root.running
            minimum: 0
            maximum: 10000
            onLowEdited: value => root.updateSetting("accelerateMinCount", value)
            onHighEdited: value => root.updateSetting("accelerateMaxCount", value)
        }
        DurationField {
            label: qsTr("Held up to")
            helpId: "input-insertion.accelerateMaxHoldMs"
            value: root.settings["accelerateMaxHoldMs"] ?? ""
            running: root.running
            dragStep: 10
            minimum: 0
            onEdited: value => root.updateSetting("accelerateMaxHoldMs", value)
        }
    }
    ChannelCard {
        title: qsTr("Brake")
        channelColor: ThemeControls.AppTheme.error
        helpId: "input-insertion.brakeEnabled"
        switchObjectName: "insertionBrakeSwitch"
        checked: (root.settings["brakeEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked => root.updateSetting("brakeEnabled", checked ? "true" : "false")

        RangeRow {
            label: qsTr("Added per attempt")
            helpId: "input-insertion.brakeMinCount"
            lowValue: root.settings["brakeMinCount"] ?? ""
            highValue: root.settings["brakeMaxCount"] ?? ""
            running: root.running
            minimum: 0
            maximum: 10000
            onLowEdited: value => root.updateSetting("brakeMinCount", value)
            onHighEdited: value => root.updateSetting("brakeMaxCount", value)
        }
        DurationField {
            label: qsTr("Held up to")
            helpId: "input-insertion.brakeMaxHoldMs"
            value: root.settings["brakeMaxHoldMs"] ?? ""
            running: root.running
            dragStep: 10
            minimum: 0
            onEdited: value => root.updateSetting("brakeMaxHoldMs", value)
        }
    }

    SettingTextField {
        label: qsTr("Seed")
        helpId: "input-insertion.seed"
        value: root.settings["seed"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("seed", value)
    }
}
