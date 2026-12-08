import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0
import "settings"

// What a tab searches on (SearchController.searchDevices): a row a device,
// ticked to use; a row opens on its settings, one at a time.
ColumnLayout {
    id: root

    property var controller: null
    // the row open on its settings ("" none)
    property string openId: ""

    spacing: 4

    Label {
        objectName: "searchDevicesTitle"
        property string helpId: "search.devices"
        text: qsTr("Devices")
        font.weight: Font.Medium
    }

    Repeater {
        // (rows stay while their devices change: a field being typed in keeps the keyboard)
        model: root.controller ? root.controller.searchDeviceRows : []

        delegate: ColumnLayout {
            id: row

            required property int index
            required property string modelData
            readonly property var device: root.controller.searchDevices[index] ?? ({})
            readonly property string deviceId: modelData
            readonly property bool open: root.openId === deviceId
            readonly property bool gpu: deviceId === "cuda" || deviceId === "hip"
            readonly property bool running: root.controller.running

            objectName: "searchDevice_" + deviceId
            Layout.fillWidth: true
            spacing: 2

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                ThemedCheckBox {
                    objectName: "searchDeviceCheck_" + row.deviceId
                    property string helpId: "search.devices"
                    checked: row.device.used
                    enabled: !row.running
                    onToggled: root.controller.setDeviceUsed(row.deviceId, checked)
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0

                    Label {
                        objectName: "searchDeviceName_" + row.deviceId
                        Layout.fillWidth: true
                        text: row.device.name
                        elide: Text.ElideRight
                        color: row.device.available ? AppTheme.text : AppTheme.textMuted
                    }

                    Label {
                        objectName: "searchDeviceSummary_" + row.deviceId
                        Layout.fillWidth: true
                        text: row.device.summary
                        elide: Text.ElideRight
                        color: AppTheme.textMuted
                        font.pixelSize: 11
                    }
                }

                Label {
                    objectName: "searchDeviceSpeed_" + row.deviceId
                    visible: text.length > 0
                    text: root.controller.deviceSpeeds[row.deviceId] ?? ""
                    color: AppTheme.textMuted
                    font.pixelSize: 11
                }

                ThemedIconButton {
                    objectName: "searchDeviceSettings_" + row.deviceId
                    width: 22
                    height: 22
                    icon.source: row.open ? "qrc:/icons/chevron-down.svg" : "qrc:/icons/chevron-right.svg"
                    icon.width: 13
                    icon.height: 13
                    background: Item {}
                    ToolTip.visible: hovered
                    ToolTip.text: row.open ? qsTr("Hide its settings") : qsTr("Its settings")
                    onClicked: root.openId = row.open ? "" : row.deviceId
                }
            }

            Label {
                objectName: "searchDeviceShared_" + row.deviceId
                Layout.fillWidth: true
                Layout.leftMargin: 28
                visible: text.length > 0
                text: (row.device.sharedWith ?? "").length > 0
                      ? qsTr("Also searching in %1: the searches share it").arg(row.device.sharedWith) : ""
                wrapMode: Text.WordWrap
                color: AppTheme.textMuted
                font.pixelSize: 11
            }

            Label {
                objectName: "searchDeviceReason_" + row.deviceId
                Layout.fillWidth: true
                Layout.leftMargin: 28
                visible: !row.device.available && text.length > 0
                text: row.device.reason
                wrapMode: Text.WordWrap
                color: AppTheme.warning
                font.pixelSize: 11
            }

            ColumnLayout {
                objectName: "searchDeviceOptions_" + row.deviceId
                Layout.fillWidth: true
                Layout.leftMargin: 28
                Layout.bottomMargin: 6
                visible: row.open
                spacing: 6

                SettingCombo {
                    visible: row.deviceId === "cpu"
                    comboObjectName: "cpuEngineCombo"
                    label: qsTr("Physics engine")
                    helpId: "search.cpuEngine"
                    options: [
                        { label: qsTr("Optimized"), value: "optimized" },
                        { label: qsTr("Reference"), value: "reference" }
                    ]
                    value: root.controller.cpuReference ? "reference" : "optimized"
                    running: row.running
                    onSelected: value => root.controller.cpuReference = value === "reference"
                }

                SettingTextField {
                    objectName: "cpuWorkerSettings"
                    visible: row.deviceId === "cpu" && !root.controller.cpuReference
                    fieldObjectName: "cpuWorkerCountField"
                    label: qsTr("Worker threads")
                    helpId: "search.cpuThreads"
                    value: Preferences.cpuWorkerCount
                    running: row.running
                    minimum: 1
                    maximum: 256
                    onEdited: value => Preferences.cpuWorkerCount = value
                }

                Label {
                    Layout.fillWidth: true
                    visible: row.deviceId === "cpu" && !root.controller.cpuReference && text.length > 0
                    text: Preferences.cpuWorkerWarning
                    color: AppTheme.warning
                    wrapMode: Text.WordWrap
                    font.pixelSize: 11
                }

                ThemedCheckBox {
                    objectName: row.deviceId + "CalibrationCheckBox"
                    property string helpId: row.deviceId === "hip" ? "search.hipBatch" : "search.cudaBatch"
                    visible: row.gpu
                    text: qsTr("Choose the number of attempts at once (calibrate)")
                    checked: row.deviceId === "hip" ? Preferences.hipCalibrationEnabled
                                                    : Preferences.cudaCalibrationEnabled
                    enabled: !row.running
                    onToggled: {
                        if (row.deviceId === "hip") Preferences.hipCalibrationEnabled = checked
                        else Preferences.cudaCalibrationEnabled = checked
                    }
                }

                SettingTextField {
                    objectName: row.deviceId + "ParallelSampleSettings"
                    visible: row.gpu
                    enabled: !(row.deviceId === "hip" ? Preferences.hipCalibrationEnabled
                                                      : Preferences.cudaCalibrationEnabled)
                    fieldObjectName: row.deviceId + "ParallelSampleCountField"
                    label: qsTr("Attempts at once")
                    helpId: row.deviceId === "hip" ? "search.hipBatch" : "search.cudaBatch"
                    value: row.deviceId === "hip" ? Preferences.hipParallelSampleCount
                                                  : Preferences.cudaParallelSampleCount
                    running: row.running
                    minimum: 1
                    onEdited: value => {
                        if (row.deviceId === "hip") Preferences.hipParallelSampleCount = value
                        else Preferences.cudaParallelSampleCount = value
                    }
                }

                Label {
                    objectName: "remoteDevicesNote"
                    Layout.fillWidth: true
                    visible: row.deviceId === "remote"
                    text: qsTr("Which of them search, and what they lend, is chosen under Edit > Preferences > Remote.")
                    wrapMode: Text.WordWrap
                    color: AppTheme.textMuted
                    font.pixelSize: 11
                }
            }
        }
    }
}
