import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

// Speed: the highest speed in the window, all of it or along a direction.
// The direction shows only when something uses it; heading that way is
// under More.
ColumnLayout {
    id: root
    objectName: "velocityEvaluationSettings"
    property var controller
    property var viewer
    property var viewport
    readonly property var settings: controller.evaluationTargetSettings
    readonly property bool alongDirection: (settings["mode"] ?? "total") === "projected"
    readonly property bool aligned: (settings["alignmentEnabled"] ?? "false") === "true"
    readonly property bool usesDirection: alongDirection || aligned
    readonly property bool holdingSpeed: Number(settings["holdTicks"] ?? "1") > 1
    readonly property bool towardsPoint:
        (settings["directionMode"] ?? "fixed") === "point"

    Layout.fillWidth: true
    spacing: 8

    TimeWindowSettings {
        chainController: root.controller
        chainKey: "target"
        settings: root.settings
        updateSetting: (key, value) => controller.setEvaluationTargetSetting(key, value)
        running: controller.running
        viewer: root.viewer
    }

    ChoiceStrip {
        helpId: "velocity.mode"
        stripObjectName: "velocityModeCombo"
        label: qsTr("Measure")
        options: [
            { label: qsTr("Total speed"), value: "total" },
            { label: qsTr("Along a direction"), value: "projected" }
        ]
        value: root.settings["mode"] ?? "total"
        running: controller.running
        onSelected: value => controller.setEvaluationTargetSetting("mode", value)
    }

    ColumnLayout {
        objectName: "velocityDirection"
        Layout.fillWidth: true
        visible: root.usesDirection
        spacing: 8

        ChoiceStrip {
            helpId: "velocity.directionMode"
            stripObjectName: "velocityDirectionModeCombo"
            label: qsTr("Direction")
            options: [
                { label: qsTr("Fixed"), value: "fixed" },
                { label: qsTr("Towards a point"), value: "point" }
            ]
            value: root.settings["directionMode"] ?? "fixed"
            running: controller.running
            onSelected: value => controller.setEvaluationTargetSetting("directionMode", value)
        }

        Vector3Settings {
            objectName: "velocityPointSettings"
            visible: root.towardsPoint
            title: qsTr("Point")
            settings: root.settings
            updateSetting: (key, value) => controller.setEvaluationTargetSetting(key, value)
            running: controller.running
        }

        RowLayout {
            Layout.fillWidth: true
            visible: root.towardsPoint

            Label { text: qsTr("Move to") }
            ThemeControls.ThemedButton {
                Layout.fillWidth: true
                text: qsTr("Car")
                enabled: !root.controller.running && root.viewer
                         && root.viewer.loaded
                onClicked: root.setPoint(root.viewer.carPosition)
            }
            ThemeControls.ThemedButton {
                Layout.fillWidth: true
                text: qsTr("Camera")
                enabled: !root.controller.running && root.viewport
                onClicked: root.setPoint(root.viewport.sceneCameraPosition)
            }
            ThemeControls.ThemedButton {
                objectName: "velocityPointPickButton"
                Layout.fillWidth: true
                text: qsTr("Pick in race")
                checkable: true
                checked: root.viewport && root.viewport.pointPlacementActive
                enabled: !root.controller.running && root.viewport
                onClicked: root.viewport.pointPlacementActive = checked
            }
        }

        Vector3Settings {
            visible: !root.towardsPoint
            title: qsTr("Direction vector")
            settings: root.settings
            updateSetting: (key, value) => controller.setEvaluationTargetSetting(key, value)
            running: controller.running
            xKey: "directionX"
            yKey: "directionY"
            zKey: "directionZ"
        }

        RowLayout {
            Layout.fillWidth: true
            visible: !root.towardsPoint

            Label { text: qsTr("The car's") }
            ThemeControls.ThemedButton {
                objectName: "velocityCopyTravelButton"
                Layout.fillWidth: true
                text: qsTr("Travel")
                enabled: !root.controller.running && root.viewer
                         && root.viewer.carVelocity.length() > 0.000001
                onClicked: root.setDirection(root.viewer.carVelocity)
            }
            ThemeControls.ThemedButton {
                objectName: "velocityCopyHeadingButton"
                Layout.fillWidth: true
                text: qsTr("Heading")
                enabled: !root.controller.running && root.viewer
                         && root.viewer.loaded
                onClicked: root.setDirection(root.viewer.carHeading)
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: !root.towardsPoint
            Repeater {
                model: [
                    { label: qsTr("+X"), x: 1, y: 0, z: 0 },
                    { label: qsTr("-X"), x: -1, y: 0, z: 0 },
                    { label: qsTr("+Z"), x: 0, y: 0, z: 1 },
                    { label: qsTr("-Z"), x: 0, y: 0, z: -1 }
                ]
                delegate: ThemeControls.ThemedButton {
                    required property var modelData
                    Layout.fillWidth: true
                    text: modelData.label
                    enabled: !root.controller.running
                    onClicked: root.setDirection(Qt.vector3d(
                        modelData.x, modelData.y, modelData.z))
                }
            }
        }
    }

    MoreFold {
        foldObjectName: "velocityMore"
        summary: root.controller.changedSettings(
                     "velocity", root.settings ?? ({}),
                     ["alignmentEnabled", "minAlignmentPercent", "holdTicks", "holdDropPercent"],
                     { alignmentEnabled: qsTr("only when heading that way"),
                       minAlignmentPercent: qsTr("how closely"),
                       holdTicks: qsTr("reject 1-tick ubers"),
                       holdDropPercent: qsTr("allowed speed drop") })

        SettingSwitch {
            helpId: "velocity.alignmentEnabled"
            label: qsTr("Only when heading that way")
            checked: root.aligned
            running: controller.running
            onToggled: checked =>
                controller.setEvaluationTargetSetting(
                    "alignmentEnabled", checked ? "true" : "false")
        }

        SettingSlider {
            helpId: "velocity.minAlignmentPercent"
            sliderObjectName: "minimumAlignmentSlider"
            visible: root.aligned
            label: qsTr("How closely (%)")
            value: root.settings["minAlignmentPercent"] ?? ""
            running: controller.running
            from: -100
            to: 100
            stepSize: 1
            suffix: "%"
            onEdited: value =>
                controller.setEvaluationTargetSetting(
                    "minAlignmentPercent", value)
        }

        SettingSlider {
            helpId: "velocity.holdTicks"
            sliderObjectName: "velocityHoldTicksSlider"
            label: qsTr("Speed must hold for (ticks)")
            value: root.settings["holdTicks"] ?? "1"
            running: controller.running
            from: 1
            to: 16
            stepSize: 1
            onEdited: value =>
                controller.setEvaluationTargetSetting("holdTicks", value)
        }

        SettingSlider {
            helpId: "velocity.holdDropPercent"
            sliderObjectName: "velocityHoldDropSlider"
            visible: root.holdingSpeed
            label: qsTr("Allowed drop (%)")
            value: root.settings["holdDropPercent"] ?? "0"
            running: controller.running
            from: 0
            to: 100
            stepSize: 1
            suffix: "%"
            onEdited: value =>
                controller.setEvaluationTargetSetting("holdDropPercent", value)
        }
    }

    function setPoint(position) {
        controller.setEvaluationTargetSetting("x", String(position.x))
        controller.setEvaluationTargetSetting("y", String(position.y))
        controller.setEvaluationTargetSetting("z", String(position.z))
    }

    function setDirection(direction) {
        const length = direction.length()
        if (length <= 0.000001)
            return
        controller.setEvaluationTargetSetting(
            "directionX", String(direction.x / length))
        controller.setEvaluationTargetSetting(
            "directionY", String(direction.y / length))
        controller.setEvaluationTargetSetting(
            "directionZ", String(direction.z / length))
    }
}
