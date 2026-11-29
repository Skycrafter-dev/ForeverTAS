import QtQuick
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// Global time unit preference; every simulation-time field follows it.
SettingCombo {
    label: qsTr("Time units")
    comboObjectName: "timeUnitsPreference"
    options: [ { label: qsTr("Milliseconds"), value: "ms" },
               { label: qsTr("Seconds"), value: "seconds" },
               { label: qsTr("Clock"), value: "clock" } ]
    value: DurationDisplay.unit
    onSelected: value => DurationDisplay.unit = value
}
