import QtQuick
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

ColumnLayout {
    id: root
    objectName: "smoothSteeringSettings"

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
        helpId: "smooth-steering.seed"
        value: root.settings["seed"] ?? ""
        running: root.running
        minimum: 0
        onEdited: value => root.updateSetting("seed", value)
    }
    SettingTextField {
        label: qsTr("Deformation count")
        helpId: "smooth-steering.deformationCount"
        value: root.settings["deformationCount"] ?? ""
        running: root.running
        minimum: 1
        onEdited: value => root.updateSetting("deformationCount", value)
    }
    DurationField {
        label: qsTr("Radius")
        helpId: "smooth-steering.radiusMs"
        value: root.settings["radiusMs"] ?? ""
        running: root.running
        dragStep: 10
        minimum: 0
        onEdited: value => root.updateSetting("radiusMs", value)
    }
    SettingTextField {
        label: qsTr("Amplitude minimum")
        helpId: "smooth-steering.amplitudeMin"
        value: SteeringDisplay.displayValue(root.settings["amplitudeMin"] ?? "", SteeringDisplay.unit)
        running: root.running
        integer: SteeringDisplay.nativeUnits
        decimals: SteeringDisplay.nativeUnits ? 0 : 3
        dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
        minimum: SteeringDisplay.nativeUnits ? -65536 : -1
        maximum: SteeringDisplay.nativeUnits ? 65536 : 1
        onEdited: value => root.updateSetting("amplitudeMin", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
    SettingTextField {
        label: qsTr("Amplitude maximum")
        helpId: "smooth-steering.amplitudeMax"
        value: SteeringDisplay.displayValue(root.settings["amplitudeMax"] ?? "", SteeringDisplay.unit)
        running: root.running
        integer: SteeringDisplay.nativeUnits
        decimals: SteeringDisplay.nativeUnits ? 0 : 3
        dragStep: SteeringDisplay.nativeUnits ? 1 : 0.01
        minimum: SteeringDisplay.nativeUnits ? -65536 : -1
        maximum: SteeringDisplay.nativeUnits ? 65536 : 1
        onEdited: value => root.updateSetting("amplitudeMax", SteeringDisplay.storedValue(value, SteeringDisplay.unit))
    }
}
