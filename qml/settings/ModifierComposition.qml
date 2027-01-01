import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

ColumnLayout {
    id: root

    property var controller
    property var viewer
    property var options: []
    property var passes: []
    property int activePassIndex: 0
    readonly property int passCount: passes.length
    readonly property int renderedPassCount: passRepeater.count
    readonly property int passModelCount: passModel.count
    readonly property var firstRenderedPass:
        activePassIndex >= 0 && passRepeater.count > 0
            ? passRepeater.itemAt(0) : null
    readonly property int firstPassOptionCount:
        firstRenderedPass ? firstRenderedPass.optionCount : -1
    readonly property string firstPassSelectedId:
        firstRenderedPass ? firstRenderedPass.selectedId : ""
    readonly property bool firstPassSettingsLoaded:
        firstRenderedPass ? firstRenderedPass.settingsLoaded : false
    readonly property string firstPassSettingsObjectName:
        firstRenderedPass ? firstRenderedPass.settingsObjectName : ""
    readonly property var firstPassSettingsItem:
        firstRenderedPass ? firstRenderedPass.settingsItem : null
    readonly property bool firstPassSlotStyled:
        firstRenderedPass ? firstRenderedPass.slotStyled : false
    property int rebuildCount: 0
    signal passActivated()

    function synchronizePassModel() {
        if (passModel.count > passes.length)
            passModel.remove(passes.length, passModel.count - passes.length)

        for (let index = passModel.count; index < passes.length; ++index) {
            passModel.append({
                passId: passes[index].id,
                passEnabled: passes[index].enabled !== false,
                passSettings: passes[index].settings
            })
        }
        for (let index = 0; index < passes.length; ++index) {
            passModel.setProperty(index, "passId", passes[index].id)
            passModel.setProperty(index, "passEnabled", passes[index].enabled !== false)
            passModel.setProperty(index, "passSettings", passes[index].settings)
        }
    }

    function addPass(id) {
        if (controller.running || optionIndex(id) < 0)
            return

        controller.addModifierPass(id)
        synchronizePassModel()
        selectPass(passes.length - 1)
    }

    // Resolve only the mounted, currently selected control in the same
    // state described by the command. An old index is not an anchor.
    // Transaction display only. Do not write to the setup or share
    // new flags with the search worker until the controller commits the batch.
    property var pendingVoiceFlags: ({})
    function displayPendingFlag(row) {
        if (!row || !enabledControl(row.number - 1, row.id, row.enabled_before))
            return false
        const next = Object.assign({}, pendingVoiceFlags)
        next[row.number] = row.enabled_after
        pendingVoiceFlags = next
        return true
    }
    property var pendingVoiceWindows: ({})
    function voiceWindowControl(index, id, end) {
        const row = activePassIndex === index ? passRepeater.itemAt(index) : null
        const range = row && row.passId === id && row.passEnabled ? row.settingsItem?.voiceTimeWindow : null
        return range ? (end ? (range.voiceMaximum.visible ? range.voiceMaximum : range.voiceEndMode)
                            : range.voiceMinimum) : null
    }
    function stageVoiceWindow(index, id, changes) {
        if (!voiceWindowControl(index, id, false))
            return false
        const updated = Object.assign({}, pendingVoiceWindows)
        updated[index] = Object.assign({}, updated[index] || {}, changes)
        pendingVoiceWindows = updated
        return true
    }
    function clearPendingFlags() {
        pendingVoiceFlags = ({})
        pendingVoiceWindows = ({})
    }

    function enabledControl(index, id, flag) {
        const row = activePassIndex === index ? passRepeater.itemAt(index) : null
        return row && row.passId === id && row.passEnabled === flag ? row.enabledIndicator : null
    }

    function voiceSettingsItem(index,id) {
        const row=activePassIndex===index?passRepeater.itemAt(index):null
        return row && row.passId===id ? row.settingsItem : null
    }
    function selectPass(index) {
        if (index < 0 || index >= passCount)
            return
        activePassIndex = index
        passActivated()
    }

    function movePass(offset) {
        synchronizePassModel()
        const destination = activePassIndex + offset
        if (controller.running || activePassIndex < 0
                || destination < 0 || destination >= passes.length)
            return

        controller.moveModifierPass(activePassIndex, destination)
        passModel.move(activePassIndex, destination, 1)
        activePassIndex = destination
    }

    function removePass() {
        if (controller.running || activePassIndex < 0 || passCount === 0)
            return

        const removedIndex = activePassIndex
        synchronizePassModel()
        controller.removeModifierPass(removedIndex)
        passModel.remove(removedIndex)
        activePassIndex = Math.min(removedIndex, passCount - 1)
        passActivated()
    }

    function optionIndex(id) {
        for (let index = 0; index < options.length; ++index) {
            if (options[index].id === id)
                return index

        }
        return -1
    }

    function option(id) {
        const index = optionIndex(id)
        return index >= 0 ? options[index] : null
    }

    objectName: "modifierComposition"
    Layout.fillWidth: true
    spacing: 8
    onPassCountChanged: {
        activePassIndex = passCount === 0 ? -1
            : Math.max(0, Math.min(activePassIndex, passCount - 1))
    }
    onPassesChanged: Qt.callLater(synchronizePassModel)
    Component.onCompleted: synchronizePassModel()

    ListModel {
        id: passModel

        dynamicRoles: true
    }

    Repeater {
        id: passRepeater

        model: passModel

        delegate: ColumnLayout {
            id: passDelegate

            required property int index
            required property string passId
            required property bool passEnabled
            required property var passSettings

            readonly property var pendingFlag: root.pendingVoiceFlags[index + 1]
            readonly property var draftWindow: root.pendingVoiceWindows[index]
            readonly property var displayedSettings:
                draftWindow ? Object.assign({}, passSettings, draftWindow) : passSettings
            readonly property Item enabledIndicator: enabledBox.indicator
            readonly property int optionCount: passTypeCombo.count
            readonly property string selectedId:
                passTypeCombo.currentValue.toString()
            readonly property bool settingsLoaded:
                passSettingsLoader.status === Loader.Ready
                && passSettingsLoader.item !== null
            readonly property string settingsObjectName:
                settingsLoaded ? passSettingsLoader.item.objectName : ""
            readonly property var settingsItem: passSettingsLoader.item
            readonly property bool slotStyled: passTypeCombo.slotStyled

            objectName: "modifierPass" + index
            property string helpId: "pass.row"
            visible: root.activePassIndex === index
            Layout.fillWidth: true
            spacing: 6
            ThemeControls.ThemedCheckBox {
                id: enabledBox
                objectName: "modifierPassEnabled" + index
                property string helpId: "pass.enabled"
                text: passDelegate.pendingFlag === undefined ? qsTr("Enabled") : qsTr("Enabled  ·  pending")
                Accessible.description: passDelegate.pendingFlag === undefined ? "" : qsTr("Pending voice edit, not saved yet")
                checked: passDelegate.pendingFlag === undefined ? passEnabled : passDelegate.pendingFlag
                enabled: !(root.controller?.running ?? false)
                onToggled: root.controller.setModifierPassEnabled(
                               passDelegate.index, checked)
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                StyledComboBox {
                    id: passTypeCombo

                    objectName: "modifierPassCombo" + index
                    // the chosen pass type's explanation in the Help panel
                    property string helpId: passId
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Pass type")
                    model: root.options
                    textRole: "label"
                    valueRole: "id"
                    selectedIndex: root.optionIndex(passId)
                    enabled: !(root.controller?.running ?? false)
                    onActivated: selectedIndex =>
                        root.controller.setModifierPassId(
                            passDelegate.index, valueAt(selectedIndex).toString())
                }
            }

            Loader {
                id: passSettingsLoader

                readonly property var descriptor: root.option(passId)

                Layout.fillWidth: true
                active: descriptor !== null
                source: active ? descriptor.settingsComponent : ""
                onLoaded: {
                    if (!item)
                        return

                    item.settings = Qt.binding(() => passDelegate.displayedSettings)
                    if ("voiceTimeWindow" in item)
                        item.voiceTimeWindow.voicePending = Qt.binding(() => !!passDelegate.draftWindow)
                    // bound: the panel stays loaded when another tab's pass
                    // of the same kind takes its place
                    if ("viewer" in item)
                        item.viewer = Qt.binding(() => root.viewer)

                    item.updateSetting = function(key, value) {
                        root.controller.setModifierPassSetting(
                            passDelegate.index, key, value)
                    }
                }
            }

            Binding {
                target: passSettingsLoader.item
                property: "running"
                value: root.controller?.running ?? false
                when: passSettingsLoader.item !== null
            }
            // The pass's window chain follows its position.
            Binding {
                target: passSettingsLoader.item
                property: "windowChainKey"
                value: "pass:" + passDelegate.index
                when: passSettingsLoader.item !== null
                      && "windowChainKey" in passSettingsLoader.item
            }
            Binding {
                target: passSettingsLoader.item
                property: "chainController"
                value: root.controller
                when: passSettingsLoader.item !== null
                      && "chainController" in passSettingsLoader.item
            }

        }

    }

}
