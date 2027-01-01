import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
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
    property bool pendingVoiceCpu: false
    function voiceCpuDevice() { return deviceRows.itemAt(controller.searchDeviceRows.indexOf("cpu")) }
    function voiceCpuDetail(threads) {
        const d=voiceCpuDevice()
        return d && d.open ? (threads?d.threadField:d.engineControl):null
    }
    function voiceDeviceRow(id) {
        return deviceRows.itemAt(controller.searchDeviceRows.indexOf(id))?.voiceCheck
    }
    function voiceCpuRow() { return voiceDeviceRow("cpu") }

    spacing: 4

    Label {
        objectName: "searchDevicesTitle"
        property string helpId: "search.devices"
        visible: false
        text: qsTr("Devices")
    }

    Repeater {
        id: deviceRows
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
            readonly property Item voiceCheck: deviceCheck.indicator
            readonly property alias detailDisclosure: optionsButton
            readonly property Item engineControl: cpuEngine.voiceControl
            readonly property Item threadField: cpuWorkers.voiceControl

            objectName: "searchDevice_" + deviceId
            Layout.fillWidth: true
            spacing: 2

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                ThemedCheckBox {
                    id: deviceCheck
                    objectName: "searchDeviceCheck_" + row.deviceId
                    property string helpId: "search.devices"
                    checked: root.pendingVoiceCpu ? row.deviceId === "cpu" : row.device.used
                    enabled: !row.running
                    onToggled: root.controller.setDeviceUsed(row.deviceId, checked)
                }

                IconImage {
                    source: "qrc:/icons/" + (row.gpu ? "gpu" : row.deviceId === "cpu" ? "cpu" : "network") + ".svg"
                    sourceSize: Qt.size(15, 15)
                    color: deviceCheck.checked ? AppTheme.accent : AppTheme.textFaint
                }
                Label {
                    objectName: "searchDeviceName_" + row.deviceId
                    Layout.fillWidth: true
                    text: root.pendingVoiceCpu && row.deviceId === "cpu"
                        ? qsTr("%1 · Optimized (pending)").arg(row.device.name) : row.device.name
                    elide: Text.ElideRight
                    color: row.device.available ? AppTheme.text : AppTheme.textMuted
                    HoverHandler { id: nameHover }
                    ToolTip.visible: nameHover.hovered && (row.device.summary ?? "").length > 0
                    ToolTip.text: row.device.summary ?? ""
                }
                Label {
                    objectName: "searchDeviceSummary_" + row.deviceId
                    visible: false
                    textFormat: Text.PlainText   // (names of other people's computers)
                    text: row.device.summary
                }

                Label {
                    objectName: "searchDeviceSpeed_" + row.deviceId
                    visible: text.length > 0
                    text: root.controller.deviceSpeeds[row.deviceId] ?? ""
                    color: AppTheme.textMuted
                    font.pixelSize: 11
                }

                ThemedIconButton {
                    id: optionsButton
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
                    id: cpuEngine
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
                    id: cpuWorkers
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
