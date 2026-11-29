import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// A pasted or dropped code (ShareCodes.pending), before anything changes.
// A run code: what it holds, its check (the run replayed on its map, with a
// progress bar and Cancel; a large map's only when asked), then the same choices as opening a replay: a
// new TAS or a TAS of the map whose base it replaces, a new tab or this one.
// A settings code: what it holds and what changes in this tab; applied to
// this tab, and saved to its TAS when ticked.
GlassDialog {
    id: dialog
    objectName: "shareCodeDialog"
    required property var tabs
    required property var shareCodes
    readonly property var pending: shareCodes ? shareCodes.pending : ({})
    readonly property bool isRun: pending.kind === "run"
    readonly property var check: pending.check ?? ({})
    readonly property string checkState: check.state ?? ""
    readonly property bool ready: checkState === "ready"
    readonly property var tases: pending.tases ?? []
    readonly property bool askTab: pending.activeTabEmpty !== true
    readonly property bool thisTabBusy: pending.activeTabSearching === true
    readonly property var session: tabs.current
    readonly property bool tabSearching: session !== null && session.controller.running
    // "new" or a TAS id
    property string tasChoice: "new"
    property bool inNewTab: true
    property bool saveToTas: false
    property var differences: []
    // the name a new TAS from the run gets: its map, and its finish time
    readonly property string newName: !isRun || (pending.mapKey ?? "").length === 0 ? ""
        : tabs.freeTasName(pending.mapKey, (pending.mapName ?? "") + (pending.finished ? " " + (pending.timeText ?? "") : ""))
    // a time in the time unit chosen (Base > Preferences > Time units)
    function timeText(ms) { return ms < 0 ? qsTr("(not set)") : DurationDisplay.text(ms, DurationDisplay.unit) }

    title: pending.builtIn !== undefined ? pending.source
           : isRun ? qsTr("Paste run code") : qsTr("Paste settings code")
    modal: true
    width: 470
    closePolicy: Popup.CloseOnEscape

    function show() {
        tasChoice = "new"
        inNewTab = true
        saveToTas = false
        refreshDifferences()
        open()
    }
    function refreshDifferences() {
        differences = shareCodes && !isRun ? shareCodes.settingsDifferences(tabs.currentIndex) : []
    }
    function sourceText() {
        const source = pending.source ?? ""
        const length = qsTr("%1 characters").arg(Number(pending.characters ?? 0).toLocaleString(Qt.locale("en_US"), "f", 0))
        if (pending.builtIn !== undefined)
            return ""
        if (source === "clipboard")
            return qsTr("From the clipboard, %1").arg(length)
        if (source === "drop")
            return qsTr("Dropped text, %1").arg(length)
        return source.length > 0 ? qsTr("From %1, %2").arg(source).arg(length) : length
    }

    onReadyChanged: if (ready) inNewTab = !(pending.activeTabEmpty === true) || thisTabBusy
    onClosed: if (shareCodes && Object.keys(shareCodes.pending).length > 0) shareCodes.cancelPaste()
    Connections {
        target: dialog.tabs
        function onCurrentChanged() { dialog.refreshDifferences() }
    }

    contentItem: ColumnLayout {
        spacing: 8

        Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: dialog.sourceText()
            color: AppTheme.textMuted
            font.pixelSize: 11
        }

        // ---- a run code ----
        ColumnLayout {
            Layout.fillWidth: true
            visible: dialog.isRun
            spacing: 4
            Label {
                objectName: "shareRunMap"
                Layout.fillWidth: true
                text: qsTr("Map: %1").arg(dialog.pending.mapName ?? "")
                      + ((dialog.pending.mapAuthor ?? "").length > 0 ? qsTr(" by %1").arg(dialog.pending.mapAuthor) : "")
                color: AppTheme.text
                elide: Text.ElideRight
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("%1, %2 blocks, %3 inputs; %4")
                      .arg(dialog.pending.environment ?? "")
                      .arg(dialog.pending.blockCount ?? 0)
                      .arg(dialog.pending.inputCount ?? 0)
                      .arg(dialog.pending.finished ? qsTr("finishes in %1").arg(dialog.pending.timeText ?? "")
                                                   : qsTr("runs to %1").arg(dialog.pending.timeText ?? ""))
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                visible: dialog.ready
                text: dialog.pending.knownMap ? qsTr("You have this map.")
                                              : qsTr("A map you don't have yet: it is rebuilt from the code.")
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
        }

        // the check
        ColumnLayout {
            Layout.fillWidth: true
            visible: dialog.isRun
            spacing: 4
            Label {
                objectName: "shareRunCheck"
                Layout.fillWidth: true
                text: dialog.checkState === "checking" ? qsTr("Checking: replaying the run on its map...")
                      : (dialog.check.message ?? "")
                color: dialog.checkState === "failed" ? AppTheme.error
                       : dialog.checkState === "large" ? AppTheme.warning
                       : dialog.ready ? AppTheme.accent : AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            ProgressBar {
                Layout.fillWidth: true
                visible: dialog.checkState === "checking"
                from: 0
                to: 1
                value: dialog.check.progress ?? 0
            }
        }

        // which TAS, which tab
        ColumnLayout {
            Layout.fillWidth: true
            visible: dialog.isRun && dialog.ready
            spacing: 6
            Label {
                visible: dialog.tases.length > 0
                text: qsTr("TAS")
                font.weight: Font.Medium
                color: AppTheme.text
            }
            ButtonGroup { id: tasGroup }
            ThemedRadioButton {
                objectName: "pasteAsNewTas"
                visible: dialog.tases.length > 0
                ButtonGroup.group: tasGroup
                text: dialog.newName.length > 0 ? qsTr("A new TAS from this run, named %1").arg(dialog.newName)
                                                : qsTr("A new TAS from this run")
                checked: dialog.tasChoice === "new"
                onClicked: dialog.tasChoice = "new"
            }
            Repeater {
                model: dialog.tases
                delegate: ThemedRadioButton {
                    required property var modelData
                    objectName: "pasteInTas_" + modelData.id
                    Layout.fillWidth: true
                    ButtonGroup.group: tasGroup
                    enabled: modelData.sameStart
                    text: modelData.sameStart ? qsTr("TAS %1, its base replaced by this run's inputs").arg(modelData.name)
                                              : qsTr("TAS %1 (starts from another validation seed)").arg(modelData.name)
                    checked: dialog.tasChoice === modelData.id
                    onClicked: dialog.tasChoice = modelData.id
                }
            }
            Label {
                visible: dialog.askTab
                text: qsTr("Tab")
                font.weight: Font.Medium
                color: AppTheme.text
            }
            ButtonGroup { id: tabGroup }
            RowLayout {
                visible: dialog.askTab
                spacing: 12
                ThemedRadioButton {
                    objectName: "pasteInNewTab"
                    ButtonGroup.group: tabGroup
                    text: qsTr("A new tab")
                    checked: dialog.inNewTab
                    onClicked: dialog.inNewTab = true
                }
                ThemedRadioButton {
                    objectName: "pasteInThisTab"
                    ButtonGroup.group: tabGroup
                    text: qsTr("This tab")
                    enabled: !dialog.thisTabBusy
                    checked: !dialog.inNewTab
                    onClicked: dialog.inNewTab = false
                }
            }
            Label {
                Layout.fillWidth: true
                visible: dialog.askTab && (dialog.thisTabBusy
                         || (!dialog.inNewTab && (dialog.pending.activeMapKey ?? "") !== (dialog.pending.mapKey ?? "")))
                text: dialog.thisTabBusy ? qsTr("This tab is searching: it can't change TAS.")
                                         : qsTr("This tab shows another map (%1): it will show this one instead.")
                                               .arg(dialog.pending.activeMapName ?? "")
                color: AppTheme.textMuted
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }
        }

        // ---- a settings code ----
        ColumnLayout {
            Layout.fillWidth: true
            visible: !dialog.isRun
            spacing: 6
            Label {
                Layout.fillWidth: true
                visible: dialog.pending.builtIn !== undefined
                text: dialog.pending.builtIn ?? ""
                color: AppTheme.text
                wrapMode: Text.WordWrap
            }
            Label {
                objectName: "shareSettingsLines"
                Layout.fillWidth: true
                // the search end in the time unit chosen
                text: (dialog.pending.lines ?? []).map(line => line.startsWith("Search end: ") && dialog.pending.horizonMs !== undefined
                                                       ? qsTr("Search end: %1").arg(dialog.timeText(dialog.pending.horizonMs)) : line).join("\n")
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            Label {
                objectName: "shareSettingsOtherMap"
                Layout.fillWidth: true
                visible: (dialog.pending.madeOnMapKey ?? "").length > 0 && dialog.session !== null
                         && dialog.session.tas !== null
                         && dialog.session.tas.mapKey !== dialog.pending.madeOnMapKey
                text: qsTr("Made on another map (%1): its target's place and its windows' times are that map's.")
                      .arg(dialog.pending.madeOnMapName ?? "")
                color: AppTheme.warning
                wrapMode: Text.WordWrap
            }
            Label {
                text: dialog.differences.length > 0 ? qsTr("What changes in this tab") : qsTr("This tab already has this setup.")
                font.weight: Font.Medium
                color: AppTheme.text
            }
            ScrollView {
                id: changesView
                objectName: "shareSettingsChanges"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(220, changes.implicitHeight)
                visible: dialog.differences.length > 0
                clip: true
                // (the rows wrap to the view's width: nothing to scroll sideways)
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ColumnLayout {
                    id: changes
                    width: changesView.availableWidth
                    spacing: 2
                    Repeater {
                        model: dialog.differences
                        delegate: Label {
                            required property var modelData
                            Layout.fillWidth: true
                            text: modelData.toMs !== undefined
                                  ? qsTr("%1: %2 → %3").arg(modelData.part).arg(dialog.timeText(modelData.fromMs)).arg(dialog.timeText(modelData.toMs))
                                  : qsTr("%1: %2 → %3").arg(modelData.part).arg(modelData.from).arg(modelData.to)
                            color: AppTheme.textMuted
                            font.pixelSize: 12
                            // (a long value without spaces breaks anywhere)
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }
            Label {
                // a box target needs a box of this tab's
                objectName: "shareSettingsNeedsBox"
                Layout.fillWidth: true
                visible: dialog.pending.targetId === "volume-entry-time" && dialog.session !== null
                         && Number(dialog.session.controller.cuboidTargets.selectedTarget.centerX ?? 0) === 0
                         && Number(dialog.session.controller.cuboidTargets.selectedTarget.centerY ?? 0) === 0
                         && Number(dialog.session.controller.cuboidTargets.selectedTarget.centerZ ?? 0) === 0
                text: qsTr("This tab's box isn't placed yet. After Apply, place it before searching: in the Target panel, Move to > Car puts it where the car is.")
                color: AppTheme.warning
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }
            ThemedCheckBox {
                objectName: "shareSettingsSaveToTas"
                visible: dialog.session !== null && dialog.session.tas !== null && dialog.session.tas.stored
                text: qsTr("Save to TAS too (its default setup)")
                checked: dialog.saveToTas
                onToggled: dialog.saveToTas = checked
            }
            Label {
                Layout.fillWidth: true
                visible: dialog.tabSearching
                text: qsTr("This tab is searching: stop it first.")
                color: AppTheme.warning
                font.pixelSize: 11
            }
        }
    }

    footer: DialogButtonBox {
        spacing: 8
        ThemedButton {
            objectName: "shareCodeConfirm"
            text: !dialog.isRun ? qsTr("Apply to this tab") : dialog.checkState === "large" ? qsTr("Check") : qsTr("Open")
            highlighted: true
            enabled: dialog.isRun ? dialog.ready || dialog.checkState === "large"
                                  : (!dialog.tabSearching && dialog.differences.length > 0)
            // (not the accept role: the Dialog would close on it, also when the code is only checked or can't be used)
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: {
                // a large map is checked only when asked
                if (dialog.isRun && dialog.checkState === "large") {
                    dialog.shareCodes.checkRun()
                    return
                }
                const done = dialog.isRun ? dialog.shareCodes.openRun(dialog.tasChoice, dialog.inNewTab) >= 0
                                          : dialog.shareCodes.applySettings(dialog.tabs.currentIndex, dialog.saveToTas)
                if (done)
                    dialog.close()
            }
        }
        ThemedButton {
            objectName: "shareCodeCancel"
            text: qsTr("Cancel")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
        background: Item {}
    }
}
