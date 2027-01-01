import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0
import "settings" as Settings

// The anti-triggers: the map's boxes and shapes an attempt must not touch,
// each during its own time window. One line each: on or off, its kind by its
// glyph, its name and window; the one clicked opens its window under it.
// Placing and resizing them is the Triggers panel's.
ColumnLayout {
    id: root

    required property var controller
    property var viewer: null
    // nothing can be changed (another edit going on)
    property bool locked: false
    readonly property alias voiceAddControl: addButton
    readonly property bool busy: controller.running || locked
    readonly property var rows: controller.antiTriggers
    property int openRow: -1
    // why the last change was refused
    property string problem: ""

    Layout.fillWidth: true
    spacing: 6

    onControllerChanged: { openRow = -1; problem = "" }
    onRowsChanged: { if (openRow >= rows.length) openRow = -1 }

    // The map's boxes and shapes (a car pose has no inside to stay out of).
    readonly property var choices: controller.triggers.filter(row => row.kind !== "pose")
    function glyph(kind) {
        return "qrc:/icons/" + (kind === "shape" ? "pentagon" : "box") + ".svg"
    }
    function windowText(row) {
        const time = ms => DurationDisplay.format(ms, DurationDisplay.unit)
        const toEnd = row.maxTimeMode === "horizon"
        if (toEnd && row.minTimeMs === "0")
            return qsTr("whole run")
        return time(row.minTimeMs) + " – " + (toEnd ? qsTr("search end") : time(row.maxTimeMs))
    }

    component TriggerMenu: GlassMenu {
        id: menu
        signal picked(string kind, int index)
        Instantiator {
            model: root.choices
            delegate: ThemedMenuItem {
                required property var modelData
                objectName: "antiTriggerChoice_" + modelData.condition
                text: modelData.name
                onTriggered: menu.picked(modelData.kind, modelData.index)
            }
            onObjectAdded: (index, item) => menu.insertItem(index, item)
            onObjectRemoved: (index, item) => menu.removeItem(item)
        }
    }

    Label {
        objectName: "antiTriggersExplanation"
        Layout.fillWidth: true
        visible: !Density.compact || root.rows.length === 0
        text: root.rows.length > 0
              ? qsTr("An attempt is rejected when the center of the car touches or crosses one of these during its time window.")
              : qsTr("No anti-triggers yet. Add a box or shape from the Triggers panel here, and every attempt whose car "
                     + "touches it is rejected.")
        color: AppTheme.textMuted
        wrapMode: Text.WordWrap
        font.pixelSize: 12
    }

    Repeater {
        // (a number: a change to one keeps its line, and a drag in it)
        model: root.rows.length
        delegate: ColumnLayout {
            id: entry
            required property int index
            readonly property var row: root.rows[index] ?? ({})
            readonly property bool open: root.openRow === index
            readonly property string name: row.name ?? ""
            Layout.fillWidth: true
            spacing: 4

            Rectangle {
                objectName: "antiTriggerRow_" + entry.index
                Layout.fillWidth: true
                implicitHeight: 36
                radius: 7 * AppTheme.cornerScale
                color: entry.open ? AppTheme.selection : rowHover.hovered ? AppTheme.controlHover : "transparent"

                HoverHandler { id: rowHover }
                MouseArea {
                    anchors.fill: parent
                    onClicked: root.openRow = entry.open ? -1 : entry.index
                }
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 4
                    spacing: 6

                    ThemedSwitch {
                        id: enabledSwitch
                        objectName: "antiTriggerEnabled_" + entry.index
                        Layout.preferredWidth: indicator.width + leftPadding + rightPadding
                        checked: entry.row.enabled ?? false
                        enabled: !root.busy
                        Accessible.name: qsTr("Reject attempts that touch %1").arg(entry.name)
                        ToolTip.visible: hovered
                        ToolTip.delay: 500
                        ToolTip.text: Accessible.name
                        onToggled: {
                            root.problem = ""
                            root.controller.setAntiTriggerEnabled(entry.index, checked)
                            checked = Qt.binding(() => entry.row.enabled ?? false)
                        }
                    }
                    IconImage {
                        source: entry.row.problem ? "qrc:/icons/x.svg" : root.glyph(entry.row.kind)
                        sourceSize: Qt.size(16, 16)
                        color: entry.row.problem ? AppTheme.error : AppTheme.textFaint
                    }
                    Label {
                        Layout.fillWidth: true
                        ToolTip.visible: truncated && rowHover.hovered
                        ToolTip.delay: 500
                        ToolTip.text: entry.name
                        text: entry.name
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        color: entry.row.enabled ? AppTheme.text : AppTheme.textFaint
                    }
                    Label {
                        objectName: "antiTriggerWindowText_" + entry.index
                        visible: !entry.open
                        text: entry.row.minTimeMs !== undefined ? root.windowText(entry.row) : ""
                        color: AppTheme.textMuted
                        font.pixelSize: 11
                    }
                    ThemedIconButton {
                        objectName: "removeAntiTrigger_" + entry.index
                        Layout.preferredWidth: 28
                        Layout.preferredHeight: 28
                        icon.source: "qrc:/icons/trash-2.svg"
                        icon.width: 14
                        icon.height: 14
                        enabled: !root.busy
                        Accessible.name: qsTr("Stop using %1 as an anti-trigger").arg(entry.name)
                        ToolTip.visible: hovered
                        ToolTip.delay: 500
                        ToolTip.text: Accessible.name
                        onClicked: {
                            root.problem = ""
                            root.openRow = -1
                            root.controller.removeAntiTrigger(entry.index)
                        }
                    }
                }
            }
            Label {
                objectName: "antiTriggerProblem_" + entry.index
                Layout.fillWidth: true
                Layout.leftMargin: 8
                visible: text.length > 0
                text: entry.row.problem ?? ""
                textFormat: Text.PlainText
                color: entry.row.enabled ? AppTheme.error : AppTheme.textMuted
                wrapMode: Text.WordWrap
                font.pixelSize: 11
            }
            Loader {
                Layout.fillWidth: true
                Layout.leftMargin: 8
                Layout.bottomMargin: 6
                active: entry.open
                visible: active
                sourceComponent: ColumnLayout {
                    id: details
                    spacing: 6
                    // The window as edited, stored once it is a possible one:
                    // the control sets its start, end and end mode one by one.
                    property var edits: ({})
                    property string windowProblem: ""
                    readonly property var stored: ({
                        minTimeMs: entry.row.minTimeMs ?? "0",
                        maxTimeMs: entry.row.maxTimeMs ?? "0",
                        maxTimeMode: entry.row.maxTimeMode ?? "fixed"
                    })
                    readonly property var draft: Object.assign({}, stored, edits)
                    function edit(key, value) {
                        const next = Object.assign({}, edits)
                        next[key] = value
                        edits = next
                        Qt.callLater(details.store)
                    }
                    function store() {
                        if (Object.keys(edits).length === 0)
                            return
                        const window = draft
                        windowProblem = root.controller.setAntiTriggerWindow(
                                    entry.index, window.minTimeMs, window.maxTimeMs, window.maxTimeMode === "horizon")
                        if (windowProblem.length === 0)
                            edits = ({})
                    }

                    ThemedButton {
                        id: changeButton
                        objectName: "changeAntiTrigger_" + entry.index
                        implicitHeight: 28
                        font.pixelSize: 12
                        text: qsTr("Use another box or shape…")
                        enabled: !root.busy && root.choices.length > 0
                        onClicked: changeMenu.popup(changeButton, 0, changeButton.height)
                        TriggerMenu {
                            id: changeMenu
                            onPicked: (kind, index) => root.problem =
                                          root.controller.setAntiTriggerTrigger(entry.index, kind, index)
                        }
                    }
                    Settings.TimeWindowSettings {
                        objectName: "antiTriggerWindow_" + entry.index
                        helpId: "antiTriggerWindow"
                        settings: details.draft
                        updateSetting: (key, value) => details.edit(key, value)
                        running: root.busy
                        viewer: root.viewer
                    }
                    Label {
                        objectName: "antiTriggerWindowProblem"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        text: details.windowProblem
                        textFormat: Text.PlainText
                        color: AppTheme.error
                        wrapMode: Text.WordWrap
                        font.pixelSize: 11
                    }
                }
            }
        }
    }

    ThemedButton {
        id: addButton
        objectName: "addAntiTriggerButton"
        implicitHeight: 28
        font.pixelSize: 12
        text: qsTr("Add an anti-trigger…")
        enabled: !root.busy && root.choices.length > 0
        onClicked: addMenu.popup(addButton, 0, addButton.height)
        TriggerMenu {
            id: addMenu
            objectName: "antiTriggerMenu"
            onPicked: (kind, index) => {
                const before = root.rows.length
                root.problem = root.controller.addAntiTrigger(kind, index)
                if (root.rows.length > before)
                    root.openRow = before
            }
        }
    }
    Label {
        objectName: "antiTriggersProblem"
        Layout.fillWidth: true
        visible: text.length > 0
        text: root.problem
        textFormat: Text.PlainText
        color: AppTheme.error
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }
}
