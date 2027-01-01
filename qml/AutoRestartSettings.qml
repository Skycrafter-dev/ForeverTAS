import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import "settings"

// Autorestart: each ticked limit ends a restart, the first one reached
// starting the next. The Search panel's, and the Setups window's for a setup.
ColumnLayout {
    id: root

    required property var controller
    // nothing can be changed (another edit going on)
    property bool locked: false

    Layout.fillWidth: true
    spacing: 6

    // one limit: a switch and its sentence, its value in it (the sentence
    // wraps when the panel is narrow)
    component Limit: RowLayout {
        id: limit
        property alias button: limitSwitch
        property bool on: false
        property string before
        property string after
        default property alias content: valueRow.data
        signal toggled(bool on)
        Layout.fillWidth: true
        spacing: 6

        ThemedSwitch {
            id: limitSwitch
            Layout.alignment: Qt.AlignTop
            checked: limit.on
            enabled: !root.controller.running && !root.locked
            Accessible.name: limit.before + " " + limit.after
            onToggled: limit.toggled(checked)
        }
        Flow {
            id: sentence
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            Layout.alignment: Qt.AlignVCenter
            spacing: 6

            Label {
                width: Math.min(implicitWidth, sentence.width)
                height: Math.max(implicitHeight, valueRow.implicitHeight)
                verticalAlignment: Text.AlignVCenter
                wrapMode: Text.WordWrap
                text: limit.before
                color: limit.on ? AppTheme.text : AppTheme.textMuted
            }
            RowLayout {
                id: valueRow
                spacing: 4
            }
            Label {
                visible: text.length > 0
                width: Math.min(implicitWidth, sentence.width)
                height: Math.max(implicitHeight, valueRow.implicitHeight)
                verticalAlignment: Text.AlignVCenter
                wrapMode: Text.WordWrap
                text: limit.after
                color: limit.on ? AppTheme.text : AppTheme.textMuted
            }
        }
    }

    Label {
        text: qsTr("Restarts from the base")
        color: AppTheme.textMuted
        font.pixelSize: 11
        HoverHandler { id: restartHover }
        ToolTip.visible: restartHover.hovered
        ToolTip.text: qsTr("With a limit on, the search starts over from the base inputs when the first one is reached. None on: it runs until you stop it.")
    }

    ColumnLayout {
        objectName: "autoRestartLimits"
        Layout.fillWidth: true
        spacing: 0

        Limit {
            before: qsTr("After")
            after: qsTr("of searching")
            on: root.controller.autoRestartTimeEnabled
            button.objectName: "autoRestartTimeCheckBox"
            onToggled: on => root.controller.autoRestartTimeEnabled = on
            ThemedTextField {
                objectName: "autoRestartDurationField"
                inputMethodHints: Qt.ImhFormattedNumbersOnly
                validator: RegularExpressionValidator { regularExpression: /^[0-9:]+$/ }
                Layout.preferredWidth: 78
                enabled: !root.controller.running && !root.locked && root.controller.autoRestartTimeEnabled
                text: root.controller.autoRestartDuration
                placeholderText: qsTr("HH:MM:SS")
                onTextEdited: root.controller.autoRestartDuration = text
            }
        }
        Limit {
            before: qsTr("After")
            after: qsTr("attempts")
            on: root.controller.autoRestartAttemptsEnabled
            button.objectName: "autoRestartAttemptsCheckBox"
            onToggled: on => root.controller.autoRestartAttemptsEnabled = on
            ThemedTextField {
                objectName: "autoRestartAttemptsField"
                Layout.preferredWidth: 78
                enabled: !root.controller.running && !root.locked && root.controller.autoRestartAttemptsEnabled
                text: root.controller.autoRestartAttempts
                inputMethodHints: Qt.ImhDigitsOnly
                validator: RegularExpressionValidator { regularExpression: /^[0-9]+$/ }
                onTextEdited: root.controller.autoRestartAttempts = text
            }
        }
        Limit {
            before: qsTr("After")
            after: qsTr("without a better run")
            on: root.controller.autoRestartStallEnabled
            button.objectName: "autoRestartStallCheckBox"
            onToggled: on => root.controller.autoRestartStallEnabled = on
            ThemedTextField {
                objectName: "autoRestartStallField"
                inputMethodHints: Qt.ImhFormattedNumbersOnly
                validator: RegularExpressionValidator { regularExpression: /^[0-9:]+$/ }
                Layout.preferredWidth: 78
                enabled: !root.controller.running && !root.locked && root.controller.autoRestartStallEnabled
                text: root.controller.autoRestartStall
                placeholderText: qsTr("HH:MM:SS")
                onTextEdited: root.controller.autoRestartStall = text
            }
        }
        Limit {
            before: restartGoalSettings.columns.length > 0 ? qsTr("When the best reaches")
                                                           : qsTr("When the best reaches (not for this target)")
            after: restartGoalSettings.column ? restartGoalSettings.column.unit : ""
            on: root.controller.autoRestartGoalEnabled
            button.objectName: "autoRestartGoalCheckBox"
            button.enabled: !root.controller.running && !root.locked
                            && (restartGoalSettings.columns.length > 0 || root.controller.autoRestartGoalEnabled)
            onToggled: on => root.controller.autoRestartGoalEnabled = on
            ThemedTextField {
                objectName: "autoRestartGoalField"
                inputMethodHints: Qt.ImhFormattedNumbersOnly
                validator: RegularExpressionValidator {
                    regularExpression: ["time","finishTime"].includes(restartGoalSettings.column?.kind)
                        ? /^(?:[+-]?(?:[0-9]+(?:[.,][0-9]*)?|[.,][0-9]+)(?:[eE][+-]?[0-9]+)?|[0-9]+:[0-9]+(?:[.,][0-9]*)?)$/
                        : /^[+-]?(?:[0-9]+(?:[.,][0-9]*)?|[.,][0-9]+)(?:[eE][+-]?[0-9]+)?$/
                }
                visible: restartGoalSettings.column !== null
                Layout.preferredWidth: 78
                enabled: !root.controller.running && !root.locked && root.controller.autoRestartGoalEnabled
                text: root.controller.autoRestartGoal
                placeholderText: qsTr("value")
                onTextEdited: root.controller.autoRestartGoal = text
                onEditingFinished: root.controller.autoRestartGoal = NumberDisplay.withDecimalPoint(text)
            }
        }
    }

    // the goal's result, when the target has several
    QtObject {
        id: restartGoalSettings
        objectName: "restartGoalSettings"
        readonly property var columns: {
            root.controller.evaluationTargetId
            root.controller.evaluationTargetSettings
            return root.controller.restartGoalColumns()
        }
        readonly property int chosen: {
            for (let index = 0; index < columns.length; ++index) {
                if (columns[index].index === root.controller.autoRestartGoalColumn)
                    return index
            }
            return 0
        }
        readonly property var column: columns.length > 0 ? columns[chosen] : null
    }
    StyledComboBox {
        objectName: "autoRestartGoalColumnCombo"
        Layout.fillWidth: true
        visible: root.controller.autoRestartGoalEnabled && restartGoalSettings.columns.length > 1
        model: restartGoalSettings.columns.map(column => column.label)
        selectedIndex: restartGoalSettings.chosen
        enabled: !root.controller.running && !root.locked
        onActivated: index =>
            root.controller.autoRestartGoalColumn =
                restartGoalSettings.columns[index].index
    }
    ThemedCheckBox {
        objectName: "autoRestartFromFirstValidCheckBox"
        Layout.fillWidth: true
        visible: root.controller.autoRestartTimeEnabled || root.controller.autoRestartStallEnabled
        text: qsTr("Start the clock at the first valid run")
        checked: root.controller.autoRestartFromFirstValid
        enabled: !root.controller.running && !root.locked
        onToggled: root.controller.autoRestartFromFirstValid = checked
    }
}
