import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

ColumnLayout {
    id: root

    // the targets' selector: the saved custom targets show as tiles too
    property bool savedTargets: false
    // its settings shown as a submenu of the tiles (the search's algorithms)
    property bool settingsAsSubmenu: false
    // the saved custom target in use (its script's `#: Name`), "" for none
    readonly property string savedTargetName: iconMode && controller && selectedId === "scripted-target"
        ? ScriptBank.headerName(controller.evaluationTargetSettings["script"] ?? "") : ""
    // the one that comes with the app it is a kind of, "" for none
    readonly property string builtInTargetName: savedTargetName.length > 0
        ? ScriptBank.item("target", savedTargetName).builtIn ?? "" : ""

    property string title
    property string comboObjectName
    property var options: []
    property string selectedId
    property var controller
    property var viewer
    property var viewport
    property bool iconMode: false
    property string pendingVoiceId: ""
    readonly property string shownChoice: pendingVoiceId || selectedId
    function voiceTarget(id) {
        const key = id === "custom-volume-entry-time" ? "volume-entry-time" : id
        const index = optionIndex(key)
        if (index < 0)
            return null
        return iconMode ? targetRepeater.itemAt(index) : optionCombo
    }
    function builtInTargetTile(index) {
        return index < scriptTiles.builtInCount ? scriptTiles.itemAt(index) : null
    }
    function builtInTargetTileOf(name) {
        return builtInTargetTile(ScriptBank.builtInTargets.findIndex(target => target.name === name))
    }
    // The form shown is the one of the target (or search) in use, from its id:
    // never the drop-down's index, which a pick in it could leave behind (a
    // form then read another one's settings: "Invalid duration", a window that
    // isn't the one searched).
    readonly property int selectedIndex: optionIndex(selectedId)
    readonly property var selectedOption: selectedIndex >= 0 ? options[selectedIndex] : null
    readonly property bool settingsLoaded:
        settingsLoader.status === Loader.Ready
        && settingsLoader.item !== null
    readonly property var settingsItem:
        settingsLoaded ? settingsLoader.item : null
    readonly property string settingsObjectName:
        settingsLoaded ? settingsLoader.item.objectName : ""

    signal selectionRequested(string id)

    spacing: 6

    function optionIndex(id) {
        for (let index = 0; index < options.length; ++index) {
            if (options[index].id === id)
                return index
        }
        return -1
    }

    Label {
        visible: root.title.length > 0
        text: root.title
        font.weight: Font.Medium
    }

    RowLayout {
        Layout.fillWidth: true
        visible: !root.iconMode
        spacing: 4

        StyledComboBox {
            id: optionCombo
            objectName: root.comboObjectName
            // the chosen option's explanation in the Help panel
            property string helpId: root.selectedId
            Layout.fillWidth: true
            model: root.options
            textRole: "label"
            valueRole: "id"
            selectedValue: root.pendingVoiceId || root.selectedId
            enabled: !root.controller.running
            onActivated: selectedIndex =>
                root.selectionRequested(valueAt(selectedIndex).toString())
        }
    }

    GridLayout {
        id: targetGrid
        objectName: "evaluationTargetIconRow"
        visible: root.iconMode
        Layout.fillWidth: true
        // (its width follows the panel's: the columns come from it, never the
        // other way round)
        Layout.minimumWidth: 0
        // as many tiles across as fit at 72 px or more; they share the row,
        // never wider than 84 px (a wide panel gets more of them, not wider)
        columns: Math.max(3, Math.floor((root.width + columnSpacing) / (72 + columnSpacing)))
        readonly property real tileWidth: Math.min(84, (root.width - (columns - 1) * columnSpacing) / columns)
        columnSpacing: 4
        rowSpacing: 4

        Repeater {
            id: targetRepeater
            model: root.options.length

            delegate: ThemeControls.ThemedButton {

                required property int index
                readonly property var modelData: root.options[index]
                // the target in use (not "checked": a click would turn that
                // on or off itself, and two could look chosen)
                readonly property bool selected: (root.shownChoice === modelData.id && !(modelData.id === "scripted-target"
                                                                                          && root.savedTargetName.length > 0))
                    || (modelData.id === "volume-entry-time" && root.shownChoice === "custom-volume-entry-time")
                // boxes and shapes share one tile (their form lists both)
                visible: modelData.id !== "custom-volume-entry-time"
                readonly property string iconName: {
                    const icons = {
                        "velocity": "gauge",
                        "stunt-points": "trophy",
                        "precise-finish-time": "flag",
                        "checkpoint-time": "clock",
                        "distance-target": "ruler",
                        "time": "timer",
                        "volume-entry-time": "box",
                        "custom-volume-entry-time": "pentagon",
                        "gate-entry": "flag",
                        "point-target": "crosshair",
                        "pose-target": "axis-3d",
                        "scripted-target": "crosshair",
                        "basic-brute-force": "zap",
                        "tree-search": "network",
                        "adaptive-escalation": "trending-up"
                    }
                    return icons[modelData.id] ?? "crosshair"
                }
                readonly property string shortLabel: {
                    const labels = {
                        "velocity": qsTr("Speed"),
                        "stunt-points": qsTr("Stunt points"),
                        "precise-finish-time": qsTr("Finish time"),
                        "checkpoint-time": qsTr("Checkpoint time"),
                        "distance-target": qsTr("Distance"),
                        "time": qsTr("Time"),
                        "volume-entry-time": qsTr("Box or shape"),
                        "custom-volume-entry-time": qsTr("Box or shape"),
                        "gate-entry": qsTr("Gates"),
                        "point-target": qsTr("Point"),
                        "pose-target": qsTr("Car pose"),
                        "scripted-target": qsTr("Custom")
                    }
                    return labels[modelData.id] ?? modelData.label
                }

                objectName: "evaluationTargetIcon" + index
                // what this target does, in the Help panel
                property string helpId: modelData.id
                Layout.preferredWidth: targetGrid.tileWidth
                Layout.preferredHeight: 54
                enabled: !root.controller.running
                text: selected && !!root.pendingVoiceId ? shortLabel + " ·" : shortLabel
                font.pixelSize: 11
                font.weight: selected ? Font.DemiBold : Font.Normal
                icon.source: "qrc:/icons/" + iconName + ".svg"
                icon.width: 18
                icon.height: 18
                icon.color: selected ? ThemeControls.AppTheme.textOnAccent
                                     : ThemeControls.AppTheme.text
                display: AbstractButton.TextUnderIcon
                // the icon and the name (up to two lines, never cut short),
                // together in the middle of the tile
                contentItem: Item {
                    id: tileContent
                    readonly property var tile: parent
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        spacing: 2
                        IconImage {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 18
                            height: 18
                            source: "qrc:/icons/" + tileContent.tile.iconName + ".svg"
                            sourceSize: Qt.size(18, 18)
                            color: tileContent.tile.icon.color
                        }
                        Label {
                            width: parent.width
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                            lineHeight: 0.9
                            text: tileContent.tile.text
                            font: tileContent.tile.font
                            color: tileContent.tile.selected ? ThemeControls.AppTheme.textOnAccent
                                                             : ThemeControls.AppTheme.text
                        }
                    }
                }
                spacing: 2
                leftPadding: 2
                rightPadding: 2
                topPadding: 4
                bottomPadding: 3
                palette.buttonText: selected
                    ? ThemeControls.AppTheme.textOnAccent
                    : ThemeControls.AppTheme.text
                ToolTip.visible: hovered
                ToolTip.text: modelData.label
                Accessible.name: modelData.label
                Accessible.description: selected && !!root.pendingVoiceId ? qsTr("Pending voice selection") : ""
                Accessible.checkable: true
                Accessible.checked: selected
                onClicked: root.selectionRequested(modelData.id)

                background: Rectangle {
                    radius: 5
                    color: parent.selected
                           ? ThemeControls.AppTheme.accent
                           : parent.hovered
                             ? ThemeControls.AppTheme.controlHover
                             : ThemeControls.AppTheme.surface
                    border.width: 1
                    border.color: parent.selected
                                  ? ThemeControls.AppTheme.accentBorder
                                  : ThemeControls.AppTheme.border
                }
            }
        }

        // the custom targets that come with the app, then the saved ones
        // (ScriptBank), each a tile of its own
        Repeater {
            id: scriptTiles
            readonly property int builtInCount: ScriptBank.builtInTargets.length
            model: root.iconMode && root.savedTargets ? ScriptBank.builtInTargets.concat(ScriptBank.targets) : []

            delegate: ThemeControls.ThemedButton {
                id: savedTile

                required property var modelData
                required property int index
                readonly property bool builtIn: index < scriptTiles.builtInCount
                readonly property bool selected: root.shownChoice === "scripted-target"
                    && (builtIn ? root.builtInTargetName === modelData.name
                                : root.savedTargetName.toLowerCase() === modelData.name.toLowerCase())
                objectName: builtIn ? "builtInTargetTile_" + index : "savedTargetTile_" + (index - scriptTiles.builtInCount)
                property string helpId: builtIn ? "builtInTargetTile" : "savedTargetTile"
                Layout.preferredWidth: targetGrid.tileWidth
                Layout.preferredHeight: 54
                enabled: !root.controller.running
                text: modelData.name
                font.pixelSize: 11
                font.weight: selected ? Font.DemiBold : Font.Normal
                leftPadding: 2
                rightPadding: 2
                topPadding: 4
                bottomPadding: 3
                ToolTip.visible: hovered
                ToolTip.text: builtIn ? modelData.description : qsTr("%1 (saved)").arg(modelData.name)
                Accessible.name: modelData.name
                Accessible.checkable: true
                Accessible.checked: selected
                onClicked: {
                    // (a click on the one in use keeps its kind and inputs)
                    const script = !builtIn ? modelData.script
                                 : selected ? "" : root.controller.builtInTargetScript(modelData.name)
                    root.selectionRequested("scripted-target")
                    if (script.length > 0)
                        root.controller.setEvaluationTargetSetting("script", script)
                }
                contentItem: Item {
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        spacing: 2
                        IconImage {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 18
                            height: 18
                            source: "qrc:/icons/" + (savedTile.builtIn ? savedTile.modelData.icon : "pencil") + ".svg"
                            sourceSize: Qt.size(18, 18)
                            color: savedTile.selected ? ThemeControls.AppTheme.textOnAccent
                                 : savedTile.builtIn ? ThemeControls.AppTheme.text : ThemeControls.AppTheme.warning
                        }
                        Label {
                            width: parent.width
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                            lineHeight: 0.9
                            text: savedTile.text
                            font: savedTile.font
                            color: savedTile.selected ? ThemeControls.AppTheme.textOnAccent
                                                      : ThemeControls.AppTheme.text
                        }
                    }
                }
                // delete it (asks first), on hover
                ThemeControls.ThemedIconButton {
                    objectName: "deleteSavedTarget_" + (savedTile.index - scriptTiles.builtInCount)
                    property string helpId: "deleteSavedTarget"
                    anchors.top: parent.top
                    anchors.right: parent.right
                    anchors.margins: 2
                    width: 20
                    height: 20
                    visible: !savedTile.builtIn && (savedTile.hovered || hovered)
                    icon.source: "qrc:/icons/trash-2.svg"
                    icon.width: 12
                    icon.height: 12
                    icon.color: savedTile.selected ? ThemeControls.AppTheme.textOnAccent : ThemeControls.AppTheme.textMuted
                    background: Item {}
                    Accessible.name: qsTr("Delete %1").arg(savedTile.modelData.name)
                    ToolTip.visible: hovered
                    ToolTip.delay: 400
                    ToolTip.text: Accessible.name
                    onClicked: deleteSavedDialog.openFor(savedTile.modelData.name)
                }
                background: Rectangle {
                    radius: 5
                    color: savedTile.selected
                           ? ThemeControls.AppTheme.accent
                           : savedTile.hovered
                             ? ThemeControls.AppTheme.controlHover
                             : ThemeControls.AppTheme.surface
                    border.width: 1
                    border.color: savedTile.selected
                                  ? ThemeControls.AppTheme.accentBorder
                                  : ThemeControls.AppTheme.border
                }
            }
        }
    }

    // deleting a saved target asks first; one in use stays, as a Custom script
    ThemeControls.GlassDialog {
        id: deleteSavedDialog
        objectName: "deleteSavedTargetDialog"
        property string name: ""
        function openFor(name) {
            deleteSavedDialog.name = name
            open()
        }
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(380, parent ? parent.width - 32 : 380)
        modal: true
        title: qsTr("Delete %1?").arg(deleteSavedDialog.name)
        onAccepted: {
            if (root.savedTargetName.toLowerCase() === deleteSavedDialog.name.toLowerCase())
                root.controller.setEvaluationTargetSetting("script", ScriptBank.withHeader(
                    root.controller.evaluationTargetSettings["script"] ?? "", ""))
            ScriptBank.remove("target", deleteSavedDialog.name)
        }

        contentItem: ColumnLayout {
            Label {
                Layout.fillWidth: true
                text: qsTr("This saved target is removed from every map. If the search uses it now, its script stays, as a Custom target.")
                color: ThemeControls.AppTheme.text
                wrapMode: Text.WordWrap
            }
        }

        footer: DialogButtonBox {
            spacing: 8

            ThemeControls.ThemedButton {
                objectName: "confirmDeleteSavedTargetButton"
                text: qsTr("Delete")
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }

            ThemeControls.ThemedButton {
                objectName: "cancelDeleteSavedTargetButton"
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }

            background: Item {}
        }
    }

    // the chosen one's settings; as a submenu for the search's algorithms:
    // indented, a rule beside them
    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: root.settingsAsSubmenu ? 8 : 0
        Layout.topMargin: root.settingsAsSubmenu ? 2 : 0
        visible: settingsLoader.active
        spacing: root.settingsAsSubmenu ? 12 : 0

        Rectangle {
            visible: root.settingsAsSubmenu
            Layout.preferredWidth: 2
            Layout.fillHeight: true
            radius: 1
            color: ThemeControls.AppTheme.accentBorder
        }
        Loader {
            id: settingsLoader
            objectName: root.comboObjectName + "SettingsLoader"
            Layout.fillWidth: true
            Layout.preferredHeight: settingsLoaded
                                    ? settingsLoader.item.implicitHeight : 0
            visible: active
            active: root.selectedOption !== null
                    && root.selectedOption.settingsComponent.length > 0
            source: active ? root.selectedOption.settingsComponent : ""
            onLoaded: {
                if (item) {
                    // bound: the panel stays loaded when another tab (another
                    // controller and viewer) shows the same kind of setting
                    item.controller = Qt.binding(() => root.controller)
                    if ("viewer" in item)
                        item.viewer = Qt.binding(() => root.viewer)
                    if ("viewport" in item)
                        item.viewport = Qt.binding(() => root.viewport)
                }
            }
        }
    }
}
