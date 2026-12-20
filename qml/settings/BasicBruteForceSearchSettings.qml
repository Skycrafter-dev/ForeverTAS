import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: root

    objectName: "basicBruteForceSearchSettings"
    property var controller
    readonly property var settings: controller.searchAlgorithmSettings
    readonly property Item voiceBuildOnBestControl: buildOnBest.voiceControl

    Layout.fillWidth: true

    SettingSwitch {
        id: buildOnBest
        objectName: "autoPromoteBestSwitch"
        label: qsTr("Build on each new best")

        helpId: "basic-brute-force.autoPromoteBest"
        checked: root.settings["autoPromoteBest"] === "true"
        running: root.controller.running
        onToggled: checked =>
            root.controller.setSearchAlgorithmSetting(
                "autoPromoteBest", checked ? "true" : "false")
    }
}
