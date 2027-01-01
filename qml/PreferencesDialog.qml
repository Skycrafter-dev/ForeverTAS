import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "settings"
import ForeverTAS.Viewer 1.0

// Edit > Preferences: the race's keys and gamepad buttons (click one to
// change it, then press the new key or button; Esc keeps the old one), the
// gamepad, MCP (AI assistants driving ForeverTAS), lending, and where
// results are saved.
GlassDialog {
    id: dialog

    required property var raceControls
    required property var gamepad
    // The MCP bridge (null in tests that do not make one).
    property var mcp: null
    property var voiceModules: null
    property var voiceBar: null
    property var commandPalette: null
    property var remote: null
    // The tabs (any searching: the folder stays) and the tab shown (its target
    // names the example file).
    property var tabs: null
    property var controller: null
    // 0: Controls, 1: Gamepad, 2: MCP, 3: Remote, 4: Results.
    // Callers can request a particular section before the first open.
    property int section: 0
    property var availableMics: []
    function refreshVoiceDevices() {
        // Enumeration is explicit to the Voice tab and never opens a device.
        if (visible && section === 6 && voiceBar?.voice?.inputDevices)
            availableMics = voiceBar.voice.inputDevices()
    }
    onSectionChanged: refreshVoiceDevices()
    onOpened: refreshVoiceDevices()
    // [action, index] while waiting for a key.
    property var capturing: null

    title: section === 6 ? qsTr("Preferences: Voice (Experimental)") : qsTr("Preferences")
    leftPadding: 16
    rightPadding: 16
    bottomPadding: 14
    // Keep the tabs and Close on screen; the page area gives up height.
    height: parent ? Math.min(implicitHeight, Math.max(0, parent.height - 24)) : implicitHeight
    modal: true
    dim: false
    closePolicy: capturing ? Popup.NoAutoClose : Popup.CloseOnEscape
    onAboutToShow: settingsBody.active = true
    onClosed: capturing = null

    contentItem: Loader {
        id: settingsBody
        active: false
        sourceComponent: dialog.settingsContent
    }
    readonly property Component settingsContent: ColumnLayout {
        spacing: 10

        TabBar {
            id: sections
            objectName: "preferencesSections"
            currentIndex: dialog.section
            onCurrentIndexChanged: {
                if (currentIndex >= 0 && currentIndex !== dialog.section)
                    dialog.section = currentIndex
                if (currentIndex === 3 && dialog.remote) dialog.remote.refreshGroups()
            }
            Layout.fillWidth: true
            background: Item {}
            ThemedTabButton { text: qsTr("Controls") }
            ThemedTabButton { text: qsTr("Gamepad") }
            ThemedTabButton { text: qsTr("MCP") }
            ThemedTabButton { text: qsTr("Remote") }
            ThemedTabButton { text: qsTr("Results") }
            ThemedTabButton { text: qsTr("Questions") }
            ThemedTabButton { text: qsTr("Voice") }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            currentIndex: sections.currentIndex

        ColumnLayout {
            objectName: "controlsSection"
            spacing: 10

        Label {
            Layout.fillWidth: true
            text: qsTr("Voice and the command field work throughout the active window. The race view takes driving keys while focused. Click a binding, then press a key or button; Esc keeps the old one.")
            wrapMode: Text.WordWrap
            color: AppTheme.textMuted
            font.pixelSize: 11
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Label {
                text: qsTr("Savestates")
                color: AppTheme.text
            }
            ThemedIconButton {
                objectName: "fewerSavestatesButton"
                icon.source: "qrc:/icons/minus.svg"
                enabled: dialog.raceControls.savestateCount > 1
                onClicked: dialog.raceControls.setSavestates(dialog.raceControls.savestateCount - 1)
            }
            Label {
                objectName: "savestateCountLabel"
                text: dialog.raceControls.savestateCount
                color: AppTheme.text
                horizontalAlignment: Text.AlignHCenter
                Layout.preferredWidth: 24
            }
            ThemedIconButton {
                objectName: "moreSavestatesButton"
                icon.source: "qrc:/icons/plus.svg"
                enabled: dialog.raceControls.savestateCount < 12
                onClicked: dialog.raceControls.setSavestates(dialog.raceControls.savestateCount + 1)
            }
            Item { Layout.fillWidth: true }
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            Layout.preferredHeight: Math.min(440, dialog.parent ? dialog.parent.height - 220 : 440)
            clip: true
            contentWidth: availableWidth

            ColumnLayout {
                width: parent.width
                spacing: 2

                Repeater {
                    model: dialog.raceControls.actions

                    delegate: RowLayout {
                        id: row
                        required property var modelData
                        readonly property var keys: {
                            dialog.raceControls.revision
                            return dialog.raceControls.bindings[modelData.id] || []
                        }
                        Layout.fillWidth: true
                        spacing: 6

                        Label {
                            Layout.fillWidth: true
                            text: row.modelData.label
                            color: AppTheme.text
                            elide: Text.ElideRight
                        }

                        Repeater {
                            model: 3
                            delegate: ThemedButton {
                                required property int index
                                readonly property bool waiting: dialog.capturing
                                    && dialog.capturing[0] === row.modelData.id
                                    && dialog.capturing[1] === index
                                objectName: "key_" + row.modelData.id + "_" + index
                                Layout.preferredWidth: 104
                                text: waiting ? qsTr("Press a key or button…")
                                      : index < row.keys.length ? dialog.raceControls.bindingText(row.keys[index])
                                      : "—"
                                enabled: index <= row.keys.length
                                highlighted: waiting
                                onClicked: {
                                    dialog.capturing = [row.modelData.id, Math.min(index, row.keys.length)]
                                    capture.forceActiveFocus()
                                }
                            }
                        }

                        ThemedIconButton {
                            icon.source: "qrc:/icons/x.svg"
                            enabled: row.keys.length > 0
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Nothing")
                            onClicked: {
                                for (let i = row.keys.length - 1; i >= 0; --i)
                                    dialog.raceControls.setBinding(row.modelData.id, i, null)
                            }
                        }
                    }
                }
            }
        }

        ThemedButton {
            objectName: "resetControlsButton"
            text: qsTr("Reset all keys and buttons")
            onClicked: dialog.raceControls.resetAll()
        }
        }

        ColumnLayout {
            objectName: "gamepadSection"
            spacing: 10

            Label {
                text: qsTr("Device")
                color: AppTheme.text
            }
            StyledComboBox {
                objectName: "gamepadDeviceSelector"
                Layout.fillWidth: true
                model: {
                    const pads = dialog.gamepad.devices
                    const choice = dialog.gamepad.choice
                    let items = [{ choice: "auto", name: qsTr("Automatic (the first connected)") },
                                 { choice: "none", name: qsTr("None") }]
                    for (const pad of pads)
                        items.push({ choice: pad.identity, name: pad.name })
                    if (choice !== "auto" && choice !== "none" && dialog.gamepad.selectedId === 0)
                        items.push({ choice: choice, name: qsTr("The chosen gamepad (not connected)") })
                    return items
                }
                textRole: "name"
                valueRole: "choice"
                // Once the list is there.
                selectedIndex: {
                    count
                    const choice = dialog.gamepad.choice
                    let index = indexOfValue(choice)
                    // the chosen one, found on another port
                    for (let i = 0; index < 0 && i < dialog.gamepad.devices.length; ++i) {
                        if (dialog.gamepad.devices[i].id === dialog.gamepad.selectedId)
                            index = i + 2
                    }
                    return Math.max(0, index)
                }
                onActivated: dialog.gamepad.choice = currentValue
            }
            Label {
                Layout.fillWidth: true
                text: dialog.gamepad.status
                wrapMode: Text.Wrap
                color: AppTheme.textMuted
            }
            Label {
                objectName: "gamepadLastButton"
                Layout.fillWidth: true
                visible: dialog.gamepad.selectedId !== 0
                text: dialog.gamepad.lastButton.length > 0
                      ? qsTr("Last button pressed: %1").arg(dialog.gamepad.lastButton)
                      : qsTr("Press a button to check it reaches ForeverTAS.")
                color: AppTheme.text
            }
            Label {
                objectName: "gamepadUnmapped"
                Layout.fillWidth: true
                visible: dialog.gamepad.unmapped.length > 0
                text: qsTr("Seen, but without a gamepad layout (cannot drive): %1").arg(dialog.gamepad.unmapped.join(", "))
                wrapMode: Text.Wrap
                color: AppTheme.textMuted
            }
            RowLayout {
                Label {
                    text: qsTr("Steering deadzone")
                    color: AppTheme.text
                }
                ThemedSlider {
                    objectName: "gamepadDeadzone"
                    Layout.fillWidth: true
                    from: 0
                    to: 0.5
                    stepSize: 0.01
                    value: dialog.gamepad.deadzone
                    onMoved: dialog.gamepad.deadzone = value
                }
                Label {
                    text: Math.round(dialog.gamepad.deadzone * 100) + "%"
                    color: AppTheme.text
                }
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Left stick steers; right trigger or the south button accelerates, left trigger or the east button brakes. Like the keys, it takes over the race that plays. The other buttons do what Controls binds them to.")
                wrapMode: Text.Wrap
                color: AppTheme.textMuted
                font.pixelSize: 11
            }
            Item { Layout.fillHeight: true }
        }

        ColumnLayout {
            objectName: "mcpSection"
            spacing: 10

            Label {
                Layout.fillWidth: true
                text: qsTr("MCP lets an AI assistant (Claude or any MCP client) drive ForeverTAS: load maps, test scripts, set up and run searches. What it changes shows here as you watch.")
                wrapMode: Text.WordWrap
                color: AppTheme.textMuted
                font.pixelSize: 11
            }
            SettingSwitch {
                objectName: "mcpEnabledSwitch"
                label: qsTr("Let MCP clients drive ForeverTAS")
                checked: dialog.mcp !== null && dialog.mcp.enabled
                running: dialog.mcp === null
                onToggled: checked => { if (dialog.mcp) dialog.mcp.enabled = checked }
            }
            Label {
                objectName: "mcpStatus"
                Layout.fillWidth: true
                text: dialog.mcp === null ? "" : dialog.mcp.status
                      + (dialog.mcp.clientCount > 0
                         ? " " + qsTr("%n client(s) connected.", "", dialog.mcp.clientCount) : "")
                wrapMode: Text.WordWrap
                color: AppTheme.text
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Off, nothing listens and nothing runs. To connect a client, add this to its MCP configuration; with ForeverTAS closed, the client opens it with MCP on.")
                wrapMode: Text.WordWrap
                color: AppTheme.textMuted
                font.pixelSize: 11
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 110
                clip: true
                ThemedTextArea {
                    id: mcpConfig
                    objectName: "mcpClientConfig"
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.NoWrap
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: AppTheme.text
                    text: dialog.mcp === null ? "" : dialog.mcp.clientConfig
                    background: Rectangle {
                        color: AppTheme.surface
                        border.width: 1
                        border.color: AppTheme.border
                        radius: 6
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                ThemedButton {
                    objectName: "copyMcpConfigButton"
                    text: qsTr("Copy")
                    enabled: mcpConfig.text.length > 0
                    onClicked: {
                        mcpConfig.selectAll()
                        mcpConfig.copy()
                        mcpConfig.deselect()
                    }
                }
            }
            Item { Layout.fillHeight: true }
        }

        RemoteSettings {
            remote: dialog.remote
            Layout.preferredWidth: 720
            Layout.preferredHeight: Math.min(640, dialog.parent ? dialog.parent.height - 160 : 640)
        }

        ColumnLayout {
            objectName: "resultsSection"
            spacing: 6

            // where every search's result is saved, and its name (all tabs)
            Label {
                text: qsTr("Save results to")
                font.weight: Font.Medium
            }
            Label {
                objectName: "resultsFolderLabel"
                Layout.fillWidth: true
                text: Preferences.resultsFolder
                color: AppTheme.textMuted
                elide: Text.ElideMiddle
                font.pixelSize: 11
                HoverHandler { id: resultsFolderHover }
                ToolTip.visible: resultsFolderHover.hovered
                ToolTip.text: text
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                ThemedButton {
                    objectName: "chooseResultsFolderButton"
                    text: qsTr("Choose...")
                    enabled: dialog.tabs === null || dialog.tabs.searchingCount === 0
                    onClicked: Preferences.browseForResultsFolder()
                }
                ThemedButton {
                    objectName: "openResultsFolderButton"
                    text: qsTr("Open")
                    onClicked: Preferences.openResultsFolder()
                }
                ThemedButton {
                    objectName: "defaultResultsFolderButton"
                    visible: Preferences.resultsFolderChosen
                    text: qsTr("Default")
                    enabled: dialog.tabs === null || dialog.tabs.searchingCount === 0
                    onClicked: Preferences.setResultsFolder("")
                }
                Item { Layout.fillWidth: true }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Label { text: qsTr("File name") }
                ThemedTextField {
                    id: resultFileNameField
                    objectName: "resultFileNameField"
                    Layout.fillWidth: true
                    enabled: dialog.tabs === null || dialog.tabs.searchingCount === 0
                    text: Preferences.resultFileName
                    placeholderText: "restart-{restart}"
                    onTextEdited: Preferences.resultFileName = text
                }
            }
            Label {
                objectName: "resultFileNameExample"
                Layout.fillWidth: true
                visible: dialog.controller !== null
                text: {
                    if (dialog.controller === null) return ""
                    dialog.controller.evaluationTargetId
                    return qsTr("For example: %1").arg(
                                dialog.controller.resultFileNameExample(resultFileNameField.text))
                }
                color: AppTheme.textMuted
                elide: Text.ElideRight
                font.pixelSize: 11
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 6

                SettingCombo {
                    comboObjectName: "improvementSoundCombo"
                    Layout.fillWidth: true
                    label: qsTr("Sound on improvement")
                    helpId: "preferences.improvementSound"
                    options: [
                        { label: qsTr("Off"), value: "off" },
                        { label: qsTr("First improvement"), value: "first" },
                        { label: qsTr("Every improvement"), value: "every" }
                    ]
                    value: Preferences.improvementSound
                    onSelected: value => Preferences.improvementSound = value
                }
                ThemedButton {
                    objectName: "playImprovementSoundButton"
                    text: qsTr("Play")
                    ToolTip.visible: hovered
                    ToolTip.delay: 300
                    ToolTip.text: qsTr("Play the sound now")
                    onClicked: Preferences.playImprovementSound()
                }
            }
            Item { Layout.fillHeight: true }
        }

        // the questions a "Remember my choice" box answered, to change
        ColumnLayout {
            objectName: "questionsSection"
            spacing: 6

            Label {
                Layout.fillWidth: true
                text: qsTr("What ForeverTAS does instead of asking. Ask each time brings a question back.")
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            Repeater {
                model: Preferences.questions
                delegate: SettingCombo {
                    required property var modelData
                    comboObjectName: "question_" + modelData.id
                    Layout.fillWidth: true
                    label: modelData.title
                    helpId: "preferences.questions"
                    options: modelData.choices
                    value: Preferences.answersRevision >= 0 ? Preferences.answer(modelData.id) : ""
                    onSelected: value => Preferences.setAnswer(modelData.id, value)
                }
            }
            Item { Layout.fillHeight: true }
        }

        // the voice control version: Latest compatible, or one kept (rollback)
        ScrollView {
            id: voicePage
            objectName: "voiceSection"
            clip: true
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            implicitHeight: 360
            ColumnLayout {
            width: voicePage.availableWidth
            spacing: 6
            Label {
                objectName: "voiceRecognizerNotice"
                Layout.fillWidth: true; wrapMode: Text.Wrap
                visible: text.length > 0
                text: dialog.voiceBar?.voice?.recognizerNotice || ""
                color: AppTheme.textMuted
            }
            ThemedButton {
                visible: !!dialog.voiceBar?.voice?.recognizerNotice && !!dialog.voiceBar?.voice?.modelInstaller
                text: qsTr("Choose speech model…")
                enabled: !dialog.voiceBar?.canCancel && !dialog.voiceBar?.voice?.capturing
                onClicked: dialog.voiceBar.chooseSpeechModel()
            }
            SettingCombo {
                comboObjectName: "voiceRecognitionEngine"
                visible: !!dialog.voiceBar?.voice?.modelInstaller?.dualEngine
                enabled: !dialog.voiceBar?.voice?.preparing && !dialog.voiceBar?.voice?.listening
                         && !dialog.voiceBar?.voice?.finishing && !dialog.voiceBar?.voice?.modelInstaller?.busy
                         && !dialog.voiceBar?.inFlight && !dialog.voiceBar?.pendingReview
                label: qsTr("Speech recognition")
                options: [{label:qsTr("Parakeet Ultra"),value:"parakeet"},
                          {label:qsTr("Moonshine (smaller, faster)"),value:"moonshine"}]
                value: dialog.voiceBar?.voice?.modelInstaller?.engine || "parakeet"
                onSelected: value => dialog.voiceBar.setSpeechEngine(value)
            }
            SettingCombo {
                comboObjectName: "voiceCaptureMode"
                visible: !!dialog.voiceBar?.voice
                label: qsTr("Listening mode")
                options: [{label:qsTr("Push to talk"),value:"ptt"},{label:qsTr("Always listen"),value:"always"}]
                value: dialog.voiceBar?.alwaysListening ? "always" : "ptt"
                onSelected: value => {
                    dialog.voiceBar.alwaysListening=value==="always"
                    dialog.voiceBar.activateInput(value==="always")
                }
            }
            SettingCombo {
                comboObjectName: "voiceGestureMode"
                visible: !!dialog.voiceBar?.voice
                label: qsTr("Voice key")
                options: [{label:qsTr("Hold"),value:"hold"},{label:qsTr("Toggle"),value:"toggle"}]
                value: dialog.voiceBar?.toggleGesture ? "toggle" : "hold"
                onSelected: value => dialog.voiceBar.toggleGesture=value==="toggle"
            }
            SettingCombo {
                comboObjectName: "voiceInputDevice"
                visible: !!dialog.voiceBar?.voice
                label: qsTr("Microphone")
                options: {
                    const devices=dialog.availableMics
                    const rows=[{label:qsTr("System default"),value:""}]
                    for (const name of devices) rows.push({label:name,value:name})
                    const saved=dialog.voiceBar?.deviceName || ""
                    if(saved && !devices.includes(saved)) rows.push({label:qsTr("%1 (unavailable)").arg(saved),value:saved})
                    return rows
                }
                value: dialog.voiceBar?.deviceName || ""
                onSelected: value => dialog.voiceBar.deviceName=value
            }
            RowLayout {
                Layout.fillWidth: true
                visible: !!dialog.voiceBar?.alwaysListening
                Label { Layout.fillWidth: true; text: qsTr("Pause to finish") }
                ThemedSlider {
                    objectName: "voicePauseLength"; from: 400; to: 2000; stepSize: 100
                    value: dialog.voiceBar?.pauseMs || 1000
                    onMoved: dialog.voiceBar.pauseMs=Math.round(value/100)*100
                    Accessible.name: qsTr("Pause to finish, milliseconds")
                }
                Label { text: qsTr("%1 s").arg(((dialog.voiceBar?.pauseMs || 1000)/1000).toFixed(1)) }
            }
            SettingCombo {
                comboObjectName: "voiceFeedbackMode"
                visible: !!dialog.commandPalette
                label: qsTr("Action feedback")
                options: [{label:qsTr("Guided cursor"),value:"0"},{label:qsTr("Still highlights"),value:"1"},{label:qsTr("Cues off"),value:"2"}]
                value: String(dialog.commandPalette?.cueMode ?? 0)
                onSelected: value => dialog.commandPalette.cueMode=Number(value)
            }

            Label {
                Layout.fillWidth: true
                visible: !!dialog.voiceBar?.alwaysListening
                text: qsTr("While ForeverTAS is active, nearby speech can trigger commands. Mute to turn off the microphone.")
                font.pixelSize: 11; color: AppTheme.textMuted; wrapMode: Text.WordWrap
            }
            // Visual parentage changes with scrolling/repeated versions; group by setting.
            ButtonGroup { id: voicePolicyGroup }
            ButtonGroup { id: voiceVersionGroup }
            // Typed commands follow the same execution policy.
            ThemedRadioButton {
                objectName: "voiceRunClearCommands"
                ButtonGroup.group: voicePolicyGroup
                text: qsTr("Run clear commands on release")
                checked: Preferences.voiceRunClearCommands
                onClicked: Preferences.voiceRunClearCommands = true
            }
            ThemedRadioButton {
                objectName: "voiceReviewEveryTranscript"
                ButtonGroup.group: voicePolicyGroup
                text: qsTr("Review every transcript")
                checked: !Preferences.voiceRunClearCommands
                onClicked: Preferences.voiceRunClearCommands = false
            }
            Label {
                Layout.fillWidth: true
                Layout.bottomMargin: 8
                text: qsTr("This also applies to typed commands. If a request is unclear, nothing runs until it’s resolved.")
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            ThemedCheckBox {
                objectName: "voiceConfirmConsequences"
                Layout.fillWidth: true
                visible: Preferences.voiceRunClearCommands
                text: qsTr("Confirm deletes, overwrites, exports, closing tabs and starting or stopping a search")
                checked: Preferences.voiceConfirmConsequences
                onClicked: Preferences.voiceConfirmConsequences = checked
                Accessible.description: qsTr("Ask before closing tabs, changing saved data or notifications, or starting, stopping or evaluating a search.")
            }
            ThemedCheckBox {
                objectName: "voiceFeedbackEnabled"
                Layout.fillWidth: true
                text: qsTr("Keep a text log of what I say, to help improve voice")
                checked: Preferences.voiceFeedbackEnabled
                onClicked: Preferences.voiceFeedbackEnabled = checked
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Text only. Never audio. Stays on this computer; nothing is sent.")
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            Flow {
                Layout.fillWidth: true
                spacing: 5
                ThemedButton { objectName:"openVoiceFeedback"; text:qsTr("Open log folder"); onClicked:Preferences.openVoiceFeedbackFolder() }
                ThemedButton { objectName:"copyVoiceFailures"; text:qsTr("Copy failed commands"); onClicked:Preferences.copyFailedVoiceFeedback() }
                ThemedButton { objectName:"clearVoiceFeedback"; text:qsTr("Clear log"); onClicked:Preferences.clearVoiceFeedback() }
            }
            Label {
                visible: text.length > 0
                Layout.fillWidth: true
                text: Preferences.voiceFeedbackNotice
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("ForeverTAS checks for voice updates automatically. Choose a version below to keep using it instead.")
                color: AppTheme.textMuted
                wrapMode: Text.WordWrap
            }
            ThemedRadioButton {
                objectName: "voiceLatest"
                ButtonGroup.group: voiceVersionGroup
                text: qsTr("Latest compatible")
                checked: dialog.voiceModules !== null && dialog.voiceModules.choice === ""
                enabled: dialog.voiceModules !== null
                onClicked: dialog.voiceModules.choice = ""
            }
            // The whole Voice tab already scrolls. A second fixed-height viewport
            // left most of the page empty when only the bundled version existed.
            ColumnLayout {
                objectName: "voiceVersionList"
                Layout.fillWidth: true
                spacing: 4
                Repeater {
                    model: dialog.voiceModules ? dialog.voiceModules.versions : []
                    delegate: ColumnLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 0
                        ThemedRadioButton {
                            objectName: "voiceVersion_" + modelData.version
                            ButtonGroup.group: voiceVersionGroup
                            text: modelData.version
                                  + (modelData.active ? "  " + qsTr("(in use)") : "")
                                  + (modelData.bundled ? "  " + qsTr("(comes with ForeverTAS)") : "")
                            enabled: modelData.usable
                            checked: dialog.voiceModules.choice === modelData.version
                            onClicked: dialog.voiceModules.choice = modelData.version
                        }
                        Label {
                            Layout.fillWidth: true
                            Layout.leftMargin: 28
                            visible: text.length > 0
                            text: modelData.usable ? modelData.changelog : modelData.reason
                            color: AppTheme.textMuted
                            wrapMode: Text.WordWrap
                            font.pixelSize: 11
                        }
                    }
                }
            }
            Label {
                objectName: "voiceStatus"
                Layout.fillWidth: true
                visible: text.length > 0
                text: dialog.voiceModules ? dialog.voiceModules.status : ""
                wrapMode: Text.WordWrap
                color: AppTheme.text
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                ThemedButton {
                    objectName: "voiceCheckNow"
                    text: dialog.voiceModules?.retryAvailable ? qsTr("Retry") : qsTr("Check for updates")
                    visible: dialog.voiceModules !== null && dialog.voiceModules.updatesAvailable
                    enabled: dialog.voiceModules !== null && !dialog.voiceModules.busy
                    onClicked: dialog.voiceModules.checkForUpdates()
                }
            }
            ThemedButton {
                id: speechCredits
                objectName: "voiceSpeechCredits"
                flat: true; checkable: true; text: qsTr("Speech credits and licenses")
            }
            Label {
                visible: speechCredits.checked
                Layout.fillWidth: true; wrapMode: Text.Wrap
                color: AppTheme.textMuted
                text: qsTr("Parakeet Ultra: Moondream, based on NVIDIA Parakeet TDT 0.6B v3; int8 conversion by mldecode (CC BY 4.0). sherpa-onnx: Apache 2.0. ONNX Runtime: MIT. Full notices are included with ForeverTAS.")
            }
            } // voice settings content
        }
        }

        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            ThemedButton {
                objectName: "closePreferencesButton"
                text: qsTr("Close")
                onClicked: dialog.close()
            }
        }

        // Takes the next gamepad button while a binding is being changed.
        Connections {
            target: dialog.gamepad
            function onButtonChanged(button, pressed) {
                if (!pressed || !dialog.capturing)
                    return
                dialog.raceControls.setBinding(dialog.capturing[0], dialog.capturing[1], { pad: button })
                dialog.capturing = null
            }
        }

        // Takes the next key while one is being changed.
        Item {
            id: capture
            focus: dialog.capturing !== null
            Keys.priority: Keys.BeforeItem
            Keys.onPressed: event => {
                event.accepted = true
                if (!dialog.capturing)
                    return
                const modifierKeys = [Qt.Key_Shift, Qt.Key_Control, Qt.Key_Alt, Qt.Key_Meta, Qt.Key_AltGr]
                if (modifierKeys.indexOf(event.key) >= 0)
                    return
                if (event.key !== Qt.Key_Escape)
                    dialog.raceControls.setBinding(dialog.capturing[0], dialog.capturing[1],
                                                   dialog.raceControls.bindingFromEvent(event))
                dialog.capturing = null
            }
        }
    }
}
