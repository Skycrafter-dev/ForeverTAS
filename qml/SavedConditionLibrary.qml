import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// The shared bank holds templates. Applying one copies its rules into a run;
// editing/deleting a template must never rewrite another run's tuned inputs.
ColumnLayout {
    id: library
    required property var controller
    required property var appliedBlocks
    // Parse the condition text once in the editor, not once for every tile.
    readonly property var appliedNames: new Set(appliedBlocks.map(block => block.name.toLowerCase()))
    property bool locked: false
    readonly property bool writable: !!controller && !controller.running && !locked
    signal addRequested(var item)
    signal editRequested(var item)

    spacing: 4
    Label {
        text: qsTr("Saved conditions")
        color: AppTheme.textMuted
    }
    Flow {
        id: tiles
        Layout.fillWidth: true
        spacing: 4
        Repeater {
            model: library.visible ? ScriptBank.conditions : []
            delegate: ThemedButton {
                id: tile
                required property var modelData
                required property int index
                objectName: "savedConditionTile_" + index
                width: Math.min(tiles.width, 162)
                height: 34
                leftPadding: 8; rightPadding: 3; topPadding: 2; bottomPadding: 2
                enabled: library.writable
                readonly property bool inRules: library.appliedNames.has(modelData.name.toLowerCase())
                highlighted: inRules
                Accessible.name: qsTr("Add %1 to the current rules").arg(modelData.name)
                ToolTip.visible: hovered && !edit.hovered && !remove.hovered
                ToolTip.text: Accessible.name
                onClicked: library.addRequested(modelData)
                contentItem: RowLayout {
                    spacing: 2
                    Label {
                        Layout.fillWidth: true
                        text: tile.modelData.name
                        font.pixelSize: 12
                        font.weight: tile.inRules ? Font.DemiBold : Font.Normal
                        elide: Text.ElideRight
                        color: tile.inRules ? AppTheme.textOnAccent : AppTheme.text
                    }
                    ThemedIconButton {
                        id: edit
                        objectName: "editSavedCondition_" + tile.index
                        Layout.preferredWidth: 24; Layout.preferredHeight: 24
                        padding: 4
                        icon.source: "qrc:/icons/pencil.svg"; icon.width: 12; icon.height: 12
                        icon.color: tile.inRules ? AppTheme.textOnAccent : AppTheme.textMuted
                        background: Item {}
                        Accessible.name: qsTr("Edit %1").arg(tile.modelData.name)
                        ToolTip.visible: hovered; ToolTip.text: Accessible.name
                        onClicked: library.editRequested(tile.modelData)
                    }
                    ThemedIconButton {
                        id: remove
                        objectName: "deleteSavedCondition_" + tile.index
                        Layout.preferredWidth: 24; Layout.preferredHeight: 24
                        padding: 4
                        icon.source: "qrc:/icons/trash-2.svg"; icon.width: 12; icon.height: 12
                        icon.color: tile.inRules ? AppTheme.textOnAccent : AppTheme.textMuted
                        background: Item {}
                        Accessible.name: qsTr("Delete %1").arg(tile.modelData.name)
                        ToolTip.visible: hovered; ToolTip.text: Accessible.name
                        onClicked: confirmDelete.openFor(tile.modelData)
                    }
                }
            }
        }
    }
    GlassDialog {
        id: confirmDelete
        objectName: "deleteSavedConditionDialog"
        property var entry: ({})
        property var originalController: null
        function openFor(item) {
            entry = item
            originalController = library.controller
            open()
        }
        readonly property bool current: library.appliedNames.has((entry.name ?? "").toLowerCase())
        readonly property bool unchanged: {
            const row = ScriptBank.conditions.find(item => item.name === entry.name)
            return !!row && row.script === entry.script && JSON.stringify(row.inputs) === JSON.stringify(entry.inputs)
        }
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(380, parent ? parent.width - 32 : 380)
        // The confirmation is sized by its actual rows, not by the Basic
        // style's background/implicit-size feedback on the moving glass.
        implicitHeight: 0
        height: topPadding + bottomPadding + (header ? header.implicitHeight + spacing : 0)
                + removeExplanation.implicitHeight + (footer ? footer.implicitHeight + spacing : 0)
        modal: true
        title: qsTr("Delete %1?").arg(entry.name ?? "")
        onAccepted: {
            if (!library.writable || library.controller !== originalController || !unchanged) return
            if (current) library.controller.conditionScript = ScriptBank.detachBlocks(
                            library.controller.conditionScript, entry.name)
            ScriptBank.remove("condition", entry.name)
        }
        // A wrapping Label sized by the popup and also supplying its
        // implicitHeight can form a loop during the first overlay layout.
        // Measure the words at this dialog's independently specified width.
        contentItem: Item {
            implicitHeight: removeExplanation.implicitHeight
            Label {
                id: removeExplanation
                width: Math.max(1, confirmDelete.width - confirmDelete.leftPadding - confirmDelete.rightPadding)
                objectName: "deleteSavedConditionExplanation"
                text: !confirmDelete.unchanged ? qsTr("This saved condition changed. Close and reopen it before deleting.")
                      : confirmDelete.current
                      ? qsTr("Remove this saved condition from every map’s list? Its rules are in this search and will stay here as custom rules.")
                      : qsTr("Remove this saved condition from every map’s list? It is not in this search. Rules already added elsewhere are kept.")
                wrapMode: Text.WordWrap
                color: AppTheme.text
            }
        }
        footer: DialogButtonBox {
            ThemedButton {
                objectName: "confirmDeleteSavedConditionButton"
                text: qsTr("Delete")
                highlighted: true
                enabled: library.writable && confirmDelete.unchanged && library.controller === confirmDelete.originalController
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            ThemedButton {
                objectName: "cancelDeleteSavedConditionButton"
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            background: Item {}
        }
    }
}
