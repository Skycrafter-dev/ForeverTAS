import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0
import QtQuick.Layouts
import ".." as ThemeControls

ColumnLayout {
    id: root

    objectName: "treeSearchSettings"
    property var controller
    readonly property var settings: controller.searchAlgorithmSettings
    // what is needed less often, under More
    property alias showAdvanced: treeMore.open

    function wholeNumber(key) {
        const parsed = parseInt(root.settings[key] ?? "", 10)
        return isNaN(parsed) ? -1 : parsed
    }

    readonly property int segmentCount: root.wholeNumber("segmentCount")
    readonly property int leafCount: root.wholeNumber("leafCount")
    readonly property int branchedSegmentCount:
        root.wholeNumber("branchedSegmentCount")
    readonly property int migrationSeconds:
        root.wholeNumber("migrationSeconds")
    readonly property bool keepOtherSegments:
        root.settings["unbranchedSegments"] === "keep"
    readonly property bool settingsValid:
        root.segmentCount >= 1 && root.segmentCount <= 20 &&
        root.branchedSegmentCount >= 0 &&
        root.branchedSegmentCount <= root.segmentCount &&
        root.migrationSeconds >= 0

    Layout.fillWidth: true
    spacing: 8

    SettingTextField {
        fieldObjectName: "treeSegmentCountField"
        label: qsTr("Segments")

        helpId: "tree.segmentCount"
        value: root.settings["segmentCount"] ?? ""
        running: root.controller.running
        minimum: 1
        maximum: 20
        onEdited: value =>
            root.controller.setSearchAlgorithmSetting("segmentCount", value)
    }

    ChoiceStrip {
        stripObjectName: "treeBranchedSegmentsChoice"
        label: qsTr("Changed per attempt")
        helpId: "tree.branchedSegmentCount"
        options: [{ label: qsTr("All"), value: "all" }, { label: qsTr("Up to"), value: "some" }]
        value: root.branchedSegmentCount === 0 ? "all" : "some"
        running: root.controller.running
        onSelected: value => root.controller.setSearchAlgorithmSetting(
                        "branchedSegmentCount",
                        value === "all" ? "0" : String(Math.max(1, Math.min(2, root.segmentCount))))
    }

    SettingTextField {
        fieldObjectName: "treeBranchedSegmentCountField"
        visible: root.branchedSegmentCount !== 0
        label: qsTr("Segments changed, up to")

        helpId: "tree.branchedSegmentCount"
        value: root.settings["branchedSegmentCount"] ?? ""
        running: root.controller.running
        minimum: 0
        maximum: 20
        onEdited: value =>
            root.controller.setSearchAlgorithmSetting(
                "branchedSegmentCount", value)
    }

    SettingSwitch {
        objectName: "treeAutoPromoteBestSwitch"
        label: qsTr("Build on each new best")

        helpId: "tree.autoPromoteBest"
        checked: root.settings["autoPromoteBest"] === "true"
        running: root.controller.running
        onToggled: checked =>
            root.controller.setSearchAlgorithmSetting(
                "autoPromoteBest", checked ? "true" : "false")
    }

    SettingTextField {
        fieldObjectName: "treeCollectAttemptsField"
        visible: root.settings["autoPromoteBest"] === "true"
        label: qsTr("Attempts before building on the best (0 = at once)")

        helpId: "tree.collectAttempts"
        value: root.settings["collectAttempts"] ?? ""
        running: root.controller.running
        minimum: 0
        maximum: 2000000000
        dragStep: 100
        onEdited: value =>
            root.controller.setSearchAlgorithmSetting(
                "collectAttempts", value)
    }

    Label {
        objectName: "treeSearchSummary"
        Layout.fillWidth: true
        visible: !Density.compact || !root.settingsValid
        text: {
            if (!root.settingsValid) {
                return qsTr("Use 1 to 20 segments, at most that many changed "
                            + "segments, and whole seconds of migration.")
            }
            const changed = root.branchedSegmentCount === 0
                    ? root.segmentCount
                    : root.branchedSegmentCount
            const shape = root.keepOtherSegments
                    ? qsTr("Local search: each attempt changes %1 of %2 "
                           + "segments and keeps the others at the current "
                           + "best.").arg(changed).arg(root.segmentCount)
                    : qsTr("Each tree shares simulated prefixes across up "
                           + "to %1 attempts.")
                          .arg((root.leafCount > 0
                                ? root.leafCount
                                : Math.pow(2, root.segmentCount))
                               .toLocaleString(Qt.locale(), "f", 0))
            const collecting =
                    root.settings["autoPromoteBest"] === "true" &&
                    parseInt(root.settings["collectAttempts"] ?? "0", 10) > 0
            const islands = collecting
                    ? qsTr(" CPU workers change to the best run together, "
                           + "every %1 attempts.")
                          .arg(root.settings["collectAttempts"])
                    : root.migrationSeconds > 0
                    ? qsTr(" With several CPU workers, each follows its own "
                           + "improvements for %1 s before adopting the "
                           + "shared best.").arg(root.migrationSeconds)
                    : qsTr(" CPU workers adopt every new best at once.")
            return shape + islands
        }
        color: root.settingsValid
               ? ThemeControls.AppTheme.textMuted
               : ThemeControls.AppTheme.error
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }

    MoreFold {
        id: treeMore
        foldObjectName: "treeMore"
        summary: root.controller.changedSettings(
                     "tree-search", root.settings ?? ({}),
                     ["unbranchedSegments", "migrationSeconds", "leafCount",
                      "varyBranchedSegmentCount", "flatWorkerCount"])

        ColumnLayout {
            objectName: "treeAdvancedOptions"
            Layout.fillWidth: true
            spacing: 8

            ChoiceStrip {
                stripObjectName: "treeUnbranchedSegmentsCombo"
                label: qsTr("Other segments")

                helpId: "tree.unbranchedSegments"
                value: root.settings["unbranchedSegments"] ?? "keep"
                options: [
                    { "label": qsTr("Keep the best"), "value": "keep" },
                    { "label": qsTr("Redraw per tree"), "value": "draw" }
                ]
                running: root.controller.running
                onSelected: value =>
                    root.controller.setSearchAlgorithmSetting(
                        "unbranchedSegments", value)
            }

            SettingTextField {
                fieldObjectName: "treeMigrationSecondsField"
                label: qsTr("Share the best every (s, 0 = at once)")

                helpId: "tree.migrationSeconds"
                value: root.settings["migrationSeconds"] ?? ""
                running: root.controller.running
                minimum: 0
                maximum: 3600
                onEdited: value =>
                    root.controller.setSearchAlgorithmSetting(
                        "migrationSeconds", value)
            }

            SettingTextField {
                fieldObjectName: "treeLeafCountField"
                label: qsTr("Leaves per tree (0 = 2^segments)")

                helpId: "tree.leafCount"
                value: root.settings["leafCount"] ?? ""
                running: root.controller.running
                minimum: 0
                maximum: 1048576
                onEdited: value =>
                    root.controller.setSearchAlgorithmSetting("leafCount", value)
            }

            SettingSwitch {
                objectName: "treeVaryBranchedSegmentCountSwitch"
                label: qsTr("Change a random number of segments up to that")

                helpId: "tree.varyBranchedSegmentCount"
                checked: root.settings["varyBranchedSegmentCount"] === "true"
                running: root.controller.running
                onToggled: checked =>
                    root.controller.setSearchAlgorithmSetting(
                        "varyBranchedSegmentCount", checked ? "true" : "false")
            }

            SettingTextField {
                fieldObjectName: "treeFlatWorkerCountField"
                label: qsTr("Basic bruteforce workers (multi-threaded CPU)")

                helpId: "tree.flatWorkerCount"
                value: root.settings["flatWorkerCount"] ?? ""
                running: root.controller.running
                minimum: 0
                maximum: 256
                onEdited: value =>
                    root.controller.setSearchAlgorithmSetting(
                        "flatWorkerCount", value)
            }
        }
    }

    Label {
        Layout.fillWidth: true
        visible: root.controller.validationMessage.startsWith("Tree search")
        text: root.controller.validationMessage
        color: ThemeControls.AppTheme.error
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }
}
