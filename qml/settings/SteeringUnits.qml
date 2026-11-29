import QtQuick
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// Global steering unit preference; every steering field follows it.
SettingCombo {
    label: qsTr("Steering units")
    comboObjectName: "steeringUnitsPreference"
    options: [
        { label: qsTr("Normalized (±1)"), value: "normalized" },
        { label: qsTr("Native (±65536)"), value: "native" }
    ]
    value: SteeringDisplay.unit
    onSelected: value => SteeringDisplay.unit = value
}
