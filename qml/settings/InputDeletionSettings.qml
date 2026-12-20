import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

// Removed inputs: random inputs of the window taken out, a card per input.
ColumnLayout {
    id: root
    objectName: "inputDeletionSettings"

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
        helpId: "input-deletion.steerEnabled"
        switchObjectName: "deletionSteeringSwitch"
        checked: (root.settings["steerEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked => root.updateSetting("steerEnabled", checked ? "true" : "false")

        SettingTextField {
            label: qsTr("Removed per attempt, up to")
            helpId: "input-deletion.steerMaxCount"
            value: root.settings["steerMaxCount"] ?? ""
            running: root.running
            minimum: 0
            onEdited: value => root.updateSetting("steerMaxCount", value)
        }
    }
    ChannelCard {
        title: qsTr("Accelerate")
        channelColor: ThemeControls.AppTheme.accent
        helpId: "input-deletion.accelerateEnabled"
        switchObjectName: "deletionAccelerateSwitch"
        checked: (root.settings["accelerateEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked => root.updateSetting("accelerateEnabled", checked ? "true" : "false")

        SettingTextField {
            label: qsTr("Removed per attempt, up to")
            helpId: "input-deletion.accelerateMaxCount"
            value: root.settings["accelerateMaxCount"] ?? ""
            running: root.running
            minimum: 0
            onEdited: value => root.updateSetting("accelerateMaxCount", value)
        }
    }
    ChannelCard {
        title: qsTr("Brake")
        channelColor: ThemeControls.AppTheme.error
        helpId: "input-deletion.brakeEnabled"
        switchObjectName: "deletionBrakeSwitch"
        checked: (root.settings["brakeEnabled"] ?? "false") === "true"
        running: root.running
        onToggled: checked => root.updateSetting("brakeEnabled", checked ? "true" : "false")

        SettingTextField {
            label: qsTr("Removed per attempt, up to")
            helpId: "input-deletion.brakeMaxCount"
            value: root.settings["brakeMaxCount"] ?? ""
            running: root.running
            minimum: 0
            onEdited: value => root.updateSetting("brakeMaxCount", value)
        }
    }

    SettingTextField {
        label: qsTr("Seed")
        helpId: "input-deletion.seed"
        value: root.settings["seed"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("seed", value)
    }
}
